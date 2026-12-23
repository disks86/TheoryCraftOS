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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayLm.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpuRegisters.hpp"

namespace hardware::qcom_display {

static_assert(lm_reg::kOpMode == dpu_reg::lm::kLmOpMode && lm_reg::kOutSize == dpu_reg::lm::kLmOutSize &&
              lm_reg::kBorderColor0 == dpu_reg::lm::kLmBorderColor0 && lm_reg::kBorderColor1 == dpu_reg::lm::kLmBorderColor1);
static_assert(lm_reg::kBgSrcSelV12 == dpu_reg::lm::kLmBgSrcSelV12 && lm_reg::kSrcSelReset == dpu_reg::lm::kLmBgSrcSelV12ResetValue &&
              lm_reg::kBorderColor0V12 == dpu_reg::lm::kLmBorderColor0V12 && lm_reg::kBorderColor1V12 == dpu_reg::lm::kLmBorderColor1V12);
static_assert(lm_reg::kBlendOp == dpu_reg::lm::kLmBlend0Op && lm_reg::kBlendConstAlpha == dpu_reg::lm::kLmBlend0ConstAlpha &&
              lm_reg::kBlendFgAlpha == dpu_reg::lm::kLmBlend0FgAlpha && lm_reg::kBlendBgAlpha == dpu_reg::lm::kLmBlend0BgAlpha);
static_assert(lm_reg::kBlendFgSrcSelV12 == dpu_reg::lm::kLmBlend0FgSrcSelV12 && lm_reg::kBlendConstAlphaV12 == dpu_reg::lm::kLmBlend0ConstAlphaV12);
static_assert(lm_reg::kMisrCtrl == dpu_reg::lm::kLmMisrCtrl && lm_reg::kMisrSignature == dpu_reg::lm::kLmMisrSignature);

BlendSetup compute_blend(uint16_t plane_alpha, PixelBlendMode mode, bool format_has_alpha) {
  using namespace blend_op;
  const bool opaque = plane_alpha == kAlphaOpaque;
  if (mode == PixelBlendMode::None || !format_has_alpha) {
    return BlendSetup{fg_select(kFgConst) | bg_select(kBgConst), plane_alpha, static_cast<uint16_t>(kAlphaOpaque - plane_alpha)};
  }
  if (mode == PixelBlendMode::Premultiplied) {
    const uint32_t base = fg_select(kFgConst) | bg_select(kFgPixel);
    return opaque ? BlendSetup{base | kBgInv, plane_alpha, 0} : BlendSetup{base | kBgMod | kBgInvMod, plane_alpha, plane_alpha};
  }
  const uint32_t base = fg_select(kFgPixel) | bg_select(kFgPixel);
  return opaque ? BlendSetup{base | kBgInv, plane_alpha, 0}
                : BlendSetup{base | kFgMod | kFgInvMod | kBgMod | kBgInvMod, plane_alpha, plane_alpha};
}

BlockError encode_stage_source(const StageSource& source, uint32_t* byte) {
  *byte = lm_reg::kSrcSelNone;
  if (source.rect > 1) [[unlikely]] return BlockError::BadArgument;
  const uint32_t pipe = static_cast<uint32_t>(source.pipe);
  const uint32_t vig0 = static_cast<uint32_t>(SsppId::Vig0), vig3 = static_cast<uint32_t>(SsppId::Vig3);
  const uint32_t dma0 = static_cast<uint32_t>(SsppId::Dma0), dma5 = static_cast<uint32_t>(SsppId::Dma5);
  uint32_t type, index;
  if (pipe >= vig0 && pipe <= vig3) {
    type = 1, index = pipe - vig0;
  } else if (pipe >= dma0 && pipe <= dma5) {
    type = 0, index = pipe - dma0;
  } else [[unlikely]] {
    return BlockError::BadArgument;   // RGB and cursor pipes do not exist on DPU >= 12
  }
  *byte = (type << 6) | (uint32_t{source.rect} << 4) | index;
  return BlockError::None;
}

bool Lm::stage_offset(uint32_t stage, uint32_t* offset) const {
  if (stage == 0 || stage > lm_.stage_count || stage > kMaxBlendStages) [[unlikely]] return false;
  *offset = lm_.base + lm_.stage_base[stage - 1];
  return true;
}

BlockError Lm::set_output(uint32_t width, uint32_t height, bool right_mixer) {
  if (width == 0 || height == 0 || width > catalog_.caps->max_mixer_width || height > 0xffff) [[unlikely]] return BlockError::BadArgument;
  mdp_.write32(lm_.base + lm_reg::kOutSize, (height << 16) | width);
  mdp_.update32(lm_.base + lm_reg::kOpMode, lm_reg::kOpModeRightMixer, right_mixer ? lm_reg::kOpModeRightMixer : 0);
  return BlockError::None;
}

void Lm::set_border_color(const BorderColor& color) {
  if (catalog_.lm_source_select()) {
    const auto ten = [](uint16_t c) { return uint32_t{c} >> 2 & 0x3ffu; };
    mdp_.write32(lm_.base + lm_reg::kBorderColor0V12, ten(color.c0) | ten(color.c1) << 16);
    mdp_.write32(lm_.base + lm_reg::kBorderColor1V12, ten(color.c2) | ten(color.c3) << 16);
    return;
  }
  mdp_.write32(lm_.base + lm_reg::kBorderColor0, (color.c0 & 0xfffu) | (color.c1 & 0xfffu) << 16);
  mdp_.write32(lm_.base + lm_reg::kBorderColor1, (color.c2 & 0xfffu) | (color.c3 & 0xfffu) << 16);
}

BlockError Lm::set_blend(uint32_t stage, const BlendSetup& setup) {
  uint32_t base;
  if (!stage_offset(stage, &base)) [[unlikely]] return BlockError::BadArgument;
  if (catalog_.lm_source_select()) {
    mdp_.write32(base + lm_reg::kBlendConstAlphaV12, (uint32_t{setup.bg_alpha} >> 6) | (uint32_t{setup.fg_alpha} >> 6) << 16);
  } else if (catalog_.lm_const_alpha()) {
    mdp_.write32(base + lm_reg::kBlendConstAlpha, (uint32_t{setup.bg_alpha} >> 8) | (uint32_t{setup.fg_alpha} >> 8) << 16);
  } else {
    mdp_.write32(base + lm_reg::kBlendFgAlpha, uint32_t{setup.fg_alpha} >> 8);
    mdp_.write32(base + lm_reg::kBlendBgAlpha, uint32_t{setup.bg_alpha} >> 8);
  }
  mdp_.write32(base + lm_reg::kBlendOp, setup.op);
  return BlockError::None;
}

BlockError Lm::set_alpha_out(uint32_t stage_mask) {
  const uint32_t stages = lm_.stage_count < kMaxBlendStages ? lm_.stage_count : kMaxBlendStages;
  if ((stage_mask >> (stages + 1)) != 0) [[unlikely]] return BlockError::BadArgument;   // a stage the mixer does not have
  if (!catalog_.lm_source_select()) {
    mdp_.update32(lm_.base + lm_reg::kOpMode, ~lm_reg::kOpModeKeep, stage_mask);
    return BlockError::None;
  }
  for (uint32_t stage = 1; stage <= stages; ++stage) {
    const uint32_t op = lm_.base + lm_.stage_base[stage - 1] + lm_reg::kBlendOp;
    mdp_.update32(op, lm_reg::kBlendOpAlphaOutV12, (stage_mask >> stage) & 1u ? lm_reg::kBlendOpAlphaOutV12 : 0);
  }
  return BlockError::None;
}

BlockError Lm::set_stage_sources(uint32_t stage, const StageSource& left, const StageSource* right) {
  if (!catalog_.lm_source_select()) [[unlikely]] return BlockError::Unsupported;   // DPU < 12 stages through the CTL
  if (right != nullptr && (lm_.features & feature::kMixerSourceSplit) == 0) [[unlikely]] return BlockError::Unsupported;
  uint32_t low, high = lm_reg::kSrcSelNone;
  BlockError error = encode_stage_source(left, &low);
  if (error != BlockError::None) [[unlikely]] return error;
  if (right != nullptr) {
    error = encode_stage_source(*right, &high);
    if (error != BlockError::None) [[unlikely]] return error;
  }
  const uint32_t value = low | high << 8;
  if (stage == 0) {
    mdp_.write32(lm_.base + lm_reg::kBgSrcSelV12, value);
    return BlockError::None;
  }
  uint32_t base;
  if (!stage_offset(stage, &base)) [[unlikely]] return BlockError::BadArgument;
  mdp_.write32(base + lm_reg::kBlendFgSrcSelV12, value);
  return BlockError::None;
}

BlockError Lm::clear_stage_sources() {
  if (!catalog_.lm_source_select()) [[unlikely]] return BlockError::Unsupported;
  mdp_.write32(lm_.base + lm_reg::kBgSrcSelV12, lm_reg::kSrcSelReset);
  const uint32_t stages = lm_.stage_count < kMaxBlendStages ? lm_.stage_count : kMaxBlendStages;
  for (uint32_t stage = 1; stage <= stages; ++stage) mdp_.write32(lm_.base + lm_.stage_base[stage - 1] + lm_reg::kBlendFgSrcSelV12, lm_reg::kSrcSelReset);
  return BlockError::None;
}

}  // namespace hardware::qcom_display
