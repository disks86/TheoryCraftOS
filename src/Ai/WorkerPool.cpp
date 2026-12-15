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

#include "Ai/WorkerPool.hpp"

namespace ai {

namespace {
constexpr uint32_t kSpins = 20000;      // (some 50 to 100 microseconds)
void pause() {
#if defined(__x86_64__)
  __builtin_ia32_pause();
#elif defined(__aarch64__)
  __asm__ volatile("yield");
#endif
}
}  // namespace

WorkerPool::WorkerPool(allocators::IAllocator& allocator, uint32_t threads, bool (*enable_wide)()) : threads_(allocator) {
  if (!kernel::running()) return;
  const bool wide = enable_wide && enable_wide();
  if (!threads_.reserve(threads)) [[unlikely]] return;
  for (uint32_t i = 0; i < threads; ++i) {
    kernel::Thread* thread = kernel::spawn(&WorkerPool::thread_main, this, "ai-worker", -1, -1, 256 * 1024);
    if (!thread || !threads_.push_back(thread)) [[unlikely]] break;
  }
  if (threads_.count()) math_ = &vector_math(wide);      // (the workers read it only once there is a loop)
}

WorkerPool::~WorkerPool() {
  __atomic_store_n(&stopping_, true, __ATOMIC_SEQ_CST);
  wake_.release(threads());
  for (kernel::Thread* thread : threads_.view()) kernel::join(thread);
}

void WorkerPool::start(uint32_t count, Function function, void* context) {
  if (count == 0) return;
  if (threads_.count() == 0 || count > kIndexMask) {
    for (uint32_t i = 0; i < count; ++i) function(context, i);
    return;
  }
  kernel::ScopedMutex one(callers_);
  function_ = function;
  context_ = context;
  __atomic_store_n(&done_, 0u, __ATOMIC_RELAXED);
  ++loop_number_;
  __atomic_store_n(&loop_, uint64_t{loop_number_ & 0xFFFFFFu} << (2 * kIndexBits) | uint64_t{count} << kIndexBits, __ATOMIC_SEQ_CST);
  if (const uint32_t sleeping = __atomic_exchange_n(&sleepers_, 0u, __ATOMIC_SEQ_CST)) wake_.release(sleeping);
  for (uint32_t spin = 0; spin < kSpins && __atomic_load_n(&done_, __ATOMIC_ACQUIRE) != count; ++spin) pause();
  if (__atomic_load_n(&done_, __ATOMIC_ACQUIRE) == count) return;
  __atomic_store_n(&caller_sleeps_, 1u, __ATOMIC_SEQ_CST);
  while (__atomic_load_n(&done_, __ATOMIC_SEQ_CST) != count) finished_.wait(10000);
  __atomic_store_n(&caller_sleeps_, 0u, __ATOMIC_RELAXED);
}

// Claims one index of the loop in progress and does it; false if there is none left.
bool WorkerPool::work_once() {
  uint64_t seen = __atomic_load_n(&loop_, __ATOMIC_ACQUIRE);
  uint32_t index, count;
  do {
    index = static_cast<uint32_t>(seen & kIndexMask), count = static_cast<uint32_t>(seen >> kIndexBits & kIndexMask);
    if (index >= count) return false;
  } while (!__atomic_compare_exchange_n(&loop_, &seen, seen + 1, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
  // (the index is ours, so the loop cannot end and these two cannot change before done_ counts it)
  function_(context_, index);
  if (__atomic_add_fetch(&done_, 1u, __ATOMIC_SEQ_CST) == count && __atomic_load_n(&caller_sleeps_, __ATOMIC_SEQ_CST)) finished_.set();
  return true;
}

void WorkerPool::work() {
  uint32_t idle = 0;
  while (!__atomic_load_n(&stopping_, __ATOMIC_RELAXED)) {
    if (work_once()) {
      idle = 0;
      continue;
    }
    if (++idle < kSpins) {
      pause();
      continue;
    }
    idle = 0;
    __atomic_add_fetch(&sleepers_, 1u, __ATOMIC_SEQ_CST);
    // (a loop published before the line above did not count this worker as asleep: look once more; a wake-up too many does no harm)
    if (work_once()) continue;
    wake_.acquire();
  }
}

}  // namespace ai
