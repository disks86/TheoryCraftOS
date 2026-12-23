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

// The draw-time facts of docs/Hardware/Intel/Gen8Broadwell.md 11.5, the scratch encoding of 11.6 and the depth PMA fix of 16.3:
//
//  - the per-thread scratch field (1 KiB << n) and the buffer a stage needs for it;
//  - VERTEX_BUFFER_STATE, 3DSTATE_VERTEX_BUFFERS and 3DSTATE_INDEX_BUFFER with the limits of 11.5, and the VF cache key tracker that
//    invalidates the vertex-fetch cache when a slot's address bits 47:32 change;
//  - 3DPRIMITIVE, direct, indirect (the 3DPRIM_* registers loaded by MI_LOAD_REGISTER_MEM) and predicated;
//  - the depth, HiZ, stencil and clear-parameter packets sent together, with the stencil pitch doubled;
//  - the HiZ operation sequence (depth / stencil clear, depth resolve, HiZ resolve) closed by a zeroed 3DSTATE_WM_HZ_OP, and the D16
//    partial-clear alignment;
//  - the Broadwell PS invocation count correction;
//  - the PMA fix condition and the CACHE_MODE_1 change sequence.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8PipeControl.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen8 {

// ---------------------------------------------------------------- 11.6 scratch
inline constexpr uint32_t kScratchMinBytes = 1u << 10, kScratchMaxBytes = 2u << 20;
// The per-thread scratch field for `bytes` per thread: n with 1 KiB << n == bytes (0 to 11). False for a size that is not a power of two
// between 1 KiB and 2 MiB.
[[nodiscard]] bool gen8_scratch_field(uint32_t bytes, uint32_t* field);
// The scratch buffer a stage needs: bytes per thread x the threads it may run. False on overflow or a zero thread count.
[[nodiscard]] bool gen8_scratch_buffer_bytes(uint32_t bytes_per_thread, uint32_t threads, uint64_t* total);

// ---------------------------------------------------------------- 11.5 vertex and index buffers
inline constexpr uint32_t kMaxVertexBuffers = 33, kMaxVertexElements = 34;
inline constexpr uint32_t kMaxVertexPitch = 2048, kMaxVertexElementOffset = 2047;

struct Gen8VertexBuffer {
  uint32_t index = 0;    // 0 to 32
  uint32_t pitch = 0;    // bytes, 0 to 2048
  bool null = false;     // a null vertex buffer (reads give 0)
  uint32_t mocs = 0;     // non-zero
  uint64_t address = 0;  // 48-bit graphics address
  uint32_t size = 0;     // bytes
};
// One VERTEX_BUFFER_STATE (address-modify enable always set, 11.5). False for a value against the limits.
[[nodiscard]] bool gen8_vertex_buffer_state(const Gen8VertexBuffer& buffer, uint32_t (&dwords)[4]);
// 3DSTATE_VERTEX_BUFFERS with 1 to 33 buffers. BadArgument for a buffer against the limits or two with one index.
[[nodiscard]] MemStatus emit_vertex_buffers(IntelMemCommandWriter& w, ArrayView<const Gen8VertexBuffer> buffers);
// VERTEX_ELEMENT_STATE source element offset (11.5): 0 to 2047.
constexpr bool gen8_vertex_element_offset_ok(uint32_t offset) { return offset <= kMaxVertexElementOffset; }

enum class Gen8IndexFormat : uint8_t { Byte = 0, Word = 1, Dword = 2 };
// 3DSTATE_INDEX_BUFFER (5 dwords).
[[nodiscard]] MemStatus emit_index_buffer(IntelMemCommandWriter& w, Gen8IndexFormat format, uint32_t mocs, uint64_t address, uint32_t size);

// The VF cache key defect (11.5): the cache keys a buffer on (slot, address bits 31:0). A slot rebound with different bits 47:32 needs a
// PIPE_CONTROL with VF cache invalidate and CS stall (rule 3 adds the post-sync write) before the next draw. A slot that was never bound
// in this tracker's life counts as changed: what the hardware cached for it before is not known.
class Gen8VfCacheTracker {
 public:
  static constexpr uint32_t kIndexSlot = kMaxVertexBuffers;   // the index buffer is tracked as slot 33
  // Records a binding; true if it makes an invalidate pending. False for a slot above 33.
  [[nodiscard]] bool bind(uint32_t slot, uint64_t address);
  bool invalidate_pending() const { return pending_; }
  // The invalidate if one is pending (nothing otherwise); clears the pending state on success.
  [[nodiscard]] MemStatus emit_if_needed(IntelMemCommandWriter& w, uint64_t scratch);
  // Forget every binding (a new context, or after a full VF cache invalidate the caller emitted itself).
  void reset() {
    known_ = 0;
    pending_ = false;
  }

 private:
  uint16_t high_[kMaxVertexBuffers + 1] = {};
  uint64_t known_ = 0;   // bit n: slot n has a recorded binding
  bool pending_ = false;
};

// ---------------------------------------------------------------- 11.5 3DPRIMITIVE
struct Gen8Draw {
  uint32_t topology = 0;          // 3D_Prim_Topo_Type (6 bits); 0 when 3DSTATE_VF_TOPOLOGY gives it
  bool indexed = false;           // DW1 bit 8: random access
  bool predicated = false;        // DW0 bit 8: conditional on MI_PREDICATE
  bool indirect = false;          // DW0 bit 10: the parameters come from the 3DPRIM_* registers
  bool end_offset = false;        // DW1 bit 9: 3DPRIM_END_OFFSET is used
  uint32_t vertex_count = 0, start_vertex = 0, instance_count = 1, start_instance = 0;
  int32_t base_vertex = 0;
};
[[nodiscard]] MemStatus emit_primitive(IntelMemCommandWriter& w, const Gen8Draw& draw);
// Loads the 3DPRIM_* registers from an indirect-draw record at `address` (dword aligned, PPGTT): the non-indexed record is vertex count,
// instance count, start vertex, start instance; the indexed one vertex count, instance count, start index, base vertex, start instance
// (the GL / Vulkan layouts). The non-indexed form writes 0 to BASE_VERTEX with MI_LOAD_REGISTER_IMM.
[[nodiscard]] MemStatus emit_indirect_draw_parameters(IntelMemCommandWriter& w, uint64_t address, bool indexed);

// ---------------------------------------------------------------- 11.5 depth, HiZ, stencil
enum class Gen8DepthFormat : uint8_t { D32Float = 1, D24UnormX8 = 3, D16Unorm = 5 };
enum class Gen8SurfaceType : uint8_t { Surface1D = 0, Surface2D = 1, Surface3D = 2, Cube = 3, Null = 7 };

struct Gen8DepthBuffer {
  Gen8SurfaceType type = Gen8SurfaceType::Null;   // Null: no depth buffer
  Gen8DepthFormat format = Gen8DepthFormat::D32Float;
  uint32_t width = 1, height = 1;   // pixels of level 0, 1 to 16384
  uint32_t depth = 1;               // array length or 3D depth, 1 to 2048
  uint32_t lod = 0, minimum_array_element = 0;
  uint32_t pitch = 0;               // bytes
  uint64_t address = 0;
  uint32_t qpitch = 0;              // the Surface QPitch field as the surface layout gives it
  bool depth_write = false;
  bool hiz = false;                 // a HiZ buffer is bound
  uint32_t hiz_pitch = 0;           // bytes
  uint64_t hiz_address = 0;
  uint32_t hiz_qpitch = 0;
};
struct Gen8StencilBuffer {
  bool enabled = false;
  bool write = false;
  uint32_t pitch = 0;               // the row pitch computed from the width, in bytes: the field gets twice this, minus one
  uint64_t address = 0;
  uint32_t qpitch = 0;
};
struct Gen8DepthStencil {
  Gen8DepthBuffer depth;
  Gen8StencilBuffer stencil;
  uint32_t mocs = 0;                // non-zero
  uint32_t clear_value_bits = 0;    // the depth clear value as float bits
  bool clear_value_valid = false;
};
// 3DSTATE_DEPTH_BUFFER, 3DSTATE_HIER_DEPTH_BUFFER, 3DSTATE_STENCIL_BUFFER and 3DSTATE_CLEAR_PARAMS (8 + 5 + 5 + 3 dwords). Width, height
// and depth are written minus one (see the status file's gaps). BadArgument for a field that does not fit.
[[nodiscard]] MemStatus emit_depth_stencil(IntelMemCommandWriter& w, const Gen8DepthStencil& state);
inline constexpr uint32_t kDepthStencilDwords = 8 + 5 + 5 + 3;

enum class Gen8HizOpKind : uint8_t { Clear, DepthResolve, HizResolve };
struct Gen8HizOp {
  Gen8HizOpKind kind = Gen8HizOpKind::Clear;
  bool clear_depth = false, clear_stencil = false;   // Clear: one or both
  uint8_t stencil_value = 0;
  bool full_surface = false;                         // the rectangle covers the whole level
  uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;           // the rectangle
  uint32_t samples = 1;                              // 1, 2, 4 or 8
  uint32_t cc_viewport = 0;                          // depth clear: the CC_VIEWPORT offset in dynamic state (32-byte aligned)
  Gen8DepthStencil buffers;                          // the depth (with HiZ) and stencil buffers of the operation
  uint64_t scratch = 0;                              // the post-sync write that triggers the operation (8-byte aligned)
};
// The sequence of 11.5: 3DSTATE_MULTISAMPLE; for a depth clear the CC viewport pointer; a zeroed 3DSTATE_WM; the depth / HiZ / stencil
// / clear packets; 3DSTATE_WM_HZ_OP; a PIPE_CONTROL with a write immediate; a zeroed 3DSTATE_WM_HZ_OP. BadArgument for an operation the
// document does not allow: no HiZ, a clear with nothing to clear, a depth clear value outside [0, 1], an empty rectangle, a D16 partial
// clear at one sample whose rectangle is not aligned to 8x4 blocks.
[[nodiscard]] MemStatus emit_hiz_op(IntelMemCommandWriter& w, const Gen8HizOp& op);

// 3DSTATE_WM_HZ_OP DW1 to DW4 for the operation (exposed for the tests and the context setup).
void gen8_hiz_op_dwords(const Gen8HizOp& op, uint32_t (&dwords)[5]);

// ---------------------------------------------------------------- 11.5 queries
// PS_INVOCATION_COUNT as the application sees it: divided by 4 on Broadwell (WaDividePSInvocationCountBy4), unchanged on Cherryview.
constexpr uint64_t gen8_ps_invocations(Gen8Platform platform, uint64_t raw) { return platform == Gen8Platform::Broadwell ? raw >> 2 : raw; }

// ---------------------------------------------------------------- 11.5 limits
// 3DSTATE_PUSH_CONSTANT_ALLOC_xS offset and size: multiples of 2 KiB, within the 32 KiB space.
constexpr bool gen8_push_constant_alloc_ok(uint32_t offset_kib, uint32_t size_kib) {
  return (offset_kib & 1u) == 0 && (size_kib & 1u) == 0 && offset_kib <= 32 && size_kib <= 32 - offset_kib;
}
// SAMPLER_STATE mip filter for a planar YUV surface must be "none" (MIPFILTER_NONE = 0).
constexpr bool gen8_sampler_mip_filter_ok(bool planar_yuv, uint32_t mip_filter) { return !planar_yuv || mip_filter == 0; }

// ---------------------------------------------------------------- 16.3 depth PMA fix
struct Gen8PmaState {
  bool depth_buffer = false, hiz = false;   // a depth buffer bound with HiZ enabled
  bool depth_test = false;
  bool depth_write = false, stencil_write = false;
  bool ps_valid = false;
  bool ps_early_tests = false;              // the shader asks for early depth/stencil itself
  bool hiz_op = false;                      // a 3DSTATE_WM_HZ_OP is in progress
  bool force_thread_dispatch = false;
  bool ps_computes_depth = false;
  bool ps_kills = false;                    // discard
  bool ps_omask = false;
  bool alpha_to_coverage = false, alpha_test = false;
};
// The condition of 16.3 under which both CACHE_MODE_1 bits may (and should) be set.
bool gen8_pma_fix_wanted(const Gen8PmaState& state);

// The state of the two CACHE_MODE_1 bits in one context (clear in a fresh one).
class Gen8PmaFixTracker {
 public:
  // The change sequence of 16.3 if `wanted` differs from the current state: PIPE_CONTROL (CS stall, depth flush, render target flush);
  // MI_LOAD_REGISTER_IMM CACHE_MODE_1 (0x28000800 | 0x2000 to set, 0x28000000 to clear); PIPE_CONTROL (depth stall, depth flush,
  // render target flush). Nothing when it already matches.
  [[nodiscard]] MemStatus update(IntelMemCommandWriter& w, bool wanted);
  bool enabled() const { return enabled_; }
  void reset() { enabled_ = false; }
  static constexpr uint32_t kSetValue = 0x28000800u | 0x2000u, kClearValue = 0x28000000u;

 private:
  bool enabled_ = false;
};

}  // namespace hardware::intel_gen8
