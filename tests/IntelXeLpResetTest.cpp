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

// The reset of docs/Hardware/Intel/Gen12XeLP.md 15.4 (M4) and the fault registers of 5.3, against the GT model. The model's reset
// behaviour (each a reading of 15.4): RESET_CTL answers a request with bit 1 (ready) unless the test says otherwise; GDRST clears the
// written bits at once unless the test holds them; a forced lock is acknowledged at once unless the test says otherwise.
#include <stdio.h>
#include <vector>
#include "FakeIntelXeLpGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpReset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

using namespace hardware::intel_xelp;
using hardware::intel_mem::EngineClass;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::Platform;

static int g_failed = 0;
#define CHECK(cond)                                                             \
  do {                                                                          \
    if (!(cond)) {                                                              \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                               \
    }                                                                           \
  } while (0)

static constexpr uint32_t kRender = 0x2000, kBlitter = 0x22000, kVcs0 = 0x1c0000, kVcs2 = 0x1d0000, kVecs0 = 0x1c8000;
static constexpr uint32_t kGdrst = 0x941c;
static const XeLpEngine kRcs{EngineClass::Render, 0, kRender};
static const XeLpEngine kBcs{EngineClass::Copy, 0, kBlitter};
static const XeLpEngine kVcs0Engine{EngineClass::Video, 0, kVcs0};
static const XeLpEngine kVcs2Engine{EngineClass::Video, 2, kVcs2};
static const XeLpEngine kVecsEngine{EngineClass::VideoEnhance, 0, kVecs0};
static const XeLpEngine kAll[] = {kRcs, kBcs, kVcs0Engine, kVcs2Engine, kVecsEngine};

static XeLpTopology topology() {
  XeLpTopology t;
  t.slice_mask = 1, t.dss_mask = 0x3f, t.eus_per_dss = 16, t.eu_mask = 0xFFFF, t.l3_bank_pairs = 0xF;
  t.video = 0x5, t.video_enhance = 1, t.video_sfc = 0x5, t.video_enhance_sfc = 1;
  return t;
}

struct ResetGt {
  drivertest::FakeIntelXeLpGt gt{Platform::TigerLake};
  bool ready = true;            // RESET_CTL answers with ready
  bool catastrophic = false;    // RESET_CTL reports a catastrophic error instead
  bool ack = true;              // forced locks are acknowledged
  uint32_t gdrst_holds = 0;     // GDRST writes whose bits stay set (from the first)
  uint32_t gdrst_seen = 0;

  ResetGt() {
    for (const XeLpEngine& e : kAll) {
      gt.regs.define(e.base + 0x9c).reset_value(0x200);   // idle: the stop is quick
      const uint32_t ctl = e.base + 0xd0;
      gt.regs.define(ctl).on_write([this, ctl](uint64_t v) {
        if (v == 0x00010001u) gt.regs.poke(ctl, catastrophic ? 0x4u : ready ? 0x3u : 0x1u);
        if (v == 0x00040004u) gt.regs.poke(ctl, gt.regs.peek(ctl) & ~0x4u);
        if (v == 0x00010000u) gt.regs.poke(ctl, 0);
      });
      gt.plain(e.base + 0xb0, 0);
    }
    for (uint32_t m : {0x8000u, 0x8004u, 0x800cu, 0x8010u, 0x80c0u}) gt.plain(m, 0);
    gt.regs.define(kGdrst).on_write([this](uint64_t v) {
      ++gdrst_seen;
      if (gdrst_seen > gdrst_holds) gt.regs.poke(kGdrst, 0);
      else gt.regs.poke(kGdrst, v);
    });
    // SFC locks of both decode boxes and the enhancement box.
    for (uint32_t base : {kVcs0, kVcs2}) {
      gt.plain(base + 0x890, 0);
      gt.plain(base + 0x2914, 0);
      gt.regs.define(base + 0x88c).on_write([this, base](uint64_t v) {
        if ((v & 1u) && ack) gt.regs.poke(base + 0x890, gt.regs.peek(base + 0x890) | 2u);
      });
    }
    gt.plain(kVecs0 + 0x2014, 0);
    gt.plain(kVecs0 + 0x2018, 0);
    gt.regs.define(kVecs0 + 0x201c).on_write([this](uint64_t v) {
      if ((v & 1u) && ack) gt.regs.poke(kVecs0 + 0x2018, 1);
      if ((v & 1u) == 0) gt.regs.poke(kVecs0 + 0x2018, 0);
    });
  }
  hardware::intel_mem::IntelMemUncore& uncore() { return gt.rig.uncore; }
  std::vector<uint64_t> gdrst() const { return gt.regs.writes_to(kGdrst); }
};

static void test_domains() {
  CHECK(reset_domain(kRcs) == 0x2 && reset_domain(kBcs) == 0x4);
  CHECK(reset_domain(kVcs0Engine) == (1u << 5) && reset_domain(kVcs2Engine) == (1u << 7));
  CHECK(reset_domain(kVecsEngine) == (1u << 13));
  CHECK(reset_domain(XeLpEngine{EngineClass::Compute, 0, 0x1a000}) == 0);
}

static void test_engine_reset() {
  // Render: the stop, RESET_CTL request, GDRST twice, settle, release.
  {
    ResetGt r;
    uint32_t preempt = 0;
    XeLpResetReport report;
    const uint64_t before = r.gt.rig.time.total_delay_us();
    CHECK(reset_engine(r.uncore(), topology(), kRcs, ArrayView<uint32_t>(&preempt, 1), &report) == MemStatus::Ok);
    CHECK(preempt == 1);
    CHECK(r.gt.regs.wrote_in_order({{kRender + 0x9c, 0x01000100},
                                    {kRender + 0x29c, 0x04000400},
                                    {kRender + 0xd0, 0x00010001},
                                    {kGdrst, 0x2},
                                    {kGdrst, 0x2},
                                    {kRender + 0xd0, 0x00010000}}));
    CHECK(r.gdrst().size() == 2 && report.gdrst_writes == 2 && report.gdrst_value == 0x2 && report.sfc_bits == 0);
    CHECK(r.gt.rig.time.total_delay_us() - before >= kGdrstSettleUs);
  }
  // Not ready within 700 us: Timeout, no GDRST, the request released.
  {
    ResetGt r;
    r.ready = false;
    XeLpResetReport report;
    const uint64_t before = r.gt.rig.time.total_delay_us();
    CHECK(reset_engine(r.uncore(), topology(), kBcs, ArrayView<uint32_t>(), &report) == MemStatus::Timeout);
    CHECK(r.gt.rig.time.total_delay_us() - before >= 700);
    CHECK(r.gdrst().empty() && report.not_ready == 0x4);
    CHECK(r.gt.regs.writes_to(kBlitter + 0xd0).back() == 0x00010000u);
  }
  // Catastrophic error: cleared (0x00040004), then the reset.
  {
    ResetGt r;
    r.catastrophic = true;
    XeLpResetReport report;
    CHECK(reset_engine(r.uncore(), topology(), kRcs, ArrayView<uint32_t>(), &report) == MemStatus::Ok);
    CHECK(r.gt.regs.wrote_in_order({{kRender + 0xd0, 0x00010001}, {kRender + 0xd0, 0x00040004}, {kGdrst, 0x2}}));
    CHECK(report.catastrophic == 0x2);
  }
  // GDRST never clears: one write, Timeout after 2 ms; the request still released.
  {
    ResetGt r;
    r.gdrst_holds = 100;
    const uint64_t before = r.gt.rig.time.total_delay_us();
    CHECK(reset_engine(r.uncore(), topology(), kRcs, ArrayView<uint32_t>(), nullptr) == MemStatus::Timeout);
    CHECK(r.gdrst().size() == 1 && r.gt.rig.time.total_delay_us() - before >= 2'000);
    CHECK(r.gt.regs.writes_to(kRender + 0xd0).back() == 0x00010000u);
  }
  // The second write-and-poll fails.
  {
    ResetGt r;
    r.gdrst_holds = 0;
    r.gt.regs.define(kGdrst).on_write([&r](uint64_t v) {
      ++r.gdrst_seen;
      r.gt.regs.poke(kGdrst, r.gdrst_seen == 1 ? 0 : v);
    });
    CHECK(reset_engine(r.uncore(), topology(), kRcs, ArrayView<uint32_t>(), nullptr) == MemStatus::Timeout);
    CHECK(r.gdrst().size() == 2);
  }
  // An engine the part does not have, or the topology fused off.
  {
    ResetGt r;
    XeLpTopology t = topology();
    t.video = 0x1;
    CHECK(reset_engine(r.uncore(), t, kVcs2Engine, ArrayView<uint32_t>(), nullptr) == MemStatus::BadArgument);
    CHECK(reset_engine(r.uncore(), topology(), XeLpEngine{EngineClass::Video, 1, 0x1c4000}, ArrayView<uint32_t>(), nullptr) ==
          MemStatus::BadArgument);
    CHECK(r.gdrst().empty());
  }
  // A dead GT.
  {
    ResetGt r;
    r.gt.regs.set_dead(true);
    CHECK(reset_engine(r.uncore(), topology(), kRcs, ArrayView<uint32_t>(), nullptr) != MemStatus::Ok);
  }
}

static void test_sfc() {
  // VCS0's MFX uses the SFC: forced lock, acknowledged, still in use: SFC 0 reset with it; the lock cleared afterwards.
  {
    ResetGt r;
    r.gt.regs.poke(kVcs0 + 0x890, 1);
    XeLpResetReport report;
    CHECK(reset_engine(r.uncore(), topology(), kVcs0Engine, ArrayView<uint32_t>(), &report) == MemStatus::Ok);
    CHECK(r.gt.regs.wrote_in_order({{kVcs0 + 0xd0, 0x00010001}, {kVcs0 + 0x88c, 1}, {kGdrst, (1u << 5) | (1u << 17)}, {kVcs0 + 0x88c, 0},
                                    {kVcs0 + 0xd0, 0x00010000}}));
    CHECK(report.sfc_bits == (1u << 17));
  }
  // Not acknowledged: the box alone.
  {
    ResetGt r;
    r.ack = false;
    r.gt.regs.poke(kVcs0 + 0x890, 1);
    const uint64_t before = r.gt.rig.time.total_delay_us();
    CHECK(reset_engine(r.uncore(), topology(), kVcs0Engine, ArrayView<uint32_t>(), nullptr) == MemStatus::Ok);
    CHECK(r.gdrst().size() == 2 && r.gdrst()[0] == (1u << 5));
    CHECK(r.gt.rig.time.total_delay_us() - before >= 1'000);
    CHECK(r.gt.regs.writes_to(kVcs0 + 0x88c).back() == 0);
  }
  // Acknowledged but released meanwhile: the box alone.
  {
    ResetGt r;
    r.gt.regs.poke(kVcs0 + 0x890, 1);
    r.gt.regs.define(kVcs0 + 0x88c).on_write([&r](uint64_t v) {
      if (v & 1u) r.gt.regs.poke(kVcs0 + 0x890, 2);   // ack, no longer in use
    });
    CHECK(reset_engine(r.uncore(), topology(), kVcs0Engine, ArrayView<uint32_t>(), nullptr) == MemStatus::Ok);
    CHECK(r.gdrst()[0] == (1u << 5));
  }
  // Wa_14010733141: the HCP holds the SFC: the lock through VECS0, SFC 0 reset.
  {
    ResetGt r;
    r.gt.regs.poke(kVcs0 + 0x2914, 1);
    r.gt.regs.poke(kVecs0 + 0x2014, 1);
    XeLpResetReport report;
    CHECK(reset_engine(r.uncore(), topology(), kVcs0Engine, ArrayView<uint32_t>(), &report) == MemStatus::Ok);
    CHECK(r.gt.regs.wrote_in_order({{kVecs0 + 0x201c, 1}, {kGdrst, (1u << 5) | (1u << 17)}, {kVecs0 + 0x201c, 0}}));
    CHECK(r.gt.regs.writes_to(kVcs0 + 0x88c).empty());
  }
  // ... acknowledged, but the enhancement box no longer holds the SFC: the box alone, the lock still cleared.
  {
    ResetGt r;
    r.gt.regs.poke(kVcs0 + 0x2914, 1);
    CHECK(reset_engine(r.uncore(), topology(), kVcs0Engine, ArrayView<uint32_t>(), nullptr) == MemStatus::Ok);
    CHECK(r.gdrst()[0] == (1u << 5));
    CHECK(r.gt.regs.writes_to(kVecs0 + 0x201c).back() == 0);
  }
  // ... not acknowledged: the box alone.
  {
    ResetGt r;
    r.ack = false;
    r.gt.regs.poke(kVcs0 + 0x2914, 1);
    CHECK(reset_engine(r.uncore(), topology(), kVcs0Engine, ArrayView<uint32_t>(), nullptr) == MemStatus::Ok);
    CHECK(r.gdrst()[0] == (1u << 5));
  }
  // VCS2's pair would be VECS1, which these parts do not have: no lock, the box alone.
  {
    ResetGt r;
    r.gt.regs.poke(kVcs2 + 0x2914, 1);
    CHECK(reset_engine(r.uncore(), topology(), kVcs2Engine, ArrayView<uint32_t>(), nullptr) == MemStatus::Ok);
    CHECK(r.gdrst()[0] == (1u << 7) && r.gt.regs.writes_to(kVecs0 + 0x201c).empty());
  }
  // VCS2 with its MFX on the SFC: SFC 1.
  {
    ResetGt r;
    r.gt.regs.poke(kVcs2 + 0x890, 1);
    CHECK(reset_engine(r.uncore(), topology(), kVcs2Engine, ArrayView<uint32_t>(), nullptr) == MemStatus::Ok);
    CHECK(r.gdrst()[0] == ((1u << 7) | (1u << 18)));
  }
  // A box without SFC access: the SFC registers are not touched.
  {
    ResetGt r;
    XeLpTopology t = topology();
    t.video_sfc = 0x1;
    r.gt.regs.poke(kVcs2 + 0x890, 1);
    CHECK(reset_engine(r.uncore(), t, kVcs2Engine, ArrayView<uint32_t>(), nullptr) == MemStatus::Ok);
    CHECK(r.gdrst()[0] == (1u << 7) && r.gt.regs.read_count(kVcs2 + 0x890) == 0);
  }
  // VECS0 using the SFC: lock, SFC 0 (with or without the acknowledgement, as 15.4 says).
  for (bool ack : {true, false}) {
    ResetGt r;
    r.ack = ack;
    r.gt.regs.poke(kVecs0 + 0x2014, 1);
    CHECK(reset_engine(r.uncore(), topology(), kVecsEngine, ArrayView<uint32_t>(), nullptr) == MemStatus::Ok);
    CHECK(r.gdrst()[0] == ((1u << 13) | (1u << 17)));
    CHECK(r.gt.regs.writes_to(kVecs0 + 0x201c).size() == 2 && r.gt.regs.writes_to(kVecs0 + 0x201c).back() == 0);
  }
  // VECS0 not using it.
  {
    ResetGt r;
    CHECK(reset_engine(r.uncore(), topology(), kVecsEngine, ArrayView<uint32_t>(), nullptr) == MemStatus::Ok);
    CHECK(r.gdrst()[0] == (1u << 13) && r.gt.regs.writes_to(kVecs0 + 0x201c).empty());
  }
  // A dead SFC register.
  {
    ResetGt r;
    r.gt.regs.poke(kVcs0 + 0x890, 0xFFFFFFFFu);
    CHECK(reset_engine(r.uncore(), topology(), kVcs0Engine, ArrayView<uint32_t>(), nullptr) == MemStatus::Dead);
    CHECK(r.gdrst().empty() && r.gt.regs.writes_to(kVcs0 + 0xd0).back() == 0x00010000u);
  }
}

static void test_full_reset() {
  const ArrayView<const XeLpEngine> all(kAll, 5);
  // Every engine stopped and requested, GDRST bit 0 twice, every request released.
  {
    ResetGt r;
    XeLpResetReport report;
    CHECK(reset_full(r.uncore(), all, false, &report) == MemStatus::Ok);
    CHECK(r.gdrst() == std::vector<uint64_t>({1, 1}));
    CHECK(report.attempts == 1 && report.full_resets == 1);
    for (const XeLpEngine& e : kAll) {
      CHECK(r.gt.regs.wrote_in_order({{e.base + 0x9c, 0x01000100}, {e.base + 0xd0, 0x00010001}, {kGdrst, 1}, {e.base + 0xd0, 0x00010000}}));
    }
  }
  // Engines not ready: the full reset goes on.
  {
    ResetGt r;
    r.ready = false;
    XeLpResetReport report;
    CHECK(reset_full(r.uncore(), all, false, &report) == MemStatus::Ok);
    CHECK(report.not_ready == 0x2 + 0x4 + (1u << 5) + (1u << 7) + (1u << 13));
    CHECK(r.gdrst().size() == 2);
  }
  // The first attempt fails, the second succeeds.
  {
    ResetGt r;
    r.gdrst_holds = 1;
    XeLpResetReport report;
    CHECK(reset_full(r.uncore(), all, false, &report) == MemStatus::Ok);
    CHECK(report.attempts == 2 && r.gdrst().size() == 3);
  }
  // Every attempt fails: 3 attempts, Timeout.
  {
    ResetGt r;
    r.gdrst_holds = 1000;
    XeLpResetReport report;
    CHECK(reset_full(r.uncore(), all, false, &report) == MemStatus::Timeout);
    CHECK(report.attempts == 3 && report.full_resets == 1 && r.gdrst().size() == 3);
  }
  // After a hang: 3 further full resets after 10, 20 and 30 ms.
  {
    ResetGt r;
    r.gdrst_holds = 1000;
    XeLpResetReport report;
    const uint64_t before = r.gt.rig.time.total_delay_us();
    CHECK(reset_full(r.uncore(), all, true, &report) == MemStatus::Timeout);
    CHECK(report.full_resets == 4 && report.attempts == 12);
    CHECK(r.gt.rig.time.total_delay_us() - before >= 60'000 + 12 * 2'000);
  }
  // After a hang, the second full reset succeeds.
  {
    ResetGt r;
    r.gdrst_holds = 3;
    XeLpResetReport report;
    CHECK(reset_full(r.uncore(), all, true, &report) == MemStatus::Ok);
    CHECK(report.full_resets == 2 && report.attempts == 4);
  }
  // Arguments.
  {
    ResetGt r;
    CHECK(reset_full(r.uncore(), ArrayView<const XeLpEngine>(), false, nullptr) == MemStatus::BadArgument);
    const XeLpEngine bad[] = {kRcs, XeLpEngine{EngineClass::Compute, 0, 0x1a000}};
    CHECK(reset_full(r.uncore(), ArrayView<const XeLpEngine>(bad, 2), false, nullptr) == MemStatus::BadArgument);
    CHECK(r.gdrst().empty());
  }
  // Dead: no retries.
  {
    ResetGt r;
    r.gt.regs.set_dead(true);
    XeLpResetReport report;
    CHECK(reset_full(r.uncore(), all, true, &report) != MemStatus::Ok);
    CHECK(report.full_resets <= 1);
  }
}

static void test_recover() {
  const ArrayView<const XeLpEngine> all(kAll, 5);
  // The engine reset works: no escalation.
  {
    ResetGt r;
    XeLpResetReport report;
    CHECK(recover_engine(r.uncore(), topology(), all, kBcs, ArrayView<uint32_t>(), &report) == MemStatus::Ok);
    CHECK(!report.escalated && r.gdrst() == std::vector<uint64_t>({4, 4}));
  }
  // It fails (not ready): the full reset.
  {
    ResetGt r;
    r.ready = false;
    XeLpResetReport report;
    CHECK(recover_engine(r.uncore(), topology(), all, kBcs, ArrayView<uint32_t>(), &report) == MemStatus::Ok);
    CHECK(report.escalated && r.gdrst() == std::vector<uint64_t>({1, 1}));
  }
}

static void test_faults() {
  // 5.3: valid, type 2, source 0x5a, engine 7; address bits 47:12 from DATA0 and DATA1 3:0; GGTT from DATA1 bit 4.
  const uint32_t raw = 1u | (2u << 1) | (0x5au << 3) | (7u << 12);
  XeLpFault f = decode_fault(raw, 0x12345678u, 0x1au);
  CHECK(f.valid && f.type == 2 && f.source == 0x5a && f.engine_id == 7 && f.ggtt);
  CHECK(f.address == ((uint64_t{0xa} << 44) | (uint64_t{0x12345678} << 12)));
  CHECK(!decode_fault(0, 0, 0).valid);
  {
    ResetGt r;
    r.gt.plain(0xcec4, raw);
    r.gt.plain(0xceb8, 0x12345678u);
    r.gt.plain(0xcebc, 0x0au);
    r.gt.plain(kRender + 0xb0, 0x11);
    XeLpFault read;
    CHECK(read_fault(r.uncore(), &read) == MemStatus::Ok && read.valid && !read.ggtt && read.raw == raw);
    const XeLpEngine engines[] = {kRcs, kBcs};
    CHECK(clear_fault(r.uncore(), read, ArrayView<const XeLpEngine>(engines, 2)) == MemStatus::Ok);
    CHECK(r.gt.regs.writes_to(0xcec4) == std::vector<uint64_t>({raw & ~1u}));
    CHECK(r.gt.regs.writes_to(kRender + 0xb0) == std::vector<uint64_t>({0x11}));
    CHECK(r.gt.regs.writes_to(kBlitter + 0xb0).empty());   // (nothing to clear)
  }
  // No fault: the address registers are not read.
  {
    ResetGt r;
    r.gt.plain(0xcec4, 0);
    XeLpFault read;
    CHECK(read_fault(r.uncore(), &read) == MemStatus::Ok && !read.valid && r.gt.regs.read_count(0xceb8) == 0);
  }
  {
    ResetGt r;
    r.gt.plain(0xcec4, 0xFFFFFFFFu);
    XeLpFault read;
    CHECK(read_fault(r.uncore(), &read) == MemStatus::Dead);
    CHECK(read_fault(r.uncore(), nullptr) == MemStatus::BadArgument);
  }
}

int main() {
  test_domains();
  test_engine_reset();
  test_sfc();
  test_full_reset();
  test_recover();
  test_faults();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeLpResetTest: all passed\n");
  return 0;
}
