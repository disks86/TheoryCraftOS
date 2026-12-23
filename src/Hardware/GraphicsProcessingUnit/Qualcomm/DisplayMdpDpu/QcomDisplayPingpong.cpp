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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayPingpong.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpuRegisters.hpp"

namespace hardware::qcom_display {

static_assert(pp_reg::kDscMode == dpu_reg::pingpong::kPpDscMode && pp_reg::kDceDataOutSwap == dpu_reg::pingpong::kPpDceDataOutSwap);
static_assert(pp_reg::kDitherEn == dpu_reg::pingpong::kPpDitherEn && pp_reg::kDitherBitdepth == dpu_reg::pingpong::kPpDitherBitdepth &&
              pp_reg::kDitherMatrix == dpu_reg::pingpong::kPpDitherMatrix && pp_reg::kDitherMatrixEntries == dpu_reg::pingpong_header::kDitherMatrixSz);
static_assert(merge_3d_reg::kMux == dpu_reg::merge_3d::kMerge3dMux && merge_3d_reg::kMode == dpu_reg::merge_3d::kMerge3dMode);
static_assert(cwb_reg::kMux == dpu_reg::cwb::kCwbMux && cwb_reg::kMode == dpu_reg::cwb::kCwbMode && cwb_reg::kMuxNone == dpu_reg::cwb::kCwbMuxMask);
static_assert(encode_merge_3d_mode(Merge3dMode::HorizontalRowInterleave) == 3 && encode_merge_3d_mode(Merge3dMode::ColumnInterleave) == 7);

namespace {
// Target depth -> BITDEPTH code (5.10), index 0..8.
constexpr uint8_t kDitherDepthCode[dpu_reg::pingpong::kDitherDepthMapIndex] = {0, 0, 0, 0, 0, 0, 0, 1, 2};
}  // namespace

DitherConfig dither_for_6bpc_panel() {
  DitherConfig config{};
  for (uint8_t& depth : config.bitdepth) depth = 6;
  config.temporal = false;
  for (uint32_t i = 0; i < pp_reg::kDitherMatrixEntries; ++i) config.matrix[i] = kDefaultDitherMatrix[i];
  return config;
}

BlockError encode_dither_bitdepth(const DitherConfig& config, uint32_t* out) {
  *out = 0;
  uint32_t value = config.temporal ? pp_reg::kDitherTemporal : 0;
  for (uint32_t c = 0; c < 4; ++c) {
    if (config.bitdepth[c] >= dpu_reg::pingpong::kDitherDepthMapIndex) [[unlikely]] return BlockError::BadArgument;
    value |= uint32_t{kDitherDepthCode[config.bitdepth[c]]} << (2 * c);
  }
  *out = value;
  return BlockError::None;
}

BlockError Pingpong::set_dither(const DitherConfig& config) {
  if (pp_.dither_base == 0) [[unlikely]] return BlockError::NoSuchBlock;
  uint32_t bitdepth;
  const BlockError error = encode_dither_bitdepth(config, &bitdepth);
  if (error != BlockError::None) [[unlikely]] return error;
  for (uint8_t entry : config.matrix) {
    if (entry > 0xf) [[unlikely]] return BlockError::BadArgument;
  }
  const uint32_t base = pp_.base + pp_.dither_base;
  mdp_.write32(base + pp_reg::kDitherBitdepth, bitdepth);
  for (uint32_t i = 0; i < pp_reg::kDitherMatrixEntries; i += 4) {
    const uint32_t word = uint32_t{config.matrix[i]} | uint32_t{config.matrix[i + 1]} << 4 | uint32_t{config.matrix[i + 2]} << 8 |
                          uint32_t{config.matrix[i + 3]} << 12;
    mdp_.write32(base + pp_reg::kDitherMatrix + i, word);
  }
  mdp_.write32(base + pp_reg::kDitherEn, 1);
  return BlockError::None;
}

BlockError Pingpong::disable_dither() {
  if (pp_.dither_base == 0) [[unlikely]] return BlockError::NoSuchBlock;
  mdp_.write32(pp_.base + pp_.dither_base + pp_reg::kDitherEn, 0);
  return BlockError::None;
}

BlockError Pingpong::tear_check(TearCheck** out) {
  *out = nullptr;
  if (catalog_.tear_in_intf()) [[unlikely]] return BlockError::Unsupported;
  if (pp_.id >= kPingpongCwbFirst) [[unlikely]] return BlockError::NoSuchBlock;
  *out = &tear_;
  return BlockError::None;
}

BlockError Pingpong::enable_dsc() {
  if (catalog_.dsc_1_2()) [[unlikely]] return BlockError::Unsupported;   // DPU >= 7: DSC_CTL selects the PINGPONG
  mdp_.write32(pp_.base + pp_reg::kDscMode, 1);
  mdp_.set_bits32(pp_.base + pp_reg::kDceDataOutSwap, pp_reg::kDceSwapEndian);
  return BlockError::None;
}

BlockError Pingpong::disable_dsc() {
  if (catalog_.dsc_1_2()) [[unlikely]] return BlockError::Unsupported;
  mdp_.write32(pp_.base + pp_reg::kDscMode, 0);
  mdp_.clear_bits32(pp_.base + pp_reg::kDceDataOutSwap, pp_reg::kDceSwapEndian);
  return BlockError::None;
}

BlockError Merge3d::set_mode(Merge3dMode mode) {
  if (static_cast<uint32_t>(mode) > static_cast<uint32_t>(Merge3dMode::ColumnInterleave)) [[unlikely]] return BlockError::BadArgument;
  mdp_.write32(block_.base + merge_3d_reg::kMux, 0);
  mdp_.write32(block_.base + merge_3d_reg::kMode, encode_merge_3d_mode(mode));
  return BlockError::None;
}

BlockError Cwb::configure(uint8_t pingpong, CwbTap tap) {
  if (static_cast<uint32_t>(tap) > static_cast<uint32_t>(CwbTap::DsppOut)) [[unlikely]] return BlockError::BadArgument;
  uint32_t mux = cwb_reg::kMuxNone;
  if (pingpong != kNoBlock) {
    if (pingpong >= kPingpongCwbFirst || catalog_.find_pingpong(pingpong) == nullptr) [[unlikely]] return BlockError::NoSuchBlock;
    mux = pingpong;
  }
  mdp_.write32(block_.base + cwb_reg::kMux, mux);
  mdp_.write32(block_.base + cwb_reg::kMode, static_cast<uint32_t>(tap) & dpu_reg::cwb::kCwbModeMask);
  return BlockError::None;
}

}  // namespace hardware::qcom_display
