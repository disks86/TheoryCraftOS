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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoEngine.hpp"

namespace hardware::intel_gen6 {

using intel_mem::CacheLevel;
using intel_mem::MemStatus;

namespace {
constexpr uint64_t kPage = IntelGen6Gt::kPage;
constexpr uint64_t k4G = 1ull << 32;
}  // namespace

IntelGen6VideoEngine::Use::Use(const IntelGen6VideoEngine& engine) : engine_(engine) {
  kernel::ScopedMutex lock(engine_.mutex_);
  entered_ = engine_.attached_;
  engine_.users_ += entered_ ? 1u : 0u;
}

IntelGen6VideoEngine::Use::~Use() {
  if (!entered_) return;
  kernel::ScopedMutex lock(engine_.mutex_);
  --engine_.users_;
}

void IntelGen6VideoEngine::attach(IntelGen6Gt& gt, IntelGen6Requests& requests) {
  kernel::ScopedMutex lock(mutex_);
  gt_ = &gt;
  requests_ = &requests;
  swizzle_ = gt.setup_report().swizzle.y;   // 7.3 step 4 does not change it while the GT runs (resume repeats the same choice)
  ++generation_;
  attached_ = true;
}

uint32_t IntelGen6VideoEngine::generation() const {
  kernel::ScopedMutex lock(mutex_);
  return generation_;
}

intel_mem::Swizzle IntelGen6VideoEngine::y_swizzle() const {
  kernel::ScopedMutex lock(mutex_);
  return swizzle_;
}

bool IntelGen6VideoEngine::attached() const {
  kernel::ScopedMutex lock(mutex_);
  return attached_;
}

bool IntelGen6VideoEngine::detach(driver::ITimeSource& time, uint64_t timeout_us) {
  {
    kernel::ScopedMutex lock(mutex_);
    attached_ = false;   // gt_ and requests_ stay until the calls under way are done; nothing new reaches them
  }
  constexpr uint64_t kStepUs = 100;
  for (uint64_t waited = 0;; waited += kStepUs) {
    {
      kernel::ScopedMutex lock(mutex_);
      if (users_ == 0) return true;
    }
    if (waited >= timeout_us) [[unlikely]] return false;
    time.delay_us(kStepUs);
  }
}

MemStatus IntelGen6VideoEngine::allocate(uint64_t bytes, Gen6VideoBuffer* out) {
  release(out);
  if (bytes == 0 || bytes > k4G - kPage) [[unlikely]] return MemStatus::BadArgument;
  Use use(*this);
  if (!use) [[unlikely]] return MemStatus::NotReady;
  const uint64_t rounded = (bytes + kPage - 1) & ~(kPage - 1);
  if (!out->memory.allocate(allocator_, rounded, kPage, driver::DmaZone::Below4G)) [[unlikely]] return MemStatus::OutOfMemory;
  // 9.4: the LLC level; the engine and the CPU then share the bytes without flushes. Not mappable: the CPU uses its own view.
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

void IntelGen6VideoEngine::release(Gen6VideoBuffer* buffer) {
  if (buffer->gpu != 0) {
    Use use(*this);
    if (use && buffer->generation == generation()) (void)gt_->unbind(buffer->gpu, buffer->memory.size());
    // The unbind fails only when the GGTT is not running (the GT stopped: no engine runs, so nothing can reach the memory) or for an
    // address bind() never returned; either way the memory can go. Once detached the GT is gone and is not touched.
    buffer->gpu = 0;
  }
  buffer->memory.release();
}

MemStatus IntelGen6VideoEngine::run(const Gen6VideoBuffer& batch, uint32_t dwords) {
  if (!batch.valid() || dwords == 0 || (dwords & 1u) != 0 || uint64_t{dwords} * 4u > batch.size()) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  Use use(*this);
  if (!use || batch.generation != generation()) [[unlikely]] return MemStatus::NotReady;
  Submission s;
  s.engine = Engine::Video;
  s.batch = batch.gpu;
  s.privileged = false;   // 10.3: from the PPGTT, where bind() mapped every buffer at its GGTT address
  uint64_t fence = 0;
  MemStatus st = requests_->submit(s, &fence);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  __atomic_fetch_add(&batches_, 1, __ATOMIC_RELAXED);
  st = requests_->wait(Engine::Video, fence, timeout_us_);
  if (st == MemStatus::Timeout) [[unlikely]] {
    // 15.5 for the video engine: the hung request is failed, so nothing is left that uses this session's buffers. A recovery that
    // fails leaves the GPU wedged, which fails every outstanding request: the same holds.
    __atomic_fetch_add(&hangs_, 1, __ATOMIC_RELAXED);
    (void)requests_->recover(static_cast<uint8_t>(1u << static_cast<uint32_t>(Engine::Video)));
    if (!requests_->completed(Engine::Video, fence)) [[unlikely]] (void)requests_->wait(Engine::Video, fence, timeout_us_);
    return MemStatus::Timeout;
  }
  return st;
}

bool IntelGen6VideoEngine::usable() const {
  Use use(*this);
  return use && gt_->running() && requests_->started() && !requests_->wedged() && gt_->engine_in_use(Engine::Video);
}

}  // namespace hardware::intel_gen6
