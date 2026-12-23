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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayLinkEncoder.hpp"

namespace hardware::amd_display {

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using G = AmdDcnGroup;

constexpr uint64_t kMstPollUs = 10, kMstPolls = 50;          // 12.8: every 10 us; the limit of 50 is the reference driver's
constexpr uint64_t kFecSettleUs = 7;                         // 12.8: at least 7 us after training before FEC_EN
constexpr uint32_t kD10_2 = 0x2AA;                           // the D10.2 symbol
constexpr uint32_t kTmdsClockPattern = 0x1F;
constexpr uint32_t kLoadBsCount = 5;

// The SAT source/count fields of the six table entries (the document uses the first four).
constexpr Fd kSatSource[kAmdDisplayMaxMstStreams] = {Fd::DpMseSat0_DpMseSatSrc0, Fd::DpMseSat0_DpMseSatSrc1, Fd::DpMseSat1_DpMseSatSrc2,
                                                     Fd::DpMseSat1_DpMseSatSrc3};
constexpr Fd kSatCount[kAmdDisplayMaxMstStreams] = {Fd::DpMseSat0_DpMseSatSlotCount0, Fd::DpMseSat0_DpMseSatSlotCount1,
                                                    Fd::DpMseSat1_DpMseSatSlotCount2, Fd::DpMseSat1_DpMseSatSlotCount3};

}  // namespace

bool amd_display_decode_dig_mode(uint32_t code, AmdDisplayDigMode* mode) {
  switch (code) {
    case 0: *mode = AmdDisplayDigMode::DpSst; return true;
    case 1: *mode = AmdDisplayDigMode::Lvds; return true;
    case 2: *mode = AmdDisplayDigMode::TmdsDvi; return true;
    case 3: *mode = AmdDisplayDigMode::TmdsHdmi; return true;
    case 5: *mode = AmdDisplayDigMode::DpMst; return true;
    default: return false;
  }
}

bool AmdDisplayLinkEncoder::supported() const {
  switch (group_) {
    case G::Dcn1: case G::Dcn2: case G::Dcn30: case G::Dcn31: case G::Dcn32: return registers_.has_field(Fd::DigBeCntl_DigMode);
    default: return false;
  }
}

AmdDisplayStatus AmdDisplayLinkEncoder::check_dp(uint32_t dp) const {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  if (!registers_.has(R::DpDphyCntl, dp)) [[unlikely]] return S::MissingRegister;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayLinkEncoder::set_back_end(uint32_t dig, AmdDisplayDigMode mode, uint32_t hpd, uint32_t front_ends) {
  if (!supported()) [[unlikely]] return S::NotSupported;
  if (!registers_.has(R::DigBeCntl, dig)) [[unlikely]] return S::MissingRegister;
  if (!amd_fits(registers_, Fd::DigBeCntl_DigHpdSelect, hpd) || front_ends == 0 ||
      !amd_fits(registers_, Fd::DigBeCntl_DigFeSourceSelect, front_ends)) [[unlikely]]
    return S::BadArgument;
  return amd_update(registers_, R::DigBeCntl, dig,
                    {{Fd::DigBeCntl_DigMode, uint32_t(mode)}, {Fd::DigBeCntl_DigHpdSelect, hpd}, {Fd::DigBeCntl_DigFeSourceSelect, front_ends}});
}

AmdDisplayStatus AmdDisplayLinkEncoder::set_enabled(uint32_t dig, bool enabled) {
  if (!supported()) [[unlikely]] return S::NotSupported;
  if (!registers_.has(R::DigBeEnCntl, dig)) [[unlikely]] return S::MissingRegister;
  return amd_update_field(registers_, Fd::DigBeEnCntl_DigEnable, dig, enabled ? 1 : 0);
}

AmdDisplayStatus AmdDisplayLinkEncoder::read_back(uint32_t dig, bool* enabled, AmdDisplayDigMode* mode) {
  if (!supported()) [[unlikely]] return S::NotSupported;
  uint32_t on = 0, code = 0;
  if (!registers_.read_field(Fd::DigBeEnCntl_DigEnable, dig, &on) || !registers_.read_field(Fd::DigBeCntl_DigMode, dig, &code)) [[unlikely]]
    return S::MissingRegister;
  if (!amd_display_decode_dig_mode(code, mode)) [[unlikely]] return S::BadArgument;
  *enabled = on != 0;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayLinkEncoder::set_training_pattern(uint32_t dp, AmdDisplayTrainingPattern pattern) {
  S status = check_dp(dp);
  if (status != S::Ok) [[unlikely]] return status;
  if (!registers_.write(R::DpDphyTrainingPatternSel, dp, uint32_t(pattern))) [[unlikely]] return S::MissingRegister;
  status = amd_update_field(registers_, Fd::DpLinkCntl_DpLinkTrainingComplete, dp, 0);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::DpDphyCntl_DphyBypass, dp, 0);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::DpDphyPrbsCntl_DphyPrbsEn, dp, 0);
  return status;
}

AmdDisplayStatus AmdDisplayLinkEncoder::complete_training(uint32_t dp) {
  const S status = check_dp(dp);
  if (status != S::Ok) [[unlikely]] return status;
  return amd_update_field(registers_, Fd::DpLinkCntl_DpLinkTrainingComplete, dp, 1);
}

AmdDisplayStatus AmdDisplayLinkEncoder::set_compliance_pattern(uint32_t dp, AmdDisplayCompliancePattern pattern) {
  S status = check_dp(dp);
  if (status != S::Ok) [[unlikely]] return status;
  if (pattern != AmdDisplayCompliancePattern::D10_2 && pattern != AmdDisplayCompliancePattern::Prbs7 &&
      pattern != AmdDisplayCompliancePattern::Prbs23) [[unlikely]]
    return S::BadArgument;
  status = amd_update_field(registers_, Fd::DpDphyCntl_DphyBypass, dp, 0);
  if (status != S::Ok) [[unlikely]] return status;
  const uint32_t atest = pattern == AmdDisplayCompliancePattern::D10_2 ? 1 : 0;
  if (pattern == AmdDisplayCompliancePattern::D10_2) {
    uint32_t sym0 = 0, sym1 = 0, sym2 = 0;
    const AmdFieldValue f0[] = {{Fd::DpDphySym0_DphySym1, kD10_2}, {Fd::DpDphySym0_DphySym2, kD10_2}, {Fd::DpDphySym0_DphySym3, kD10_2}};
    const AmdFieldValue f1[] = {{Fd::DpDphySym1_DphySym4, kD10_2}, {Fd::DpDphySym1_DphySym5, kD10_2}, {Fd::DpDphySym1_DphySym6, kD10_2}};
    const AmdFieldValue f2[] = {{Fd::DpDphySym2_DphySym7, kD10_2}, {Fd::DpDphySym2_DphySym8, kD10_2}};
    if (!registers_.compose(R::DpDphySym0, f0, 3, &sym0) || !registers_.compose(R::DpDphySym1, f1, 3, &sym1) ||
        !registers_.compose(R::DpDphySym2, f2, 2, &sym2)) [[unlikely]]
      return S::MissingRegister;
    if (!registers_.write(R::DpDphySym0, dp, sym0) || !registers_.write(R::DpDphySym1, dp, sym1) || !registers_.write(R::DpDphySym2, dp, sym2)) [[unlikely]]
      return S::MissingRegister;
    status = amd_update(registers_, R::DpDphyPrbsCntl, dp, {{Fd::DpDphyPrbsCntl_DphyPrbsEn, 0}});
  } else {
    status = amd_update(registers_, R::DpDphyPrbsCntl, dp,
                        {{Fd::DpDphyPrbsCntl_DphyPrbsSel, pattern == AmdDisplayCompliancePattern::Prbs7 ? 0u : 1u}, {Fd::DpDphyPrbsCntl_DphyPrbsEn, 1}});
  }
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update(registers_, R::DpDphyCntl, dp,
                      {{Fd::DpDphyCntl_DphyAtestSelLane0, atest}, {Fd::DpDphyCntl_DphyAtestSelLane1, atest}, {Fd::DpDphyCntl_DphyAtestSelLane2, atest},
                       {Fd::DpDphyCntl_DphyAtestSelLane3, atest}});
  if (status != S::Ok) [[unlikely]] return status;
  return amd_update_field(registers_, Fd::DpDphyCntl_DphyBypass, dp, 1);
}

AmdDisplayStatus AmdDisplayLinkEncoder::clear_compliance_pattern(uint32_t dp) {
  S status = check_dp(dp);
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update_field(registers_, Fd::DpDphyCntl_DphyBypass, dp, 0);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::DpDphyPrbsCntl_DphyPrbsEn, dp, 0);
  if (status == S::Ok)
    status = amd_update(registers_, R::DpDphyCntl, dp,
                        {{Fd::DpDphyCntl_DphyAtestSelLane0, 0}, {Fd::DpDphyCntl_DphyAtestSelLane1, 0}, {Fd::DpDphyCntl_DphyAtestSelLane2, 0},
                         {Fd::DpDphyCntl_DphyAtestSelLane3, 0}});
  return status;
}

AmdDisplayStatus AmdDisplayLinkEncoder::configure_dp(uint32_t dp, AmdDisplayDpPanelMode panel, uint32_t lanes) {
  S status = check_dp(dp);
  if (status != S::Ok) [[unlikely]] return status;
  if (lanes != 1 && lanes != 2 && lanes != 4) [[unlikely]] return S::BadArgument;
  uint32_t internal = 0;
  switch (panel) {
    case AmdDisplayDpPanelMode::Default: internal = 0; break;
    case AmdDisplayDpPanelMode::Edp: internal = 0x1; break;
    case AmdDisplayDpPanelMode::Special: internal = 0x11; break;
    default: return S::BadArgument;
  }
  // The DCN 1.0 and 2.0 companions list neither DP_DPHY_INTERNAL_CTRL nor DP_CONFIG (an open gap in the status file): refuse before any
  // write rather than set up half of the link.
  if (!registers_.has(R::DpDphyInternalCtrl, dp) || !registers_.has(R::DpConfig, dp) || !registers_.has(R::DpDphyScramCntl, dp)) [[unlikely]]
    return S::MissingRegister;
  if (!registers_.write(R::DpDphyInternalCtrl, dp, internal)) [[unlikely]] return S::MissingRegister;
  status = amd_update_field(registers_, Fd::DpConfig_DpUdiLanes, dp, lanes - 1);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::DpDphyScramCntl_DphyScramblerAdvance, dp, 1);
  return status;
}

AmdDisplayStatus AmdDisplayLinkEncoder::set_mst_slots(uint32_t dp, ArrayView<const AmdDisplayMstSlots> streams) {
  S status = check_dp(dp);
  if (status != S::Ok) [[unlikely]] return status;
  if (streams.size() > kAmdDisplayMaxMstStreams) [[unlikely]] return S::BadArgument;
  uint32_t total = 0;
  for (const AmdDisplayMstSlots& s : streams) {
    if (!amd_fits(registers_, Fd::DpMseSat0_DpMseSatSrc0, s.stream_encoder) || !amd_fits(registers_, Fd::DpMseSat0_DpMseSatSlotCount0, s.slots)) [[unlikely]]
      return S::BadArgument;
    total += s.slots;
  }
  if (total > kAmdDisplayMstSlotsPerMtp) [[unlikely]] return S::BadArgument;
  // The table, entries past the given streams cleared, register by register.
  uint32_t src[kAmdDisplayMaxMstStreams] = {}, count[kAmdDisplayMaxMstStreams] = {};
  for (uint32_t k = 0; k < streams.size(); ++k) {
    src[k] = streams[k].stream_encoder;
    count[k] = streams[k].slots;
  }
  status = amd_update(registers_, R::DpMseSat0, dp, {{kSatSource[0], src[0]}, {kSatCount[0], count[0]}, {kSatSource[1], src[1]}, {kSatCount[1], count[1]}});
  if (status == S::Ok)
    status = amd_update(registers_, R::DpMseSat1, dp, {{kSatSource[2], src[2]}, {kSatCount[2], count[2]}, {kSatSource[3], src[3]}, {kSatCount[3], count[3]}});
  if (status == S::Ok)
    status = amd_update(registers_, R::DpMseSat2, dp,
                        {{Fd::DpMseSat2_DpMseSatSrc4, 0}, {Fd::DpMseSat2_DpMseSatSlotCount4, 0}, {Fd::DpMseSat2_DpMseSatSrc5, 0},
                         {Fd::DpMseSat2_DpMseSatSlotCount5, 0}});
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update_field(registers_, Fd::DpMseSatUpdate_DpMseSatUpdate, dp, 1);
  if (status != S::Ok) [[unlikely]] return status;
  // Both the update bit and the 16-MTP keep-out must read 0.
  for (uint64_t poll = 0; poll < kMstPolls; ++poll) {
    time_.delay_us(kMstPollUs);
    uint32_t update = 1, keepout = 1;
    if (!registers_.read_field(Fd::DpMseSatUpdate_DpMseSatUpdate, dp, &update) ||
        !registers_.read_field(Fd::DpMseSatUpdate_DpMse16MtpKeepout, dp, &keepout)) [[unlikely]]
      return S::MissingRegister;
    if (update == 0 && keepout == 0) return S::Ok;
  }
  return S::Timeout;
}

AmdDisplayStatus AmdDisplayLinkEncoder::set_tmds_clock_pattern(uint32_t dig) {
  if (!supported()) [[unlikely]] return S::NotSupported;
  if (!registers_.has(R::DigClockPattern, dig)) [[unlikely]] return S::MissingRegister;
  return amd_update_field(registers_, Fd::DigClockPattern_DigClockPattern, dig, kTmdsClockPattern);
}

AmdDisplayStatus AmdDisplayLinkEncoder::set_psr_support(uint32_t dp, bool sink_fast_training, uint32_t gsp0_line, bool gsp0_priority) {
  S status = check_dp(dp);
  if (status != S::Ok) [[unlikely]] return status;
  if (!amd_fits(registers_, Fd::DpSecCntl1_DpSecGsp0LineNum, gsp0_line)) [[unlikely]] return S::BadArgument;
  status = amd_update_field(registers_, Fd::DpDphyFastTraining_DphyRxFastTrainingCapable, dp, sink_fast_training ? 1 : 0);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::DpDphyBsSrSwapCntl_DphyLoadBsCount, dp, kLoadBsCount);
  if (status == S::Ok)
    status = amd_update(registers_, R::DpSecCntl1, dp,
                        {{Fd::DpSecCntl1_DpSecGsp0LineNum, gsp0_line}, {Fd::DpSecCntl1_DpSecGsp0Priority, gsp0_priority ? 1u : 0u}});
  return status;
}

AmdDisplayStatus AmdDisplayLinkEncoder::fec_prepare(uint32_t dp, IDpcdAux& aux) {
  S status = check_dp(dp);
  if (status != S::Ok) [[unlikely]] return status;
  if (!registers_.has_field(Fd::DpDphyCntl_DphyFecReadyShadow)) [[unlikely]] return S::NotSupported;   // DCN 2.0+
  uint8_t one = 1;
  if (!aux.dpcd_write(kDpcdFecConfiguration, ConstByteView(&one, 1))) [[unlikely]] return S::Failed;
  return amd_update_field(registers_, Fd::DpDphyCntl_DphyFecReadyShadow, dp, 1);
}

AmdDisplayStatus AmdDisplayLinkEncoder::fec_enable(uint32_t dp) {
  const S status = check_dp(dp);
  if (status != S::Ok) [[unlikely]] return status;
  if (!registers_.has_field(Fd::DpDphyCntl_DphyFecEn)) [[unlikely]] return S::NotSupported;
  time_.delay_us(kFecSettleUs);
  return amd_update_field(registers_, Fd::DpDphyCntl_DphyFecEn, dp, 1);
}

AmdDisplayStatus AmdDisplayLinkEncoder::fec_active(uint32_t dp, bool* active) {
  const S status = check_dp(dp);
  if (status != S::Ok) [[unlikely]] return status;
  uint32_t value = 0;
  if (!registers_.has_field(Fd::DpDphyCntl_DphyFecActiveStatus)) [[unlikely]] return S::NotSupported;
  if (!registers_.read_field(Fd::DpDphyCntl_DphyFecActiveStatus, dp, &value)) [[unlikely]] return S::MissingRegister;
  *active = value != 0;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayLinkEncoder::fec_disable(uint32_t dp, IDpcdAux* aux) {
  S status = check_dp(dp);
  if (status != S::Ok) [[unlikely]] return status;
  if (!registers_.has_field(Fd::DpDphyCntl_DphyFecEn)) [[unlikely]] return S::NotSupported;
  status = amd_update_field(registers_, Fd::DpDphyCntl_DphyFecEn, dp, 0);
  if (status != S::Ok) [[unlikely]] return status;
  bool sink_ok = true;
  if (aux != nullptr) {
    uint8_t zero = 0;
    sink_ok = aux->dpcd_write(kDpcdFecConfiguration, ConstByteView(&zero, 1));
  }
  status = amd_update_field(registers_, Fd::DpDphyCntl_DphyFecReadyShadow, dp, 0);
  if (status != S::Ok) [[unlikely]] return status;
  return sink_ok ? S::Ok : S::Failed;
}

bool AmdDisplayDpSource::start_training() {
  last_ = encoder_.set_training_pattern(dp_, AmdDisplayTrainingPattern::Tps1);
  return last_ == AmdDisplayStatus::Ok;
}

bool AmdDisplayDpSource::set_pattern(uint8_t pattern) {
  if (pattern < 1 || pattern > 4) [[unlikely]] {
    last_ = AmdDisplayStatus::BadArgument;
    return false;
  }
  last_ = encoder_.set_training_pattern(dp_, AmdDisplayTrainingPattern(pattern - 1));
  return last_ == AmdDisplayStatus::Ok;
}

bool AmdDisplayDpSource::complete_training() {
  last_ = encoder_.complete_training(dp_);
  return last_ == AmdDisplayStatus::Ok;
}

bool AmdDisplayDpSource::set_drive(uint8_t lane_set) {
  if (lanes_ != 1 && lanes_ != 2 && lanes_ != 4) [[unlikely]] {
    last_ = AmdDisplayStatus::BadArgument;
    return false;
  }
  uint8_t lanes[4] = {lane_set, lane_set, lane_set, lane_set};
  if (!transmitter_.set_voltage_and_preemphasis(ConstByteView(lanes, lanes_), ConstByteView())) [[unlikely]] {
    last_ = AmdDisplayStatus::Failed;
    return false;
  }
  last_ = AmdDisplayStatus::Ok;
  return true;
}

}  // namespace hardware::amd_display
