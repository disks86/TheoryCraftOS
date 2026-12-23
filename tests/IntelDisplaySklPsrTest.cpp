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

// PSR, Panel Replay, ALPM and LOBF (document 12.11.1-12.11.3, 12.11.5): the sink capability read with its defaults and AUX failures,
// the wake times worked out by hand, the mode decision and its refusals, the register values computed by hand per version, and the
// sequences of the source against a register model and a DPCD sink: enable, disable with a state that never goes idle, the
// workarounds and their undoing, pause/resume, front-buffer invalidate/flush, the PSR interrupt (error and post-exit), the sink's
// IRQ_HPD errors, and LOBF.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklDpSink.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPsr.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelDisplaySklDpSink;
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

DisplayInfo info_of(Platform platform, uint8_t version, uint8_t release = 0, Stepping stepping = step('B', 0)) {
  DisplayInfo info;
  info.platform = platform;
  info.version = version;
  info.release = release;
  info.stepping = stepping;
  info.pipe_mask = 0xF;
  info.transcoder_mask = version >= 14 ? 0x0F : 0x1F;
  for (auto& n : info.planes_per_pipe) n = 4;
  return info;
}

// 1080p60: 148.5 MHz, htotal 2200 (14.8 us a line), vtotal 1125.
PsrRequest request_1080p(uint8_t transcoder) {
  PsrRequest q;
  q.pipe = 0, q.transcoder = transcoder, q.port = 0, q.edp = true;
  q.clock_khz = 148500, q.htotal = 2200, q.hdisplay = 1920, q.vdisplay = 1080, q.vtotal = 1125, q.vblank_start = 1080;
  q.port_clock = 540000;
  q.sink.psr = true, q.sink.psr2 = true, q.sink.psr_version = 3;
  q.sink.setup_time_valid = true, q.sink.setup_time_us = 330;
  q.sink.sync_latency = 0;
  q.guardband_lines = 20;
  return q;
}

struct FakePhy final : IPsrPhyHooks {
  std::vector<int> calls;
  void psr_lane_power(uint8_t port, bool may) override { calls.push_back(port * 10 + (may ? 1 : 0)); }
};

// ------------------------------------------------------------------ sink capabilities
void test_sink_caps() {
  FakeIntelDisplaySklDpSink sink;
  PsrSinkCaps caps;
  // Nothing set: no PSR, the defaults.
  sink.fail_read = 0x2009;   // the synchronisation latency is unreadable: 8
  CHECK(read_psr_sink_caps(sink, true, &caps) == PsrStatus::Ok);
  CHECK(!caps.psr && !caps.psr2 && caps.sync_latency == 8 && caps.setup_time_valid && caps.setup_time_us == 330);
  CHECK(caps.su_x_granularity == 4 && caps.su_y_granularity == 4 && !caps.pr);
  sink.fail_read = 0xFFFFFFFF;

  sink.dpcd[0x070] = 3;                  // PSR2 with Y coordinate
  sink.dpcd[0x071] = (5u << 1) | 0x20;   // 55 us, granularity required
  sink.dpcd[0x072] = 0, sink.dpcd[0x073] = 0;   // X 0 -> 4
  sink.dpcd[0x074] = 0;                         // Y 0 -> 1
  sink.dpcd[0x2009] = 0x53;                     // [3:0] = 3
  sink.dpcd[0x02E] = 0x05;                      // ALPM, AUX-less
  CHECK(read_psr_sink_caps(sink, true, &caps) == PsrStatus::Ok);
  CHECK(caps.psr && caps.psr2 && !caps.psr2_early_transport && caps.setup_time_us == 55);
  CHECK(caps.su_x_granularity == 4 && caps.su_y_granularity == 1 && caps.sync_latency == 3);
  CHECK(caps.alpm && caps.alpm_aux_less && !caps.alpm_pm_state_2a);
  sink.dpcd[0x072] = 0x10, sink.dpcd[0x073] = 0x01, sink.dpcd[0x074] = 8;
  CHECK(read_psr_sink_caps(sink, true, &caps) == PsrStatus::Ok);
  CHECK(caps.su_x_granularity == 0x110 && caps.su_y_granularity == 8);
  sink.dpcd[0x070] = 4;
  sink.dpcd[0x071] = 7u << 1;   // reserved setup time code
  CHECK(read_psr_sink_caps(sink, true, &caps) == PsrStatus::Ok);
  CHECK(caps.psr2_early_transport && !caps.setup_time_valid);
  CHECK(caps.su_x_granularity == 4 && caps.su_y_granularity == 4);   // granularity not required: 4 x 4

  // Panel Replay, external DP: only the Panel Replay block is read.
  FakeIntelDisplaySklDpSink dp;
  dp.dpcd[0x0B0] = 0x07;
  dp.dpcd[0x0B1] = (1u << 1) | 0x08 | 0x20 | 0x80;   // DSC full frame only, no async video, granularity required, link off
  dp.dpcd[0x0B2] = 0xFF, dp.dpcd[0x0B3] = 0xFF, dp.dpcd[0x0B4] = 2;
  dp.fail_read = 0x070;   // a DP sink without the eDP block must not be asked for it
  CHECK(read_psr_sink_caps(dp, false, &caps) == PsrStatus::Ok);
  CHECK(caps.pr && caps.pr_su && caps.pr_early_transport && caps.pr_dsc == psrdpcd::kPrDscFullFrameOnly);
  CHECK(caps.pr_async_video_not_supported && caps.pr_link_off_after_as_sdp);
  CHECK(caps.pr_x_granularity == 0xFFFF && caps.pr_y_granularity == 2 && !caps.psr);

  // Truncated: each required read failing.
  for (uint32_t address : {0x070u, 0x071u, 0x02Eu, 0x0B0u, 0x0B1u}) {
    FakeIntelDisplaySklDpSink s;
    s.dpcd[0x070] = 1;
    s.fail_read = address;
    CHECK(read_psr_sink_caps(s, true, &caps) == PsrStatus::AuxFailed);
  }
  FakeIntelDisplaySklDpSink g;
  g.dpcd[0x070] = 2, g.dpcd[0x071] = 0x20;
  g.fail_read = 0x074;
  CHECK(read_psr_sink_caps(g, true, &caps) == PsrStatus::AuxFailed);
  g.fail_read = 0x073;
  CHECK(read_psr_sink_caps(g, true, &caps) == PsrStatus::AuxFailed);
  FakeIntelDisplaySklDpSink p;
  p.dpcd[0x0B0] = 3, p.dpcd[0x0B1] = 0x20;
  p.fail_read = 0x0B4;
  CHECK(read_psr_sink_caps(p, false, &caps) == PsrStatus::AuxFailed);

  // Bit flips in the capability bytes never crash and keep the fields in their ranges.
  for (uint32_t bit = 0; bit < 16; ++bit) {
    FakeIntelDisplaySklDpSink f;
    f.dpcd[0x070 + bit / 8] = uint8_t(1u << (bit % 8));
    f.dpcd[0x0B0 + bit / 8] = uint8_t(1u << (bit % 8));
    CHECK(read_psr_sink_caps(f, true, &caps) == PsrStatus::Ok);
    CHECK(caps.su_x_granularity != 0 && caps.su_y_granularity != 0 && caps.pr_dsc <= 3);
  }
}

// ------------------------------------------------------------------ ALPM
void test_alpm() {
  AlpmInput in;
  in.clock_khz = 148500, in.htotal = 2200, in.port_clock = 540000;
  AlpmParams a;
  // Version 12: I/O wake 10 + 8 + 4 + 20 = 42 us = 2.84 lines -> 3; programmed at least 7.
  CHECK(compute_alpm(info_of(Platform::TigerLake, 12), in, &a) == PsrStatus::Ok);
  CHECK(a.io_wake_us == 42 && a.fast_wake_us == 42 && a.io_wake_lines == 7 && a.fast_wake_lines == 7 && a.entry_check_lines == 0);
  // Version 9: I/O buffer wake 18: 50 us.
  CHECK(compute_alpm(info_of(Platform::Skylake, 9), in, &a) == PsrStatus::Ok);
  CHECK(a.io_wake_us == 50 && a.fast_wake_us == 42);
  in.sync_length_quirk = true;   // precharge 12
  CHECK(compute_alpm(info_of(Platform::TigerLake, 12), in, &a) == PsrStatus::Ok);
  CHECK(a.io_wake_us == 44 && a.fast_wake_us == 44);
  in.sync_length_quirk = false;
  // A fast mode: 594 MHz with htotal 2200 is 3.7 us a line; 50 us = 13.5 -> 14 lines > 8 on version 9, > 12 on 12.
  AlpmInput fast = in;
  fast.clock_khz = 594000;
  CHECK(compute_alpm(info_of(Platform::Skylake, 9), fast, &a) == PsrStatus::WakeTooLong);
  CHECK(compute_alpm(info_of(Platform::TigerLake, 12), fast, &a) == PsrStatus::Ok);   // 42 us = 11.34 -> 12
  CHECK(a.io_wake_lines == 12);
  CHECK(compute_alpm(info_of(Platform::LunarLake, 20), fast, &a) == PsrStatus::Ok);
  CHECK(a.entry_check_lines == 2 + 2);   // 5 us = 1.35 -> 2
  // Version 20 AUX-less at HBR2: cycle 470 ns, silence 130 ns x 540 MHz = 70, half cycle 470 x 540000 / 10^6 / 20 = 12;
  // tps4 = 466 ns, t2 = (8 + 14) x 466 = 10252, wake = 12000 + 470 + 130 + 50000 + 20504 = 83104 ns -> 84 us -> 5.67 -> 6 lines.
  in.aux_less = true;
  CHECK(compute_alpm(info_of(Platform::LunarLake, 20), in, &a) == PsrStatus::Ok);
  CHECK(a.aux_less && a.lfps_cycle_ns == 470 && a.silence_period == 70 && a.lfps_half_cycle == 12);
  CHECK(a.aux_less_wake_us == 84 && a.aux_less_wake_lines == 6 && a.entry_check_lines == 3);
  // RBR: cycle 700 ns; silence 130 x 162 = 21; half 700 x 162000 / 10^6 / 20 = 5.
  in.port_clock = 162000;
  CHECK(compute_alpm(info_of(Platform::LunarLake, 20), in, &a) == PsrStatus::Ok);
  CHECK(a.lfps_cycle_ns == 700 && a.silence_period == 21 && a.lfps_half_cycle == 5);
  // Limits: an AUX-less wake over 63 lines.
  AlpmInput huge = in;
  huge.clock_khz = 2000000, huge.htotal = 1000;
  CHECK(compute_alpm(info_of(Platform::LunarLake, 20), huge, &a) == PsrStatus::WakeTooLong);
  in.port_clock = 0;
  CHECK(compute_alpm(info_of(Platform::LunarLake, 20), in, &a) == PsrStatus::BadMode);
  in.clock_khz = 0;
  CHECK(compute_alpm(info_of(Platform::LunarLake, 20), in, &a) == PsrStatus::BadMode);
}

// ------------------------------------------------------------------ the decision
void test_decision() {
  const DisplayInfo tgl = info_of(Platform::TigerLake, 12);
  PsrConfig c;
  PsrReason why = PsrReason::None;

  // Tiger Lake, transcoder A: PSR2 with selective fetch.
  PsrRequest q = request_1080p(kTranscoderA);
  CHECK(compute_psr(tgl, q, &c, &why) == PsrStatus::Ok);
  CHECK(c.mode == PsrMode::Psr2 && why == PsrReason::None && c.selective_fetch && !c.hw_tracking && c.su);
  CHECK(c.setup_lines == 23 && c.entry_setup_frames == 0 && c.idle_frames == 6 && c.frames_before_su == 2);
  // idle 6 | SU tracking | Y coordinate | frames before SU 2 | TP2 50 us (3) | wake 7 - 5 in [15:13] and [12:10]
  CHECK(c.psr2_ctl == (6u | 1u << 30 | 1u << 25 | 2u << 4 | 3u << 8 | 2u << 13 | 2u << 10));
  CHECK(c.psr_ctl == 0 && c.psr_debug == 0x1E000000u && c.wake_guard_lines == 8);
  CHECK(c.sink_alpm_write && c.sink_alpm == 0x03 && c.sink_psr_cfg == (0x40 | 0x20) && !c.alpm_programmed);
  // Hardware tracking instead (no selective fetch wanted).
  q.selective_fetch = false;
  CHECK(compute_psr(tgl, q, &c, &why) == PsrStatus::Ok);
  CHECK(c.mode == PsrMode::Psr2 && c.hw_tracking && !c.selective_fetch);
  q.hdisplay = 5120 + 4;   // over 5120 x 3200: hardware tracking cannot
  CHECK(compute_psr(tgl, q, &c, &why) == PsrStatus::Ok);
  CHECK(c.mode == PsrMode::Psr1 && why == PsrReason::ModeTooLarge);
  q = request_1080p(kTranscoderA);

  // Transcoder B on Tiger Lake: PSR1 with the VBT times.
  q = request_1080p(kTranscoderB);
  q.vbt.tp1_wakeup_us = 50, q.vbt.tp2_tp3_wakeup_us = 600;
  q.sink_tps3 = true;
  CHECK(compute_psr(tgl, q, &c, &why) == PsrStatus::Ok);
  CHECK(c.mode == PsrMode::Psr1 && why == PsrReason::Transcoder && c.psr2_reason == PsrReason::Transcoder);
  CHECK(c.psr_ctl == 0x01F00ED6u);   // idle 6 | max sleep 0x1F | TP1 100 us | TP2/3 2.5 ms | TP4 0 | TPS3 | CRC
  CHECK(c.sink_psr_cfg == psrdpcd::kEnCfgCrcVerification);

  // Version 11 with the VBT's full link flag: link standby, main link active.
  const DisplayInfo icl = info_of(Platform::IceLake, 11);
  q = request_1080p(kTranscoderEdp);
  q.vbt.full_link = true;
  q.allow_psr2 = false;
  CHECK(compute_psr(icl, q, &c, &why) == PsrStatus::Ok);
  CHECK(c.mode == PsrMode::Psr1 && c.link_standby && (c.psr_ctl & 1u << 27) && (c.sink_psr_cfg & psrdpcd::kEnCfgMainLinkActive));
  CHECK(compute_psr(tgl, q, &c, &why) == PsrStatus::Ok);   // version 12+: never link standby
  CHECK(!c.link_standby && !(c.psr_ctl & 1u << 27));

  // Refusals.
  q = request_1080p(kTranscoderA);
  q.vrr = true;
  CHECK(compute_psr(tgl, q, &c, &why) == PsrStatus::Ok && c.mode == PsrMode::None && why == PsrReason::VrrOn);
  q = request_1080p(kTranscoderA);
  q.edp = false;
  CHECK(compute_psr(tgl, q, &c, &why) == PsrStatus::Ok && c.mode == PsrMode::None && why == PsrReason::NotEdp);
  q = request_1080p(kTranscoderA);
  q.vbt.present = false;
  CHECK(compute_psr(tgl, q, &c, &why) == PsrStatus::Ok && c.mode == PsrMode::None && why == PsrReason::NoVbtPsr);
  q = request_1080p(kTranscoderEdp);
  q.wm_level_disabled = true;
  CHECK(compute_psr(info_of(Platform::Skylake, 9), q, &c, &why) == PsrStatus::Ok && c.mode == PsrMode::None &&
        why == PsrReason::WmLevelDisabled);
  CHECK(compute_psr(tgl, q, &c, &why) == PsrStatus::Ok && c.mode != PsrMode::None);
  q = request_1080p(kTranscoderA);
  q.vtotal = 1080 + 20;   // 23 setup lines in a 20-line blank
  CHECK(compute_psr(tgl, q, &c, &why) == PsrStatus::Ok && c.mode == PsrMode::None && why == PsrReason::SetupTime);
  CHECK(compute_psr(info_of(Platform::LunarLake, 20), q, &c, &why) == PsrStatus::Ok && c.entry_setup_frames == 1);
  CHECK(c.mode == PsrMode::Psr2 && c.psr_ctl == 1u << 16 && c.frames_before_su == 2 && (c.sink_psr_cfg & psrdpcd::kEnCfgFrameCapture));
  q = request_1080p(kTranscoderA);
  q.sink.setup_time_valid = false;
  CHECK(compute_psr(tgl, q, &c, &why) == PsrStatus::Ok && why == PsrReason::BadSetupTime);

  // PSR2 refusals, falling back to PSR1.
  struct Case {
    Platform platform;
    uint8_t version;
    Stepping stepping;
    void (*tweak)(PsrRequest&);
    PsrReason reason;
  } cases[] = {
      {Platform::JasperLake, 11, step('B', 0), [](PsrRequest& r) { r.transcoder = kTranscoderEdp; }, PsrReason::Platform},
      {Platform::AlderLakeP, 13, step('A', 0), [](PsrRequest&) {}, PsrReason::Stepping},
      {Platform::TigerLake, 12, step('B', 0), [](PsrRequest& r) { r.dsc = true; }, PsrReason::Dsc},
      {Platform::TigerLake, 12, step('B', 0), [](PsrRequest& r) { r.pipe_crc = true; }, PsrReason::PipeCrc},
      {Platform::TigerLake, 12, step('B', 0), [](PsrRequest& r) { r.sink.psr2 = false; }, PsrReason::SinkNoPsr2},
      {Platform::TigerLake, 12, step('B', 0), [](PsrRequest& r) { r.sink.su_y_granularity = 3; }, PsrReason::Granularity},
      {Platform::TigerLake, 12, step('B', 0), [](PsrRequest& r) { r.sink.su_x_granularity = 7; }, PsrReason::Granularity},
      {Platform::TigerLake, 12, step('B', 0), [](PsrRequest& r) { r.guardband_lines = 7; }, PsrReason::Guardband},
      {Platform::TigerLake, 12, step('B', 0), [](PsrRequest& r) { r.guardband_lines = 8, r.sdp_prior_scanline = true; },
       PsrReason::Guardband},
      {Platform::MeteorLake, 14, step('B', 0), [](PsrRequest& r) { r.selective_fetch = false; }, PsrReason::NoSelectiveFetch},
      {Platform::AlderLakeP, 13, step('B', 0), [](PsrRequest& r) { r.transcoder = kTranscoderC; }, PsrReason::Transcoder},
      {Platform::Dg2, 13, step('B', 0), [](PsrRequest& r) { r.transcoder = kTranscoderB; }, PsrReason::Transcoder},
  };
  for (const Case& k : cases) {
    q = request_1080p(kTranscoderA);
    k.tweak(q);
    CHECK(compute_psr(info_of(k.platform, k.version, 0, k.stepping), q, &c, &why) == PsrStatus::Ok);
    CHECK(c.mode == PsrMode::Psr1 && why == k.reason);
  }
  // A Y granularity of 2 becomes 4 below ADL-P/14; ADL-P takes it as it is.
  q = request_1080p(kTranscoderA);
  q.sink.su_y_granularity = 2;
  CHECK(compute_psr(tgl, q, &c, &why) == PsrStatus::Ok && c.mode == PsrMode::Psr2 && c.su_y_granularity == 4);
  CHECK(compute_psr(info_of(Platform::AlderLakeP, 13), q, &c, &why) == PsrStatus::Ok && c.su_y_granularity == 2);
  // ADL-P with DSC: allowed, and the slice height must be a multiple of the granularity.
  q.dsc = true, q.dsc_slice_height = 108;
  CHECK(compute_psr(info_of(Platform::AlderLakeP, 13), q, &c, &why) == PsrStatus::Ok && c.mode == PsrMode::Psr2);
  q.sink.su_y_granularity = 8;   // 1080 % 8 = 0, 108 % 8 != 0
  CHECK(compute_psr(info_of(Platform::AlderLakeP, 13), q, &c, &why) == PsrStatus::Ok && why == PsrReason::Granularity);
  // Version 9: eDP transcoder only, hardware tracking with the 3640 x 2304 x 24 limit.
  q = request_1080p(kTranscoderEdp);
  CHECK(compute_psr(info_of(Platform::Skylake, 9), q, &c, &why) == PsrStatus::Ok && c.mode == PsrMode::Psr2 && c.hw_tracking);
  CHECK((c.psr2_ctl & (3u << 13 | 3u << 11)) == (1u << 13 | 1u << 11));   // 8 - 7 in both fields
  q.pipe_bpp = 30;
  CHECK(compute_psr(info_of(Platform::Skylake, 9), q, &c, &why) == PsrStatus::Ok && why == PsrReason::ModeTooLarge);

  // DC3CO allowed: idle frames 0 in PSR2.
  q = request_1080p(kTranscoderA);
  q.dc3co_allowed = true;
  CHECK(compute_psr(tgl, q, &c, &why) == PsrStatus::Ok && (c.psr2_ctl & 0xF) == 0);
  // Idle frames: the VBT's and the latency's.
  q = request_1080p(kTranscoderA);
  q.vbt.idle_frames = 9;
  CHECK(compute_psr(tgl, q, &c, &why) == PsrStatus::Ok && c.idle_frames == 9);
  q.sink.sync_latency = 15;
  CHECK(compute_psr(tgl, q, &c, &why) == PsrStatus::Ok && c.idle_frames == 15 && c.frames_before_su == 15);

  // DCPR latency reporting: a watermark level disabled (11-14), a vblank start other than vdisplay (12).
  q = request_1080p(kTranscoderA);
  q.vblank_start = 1082;
  CHECK(compute_psr(tgl, q, &c, &why) == PsrStatus::Ok && c.dcpr_latency_removed);
  CHECK(compute_psr(info_of(Platform::AlderLakeP, 13), q, &c, &why) == PsrStatus::Ok && !c.dcpr_latency_removed);
  q.wm_level_disabled = true;
  CHECK(compute_psr(info_of(Platform::AlderLakeP, 13), q, &c, &why) == PsrStatus::Ok && c.dcpr_latency_removed);

  // Bad input.
  q = request_1080p(kTranscoderA);
  q.htotal = 0;
  CHECK(compute_psr(tgl, q, &c, &why) == PsrStatus::BadMode);
  q = request_1080p(kTranscoderEdp);
  CHECK(compute_psr(info_of(Platform::MeteorLake, 14), q, &c, &why) == PsrStatus::NoSuchTranscoder);
}

void test_panel_replay_decision() {
  const DisplayInfo lnl = info_of(Platform::LunarLake, 20);
  PsrConfig c;
  PsrReason why = PsrReason::None;
  PsrRequest q = request_1080p(kTranscoderA);
  q.sink.pr = true, q.sink.pr_su = true, q.sink.pr_dsc = psrdpcd::kPrDscSupported;
  CHECK(compute_psr(lnl, q, &c, &why) == PsrStatus::Ok);
  CHECK(c.mode == PsrMode::PanelReplay && c.su && c.selective_fetch && !c.early_transport && c.alpm_programmed);
  CHECK(c.alpm.aux_less_wake_lines == 6 && c.alpm_ctl == 0xC0030006u);
  CHECK(c.port_alpm_ctl == 0x80F00046u && c.port_alpm_lfps_ctl == 0x030C0C0Cu && c.pr_alpm_ctl == 1u);
  CHECK(c.sink_alpm == 0x07 && c.sink_pr_cfg == 0x7B && c.sink_pr_cfg2 == 0x02 && c.psr2_ctl == 0);
  CHECK(c.psr_debug == (1u << 25 | 1u << 26 | 1u << 27));
  // eDP Panel Replay not with UHBR, not with HDCP, not on pipe C: PSR2 then.
  PsrRequest u = q;
  u.uhbr = true;
  CHECK(compute_psr(lnl, u, &c, &why) == PsrStatus::Ok && c.mode == PsrMode::Psr2);
  CHECK(c.wa_pkgc_block && (c.psr2_ctl & 0xF) == 0 && c.alpm_ctl == (1u << 28 | 2u << 8 | 3u << 16));
  u = q, u.hdcp = true;
  CHECK(compute_psr(lnl, u, &c, &why) == PsrStatus::Ok && c.mode == PsrMode::Psr2);
  u = q, u.pipe = kPipeC;
  CHECK(compute_psr(lnl, u, &c, &why) == PsrStatus::Ok);
  CHECK(c.mode == PsrMode::Psr2);
  // Guard band too small for the AUX-less wake (6 lines): Panel Replay dropped, and too small for PSR2's I/O wake (7): PSR1.
  u = q, u.guardband_lines = 5;
  CHECK(compute_psr(lnl, u, &c, &why) == PsrStatus::Ok && c.mode == PsrMode::Psr1 && why == PsrReason::Guardband);
  u.guardband_lines = 6;
  CHECK(compute_psr(lnl, u, &c, &why) == PsrStatus::Ok && c.mode == PsrMode::PanelReplay);
  u.set_context_latency = 1;
  CHECK(compute_psr(lnl, u, &c, &why) == PsrStatus::Ok && c.mode == PsrMode::Psr1);
  // eDP Panel Replay below 20: the source cannot.
  CHECK(compute_psr(info_of(Platform::MeteorLake, 14), q, &c, &why) == PsrStatus::Ok && c.mode == PsrMode::Psr2);
  // External DP: DG2 (no SU below 14) and Meteor Lake (SU).
  PsrRequest dp = q;
  dp.edp = false;
  CHECK(compute_psr(info_of(Platform::Dg2, 13), dp, &c, &why) == PsrStatus::Ok);
  CHECK(c.mode == PsrMode::PanelReplay && !c.su && !c.alpm_programmed && !c.sink_alpm_write && c.psr_debug == (1u << 25));
  CHECK(compute_psr(info_of(Platform::MeteorLake, 14), dp, &c, &why) == PsrStatus::Ok && c.mode == PsrMode::PanelReplay && c.su);
  CHECK(compute_psr(info_of(Platform::TigerLake, 12), dp, &c, &why) == PsrStatus::Ok && c.mode == PsrMode::None && why == PsrReason::NotEdp);
  // DSC: full frame only -> no SU; not supported -> no Panel Replay.
  dp.dsc = true, dp.dsc_slice_height = 108;
  dp.sink.pr_dsc = psrdpcd::kPrDscFullFrameOnly;
  CHECK(compute_psr(info_of(Platform::MeteorLake, 14), dp, &c, &why) == PsrStatus::Ok && c.mode == PsrMode::PanelReplay && !c.su);
  dp.sink.pr_dsc = psrdpcd::kPrDscNotSupported;
  CHECK(compute_psr(info_of(Platform::MeteorLake, 14), dp, &c, &why) == PsrStatus::Ok && c.mode == PsrMode::None);
  // Early transport and the sink's PR_ALPM_CTL bits; version 35 AS SDP skip frames.
  dp = q;
  dp.sink.pr_early_transport = true, dp.sink.pr_async_video_not_supported = true, dp.sink.pr_link_off_after_as_sdp = true;
  dp.dc3co_allowed = true;
  CHECK(compute_psr(lnl, dp, &c, &why) == PsrStatus::Ok && c.early_transport && (c.sink_pr_cfg & 0x80) && c.psr2_ctl == 1u << 27);
  CHECK(c.pr_alpm_ctl == (1u | 1u << 4 | 1u << 6 | 1u << 7));
  dp.as_sdp_skip_frames = 1;
  CHECK(compute_psr(info_of(Platform::NovaLake, 35), dp, &c, &why) == PsrStatus::Ok && c.pr_alpm_ctl == (1u | 1u << 6 | 1u << 16));
  // Full-line X granularity is the width.
  dp = q;
  dp.sink.pr_x_granularity = 0xFFFF;
  CHECK(compute_psr(lnl, dp, &c, &why) == PsrStatus::Ok && c.su && c.su_x_granularity == 1920);
}

void test_pieces() {
  CHECK(psr1_tp_code(0) == 3 && psr1_tp_code(100) == 1 && psr1_tp_code(101) == 0 && psr1_tp_code(500) == 0 && psr1_tp_code(501) == 2);
  CHECK(psr2_tp2_code(50) == 3 && psr2_tp2_code(51) == 1 && psr2_tp2_code(500) == 0 && psr2_tp2_code(501) == 2);
  const DisplayInfo adlp = info_of(Platform::AlderLakeP, 13);
  CHECK(psr2_wake_fields(adlp, 5, 6) == (2u << 13 | 1u << 10));
  CHECK(psr2_wake_fields(adlp, 9, 12) == (6u << 13 | 7u << 10));
  CHECK(psr2_wake_fields(info_of(Platform::TigerLake, 12), 9, 12) == (4u << 13 | 7u << 10));
  CHECK(psr2_wake_fields(info_of(Platform::LunarLake, 20), 40, 12) == 35u << 13);
  CHECK(psr2_wake_fields(info_of(Platform::Skylake, 9), 8, 7) == (0u << 13 | 1u << 11));
  CHECK(psr_legacy_irq_shift(kTranscoderEdp) == 0 && psr_legacy_irq_shift(kTranscoderA) == 8 && psr_legacy_irq_shift(kTranscoderC) == 24);
  CHECK(dcpr_latency_removed_bit(0) == 1u << 23 && dcpr_latency_removed_bit(3) == 1u << 31 && dcpr_latency_removed_bit(4) == 0);
  CHECK(psr2_transcoder_ok(info_of(Platform::Skylake, 9), kTranscoderEdp) && !psr2_transcoder_ok(info_of(Platform::Skylake, 9), kTranscoderA));
  CHECK(psr_hw_tracking(info_of(Platform::Dg2, 13)) && !psr_hw_tracking(adlp) && !psr_hw_tracking(info_of(Platform::MeteorLake, 14)));
  CHECK(panel_replay_source(info_of(Platform::Dg2, 13), false, 0) && !panel_replay_source(adlp, false, 0));
  CHECK(psr_us_to_lines(42, 148500, 2200) == 3 && psr_us_to_lines(330, 148500, 2200) == 23);

  // LOBF
  const DisplayInfo lnl = info_of(Platform::LunarLake, 20);
  AlpmParams a;
  a.io_wake_lines = 7, a.entry_check_lines = 3;
  LobfInput in;
  in.edp = true, in.fixed_refresh_tg = true, in.as_sdp = true, in.sink_alpm = true;
  in.vblank_lines = 45, in.guardband_lines = 20, in.set_context_latency = 2, in.vtotal = 1125, in.vsync_start = 1120;
  CHECK(lobf_allowed(lnl, in, a));                  // 45 - 22 = 23 > 3; 22 > 5 + 7
  CHECK(!lobf_allowed(info_of(Platform::MeteorLake, 14), in, a));
  LobfInput t = in;
  t.psr = true;
  CHECK(!lobf_allowed(lnl, t, a));
  t = in, t.vsync_start = 1110;                     // 22 > 15 + 7 fails
  CHECK(!lobf_allowed(lnl, t, a));
  t = in, t.vblank_lines = 25;                      // 25 - 22 = 3, not greater than 3
  CHECK(!lobf_allowed(lnl, t, a));
  t = in, t.as_sdp = false;
  CHECK(!lobf_allowed(lnl, t, a));
}

// ------------------------------------------------------------------ the source
struct Rig {
  RegisterModel r{"display", 0x200000};
  FakeDriverTime time;
  FakeIntelDisplaySklDpSink sink;
  FakePhy phy;
  DisplayInfo info;
  IntelDisplaySklPsr psr;
  explicit Rig(const DisplayInfo& i) : info(i), psr(r, time, info, sink, &phy) {}
};

void test_enable_psr2_tgl() {
  Rig rig(info_of(Platform::TigerLake, 12));
  PsrConfig c;
  CHECK(compute_psr(rig.info, request_1080p(kTranscoderA), &c) == PsrStatus::Ok && c.mode == PsrMode::Psr2);
  CHECK(rig.psr.enable(c) == PsrStatus::Ok);
  CHECK(rig.psr.enabled() && rig.psr.active() && rig.psr.mode() == PsrMode::Psr2);
  // The sink: ALPM, then PSR_EN_CFG without and with the enable, then D0.
  CHECK(rig.sink.writes_to(0x116) == std::vector<uint8_t>{0x03});
  CHECK(rig.sink.writes_to(0x170) == (std::vector<uint8_t>{0x60, 0x61}));
  CHECK(rig.sink.writes_to(0x600) == std::vector<uint8_t>{0x01});
  CHECK(rig.sink.log.front().address == 0x116);
  // The source.
  CHECK(rig.r.peek(0x60860) == 0x1E000000u);   // PSR_DEBUG
  CHECK(rig.r.peek(0x60814) == 0x3u);          // TRANS_PSR_IMR: error unmasked
  CHECK(rig.r.peek(0x42080) == 0x2u);          // CHICKEN_PAR1_1: ignore HW tracking with selective fetch
  CHECK(rig.r.peek(0x60910) == 1u << 31);      // PSR2_MAN_TRK_CTL enabled before PSR2
  CHECK(rig.r.peek(0x60900) == (c.psr2_ctl | 1u << 31));
  CHECK(rig.r.wrote_in_order({{0x60860, 0x1E000000u}, {0x60910, 1u << 31}, {0x60900, c.psr2_ctl | 1u << 31}}));
  CHECK(rig.r.writes_to(0x60A70).empty());     // TRANS_PUSH only on 20+
  CHECK(rig.phy.calls.empty());                // not DG2

  // wait_for_update: below deep sleep at once; a PSR2 stuck in deep sleep times out after 50 ms.
  CHECK(rig.psr.wait_for_update() == PsrStatus::Ok);
  rig.r.poke(0x60940, 0x80000000u);
  const uint64_t t0 = rig.time.now_us();
  CHECK(rig.psr.wait_for_update() == PsrStatus::Timeout);
  CHECK(rig.time.now_us() - t0 >= 50'000);
  rig.r.poke(0x60940, 0);

  // Front-buffer: invalidate switches to continuous full frame and forces an update; flush goes back to a single full frame.
  CHECK(rig.psr.invalidate() == PsrStatus::Ok && rig.psr.continuous_full_frame());
  CHECK(rig.r.peek(0x60910) == 0x8000000Eu && rig.r.writes_to(0x700AC).size() == 1);
  CHECK(rig.psr.flush() == PsrStatus::Ok && !rig.psr.continuous_full_frame());
  CHECK(rig.r.peek(0x60910) == 0x8000000Au && rig.r.writes_to(0x700AC).size() == 2);

  // Pause/resume nest.
  CHECK(rig.psr.pause() == PsrStatus::Ok && !rig.psr.active() && !(rig.r.peek(0x60900) & 1u << 31));
  const uint64_t n = rig.r.writes_to(0x60900).size();
  CHECK(rig.psr.pause() == PsrStatus::Ok && rig.r.writes_to(0x60900).size() == n);
  CHECK(rig.psr.resume() == PsrStatus::Ok && !rig.psr.active());
  CHECK(rig.psr.resume() == PsrStatus::Ok && rig.psr.active() && (rig.r.peek(0x60900) & 1u << 31));
  CHECK(rig.psr.resume() == PsrStatus::Ok);   // an extra resume is harmless

  // Disable: exit, wait, sink off.
  CHECK(rig.psr.disable() == PsrStatus::Ok && !rig.psr.enabled() && !(rig.r.peek(0x60900) & 1u << 31));
  CHECK(rig.sink.writes_to(0x170).back() == 0 && rig.sink.writes_to(0x116).back() == 0);
  CHECK(rig.psr.disable() == PsrStatus::NotEnabled);
  CHECK(rig.psr.pause() == PsrStatus::NotEnabled && rig.psr.invalidate() == PsrStatus::NotEnabled);

  // A state that never reaches idle: Timeout after 2 s, but everything else is undone.
  CHECK(rig.psr.enable(c) == PsrStatus::Ok);
  rig.r.poke(0x60940, 0x30000000u);
  const uint64_t t1 = rig.time.now_us();
  CHECK(rig.psr.disable() == PsrStatus::Timeout && !rig.psr.enabled());
  CHECK(rig.time.now_us() - t1 >= 2'000'000);
  rig.r.poke(0x60940, 0);

  // Hardware tracking clears CHICKEN_PAR1_1's bit and writes PSR2_MAN_TRK_CTL = 0.
  PsrRequest q = request_1080p(kTranscoderA);
  q.selective_fetch = false;
  CHECK(compute_psr(rig.info, q, &c) == PsrStatus::Ok && c.hw_tracking);
  CHECK(rig.psr.enable(c) == PsrStatus::Ok);
  CHECK(rig.r.peek(0x42080) == 0 && rig.r.peek(0x60910) == 0);
  // Without selective fetch, invalidate exits and flush re-activates.
  CHECK(rig.psr.invalidate() == PsrStatus::Ok && !rig.psr.active());
  CHECK(rig.psr.flush() == PsrStatus::Ok && rig.psr.active());
  CHECK(rig.psr.disable() == PsrStatus::Ok);

  // An AUX failure in the sink enable: nothing enabled on the source.
  rig.sink.fail_write = 0x600;
  const uint64_t before = rig.r.writes_to(0x60900).size();
  CHECK(rig.psr.enable(c) == PsrStatus::AuxFailed && !rig.psr.enabled());
  CHECK(rig.r.writes_to(0x60900).size() == before);
  rig.sink.fail_write = 0xFFFFFFFF;
  // A dead device.
  rig.r.set_dead(true);
  CHECK(rig.psr.enable(c) == PsrStatus::DeviceNotAnswering);
  rig.r.set_dead(false);
  // Mode None: Ok, nothing.
  PsrConfig none;
  CHECK(rig.psr.enable(none) == PsrStatus::Ok && !rig.psr.enabled());
}

void test_psr1_legacy_and_irq() {
  Rig rig(info_of(Platform::Skylake, 9));
  PsrRequest q = request_1080p(kTranscoderEdp);
  q.allow_psr2 = false;
  PsrConfig c;
  CHECK(compute_psr(rig.info, q, &c) == PsrStatus::Ok && c.mode == PsrMode::Psr1);
  rig.r.poke(0x6F800, 1u << 29 | 0xF);   // bit 29 is kept, the rest replaced
  CHECK(rig.psr.enable(c) == PsrStatus::Ok);
  CHECK(rig.r.peek(0x6F800) == (1u << 29 | c.psr_ctl | 1u << 31));
  CHECK(rig.r.peek(0x6F860) == (0x1E000000u | 1u << 16));   // + DISP_REG_WRITE on 9-10
  CHECK((rig.r.peek(0x64834) & 7u) == 3u);                   // EDP_PSR_IMR, eDP bits at 0
  CHECK(rig.sink.writes_to(0x116).empty());                  // no ALPM for PSR1
  CHECK(rig.sink.writes_to(0x170) == (std::vector<uint8_t>{0x04, 0x05}));
  // Post-exit: PSR_EVENT read and written back.
  rig.r.poke(0x6F848, 0x200);
  PsrEvent e;
  CHECK(rig.psr.handle_interrupt(1u << 1, &e) == PsrStatus::Ok && e.post_exit && e.exit_reason == 0x200);
  CHECK(rig.r.writes_to(0x6F848) == std::vector<uint64_t>{0x200});
  // Bits of another transcoder are not ours.
  CHECK(rig.psr.handle_interrupt(4u << 8, &e) == PsrStatus::Ok && !e.error && rig.psr.enabled());
  // Error: masked, disabled, kept off.
  CHECK(rig.psr.handle_interrupt(1u << 2, &e) == PsrStatus::KeptOff && e.error);
  CHECK(!rig.psr.enabled() && rig.psr.kept_off() && (rig.r.peek(0x64834) & 4u));
  CHECK(!(rig.r.peek(0x6F800) & 1u << 31));
  CHECK(rig.psr.flush() == PsrStatus::KeptOff && rig.psr.resume() == PsrStatus::Ok);
  CHECK(rig.psr.pause() == PsrStatus::NotEnabled);
  CHECK(rig.psr.resume() == PsrStatus::Ok);   // nothing was paused
  // A new enable clears it.
  CHECK(rig.psr.enable(c) == PsrStatus::Ok && !rig.psr.kept_off() && rig.psr.active());
}

void test_short_pulse() {
  Rig rig(info_of(Platform::TigerLake, 12));
  PsrConfig c;
  CHECK(compute_psr(rig.info, request_1080p(kTranscoderA), &c) == PsrStatus::Ok);
  bool off = false;
  CHECK(rig.psr.handle_short_pulse(&off) == PsrStatus::NotEnabled);
  CHECK(rig.psr.enable(c) == PsrStatus::Ok);
  CHECK(rig.psr.handle_short_pulse(&off) == PsrStatus::Ok && !off && rig.psr.enabled());
  // RFB storage error: written back, disabled.
  rig.sink.dpcd[0x2006] = 0x02;
  CHECK(rig.psr.handle_short_pulse(&off) == PsrStatus::Ok && off && rig.psr.kept_off());
  CHECK(rig.sink.writes_to(0x2006) == std::vector<uint8_t>{0x02});
  rig.sink.dpcd[0x2006] = 0;
  // Sink internal error.
  CHECK(rig.psr.enable(c) == PsrStatus::Ok);
  rig.sink.dpcd[0x2008] = 7;
  CHECK(rig.psr.handle_short_pulse(&off) == PsrStatus::Ok && off);
  rig.sink.dpcd[0x2008] = 1;
  // ALPM lock time-out: written back.
  CHECK(rig.psr.enable(c) == PsrStatus::Ok);
  rig.sink.dpcd[0x200B] = 1;
  CHECK(rig.psr.handle_short_pulse(&off) == PsrStatus::Ok && off && rig.sink.writes_to(0x200B) == std::vector<uint8_t>{1});
  rig.sink.dpcd[0x200B] = 0;
  // Capabilities changed.
  CHECK(rig.psr.enable(c) == PsrStatus::Ok);
  rig.sink.dpcd[0x2007] = 1;
  CHECK(rig.psr.handle_short_pulse(&off) == PsrStatus::Ok && off);
  rig.sink.dpcd[0x2007] = 0;
  // An unreadable status: AuxFailed, still enabled.
  CHECK(rig.psr.enable(c) == PsrStatus::Ok);
  rig.sink.fail_read = 0x2006;
  CHECK(rig.psr.handle_short_pulse(&off) == PsrStatus::AuxFailed && rig.psr.enabled());
}

void test_panel_replay_lnl() {
  Rig rig(info_of(Platform::LunarLake, 20));
  PsrRequest q = request_1080p(kTranscoderA);
  q.sink.pr = true, q.sink.pr_su = true, q.sink.pr_dsc = psrdpcd::kPrDscSupported;
  q.dp_tunnel_pr = true;
  PsrConfig c;
  CHECK(compute_psr(rig.info, q, &c) == PsrStatus::Ok && c.mode == PsrMode::PanelReplay);
  rig.r.poke(0x16FA2C, 0x1234);
  CHECK(rig.psr.enable(c) == PsrStatus::Ok);
  CHECK(rig.sink.writes_to(0x116) == std::vector<uint8_t>{0x07});
  CHECK(rig.sink.writes_to(0x1B0) == std::vector<uint8_t>{0x7B} && rig.sink.writes_to(0x1B1) == std::vector<uint8_t>{0x02});
  CHECK(rig.sink.writes_to(0x11A) == std::vector<uint8_t>{0x00} && rig.sink.writes_to(0x170).empty());
  CHECK(rig.r.peek(0x60950) == 0xC0030006u && rig.r.peek(0x16FA2C) == 0x80F00046u && rig.r.peek(0x16FA30) == 0x030C0C0Cu);
  CHECK(rig.r.peek(0x60948) == 1u && (rig.r.peek(0x60A70) & 1u << 16));
  CHECK(rig.r.peek(0x600A0) == (1u << 30 | 1u << 26) && (rig.r.peek(0x60910) & 1u << 13));
  CHECK(rig.r.writes_to(0x60900) == std::vector<uint64_t>{0});
  CHECK(rig.r.peek(0x5F1D0) == 0);   // Wa_16025596647 is for PSR, not Panel Replay
  CHECK(rig.psr.disable() == PsrStatus::Ok);
  CHECK(!(rig.r.peek(0x600A0) & 1u << 30) && !(rig.r.peek(0x60950) & (1u << 31 | 1u << 29)));
  CHECK(rig.sink.writes_to(0x1B0).back() == 0 && rig.sink.writes_to(0x116).back() == 0);
  // Version 20 flush with selective fetch writes LNL_SFF_CTL.
  CHECK(rig.psr.enable(c) == PsrStatus::Ok);
  CHECK(rig.psr.flush() == PsrStatus::Ok && rig.r.peek(0x60918) == 1u && rig.r.writes_to(0x700AC).size() == 1);
  // Invalidate exits on 20+; flush re-activates.
  CHECK(rig.psr.invalidate() == PsrStatus::Ok && !rig.psr.active());
  CHECK(rig.psr.flush() == PsrStatus::Ok && rig.psr.active());
}

void test_workarounds() {
  // ADL-P PSR2: CHICKEN_TRANS bit 18 and CLKGATE_DIS_MISC bit 21, undone on disable.
  {
    Rig rig(info_of(Platform::AlderLakeP, 13));
    PsrConfig c;
    CHECK(compute_psr(rig.info, request_1080p(kTranscoderB), &c) == PsrStatus::Ok && c.mode == PsrMode::Psr2);
    CHECK(rig.psr.enable(c) == PsrStatus::Ok);
    CHECK((rig.r.peek(0x420C4) & 1u << 18) && (rig.r.peek(0x46534) & 1u << 21));
    CHECK(rig.r.writes_to(0x42080).empty());   // no hardware tracking on ADL-P: CHICKEN_PAR1_1 untouched
    CHECK(rig.psr.disable() == PsrStatus::Ok);
    CHECK(!(rig.r.peek(0x420C4) & 1u << 18) && !(rig.r.peek(0x46534) & 1u << 21));
  }
  // MTL A0: CHICKEN_TRANS (version 14 offset) bit 18, MTL_CLKGATE_DIS_TRANS bit 7.
  {
    Rig rig(info_of(Platform::MeteorLake, 14, 0, step('A', 0)));
    PsrConfig c;
    CHECK(compute_psr(rig.info, request_1080p(kTranscoderA), &c) == PsrStatus::Ok && c.mode == PsrMode::Psr2);
    CHECK(rig.psr.enable(c) == PsrStatus::Ok);
    CHECK((rig.r.peek(0x604E0) & 1u << 18) && (rig.r.peek(0x604E8) & 1u << 7) && !(rig.r.peek(0x46534) & 1u << 21));
  }
  // Skylake PSR2: CHICKEN_TRANS of the eDP transcoder bits 12 and 15.
  {
    Rig rig(info_of(Platform::Skylake, 9));
    PsrConfig c;
    CHECK(compute_psr(rig.info, request_1080p(kTranscoderEdp), &c) == PsrStatus::Ok && c.mode == PsrMode::Psr2);
    CHECK(rig.psr.enable(c) == PsrStatus::Ok);
    CHECK(rig.r.peek(0x420CC) == (1u << 12 | 1u << 15));
  }
  // Lunar Lake PSR2: Wa_16025596647 blocks package C-states on the pipe; TRANS_PUSH frame change; ALPM.
  {
    Rig rig(info_of(Platform::LunarLake, 20));
    PsrConfig c;
    CHECK(compute_psr(rig.info, request_1080p(kTranscoderA), &c) == PsrStatus::Ok && c.mode == PsrMode::Psr2 && c.wa_pkgc_block);
    CHECK(rig.psr.enable(c) == PsrStatus::Ok);
    CHECK(rig.r.peek(0x5F1D0) == 1u << 31 && (rig.r.peek(0x60A70) & 1u << 16));
    CHECK(rig.r.peek(0x60950) == c.alpm_ctl && rig.r.peek(0x16FA2C) == 0 && rig.r.peek(0x16FA30) == 0);
    CHECK(rig.psr.disable() == PsrStatus::Ok && rig.r.peek(0x5F1D0) == 0);
  }
  // Nova Lake PSR2 without early transport: DCPR_4 bit 24.
  {
    Rig rig(info_of(Platform::NovaLake, 35));
    PsrConfig c;
    CHECK(compute_psr(rig.info, request_1080p(kTranscoderA), &c) == PsrStatus::Ok && c.mode == PsrMode::Psr2 && !c.wa_pkgc_block);
    CHECK(rig.psr.enable(c) == PsrStatus::Ok && (rig.r.peek(0x454A0) & 1u << 24));
    CHECK(rig.psr.disable() == PsrStatus::Ok && !(rig.r.peek(0x454A0) & 1u << 24));
  }
  // Tiger Lake with a disabled watermark level: DCPR_1 latency reporting removed for pipe A.
  {
    Rig rig(info_of(Platform::TigerLake, 12));
    PsrRequest q = request_1080p(kTranscoderA);
    q.wm_level_disabled = true;
    PsrConfig c;
    CHECK(compute_psr(rig.info, q, &c) == PsrStatus::Ok && c.dcpr_latency_removed);
    CHECK(rig.psr.enable(c) == PsrStatus::Ok && (rig.r.peek(0x46430) & 1u << 23));
    CHECK(rig.psr.disable() == PsrStatus::Ok && !(rig.r.peek(0x46430) & 1u << 23));
  }
  // DG2 eDP: the Synopsys PHY's PSR lane state on enable and disable.
  {
    Rig rig(info_of(Platform::Dg2, 13));
    PsrConfig c;
    PsrRequest q = request_1080p(kTranscoderA);
    q.port = 2;
    CHECK(compute_psr(rig.info, q, &c) == PsrStatus::Ok && c.mode == PsrMode::Psr2);
    CHECK(rig.psr.enable(c) == PsrStatus::Ok && rig.psr.disable() == PsrStatus::Ok);
    CHECK(rig.phy.calls == (std::vector<int>{21, 20}));
  }
}

void test_lobf() {
  Rig rig(info_of(Platform::LunarLake, 20));
  AlpmInput in;
  in.clock_khz = 148500, in.htotal = 2200;
  AlpmParams a;
  CHECK(compute_alpm(rig.info, in, &a) == PsrStatus::Ok);
  CHECK(rig.psr.disable_lobf() == PsrStatus::NotEnabled);
  CHECK(rig.psr.enable_lobf(kTranscoderA, 0, a) == PsrStatus::Ok);
  CHECK(rig.r.peek(0x60950) == (1u << 28 | 2u << 8 | 3u << 16 | 1u << 29));
  CHECK(rig.sink.writes_to(0x116) == std::vector<uint8_t>{0x03});
  CHECK(rig.psr.disable_lobf() == PsrStatus::Ok);
  CHECK(rig.r.peek(0x60950) == (1u << 28 | 2u << 8 | 3u << 16) && rig.sink.writes_to(0x116).back() == 0);
  Rig old(info_of(Platform::MeteorLake, 14));
  CHECK(old.psr.enable_lobf(kTranscoderA, 0, a) == PsrStatus::NotPossible);
  rig.sink.fail_write = 0x116;
  CHECK(rig.psr.enable_lobf(kTranscoderA, 0, a) == PsrStatus::AuxFailed);
}

}  // namespace

int main() {
  test_sink_caps();
  test_alpm();
  test_decision();
  test_panel_replay_decision();
  test_pieces();
  test_enable_psr2_tgl();
  test_psr1_legacy_and_irq();
  test_short_pulse();
  test_panel_replay_lnl();
  test_workarounds();
  test_lobf();
  if (g_failed) {
    printf("IntelDisplaySklPsrTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklPsrTest: passed\n");
  return 0;
}
