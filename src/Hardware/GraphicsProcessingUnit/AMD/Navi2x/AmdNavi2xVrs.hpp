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

// Variable-rate shading on GFX10.3 (docs/Hardware/AMD/Navi2x.md 11.11): the 2-bit signed log2 rates, the per-draw rate GE_VRS_RATE, the
// combiner chain of PA_CL_VRS_CNTL (vertex or primitive, HTILE image, sample iteration) and its arithmetic, DB_VRS_OVERRIDE_CNTL, the
// vertex, primitive and ancillary encodings, the 4-bit HTILE rate encoding with a driver-owned HTILE buffer, and the per-chip
// workarounds (no EXPOSE_VRS_PIXELS_MASK and 1x1 for depth/stencil-exporting shaders on Navi 21, 22 and Van Gogh; the coarse-depth fix).
// Pure functions of their arguments.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPipeWrite.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi2x {

// GE_VRS_RATE (uconfig 0x3098C; RATE_X [1:0], RATE_Y [5:4]): 11.11 gives it; the register companion does not list it.
inline constexpr pipe::PipeReg kGeVrsRate{0x3098C, pipe::Space::kUconfig};
inline constexpr pipe::Field kGeVrsRate_RateX{0, 2};
inline constexpr pipe::Field kGeVrsRate_RateY{4, 2};

// A rate per axis as a signed log2: 0 = 1 pixel, 1 = 2 pixels; -2 on X selects supersampling with Y choosing the factor.
struct VrsRate {
  int8_t x = 0, y = 0;
  constexpr bool operator==(const VrsRate& o) const { return x == o.x && y == o.y; }
};
inline constexpr VrsRate kVrs1x1{0, 0}, kVrs2x2{1, 1};

enum class VrsCombiner : uint8_t { kPassthrough = 0, kOverride = 1, kMin = 2, kMax = 3, kSaturate = 4 };
// The Vulkan combiner operation (keep 0, replace 1, min 2, max 3, mul 4) is the hardware value. Empty above 4.
[[nodiscard]] Optional<VrsCombiner> vrs_combiner_from_vulkan(uint32_t op);
// One combiner stage: passthrough keeps `previous`, override takes `source`, min / max per axis, saturate multiplies the rates per axis
// (adds the logs) and clamps to 2 pixels.
VrsRate vrs_combine(VrsCombiner mode, VrsRate previous, VrsRate source);

// The 2-bit two's-complement field of an axis; empty outside -2..1.
[[nodiscard]] Optional<uint32_t> vrs_axis_field(int8_t log2_rate);
// GE_VRS_RATE (needs VGT_DRAW_PAYLOAD_CNTL.EN_VRS_RATE, which the preamble keeps set). Empty for a rate outside -2..1 or the
// supersampling pairs other than X = -2.
[[nodiscard]] Optional<uint32_t> ge_vrs_rate(VrsRate rate);
void emit_ge_vrs_rate(AmdCorePm4Writer& w, VrsRate rate);

// The pipeline's VRS setup.
struct VrsPipelineState {
  VrsCombiner first = VrsCombiner::kPassthrough;    // the pipeline's first combiner: vertex (or primitive with a mesh shader)
  VrsCombiner second = VrsCombiner::kPassthrough;   // the second: the HTILE image
  bool mesh_shader = false;
  bool sample_shading = false;                      // forces 1x1 through the sample-iteration stage
  bool htile_usable = true;                         // false: no HTILE at all (a min/override image combiner becomes passthrough)
  bool ps_writes_sample_mask = false;               // or reads it / uses fragment-shader interlock: full rate
  bool ps_exports_depth_stencil = false;            // full rate on the chips with the depth-export bug
  bool force_coarse = false;                        // debug option: 2x2 everywhere
};
uint32_t pa_cl_vrs_cntl(Chip chip, const VrsPipelineState& state);
uint32_t db_vrs_override_cntl(Chip chip, const VrsPipelineState& state);

// PA_CL_VS_OUT_CNTL bits for the per-vertex rate (USE_VTX_VRS_RATE, VS_OUT_MISC_VEC_ENA, the two combiner bypasses).
uint32_t pa_cl_vs_out_cntl_vrs(bool vertex_rate, bool bypass_vertex_combiner, bool bypass_primitive_combiner);
// The rate in the "misc" position vector's Y channel (X [3:2], Y [5:4]) and in the primitive export (X [29:28], Y [31:30]). Empty outside
// 0..1 per axis (the shader-exported rates are 1 or 2 pixels).
[[nodiscard]] Optional<uint32_t> vrs_vertex_export(VrsRate rate);
[[nodiscard]] Optional<uint32_t> vrs_primitive_export(VrsRate rate);
// The coarse rate in the pixel shader's ancillary VGPR (X [3:2], Y [5:4]).
VrsRate vrs_rate_from_ancillary(uint32_t ancillary);

// HTILE image rates (4-bit encoding: X in [7:6], Y in [11:10]).
inline constexpr uint32_t kHtileVrsClearMask = 0xFFFFF33Fu;
inline constexpr uint32_t kVrsHtile4Bit = pipe::en::VRSHtileEncoding::kVrsHtile4bitEncoding;
// Vulkan's rate texel: X = min(value >> 2, 1), Y = min(value & 3, 1).
VrsRate vrs_rate_from_vulkan_texel(uint32_t value);
// An HTILE word with its rate replaced (read-modify-write) and the word for an HTILE whose depth content is not needed.
[[nodiscard]] Optional<uint32_t> htile_with_rate(uint32_t word, VrsRate rate);
// The registers that point the DB at a driver-owned HTILE buffer (256-byte aligned, below 2^48): DB_Z_INFO.TILE_SURFACE_ENABLE to OR in,
// DB_HTILE_DATA_BASE (>> 8), DB_HTILE_DATA_BASE_HI (>> 40), DB_HTILE_SURFACE (FULL_CACHE | PIPE_ALIGNED | 4-bit encoding).
struct DriverHtile {
  uint32_t db_z_info_bits = 0;
  uint32_t db_htile_data_base = 0;
  uint32_t db_htile_data_base_hi = 0;
  uint32_t db_htile_surface = 0;
};
[[nodiscard]] Optional<DriverHtile> driver_htile(uint64_t address);
// DB_HTILE_SURFACE.VRS_HTILE_ENCODING added to an application depth buffer's value.
uint32_t db_htile_surface_with_vrs(uint32_t db_htile_surface);
// DB_RENDER_OVERRIDE2.FORCE_VRS_RATE_FINE: 1x1 for everything.
inline constexpr uint32_t kForceVrsRateFine = pipe::kDbRenderOverride2_ForceVrsRateFine.mask();

// The coarse-depth bug of Navi 21, 22 and Van Gogh: when ancillary bits [3:2] = 1 the shader uses z + ddx_fine(z) x 0.0625.
inline constexpr uint32_t kVrsCoarseDepthScaleBits = 0x3D800000u;   // 0.0625f
inline bool vrs_needs_coarse_depth_fix(Chip chip) { return vrs_coarse_depth_bug(chip); }

}  // namespace hardware::amd_navi2x
