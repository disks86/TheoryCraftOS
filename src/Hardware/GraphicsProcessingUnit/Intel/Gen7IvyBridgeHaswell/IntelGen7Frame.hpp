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

// One frame of the 3D device (status file G13): the user batch that a recorded command buffer becomes, built from the unit's encoders
// (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 11, implementation checklist step 18) around kernels of the ExecutionUnitIsa unit.
//
// The frame's memory is one buffer mapped in the device's per-process PPGTT, cut into three parts:
//   [0, 512 KiB)          the batch (MI_BATCH_BUFFER_END included), run unprivileged from the PPGTT;
//   [512 KiB, 576 KiB)    the surface state heap: STATE_BASE_ADDRESS's surface base (binding table pointers must stay below 64 KiB);
//   [576 KiB, 1 MiB)      the dynamic state heap: viewports, scissors, blend / depth / colour-calc state, samplers and border colours,
//                         and the push constants (3DSTATE_CONSTANT_xS buffers, 32-byte aligned and absolute: section 11 "Constants",
//                         INSTPM bit 6 set by the context start-up on Ivy Bridge and Bay Trail, Haswell's highest slot).
// The instruction base is the device's kernel heap and the general state base its scratch buffer.
//
// The batch, in order:
//   begin():       PIPELINE_SELECT 3D (with the Ivy Bridge / Bay Trail dummy primitive), STATE_BASE_ADDRESS between its syncs, the URB
//                  allocation for the frame's largest VS entry (section 11 algorithm over the L3 configuration's URB partition), the
//                  push-constant split (the Ivy Bridge CS stall after it);
//   begin_pass():  3DSTATE_DEPTH_BUFFER and its group (a null depth buffer when the pass has none), then the clear as one rectangle draw
//                  (IntelGen7RectDraw) with the device's constant-colour kernel: colour writes masked off when the colour is not cleared,
//                  the depth test ALWAYS with writes on when the depth is cleared;
//   draw():        every state a draw uses, emitted again for each draw (the stages, the fixed functions, the pointers, the vertex input)
//                  and 3DPRIMITIVE;
//   finish():      a render-target and depth flush with CS stall, then the end of a render batch (IntelGen7Draw::emit_end_of_batch).
// No command of the batch is privileged: the L3 configuration and the other register writes of the context start-up run in the device's
// own privileged setup batch, which every submission runs first.
//
// Every method writes all of its commands and states or nothing: on failure the batch, both heaps and the encoder are as they were.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Draw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7StageState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7State.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Surface.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7 {

inline constexpr uint32_t kFrameBatchBytes = 512u << 10;
inline constexpr uint32_t kFrameSurfaceOffset = kFrameBatchBytes;
inline constexpr uint32_t kFrameSurfaceBytes = 64u << 10;
inline constexpr uint32_t kFrameDynamicOffset = kFrameSurfaceOffset + kFrameSurfaceBytes;
inline constexpr uint32_t kFrameDynamicBytes = 448u << 10;
inline constexpr uint32_t kFrameBytes = kFrameDynamicOffset + kFrameDynamicBytes;   // 1 MiB

// The surface format values of the Formats companion the device uses (checked against the companion's names in IntelGen7FrameTest).
namespace frame_format {
inline constexpr uint16_t kR32G32B32A32Float = 0, kR32G32B32Float = 64, kR32G32Float = 133, kR32Float = 216;
inline constexpr uint16_t kB8G8R8A8Unorm = 192, kR8G8B8A8Unorm = 199;
}  // namespace frame_format

// Binding table entries: 0 the render target (a null surface when the pass has none), 1 to 7 null, 8 + i texture i (the ExecutionUnitIsa
// unit's kShaderTextureBindingBase).
inline constexpr uint32_t kFrameTextureBinding = 8;
inline constexpr uint32_t kFrameMaxTextures = 2;
inline constexpr uint32_t kFrameMaxAttributes = 16;
inline constexpr uint32_t kFrameMaxConstantBytes = 128;

struct Gen7FrameMemory {
  ArrayView<uint32_t> batch;   // kFrameBatchBytes / 4 dwords
  ByteView surface;            // kFrameSurfaceBytes
  ByteView dynamic;            // kFrameDynamicBytes
  uint32_t gpu = 0;            // the PPGTT address of the frame buffer (4 KiB aligned)
};

struct Gen7FrameBases {
  uint32_t instruction = 0, instruction_bytes = 0;   // the kernel heap (4 KiB aligned, a whole number of pages)
  uint32_t general = 0, general_bytes = 0;           // the scratch buffer (0: none)
  ScratchTarget scratch;                             // the dword the Ivy Bridge workaround PIPE_CONTROLs write (PPGTT)
  uint32_t tlb_scratch_ggtt = 0;                     // (never used by the frame: no TLB invalidate in a user batch)
  uint8_t mocs = 0;                                  // MOCS of every access (0: the page table's cache choice)
};

// A compiled kernel in the heap.
struct Gen7FrameKernel {
  uint32_t offset = 0;                               // instruction-base offset, 64-byte aligned (0: none)
  const gpu::ShaderMetadata* metadata = nullptr;
  uint32_t scratch_offset = 0;                       // general-state offset of its scratch space (1 KiB aligned)
  uint32_t scratch_bytes = 0;                        // per thread: 0 or a power of two from 1 KiB
};

struct Gen7FrameColor {
  uint32_t address = 0;                              // 0: no colour target
  uint32_t pitch = 0;                                // bytes
  uint16_t format = frame_format::kB8G8R8A8Unorm;
};

struct Gen7FramePass {
  uint32_t width = 0, height = 0;                    // the pass's extent (pixels)
  Gen7FrameColor color;
  uint32_t depth_address = 0;                        // a D32_FLOAT Y-tiled depth buffer (0: none)
  const SurfaceLayout* depth_layout = nullptr;
  bool clear_color = false;
  uint32_t clear_rgba[4] = {};                       // float bits
  bool clear_depth = false;
  uint32_t clear_depth_bits = 0x3f800000u;           // float bits
};

struct Gen7FrameAttribute {
  uint32_t location = 0;                             // the TGSI input register of the vertex shader
  uint16_t format = frame_format::kR32G32B32A32Float;
  uint32_t offset = 0;                               // bytes in the element
  bool per_instance = false;
  uint32_t step_rate = 1;                            // per-instance: instances per element (0: every instance reads `first_instance`)
};

struct Gen7FrameTexture {
  uint32_t address = 0, pitch = 0, width = 0, height = 0;
  uint16_t format = frame_format::kB8G8R8A8Unorm;
  SamplerDesc sampler;                               // the unit's SAMPLER_STATE description (border colour placed by the frame)
  uint32_t border_rgba[4] = {};                      // float bits
};

struct Gen7FrameViewport {
  float x = 0, y = 0, width = 0, height = 0, min_depth = 0, max_depth = 1;
};

struct Gen7FrameDraw {
  Gen7FrameKernel vs, ps;
  ArrayView<const Gen7FrameAttribute> attributes;
  uint32_t vertex_address = 0, vertex_bytes = 0, stride = 0;   // vertex buffer slot 0 from the bind offset (bytes: what the buffer holds after it)
  bool indexed = false;
  uint32_t index_address = 0, index_bytes = 0;
  IndexFormat index_format = IndexFormat::Word;
  uint32_t count = 0, first = 0, instances = 1, first_instance = 0;
  int32_t base_vertex = 0;
  ConstByteView constants;                           // push constants: CONST[0..] of both stages (a multiple of 16 bytes, at most 128)
  ArrayView<const Gen7FrameTexture> textures;        // units 0 .. n-1
  CullMode cull = CullMode::None;                    // the hardware's enumeration
  bool front_ccw = true;
  bool depth_test = false, depth_write = false, blend = false;
  Gen7FrameViewport viewport;
  uint32_t scissor_x0 = 0, scissor_y0 = 0, scissor_x1 = 0, scissor_y1 = 0;   // exclusive right / bottom, inside the pass
};

// The VUE entry size (64-byte units) a vertex shader needs: its inputs and its outputs share the entry.
uint32_t frame_vs_entry_size(const gpu::ShaderMetadata& vs);
// Whether a vertex and a fragment kernel can be drawn together by the frame: the stage, the dispatch (SIMD4x2 vertex, SIMD16 fragment: the frame dispatches 16 pixels, as the rectangle draws do),
// the payload invariants the frame relies on (VS constants from r1; PS setup right after the constants), at most kFrameMaxAttributes
// elements and 16 setup inputs, every fragment input either read from a vertex output of the same semantic or none.
[[nodiscard]] intel_mem::MemStatus frame_check_kernels(const gpu::ShaderMetadata& vs, const gpu::ShaderMetadata& ps);

class IntelGen7FrameEncoder {
 public:
  IntelGen7FrameEncoder(const Gen7Variant& variant, const Gen7FrameMemory& memory, const Gen7FrameBases& bases, uint32_t urb_kib);

  // `vs_entry_size`: the largest frame_vs_entry_size of the frame's draws (at least 1; the clear rectangle needs 1).
  [[nodiscard]] intel_mem::MemStatus begin(uint32_t vs_entry_size);
  // `clear_kernel`: the device's constant-colour fragment kernel (CONST[0] to COLOR[0]).
  [[nodiscard]] intel_mem::MemStatus begin_pass(const Gen7FramePass& pass, const Gen7FrameKernel& clear_kernel);
  [[nodiscard]] intel_mem::MemStatus draw(const Gen7FrameDraw& draw);
  // `*bytes`: the batch's length (a multiple of 8).
  [[nodiscard]] intel_mem::MemStatus finish(uint32_t* bytes);

  uint32_t batch_dwords() const { return used_; }
  uint32_t surface_used() const { return surface_used_; }
  uint32_t dynamic_used() const { return dynamic_used_; }
  uint32_t draws() const { return draws_; }

 private:
  struct Heaps {
    uint32_t surface = 0, dynamic = 0;
  };
  [[nodiscard]] bool take(uint32_t& used, uint32_t limit, uint32_t bytes, uint32_t alignment, uint32_t* offset) const;
  [[nodiscard]] bool put_dwords(ByteView heap, uint32_t offset, ArrayView<const uint32_t> dwords) const;
  [[nodiscard]] intel_mem::MemStatus render_surface(Heaps& h, uint32_t address, uint32_t width, uint32_t height, uint32_t pitch,
                                                    uint16_t format, bool render_target, uint32_t* offset) const;
  [[nodiscard]] intel_mem::MemStatus null_surface(Heaps& h, uint32_t* offset) const;
  [[nodiscard]] intel_mem::MemStatus binding_table(Heaps& h, ArrayView<const Gen7FrameTexture> textures, uint32_t* offset) const;
  [[nodiscard]] intel_mem::MemStatus commit(intel_mem::IntelMemCommandWriter& w, const Heaps& h, const IntelGen7PipeControl& counter);

  Gen7Variant variant_;
  Gen7FrameMemory memory_;
  Gen7FrameBases bases_;
  uint32_t urb_kib_;
  IntelGen7StateEmitter emitter_;
  uint32_t used_ = 0;              // batch dwords
  uint32_t surface_used_ = 0, dynamic_used_ = 0;
  uint32_t draws_ = 0;
  bool begun_ = false, finished_ = false;
  // The pass in progress.
  bool in_pass_ = false;
  Gen7FramePass pass_;
  uint32_t rt_surface_ = 0;        // surface-heap offset of the pass's render target (or null) surface state
  uint32_t null_surface_ = 0;
};

}  // namespace hardware::intel_gen7
