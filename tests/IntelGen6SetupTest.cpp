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

// The GT set-up of Gen6SandyBridge.md 7.3 steps 1 to 5 against tests/FakeIntelGen6Gt.hpp: the exact writes and their order, the
// masked-register discipline, the swizzle decision, forcewake held throughout, read-back verification, and the failure paths (a well that
// never wakes, a dead device, a GT FIFO that never drains, registers that do not latch).
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelGen6Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Setup.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

using namespace hardware::intel_gen6;
using namespace hardware::intel_mem;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelGen6Gt;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

IntelMemDevice snb() { return identify(0x8086, 0x0116, 0x03, 0x00, 9).value().device(); }

IntelMemForcewake::Config fw_config() {
  IntelMemForcewake::Config c;
  c.device = snb();
  return c;
}

// One GT, its forcewake and its uncore, ready as after 7.1 (forcewake reset, FIFO cleared).
struct Rig {
  explicit Rig(FakeIntelGen6Gt::Mode mode = FakeIntelGen6Gt::Mode::Follow) : gt(mode), fw(gt.regs, time, fw_config()), uncore(gt.regs, time, fw, snb()) {
    started = fw.reset() == ForcewakeStatus::Ok && uncore.start();
    gt.regs.clear_log();
  }
  FakeIntelGen6Gt gt;
  FakeDriverTime time;
  IntelMemForcewake fw;
  IntelMemUncore uncore;
  bool started = false;
};

// The writes of `offset` in order.
std::vector<uint64_t> writes(Rig& r, uint32_t offset) { return r.gt.regs.writes_to(offset); }

// The writes the steps make, forcewake and FIFO traffic left out.
std::vector<drivertest::RegisterModel::Write> setup_writes(Rig& r) {
  std::vector<drivertest::RegisterModel::Write> out;
  for (const auto& w : r.gt.regs.writes())
    if (w.offset != FakeIntelGen6Gt::kForcewake) out.push_back(w);
  return out;
}

void test_apply_order() {
  Rig r;
  CHECK(r.started);
  r.gt.regs.poke(0x9400, 0x00000100);    // UCGCTL1: a bit the firmware set stays
  r.gt.regs.poke(0x9404, 0xFFFFFFFF);    // UCGCTL2: written whole, the old value is not kept
  r.gt.regs.poke(0x101000, 0x00000040);  // TILECTL
  r.gt.regs.poke(0x14090, 0x1);
  r.gt.regs.poke(0x24000, 0x2);
  r.gt.regs.poke(0x4090, 0x4);
  r.gt.regs.poke(0x145004, 0x00001234);  // MAD_DIMM_C0 and C1 alike: swizzling on
  r.gt.regs.poke(0x145008, 0x55551234);
  SetupReport report;
  CHECK(r.uncore.forcewake().awake() == 0);
  IntelGen6Setup setup(r.uncore);
  CHECK(setup.apply(SetupOptions{}, &report) == MemStatus::Ok);
  CHECK(report.memory_latency_ok && report.sskpd == 12);
  CHECK(report.swizzling() && report.swizzle.x == Swizzle::Bit9_10 && report.swizzle.y == Swizzle::Bit9);
  const std::vector<drivertest::RegisterModel::Write> want = {
      {0x9400, 0x000001A0},                               // step 1
      {0x9404, 0x00001800},
      {0x209C, 0x40004000},                               // step 2
      {0x2520, 0x20002000},
      {0x2084, 0x04000400},
      {0x2090, 0x00220022},
      {0x20D0, 0x02800200},
      {0x2120, 0x00200000},
      {0x209C, 0x00400040},
      {0x20C0, 0x00800080},                               // step 3
      {0x2120, 0x00010000},
      {0x45000, 0x00002000},                              // step 4
      {0x101000, 0x00000041},
      {0x4030, 0x00100010},
      {0x14090, 0x00002301},                              // step 5
      {0x24000, 0x00000102},
      {0x4090, 0x0000041C},
      {0x2520, 0x02000200},
  };
  const auto got = setup_writes(r);
  CHECK(got.size() == want.size());
  for (size_t i = 0; i < want.size() && i < got.size(); ++i) {
    if (got[i].offset != want[i].offset || got[i].value != want[i].value) {
      printf("  write %zu: got %#llx=%#llx want %#llx=%#llx\n", i, (unsigned long long)got[i].offset, (unsigned long long)got[i].value,
             (unsigned long long)want[i].offset, (unsigned long long)want[i].value);
      CHECK(false);
    }
  }
  // Forcewake was taken once for the whole of it (the nested holds reuse the awake well) and is still held for the hold time.
  CHECK(r.gt.wakes() == 1);
  CHECK(writes(r, FakeIntelGen6Gt::kForcewake) == std::vector<uint64_t>{0x00010001});
  // The masked registers hold what the steps meant.
  CHECK(r.gt.latched(0x209C) == 0x4040 && r.gt.latched(0x2520) == 0x2200 && r.gt.latched(0x2090) == 0x22);
  CHECK(r.gt.latched(0x20D0) == 0x0200 && r.gt.latched(0x2120) == 0 && r.gt.latched(0x20C0) == 0x80 && r.gt.latched(0x4030) == 0x10);
  uint32_t mismatches = 0xFFFF;
  CHECK(setup.verify(SetupOptions{}, report, &mismatches) == MemStatus::Ok && mismatches == 0);
  CHECK(r.gt.regs.violations().empty());
}

void test_masked_registers_never_read_modify_write() {
  Rig r;
  // Bits the firmware left in masked registers survive: only the bits meant to change are written.
  r.gt.regs.write(0x2120, 4, 0xFFFFFFFF);   // CACHE_MODE_0 all ones
  r.gt.regs.write(0x209C, 4, 0x80008000);
  r.gt.regs.clear_log();
  IntelGen6Setup setup(r.uncore);
  CHECK(setup.render_workarounds() == MemStatus::Ok);
  CHECK(setup.context_workarounds() == MemStatus::Ok);
  CHECK(r.gt.latched(0x2120) == (0xFFFF & ~0x21u));
  CHECK(r.gt.latched(0x209C) == 0xC040);
  // No masked register was read by the steps.
  for (uint32_t offset : FakeIntelGen6Gt::kMasked) CHECK(r.gt.regs.read_count(offset) == 0);
}

void test_swizzle_off_and_firmware() {
  {  // Unequal DIMMs: no swizzling, DISP_ARB_CTL bit 13 cleared, TILECTL and ARB_MODE left alone.
    Rig r;
    r.gt.regs.poke(0x45000, 0x00002005);
    r.gt.regs.poke(0x145004, 0x00001234);
    r.gt.regs.poke(0x145008, 0x00001235);
    IntelGen6Setup setup(r.uncore);
    SetupReport report;
    CHECK(setup.swizzle(false, &report) == MemStatus::Ok);
    CHECK(!report.swizzling());
    CHECK(writes(r, 0x45000) == std::vector<uint64_t>{0x5});
    CHECK(writes(r, 0x101000).empty() && writes(r, 0x4030).empty());
  }
  {  // Firmware kept: DISP_ARB_CTL decides, MAD_DIMM not read, nothing written to it.
    Rig r;
    r.gt.regs.poke(0x45000, 0x00002000);
    IntelGen6Setup setup(r.uncore);
    SetupReport report;
    CHECK(setup.swizzle(true, &report) == MemStatus::Ok && report.swizzling());
    CHECK(r.gt.regs.read_count(0x145004) == 0 && writes(r, 0x45000).empty());
    CHECK(writes(r, 0x101000) == std::vector<uint64_t>{0x1} && writes(r, 0x4030) == std::vector<uint64_t>{0x00100010});
    // And verify checks the enables only when swizzling is on.
    uint32_t m = 0;
    SetupOptions o;
    o.per_process_gtt = false;
    CHECK(setup.verify(o, report, &m) == MemStatus::Ok);
    CHECK((m & (kVerifyArbMode | kVerifyTilectl | kVerifyDispArbCtl)) == 0);
    CHECK((m & (kVerifyGacEco | kVerifyGabCtl | kVerifyGamEcochk)) == 0);   // not asked for
  }
  {  // The CPU-side transform of 9.6.
    CHECK(swizzle_offset(Swizzle::None, 0x240) == 0x240);
    CHECK(swizzle_offset(Swizzle::Bit9, 0x200) == 0x240);
    CHECK(swizzle_offset(Swizzle::Bit9, 0x240) == 0x200);
    CHECK(swizzle_offset(Swizzle::Bit9_10, 0x200) == 0x240);
    CHECK(swizzle_offset(Swizzle::Bit9_10, 0x400) == 0x440);
    CHECK(swizzle_offset(Swizzle::Bit9_10, 0x600) == 0x600);
    // An involution for every offset of a 4 KiB tile.
    for (uint64_t o = 0; o < 4096; ++o) {
      CHECK(swizzle_offset(Swizzle::Bit9_10, swizzle_offset(Swizzle::Bit9_10, o)) == o);
      CHECK((swizzle_offset(Swizzle::Bit9, o) ^ o) == (((o >> 9) & 1u) << 6));
    }
  }
}

void test_ppgtt_off() {
  Rig r;
  IntelGen6Setup setup(r.uncore);
  SetupOptions o;
  o.per_process_gtt = false;
  SetupReport report;
  CHECK(setup.apply(o, &report) == MemStatus::Ok);
  CHECK(writes(r, 0x14090).empty() && writes(r, 0x24000).empty() && writes(r, 0x4090).empty());
  CHECK(writes(r, 0x2520) == std::vector<uint64_t>{0x20002000});
}

void test_memory_latency_mismatch() {
  Rig r;
  r.gt.regs.poke(0x145D10, 0x0000040D);   // WM0 13
  IntelGen6Setup setup(r.uncore);
  SetupReport report;
  CHECK(setup.clock_gating(&report) == MemStatus::Ok);
  CHECK(!report.memory_latency_ok && report.sskpd == 0x40D);
}

void test_verify_finds_unlatched_bits() {
  Rig r;
  r.gt.stuck_low(0x2520, 1u << 13);       // GFX_MODE explicit TLB invalidation does not stick
  r.gt.stuck_low(0x9400, 1u << 7);        // UCGCTL1 CS gating disable does not stick
  r.gt.stuck_low(0x24000, 1u << 8);
  IntelGen6Setup setup(r.uncore);
  SetupReport report;
  CHECK(setup.apply(SetupOptions{}, &report) == MemStatus::Ok);
  uint32_t m = 0;
  CHECK(setup.verify(SetupOptions{}, report, &m) == MemStatus::Ok);
  CHECK(m == (kVerifyGfxMode | kVerifyUcgctl1 | kVerifyGabCtl));
  CHECK(setup.verify(SetupOptions{}, report, nullptr) == MemStatus::BadArgument);
}

void test_failures() {
  {  // The well never wakes: nothing is written, NoWake.
    Rig r(FakeIntelGen6Gt::Mode::Never);
    IntelGen6Setup setup(r.uncore);
    SetupReport report;
    CHECK(setup.apply(SetupOptions{}, &report) == MemStatus::NoWake);
    CHECK(setup_writes(r).empty());
    uint32_t m = 0;
    CHECK(setup.verify(SetupOptions{}, report, &m) == MemStatus::NoWake);
    CHECK(setup.render_workarounds() == MemStatus::NoWake && setup.per_process_gtt() == MemStatus::NoWake);
    CHECK(setup.context_workarounds() == MemStatus::NoWake && setup.swizzle(false, &report) == MemStatus::NoWake);
  }
  {  // A dead device (all-ones): the first read says so.
    Rig r;
    r.gt.regs.set_dead(true);
    IntelGen6Setup setup(r.uncore);
    SetupReport report;
    const MemStatus st = setup.apply(SetupOptions{}, &report);
    CHECK(st == MemStatus::Dead || st == MemStatus::NoWake);
  }
  {  // The GT FIFO never drains: the first FIFO-gated write fails, the set-up stops there.
    Rig r;
    r.gt.fifo_free = 3;
    IntelGen6Setup setup(r.uncore);
    SetupReport report;
    CHECK(setup.apply(SetupOptions{}, &report) == MemStatus::NoWake);
    const auto got = setup_writes(r);
    CHECK(got.size() == 1 && got[0].offset == 0x9400);   // the write is made anyway and reported unconfirmed
  }
  {  // UCGCTL1 reads all-ones: Dead before any write.
    Rig r;
    r.gt.regs.poke(0x9400, 0xFFFFFFFF);
    IntelGen6Setup setup(r.uncore);
    CHECK(setup.clock_gating(nullptr) == MemStatus::Dead);
    CHECK(setup_writes(r).empty());
  }
  {  // A failure partway: MCH_SSKPD dead after the clock gating writes.
    Rig r;
    r.gt.regs.poke(0x145D10, 0xFFFFFFFF);
    IntelGen6Setup setup(r.uncore);
    SetupReport report;
    CHECK(setup.apply(SetupOptions{}, &report) == MemStatus::Dead);
    CHECK(setup_writes(r).size() == 2 && writes(r, 0x209C).empty());
  }
}

void test_context_workaround_commands() {
  uint32_t space[16] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 16));
  CHECK(emit_context_workarounds(w) == MemStatus::Ok);
  const uint32_t want[6] = {0, 0x11000003, 0x20C0, 0x00800080, 0x2120, 0x00010000};
  CHECK(w.count() == 6);
  for (uint32_t i = 0; i < 6; ++i) CHECK(space[i] == want[i]);
  // Every writer too small by any amount: NoSpace, nothing written.
  for (uint32_t size = 0; size < kContextWorkaroundDwords; ++size) {
    uint32_t small[8] = {0xAAAAAAAA, 0xAAAAAAAA, 0xAAAAAAAA, 0xAAAAAAAA, 0xAAAAAAAA, 0xAAAAAAAA, 0xAAAAAAAA, 0xAAAAAAAA};
    IntelMemCommandWriter s(ArrayView<uint32_t>(small, size));
    CHECK(emit_context_workarounds(s) == MemStatus::NoSpace && s.count() == 0);
    for (uint32_t v : small) CHECK(v == 0xAAAAAAAA);
  }
}

void test_threads() {
  // Two threads run the set-up steps on one uncore at once (each step holds the well itself); every step succeeds and the GT ends
  // in the state of one full set-up.
  Rig r;
  IntelGen6Setup a(r.uncore), b(r.uncore);
  auto run = [](IntelGen6Setup* s) {
    for (int i = 0; i < 50; ++i) {
      SetupReport report;
      CHECK(s->apply(SetupOptions{}, &report) == MemStatus::Ok);
    }
  };
  std::thread t1(run, &a), t2(run, &b);
  t1.join();
  t2.join();
  uint32_t m = 1;
  SetupReport report;
  CHECK(a.swizzle(false, &report) == MemStatus::Ok);
  CHECK(a.verify(SetupOptions{}, report, &m) == MemStatus::Ok && m == 0);
}

}  // namespace

int main() {
  test_apply_order();
  test_masked_registers_never_read_modify_write();
  test_swizzle_off_and_firmware();
  test_ppgtt_off();
  test_memory_latency_mismatch();
  test_verify_finds_unlatched_bits();
  test_failures();
  test_context_workaround_commands();
  test_threads();
  if (g_failed) {
    printf("IntelGen6SetupTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen6SetupTest: all passed\n");
  return 0;
}
