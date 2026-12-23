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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpuRegisters.hpp"

namespace hardware::qcom_display {

namespace g11 = dpu_reg::dsc_1_1;
namespace g12 = dpu_reg::dsc_1_2;
static_assert(dsc_reg::kCommonMode == g11::kDscCommonMode && dsc_reg::kEnc == g11::kDscEnc && dsc_reg::kPicture == g11::kDscPicture &&
              dsc_reg::kSlice == g11::kDscSlice && dsc_reg::kChunkSize == g11::kDscChunkSize && dsc_reg::kDelay == g11::kDscDelay &&
              dsc_reg::kScaleInitial == g11::kDscScaleInitial && dsc_reg::kScaleDecInterval == g11::kDscScaleDecInterval &&
              dsc_reg::kScaleIncInterval == g11::kDscScaleIncInterval && dsc_reg::kFirstLineBpgOffset == g11::kDscFirstLineBpgOffset &&
              dsc_reg::kBpgOffset == g11::kDscBpgOffset && dsc_reg::kDscOffset == g11::kDscDscOffset && dsc_reg::kFlatness == g11::kDscFlatness &&
              dsc_reg::kRcModelSize == g11::kDscRcModelSize && dsc_reg::kRc == g11::kDscRc && dsc_reg::kRcBufThresh == g11::kDscRcBufThresh &&
              dsc_reg::kRangeMinQp == g11::kDscRangeMinQp && dsc_reg::kRangeMaxQp == g11::kDscRangeMaxQp &&
              dsc_reg::kRangeBpgOffset == g11::kDscRangeBpgOffset);
static_assert(dsc_mode::kSplitPanel == dpu_reg::dsc_header::kDscModeSplitPanel && dsc_mode::kMultiplex == dpu_reg::dsc_header::kDscModeMultiplex &&
              dsc_mode::kVideo == dpu_reg::dsc_header::kDscModeVideo);
static_assert(dsc_reg::kCmnMainCnf == g12::kDscCmnMainCnf && dsc_reg::kDfCtrl == g12::kEncDfCtrl && dsc_reg::kMainConf == g12::kDscMainConf &&
              dsc_reg::kPictureSize == g12::kDscPictureSize && dsc_reg::kSliceSize == g12::kDscSliceSize && dsc_reg::kMiscSize == g12::kDscMiscSize &&
              dsc_reg::kHrdDelays == g12::kDscHrdDelays && dsc_reg::kRcScale == g12::kDscRcScale && dsc_reg::kRcScaleIncDec == g12::kDscRcScaleIncDec &&
              dsc_reg::kRcOffsets1 == g12::kDscRcOffsets1 && dsc_reg::kRcOffsets2 == g12::kDscRcOffsets2 && dsc_reg::kRcOffsets3 == g12::kDscRcOffsets3 &&
              dsc_reg::kRcOffsets4 == g12::kDscRcOffsets4 && dsc_reg::kFlatnessQp == g12::kDscFlatnessQp &&
              dsc_reg::kRcModelSize12 == g12::kDscRcModelSize && dsc_reg::kRcConfig == g12::kDscRcConfig &&
              dsc_reg::kRcBufThresh0 == g12::kDscRcBufThresh0 && dsc_reg::kRcMinQp0 == g12::kDscRcMinQp0 && dsc_reg::kRcMaxQp0 == g12::kDscRcMaxQp0 &&
              dsc_reg::kRcRangeBpgOffsets0 == g12::kDscRcRangeBpgOffsets0 && dsc_reg::kCtl == g12::kDscCtl && dsc_reg::kCfg == g12::kDscCfg);

namespace {
// 5.12: 2400 output-buffer entries shared by the slices of one encoder.
inline constexpr uint32_t kOutputBufferEntries = 2400;
inline constexpr uint32_t kSsmLow = 84, kSsmHigh = 92, kInitialLinesPad = 47;

bool native(const DscParameters& d) { return d.native_422 || d.native_420; }
}  // namespace

uint32_t dsc_encoder_input_width(const DscParameters& d, uint32_t encoders) {
  if (d.slice_width == 0 || encoders == 0) [[unlikely]] return 0;
  const uint32_t slices = d.pic_width / d.slice_width;
  if (slices < encoders) [[unlikely]] return 0;
  return slices * d.slice_width / encoders;
}

uint32_t dsc_initial_lines(const DscParameters& d, uint32_t encoders) {
  const uint32_t input_width = dsc_encoder_input_width(d, encoders);
  if (input_width == 0) [[unlikely]] return 0;
  const uint32_t ssm = d.bits_per_component < 10 ? kSsmLow : kSsmHigh;
  uint32_t pixels = 3 * ssm + uint32_t{d.initial_xmit_delay} + kInitialLinesPad;
  if (input_width / d.slice_width > 1) pixels += 3 * ssm;   // one encoder handles more than one slice of a line
  return (pixels + d.slice_width - 1) / d.slice_width;
}

BlockError check_dsc_parameters(const DscParameters& d, bool dsc_1_2) {
  const uint32_t bpc = d.bits_per_component;
  const bool bpc_ok = bpc == 8 || bpc == 10 || (bpc == 12 && dsc_1_2);   // DSC 1.1's ENC has only a 10-bit input flag
  const bool version_ok = d.version_minor == 1 || (d.version_minor == 2 && dsc_1_2);
  const bool native_ok = !native(d) || (d.version_minor == 2 && !(d.native_422 && d.native_420));
  const uint32_t bpp_field = native(d) ? 2u * d.bits_per_pixel : d.bits_per_pixel;
  const bool sizes_ok = d.pic_width != 0 && d.pic_height != 0 && d.slice_width != 0 && d.slice_height != 0 && d.slice_width <= d.pic_width &&
                        d.slice_height <= d.pic_height && d.slice_count != 0 && d.slice_chunk_size != 0 && d.rc_model_size != 0;
  const bool fields_ok = d.bits_per_pixel != 0 && bpp_field <= 0x3ff && d.line_buf_depth <= 0xf && d.initial_scale_value <= 0x3f &&
                         d.scale_decrement_interval <= (dsc_1_2 ? 0x7ffu : 0xfffu) && d.first_line_bpg_offset <= 0x1f &&
                         d.second_line_bpg_offset <= 0x1f && d.flatness_min_qp <= 0x1f && d.flatness_max_qp <= 0x1f && d.rc_edge_factor <= 0xf &&
                         d.rc_quant_incr_limit0 <= 0x1f && d.rc_quant_incr_limit1 <= 0x1f && d.rc_tgt_offset_high <= 0xf && d.rc_tgt_offset_low <= 0xf;
  if (!(bpc_ok & version_ok & native_ok & sizes_ok & fields_ok)) [[unlikely]] return BlockError::BadArgument;
  for (const DscRcRange& range : d.rc_range) {
    const bool range_ok = range.min_qp <= 0x1f && range.max_qp <= 0x1f && range.bpg_offset >= -32 && range.bpg_offset <= 31;
    if (!range_ok) [[unlikely]] return BlockError::BadArgument;
  }
  return BlockError::None;
}

BlockError Dsc::configure(const DscParameters& d, uint32_t mode, uint32_t initial_lines) {
  if ((mode & ~(dsc_mode::kSplitPanel | dsc_mode::kMultiplex | dsc_mode::kVideo)) != 0) [[unlikely]] return BlockError::BadArgument;
  const bool v12 = is_1_2();
  BlockError error = check_dsc_parameters(d, v12);
  if (error != BlockError::None) [[unlikely]] return error;
  if (native(d) && (block_.features & feature::kDscNative42xEn) == 0) [[unlikely]] return BlockError::Unsupported;
  const bool video = (mode & dsc_mode::kVideo) != 0;
  const uint32_t threshold = dsc_flatness_det_thresh(d.bits_per_component);

  if (!v12) {
    const uint32_t lines = initial_lines + (video ? 0u : 1u);   // command mode buffers one more line
    if (initial_lines == 0 || lines > 0xfff) [[unlikely]] return BlockError::BadArgument;
    const uint32_t last_group = (uint32_t{d.slice_width} + 2) % 3;
    const uint32_t enc = lines << 20 | last_group << 18 | uint32_t{d.bits_per_pixel} << 8 | uint32_t{d.block_pred_enable} << 7 |
                         uint32_t{d.line_buf_depth} << 3 | uint32_t{d.simple_422} << 2 | uint32_t{d.convert_rgb} << 1 |
                         uint32_t{d.bits_per_component == 10};
    mdp_.write32(reg(dsc_reg::kCommonMode), mode);
    mdp_.write32(reg(dsc_reg::kEnc), enc);
    mdp_.write32(reg(dsc_reg::kPicture), uint32_t{d.pic_width} << 16 | d.pic_height);
    mdp_.write32(reg(dsc_reg::kSlice), uint32_t{d.slice_width} << 16 | d.slice_height);
    mdp_.write32(reg(dsc_reg::kChunkSize), uint32_t{d.slice_chunk_size} << 16);
    mdp_.write32(reg(dsc_reg::kDelay), uint32_t{d.initial_dec_delay} << 16 | d.initial_xmit_delay);
    mdp_.write32(reg(dsc_reg::kScaleInitial), d.initial_scale_value);
    mdp_.write32(reg(dsc_reg::kScaleDecInterval), d.scale_decrement_interval);
    mdp_.write32(reg(dsc_reg::kScaleIncInterval), d.scale_increment_interval);
    mdp_.write32(reg(dsc_reg::kFirstLineBpgOffset), d.first_line_bpg_offset);
    mdp_.write32(reg(dsc_reg::kBpgOffset), uint32_t{d.nfl_bpg_offset} << 16 | d.slice_bpg_offset);
    mdp_.write32(reg(dsc_reg::kDscOffset), uint32_t{d.initial_offset} << 16 | d.final_offset);
    mdp_.write32(reg(dsc_reg::kFlatness), field(threshold, 10, 8) | uint32_t{d.flatness_max_qp} << 5 | d.flatness_min_qp);
    mdp_.write32(reg(dsc_reg::kRcModelSize), d.rc_model_size);
    mdp_.write32(reg(dsc_reg::kRc), uint32_t{d.rc_tgt_offset_low} << 18 | uint32_t{d.rc_tgt_offset_high} << 14 |
                                        uint32_t{d.rc_quant_incr_limit1} << 9 | uint32_t{d.rc_quant_incr_limit0} << 4 | d.rc_edge_factor);
    write_thresholds_1_1(d);
    return BlockError::None;
  }

  if (initial_lines == 0 || initial_lines > 0xff) [[unlikely]] return BlockError::BadArgument;
  const uint32_t slices_per_encoder = (mode & dsc_mode::kMultiplex) != 0 ? d.slice_count / 2u : d.slice_count;
  if (slices_per_encoder == 0 || slices_per_encoder > 3) [[unlikely]] return BlockError::BadArgument;   // a 2-bit field
  uint32_t buffer = kOutputBufferEntries / slices_per_encoder;
  if (native(d)) buffer /= 2;
  const uint32_t cmn = uint32_t{(mode & dsc_mode::kSplitPanel) != 0} | uint32_t{(mode & dsc_mode::kMultiplex) != 0} << 1 | slices_per_encoder << 7;
  const uint32_t df_ctrl = initial_lines | uint32_t{video} << 9 | (buffer - 1) << 18;
  const uint32_t bpp_field = native(d) ? 2u * d.bits_per_pixel : d.bits_per_pixel;
  uint32_t main_conf = field(d.version_minor, 28, 4) | bpp_field << 10 | uint32_t{d.block_pred_enable} << 20 | uint32_t{d.convert_rgb} << 4 |
                       uint32_t{d.line_buf_depth} << 6 | d.bits_per_component;
  if (d.version_minor == 2) main_conf |= uint32_t{d.native_422} << 22 | uint32_t{d.native_420} << 21;
  uint32_t cfg = dsc_reg::kCfgEnable;
  if (d.native_422) cfg |= dsc_reg::kCfgNative422;
  if (d.native_420) cfg |= dsc_reg::kCfgNative420;
  if (!d.convert_rgb) cfg |= dsc_reg::kCfgInputYuv;
  if (d.bits_per_component == 8) cfg |= dsc_reg::kCfg8Bpc;
  if ((mode & dsc_mode::kSplitPanel) != 0) cfg |= dsc_reg::kCfgSplitPanel;
  if ((mode & dsc_mode::kMultiplex) != 0) cfg |= dsc_reg::kCfgMultiplex;
  if (!video) cfg |= dsc_reg::kCfgCommandMode;

  const uint32_t enc = block_.base + block_.enc_base;
  mdp_.write32(reg(dsc_reg::kCmnMainCnf), cmn);
  mdp_.write32(enc + dsc_reg::kDfCtrl, df_ctrl);
  mdp_.write32(enc + dsc_reg::kMainConf, main_conf);
  mdp_.write32(enc + dsc_reg::kPictureSize, uint32_t{d.pic_height} << 16 | d.pic_width);
  mdp_.write32(enc + dsc_reg::kSliceSize, uint32_t{d.slice_height} << 16 | d.slice_width);
  mdp_.write32(enc + dsc_reg::kMiscSize, d.slice_chunk_size);
  mdp_.write32(enc + dsc_reg::kHrdDelays, uint32_t{d.initial_dec_delay} << 16 | d.initial_xmit_delay);
  mdp_.write32(enc + dsc_reg::kRcScale, d.initial_scale_value);
  mdp_.write32(enc + dsc_reg::kRcScaleIncDec, uint32_t{d.scale_decrement_interval} << 16 | d.scale_increment_interval);
  mdp_.write32(enc + dsc_reg::kRcOffsets1, uint32_t{d.second_line_bpg_offset} << 5 | d.first_line_bpg_offset);
  mdp_.write32(enc + dsc_reg::kRcOffsets2, uint32_t{d.slice_bpg_offset} << 16 | d.nfl_bpg_offset);
  mdp_.write32(enc + dsc_reg::kRcOffsets3, uint32_t{d.final_offset} << 16 | d.initial_offset);
  mdp_.write32(enc + dsc_reg::kRcOffsets4, uint32_t{d.second_line_offset_adj} << 16 | d.nsl_bpg_offset);
  mdp_.write32(enc + dsc_reg::kFlatnessQp, field(threshold, 10, 8) | uint32_t{d.flatness_max_qp} << 5 | d.flatness_min_qp);
  mdp_.write32(enc + dsc_reg::kRcModelSize12, d.rc_model_size);
  mdp_.write32(enc + dsc_reg::kRcConfig, uint32_t{d.rc_tgt_offset_low} << 24 | uint32_t{d.rc_tgt_offset_high} << 20 |
                                             uint32_t{d.rc_quant_incr_limit1} << 13 | uint32_t{d.rc_quant_incr_limit0} << 8 | d.rc_edge_factor);
  write_thresholds_1_2(d, enc);
  mdp_.write32(block_.base + block_.ctl_base + dsc_reg::kCfg, cfg);
  return BlockError::None;
}

void Dsc::write_thresholds_1_1(const DscParameters& d) {
  for (uint32_t i = 0; i < kDscBufThresholds; ++i) mdp_.write32(reg(dsc_reg::kRcBufThresh + 4 * i), d.rc_buf_thresh[i]);
  for (uint32_t i = 0; i < kDscRcRanges; ++i) mdp_.write32(reg(dsc_reg::kRangeMinQp + 4 * i), d.rc_range[i].min_qp);
  for (uint32_t i = 0; i < kDscRcRanges; ++i) mdp_.write32(reg(dsc_reg::kRangeMaxQp + 4 * i), d.rc_range[i].max_qp);
  for (uint32_t i = 0; i < kDscRcRanges; ++i)
    mdp_.write32(reg(dsc_reg::kRangeBpgOffset + 4 * i), static_cast<uint32_t>(d.rc_range[i].bpg_offset) & 0x3fu);
}

void Dsc::write_thresholds_1_2(const DscParameters& d, uint32_t enc) {
  // Four 8-bit thresholds per word (the last word holds two).
  for (uint32_t word = 0; word < 4; ++word) {
    uint32_t value = 0;
    for (uint32_t k = 0; k < 4 && 4 * word + k < kDscBufThresholds; ++k) value |= uint32_t{d.rc_buf_thresh[4 * word + k]} << (8 * k);
    mdp_.write32(enc + dsc_reg::kRcBufThresh0 + 4 * word, value);
  }
  // Five ranges per word: 5-bit min QP, 5-bit max QP, 6-bit BPG offset; MIN, MAX, BPG for ranges 0..4, then 5..9, then 10..14.
  for (uint32_t word = 0; word < 3; ++word) {
    uint32_t min_qp = 0, max_qp = 0, bpg = 0;
    for (uint32_t k = 0; k < 5; ++k) {
      const DscRcRange& range = d.rc_range[5 * word + k];
      min_qp |= uint32_t{range.min_qp} << (5 * k);
      max_qp |= uint32_t{range.max_qp} << (5 * k);
      bpg |= (static_cast<uint32_t>(range.bpg_offset) & 0x3fu) << (6 * k);
    }
    mdp_.write32(enc + dsc_reg::kRcMinQp0 + 4 * word, min_qp);
    mdp_.write32(enc + dsc_reg::kRcMaxQp0 + 4 * word, max_qp);
    mdp_.write32(enc + dsc_reg::kRcRangeBpgOffsets0 + 4 * word, bpg);
  }
}

void Dsc::disable() {
  if (!is_1_2()) {
    mdp_.write32(reg(dsc_reg::kCommonMode), 0);
    return;
  }
  mdp_.write32(block_.base + block_.ctl_base + dsc_reg::kCfg, 0);
  mdp_.write32(block_.base + block_.enc_base + dsc_reg::kDfCtrl, 0);
  mdp_.write32(block_.base + block_.enc_base + dsc_reg::kMainConf, 0);
}

BlockError Dsc::bind_pingpong(uint8_t pingpong) {
  if (!catalog_.ctl_v1()) [[unlikely]] return BlockError::Unsupported;
  uint32_t value = dsc_reg::kCtlNone;
  if (pingpong != kNoBlock) {
    if (pingpong >= kPingpongCwbFirst || catalog_.find_pingpong(pingpong) == nullptr) [[unlikely]] return BlockError::NoSuchBlock;
    if ((pingpong & 1u) != (block_.id & 1u)) [[unlikely]] return BlockError::BadArgument;
    value = pingpong & 7u;
  }
  const uint32_t offset = is_1_2() ? block_.ctl_base + dsc_reg::kCtl : dsc_reg::ctl_v1(block_.id);
  mdp_.write32(block_.base + offset, value);
  return BlockError::None;
}

}  // namespace hardware::qcom_display
