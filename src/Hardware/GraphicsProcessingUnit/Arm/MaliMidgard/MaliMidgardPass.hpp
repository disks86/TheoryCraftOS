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

// One render pass in GPU memory (docs/Hardware/Arm/MaliMidgard.md 10.3, 10.6, 11.1 to 11.9): everything the job manager, the tiler and the
// fragment cores read for a pass of draws, laid out in a CPU-visible arena whose GPU address is known, from the encoders of the unit
// (draw, attributes, rsd, tiler, framebuffer, local storage, chain). What the caller has resolved already: GPU addresses of the vertex,
// index and uniform buffers, of the shader code and the texture descriptors, the push-uniform words in the back end's order
// (MaliIsaMidgardBackend: the viewport rows of the vertex shader first), the sampler words, the render targets (framebuffer::Pass) and
// the fixed-function state of each draw as IEEE bit patterns. No floating point is computed here.
//
// What a draw becomes (the record layout is the MaliIsa Midgard back end's, midgard_link):
//   - a vertex job: its RSD, attribute records 0..n-1 from the draw's vertex inputs and records 16 and 17 for gl_VertexID / gl_InstanceID
//     (their own buffer records after the input buffers), varying records 0 (the position buffer, fp32 vec4), 1 (the point-size buffer,
//     fp16, when the shader writes it) and 3 + i (one fp32 vec4 buffer per linked varying), its uniform buffer, push uniforms, textures
//     and samplers;
//   - a tiler job depending on it: the fragment RSD and Blend array, varying records 0 (the fragment-coordinate special record), 1 (the
//     point-coordinate special record), 2 (the front-facing special record) and 3 + i (the vertex job's buffers), the position buffer,
//     the viewport descriptor, the Primitive and Primitive Size sections, and the fragment shader's resources.
// The varying buffers are sized for the draw's invocations (the padded vertex count times the instances when instanced) and live in the
// arena. The polygon list is in the arena too; the growable tiler heap is the caller's (MaliMidgardAddressSpace heap buffer). A pass
// without draws has no vertex/tiler chain, the tiler disabled and its polygon list initialised by the CPU (10.6). The fragment job is a
// chain of its own over the whole frame (rule 7 of 10.3).
//
// A PassBuilder is large (the chain builder's job records): allocate it, do not put it on a kernel stack.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardAttributes.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardChain.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRendererState.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_midgard::pass {

inline constexpr uint32_t kMaxVertexBuffers = 16;
inline constexpr uint32_t kMaxVertexAttributes = 16;         // IN[0..15] (midgard_link::kMaxAttributes)
inline constexpr uint32_t kVertexIdRecord = 16, kInstanceIdRecord = 17;
inline constexpr uint32_t kPositionRecord = 0, kPointSizeRecord = 1, kFrontFacingRecord = 2, kFirstLinkedRecord = 3;
inline constexpr uint32_t kMaxLinkedVaryings = 35;           // midgard_link::kLinkedVaryings
inline constexpr uint32_t kMaxTextureUnits = 16;
inline constexpr uint32_t kMaxDraws = (chain::kMaxJobs - 1) / 2;
inline constexpr uint32_t kVaryingStride = 16;               // fp32 vec4

// A bump allocator over a CPU-visible buffer at a known GPU address. Every allocation is zeroed and aligned (in GPU addresses) to its
// alignment, a power of two from 4 to 4096.
class Arena {
 public:
  Arena(Words words, uint64_t va) : words_(words), va_(va) {}
  [[nodiscard]] bool take(uint64_t bytes, uint32_t alignment, Words* out, uint64_t* va);
  uint64_t used_bytes() const { return uint64_t{used_} * 4; }
  uint64_t va() const { return va_; }
  Words words() const { return words_; }

 private:
  Words words_;
  uint64_t va_;
  uint32_t used_ = 0;   // words
};

// The resources one shader of a draw reads.
struct StageResources {
  rsd::ShaderState shader;
  ConstWords push;                       // shader.uniform_count rows of four 32-bit words (the ShaderBinary::uniforms order)
  uint64_t constant_buffer = 0;          // the constant uniform buffer (record 0) when shader.uniform_buffers is 1; 16-byte aligned
  uint32_t constant_rows = 0;            // its vec4 rows (1 to 4096)
  ArrayView<const uint64_t> textures;    // a texture descriptor address per unit, shader.textures of them (64-byte aligned)
  ConstWords samplers;                   // texture::kSamplerWords per unit, shader.samplers of them
};

// The viewport and scissor (Viewport descriptor): the clip bounds and depth range as IEEE binary32 bits, the scissor in pixels, inclusive.
struct Viewport {
  uint32_t min_x = 0xFF800000, min_y = 0xFF800000, max_x = 0x7F800000, max_y = 0x7F800000;   // -inf, +inf
  uint32_t min_z = 0, max_z = 0x3F800000;
  uint16_t scissor_min_x = 0, scissor_min_y = 0, scissor_max_x = 0, scissor_max_y = 0;
};

struct DrawCall {
  StageResources vertex;
  StageResources fragment;
  bool has_fragment = true;              // false: no fragment shader (rsd's null-shader form)
  rsd::FragmentState fragment_state;
  uint32_t attribute_count = 0;          // vertex inputs IN[0 .. n-1]
  attributes::Record attributes[kMaxVertexAttributes];   // buffer_index: into `buffers`
  uint32_t buffer_count = 0;
  attributes::Buffer buffers[kMaxVertexBuffers];
  uint32_t linked_varyings = 0;          // varying records 3 .. 3 + n - 1
  bool point_size = false;               // the vertex shader writes the point size (record 1)
  uint32_t point_size_bits = 0x3F800000; // the fixed size when it does not
  uint32_t draw_mode = desc::enums::DrawMode::kTriangles;
  uint32_t vertex_start = 0, vertex_count = 0;   // the vertex shader runs for vertices vertex_start .. vertex_start + count - 1
  uint32_t instance_count = 1;
  uint32_t index_type = 0;               // desc::enums::IndexType; 0: the tiler reads vertices 0 .. vertex_count - 1
  uint64_t indices = 0;
  uint32_t index_count = 0;
  int32_t index_bias = 0;                // added to every index (base vertex)
  bool front_ccw = true, cull_front = false, cull_back = false;
  bool flat_last = false;                // lines: the last vertex provokes (Draw "flat shading vertex")
  bool point_origin_lower_left = false;  // gl_PointCoord's y runs up from the bottom (Attribute Special 97 "max Y")
  Viewport viewport;
};

enum class Status : uint8_t {
  kOk,
  kBadArgument,   // an architecture, size, count, alignment or address outside what the descriptors take
  kArenaFull,     // the arena cannot hold the pass
  kRefused,       // an encoder refused the state (a field out of range, a combination the hardware does not take)
};
const char* status_name(Status status);

struct Built {
  uint64_t vertex_tiler_head = 0;        // 0: the pass has no draws
  uint64_t fragment_head = 0;
  Words fragment_job;                    // the fragment job's CPU view (for the job manager's 10969 rerun)
  uint64_t framebuffer = 0;              // the FBD pointer (v5: tagged)
  uint64_t polygon_list = 0;
  tiler::Plan tiler;
  uint32_t draws = 0;
  uint32_t tile_pixels = 256;
};

class PassBuilder {
 public:
  // `hierarchical`: the product tiles hierarchically; `colour_budget`, `depth_budget`: the v5 tile-buffer budgets (half the product's).
  PassBuilder(uint8_t architecture, bool hierarchical, uint32_t colour_budget, uint32_t depth_budget)
      : architecture_(architecture), hierarchical_(hierarchical), colour_budget_(colour_budget), depth_budget_(depth_budget) {}
  PassBuilder(const PassBuilder&) = delete;
  PassBuilder& operator=(const PassBuilder&) = delete;

  // Lays out `pass` (its tiler plan, polygon list and heap are filled in here) with `draws` in `arena`. The tiler heap is
  // [heap_start, heap_end) (both 0 for a pass without draws). On anything but kOk the arena's contents are unspecified.
  [[nodiscard]] Status build(Arena& arena, framebuffer::Pass pass, ArrayView<const DrawCall> draws, uint64_t heap_start, uint64_t heap_end,
                             Built* out);

 private:
  [[nodiscard]] Status add_draw(Arena& arena, const DrawCall& draw, uint64_t fbd);
  [[nodiscard]] Status stage_resources(Arena& arena, const StageResources& stage, draw::DrawDescriptor* out);

  uint8_t architecture_;
  bool hierarchical_;
  uint32_t colour_budget_, depth_budget_;
  chain::ChainBuilder chain_;   // reset() per build
};

}  // namespace hardware::mali_midgard::pass
