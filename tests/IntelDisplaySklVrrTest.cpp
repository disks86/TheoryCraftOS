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

// VRR, CMRR, DC balance and the CMTG (document 12.12): sink qualification, the timing values, guard band and control value per
// version computed by hand, CMRR's accumulator, the DC balance parameters, and the register sequences of the four programming steps,
// DC balance (with a DMC that has no trigger handler), the push, the disable with a live bit that does not clear, the read-back, and
// the CMTG's sanitize, enable and disable with their time-outs.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVrr.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

using V = IntelDisplaySklVrr;
using W = RegisterModel::Write;

DisplayInfo info_of(Platform platform, uint8_t version, uint8_t release = 0) {
  DisplayInfo info;
  info.platform = platform;
  info.version = version;
  info.release = release;
  info.pipe_mask = 0xF;
  info.transcoder_mask = version >= 14 ? 0x0F : 0x1F;
  info.has_cmtg = version >= 20;
  return info;
}

ModeTiming mode_1080p() {
  ModeTiming m;
  m.clock_khz = 148500;
  m.hdisplay = 1920, m.hsync_start = 2008, m.hsync_end = 2052, m.htotal = 2200;
  m.vdisplay = 1080, m.vsync_start = 1084, m.vsync_end = 1089, m.vtotal = 1125;
  return m;
}

VrrRequest request(bool enable) {
  VrrRequest q;
  q.mode = mode_1080p();
  q.capable = true;
  q.enable = enable;
  q.min_hz = 48, q.max_hz = 120;
  q.prefill_lines = 20, q.psr_wake_lines = 5, q.sdp_lines = 10;
  return q;
}

struct FakeDmc final : IDmcEventControl {
  bool answer = true;
  struct Call {
    uint32_t dmc, event;
    bool enable;
  };
  std::vector<Call> calls;
  RegisterModel* r = nullptr;
  bool configure_event(uint32_t dmc_id, uint32_t event_id, bool enable) override {
    calls.push_back({dmc_id, event_id, enable});
    if (r) r->write32(0x5F034, enable ? 1u : 0u);   // a marker in the write order
    return answer;
  }
};

struct FakeIrq final : ICmtgVblankMask {
  int a = 0, b = 0;
  void set_cmtg_vblank(uint8_t cmtg, bool unmasked) override { (cmtg == 0 ? a : b) = unmasked ? 1 : -1; }
};

// ------------------------------------------------------------------ qualification
void test_capable() {
  const DisplayInfo adl = info_of(Platform::AlderLakeP, 13);
  VrrSink s;
  s.dp = true, s.ignore_msa = true, s.min_hz = 48, s.max_hz = 144;
  CHECK(vrr_capable(adl, s));
  CHECK(!vrr_capable(info_of(Platform::CometLake, 9), s));   // no VRR timing generator before 11
  CHECK(vrr_capable(info_of(Platform::IceLake, 11), s));
  VrrSink t = s;
  t.ignore_msa = false;
  CHECK(!vrr_capable(adl, t));
  t = s, t.max_hz = 58;   // exactly 10 Hz wide: not more than 10
  CHECK(!vrr_capable(adl, t));
  t.max_hz = 59;
  CHECK(vrr_capable(adl, t));
  t = s, t.min_hz = 150;
  CHECK(!vrr_capable(adl, t));
  t = s, t.mst = true;
  CHECK(!vrr_capable(adl, t));
  t = s, t.joined = true;
  CHECK(!vrr_capable(adl, t));
  t = s, t.branch_device = true;
  CHECK(!vrr_capable(adl, t));
  t = s, t.dp = false, t.hdmi = true;
  CHECK(!vrr_capable(adl, t));
  t = s, t.dp = false, t.edp = true;
  CHECK(!vrr_capable(adl, t));   // eDP needs the VBT flag
  t.vbt_vrr = true;
  CHECK(vrr_capable(adl, t));
}

// ------------------------------------------------------------------ values
void test_compute_13() {
  const DisplayInfo adl = info_of(Platform::AlderLakeP, 13);
  VrrRequest q = request(true);
  q.set_context_latency = 1;
  VrrConfig c;
  CHECK(compute_vrr(adl, q, &c) == VrrStatus::Ok);
  CHECK(c.possible && c.enable && c.in_range);
  // vmax = 148500000 / (2200 x 48) = 1406.25 -> 1406.
  CHECK(c.vmin == 1125 && c.vmax == 1406 && c.flipline == 1125 && c.fixed_vtotal == 1125);
  // Guard band: the largest need (20), under the cap 1125 - 1080 - 1 = 44.
  CHECK(c.guardband == 20 && c.pipeline_full == 0 && c.vblank_start == 0);
  CHECK(c.ctl == (V::kCtlIgnoreMaxShift | V::kCtlFlipLineEnable | 20u));
  CHECK(c.vsync == ((1125u - 1089u) << 16 | (1125u - 1084u)));
  CHECK(c.evasion_start == 1080 && c.evasion_end == 1125 - 20 - 1);
  const VrrTimingRegisters vr = vrr_timing_registers(adl, 1, c.vmin, c.vmax, c.flipline);
  CHECK(vr.vmin == 1124 && vr.vmax == 1405 && vr.flipline == 1124);
  // The cap: a need of 100 lines is cut to 44.
  q.prefill_lines = 100;
  CHECK(compute_vrr(adl, q, &c) == VrrStatus::Ok && c.guardband == 44);
  // HDMI: vmin - vdisplay, capped.
  q.hdmi = true;
  CHECK(compute_vrr(adl, q, &c) == VrrStatus::Ok && c.guardband == 44);
  q.set_context_latency = 0;
  CHECK(compute_vrr(adl, q, &c) == VrrStatus::Ok && c.guardband == 45);
  // Version 14: flip line | guard band.
  q = request(true);
  CHECK(compute_vrr(info_of(Platform::MeteorLake, 14), q, &c) == VrrStatus::Ok && c.ctl == (V::kCtlFlipLineEnable | 20u));
}

void test_compute_12_and_11() {
  const DisplayInfo tgl = info_of(Platform::TigerLake, 12);
  VrrRequest q = request(true);
  q.set_context_latency = 2;
  q.prefill_lines = 50;
  VrrConfig c;
  CHECK(compute_vrr(tgl, q, &c) == VrrStatus::Ok);
  // Cap 1125 - 1080 - 2 - 1 = 42; pipeline full = 42 - frame start delay (1) - 1.
  CHECK(c.guardband == 42 && c.pipeline_full == 40);
  CHECK(c.ctl == (V::kCtlIgnoreMaxShift | V::kCtlFlipLineEnable | (40u << 3) | V::kCtlPipelineFullOverride));
  CHECK(c.vsync == 0);   // TRANS_VRR_VSYNC is 13+
  // Relative to vtotal - SCL, vmin one lower, minus one.
  const VrrTimingRegisters vr = vrr_timing_registers(tgl, 2, c.vmin, c.vmax, c.flipline);
  CHECK(vr.vmin == 1125 - 2 - 1 - 1 && vr.vmax == 1406 - 2 - 1 && vr.flipline == 1125 - 2 - 1);
  CHECK(c.evasion_end == (1125 - 2 - 1) - 42 - 2);
  q.frame_start_delay = 4;
  CHECK(compute_vrr(tgl, q, &c) == VrrStatus::Ok && c.pipeline_full == 37);
  q.frame_start_delay = 0;
  CHECK(compute_vrr(tgl, q, &c) == VrrStatus::BadMode);
  // Version 11 HDMI (not capable): fixed refresh, guard band vmin - vdisplay capped at 45 - 0 - 1.
  const DisplayInfo icl = info_of(Platform::IceLake, 11);
  VrrRequest h = request(false);
  h.capable = false, h.hdmi = true;
  CHECK(compute_vrr(icl, h, &c) == VrrStatus::Ok);
  CHECK(!c.possible && !c.enable && c.vmin == 1125 && c.vmax == 1125 && c.guardband == 44 && c.pipeline_full == 42);
  CHECK(compute_vrr(info_of(Platform::CometLake, 9), h, &c) == VrrStatus::NoVrr);
}

void test_compute_ranges_and_errors() {
  const DisplayInfo adl = info_of(Platform::AlderLakeP, 13);
  VrrConfig c;
  // 60 Hz outside 30-50: fixed refresh.
  VrrRequest q = request(true);
  q.min_hz = 30, q.max_hz = 50;
  CHECK(compute_vrr(adl, q, &c) == VrrStatus::Ok && c.possible && !c.in_range && !c.enable);
  CHECK(c.vmin == 1125 && c.vmax == 1125 && c.flipline == 1125);
  // VRR possible but off.
  q = request(false);
  CHECK(compute_vrr(adl, q, &c) == VrrStatus::Ok && c.in_range && !c.enable && c.vmax == 1125);
  // Bad modes.
  q = request(true);
  q.mode.vtotal = 1080;
  CHECK(compute_vrr(adl, q, &c) == VrrStatus::BadMode);
  q = request(true);
  q.mode.clock_khz = 0;
  CHECK(compute_vrr(adl, q, &c) == VrrStatus::BadMode);
  q = request(true);
  q.set_context_latency = 45;   // vmin not above vdisplay + SCL
  CHECK(compute_vrr(adl, q, &c) == VrrStatus::BadMode);
  q = request(true);
  q.transcoder = 6;
  CHECK(compute_vrr(adl, q, &c) == VrrStatus::NoSuchTranscoder);
  // A very low minimum: vmax (2400000000 / 2200 = 1090909 lines) capped at the 20-bit field, no wrap.
  q = request(true);
  q.mode.clock_khz = 2'400'000, q.min_hz = 1, q.max_hz = 1000;
  CHECK(compute_vrr(adl, q, &c) == VrrStatus::Ok && c.enable && c.vmax == 0x100000u);
  CHECK(vrr_timing_registers(adl, 0, c.vmin, c.vmax, c.flipline).vmax == 0xFFFFFu);
}

void test_cmrr() {
  CmrrValues v;
  // 60 Hz video rate (59.94): N = 60000 x 2200 x 1000 / 1000, vtotal = floor(148500 x 1001 x 1000 / N) = 1126, M the remainder.
  CHECK(compute_cmrr(148500, 2200, 60000, true, &v));
  CHECK(v.n == 132'000'000ull && v.vtotal == 1126 && v.m == 16'500'000ull);
  // 50 Hz, not video: whole lines.
  CHECK(compute_cmrr(148500, 2200, 50000, false, &v) && v.n == 110'000 && v.vtotal == 1350 && v.m == 0);
  CHECK(!compute_cmrr(0, 2200, 60000, true, &v) && !compute_cmrr(148500, 0, 60000, true, &v) && !compute_cmrr(148500, 2200, 0, true, &v));
  CHECK(!compute_cmrr(148500, 2200, 1, false, &v));   // N rounds to 2: vtotal far above the field
  // In compute_vrr: version 30 only, fixed refresh only.
  VrrRequest q = request(false);
  q.cmrr_target_mhz = 60000, q.cmrr_video = true;
  VrrConfig c;
  CHECK(compute_vrr(info_of(Platform::LunarLake, 20), q, &c) == VrrStatus::NoCmrr);
  CHECK(compute_vrr(info_of(Platform::PantherLake, 30), q, &c) == VrrStatus::Ok);
  CHECK(c.cmrr && c.fixed_vtotal == 1126 && c.vmin == 1126 && c.vmax == 1126 && c.flipline == 1126);
  q.enable = true;
  CHECK(compute_vrr(info_of(Platform::PantherLake, 30), q, &c) == VrrStatus::NoCmrr);
}

void test_dc_balance_values() {
  const DisplayInfo ptl = info_of(Platform::PantherLake, 30);
  VrrRequest q = request(true);
  q.dc_balance = true;
  VrrConfig c;
  CHECK(compute_vrr(ptl, q, &c) == VrrStatus::Ok && c.dcb.enable);
  CHECK(c.dcb.vmin == 1125 && c.dcb.vmax == 1406 && c.dcb.max_increase == 281 && c.dcb.max_decrease == 281);
  // guard band ceil(1406 x 0.3) = 422 lines = ceil(422 x 2200 x 1000 / 148500) = 6252 us; slope ceil(10000 / 6252) = 2.
  CHECK(c.dcb.guardband == 422 && c.dcb.slope == 2 && c.dcb.vblank_target == 141);
  q.pipe = 2;
  CHECK(compute_vrr(ptl, q, &c) == VrrStatus::NoDcBalance);
  q.pipe = 0, q.enable = false;
  CHECK(compute_vrr(ptl, q, &c) == VrrStatus::NoDcBalance);
  q.enable = true;
  CHECK(compute_vrr(info_of(Platform::LunarLake, 20), q, &c) == VrrStatus::NoDcBalance);
  // Version 30: the generator is always used; vblank start = vtotal - guard band; evasion from vdisplay - SCL.
  VrrRequest f = request(false);
  f.capable = false, f.set_context_latency = 1;
  CHECK(compute_vrr(ptl, f, &c) == VrrStatus::Ok && c.possible && !c.enable && c.vblank_start == 1125 - 20);
  CHECK(c.evasion_start == 1079 && c.evasion_end == 1125 - 20 - 1);
}

// ------------------------------------------------------------------ programming
void test_program_13() {
  const DisplayInfo adl = info_of(Platform::AlderLakeP, 13);
  RegisterModel r("mmio", 0x200000);
  FakeDriverTime time;
  V vrr(r, time, adl, nullptr);
  VrrRequest q = request(true);
  q.set_context_latency = 1;
  VrrConfig c;
  CHECK(compute_vrr(adl, q, &c) == VrrStatus::Ok);
  // Step 1: CHICKEN_TRANS bit 31, fixed timings, control without enable, VSYNC.
  CHECK(vrr.transcoder_enable(c) == VrrStatus::Ok);
  CHECK(r.wrote_exactly({{0x420C0, 1u << 31}, {0x60434, 1124}, {0x60424, 1124}, {0x60438, 1124}, {0x60420, c.ctl}, {0x60078, c.vsync}}));
  // Step 2: VRR timings, then the generator: push enable, control with enable.
  r.clear_log();
  CHECK(vrr.enable(c) == VrrStatus::Ok);
  CHECK(r.wrote_exactly({{0x60434, 1124}, {0x60424, 1405}, {0x60438, 1124}, {0x60A70, V::kPushEnable}, {0x60420, V::kCtlEnable | c.ctl}}));
  // Step 3: push; a second push before the hardware took the first is refused.
  r.clear_log();
  CHECK(vrr.push(c) == VrrStatus::Ok && r.peek(0x60A70) == (V::kPushEnable | V::kPushSend));
  CHECK(vrr.push_pending(0));
  CHECK(vrr.push(c) == VrrStatus::PushPending && r.writes().size() == 1);
  r.poke(0x60A70, V::kPushEnable);
  CHECK(!vrr.push_pending(0) && vrr.push(c) == VrrStatus::Ok);
  // Read-back.
  r.poke(0x6042C, V::kStatusLive);
  VrrHwState s;
  CHECK(vrr.read_state(0, &s) == VrrStatus::Ok && s.enabled && s.live && s.flipline_enabled && s.guardband == 20);
  CHECK(s.vmin == 1125 && s.vmax == 1406 && s.flipline == 1125 && s.push_enabled && !s.cmrr && !s.dcb);
  // Step 4: the live bit does not clear: 1 s, then the rest anyway.
  r.clear_log();
  const uint64_t before = time.now_us();
  CHECK(vrr.disable(c) == VrrStatus::StillLive);
  CHECK(time.now_us() - before >= V::kLiveTimeoutUs);
  CHECK(r.wrote_in_order({{0x60420, c.ctl}, {0x60A70, V::kPushSend}, {0x60434, 1124}, {0x60424, 1124}, {0x60438, 1124}}));
  // ... and when it clears after 3 ms: Ok.
  r.poke(0x60A70, V::kPushEnable);
  time.at(3000, [&] { r.poke(0x6042C, 0); });
  r.poke(0x6042C, V::kStatusLive);
  CHECK(vrr.disable(c) == VrrStatus::Ok && r.peek(0x60A70) == 0);
  // Not possible: TRANS_VRR_CTL = 0.
  r.clear_log();
  VrrConfig off = c;
  off.possible = false;
  CHECK(vrr.transcoder_enable(off) == VrrStatus::Ok && r.wrote_exactly({{0x420C0, 1u << 31}, {0x60420, 0}}));
  // A dead device.
  r.set_dead(true);
  CHECK(vrr.enable(c) == VrrStatus::DeviceNotAnswering && vrr.push(c) == VrrStatus::DeviceNotAnswering);
  CHECK(vrr.read_state(0, &s) == VrrStatus::DeviceNotAnswering && !vrr.push_pending(0));
}

void test_program_11_and_14() {
  // Version 11: no CHICKEN_TRANS write, no VSYNC; vmin one lower.
  const DisplayInfo icl = info_of(Platform::IceLake, 11);
  RegisterModel r("mmio", 0x200000);
  FakeDriverTime time;
  V vrr(r, time, icl, nullptr);
  VrrConfig c;
  CHECK(compute_vrr(icl, request(true), &c) == VrrStatus::Ok);
  CHECK(vrr.transcoder_enable(c) == VrrStatus::Ok);
  CHECK(r.wrote_exactly({{0x60434, 1123}, {0x60424, 1124}, {0x60438, 1124}, {0x60420, c.ctl}}));
  CHECK(vrr.transcoder_disable(c) == VrrStatus::Ok && r.write_count() == 4);   // below 30 nothing
  // Version 14 transcoder B: no CHICKEN_TRANS write, VSYNC at 0x61078.
  const DisplayInfo mtl = info_of(Platform::MeteorLake, 14);
  RegisterModel m("mmio", 0x200000);
  V vrr14(m, time, mtl, nullptr);
  VrrRequest q = request(true);
  q.transcoder = 1, q.pipe = 1;
  CHECK(compute_vrr(mtl, q, &c) == VrrStatus::Ok && vrr14.transcoder_enable(c) == VrrStatus::Ok);
  CHECK(m.wrote_exactly({{0x61434, 1124}, {0x61424, 1124}, {0x61438, 1124}, {0x61420, c.ctl}, {0x61078, c.vsync}}));
  // Version 9 has none of it.
  RegisterModel n("mmio", 0x200000);
  V vrr9(n, time, info_of(Platform::Skylake, 9), nullptr);
  CHECK(vrr9.transcoder_enable(c) == VrrStatus::NoVrr && vrr9.enable(c) == VrrStatus::NoVrr && n.writes().empty());
  c.transcoder = 7;
  CHECK(vrr14.transcoder_enable(c) == VrrStatus::NoSuchTranscoder && vrr14.push(c) == VrrStatus::NoSuchTranscoder);
}

void test_program_30_cmrr() {
  const DisplayInfo ptl = info_of(Platform::PantherLake, 30);
  RegisterModel r("mmio", 0x200000);
  FakeDriverTime time;
  V vrr(r, time, ptl, nullptr);
  VrrRequest q = request(false);
  q.capable = false, q.set_context_latency = 1, q.cmrr_target_mhz = 60000, q.cmrr_video = true;
  VrrConfig c;
  CHECK(compute_vrr(ptl, q, &c) == VrrStatus::Ok);
  // Step 1 on 30+: fixed timings at the CMRR vtotal, CMRR M/N, VSYNC, then the always-on generator with CMRR.
  CHECK(vrr.transcoder_enable(c) == VrrStatus::Ok);
  CHECK(r.wrote_exactly({{0x60434, 1125}, {0x60424, 1125}, {0x60438, 1125},
                         {0x604F0, 16'500'000u}, {0x604F4, 0}, {0x604F8, 132'000'000u}, {0x604FC, 0},
                         {0x60078, c.vsync},
                         {0x60A70, V::kPushEnable | V::kPushFrameChange},
                         {0x60420, V::kCtlEnable | c.ctl | V::kCtlCmrrEnable}}));
  // VRR off: enable/disable do nothing; the generator stops with the transcoder.
  r.clear_log();
  CHECK(vrr.enable(c) == VrrStatus::Ok && vrr.disable(c) == VrrStatus::Ok && r.writes().empty());
  CHECK(vrr.transcoder_disable(c) == VrrStatus::Ok);
  CHECK(r.wrote_exactly({{0x60420, c.ctl}, {0x60A70, V::kPushFrameChange}}));
  // Push on 20+ keeps the frame-change bit.
  r.poke(0x60A70, 0);
  CHECK(vrr.push(c) == VrrStatus::Ok && r.peek(0x60A70) == (V::kPushEnable | V::kPushSend | V::kPushFrameChange));
  r.poke(0x6042C, V::kStatusLive);
  CHECK(vrr.transcoder_disable(c) == VrrStatus::StillLive);
}

void test_dc_balance_program() {
  const DisplayInfo ptl = info_of(Platform::PantherLake, 30);
  RegisterModel r("mmio", 0x200000);
  FakeDriverTime time;
  FakeDmc dmc;
  dmc.r = &r;
  V vrr(r, time, ptl, &dmc);
  VrrRequest q = request(true);
  q.set_context_latency = 1, q.dc_balance = true, q.transcoder = 1, q.pipe = 1;
  VrrConfig c;
  CHECK(compute_vrr(ptl, q, &c) == VrrStatus::Ok);
  CHECK(vrr.transcoder_enable(c) == VrrStatus::Ok);
  r.clear_log();
  CHECK(vrr.enable(c) == VrrStatus::Ok);
  // VRR timings, the DCB copies, the pipe DMC values (pipe B at +0x400), the event, the counter, PIPEDMC_DCB_CTL, VRR_CTL |= DCB.
  CHECK(r.wrote_in_order({{0x61434, 1124}, {0x61424, 1405}, {0x61438, 1124},
                          {0x614D8, 1405}, {0x986F8, 1405}, {0x61414, 1405}, {0x986F4, 1405}, {0x61418, 1124}, {0x986FC, 1124},
                          {0x98700, 1124}, {0x614D4, 1124},
                          {0x5F5A4, 1124}, {0x5F5A8, 1405}, {0x5F5AC, 281}, {0x5F5B0, 281}, {0x5F5B4, 422}, {0x5F5B8, 2}, {0x5F5BC, 141},
                          {0x5F034, 1}, {0x614C0, V::kAdaptiveSyncCounterEnable}, {0x5F5A0, V::kPipeDmcDcbEnable}}));
  CHECK((r.peek(0x61420) & V::kCtlDcbAdjEnable) != 0 && (r.peek(0x61420) & V::kCtlEnable) != 0);
  CHECK(dmc.calls.size() == 1 && dmc.calls[0].dmc == 2 && dmc.calls[0].event == kPipeDmcEventAdaptiveDcbTrigger && dmc.calls[0].enable);
  // Flips count; a mode set zeroes the count and the balance.
  vrr.dcb_flip(c);
  vrr.dcb_flip(c);
  CHECK(r.writes_to(0x986A4) == std::vector<uint64_t>({1, 2}) && vrr.flip_count(1) == 2);
  // The live copies give the next vtotal when their count is non-zero.
  r.poke(0x98700, (3u << 24) | 1199u);
  r.poke(0x986F8, 1405u);
  DcbNext next = vrr.read_dcb_next(1);
  CHECK(next.flipline_valid && next.flipline_vtotal == 1200 && !next.vmax_valid);
  CHECK(!vrr.read_dcb_next(2).flipline_valid);
  // Disable: generator kept (30+), DC balance off and zeroed, fixed timings back.
  r.clear_log();
  CHECK(vrr.disable(c) == VrrStatus::Ok);
  CHECK(r.wrote_in_order({{0x5F5A0, 0}, {0x5F034, 0}, {0x614C0, 0}, {0x5F5A4, 0}, {0x5F5BC, 0}, {0x986F8, 0}, {0x61418, 0},
                          {0x61434, 1124}, {0x61424, 1124}, {0x61438, 1124}}));
  CHECK((r.peek(0x61420) & V::kCtlDcbAdjEnable) == 0 && (r.peek(0x61420) & V::kCtlEnable) != 0);
  CHECK(r.writes_to(0x61420).size() == 1);   // only the DCB bit cleared: the generator stays on
  vrr.dcb_reset(c);
  CHECK(r.writes_to(0x986A4).back() == 0 && r.writes_to(0x986A8).back() == 0 && vrr.flip_count(1) == 0);
  r.clear_log();
  vrr.dcb_flip(c);   // DC balance off: no count
  CHECK(r.writes().empty());
  // A DMC without the trigger handler: DC balance stays off, everything it wrote is zeroed, VRR is on.
  dmc.answer = false;
  CHECK(vrr.enable(c) == VrrStatus::DmcEvent);
  CHECK(r.peek(0x5F5A8) == 0 && r.peek(0x986F8) == 0 && r.peek(0x614C0) == 0 && r.peek(0x5F5A0) == 0);
  CHECK((r.peek(0x61420) & V::kCtlDcbAdjEnable) == 0 && r.peek(0x61424) == 1405);
  // No DMC at all.
  V bare(r, time, ptl, nullptr);
  CHECK(bare.enable(c) == VrrStatus::NoDcBalance);
}

// ------------------------------------------------------------------ CMTG
void test_cmtg_presence() {
  CHECK(!cmtg_present(info_of(Platform::TigerLake, 12), 0));
  CHECK(cmtg_present(info_of(Platform::AlderLakeP, 13), 0) && !cmtg_present(info_of(Platform::AlderLakeP, 13), 1));
  CHECK(!cmtg_present(info_of(Platform::Dg2, 13), 0));
  CHECK(cmtg_present(info_of(Platform::LunarLake, 20), 1) && !cmtg_present(info_of(Platform::LunarLake, 20), 2));
  DisplayInfo wcl = info_of(Platform::PantherLake, 30, 2);
  wcl.has_cmtg = false;
  CHECK(!cmtg_present(wcl, 0));
  const DisplayInfo nvl = info_of(Platform::NovaLake, 35);
  CHECK(cmtg_allowed(nvl, kTranscoderA, true) && cmtg_allowed(nvl, kTranscoderB, true));
  CHECK(!cmtg_allowed(nvl, kTranscoderC, true) && !cmtg_allowed(nvl, kTranscoderA, false));
  CHECK(!cmtg_allowed(info_of(Platform::PantherLake, 30), kTranscoderA, true));
  CHECK(cmtg_reg(treg::kHtotal, 0) == 0x6F000 && cmtg_reg(vrrreg::kCtl, 1) == 0x6F520);
  CHECK(cmtg_hw_gb(0) == (1u | 1u << 16 | 1u << 28));             // 75 us line
  CHECK(cmtg_hw_gb(56) == (8u | 6u << 16 | 1u << 28));            // 7 us: ceil(55/7), ceil(40/7)
  CHECK(cmtg_hw_gb(57) == (7u | 5u << 16 | 1u << 28));            // 57/8 -> 8 us
}

void test_cmtg_sanitize() {
  FakeDriverTime time;
  // Version 13 with transcoder A following the CMTG: a mode set is needed, nothing is written.
  RegisterModel r("mmio", 0x200000);
  IntelDisplaySklCmtg adl(r, time, info_of(Platform::AlderLakeP, 13), nullptr);
  r.poke(0x6FA88, IntelDisplaySklCmtg::kCtlEnable);
  r.poke(0x60404, IntelDisplaySklCmtg::kSecondaryMode);
  CmtgState s;
  CHECK(adl.read(&s) == CmtgStatus::Ok && s.a_enabled && s.a_secondary && !s.b_enabled);
  CHECK(adl.sanitize() == CmtgStatus::NeedsModeset && r.writes().empty());
  // Without a secondary: CMTG A off; version 13 has no clock select (14+).
  r.poke(0x60404, 0);
  CHECK(adl.sanitize() == CmtgStatus::Ok);
  CHECK(r.peek(0x6FA88) == 0 && r.writes_to(0x46160).empty() && r.read_count(0x6FB88) == 0);
  // Version 20: secondary mode is cleared on both, both CMTGs off.
  RegisterModel l("mmio", 0x200000);
  IntelDisplaySklCmtg lnl(l, time, info_of(Platform::LunarLake, 20), nullptr);
  l.poke(0x6FA88, IntelDisplaySklCmtg::kCtlEnable), l.poke(0x6FB88, IntelDisplaySklCmtg::kCtlEnable | 5u);
  l.poke(0x60404, IntelDisplaySklCmtg::kSecondaryMode | 1u), l.poke(0x61404, IntelDisplaySklCmtg::kSecondaryMode);
  l.poke(0x46160, IntelDisplaySklCmtg::kClkSelAPhyA | IntelDisplaySklCmtg::kClkSelBPhyB | 1u);
  CHECK(lnl.sanitize() == CmtgStatus::Ok);
  CHECK(l.peek(0x60404) == 1u && l.peek(0x61404) == 0 && l.peek(0x6FA88) == 0 && l.peek(0x6FB88) == 5u && l.peek(0x46160) == 1u);
  // Nothing enabled: no writes at all.
  l.clear_log();
  CHECK(lnl.sanitize() == CmtgStatus::Ok && l.writes().empty());
  // No CMTG; a dead device.
  RegisterModel t("mmio", 0x200000);
  IntelDisplaySklCmtg tgl(t, time, info_of(Platform::TigerLake, 12), nullptr);
  CHECK(tgl.sanitize() == CmtgStatus::NotPresent && t.accesses().empty());
  l.set_dead(true);
  CHECK(lnl.sanitize() == CmtgStatus::DeviceNotAnswering);
}

void test_cmtg_enable_disable() {
  const DisplayInfo nvl = info_of(Platform::NovaLake, 35);
  RegisterModel r("mmio", 0x200000);
  FakeDriverTime time;
  FakeIrq irq;
  IntelDisplaySklCmtg cmtg(r, time, nvl, &irq);
  // Sync-to-port clears 2 ms after it is set.
  r.define(0x6FB88).on_write([&](uint64_t v) {
    if (v & IntelDisplaySklCmtg::kCtlSyncToPort) time.at(2000, [&] { r.poke_bits(0x6FB88, IntelDisplaySklCmtg::kCtlState, IntelDisplaySklCmtg::kCtlSyncToPort); });
    if (!(v & IntelDisplaySklCmtg::kCtlEnable)) time.at(1000, [&] { r.poke_bits(0x6FB88, 0, IntelDisplaySklCmtg::kCtlState); });
  });
  TimingRegisters tm;
  tm.htotal = 1, tm.hblank = 2, tm.hsync = 3, tm.vtotal = 4, tm.vblank = 5, tm.vsync = 6, tm.write_scl = true, tm.set_context_latency = 1;
  VrrRequest q = request(false);
  q.capable = false, q.set_context_latency = 1;
  VrrConfig vrr;
  CHECK(compute_vrr(nvl, q, &vrr) == VrrStatus::Ok);
  DpMn mn;
  mn.link_m = 0x1234, mn.link_n = 0x8000;
  CHECK(cmtg.enable(kTranscoderC, true, tm, vrr, mn, 0) == CmtgStatus::NotAllowed && r.writes().empty());
  CHECK(cmtg.enable(kTranscoderB, false, tm, vrr, mn, 0) == CmtgStatus::NotAllowed);
  CHECK(cmtg.enable(kTranscoderB, true, tm, vrr, mn, 56) == CmtgStatus::Ok && cmtg.enabled(kTranscoderB));
  CHECK(r.wrote_in_order({{0x46160, IntelDisplaySklCmtg::kClkSelBPhyB},
                          {0x6F100, 1}, {0x6F104, 2}, {0x6F108, 3}, {0x6F10C, 4}, {0x6F110, 5}, {0x6F114, 6}, {0x6F17C, 1},
                          {0x6F534, 1124}, {0x6F524, 1124}, {0x6F538, 1124},
                          {0x6F520, V::kCtlEnable | V::kCtlFlipLineEnable | 20u},
                          {0x6F140, 0x1234}, {0x6F144, 0x8000},
                          {0x6FB88, IntelDisplaySklCmtg::kCtlSyncToPort | IntelDisplaySklCmtg::kCtlEnable},
                          {0x6FB8C, 8u | 6u << 16 | 1u << 28},
                          {0x61404, IntelDisplaySklCmtg::kSecondaryMode},
                          {0x456C0, IntelDisplaySklCmtg::kHwGbEnable}}));
  CHECK(irq.b == 1 && irq.a == 0);
  // Disable: VRR control, secondary mode, guard band, enable; the state bit clears; clock select and interrupt.
  r.clear_log();
  CHECK(cmtg.disable(kTranscoderB) == CmtgStatus::Ok && !cmtg.enabled(kTranscoderB));
  CHECK(r.wrote_in_order({{0x6F520, 20u}, {0x61404, 0}, {0x456C0, 0}, {0x6FB88, IntelDisplaySklCmtg::kCtlState}, {0x46160, 0}}));
  CHECK(irq.b == -1);
  r.clear_log();
  CHECK(cmtg.disable(kTranscoderB) == CmtgStatus::Ok && r.writes().empty());   // not enabled by us
  // CMTG A: sync-to-port never clears.
  CHECK(cmtg.enable(kTranscoderA, true, tm, vrr, mn, 0) == CmtgStatus::SyncTimeout && !cmtg.enabled(kTranscoderA));
  CHECK(r.writes_to(0x60404).empty() && irq.a == 0);
  // A state bit that never clears on disable.
  r.poke(0x6FA88, 0);
  r.define(0x6FA88).on_write([&](uint64_t v) {
    if (v & IntelDisplaySklCmtg::kCtlSyncToPort) r.poke(0x6FA88, IntelDisplaySklCmtg::kCtlEnable | IntelDisplaySklCmtg::kCtlState);
  });
  CHECK(cmtg.enable(kTranscoderA, true, tm, vrr, mn, 0) == CmtgStatus::Ok);
  r.clear_log();
  CHECK(cmtg.disable(kTranscoderA) == CmtgStatus::DisableTimeout && r.writes_to(0x46160).empty() && irq.a == 1);
  r.set_dead(true);
  CHECK(cmtg.enable(kTranscoderA, true, tm, vrr, mn, 0) == CmtgStatus::DeviceNotAnswering);
}

void test_names() {
  for (uint8_t s = 0; s <= uint8_t(VrrStatus::DeviceNotAnswering); ++s) CHECK(vrr_status_name(VrrStatus(s))[0] != '?');
  for (uint8_t s = 0; s <= uint8_t(CmtgStatus::DeviceNotAnswering); ++s) CHECK(cmtg_status_name(CmtgStatus(s))[0] != '?');
}

}  // namespace

int main() {
  test_capable();
  test_compute_13();
  test_compute_12_and_11();
  test_compute_ranges_and_errors();
  test_cmrr();
  test_dc_balance_values();
  test_program_13();
  test_program_11_and_14();
  test_program_30_cmrr();
  test_dc_balance_program();
  test_cmtg_presence();
  test_cmtg_sanitize();
  test_cmtg_enable_disable();
  test_names();
  if (g_failed) {
    printf("IntelDisplaySklVrrTest: %d failures\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklVrrTest: all passed\n");
  return 0;
}
