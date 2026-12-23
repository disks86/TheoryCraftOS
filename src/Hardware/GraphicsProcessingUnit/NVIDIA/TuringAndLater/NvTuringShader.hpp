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

// Shader programs and constant buffers of docs/Hardware/Nvidia/TuringAndLater.md 11.3 and 11.4: the shader program header (SPH
// version 4, both types, every field of the Descriptors companion), binding a 3D pipeline stage, the instruction cache invalidation,
// selecting, loading and binding constant buffers, and the bindless constant buffer handle.
//
// Decisions where 11.3/11.4 are silent (status file): a constant buffer's size is a multiple of 16 bytes (the unit of the QMD's
// SIZE_SHIFTED4) and at most 64 KiB; binding slots are 0 to 15 (the slots 11.2 step 9 unbinds); LOAD_CONSTANT_BUFFER_OFFSET is followed by
// all data words on LOAD_CONSTANT_BUFFER(0) (non-incrementing, as a one-increment run from the offset would deliver them), the offset
// advancing four bytes per word. The SPH fields whose meaning no source gives (SASS_VERSION, the _EXT input maps, the VMAP) are passed through
// as the shader compiler sets them.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_turing {

// ---- Shader program header (11.3, Descriptors "Shader program header (SPH version 4)") ----

inline constexpr uint32_t kNvTuringSphWords = 32;     // 128 bytes
inline constexpr uint32_t kNvTuringSphVersion = 4;    // SM 7.3 and later

enum class NvTuringSphStage : uint8_t { Vertex = 1, TessellationInit = 2, Tessellation = 3, Geometry = 4, Pixel = 5 };

// The common words 0 to 4.
struct NvTuringSphCommon {
  NvTuringSphStage stage = NvTuringSphStage::Vertex;
  uint32_t sass_version = 0;                 // 4 bits
  bool mrt_enable = false;
  bool kills_pixels = false;
  bool does_global_store = false;
  uint32_t stream_out_mask = 0;              // 4 bits
  uint32_t local_memory_low_bytes = 0;       // 24 bits
  uint32_t local_memory_high_bytes = 0;      // 24 bits
  uint32_t per_patch_attribute_count = 0;    // 8 bits
  uint32_t threads_per_input_primitive = 0;  // 8 bits
  uint32_t output_topology = 0;              // 0, or POINTLIST 1, LINESTRIP 6, TRIANGLESTRIP 7
  uint32_t max_output_vertex_count = 0;      // 12 bits
  uint32_t store_req_start = 0;              // 8 bits
  uint32_t store_req_end = 0;                // 8 bits
};

// The named (non-generic) attributes of the input and output maps, one bit each in NvTuringSphMap::system.
enum class NvTuringSphSystemValue : uint8_t {
  VprsTableIndex, PrimitiveId, RtArrayIndex, ViewportIndex, PointSize, PositionX, PositionY, PositionZ, PositionW,
  ColorFrontDiffuseRed, ColorFrontDiffuseGreen, ColorFrontDiffuseBlue, ColorFrontDiffuseAlpha,
  ColorFrontSpecularRed, ColorFrontSpecularGreen, ColorFrontSpecularBlue, ColorFrontSpecularAlpha,
  ColorBackDiffuseRed, ColorBackDiffuseGreen, ColorBackDiffuseBlue, ColorBackDiffuseAlpha,
  ColorBackSpecularRed, ColorBackSpecularGreen, ColorBackSpecularBlue, ColorBackSpecularAlpha,
  ClipDistance0, ClipDistance1, ClipDistance2, ClipDistance3, ClipDistance4, ClipDistance5, ClipDistance6, ClipDistance7,
  PointSpriteS, PointSpriteT, FogCoordinate, TessellationEvaluationPointU, TessellationEvaluationPointV, InstanceId, VertexId,
  ViewportMask, ViewportMask2, Barycentric0, Barycentric1, Barycentric2, Barycentric0W, Barycentric1W, Barycentric2W,
};
inline constexpr uint32_t kNvTuringSphSystemValues = 48;
constexpr uint64_t nv_turing_sph_bit(NvTuringSphSystemValue v) { return uint64_t{1} << static_cast<uint32_t>(v); }

inline constexpr uint32_t kNvTuringSphGenerics = 32;   // generic attributes, four components each
inline constexpr uint32_t kNvTuringSphTextures = 10;   // fixed-function texture coordinates S, T, R, Q

// One map of a type 1 header: the system values, the generic components (bit 4 * attribute + component, component 0 = X) and the
// texture coordinate components (bit 4 * texture + component, S T R Q).
struct NvTuringSphMap {
  uint64_t system = 0;
  uint32_t generic[4] = {};
  uint64_t texture = 0;     // 40 bits
};

// Type 1 (vertex, tessellation, geometry): the input map, the output map and the VMAP.
struct NvTuringSphVtg {
  NvTuringSphCommon common;
  NvTuringSphMap inputs, outputs, vmap;
};

enum class NvTuringSphInterpolation : uint8_t { Unused = 0, Constant = 1, Perspective = 2, ScreenLinear = 3 };

// Type 2 (pixel). `system_inputs` takes only the one-bit inputs of the pixel map (VprsTableIndex to PositionW, the clip distances,
// point sprite, fog, tessellation point, instance and vertex ID); colours, viewport masks and barycentrics have interpolation modes.
struct NvTuringSphPs {
  NvTuringSphCommon common;
  uint64_t system_inputs = 0;
  NvTuringSphInterpolation generic[kNvTuringSphGenerics][4] = {};
  NvTuringSphInterpolation color[8] = {};              // diffuse R G B A, specular R G B A
  NvTuringSphInterpolation texture[kNvTuringSphTextures][4] = {};
  NvTuringSphInterpolation viewport_mask = NvTuringSphInterpolation::Unused, viewport_mask2 = NvTuringSphInterpolation::Unused;
  NvTuringSphInterpolation barycentric[6] = {};        // 0, 1, 2, 0_W, 1_W, 2_W
  uint32_t target_outputs = 0;                         // OMAP_RED..ALPHA(t): bit 4 * target + component
  bool sample_mask_output = false;
  bool depth_output = false;
  bool reads_interlock_ticket = false;
  bool uses_inner_coverage = false;
  // The extension maps, as the compiler sets them.
  uint32_t system_values_a_ext = 0;   // 24 bits
  uint32_t system_values_b_ext = 0;   // 8 bits
  uint32_t generic_ext[4] = {};
  uint32_t color_ext = 0;             // 8 bits: diffuse R G B A, specular R G B A
  uint32_t system_values_c_ext = 0;   // 16 bits
  uint64_t texture_ext = 0;           // 40 bits
  uint32_t viewport_barycentric_ext = 0;   // 8 bits: VIEWPORT_MASK, VIEWPORT_MASK2, BARYCENTRIC0..2, BARYCENTRIC0_W..2_W
};

// Write the 32 words; on failure (a value that does not fit its field, the pixel stage in a type 1 header, a pixel input without a
// one-bit field, an output topology other than 0, 1, 6 or 7) the words are zero.
[[nodiscard]] bool nv_turing_sph_vtg(const NvTuringSphVtg& sph, ArrayView<uint32_t> out);
[[nodiscard]] bool nv_turing_sph_ps(const NvTuringSphPs& sph, ArrayView<uint32_t> out);

// ---- Pipeline stages (11.3) ----

// The six program slots of the 3D class: SET_PIPELINE_SHADER(i) index.
enum class NvTuringPipelineSlot : uint8_t { VertexA = 0, VertexB = 1, TessellationInit = 2, Tessellation = 3, Geometry = 4, Pixel = 5 };
inline constexpr uint32_t kNvTuringPipelineSlots = 6;
// SET_PIPELINE_SHADER TYPE values.
enum class NvTuringPipelineType : uint8_t { VertexCullBeforeFetch = 0, Vertex = 1, TessellationInit = 2, Tessellation = 3, Geometry = 4, Pixel = 5 };

struct NvTuringPipelineStage {
  NvTuringPipelineSlot slot = NvTuringPipelineSlot::VertexB;
  bool enable = true;
  NvTuringPipelineType type = NvTuringPipelineType::Vertex;
  uint64_t header_address = 0;   // the SPH: 128-byte aligned, below 2^40; the code follows 128 bytes later
  uint32_t registers = 0;        // GPRs, 9 bits
  uint32_t binding_group = 0;    // 0 to 4
  uint64_t code_bytes = 0;       // the code after the header (Ampere B and later: the prefetch size)
};
// SET_PIPELINE_SHADER(i) {ENABLE, TYPE}, SET_PIPELINE_REGISTER_COUNT(i), SET_PIPELINE_BINDING(i), SET_PIPELINE_PROGRAM_ADDRESS_A/B(i),
// and from AMPERE_B on SET_PIPELINE_PROGRAM_PREFETCH(i) = min(ceil(code_bytes / 256), 127). A disabled stage writes only
// SET_PIPELINE_SHADER(i) with ENABLE FALSE.
[[nodiscard]] bool nv_turing_bind_pipeline_stage(nv_memfifo::NvMemFifoPushWriter& push, uint16_t threed_class, const NvTuringPipelineStage& stage);
// The prefetch size of 11.3: min(ceil(code_bytes / 256), 127).
[[nodiscard]] uint32_t nv_turing_program_prefetch(uint64_t code_bytes);
// After shader code was written to memory: INVALIDATE_SHADER_CACHES_NO_WFI {INSTRUCTION}, or with `wait` INVALIDATE_SHADER_CACHES
// {INSTRUCTION} (which waits for idle), on the 3D class (subchannel 0) or the compute class (subchannel 1).
[[nodiscard]] bool nv_turing_invalidate_instructions(nv_memfifo::NvMemFifoPushWriter& push, uint16_t cls, bool wait);

// ---- Constant buffers (11.4) ----

inline constexpr uint32_t kNvTuringConstantBufferAlignment = 64;
inline constexpr uint32_t kNvTuringConstantBufferMaxBytes = 0x10000;
inline constexpr uint32_t kNvTuringBindingGroups = 5;
inline constexpr uint32_t kNvTuringConstantBufferSlots = 16;

// SET_CONSTANT_BUFFER_SELECTOR_A = size, B = address high, C = address low. Address 64-byte aligned below 2^40; size a multiple of 16,
// 16 to 64 KiB.
[[nodiscard]] bool nv_turing_select_constant_buffer(nv_memfifo::NvMemFifoPushWriter& push, uint16_t threed_class, uint64_t address,
                                                    uint32_t bytes);
// LOAD_CONSTANT_BUFFER_OFFSET = offset, then the words to LOAD_CONSTANT_BUFFER(0), into the selected buffer through the pipeline.
// `offset` 4-byte aligned; offset + 4 * words at most 64 KiB; 1 or more words.
[[nodiscard]] bool nv_turing_load_constant_buffer(nv_memfifo::NvMemFifoPushWriter& push, uint16_t threed_class, uint32_t offset,
                                                  ArrayView<const uint32_t> words);
// BIND_GROUP_CONSTANT_BUFFER(group) {VALID, SHADER_SLOT}: binds the selected buffer to `slot` of `group` (or unbinds the slot).
[[nodiscard]] bool nv_turing_bind_constant_buffer(nv_memfifo::NvMemFifoPushWriter& push, uint16_t threed_class, uint32_t group, uint32_t slot,
                                                  bool valid);

// The 16-byte bindless constant buffer handle (11.4) for the shaders of `cls` (a 3D or compute class): Turing to Ada bits 44:0 =
// address >> 4, 63:45 = size >> 4; Hopper and later bits 50:0 = address >> 6, 63:51 = size >> 4; the second 64-bit word is zero.
// Address 64-byte aligned (below 2^49, Hopper 2^57), size a multiple of 16 that fits the field. On failure `out` is zero.
[[nodiscard]] bool nv_turing_bindless_constant_buffer(uint16_t cls, uint64_t address, uint32_t bytes, uint32_t (&out)[4]);

}  // namespace hardware::nv_turing
