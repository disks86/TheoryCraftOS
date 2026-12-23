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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostPass.hpp"

namespace hardware::mali_bifrost {

namespace {
namespace jt = desc::common::job_type;
constexpr uint64_t kFourGiB = uint64_t{1} << 32;
}  // namespace

bool DescriptorArena::take(uint64_t bytes, uint64_t alignment, ByteView* out, uint64_t* va) {
  if (bytes == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0 || memory_.empty()) [[unlikely]] return false;
  // Aligned in the GPU address; the CPU view is aligned the same way when the buffer is (DMA memory is page aligned).
  const uint64_t at = ((va_ + used_ + alignment - 1) & ~(alignment - 1)) - va_;
  if (at < used_ || at > memory_.size() || memory_.size() - at < bytes) return false;   // (a full arena is normal: the caller runs what it has)
  ByteView taken = memory_.subview(at, bytes);
  taken.fill(0);
  used_ = at + bytes;
  *out = taken;
  *va = va_ + at;
  return true;
}

const char* pass_error_name(PassError error) {
  switch (error) {
    case PassError::None: return "none";
    case PassError::NotBegun: return "not begun";
    case PassError::ArenaFull: return "arena full";
    case PassError::ChainFull: return "chain full";
    case PassError::BadDraw: return "bad draw";
    case PassError::Framebuffer: return "framebuffer refused";
    case PassError::Tiler: return "tiler refused";
  }
  return "?";
}

PassError PassBuilder::begin(DescriptorArena& arena, const FramebufferRequest& request, const TilerSetup& tiler) {
  *this = PassBuilder();
  if (tiler.heap_va == 0 || tiler.heap_bytes == 0 || tiler.heap_bytes >= kFourGiB) [[unlikely]] return PassError::Tiler;
  request_ = request;
  request_.tiler_context = 0;
  // The plan does not depend on the tiler context's address; plan with a placeholder, then write the context where the arena puts it.
  FramebufferRequest planning = request;
  planning.tiler_context = kFramebufferAlignment;
  framebuffer_error_ = plan_framebuffer(planning, &plan_);
  if (framebuffer_error_ != FramebufferError::None) [[unlikely]] return PassError::Framebuffer;
  const HierarchyChoice hierarchy =
      choose_hierarchy(tiler.levels, request.width, request.height, tiler.heap_bytes, plan_.tile.width, plan_.tile.height);
  if (!hierarchy.fits || hierarchy.mask == 0) [[unlikely]] return PassError::Tiler;
  ByteView heap, context;
  uint64_t heap_va = 0, context_va = 0;
  if (!arena.take(desc::common::tiler_heap::kSize, desc::common::tiler_heap::kAlign, &heap, &heap_va) ||
      !arena.take(desc::common::tiler_context::kSize, desc::common::tiler_context::kAlign, &context, &context_va)) [[unlikely]]
    return PassError::ArenaFull;
  TilerContextFields fields;
  fields.hierarchy_mask = hierarchy.mask;
  fields.sample_pattern = plan_.sample_pattern;
  fields.width = request.width;
  fields.height = request.height;
  fields.heap_descriptor = heap_va;
  if (!write_tiler_heap(heap, tiler.heap_va, tiler.heap_bytes) || !write_tiler_context(context, fields)) [[unlikely]] return PassError::Tiler;
  request_.tiler_context = context_va;
  tiler_context_ = context_va;
  begun_ = true;
  return PassError::None;
}

PassError PassBuilder::add_draw(DescriptorArena& arena, const DrawJob& job) {
  if (!begun_) [[unlikely]] return PassError::NotBegun;
  if (board_.count() + 2u > JobScoreboard::kMaxJobs) return PassError::ChainFull;
  if (job.vertex_draw.size() != kDrawBytes || job.fragment_draw.size() != kDrawBytes) [[unlikely]] return PassError::BadDraw;
  const uint64_t used = arena.used();
  ByteView vertex, tiler;
  uint64_t vertex_va = 0, tiler_va = 0;
  if (!arena.take(kComputeJobBytes, kJobAlignment, &vertex, &vertex_va) || !arena.take(kTilerJobBytes, kJobAlignment, &tiler, &tiler_va)) {
    arena.rewind(used);
    return PassError::ArenaFull;
  }
  // Scheduled on a copy, so that a refused draw leaves the chain as it was.
  JobScoreboard board = board_;
  JobHeader vertex_header, tiler_header;
  if (!board.add(jt::kVertex, 0, &vertex_header) || !board.add(jt::kTiler, vertex_header.index, &tiler_header)) [[unlikely]] {
    arena.rewind(used);
    return PassError::ChainFull;
  }
  vertex_header.next = tiler_va;
  if (!write_compute_job(vertex, vertex_header, job.invocation, kVertexJobTaskSplit, job.vertex_draw) ||
      !write_tiler_job(tiler, tiler_header, request_.arch, job.invocation, job.primitive, job.size, tiler_context_, job.fragment_draw)) [[unlikely]] {
    arena.rewind(used);
    return PassError::BadDraw;
  }
  if (!last_job_.empty() && !set_job_next(last_job_, vertex_va)) [[unlikely]] return PassError::BadDraw;
  if (head_ == 0) head_ = vertex_va;
  board_ = board;
  last_job_ = tiler;
  ++draws_;
  return PassError::None;
}

PassError PassBuilder::finish(DescriptorArena& arena, PassChains* out) {
  if (!begun_) [[unlikely]] return PassError::NotBegun;
  ByteView framebuffer, fragment;
  uint64_t framebuffer_va = 0, fragment_va = 0;
  if (!arena.take(plan_.descriptor_bytes, kFramebufferAlignment, &framebuffer, &framebuffer_va) ||
      !arena.take(desc::common::fragment_job::kSize, kJobAlignment, &fragment, &fragment_va)) [[unlikely]]
    return PassError::ArenaFull;
  uint64_t tagged = 0;
  framebuffer_error_ = write_framebuffer(framebuffer, framebuffer_va, request_, plan_, &tagged);
  if (framebuffer_error_ != FramebufferError::None) [[unlikely]] return PassError::Framebuffer;
  if (!write_fragment_job(fragment, fragment_job_header(), request_, tagged)) [[unlikely]] return PassError::Framebuffer;
  PassChains chains;
  chains.vertex_tiler_head = head_;
  chains.jobs = board_.count();
  chains.fragment_job = fragment_va;
  chains.framebuffer = tagged;
  chains.tiler_context = tiler_context_;
  chains.plan = plan_;
  *out = chains;
  begun_ = false;
  return PassError::None;
}

}  // namespace hardware::mali_bifrost
