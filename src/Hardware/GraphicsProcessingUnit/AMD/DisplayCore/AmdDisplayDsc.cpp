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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDsc.hpp"

namespace hardware::amd_display {

namespace {

using S = AmdDisplayStatus;
using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using V = AmdDisplayVersion;

constexpr uint32_t kMaxSliceWidth = 5184;
constexpr uint32_t kMaxSliceWidthDcn60 = 5760;
constexpr uint32_t kBppX16Min = 96, kBppX16Max = 0x3FF;
constexpr uint64_t kForwardPollUs = 2, kForwardTimeoutUs = 2 * 50000;
constexpr uint32_t kThreshShift = 6;

// The 15 RC ranges: register, min/max/offset fields of each (range 0 shares DSCC_PPS_CONFIG15 with the last two thresholds).
struct RangeFields {
  R reg;
  Fd min_qp, max_qp, bpg_offset;
};
constexpr RangeFields kRanges[15] = {
    {R::DsccPpsConfig15, Fd::DsccPpsConfig15_RangeMinQp0, Fd::DsccPpsConfig15_RangeMaxQp0, Fd::DsccPpsConfig15_RangeBpgOffset0},
    {R::DsccPpsConfig16, Fd::DsccPpsConfig16_RangeMinQp1, Fd::DsccPpsConfig16_RangeMaxQp1, Fd::DsccPpsConfig16_RangeBpgOffset1},
    {R::DsccPpsConfig16, Fd::DsccPpsConfig16_RangeMinQp2, Fd::DsccPpsConfig16_RangeMaxQp2, Fd::DsccPpsConfig16_RangeBpgOffset2},
    {R::DsccPpsConfig17, Fd::DsccPpsConfig17_RangeMinQp3, Fd::DsccPpsConfig17_RangeMaxQp3, Fd::DsccPpsConfig17_RangeBpgOffset3},
    {R::DsccPpsConfig17, Fd::DsccPpsConfig17_RangeMinQp4, Fd::DsccPpsConfig17_RangeMaxQp4, Fd::DsccPpsConfig17_RangeBpgOffset4},
    {R::DsccPpsConfig18, Fd::DsccPpsConfig18_RangeMinQp5, Fd::DsccPpsConfig18_RangeMaxQp5, Fd::DsccPpsConfig18_RangeBpgOffset5},
    {R::DsccPpsConfig18, Fd::DsccPpsConfig18_RangeMinQp6, Fd::DsccPpsConfig18_RangeMaxQp6, Fd::DsccPpsConfig18_RangeBpgOffset6},
    {R::DsccPpsConfig19, Fd::DsccPpsConfig19_RangeMinQp7, Fd::DsccPpsConfig19_RangeMaxQp7, Fd::DsccPpsConfig19_RangeBpgOffset7},
    {R::DsccPpsConfig19, Fd::DsccPpsConfig19_RangeMinQp8, Fd::DsccPpsConfig19_RangeMaxQp8, Fd::DsccPpsConfig19_RangeBpgOffset8},
    {R::DsccPpsConfig20, Fd::DsccPpsConfig20_RangeMinQp9, Fd::DsccPpsConfig20_RangeMaxQp9, Fd::DsccPpsConfig20_RangeBpgOffset9},
    {R::DsccPpsConfig20, Fd::DsccPpsConfig20_RangeMinQp10, Fd::DsccPpsConfig20_RangeMaxQp10, Fd::DsccPpsConfig20_RangeBpgOffset10},
    {R::DsccPpsConfig21, Fd::DsccPpsConfig21_RangeMinQp11, Fd::DsccPpsConfig21_RangeMaxQp11, Fd::DsccPpsConfig21_RangeBpgOffset11},
    {R::DsccPpsConfig21, Fd::DsccPpsConfig21_RangeMinQp12, Fd::DsccPpsConfig21_RangeMaxQp12, Fd::DsccPpsConfig21_RangeBpgOffset12},
    {R::DsccPpsConfig22, Fd::DsccPpsConfig22_RangeMinQp13, Fd::DsccPpsConfig22_RangeMaxQp13, Fd::DsccPpsConfig22_RangeBpgOffset13},
    {R::DsccPpsConfig22, Fd::DsccPpsConfig22_RangeMinQp14, Fd::DsccPpsConfig22_RangeMaxQp14, Fd::DsccPpsConfig22_RangeBpgOffset14},
};
// The 14 buffer thresholds, four per register from DSCC_PPS_CONFIG12.
struct ThreshField {
  R reg;
  Fd field;
};
constexpr ThreshField kThresh[14] = {
    {R::DsccPpsConfig12, Fd::DsccPpsConfig12_RcBufThresh0},  {R::DsccPpsConfig12, Fd::DsccPpsConfig12_RcBufThresh1},
    {R::DsccPpsConfig12, Fd::DsccPpsConfig12_RcBufThresh2},  {R::DsccPpsConfig12, Fd::DsccPpsConfig12_RcBufThresh3},
    {R::DsccPpsConfig13, Fd::DsccPpsConfig13_RcBufThresh4},  {R::DsccPpsConfig13, Fd::DsccPpsConfig13_RcBufThresh5},
    {R::DsccPpsConfig13, Fd::DsccPpsConfig13_RcBufThresh6},  {R::DsccPpsConfig13, Fd::DsccPpsConfig13_RcBufThresh7},
    {R::DsccPpsConfig14, Fd::DsccPpsConfig14_RcBufThresh8},  {R::DsccPpsConfig14, Fd::DsccPpsConfig14_RcBufThresh9},
    {R::DsccPpsConfig14, Fd::DsccPpsConfig14_RcBufThresh10}, {R::DsccPpsConfig14, Fd::DsccPpsConfig14_RcBufThresh11},
    {R::DsccPpsConfig15, Fd::DsccPpsConfig15_RcBufThresh12}, {R::DsccPpsConfig15, Fd::DsccPpsConfig15_RcBufThresh13},
};
// DSCC_PPS_CONFIG12..22 in order: the registers the threshold and range fields above are gathered into.
constexpr R kRcRegisters[] = {R::DsccPpsConfig12, R::DsccPpsConfig13, R::DsccPpsConfig14, R::DsccPpsConfig15, R::DsccPpsConfig16,
                              R::DsccPpsConfig17, R::DsccPpsConfig18, R::DsccPpsConfig19, R::DsccPpsConfig20, R::DsccPpsConfig21,
                              R::DsccPpsConfig22};
constexpr uint32_t kMaxFieldsPerRegister = 8;

// One register's worth of field values, filled from the tables above.
struct FieldList {
  AmdFieldValue values[kMaxFieldsPerRegister];
  uint32_t count = 0;
  bool add(Fd field, uint32_t value) {
    if (count >= kMaxFieldsPerRegister) [[unlikely]] return false;
    values[count++] = AmdFieldValue{field, value};
    return true;
  }
};

bool depth_ok(uint8_t minor, uint8_t depth) {
  if (minor == 1) return depth >= 8 && depth <= 13;
  return (depth >= 8 && depth <= 15) || depth == 0;
}

}  // namespace

AmdDisplayStatus amd_display_dsc_derive(AmdDisplayVersion version, const AmdDscStream& stream, AmdDscDerived* out) {
  *out = AmdDscDerived{};
  const AmdDcnGroup group = amd_dcn_group(version);
  if (group == AmdDcnGroup::None || group == AmdDcnGroup::Dcn1) [[unlikely]] return S::NotSupported;
  if (stream.slices_h == 0 || stream.slices_v == 0 || stream.width == 0 || stream.height == 0) [[unlikely]] return S::BadArgument;
  if (stream.version_minor != 1 && stream.version_minor != 2) [[unlikely]] return S::BadArgument;
  if (!depth_ok(stream.version_minor, stream.line_buffer_depth)) [[unlikely]] return S::BadArgument;
  if (stream.bits_per_pixel_x16 < kBppX16Min || stream.bits_per_pixel_x16 > kBppX16Max) [[unlikely]] return S::BadArgument;
  if (stream.bits_per_component != 8 && stream.bits_per_component != 10 && stream.bits_per_component != 12) [[unlikely]] return S::BadArgument;
  if (uint32_t(stream.format) > uint32_t(AmdDscPixelFormat::Native420)) [[unlikely]] return S::BadArgument;
  if (stream.padding > 0xFFFF || stream.width > 0xFFFF || stream.height > 0xFFFF) [[unlikely]] return S::BadArgument;
  const uint32_t slice_height = stream.height / stream.slices_v;
  if (slice_height * stream.slices_v != stream.height) [[unlikely]] return S::BadArgument;
  const uint32_t slice_width = (stream.width + stream.padding + stream.slices_h - 1) / stream.slices_h;
  const uint32_t max_width = group == AmdDcnGroup::Dcn60 ? kMaxSliceWidthDcn60 : kMaxSliceWidth;
  if (slice_width > max_width) [[unlikely]] return S::BadArgument;
  const bool native = stream.format == AmdDscPixelFormat::Native422 || stream.format == AmdDscPixelFormat::Native420;
  out->slice_width = slice_width;
  out->slice_height = slice_height;
  out->bits_per_pixel_field = native ? uint32_t(stream.bits_per_pixel_x16) << 1 : stream.bits_per_pixel_x16;
  out->ich_reset_at_end_of_line = (stream.odm || stream.slices_h > 1) ? 0xF : 0;
  out->alternate_ich = stream.version_minor == 2;
  out->convert_rgb = stream.format == AmdDscPixelFormat::Rgb;
  out->simple_422 = stream.format == AmdDscPixelFormat::Simple422;
  out->native_422 = stream.format == AmdDscPixelFormat::Native422;
  out->native_420 = stream.format == AmdDscPixelFormat::Native420;
  return S::Ok;
}

bool AmdDisplayDsc::fits_all(const AmdFieldValue* fields, uint32_t count) const {
  for (uint32_t i = 0; i < count; ++i) {
    if (!amd_fits(registers_, fields[i].field, fields[i].value)) [[unlikely]] return false;
  }
  return true;
}

AmdDisplayStatus AmdDisplayDsc::write_fields(AmdDisplayReg reg, uint32_t instance, const AmdFieldValue* fields, uint32_t count) {
  uint32_t value = 0;
  if (!registers_.compose(reg, fields, count, &value) || !registers_.write(reg, instance, value)) [[unlikely]] return S::MissingRegister;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayDsc::enable(uint32_t dsc, uint32_t opp, const AmdDscStream& stream, const AmdDscRateControl& rc) {
  AmdDscDerived d;
  S status = amd_display_dsc_derive(version_, stream, &d);
  if (status != S::Ok) [[unlikely]] return status;
  if (!registers_.has(R::DsccConfig0, dsc) || !registers_.has(R::DsccPpsConfig22, dsc) || !registers_.has(R::DscTopControl, dsc) ||
      !registers_.has(R::DscrmDscForwardConfig, dsc)) [[unlikely]]
    return S::MissingRegister;
  for (const uint16_t thresh : rc.buf_thresh) {
    if ((thresh & ((1u << kThreshShift) - 1)) != 0) [[unlikely]] return S::BadArgument;   // the register keeps bits [13:6] only
  }
  for (const AmdDscRateControl::Range& range : rc.ranges) {
    if (range.bpg_offset < -32 || range.bpg_offset > 31) [[unlikely]] return S::BadArgument;
  }

  // ICH reset: 0xF, or the field's ones where it is narrower (DCN 6.0 has one bit).
  const driver::RegisterField ich_field = registers_.field(Fd::DsccConfig0_IchResetAtEndOfLine);
  const uint32_t ich = d.ich_reset_at_end_of_line == 0 ? 0 : (ich_field.bits >= 4 ? 0xF : ich_field.mask() >> ich_field.shift);
  const AmdFieldValue config0[] = {{Fd::DsccConfig0_IchResetAtEndOfLine, ich},
                                   {Fd::DsccConfig0_NumberOfSlicesPerLine, uint32_t(stream.slices_h) - 1},
                                   {Fd::DsccConfig0_AlternateIchEncodingEn, d.alternate_ich ? 1u : 0u},
                                   {Fd::DsccConfig0_NumberOfSlicesInVerticalDirection, uint32_t(stream.slices_v) - 1}};
  const AmdFieldValue config1[] = {{Fd::DsccConfig1_DsccRateControlBufferModelSize, rc.rc_model_size}};
  const AmdFieldValue pps0[] = {{Fd::DsccPpsConfig0_DscVersionMinor, stream.version_minor}, {Fd::DsccPpsConfig0_DscVersionMajor, 1},
                                {Fd::DsccPpsConfig0_PpsIdentifier, stream.pps_identifier}, {Fd::DsccPpsConfig0_LinebufDepth, stream.line_buffer_depth},
                                {Fd::DsccPpsConfig0_BitsPerComponent, stream.bits_per_component}};
  const AmdFieldValue pps1[] = {{Fd::DsccPpsConfig1_BitsPerPixel, d.bits_per_pixel_field}, {Fd::DsccPpsConfig1_VbrEnable, rc.vbr_enable ? 1u : 0u},
                                {Fd::DsccPpsConfig1_Simple422, d.simple_422 ? 1u : 0u},     {Fd::DsccPpsConfig1_ConvertRgb, d.convert_rgb ? 1u : 0u},
                                {Fd::DsccPpsConfig1_BlockPredEnable, stream.block_prediction ? 1u : 0u},
                                {Fd::DsccPpsConfig1_Native422, d.native_422 ? 1u : 0u},     {Fd::DsccPpsConfig1_Native420, d.native_420 ? 1u : 0u},
                                {Fd::DsccPpsConfig1_ChunkSize, rc.chunk_size}};
  const AmdFieldValue pps2[] = {{Fd::DsccPpsConfig2_PicWidth, stream.width}, {Fd::DsccPpsConfig2_PicHeight, stream.height}};
  const AmdFieldValue pps3[] = {{Fd::DsccPpsConfig3_SliceWidth, d.slice_width}, {Fd::DsccPpsConfig3_SliceHeight, d.slice_height}};
  const AmdFieldValue pps4[] = {{Fd::DsccPpsConfig4_InitialXmitDelay, rc.initial_xmit_delay}, {Fd::DsccPpsConfig4_InitialDecDelay, rc.initial_dec_delay}};
  const AmdFieldValue pps5[] = {{Fd::DsccPpsConfig5_InitialScaleValue, rc.initial_scale_value},
                                {Fd::DsccPpsConfig5_ScaleIncrementInterval, rc.scale_increment_interval}};
  const AmdFieldValue pps6[] = {{Fd::DsccPpsConfig6_ScaleDecrementInterval, rc.scale_decrement_interval},
                                {Fd::DsccPpsConfig6_FirstLineBpgOffset, rc.first_line_bpg_offset},
                                {Fd::DsccPpsConfig6_SecondLineBpgOffset, rc.second_line_bpg_offset}};
  const AmdFieldValue pps7[] = {{Fd::DsccPpsConfig7_NflBpgOffset, rc.nfl_bpg_offset}, {Fd::DsccPpsConfig7_SliceBpgOffset, rc.slice_bpg_offset}};
  const AmdFieldValue pps8[] = {{Fd::DsccPpsConfig8_NslBpgOffset, rc.nsl_bpg_offset}, {Fd::DsccPpsConfig8_SecondLineOffsetAdj, rc.second_line_offset_adj}};
  const AmdFieldValue pps9[] = {{Fd::DsccPpsConfig9_InitialOffset, rc.initial_offset}, {Fd::DsccPpsConfig9_FinalOffset, rc.final_offset}};
  const AmdFieldValue pps10[] = {{Fd::DsccPpsConfig10_FlatnessMinQp, rc.flatness_min_qp}, {Fd::DsccPpsConfig10_FlatnessMaxQp, rc.flatness_max_qp},
                                 {Fd::DsccPpsConfig10_RcModelSize, rc.rc_model_size}};
  const AmdFieldValue pps11[] = {{Fd::DsccPpsConfig11_RcEdgeFactor, rc.rc_edge_factor}, {Fd::DsccPpsConfig11_RcQuantIncrLimit0, rc.quant_incr_limit0},
                                 {Fd::DsccPpsConfig11_RcQuantIncrLimit1, rc.quant_incr_limit1}, {Fd::DsccPpsConfig11_RcTgtOffsetLo, rc.tgt_offset_lo},
                                 {Fd::DsccPpsConfig11_RcTgtOffsetHi, rc.tgt_offset_hi}};
  // DSCC_PPS_CONFIG12..22: gather the thresholds (>> 6) and ranges (offset as 6-bit two's complement) per register.
  FieldList rc_lists[sizeof(kRcRegisters) / sizeof(kRcRegisters[0])];
  auto list_of = [&](R reg) -> FieldList* {
    for (uint32_t i = 0; i < sizeof(kRcRegisters) / sizeof(kRcRegisters[0]); ++i) {
      if (kRcRegisters[i] == reg) return &rc_lists[i];
    }
    return nullptr;
  };
  for (uint32_t i = 0; i < 14; ++i) {
    FieldList* list = list_of(kThresh[i].reg);
    if (list == nullptr || !list->add(kThresh[i].field, uint32_t(rc.buf_thresh[i]) >> kThreshShift)) [[unlikely]] return S::BadArgument;
  }
  for (uint32_t i = 0; i < 15; ++i) {
    FieldList* list = list_of(kRanges[i].reg);
    const AmdDscRateControl::Range& range = rc.ranges[i];
    if (list == nullptr || !list->add(kRanges[i].min_qp, range.min_qp) || !list->add(kRanges[i].max_qp, range.max_qp) ||
        !list->add(kRanges[i].bpg_offset, uint32_t(uint8_t(range.bpg_offset)) & 0x3F)) [[unlikely]]
      return S::BadArgument;
  }
  const AmdFieldValue cif0[] = {{Fd::DsccifConfig0_InputPixelFormat, uint32_t(stream.format)}, {Fd::DsccifConfig0_BitsPerComponent, stream.bits_per_component}};
  const AmdFieldValue cif1[] = {{Fd::DsccifConfig1_PicWidth, stream.width}, {Fd::DsccifConfig1_PicHeight, stream.height}};
  const bool has_cif = registers_.has(R::DsccifConfig0, dsc);   // DCN 6.0's companion has no DSCCIF block

  struct Block {
    R reg;
    const AmdFieldValue* fields;
    uint32_t count;
  };
#define AMD_DSC_BLOCK(reg, array) Block{reg, array, sizeof(array) / sizeof(array[0])}
  const Block blocks[] = {AMD_DSC_BLOCK(R::DsccConfig0, config0), AMD_DSC_BLOCK(R::DsccConfig1, config1), AMD_DSC_BLOCK(R::DsccPpsConfig0, pps0),
                          AMD_DSC_BLOCK(R::DsccPpsConfig1, pps1),   AMD_DSC_BLOCK(R::DsccPpsConfig2, pps2),   AMD_DSC_BLOCK(R::DsccPpsConfig3, pps3),
                          AMD_DSC_BLOCK(R::DsccPpsConfig4, pps4),   AMD_DSC_BLOCK(R::DsccPpsConfig5, pps5),   AMD_DSC_BLOCK(R::DsccPpsConfig6, pps6),
                          AMD_DSC_BLOCK(R::DsccPpsConfig7, pps7),   AMD_DSC_BLOCK(R::DsccPpsConfig8, pps8),   AMD_DSC_BLOCK(R::DsccPpsConfig9, pps9),
                          AMD_DSC_BLOCK(R::DsccPpsConfig10, pps10), AMD_DSC_BLOCK(R::DsccPpsConfig11, pps11)};
#undef AMD_DSC_BLOCK
  // Check every value against its field before the first write, so that a refused stream leaves the DSC as it was.
  for (const Block& block : blocks) {
    if (!fits_all(block.fields, block.count)) [[unlikely]] return S::BadArgument;
  }
  for (const FieldList& list : rc_lists) {
    if (!fits_all(list.values, list.count)) [[unlikely]] return S::BadArgument;
  }
  if (has_cif && (!fits_all(cif0, 2) || !fits_all(cif1, 2))) [[unlikely]] return S::BadArgument;
  if (!amd_fits(registers_, Fd::DscrmDscForwardConfig_DscrmDscOppPipeSource, opp)) [[unlikely]] return S::BadArgument;

  for (const Block& block : blocks) {
    if ((status = write_fields(block.reg, dsc, block.fields, block.count)) != S::Ok) [[unlikely]] return status;
  }
  for (uint32_t i = 0; i < sizeof(kRcRegisters) / sizeof(kRcRegisters[0]); ++i) {
    if ((status = write_fields(kRcRegisters[i], dsc, rc_lists[i].values, rc_lists[i].count)) != S::Ok) [[unlikely]] return status;
  }
  if (has_cif) {
    if ((status = amd_update(registers_, R::DsccifConfig0, dsc, cif0)) != S::Ok) [[unlikely]] return status;
    if ((status = write_fields(R::DsccifConfig1, dsc, cif1, 2)) != S::Ok) [[unlikely]] return status;
  }
  if ((status = amd_update_field(registers_, Fd::DscTopControl_DscClockEn, dsc, 1)) != S::Ok) [[unlikely]] return status;
  // DSCRM is per DSC instance; OPP_PIPE_SOURCE names the OPP whose output it takes.
  return amd_update(registers_, R::DscrmDscForwardConfig, dsc,
                    {{Fd::DscrmDscForwardConfig_DscrmDscForwardEn, 1}, {Fd::DscrmDscForwardConfig_DscrmDscOppPipeSource, opp}});
}

AmdDisplayStatus AmdDisplayDsc::disable(uint32_t dsc) {
  if (amd_dcn_group(version_) == AmdDcnGroup::None || amd_dcn_group(version_) == AmdDcnGroup::Dcn1) [[unlikely]] return S::NotSupported;
  S status = amd_update_field(registers_, Fd::DscrmDscForwardConfig_DscrmDscForwardEn, dsc, 0);
  if (status != S::Ok) [[unlikely]] return status;
  if (registers_.has_field(Fd::DscrmDscForwardConfig_DscrmDscDoubleBufferRegUpdatePending)) {
    status = amd_poll(registers_, Fd::DscrmDscForwardConfig_DscrmDscDoubleBufferRegUpdatePending, dsc, 0, time_, kForwardTimeoutUs, kForwardPollUs);
    if (status != S::Ok) [[unlikely]] return status;
  }
  return amd_update_field(registers_, Fd::DscTopControl_DscClockEn, dsc, 0);
}

AmdDisplayStatus AmdDisplayDsc::forwarding(uint32_t dsc, bool* enabled) {
  *enabled = false;
  const Fd field = registers_.has_field(Fd::DscrmDscForwardConfig_DscrmDscForwardEnStatus) ? Fd::DscrmDscForwardConfig_DscrmDscForwardEnStatus
                                                                                         : Fd::DscrmDscForwardConfig_DscrmDscForwardEn;
  uint32_t value = 0;
  if (!registers_.read_field(field, dsc, &value)) [[unlikely]] return S::MissingRegister;
  *enabled = value != 0;
  return S::Ok;
}

}  // namespace hardware::amd_display
