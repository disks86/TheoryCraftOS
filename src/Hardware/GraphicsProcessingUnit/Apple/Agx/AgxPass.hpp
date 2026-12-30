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

// One render pass as the user-space driver builds it (Agx.md 18 items 6, 7 and 9; 10.3 to 10.5, 10.14, 11.1 to 11.7, 17.4), from parts that
// are already resolved to GPU addresses and bit patterns: the 3D device (G6) translates the API's objects into these, and nothing here has a
// float, so it builds for the AArch64 kernel.
//
// AgxArena is the GPU memory of one submit: bump allocation in chunks of client buffers (AgxClient, the general or the USC heap). A GEM object's
// pages are not contiguous for the CPU, so every chunk is written in a CPU copy first and flush() copies the used bytes into the object
// before the submit; reset() forgets the contents and keeps the chunks for the next submit.
//
// AgxPassEncoder:
//   begin()   the tilebuffer layout of the targets (11.3), the ZLS state (11.7), the spilled-target heap when a target does not fit, and
//             the VDM stream's start: the USC-cache barrier and Mesa's initial PPP record (11.1);
//   draw()    one draw: its Scissor record (ISP_SCISSOR_BASE, the viewport cut by the API scissor and the pass) and Depth bias record
//             (ISP_DBIAS_BASE), each appended when it differs from the previous draw's; the vertex USC word block (uniforms, Shared,
//             Shader, Registers) bound with a VDM state update and the fixed-function state of the draw as one whole PPP record (the
//             pipeline's words with the Viewport, Region clip, indices and the fragment shader words of this draw's fragment USC block
//             and coefficient table), then the Index list. Every draw gets USC blocks and records of its own, so no draw depends on
//             state a later one rewrites and no barrier is needed between them;
//   finish()  Stream terminate, the background and end-of-tile programs (and the partial pair) with their USC blocks, and the 240-byte
//             drm_asahi_cmd_render with its 8-byte header appended to the command buffer.
// Failures stick: the first one is returned by every later call. Not thread-safe.
#pragma once
#include <stdint.h>
#include "AgxClient.hpp"
#include "AgxControlStream.hpp"
#include "AgxPipelineState.hpp"
#include "AgxRender.hpp"
#include "AgxTileProgram.hpp"
#include "AgxTilebuffer.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::agx {

inline constexpr uint64_t kAgxArenaChunkBytes = 256 * 1024;
inline constexpr uint32_t kAgxArenaChunks = 256;   // chunks one arena may hold

class AgxArena final : public IAgxStreamMemory {
 public:
  AgxArena(allocators::IAllocator& allocator, AgxClient& client, AgxHeapKind heap, uint64_t chunk_bytes = kAgxArenaChunkBytes)
      : allocator_(allocator), client_(client), heap_(heap), chunk_bytes_(chunk_bytes), chunks_(allocator) {}
  ~AgxArena() { release(); }
  AgxArena(const AgxArena&) = delete;
  AgxArena& operator=(const AgxArena&) = delete;

  // `bytes` (nonzero) at `alignment` (a power of two up to a page): the zeroed CPU copy and the GPU address. A request larger than a chunk
  // gets a chunk of its own. OutOfMemory when the client cannot allocate or kAgxArenaChunks are in use.
  [[nodiscard]] Status allocate(uint64_t bytes, uint64_t alignment, ByteView* cpu, uint64_t* gpu) override;
  // allocate() and copy `bytes` in.
  [[nodiscard]] Status upload(ConstByteView bytes, uint64_t alignment, uint64_t* gpu);
  // Copies what was allocated since the last reset() into the buffers.
  [[nodiscard]] Status flush();
  // Forgets the contents (the chunks are kept, zeroed again as they are reused).
  void reset();
  // Frees every chunk.
  void release();
  uint64_t used() const;
  uint32_t chunk_count() const { return static_cast<uint32_t>(chunks_.count()); }
  // The CPU copy of [gpu, gpu + bytes) when an allocation of this arena holds it (for the tests and the stream walker).
  [[nodiscard]] bool view(uint64_t gpu, uint64_t bytes, ConstByteView* out) const;

 private:
  struct Chunk {
    explicit Chunk(allocators::IAllocator& allocator) : cpu(allocator) {}
    ByteBuffer cpu;
    AgxClientBuffer buffer;
    uint64_t used = 0;
  };
  allocators::IAllocator& allocator_;
  AgxClient& client_;
  AgxHeapKind heap_;
  uint64_t chunk_bytes_;
  List<UniquePointer<Chunk>> chunks_;
};

// One colour target of a pass.
struct AgxPassTarget {
  const AgxFormatInfo* format = nullptr;   // null: no target in this slot
  const AgxImageDesc* desc = nullptr;
  const AgxImagePlan* plan = nullptr;
  uint64_t address = 0;                    // the image's base
  uint32_t level = 0, layer = 0;
  AgxBackgroundOp op = AgxBackgroundOp::None;   // Clear, Load (or None: the contents are undefined)
  uint32_t clear[4] = {};                  // the clear colour as st_tile takes it (AgxTileProgram.hpp)
  bool store = true;
};

class AgxHelperRuntime;

struct AgxPassSetup {
  uint32_t width = 0, height = 0;          // the pass (1..16384)
  uint32_t samples = 1;
  AgxPassTarget targets[kAgxMaxRenderTargets];
  AgxZlsInputs zls;                        // depth and stencil (not present: none)
  uint32_t depth_unorm_bits = 0;           // 0 for a float depth image (or none), 16 for Z16 (the Depth bias record)
  // The occlusion counters the draws' visibility tests update (ISP_OCLQRY_BASE, AgxOcclusionPool): 8-byte aligned, 0 when no draw tests.
  uint64_t occlusion_counters = 0;
  uint32_t occlusion_count = 0;
  // The helper program and per-stage scratch (10.7) for draws whose programs need scratch; null when none does.
  AgxHelperRuntime* helper = nullptr;
};

// A draw with everything the pass needs resolved.
struct AgxPassDraw {
  // Vertex program (vertex prolog and main program): its USC offset, registers and uniforms (the convention block and the constants: 16-bit
  // units from u0).
  uint32_t vertex_code = 0;
  uint32_t vertex_general_halves = 0;
  ConstByteView vertex_uniforms;
  uint32_t vertex_outputs = 0;             // 32-bit vertex outputs (kAgxTargetVertexOutputs)
  cs::VDMStateVertexUnknown vertex_unknown;   // the provoking vertex of flat inputs and primitive IDs (10.5)
  ConstByteView vertex_textures;           // 24-byte descriptors for the vertex program's texture state registers 0..
  ConstByteView vertex_samplers;           // 8-byte samplers for its sampler state registers 0..
  uint32_t vertex_scratch_dwords = 0;      // scratch per thread (10.7: the Registers record's Spill size; the pass's vertex helper)
  // Fragment program (main program and epilog): its USC offset, registers, uniforms from u0 (u0..u3 are replaced by the spilled-target heap
  // when the pass spills), descriptors and samplers for its state registers, coefficient binding table.
  uint32_t fragment_code = 0;
  uint32_t fragment_general_halves = 0;
  ConstByteView fragment_uniforms;
  ConstByteView textures;                  // 24-byte descriptors for texture state registers 0..
  ConstByteView samplers;                  // 8-byte samplers for sampler state registers 0..
  ConstByteView cf_bindings;               // agx_write_cf_bindings's table
  uint32_t cf_binding_count = 0;
  bool writes_sample_mask = false;         // AgxFragmentFacts (USC Fragment properties)
  uint32_t fragment_scratch_dwords = 0;
  // The tilebuffer layout the fragment program's epilog was linked for (AgxFragmentVariant): checked against the pass's (null: unchecked).
  const AgxTilebufferLayout* fragment_layout = nullptr;
  // Fixed function: the pipeline's PPP words (agx_pipeline_ppp, Output select, Varying counts, Output size); the pass sets Viewport,
  // Region clip, Depth bias / scissor and the fragment shader words.
  AgxPppState ppp;
  AgxRasterPipeline raster;                // for the Depth bias record
  AgxViewportBits viewport;
  bool has_scissor = false;
  AgxScissorRect scissor;
  AgxDraw draw;
};

// What finish() made (for the tests and the log).
struct AgxPassInfo {
  uint32_t draws = 0, scissors = 0, depth_biases = 0;
  uint64_t stream = 0, scissor_array = 0, dbias_array = 0;
  uint64_t bg = 0, eot = 0, partial_bg = 0, partial_eot = 0;   // USC word blocks (GPU addresses)
  AgxTilebufferLayout layout;
  AgxRenderCommand command;
};

class AgxPassEncoder {
 public:
  // `general` holds streams, records, uniforms and descriptors; `usc` code, USC word blocks and coefficient tables.
  AgxPassEncoder(allocators::IAllocator& allocator, const AgxClient& client, AgxArena& general, AgxArena& usc);

  [[nodiscard]] Status begin(const AgxPassSetup& setup);
  [[nodiscard]] Status draw(const AgxPassDraw& draw);
  // Appends the render command (header and payload) to `cmdbuf`.
  [[nodiscard]] Status finish(ByteBuffer& cmdbuf);
  const AgxPassInfo& info() const { return info_; }
  Status status() const { return status_; }

 private:
  [[nodiscard]] Status fail(Status status) {
    if (status_ == Status::Ok) status_ = status;
    return status_;
  }
  [[nodiscard]] Status usc_block(const AgxPassDraw& d, bool fragment, uint64_t* block);
  [[nodiscard]] Status tile_programs();
  [[nodiscard]] Status tile_program(bool end_of_tile, bool partial, uint64_t* block, AgxBgEot* out);
  [[nodiscard]] Status records(ByteView* scissors, ByteView* biases);
  [[nodiscard]] Status helpers();

  allocators::IAllocator& allocator_;
  const AgxClient& client_;
  AgxArena& general_;
  AgxArena& usc_;
  AgxStreamWriter stream_;
  AgxPassSetup setup_;
  AgxZlsSetup zls_;
  AgxPassInfo info_;
  List<cs::Scissor> scissors_;
  List<cs::DepthBias> biases_;
  uint64_t spilled_heap_ = 0;              // the heap's address (0: nothing spills)
  uint64_t spilled_heap_pointer_ = 0;      // 8 bytes holding it, for the background program's uniforms
  bool dbias_is_int = false;
  uint32_t scratch_dwords_[2] = {};        // the most any draw's vertex (0) and fragment (1) program needs
  bool begun_ = false, finished_ = false;
  Status status_ = Status::Ok;
};

// The 240 bytes of drm_asahi_cmd_render (17.4) of `command`, the inverse of agx_decode_render_command.
void agx_encode_render_command(const AgxRenderCommand& command, ByteView out);

}  // namespace hardware::agx
