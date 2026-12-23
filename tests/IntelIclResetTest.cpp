/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// Gen11 engine and GT reset (docs/Hardware/Intel/Gen11IceLake.md 15.5) against the GT and engine models: the exact write order of an
// engine reset, "ready" already set, readiness and idle timeouts that go on, the catastrophic-error path, the SFC interlock of a VDBOX
// with SFC access and of the VEBOX (in use, released while locking, no acknowledge), which VDBOX reaches an SFC after fusing, GDRST
// written twice then the settle time, a GDRST that never clears, the full GT reset and its failure, a dead GT, a fused-off engine; then
// the engine brought back (15.5 step 6) and a context repaired and resubmitted.
#include <stdio.h>
#include <vector>
#include "FakeIntelIclEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclReset.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware;
using namespace hardware::intel_icl;
using intel_mem::MemStatus;
using drivertest::FakeIntelIclEngines;

namespace {

constexpr uint32_t kRcs = 0x2000, kBcs = 0x22000, kVcs0 = 0x1C0000, kVcs2 = 0x1D0000, kVecs = 0x1C8000;

struct Rig {
  explicit Rig(uint32_t vv = 0, uint16_t id = 0x8A52, uint8_t revision = 7) : device(make(id, revision)), gt(device.mem), engines(gt) {
    gt.fuses(vv, 1, 0, 0, 0);
    IclFuses f;
    if (read_fuses(gt.rig.uncore, &f) != MemStatus::Ok || decode_topology(device.platform(), f, &topology) != MemStatus::Ok) ok = false;
    for (IclEngine e : {IclEngine::Rcs0, IclEngine::Bcs0, IclEngine::Vcs0, IclEngine::Vcs2, IclEngine::Vecs0}) {
      if (topology.has(e)) engines.add(engine_info(e).base, &page, e == IclEngine::Vecs0);
    }
    reset = std::make_unique<IntelIclReset>(gt.rig.uncore, topology);
  }
  static IclDevice make(uint16_t id, uint8_t revision) {
    IclDevice d;
    (void)identify(0x8086, id, revision, &d);
    return d;
  }
  IclDevice device;
  drivertest::FakeIntelIclGt gt;
  FakeIntelIclEngines engines;
  std::vector<uint32_t> page = std::vector<uint32_t>(1024, 0);
  IclTopology topology;
  std::unique_ptr<IntelIclReset> reset;
  bool ok = true;
};

}  // namespace

static void test_domains() {
  CHECK(IntelIclReset::domain_bit(IclEngine::Rcs0) == 1u << 1 && IntelIclReset::domain_bit(IclEngine::Bcs0) == 1u << 2);
  CHECK(IntelIclReset::domain_bit(IclEngine::Vcs0) == 1u << 5 && IntelIclReset::domain_bit(IclEngine::Vcs2) == 1u << 7);
  CHECK(IntelIclReset::domain_bit(IclEngine::Vecs0) == 1u << 13);
  uint32_t bit = 0;
  {
    Rig r;   // VCS0 and VCS2: logical 0 and 1, only VCS0 reaches an SFC
    CHECK(r.reset->sfc_bit(IclEngine::Vcs0, &bit) && bit == 1u << 17);
    CHECK(!r.reset->sfc_bit(IclEngine::Vcs2, &bit));
    CHECK(r.reset->sfc_bit(IclEngine::Vecs0, &bit) && bit == 1u << 17);
    CHECK(!r.reset->sfc_bit(IclEngine::Rcs0, &bit) && !r.reset->sfc_bit(IclEngine::Bcs0, &bit));
  }
  {
    Rig r(1u << 0);   // VCS0 fused off: VCS2 is logical 0 and has the SFC of its pair (17 + 2 / 2)
    CHECK(r.reset->sfc_bit(IclEngine::Vcs2, &bit) && bit == 1u << 18);
  }
}

static void test_engine_reset_order() {
  Rig r;
  CHECK(r.ok);
  r.gt.regs().clear_log();
  const uint64_t before = r.gt.rig.time.total_delay_us();
  CHECK(r.reset->reset_engine(IclEngine::Rcs0) == MemStatus::Ok);
  CHECK(r.gt.regs().wrote_in_order({{kRcs + 0x9C, 0x01000100}, {kRcs + 0xD0, 0x00010001}, {0x941C, 0x2}, {0x941C, 0x2},
                                    {kRcs + 0xD0, 0x00010000}}));
  CHECK(r.engines.gdrst_written == std::vector<uint32_t>({0x2, 0x2}));
  CHECK(r.reset->report().gdrst_writes == 2 && r.reset->report().not_ready == 0 && r.reset->report().stop_timeouts == 0);
  CHECK(r.gt.rig.time.total_delay_us() - before >= IntelIclReset::kSettleUs);
  CHECK((r.gt.regs().peek(kRcs + 0xD0) & 3u) == 0);   // request withdrawn
  // Already ready: no request is written.
  r.gt.regs().poke(kBcs + 0xD0, 0x2);
  r.gt.regs().clear_log();
  CHECK(r.reset->reset_engine(IclEngine::Bcs0) == MemStatus::Ok);
  for (uint64_t v : r.gt.regs().writes_to(kBcs + 0xD0)) CHECK(v == 0x00010000);
}

static void test_engine_reset_timeouts() {
  Rig r;
  r.engines.engine(kRcs).never_idle = true;
  r.engines.engine(kRcs).never_ready = true;
  const uint64_t before = r.gt.rig.time.total_delay_us();
  CHECK(r.reset->reset_engine(IclEngine::Rcs0) == MemStatus::Ok);   // both waits run out and the reset goes on
  CHECK(r.reset->report().stop_timeouts == 1 && r.reset->report().not_ready == (1u << 1));
  CHECK(r.gt.rig.time.total_delay_us() - before >= IntelIclReset::kStopTimeoutUs + IntelIclReset::kReadyTimeoutUs);
  CHECK(r.engines.gdrst_written.size() == 2);
  // Catastrophic error: cleared, no handshake.
  Rig c;
  c.gt.regs().poke(kBcs + 0xD0, 0x4);
  c.gt.regs().clear_log();
  CHECK(c.reset->reset_engine(IclEngine::Bcs0) == MemStatus::Ok && c.reset->report().catastrophic == (1u << 2));
  const auto ctl = c.gt.regs().writes_to(kBcs + 0xD0);
  CHECK(ctl.size() == 2 && ctl[0] == 0x00040004 && ctl[1] == 0x00010000);
  // GDRST never clears: Timeout, the request withdrawn, nothing waits forever.
  Rig g;
  g.engines.gdrst_stuck = 0x2;
  CHECK(g.reset->reset_engine(IclEngine::Rcs0) == MemStatus::Timeout);
  CHECK(g.engines.gdrst_written.size() == 1 && g.gt.regs().writes_to(kRcs + 0xD0).back() == 0x00010000);
  // Jasper Lake's late change: the second write-and-wait still clears.
  Rig j(0, 0x4E71, 0);
  j.engines.gdrst_reads = 5;
  CHECK(j.reset->reset_engine(IclEngine::Vcs0) == MemStatus::Ok && j.engines.gdrst_written.size() == 2);
}

static void test_sfc() {
  {
    Rig r;   // VCS0 uses its SFC: locked, acknowledged, the SFC reset with it
    r.gt.regs().poke(kVcs0 + 0x890, 1);
    r.gt.regs().clear_log();
    CHECK(r.reset->reset_engine(IclEngine::Vcs0) == MemStatus::Ok);
    CHECK(r.engines.gdrst_written == std::vector<uint32_t>({(1u << 5) | (1u << 17), (1u << 5) | (1u << 17)}));
    CHECK(r.gt.regs().wrote_in_order({{kVcs0 + 0x9C, 0x01000100}, {kVcs0 + 0xD0, 0x00010001}, {kVcs0 + 0x88C, 1},
                                      {0x941C, (1u << 5) | (1u << 17)}, {kVcs0 + 0x88C, 0}, {kVcs0 + 0xD0, 0x00010000}}));
    CHECK(r.reset->report().sfc_bits == (1u << 17));
  }
  {
    Rig r;   // not in use: no lock
    CHECK(r.reset->reset_engine(IclEngine::Vcs0) == MemStatus::Ok);
    CHECK(r.gt.regs().writes_to(kVcs0 + 0x88C).empty() && r.engines.gdrst_written[0] == (1u << 5));
  }
  {
    Rig r;   // released while locking: the engine alone, the lock cleared
    r.gt.regs().poke(kVcs0 + 0x890, 1);
    r.engines.engine(kVcs0).sfc_release_on_lock = true;
    CHECK(r.reset->reset_engine(IclEngine::Vcs0) == MemStatus::Ok && r.reset->report().sfc_released);
    CHECK(r.engines.gdrst_written[0] == (1u << 5) && (r.gt.regs().peek(kVcs0 + 0x88C) & 1u) == 0);
  }
  {
    Rig r;   // still in use and no acknowledge: the engine reset fails, nothing reset, lock and request undone
    r.gt.regs().poke(kVcs0 + 0x890, 1);
    r.engines.engine(kVcs0).sfc_no_ack = true;
    const uint64_t before = r.gt.rig.time.total_delay_us();
    CHECK(r.reset->reset_engine(IclEngine::Vcs0) == MemStatus::Timeout);
    CHECK(r.gt.rig.time.total_delay_us() - before >= IntelIclReset::kSfcAckTimeoutUs);
    CHECK(r.engines.gdrst_written.empty() && (r.gt.regs().peek(kVcs0 + 0x88C) & 1u) == 0);
    CHECK(r.gt.regs().writes_to(kVcs0 + 0xD0).back() == 0x00010000);
  }
  {
    Rig r;   // VEBOX: usage / forced lock / acknowledge at 0x2014 / 0x201C / 0x2018
    r.gt.regs().poke(kVecs + 0x2014, 1);
    CHECK(r.reset->reset_engine(IclEngine::Vecs0) == MemStatus::Ok);
    CHECK(r.engines.gdrst_written[0] == ((1u << 13) | (1u << 17)) && r.gt.regs().writes_to(kVecs + 0x201C).size() == 2);
  }
  {
    Rig r;   // VCS2 has no SFC access: its lock registers are never touched
    r.gt.regs().poke(kVcs2 + 0x890, 1);
    CHECK(r.reset->reset_engine(IclEngine::Vcs2) == MemStatus::Ok);
    CHECK(r.gt.regs().writes_to(kVcs2 + 0x88C).empty() && r.engines.gdrst_written[0] == (1u << 7));
  }
}

static void test_full_reset() {
  Rig r;
  r.gt.regs().clear_log();
  CHECK(r.reset->reset_full() == MemStatus::Ok);
  for (uint32_t base : {kRcs, kBcs, kVcs0, kVcs2, kVecs}) {
    CHECK(r.gt.regs().writes_to(base + 0x9C).size() == 1 && r.gt.regs().writes_to(base + 0x9C)[0] == 0x01000100);
    CHECK(r.gt.regs().writes_to(base + 0xD0).size() == 1 && r.gt.regs().writes_to(base + 0xD0)[0] == 0x00010001);
  }
  CHECK(r.engines.gdrst_written == std::vector<uint32_t>({1}));
  CHECK(r.gt.regs().wrote_in_order({{kVecs + 0xD0, 0x00010001}, {0x941C, 1}}));
  // Never clears: Timeout, the engines released and restarted.
  Rig s;
  s.engines.gdrst_stuck = 1;
  CHECK(s.reset->reset_full() == MemStatus::Timeout);
  for (uint32_t base : {kRcs, kBcs, kVcs0, kVcs2, kVecs}) {
    CHECK(s.gt.regs().writes_to(base + 0xD0).back() == 0x00010000 && s.gt.regs().writes_to(base + 0x9C).back() == 0x01000000);
  }
  // Elkhart Lake: only its engines.
  Rig e(0, 0x4571, 1);
  CHECK(e.reset->reset_full() == MemStatus::Ok && e.gt.regs().writes_to(kVcs2 + 0x9C).empty());
}

static void test_failures() {
  Rig r(1u << 2);   // VCS2 fused off
  CHECK(r.reset->reset_engine(IclEngine::Vcs2) == MemStatus::Unsupported);
  r.gt.regs().set_dead(true);
  CHECK(r.reset->reset_engine(IclEngine::Rcs0) == MemStatus::Dead || r.reset->reset_engine(IclEngine::Rcs0) == MemStatus::NoWake);
  CHECK(r.reset->reset_full() != MemStatus::Ok);
  Rig w;
  w.gt.wedge(intel_mem::Domain::Render);
  CHECK(w.reset->reset_engine(IclEngine::Rcs0) == MemStatus::NoWake && w.engines.gdrst_written.empty());
}

// 15.5 step 6: the engine started again, the guilty context's ring repaired, resubmitted with force restore.
static void test_recovery() {
  Rig r;
  for (uint32_t offset : {0x2090u, 0x20D4u, 0x20ECu, 0x20E0u, 0x2580u, 0x7000u}) r.gt.masked(offset);
  for (uint32_t offset : {0xE18Cu}) {
    r.gt.masked(offset);
    r.gt.multicast(offset);
  }
  for (uint32_t offset : {0xB118u, 0xB140u}) r.gt.multicast(offset, true);
  IclFuses f;
  CHECK(read_fuses(r.gt.rig.uncore, &f) == MemStatus::Ok);
  intel_mem::IntelMemMcr mcr(r.gt.rig.uncore, steer_topology(r.topology, f));
  IntelIclWorkarounds wa(r.gt.rig.uncore, mcr, r.device, r.topology);
  std::vector<uint32_t> page(1024, 0);
  r.engines.add(kBcs, &page);
  IclEngineConfig c;
  c.engine = IclEngine::Bcs0;
  c.status_page = ArrayView<uint32_t>(page.data(), page.size());
  c.status_page_ggtt = 0x30000;
  c.clean_status_page = false;
  IntelIclEngine engine(r.gt.rig.uncore, wa, r.device, r.topology, c);
  CHECK(engine.start(false) == MemStatus::Ok);
  std::vector<uint32_t> words(2 * 1024, 0);
  IntelIclContext ctx(r.device);
  IclContextSetup s;
  s.engine = IclEngine::Bcs0;
  s.image = ArrayView<uint32_t>(words.data(), words.size());
  s.image_ggtt = 0x50000;
  s.ring_ggtt = 0x60000;
  s.ring_size = 4096;
  s.pml4 = 0x7000;
  s.software_id = 4;
  CHECK(ctx.create(s) == MemStatus::Ok);
  IclElement e[] = {{&ctx, 0x80, 1}};
  CHECK(engine.submit(e) == MemStatus::Ok);
  r.engines.promote(kBcs);
  intel_mem::ExeclistEvent events[4];
  uint32_t n = 0;
  CHECK(engine.process_csb(events, &n) == MemStatus::Ok);
  // The batch hangs: reset, restart (no MOCS), repair at the next request (0x40), resubmit.
  CHECK(r.reset->reset_engine(IclEngine::Bcs0) == MemStatus::Ok);
  r.engines.reset_pointer(kBcs);
  r.gt.regs().clear_log();
  CHECK(engine.start(true) == MemStatus::Ok && r.gt.regs().writes_to(0xCC00).empty());
  CHECK(ctx.repair(0x40, ConstByteView()) == MemStatus::Ok);
  IclElement again[] = {{&ctx, 0x80, 1}};
  CHECK(engine.submit(again) == MemStatus::Ok && (r.engines.last_load(kBcs).element0 & 4u) != 0);
  CHECK(r.gt.regs().violations().empty());
}

int main() {
  test_domains();
  test_engine_reset_order();
  test_engine_reset_timeouts();
  test_sfc();
  test_full_reset();
  test_failures();
  test_recovery();
  if (g_failed) {
    printf("IntelIclResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelIclResetTest: all passed\n");
  return 0;
}
