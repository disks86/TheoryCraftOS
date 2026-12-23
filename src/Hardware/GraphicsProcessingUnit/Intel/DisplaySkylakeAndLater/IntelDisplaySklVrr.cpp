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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVrr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kVminFieldMax = 0xFFFFu, kVmaxFieldMax = 0xFFFFFu;
constexpr uint32_t kGuardbandFieldMax = 0xFFFFu, kPipelineFullMax = 0xFFu;
constexpr uint32_t kTransDdiFuncCtl2 = 0x60404;
constexpr uint32_t kCmtgCtl = 0x6FA88, kCmtgHwGb = 0x6FA8C, kCmtgScanlineGb1 = 0x456A0, kCmtgClkSel = 0x46160;

constexpr uint64_t div_round_up(uint64_t a, uint64_t b) { return (a + b - 1) / b; }
constexpr uint32_t max3(uint32_t a, uint32_t b, uint32_t c) {
  const uint32_t ab = a > b ? a : b;
  return ab > c ? ab : c;
}
// Below 13 the hardware needs flipline >= vmin + 1: vmin is programmed one lower.
constexpr uint32_t vmin_offset(const DisplayInfo& info) { return info.version < 13 ? 1u : 0u; }
constexpr uint32_t hw_value(const DisplayInfo& info, uint32_t scl, uint32_t value) { return info.version >= 13 ? value : value - scl; }
uint32_t cmtg_ctl(uint8_t cmtg) { return kCmtgCtl + 0x100u * cmtg; }
}  // namespace

const char* vrr_status_name(VrrStatus status) {
  switch (status) {
    case VrrStatus::Ok: return "ok";
    case VrrStatus::NoVrr: return "no VRR timing generator";
    case VrrStatus::NoSuchTranscoder: return "no such transcoder";
    case VrrStatus::BadMode: return "mode timings do not fit the VRR registers";
    case VrrStatus::NoCmrr: return "CMRR not available";
    case VrrStatus::NoDcBalance: return "DC balance not available";
    case VrrStatus::StillLive: return "VRR live status did not clear";
    case VrrStatus::PushPending: return "previous push not yet taken";
    case VrrStatus::DmcEvent: return "pipe DMC has no single DC balance trigger handler";
    case VrrStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

const char* cmtg_status_name(CmtgStatus status) {
  switch (status) {
    case CmtgStatus::Ok: return "ok";
    case CmtgStatus::NotPresent: return "no CMTG";
    case CmtgStatus::NeedsModeset: return "a transcoder follows the CMTG: needs a full mode set";
    case CmtgStatus::NotAllowed: return "CMTG not used for this output";
    case CmtgStatus::SyncTimeout: return "CMTG sync to port did not complete";
    case CmtgStatus::DisableTimeout: return "CMTG did not stop";
    case CmtgStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

bool vrr_capable(const DisplayInfo& info, const VrrSink& sink) {
  if (info.version < 11) return false;
  if (sink.hdmi || sink.branch_device || sink.mst || sink.joined) return false;
  if (!(sink.dp || sink.edp) || !sink.ignore_msa) return false;
  if (sink.edp && !sink.vbt_vrr) return false;
  return sink.max_hz > sink.min_hz && sink.max_hz - sink.min_hz > 10;
}

bool compute_cmrr(uint32_t clock_khz, uint32_t htotal, uint32_t target_mhz, bool video, CmrrValues* out) {
  if (clock_khz == 0 || htotal == 0 || target_mhz == 0) [[unlikely]] return false;
  const uint64_t m = video ? 1000u : 1u, d = video ? 1001u : 1u;
  const uint64_t n = uint64_t(target_mhz) * htotal * m / 1000u;   // at most 2^32 x 2^32 x 1000 / 1000: no wrap
  if (n == 0) [[unlikely]] return false;
  const uint64_t pixels = uint64_t(clock_khz) * d * 1000u;
  const uint64_t vtotal = pixels / n;
  if (vtotal == 0 || vtotal > kVmaxFieldMax) [[unlikely]] return false;
  out->n = n;
  out->m = pixels % n;
  out->vtotal = uint32_t(vtotal);
  return true;
}

VrrTimingRegisters vrr_timing_registers(const DisplayInfo& info, uint32_t scl, uint32_t vmin, uint32_t vmax, uint32_t flipline) {
  VrrTimingRegisters regs;
  regs.vmin = hw_value(info, scl, vmin) - vmin_offset(info) - 1u;
  regs.vmax = hw_value(info, scl, vmax) - 1u;
  regs.flipline = hw_value(info, scl, flipline) - 1u;
  return regs;
}

VrrStatus compute_vrr(const DisplayInfo& info, const VrrRequest& q, VrrConfig* out) {
  if (info.version < 11) [[unlikely]] return VrrStatus::NoVrr;
  if (!info.has_transcoder(q.transcoder) || !info.has_pipe(q.pipe)) [[unlikely]] return VrrStatus::NoSuchTranscoder;
  const ModeTiming& m = q.mode;
  if (m.clock_khz == 0 || m.htotal == 0 || m.vdisplay == 0 || m.vtotal <= m.vdisplay) [[unlikely]] return VrrStatus::BadMode;
  if (info.version < 13 && (q.frame_start_delay < 1 || q.frame_start_delay > 4)) [[unlikely]] return VrrStatus::BadMode;
  VrrConfig c;
  c.pipe = q.pipe;
  c.transcoder = q.transcoder;
  c.set_context_latency = q.set_context_latency;
  c.possible = q.capable || info.version >= 30;

  // The mode's refresh, rounded as DRM's vrefresh, inside the sink range.
  const uint64_t frame = uint64_t(m.htotal) * m.vtotal;
  const uint64_t refresh = (uint64_t(m.clock_khz) * 1000u + frame / 2) / frame;
  c.in_range = q.capable && refresh >= q.min_hz && refresh <= q.max_hz;
  c.enable = q.enable && c.in_range;

  c.fixed_vtotal = m.vtotal;
  if (q.cmrr_target_mhz != 0) {
    // 12.12: version 20+ "with the always-on VRR timing generator", which exists from 30: the fixed timings CMRR stretches are only
    // run by the generator there (below 30 it runs only while VRR is on, and CMRR excludes VRR).
    if (info.version < 30 || c.enable) [[unlikely]] return VrrStatus::NoCmrr;
    if (!compute_cmrr(m.clock_khz, m.htotal, q.cmrr_target_mhz, q.cmrr_video, &c.cmrr_values)) [[unlikely]] return VrrStatus::NoCmrr;
    if (c.cmrr_values.vtotal <= m.vdisplay) [[unlikely]] return VrrStatus::NoCmrr;
    c.cmrr = true;
    c.fixed_vtotal = c.cmrr_values.vtotal;
  }

  if (c.enable) {
    c.vmin = m.vtotal;
    const uint64_t vmax = uint64_t(m.clock_khz) * 1000u / (uint64_t(m.htotal) * q.min_hz);
    c.vmax = vmax > m.vtotal ? uint32_t(vmax > kVmaxFieldMax + 1u ? kVmaxFieldMax + 1u : vmax) : m.vtotal;
    c.flipline = c.vmin;
  } else {
    c.vmin = c.vmax = c.flipline = c.fixed_vtotal;
  }
  // Every hardware value is at least 1 (each register holds value - 1) and fits its field.
  const uint32_t floor = (info.version >= 13 ? 0u : q.set_context_latency) + vmin_offset(info);
  if (c.fixed_vtotal <= floor || c.vmin <= floor) [[unlikely]] return VrrStatus::BadMode;
  if (hw_value(info, q.set_context_latency, c.vmin) - vmin_offset(info) > kVminFieldMax + 1u ||
      hw_value(info, q.set_context_latency, c.vmax) > kVmaxFieldMax + 1u || c.fixed_vtotal > kVminFieldMax + 1u) [[unlikely]] {
    return VrrStatus::BadMode;
  }

  // Guard band.
  const uint32_t extra = (info.version >= 11 && info.version <= 12) ? 1u : 0u;
  const uint32_t below = m.vdisplay + q.set_context_latency + extra;
  if (c.vmin <= below) [[unlikely]] return VrrStatus::BadMode;
  uint32_t cap = c.vmin - below;
  const uint32_t field = info.version >= 13 ? kGuardbandFieldMax : kPipelineFullMax + q.frame_start_delay + 1u;
  cap = cap < field ? cap : field;
  uint32_t guard = q.hdmi ? c.vmin - m.vdisplay : max3(q.prefill_lines, q.psr_wake_lines, q.sdp_lines > q.lobf_lines ? q.sdp_lines : q.lobf_lines);
  guard = guard < cap ? guard : cap;
  c.guardband = guard;
  if (info.version < 13) {
    const uint32_t spent = q.frame_start_delay + 1u;
    c.pipeline_full = guard > spent ? guard - spent : 0u;
  }
  if (info.version >= 30) c.vblank_start = c.fixed_vtotal - guard;

  // Control value.
  using V = IntelDisplaySklVrr;
  if (info.version >= 14) {
    c.ctl = V::kCtlFlipLineEnable | reg::XelpdVrrCtlVrrGuardband(guard);
  } else if (info.version == 13) {
    c.ctl = V::kCtlIgnoreMaxShift | V::kCtlFlipLineEnable | reg::XelpdVrrCtlVrrGuardband(guard);
  } else {
    c.ctl = V::kCtlIgnoreMaxShift | V::kCtlFlipLineEnable | reg::VrrCtlPipelineFull(c.pipeline_full) | V::kCtlPipelineFullOverride;
  }
  if (info.version >= 13 && m.vsync_start <= m.vtotal && m.vsync_end <= m.vtotal) {
    c.vsync = reg::VrrVsyncEnd(m.vtotal - m.vsync_end) | reg::VrrVsyncStart(m.vtotal - m.vsync_start);
  }

  // DC balance.
  if (q.dc_balance) {
    if (info.version < 30 || q.pipe > 1 || !c.enable) [[unlikely]] return VrrStatus::NoDcBalance;
    DcBalance& d = c.dcb;
    d.enable = true;
    d.vmin = c.vmin;
    d.vmax = c.vmax;
    d.max_increase = d.max_decrease = c.vmax - c.vmin;
    d.guardband = uint32_t(div_round_up(uint64_t(c.vmax) * 30u, 100u));
    const uint64_t guard_us = div_round_up(uint64_t(d.guardband) * m.htotal * 1000u, m.clock_khz);
    d.slope = uint32_t(div_round_up(10000u, guard_us == 0 ? 1u : guard_us));
    d.vblank_target = uint32_t(div_round_up(uint64_t(c.vmax - c.vmin) * 50u, 100u));
  }

  // Vblank evasion: from vdisplay (less SCL on 30+) to the vmin vblank start less SCL.
  const uint32_t scl = q.set_context_latency;
  c.evasion_start = info.version >= 30 && m.vdisplay > scl ? m.vdisplay - scl : m.vdisplay;
  const uint32_t vmin_hw = hw_value(info, scl, c.vmin) - vmin_offset(info);
  const uint32_t vmin_vblank_start = vmin_hw > guard ? vmin_hw - guard : 0u;
  c.evasion_end = vmin_vblank_start > scl ? vmin_vblank_start - scl : 0u;
  *out = c;
  return VrrStatus::Ok;
}

// ------------------------------------------------------------------ IntelDisplaySklVrr
uint32_t IntelDisplaySklVrr::push_value(bool send) const {
  return kPushEnable | (send ? kPushSend : 0u) | (info_.version >= 20 ? kPushFrameChange : 0u);
}

void IntelDisplaySklVrr::write_timings(uint8_t transcoder, const VrrTimingRegisters& regs) {
  r_.write32(trans_reg(vrrreg::kVmin, transcoder), regs.vmin);
  r_.write32(trans_reg(vrrreg::kVmax, transcoder), regs.vmax);
  r_.write32(trans_reg(vrrreg::kFlipline, transcoder), regs.flipline);
}

void IntelDisplaySklVrr::write_cmrr(const VrrConfig& c) {
  if (!c.cmrr) return;
  r_.write32(trans_reg(vrrreg::kCmrrMLo, c.transcoder), uint32_t(c.cmrr_values.m));
  r_.write32(trans_reg(vrrreg::kCmrrMHi, c.transcoder), uint32_t(c.cmrr_values.m >> 32));
  r_.write32(trans_reg(vrrreg::kCmrrNLo, c.transcoder), uint32_t(c.cmrr_values.n));
  r_.write32(trans_reg(vrrreg::kCmrrNHi, c.transcoder), uint32_t(c.cmrr_values.n >> 32));
}

void IntelDisplaySklVrr::tg_enable(const VrrConfig& c) {
  r_.write32(trans_reg(vrrreg::kPush, c.transcoder), push_value(false));
  // The full control write is the authoritative one: it carries CMRR (the N_HI write arms the bit, this write would clear it).
  r_.write32(trans_reg(vrrreg::kCtl, c.transcoder), kCtlEnable | c.ctl | (c.cmrr ? kCtlCmrrEnable : 0u));
}

bool IntelDisplaySklVrr::tg_disable(const VrrConfig& c) {
  r_.write32(trans_reg(vrrreg::kCtl, c.transcoder), c.ctl);
  const bool idle = r_.poll32(trans_reg(vrrreg::kStatus, c.transcoder), kStatusLive, 0, time_, kLiveTimeoutUs, kLivePollUs);
  r_.clear_bits32(trans_reg(vrrreg::kPush, c.transcoder), kPushEnable);
  return idle;
}

VrrStatus IntelDisplaySklVrr::transcoder_enable(const VrrConfig& c) {
  if (info_.version < 11) [[unlikely]] return VrrStatus::NoVrr;
  if (!info_.has_transcoder(c.transcoder)) [[unlikely]] return VrrStatus::NoSuchTranscoder;
  if (info_.version == 12 || info_.version == 13) {
    const uint32_t chicken = chicken_trans(info_, c.transcoder);
    if (chicken != 0xFFFFFFFFu) r_.set_bits32(chicken, reg::kPipeVblankWithDelay.mask());
  }
  const uint32_t ctl = trans_reg(vrrreg::kCtl, c.transcoder);
  if (!c.possible) {
    r_.write32(ctl, 0);
    return VrrStatus::Ok;
  }
  write_timings(c.transcoder, vrr_timing_registers(info_, c.set_context_latency, c.fixed_vtotal, c.fixed_vtotal, c.fixed_vtotal));
  write_cmrr(c);
  if (info_.version < 30) r_.write32(ctl, c.ctl);
  if (info_.version >= 13) r_.write32(trans_reg(vrrreg::kVsync, c.transcoder), c.vsync);
  if (info_.version >= 30) tg_enable(c);
  return VrrStatus::Ok;
}

VrrStatus IntelDisplaySklVrr::dcb_enable(const VrrConfig& c) {
  if (!c.dcb.enable) return VrrStatus::Ok;
  if (dmc_ == nullptr || c.pipe > 1) [[unlikely]] return VrrStatus::NoDcBalance;
  const uint8_t t = c.transcoder, p = c.pipe;
  const DcBalance& d = c.dcb;
  r_.write32(reg::TransVrrDcbAdjVmaxCfg(t), reg::VrrDcbAdjVmax(c.vmax - 1u));
  r_.write32(reg::TransVrrDcbAdjVmaxCfgLive(t), reg::VrrDcbAdjVmax(c.vmax - 1u));
  r_.write32(reg::TransVrrDcbVmax(t), reg::VrrDcbVmax(c.vmax - 1u));
  r_.write32(reg::TransVrrDcbVmaxLive(t), reg::VrrDcbVmax(c.vmax - 1u));
  r_.write32(reg::TransVrrDcbFlipline(t), reg::VrrDcbFlipline(c.flipline - 1u));
  r_.write32(reg::TransVrrDcbFliplineLive(t), reg::VrrDcbFlipline(c.flipline - 1u));
  r_.write32(reg::TransVrrDcbAdjFliplineCfgLive(t), reg::VrrDcbAdjFlipline(c.flipline - 1u));
  r_.write32(reg::TransVrrDcbAdjFliplineCfg(t), reg::VrrDcbAdjFlipline(c.flipline - 1u));
  r_.write32(reg::PipedmcDcbVmin(p), d.vmin - 1u);
  r_.write32(reg::PipedmcDcbVmax(p), d.vmax - 1u);
  r_.write32(reg::PipedmcDcbMaxIncrease(p), d.max_increase);
  r_.write32(reg::PipedmcDcbMaxDecrease(p), d.max_decrease);
  r_.write32(reg::PipedmcDcbGuardband(p), d.guardband);
  r_.write32(reg::PipedmcDcbSlope(p), d.slope);
  r_.write32(reg::PipedmcDcbVblank(p), d.vblank_target);
  if (!dmc_->configure_event(p + 1u, kPipeDmcEventAdaptiveDcbTrigger, true)) [[unlikely]] {
    dcb_on_[p] = true;   // undo everything written, the event included
    dcb_disable(c);
    return VrrStatus::DmcEvent;
  }
  r_.write32(reg::TransAdaptiveSyncDcbCtl(t), kAdaptiveSyncCounterEnable);
  r_.write32(reg::PipedmcDcbCtl(p), kPipeDmcDcbEnable);
  r_.set_bits32(trans_reg(vrrreg::kCtl, t), kCtlDcbAdjEnable);
  dcb_on_[p] = true;
  return VrrStatus::Ok;
}

void IntelDisplaySklVrr::dcb_disable(const VrrConfig& c) {
  if (c.pipe > 1 || !dcb_on_[c.pipe]) return;
  const uint8_t t = c.transcoder, p = c.pipe;
  r_.write32(reg::PipedmcDcbCtl(p), 0);
  if (dmc_ != nullptr) (void)dmc_->configure_event(p + 1u, kPipeDmcEventAdaptiveDcbTrigger, false);   // a missing handler has nothing to turn off
  r_.write32(reg::TransAdaptiveSyncDcbCtl(t), 0);
  const uint32_t pipedmc[] = {reg::PipedmcDcbVmin(p),     reg::PipedmcDcbVmax(p),  reg::PipedmcDcbMaxIncrease(p), reg::PipedmcDcbMaxDecrease(p),
                              reg::PipedmcDcbGuardband(p), reg::PipedmcDcbSlope(p), reg::PipedmcDcbVblank(p)};
  for (const uint32_t offset : pipedmc) r_.write32(offset, 0);
  const uint32_t trans[] = {reg::TransVrrDcbAdjVmaxCfgLive(t), reg::TransVrrDcbAdjFliplineCfgLive(t), reg::TransVrrDcbVmaxLive(t),
                            reg::TransVrrDcbFliplineLive(t),   reg::TransVrrDcbAdjVmaxCfg(t),         reg::TransVrrDcbAdjFliplineCfg(t),
                            reg::TransVrrDcbVmax(t),           reg::TransVrrDcbFlipline(t)};
  for (const uint32_t offset : trans) r_.write32(offset, 0);
  r_.clear_bits32(trans_reg(vrrreg::kCtl, t), kCtlDcbAdjEnable);
  dcb_on_[p] = false;
}

VrrStatus IntelDisplaySklVrr::enable(const VrrConfig& c) {
  if (info_.version < 11) [[unlikely]] return VrrStatus::NoVrr;
  if (!info_.has_transcoder(c.transcoder)) [[unlikely]] return VrrStatus::NoSuchTranscoder;
  if (!c.enable) return VrrStatus::Ok;
  if (r_.read32(trans_reg(vrrreg::kCtl, c.transcoder)) == kAllOnes) [[unlikely]] return VrrStatus::DeviceNotAnswering;
  write_timings(c.transcoder, vrr_timing_registers(info_, c.set_context_latency, c.vmin, c.vmax, c.flipline));
  const VrrStatus dcb = dcb_enable(c);
  if (info_.version < 30) tg_enable(c);
  return dcb;
}

bool IntelDisplaySklVrr::push_pending(uint8_t transcoder) {
  if (!info_.has_transcoder(transcoder)) [[unlikely]] return false;
  const uint32_t value = r_.read32(trans_reg(vrrreg::kPush, transcoder));
  return value != kAllOnes && (value & kPushSend) != 0;
}

VrrStatus IntelDisplaySklVrr::push(const VrrConfig& c) {
  if (!info_.has_transcoder(c.transcoder)) [[unlikely]] return VrrStatus::NoSuchTranscoder;
  const uint32_t old = r_.read32(trans_reg(vrrreg::kPush, c.transcoder));
  if (old == kAllOnes) [[unlikely]] return VrrStatus::DeviceNotAnswering;
  if (old & kPushSend) return VrrStatus::PushPending;   // the hardware has not taken the last one: an ordinary outcome
  r_.write32(trans_reg(vrrreg::kPush, c.transcoder), push_value(true));
  return VrrStatus::Ok;
}

VrrStatus IntelDisplaySklVrr::disable(const VrrConfig& c) {
  if (info_.version < 11) [[unlikely]] return VrrStatus::NoVrr;
  if (!info_.has_transcoder(c.transcoder)) [[unlikely]] return VrrStatus::NoSuchTranscoder;
  if (!c.enable) return VrrStatus::Ok;
  bool idle = true;
  if (info_.version < 30) idle = tg_disable(c);
  dcb_disable(c);
  write_timings(c.transcoder, vrr_timing_registers(info_, c.set_context_latency, c.fixed_vtotal, c.fixed_vtotal, c.fixed_vtotal));
  if (!idle) [[unlikely]] return VrrStatus::StillLive;
  return VrrStatus::Ok;
}

VrrStatus IntelDisplaySklVrr::transcoder_disable(const VrrConfig& c) {
  if (!info_.has_transcoder(c.transcoder)) [[unlikely]] return VrrStatus::NoSuchTranscoder;
  if (info_.version < 30 || !c.possible) return VrrStatus::Ok;
  if (!tg_disable(c)) [[unlikely]] return VrrStatus::StillLive;
  return VrrStatus::Ok;
}

void IntelDisplaySklVrr::dcb_flip(const VrrConfig& c) {
  if (!c.dcb.enable || c.pipe > 1 || !dcb_on_[c.pipe]) return;
  r_.write32(reg::PipedmcDcbFlipCount(c.pipe), ++flip_count_[c.pipe]);
}

void IntelDisplaySklVrr::dcb_reset(const VrrConfig& c) {
  if (!c.dcb.enable || c.pipe > 1) return;
  flip_count_[c.pipe] = 0;
  r_.write32(reg::PipedmcDcbFlipCount(c.pipe), 0);
  r_.write32(reg::PipedmcDcbBalanceReset(c.pipe), 0);
}

DcbNext IntelDisplaySklVrr::read_dcb_next(uint8_t transcoder) {
  DcbNext next;
  if (transcoder > 1 || info_.version < 30) [[unlikely]] return next;
  const uint32_t flip = r_.read32(reg::TransVrrDcbAdjFliplineCfgLive(transcoder));
  const uint32_t vmax = r_.read32(reg::TransVrrDcbAdjVmaxCfgLive(transcoder));
  if (flip != kAllOnes && reg::kVrrDcbAdjFliplineCntMask.take(flip) != 0) {
    next.flipline_valid = true;
    next.flipline_vtotal = reg::kVrrDcbAdjFliplineMask.take(flip) + 1u;
  }
  if (vmax != kAllOnes && reg::kVrrDcbAdjVmaxCntMask.take(vmax) != 0) {
    next.vmax_valid = true;
    next.vmax_vtotal = reg::kVrrDcbAdjVmaxMask.take(vmax) + 1u;
  }
  return next;
}

VrrStatus IntelDisplaySklVrr::read_state(uint8_t transcoder, VrrHwState* out) {
  if (info_.version < 11) [[unlikely]] return VrrStatus::NoVrr;
  if (!info_.has_transcoder(transcoder)) [[unlikely]] return VrrStatus::NoSuchTranscoder;
  const uint32_t ctl = r_.read32(trans_reg(vrrreg::kCtl, transcoder));
  if (ctl == kAllOnes) [[unlikely]] return VrrStatus::DeviceNotAnswering;
  VrrHwState s;
  s.enabled = (ctl & kCtlEnable) != 0;
  s.flipline_enabled = (ctl & kCtlFlipLineEnable) != 0;
  s.cmrr = (ctl & kCtlCmrrEnable) != 0;
  s.dcb = (ctl & kCtlDcbAdjEnable) != 0;
  if (info_.version >= 13) s.guardband = reg::kXelpdVrrCtlVrrGuardbandMask.take(ctl);
  else s.pipeline_full = reg::kVrrCtlPipelineFullMask.take(ctl);
  s.live = (r_.read32(trans_reg(vrrreg::kStatus, transcoder)) & kStatusLive) != 0;
  s.push_enabled = (r_.read32(trans_reg(vrrreg::kPush, transcoder)) & kPushEnable) != 0;
  s.vmin = (r_.read32(trans_reg(vrrreg::kVmin, transcoder)) & kVminFieldMax) + 1u;
  s.vmax = (r_.read32(trans_reg(vrrreg::kVmax, transcoder)) & kVmaxFieldMax) + 1u;
  s.flipline = (r_.read32(trans_reg(vrrreg::kFlipline, transcoder)) & kVmaxFieldMax) + 1u;
  *out = s;
  return VrrStatus::Ok;
}

// ------------------------------------------------------------------ CMTG
bool cmtg_present(const DisplayInfo& info, uint8_t cmtg) {
  if (cmtg > 1 || info.version < 13 || info.platform == Platform::Dg2) return false;
  if (info.version >= 20 && !info.has_cmtg) return false;
  return cmtg == 0 || info.version >= 20;
}

bool cmtg_allowed(const DisplayInfo& info, uint8_t transcoder, bool edp) {
  return info.version == 35 && edp && transcoder <= kTranscoderB && cmtg_present(info, transcoder);
}

uint32_t cmtg_hw_gb(uint32_t linetime_eighth_us) {
  const uint32_t line_us = linetime_eighth_us != 0 ? uint32_t(div_round_up(linetime_eighth_us, 8u)) : 75u;
  const uint32_t breakeven = uint32_t(div_round_up(55u, line_us)), exit = uint32_t(div_round_up(40u, line_us));
  return reg::kCmtgHwGbBreakevenMask.place(breakeven) | reg::kCmtgHwGbDc5ExitLatencyMask.place(exit) | reg::kCmtgHwGbUpLwBgDiffMask.place(1);
}

CmtgStatus IntelDisplaySklCmtg::read(CmtgState* out) {
  if (!cmtg_present(info_, 0)) return CmtgStatus::NotPresent;
  CmtgState s;
  const uint32_t a = r_.read32(cmtg_ctl(0));
  if (a == kAllOnes) [[unlikely]] return CmtgStatus::DeviceNotAnswering;
  s.a_enabled = (a & kCtlEnable) != 0;
  if (cmtg_present(info_, 1)) s.b_enabled = (r_.read32(cmtg_ctl(1)) & kCtlEnable) != 0;
  if (info_.has_transcoder(kTranscoderA)) s.a_secondary = (r_.read32(trans_reg(kTransDdiFuncCtl2, kTranscoderA)) & kSecondaryMode) != 0;
  if (info_.has_transcoder(kTranscoderB)) s.b_secondary = (r_.read32(trans_reg(kTransDdiFuncCtl2, kTranscoderB)) & kSecondaryMode) != 0;
  *out = s;
  return CmtgStatus::Ok;
}

CmtgStatus IntelDisplaySklCmtg::sanitize() {
  CmtgState s;
  const CmtgStatus status = read(&s);
  if (status != CmtgStatus::Ok) return status;
  if (info_.version < 20 && (s.a_secondary || s.b_secondary)) return CmtgStatus::NeedsModeset;
  if (s.a_secondary) r_.clear_bits32(trans_reg(kTransDdiFuncCtl2, kTranscoderA), kSecondaryMode);
  if (s.b_secondary) r_.clear_bits32(trans_reg(kTransDdiFuncCtl2, kTranscoderB), kSecondaryMode);
  uint32_t clk_mask = 0;
  if (s.a_enabled) {
    r_.clear_bits32(cmtg_ctl(0), kCtlEnable);
    clk_mask |= kClkSelAMask;
  }
  if (s.b_enabled) {
    r_.clear_bits32(cmtg_ctl(1), kCtlEnable);
    clk_mask |= kClkSelBMask;
  }
  if (info_.version >= 14 && clk_mask != 0) r_.update32(kCmtgClkSel, clk_mask, 0);   // 0 = disabled
  enabled_[0] = enabled_[1] = false;
  return CmtgStatus::Ok;
}

CmtgStatus IntelDisplaySklCmtg::enable(uint8_t t, bool edp, const TimingRegisters& tm, const VrrConfig& vrr, const DpMn& m_n,
                                       uint32_t linetime_eighth_us) {
  if (!cmtg_allowed(info_, t, edp)) [[unlikely]] return CmtgStatus::NotAllowed;
  if (r_.read32(cmtg_ctl(t)) == kAllOnes) [[unlikely]] return CmtgStatus::DeviceNotAnswering;
  // Clock select.
  if (t == kTranscoderA) r_.update32(kCmtgClkSel, kClkSelAMask, kClkSelAPhyA);
  else r_.update32(kCmtgClkSel, kClkSelBMask, kClkSelBPhyB);
  // The transcoder's timings into the CMTG block.
  r_.write32(cmtg_reg(treg::kHtotal, t), tm.htotal);
  r_.write32(cmtg_reg(treg::kHblank, t), tm.hblank);
  r_.write32(cmtg_reg(treg::kHsync, t), tm.hsync);
  r_.write32(cmtg_reg(treg::kVtotal, t), tm.vtotal);
  r_.write32(cmtg_reg(treg::kVblank, t), tm.vblank);
  r_.write32(cmtg_reg(treg::kVsync, t), tm.vsync);
  if (tm.write_vsyncshift) r_.write32(cmtg_reg(treg::kVsyncShift, t), tm.vsyncshift);
  if (tm.write_scl) r_.write32(cmtg_reg(treg::kSetContextLatency, t), tm.set_context_latency);
  // Fixed VRR timings, the control and the link M/N.
  const VrrTimingRegisters fixed = vrr_timing_registers(info_, vrr.set_context_latency, vrr.fixed_vtotal, vrr.fixed_vtotal, vrr.fixed_vtotal);
  r_.write32(cmtg_reg(vrrreg::kVmin, t), fixed.vmin);
  r_.write32(cmtg_reg(vrrreg::kVmax, t), fixed.vmax);
  r_.write32(cmtg_reg(vrrreg::kFlipline, t), fixed.flipline);
  r_.write32(cmtg_reg(vrrreg::kCtl, t), IntelDisplaySklVrr::kCtlEnable | IntelDisplaySklVrr::kCtlFlipLineEnable |
                                            reg::XelpdVrrCtlVrrGuardband(vrr.guardband) | (vrr.cmrr ? IntelDisplaySklVrr::kCtlCmrrEnable : 0u));
  r_.write32(cmtg_reg(treg::kLinkM1, t), m_n.link_m);
  r_.write32(cmtg_reg(treg::kLinkN1, t), m_n.link_n);
  // Sync to the port and enable.
  r_.set_bits32(cmtg_ctl(t), kCtlSyncToPort | kCtlEnable);
  if (!r_.poll32(cmtg_ctl(t), kCtlSyncToPort, 0, time_, kTimeoutUs, kPollUs)) [[unlikely]] return CmtgStatus::SyncTimeout;
  r_.write32(kCmtgHwGb + 0x100u * t, cmtg_hw_gb(linetime_eighth_us));
  r_.set_bits32(trans_reg(kTransDdiFuncCtl2, t), kSecondaryMode);
  r_.set_bits32(kCmtgScanlineGb1 + 0x20u * t, kHwGbEnable);
  enabled_[t] = true;
  if (irq_ != nullptr) irq_->set_cmtg_vblank(t, true);
  return CmtgStatus::Ok;
}

CmtgStatus IntelDisplaySklCmtg::disable(uint8_t t) {
  if (t > 1 || !enabled_[t]) return CmtgStatus::Ok;
  enabled_[t] = false;
  r_.clear_bits32(cmtg_reg(vrrreg::kCtl, t), IntelDisplaySklVrr::kCtlEnable | IntelDisplaySklVrr::kCtlFlipLineEnable);
  r_.clear_bits32(trans_reg(kTransDdiFuncCtl2, t), kSecondaryMode);
  r_.clear_bits32(kCmtgScanlineGb1 + 0x20u * t, kHwGbEnable);
  r_.clear_bits32(cmtg_ctl(t), kCtlEnable);
  if (!r_.poll32(cmtg_ctl(t), kCtlState, 0, time_, kTimeoutUs, kPollUs)) [[unlikely]] return CmtgStatus::DisableTimeout;
  r_.update32(kCmtgClkSel, t == kTranscoderA ? kClkSelAMask : kClkSelBMask, 0);
  if (irq_ != nullptr) irq_->set_cmtg_vblank(t, false);
  return CmtgStatus::Ok;
}

}  // namespace hardware::intel_display_skl
