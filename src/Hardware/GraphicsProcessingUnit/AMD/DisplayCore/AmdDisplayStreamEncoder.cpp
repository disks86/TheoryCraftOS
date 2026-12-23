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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayStreamEncoder.hpp"

namespace hardware::amd_display {

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using G = AmdDcnGroup;

constexpr uint64_t kPollUs = 10;
constexpr uint64_t kUnblankStatusUs = 10 * 5000;      // 12.9.2: every 10 us, up to 5000 times
constexpr uint64_t kBlankStatusUs = 10 * 10020;       // 12.9.2: up to 10020 polls (one frame of a 10 Hz mode)
constexpr uint64_t kPrimeUs = 100;                    // 12.9.2: the DIG/DP logic fills
constexpr uint64_t kSteerResetUs = 10;
constexpr uint64_t kDigStartUs = 1;
constexpr uint64_t kMstRateUs = 10 * 50;              // DP_MSE_RATE_UPDATE_PENDING: 10 us x 50 (the reference driver's limit)
constexpr uint64_t kConflictUs = 10 * 50;             // AFMT/VPG packet memory conflict: 10 us x 50 (the reference driver's limit)
constexpr uint64_t kFifoResetUs = 10 * 5000;          // DIG_FIFO_RESET_DONE: 10 us x 5000 (the reference driver's limit)
constexpr uint32_t kFifoReadStartLevel = 7;
constexpr uint32_t kTmdsClockPattern = 0x1F;
constexpr uint32_t kBlankDeferNextVblank = 2;
constexpr uint32_t kPacketLine = 2;                   // HDMI generic packets and the PPS go out on line 2
constexpr uint32_t kVbid6Line = 3;                    // VB-ID bit 6 after the PPS
constexpr uint32_t kVpgSlotDwords = 9;                // header + 8 payload dwords per VPG slot
constexpr uint32_t kAfmtSlots = 8, kVpgSlots = 15;
constexpr uint32_t kPpsFirstSlot = 11, kPpsSlots = 4;

// Per-slot fields, indexed by slot (AFMT 0..7, VPG 0..14).
constexpr Fd kAfmtImmediate[kAfmtSlots] = {
    Fd::AfmtVbiPacketControl1_AfmtGeneric0ImmediateUpdate, Fd::AfmtVbiPacketControl1_AfmtGeneric1ImmediateUpdate,
    Fd::AfmtVbiPacketControl1_AfmtGeneric2ImmediateUpdate, Fd::AfmtVbiPacketControl1_AfmtGeneric3ImmediateUpdate,
    Fd::AfmtVbiPacketControl1_AfmtGeneric4ImmediateUpdate, Fd::AfmtVbiPacketControl1_AfmtGeneric5ImmediateUpdate,
    Fd::AfmtVbiPacketControl1_AfmtGeneric6ImmediateUpdate, Fd::AfmtVbiPacketControl1_AfmtGeneric7ImmediateUpdate};
constexpr Fd kAfmtFrame[kAfmtSlots] = {
    Fd::AfmtVbiPacketControl1_AfmtGeneric0FrameUpdate, Fd::AfmtVbiPacketControl1_AfmtGeneric1FrameUpdate,
    Fd::AfmtVbiPacketControl1_AfmtGeneric2FrameUpdate, Fd::AfmtVbiPacketControl1_AfmtGeneric3FrameUpdate,
    Fd::AfmtVbiPacketControl1_AfmtGeneric4FrameUpdate, Fd::AfmtVbiPacketControl1_AfmtGeneric5FrameUpdate,
    Fd::AfmtVbiPacketControl1_AfmtGeneric6FrameUpdate, Fd::AfmtVbiPacketControl1_AfmtGeneric7FrameUpdate};
constexpr Fd kVpgImmediate[kVpgSlots] = {
    Fd::VpgGspImmediateUpdateCtrl_VpgGeneric0ImmediateUpdate,  Fd::VpgGspImmediateUpdateCtrl_VpgGeneric1ImmediateUpdate,
    Fd::VpgGspImmediateUpdateCtrl_VpgGeneric2ImmediateUpdate,  Fd::VpgGspImmediateUpdateCtrl_VpgGeneric3ImmediateUpdate,
    Fd::VpgGspImmediateUpdateCtrl_VpgGeneric4ImmediateUpdate,  Fd::VpgGspImmediateUpdateCtrl_VpgGeneric5ImmediateUpdate,
    Fd::VpgGspImmediateUpdateCtrl_VpgGeneric6ImmediateUpdate,  Fd::VpgGspImmediateUpdateCtrl_VpgGeneric7ImmediateUpdate,
    Fd::VpgGspImmediateUpdateCtrl_VpgGeneric8ImmediateUpdate,  Fd::VpgGspImmediateUpdateCtrl_VpgGeneric9ImmediateUpdate,
    Fd::VpgGspImmediateUpdateCtrl_VpgGeneric10ImmediateUpdate, Fd::VpgGspImmediateUpdateCtrl_VpgGeneric11ImmediateUpdate,
    Fd::VpgGspImmediateUpdateCtrl_VpgGeneric12ImmediateUpdate, Fd::VpgGspImmediateUpdateCtrl_VpgGeneric13ImmediateUpdate,
    Fd::VpgGspImmediateUpdateCtrl_VpgGeneric14ImmediateUpdate};
constexpr Fd kVpgFrame[kVpgSlots] = {
    Fd::VpgGspFrameUpdateCtrl_VpgGeneric0FrameUpdate,  Fd::VpgGspFrameUpdateCtrl_VpgGeneric1FrameUpdate,
    Fd::VpgGspFrameUpdateCtrl_VpgGeneric2FrameUpdate,  Fd::VpgGspFrameUpdateCtrl_VpgGeneric3FrameUpdate,
    Fd::VpgGspFrameUpdateCtrl_VpgGeneric4FrameUpdate,  Fd::VpgGspFrameUpdateCtrl_VpgGeneric5FrameUpdate,
    Fd::VpgGspFrameUpdateCtrl_VpgGeneric6FrameUpdate,  Fd::VpgGspFrameUpdateCtrl_VpgGeneric7FrameUpdate,
    Fd::VpgGspFrameUpdateCtrl_VpgGeneric8FrameUpdate,  Fd::VpgGspFrameUpdateCtrl_VpgGeneric9FrameUpdate,
    Fd::VpgGspFrameUpdateCtrl_VpgGeneric10FrameUpdate, Fd::VpgGspFrameUpdateCtrl_VpgGeneric11FrameUpdate,
    Fd::VpgGspFrameUpdateCtrl_VpgGeneric12FrameUpdate, Fd::VpgGspFrameUpdateCtrl_VpgGeneric13FrameUpdate,
    Fd::VpgGspFrameUpdateCtrl_VpgGeneric14FrameUpdate};
constexpr R kAfmtGeneric[8] = {R::AfmtGeneric0, R::AfmtGeneric1, R::AfmtGeneric2, R::AfmtGeneric3,
                               R::AfmtGeneric4, R::AfmtGeneric5, R::AfmtGeneric6, R::AfmtGeneric7};

// The HDMI generic slot controls move between registers across generations (DCN 1.0: send, continuous and line of two slots per
// register; DCN 2.0+: send/continuous of slots 0..7 in CONTROL0, 8..14 in CONTROL6, the lines in CONTROL1..4 and 7..10). Each slot lists
// every place the companions give; the one this version has is used.
struct SlotFields {
  Fd send[2], cont[2], line[2];
};
constexpr uint32_t kHdmiSlots = 7;   // the slots 12.9.4 uses (0..6)
constexpr SlotFields kHdmiSlotFields[kHdmiSlots] = {
    {{Fd::HdmiGenericPacketControl0_HdmiGeneric0Send, Fd::HdmiGenericPacketControl0_HdmiGeneric0Send},
     {Fd::HdmiGenericPacketControl0_HdmiGeneric0Cont, Fd::HdmiGenericPacketControl0_HdmiGeneric0Cont},
     {Fd::HdmiGenericPacketControl0_HdmiGeneric0Line, Fd::HdmiGenericPacketControl1_HdmiGeneric0Line}},
    {{Fd::HdmiGenericPacketControl0_HdmiGeneric1Send, Fd::HdmiGenericPacketControl0_HdmiGeneric1Send},
     {Fd::HdmiGenericPacketControl0_HdmiGeneric1Cont, Fd::HdmiGenericPacketControl0_HdmiGeneric1Cont},
     {Fd::HdmiGenericPacketControl0_HdmiGeneric1Line, Fd::HdmiGenericPacketControl1_HdmiGeneric1Line}},
    {{Fd::HdmiGenericPacketControl0_HdmiGeneric2Send, Fd::HdmiGenericPacketControl1_HdmiGeneric2Send},
     {Fd::HdmiGenericPacketControl0_HdmiGeneric2Cont, Fd::HdmiGenericPacketControl1_HdmiGeneric2Cont},
     {Fd::HdmiGenericPacketControl1_HdmiGeneric2Line, Fd::HdmiGenericPacketControl2_HdmiGeneric2Line}},
    {{Fd::HdmiGenericPacketControl0_HdmiGeneric3Send, Fd::HdmiGenericPacketControl1_HdmiGeneric3Send},
     {Fd::HdmiGenericPacketControl0_HdmiGeneric3Cont, Fd::HdmiGenericPacketControl1_HdmiGeneric3Cont},
     {Fd::HdmiGenericPacketControl1_HdmiGeneric3Line, Fd::HdmiGenericPacketControl2_HdmiGeneric3Line}},
    {{Fd::HdmiGenericPacketControl0_HdmiGeneric4Send, Fd::HdmiGenericPacketControl2_HdmiGeneric4Send},
     {Fd::HdmiGenericPacketControl0_HdmiGeneric4Cont, Fd::HdmiGenericPacketControl2_HdmiGeneric4Cont},
     {Fd::HdmiGenericPacketControl2_HdmiGeneric4Line, Fd::HdmiGenericPacketControl3_HdmiGeneric4Line}},
    {{Fd::HdmiGenericPacketControl0_HdmiGeneric5Send, Fd::HdmiGenericPacketControl2_HdmiGeneric5Send},
     {Fd::HdmiGenericPacketControl0_HdmiGeneric5Cont, Fd::HdmiGenericPacketControl2_HdmiGeneric5Cont},
     {Fd::HdmiGenericPacketControl2_HdmiGeneric5Line, Fd::HdmiGenericPacketControl3_HdmiGeneric5Line}},
    {{Fd::HdmiGenericPacketControl0_HdmiGeneric6Send, Fd::HdmiGenericPacketControl3_HdmiGeneric6Send},
     {Fd::HdmiGenericPacketControl0_HdmiGeneric6Cont, Fd::HdmiGenericPacketControl3_HdmiGeneric6Cont},
     {Fd::HdmiGenericPacketControl3_HdmiGeneric6Line, Fd::HdmiGenericPacketControl4_HdmiGeneric6Line}},
};

// The first of the alternatives this version has; false when none.
bool pick(const AmdDisplayRegisterMap& map, const Fd (&alternatives)[2], Fd* out) {
  for (Fd f : alternatives) {
    if (map.has_field(f)) {
      *out = f;
      return true;
    }
  }
  return false;
}

// Four bytes as a little-endian dword.
constexpr uint32_t le32(const uint8_t* b) { return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24; }

// The MSA colour depth code (6:0, 8:1, 10:2, 12:3) and the DP_COMPONENT_DEPTH code (6:0 .. 12:3, 16:4).
bool msa_depth(uint32_t bpc, uint32_t* code) {
  switch (bpc) {
    case 6: *code = 0; return true;
    case 8: *code = 1; return true;
    case 10: *code = 2; return true;
    case 12: *code = 3; return true;
    default: return false;
  }
}
bool component_depth(uint32_t bpc, uint32_t* code) {
  if (bpc == 16) {
    *code = 4;
    return true;
  }
  return msa_depth(bpc, code);
}

}  // namespace

AmdDisplayStatus amd_display_dp_misc(const AmdDisplayDpStreamAttributes& a, uint8_t* misc0, uint8_t* misc1) {
  uint32_t depth = 0;
  if (!msa_depth(a.bpc, &depth)) [[unlikely]] return S::BadArgument;
  uint32_t m0 = depth << 5;
  const bool ycbcr = a.encoding == AmdDisplayDpEncoding::YCbCr422 || a.encoding == AmdDisplayDpEncoding::YCbCr444 ||
                     a.encoding == AmdDisplayDpEncoding::YCbCr420;
  if (ycbcr) {
    if (a.colorimetry != AmdDisplayColorimetry::Bt601 && a.colorimetry != AmdDisplayColorimetry::Bt709) [[unlikely]] return S::BadArgument;
    m0 |= 0x8;                                                   // bit 3: YCbCr
    if (a.colorimetry == AmdDisplayColorimetry::Bt709) m0 |= 0x10;   // bit 4: BT.709
    if (a.encoding == AmdDisplayDpEncoding::YCbCr422) m0 |= 0x2;
    if (a.encoding == AmdDisplayDpEncoding::YCbCr444) m0 |= 0x4;
  } else if (a.colorimetry == AmdDisplayColorimetry::RgbLimitedRange) {
    m0 |= 0x8;                                                   // bit 3: limited range
  } else if (a.colorimetry != AmdDisplayColorimetry::RgbFullRange) [[unlikely]] {
    return S::BadArgument;
  }
  *misc0 = uint8_t(m0);
  *misc1 = a.colorimetry_in_vsc ? 0x40 : 0;                      // bit 6; bit 7 stays 0
  return S::Ok;
}

AmdDisplayStatus amd_display_dp_video_m(uint32_t pixel_clock_khz, uint32_t link_rate_code, uint32_t* m) {
  if (link_rate_code == 0 || pixel_clock_khz == 0) [[unlikely]] return S::BadArgument;
  const uint64_t link_khz = uint64_t(link_rate_code) * 27000;
  const uint64_t value = uint64_t(kAmdDisplayDpVideoN) * pixel_clock_khz / link_khz;
  if (value == 0 || value > 0xFFFFFF) [[unlikely]] return S::BadArgument;
  *m = uint32_t(value);
  return S::Ok;
}

bool amd_display_hdmi_slot(AmdDcnGroup group, AmdDisplayHdmiPacketRole role, uint32_t* slot) {
  using Ro = AmdDisplayHdmiPacketRole;
  if (group == G::None) [[unlikely]] return false;
  if (!amd_dcn_at_least_30(group)) {
    switch (role) {
      case Ro::Avi: *slot = 0; return true;
      case Ro::HfVsif: *slot = 1; return true;
      case Ro::Gamut: *slot = 2; return true;
      case Ro::Vendor: *slot = 3; return true;
      case Ro::Spd: *slot = 4; return true;
      case Ro::HdrStatic: *slot = 5; return true;
      default: return false;
    }
  }
  switch (role) {
    case Ro::Avi: *slot = 0; return true;
    case Ro::Vendor: *slot = 1; return true;
    case Ro::Gamut: *slot = 2; return true;
    case Ro::Spd: *slot = 3; return true;
    case Ro::HdrStatic: *slot = 4; return true;
    case Ro::HfVsif: *slot = 5; return true;
    case Ro::Vtem: *slot = 6; return true;
    default: return false;
  }
}

AmdDisplayStatus amd_display_scdc_configure(II2cBus& ddc, uint32_t tmds_character_khz, bool scramble_below_340) {
  uint8_t offset = 0x01, sink_version = 0;
  II2cBus::Message read[2] = {{kAmdDisplayScdcAddress, false, ByteView(&offset, 1)}, {kAmdDisplayScdcAddress, true, ByteView(&sink_version, 1)}};
  if (!ddc.transfer(ArrayView<II2cBus::Message>(read))) [[unlikely]] return S::Failed;
  if (sink_version == 1) {
    uint8_t source_version[2] = {0x02, 1};
    II2cBus::Message write[1] = {{kAmdDisplayScdcAddress, false, ByteView(source_version, 2)}};
    if (!ddc.transfer(ArrayView<II2cBus::Message>(write))) [[unlikely]] return S::Failed;
  }
  const bool high = tmds_character_khz > kAmdDisplayScramblingThresholdKhz;
  uint8_t config[2] = {0x20, uint8_t(high ? 3 : scramble_below_340 ? 1 : 0)};
  II2cBus::Message write[1] = {{kAmdDisplayScdcAddress, false, ByteView(config, 2)}};
  if (!ddc.transfer(ArrayView<II2cBus::Message>(write))) [[unlikely]] return S::Failed;
  return S::Ok;
}

bool AmdDisplayStreamEncoder::supported() const {
  switch (group_) {
    case G::Dcn1: case G::Dcn2: case G::Dcn30: case G::Dcn31: case G::Dcn32: return true;
    default: return false;
  }
}

AmdDisplayStatus AmdDisplayStreamEncoder::check(uint32_t se) const {
  if (!supported()) [[unlikely]] return S::NotSupported;
  if (!registers_.has(R::DigFeCntl, se) || !registers_.has(R::DpVidStreamCntl, se)) [[unlikely]] return S::MissingRegister;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayStreamEncoder::set_dp_attributes(uint32_t se, const AmdDisplayDpStreamAttributes& a, uint32_t opp_count) {
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  uint8_t misc0 = 0, misc1 = 0;
  uint32_t depth = 0;
  status = amd_display_dp_misc(a, &misc0, &misc1);
  if (status != S::Ok) [[unlikely]] return status;
  if (!component_depth(a.bpc, &depth) || uint32_t(a.encoding) > uint32_t(AmdDisplayDpEncoding::YCbCr420) || opp_count == 0) [[unlikely]]
    return S::BadArgument;
  const AmdDisplayTiming& t = a.timing;
  // The horizontal and vertical start count from the leading edge of sync to the first pixel of the left/top border.
  const uint64_t h_used = uint64_t(t.h_active) + t.h_border_left + t.h_border_right + t.h_front_porch + t.h_sync_width;
  const uint64_t v_used = uint64_t(t.v_active) + t.v_border_top + t.v_border_bottom + t.v_front_porch + t.v_sync_width;
  if (t.h_total == 0 || t.v_total == 0 || h_used > t.h_total || v_used > t.v_total) [[unlikely]] return S::BadArgument;
  const uint32_t h_start = t.h_total - (t.h_active + t.h_border_left + t.h_border_right + t.h_front_porch);
  uint32_t v_start = t.v_total - (t.v_active + t.v_border_top + t.v_border_bottom + t.v_front_porch);
  uint32_t v_total = t.v_total, v_sync = t.v_sync_width, v_height = t.v_active + t.v_border_top + t.v_border_bottom;
  const uint32_t h_width = t.h_active + t.h_border_left + t.h_border_right;
  if (t.interlaced) {
    v_total /= 2;
    v_start /= 2;
    v_sync /= 2;
    v_height /= 2;
  }
  if (!amd_fits(registers_, Fd::DpMsaTimingParam1_DpMsaHtotal, t.h_total) || !amd_fits(registers_, Fd::DpMsaTimingParam1_DpMsaVtotal, v_total) ||
      !amd_fits(registers_, Fd::DpMsaTimingParam3_DpMsaHsyncwidth, t.h_sync_width) || !amd_fits(registers_, Fd::DpMsaTimingParam3_DpMsaVsyncwidth, v_sync)) [[unlikely]]
    return S::BadArgument;

  status = amd_update(registers_, R::DpPixelFormat, se, {{Fd::DpPixelFormat_DpPixelEncoding, uint32_t(a.encoding)}, {Fd::DpPixelFormat_DpComponentDepth, depth}});
  if (status == S::Ok && opp_count > 1 && group_ != G::Dcn1) {
    // DCN 2.0+ ODM: the pixel combine; the field is gone where the stream runs by pixels per cycle instead (DCN 3.1.4, 3.2).
    if (registers_.has_field(Fd::DpPixelFormat_DpPixelCombine)) status = amd_update_field(registers_, Fd::DpPixelFormat_DpPixelCombine, se, 1);
  }
  if (status == S::Ok) status = amd_update_field(registers_, Fd::DpMsaColorimetry_DpMsaMisc0, se, misc0);
  // MISC1 is the low byte of DP_MSA_MISC; MISC2..4 keep their values.
  if (status == S::Ok) status = amd_update_field(registers_, Fd::DpMsaMisc_DpMsaMisc1, se, misc1);
  if (status != S::Ok) [[unlikely]] return status;

  const AmdFieldValue p1[] = {{Fd::DpMsaTimingParam1_DpMsaHtotal, t.h_total}, {Fd::DpMsaTimingParam1_DpMsaVtotal, v_total}};
  const AmdFieldValue p2[] = {{Fd::DpMsaTimingParam2_DpMsaHstart, h_start}, {Fd::DpMsaTimingParam2_DpMsaVstart, v_start}};
  const AmdFieldValue p3[] = {{Fd::DpMsaTimingParam3_DpMsaHsyncwidth, t.h_sync_width}, {Fd::DpMsaTimingParam3_DpMsaHsyncpolarity, t.h_sync_negative ? 1u : 0u},
                              {Fd::DpMsaTimingParam3_DpMsaVsyncwidth, v_sync}, {Fd::DpMsaTimingParam3_DpMsaVsyncpolarity, t.v_sync_negative ? 1u : 0u}};
  const AmdFieldValue p4[] = {{Fd::DpMsaTimingParam4_DpMsaHwidth, h_width}, {Fd::DpMsaTimingParam4_DpMsaVheight, v_height}};
  uint32_t v1 = 0, v2 = 0, v3 = 0, v4 = 0;
  if (!registers_.compose(R::DpMsaTimingParam1, p1, 2, &v1) || !registers_.compose(R::DpMsaTimingParam2, p2, 2, &v2) ||
      !registers_.compose(R::DpMsaTimingParam3, p3, 4, &v3) || !registers_.compose(R::DpMsaTimingParam4, p4, 2, &v4)) [[unlikely]]
    return S::MissingRegister;
  if (!registers_.write(R::DpMsaTimingParam1, se, v1) || !registers_.write(R::DpMsaTimingParam2, se, v2) ||
      !registers_.write(R::DpMsaTimingParam3, se, v3) || !registers_.write(R::DpMsaTimingParam4, se, v4)) [[unlikely]]
    return S::MissingRegister;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayStreamEncoder::set_video_mn(uint32_t se, uint32_t pixel_clock_khz, uint32_t link_rate_code, bool n_mul) {
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  uint32_t m = 0;
  status = amd_display_dp_video_m(pixel_clock_khz, link_rate_code, &m);
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update_field(registers_, Fd::DpVidTiming_DpVidMNGenEn, se, 0);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::DpVidN_DpVidN, se, kAmdDisplayDpVideoN);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::DpVidM_DpVidM, se, m);
  if (status == S::Ok)
    status = amd_update(registers_, R::DpVidTiming, se, {{Fd::DpVidTiming_DpVidMNGenEn, 1}, {Fd::DpVidTiming_DpVidNMul, n_mul ? 1u : 0u}});
  return status;
}

AmdDisplayStatus AmdDisplayStreamEncoder::set_mst_rate(uint32_t se, uint64_t numerator, uint64_t denominator) {
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  if (denominator == 0 || denominator > (uint64_t{1} << 32) || numerator > (uint64_t{1} << 32)) [[unlikely]] return S::BadArgument;
  const uint64_t x = numerator / denominator;
  const uint64_t remainder = numerator % denominator;
  // ceil(remainder / denominator x 2^26) without overflow: remainder and denominator are at most 2^32 here.
  uint64_t y = ((remainder << 26) + denominator - 1) / denominator;
  uint64_t x_out = x;
  if (y == (uint64_t{1} << 26)) {   // a fraction that rounds up to a whole slot
    y = 0;
    ++x_out;
  }
  if (!amd_fits(registers_, Fd::DpMseRateCntl_DpMseRateX, uint32_t(x_out)) || x_out > 0xFFFFFFFFu) [[unlikely]] return S::BadArgument;
  status = amd_update(registers_, R::DpMseRateCntl, se, {{Fd::DpMseRateCntl_DpMseRateX, uint32_t(x_out)}, {Fd::DpMseRateCntl_DpMseRateY, uint32_t(y)}});
  if (status != S::Ok) [[unlikely]] return status;
  return amd_poll(registers_, Fd::DpMseRateUpdate_DpMseRateUpdatePending, se, 0, time_, kMstRateUs, kPollUs);
}

AmdDisplayStatus AmdDisplayStreamEncoder::enable_dig_fifo(uint32_t se) {
  // DCN 3.1.4 and 3.2: the DIG resync FIFO is enabled explicitly after the stream (read start level 7, a reset pulse whose done bit is
  // waited for while the front-end symbol clock runs, then the enable).
  S status = amd_update_field(registers_, Fd::DigFifoCtrl0_DigFifoReadStartLevel, se, kFifoReadStartLevel);
  if (status != S::Ok) [[unlikely]] return status;
  uint32_t symclk_on = 0;
  if (!registers_.read_field(Fd::DigFeCntl_DigSymclkFeOn, se, &symclk_on)) [[unlikely]] return S::MissingRegister;
  constexpr uint32_t kResetSteps[2] = {1, 0};
  for (uint32_t value : kResetSteps) {
    status = amd_update_field(registers_, Fd::DigFifoCtrl0_DigFifoReset, se, value);
    if (status != S::Ok) [[unlikely]] return status;
    if (symclk_on != 0) {
      status = amd_poll(registers_, Fd::DigFifoCtrl0_DigFifoResetDone, se, value, time_, kFifoResetUs, kPollUs);
      if (status != S::Ok) [[unlikely]] return status;
    } else {
      time_.delay_us(kPollUs);
    }
  }
  return amd_update_field(registers_, Fd::DigFifoCtrl0_DigFifoEnable, se, 1);
}

AmdDisplayStatus AmdDisplayStreamEncoder::dp_unblank(uint32_t se, const AmdDisplayDpUnblank& p) {
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  if (p.opp_count == 0) [[unlikely]] return S::BadArgument;
  const bool two_pixel = p.ycbcr420 || p.two_pixels_per_container;
  if (group_ == G::Dcn1) {
    if (p.link_rate_code != 0) {
      status = set_video_mn(se, p.pixel_clock_khz, p.link_rate_code, p.ycbcr420);
      if (status != S::Ok) [[unlikely]] return status;
    }
    status = amd_update_field(registers_, Fd::DigFeCntl_DigStart, se, 1);   // DCN 1.0 leaves it at 1
    if (status == S::Ok) status = amd_update_field(registers_, Fd::DpSteerFifo_DpSteerFifoReset, se, 0);
    if (status != S::Ok) [[unlikely]] return status;
    time_.delay_us(kPrimeUs);
    return amd_update_field(registers_, Fd::DpVidStreamCntl_DpVidStreamEnable, se, 1);
  }

  // DCN 2.0 and later.
  const bool per_cycle_field = registers_.has_field(Fd::DpPixelFormat_DpPixelPerCycleProcessingMode);
  if (p.link_rate_code != 0) {
    const bool n_mul = two_pixel || p.opp_count > 1;
    status = set_video_mn(se, p.pixel_clock_khz, p.link_rate_code, n_mul);
    if (status == S::Ok && per_cycle_field)
      status = amd_update_field(registers_, Fd::DpPixelFormat_DpPixelPerCycleProcessingMode, se, (n_mul || p.two_pixels_per_cycle) ? 1 : 0);
    if (status != S::Ok) [[unlikely]] return status;
  }
  if (registers_.has_field(Fd::DigFifoCtrl0_DigFifoOutputPixelMode)) {
    status = amd_update_field(registers_, Fd::DigFifoCtrl0_DigFifoOutputPixelMode, se, two_pixel ? 1 : 0);
    if (status != S::Ok) [[unlikely]] return status;
  }
  status = amd_update_field(registers_, Fd::DpVidStreamCntl_DpVidStreamEnable, se, 0);
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_poll(registers_, Fd::DpVidStreamCntl_DpVidStreamStatus, se, 0, time_, kUnblankStatusUs, kPollUs);
  if (status != S::Ok) [[unlikely]] return status;
  if (registers_.has_field(Fd::DigFeCntl_DigStart)) {
    // DCN 2.0, 2.1, 3.0.x, 3.1.2/3.1.3, 3.1.5, 3.1.6 (the field is gone from DCN 3.1.4 and 3.2).
    status = amd_update_field(registers_, Fd::DigFeCntl_DigStart, se, 1);
    if (status != S::Ok) [[unlikely]] return status;
    time_.delay_us(kDigStartUs);
    status = amd_update_field(registers_, Fd::DigFeCntl_DigStart, se, 0);
    if (status != S::Ok) [[unlikely]] return status;
  }
  status = amd_update_field(registers_, Fd::DpSteerFifo_DpSteerFifoReset, se, 1);
  if (status != S::Ok) [[unlikely]] return status;
  time_.delay_us(kSteerResetUs);
  status = amd_update_field(registers_, Fd::DpSteerFifo_DpSteerFifoReset, se, 0);
  if (status != S::Ok) [[unlikely]] return status;
  time_.delay_us(kPrimeUs);
  status = amd_update_field(registers_, Fd::DpVidStreamCntl_DpVidStreamEnable, se, 1);
  if (status != S::Ok) [[unlikely]] return status;
  if (registers_.has(R::DigFifoCtrl0, se)) return enable_dig_fifo(se);
  return S::Ok;
}

AmdDisplayStatus AmdDisplayStreamEncoder::dp_blank(uint32_t se) {
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  uint32_t enabled = 0;
  if (!registers_.read_field(Fd::DpVidStreamCntl_DpVidStreamEnable, se, &enabled)) [[unlikely]] return S::MissingRegister;
  if (enabled == 0) return S::Ok;
  status = amd_update_field(registers_, Fd::DpVidStreamCntl_DpVidStreamDisDefer, se, kBlankDeferNextVblank);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::DpVidStreamCntl_DpVidStreamEnable, se, 0);
  if (status == S::Ok) status = amd_poll(registers_, Fd::DpVidStreamCntl_DpVidStreamStatus, se, 0, time_, kBlankStatusUs, kPollUs);
  if (status != S::Ok) [[unlikely]] return status;
  return amd_update_field(registers_, Fd::DpSteerFifo_DpSteerFifoReset, se, 1);
}

AmdDisplayStatus AmdDisplayStreamEncoder::tmds_setup(uint32_t se) {
  S status = amd_update_field(registers_, Fd::DigClockPattern_DigClockPattern, se, kTmdsClockPattern);
  if (status != S::Ok) [[unlikely]] return status;
  // The DCN 3.0 stream encoder (DCN 3.0.x, 3.1.2/3.1.3, 3.1.5, 3.1.6) pulses DIG_START; DCN 3.1.4 and 3.2 have no such field.
  if ((group_ == G::Dcn30 || group_ == G::Dcn31) && registers_.has_field(Fd::DigFeCntl_DigStart)) {
    status = amd_update_field(registers_, Fd::DigFeCntl_DigStart, se, 1);
    if (status != S::Ok) [[unlikely]] return status;
    time_.delay_us(kDigStartUs);
    status = amd_update_field(registers_, Fd::DigFeCntl_DigStart, se, 0);
    if (status != S::Ok) [[unlikely]] return status;
    time_.delay_us(kDigStartUs);
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayStreamEncoder::dvi_setup(uint32_t se) {
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  status = tmds_setup(se);
  if (status != S::Ok) [[unlikely]] return status;
  return amd_update(registers_, R::DigFeCntl, se, {{Fd::DigFeCntl_TmdsPixelEncoding, 0}, {Fd::DigFeCntl_TmdsColorFormat, 0}});
}

AmdDisplayStatus AmdDisplayStreamEncoder::hdmi_setup(uint32_t se, const AmdDisplayHdmiAttributes& a) {
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  uint32_t depth = 0;
  switch (a.bpc) {
    case 8: depth = 0; break;
    case 10: depth = 1; break;
    case 12: depth = 2; break;
    case 16: depth = 3; break;
    default: return S::BadArgument;
  }
  if (uint32_t(a.encoding) > uint32_t(AmdDisplayPixelEncoding::YCbCr420)) [[unlikely]] return S::BadArgument;
  const bool ycbcr422 = a.encoding == AmdDisplayPixelEncoding::YCbCr422;
  // 24 bpp is not deep colour; 4:2:2 carries 10 and 12 bits in the 24-bit container without it.
  const uint32_t deep = (a.bpc > 8 && !ycbcr422) ? 1 : 0;
  const bool high = a.tmds_character_khz > kAmdDisplayScramblingThresholdKhz;
  const uint32_t scramble = (high || a.scramble_below_340) ? 1 : 0;
  const uint32_t clock_rate = high ? 1 : 0;

  status = tmds_setup(se);
  if (status == S::Ok)
    status = amd_update(registers_, R::DigFeCntl, se, {{Fd::DigFeCntl_TmdsPixelEncoding, ycbcr422 ? 1u : 0u}, {Fd::DigFeCntl_TmdsColorFormat, 0}});
  if (status == S::Ok)
    status = amd_update(registers_, R::HdmiControl, se,
                        {{Fd::HdmiControl_HdmiPacketGenVersion, 1}, {Fd::HdmiControl_HdmiKeepoutMode, 1},
                         {Fd::HdmiControl_HdmiNoExtraNullPacketFilled, 1}, {Fd::HdmiControl_HdmiDeepColorEnable, deep}});
  if (status == S::Ok)
    status = amd_update(registers_, R::HdmiControl, se,
                        {{Fd::HdmiControl_HdmiDeepColorDepth, depth}, {Fd::HdmiControl_HdmiDataScrambleEn, scramble},
                         {Fd::HdmiControl_HdmiClockChannelRate, clock_rate}});
  if (status == S::Ok)
    status = amd_update(registers_, R::HdmiVbiPacketControl, se,
                        {{Fd::HdmiVbiPacketControl_HdmiGcCont, 1}, {Fd::HdmiVbiPacketControl_HdmiGcSend, 1}, {Fd::HdmiVbiPacketControl_HdmiNullSend, 1}});
  // HDMI_ACP_SEND exists on DIG0 only in some versions' companions: cleared where it is.
  if (status == S::Ok && registers_.has_field(Fd::HdmiVbiPacketControl_HdmiAcpSend))
    status = amd_update_field(registers_, Fd::HdmiVbiPacketControl_HdmiAcpSend, se, 0);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiInfoframeControl0_HdmiAudioInfoSend, se, 1);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiInfoframeControl1_HdmiAudioInfoLine, se, kPacketLine);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::HdmiGc_HdmiGcAvmute, se, 0);
  return status;
}

AmdDisplayStatus AmdDisplayStreamEncoder::set_av_mute(uint32_t se, bool mute) {
  const S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  return amd_update_field(registers_, Fd::HdmiGc_HdmiGcAvmute, se, mute ? 1 : 0);
}

AmdDisplayStatus AmdDisplayStreamEncoder::write_generic_packet(uint32_t se, uint32_t slot, const AmdDisplayInfoPacket& packet, bool immediate) {
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  if (!uses_vpg()) {
    if (slot >= kAfmtSlots) [[unlikely]] return S::BadArgument;
    // The AFMT clock must run before its packet memory is written.
    status = amd_update_field(registers_, Fd::AfmtCntl_AfmtAudioClockEn, se, 1);
    if (status == S::Ok) status = amd_poll(registers_, Fd::AfmtVbiPacketControl_AfmtGenericConflict, se, 0, time_, kConflictUs, kPollUs);
    if (status == S::Ok) status = amd_update_field(registers_, Fd::AfmtVbiPacketControl_AfmtGenericConflictClr, se, 1);
    if (status == S::Ok) status = amd_update_field(registers_, Fd::AfmtVbiPacketControl_AfmtGenericIndex, se, slot);
    if (status != S::Ok) [[unlikely]] return status;
    if (!registers_.write(R::AfmtGenericHdr, se, le32(packet.header))) [[unlikely]] return S::MissingRegister;
    for (uint32_t k = 0; k < 8; ++k) {
      if (!registers_.write(kAfmtGeneric[k], se, le32(packet.payload + 4 * k))) [[unlikely]] return S::MissingRegister;
    }
    return amd_update_field(registers_, immediate ? kAfmtImmediate[slot] : kAfmtFrame[slot], se, 1);
  }
  return amd_display_vpg_write_packet(registers_, time_, se, slot, packet, immediate);
}

AmdDisplayStatus amd_display_vpg_write_packet(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, uint32_t vpg, uint32_t slot,
                                              const AmdDisplayInfoPacket& packet, bool immediate) {
  if (slot >= kVpgSlots) [[unlikely]] return S::BadArgument;
  if (!registers.has(R::VpgGenericPacketData, vpg)) [[unlikely]] return S::MissingRegister;
  S status = amd_poll(registers, Fd::VpgGenericStatus_VpgGenericConflictOccured, vpg, 0, time, kConflictUs, kPollUs);
  if (status == S::Ok) status = amd_update_field(registers, Fd::VpgGenericStatus_VpgGenericConflictClr, vpg, 1);
  if (status == S::Ok) status = amd_update_field(registers, Fd::VpgGenericPacketAccessCtrl_VpgGenericDataIndex, vpg, slot * kVpgSlotDwords);
  if (status != S::Ok) [[unlikely]] return status;
  // The data register advances through the slot's nine dwords: the header, then the payload.
  if (!registers.write(R::VpgGenericPacketData, vpg, le32(packet.header))) [[unlikely]] return S::MissingRegister;
  for (uint32_t k = 0; k < 8; ++k) {
    if (!registers.write(R::VpgGenericPacketData, vpg, le32(packet.payload + 4 * k))) [[unlikely]] return S::MissingRegister;
  }
  return amd_update_field(registers, immediate ? kVpgImmediate[slot] : kVpgFrame[slot], vpg, 1);
}

AmdDisplayStatus AmdDisplayStreamEncoder::hdmi_slot_control(uint32_t se, uint32_t slot, bool send) {
  if (slot >= kHdmiSlots) [[unlikely]] return S::BadArgument;
  Fd send_field{}, cont_field{}, line_field{};
  if (!pick(registers_, kHdmiSlotFields[slot].send, &send_field) || !pick(registers_, kHdmiSlotFields[slot].cont, &cont_field) ||
      !pick(registers_, kHdmiSlotFields[slot].line, &line_field)) [[unlikely]]
    return S::MissingRegister;
  const uint32_t on = send ? 1 : 0;
  S status = S::Ok;
  if (kAmdDisplayFieldRegister[uint32_t(send_field)] == kAmdDisplayFieldRegister[uint32_t(line_field)]) {
    status = amd_update(registers_, kAmdDisplayFieldRegister[uint32_t(send_field)], se,
                        {{cont_field, on}, {send_field, on}, {line_field, send ? kPacketLine : 0u}});
  } else {
    status = amd_update_field(registers_, line_field, se, send ? kPacketLine : 0u);
    if (status == S::Ok) status = amd_update(registers_, kAmdDisplayFieldRegister[uint32_t(send_field)], se, {{cont_field, on}, {send_field, on}});
  }
  return status;
}

AmdDisplayStatus AmdDisplayStreamEncoder::set_hdmi_packets(uint32_t se, const AmdDisplayHdmiPackets& packets, bool immediate) {
  using Ro = AmdDisplayHdmiPacketRole;
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  struct Entry {
    Ro role;
    const AmdDisplayInfoPacket* packet;
  };
  const Entry entries[] = {{Ro::Avi, &packets.avi},       {Ro::Vendor, &packets.vendor},   {Ro::Gamut, &packets.gamut}, {Ro::Spd, &packets.spd},
                           {Ro::HdrStatic, &packets.hdr_static}, {Ro::HfVsif, &packets.hf_vsif}, {Ro::Vtem, &packets.vtem}};
  // Refuse before touching the hardware: a valid packet without a slot on this generation.
  for (const Entry& e : entries) {
    uint32_t slot = 0;
    if (e.packet->valid && !amd_display_hdmi_slot(group_, e.role, &slot)) [[unlikely]] return S::BadArgument;
  }
  for (const Entry& e : entries) {
    uint32_t slot = 0;
    if (!amd_display_hdmi_slot(group_, e.role, &slot)) continue;   // no slot here (VTEM before DCN 3.0), and not valid (checked above)
    if (e.packet->valid) {
      status = write_generic_packet(se, slot, *e.packet, immediate);
      if (status != S::Ok) [[unlikely]] return status;
    }
    status = hdmi_slot_control(se, slot, e.packet->valid);
    if (status != S::Ok) [[unlikely]] return status;
  }
  return amd_update_field(registers_, Fd::HdmiDbControl_HdmiDbDisable, se, 1);
}

AmdDisplayStatus AmdDisplayStreamEncoder::set_dp_packets(uint32_t se, const AmdDisplayDpPackets& packets, bool immediate) {
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  struct Entry {
    uint32_t slot;
    const AmdDisplayInfoPacket* packet;
    Fd enable;
  };
  const Entry entries[] = {{0, &packets.vsc, Fd::DpSecCntl_DpSecGsp0Enable},
                           {2, &packets.spd, Fd::DpSecCntl_DpSecGsp2Enable},
                           {3, &packets.hdr_static, Fd::DpSecCntl_DpSecGsp3Enable},
                           {5, &packets.adaptive_sync, Fd::DpSecCntl_DpSecGsp5Enable}};
  for (const Entry& e : entries) {
    if (e.slot == 3 && packets.firmware_owns_hdr) continue;
    if (e.packet->valid) {
      status = write_generic_packet(se, e.slot, *e.packet, immediate);
      if (status != S::Ok) [[unlikely]] return status;
    }
  }
  uint32_t sec = 0;
  if (!registers_.read(R::DpSecCntl, se, &sec)) [[unlikely]] return S::MissingRegister;
  for (const Entry& e : entries) {
    if (e.slot == 3 && packets.firmware_owns_hdr) continue;
    const driver::RegisterField place = registers_.field(e.enable);
    if (place.bits == 0) [[unlikely]] return S::MissingRegister;
    sec = (sec & ~place.mask()) | place.place(e.packet->valid ? 1 : 0);
  }
  if (!registers_.write(R::DpSecCntl, se, sec)) [[unlikely]] return S::MissingRegister;
  // The master enable once anything in the register (packets or audio) is on; it is never cleared here, audio shares it.
  if (sec != 0) return amd_update_field(registers_, Fd::DpSecCntl_DpSecStreamEnable, se, 1);
  return S::Ok;
}

AmdDisplayStatus AmdDisplayStreamEncoder::set_dp_pps(uint32_t se, ConstByteView pps, bool immediate) {
  S status = check(se);
  if (status != S::Ok) [[unlikely]] return status;
  if (!amd_dcn_at_least_30(group_) || !registers_.has_field(Fd::DpSecCntl2_DpSecGsp11Pps)) [[unlikely]] return S::NotSupported;
  if (pps.size() == 0) {
    status = amd_update_field(registers_, Fd::DpGsp11Cntl_DpSecGsp11Enable, se, 0);
    if (status == S::Ok) status = amd_update_field(registers_, Fd::DpSecCntl2_DpSecGsp11Pps, se, 0);
    return status;
  }
  if (pps.size() != kPpsBytes) [[unlikely]] return S::BadArgument;
  status = amd_update_field(registers_, Fd::DpSecCntl2_DpSecGsp11Pps, se, 1);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::AfmtCntl_AfmtAudioClockEn, se, 1);
  if (status != S::Ok) [[unlikely]] return status;
  AmdDisplayInfoPacket packet;
  packet.valid = true;
  packet.header[0] = 0;
  packet.header[1] = 0x10;   // the PPS SDP type
  packet.header[2] = 127;
  packet.header[3] = 0;
  for (uint32_t part = 0; part < kPpsSlots; ++part) {
    if (!ByteView(packet.payload, 32).copy_from(pps.subview(part * 32, 32))) [[unlikely]] return S::BadArgument;
    status = write_generic_packet(se, kPpsFirstSlot + part, packet, immediate);
    if (status != S::Ok) [[unlikely]] return status;
  }
  status = amd_update_field(registers_, Fd::DpGsp11Cntl_DpSecGsp11LineNum, se, kPacketLine);
  if (status == S::Ok)
    status = amd_update(registers_, R::DpMsaVbidMisc, se, {{Fd::DpMsaVbidMisc_DpVbid6LineReference, 0}, {Fd::DpMsaVbidMisc_DpVbid6LineNum, kVbid6Line}});
  if (status == S::Ok) status = amd_update_field(registers_, Fd::DpGsp11Cntl_DpSecGsp11Enable, se, 1);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::DpSecCntl_DpSecStreamEnable, se, 1);
  return status;
}

}  // namespace hardware::amd_display
