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

// Threads that share out the work of one loop, again and again: a step of inference on the CPU is thousands of loops of some ten to some hundred microseconds,
// too short to start threads for. Between loops the workers spin for a moment, then sleep.
#pragma once
#include <stdint.h>
#include "Ai/VectorMath.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/CacheLine.hpp"

namespace ai {

class WorkerPool {
 public:
  // `enable_wide` (which may be null) turns on the processor's wide registers for threads made from then on and says whether it could (see VectorMath.hpp):
  // it is called once, before the workers are made.
  WorkerPool(allocators::IAllocator& allocator, uint32_t threads, bool (*enable_wide)());
  ~WorkerPool();
  WorkerPool(const WorkerPool&) = delete;
  WorkerPool& operator=(const WorkerPool&) = delete;

  uint32_t threads() const { return static_cast<uint32_t>(threads_.count()); }
  // The inner loops for code run() runs. (Without threads, as in some tests, that is the caller's thread and these are the portable ones.)
  const VectorMath& math() const { return *math_; }

  // Runs work(i) for each i below `count` (at most a million) on the workers and waits for the last. One caller at a time; others wait their turn.
  template <class Work>
  void run(uint32_t count, Work&& work) {
    using Callable = std::remove_reference_t<Work>;
    start(count, [](void* context, uint32_t i) { (*static_cast<Callable*>(context))(i); }, &work);
  }

 private:
  using Function = void (*)(void* context, uint32_t index);
  // The loop in progress in one word, so that an index is claimed together with the proof that the loop is still that one: its number, its count, the next index.
  static constexpr uint32_t kIndexBits = 20;
  static constexpr uint64_t kIndexMask = (uint64_t{1} << kIndexBits) - 1;

  void start(uint32_t count, Function function, void* context);
  bool work_once();
  static void thread_main(void* self) { static_cast<WorkerPool*>(self)->work(); }
  void work();

  List<kernel::Thread*> threads_;
  const VectorMath* math_ = &portable_math();
  kernel::Mutex callers_;
  Function function_ = nullptr;
  void* context_ = nullptr;
  uint32_t loop_number_ = 0;
  bool stopping_ = false;
  alignas(kCacheLineSeparation) uint64_t loop_ = 0;
  alignas(kCacheLineSeparation) uint32_t done_ = 0;
  alignas(kCacheLineSeparation) uint32_t sleepers_ = 0;
  uint32_t caller_sleeps_ = 0;
  kernel::Semaphore wake_;
  kernel::Event finished_{true};
};

}  // namespace ai
