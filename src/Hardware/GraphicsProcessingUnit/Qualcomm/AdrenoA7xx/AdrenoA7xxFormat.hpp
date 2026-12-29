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

// Formats of the A7xx 3D path (docs/Hardware/Qualcomm/AdrenoA7xx.md section 11, which takes the A6xx format companion
// AdrenoA6xx.Formats.md): lookups in the generated table AdrenoA7xxFormatTable.hpp by API name, the depth formats of RB_DEPTH_BUFFER_INFO,
// and the enumerations of the A6xx descriptor companion (AdrenoA6xx.CpAndDescriptors.md "Enums") the state emitters use.
//
// Rules of section 2 of the format companion applied here: tiled (TILE6_3) surfaces and GMEM always use swap WZYX; the table's swap is for
// linear surfaces only. Z32_FLOAT renders and samples as 32_FLOAT with DEPTH6_32, its separate stencil plane as 8_UINT (S8_UINT).
#pragma once
#include <stdint.h>
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_a7xx {

// a6xx_format codes the emitters use by name (FMT6_*; AdrenoA6xx.Formats.md section 1).
inline constexpr uint8_t kFmt8Uint = 0x05, kFmt16Unorm = 0x15, kFmt32Float = 0x4a, kFmt8888Unorm = 0x30, kFmtNone = 0xff;
// a3xx_color_swap.
inline constexpr uint8_t kSwapWzyx = 0, kSwapWxyz = 1, kSwapZyxw = 2, kSwapXyzw = 3;
// a6xx_depth_format.
inline constexpr uint8_t kDepth6None = 0, kDepth6_16 = 1, kDepth6_24_8 = 2, kDepth6_32 = 4;
// a6xx_tile_mode.
inline constexpr uint8_t kTile6Linear = 0, kTile6_2 = 2, kTile6_3 = 3;
// a3xx_msaa_samples.
inline constexpr uint8_t kMsaaOne = 0;

// What one row of the format table says (AdrenoA7xxFormatTable.hpp): FMT6 codes (kFmtNone: not usable so) and the linear swap.
struct FormatCodes {
  uint8_t vertex = kFmtNone, texture = kFmtNone, color = kFmtNone, swap = kSwapWzyx;
};
// The row of `name` (the document's API format name, e.g. "B8G8R8A8_UNORM"); empty for a name the table does not have.
[[nodiscard]] Optional<FormatCodes> find_format(StringView name);

// The swap a surface of `tile_mode` uses for a format whose linear swap is `linear_swap` (tiled surfaces: WZYX).
constexpr uint8_t surface_swap(uint8_t tile_mode, uint8_t linear_swap) { return tile_mode == kTile6Linear ? linear_swap : kSwapWzyx; }

// --- Enumerations of the descriptor companion (AdrenoA6xx.CpAndDescriptors.md "Enums") ------------------------------------------------------

namespace hw {
// adreno_compare_func
inline constexpr uint8_t kFuncNever = 0, kFuncLess = 1, kFuncEqual = 2, kFuncLequal = 3, kFuncGreater = 4, kFuncNotequal = 5, kFuncGequal = 6,
                         kFuncAlways = 7;
// adreno_stencil_op
inline constexpr uint8_t kStencilKeep = 0, kStencilZero = 1, kStencilReplace = 2, kStencilIncrClamp = 3, kStencilDecrClamp = 4,
                         kStencilInvert = 5, kStencilIncrWrap = 6, kStencilDecrWrap = 7;
// adreno_rb_blend_factor
inline constexpr uint8_t kFactorZero = 0, kFactorOne = 1, kFactorSrcColor = 4, kFactorOneMinusSrcColor = 5, kFactorSrcAlpha = 6,
                         kFactorOneMinusSrcAlpha = 7, kFactorDstColor = 8, kFactorOneMinusDstColor = 9, kFactorDstAlpha = 10,
                         kFactorOneMinusDstAlpha = 11, kFactorConstantColor = 12, kFactorOneMinusConstantColor = 13,
                         kFactorConstantAlpha = 14, kFactorOneMinusConstantAlpha = 15, kFactorSrcAlphaSaturate = 16,
                         kFactorSrc1Color = 20, kFactorOneMinusSrc1Color = 21, kFactorSrc1Alpha = 22, kFactorOneMinusSrc1Alpha = 23;
// a3xx_rb_blend_opcode
inline constexpr uint8_t kBlendDstPlusSrc = 0, kBlendSrcMinusDst = 1, kBlendDstMinusSrc = 2, kBlendMinDstSrc = 3, kBlendMaxDstSrc = 4;
// a6xx_tex_filter, a6xx_tex_clamp, a6xx_tex_type, a6xx_tex_swiz, a6xx_fast_border_color
inline constexpr uint8_t kTexNearest = 0, kTexLinear = 1;
inline constexpr uint8_t kTexRepeat = 0, kTexClampToEdge = 1, kTexMirrorRepeat = 2, kTexClampToBorder = 3, kTexMirrorClamp = 4;
inline constexpr uint8_t kTex2D = 1;
inline constexpr uint8_t kTexX = 0, kTexY = 1, kTexZ = 2, kTexW = 3, kTexZero = 4, kTexOne = 5;
inline constexpr uint8_t kBorder0000 = 0, kBorder0001 = 1, kBorder1110 = 2, kBorder1111 = 3;
// a6xx_ztest_mode
inline constexpr uint8_t kEarlyZ = 0, kLateZ = 1, kEarlyZLateZ = 2;
// a6xx_render_mode
inline constexpr uint8_t kRenderingPass = 0, kBinningPass = 1;
// pc_di_primtype, pc_di_src_sel, pc_di_vis_cull_mode, a4xx_index_size
inline constexpr uint8_t kPrimPointList = 9, kPrimLineList = 2, kPrimTriList = 4;
inline constexpr uint8_t kSrcSelDma = 0, kSrcSelAutoIndex = 2;
inline constexpr uint8_t kIgnoreVisibility = 0;
inline constexpr uint8_t kIndexSize16 = 1, kIndexSize32 = 2;
// a6xx_blit_event_type (RB_RESOLVE_OPERATION.TYPE)
inline constexpr uint8_t kBlitStore = 0, kBlitStoreAndClear = 1, kBlitClear = 2, kBlitLoad = 3;
// adreno_2d_ifmt and adreno_2d_output_ifmt_type
inline constexpr uint8_t kIfmtUnorm8 = 0, kIfmtUnorm8Srgb = 1, kIfmtFloat32 = 4;
inline constexpr uint8_t kOutputIfmtFloat = 0;
// cp_blit_cmd: BLIT_OP_SCALE (AdrenoA6xx.md 11.9)
inline constexpr uint8_t kBlitOpScale = 3;
// a6xx_polygon_mode (VPC_RAST_CNTL, VPC_PS_RAST_CNTL, PC_DGEN_RAST_CNTL)
inline constexpr uint8_t kPolymodePoints = 1, kPolymodeLines = 2, kPolymodeTriangles = 3;
}  // namespace hw

}  // namespace hardware::adreno_a7xx
