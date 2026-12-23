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

// The scalers and the colour conversion of the source pipes (docs/Hardware/Qualcomm/DisplayMdpDpu.md 5.6.3, 5.7, 5.8):
//
// - QSEED3 / QSEED3LITE / QSEED4 (VIG pipes of DPU >= 3): the version is read from the scaler's HW_VERSION register, not taken from
//   the catalog (5.7: the catalog encoding differs from the register's). The default (non-sharpening) configuration, the optional
//   detail enhancer, and the coefficient LUT loading of both LUT layouts with the bank swap.
// - QSEED2 (VIG pipes of MDP5-era DPU 1.x) and the RGB pipes' scaler of the same layout: SCALE_CONFIG with per-component filters,
//   21-bit phase steps (26-bit field), zero initial phase; and the downstream non-zero software pixel extension (5.6.3).
// - The VIG CSC: the 8-bit CSC of QSEED2-class pipes (enable bits in VIG_OP_MODE) and the 10-bit CSC of the QSEED3 family.
//
// Decimation (SSPP_DECIMATION_CONFIG) is not used: Linux never decimates, and the document gives no field layout for the register.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCsc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::qcom_display {

namespace qseed3_reg {
inline constexpr uint32_t kHwVersion = 0x00, kOpMode = 0x04, kPhaseInit = 0x0c, kPhaseStepYH = 0x10, kPhaseStepYV = 0x14, kPhaseStepUvH = 0x18,
                          kPhaseStepUvV = 0x1c, kPreload = 0x20, kDeSharpen = 0x24, kDeSharpenCtl = 0x28, kDeShapeCtl = 0x2c,
                          kDeThreshold = 0x30, kDeAdjustData0 = 0x34, kSrcSizeYRgbA = 0x40, kSrcSizeUv = 0x44, kDstSize = 0x48,
                          kCoefLutCtrl = 0x4c, kDirFilterWeight = 0x60, kPhaseInitYH = 0x90, kPhaseInitYV = 0x94, kPhaseInitUvH = 0x98,
                          kPhaseInitUvV = 0x9c, kCoefLut = 0x100;
// OP_MODE bits (5.7).
inline constexpr uint32_t kOpEnable = 1u << 0, kOpDirEnable = 1u << 4, kOpDetailEnhance = 1u << 8, kOpAlpha = 1u << 10, kOpYuv = 1u << 12,
                          kOpNotDx = 1u << 14, kOpBlend = 1u << 31;
inline constexpr uint32_t kOpYFilterShift = 16, kOpUvFilterShift = 24, kOpAlphaFilterShiftV12 = 30, kOpAlphaFilterShift = 29;
inline constexpr uint32_t kLutSwap = 1u << 0;
inline constexpr uint32_t kPhaseStepMask = 0xffffff, kSizeMask = 0x1ffff, kPhaseInit21Mask = 0x1fffff, kPreloadMask = 0x7f;
// HW_VERSION thresholds (register encoding).
inline constexpr uint32_t kVersion12 = 0x1002, kVersionLite = 0x2004, kVersionQseed4 = 0x3000;
}  // namespace qseed3_reg

// Filter codes of the QSEED3 family OP_MODE Y and UV fields, and the alpha filter.
enum class Qseed3Filter : uint8_t { TwoD4x4 = 0, Circular = 1, Separable = 2, Bilinear = 3 };
enum class Qseed3AlphaFilter : uint8_t { PixelRepeat = 0, Bilinear = 1 };

namespace qseed2_reg {
inline constexpr uint32_t kVigOpMode = 0x00, kScaleConfig = 0x04, kComp03PhaseStepX = 0x10, kComp03PhaseStepY = 0x14, kComp12PhaseStepX = 0x18,
                          kComp12PhaseStepY = 0x1c, kComp03InitPhaseX = 0x20, kComp03InitPhaseY = 0x24, kComp12InitPhaseX = 0x28,
                          kComp12InitPhaseY = 0x2c;
inline constexpr uint32_t kScaleXEnable = 1u << 0, kScaleYEnable = 1u << 1;
// Filter fields of SCALE_CONFIG: X at 8 / 12 / 16, Y at 10 / 14 / 18 for components 0, 1-2, 3.
inline constexpr uint32_t kFilterXShift[3] = {8, 12, 16}, kFilterYShift[3] = {10, 14, 18};
inline constexpr uint32_t kPhaseStepLimit = 1u << 26;   // the field holds a step below 2^26
}  // namespace qseed2_reg

enum class Qseed2Filter : uint8_t { Nearest = 0, Bilinear = 1, Pcmn = 2, Ca = 3 };
// Which filter choice is used for QSEED2: Linux (bilinear when upscaling or equal, PCMN when downscaling, every component) or the
// downstream one (YUV: CA for luma; RGB: nearest for components 1 and 2). The pixel extension follows the choice (CA changes it).
enum class Qseed2FilterPolicy : uint8_t { Linux, Downstream };

inline constexpr uint32_t kPhaseShift = 21;   // phase steps are 21-bit fractions
inline constexpr uint32_t kPhaseUnity = 1u << kPhaseShift;

// What one plane needs from the scaler. Sizes are those of the source rectangle (before rotation) and the destination.
struct ScaleRequest {
  const PixelFormat* format;
  uint32_t src_w, src_h, dst_w, dst_h;
  bool rotate90;   // inline rotation: the source is swapped before the steps are computed
};

// The default QSEED3-family configuration (5.7), plane 0 = Y/RGB/alpha, plane 1 = UV.
struct Qseed3Config {
  bool enable;
  uint32_t phase_step_x[2], phase_step_y[2];
  uint32_t src_width[2], src_height[2];
  uint32_t dst_width, dst_height;
  uint32_t preload_x, preload_y;
  Qseed3Filter y_filter, uv_filter;
  Qseed3AlphaFilter alpha_filter;
  bool blend;
};
// BadArgument: no format, an empty or oversized rectangle, a YUV size that the subsampling does not divide, or a step that does not
// fit the 24-bit field (a downscale of 8 or more).
[[nodiscard]] BlockError compute_qseed3(const ScaleRequest& request, uint32_t hw_version, Qseed3Config* out);
// OP_MODE for a configuration: enable, YUV filter, blend (when enabled), detail enhancer, then the not-DX and alpha bits (always).
uint32_t encode_qseed3_op_mode(const Qseed3Config& config, const PixelFormat& format, uint32_t hw_version, bool detail_enhancer);

// The detail enhancer (5.7, downstream packing). The values come from the platform's colour tuning; none is built in.
struct DetailEnhancer {
  int16_t sharpen_level1, sharpen_level2;                 // 9 bits each
  uint8_t limit, precision_shift, clip, blend;            // 4, 3, 3, 4 bits
  uint8_t quiet_threshold;                                // 8 bits
  uint16_t die_out;                                       // 10 bits
  uint16_t threshold_low, threshold_high;                 // 10 bits each
  uint16_t adjust[3][3];                                  // ADJUST_DATA_0..2, three 10-bit values each
};
struct DetailEnhancerRegisters {
  uint32_t sharpen, sharpen_ctl, shape_ctl, threshold, adjust[3];
};
DetailEnhancerRegisters encode_detail_enhancer(const DetailEnhancer& de);

// Coefficient LUTs (5.7). QSEED3 (version < 0x2004): a directional LUT of 200 words and circular / separable LUTs of 60 words each
// (one set; pick the set with `qseed3_lut_set`). QSEED3LITE and later: Y and UV separable LUTs of 33 words, and the directional filter
// weight. An empty view leaves that LUT alone.
struct Qseed3Luts {
  ArrayView<const uint32_t> directional, y_circular, uv_circular, y_separable, uv_separable;
  uint8_t dir_filter_weight;   // QSEED3LITE
};
inline constexpr uint32_t kQseed3DirLutWords = 200, kQseed3LutWords = 60, kQseed3CircularSets = 9, kQseed3SeparableSets = 10;
inline constexpr uint32_t kQseed3LiteLutWords = 33, kQseed3LiteSets = 10;
// The `index`th set of a table of `set_words`-word sets; an empty view when the table is too short or the index too large.
ArrayView<const uint32_t> qseed3_lut_set(ArrayView<const uint32_t> table, uint32_t index, uint32_t set_words);

// QSEED2 (5.6.3, 5.7, 5.16): the registers of one plane.
struct Qseed2Config {
  bool enable_x, enable_y;
  uint32_t step_x[2], step_y[2];    // [0] components 0 and 3, [1] components 1 and 2
  Qseed2Filter filter_x[3], filter_y[3];   // components 0, 1-2, 3
};
// BadArgument as for QSEED3, and a step of 2^26 or more (a downscale of 32 or more).
[[nodiscard]] BlockError compute_qseed2(const ScaleRequest& request, Qseed2FilterPolicy policy, Qseed2Config* out);
uint32_t encode_qseed2_scale_config(const Qseed2Config& config);

// One group of the software pixel extension (5.6.3): signed pixel counts (>= 0 repeat, < 0 extra fetch) and the request size.
struct PixelExtensionGroup {
  int32_t left, right, top, bottom;
  uint32_t roi_w, roi_h;
  uint32_t lr() const;
  uint32_t tb() const;
  uint32_t req_pixels() const;
};
struct PixelExtension {
  PixelExtensionGroup group[3];   // C0, C1C2, C3
};
// The downstream non-zero extension for a QSEED2 pipe (5.6.3 steps 1 to 6, no decimation). `luma_ca`: the luma filter is CA.
[[nodiscard]] BlockError compute_qseed2_pixel_extension(const ScaleRequest& request, bool luma_ca, PixelExtension* out);

// The scaler and CSC of one pipe. Offsets are from the `mdp` region; the plane code that owns the pipe serializes the calls.
class SsppScaler {
 public:
  SsppScaler(driver::IRegisterSpace& mdp, const SsppConfig& pipe) : mdp_(mdp), pipe_(pipe) {}

  ScalerKind kind() const { return pipe_.scaler; }
  // QSEED3 family: reads HW_VERSION once (the pipe must be powered and clocked); 0 for other scalers or an all-ones read.
  uint32_t hw_version();

  // The default QSEED3-family configuration (5.7), with the detail enhancer when `de` is given. Writes the phase init (6-bit for
  // version 0x1002, else the four 21-bit registers, all zero), the steps, PRELOAD, the three sizes, then OP_MODE. A disabled scaler
  // (no scaling, RGB) gets only OP_MODE. NoSuchBlock without a QSEED3-family scaler; Unsupported when HW_VERSION reads all ones.
  [[nodiscard]] BlockError setup_qseed3(const ScaleRequest& request, const DetailEnhancer* de);
  // Writes the given LUTs in the layout of the scaler's version, then sets the swap bit so the new bank is used from the next frame.
  // BadArgument when a non-empty view has the wrong length or a LUT the layout does not have is given.
  [[nodiscard]] BlockError load_qseed3_luts(const Qseed3Luts& luts);

  // QSEED2 or RGB scaler: SCALE_CONFIG, the four steps, the four initial phases (0). NoSuchBlock without such a scaler; an RGB pipe
  // refuses a YUV format.
  [[nodiscard]] BlockError setup_qseed2(const ScaleRequest& request, Qseed2FilterPolicy policy);

  // The VIG CSC for `format`: a YUV format converts to RGB with the table for the CSC's precision; an RGB format turns the CSC off.
  // NoSuchBlock when the pipe has no CSC (then only RGB formats are scanned out).
  [[nodiscard]] BlockError setup_csc(const PixelFormat& format);
  // The same with a caller's matrix (YUV source), for colour-management paths.
  [[nodiscard]] BlockError setup_csc(const PixelFormat& format, const CscMatrix& matrix);

 private:
  uint32_t scaler(uint32_t offset) const { return pipe_.base + pipe_.scaler_base + offset; }
  bool qseed3_family() const { return pipe_.scaler == ScalerKind::Qseed3 && pipe_.scaler_base != 0; }

  driver::IRegisterSpace& mdp_;
  const SsppConfig& pipe_;
  uint32_t version_ = 0;
  bool version_read_ = false;
};

}  // namespace hardware::qcom_display
