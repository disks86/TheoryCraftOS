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

// The ray tracing structures of docs/Hardware/Intel/XeHPG.md section 11.5 (3DSTATE_BTD itself is in IntelXeHpgRenderState.hpp, the
// RT_CTRL stack-ID tuning in the workaround tables):
//  - BINDLESS_SHADER_RECORD and the 32-byte shader binding table handles, with the local-argument offsets that make the application's
//    record data start right after the handle;
//  - RT_DISPATCH_GLOBALS, the scratch layout of a ray tracing pipeline (hot zones, hardware ray stacks, software stacks) and the ray
//    query buffer with its two globals for SIMD32;
//  - the addressing formulas shaders and the traversal unit share (DSS ID from sr0, asynchronous and synchronous stack IDs, stack, hot
//    zone and software stack addresses);
//  - the raygen trampoline launch: the local group shape, the inline parameters and the COMPUTE_WALKER;
//  - the acceleration structure format: internal nodes with their conservative 8-bit quantization (integer arithmetic on IEEE-754 bit
//    patterns: the AArch64 kernel has no floating-point registers and the RISC-V / LoongArch kernels no soft-float library), quad,
//    procedural and instance leaves, the primitive leaf descriptor;
//  - the run-time records: MemRay (written by software), MemHit (written by the hardware, decoded), the traversal stack (decoded and
//    re-encoded bit-exactly), committing a hit, ray query start and end;
//  - the two shader messages (trace ray, bindless spawn / retire): shared function, descriptor bits and payload words, and the hit
//    shader type of the bindless thread payload.
//
// Every float crosses this interface as its IEEE-754 binary32 bit pattern (uint32_t). Every encoder checks each value against its field
// and the rules of 11.5 before it writes, and writes all of its output or nothing.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgRenderState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgTopology.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xehpg {

// --- BINDLESS_SHADER_RECORD (8 bytes).

enum class XeHpgBtdSimd : uint8_t { Simd16 = 0, Simd8 = 1 };   // bit 4 "dispatch mode"
struct XeHpgShaderRecord {
  uint32_t kernel_start = 0;      // offset from the instruction base, 64-byte aligned (bits 31:6)
  uint8_t local_argument_offset = 0;  // in 8-byte units from the start of this record, 0 to 7
  bool push_constants = false;    // bit 3: the hardware pushes 8 dwords of the local arguments (Mesa leaves it clear)
  XeHpgBtdSimd simd = XeHpgBtdSimd::Simd16;
};
// BadArgument for a misaligned kernel start or an offset above 7.
[[nodiscard]] XeHpgStatus encode_shader_record(const XeHpgShaderRecord& record, uint64_t* out);
// Invalid when the reserved bit 5 or dword 1 is set.
[[nodiscard]] XeHpgStatus decode_shader_record(uint64_t value, XeHpgShaderRecord* out);
// The local argument pointer the hardware hands the thread (r2 dwords 2-3): the record's address plus 8 * offset.
constexpr uint64_t local_argument_address(uint64_t record_address, uint8_t local_argument_offset) {
  return record_address + 8u * local_argument_offset;
}

// --- Shader binding table handles (32 bytes each).

inline constexpr uint32_t kSbtHandleBytes = 32;
struct XeHpgSbtHandle {
  uint8_t bytes[kSbtHandleBytes] = {};
};
// One shader of a handle. `present` false writes a null record (0): a missing miss / callable / closest-hit shader, or a missing any-hit
// shader, which this family's hardware skips by itself (11.5).
struct XeHpgShaderRef {
  bool present = false;
  uint32_t kernel_start = 0;
  XeHpgBtdSimd simd = XeHpgBtdSimd::Simd16;
};
enum class XeHpgHitGroupKind : uint8_t { Triangles, Procedural };
// Local-argument offsets that point every record at handle + 32 (the application's record data): 4 for a record at byte 0, 3 at byte 8.
inline constexpr uint8_t kLocalArgumentOffsetAt0 = 4;
inline constexpr uint8_t kLocalArgumentOffsetAt8 = 3;
// General handle (raygen, miss, callable): the record at bytes 0-7, the rest zero.
[[nodiscard]] XeHpgStatus encode_general_handle(const XeHpgShaderRef& shader, XeHpgSbtHandle* out);
// Hit group: closest-hit at bytes 0-7, any-hit (triangles) or intersection (procedural) at bytes 8-15. A procedural group needs its
// intersection shader (BadArgument without it).
[[nodiscard]] XeHpgStatus encode_hit_group_handle(XeHpgHitGroupKind kind, const XeHpgShaderRef& closest_hit, const XeHpgShaderRef& second,
                                                  XeHpgSbtHandle* out);

// --- RT_DISPATCH_GLOBALS (80 bytes, 64-byte aligned).

inline constexpr uint32_t kRtGlobalsBytes = 80;
inline constexpr uint32_t kRtGlobalsAlignment = 64;
inline constexpr uint32_t kRtMaxBvhLevels = 2;   // top level + bottom level: the stacks hold two MemRay records
struct XeHpgShaderTable {
  uint64_t base = 0;              // 48 bits
  uint16_t stride = 0;            // bytes
};
struct XeHpgRtGlobals {
  uint64_t mem_base = 0;          // start of the hardware ray stacks (48 bits)
  uint64_t call_stack_handler = 0;// a shader record run when a shader returns with an empty stack (48 bits)
  uint32_t async_stack_bytes = 0; // a multiple of 64 (written in 64-byte units)
  uint32_t stacks_per_dss = 0;    // Num DSS RT Stacks, 1 to 65535
  bool depth_test_less_equal = false;
  XeHpgShaderTable hit_group, miss, callable;
  uint32_t sw_stack_bytes = 0;    // a multiple of 64 (written in 64-byte units)
  uint32_t launch[3] = {1, 1, 1}; // width, height, depth
  uint64_t resume_shader_table = 0;
};
struct XeHpgRtGlobalsImage {
  uint32_t dwords[kRtGlobalsBytes / 4] = {};
};
// BadArgument for an address at or above 2^48, a size that is not a multiple of 64 or a stack count outside 1..65535.
[[nodiscard]] XeHpgStatus encode_rt_globals(const XeHpgRtGlobals& globals, XeHpgRtGlobalsImage* out);

// --- Scratch layout of a ray tracing pipeline (brw_rt.h): N = DSS ID bound * stack IDs per DSS.

inline constexpr uint32_t kRtHotZoneBytes = 16;
inline constexpr uint32_t kRtHardwareStackBytes = 320;   // 2 * 32 hit, 2 * 64 ray, 2 * 32 traversal, 2 * 32 hit attributes (64-aligned)
struct XeHpgRtScratchLayout {
  uint32_t stack_ids = 0;          // N
  uint64_t hot_zone_bytes = 0;     // 16 * N, from offset 0
  uint64_t mem_base_offset = 0;    // = hot_zone_bytes: what RT_DISPATCH_GLOBALS.mem_base points at
  uint32_t hw_stack_bytes = 0;     // 320
  uint64_t sw_stack_offset = 0;    // mem_base_offset + N * 320
  uint32_t sw_stack_bytes = 0;     // the software stack size rounded to 64, plus 64 when that is a power of two above 64
  uint64_t total_bytes = 0;
};
// DSS ID bound of a GT: the highest DSS number + 1 (0 for an empty topology). The same bound sizes the BTD buffer (btd_buffer_bytes).
uint32_t rt_dss_id_bound(const XeHpgTopology& topology);
// BadArgument for a bound of 0 or above 32, a stack count of 0 or above 65535, or a size that overflows.
[[nodiscard]] XeHpgStatus plan_rt_scratch(uint32_t dss_id_bound, uint32_t stacks_per_dss, uint32_t sw_stack_bytes, XeHpgRtScratchLayout* out);
// The globals' stack fields for a planned scratch buffer at `scratch_address`: mem_base, async_stack_bytes, stacks_per_dss and
// sw_stack_bytes (the other fields are left as they are).
[[nodiscard]] XeHpgStatus apply_rt_scratch(const XeHpgRtScratchLayout& layout, uint32_t stacks_per_dss, uint64_t scratch_address,
                                           XeHpgRtGlobals* globals);

// --- The ray query buffer: synchronous stacks of 256 bytes addressed downwards from Mem Base Address.

inline constexpr uint32_t kRayQueryStackBytes = 256;     // 2 * 32 hit + 2 * (64 + 32) per level
inline constexpr uint32_t kRayQueryStacksPerDss = 2048;  // SyncStackID is 11 bits
inline constexpr uint32_t kRayQuerySecondGlobalsOffset = 128;   // SIMD32: lanes 16 to 31 use the globals 128 bytes further on
struct XeHpgRayQueryLayout {
  uint64_t half_bytes = 0;         // DSS ID bound * 2048 * 256
  uint64_t total_bytes = 0;        // two halves (lanes 0-15 and 16-31)
  uint64_t mem_base_offset[2] = {};// the end of each half
};
[[nodiscard]] XeHpgStatus plan_ray_query_buffer(uint32_t dss_id_bound, XeHpgRayQueryLayout* out);
// The two RT_DISPATCH_GLOBALS of a ray query buffer at `buffer_address` (Num DSS RT Stacks 2048, stack size 256 bytes, mem base at the
// end of each half); `shadow_buffer` goes into the Resume Shader Table field, which the hardware does not use for synchronous traces.
[[nodiscard]] XeHpgStatus encode_ray_query_globals(const XeHpgRayQueryLayout& layout, uint64_t buffer_address, uint64_t shadow_buffer,
                                                   XeHpgRtGlobalsImage out[2]);

// --- Addressing shared by shaders and the traversal unit.

// DSS ID: slice * 4 + dual subslice = sr0 bits 13:9.
constexpr uint32_t rt_dss_id(uint32_t sr0) { return (sr0 >> 9) & 0x1Fu; }
// SyncStackID: bits 3:0 the SIMD lane (0 to 15), 6:4 sr0 bits 2:0, 8:7 sr0 bits 5:4, 9 sr0 bit 8, 10 sr0 bit 7.
constexpr uint32_t rt_sync_stack_id(uint32_t sr0, uint32_t lane) {
  return (lane & 0xFu) | ((sr0 & 7u) << 4) | (((sr0 >> 4) & 3u) << 7) | (((sr0 >> 8) & 1u) << 9) | (((sr0 >> 7) & 1u) << 10);
}
// The asynchronous stack ID: DSS ID * Num DSS RT Stacks + stack ID. BadArgument for a stack ID at or above the count, a DSS ID above 31.
[[nodiscard]] XeHpgStatus rt_async_stack_id(uint32_t dss_id, uint32_t stack_id, uint32_t stacks_per_dss, uint32_t* out);
// Mem Base Address + async ID * Async RT Stack Size.
[[nodiscard]] XeHpgStatus rt_async_stack_address(const XeHpgRtGlobals& globals, uint32_t dss_id, uint32_t stack_id, uint64_t* out);
// Mem Base Address - (DSS ID * Num DSS RT Stacks + SyncStackID + 1) * 256.
[[nodiscard]] XeHpgStatus rt_sync_stack_address(const XeHpgRtGlobals& globals, uint32_t dss_id, uint32_t sync_stack_id, uint64_t* out);
// Mem Base Address - 16 * (bound * stacks) + 16 * async ID.
[[nodiscard]] XeHpgStatus rt_hot_zone_address(const XeHpgRtGlobals& globals, uint32_t dss_id_bound, uint32_t dss_id, uint32_t stack_id,
                                              uint64_t* out);
// Mem Base Address + bound * stacks * Async RT Stack Size + async ID * SW Stack Size.
[[nodiscard]] XeHpgStatus rt_sw_stack_address(const XeHpgRtGlobals& globals, uint32_t dss_id_bound, uint32_t dss_id, uint32_t stack_id,
                                              uint64_t* out);
// The first 16 bytes of a software stack frame: the resume shader record address (offset 0) and the call-data pointer (offset 8).
inline constexpr uint32_t kSwFrameResumeRecordOffset = 0;
inline constexpr uint32_t kSwFrameCallDataOffset = 8;

// --- Offsets inside one asynchronous (320-byte) or synchronous (256-byte) stack.

inline constexpr uint32_t kStackCommittedHit = 0;
inline constexpr uint32_t kStackPotentialHit = 32;
inline constexpr uint32_t kStackRay0 = 64;           // MemRay of BVH level 0 (world)
inline constexpr uint32_t kStackRay1 = 128;          // MemRay of BVH level 1 (object)
inline constexpr uint32_t kStackTraversal = 192;     // two 32-byte traversal stacks
inline constexpr uint32_t kStackCommittedAttributes = 256;   // asynchronous stacks only (software)
inline constexpr uint32_t kStackPotentialAttributes = 288;

// --- Tracing: the raygen trampoline.

// The local group of the trampoline: x = 8, y = 64 (x = 256, y = 1 for a launch of height 1), z = 1, halved (the larger of x and y first,
// y on a tie) until x * y <= max_invocations. BadArgument for max_invocations of 0 or above 1024.
[[nodiscard]] XeHpgStatus trace_group_shape(uint32_t height, uint32_t max_invocations, uint32_t shape[3]);
struct XeHpgTrampolineParams {
  uint64_t globals_address = 0;   // RT_DISPATCH_GLOBALS, 64-byte aligned
  uint64_t raygen_record = 0;     // the raygen BINDLESS_SHADER_RECORD, 8-byte aligned
  bool indirect = false;          // the trampoline reads the launch size from the globals' launch fields written by the GPU
  uint8_t local_log2[3] = {};     // log2 of the local group size in X, Y, Z
};
// The 8 inline dwords: 0-1 globals, 2-3 raygen record, 4 bits 7:0 the indirect flag and bits 15:8, 23:16, 31:24 log2 X, Y, Z, 5-7 zero.
[[nodiscard]] XeHpgStatus encode_trampoline_params(const XeHpgTrampolineParams& params, uint32_t out[8]);
struct XeHpgTraceLaunch {
  XeHpgKernel trampoline;         // the trampoline kernel (compiled by the shader compiler)
  uint32_t simd = 16;             // the trampoline's SIMD width
  uint32_t max_invocations = 0;   // its thread limit (local group size), at most 1024
  uint64_t globals_address = 0;
  uint64_t raygen_record = 0;
  uint32_t launch[3] = {1, 1, 1}; // direct launches
  bool indirect = false;
  uint64_t group_counts_address = 0;   // indirect launches: three dwords of group counts the GPU wrote (MI_LOAD_REGISTER_MEM)
  XeHpgPostSync post_sync;
};
// A direct launch: COMPUTE_WALKER with group counts ceil(launch / shape). An indirect launch: the group counts loaded from
// `group_counts_address`, then the walker with Indirect Parameter Enable. BadArgument for a zero launch dimension or anything the
// walker refuses; NoSpace.
[[nodiscard]] XeHpgStatus emit_trace_rays(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w, const XeHpgTraceLaunch& launch);

// --- Acceleration structure (BVH) format. All nodes are 64-byte blocks.

inline constexpr uint32_t kBvhBlockBytes = 64;
inline constexpr uint32_t kBvhHeaderBytes = 256;    // the root node is at byte 256 of the structure
inline constexpr uint32_t kBvhMaxChildren = 6;
enum class XeHpgNodeType : uint8_t { Internal = 0, Instance = 1, Procedural = 3, Quad = 4, Invalid = 7 };
struct XeHpgBvhBlock {
  uint8_t bytes[kBvhBlockBytes] = {};
};
// A child box: min x, y, z then max x, y, z as binary32 bit patterns.
struct XeHpgAabb {
  uint32_t min[3] = {};
  uint32_t max[3] = {};
};
struct XeHpgBvhChild {
  XeHpgAabb box;
  XeHpgNodeType type = XeHpgNodeType::Internal;   // in a mixed node: the child's type; otherwise it must be the node's type
  uint8_t blocks = 1;             // 1 (internal, procedural), 2 (instance), 1 to 3 (quad leaf list)
  uint8_t start_primitive = 0;    // 0 to 15, written in a node whose children are all leaves of its type
};
struct XeHpgInternalNode {
  int32_t child_block_offset = 0; // from this node to its first child, in 64-byte blocks
  XeHpgNodeType node_type = XeHpgNodeType::Internal;   // Internal = mixed children
  uint8_t node_mask = 0xFF;
  uint32_t child_count = 0;       // 1 to 6; unused slots are marked invalid
  XeHpgBvhChild children[kBvhMaxChildren];
};
// Encodes the node: `lower` is the smallest corner of the children, each axis's exponent the smallest that makes the node's extent fit
// 255 grid cells and keeps a cell at least one unit in the last place of `lower` (cells finer than that cannot be added to it in
// binary32), the quantized bounds rounded outwards (floor for the minimum, ceil for the maximum) so every child box lies inside its
// quantized box. BadArgument for a NaN or infinity, a minimum above its maximum, an extent beyond 255 * 2^119, a child count outside
// 1..6, a block count or type that breaks the rules above.
[[nodiscard]] XeHpgStatus encode_internal_node(const XeHpgInternalNode& node, XeHpgBvhBlock* out);
// The box a child slot stands for, as the traversal unit decodes it: lower + q * 2^(exp - 8), as exact (value, exponent) pairs for the
// tests: min_mantissa[a] * 2^min_exponent[a] and max_mantissa[a] * 2^max_exponent[a]. False for an unused slot.
struct XeHpgDecodedBounds {
  int64_t lower_q[3] = {}, upper_q[3] = {};
  int32_t exponent[3] = {};
  uint32_t lower[3] = {};         // the node origin (binary32 bits)
};
[[nodiscard]] bool decode_internal_child(const XeHpgBvhBlock& node, uint32_t slot, XeHpgDecodedBounds* out);

// Primitive leaf descriptor (first 8 bytes of quad and procedural leaves).
struct XeHpgLeafDescriptor {
  uint32_t shader_index = 0;      // 24 bits (Mesa: the geometry index)
  uint8_t geometry_mask = 0xFF;
  uint32_t geometry_index = 0;    // 24 bits
  bool disable_opacity_culling = false;
  bool opaque = false;
};
[[nodiscard]] XeHpgStatus encode_leaf_descriptor(const XeHpgLeafDescriptor& descriptor, uint32_t out[2]);

struct XeHpgQuadLeaf {
  XeHpgLeafDescriptor descriptor;
  uint32_t primitive_index0 = 0;
  uint16_t primitive_delta = 0;   // second triangle's index minus the first's (0 for a single triangle)
  uint8_t j[3] = {0, 0, 0};       // the second triangle's vertices among the four, 0 to 3 each (all 0 for a single triangle)
  bool last = true;               // the final block of a leaf list
  uint32_t vertex[4][3] = {};     // binary32 bits; vertices 0 to 2 the first triangle, 3 the second's extra vertex
};
[[nodiscard]] XeHpgStatus encode_quad_leaf(const XeHpgQuadLeaf& leaf, XeHpgBvhBlock* out);
// A single triangle: delta 0, the second triangle's indices 0, the fourth vertex zero, "last" set.
[[nodiscard]] XeHpgStatus encode_triangle_leaf(const XeHpgLeafDescriptor& descriptor, uint32_t primitive_index, const uint32_t vertex[3][3],
                                               XeHpgBvhBlock* out);

inline constexpr uint32_t kProceduralLeafMaxPrimitives = 13;
// Procedural leaf: descriptor, dword 2 = the primitive count in bits 3:0 and the "last" bit of the final primitive (bit 31 - (n - 1);
// Mesa's one-primitive leaf: 0x80000001), the primitive indices in dwords 3 to 15. BadArgument for 0 or more than 13 primitives.
[[nodiscard]] XeHpgStatus encode_procedural_leaf(const XeHpgLeafDescriptor& descriptor, ArrayView<const uint32_t> primitives, XeHpgBvhBlock* out);

// Instance flags (bits 55:48 of bytes 8-15).
inline constexpr uint8_t kInstanceTriangleCullDisable = 0x01;
inline constexpr uint8_t kInstanceFrontCounterClockwise = 0x02;
inline constexpr uint8_t kInstanceForceOpaque = 0x04;
inline constexpr uint8_t kInstanceForceNonOpaque = 0x08;
struct XeHpgInstanceLeaf {
  uint8_t instance_mask = 0xFF;
  uint32_t hit_group_contribution = 0;   // 24 bits
  bool disable_opacity_culling = false;
  bool opaque = false;
  uint64_t blas_address = 0;      // the bottom-level structure's header (the root is at + 256), below 2^48 - 256, 64-byte aligned
  uint8_t flags = 0;              // the kInstance* flags
  bool blas_all_opaque = false;   // adds "force opaque" when neither force flag is given (as Mesa does)
  uint32_t world_to_object[3][3] = {};   // columns vx, vy, vz (binary32 bits)
  uint32_t world_to_object_p[3] = {};
  uint32_t object_to_world[3][3] = {};
  uint32_t object_to_world_p[3] = {};
  uint32_t instance_id = 0;       // the application's custom index
  uint32_t instance_index = 0;
};
// Two blocks (128 bytes).
[[nodiscard]] XeHpgStatus encode_instance_leaf(const XeHpgInstanceLeaf& leaf, XeHpgBvhBlock out[2]);

// --- MemRay (64 bytes, written by software before a trace).

inline constexpr uint16_t kRayForceOpaque = 0x1, kRayForceNonOpaque = 0x2, kRayTerminateOnFirstHit = 0x4, kRaySkipClosestHit = 0x8,
                          kRayCullBackFacing = 0x10, kRayCullFrontFacing = 0x20, kRayCullOpaque = 0x40, kRayCullNonOpaque = 0x80,
                          kRaySkipTriangles = 0x100, kRaySkipProcedural = 0x200;
struct XeHpgMemRay {
  uint32_t origin[3] = {}, direction[3] = {};
  uint32_t t_near = 0, t_far = 0;
  uint64_t root_node = 0;         // acceleration structure address + 256, 48 bits
  uint16_t flags = 0;             // kRay*
  uint64_t hit_group_base = 0;    // hit group table base + SBT offset * stride, 48 bits
  uint16_t hit_group_stride = 0;
  uint64_t miss_record = 0;       // 48 bits
  uint8_t shader_index_multiplier = 0;  // 0 to 15 (bits 11:8 of bytes 54-55)
  uint64_t instance_leaf = 0;     // 48 bits (0 in the level-0 ray)
  uint8_t mask = 0xFF;
};
// `ray_query`: only bytes 0 to 39 and 56 to 63 are written (bytes 40 to 55 of `out` are left as they are).
[[nodiscard]] XeHpgStatus encode_mem_ray(const XeHpgMemRay& ray, bool ray_query, ArrayView<uint8_t> out);

// --- MemHit (32 bytes, written by the hardware).

struct XeHpgMemHit {
  uint32_t t = 0, u = 0, v = 0;   // binary32 bits (a procedural hit keeps the hit kind in u)
  uint16_t primitive_delta = 0;
  bool valid = false;
  uint8_t leaf_type = 0;          // 3 procedural, 4 quad
  uint8_t primitive_in_leaf = 0;
  uint8_t bvh_level = 0;
  bool front_face = false;
  bool done = false;
  uint64_t primitive_leaf = 0;    // address (the 42-bit field * 64, sign-extended from bit 47)
  uint64_t instance_leaf = 0;
};
// BadArgument for fewer than 32 bytes. The hit-group pointer halves are not decoded (11.5: the sources disagree on their units).
[[nodiscard]] XeHpgStatus decode_mem_hit(ArrayView<const uint8_t> in, XeHpgMemHit* out);
// A leaf field to an address: * 64, the low 48 bits, sign-extended from bit 47.
constexpr uint64_t rt_leaf_address(uint64_t field42) {
  const uint64_t a = ((field42 & ((uint64_t{1} << 42) - 1u)) << 6) & ((uint64_t{1} << 48) - 1u);
  return (a & (uint64_t{1} << 47)) ? (a | 0xFFFF000000000000ull) : a;
}
// Committing the potential hit from software: the 32 bytes at offset 32 copied to offset 0 with the valid bit set. `stack` is one ray
// stack (at least 64 bytes).
[[nodiscard]] XeHpgStatus rt_commit_potential_hit(ArrayView<uint8_t> stack);
// A ray query starts with dword 3 of both MemHit records 0, and software marks it finished with bit 28 of the potential hit's dword 3.
[[nodiscard]] XeHpgStatus ray_query_initialize(ArrayView<uint8_t> stack);
[[nodiscard]] XeHpgStatus ray_query_mark_done(ArrayView<uint8_t> stack);

// --- Traversal stack (32 bytes): decoded and re-encoded bit for bit so that ray state can be saved and restored.

struct XeHpgTraversalStack {
  uint8_t depth = 0;              // 5 bits
  uint32_t restart_trail[3] = {}; // low, middle, high 29 bits
  bool last_child[4] = {};        // bit 63 (entry 0), bits 31:29 of bytes 8-11 (entries 1 to 3)
  uint32_t entry[4] = {};         // the short stack dwords: bits 30:0 signed block offset from the root, bit 31 "last child"
  uint8_t node_info[4] = {};      // bits 2:0 node type, bit 3 parent, bits 7:4 current primitive
};
[[nodiscard]] XeHpgStatus decode_traversal_stack(ArrayView<const uint8_t> in, XeHpgTraversalStack* out);
[[nodiscard]] XeHpgStatus encode_traversal_stack(const XeHpgTraversalStack& stack, ArrayView<uint8_t> out);
// A short-stack entry's node offset (bits 30:0, signed).
constexpr int32_t rt_short_stack_offset(uint32_t entry) { return static_cast<int32_t>(entry << 1) >> 1; }

// --- Shader messages.

inline constexpr uint8_t kSfidBindlessThreadDispatch = 7;
inline constexpr uint8_t kSfidRayTraceAccelerator = 8;
enum class XeHpgTraceControl : uint8_t { Initial = 0, Instance = 1, Commit = 2, Continue = 3 };
enum class XeHpgRtMessage : uint8_t { TraceRay, BindlessSpawn, BindlessRetire };
struct XeHpgSendMessage {
  uint8_t sfid = 0;
  uint32_t descriptor = 0;        // bit 8 SIMD16, bits 17:14 the message type (no header)
};
// SIMD 8 or 16 (BadArgument otherwise).
[[nodiscard]] XeHpgStatus rt_message(XeHpgRtMessage message, uint32_t simd, XeHpgSendMessage* out);
// The trace-ray second payload dword of one lane: bits 2:0 the BVH level (0 or 1), 10:8 the control, 26:16 the stack ID (at most 2047).
[[nodiscard]] XeHpgStatus trace_ray_payload(uint32_t bvh_level, XeHpgTraceControl control, uint32_t stack_id, uint32_t* out);
// The first payload register of a trace (dwords 0-1 the globals, dword 4 = 1 for a synchronous trace) or of a bindless spawn / retire
// (dwords 0-1 the global argument address; retire: dword 0 = 1). Eight dwords.
[[nodiscard]] XeHpgStatus rt_first_payload(XeHpgRtMessage message, uint64_t globals_address, bool synchronous, uint32_t out[8]);
// The hit shader type of a bindless thread (r0 dword 3 bits 3:0).
enum class XeHpgHitShader : uint8_t { AnyHit = 0, ClosestHit = 1, Miss = 2, Intersection = 3 };
[[nodiscard]] XeHpgStatus decode_hit_shader_type(uint32_t r0_dword3, XeHpgHitShader* out);

}  // namespace hardware::intel_xehpg
