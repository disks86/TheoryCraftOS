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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"

namespace hardware::vc4_display {

namespace {

// GEN6 needs_bg_fill (10.5 step 3): the bottom plane has per-pixel alpha, leaves part of the screen uncovered, or is not opaque. No plane: fill.
bool needs_background(const PlanePlan* bottom, uint32_t hdisplay, uint32_t vdisplay) {
  if (!bottom) return true;
  const bool covers = bottom->crtc_x == 0 && bottom->crtc_y == 0 && bottom->crtc_w >= hdisplay && bottom->crtc_h >= vdisplay;
  return bottom->format.has_alpha || !covers || bottom->alpha != kOpaque;
}

}  // namespace

const char* commit_status_name(CommitStatus status) {
  switch (status) {
    case CommitStatus::Ok: return "ok";
    case CommitStatus::BadFifo: return "no such channel";
    case CommitStatus::Busy: return "previous flip pending";
    case CommitStatus::TooManyPlanes: return "too many planes";
    case CommitStatus::BadPlane: return "plane entry could not be built";
    case CommitStatus::OutOfLbm: return "out of line-buffer memory";
    case CommitStatus::OutOfUpm: return "out of UPM";
    case CommitStatus::OutOfDlistMemory: return "out of display-list memory";
  }
  return "unknown";
}

uint32_t ChannelLists::end_word() const {
  return hvs_.generation() == Generation::Gen6 ? reg::kScaler6Ctl0End : reg::kScalerCtl0End;
}

void ChannelLists::free_resources(Resources& r) {
  if (r.has_lbm) (void)hvs_.lbm().release(r.lbm_start);
  r.has_lbm = false;
  for (uint32_t i = 0; i < kMaxFbPlanes; ++i) {
    if (r.upm_handle[i] == 0) continue;
    (void)hvs_.upm().release(r.upm_start[i]);
    (void)hvs_.upm().give_handle(r.upm_handle[i]);
    r.upm_handle[i] = 0;
  }
}

void ChannelLists::free_list(List& list) {
  if (!list.valid) return;
  for (uint32_t i = 0; i < list.count; ++i) free_resources(list.planes[i].resources);
  (void)hvs_.dlist().release(list.head);
  list.valid = false;
  list.count = 0;
  list.head = 0;
}

void ChannelLists::free_retired(Retired& retired) {
  for (uint32_t i = 0; i < retired.count; ++i) free_resources(retired.planes[i]);
  (void)hvs_.dlist().release(retired.head);
  retired.count = 0;
}

void ChannelLists::retire_live(uint32_t fifo) {
  List& old = live_[fifo];
  if (!old.valid) return;
  // commit() keeps a free slot (it answers Busy otherwise), so a retire always has room.
  if (rule_ == RetireRule::AtFlip || !hvs_.channel_enabled(fifo) || retired_count_[fifo] >= kMaxRetiredLists) {
    free_list(old);
    return;
  }
  Retired& r = retired_[fifo][retired_count_[fifo]++];
  r.head = old.head;
  r.count = old.count;
  r.target = static_cast<uint8_t>((hvs_.frame_count(fifo) + 1) & 63);
  for (uint32_t i = 0; i < old.count; ++i) r.planes[i] = old.planes[i].resources;
  old.valid = false;
  old.count = 0;
  old.head = 0;
}

uint32_t ChannelLists::end_of_frame(uint32_t fifo) {
  if (fifo >= kFifoCount) [[unlikely]] return 0;
  if (rule_ == RetireRule::AfterFrame && hvs_.generation() == Generation::Gen6 && live_[fifo].valid)
    hvs_.set_background_fill(fifo, live_[fifo].needs_background);
  const bool running = hvs_.channel_enabled(fifo);
  const uint32_t count = hvs_.frame_count(fifo) & 63;
  uint32_t freed = 0, kept = 0;
  for (uint32_t i = 0; i < retired_count_[fifo]; ++i) {
    Retired& r = retired_[fifo][i];
    // Serial-number comparison modulo 64: the counter has passed the target when it is 1 to 31 frames beyond it.
    const bool passed = (((count - r.target) & 63) - 1) < 31;
    if (!running || passed) {
      free_retired(r);
      ++freed;
      continue;
    }
    if (kept != i) {
      retired_[fifo][kept] = r;
      r.count = 0;
    }
    ++kept;
  }
  retired_count_[fifo] = kept;
  return freed;
}

const PlaneEntry* ChannelLists::live_entry(uint32_t fifo, uint32_t index) const {
  if (fifo >= kFifoCount || !live_[fifo].valid || index >= live_[fifo].count) return nullptr;
  return &live_[fifo].planes[index].entry;
}

CommitStatus ChannelLists::commit(uint32_t fifo, ArrayView<const PlanePlan> planes, uint32_t hdisplay, uint32_t vdisplay) {
  if (fifo >= kFifoCount) [[unlikely]] return CommitStatus::BadFifo;
  if (pending_[fifo].valid || retired_count_[fifo] >= kMaxRetiredLists) [[unlikely]] return CommitStatus::Busy;
  const bool gen6 = hvs_.generation() == Generation::Gen6;
  List& next = pending_[fifo];
  next.count = 0;

  KernelWords kernels;
  kernels.default_kernel = hvs_.default_kernel();
  if (hvs_.nearest_kernel()) kernels.nearest_kernel = *hvs_.nearest_kernel();

  // Step 1: the entries, their LBM and UPM allocations.
  CommitStatus status = CommitStatus::Ok;
  uint32_t total = 1;   // the END word
  const PlanePlan* bottom = nullptr;
  for (const PlanePlan& plan : planes) {
    if (!plan.visible) continue;
    if (next.count >= kMaxChannelPlanes) [[unlikely]] {
      status = CommitStatus::TooManyPlanes;
      break;
    }
    Plane& plane = next.planes[next.count];
    plane = Plane{};
    if (!build_entry(hvs_.chip(), kernels, plan, plane.entry)) [[unlikely]] {
      status = CommitStatus::BadPlane;
      break;
    }
    ++next.count;   // from here on the plane's allocations are undone with the list
    plane.source_offset = plan.source_offset;
    if (plane.entry.lbm != kNoWord) {
      const Optional<uint32_t> start = hvs_.lbm().allocate(plane.entry.lbm_size);
      if (!start) [[unlikely]] {
        status = CommitStatus::OutOfLbm;
        break;
      }
      plane.resources.lbm_start = *start;
      plane.resources.has_lbm = true;
      (void)fill_lbm(plane.entry, *start);
    }
    if (gen6) {
      for (uint32_t i = 0; i < plane.entry.pointers; ++i) {
        const Optional<uint32_t> handle = hvs_.upm().take_handle();
        if (!handle) [[unlikely]] {
          status = CommitStatus::OutOfUpm;
          break;
        }
        const Optional<uint32_t> start = hvs_.upm().allocate(plane.entry.upm_bytes[i]);
        if (!start) [[unlikely]] {
          (void)hvs_.upm().give_handle(*handle);
          status = CommitStatus::OutOfUpm;
          break;
        }
        plane.resources.upm_handle[i] = *handle;
        plane.resources.upm_start[i] = *start;
        (void)fill_upm(plane.entry, i, *start, *handle, reg::kScaler6Ptr0UpmBuffSize2Lines);
      }
      if (status != CommitStatus::Ok) [[unlikely]] break;
    }
    total += plane.entry.count;
    bottom = bottom ? bottom : &plan;
  }

  // Step 2: the list.
  if (status == CommitStatus::Ok) {
    const Optional<uint32_t> head = gen6 ? hvs_.dlist().allocate_below(total, kGen6HeadLimit) : hvs_.dlist().allocate(total);
    if (!head) [[unlikely]] {
      status = CommitStatus::OutOfDlistMemory;
    } else {
      next.head = *head;
      next.valid = true;
    }
  }
  if (status != CommitStatus::Ok) [[unlikely]] {
    for (uint32_t i = 0; i < next.count; ++i) free_resources(next.planes[i].resources);
    next.count = 0;
    next.valid = false;
    return status;
  }
  uint32_t word = next.head;
  for (uint32_t i = 0; i < next.count; ++i) {
    Plane& plane = next.planes[i];
    plane.word = word;
    (void)hvs_.write_dlist(word, plane.entry.view());   // inside the allocation just made
    word += plane.entry.count;
  }
  const uint32_t end = end_word();
  (void)hvs_.write_dlist(word, ArrayView<const uint32_t>(&end, 1));

  // Steps 3, 5 and 6. Under AfterFrame a running GEN6 channel switches its background at the next end of frame.
  const bool running = hvs_.channel_enabled(fifo);
  next.needs_background = needs_background(bottom, hdisplay, vdisplay);
  if (!(rule_ == RetireRule::AfterFrame && gen6 && running)) hvs_.set_background_fill(fifo, next.needs_background);
  if (running) hvs_.mask_underrun(fifo);
  hvs_.set_list_head(fifo, next.head);
  if (!running) {
    // Nothing reads the old list: the new one is live now (the channel enable takes it).
    retire_live(fifo);
    live_[fifo] = next;
    next.valid = false;
    next.count = 0;
  }
  return CommitStatus::Ok;
}

bool ChannelLists::complete_flip(uint32_t fifo) {
  if (fifo >= kFifoCount || !pending_[fifo].valid) return false;
  if (!hvs_.flip_done(fifo, pending_[fifo].head)) return false;
  retire_live(fifo);
  live_[fifo] = pending_[fifo];
  pending_[fifo].valid = false;
  pending_[fifo].count = 0;
  hvs_.unmask_underrun(fifo);
  return true;
}

void ChannelLists::release(uint32_t fifo) {
  if (fifo >= kFifoCount) [[unlikely]] return;
  free_list(pending_[fifo]);
  free_list(live_[fifo]);
  for (uint32_t i = 0; i < retired_count_[fifo]; ++i) free_retired(retired_[fifo][i]);
  retired_count_[fifo] = 0;
}

AsyncStatus ChannelLists::async_update(uint32_t fifo, uint32_t index, const PlanePlan& plan) {
  if (fifo >= kFifoCount || !live_[fifo].valid || pending_[fifo].valid || index >= live_[fifo].count) [[unlikely]] return AsyncStatus::NoPlane;
  Plane& live = live_[fifo].planes[index];
  KernelWords kernels;
  kernels.default_kernel = hvs_.default_kernel();
  if (hvs_.nearest_kernel()) kernels.nearest_kernel = *hvs_.nearest_kernel();
  PlaneEntry next;
  if (!plan.visible || !build_entry(hvs_.chip(), kernels, plan, next)) return AsyncStatus::NeedsCommit;
  const PlaneEntry& old = live.entry;
  if (next.count != old.count || next.pos0 != old.pos0 || next.pos2 != old.pos2 || next.ptr0 != old.ptr0 || next.lbm != old.lbm ||
      next.lbm_size != old.lbm_size || next.pointers != old.pointers)
    return AsyncStatus::NeedsCommit;
  for (uint32_t i = 0; i < kMaxFbPlanes; ++i)
    if (next.upm_bytes[i] != old.upm_bytes[i]) return AsyncStatus::NeedsCommit;
  // The live allocations stay: the LBM word and the UPM fields are the live entry's.
  if (old.lbm != kNoWord) next.words[next.lbm] = old.words[old.lbm];
  if (hvs_.generation() == Generation::Gen6) {
    const uint32_t upm_fields = reg::kScaler6Ptr0UpmBase.mask() | reg::kScaler6Ptr0UpmHandle.mask() | reg::kScaler6Ptr0UpmBuffSize.mask();
    for (uint32_t i = 0; i < next.pointers; ++i) {
      const uint32_t at = next.pointer[i];
      next.words[at] = (next.words[at] & ~upm_fields) | (old.words[at] & upm_fields);
    }
  }
  for (uint32_t i = 0; i < next.count; ++i) {
    if (i == next.pos0 || i == next.pos2 || i == next.ptr0) continue;
    if (next.words[i] != old.words[i]) return AsyncStatus::NeedsCommit;
  }
  if (hvs_.generation() != Generation::Gen6 && plan.pointer[0] > 0xffffffffull) [[unlikely]] return AsyncStatus::BadAddress;
  // POS0, POS2, PTR0 in that order; the context words keep the HVS's state.
  const uint8_t order[3] = {next.pos0, next.pos2, next.ptr0};
  for (const uint8_t at : order) (void)hvs_.write_dlist(live.word + at, ArrayView<const uint32_t>(&next.words[at], 1));
  live.entry = next;
  live.source_offset = plan.source_offset;
  return AsyncStatus::Done;
}

AsyncStatus ChannelLists::page_flip(uint32_t fifo, uint32_t index, uint64_t base) {
  if (fifo >= kFifoCount || !live_[fifo].valid || index >= live_[fifo].count) [[unlikely]] return AsyncStatus::NoPlane;
  Plane& live = live_[fifo].planes[index];
  PlaneEntry& entry = live.entry;
  if (entry.ptr0 == kNoWord) [[unlikely]] return AsyncStatus::NoPlane;
  const uint64_t address = base + live.source_offset;
  if (hvs_.generation() == Generation::Gen6) {
    if (address > 0xffffffffffull) [[unlikely]] return AsyncStatus::BadAddress;
    uint32_t& ptr0 = entry.words[entry.ptr0];
    uint32_t& ptr1 = entry.words[entry.ptr0 + 1];
    ptr0 = (ptr0 & ~reg::kScaler6Ptr0UpperAddr.mask()) | reg::kScaler6Ptr0UpperAddr.place(static_cast<uint32_t>(address >> 32));
    ptr1 = static_cast<uint32_t>(address);
    (void)hvs_.write_dlist(live.word + entry.ptr0, ArrayView<const uint32_t>(&ptr0, 1));
    (void)hvs_.write_dlist(live.word + entry.ptr0 + 1, ArrayView<const uint32_t>(&ptr1, 1));
    return AsyncStatus::Done;
  }
  if (address > 0xffffffffull) [[unlikely]] return AsyncStatus::BadAddress;
  entry.words[entry.ptr0] = static_cast<uint32_t>(address);
  (void)hvs_.write_dlist(live.word + entry.ptr0, ArrayView<const uint32_t>(&entry.words[entry.ptr0], 1));
  return AsyncStatus::Done;
}

// --- FlipQueue

bool FlipQueue::push(uint32_t fifo, uint32_t index, uint64_t base, const IFlipFence* fence, uint64_t cookie) {
  if (count_ >= kMaxQueuedFlips) [[unlikely]] return false;
  flips_[count_++] = Flip{fifo, index, base, fence, cookie};
  return true;
}

uint32_t FlipQueue::pump(ChannelLists& lists, Done done, void* context) {
  uint32_t blocked = 0;   // bit f: an earlier flip of channel f is still waiting
  uint32_t written = 0, kept = 0;
  for (uint32_t i = 0; i < count_; ++i) {
    const Flip flip = flips_[i];
    const uint32_t bit = flip.fifo < 32 ? uint32_t{1} << flip.fifo : 0;
    const bool ready = (blocked & bit) == 0 && (!flip.fence || flip.fence->signalled());
    if (!ready) {
      blocked |= bit;
      flips_[kept++] = flip;
      continue;
    }
    const AsyncStatus status = lists.page_flip(flip.fifo, flip.index, flip.base);
    written += status == AsyncStatus::Done;
    if (done) done(context, flip.cookie, status);
  }
  count_ = kept;
  return written;
}

void FlipQueue::drop(uint32_t fifo, Done done, void* context) {
  uint32_t kept = 0;
  for (uint32_t i = 0; i < count_; ++i) {
    const Flip flip = flips_[i];
    if (flip.fifo != fifo) {
      flips_[kept++] = flip;
      continue;
    }
    if (done) done(context, flip.cookie, AsyncStatus::NoPlane);
  }
  count_ = kept;
}

}  // namespace hardware::vc4_display
