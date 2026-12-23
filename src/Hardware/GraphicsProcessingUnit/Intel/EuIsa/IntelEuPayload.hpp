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

// Thread payloads of the vertex-type and compute-type stages (docs/Hardware/Intel/ExecutionUnitIsa.md 11.12.1 to 11.12.4, 11.12.7 and
// 11.12.8; checklist items H1 and H3): which registers the hardware loads for a thread, computed from the same enables a driver programs
// into the stage state, the r0 and handle-register fields these stages read, and the VUE header (slot 0) of a vertex-type stage's output.
//
// Every layout starts at r0 and counts registers of the generation's size (32 bytes, 64 from Xe2). A block whose feature is off is absent
// (count 0) and everything after it moves down, as the hardware does.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuGeneration.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_eu {

struct PayloadBlock {
  uint16_t first = 0, count = 0;
  constexpr bool present() const { return count != 0; }
  constexpr uint32_t end() const { return uint32_t(first) + count; }
  constexpr bool operator==(const PayloadBlock&) const = default;
};

// The most registers a stage can push as constants or inputs before the payload no longer fits the thread's registers; requests beyond
// it are refused.
inline constexpr uint32_t kMaxPayloadRegisters = 128;

// --- Vertex shader (11.12.1, 11.12.8) ----------------------------------------------------------------------------------------------------

// Gen8 and later, SIMD8: r0, r1 URB output handles (one doubleword per vertex), the pushed constants from r2, then one register per
// delivered component of each vertex element. Gen4 to Gen7, 4x2: r0 (which also carries the URB handles: `urb_handles` absent), the
// constants from r1 (on Gen4 and Gen5 at least one register: `constant_registers` 0 becomes the one register of zeros the compiler must
// push, since an empty push hangs the GPU), then one register per attribute slot (vertex 0 in DW0 to DW3, vertex 1 in DW4 to DW7).
struct VertexPayload {
  PayloadBlock header, urb_handles, constants, attributes;
  uint16_t total = 0;
  constexpr bool operator==(const VertexPayload&) const = default;
};
// `attributes`: delivered components (Gen8 and later) or attribute slots (Gen4 to Gen7).
[[nodiscard]] Optional<VertexPayload> vertex_payload(Generation g, uint32_t constant_registers, uint32_t attributes);
// Gen8 and later: the register of `component` of vertex element `element`, where `element_components[i]` is how many components the
// vertex-fetch state delivers for element i (0 to 4; undelivered components take no register). Empty for an undelivered component.
[[nodiscard]] Optional<uint32_t> vertex_attribute_register(Generation g, const VertexPayload& p, ArrayView<const uint8_t> element_components,
                                                          uint32_t element, uint32_t component);

// --- Tessellation control shader (11.12.2, 11.12.8) --------------------------------------------------------------------------------------

enum class TcsDispatch : uint8_t { SinglePatch, MultiPatch8 };
struct TcsPayloadRequest {
  TcsDispatch mode = TcsDispatch::SinglePatch;
  uint8_t input_vertices = 1;        // input control points, 1 to 32
  bool primitive_id = false;         // multi-patch: the r2 register of primitive IDs (single patch: always in r0 DW1)
  uint32_t constant_registers = 0;
};
// Single patch (Gen7 to Gen12): r0 DW0 the patch's URB output handle, DW1 the primitive ID; r1 to r4 the input control point handles (up to
// 32 doublewords, all four registers always); constants from r5. Multi-patch, 8 patches per thread (Gen12 and later; the only mode from
// Gen12.5): r0; r1 the 8 patch handles; [r2 primitive IDs]; one register of ICP handles per input vertex; constants.
struct TcsPayload {
  PayloadBlock header, patch_handles, primitive_ids, icp_handles, constants;
  uint16_t total = 0;
  constexpr bool operator==(const TcsPayload&) const = default;
};
[[nodiscard]] Optional<TcsPayload> tcs_payload(Generation g, const TcsPayloadRequest& r);
// The register holding the ICP handles of input vertex `vertex`: multi-patch, one register per vertex (the handle of patch p in DW p);
// single patch, register 1 + vertex / 8 (DW vertex % 8).
struct PayloadDword {
  uint16_t reg = 0;
  uint8_t dword = 0;
  constexpr bool operator==(const PayloadDword&) const = default;
};
[[nodiscard]] Optional<PayloadDword> tcs_icp_handle(const TcsPayloadRequest& r, const TcsPayload& p, uint32_t vertex, uint32_t patch = 0);

// A bit field of an r0 (or other payload) doubleword.
struct PayloadField {
  uint8_t reg = 0, dword = 0, low = 0, width = 0;
  constexpr uint32_t mask() const { return width >= 32 ? 0xFFFFFFFFu : ((1u << width) - 1u) << low; }
  constexpr bool operator==(const PayloadField&) const = default;
};
// The instance number of a single-patch TCS thread in r0.2: bits 23:17 on Gen9, 22:16 on Gen11 and Gen12, 7:0 from Gen12.5. Empty before
// Gen9 (the document does not give its position there).
[[nodiscard]] Optional<PayloadField> tcs_instance_field(Generation g);

// --- Tessellation evaluation shader (11.12.3, 11.12.8) -----------------------------------------------------------------------------------

struct TesPayloadRequest {
  uint32_t constant_registers = 0;
  uint32_t input_registers = 0;      // Gen8 and later: pushed patch inputs, in registers
  uint32_t input_slots = 0;          // Gen7 (4x2): pushed input slots, two per register
};
// Gen8 and later (SIMD8): r0 DW0 the patch URB input handle, DW1 the primitive ID; r1, r2, r3 the tessellation coordinates x, y, z (a float
// per vertex); r4 the URB output handles; constants from r5; then the pushed patch inputs. Gen7 (4x2): r0 and r1 (header and URB handles),
// constants, then the pushed inputs, two slots per register.
struct TesPayload {
  PayloadBlock header, coordinates, urb_handles, constants, inputs;
  uint16_t total = 0;
  constexpr bool operator==(const TesPayload&) const = default;
};
[[nodiscard]] Optional<TesPayload> tes_payload(Generation g, const TesPayloadRequest& r);

// --- Geometry shader (11.12.4, 11.12.8) ------------------------------------------------------------------------------------------------

struct GsPayloadRequest {
  bool primitive_id = false;
  bool vertex_handles = true;        // Gen8 and later: the ICP handle registers (Mesa always enables them)
  uint8_t input_vertices = 1;        // 1 to 6 (Gen8+: one handle register per input vertex)
  uint32_t constant_registers = 0;
  uint32_t input_registers = 0;      // Gen8 and later: pushed vertex inputs, in registers
  uint32_t input_slots = 0;          // Gen7 (4x2): pushed input slots, two per register (one with dual-object dispatch)
  bool dual_object = false;          // Gen7
};
// Gen8 and later (SIMD8): r0; r1 per channel the URB output handle (bits 15:0, 23:0 from Xe2) and the instance ID (bits 31:27); [r2
// primitive IDs]; [one register of ICP handles per input vertex]; constants; pushed inputs. Gen7 (4x2): r0 (with the output URB handles);
// [r1 primitive ID]; constants; inputs two slots per register, or one per register with dual-object dispatch, at most 24 registers.
// Gen4 to Gen6 geometry threads are fixed-function kernels (11.12.10): refused here.
struct GsPayload {
  PayloadBlock header, urb_handles, primitive_ids, icp_handles, constants, inputs;
  uint16_t total = 0;
  constexpr bool operator==(const GsPayload&) const = default;
};
[[nodiscard]] Optional<GsPayload> gs_payload(Generation g, const GsPayloadRequest& r);
// Gen8 and later: the URB handle and instance ID fields of a channel's doubleword in r1. Empty before Gen8.
[[nodiscard]] Optional<PayloadField> gs_urb_handle_field(Generation g);
[[nodiscard]] Optional<PayloadField> gs_instance_field(Generation g);

// --- Compute, task, mesh and bindless shaders (11.12.7) ----------------------------------------------------------------------------------

// Registers that a per-channel word vector of `simd` channels takes: one word per channel (two registers for SIMD32 before Xe2).
[[nodiscard]] Optional<uint32_t> word_vector_registers(Generation g, uint32_t simd);

struct ComputePayloadRequest {
  uint8_t simd = 16;                 // 8, 16 or 32 (16 or 32 from Xe2)
  bool local_ids = false;            // Gen12.5 and later: the walker generates the local invocation IDs
  bool stack_ids = false;            // Gen12.5 and later: bindless stack IDs, for kernels that call ray tracing shaders
  uint32_t constant_registers = 0;
};
// Gen7 to Gen12.0: r0, then the pushed constants (the driver pushes the subgroup index and local IDs as constants). Gen12.5 and later:
// r0 (workgroup ID X in DW1, Y in DW6, Z in DW7, the subgroup ID in DW2 bits 7:0); [local invocation IDs X, Y, Z, one word vector each];
// [stack IDs, one word vector]; the inline parameter register (8 doublewords from the walker command); then the constants.
struct ComputePayload {
  PayloadBlock header, local_id[3], stack_ids, inline_data, constants;
  uint16_t total = 0;
  constexpr bool operator==(const ComputePayload&) const = default;
};
[[nodiscard]] Optional<ComputePayload> compute_payload(Generation g, const ComputePayloadRequest& r);

enum class MeshStage : uint8_t { Task, Mesh };
// Gen12.5 and later: r0; the local invocation index X as a word vector (r1, and r2 for SIMD32 before Xe2); the inline parameter register;
// then the constants.
struct MeshPayload {
  PayloadBlock header, local_index, inline_data, constants;
  uint16_t total = 0;
  constexpr bool operator==(const MeshPayload&) const = default;
};
[[nodiscard]] Optional<MeshPayload> mesh_payload(Generation g, MeshStage stage, uint8_t simd, uint32_t constant_registers);

// Gen12.5 and later: r0 (DW3 bits 3:0 the shader type), r1 the stack IDs (one word per channel), r2 the inline parameter (DW0/DW1 the
// global argument pointer, DW2/DW3 the local argument pointer). Empty for a SIMD width whose stack IDs do not fit r1.
struct BindlessPayload {
  PayloadBlock header, stack_ids, inline_data;
  uint16_t total = 0;
  constexpr bool operator==(const BindlessPayload&) const = default;
};
[[nodiscard]] Optional<BindlessPayload> bindless_payload(Generation g, uint8_t simd);

// The r0 fields of 11.12.7. Each is empty where the stage or generation does not have it.
enum class R0Field : uint8_t {
  WorkgroupIdX, WorkgroupIdY, WorkgroupIdZ, SubgroupId,          // compute, Gen12.5 and later
  ExtendedParameter0, OutputUrbOffset, TaskUrbEntryOffset, TaskUrbSliceId, TaskUrbSliceIdValid,   // task and mesh
  NumWorkgroupsX, NumWorkgroupsY, NumWorkgroupsZ, LinearWorkgroupIndex,
  BindlessShaderType,
};
[[nodiscard]] Optional<PayloadField> r0_field(Generation g, R0Field field, MeshStage stage = MeshStage::Mesh);

// --- VUE header (slot 0) and position slots (11.12.8) ----------------------------------------------------------------------------------

struct VueHeader {
  uint32_t x = 0, y = 0, z = 0, w = 0;
  constexpr bool operator==(const VueHeader&) const = default;
};
// Gen4 and Gen5: all zero except W, which holds the point width as unsigned fixed point in bits 18:8 (the float size times 2^11, masked
// with 0x7ff << 8; `point_size_bits` is the IEEE single of the size), the user clip flags (bit i set when clip distance i is negative;
// distances 0 to 3 in bits 3:0, 4 to 7 in bits 7:4) and, on a Gen4 part with the negative-1/W bug, bit 6 when W is negative (the
// caller then also zeroes the NDC position). Empty on other generations.
[[nodiscard]] Optional<VueHeader> vue_header_gen4(Generation g, uint32_t point_size_bits, uint8_t clip_flags, bool negative_w_fixup);
// Gen6 and later: X 0, Y the render target array index, Z the viewport index, W the point size (a float, passed as its bits).
[[nodiscard]] Optional<VueHeader> vue_header_gen6(Generation g, uint32_t render_target_array_index, uint32_t viewport_index, uint32_t point_size_bits);
// The fixed-point point width of the Gen4/5 header from the float's bits: trunc(size x 2^11) & (0x7ff << 8), so sizes of 256 and up wrap
// as the masked conversion does. Empty for a negative size, an infinity or a NaN, whose conversion has no value.
[[nodiscard]] Optional<uint32_t> vue_point_width_fixed(uint32_t point_size_bits);
// The VUE slot of the position: 2 on Gen4 and Gen5 (slot 1 holds the NDC position), 1 from Gen6.
uint32_t vue_position_slot(Generation g);
// Gen4 and Gen5: the NDC position's slot (empty from Gen6).
[[nodiscard]] Optional<uint32_t> vue_ndc_slot(Generation g);

}  // namespace hardware::intel_eu
