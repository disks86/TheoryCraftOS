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

// The per-draw tessellation state of docs/Hardware/AMD/EvergreenNorthernIslands.md 11.12: VGT_SHADER_STAGES_EN and VGT_VTX_CNT_EN
// for the pipeline, VGT_TF_PARAM, VGT_LS_HS_CONFIG, the LDS layout of the patches, SQ_LDS_ALLOC, and the LDS-info constant buffer that
// the vertex, hull and domain shaders read (Mesa's shader ABI). The static GPR split a hull shader needs on Evergreen/BTC is decided
// by AmdEvergreenStartState (AmdEvergreenGprAllocator); the start-state zeroing of the tessellation registers is in build_start_state.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenStartState.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_evergreen::tessellation {

enum class Domain : uint8_t { Isolines = 0, Triangles = 1, Quads = 2 };
enum class Partitioning : uint8_t { Integer = 0, PowerOfTwo = 1, FractionalOdd = 2, FractionalEven = 3 };
enum class Error : uint8_t {
  Ok,
  BadControlPoints,   // 0 or more than 32 input or output control points
  BadPatches,         // 0 or more than 255 patches per thread group
  BadOutputs,         // more than 32 per-vertex or per-patch attributes
  LdsTooLarge,        // the layout does not fit SQ_LDS_ALLOC or the LDS
  BadShape,           // an out-of-range domain or partitioning, or a pipeline shape the stage enables refuse
  NoRoom,             // the register list is full
};
const char* error_name(Error error);

inline constexpr uint32_t kMaxControlPoints = 32;
inline constexpr uint32_t kMaxAttributes = 32;
inline constexpr uint32_t kAttributeBytes = 16;
inline constexpr uint32_t kLdsBytes = 32768;   // 8192 dwords (11.9)

// VGT_TF_PARAM: TYPE, PARTITIONING and TOPOLOGY. Point mode gives points; isolines give lines; triangles and quads give triangles,
// with the API's clockwise order mapped to TRIANGLE_CCW and the default order to TRIANGLE_CW.
uint32_t tf_param(Domain domain, Partitioning partitioning, bool point_mode, bool api_clockwise);

struct Patch {
  uint32_t input_control_points = 0;   // the patch size
  uint32_t ls_outputs = 0;             // vertex-shader (LS) output attributes
  bool hull_shader = false;
  uint32_t output_control_points = 0;  // the hull shader's (ignored without one: the inputs pass through)
  uint32_t hs_vertex_outputs = 0;      // per-vertex hull outputs
  uint32_t hs_patch_outputs = 0;       // per-patch hull outputs (the tessellation levels included)
  uint32_t patches = 1;                // per thread group (Mesa always 1)
};

// Step 4: the layout in bytes.
struct LdsLayout {
  uint32_t input_patch_size = 0, input_vertex_size = 0, input_control_points = 0, output_control_points = 0;
  uint32_t output_patch_size = 0, output_vertex_size = 0, output_patch0_offset = 0, patch_data_offset = 0;
  uint32_t lds_size = 0;
};
[[nodiscard]] Error lds_layout(const Patch& patch, LdsLayout* out);

// Step 3: VGT_LS_HS_CONFIG.
uint32_t ls_hs_config(const LdsLayout& layout, uint32_t patches);
// Step 5: SQ_LDS_ALLOC = LDS size | HS wavefronts << 14, wavefronts = ceil(patches x output control points / (16 x quad pipes)).
uint32_t hs_wavefronts(const AmdEvergreenChip& chip, uint32_t patches, uint32_t output_control_points);
[[nodiscard]] Error sq_lds_alloc(const AmdEvergreenChip& chip, const LdsLayout& layout, uint32_t patches, uint32_t* out);

// Step 6: the LDS-info constant buffer.
inline constexpr uint32_t kLdsInfoDwords = 14;
struct VertexInfo {
  uint32_t vertex_id_base = 0, instance_base = 0, vertex_base = 0, draw_id = 0;
  uint32_t primitive_id_modulo = 0xFFFFFFFFu;
};
// (2^32 / modulo) + 1, or 0 for an all-ones modulo (and for 0, which has no reciprocal).
uint32_t modulo_reciprocal(uint32_t modulo);
[[nodiscard]] bool build_lds_info(const LdsLayout& layout, const VertexInfo& vertex, ArrayView<uint32_t> out);

struct Draw {
  Patch patch;
  Domain domain = Domain::Triangles;
  Partitioning partitioning = Partitioning::Integer;
  bool point_mode = false;
  bool api_clockwise = false;
  bool geometry_shader = false;
};
// Steps 1-5 as register writes: VGT_SHADER_STAGES_EN, VGT_VTX_CNT_EN = 1, VGT_TF_PARAM, VGT_LS_HS_CONFIG, SQ_LDS_ALLOC. `layout`
// receives the layout for the constant buffer.
[[nodiscard]] Error build_draw_state(const AmdEvergreenChip& chip, const Draw& draw, LdsLayout* layout, StateWrites* out);
// A draw without tessellation: VGT_SHADER_STAGES_EN for the shape (with or without a geometry shader), VGT_VTX_CNT_EN (1 when any
// stage bit is set) and SQ_LDS_ALLOC = 0.
[[nodiscard]] bool build_plain_draw_state(bool geometry_shader, StateWrites* out);

}  // namespace hardware::amd_evergreen::tessellation
