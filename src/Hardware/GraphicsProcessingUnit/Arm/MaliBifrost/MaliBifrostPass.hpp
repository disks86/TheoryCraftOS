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

// Job assembly of a render pass (docs/Hardware/Arm/MaliBifrost.md section 10 "Jobs and job chains", section 11 "Tiler jobs and IDVS", "Tiler context and
// heap", "Framebuffer descriptor"): the descriptors a pass needs in GPU memory, laid out by a bump allocator over one buffer, and the two chains that
// run it:
//
//   - slot 1: for each draw a vertex job (the vertex shader over every vertex, writing positions and varyings) and the tiler job that reads them, in
//     submission order (JobScoreboard: the tiler job depends on its vertex job and on the tiler job before it);
//   - slot 0: the fragment job over the pass's bounding box, after the first chain has completed.
//
// The Draw descriptors of each job (vertex and fragment stage) are built by the caller (MaliBifrostRendererState.hpp) and copied into the jobs.
//
//   DescriptorArena arena(buffer->view(), buffer->gpu_va);
//   PassBuilder builder;
//   if (builder.begin(arena, request, tiler) != PassError::None) ...     // plans the framebuffer, writes the tiler heap and context
//   for each draw: if (builder.add_draw(arena, job) != PassError::None) ...
//   PassChains chains;  if (builder.finish(arena, &chains) != PassError::None) ...   // the framebuffer descriptor and the fragment job
//   ... submit chains.vertex_tiler_head (slot 1) if not 0, wait; submit chains.fragment_job (slot 0) ...
//
// One pass may be run in parts (a full arena, too many jobs for a chain): every part after the first loads the targets (preload) where the first
// cleared them; the caller makes that change in the request of the next part.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostTiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostTilerJobs.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_bifrost {

// A bump allocator over the CPU view of one GPU buffer: what it hands out is zeroed, aligned in both the CPU view and the GPU address.
class DescriptorArena {
 public:
  DescriptorArena() = default;
  DescriptorArena(ByteView memory, uint64_t va) : memory_(memory), va_(va) {}
  // False (nothing taken) when the rest is too small, the alignment is not a power of two, or the arena is empty.
  [[nodiscard]] bool take(uint64_t bytes, uint64_t alignment, ByteView* out, uint64_t* va);
  uint64_t used() const { return used_; }
  uint64_t capacity() const { return memory_.size(); }
  uint64_t base() const { return va_; }
  void reset() { used_ = 0; }
  // Gives back what was taken after `used` (a used() value read earlier).
  void rewind(uint64_t used) { used_ = used < used_ ? used : used_; }
  // What was handed out so far (to clean it out of the CPU caches before the GPU reads it).
  ByteView written() const { return memory_.first(used_); }

 private:
  ByteView memory_;
  uint64_t va_ = 0;
  uint64_t used_ = 0;
};

// What one draw becomes: a vertex job with `vertex_draw`, and a tiler job with the same invocation, the primitive and `fragment_draw`.
struct DrawJob {
  ConstByteView vertex_draw;     // 128 bytes
  ConstByteView fragment_draw;   // 128 bytes
  InvocationFields invocation;
  PrimitiveFields primitive;
  PrimitiveSize size;
};

// The tiler of the pass: the levels TILER_FEATURES reports and the growable heap (MaliBifrostVm bo_flag::kHeap) it bins into.
struct TilerSetup {
  uint32_t levels = 0;             // Properties::tiler_max_levels
  uint64_t heap_va = 0;            // 4 KiB aligned
  uint64_t heap_bytes = 0;         // a multiple of 4 KiB, at most 4 GiB - 4 KiB
};

enum class PassError : uint8_t {
  None,
  NotBegun,         // add_draw or finish before begin, or after finish
  ArenaFull,        // the arena has no room for the next descriptor (run the part so far, then the rest)
  ChainFull,        // the chain has JobScoreboard::kMaxJobs jobs (run the part so far, then the rest)
  BadDraw,          // a draw's descriptors or primitive the job writers refuse
  Framebuffer,      // plan_framebuffer or write_framebuffer refused the request (framebuffer_error() says why)
  Tiler,            // the heap is too small for the coarsest binning level, or the tiler descriptors were refused
};
const char* pass_error_name(PassError error);

struct PassChains {
  uint64_t vertex_tiler_head = 0;  // slot 1 (0: the pass has no draws)
  uint32_t jobs = 0;               // in that chain
  uint64_t fragment_job = 0;       // slot 0
  uint64_t framebuffer = 0;        // the tagged framebuffer pointer of the fragment job
  uint64_t tiler_context = 0;
  FramebufferPlan plan;
};

class PassBuilder {
 public:
  // Plans the framebuffer of `request` (its tiler_context is filled in here), chooses the binning levels for its tile size and writes the Tiler Heap and
  // Tiler Context descriptors. The request is kept until finish().
  [[nodiscard]] PassError begin(DescriptorArena& arena, const FramebufferRequest& request, const TilerSetup& tiler);
  [[nodiscard]] PassError add_draw(DescriptorArena& arena, const DrawJob& job);
  // The framebuffer descriptor and the fragment job; the builder is then idle again.
  [[nodiscard]] PassError finish(DescriptorArena& arena, PassChains* out);
  bool begun() const { return begun_; }
  uint32_t draws() const { return draws_; }
  uint64_t tiler_context() const { return tiler_context_; }
  FramebufferError framebuffer_error() const { return framebuffer_error_; }
  const FramebufferPlan& plan() const { return plan_; }

 private:
  FramebufferRequest request_;
  FramebufferPlan plan_;
  FramebufferError framebuffer_error_ = FramebufferError::None;
  JobScoreboard board_;
  ByteView last_job_;              // the last job of the chain (its Next is set when another follows)
  uint64_t head_ = 0;
  uint64_t tiler_context_ = 0;
  uint32_t draws_ = 0;
  bool begun_ = false;
};

}  // namespace hardware::mali_bifrost
