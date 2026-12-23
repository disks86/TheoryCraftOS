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

// Host test of docs/Hardware/Intel/XeHPG.md 15.1, 15.2, 15.3, 15.5 and 15.6 (IntelXeHpgPower.cpp): RC6 on the host and under the GuC,
// the C-state and residency of both GTs, the frequency limits and current frequency of DG2 and both Meteor Lake GTs, SLPC start-up against
// a GuC double that runs the shared-data protocol (RUNNING in time, late, never, error), the bounds and the efficient-frequency rule, power
// gating per GT, the hardware monitor of DG2 (units, SKU, energy with its wrap, temperatures, voltage, power limit 1, the I1 limit) and
// several threads reading the energy counter at once.
#include <stdio.h>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPower.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::EngineClass;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

XeHpgIdentity dg2() {
  XeHpgIdentity id;
  if (identify(0x56A0, 8, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

XeHpgIdentity mtl(xehpgtest::FakeXeHpgBar0& bar0) {
  bar0.configure_mtl();
  XeHpgIdentity id;
  if (identify(0x7D55, 0, &bar0.regs, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

XeHpgTopology topo(const XeHpgIdentity& id, GtKind gt, uint32_t dss) {
  FuseRegisters f;
  f.vebox_vdbox = gt == GtKind::Media ? 0x00010005 : 0x00030005;
  f.geometry_dss = dss;
  f.compute_dss = dss;
  f.eu_enable = 0xFF;
  f.mirror_fuse3 = id.dg2_class() ? 0xF : 1;
  f.fuse4 = 1u << 4;
  XeHpgTopology t;
  if (decode_topology(id, gt, f, true, &t) != XeHpgStatus::Ok) printf("decode failed\n");
  return t;
}

uint32_t le32(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }
void put32(uint8_t* p, uint32_t v) {
  for (uint32_t i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

// A GuC double that runs the SLPC side of the shared data: on RESET it checks the header and moves global_state to RUNNING after
// `running_after_us` of model time (never when ~0); on the task-state query it writes `freq` into the task state.
struct FakeGuc final : IXeHpgGucPc {
  struct Action {
    uint32_t action;
    std::vector<uint32_t> data;
  };
  FakeGuc(drivertest::FakeDriverTime& time, uint8_t* shared) : time(time), shared(shared) {}
  XeHpgStatus send_action(uint32_t action, ArrayView<const uint32_t> data) override {
    Action a{action, {}};
    for (uint32_t v : data) a.data.push_back(v);
    actions.push_back(a);
    if (refuse) return refuse_with;
    if (action == 0x3003 && !a.data.empty()) {
      const uint32_t event = a.data[0] >> 8, argc = a.data[0] & 0xFF;
      if (argc + 1 != a.data.size()) ++bad_messages;
      if (event == 0) {
        if (le32(shared) != 8192) ++bad_messages;
        put32(shared + 4, 1);   // initializing
        if (running_after_us != ~0ull) time.at(running_after_us, [this] { put32(shared + 4, final_state); });
      } else if (event == 5) {
        put32(shared + 132, freq);
      }
    }
    return XeHpgStatus::Ok;
  }
  // The value set for an SLPC parameter by the n-th PARAMETER_SET for it (-1: none).
  int64_t parameter(uint32_t id) const {
    int64_t value = -1;
    for (const Action& a : actions) {
      if (a.action == 0x3003 && a.data.size() == 3 && (a.data[0] >> 8) == 6 && a.data[1] == id) value = a.data[2];
    }
    return value;
  }
  drivertest::FakeDriverTime& time;
  uint8_t* shared;
  std::vector<Action> actions;
  uint64_t running_after_us = 2'000;
  uint32_t final_state = 3;
  uint32_t freq = 0;
  bool refuse = false;
  XeHpgStatus refuse_with = XeHpgStatus::Invalid;
  uint32_t bad_messages = 0;
};

void test_rc6() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  const XeHpgIdentity d = dg2();
  const XeHpgTopology t = topo(d, GtKind::Primary, 0xFFFFFFFF);
  xehpgtest::GtRig rig(bar0, time, d, false, steer_topology(t, true));
  bar0.regs.clear_log();
  CHECK(rc6_enable_host(rig.uncore) == XeHpgStatus::Ok);
  CHECK(bar0.regs.wrote_in_order({{0xa0ac, 0x3b9aca}, {0xa090, (1u << 31) | (1u << 28) | (1u << 18)}}));
  CHECK(rig.forcewake.users(hardware::intel_mem::Domain::Gt) == 0);   // given back
  bar0.regs.clear_log();
  CHECK(rc6_disable_host(rig.uncore) == XeHpgStatus::Ok);
  CHECK(bar0.regs.wrote_in_order({{0xa090, 0}, {0xa094, 0}}));
  {
    // The render well never wakes (a cold start, the hold takes every well of the GT): nothing reaches the RC registers.
    drivertest::FakeDriverTime cold_time;
    xehpgtest::FakeXeHpgBar0 cold(cold_time);
    cold.configure_dg2_g10();
    cold.deaf.insert(0xd84);
    xehpgtest::GtRig deaf(cold, cold_time, d, false, steer_topology(t, true));
    CHECK(rc6_enable_host(deaf.uncore) == XeHpgStatus::NoWake);
    CHECK(rc6_disable_host(deaf.uncore) == XeHpgStatus::NoWake);
    CHECK(cold.regs.writes_to(0xa090).empty() && cold.regs.writes_to(0xa0ac).empty());
  }
  // The GuC path: one action, no register.
  uint8_t shared[64] = {};
  FakeGuc guc(time, shared);
  bar0.regs.clear_log();
  CHECK(rc6_hand_to_guc(guc, true) == XeHpgStatus::Ok);
  CHECK(guc.actions.size() == 1 && guc.actions[0].action == 0x3004 && guc.actions[0].data == std::vector<uint32_t>{1});
  CHECK(rc6_hand_to_guc(guc, false) == XeHpgStatus::Ok && guc.actions[1].data == std::vector<uint32_t>{0});
  CHECK(bar0.regs.write_count() == 0);
  guc.refuse = true;
  CHECK(rc6_hand_to_guc(guc, true) == XeHpgStatus::Invalid);

  // C-state: DG2 GT_CORE_STATUS bits 2:0.
  GtCState state = GtCState::Other;
  uint32_t raw = 0;
  bar0.regs.poke(0x138060, 0xF8 | 3);
  CHECK(gt_c_state(d, rig.uncore, &state, &raw) == XeHpgStatus::Ok && state == GtCState::C6 && raw == 3);
  bar0.regs.poke(0x138060, 0);
  CHECK(gt_c_state(d, rig.uncore, &state) == XeHpgStatus::Ok && state == GtCState::C0);
  bar0.regs.poke(0x138060, 2);
  CHECK(gt_c_state(d, rig.uncore, &state) == XeHpgStatus::Ok && state == GtCState::Other);
  // Residency through IntelMemRc6: 1.28 us units, the wrap accumulated.
  hardware::intel_mem::Rc6Config rc;
  hardware::intel_mem::IntelMemRc6 rc6(rig.uncore, nullptr, rc);
  uint64_t ns = 0;
  bar0.regs.poke(0x138108, 0xFFFFFF00u);
  CHECK(rc6.residency_ns(residency_counter(GtKind::Primary), &ns) == hardware::intel_mem::MemStatus::Ok && ns == 0);
  bar0.regs.poke(0x138108, 0x100u);
  CHECK(rc6.residency_ns(residency_counter(GtKind::Primary), &ns) == hardware::intel_mem::MemStatus::Ok && ns == 0x200u * 1280u);

  // Meteor Lake: MTL_MIRROR_TARGET_WP1 of each GT (the media GT's at +0x380000); the media C6 counter at its plain offset.
  drivertest::FakeDriverTime mtime;
  xehpgtest::FakeXeHpgBar0 mbar(mtime);
  const XeHpgIdentity m = mtl(mbar);
  xehpgtest::GtRig primary(mbar, mtime, m, false, steer_topology(topo(m, GtKind::Primary, 0xFF), true));
  xehpgtest::GtRig media(mbar, mtime, m, true, {}, {0x05, 0x01});
  mbar.regs.poke(0xc60, 3u << 9);
  mbar.regs.poke(xehpgtest::kMedia + 0xc60, 0);
  CHECK(gt_c_state(m, primary.uncore, &state) == XeHpgStatus::Ok && state == GtCState::C6);
  CHECK(gt_c_state(m, media.uncore, &state) == XeHpgStatus::Ok && state == GtCState::C0);
  hardware::intel_mem::IntelMemRc6 mc6(media.uncore, nullptr, rc);
  mbar.regs.poke(0x138048, 10);
  CHECK(mc6.residency_ns(residency_counter(GtKind::Media), &ns) == hardware::intel_mem::MemStatus::Ok);
  mbar.regs.poke(0x138048, 20);
  CHECK(mc6.residency_ns(residency_counter(GtKind::Media), &ns) == hardware::intel_mem::MemStatus::Ok && ns == 10u * 1280u);
  CHECK(mbar.regs.read_count(xehpgtest::kMedia + 0x138048) == 0);
  mbar.regs.set_dead(true);
  CHECK(gt_c_state(m, primary.uncore, &state) != XeHpgStatus::Ok);
  CHECK(gt_c_state(XeHpgIdentity{}, primary.uncore, &state) == XeHpgStatus::BadArgument);
}

void test_frequency() {
  CHECK(ratio_third_mhz(3) == 50 && ratio_third_mhz(1) == 17 && ratio_third_mhz(135) == 2250 && ratio_50_mhz(44) == 2200);
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  const XeHpgIdentity d = dg2();
  xehpgtest::GtRig rig(bar0, time, d, false, steer_topology(topo(d, GtKind::Primary, 0xFFFFFFFF), true));
  bar0.regs.poke(0x145998, (6u << 16) | (0x10u << 8) | 0x2c);
  bar0.regs.poke(0x145ef0, (0x2au << 16) | (0x14u << 8));
  FrequencyLimits f;
  CHECK(read_frequency_limits(d, rig.uncore, GtKind::Primary, &f) == XeHpgStatus::Ok);
  CHECK(f.rp0_mhz == 2200 && f.rp1_mhz == 800 && f.rpn_mhz == 300 && f.rpe_mhz == 1000 && f.rpa_mhz == 2100);
  CHECK(read_frequency_limits(d, rig.uncore, GtKind::Media, &f) == XeHpgStatus::Unsupported);
  bar0.regs.poke(0x145998, (0x30u << 16) | 0x2c);   // RPn above RP0
  CHECK(read_frequency_limits(d, rig.uncore, GtKind::Primary, &f) == XeHpgStatus::Invalid && f.rp0_mhz == 0);
  bar0.regs.poke(0x145998, 0xFFFFFFFFu);
  CHECK(read_frequency_limits(d, rig.uncore, GtKind::Primary, &f) == XeHpgStatus::Dead);
  uint32_t mhz = 0;
  bar0.regs.poke(0x1381b4, (135u << 11) | 400);
  CHECK(current_frequency_mhz(d, rig.uncore, &mhz) == XeHpgStatus::Ok && mhz == 2250);

  drivertest::FakeDriverTime mtime;
  xehpgtest::FakeXeHpgBar0 mbar(mtime);
  const XeHpgIdentity m = mtl(mbar);
  xehpgtest::GtRig primary(mbar, mtime, m, false, steer_topology(topo(m, GtKind::Primary, 0xFF), true));
  xehpgtest::GtRig media(mbar, mtime, m, true, {}, {0x05, 0x01});
  mbar.regs.poke(0x138000, (42u << 16) | 135);
  mbar.regs.poke(0x13800c, 60);
  mbar.regs.poke(0x138008, 120);
  mbar.regs.poke(0x138020, (30u << 16) | 75);
  mbar.regs.poke(0x13802c, 45);
  mbar.regs.poke(0x138028, 66);
  CHECK(read_frequency_limits(m, primary.uncore, GtKind::Primary, &f) == XeHpgStatus::Ok);
  CHECK(f.rp0_mhz == 2250 && f.rpn_mhz == 700 && f.rpe_mhz == 1000 && f.rpa_mhz == 2000 && f.rp1_mhz == 0);
  CHECK(read_frequency_limits(m, media.uncore, GtKind::Media, &f) == XeHpgStatus::Ok);
  CHECK(f.rp0_mhz == 1250 && f.rpn_mhz == 500 && f.rpe_mhz == 750 && f.rpa_mhz == 1100);
  CHECK(mbar.regs.read_count(xehpgtest::kMedia + 0x138020) == 0);   // the 0x138xxx registers are not GT-relative
  mbar.regs.poke(0xc60, (3u << 9) | 90);
  mbar.regs.poke(xehpgtest::kMedia + 0xc60, 30);
  CHECK(current_frequency_mhz(m, primary.uncore, &mhz) == XeHpgStatus::Ok && mhz == 1500);
  CHECK(current_frequency_mhz(m, media.uncore, &mhz) == XeHpgStatus::Ok && mhz == 500);
  CHECK(current_frequency_mhz(XeHpgIdentity{}, media.uncore, &mhz) == XeHpgStatus::BadArgument);
}

struct SlpcRig {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0{time};
  XeHpgIdentity id = dg2();
  std::unique_ptr<xehpgtest::GtRig> gt;
  alignas(64) uint8_t shared[8192];
  FakeGuc guc{time, shared};
  FrequencyLimits limits{2200, 800, 300, 1000, 2100};
  std::unique_ptr<XeHpgSlpc> owned;
  SlpcRig() {
    bar0.configure_dg2_g10();
    gt = std::make_unique<xehpgtest::GtRig>(bar0, time, id, false, steer_topology(topo(id, GtKind::Primary, 0xFFFFFFFF), true));
    for (uint8_t& b : shared) b = 0xAA;
    owned = std::make_unique<XeHpgSlpc>(guc, gt->uncore, ByteView(shared, sizeof(shared)), 0x10000, limits);
  }
  XeHpgSlpc& slpc() { return *owned; }
};

void test_slpc() {
  {
    SlpcRig r;
    CHECK(r.slpc().state() == 0xAAAAAAAAu);   // nothing written before start()
    CHECK(r.slpc().set_limits(400, 2000) == XeHpgStatus::NotReady);
    CHECK(r.slpc().start(400, 2000, PowerProfile::PowerSaving) == XeHpgStatus::Ok);
    CHECK(r.guc.bad_messages == 0 && r.slpc().running());
    // The shared data: zeroed, size in the header.
    CHECK(le32(r.shared) == 8192);
    bool zero = true;
    for (uint32_t i = 8; i < 8192; ++i) zero = zero && r.shared[i] == 0;
    CHECK(zero);
    // The order of 15.2: RESET (GGTT address, 0), 28 = 1 (400 < RPe), 6, 7, 26, 27, then GuC RC with firmware control.
    const auto& a = r.guc.actions;
    CHECK(a.size() == 7);
    CHECK(a[0].action == 0x3003 && a[0].data == (std::vector<uint32_t>{2, 0x10000, 0}));
    CHECK(a[1].data == (std::vector<uint32_t>{(6u << 8) | 2, 28, 1}));
    CHECK(a[2].data == (std::vector<uint32_t>{(6u << 8) | 2, 6, 400}));
    CHECK(a[3].data == (std::vector<uint32_t>{(6u << 8) | 2, 7, 2000}));
    CHECK(a[4].data == (std::vector<uint32_t>{(6u << 8) | 2, 26, 1}));
    CHECK(a[5].data == (std::vector<uint32_t>{(6u << 8) | 2, 27, 1}));
    CHECK(a[6].action == 0x3004 && a[6].data == std::vector<uint32_t>{1});
    CHECK(r.gt->forcewake.users(hardware::intel_mem::Domain::Gt) == 0);
    // New bounds at or above RPe: 28 = 0.
    CHECK(r.slpc().set_limits(1200, 2200) == XeHpgStatus::Ok);
    CHECK(r.guc.parameter(28) == 0 && r.guc.parameter(6) == 1200 && r.guc.parameter(7) == 2200);
    CHECK(r.slpc().set_limits(200, 2000) == XeHpgStatus::BadArgument);    // below RPn
    CHECK(r.slpc().set_limits(400, 2250) == XeHpgStatus::BadArgument);    // above RP0
    CHECK(r.slpc().set_limits(1500, 1400) == XeHpgStatus::BadArgument);   // min above max
    CHECK(r.slpc().set_power_profile(PowerProfile::Base) == XeHpgStatus::Ok && r.guc.parameter(27) == 0);
    // The soft limits from the task state: max 7:0, min 15:8 in 50/3 MHz.
    r.guc.freq = (36u << 8) | 132;
    uint32_t lo = 0, hi = 0;
    CHECK(r.slpc().soft_limits(&lo, &hi) == XeHpgStatus::Ok && lo == 600 && hi == 2200);
    CHECK(r.guc.actions.back().data == (std::vector<uint32_t>{(5u << 8) | 2, 0x10000, 0}));
    r.guc.refuse = true;
    CHECK(r.slpc().set_limits(1200, 2200) == XeHpgStatus::Invalid);
  }
  {
    // Defaults: RPn and RP0.
    SlpcRig r;
    CHECK(r.slpc().start(0, 0, PowerProfile::Base) == XeHpgStatus::Ok);
    CHECK(r.guc.parameter(6) == 300 && r.guc.parameter(7) == 2200 && r.guc.parameter(28) == 1);
  }
  {
    // RUNNING only after 500 ms: inside the second wait.
    SlpcRig r;
    r.guc.running_after_us = 500'000;
    CHECK(r.slpc().start(1000, 2000, PowerProfile::Base) == XeHpgStatus::Ok);
  }
  {
    // Never RUNNING: 5 ms + 1 s, then Timeout; no parameter sent.
    SlpcRig r;
    r.guc.running_after_us = ~0ull;
    const uint64_t before = r.time.now_us();
    CHECK(r.slpc().start(1000, 2000, PowerProfile::Base) == XeHpgStatus::Timeout);
    CHECK(r.time.now_us() - before >= 1'005'000);
    CHECK(r.guc.actions.size() == 1 && r.slpc().state() == 1);
  }
  {
    // SLPC reports its error state.
    SlpcRig r;
    r.guc.final_state = 5;
    CHECK(r.slpc().start(1000, 2000, PowerProfile::Base) == XeHpgStatus::Invalid);
  }
  {
    // The GuC refuses the reset; bad bounds; GT forcewake that never wakes.
    SlpcRig r;
    r.guc.refuse = true;
    CHECK(r.slpc().start(1000, 2000, PowerProfile::Base) == XeHpgStatus::Invalid);
    r.guc.refuse = false;
    r.guc.actions.clear();
    CHECK(r.slpc().start(100, 2000, PowerProfile::Base) == XeHpgStatus::BadArgument && r.guc.actions.empty());
    drivertest::FakeDriverTime cold_time;
    xehpgtest::FakeXeHpgBar0 cold(cold_time);
    cold.configure_dg2_g10();
    cold.deaf.insert(0xd84);
    xehpgtest::GtRig deaf(cold, cold_time, r.id, false, steer_topology(topo(r.id, GtKind::Primary, 0xFFFFFFFF), true));
    XeHpgSlpc s2(r.guc, deaf.uncore, ByteView(r.shared, sizeof(r.shared)), 0x10000, r.limits);
    CHECK(s2.start(1000, 2000, PowerProfile::Base) == XeHpgStatus::NoWake && r.guc.actions.empty());
    // A buffer that is too small, an unaligned GGTT address.
    XeHpgSlpc small(r.guc, r.gt->uncore, ByteView(r.shared, 4096), 0x10000, r.limits);
    CHECK(small.start(1000, 2000, PowerProfile::Base) == XeHpgStatus::BadArgument && small.state() == 0);
    XeHpgSlpc odd(r.guc, r.gt->uncore, ByteView(r.shared, sizeof(r.shared)), 0x10010, r.limits);
    CHECK(odd.start(1000, 2000, PowerProfile::Base) == XeHpgStatus::BadArgument);
  }
}

void test_power_gating() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  const XeHpgIdentity d = dg2();
  const XeHpgTopology t = topo(d, GtKind::Primary, 0xFFFFFFFF);
  XeHpgEngineList engines;
  CHECK(list_engines(t, nullptr, &engines) == XeHpgStatus::Ok);
  xehpgtest::GtRig rig(bar0, time, d, false, steer_topology(t, true));
  // DG2: render, media, VCS0 (bits 3, 4) and VCS2 (bits 7, 8).
  const uint32_t want = 1u | 2u | (1u << 3) | (1u << 4) | (1u << 7) | (1u << 8);
  CHECK(powergate_value(engines) == want);
  bar0.regs.clear_log();
  CHECK(enable_power_gating(rig.uncore, engines, false) == XeHpgStatus::Ok);
  CHECK(bar0.regs.wrote_in_order({{0xa0c4, 25}, {0xa0c8, 25}, {0xa210, want}}));
  bar0.regs.clear_log();
  CHECK(enable_power_gating(rig.uncore, engines, true) == XeHpgStatus::Ok);
  CHECK(bar0.regs.writes_to(0xa0c4).empty() && bar0.regs.writes_to(0xa210).back() == want);
  CHECK(disable_power_gating(rig.uncore) == XeHpgStatus::Ok && bar0.regs.peek(0xa210) == 0);
  PowergateStatus st;
  bar0.regs.poke(0xa2a0, (1u << 1) | (1u << 0) | (1u << 3) | (1u << 8));
  CHECK(read_powergate_status(rig.uncore, &st) == XeHpgStatus::Ok);
  CHECK(st.render_awake && st.media_slices_awake == 0b101 && st.gsc_awake);
  uint32_t slice = 9;
  CHECK(media_slice_of(EngineClass::Video, 3, &slice) && slice == 1);
  CHECK(media_slice_of(EngineClass::VideoEnhance, 1, &slice) && slice == 1);
  CHECK(media_slice_of(EngineClass::Video, 0, &slice) && slice == 0);
  CHECK(!media_slice_of(EngineClass::Render, 0, &slice) && !media_slice_of(EngineClass::Video, 8, &slice));

  // Meteor Lake: render alone on the primary GT, media and the VCS bits on the media GT (at +0x380000).
  drivertest::FakeDriverTime mtime;
  xehpgtest::FakeXeHpgBar0 mbar(mtime);
  const XeHpgIdentity m = mtl(mbar);
  XeHpgEngineList primary_list, media_list;
  const XeHpgTopology pt = topo(m, GtKind::Primary, 0xFF);
  CHECK(list_engines(pt, nullptr, &primary_list) == XeHpgStatus::Ok);
  CHECK(list_engines(topo(m, GtKind::Media, 0), nullptr, &media_list) == XeHpgStatus::Ok);
  xehpgtest::GtRig primary(mbar, mtime, m, false, steer_topology(pt, true));
  xehpgtest::GtRig media(mbar, mtime, m, true, {}, {0x05, 0x01});
  CHECK(powergate_value(primary_list) == 1u);
  CHECK(powergate_value(media_list) == (2u | (1u << 3) | (1u << 4) | (1u << 7) | (1u << 8)));
  CHECK(enable_power_gating(primary.uncore, primary_list, false) == XeHpgStatus::Ok);
  CHECK(enable_power_gating(media.uncore, media_list, false) == XeHpgStatus::Ok);
  CHECK(mbar.regs.peek(0xa210) == 1u && mbar.regs.peek(xehpgtest::kMedia + 0xa210) == powergate_value(media_list));
  CHECK(mbar.regs.peek(xehpgtest::kMedia + 0xa0c4) == 25);
  mbar.regs.set_dead(true);
  CHECK(enable_power_gating(primary.uncore, primary_list, false) != XeHpgStatus::Ok);
  CHECK(read_powergate_status(primary.uncore, &st) != XeHpgStatus::Ok);
}

void test_hwmon() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  const XeHpgIdentity d = dg2();
  hardware::intel_mem::IntelMemPcode pcode(bar0.regs, time, d.mem());
  XeHpgHwmon hw(d, bar0.regs, &pcode);
  bar0.regs.poke(0x145938, (10u << 16) | (14u << 8) | 3u);
  HwmonUnits u;
  CHECK(hw.read_units(&u) == XeHpgStatus::Ok && u.power_shift == 3 && u.energy_shift == 14 && u.time_shift == 10);
  bar0.regs.poke(0x145930, (400u << 16) | 1600u);            // TDP 200 W, minimum 50 W
  bar0.regs.poke(0x145934, (0x12u << 16) | 2000u);           // maximum 250 W, window field 0x12
  PowerSku sku;
  CHECK(hw.read_power_sku(&sku) == XeHpgStatus::Ok);
  CHECK(sku.tdp_uw == 200'000'000 && sku.min_uw == 50'000'000 && sku.max_uw == 250'000'000 && sku.max_window_raw == 0x12);
  // Energy: 1/16384 J per tick, accumulated across a wrap.
  uint64_t uj = 0;
  bar0.regs.poke(0x14593c, 0xFFFFC000u);
  CHECK(hw.energy_uj(&uj) == XeHpgStatus::Ok && uj == 0);
  bar0.regs.poke(0x14593c, 0x4000u);                         // 0x8000 ticks later: 2 J
  CHECK(hw.energy_uj(&uj) == XeHpgStatus::Ok && uj == 2'000'000);
  int32_t mc = 0;
  bar0.regs.poke(0x145978, 0x13c);
  CHECK(hw.package_temperature_mc(&mc) == XeHpgStatus::Ok && mc == 60'000);
  bar0.regs.poke(0x1382c0, 45);
  CHECK(hw.vram_temperature_mc(&mc) == XeHpgStatus::Ok && mc == 45'000);
  uint32_t uv = 0;
  bar0.regs.poke(0x1381b4, (90u << 11) | 400u);
  CHECK(hw.gt_voltage_uv(&uv) == XeHpgStatus::Ok && uv == 1'000'000);
  // Power limit 1: 200 W enabled, X = 1, Y = 3: ((4 | 1) << 3) * 1000 >> 12 = 9 ms.
  bar0.regs.poke(0x1459a0, 0xA5000000u | (1u << 22) | (3u << 17) | (1u << 15) | 1600u);
  PowerLimit pl;
  CHECK(hw.read_power_limit(&pl) == XeHpgStatus::Ok && pl.limit_uw == 200'000'000 && pl.enabled && pl.window_ms == 9);
  CHECK(XeHpgHwmon::window_ms(0, 0) == 1000);
  CHECK(hw.write_power_limit(150'000'000, false) == XeHpgStatus::Ok);
  CHECK(bar0.regs.peek(0x1459a0) == ((0xA5000000u | (1u << 22) | (3u << 17)) | 1200u));   // bits 31:16 kept, enable cleared
  CHECK(hw.write_power_limit(5'000'000'000ull, true) == XeHpgStatus::BadArgument);
  // I1 through pcode: 10.6 fixed point.
  I1Limit i1;
  bar0.i1_limit = 0x80000000u | 0x0140u;                     // 5 W
  CHECK(hw.read_i1(&i1) == XeHpgStatus::Ok && i1.watts && i1.milli == 5000);
  CHECK(hw.write_i1(I1Limit{1000, false}) == XeHpgStatus::Ok && bar0.i1_limit == 64);
  CHECK(hw.write_i1(I1Limit{2'000'000, true}) == XeHpgStatus::BadArgument);
  XeHpgHwmon nopcode(d, bar0.regs, nullptr);
  CHECK(nopcode.read_i1(&i1) == XeHpgStatus::Unsupported);
  bar0.pcode_error = 1;
  CHECK(hw.read_i1(&i1) == XeHpgStatus::PcodeError);
  bar0.pcode_error = 0;
  bar0.regs.set_dead(true);
  CHECK(hw.read_units(&u) == XeHpgStatus::Dead && hw.energy_uj(&uj) == XeHpgStatus::Dead && hw.read_power_limit(&pl) == XeHpgStatus::Dead);
  CHECK(hw.write_power_limit(1'000'000, true) == XeHpgStatus::Dead);
  // Meteor Lake has no GPU hardware monitor.
  drivertest::FakeDriverTime mtime;
  xehpgtest::FakeXeHpgBar0 mbar(mtime);
  const XeHpgIdentity m = mtl(mbar);
  XeHpgHwmon mh(m, mbar.regs, nullptr);
  CHECK(mh.read_units(&u) == XeHpgStatus::Unsupported && mh.package_temperature_mc(&mc) == XeHpgStatus::Unsupported);
  CHECK(mh.read_i1(&i1) == XeHpgStatus::Unsupported);
}

void test_energy_threads() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  const XeHpgIdentity d = dg2();
  XeHpgHwmon hw(d, bar0.regs, nullptr);
  bar0.regs.poke(0x145938, 0u << 8);   // 1 J per tick
  bar0.regs.poke(0x14593c, 0xFFFFFF00u);
  uint64_t uj = 0;
  CHECK(hw.energy_uj(&uj) == XeHpgStatus::Ok && uj == 0);
  std::atomic<uint32_t> failures{0};
  std::atomic<bool> stop{false};
  std::vector<std::thread> readers;
  for (uint32_t t = 0; t < 4; ++t) {
    readers.emplace_back([&] {
      uint64_t last = 0;
      while (!stop.load()) {
        uint64_t now = 0;
        if (hw.energy_uj(&now) != XeHpgStatus::Ok || now < last) failures.fetch_add(1);
        last = now;
      }
    });
  }
  uint32_t counter = 0xFFFFFF00u;
  for (uint32_t i = 0; i < 1000; ++i) {
    counter += 3;   // crosses the wrap
    bar0.regs.poke(0x14593c, counter);
    std::this_thread::yield();
  }
  stop.store(true);
  for (auto& r : readers) r.join();
  CHECK(failures.load() == 0);
  CHECK(hw.energy_uj(&uj) == XeHpgStatus::Ok && uj == 3000ull * 1'000'000);
}

}  // namespace

int main() {
  test_rc6();
  test_frequency();
  test_slpc();
  test_power_gating();
  test_hwmon();
  test_energy_threads();
  if (g_failed) {
    printf("IntelXeHpgPowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgPowerTest: all passed\n");
  return 0;
}
