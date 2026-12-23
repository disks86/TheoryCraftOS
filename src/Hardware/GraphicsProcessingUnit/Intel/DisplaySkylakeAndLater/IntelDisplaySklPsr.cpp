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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPsr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklTranscoder.hpp"

namespace hardware::intel_display_skl {

namespace {
constexpr uint32_t kNoReg = 0xFFFFFFFFu;
constexpr uint32_t kPsrCtlEnable = 1u << 31, kPsrCtlKeep = 1u << 29;
constexpr uint32_t kPsr2CtlEnable = 1u << 31, kPsr2SuTracking = 1u << 30, kPsr2BlockCount3 = 1u << 28, kPsr2EarlyTransport = 1u << 27,
                   kPsr2YCoordinate = 1u << 25, kPsr2SdpScanline = 1u << 25;
constexpr uint32_t kPsrStateMask = 7u << 29, kPsr2StateMask = 0xFu << 28, kPsr2DeepSleep = 1u << 31;
constexpr uint32_t kIrqPreEntry = 1u << 0, kIrqPostExit = 1u << 1, kIrqError = 1u << 2;
constexpr uint32_t kAlpmEnable = 1u << 31, kAlpmAuxLess = 1u << 30, kAlpmLobf = 1u << 29, kAlpmExtFastWake = 1u << 28;
constexpr uint32_t kPortAlpmAuxLess = 1u << 31;
constexpr uint32_t kLfpsCycles = 10;
// PSR_DEBUG mask bits (12.11.3)
constexpr uint32_t kDbgMaxSleep = 1u << 28, kDbgLpsp = 1u << 27, kDbgMemup = 1u << 26, kDbgHpd = 1u << 25, kDbgDispRegWrite = 1u << 16;

constexpr uint64_t div_round_up(uint64_t a, uint64_t b) { return (a + b - 1) / b; }
constexpr uint32_t max_u32(uint32_t a, uint32_t b) { return a > b ? a : b; }
constexpr uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }

bool adlp_or_14(const DisplayInfo& info) { return info.platform == Platform::AlderLakeP || info.version >= 14; }
bool mtl_a0_b0(const DisplayInfo& info) {
  return info.platform == Platform::MeteorLake && info.stepping.known() && info.stepping.code() < step('B', 1).code();
}
// Wa_16025596647: version 20 and 30.00 A-step.
bool wa_pkgc(const DisplayInfo& info) {
  return info.version == 20 || (info.version == 30 && info.release == 0 && info.stepping.letter == 'A' && !info.stepping.future);
}
uint32_t psr_ctl_reg(uint8_t t) { return trans_reg(0x60800, t); }
uint32_t psr2_ctl_reg(uint8_t t) { return trans_reg(0x60900, t); }
uint32_t psr_status_reg(uint8_t t) { return trans_reg(0x60840, t); }
uint32_t psr2_status_reg(uint8_t t) { return trans_reg(0x60940, t); }
uint32_t psr_debug_reg(uint8_t t) { return trans_reg(0x60860, t); }
uint32_t psr_event_reg(uint8_t t) { return trans_reg(0x60848, t); }
uint32_t man_trk_reg(uint8_t t) { return trans_reg(0x60910, t); }
uint32_t alpm_ctl_reg(uint8_t t) { return trans_reg(0x60950, t); }
uint32_t pr_alpm_ctl_reg(uint8_t t) { return trans_reg(0x60948, t); }
uint32_t trans_push_reg(uint8_t t) { return trans_reg(0x60A70, t); }
uint32_t trans_dp2_ctl_reg(uint8_t t) { return trans_reg(0x600A0, t); }
uint32_t mtl_clkgate_trans_reg(uint8_t t) { return trans_reg(0x604E8, t); }

bool read_byte(IDpcdAux& aux, uint32_t address, uint8_t* out) {
  uint8_t b[1] = {};
  if (!aux.dpcd_read(address, ByteView(b))) [[unlikely]] return false;
  *out = b[0];
  return true;
}
bool write_byte(IDpcdAux& aux, uint32_t address, uint8_t value) {
  const uint8_t b[1] = {value};
  return aux.dpcd_write(address, ConstByteView(b));
}
bool read_u16(IDpcdAux& aux, uint32_t address, uint16_t* out) {
  uint8_t b[2] = {};
  if (!aux.dpcd_read(address, ByteView(b))) [[unlikely]] return false;
  *out = uint16_t(b[0] | b[1] << 8);
  return true;
}
}  // namespace

const char* psr_status_name(PsrStatus status) {
  switch (status) {
    case PsrStatus::Ok: return "ok";
    case PsrStatus::NotPossible: return "not possible for this configuration";
    case PsrStatus::NoSuchTranscoder: return "no such transcoder";
    case PsrStatus::BadMode: return "unusable mode";
    case PsrStatus::AuxFailed: return "DPCD transfer failed";
    case PsrStatus::Timeout: return "PSR state did not reach idle";
    case PsrStatus::NotEnabled: return "PSR not enabled";
    case PsrStatus::KeptOff: return "PSR kept off after an error";
    case PsrStatus::WakeTooLong: return "wake time too long for the mode";
    case PsrStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

const char* psr_reason_name(PsrReason reason) {
  switch (reason) {
    case PsrReason::None: return "none";
    case PsrReason::NotEdp: return "not eDP";
    case PsrReason::NoVbtPsr: return "the device has no PSR";
    case PsrReason::SinkNoPsr: return "the sink has no PSR";
    case PsrReason::VrrOn: return "VRR is enabled";
    case PsrReason::PipeCrc: return "pipe CRC is enabled";
    case PsrReason::WmLevelDisabled: return "a watermark level is disabled (WA #1136)";
    case PsrReason::SetupTime: return "the PSR setup time does not fit the vertical blank";
    case PsrReason::BadSetupTime: return "the sink's setup time code is reserved";
    case PsrReason::Transcoder: return "PSR2 is not available on this transcoder";
    case PsrReason::Platform: return "PSR2 is not available on this platform";
    case PsrReason::Stepping: return "PSR2 is not available on this stepping";
    case PsrReason::Dsc: return "PSR2 is not available with DSC";
    case PsrReason::ModeTooLarge: return "the mode is too large for hardware tracking";
    case PsrReason::Granularity: return "the SU granularity does not fit the mode";
    case PsrReason::Guardband: return "the guard band cannot hold the wake lines";
    case PsrReason::WakeTime: return "the wake time does not fit";
    case PsrReason::SinkNoPsr2: return "the sink has no PSR2";
    case PsrReason::NoSelectiveFetch: return "neither selective fetch nor hardware tracking";
  }
  return "?";
}

// ------------------------------------------------------------------ sink capabilities
PsrStatus read_psr_sink_caps(IDpcdAux& aux, bool edp, PsrSinkCaps* out) {
  PsrSinkCaps caps;
  if (edp) {
    uint8_t head[2] = {};
    if (!aux.dpcd_read(psrdpcd::kPsrSupport, ByteView(head))) [[unlikely]] return PsrStatus::AuxFailed;
    caps.psr_version = head[0];
    caps.psr_caps = head[1];
    caps.psr = head[0] >= psrdpcd::kPsr1;
    caps.psr2 = head[0] >= psrdpcd::kPsr2;
    caps.psr2_early_transport = head[0] >= psrdpcd::kPsr2YCoordEt;
    constexpr uint16_t kSetup[7] = {330, 275, 220, 165, 110, 55, 0};
    const uint32_t code = (head[1] & psrdpcd::kCapsSetupTimeMask) >> psrdpcd::kCapsSetupTimeShift;
    caps.setup_time_valid = code < 7;
    caps.setup_time_us = code < 7 ? kSetup[code] : 0;
    if (caps.psr2 && (head[1] & psrdpcd::kCapsGranularityRequired)) {
      uint16_t x = 0, y = 0;
      if (!read_u16(aux, psrdpcd::kSuXGranularity, &x)) [[unlikely]] return PsrStatus::AuxFailed;
      uint8_t yb = 0;
      if (!read_byte(aux, psrdpcd::kSuYGranularity, &yb)) [[unlikely]] return PsrStatus::AuxFailed;
      y = yb;
      caps.su_x_granularity = x == 0 ? 4 : x;
      caps.su_y_granularity = y == 0 ? 1 : y;
    }
    uint8_t latency = 0;
    caps.sync_latency = read_byte(aux, psrdpcd::kSyncLatency, &latency) ? uint8_t(latency & 0xF) : uint8_t(8);
    uint8_t alpm = 0;
    if (!read_byte(aux, psrdpcd::kAlpmCap, &alpm)) [[unlikely]] return PsrStatus::AuxFailed;
    caps.alpm = alpm & psrdpcd::kAlpmCapAlpm;
    caps.alpm_pm_state_2a = alpm & psrdpcd::kAlpmCapPmState2a;
    caps.alpm_aux_less = alpm & psrdpcd::kAlpmCapAuxLess;
  }
  uint8_t pr[2] = {};
  if (!aux.dpcd_read(psrdpcd::kPrCapSupport, ByteView(pr))) [[unlikely]] return PsrStatus::AuxFailed;
  caps.pr = pr[0] & psrdpcd::kPrSupport;
  caps.pr_su = caps.pr && (pr[0] & psrdpcd::kPrSuSupport);
  caps.pr_early_transport = caps.pr && (pr[0] & psrdpcd::kPrEarlyTransport);
  caps.pr_dsc = uint8_t((pr[1] & psrdpcd::kPrDscMask) >> psrdpcd::kPrDscShift);
  caps.pr_async_video_not_supported = pr[1] & psrdpcd::kPrAsyncVideoNotSupported;
  caps.pr_link_off_after_as_sdp = pr[1] & psrdpcd::kPrLinkOffAfterAsSdp;
  if (caps.pr_su && (pr[1] & psrdpcd::kPrGranularityRequired)) {
    uint16_t x = 0;
    uint8_t y = 0;
    if (!read_u16(aux, psrdpcd::kPrXGranularity, &x)) [[unlikely]] return PsrStatus::AuxFailed;
    if (!read_byte(aux, psrdpcd::kPrYGranularity, &y)) [[unlikely]] return PsrStatus::AuxFailed;
    caps.pr_x_granularity = x == 0 ? 4 : x;
    caps.pr_y_granularity = y == 0 ? 1 : y;
  }
  *out = caps;
  return PsrStatus::Ok;
}

// ------------------------------------------------------------------ ALPM
uint32_t psr_us_to_lines(uint64_t us, uint32_t clock_khz, uint32_t htotal) {
  if (htotal == 0) [[unlikely]] return 0xFFFFFFFFu;
  // us x kHz / 1000 = pixels; at most 2^32 x 2^32: no wrap for the inputs used (us below 2^20).
  return uint32_t(div_round_up(us * clock_khz, uint64_t(htotal) * 1000u));
}

PsrStatus compute_alpm(const DisplayInfo& info, const AlpmInput& in, AlpmParams* out) {
  if (in.clock_khz == 0 || in.htotal == 0) [[unlikely]] return PsrStatus::BadMode;
  AlpmParams p;
  const uint32_t precharge = in.sync_length_quirk ? 12u : 10u;
  const uint32_t io_buffer = info.version < 12 ? 18u : 10u;
  constexpr uint32_t kPreamble = 8, kPhyWake = 4, kFastWakeExit = 20;
  p.io_wake_us = max_u32(precharge, io_buffer) + kPreamble + kPhyWake + kFastWakeExit;
  p.fast_wake_us = precharge + kPreamble + kPhyWake + kFastWakeExit;
  const uint32_t io = psr_us_to_lines(p.io_wake_us, in.clock_khz, in.htotal);
  const uint32_t fast = psr_us_to_lines(p.fast_wake_us, in.clock_khz, in.htotal);
  const uint32_t limit = info.version < 12 ? 8u : info.version < 20 ? 12u : 68u;
  if (io > limit || fast > limit) [[unlikely]] return PsrStatus::WakeTooLong;
  p.io_wake_lines = max_u32(io, 7);
  p.fast_wake_lines = max_u32(fast, 7);
  if (info.version >= 20) p.entry_check_lines = min_u32(2 + psr_us_to_lines(5, in.clock_khz, in.htotal), 15);
  if (in.aux_less) {
    if (in.port_clock == 0) [[unlikely]] return PsrStatus::BadMode;
    p.aux_less = true;
    p.lfps_cycle_ns = in.port_clock < 540000 ? 700u : 470u;
    // Link symbol clock: the port clock for 8b/10b, 10/32 of it for 128b/132b (UHBR from 1000000).
    const uint64_t symbol_khz = in.port_clock >= 1000000 ? uint64_t(in.port_clock) * 10u / 32u : in.port_clock;
    p.silence_period = uint32_t(130u * symbol_khz / 1000000u);
    p.lfps_half_cycle = uint32_t(uint64_t(p.lfps_cycle_ns) * in.port_clock / 1000000u / (2u * kLfpsCycles));
    const uint64_t tps4 = 252000000u / in.port_clock;   // ns
    if (tps4 == 0) [[unlikely]] return PsrStatus::BadMode;
    const uint64_t t2 = (8u + div_round_up(6500u, tps4)) * tps4;
    const uint64_t wake_ns = 12000u + p.lfps_cycle_ns + 130u + 50000u + 2u * t2;
    p.aux_less_wake_us = uint32_t(div_round_up(wake_ns, 1000u));
    p.aux_less_wake_lines = psr_us_to_lines(p.aux_less_wake_us, in.clock_khz, in.htotal);
    if (p.aux_less_wake_lines > 63 || p.silence_period > 255 || p.lfps_half_cycle > 31) [[unlikely]] return PsrStatus::WakeTooLong;
  }
  *out = p;
  return PsrStatus::Ok;
}

// ------------------------------------------------------------------ pieces of the decision
bool psr2_transcoder_ok(const DisplayInfo& info, uint8_t t) {
  if (info.version <= 11) return t == kTranscoderEdp;
  if (info.platform == Platform::AlderLakeP || info.version >= 14) return t == kTranscoderA || t == kTranscoderB;
  return t == kTranscoderA;
}

bool psr_hw_tracking(const DisplayInfo& info) { return info.version <= 12 || (info.version == 13 && info.platform != Platform::AlderLakeP); }
bool psr_selective_fetch(const DisplayInfo& info) { return info.version >= 12; }

bool panel_replay_source(const DisplayInfo& info, bool edp, uint8_t pipe) {
  if (edp) return info.version >= 20 && pipe <= kPipeB;
  return info.platform == Platform::Dg2 || info.version >= 14;
}

uint32_t psr1_tp_code(uint16_t us) {
  // 0 -> 0 us (3), <= 100 -> 100 us (1), <= 500 -> 500 us (0), else 2.5 ms (2)
  return us == 0 ? 3u : us <= 100 ? 1u : us <= 500 ? 0u : 2u;
}
uint32_t psr2_tp2_code(uint16_t us) { return us <= 50 ? 3u : us <= 100 ? 1u : us <= 500 ? 0u : 2u; }

uint32_t psr2_wake_fields(const DisplayInfo& info, uint32_t io, uint32_t fast) {
  if (info.version < 12) return ((8u - io) & 3u) << 13 | ((8u - fast) & 3u) << 11;
  if (info.version >= 20) return ((io - 5u) & 0x3Fu) << 13;
  if (info.platform == Platform::AlderLakeP) {
    // Wa_22012278275: lines 5..12 -> codes 2, 1, 0, 3, 6, 5, 4, 7
    constexpr uint8_t kMap[8] = {2, 1, 0, 3, 6, 5, 4, 7};
    const uint32_t i = min_u32(io - 5u, 7), f = min_u32(fast - 5u, 7);
    return uint32_t(kMap[i]) << 13 | uint32_t(kMap[f]) << 10;
  }
  return ((io - 5u) & 7u) << 13 | ((fast - 5u) & 7u) << 10;
}

uint32_t psr_legacy_irq_shift(uint8_t transcoder) { return transcoder == kTranscoderEdp ? 0u : 8u + 8u * transcoder; }

uint32_t dcpr_latency_removed_bit(uint8_t pipe) {
  constexpr uint8_t kBits[4] = {23, 24, 25, 31};
  return pipe < 4 ? 1u << kBits[pipe] : 0u;
}

bool lobf_allowed(const DisplayInfo& info, const LobfInput& in, const AlpmParams& alpm) {
  if (info.version < 20 || !in.edp || in.psr || !in.fixed_refresh_tg || !in.as_sdp || !in.sink_alpm) return false;
  const uint32_t used = in.guardband_lines + in.set_context_latency;
  if (in.vblank_lines <= used || in.vblank_lines - used <= alpm.entry_check_lines) return false;
  if (in.vtotal < in.vsync_start) return false;
  const uint32_t wake = alpm.aux_less ? alpm.aux_less_wake_lines : alpm.io_wake_lines;
  return used > (in.vtotal - in.vsync_start) + wake;
}

// ------------------------------------------------------------------ the decision
namespace {

// The ALPM register values of a configuration (version 20+ eDP).
void alpm_values(const DisplayInfo& info, PsrConfig* c) {
  const AlpmParams& a = c->alpm;
  if (a.aux_less) {
    c->alpm_ctl = kAlpmEnable | kAlpmAuxLess | (a.aux_less_wake_lines & 0x3Fu);   // sleep hold [23:21] = 0: 50 symbols
    c->port_alpm_ctl = kPortAlpmAuxLess | 15u << 20 | (a.silence_period & 0xFFu);
    c->port_alpm_lfps_ctl = (kLfpsCycles - 7u) << 24 | (a.lfps_half_cycle & 0x1Fu) << 16 | (a.lfps_half_cycle & 0x1Fu) << 8 |
                            (a.lfps_half_cycle & 0x1Fu);
  } else {
    c->alpm_ctl = kAlpmExtFastWake | ((a.fast_wake_lines - 5u) & 0x3Fu) << 8;
    c->port_alpm_ctl = 0;
    c->port_alpm_lfps_ctl = 0;
  }
  c->alpm_ctl |= (a.entry_check_lines & 0xFu) << 16;
  (void)info;
}

bool granularity_ok(const DisplayInfo& info, const PsrRequest& q, bool panel_replay, bool hw_tracking, PsrConfig* c) {
  uint32_t x = panel_replay ? q.sink.pr_x_granularity : q.sink.su_x_granularity;
  uint32_t y = panel_replay ? q.sink.pr_y_granularity : q.sink.su_y_granularity;
  if (x == psrdpcd::kPrFullLineGranularity) x = q.hdisplay;   // Panel Replay "full line"
  if (x == 0 || y == 0) [[unlikely]] return false;
  if (!adlp_or_14(info)) {
    if (y <= 2) y = 4;
    else if (y % 4 != 0) return false;
  }
  if (hw_tracking && y != 4) return false;
  if (q.vdisplay % y != 0 || q.hdisplay % x != 0) return false;
  if (q.dsc && adlp_or_14(info) && (q.dsc_slice_height == 0 || q.dsc_slice_height % y != 0)) return false;
  c->su_x_granularity = uint16_t(x);
  c->su_y_granularity = uint16_t(y);
  return true;
}

bool mode_fits_hw_tracking(const DisplayInfo& info, const PsrRequest& q) {
  if (info.version >= 20) return true;   // no limit (bpp up to the pipe's)
  uint32_t w = 5120, h = 3200, bpp = 30;
  if (info.version == 9) w = 3640, h = 2304, bpp = 24;
  else if (info.version <= 11) w = 4096, h = 2304, bpp = 24;
  return q.hdisplay <= w && q.vdisplay <= h && q.pipe_bpp <= bpp;
}

}  // namespace

PsrStatus compute_psr(const DisplayInfo& info, const PsrRequest& q, PsrConfig* out, PsrReason* reason_out) {
  if (!info.has_transcoder(q.transcoder) || !info.has_pipe(q.pipe)) [[unlikely]] return PsrStatus::NoSuchTranscoder;
  if (q.clock_khz == 0 || q.htotal == 0 || q.hdisplay == 0 || q.vdisplay == 0 || q.vtotal <= q.vdisplay) [[unlikely]]
    return PsrStatus::BadMode;
  PsrConfig c;
  c.pipe = q.pipe, c.transcoder = q.transcoder, c.port = q.port, c.edp = q.edp;
  const uint32_t sdp_line = q.sdp_prior_scanline ? 1u : 0u;

  auto finish = [&](PsrReason r) {
    *out = c;
    if (reason_out) *reason_out = r;
    return PsrStatus::Ok;
  };
  if (q.vrr) return finish(PsrReason::VrrOn);   // no PSR or Panel Replay with VRR (12.11.1)

  const uint8_t idle = uint8_t(min_u32(max_u32(max_u32(6, q.vbt.idle_frames), q.sink.sync_latency + 1u), 15));

  // ---------------- Panel Replay
  bool pr = q.allow_panel_replay && q.sink.pr && panel_replay_source(info, q.edp, q.pipe);
  if (pr && q.edp && (q.uhbr || q.hdcp)) pr = false;
  if (pr && q.dsc && q.sink.pr_dsc != psrdpcd::kPrDscSupported && q.sink.pr_dsc != psrdpcd::kPrDscFullFrameOnly) pr = false;
  if (pr && q.edp) {
    AlpmInput a;
    a.clock_khz = q.clock_khz, a.htotal = q.htotal, a.port_clock = q.port_clock, a.sync_length_quirk = q.sync_length_quirk, a.aux_less = true;
    if (compute_alpm(info, a, &c.alpm) != PsrStatus::Ok) pr = false;
  }
  if (pr) {
    const uint32_t wake = q.edp ? c.alpm.aux_less_wake_lines : 0u;
    c.wake_guard_lines = wake + q.set_context_latency + sdp_line;
    if (q.edp && q.guardband_lines < c.wake_guard_lines) pr = false;
  }
  if (pr) {
    c.mode = PsrMode::PanelReplay;
    c.sdp_prior_scanline = q.sdp_prior_scanline;
    c.tunnel = q.dp_tunnel_pr;
    c.dc3co = q.dc3co_allowed;
    bool su = info.version >= 14 && q.sink.pr_su && q.selective_fetch;
    if (su && q.dsc && q.sink.pr_dsc != psrdpcd::kPrDscSupported) su = false;
    if (su && !granularity_ok(info, q, true, false, &c)) su = false, c.psr2_reason = PsrReason::Granularity;
    c.su = su;
    c.selective_fetch = su;
    c.early_transport = su && info.version >= 20 && q.early_transport && q.sink.pr_early_transport;
    if (info.version >= 20 && q.edp) {
      c.alpm_programmed = true;
      alpm_values(info, &c);
    }
    if (info.version >= 20) {
      using reg::kPrAlpmCtlAdaptiveSyncSdpPositionT1;
      c.pr_alpm_ctl = kPrAlpmCtlAdaptiveSyncSdpPositionT1;
      if (q.sink.pr_link_off_after_as_sdp) c.pr_alpm_ctl |= 1u << 6;
      if (info.version >= 35 && q.as_sdp_skip_frames != 0) {
        c.pr_alpm_ctl |= (q.as_sdp_skip_frames & 0xFFFu) << 16;
      } else {
        if (q.sink.pr_async_video_not_supported) c.pr_alpm_ctl |= 1u << 4;
        if (q.dc3co_allowed) c.pr_alpm_ctl |= 1u << 7;
      }
    }
    if (q.edp) {
      c.sink_alpm_write = true;
      c.sink_alpm = psrdpcd::kAlpmEnable | psrdpcd::kAlpmLockErrorIrqHpd | psrdpcd::kAlpmAuxLess;
    }
    c.sink_pr_cfg = psrdpcd::kPrCfgEnable | psrdpcd::kPrCfgVscSdpCrc | psrdpcd::kPrCfgUnrecoverableError | psrdpcd::kPrCfgRfbStorageError |
                    psrdpcd::kPrCfgActiveFrameCrcError;
    if (c.su) c.sink_pr_cfg |= psrdpcd::kPrCfgSuEnable;
    if (c.early_transport) c.sink_pr_cfg |= psrdpcd::kPrCfgSuEarlyTransport;
    c.sink_pr_cfg2 = psrdpcd::kPrCfg2CrcVerification | (c.sdp_prior_scanline ? psrdpcd::kPrCfg2SuScanlineCapture : 0);
    if (q.edp && c.su) c.psr2_ctl = (c.early_transport ? kPsr2EarlyTransport : 0u) | (c.sdp_prior_scanline ? kPsr2SdpScanline : 0u);
    c.psr_debug = (info.version < 20 || q.edp) ? kDbgHpd : 0u;
    if (q.edp) c.psr_debug |= kDbgMemup | kDbgLpsp | (info.version < 20 ? kDbgMaxSleep : 0u) | (info.version <= 10 ? kDbgDispRegWrite : 0u);
    return finish(PsrReason::None);
  }

  // ---------------- PSR1 / PSR2
  if (!q.edp) return finish(PsrReason::NotEdp);
  if (!q.vbt.present) return finish(PsrReason::NoVbtPsr);
  if (!q.sink.psr) return finish(PsrReason::SinkNoPsr);
  if ((info.platform == Platform::Skylake || info.platform == Platform::Broxton) && q.wm_level_disabled)
    return finish(PsrReason::WmLevelDisabled);   // Display WA #1136
  if (!q.sink.setup_time_valid) return finish(PsrReason::BadSetupTime);
  c.setup_lines = psr_us_to_lines(q.sink.setup_time_us, q.clock_khz, q.htotal);
  const uint32_t vblank = q.vtotal - q.vdisplay;
  if (c.setup_lines > vblank - 1u) {
    if (info.version < 20) return finish(PsrReason::SetupTime);
    c.entry_setup_frames = 1;
  }
  c.idle_frames = idle;
  c.link_standby = info.version < 12 && q.vbt.full_link;
  c.sdp_prior_scanline = q.sdp_prior_scanline;

  // PSR2
  PsrReason r2 = PsrReason::None;
  AlpmParams alpm;
  bool sf = false, hw = false;
  if (!q.allow_psr2) r2 = PsrReason::SinkNoPsr2;
  else if (!q.sink.psr2) r2 = PsrReason::SinkNoPsr2;
  else if (!psr2_transcoder_ok(info, q.transcoder)) r2 = PsrReason::Transcoder;
  else if (info.platform == Platform::JasperLake || info.platform == Platform::ElkhartLake) r2 = PsrReason::Platform;
  else if (info.platform == Platform::AlderLakeP && info.stepping.letter == 'A' && !info.stepping.future) r2 = PsrReason::Stepping;
  else if (q.dsc && info.version < 14 && info.platform != Platform::AlderLakeP) r2 = PsrReason::Dsc;
  else if (q.pipe_crc) r2 = PsrReason::PipeCrc;
  if (r2 == PsrReason::None) {
    sf = q.selective_fetch && psr_selective_fetch(info);
    hw = !sf && psr_hw_tracking(info);
    if (!sf && !hw) r2 = PsrReason::NoSelectiveFetch;
    else if (hw && !mode_fits_hw_tracking(info, q)) r2 = PsrReason::ModeTooLarge;
  }
  if (r2 == PsrReason::None && !granularity_ok(info, q, false, hw, &c)) r2 = PsrReason::Granularity;
  if (r2 == PsrReason::None) {
    AlpmInput a;
    a.clock_khz = q.clock_khz, a.htotal = q.htotal, a.port_clock = q.port_clock, a.sync_length_quirk = q.sync_length_quirk;
    if (compute_alpm(info, a, &alpm) != PsrStatus::Ok) r2 = PsrReason::WakeTime;
  }
  uint32_t block_lines = 8;
  if (r2 == PsrReason::None) {
    if (info.version >= 12 && info.version <= 14 && (alpm.io_wake_lines >= 9 || alpm.fast_wake_lines >= 9)) block_lines = 12;
    const uint32_t wake = info.version >= 20 ? alpm.io_wake_lines : block_lines;
    c.wake_guard_lines = wake + q.set_context_latency + sdp_line;
    if (q.guardband_lines < c.wake_guard_lines) r2 = PsrReason::Guardband;
  }
  c.psr2_reason = r2;
  const uint32_t esf = c.entry_setup_frames;

  if (r2 == PsrReason::None) {
    c.mode = PsrMode::Psr2;
    c.su = true;
    c.selective_fetch = sf;
    c.hw_tracking = hw;
    c.alpm = alpm;
    c.dc3co = q.dc3co_allowed;
    c.wa_pkgc_block = wa_pkgc(info);
    c.early_transport = sf && info.version >= 20 && q.early_transport && q.sink.psr2_early_transport;
    c.frames_before_su = uint8_t(min_u32(max_u32(max_u32(q.sink.sync_latency + 1u, 2), esf + 1u), 15));
    c.psr_ctl = info.version >= 20 ? (esf & 3u) << 16 : 0u;
    uint32_t v = (c.dc3co || c.wa_pkgc_block) ? 0u : idle;
    if (info.version < 14 && info.platform != Platform::AlderLakeP) v |= kPsr2SuTracking;
    if (info.version >= 10 && info.version <= 12) v |= kPsr2YCoordinate;
    v |= uint32_t(c.frames_before_su) << 4;
    v |= psr2_tp2_code(q.vbt.psr2_tp2_tp3_wakeup_us) << 8;
    if (block_lines == 12) v |= kPsr2BlockCount3;
    v |= psr2_wake_fields(info, alpm.io_wake_lines, alpm.fast_wake_lines);
    if (c.sdp_prior_scanline) v |= kPsr2SdpScanline;
    if (c.early_transport) v |= kPsr2EarlyTransport;
    c.psr2_ctl = v;
    c.sink_alpm_write = true;
    c.sink_alpm = psrdpcd::kAlpmEnable | psrdpcd::kAlpmLockErrorIrqHpd;
    c.sink_psr_cfg = psrdpcd::kEnCfgPsr2 | psrdpcd::kEnCfgIrqHpdCrcErrors;
    if (info.version >= 20) {
      c.alpm_programmed = true;
      alpm_values(info, &c);
    }
  } else {
    c.mode = PsrMode::Psr1;
    uint32_t v = idle;
    if (info.version < 20) v |= 0x1Fu << 20;
    if (c.link_standby) v |= 1u << 27;
    v |= psr1_tp_code(q.vbt.tp1_wakeup_us) << 4;
    v |= psr1_tp_code(q.vbt.tp2_tp3_wakeup_us) << 8;
    if (info.version >= 11) v |= 3u << 6;   // TP4 0 us
    if (q.sink_tps3) v |= 1u << 11;
    v |= 1u << 10;                           // CRC
    if (info.version >= 20) v |= (esf & 3u) << 16;
    c.psr_ctl = v;
    c.wa_pkgc_block = wa_pkgc(info);
    c.sink_psr_cfg = psrdpcd::kEnCfgCrcVerification | (c.link_standby ? psrdpcd::kEnCfgMainLinkActive : 0);
  }
  if (c.sdp_prior_scanline) c.sink_psr_cfg |= psrdpcd::kEnCfgSuScanlineCapture;
  if (c.early_transport) c.sink_psr_cfg |= psrdpcd::kEnCfgSuEarlyTransport;
  if (esf > 0) c.sink_psr_cfg |= psrdpcd::kEnCfgFrameCapture;
  c.psr_debug = kDbgHpd | kDbgMemup | kDbgLpsp | (info.version < 20 ? kDbgMaxSleep : 0u) | (info.version <= 10 ? kDbgDispRegWrite : 0u);
  c.dcpr_latency_removed = (info.version >= 11 && info.version <= 14 && q.wm_level_disabled) ||
                           (info.version == 12 && q.vblank_start != 0 && q.vblank_start != q.vdisplay);
  return finish(r2 == PsrReason::None ? PsrReason::None : r2);
}

// ------------------------------------------------------------------ the source
bool IntelDisplaySklPsr::enabled() const {
  kernel::ScopedMutex hold(lock_);
  return enabled_;
}
bool IntelDisplaySklPsr::active() const {
  kernel::ScopedMutex hold(lock_);
  return active_;
}
bool IntelDisplaySklPsr::kept_off() const {
  kernel::ScopedMutex hold(lock_);
  return kept_off_;
}
bool IntelDisplaySklPsr::continuous_full_frame() const {
  kernel::ScopedMutex hold(lock_);
  return cff_;
}
PsrMode IntelDisplaySklPsr::mode() const {
  kernel::ScopedMutex hold(lock_);
  return enabled_ ? config_.mode : PsrMode::None;
}

uint32_t IntelDisplaySklPsr::man_trk_full_frame_bits(bool single) const {
  if (adlp_or_14(info_)) return 1u << 31 | 1u << 13 | (single ? 1u << 14 : 0u);
  return 1u << 31 | 1u << 1 | 1u << 2 | (single ? 1u << 3 : 0u);
}

PsrStatus IntelDisplaySklPsr::sink_enable(const PsrConfig& c) {
  if (c.sink_alpm_write && !write_byte(aux_, psrdpcd::kAlpmConfig, c.sink_alpm)) [[unlikely]] return PsrStatus::AuxFailed;
  if (c.mode == PsrMode::PanelReplay) {
    if (!write_byte(aux_, psrdpcd::kPrConfig, c.sink_pr_cfg)) [[unlikely]] return PsrStatus::AuxFailed;
    if (!write_byte(aux_, psrdpcd::kPrConfig2, c.sink_pr_cfg2)) [[unlikely]] return PsrStatus::AuxFailed;
    uint8_t cfg3 = 0;
    if (!read_byte(aux_, psrdpcd::kPrConfig3, &cfg3)) [[unlikely]] return PsrStatus::AuxFailed;
    cfg3 = uint8_t((cfg3 & ~psrdpcd::kPrCfg3AsSdpSetupTimeMask) | psrdpcd::kPrCfg3AsSdpSetupTimeT1);
    if (!write_byte(aux_, psrdpcd::kPrConfig3, cfg3)) [[unlikely]] return PsrStatus::AuxFailed;
  } else {
    // First without, then with the enable bit.
    if (!write_byte(aux_, psrdpcd::kPsrEnCfg, c.sink_psr_cfg)) [[unlikely]] return PsrStatus::AuxFailed;
    if (!write_byte(aux_, psrdpcd::kPsrEnCfg, uint8_t(c.sink_psr_cfg | psrdpcd::kEnCfgEnable))) [[unlikely]] return PsrStatus::AuxFailed;
  }
  if (c.edp && !write_byte(aux_, psrdpcd::kSetPower, 1)) [[unlikely]] return PsrStatus::AuxFailed;   // D0
  return PsrStatus::Ok;
}

void IntelDisplaySklPsr::sink_disable(const PsrConfig& c) {
  // Best effort: the source is already off, so a sink that does not answer only keeps its own state.
  if (c.mode == PsrMode::PanelReplay) {
    (void)write_byte(aux_, psrdpcd::kPrConfig, 0);
    if (c.sink_alpm_write) (void)write_byte(aux_, psrdpcd::kAlpmConfig, 0);
    return;
  }
  (void)write_byte(aux_, psrdpcd::kPsrEnCfg, 0);
  if (c.mode == PsrMode::Psr2) (void)write_byte(aux_, psrdpcd::kAlpmConfig, 0);
}

void IntelDisplaySklPsr::apply_workarounds(const PsrConfig& c, bool on) {
  auto bits = [&](uint32_t offset, uint32_t mask) {
    if (offset == kNoReg) return;
    if (on) r_.set_bits32(offset, mask);
    else r_.clear_bits32(offset, mask);
  };
  if (c.dcpr_latency_removed) bits(reg::kGen8ChickenDcpr1, dcpr_latency_removed_bit(c.pipe));
  const bool psr2 = c.mode == PsrMode::Psr2;
  if (psr2 && info_.version == 9) bits(chicken_trans(info_, c.transcoder), kChickenTransVscHeader | kChickenTransAddLineCount);
  if (psr2 && (info_.platform == Platform::AlderLakeP || mtl_a0_b0(info_))) {
    bits(chicken_trans(info_, c.transcoder), kChickenTrans1BasedX);   // Wa_16014451276
    if (mtl_a0_b0(info_)) bits(mtl_clkgate_trans_reg(c.transcoder), kMtlClkgateTransDmasc);
    else bits(reg::kClkgateDisMisc, kClkgateMiscDmasc);   // Wa_16012604467
  }
  if (psr2 && info_.version >= 35 && !c.early_transport) bits(reg::kXe3pChickenDcpr4, kDcpr4BlockDc3co);   // Wa_14026643300
  if (c.wa_pkgc_block && c.mode != PsrMode::PanelReplay) bits(reg::PipedmcBlockPkgcSw(c.pipe), kPkgcBlockAlways);   // Wa_16025596647
}

void IntelDisplaySklPsr::program_alpm(const PsrConfig& c) {
  if (!c.alpm_programmed) return;
  r_.write32(alpm_ctl_reg(c.transcoder), c.alpm_ctl);
  r_.write32(reg::PortAlpmCtl(c.port), c.port_alpm_ctl);
  r_.write32(reg::PortAlpmLfpsCtl(c.port), c.port_alpm_lfps_ctl);
}

void IntelDisplaySklPsr::source_enable(const PsrConfig& c) {
  r_.write32(psr_debug_reg(c.transcoder), c.psr_debug);
  // Unmask the error interrupt; pre-entry and post-exit stay masked (debugging only).
  if (info_.version >= 12) {
    r_.write32(trans_reg(0x60814, c.transcoder), kIrqPreEntry | kIrqPostExit);
  } else {
    const uint32_t shift = psr_legacy_irq_shift(c.transcoder);
    r_.update32(reg::kEdpPsrImr, 7u << shift, (kIrqPreEntry | kIrqPostExit) << shift);
  }
  if (info_.version >= 12 && psr_hw_tracking(info_)) {
    if (c.selective_fetch) r_.set_bits32(reg::kChickenPar11, kChickenPar1IgnoreHwTracking);
    else r_.clear_bits32(reg::kChickenPar11, kChickenPar1IgnoreHwTracking);
  }
  apply_workarounds(c, true);
  program_alpm(c);
  if (c.mode == PsrMode::PanelReplay && info_.version >= 20) r_.write32(pr_alpm_ctl_reg(c.transcoder), c.pr_alpm_ctl);
  if (info_.version >= 20) r_.set_bits32(trans_push_reg(c.transcoder), reg::kLnlTransPushPsrPrEn.mask());
}

void IntelDisplaySklPsr::activate_locked() {
  const PsrConfig& c = config_;
  const uint8_t t = c.transcoder;
  switch (c.mode) {
    case PsrMode::None: return;
    case PsrMode::Psr1: {
      const uint32_t old = r_.read32(psr_ctl_reg(t));
      r_.write32(psr_ctl_reg(t), (old & kPsrCtlKeep) | c.psr_ctl | kPsrCtlEnable);
      break;
    }
    case PsrMode::Psr2:
      r_.write32(psr_ctl_reg(t), c.psr_ctl);
      if (info_.version >= 12) {
        if (!c.selective_fetch) r_.write32(man_trk_reg(t), 0);
        else if (!adlp_or_14(info_)) r_.set_bits32(man_trk_reg(t), 1u << 31);   // selective fetch enabled first
      }
      r_.write32(psr2_ctl_reg(t), c.psr2_ctl | kPsr2CtlEnable);
      break;
    case PsrMode::PanelReplay: {
      if (c.edp && c.su) r_.write32(psr2_ctl_reg(t), c.psr2_ctl);
      r_.set_bits32(man_trk_reg(t), adlp_or_14(info_) ? 1u << 13 : 1u << 2);
      const uint32_t dp2 = trans_dp2_ctl_reg(t);
      r_.update32(dp2, kTransDp2PanelReplay | kTransDp2PrTunneling, kTransDp2PanelReplay | (c.tunnel ? kTransDp2PrTunneling : 0u));
      break;
    }
  }
  active_ = true;
}

bool IntelDisplaySklPsr::wait_idle_locked(uint64_t timeout_us) {
  const PsrConfig& c = config_;
  if (c.edp && (c.mode == PsrMode::Psr2 || c.mode == PsrMode::PanelReplay))
    return r_.poll32(psr2_status_reg(c.transcoder), kPsr2StateMask, 0, time_, timeout_us, kPollUs);
  return r_.poll32(psr_status_reg(c.transcoder), kPsrStateMask, 0, time_, timeout_us, kPollUs);
}

bool IntelDisplaySklPsr::exit_locked() {
  if (!active_) return true;
  const PsrConfig& c = config_;
  const uint8_t t = c.transcoder;
  if (c.mode == PsrMode::PanelReplay) r_.clear_bits32(trans_dp2_ctl_reg(t), kTransDp2PanelReplay);
  else if (c.mode == PsrMode::Psr2) r_.clear_bits32(psr2_ctl_reg(t), kPsr2CtlEnable);
  else r_.clear_bits32(psr_ctl_reg(t), kPsrCtlEnable);
  active_ = false;
  return wait_idle_locked(kIdleTimeoutUs);
}

PsrStatus IntelDisplaySklPsr::enable(const PsrConfig& c) {
  if (!info_.has_transcoder(c.transcoder) || !info_.has_pipe(c.pipe)) [[unlikely]] return PsrStatus::NoSuchTranscoder;
  kernel::ScopedMutex hold(lock_);
  if (enabled_) {
    const PsrStatus s = disable_locked();
    if (s != PsrStatus::Ok) [[unlikely]] return s;
  }
  kept_off_ = false;
  cff_ = false;
  busy_ = false;
  if (c.mode == PsrMode::None) return PsrStatus::Ok;
  if (r_.read32(psr_ctl_reg(c.transcoder)) == 0xFFFFFFFFu) [[unlikely]] return PsrStatus::DeviceNotAnswering;
  const PsrStatus s = sink_enable(c);
  if (s != PsrStatus::Ok) [[unlikely]] {
    sink_disable(c);
    return s;
  }
  config_ = c;
  source_enable(c);
  enabled_ = true;
  if (pause_count_ == 0) activate_locked();
  if (phy_ && info_.platform == Platform::Dg2 && c.edp) phy_->psr_lane_power(c.port, true);
  return PsrStatus::Ok;
}

PsrStatus IntelDisplaySklPsr::disable_locked() {
  if (!enabled_) return PsrStatus::NotEnabled;
  const PsrConfig& c = config_;
  const bool idle = active_ ? exit_locked() : wait_idle_locked(kIdleTimeoutUs);
  apply_workarounds(c, false);
  if (phy_ && info_.platform == Platform::Dg2 && c.edp) phy_->psr_lane_power(c.port, false);
  if (c.mode == PsrMode::PanelReplay && c.edp && info_.version >= 20)
    r_.clear_bits32(alpm_ctl_reg(c.transcoder), kAlpmEnable | kAlpmLobf);
  sink_disable(c);
  enabled_ = false;
  active_ = false;
  cff_ = false;
  return idle ? PsrStatus::Ok : PsrStatus::Timeout;
}

PsrStatus IntelDisplaySklPsr::disable() {
  kernel::ScopedMutex hold(lock_);
  const PsrStatus s = disable_locked();
  kept_off_ = false;
  return s;
}

PsrStatus IntelDisplaySklPsr::pause() {
  kernel::ScopedMutex hold(lock_);
  if (!enabled_) return PsrStatus::NotEnabled;
  if (pause_count_++ > 0) return PsrStatus::Ok;
  return exit_locked() ? PsrStatus::Ok : PsrStatus::Timeout;
}

PsrStatus IntelDisplaySklPsr::resume() {
  kernel::ScopedMutex hold(lock_);
  if (pause_count_ == 0) return PsrStatus::Ok;
  if (--pause_count_ > 0) return PsrStatus::Ok;
  if (!enabled_) return kept_off_ ? PsrStatus::KeptOff : PsrStatus::NotEnabled;
  if (!busy_ && !active_) activate_locked();
  return PsrStatus::Ok;
}

PsrStatus IntelDisplaySklPsr::wait_for_update() {
  kernel::ScopedMutex hold(lock_);
  if (!enabled_ || !active_) return PsrStatus::Ok;
  const PsrConfig& c = config_;
  bool ok;
  if (c.edp && (c.mode == PsrMode::Psr2 || c.mode == PsrMode::PanelReplay))
    ok = r_.poll32(psr2_status_reg(c.transcoder), kPsr2DeepSleep, 0, time_, kUpdateTimeoutUs, kPollUs);
  else
    ok = r_.poll32(psr_status_reg(c.transcoder), kPsrStateMask, 0, time_, kUpdateTimeoutUs, kPollUs);
  return ok ? PsrStatus::Ok : PsrStatus::Timeout;
}

void IntelDisplaySklPsr::force_update_locked() { r_.write32(reg::Cursurflive(config_.pipe), 0); }

void IntelDisplaySklPsr::force_update() {
  kernel::ScopedMutex hold(lock_);
  if (enabled_) force_update_locked();
}

PsrStatus IntelDisplaySklPsr::invalidate() {
  kernel::ScopedMutex hold(lock_);
  if (!enabled_) return kept_off_ ? PsrStatus::KeptOff : PsrStatus::NotEnabled;
  busy_ = true;
  const PsrConfig& c = config_;
  if (c.selective_fetch && info_.version < 20 && active_) {
    r_.write32(man_trk_reg(c.transcoder), man_trk_full_frame_bits(true));
    cff_ = true;
    force_update_locked();
    return PsrStatus::Ok;
  }
  return exit_locked() ? PsrStatus::Ok : PsrStatus::Timeout;
}

PsrStatus IntelDisplaySklPsr::flush() {
  kernel::ScopedMutex hold(lock_);
  if (!enabled_) return kept_off_ ? PsrStatus::KeptOff : PsrStatus::NotEnabled;
  busy_ = false;
  const PsrConfig& c = config_;
  bool ok = true;
  if (c.selective_fetch && active_) {
    if (info_.version >= 20) {
      r_.write32(reg::LnlSffCtl(c.transcoder), 1u);
    } else {
      // Single full frame; the continuous full frame of an invalidate ends here.
      const uint32_t bits = man_trk_full_frame_bits(true) & ~(adlp_or_14(info_) ? 1u << 13 : 1u << 2);
      r_.write32(man_trk_reg(c.transcoder), bits);
      cff_ = false;
    }
    force_update_locked();
  } else if (info_.version >= 20 && active_) {
    ok = exit_locked();
  } else if (active_) {
    force_update_locked();
  }
  if (!active_ && pause_count_ == 0 && !kept_off_) activate_locked();
  return ok ? PsrStatus::Ok : PsrStatus::Timeout;
}

void IntelDisplaySklPsr::mask_error_locked() {
  if (info_.version >= 12) r_.set_bits32(trans_reg(0x60814, config_.transcoder), kIrqError);
  else r_.set_bits32(reg::kEdpPsrImr, kIrqError << psr_legacy_irq_shift(config_.transcoder));
}

PsrStatus IntelDisplaySklPsr::handle_interrupt(uint32_t iir, PsrEvent* out) {
  kernel::ScopedMutex hold(lock_);
  PsrEvent e;
  const uint32_t bits = info_.version >= 12 ? iir & 7u : (iir >> psr_legacy_irq_shift(config_.transcoder)) & 7u;
  e.pre_entry = bits & kIrqPreEntry;
  e.post_exit = bits & kIrqPostExit;
  e.error = bits & kIrqError;
  if (e.post_exit && enabled_) {
    const uint32_t event = psr_event_reg(config_.transcoder);
    e.exit_reason = r_.read32(event);
    r_.write32(event, e.exit_reason);   // write the value back to clear
  }
  PsrStatus s = PsrStatus::Ok;
  if (e.error && enabled_) [[unlikely]] {
    mask_error_locked();
    (void)disable_locked();
    kept_off_ = true;
    s = PsrStatus::KeptOff;
  }
  if (out) *out = e;
  return s;
}

PsrStatus IntelDisplaySklPsr::handle_short_pulse(bool* disabled) {
  kernel::ScopedMutex hold(lock_);
  *disabled = false;
  if (!enabled_) return PsrStatus::NotEnabled;
  const PsrConfig& c = config_;
  const bool pr = c.mode == PsrMode::PanelReplay;
  uint8_t status = 0, error = 0;
  if (!read_byte(aux_, pr ? psrdpcd::kPrStatus : psrdpcd::kPsrStatus, &status)) [[unlikely]] return PsrStatus::AuxFailed;
  if (!read_byte(aux_, pr ? psrdpcd::kPrErrorStatus : psrdpcd::kPsrErrorStatus, &error)) [[unlikely]] return PsrStatus::AuxFailed;
  constexpr uint8_t kErrors = psrdpcd::kErrLinkCrc | psrdpcd::kErrRfbStorage | psrdpcd::kErrVscSdpUncorrectable;
  bool off = (status & psrdpcd::kSinkStateMask) == psrdpcd::kSinkInternalError || (error & kErrors) != 0;
  if (error != 0) (void)write_byte(aux_, pr ? psrdpcd::kPrErrorStatus : psrdpcd::kPsrErrorStatus, error);
  if (c.mode == PsrMode::Psr2) {
    uint8_t alpm = 0, esi = 0;
    if (!read_byte(aux_, psrdpcd::kAlpmStatus, &alpm)) [[unlikely]] return PsrStatus::AuxFailed;
    if (alpm & psrdpcd::kAlpmLockTimeoutError) {
      (void)write_byte(aux_, psrdpcd::kAlpmStatus, alpm);
      off = true;
    }
    if (!read_byte(aux_, psrdpcd::kPsrEsi, &esi)) [[unlikely]] return PsrStatus::AuxFailed;
    if (esi & psrdpcd::kEsiCapsChange) off = true;
  }
  if (off) {
    (void)disable_locked();
    kept_off_ = true;
    *disabled = true;
  }
  return PsrStatus::Ok;
}

PsrStatus IntelDisplaySklPsr::enable_lobf(uint8_t transcoder, uint8_t port, const AlpmParams& alpm) {
  if (info_.version < 20) [[unlikely]] return PsrStatus::NotPossible;
  if (!info_.has_transcoder(transcoder)) [[unlikely]] return PsrStatus::NoSuchTranscoder;
  kernel::ScopedMutex hold(lock_);
  if (enabled_) [[unlikely]] return PsrStatus::NotPossible;   // LOBF is for a link without PSR
  const uint8_t sink = uint8_t(psrdpcd::kAlpmEnable | psrdpcd::kAlpmLockErrorIrqHpd | (alpm.aux_less ? psrdpcd::kAlpmAuxLess : 0));
  if (!write_byte(aux_, psrdpcd::kAlpmConfig, sink)) [[unlikely]] return PsrStatus::AuxFailed;
  PsrConfig c;
  c.transcoder = transcoder, c.port = port, c.alpm = alpm, c.alpm_programmed = true;
  alpm_values(info_, &c);
  c.alpm_ctl |= kAlpmLobf;
  program_alpm(c);
  lobf_ = true;
  lobf_transcoder_ = transcoder;
  lobf_port_ = port;
  return PsrStatus::Ok;
}

PsrStatus IntelDisplaySklPsr::disable_lobf() {
  kernel::ScopedMutex hold(lock_);
  if (!lobf_) return PsrStatus::NotEnabled;
  r_.clear_bits32(alpm_ctl_reg(lobf_transcoder_), kAlpmEnable | kAlpmLobf);
  r_.write32(reg::PortAlpmCtl(lobf_port_), 0);
  r_.write32(reg::PortAlpmLfpsCtl(lobf_port_), 0);
  lobf_ = false;
  return write_byte(aux_, psrdpcd::kAlpmConfig, 0) ? PsrStatus::Ok : PsrStatus::AuxFailed;
}

}  // namespace hardware::intel_display_skl
