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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHpoFrl.hpp"

namespace hardware::amd_display {

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using G = AmdDcnGroup;
using Enc = AmdDisplayPixelEncoding;

constexpr uint64_t kMeterPollUs = 1, kMeterLimitUs = 1 * 1000;       // METERBUFFER_MEM_PWR_STATE: no limit given, 1 ms
constexpr uint64_t kResetPollUs = 10, kResetLimitUs = 10 * 100;      // HDMI_RESET_DONE: 10 us x 100
constexpr uint64_t kFifoPollUs = 10, kFifoLimitUs = 10 * 1000;       // FIFO_RESET_DONE: 10 us x 1000
constexpr uint32_t kPacketLine = 2;                                  // info packets, the audio info frame and metadata on line 2
constexpr uint32_t kSlots = 15;
constexpr uint32_t kVpgCandidates = 16;                              // VPG / AFMT / DME instances are numbered below this

constexpr uint8_t kCvtemHb0 = 0x7F, kCvtemFirst = 0x80, kCvtemLast = 0x40;
constexpr uint8_t kCvtemSync = 0x02, kCvtemVfr = 0x04, kCvtemNew = 0x80;
constexpr uint8_t kCvtemOrganizationVesa = 1, kCvtemDataSetTag = 2, kCvtemDataSetLength = 136;

// The send, continuous and line fields of generic slot 0..14.
struct SlotFields {
  Fd send, cont, line;
};
constexpr SlotFields kSlotFields[kSlots] = {
    {Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric0Send, Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric0Cont, Fd::HdmiTbEncGenericPacket01Line_HdmiGeneric0Line},
    {Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric1Send, Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric1Cont, Fd::HdmiTbEncGenericPacket01Line_HdmiGeneric1Line},
    {Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric2Send, Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric2Cont, Fd::HdmiTbEncGenericPacket23Line_HdmiGeneric2Line},
    {Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric3Send, Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric3Cont, Fd::HdmiTbEncGenericPacket23Line_HdmiGeneric3Line},
    {Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric4Send, Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric4Cont, Fd::HdmiTbEncGenericPacket45Line_HdmiGeneric4Line},
    {Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric5Send, Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric5Cont, Fd::HdmiTbEncGenericPacket45Line_HdmiGeneric5Line},
    {Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric6Send, Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric6Cont, Fd::HdmiTbEncGenericPacket67Line_HdmiGeneric6Line},
    {Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric7Send, Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric7Cont, Fd::HdmiTbEncGenericPacket67Line_HdmiGeneric7Line},
    {Fd::HdmiTbEncGenericPacketControl1_HdmiGeneric8Send, Fd::HdmiTbEncGenericPacketControl1_HdmiGeneric8Cont, Fd::HdmiTbEncGenericPacket89Line_HdmiGeneric8Line},
    {Fd::HdmiTbEncGenericPacketControl1_HdmiGeneric9Send, Fd::HdmiTbEncGenericPacketControl1_HdmiGeneric9Cont, Fd::HdmiTbEncGenericPacket89Line_HdmiGeneric9Line},
    {Fd::HdmiTbEncGenericPacketControl1_HdmiGeneric10Send, Fd::HdmiTbEncGenericPacketControl1_HdmiGeneric10Cont, Fd::HdmiTbEncGenericPacket1011Line_HdmiGeneric10Line},
    {Fd::HdmiTbEncGenericPacketControl1_HdmiGeneric11Send, Fd::HdmiTbEncGenericPacketControl1_HdmiGeneric11Cont, Fd::HdmiTbEncGenericPacket1011Line_HdmiGeneric11Line},
    {Fd::HdmiTbEncGenericPacketControl1_HdmiGeneric12Send, Fd::HdmiTbEncGenericPacketControl1_HdmiGeneric12Cont, Fd::HdmiTbEncGenericPacket1213Line_HdmiGeneric12Line},
    {Fd::HdmiTbEncGenericPacketControl1_HdmiGeneric13Send, Fd::HdmiTbEncGenericPacketControl1_HdmiGeneric13Cont, Fd::HdmiTbEncGenericPacket1213Line_HdmiGeneric13Line},
    {Fd::HdmiTbEncGenericPacketControl1_HdmiGeneric14Send, Fd::HdmiTbEncGenericPacketControl1_HdmiGeneric14Cont, Fd::HdmiTbEncGenericPacket14Line_HdmiGeneric14Line},
};

constexpr Fd kLanePattern[AmdDisplayHpoFrlLinkEncoder::kMaxLanes] = {
    Fd::HdmiFrlEncConfig_HdmiLinkLane0TrainingPattern, Fd::HdmiFrlEncConfig_HdmiLinkLane1TrainingPattern,
    Fd::HdmiFrlEncConfig_HdmiLinkLane2TrainingPattern, Fd::HdmiFrlEncConfig_HdmiLinkLane3TrainingPattern};

// The ACR registers HDMI_TB_ENC_ACR_{n}_0/1 are instanced by the audio rate (32, 44, 48); their field is named after instance 32 on
// most versions and after its own rate where the companion spells the three registers out (DCN 6.0).
constexpr uint32_t kAcrInstances[3] = {32, 44, 48};
constexpr Fd kAcrCts[3] = {Fd::HdmiTbEncAcrCts_HdmiAcrCts32, Fd::HdmiTbEncAcrCts_HdmiAcrCts44, Fd::HdmiTbEncAcrCts_HdmiAcrCts48};
constexpr Fd kAcrN[3] = {Fd::HdmiTbEncAcrN_HdmiAcrN32, Fd::HdmiTbEncAcrN_HdmiAcrN44, Fd::HdmiTbEncAcrN_HdmiAcrN48};

bool frl_engine(const AmdDisplayIdentity& identity) {
  if (!amd_dcn_at_least_30(amd_dcn_group(identity.version))) return false;
  AmdDisplayResources resources;
  return amd_display_resources(identity, &resources) && resources.hpo_frl != 0;
}

// 0/1/2 for 8/10/12 bpc.
bool depth_code(uint32_t bpc, uint32_t* code) {
  switch (bpc) {
    case 8: *code = 0; return true;
    case 10: *code = 1; return true;
    case 12: *code = 2; return true;
    default: return false;
  }
}

// 0 4:4:4 (RGB or YCbCr), 1 4:2:2, 2 4:2:0.
uint32_t encoding_code(Enc e) { return e == Enc::YCbCr422 ? 1u : e == Enc::YCbCr420 ? 2u : 0u; }

bool odm_code(uint32_t segments, uint32_t* code) {
  switch (segments) {
    case 1: *code = 0; return true;
    case 2: *code = 1; return true;
    case 4: *code = 3; return true;
    default: return false;
  }
}

}  // namespace

// --- Rates ------------------------------------------------------------------------------------------------------------------------

const AmdDisplayFrlRate* amd_display_frl_rate(uint32_t code) {
  for (uint32_t i = 0; i < kAmdDisplayFrlRateCount; ++i) {
    if (kAmdDisplayFrlRates[i].code == code) return &kAmdDisplayFrlRates[i];
  }
  return nullptr;
}

uint32_t amd_display_frl_link_rate(const AmdDisplayFrlEncoderCaps& encoder, uint32_t sink_max_rate) {
  // The encoder's highest rate by its flags: 20 Gb/s 8, 16 Gb/s 7, 12 Gb/s 6, 10 Gb/s 5, 8 Gb/s 4, else 6 Gb/s x 4.
  const uint32_t encoder_max = encoder.frl_20g ? 8 : encoder.frl_16g ? 7 : encoder.frl_12g ? 6 : encoder.frl_10g ? 5 : encoder.frl_8g ? 4 : 3;
  const uint32_t sink = sink_max_rate > kAmdDisplayFrlMaxRate ? kAmdDisplayFrlMaxRate : sink_max_rate;
  return sink < encoder_max ? sink : encoder_max;
}

AmdDisplayFrlFfeType amd_display_frl_ffe_type(uint8_t request) {
  if (request & 0x08) return AmdDisplayFrlFfeType::NoFfe;
  if (request & 0x02) return AmdDisplayFrlFfeType::PreshootOnly;
  if (request & 0x04) return AmdDisplayFrlFfeType::DeemphasisOnly;
  return AmdDisplayFrlFfeType::Both;
}

uint8_t amd_display_frl_ffe_preset(uint32_t level, AmdDisplayFrlFfeType type) {
  constexpr uint8_t kNoPreshoot = 0x20, kNoDeemphasis = 0x40;
  uint8_t preset = uint8_t(level & 0x1F);
  switch (type) {
    case AmdDisplayFrlFfeType::Both: break;
    case AmdDisplayFrlFfeType::PreshootOnly: preset |= kNoDeemphasis; break;
    case AmdDisplayFrlFfeType::DeemphasisOnly: preset |= kNoPreshoot; break;
    case AmdDisplayFrlFfeType::NoFfe: preset |= kNoPreshoot | kNoDeemphasis; break;
  }
  return preset;
}

uint32_t amd_display_frl_phy_clock_10khz(uint32_t code) {
  const AmdDisplayFrlRate* rate = amd_display_frl_rate(code);
  return rate ? rate->character_khz / 10 : 0;
}

const AmdDisplayFrlAcrRow* amd_display_frl_acr(uint32_t character_khz) {
  for (uint32_t i = 0; i < kAmdDisplayFrlAcrCount; ++i) {
    const AmdDisplayFrlAcrRow& row = kAmdDisplayFrlAcr[i];
    if (row.low_khz == character_khz || row.high_khz == character_khz) return &row;
  }
  return nullptr;
}

// --- Link encoder -----------------------------------------------------------------------------------------------------------------

AmdDisplayHpoFrlLinkEncoder::AmdDisplayHpoFrlLinkEncoder(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, const AmdDisplayIdentity& identity)
    : registers_(registers), time_(time), supported_(frl_engine(identity)) {}

AmdDisplayStatus AmdDisplayHpoFrlLinkEncoder::check() const {
  if (!supported_) [[unlikely]] return S::NotSupported;
  if (!registers_.has(R::HdmiLinkEncControl) || !registers_.has(R::HdmiFrlEncConfig) || !registers_.has(R::HdmiLinkEncClkCtrl)) [[unlikely]]
    return S::MissingRegister;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayHpoFrlLinkEncoder::setup(uint32_t lanes, bool ips_v2) {
  S status = check();
  if (status != S::Ok) [[unlikely]] return status;
  if (lanes != 3 && lanes != 4) [[unlikely]] return S::BadArgument;
  if (ips_v2) {
    if ((status = amd_update_field(registers_, Fd::HdmiFrlEncMemCtrl_MeterbufferMemPwrDis, 0, 1)) != S::Ok) [[unlikely]] return status;
    if ((status = amd_poll(registers_, Fd::HdmiFrlEncMemCtrl_MeterbufferMemPwrState, 0, 0, time_, kMeterLimitUs, kMeterPollUs)) != S::Ok) [[unlikely]]
      return status;
  }
  if ((status = amd_update_field(registers_, Fd::HdmiLinkEncClkCtrl_HdmiLinkEncClockEn, 0, 1)) != S::Ok) [[unlikely]] return status;
  if ((status = amd_update_field(registers_, Fd::HdmiFrlEncConfig_HdmiLinkLaneCount, 0, lanes == 4 ? 1 : 0)) != S::Ok) [[unlikely]] return status;
  status = amd_update(registers_, R::HdmiLinkEncControl, 0, {{Fd::HdmiLinkEncControl_HdmiLinkEncEnable, 0}, {Fd::HdmiLinkEncControl_HdmiLinkEncSoftReset, 1}});
  if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiLinkEncControl_HdmiLinkEncSoftReset, 0, 0);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiLinkEncControl_HdmiLinkEncEnable, 0, 1);
  return status;
}

AmdDisplayStatus AmdDisplayHpoFrlLinkEncoder::set_training_patterns(ConstByteView requests) {
  S status = check();
  if (status != S::Ok) [[unlikely]] return status;
  if (requests.size() != 3 && requests.size() != kMaxLanes) [[unlikely]] return S::BadArgument;
  // One write: the lanes asked for a pattern 1..8 and the training enable; the other lanes keep their pattern.
  AmdFieldValue fields[kMaxLanes + 1] = {};
  uint32_t count = 0;
  for (uint32_t lane = 0; lane < requests.size(); ++lane) {
    const uint8_t request = requests[lane];
    if (uint32_t(request - 1u) < 8u) fields[count++] = {kLanePattern[lane], uint32_t(request - 1u)};
  }
  fields[count++] = {Fd::HdmiFrlEncConfig_HdmiLinkTrainingEnable, 1};
  return registers_.update(R::HdmiFrlEncConfig, 0, fields, count) ? S::Ok : S::MissingRegister;
}

AmdDisplayStatus AmdDisplayHpoFrlLinkEncoder::enable_output(bool rc_compress_disable) {
  S status = check();
  if (status != S::Ok) [[unlikely]] return status;
  if ((status = amd_update_field(registers_, Fd::HdmiFrlEncConfig_HdmiLinkTrainingEnable, 0, 0)) != S::Ok) [[unlikely]] return status;
  if (rc_compress_disable) return amd_update_field(registers_, Fd::HdmiFrlEncConfig2_HdmiLinkRcCompressDisable, 0, 1);
  return S::Ok;
}

AmdDisplayStatus AmdDisplayHpoFrlLinkEncoder::disable() {
  S status = check();
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update(registers_, R::HdmiFrlEncConfig, 0,
                      {{Fd::HdmiFrlEncConfig_HdmiLinkTrainingEnable, 1}, {kLanePattern[0], 0}, {kLanePattern[1], 0}, {kLanePattern[2], 0}, {kLanePattern[3], 0}});
  if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiLinkEncControl_HdmiLinkEncEnable, 0, 0);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiLinkEncClkCtrl_HdmiLinkEncClockEn, 0, 0);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiFrlEncConfig2_HdmiLinkRcCompressDisable, 0, 0);
  return status;
}

// --- CVTEM (2.6) ------------------------------------------------------------------------------------------------------------------

AmdDisplayStatus amd_display_frl_cvtem_packets(ConstByteView pps, const AmdDisplayFrlCvtemTiming& t, bool new_flag,
                                               AmdDisplayInfoPacket (&out)[kAmdDisplayFrlCvtemPackets]) {
  if (pps.size() != kAmdDisplayFrlPpsBytes) [[unlikely]] return S::BadArgument;
  // Hback = h_total - (h_active + borders) - h_sync - h_front, each part checked against what is left.
  const uint64_t used = uint64_t(t.h_active) + t.h_border_left + t.h_border_right + t.h_sync_width + t.h_front_porch;
  if (used > t.h_total) [[unlikely]] return S::BadArgument;
  const uint64_t h_back = t.h_total - used;
  // HCactive_bytes = slices x ceil(slice width x bpp_x16 / 8 / 16).
  const uint64_t per_slice = (uint64_t(t.slice_width) * t.bits_per_pixel_x16 + 127) / 128;
  const uint64_t hc_active_bytes = uint64_t(t.slices_per_line) * per_slice;
  if (h_back > 0xFFFF || t.h_front_porch > 0xFFFF || t.h_sync_width > 0xFFFF || hc_active_bytes > 0xFFFF || t.slices_per_line == 0 ||
      t.slice_width == 0 || t.bits_per_pixel_x16 == 0) [[unlikely]]
    return S::BadArgument;

  for (uint32_t i = 0; i < kAmdDisplayFrlCvtemPackets; ++i) {
    AmdDisplayInfoPacket& p = out[i];
    p = AmdDisplayInfoPacket{};
    p.valid = true;
    p.header[0] = kCvtemHb0;
    p.header[1] = i == 0 ? kCvtemFirst : i == kAmdDisplayFrlCvtemPackets - 1 ? kCvtemLast : 0;
    p.header[2] = uint8_t(i);
  }
  // Packet 0: SB0 flags, SB2 Organization_ID, SB4 Data_Set_Tag (low), SB6 Data_Set_Length (low), SB7..SB27 = PPS 0..20.
  uint8_t* sb = out[0].payload;
  sb[0] = uint8_t(kCvtemSync | kCvtemVfr | (new_flag ? kCvtemNew : 0));
  sb[2] = kCvtemOrganizationVesa;
  sb[4] = kCvtemDataSetTag;
  sb[6] = kCvtemDataSetLength;
  uint32_t next = 0;
  for (uint32_t k = 7; k < 28; ++k) sb[k] = pps[next++];
  // Packets 1..3: SB0..SB27 = the next 28 PPS bytes each (21..104).
  for (uint32_t i = 1; i <= 3; ++i) {
    for (uint32_t k = 0; k < 28; ++k) out[i].payload[k] = pps[next++];
  }
  // Packet 4: SB0..SB22 = PPS 105..127, then Hfront, Hsync and the low byte of Hback.
  sb = out[4].payload;
  for (uint32_t k = 0; k < 23; ++k) sb[k] = pps[next++];
  sb[23] = uint8_t(t.h_front_porch);
  sb[24] = uint8_t(t.h_front_porch >> 8);
  sb[25] = uint8_t(t.h_sync_width);
  sb[26] = uint8_t(t.h_sync_width >> 8);
  sb[27] = uint8_t(h_back);
  // Packet 5: the high byte of Hback and HCactive_bytes; the rest stays 0.
  sb = out[5].payload;
  sb[0] = uint8_t(h_back >> 8);
  sb[1] = uint8_t(hc_active_bytes);
  sb[2] = uint8_t(hc_active_bytes >> 8);
  return S::Ok;
}

uint32_t amd_display_frl_unblank_pixel_khz(uint32_t pixel_khz, uint32_t odm_segments, bool two_pixels_per_clock) {
  if (odm_segments == 4) return pixel_khz / 4;
  if (odm_segments == 2 || two_pixels_per_clock) return pixel_khz / 2;
  return pixel_khz;
}

// --- Stream encoder ---------------------------------------------------------------------------------------------------------------

AmdDisplayHpoFrlStreamEncoder::AmdDisplayHpoFrlStreamEncoder(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, const AmdDisplayIdentity& identity)
    : registers_(registers), time_(time), group_(amd_dcn_group(identity.version)), supported_(frl_engine(identity)) {}

AmdDisplayStatus AmdDisplayHpoFrlStreamEncoder::check() const {
  if (!supported_) [[unlikely]] return S::NotSupported;
  if (!registers_.has(R::HdmiTbEncControl) || !registers_.has(R::HdmiStreamEncClockControl) || !registers_.has(R::HdmiStreamEncRampFifo0)) [[unlikely]]
    return S::MissingRegister;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayHpoFrlStreamEncoder::instance_in_block(AmdDisplayReg reg, uint32_t* instance) const {
  S status = check();
  if (status != S::Ok) [[unlikely]] return status;
  uint64_t first = 0, last = 0;
  if (!registers_.offset(R::HdmiStreamEncClockControl, 0, &first) || !registers_.offset(R::HdmiFrlEncMemCtrl, 0, &last) || last <= first) [[unlikely]]
    return S::MissingRegister;
  for (uint32_t candidate = 0; candidate < kVpgCandidates; ++candidate) {
    uint64_t at = 0;
    if (registers_.offset(reg, candidate, &at) && at > first && at < last) {
      *instance = candidate;
      return S::Ok;
    }
  }
  return S::MissingRegister;
}

AmdDisplayStatus AmdDisplayHpoFrlStreamEncoder::vpg_instance(uint32_t* vpg) const { return instance_in_block(R::VpgGenericPacketAccessCtrl, vpg); }
AmdDisplayStatus AmdDisplayHpoFrlStreamEncoder::afmt_instance(uint32_t* afmt) const { return instance_in_block(R::AfmtAudioSrcControl, afmt); }
AmdDisplayStatus AmdDisplayHpoFrlStreamEncoder::dme_instance(uint32_t* dme) const { return instance_in_block(R::DmeControl, dme); }

AmdDisplayStatus AmdDisplayHpoFrlStreamEncoder::enable(uint32_t otg) {
  S status = check();
  if (status != S::Ok) [[unlikely]] return status;
  if (!amd_fits(registers_, Fd::HdmiStreamEncInputMuxControl_HdmiStreamEncInputMuxSourceSel, otg)) [[unlikely]] return S::BadArgument;
  if ((status = amd_update_field(registers_, Fd::HdmiStreamEncClockControl_HdmiStreamEncClockEn, 0, 1)) != S::Ok) [[unlikely]] return status;
  status = amd_update(registers_, R::HdmiTbEncControl, 0, {{Fd::HdmiTbEncControl_HdmiReset, 1}, {Fd::HdmiTbEncControl_HdmiTbEncEn, 0}});
  if (status == S::Ok) status = amd_poll(registers_, Fd::HdmiTbEncControl_HdmiResetDone, 0, 1, time_, kResetLimitUs, kResetPollUs);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiTbEncControl_HdmiReset, 0, 0);
  if (status == S::Ok)
    status = amd_update(registers_, R::HdmiTbEncCrcCntl, 0, {{Fd::HdmiTbEncCrcCntl_HdmiCrcEn, 1}, {Fd::HdmiTbEncCrcCntl_HdmiCrcContEn, 1}});
  if (status == S::Ok && group_ != G::Dcn401) status = amd_update_field(registers_, Fd::HdmiStreamEncRampFifo2_FifoDbDisable, 0, 1);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiTbEncDbControl_HdmiDbDisable, 0, 1);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiStreamEncInputMuxControl_HdmiStreamEncInputMuxSourceSel, 0, otg);
  return status;
}

AmdDisplayStatus AmdDisplayHpoFrlStreamEncoder::set_attributes(const AmdDisplayFrlStreamAttributes& a) {
  S status = check();
  if (status != S::Ok) [[unlikely]] return status;
  uint32_t depth = 0, odm = 0;
  if (!depth_code(a.bpc, &depth) || !odm_code(a.odm_segments, &odm)) [[unlikely]] return S::BadArgument;
  const bool subsampled = a.encoding == Enc::YCbCr422 || a.encoding == Enc::YCbCr420;
  // Native DSC is for 4:2:0 and native 4:2:2 only.
  if (a.dsc == AmdDisplayFrlDsc::NativeSubsampled && !subsampled) [[unlikely]] return S::BadArgument;
  if (uint32_t(a.dsc) > uint32_t(AmdDisplayFrlDsc::NativeSubsampled) || uint32_t(a.encoding) > uint32_t(Enc::YCbCr420)) [[unlikely]] return S::BadArgument;
  const uint32_t h_active = subsampled ? a.h_active / 2 : a.h_active;
  const uint32_t h_blank = subsampled ? a.h_blank / 2 : a.h_blank;
  if (!amd_fits(registers_, Fd::HdmiTbEncHActiveBlank_HdmiHActive, h_active) || !amd_fits(registers_, Fd::HdmiTbEncHActiveBlank_HdmiHBlank, h_blank) ||
      !amd_fits(registers_, Fd::HdmiTbEncHcActiveBlank_HdmiHcActive, a.hc_active) ||
      !amd_fits(registers_, Fd::HdmiTbEncHcActiveBlank_HdmiHcBlank, a.hc_blank) || !amd_fits(registers_, Fd::HdmiTbEncMode_HdmiBorrowMode, a.borrow_mode) ||
      a.borrow_mode > 2 || !amd_fits(registers_, Fd::HdmiTbEncPacketControl_HdmiMaxPacketsPerLine, a.max_packets_per_line) || h_active == 0) [[unlikely]]
    return S::BadArgument;

  // Pixel format: deep colour for 10 and 12 bpc except 4:2:2; with DSC the deep-colour fields are 0.
  const bool dsc = a.dsc != AmdDisplayFrlDsc::Off;
  const uint32_t deep = !dsc && depth != 0 && a.encoding != Enc::YCbCr422 ? 1u : 0u;
  status = amd_update(registers_, R::HdmiTbEncPixelFormat, 0,
                      {{Fd::HdmiTbEncPixelFormat_HdmiPixelEncoding, encoding_code(a.encoding)},
                       {Fd::HdmiTbEncPixelFormat_HdmiDeepColorDepth, dsc ? 0u : depth},
                       {Fd::HdmiTbEncPixelFormat_HdmiDeepColorEnable, deep},
                       {Fd::HdmiTbEncPixelFormat_HdmiDscMode, uint32_t(a.dsc)}});
  if (status != S::Ok) [[unlikely]] return status;
  // The ramp-adjuster FIFO's copy: the DCN 3.x layout (FIFO_PIXEL_ENCODING, FIFO_ODM_COMBINE_MODE, FIFO_DSC_MODE) or the DCN 4.0.1 /
  // 6.0 one (UNCOMPRESSED_PIXEL_FORMAT 1 for 4:2:0; PIXEL_ENCODING_TYPE 1 and COMPRESSED_PIXEL_FORMAT 1 native for DSC; no ODM field).
  if (registers_.has_field(Fd::HdmiStreamEncRampFifo0_FifoPixelEncoding)) {
    status = amd_update(registers_, R::HdmiStreamEncRampFifo0, 0,
                        {{Fd::HdmiStreamEncRampFifo0_FifoPixelEncoding, encoding_code(a.encoding)},
                         {Fd::HdmiStreamEncRampFifo0_FifoOdmCombineMode, odm},
                         {Fd::HdmiStreamEncRampFifo0_FifoDscMode, uint32_t(a.dsc)}});
  } else {
    status = amd_update(registers_, R::HdmiStreamEncRampFifo0, 0,
                        {{Fd::HdmiStreamEncRampFifo0_FifoUncompressedPixelFormat, a.encoding == Enc::YCbCr420 ? 1u : 0u},
                         {Fd::HdmiStreamEncRampFifo0_FifoPixelEncodingType, dsc ? 1u : 0u},
                         {Fd::HdmiStreamEncRampFifo0_FifoCompressedPixelFormat, a.dsc == AmdDisplayFrlDsc::NativeSubsampled ? 1u : 0u}});
  }
  if (status == S::Ok)
    status = amd_update(registers_, R::HdmiTbEncHActiveBlank, 0, {{Fd::HdmiTbEncHActiveBlank_HdmiHActive, h_active}, {Fd::HdmiTbEncHActiveBlank_HdmiHBlank, h_blank}});
  if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiTbEncMode_HdmiBorrowMode, 0, a.borrow_mode);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiTbEncPacketControl_HdmiMaxPacketsPerLine, 0, a.max_packets_per_line);
  if (status == S::Ok)
    status = amd_update(registers_, R::HdmiTbEncHcActiveBlank, 0, {{Fd::HdmiTbEncHcActiveBlank_HdmiHcActive, a.hc_active}, {Fd::HdmiTbEncHcActiveBlank_HdmiHcBlank, a.hc_blank}});
  // General control: GC continuous and send, ACP off, the audio info frame on line 2, AVMUTE off.
  if (status == S::Ok)
    status = amd_update(registers_, R::HdmiTbEncVbiPacketControl1, 0,
                        {{Fd::HdmiTbEncVbiPacketControl1_HdmiGcCont, 1}, {Fd::HdmiTbEncVbiPacketControl1_HdmiGcSend, 1},
                         {Fd::HdmiTbEncVbiPacketControl1_HdmiAcpSend, 0}, {Fd::HdmiTbEncVbiPacketControl1_HdmiAudioInfoSend, 1},
                         {Fd::HdmiTbEncVbiPacketControl1_HdmiAudioInfoLine, kPacketLine}});
  if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiTbEncGcControl_HdmiGcAvmute, 0, 0);
  return status;
}

AmdDisplayStatus AmdDisplayHpoFrlStreamEncoder::unblank() {
  S status = check();
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update_field(registers_, Fd::HdmiStreamEncRampFifo0_FifoEnable, 0, 0);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiStreamEncRampFifo0_FifoReset, 0, 1);
  if (status == S::Ok) status = amd_poll(registers_, Fd::HdmiStreamEncRampFifo0_FifoResetDone, 0, 1, time_, kFifoLimitUs, kFifoPollUs);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiStreamEncRampFifo0_FifoReset, 0, 0);
  if (status == S::Ok) status = amd_poll(registers_, Fd::HdmiStreamEncRampFifo0_FifoResetDone, 0, 0, time_, kFifoLimitUs, kFifoPollUs);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiTbEncControl_HdmiTbEncEn, 0, 1);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiStreamEncRampFifo0_FifoEnable, 0, 1);
  return status;
}

AmdDisplayStatus AmdDisplayHpoFrlStreamEncoder::blank() {
  S status = check();
  if (status != S::Ok) [[unlikely]] return status;
  if (registers_.has_field(Fd::HdmiStreamEncRampFifo0_FifoOdmCombineMode))
    status = amd_update(registers_, R::HdmiStreamEncRampFifo0, 0,
                        {{Fd::HdmiStreamEncRampFifo0_FifoEnable, 0}, {Fd::HdmiStreamEncRampFifo0_FifoOdmCombineMode, 0}});
  else
    status = amd_update_field(registers_, Fd::HdmiStreamEncRampFifo0_FifoEnable, 0, 0);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiTbEncControl_HdmiTbEncEn, 0, 0);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiStreamEncClockControl_HdmiStreamEncClockEn, 0, 0);
  return status;
}

AmdDisplayStatus AmdDisplayHpoFrlStreamEncoder::slot_control(uint32_t slot, bool send) {
  if (slot >= kSlots) [[unlikely]] return S::BadArgument;
  const SlotFields& f = kSlotFields[slot];
  const uint32_t on = send ? 1u : 0u;
  S status = S::Ok;
  if (send) status = amd_update_field(registers_, f.line, 0, kPacketLine);
  if (status == S::Ok) status = amd_update(registers_, kAmdDisplayFieldRegister[uint32_t(f.send)], 0, {{f.cont, on}, {f.send, on}});
  return status;
}

AmdDisplayStatus AmdDisplayHpoFrlStreamEncoder::set_packets(const AmdDisplayFrlPackets& packets, bool immediate) {
  uint32_t vpg = 0;
  S status = vpg_instance(&vpg);
  if (status != S::Ok) [[unlikely]] return status;
  struct Entry {
    uint32_t slot;
    const AmdDisplayInfoPacket* packet;
  };
  const Entry entries[] = {{kAmdDisplayFrlSlotAvi, &packets.avi}, {kAmdDisplayFrlSlotVendor, &packets.vendor},
                           {kAmdDisplayFrlSlotGamut, &packets.gamut}, {kAmdDisplayFrlSlotSpd, &packets.spd},
                           {kAmdDisplayFrlSlotHdr, &packets.hdr_static}, {kAmdDisplayFrlSlotHfVsif, &packets.hf_vsif},
                           {kAmdDisplayFrlSlotVtem, &packets.vtem}};
  for (const Entry& e : entries) {
    if (e.packet->valid) {
      if ((status = amd_display_vpg_write_packet(registers_, time_, vpg, e.slot, *e.packet, immediate)) != S::Ok) [[unlikely]] return status;
    }
    if ((status = slot_control(e.slot, e.packet->valid)) != S::Ok) [[unlikely]] return status;
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayHpoFrlStreamEncoder::set_dsc_pps(ConstByteView pps, const AmdDisplayFrlCvtemTiming& timing, bool immediate) {
  uint32_t vpg = 0;
  S status = vpg_instance(&vpg);
  if (status != S::Ok) [[unlikely]] return status;
  if (pps.size() == 0) {
    for (uint32_t i = 0; i < kAmdDisplayFrlCvtemPackets; ++i) {
      if ((status = slot_control(kAmdDisplayFrlSlotCvtem + i, false)) != S::Ok) [[unlikely]] return status;
    }
    return S::Ok;
  }
  AmdDisplayInfoPacket packets[kAmdDisplayFrlCvtemPackets];
  if ((status = amd_display_frl_cvtem_packets(pps, timing, true, packets)) != S::Ok) [[unlikely]] return status;
  for (uint32_t i = 0; i < kAmdDisplayFrlCvtemPackets; ++i) {
    if ((status = amd_display_vpg_write_packet(registers_, time_, vpg, kAmdDisplayFrlSlotCvtem + i, packets[i], immediate)) != S::Ok) [[unlikely]]
      return status;
    if ((status = slot_control(kAmdDisplayFrlSlotCvtem + i, true)) != S::Ok) [[unlikely]] return status;
  }
  // One "new" marker per change: packet 0 again without New.
  packets[0].payload[0] = uint8_t(packets[0].payload[0] & ~kCvtemNew);
  return amd_display_vpg_write_packet(registers_, time_, vpg, kAmdDisplayFrlSlotCvtem, packets[0], immediate);
}

AmdDisplayStatus AmdDisplayHpoFrlStreamEncoder::set_dynamic_metadata(bool enable, uint32_t hubp, bool dolby_vision) {
  S status = check();
  if (status != S::Ok) [[unlikely]] return status;
  if (group_ != G::Dcn401 && group_ != G::Dcn42 && group_ != G::Dcn60) [[unlikely]] return S::NotSupported;
  uint32_t dme = 0;
  if ((status = dme_instance(&dme)) != S::Ok) [[unlikely]] return status;
  if (!registers_.has(R::HdmiTbEncMetadataPacketControl)) [[unlikely]] return S::MissingRegister;
  if (!enable) {
    status = amd_update_field(registers_, Fd::DmeControl_MetadataEngineEn, dme, 0);
    if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiTbEncMetadataPacketControl_HdmiMetadataPacketEnable, 0, 0);
    return status;
  }
  if (!amd_fits(registers_, Fd::DmeControl_MetadataHubpRequestorId, hubp)) [[unlikely]] return S::BadArgument;
  status = amd_update(registers_, R::DmeControl, dme,
                      {{Fd::DmeControl_MetadataHubpRequestorId, hubp}, {Fd::DmeControl_MetadataStreamType, dolby_vision ? 1u : 0u}});
  if (status == S::Ok)
    status = amd_update(registers_, R::HdmiTbEncMetadataPacketControl, 0,
                        {{Fd::HdmiTbEncMetadataPacketControl_HdmiMetadataPacketEnable, 1},
                         {Fd::HdmiTbEncMetadataPacketControl_HdmiMetadataPacketLineReference, 0},
                         {Fd::HdmiTbEncMetadataPacketControl_HdmiMetadataPacketLine, kPacketLine}});
  if (status == S::Ok) status = amd_update_field(registers_, Fd::DmeControl_MetadataEngineEn, dme, 1);
  return status;
}

AmdDisplayStatus AmdDisplayHpoFrlStreamEncoder::set_audio(bool enable, uint32_t azalia, uint32_t character_khz) {
  S status = check();
  if (status != S::Ok) [[unlikely]] return status;
  const bool apg = registers_.has(R::HdmiStreamEncAudioControl);
  if (!enable) {
    status = amd_update_field(registers_, Fd::HdmiTbEncAcrPacketControl_HdmiAcrAutoSend, 0, 0);
    if (status == S::Ok && apg) status = amd_update_field(registers_, Fd::HdmiStreamEncAudioControl_HdmiStreamEncApgClockEn, 0, 0);
    return status;
  }
  const AmdDisplayFrlAcrRow* row = amd_display_frl_acr(character_khz);
  if (row == nullptr) [[unlikely]] return S::BadArgument;
  // Check every place first so that a refusal writes nothing.
  uint32_t afmt = 0;
  if (apg) {
    if (!amd_fits(registers_, Fd::HdmiStreamEncAudioControl_HdmiStreamEncInputMuxAudioStreamSourceSel, azalia)) [[unlikely]] return S::BadArgument;
  } else {
    if ((status = afmt_instance(&afmt)) != S::Ok) [[unlikely]] return status;
    if (!amd_fits(registers_, Fd::AfmtAudioSrcControl_AfmtAudioSrcSelect, azalia)) [[unlikely]] return S::BadArgument;
  }
  Fd cts_field[3] = {}, n_field[3] = {};
  for (uint32_t k = 0; k < 3; ++k) {
    cts_field[k] = registers_.has_field(kAcrCts[k]) ? kAcrCts[k] : kAcrCts[0];
    n_field[k] = registers_.has_field(kAcrN[k]) ? kAcrN[k] : kAcrN[0];
    if (!registers_.has(R::HdmiTbEncAcrCts, kAcrInstances[k]) || !registers_.has(R::HdmiTbEncAcrN, kAcrInstances[k]) ||
        !amd_fits(registers_, cts_field[k], row->n_cts[2 * k + 1]) || !amd_fits(registers_, n_field[k], row->n_cts[2 * k])) [[unlikely]]
      return S::MissingRegister;
  }
  status = amd_update(registers_, R::HdmiTbEncAcrPacketControl, 0,
                      {{Fd::HdmiTbEncAcrPacketControl_HdmiAcrAutoSend, 1}, {Fd::HdmiTbEncAcrPacketControl_HdmiAcrSource, 0},
                       {Fd::HdmiTbEncAcrPacketControl_HdmiAcrAudioPriority, 0}});
  for (uint32_t k = 0; k < 3 && status == S::Ok; ++k) {
    status = amd_update_field(registers_, cts_field[k], kAcrInstances[k], row->n_cts[2 * k + 1]);
    if (status == S::Ok) status = amd_update_field(registers_, n_field[k], kAcrInstances[k], row->n_cts[2 * k]);
  }
  if (status != S::Ok) [[unlikely]] return status;
  if (apg)
    return amd_update(registers_, R::HdmiStreamEncAudioControl, 0,
                      {{Fd::HdmiStreamEncAudioControl_HdmiStreamEncInputMuxAudioStreamSourceSel, azalia},
                       {Fd::HdmiStreamEncAudioControl_HdmiStreamEncApgClockEn, 1}});
  return amd_update_field(registers_, Fd::AfmtAudioSrcControl_AfmtAudioSrcSelect, afmt, azalia);
}

// --- HDMISTREAMCLK (2.3 step 7) ---------------------------------------------------------------------------------------------------

AmdDisplayStatus amd_display_frl_set_stream_clock(AmdDisplayPixelClock& clock, AmdDisplayRegisterMap& registers, AmdDisplayVersion version, uint32_t otg,
                                                  bool enable) {
  const G group = amd_dcn_group(version);
  if (!amd_dcn_at_least_31(group)) [[unlikely]] return S::NotSupported;
  if (!registers.has_field(Fd::HdmistreamclkCntl_Hdmistreamclk0SrcSel)) [[unlikely]] return S::MissingRegister;
  const bool force_dis = registers.has_field(Fd::HdmistreamclkCntl_Hdmistreamclk0DtoForceDis);
  if (group == G::Dcn31) {
    // SRC_SEL 1 = DTBCLK0, 0 = the reference clock.
    if (!enable) return amd_update_field(registers, Fd::HdmistreamclkCntl_Hdmistreamclk0SrcSel, 0, 0);
    if (!force_dis) [[unlikely]] return S::MissingRegister;
    return amd_update(registers, R::HdmistreamclkCntl, 0,
                      {{Fd::HdmistreamclkCntl_Hdmistreamclk0SrcSel, 1}, {Fd::HdmistreamclkCntl_Hdmistreamclk0DtoForceDis, 1}});
  }
  if (!registers.has_field(Fd::HdmistreamclkCntl_Hdmistreamclk0En)) [[unlikely]] return S::MissingRegister;
  if (!enable) return amd_update_field(registers, Fd::HdmistreamclkCntl_Hdmistreamclk0En, 0, 0);
  if (!amd_fits(registers, Fd::HdmistreamclkCntl_Hdmistreamclk0SrcSel, otg)) [[unlikely]] return S::BadArgument;
  S status = clock.set_dtbclk_p(otg, true, 0);   // the OTG's DTBCLK_P on DTBCLK0
  if (status != S::Ok) [[unlikely]] return status;
  if (force_dis)
    return amd_update(registers, R::HdmistreamclkCntl, 0,
                      {{Fd::HdmistreamclkCntl_Hdmistreamclk0En, 1}, {Fd::HdmistreamclkCntl_Hdmistreamclk0SrcSel, otg},
                       {Fd::HdmistreamclkCntl_Hdmistreamclk0DtoForceDis, 1}});
  return amd_update(registers, R::HdmistreamclkCntl, 0, {{Fd::HdmistreamclkCntl_Hdmistreamclk0En, 1}, {Fd::HdmistreamclkCntl_Hdmistreamclk0SrcSel, otg}});
}

}  // namespace hardware::amd_display
