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

// The constant file as the compiler and the driver agree to lay it out (docs/Hardware/Qualcomm/Ir3ShaderIsa.md section 11.6), the
// tessellation and geometry constants of 11.3.3, and the A4xx compute registers through which the hardware itself writes the compute
// values into the constant file (11.3.5):
//
// - const_layout(): the areas of 11.6 in their usual order, each only if used, in vec4 units, each starting on the chip's constant
//   upload unit (8 vec4 on A3xx, 4 later) so that the driver can load it with its own packet, the immediates at the first vec4 after all
//   others; the total is checked against the stage's usable constants (section 1.2);
// - the driver-parameter blocks of 11.6 for compute, vertex, tessellation-control and fragment shaders, built from typed values, and
//   their upload with CP_LOAD_STATE6 (A6xx-A8xx);
// - the primitive parameters (strides and the tessellation buffer addresses), the tessellation-factor record of one patch, the header
//   fields that the chained stages decode, and the geometry "vertex flags";
// - the A4xx HLSQ_CL_* registers (local id register and the constant ids of the work-group id, dimension, size and count).
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Layout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Program.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_ir3 {

// --- 11.6 constant areas ---------------------------------------------------------------------------------------------------------------

// In the usual allocation order of 11.6. The order is a convention of the compiler, not of the hardware; a driver reads the offsets the
// compiler reports (ConstLayout), never assumes them.
enum class ConstArea : uint8_t {
  UserConstants,      // push constants / user uniforms
  DynamicDescriptors, // Vulkan dynamic descriptors and inline uniform addresses
  DriverParams,       // stage-specific (driver_param_dwords)
  UboRanges,          // UBO data promoted to constants
  PreambleResults,    // values the preamble computes
  GlobalInline,       // Vulkan inline uniform blocks loaded by the preamble with ldg.k (A7xx gen3+)
  UboPointers,        // A3xx/A4xx: UBO base addresses (the compiler reads UBOs with ldg there)
  TransformFeedback,  // A3xx/A4xx vertex shader: transform-feedback buffer addresses
  PrimitiveParams,    // tessellation and geometry strides (primitive_param_dwords)
  PrimitiveMap,       // varying offsets for local-memory linkage
  BindlessBases,      // descriptor-set base addresses when not read from a UBO
  Immediates,         // instruction immediates that did not fit; always placed after every other area
};
inline constexpr uint32_t kConstAreaCount = 12;
const char* const_area_name(ConstArea area);

struct ConstLayoutRequest {
  Stage stage = Stage::Vertex;
  uint32_t dwords[kConstAreaCount] = {};   // size of each area in dwords; 0 = not used
};

struct ConstLayout {
  uint32_t offset_vec4[kConstAreaCount] = {};   // start of each used area (0 for an unused one)
  uint32_t size_vec4[kConstAreaCount] = {};     // dwords rounded up to vec4
  uint32_t used_vec4 = 0;                       // end of the last area: the value constlen() is computed from
  constexpr bool used(ConstArea a) const { return size_vec4[static_cast<uint32_t>(a)] != 0; }
  constexpr uint32_t offset(ConstArea a) const { return offset_vec4[static_cast<uint32_t>(a)]; }
  constexpr uint32_t size(ConstArea a) const { return size_vec4[static_cast<uint32_t>(a)]; }
};

enum class ConstLayoutStatus : uint8_t {
  Ok,
  AreaNotOnStage,     // an area the stage does not have (driver parameters of DS/GS, primitive data outside VS/HS/DS/GS, TFBO outside VS)
  AreaNotOnChip,      // UBO pointers and TFBO after A4xx, inline uniforms before A7xx gen3
  WrongSize,          // a fixed-size area (driver or primitive parameters) of another size
  TooLarge,           // the areas exceed the stage's usable constants
};
const char* const_layout_status_name(ConstLayoutStatus status);

// Lays the areas out. The usable constants are those of section 1.2 (compute separately); the A6xx pipeline-wide limit and the "safe"
// limit are for constlen() to apply to used_vec4.
[[nodiscard]] ConstLayoutStatus const_layout(const ChipInfo& chip, const ConstLayoutRequest& request, ConstLayout* layout);

// --- 11.6 driver parameters ------------------------------------------------------------------------------------------------------------

// The size of a stage's driver-parameter block in dwords (compute 16, vertex 40, tessellation control 8, fragment 16); 0 for the stages
// that have none (tessellation evaluation, geometry).
constexpr uint32_t driver_param_dwords(Stage stage) {
  return stage == Stage::Compute ? 16 : stage == Stage::Vertex ? 40 : stage == Stage::Hull ? 8 : stage == Stage::Fragment ? 16 : 0;
}

struct ComputeDriverParams {
  uint32_t num_work_groups[3] = {};   // dwords 0-2 (vec4 aligned so an indirect dispatch can copy them)
  uint32_t work_dim = 0;              // 3
  uint32_t base_group[3] = {};        // 4-6
  uint32_t subgroup_size = 0;         // 7
  uint32_t local_size[3] = {};        // 8-10
  uint32_t subgroup_id_shift = 0;     // 11
  uint32_t work_group_id[3] = {};     // 12-14 (15 is padding)
};
struct VertexDriverParams {
  uint32_t draw_id = 0;               // 0
  uint32_t base_vertex = 0;           // 1 (a signed value in two's complement)
  uint32_t base_instance = 0;         // 2
  uint32_t max_vertex_count = 0;      // 3 (transform feedback)
  bool is_indexed = false;            // 4: 0 or ~0
  uint32_t view_index = 0;            // 5 (software multiview)
  uint32_t draw_id_offset = 0;        // 6
  uint32_t clip_planes[8][4] = {};    // 7-38: user clip planes, IEEE bit patterns (39 is padding)
};
struct TessControlDriverParams {
  uint32_t default_outer[4] = {};     // 0-3, IEEE bit patterns
  uint32_t default_inner[2] = {};     // 4-5 (6, 7 padding)
};
struct FragmentDriverParams {
  uint32_t subgroup_size = 0;         // 0
  uint32_t invocation_count = 0;      // 4: fragment invocation count
  uint32_t alpha_to_coverage = 0;     // 5
  uint32_t frag_size[2] = {};         // 8-9
  uint32_t frag_offset[2] = {};       // 10-11
  uint32_t gmem_frag_scale[2] = {};   // 12-13
  uint32_t gmem_frag_offset[2] = {};  // 14-15 (the other dwords are padding)
};

void fill_driver_params(const ComputeDriverParams& params, uint32_t (&out)[16]);
void fill_driver_params(const VertexDriverParams& params, uint32_t (&out)[40]);
void fill_driver_params(const TessControlDriverParams& params, uint32_t (&out)[8]);
void fill_driver_params(const FragmentDriverParams& params, uint32_t (&out)[16]);

// The constant dword an indirect dispatch copies the three work-group counts to: the first dword of the compute driver parameters.
// Empty when the layout has no driver parameters.
[[nodiscard]] Optional<uint32_t> indirect_dispatch_dword(const ConstLayout& layout);

// Loads one area's dwords at its offset with CP_LOAD_STATE6 (A6xx-A8xx), cut at constlen as every constant load is. BadArgument when the
// area is unused or `dwords` is larger than the area.
[[nodiscard]] ProgramStatus write_const_area(const ChipInfo& chip, Stage stage, const ConstLayout& layout, ConstArea area, uint32_t constlen,
                                             ArrayView<const uint32_t> dwords, AdrenoIr3StateSink& sink);

// --- 11.3.3 tessellation and geometry -------------------------------------------------------------------------------------------------

// The primitive-parameter block of a stage in dwords: 4 for VS and GS, 8 for HS and DS, 0 for FS and CS.
constexpr uint32_t primitive_param_dwords(Stage stage) {
  return stage == Stage::Vertex || stage == Stage::Geometry ? 4 : stage == Stage::Hull || stage == Stage::Domain ? 8 : 0;
}

// The local-memory linkage strides of a producer (the VS before HS or GS, or the DS before GS): its output size in dwords (the
// primitive-map stride) and the vertices of one input primitive (patch control points, or the GS input vertices).
// vertex_stride = output_dwords * 4 bytes, primitive_stride = vertex_stride * vertices (ldlw/stlw offsets are in bytes).
struct LinkStrides {
  uint32_t primitive_stride = 0;
  uint32_t vertex_stride = 0;
};
[[nodiscard]] Optional<LinkStrides> link_strides(uint32_t producer_output_dwords, uint32_t vertices_per_primitive);

struct TessBuffers {
  uint64_t tess_param_base = 0;       // per-vertex and per-patch HS outputs (written with stg)
  uint64_t tess_factor_base = 0;      // the tessellation-factor records
};

// VS and GS: uvec4(primitive_stride, vertex_stride, 0, 0) of the producer that feeds the stage's local-memory input (the VS's own
// outputs when it feeds HS or GS; the VS or DS outputs for the GS).
void vs_gs_primitive_params(const LinkStrides& input, uint32_t (&out)[4]);
// HS: uvec4(VS primitive stride, VS vertex stride, HS output size in dwords (one patch's record in the tess-param buffer), patch
// vertices in), then the 64-bit tess-param and tess-factor bases.
// DS: uvec4(DS primitive stride, DS vertex stride (the DS's own outputs, for a GS that follows), HS output size in dwords, HS output
// vertices), then the
// same bases. `hs_output_dwords` is the HS primitive-map stride (PrimitiveMap::stride_dwords of the HS map).
void hs_primitive_params(const LinkStrides& vs, uint32_t hs_output_dwords, uint32_t patch_vertices_in, const TessBuffers& buffers,
                         uint32_t (&out)[8]);
void ds_primitive_params(const LinkStrides& ds, uint32_t hs_output_dwords, uint32_t hs_output_vertices, const TessBuffers& buffers,
                         uint32_t (&out)[8]);

enum class TessPrimitive : uint8_t { Triangles, Quads, Isolines };

// One patch's record in the tessellation-factor buffer: primitive id, then the outer levels, then the inner levels.
struct TessFactorRecord {
  uint32_t outer = 0;                 // outer levels: 3 triangles, 4 quads, 2 isolines
  uint32_t inner = 0;                 // inner levels: 1, 2, 0
  uint32_t stride_bytes = 0;          // (1 + outer + inner) * 4: 20, 28, 12
  uint32_t outer_dword = 1;           // first outer level in the record
  uint32_t inner_dword = 0;           // first inner level (1 + outer)
};
TessFactorRecord tess_factor_record(TessPrimitive primitive);
// Byte offset of a patch's record. Empty when it would not fit in 32 bits.
[[nodiscard]] Optional<uint32_t> tess_factor_offset(TessPrimitive primitive, uint32_t patch_id);

// The registers the chained stages receive their values in (11.3.3), as regids.
inline constexpr uint8_t kRegTessHeader = 0x00;       // VS -> HS: r0.x
inline constexpr uint8_t kRegTessRelPatchId = 0x01;   // VS -> HS: r0.y
inline constexpr uint8_t kRegTessPrimitiveId = 0x02;  // VS -> HS: r0.z (if used)
inline constexpr uint8_t kRegGsHeader = 0x00;         // VS or DS -> GS: r0.x
inline constexpr uint8_t kRegGsPrimitiveId = 0x01;    // VS or DS -> GS: r0.y (if used)
inline constexpr uint8_t kRegGsViewIndex = 0x02;      // VS -> GS: r0.z (multiview)

// A field of a stage header (shift and width), for the bit-field extracts the compiler emits.
struct HeaderField {
  uint8_t shift = 0;
  uint8_t bits = 0;
  constexpr uint32_t take(uint32_t header) const { return (header >> shift) & ((1u << bits) - 1); }
};
inline constexpr HeaderField kHeaderVertexIndex{6, 5};       // [10:6] tessellation and geometry
inline constexpr HeaderField kHeaderInvocationId{11, 5};     // [15:11] tessellation and geometry
inline constexpr HeaderField kHeaderLocalPrimitiveId{0, 6};  // [5:0]
inline constexpr HeaderField kHeaderLocalPrimitiveIdShared{16, 6};  // [21:16]: the HS on chips linking VS -> HS through shared memory
inline constexpr HeaderField kHeaderGsLocalThreadId{16, 10}; // [25:16] geometry: the output vertex this fiber writes
constexpr HeaderField tess_local_primitive_id_field(bool hs_with_tess_use_shared) {
  return hs_with_tess_use_shared ? kHeaderLocalPrimitiveIdShared : kHeaderLocalPrimitiveId;
}

// The geometry "vertex flags" output: the stream number in the low bits and bit 2 marking the first vertex of a new primitive. The other
// bits have no known meaning and are written as 0 (section 19). Empty for a stream above 3.
inline constexpr uint32_t kVertexFlagNewPrimitive = 4;
[[nodiscard]] Optional<uint32_t> gs_vertex_flags(uint32_t stream, bool new_primitive);

// --- 11.3.3 primitive map --------------------------------------------------------------------------------------------------------------

// The per-pipeline table of where each varying slot of a producer lies in local memory (VS/DS/GS producers: ldlw/stlw byte offsets, 16
// bytes per vec4 slot) or in the tess-param buffer (HS producer: dword offsets for ldg/stg; the per-patch slots come first, then each
// per-vertex slot holds that slot for every output vertex). Slots are the compiler's unique varying indices (below kMaxPrimitiveMapSlots).
inline constexpr uint32_t kMaxPrimitiveMapSlots = 45;
inline constexpr uint32_t kPrimitiveMapUnused = 0xffffffffu;

struct PrimitiveMap {
  uint32_t loc[kMaxPrimitiveMapSlots] = {};   // offset of each written slot; kPrimitiveMapUnused otherwise
  uint32_t stride_dwords = 0;            // the producer's output size in dwords (HS: aligned to 16 dwords)
};

struct PrimitiveMapInput {
  Stage producer = Stage::Vertex;        // VS, HS, DS or GS
  ArrayView<const uint8_t> slots;        // the per-vertex slots the producer writes, in allocation order, each once
  uint32_t hs_output_vertices = 0;       // HS only: output control points
  uint32_t hs_patch_slots = 0;           // HS only: per-patch vec4 slots (highest per-patch slot written + 1)
};
[[nodiscard]] bool build_primitive_map(const PrimitiveMapInput& input, PrimitiveMap* map);

// The primitive-map constants of a consumer (HS or GS reading the VS/DS outputs): one dword per slot 0 .. consumer_slots - 1, the
// producer's offset of that slot (0 for a slot the producer does not write). Empty above kMaxPrimitiveMapSlots or a short `out`.
[[nodiscard]] bool primitive_map_constants(const PrimitiveMap& producer, uint32_t consumer_slots, ArrayView<uint32_t> out);

// --- 11.3.5 A4xx compute registers -----------------------------------------------------------------------------------------------------

// The A4xx hardware writes the compute system values itself: the local invocation id into the GPR named by HLSQ_CL_CONTROL_0.LOCALIDREGID
// and the others into the constant file at the 12-bit constant component ids ((vec4 << 2) | component) in the HLSQ_CL_* registers. The
// three fields of unknown purpose (UNK0CONSTID) are pointed at the base-group slot, as Mesa does (fd4_compute.c, section 11.3.5).
inline constexpr uint32_t kA4xxHlsqClControl0 = 0x23d4, kA4xxHlsqClControl1 = 0x23d5, kA4xxHlsqClKernelConst = 0x23d6,
                          kA4xxHlsqClWgOffset = 0x23da;

struct A4xxComputeIds {
  uint8_t local_id_regid = 0;          // LOCALIDREGID[31:24]: x, y, z in three consecutive components
  uint16_t work_group_id = 0;          // WGIDCONSTID[11:0]: x, y, z
  uint16_t work_dim = 0;               // KERNELDIMCONSTID[23:12]
  uint16_t local_size = 0;             // WORKGROUPSIZECONSTID[23:12]: x, y, z
  uint16_t num_work_groups = 0;        // NUMWGCONSTID[23:12]: x, y, z
  uint16_t base_group = 0;             // the three UNK0CONSTID[11:0] fields
};
struct A4xxComputeRegisters {
  uint32_t control0 = 0, control1 = 0, kernel_const = 0, wg_offset = 0;
};
// The values; BadArgument for a constant id whose components (three for the vector ones) leave the constant file, or a local-id register
// that is not three GPR components. A4xx only (A3xx: the registers have no known fields, section 19; A5xx+: driver parameters).
[[nodiscard]] ProgramStatus a4xx_compute_registers(const ChipInfo& chip, const A4xxComputeIds& ids, A4xxComputeRegisters* out);
[[nodiscard]] ProgramStatus write_a4xx_compute_registers(const ChipInfo& chip, const A4xxComputeIds& ids, AdrenoIr3StateSink& sink);

}  // namespace hardware::adreno_ir3
