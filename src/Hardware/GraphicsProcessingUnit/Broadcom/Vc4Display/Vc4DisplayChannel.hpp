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

// The display list of each HVS channel (docs/Hardware/Broadcom/Vc4Display.md 10.5, 10.6): building a frame's list from planned planes (LBM and UPM
// allocations, the entries in z order, the END word, the background, the underrun mask, the head write), completing the flip at the pixel valve's
// VFP_START and only then freeing the old list, asynchronous plane updates in place, and asynchronous page flips with their fence-ordered queue.
//
// Not synchronized: the display device holds its lock around every call, as for Hvs. The object is large (two lists of up to kMaxChannelPlanes entries per
// channel): allocate it, do not put it on a stack.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHvs.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayPlane.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vc4_display {

// Planes on one channel: the writeback CRTC is offered 32 overlays (Vc4Display.Downstream.md section 4).
inline constexpr uint32_t kMaxChannelPlanes = 32;

enum class CommitStatus : uint8_t {
  Ok,
  BadFifo,
  Busy,               // the previous flip has not completed, or (AfterFrame) old lists wait for their frame: wait (section 15, commit step 2)
  TooManyPlanes,
  BadPlane,           // an entry could not be built
  OutOfLbm,
  OutOfUpm,           // no UPM space or no free handle
  OutOfDlistMemory,
};
const char* commit_status_name(CommitStatus status);

enum class AsyncStatus : uint8_t {
  Done,
  NeedsCommit,        // the entry differs in more than POS0, POS2 and PTR0 (10.6): make a normal commit
  NoPlane,            // no live list, a flip still pending, or no such plane
  BadAddress,         // the new address does not fit the pointer (GEN4/GEN5: 32 bits)
};

// When an old list is freed. AtFlip: as soon as the flip to the new list completed (mainline, 10.5 step 8). AfterFrame: the Raspberry Pi kernel's rule
// (Vc4Display.Downstream.md section 5): the old list is tagged with the channel's 6-bit frame counter + 1 and freed at an end-of-frame interrupt once the
// counter has reached the tag; on GEN6 the background enable recorded by a commit is also applied at end of frame.
enum class RetireRule : uint8_t { AtFlip, AfterFrame };
inline constexpr uint32_t kMaxRetiredLists = 4;

class ChannelLists {
 public:
  explicit ChannelLists(Hvs& hvs, RetireRule rule = RetireRule::AtFlip) : hvs_(hvs), rule_(rule) {}

  // 10.5 steps 1 to 6 for one channel. `planes` in z order, bottom first; invisible plans are left out. `hdisplay`/`vdisplay` for the GEN6 background
  // test. Nothing is allocated or written when it fails. When the channel is not running, the new list is live at once and the old one is freed.
  [[nodiscard]] CommitStatus commit(uint32_t fifo, ArrayView<const PlanePlan> planes, uint32_t hdisplay, uint32_t vdisplay);
  // 10.5 steps 7 and 8, at the channel's VFP_START: true when the pending list became live (the old one is then freed and, on GEN4/GEN5, the underrun
  // interrupt unmasked).
  bool complete_flip(uint32_t fifo);
  bool flip_pending(uint32_t fifo) const { return fifo < kFifoCount && pending_[fifo].valid; }
  bool has_live(uint32_t fifo) const { return fifo < kFifoCount && live_[fifo].valid; }
  // The channel was disabled: every list, LBM and UPM allocation of it is freed.
  void release(uint32_t fifo);
  // The channel's end-of-frame interrupt (AfterFrame): GEN6 applies the recorded background enable; retired lists whose frame has passed are freed (all
  // of them when the channel no longer runs). Returns how many lists were freed.
  uint32_t end_of_frame(uint32_t fifo);
  uint32_t retired_lists(uint32_t fifo) const { return fifo < kFifoCount ? retired_count_[fifo] : 0; }

  // 10.6: the plane `index` (among the visible planes, bottom first) of the live list takes `plan` in place.
  [[nodiscard]] AsyncStatus async_update(uint32_t fifo, uint32_t index, const PlanePlan& plan);
  // 10.6: a new framebuffer for plane `index`: the pointer becomes `base` plus the plane's source offset (the Raspberry Pi kernel's correction; GEN6 C0
  // and D0 both write UPPER_ADDR into PTR0 and the low bits into PTR1).
  [[nodiscard]] AsyncStatus page_flip(uint32_t fifo, uint32_t index, uint64_t base);

  // Inspection (tests, the scanout of the device).
  uint32_t live_head(uint32_t fifo) const { return fifo < kFifoCount ? live_[fifo].head : 0; }
  uint32_t pending_head(uint32_t fifo) const { return fifo < kFifoCount ? pending_[fifo].head : 0; }
  uint32_t live_planes(uint32_t fifo) const { return fifo < kFifoCount ? live_[fifo].count : 0; }
  const PlaneEntry* live_entry(uint32_t fifo, uint32_t index) const;

 private:
  // What a plane holds in the on-chip memories.
  struct Resources {
    uint32_t lbm_start = 0;
    bool has_lbm = false;
    uint32_t upm_start[kMaxFbPlanes] = {};
    uint32_t upm_handle[kMaxFbPlanes] = {};   // 0: none
  };
  struct Plane {
    PlaneEntry entry;
    uint32_t word = 0;              // first word of the entry in display-list SRAM
    Resources resources;
    uint32_t source_offset = 0;
  };
  struct List {
    bool valid = false;
    bool needs_background = true;   // GEN6 needs_bg_fill of this frame
    uint32_t head = 0;
    uint32_t count = 0;
    Plane planes[kMaxChannelPlanes];
  };
  // A list waiting for its frame to pass (AfterFrame).
  struct Retired {
    uint32_t head = 0;
    uint32_t count = 0;
    uint8_t target = 0;
    Resources planes[kMaxChannelPlanes];
  };

  void free_list(List& list);
  void free_resources(Resources& resources);
  void free_retired(Retired& retired);
  // The old live list after a flip: freed now (AtFlip, or the channel stopped) or retired with a frame target.
  void retire_live(uint32_t fifo);
  uint32_t end_word() const;

  Hvs& hvs_;
  RetireRule rule_;
  List live_[kFifoCount];
  List pending_[kFifoCount];
  Retired retired_[kFifoCount][kMaxRetiredLists];
  uint32_t retired_count_[kFifoCount] = {};
};

// The fence a deferred page flip waits for (the GPU or another device still writing the new buffer). The display device adapts its fence timelines.
class IFlipFence {
 public:
  virtual bool signalled() const = 0;

 protected:
  ~IFlipFence() = default;
};

// Asynchronous page flips whose pointer write waits for a fence (10.6): flips of one channel are written in the order they were queued, each once its
// fence has signalled (none: at once), and `done` is called right after the write.
inline constexpr uint32_t kMaxQueuedFlips = 16;
class FlipQueue {
 public:
  using Done = void (*)(void* context, uint64_t cookie, AsyncStatus status);
  // False when the queue is full.
  [[nodiscard]] bool push(uint32_t fifo, uint32_t index, uint64_t base, const IFlipFence* fence, uint64_t cookie);
  // Writes every flip that is ready; returns how many were written. A flip whose plane is gone is reported with its status, not retried.
  uint32_t pump(ChannelLists& lists, Done done, void* context);
  // The channel is going away: its queued flips are dropped and reported as NoPlane.
  void drop(uint32_t fifo, Done done, void* context);
  uint32_t size() const { return count_; }

 private:
  struct Flip {
    uint32_t fifo;
    uint32_t index;
    uint64_t base;
    const IFlipFence* fence;
    uint64_t cookie;
  };
  Flip flips_[kMaxQueuedFlips] = {};
  uint32_t count_ = 0;
};

}  // namespace hardware::vc4_display
