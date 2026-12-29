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

// Render targets on GFX10.3 (docs/Hardware/AMD/Navi2x.md 11.4, 11.4.1, 11.5): the RB+ registers computed per bound colour target from
// its format, swap, number type, write mask, export format and blend state (SX_PS_DOWNCONVERT, SX_BLEND_OPT_EPSILON, SX_BLEND_OPT_CONTROL,
// SX_MRTn_BLEND_OPT), the cases where RB+ must be bypassed with CB_COLOR_CONTROL.DISABLE_DUAL_QUAD, the MALL and cache-policy bits of the
// colour and depth blocks (CB_RMI_GL2_CACHE_CONTROL, DB_RMI_L2_CACHE_CONTROL), the MALL no-allocate encoding of descriptors and the
// BIG_PAGE rule. Pure functions of their arguments.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPipeWrite.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi2x {

inline constexpr uint32_t kColorTargets = 8;

// Write-mask bits of a colour target.
enum ColorWriteBit : uint8_t { kWriteR = 1, kWriteG = 2, kWriteB = 4, kWriteA = 8, kWriteRgba = 15 };

// The blend equation of the API (11.4.1 step 4).
enum class BlendEquation : uint8_t { kAdd, kSubtract, kReverseSubtract, kMin, kMax };

// Blend state of one target. Factors are the hardware BlendOp values (pipe::en::BlendOp, Navi2x.Registers.md).
struct BlendState {
  bool enable = false;
  uint8_t color_src = pipe::en::BlendOp::kBlendOne, color_dst = pipe::en::BlendOp::kBlendZero;
  BlendEquation color_equation = BlendEquation::kAdd;
  uint8_t alpha_src = pipe::en::BlendOp::kBlendOne, alpha_dst = pipe::en::BlendOp::kBlendZero;
  BlendEquation alpha_equation = BlendEquation::kAdd;
};

// One colour target slot as RB+ sees it.
struct ColorTargetState {
  bool bound = false;              // false: a hole (no surface)
  uint8_t format = 0;              // CB_COLORn_INFO.FORMAT (pipe::en::ColorFormat)
  uint8_t swap = 0;                // CB_COLORn_INFO.COMP_SWAP (pipe::en::SurfaceSwap)
  uint8_t number_type = 0;         // CB_COLORn_INFO.NUMBER_TYPE (pipe::en::SurfaceNumber)
  bool force_dst_alpha_1 = false;  // CB_COLORn_ATTRIB.FORCE_DST_ALPHA_1
  uint8_t write_mask = kWriteRgba;
  uint8_t export_format = 0;       // the target's SPI_SHADER_COL_FORMAT nibble (pipe::en::SpiShaderExFormat)
  BlendState blend;
};

// The RB+ registers (11.4.1).
struct RbPlusState {
  uint32_t sx_ps_downconvert_control = 0xFF;   // 11.3: format mapping disabled on all 8 targets
  uint32_t sx_ps_downconvert = 0;
  uint32_t sx_blend_opt_epsilon = 0;
  uint32_t sx_blend_opt_control = 0;
  uint32_t sx_mrt_blend_opt[kColorTargets] = {};
};

// The down-conversion of one bound target and its epsilon (11.4.1 step 2), with the 5_9_9_9 partial-mask rule applied to the mask the
// caller passes. Zero for both when no rule matches.
struct Downconversion {
  uint8_t format = 0;    // pipe::en::SxDownconvertFormat
  uint8_t epsilon = 0;   // pipe::en::SxBlendOptEpsilonMrt0Epsilon
};
Downconversion rb_plus_downconversion(const ColorTargetState& target);

// The 5_9_9_9 write-mask rule (hardware bug of GFX10.3): a mask of exactly RGB becomes RGBA, a mask of exactly A becomes none; any other
// partial mask stays as it is (and gets no down-conversion).
uint8_t rb_plus_9995_write_mask(uint8_t write_mask);

// SX_MRTn_BLEND_OPT of one target (11.4.1 steps 1 to 5; blending off: both combiners "blend disabled").
uint32_t sx_mrt_blend_opt(const BlendState& blend);

// The whole RB+ state of up to eight targets (more are refused: false). With dual-source blending every SX_MRTn_BLEND_OPT is "none".
[[nodiscard]] bool compute_rb_plus(ArrayView<const ColorTargetState> targets, bool dual_source_blend, RbPlusState* out);

// RB+ does not work with dual-source blending, logic operations or the resolve mode: CB_COLOR_CONTROL.DISABLE_DUAL_QUAD (11.4.1).
constexpr bool cb_disable_dual_quad(bool dual_source_blend, bool logic_op, bool resolve) { return dual_source_blend | logic_op | resolve; }

// The four SX registers and SX_MRT0..7_BLEND_OPT as SET_CONTEXT_REG packets.
void emit_rb_plus(AmdCorePm4Writer& w, const RbPlusState& state);

// ---- 11.5 MALL and cache-policy bits.

// The two-bit LLC_NOALLOC of buffer, image and BVH descriptors: (bypass on read << 1) | (bypass on write).
constexpr uint32_t llc_noalloc(bool bypass_read, bool bypass_write) { return uint32_t{bypass_read} << 1 | uint32_t{bypass_write}; }

// BIG_PAGE may be set only when every page backing the resource is at least 64 KiB: the resource stays in VRAM and the smallest PTE
// fragment of its mapping is at least 4 (2^4 x 4 KiB; 9.2). Leaving it 0 is always correct.
constexpr bool big_page_allowed(bool vram_only, uint32_t smallest_fragment) { return vram_only && smallest_fragment >= 4; }

// What the colour and depth blocks are told (11.5, Navi1x.md 11.6).
struct CacheControlRequest {
  bool keep_in_gl2 = false;        // the surfaces are meant to stay in GL2: LRU policies everywhere
  uint32_t render_backends = 0;    // enabled RBs: CMASK and DCC use LRU with 4 or fewer
  // MALL bypass per surface kind (the L3_BYPASS / NOALLOC bits).
  bool color_mall_bypass = false, fmask_mall_bypass = false, cmask_mall_bypass = false, dcc_mall_bypass = false;
  bool z_mall_bypass = false, s_mall_bypass = false, htile_mall_bypass = false, zpcpsd_mall_bypass = false;
  // BIG_PAGE hints (set only when big_page_allowed() holds for the surface).
  bool color_big_page = false, fmask_big_page = false, z_big_page = false, s_big_page = false;
};
uint32_t cb_rmi_gl2_cache_control(const CacheControlRequest& request);
uint32_t db_rmi_l2_cache_control(const CacheControlRequest& request);

}  // namespace hardware::amd_navi2x
