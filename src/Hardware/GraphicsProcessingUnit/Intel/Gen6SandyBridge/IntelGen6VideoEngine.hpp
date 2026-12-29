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

// The video engine as the decode sessions see it (docs/Hardware/Intel/Gen6SandyBridge.Video.md sections 2.2 and 2.3, and the main
// document's sections 9.1, 9.2, 9.4, 10.3 and 15.5):
//
//  - memory: every buffer a picture uses (the decoded surfaces, the row stores, the direct-mode motion vectors, the bit plane, the slice
//    data and the batch itself) is device memory below 4 GiB, bound by IntelGen6Gt at the same address in the GGTT and the aliasing
//    PPGTT, at the LLC cache level (9.4: the CPU and the engine see the same bytes without cache maintenance on this part);
//  - running a batch: one request on the video ring (10.3: the wake-up sequence, the flush and the breadcrumb are the request path's),
//    an unprivileged batch from the PPGTT (the MFX commands need no privilege), waited for with a timeout. The engine has no hardware
//    context (2.2), so sessions never share state and any number of them may be open at once: their batches are ordered by the ring;
//  - a batch that does not finish: the engine is hung. run() then calls the request path's recovery for the video engine itself
//    (15.5: the reset, the hung request failed, every other engine's work replayed), so that no request still uses the session's
//    buffers when it frees them, and returns Timeout.
//
// IIntelGen6VideoEngine is the interface the sessions are written against; IntelGen6VideoEngine is the one over the GT and the request
// path, and the host tests also drive a model of the engine through it.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Requests.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen6 {

// One buffer of the video engine: the memory and its graphics address (GGTT and PPGTT alike, below 4 GiB, page aligned).
struct Gen6VideoBuffer {
  driver::DmaBuffer memory;
  uint64_t gpu = 0;
  uint32_t generation = 0;   // the engine's generation() when it was bound: an address of another generation means nothing
  bool valid() const { return memory.valid() && gpu != 0; }
  ByteView view() const { return memory.view(); }
  uint64_t size() const { return memory.size(); }
};

class IIntelGen6VideoEngine {
 public:
  // A zeroed buffer of `bytes` rounded up to whole pages, bound for the engine. BadArgument for 0 bytes or more than 4 GiB;
  // OutOfMemory; NoSpace (the GGTT is full); NotReady (the GT does not run). `*out` is released first.
  [[nodiscard]] virtual intel_mem::MemStatus allocate(uint64_t bytes, Gen6VideoBuffer* out) = 0;
  // Unbinds and frees the buffer (nothing happens for an empty one). Only for a buffer no unfinished request uses: run() returns
  // only once its request has completed or was failed by the recovery.
  virtual void release(Gen6VideoBuffer* buffer) = 0;
  // Runs the first `dwords` of `batch` (which ends with MI_BATCH_BUFFER_END, padded to a quadword) on the video ring and waits for it.
  // Ok; BadArgument (an empty batch, an odd or oversized length); Timeout (the engine hung; recovered); Invalid (the request was
  // failed, or the GPU is wedged); NotReady (suspended or not started).
  [[nodiscard]] virtual intel_mem::MemStatus run(const Gen6VideoBuffer& batch, uint32_t dwords) = 0;
  // The engine can take work (the GT runs and is not wedged).
  virtual bool usable() const = 0;
  // 9.6: the CPU-side swizzle of Y-tiled surfaces (the decoded pictures are Y-tiled, Video section 1).
  virtual intel_mem::Swizzle y_swizzle() const = 0;
  // Changes whenever the engine is attached to a GT anew (a stop and a start of the instance): buffers of an older generation are
  // not bound any more, and a session holding them is dead.
  virtual uint32_t generation() const = 0;

 protected:
  ~IIntelGen6VideoEngine() = default;
};

class IntelGen6VideoEngine final : public IIntelGen6VideoEngine {
 public:
  // The default wait for one picture: far beyond what the largest picture (2048 x 2048, section 1) takes.
  static constexpr uint64_t kDefaultTimeoutUs = 2'000'000;

  // Detached until attach().
  explicit IntelGen6VideoEngine(allocators::IAllocator& allocator, uint64_t timeout_us = kDefaultTimeoutUs)
      : allocator_(allocator), timeout_us_(timeout_us) {}
  IntelGen6VideoEngine(const IntelGen6VideoEngine&) = delete;
  IntelGen6VideoEngine& operator=(const IntelGen6VideoEngine&) = delete;

  [[nodiscard]] intel_mem::MemStatus allocate(uint64_t bytes, Gen6VideoBuffer* out) override;
  void release(Gen6VideoBuffer* buffer) override;
  [[nodiscard]] intel_mem::MemStatus run(const Gen6VideoBuffer& batch, uint32_t dwords) override;
  bool usable() const override;
  intel_mem::Swizzle y_swizzle() const override;
  uint32_t generation() const override;

  // The GT and its request path (started), from now on until detach(); a new generation.
  void attach(IntelGen6Gt& gt, IntelGen6Requests& requests);
  // Before the GT and the request path go (the instance's stop): no new call reaches them, and the calls under way are waited for
  // (`timeout_us`, in steps of `time`). Sessions still open afterwards get NotReady, and release() only frees memory (the GGTT went
  // with the GT, so the engine cannot reach it). False if a call was still under way at the timeout (a wait of at most the run
  // timeout, which then still ends on its own).
  [[nodiscard]] bool detach(driver::ITimeSource& time, uint64_t timeout_us);
  bool attached() const;

  // Counters for the boot log and the tests.
  uint64_t batches() const { return __atomic_load_n(&batches_, __ATOMIC_RELAXED); }
  uint64_t hangs() const { return __atomic_load_n(&hangs_, __ATOMIC_RELAXED); }

 private:
  // A call that uses the GT or the request path: counted while it runs, refused once detached.
  class Use {
   public:
    explicit Use(const IntelGen6VideoEngine& engine);
    ~Use();
    Use(const Use&) = delete;
    Use& operator=(const Use&) = delete;
    explicit operator bool() const { return entered_; }

   private:
    const IntelGen6VideoEngine& engine_;
    bool entered_ = false;
  };

  IntelGen6Gt* gt_ = nullptr;               // set while attached (guarded by mutex_; used by a Use)
  IntelGen6Requests* requests_ = nullptr;
  allocators::IAllocator& allocator_;
  uint64_t timeout_us_;
  intel_mem::Swizzle swizzle_ = intel_mem::Swizzle::None;   // read once: the set-up of 7.3 step 4 does not change it while running
  mutable kernel::Mutex mutex_;
  bool attached_ = false;
  uint32_t generation_ = 0;             // guarded by mutex_
  mutable uint32_t users_ = 0;          // guarded by mutex_
  uint64_t batches_ = 0, hangs_ = 0;    // atomics (sessions on several threads)
};

}  // namespace hardware::intel_gen6
