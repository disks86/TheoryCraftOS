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
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDdi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDekel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {
namespace {

constexpr uint32_t kNone = 0xFFFFFFFFu;
constexpr uint32_t kBufEnable = 1u << 31, kBufD2dEnable = 1u << 29, kBufD2dState = 1u << 28, kBufIdle = 1u << 7, kBufTcOwnership = 1u << 6,
                   kBufDdiA4Lanes = 1u << 4, kBufReversal = 1u << 16;
constexpr uint32_t kTpEnable = 1u << 31, kTpFec = 1u << 30, kTpModeMst = 1u << 27, kTpEnhanced = 1u << 18, kTpPatternMask = 7u << 8,
                   kTpTps4Mask = 3u << 19;
constexpr uint32_t kTpStatusFecLive = 1u << 28, kTpStatusIdleDone = 1u << 25, kTpStatusActSent = 1u << 24;
constexpr uint32_t kFuncEnable = 1u << 31, kFuncVcPayload = 1u << 8, kFuncHdcp = 1u << 9, kFuncScrambling = 1u << 0, kFuncHighTmds = 1u << 4;
constexpr uint32_t kFuncPortMask9 = 7u << 28, kFuncPortMask12 = 0xFu << 27, kFuncModeMask = 7u << 24;
constexpr uint32_t kDp2Coding128 = 1u << 31;
constexpr uint32_t kPortBufIoSelectTbt = 1u << 11, kPortBufReversal = 1u << 16, kPortBufWidthMask = 7u << 1, kPortBufDataMask = 3u << 18,
                   kPortBufData40 = 2u << 18;
constexpr uint32_t kDpModeX1 = 1u << 6, kDpModeX2 = 1u << 7;   // MG_DP_MODE_CFG_DP_X1/X2_MODE (Dekel uses the same bits)

bool skylake_class(const DisplayInfo& i) { return i.version == 9 && i.platform != Platform::Broxton && i.platform != Platform::GeminiLake; }

uint32_t trans_offset(uint32_t offset_a, uint8_t transcoder) {
  constexpr uint32_t blocks[] = {0x60000, 0x61000, 0x62000, 0x63000, 0x6F000, 0x6B000, 0x6B800};
  return transcoder < 7 ? offset_a - 0x60000u + blocks[transcoder] : kNone;
}

}  // namespace

// ------------------------------------------------------------------ values

bool adlp_phy_link_rate_code(uint32_t port_clock, uint32_t* code) {
  switch (port_clock) {
    case 162000: *code = 0; return true;
    case 270000: *code = 1; return true;
    case 540000: *code = 2; return true;
    case 810000: *code = 3; return true;
    case 216000: *code = 4; return true;
    case 243000: *code = 5; return true;
    case 324000: *code = 6; return true;
    case 432000: *code = 7; return true;
    default: return false;
  }
}

bool ddi_buf_ctl_value(const DisplayInfo& info, const DdiPortConfig& c, uint32_t* value) {
  if (!info.has_port(c.port)) [[unlikely]] return false;
  const bool dp = output_is_dp(c.output);
  const bool lanes_ok = dp ? (c.lanes == 1 || c.lanes == 2 || c.lanes == 4) : (c.lanes == 3 || c.lanes == 4);
  if (!lanes_ok) [[unlikely]] return false;
  uint32_t v = 0;
  if (dp || info.version >= 14) v |= ddi_port_width_encode(c.lanes) << 1;
  v |= c.lane_reversal ? kBufReversal : 0u;
  v |= (c.port == kPortA && c.ddi_a_4_lanes && info.version < 11) ? kBufDdiA4Lanes : 0u;
  const bool type_c = phy_is_type_c(info, port_to_phy(info, c.port));
  if (info.platform == Platform::AlderLakeP && type_c) {
    uint32_t code = 0;
    if (dp) {
      if (!adlp_phy_link_rate_code(c.port_clock, &code)) [[unlikely]] return false;
      v |= code << 20;
    }
    v |= c.thunderbolt ? 0u : kBufTcOwnership;
  }
  if (info.version >= 11 && info.version <= 13 && type_c) {
    // Lane stagger: ceil(port_clock / (symbol size x 1000)), 10-bit symbols on 8b/10b and TMDS, 32-bit on 128b/132b.
    const uint32_t symbol = c.port_clock >= 1000000 && dp ? 32u : 10u;
    const uint32_t stagger = (c.port_clock + symbol * 1000u - 1u) / (symbol * 1000u);
    v |= (stagger > 0xFFu ? 0xFFu : stagger) << 8;
  }
  if (info.version >= 14) v |= (dp && c.port_clock >= 1000000) ? reg::kDdiBufPortData40bit : reg::kDdiBufPortData10bit;
  *value = v;
  return true;
}

uint32_t port_buf_ctl1_offset(uint8_t version, uint8_t port) {
  if (version < 14) [[unlikely]] return kNone;
  uint32_t index;
  if (port == kPortA || port == kPortB) {
    if (version < 20) return 0x64004u + 0x100u * port;
    index = port + 7u;
  } else if (port >= kPortTc1 && port <= kPortTc1 + 3u) {
    index = port;
  } else [[unlikely]] {
    return kNone;
  }
  return 0x16F200u + 0x200u * (index - 3u);
}

FuncCtlStatus trans_ddi_func_ctl(const DisplayInfo& info, const TransDdiConfig& c, uint32_t* ctl, uint32_t* ctl2) {
  if (!info.has_transcoder(c.transcoder) || c.transcoder >= kTranscoderDsi0) [[unlikely]] return FuncCtlStatus::NoSuchTranscoder;
  if (!info.has_port(c.port)) [[unlikely]] return FuncCtlStatus::NoSuchPort;
  uint32_t v = 0, v2 = 0;
  v |= info.version >= 12 ? (uint32_t(c.port) + 1u) << 27 : uint32_t(c.port) << 28;
  if (uint8_t(c.mode) > uint8_t(DdiMode::Dp128b132b)) [[unlikely]] return FuncCtlStatus::BadMode;
  if (c.mode == DdiMode::Dp128b132b && info.platform != Platform::Dg2 && info.version < 14) [[unlikely]] return FuncCtlStatus::BadMode;
  v |= uint32_t(c.mode) << 24;
  switch (c.bpc) {
    case 8: break;
    case 10: v |= 1u << 20; break;
    case 6: v |= 2u << 20; break;
    case 12: v |= 3u << 20; break;
    default: return FuncCtlStatus::BadBpc;
  }
  v |= c.vsync_high ? 1u << 17 : 0u;
  v |= c.hsync_high ? 1u << 16 : 0u;
  if (c.transcoder == kTranscoderEdp) {
    if (c.pipe > kPipeD) [[unlikely]] return FuncCtlStatus::BadEdpPipe;
    const uint32_t input = c.pipe == kPipeA ? (c.edp_a_on ? 0u : 4u) : 4u + c.pipe;
    v |= input << 12;
  }
  const bool dp = c.mode == DdiMode::DpSst || c.mode == DdiMode::DpMst || c.mode == DdiMode::Dp128b132b;
  if (info.version >= 12 && (c.mode == DdiMode::DpMst || c.mode == DdiMode::Dp128b132b)) {
    if (c.mst_master > kTranscoderD) [[unlikely]] return FuncCtlStatus::NoSuchTranscoder;
    v |= uint32_t(c.mst_master) << 10;
  }
  v |= c.hdcp_signalling ? kFuncHdcp : 0u;
  if (!dp) {
    v |= c.hdmi_scrambling ? kFuncScrambling : 0u;
    v |= c.high_tmds_char_rate ? kFuncHighTmds : 0u;
  }
  if (dp || info.version >= 14) v |= ddi_port_width_encode(c.lanes) << 1;
  if (c.port_sync_master != 0xFF) {
    if (info.version > 30) [[unlikely]] return FuncCtlStatus::PortSyncDefeatured;   // Wa_16024710867
    if (info.version < 11) {
      if (c.port_sync_master > kTranscoderD) [[unlikely]] return FuncCtlStatus::NoSuchTranscoder;
      v |= 1u << 15 | uint32_t(c.port_sync_master) << 18;
    } else {
      v2 = 1u << 4 | (c.port_sync_master == kTranscoderEdp ? 0u : uint32_t(c.port_sync_master) + 1u);
    }
  }
  *ctl = v;
  *ctl2 = v2;
  return FuncCtlStatus::Ok;
}

uint32_t dp_tp_ctl_offset(const DisplayInfo& info, uint8_t port, uint8_t transcoder) {
  if (info.version >= 12) return transcoder <= kTranscoderEdp ? trans_offset(0x60540, transcoder) : kNone;
  return port < kPortCount ? 0x64040u + 0x100u * port : kNone;
}
uint32_t dp_tp_status_offset(const DisplayInfo& info, uint8_t port, uint8_t transcoder) {
  const uint32_t ctl = dp_tp_ctl_offset(info, port, transcoder);
  return ctl == kNone ? kNone : ctl + 4u;
}

uint32_t dp_tp_pattern_bits(DpPattern pattern) {
  constexpr uint32_t kCodes[6] = {0, 1, 4, 5, 2, 3};   // TPS1, TPS2, TPS3, TPS4, idle, normal
  return kCodes[uint32_t(pattern) < 6 ? uint32_t(pattern) : 5u] << 8;
}

bool msa_misc_value(uint8_t bpc, MsaColor color, bool vsc_colorimetry, uint32_t* value) {
  uint32_t v = 1u;   // synchronous clock
  switch (bpc) {
    case 6: break;
    case 8: v |= 1u << 5; break;
    case 10: v |= 2u << 5; break;
    case 12: v |= 3u << 5; break;
    default: return false;
  }
  switch (color) {
    case MsaColor::RgbFull: break;
    case MsaColor::RgbLimited: v |= 1u << 3; break;                // CEA range
    case MsaColor::Ycbcr444Bt709: v |= 2u << 1 | 1u << 4; break;
    case MsaColor::Ycbcr420: vsc_colorimetry = true; break;        // 4:2:0 is described by the VSC SDP only
  }
  v |= vsc_colorimetry ? 1u << 14 : 0u;
  *value = v;
  return true;
}

TcDpMode tc_dp_mode(PinAssignment assignment, uint8_t lanes) {
  TcDpMode m;
  const auto both = [&](bool x1) {
    m.lane0_x1 = m.lane1_x1 = x1;
    m.lane0_x2 = m.lane1_x2 = !x1;
  };
  switch (assignment) {
    case PinAssignment::None:
      if (lanes == 1) m.lane1_x1 = true;
      else both(false);
      break;
    case PinAssignment::A:
      if (lanes == 4) both(false);
      break;
    case PinAssignment::B:
      if (lanes == 2) both(false);
      break;
    case PinAssignment::C:
    case PinAssignment::D:
    case PinAssignment::E:
    case PinAssignment::F:
      both(lanes == 1);
      break;
  }
  return m;
}

uint8_t ddi_min_voltage_level(const DisplayInfo& info, uint32_t port_clock) {
  if (port_clock <= 594000) return 0;
  if (info.platform == Platform::JasperLake || info.platform == Platform::ElkhartLake) return 3;
  if (info.version == 12 || info.version == 13) return 2;
  if (info.version == 11 || info.version >= 14) return 1;
  return 0;
}

bool mso_allowed(const DisplayInfo& info, uint8_t pipe) {
  if (info.version > 20) return info.has_pipe(pipe);
  if (info.platform == Platform::AlderLakeP) return pipe == kPipeA || pipe == kPipeB;
  return info.version >= 12 && pipe == kPipeA;
}

bool dpcd_write_payload(IDpcdAux& aux, driver::ITimeSource& time, uint8_t vcpi, uint8_t start_slot, uint8_t slot_count) {
  const uint8_t clear = dpcd::kPayloadTableUpdated;
  if (!aux.dpcd_write(dpcd::kPayloadTableUpdateStatus, ConstByteView(&clear, 1))) [[unlikely]] return false;
  const uint8_t payload[3] = {vcpi, start_slot, slot_count};
  if (!aux.dpcd_write(dpcd::kPayloadAllocateSet, ConstByteView(payload, 3))) [[unlikely]] return false;
  uint8_t status = 0;
  return driver::IRegisterSpace::poll(time, kPayloadUpdateTimeoutUs, kPayloadPollUs, [&] {
    return aux.dpcd_read(dpcd::kPayloadTableUpdateStatus, ByteView(&status, 1)) && (status & dpcd::kPayloadTableUpdated) != 0;
  });
}

bool dpcd_wait_act_handled(IDpcdAux& aux, driver::ITimeSource& time) {
  uint8_t status = 0;
  return driver::IRegisterSpace::poll(time, kActHandledTimeoutUs, kPayloadPollUs, [&] {
    return aux.dpcd_read(dpcd::kPayloadTableUpdateStatus, ByteView(&status, 1)) && (status & dpcd::kPayloadActHandled) != 0;
  });
}

const char* ddi_status_name(DdiStatus status) {
  switch (status) {
    case DdiStatus::Ok: return "ok";
    case DdiStatus::NoSuchPort: return "no such port";
    case DdiStatus::NoSuchTranscoder: return "no such transcoder";
    case DdiStatus::BufferNotActive: return "buffer stayed idle";
    case DdiStatus::BufferNotIdle: return "buffer did not go idle";
    case DdiStatus::D2dTimeout: return "D2D link time-out";
    case DdiStatus::IdleDoneTimeout: return "idle pattern time-out";
    case DdiStatus::ActTimeout: return "ACT time-out";
    case DdiStatus::FecTimeout: return "FEC status time-out";
    case DdiStatus::DekelRefused: return "Dekel window refused";
    case DdiStatus::DpModeNotTaken: return "DP mode did not stick";
    case DdiStatus::NotApplicable: return "not applicable";
  }
  return "?";
}

// ------------------------------------------------------------------ IntelDisplaySklDdi

DdiStatus IntelDisplaySklDdi::write_tc_dp_mode(uint8_t port, PinAssignment assignment, uint8_t lanes) {
  const PhyKind kind = port_phy_kind(info_, port);
  if (kind != PhyKind::Mg && kind != PhyKind::Dekel) return DdiStatus::NotApplicable;
  const uint8_t tc = port_to_tc(info_, port);
  if (tc == 0xFF) [[unlikely]] return DdiStatus::NoSuchPort;
  const TcDpMode m = tc_dp_mode(assignment, lanes);
  const uint32_t want[2] = {(m.lane0_x1 ? kDpModeX1 : 0u) | (m.lane0_x2 ? kDpModeX2 : 0u), (m.lane1_x1 ? kDpModeX1 : 0u) | (m.lane1_x2 ? kDpModeX2 : 0u)};
  const uint32_t mask = kDpModeX1 | kDpModeX2;
  if (kind == PhyKind::Mg) {
    for (uint32_t ln = 0; ln < 2; ++ln) r_.update32(phy::MgDpMode(ln, tc), mask, want[ln]);
    return DdiStatus::Ok;
  }
  if (dekel_ == nullptr) [[unlikely]] return DdiStatus::DekelRefused;
  for (uint32_t ln = 0; ln < 2; ++ln)
    if (!dekel_->rmw(tc, phy::DklDpMode(tc, ln), mask, want[ln])) [[unlikely]] return DdiStatus::DekelRefused;
  // Wa_14018221282: read both back and rewrite what did not stick.
  for (uint32_t ln = 0; ln < 2; ++ln) {
    uint32_t value = 0;
    if (!dekel_->read(tc, phy::DklDpMode(tc, ln), &value)) [[unlikely]] return DdiStatus::DekelRefused;
    if ((value & mask) == want[ln]) continue;
    if (!dekel_->rmw(tc, phy::DklDpMode(tc, ln), mask, want[ln])) [[unlikely]] return DdiStatus::DekelRefused;
    if (!dekel_->read(tc, phy::DklDpMode(tc, ln), &value)) [[unlikely]] return DdiStatus::DekelRefused;
    if ((value & mask) != want[ln]) [[unlikely]] return DdiStatus::DpModeNotTaken;
  }
  return DdiStatus::Ok;
}

uint32_t IntelDisplaySklDdi::initial_tp_ctl(const DdiLink& link) const {
  uint32_t v = kTpEnable | dp_tp_pattern_bits(DpPattern::Tps1);
  if (link.mst || link.uhbr) v |= kTpModeMst;
  else if (link.enhanced_framing) v |= kTpEnhanced;
  return v;
}

bool IntelDisplaySklDdi::wait_buffer_active(uint8_t port) {
  if (info_.version < 10) {
    time_.delay_us(kSkylakeBufActiveUs);
    return true;
  }
  return r_.poll32(reg::DdiBufCtl(port), kBufIdle, 0, time_, kBufActiveTimeoutUs, 10);
}

DdiStatus IntelDisplaySklDdi::d2d(uint8_t port, bool on) {
  if (info_.version < 14) return DdiStatus::Ok;
  const uint32_t offset = info_.version >= 20 ? reg::DdiBufCtl(port) : port_buf_ctl1_offset(info_.version, port);
  if (offset == kNone) [[unlikely]] return DdiStatus::NoSuchPort;
  r_.update32(offset, kBufD2dEnable, on ? kBufD2dEnable : 0u);
  if (!r_.poll32(offset, kBufD2dState, on ? kBufD2dState : 0u, time_, kD2dTimeoutUs, 5)) [[unlikely]] return DdiStatus::D2dTimeout;
  return DdiStatus::Ok;
}

DdiStatus IntelDisplaySklDdi::prepare_link_retrain(const DdiLink& link) {
  if (!info_.has_port(link.port)) [[unlikely]] return DdiStatus::NoSuchPort;
  const uint32_t tp = dp_tp_ctl_offset(info_, link.port, link.transcoder);
  if (tp == kNone) [[unlikely]] return DdiStatus::NoSuchTranscoder;
  r_.write32(tp, initial_tp_ctl(link));
  if (info_.version >= 14) {
    const DdiStatus d = d2d(link.port, true);
    if (d != DdiStatus::Ok) [[unlikely]] return d;
    return enable_buffer(link);
  }
  // ADL-P Type-C outside Thunderbolt mode: clear the Dekel PCS core soft reset of both PHY lanes (a TBT to DP-alt switch leaves it).
  if (info_.platform == Platform::AlderLakeP && port_phy_kind(info_, link.port) == PhyKind::Dekel && !link.thunderbolt) {
    const uint8_t tc = port_to_tc(info_, link.port);
    if (dekel_ == nullptr || tc == 0xFF) [[unlikely]] return DdiStatus::DekelRefused;
    for (uint32_t ln = 0; ln < 2; ++ln)
      if (!dekel_->rmw(tc, phy::DklPcsDw5(tc, ln), phy::kDklPcsDw5CoreSoftreset.mask(), 0)) [[unlikely]] return DdiStatus::DekelRefused;
  }
  return enable_buffer(link);
}

DdiStatus IntelDisplaySklDdi::d2d_enable(uint8_t port) { return d2d(port, true); }

DdiStatus IntelDisplaySklDdi::enable_buffer(const DdiLink& link) {
  if (!info_.has_port(link.port)) [[unlikely]] return DdiStatus::NoSuchPort;
  if (info_.version >= 14) {
    const uint32_t pbc = port_buf_ctl1_offset(info_.version, link.port);
    if (pbc == kNone) [[unlikely]] return DdiStatus::NoSuchPort;
    const uint32_t width = ddi_port_width_encode(link.lanes) << 1;
    r_.update32(pbc, kPortBufWidthMask | kPortBufDataMask | kPortBufReversal,
                width | (link.uhbr ? kPortBufData40 : 0u) | (link.lane_reversal ? kPortBufReversal : 0u));
    r_.write32(reg::DdiBufCtl(link.port), link.buf_ctl | kBufEnable | (info_.version >= 20 ? kBufD2dEnable : 0u));
    return r_.poll32(reg::DdiBufCtl(link.port), kBufIdle, 0, time_, kBufActiveTimeoutUs, 10) ? DdiStatus::Ok : DdiStatus::BufferNotActive;
  }
  r_.write32(reg::DdiBufCtl(link.port), link.buf_ctl | kBufEnable);
  return wait_buffer_active(link.port) ? DdiStatus::Ok : DdiStatus::BufferNotActive;
}

DdiStatus IntelDisplaySklDdi::set_pattern(const DdiLink& link, DpPattern pattern) {
  const uint32_t tp = dp_tp_ctl_offset(info_, link.port, link.transcoder);
  if (tp == kNone) [[unlikely]] return DdiStatus::NoSuchTranscoder;
  r_.update32(tp, kTpPatternMask | kTpTps4Mask, dp_tp_pattern_bits(pattern));
  return DdiStatus::Ok;
}

DdiStatus IntelDisplaySklDdi::wait_idle_done(const DdiLink& link) {
  if (info_.version < 12 && link.port == kPortA) return DdiStatus::Ok;   // no idle-done status for port A there
  const uint32_t status = dp_tp_status_offset(info_, link.port, link.transcoder);
  if (status == kNone) [[unlikely]] return DdiStatus::NoSuchTranscoder;
  return r_.poll32(status, kTpStatusIdleDone, kTpStatusIdleDone, time_, kIdleDoneTimeoutUs, 10) ? DdiStatus::Ok : DdiStatus::IdleDoneTimeout;
}

DdiStatus IntelDisplaySklDdi::wait_fec(const DdiLink& link, bool on) {
  const uint32_t status = dp_tp_status_offset(info_, link.port, link.transcoder);
  if (status == kNone) [[unlikely]] return DdiStatus::NoSuchTranscoder;
  return r_.poll32(status, kTpStatusFecLive, on ? kTpStatusFecLive : 0u, time_, kFecTimeoutUs, 10) ? DdiStatus::Ok : DdiStatus::FecTimeout;
}

DdiStatus IntelDisplaySklDdi::enable_fec(const DdiLink& link) {
  const uint32_t tp = dp_tp_ctl_offset(info_, link.port, link.transcoder);
  if (tp == kNone) [[unlikely]] return DdiStatus::NoSuchTranscoder;
  r_.set_bits32(tp, kTpFec);
  if (info_.version < 30) return DdiStatus::Ok;   // the status is waited for after the transcoder is enabled
  for (uint32_t retry = 0;; ++retry) {
    if (wait_fec(link, true) == DdiStatus::Ok) return DdiStatus::Ok;
    if (retry == kFecRetries) [[unlikely]] return DdiStatus::FecTimeout;
    r_.clear_bits32(tp, kTpFec);
    r_.set_bits32(tp, kTpFec);
  }
}

DdiStatus IntelDisplaySklDdi::disable_buffer(const DdiLink& link, bool dp) {
  if (!info_.has_port(link.port)) [[unlikely]] return DdiStatus::NoSuchPort;
  DdiStatus result = DdiStatus::Ok;
  const bool was_enabled = (r_.read32(reg::DdiBufCtl(link.port)) & kBufEnable) != 0;
  r_.clear_bits32(reg::DdiBufCtl(link.port), kBufEnable);
  if (info_.version >= 14 && !r_.poll32(reg::DdiBufCtl(link.port), kBufIdle, kBufIdle, time_, kBufIdleTimeoutUs, 10)) [[unlikely]]
    result = DdiStatus::BufferNotIdle;
  const DdiStatus d = d2d(link.port, false);
  if (d != DdiStatus::Ok && result == DdiStatus::Ok) [[unlikely]] result = d;
  if (dp) {
    const uint32_t tp = dp_tp_ctl_offset(info_, link.port, link.transcoder);
    if (tp != kNone) r_.clear_bits32(tp, kTpEnable | kTpFec);
  }
  if (info_.version < 14 && was_enabled) {
    if (info_.platform == Platform::Broxton) {
      time_.delay_us(kBroxtonIdleUs);
    } else if (!r_.poll32(reg::DdiBufCtl(link.port), kBufIdle, kBufIdle, time_, kBufIdleTimeoutUs, 10)) [[unlikely]] {
      if (result == DdiStatus::Ok) result = DdiStatus::BufferNotIdle;
    }
  }
  return result;
}

void IntelDisplaySklDdi::write_dp2(uint8_t transcoder, bool uhbr, uint64_t pixel_clock_hz) {
  if (info_.version < 14 && info_.platform != Platform::Dg2) return;
  if (uhbr) {
    r_.write32(trans_offset(0x600A4, transcoder), uint32_t(pixel_clock_hz >> 24) << 8 & 0xFFFFFF00u);
    r_.write32(trans_offset(0x600A8, transcoder), uint32_t(pixel_clock_hz & 0xFFFFFFu) << 8);
  }
  r_.update32(trans_offset(0x600A0, transcoder), kDp2Coding128, uhbr ? kDp2Coding128 : 0u);   // the panel replay bits are 12.11's
}

DdiStatus IntelDisplaySklDdi::vc_payload(uint8_t transcoder, const DdiLink& link, bool allocate) {
  const uint32_t status = dp_tp_status_offset(info_, link.port, link.transcoder);
  const uint32_t func = trans_offset(0x60400, transcoder);
  if (status == kNone || func == kNone) [[unlikely]] return DdiStatus::NoSuchTranscoder;
  r_.write32(status, kTpStatusActSent);   // write one to clear
  r_.update32(func, kFuncVcPayload, allocate ? kFuncVcPayload : 0u);
  return r_.poll32(status, kTpStatusActSent, kTpStatusActSent, time_, kActTimeoutUs, 10) ? DdiStatus::Ok : DdiStatus::ActTimeout;
}

DdiStatus IntelDisplaySklDdi::hdmi_training_override(uint8_t port) {
  if (!skylake_class(info_)) return DdiStatus::NotApplicable;
  // The CHICKEN_TRANS that belongs to the port: A -> EDP, B -> A, C -> B, D -> C, E -> A with its own DDIE bits.
  constexpr uint32_t kChicken[5] = {0x420CC, 0x420C0, 0x420C4, 0x420C8, 0x420C0};
  if (port > kPortE || !info_.has_port(port)) [[unlikely]] return DdiStatus::NoSuchPort;
  const uint32_t bits = port == kPortE ? (1u << 17 | 1u << 16) : (1u << 19 | 1u << 18);
  r_.set_bits32(kChicken[port], bits);
  time_.delay_us(1);
  r_.clear_bits32(kChicken[port], bits);
  return DdiStatus::Ok;
}

DdiStatus IntelDisplaySklDdi::set_io_select_tbt(uint8_t port, bool tbt) {
  if (info_.version < 14) return DdiStatus::NotApplicable;
  const uint32_t pbc = port_buf_ctl1_offset(info_.version, port);
  if (pbc == kNone) [[unlikely]] return DdiStatus::NoSuchPort;
  r_.update32(pbc, kPortBufIoSelectTbt, tbt ? kPortBufIoSelectTbt : 0u);
  return DdiStatus::Ok;
}

void IntelDisplaySklDdi::write_func_ctl(uint8_t transcoder, uint32_t ctl, uint32_t ctl2) {
  const uint32_t func = trans_offset(0x60400, transcoder);
  if (func == kNone) [[unlikely]] return;
  if (info_.version >= 11) r_.write32(trans_offset(0x60404, transcoder), ctl2);
  r_.write32(func, ctl);
}

void IntelDisplaySklDdi::write_msa_misc(uint8_t transcoder, uint32_t value) {
  const uint32_t msa = trans_offset(0x60410, transcoder);
  if (msa != kNone) r_.write32(msa, value);
}

// ------------------------------------------------------------------ IntelDisplaySklDdiLinkSource

bool IntelDisplaySklDdiLinkSource::set_source_pattern(DpPattern pattern) { return ddi_.set_pattern(link_, pattern) == DdiStatus::Ok; }

bool IntelDisplaySklDdiLinkSource::set_source_levels(const uint8_t (&train_set)[4], uint8_t lanes, bool uhbr) {
  SignalLevelRequest q = base_;
  q.lanes = lanes;
  for (uint32_t lane = 0; lane < 4; ++lane) {
    const uint8_t t = train_set[lane];
    const uint8_t level = uhbr ? uint8_t(t & 0xFu) : dp_signal_level(uint8_t(t & 3u), uint8_t(t >> 3 & 3u));
    if (level == kNoLevel) [[unlikely]] return false;
    q.level[lane] = level;
  }
  SignalStatus s = levels_.apply(table_, q);
  if (s == SignalStatus::NotThisLayer) s = phy_levels_ != nullptr && phy_levels_->set_levels(table_, q) ? SignalStatus::Ok : SignalStatus::NotThisLayer;
  if (s != SignalStatus::Ok) [[unlikely]] return false;
  base_ = q;
  return true;
}

bool IntelDisplaySklDdiLinkSource::wait_idle_done() { return ddi_.wait_idle_done(link_) == DdiStatus::Ok; }

// ------------------------------------------------------------------ IntelDisplaySklDpPort

const char* dp_port_status_name(DpPortStatus status) {
  constexpr const char* kNames[] = {"ok", "panel power", "clock", "IO power", "Type-C DP mode", "transcoder clock", "TRANS_DDI_FUNC_CTL",
                                    "signal levels", "lane power", "MSO", "sink power", "sink FEC", "sink setup", "link retrain",
                                    "link training", "normal pattern", "FEC", "PPS", "ALPM", "SDP lines", "payload", "transcoder", "VRR",
                                    "ACT", "stream extras", "IO select"};
  return uint32_t(status) < sizeof(kNames) / sizeof(kNames[0]) ? kNames[uint32_t(status)] : "?";
}

namespace {
enum Done : uint32_t {
  kDonePanel = 1u << 0, kDoneClock = 1u << 1, kDoneIo = 1u << 2, kDoneTransClock = 1u << 3, kDoneFuncCtl = 1u << 4, kDoneSinkD0 = 1u << 5,
  kDoneSinkFec = 1u << 6, kDoneBuffer = 1u << 7, kDoneIoSelect = 1u << 8, kDoneDp2 = 1u << 9, kDoneMstm = 1u << 10,
};
}  // namespace

bool IntelDisplaySklDpPort::sink_power(bool d0) {
  const uint8_t value = d0 ? dpcd::kPowerD0 : dpcd::kPowerD3;
  if (!d0) return aux_.dpcd_write(dpcd::kSetPower, ConstByteView(&value, 1));
  // A sink waking from D3 may NAK the first writes for up to 1 ms (DisplayPort standard): three tries, 1 ms apart.
  for (uint32_t i = 0; i < 3; ++i) {
    if (aux_.dpcd_write(dpcd::kSetPower, ConstByteView(&value, 1))) return true;
    time_.delay_us(1000);
  }
  return false;
}

bool IntelDisplaySklDpPort::sink_fec(bool ready) {
  const uint8_t value = ready ? dpcd::kFecReady : 0;
  return aux_.dpcd_write(dpcd::kFecConfiguration, ConstByteView(&value, 1));
}

bool IntelDisplaySklDpPort::payload_128b132b(const DpPortConfig& c, bool allocate) {
  return dpcd_write_payload(aux_, time_, 1, 0, allocate ? c.uhbr_slots : 0);
}

DpPortStatus IntelDisplaySklDpPort::pre_enable(const DpPortConfig& c, const BufTransView& table, const SignalLevelRequest& levels, IDdiHooks& hooks,
                                               IPhyLevels* phy_levels, DpTrainOutcome* training, uint32_t* done) {
  const uint8_t v = info_.version;
  const bool edp = c.output == DdiOutput::Edp;
  const bool uhbr = c.link.uhbr;
  if (v >= 14) {
    if (ddi_.set_io_select_tbt(c.link.port, c.link.thunderbolt) != DdiStatus::Ok) [[unlikely]] return DpPortStatus::IoSelect;
    *done |= kDoneIoSelect;
  }
  if (edp) {
    if (!hooks.panel_power(true)) [[unlikely]] return DpPortStatus::PanelPower;
    *done |= kDonePanel;
  }
  if (!hooks.route_clock(true)) [[unlikely]] return DpPortStatus::Clock;
  *done |= kDoneClock;
  if (!hooks.io_power(true)) [[unlikely]] return DpPortStatus::IoPower;
  *done |= kDoneIo;
  if (v >= 11 && v <= 13 && c.type_c && !c.link.thunderbolt) {
    const DdiStatus s = ddi_.write_tc_dp_mode(c.link.port, c.pin_assignment, c.link.lanes);
    if (s != DdiStatus::Ok && s != DdiStatus::NotApplicable) [[unlikely]] return DpPortStatus::DpMode;
  }
  IntelDisplaySklDdiLinkSource source(ddi_, levels_, c.link, table, levels, phy_levels);
  if (v >= 12) {
    if (!hooks.trans_clock(true)) [[unlikely]] return DpPortStatus::TransClock;
    *done |= kDoneTransClock;
    uint32_t ctl = 0, ctl2 = 0;
    if (trans_ddi_func_ctl(info_, c.func, &ctl, &ctl2) != FuncCtlStatus::Ok) [[unlikely]] return DpPortStatus::FuncCtl;
    ddi_.write_dp2(c.link.transcoder, uhbr, c.pixel_clock_hz);
    *done |= kDoneDp2;
    // The function without its enable bit, so that DP_TP_CTL of the transcoder drives the port during training (12.5.2).
    ddi_.write_func_ctl(c.link.transcoder, ctl, ctl2);
    *done |= kDoneFuncCtl;
  }
  if (v == 9 && info_.platform != Platform::Broxton && info_.platform != Platform::GeminiLake) {
    if (levels_.load_dp_buffers(c.link.port, table, levels.vbt_iboost) != SignalStatus::Ok) [[unlikely]] return DpPortStatus::SignalLevels;
  }
  if (v < 14) {
    const uint8_t zero[4] = {};
    if (!source.set_source_levels(zero, c.link.lanes, uhbr)) [[unlikely]] return DpPortStatus::SignalLevels;
    if (port_phy_kind(info_, c.link.port) == PhyKind::Combo && !hooks.lane_power_up()) [[unlikely]] return DpPortStatus::LanePower;
  }
  if (c.edp_mso && v >= 12 && !hooks.mso_configure()) [[unlikely]] return DpPortStatus::Mso;
  if (!sink_power(true)) [[unlikely]] return DpPortStatus::SinkPower;
  *done |= kDoneSinkD0;
  if (!hooks.sink_setup()) [[unlikely]] return DpPortStatus::SinkSetup;
  if (c.fec) {
    if (!sink_fec(true)) [[unlikely]] return DpPortStatus::SinkFec;
    *done |= kDoneSinkFec;
  }
  if (c.link.mst) {
    // MSTM_CTRL: MST_EN | UP_REQ_EN | UPSTREAM_IS_SRC (DisplayPort standard) before the link is trained.
    const uint8_t mstm = 0x07;
    if (!aux_.dpcd_write(dpcd::kMstmCtrl, ConstByteView(&mstm, 1))) [[unlikely]] return DpPortStatus::SinkSetup;
    *done |= kDoneMstm;
  }
  // Link training: the buffer and DP_TP_CTL first ("prepare link retrain"), then the trainer.
  const DdiStatus retrain = ddi_.prepare_link_retrain(c.link);
  *done |= kDoneBuffer;
  if (retrain != DdiStatus::Ok) [[unlikely]] return DpPortStatus::Retrain;
  if (v >= 14) {
    const uint8_t zero[4] = {};
    if (!source.set_source_levels(zero, c.link.lanes, uhbr)) [[unlikely]] return DpPortStatus::SignalLevels;
    if (!hooks.alpm_configure()) [[unlikely]] return DpPortStatus::Alpm;
  }
  IntelDisplaySklLinkTrainer trainer(aux_, source, time_);
  *training = trainer.train(c.sink, c.training);
  if (!training->trained()) [[unlikely]] return DpPortStatus::Training;
  if (!c.port_synced && trainer.finish(uhbr) != DpTrainResult::Trained) [[unlikely]] return DpPortStatus::Normal;
  if (c.fec && ddi_.enable_fec(c.link) != DdiStatus::Ok) [[unlikely]] return DpPortStatus::Fec;
  if (v < 12 && !hooks.trans_clock(true)) [[unlikely]] return DpPortStatus::TransClock;
  if (v < 12) *done |= kDoneTransClock;
  if (v >= 14 && !hooks.sdp_lines()) [[unlikely]] return DpPortStatus::SdpLines;
  if (v >= 12 && uhbr && !c.link.mst && !payload_128b132b(c, true)) [[unlikely]] return DpPortStatus::Payload;
  if (c.dsc && !hooks.dsc_pps()) [[unlikely]] return DpPortStatus::Pps;
  return DpPortStatus::Ok;
}

void IntelDisplaySklDpPort::undo(const DpPortConfig& c, IDdiHooks& hooks, uint32_t done) {
  if (done & kDoneBuffer) (void)ddi_.disable_buffer(c.link, true);
  if (done & kDoneMstm) {
    const uint8_t off = 0;
    (void)aux_.dpcd_write(dpcd::kMstmCtrl, ConstByteView(&off, 1));
  }
  if (done & kDoneSinkFec) (void)sink_fec(false);
  if (done & kDoneSinkD0) (void)sink_power(false);
  if (done & kDoneFuncCtl) ddi_.write_func_ctl(c.link.transcoder, 0, 0);
  if (done & kDoneDp2) ddi_.write_dp2(c.link.transcoder, false, 0);
  if (done & kDoneTransClock) (void)hooks.trans_clock(false);
  if (done & kDonePanel) (void)hooks.panel_power(false);
  if (done & kDoneIo) (void)hooks.io_power(false);
  if (done & kDoneClock) (void)hooks.route_clock(false);
  if (done & kDoneIoSelect) (void)ddi_.set_io_select_tbt(c.link.port, false);
}

DpPortStatus IntelDisplaySklDpPort::enable(const DpPortConfig& c, const BufTransView& table, const SignalLevelRequest& levels, IDdiHooks& hooks,
                                           IPhyLevels* phy_levels, DpTrainOutcome* training) {
  uint32_t done = 0;
  DpTrainOutcome local;
  DpTrainOutcome* outcome = training != nullptr ? training : &local;
  DpPortStatus s = pre_enable(c, table, levels, hooks, phy_levels, outcome, &done);
  if (s != DpPortStatus::Ok) [[unlikely]] {
    undo(c, hooks, done);
    return s;
  }
  // The transcoder side.
  uint32_t ctl = 0, ctl2 = 0;
  if (trans_ddi_func_ctl(info_, c.func, &ctl, &ctl2) != FuncCtlStatus::Ok) [[unlikely]] {
    undo(c, hooks, done);
    return DpPortStatus::FuncCtl;
  }
  const bool uhbr = c.link.uhbr;
  if (uhbr) ddi_.write_dp2(c.link.transcoder, true, c.pixel_clock_hz);
  ddi_.write_msa_misc(c.link.transcoder, c.msa_misc);
  ddi_.write_func_ctl(c.link.transcoder, ctl | (1u << 31), ctl2);
  if (!hooks.vrr(true)) [[unlikely]] {
    ddi_.write_func_ctl(c.link.transcoder, 0, 0);
    undo(c, hooks, done);
    return DpPortStatus::Vrr;
  }
  if (uhbr) {
    const DdiStatus act = ddi_.vc_payload(c.link.transcoder, c.link, true);
    if (act != DdiStatus::Ok || !dpcd_wait_act_handled(aux_, time_)) [[unlikely]] {
      (void)hooks.vrr(false);
      ddi_.write_func_ctl(c.link.transcoder, 0, 0);
      undo(c, hooks, done);
      return DpPortStatus::Act;
    }
  }
  if (!hooks.transcoder_enable(ctl | (1u << 31))) [[unlikely]] {
    (void)hooks.vrr(false);
    ddi_.write_func_ctl(c.link.transcoder, 0, 0);
    undo(c, hooks, done);
    return DpPortStatus::Transcoder;
  }
  if (c.fec && info_.version < 30 && ddi_.wait_fec(c.link, true) != DdiStatus::Ok) [[unlikely]] {
    hooks.transcoder_disable();
    (void)hooks.vrr(false);
    ddi_.write_func_ctl(c.link.transcoder, 0, 0);
    undo(c, hooks, done);
    return DpPortStatus::Fec;
  }
  if (!hooks.stream_extras(true)) [[unlikely]] {
    hooks.transcoder_disable();
    (void)hooks.vrr(false);
    ddi_.write_func_ctl(c.link.transcoder, 0, 0);
    undo(c, hooks, done);
    return DpPortStatus::StreamExtras;
  }
  return DpPortStatus::Ok;
}

DdiStatus IntelDisplaySklDpPort::finish_port_sync(const DpPortConfig& c) {
  const uint8_t off = dpcd::kTrainingPatternDisable;
  if (!aux_.dpcd_write(dpcd::kTrainingPatternSet, ConstByteView(&off, 1))) [[unlikely]] return DdiStatus::NotApplicable;
  return ddi_.set_pattern(c.link, DpPattern::Normal);
}

void IntelDisplaySklDpPort::disable(const DpPortConfig& c, IDdiHooks& hooks) {
  const bool uhbr = c.link.uhbr;
  // Transcoder side.
  (void)hooks.stream_extras(false);
  hooks.transcoder_disable();
  if (uhbr) {
    (void)payload_128b132b(c, false);
    (void)ddi_.vc_payload(c.link.transcoder, c.link, false);
  }
  (void)hooks.vrr(false);
  // TRANS_DDI_FUNC_CTL2 = 0, the function's enable, port and mode off (an SST stream; MST streams are IntelDisplaySklMst's).
  ddi_.write_func_ctl(c.link.transcoder, 0, 0);
  disable_link(c, hooks);
}

void IntelDisplaySklDpPort::disable_link(const DpPortConfig& c, IDdiHooks& hooks) {
  const uint8_t v = info_.version;
  (void)sink_power(false);
  if (v < 12) (void)hooks.trans_clock(false);
  (void)ddi_.disable_buffer(c.link, true);
  if (c.fec) {
    (void)ddi_.wait_fec(c.link, false);
    (void)sink_fec(false);
  }
  if (c.link.mst) {
    const uint8_t off = 0;
    (void)aux_.dpcd_write(dpcd::kMstmCtrl, ConstByteView(&off, 1));
  }
  if (v >= 14 || info_.platform == Platform::Dg2) ddi_.write_dp2(c.link.transcoder, false, 0);
  if (v >= 12) {
    ddi_.write_func_ctl(c.link.transcoder, 0, 0);
    (void)hooks.trans_clock(false);
  }
  if (c.output == DdiOutput::Edp) (void)hooks.panel_power(false);
  (void)hooks.io_power(false);
  (void)hooks.route_clock(false);
  if (v >= 14) (void)ddi_.set_io_select_tbt(c.link.port, false);
}

DpPortStatus IntelDisplaySklDpPort::enable_link(const DpPortConfig& c, const BufTransView& table, const SignalLevelRequest& levels, IDdiHooks& hooks,
                                                IPhyLevels* phy_levels, DpTrainOutcome* training) {
  uint32_t done = 0;
  DpTrainOutcome local;
  const DpPortStatus s = pre_enable(c, table, levels, hooks, phy_levels, training != nullptr ? training : &local, &done);
  if (s != DpPortStatus::Ok) [[unlikely]] undo(c, hooks, done);
  return s;
}

}  // namespace hardware::intel_display_skl
