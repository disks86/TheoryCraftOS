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

// The layer mixer (docs/Hardware/Qualcomm/DisplayMdpDpu.md 5.5, 12.3, section 18 item 16): output size, border colour, the
// right-half bit of a source split, the per-stage blend operation and constant alphas in the three register layouts (DPU < 4,
// 4..11, >= 12), the alpha-output bits, the blend-stage source selection that moved from the CTL into the LM on DPU >= 12, and the
// mixer MISR.
//
// Stage numbering follows the CTL (QcomDisplayCtl.hpp): stage 0 is the base layer (not blended; the border colour shows when it is
// empty), stage s >= 1 uses the catalog's blendstage_base[s - 1]. One Lm object per mixer; the display path that owns it serializes
// its calls.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMisr.hpp"

namespace hardware::qcom_display {

namespace lm_reg {
inline constexpr uint32_t kOpMode = 0x000, kOutSize = 0x004, kBorderColor0 = 0x008, kBorderColor1 = 0x010, kBgSrcSelV12 = 0x014;
inline constexpr uint32_t kBorderColor0V12 = 0x01c, kBorderColor1V12 = 0x020;
inline constexpr uint32_t kBlendOp = 0x0, kBlendConstAlpha = 0x4, kBlendFgAlpha = 0x4, kBlendBgAlpha = 0x8;
inline constexpr uint32_t kBlendFgSrcSelV12 = 0x4, kBlendConstAlphaV12 = 0x8;
inline constexpr uint32_t kMisrCtrl = 0x310, kMisrSignature = 0x314;
inline constexpr uint32_t kOpModeRightMixer = 1u << 31, kOpModeKeep = (1u << 31) | (1u << 30);
inline constexpr uint32_t kBlendOpAlphaOutV12 = 1u << 30;
inline constexpr uint32_t kSrcSelNone = 0xc0;           // one byte of the reset value 0xc0c0
inline constexpr uint32_t kSrcSelReset = 0xc0c0;
}  // namespace lm_reg

// BLENDn_OP fields (5.5).
namespace blend_op {
inline constexpr uint32_t kFgConst = 0, kBgConst = 1, kFgPixel = 2, kBgPixel = 3;   // alpha select codes
constexpr uint32_t fg_select(uint32_t code) { return code & 3u; }
constexpr uint32_t bg_select(uint32_t code) { return (code & 3u) << 8; }
inline constexpr uint32_t kFgInv = 1u << 2, kFgMod = 1u << 3, kFgInvMod = 1u << 4, kFgTransparent = 1u << 5;
inline constexpr uint32_t kBgInv = 1u << 10, kBgMod = 1u << 11, kBgInvMod = 1u << 12, kBgTransparent = 1u << 13;
}  // namespace blend_op

enum class PixelBlendMode : uint8_t { None, Premultiplied, Coverage };
inline constexpr uint16_t kAlphaOpaque = 0xffff;

// The blending of one non-base stage (12.3): BLENDn_OP and the two 16-bit constant alphas.
struct BlendSetup {
  uint32_t op;
  uint16_t fg_alpha, bg_alpha;
};
BlendSetup compute_blend(uint16_t plane_alpha, PixelBlendMode mode, bool format_has_alpha);

// Border colour components in the 12-bit precision of DPU < 12 (DPU >= 12 keeps the top 10 bits).
struct BorderColor {
  uint16_t c0, c1, c2, c3;
};

// DPU >= 12: one pipe rectangle feeding a stage. Only VIG and DMA pipes can be selected.
struct StageSource {
  SsppId pipe;
  uint8_t rect;   // 0 or 1
};
// The source select byte `type << 6 | rect << 4 | index` (type 0 DMA, 1 VIG).
[[nodiscard]] BlockError encode_stage_source(const StageSource& source, uint32_t* byte);

class Lm {
 public:
  Lm(driver::IRegisterSpace& mdp, const Catalog& catalog, const LmConfig& lm) : mdp_(mdp), catalog_(catalog), lm_(lm) {}

  uint8_t id() const { return lm_.id; }

  // OUT_SIZE (height << 16 | width) and OP_MODE bit 31 (the right mixer of a source split), read-modify-written.
  [[nodiscard]] BlockError set_output(uint32_t width, uint32_t height, bool right_mixer);
  void set_border_color(const BorderColor& color);

  // BLENDn_OP and the constant alphas of `stage` (>= 1). On DPU >= 12 this rewrites BLENDn_OP whole: call set_alpha_out afterwards.
  [[nodiscard]] BlockError set_blend(uint32_t stage, const BlendSetup& setup);
  // The per-stage alpha output bits (bit s for stage s): OP_MODE (bits 31 and 30 kept) on DPU < 12, BLENDn_OP bit 30 on DPU >= 12.
  [[nodiscard]] BlockError set_alpha_out(uint32_t stage_mask);

  // DPU >= 12: the sources of `stage` (0 = base: BG_SRC_SEL; s >= 1: FG_SRC_SEL of stage s). `right` is the second pipe of a source
  // split stage (null when there is none, or the mixer has no source split).
  [[nodiscard]] BlockError set_stage_sources(uint32_t stage, const StageSource& left, const StageSource* right);
  // DPU >= 12: every stage empty (reset value 0xc0c0); the border colour shows.
  [[nodiscard]] BlockError clear_stage_sources();

  void start_misr() { misr_setup(mdp_, lm_.base + lm_reg::kMisrCtrl, misr_reg::kInputLm); }
  [[nodiscard]] MisrRead read_misr(uint32_t* value) { return misr_collect(mdp_, lm_.base + lm_reg::kMisrCtrl, lm_.base + lm_reg::kMisrSignature, value); }

 private:
  [[nodiscard]] bool stage_offset(uint32_t stage, uint32_t* offset) const;

  driver::IRegisterSpace& mdp_;
  const Catalog& catalog_;
  const LmConfig& lm_;
};

}  // namespace hardware::qcom_display
