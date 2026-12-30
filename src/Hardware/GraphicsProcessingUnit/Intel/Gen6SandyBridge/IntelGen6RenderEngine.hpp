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

// The render and blitter engines as the 3D device sees them (docs/Hardware/Intel/Gen6SandyBridge.md sections 9.1, 9.2, 9.4, 10.3, 10.5,
// 11.1 and 15.5):
//
//  - memory: every buffer of the device (vertex and index buffers, images, the kernel heap, the command and state buffers of a batch,
//    the scratch target of the PIPE_CONTROL writes) is device memory below 4 GiB, bound by IntelGen6Gt at the same address in the GGTT and
//    the aliasing PPGTT at the LLC cache level (9.4), so the CPU and the engines see the same bytes without cache maintenance, and the
//    PIPE_CONTROL post-sync writes of an unprivileged batch reach their target (the erratum of 9.2: they are not translated through the
//    PPGTT, so the target must be bound in the GGTT at the same address);
//  - running a batch: one request on the render ring in the device's own hardware context (10.5: created as a copy of the golden image
//    when the engine is attached, so that the 3D state of other clients' contexts is never inherited) or on the blitter ring, as an
//    unprivileged batch from the PPGTT, waited for with a timeout. A batch that does not finish is a hang: the request path's recovery
//    runs for that engine (15.5: the hung request failed, the other engines' work replayed) and run() returns Timeout, so that nothing is
//    still using the device's memory when it returns.
//
// IIntelGen6RenderEngine is what IntelGen6GraphicsDevice is written against; IntelGen6RenderEngine is the one over the GT and the request
// path. The host tests drive a model of the engines through the interface.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Requests.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoEngine.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_gen6 {

// A buffer of the render engine: the same shape as the video engine's (memory, graphics address, the engine generation it was bound in).
using Gen6GpuBuffer = Gen6VideoBuffer;

class IIntelGen6RenderEngine {
 public:
  // A zeroed buffer of `bytes` rounded up to whole pages. BadArgument for 0 bytes or more than 4 GiB; OutOfMemory; NoSpace (the GGTT is
  // full); NotReady (not attached). `*out` is released first.
  [[nodiscard]] virtual intel_mem::MemStatus allocate(uint64_t bytes, Gen6GpuBuffer* out) = 0;
  // Unbinds and frees the buffer. Only for a buffer no unfinished request uses (run() returns only once its request is over).
  virtual void release(Gen6GpuBuffer* buffer) = 0;
  // Runs the first `dwords` of `batch` (ended by MI_BATCH_BUFFER_END, padded to a quadword) on `engine` (Render or Blitter) and waits.
  // Ok; BadArgument (an empty, odd or oversized length, the video engine); Unsupported (the blitter of a pre-production part, section 16);
  // Timeout (the engine hung, recovered); Invalid (the request was failed or the GPU is wedged); NotReady.
  [[nodiscard]] virtual intel_mem::MemStatus run(Engine engine, const Gen6GpuBuffer& batch, uint32_t dwords) = 0;
  virtual bool usable() const = 0;
  // Section 16: whether the blitter may be used (revision 8 and later).
  virtual bool blitter_usable() const = 0;
  // Section 1: the tier's thread counts and URB size.
  virtual const TierLimits& limits() const = 0;
  // Changes at every attach: buffers of an older generation are not bound any more.
  virtual uint32_t generation() const = 0;
  // 9.6: whether the GT stores tiled surfaces with bit-6 swizzling (set up once by 7.3 step 4), which the CPU must apply when it tiles or
  // detiles through a plain mapping (X: the 9/10 mode, Y: the 9 mode).
  virtual bool swizzling() const = 0;

 protected:
  ~IIntelGen6RenderEngine() = default;
};

class IntelGen6RenderEngine final : public IIntelGen6RenderEngine {
 public:
  static constexpr uint64_t kDefaultTimeoutUs = 2'000'000;

  explicit IntelGen6RenderEngine(allocators::IAllocator& allocator, uint64_t timeout_us = kDefaultTimeoutUs)
      : allocator_(allocator), timeout_us_(timeout_us) {}
  IntelGen6RenderEngine(const IntelGen6RenderEngine&) = delete;
  IntelGen6RenderEngine& operator=(const IntelGen6RenderEngine&) = delete;

  [[nodiscard]] intel_mem::MemStatus allocate(uint64_t bytes, Gen6GpuBuffer* out) override;
  void release(Gen6GpuBuffer* buffer) override;
  [[nodiscard]] intel_mem::MemStatus run(Engine engine, const Gen6GpuBuffer& batch, uint32_t dwords) override;
  bool usable() const override;
  bool blitter_usable() const override;
  const TierLimits& limits() const override;
  uint32_t generation() const override;
  bool swizzling() const override;

  // The GT and its request path (started): the device's render context is created (a copy of the saved golden image). NotReady before
  // the default image was saved, OutOfMemory; the engine stays detached then.
  [[nodiscard]] intel_mem::MemStatus attach(IntelGen6Gt& gt, IntelGen6Requests& requests);
  // Before the GT and the request path go: no new call reaches them, the calls under way are waited for, and the render context is
  // destroyed. False when a call was still under way at the timeout (the context is then left to the request path's stop()).
  [[nodiscard]] bool detach(driver::ITimeSource& time, uint64_t timeout_us);
  bool attached() const;

  uint64_t batches() const { return __atomic_load_n(&batches_, __ATOMIC_RELAXED); }
  uint64_t hangs() const { return __atomic_load_n(&hangs_, __ATOMIC_RELAXED); }

 private:
  class Use {
   public:
    explicit Use(const IntelGen6RenderEngine& engine);
    ~Use();
    Use(const Use&) = delete;
    Use& operator=(const Use&) = delete;
    explicit operator bool() const { return entered_; }

   private:
    const IntelGen6RenderEngine& engine_;
    bool entered_ = false;
  };

  allocators::IAllocator& allocator_;
  uint64_t timeout_us_;
  IntelGen6Gt* gt_ = nullptr;               // set while attached (guarded by mutex_; used through a Use)
  IntelGen6Requests* requests_ = nullptr;
  IntelGen6Context* context_ = nullptr;     // the device's render context
  bool blitter_ = false;
  bool swizzling_ = false;                  // the set-up report's (guarded by mutex_)
  const TierLimits* limits_ = &tier_limits(Tier::Gt1);
  mutable kernel::Mutex mutex_;
  bool attached_ = false;
  uint32_t generation_ = 0;                 // guarded by mutex_
  mutable uint32_t users_ = 0;              // guarded by mutex_
  uint64_t batches_ = 0, hangs_ = 0;        // atomics
};

}  // namespace hardware::intel_gen6
