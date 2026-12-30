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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6RenderEngine.hpp"

namespace hardware::intel_gen6 {

using intel_mem::CacheLevel;
using intel_mem::MemStatus;

namespace {
constexpr uint64_t kPage = IntelGen6Gt::kPage;
constexpr uint64_t k4G = 1ull << 32;
}  // namespace

IntelGen6RenderEngine::Use::Use(const IntelGen6RenderEngine& engine) : engine_(engine) {
  kernel::ScopedMutex lock(engine_.mutex_);
  entered_ = engine_.attached_;
  engine_.users_ += entered_ ? 1u : 0u;
}

IntelGen6RenderEngine::Use::~Use() {
  if (!entered_) return;
  kernel::ScopedMutex lock(engine_.mutex_);
  --engine_.users_;
}

MemStatus IntelGen6RenderEngine::attach(IntelGen6Gt& gt, IntelGen6Requests& requests) {
  if (attached()) [[unlikely]] return MemStatus::Busy;
  // 10.5: the device's own context, a copy of the saved default image.
  IntelGen6Context* context = nullptr;
  const MemStatus st = requests.create_context(&context);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  kernel::ScopedMutex lock(mutex_);
  gt_ = &gt;
  requests_ = &requests;
  context_ = context;
  blitter_ = gt.identity().blitter_usable() && gt.engine_in_use(Engine::Blitter);
  limits_ = &gt.identity().limits();
  swizzling_ = gt.setup_report().swizzling();   // 7.3 step 4 does not change it while the GT runs (resume repeats the same choice)
  ++generation_;
  attached_ = true;
  return MemStatus::Ok;
}

bool IntelGen6RenderEngine::attached() const {
  kernel::ScopedMutex lock(mutex_);
  return attached_;
}

uint32_t IntelGen6RenderEngine::generation() const {
  kernel::ScopedMutex lock(mutex_);
  return generation_;
}

bool IntelGen6RenderEngine::blitter_usable() const {
  kernel::ScopedMutex lock(mutex_);
  return attached_ && blitter_;
}

bool IntelGen6RenderEngine::swizzling() const {
  kernel::ScopedMutex lock(mutex_);
  return swizzling_;
}

const TierLimits& IntelGen6RenderEngine::limits() const {
  kernel::ScopedMutex lock(mutex_);
  return *limits_;
}

bool IntelGen6RenderEngine::detach(driver::ITimeSource& time, uint64_t timeout_us) {
  {
    kernel::ScopedMutex lock(mutex_);
    if (!attached_) return true;
    attached_ = false;
  }
  constexpr uint64_t kStepUs = 100;
  for (uint64_t waited = 0;; waited += kStepUs) {
    {
      kernel::ScopedMutex lock(mutex_);
      if (users_ == 0) break;
    }
    if (waited >= timeout_us) [[unlikely]] return false;
    time.delay_us(kStepUs);
  }
  // No call is under way: the context goes (destroy_context waits for its requests and switches away from it first).
  IntelGen6Context* context = context_;
  context_ = nullptr;
  if (context && requests_->destroy_context(context) != MemStatus::Ok) [[unlikely]] return false;
  return true;
}

MemStatus IntelGen6RenderEngine::allocate(uint64_t bytes, Gen6GpuBuffer* out) {
  release(out);
  if (bytes == 0 || bytes > k4G - kPage) [[unlikely]] return MemStatus::BadArgument;
  Use use(*this);
  if (!use) [[unlikely]] return MemStatus::NotReady;
  const uint64_t rounded = (bytes + kPage - 1) & ~(kPage - 1);
  if (!out->memory.allocate(allocator_, rounded, kPage, driver::DmaZone::Below4G)) [[unlikely]] return MemStatus::OutOfMemory;
  // 9.4: the LLC level (no cache maintenance); bound in both tables at one address (9.2), not in the CPU aperture.
  intel_mem::GgttPlacement placement;
  placement.mappable = false;
  uint64_t address = 0;
  const MemStatus st = gt_->bind_contiguous(out->memory.bus(), out->memory.size(), CacheLevel::Cached, placement, &address);
  if (st != MemStatus::Ok) [[unlikely]] {
    out->memory.release();
    return st;
  }
  out->gpu = address;
  out->generation = generation();
  return MemStatus::Ok;
}

void IntelGen6RenderEngine::release(Gen6GpuBuffer* buffer) {
  if (buffer->gpu != 0) {
    Use use(*this);
    // A failed unbind means the GGTT is not running (no engine can reach the memory) or an address bind() never returned: the memory
    // can go either way.
    if (use && buffer->generation == generation()) (void)gt_->unbind(buffer->gpu, buffer->memory.size());
    buffer->gpu = 0;
  }
  buffer->memory.release();
}

MemStatus IntelGen6RenderEngine::run(Engine engine, const Gen6GpuBuffer& batch, uint32_t dwords) {
  if (engine == Engine::Video || !batch.valid() || dwords == 0 || (dwords & 1u) != 0 || uint64_t{dwords} * 4u > batch.size()) [[unlikely]]
    return MemStatus::BadArgument;
  Use use(*this);
  if (!use || batch.generation != generation()) [[unlikely]] return MemStatus::NotReady;
  if (engine == Engine::Blitter && !blitter_) [[unlikely]] return MemStatus::Unsupported;
  Submission s;
  s.engine = engine;
  s.batch = batch.gpu;
  s.privileged = false;   // 10.3: from the PPGTT, where every buffer is mapped at its GGTT address
  s.context = engine == Engine::Render ? context_ : nullptr;
  uint64_t fence = 0;
  MemStatus st = requests_->submit(s, &fence);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  __atomic_fetch_add(&batches_, 1, __ATOMIC_RELAXED);
  st = requests_->wait(engine, fence, timeout_us_);
  if (st == MemStatus::Timeout) [[unlikely]] {
    // 15.5 for this engine: the hung request is failed, so no request is left that uses the device's buffers.
    __atomic_fetch_add(&hangs_, 1, __ATOMIC_RELAXED);
    (void)requests_->recover(static_cast<uint8_t>(1u << static_cast<uint32_t>(engine)));
    if (!requests_->completed(engine, fence)) [[unlikely]] (void)requests_->wait(engine, fence, timeout_us_);
    return MemStatus::Timeout;
  }
  return st;
}

bool IntelGen6RenderEngine::usable() const {
  Use use(*this);
  return use && gt_->running() && requests_->started() && !requests_->wedged() && gt_->engine_in_use(Engine::Render);
}

}  // namespace hardware::intel_gen6
