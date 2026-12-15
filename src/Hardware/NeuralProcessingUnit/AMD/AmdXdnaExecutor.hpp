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

#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Clock/IClock.hpp"
#include "Hardware/NeuralProcessingUnit/AMD/AmdXdnaDevice.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {

// Runs programs on an AMD NPU whose firmware is up (a context of the whole array, as aie2_ctx.c and aie2_message.c make and use one). A program is a PDI,
// which sets the array up, and then any number of runs, each a list of run-time instructions (a transaction) with up to kMostArguments memory addresses.
// hardware::aie makes both. One run at a time; not thread safe.
//
// The NPU sees a 64 MiB "heap" of host memory at a fixed address of its own, where the PDIs, the instructions and the command list live; the data of a run can
// be anywhere in host memory, each argument in one physically contiguous piece.
class AmdXdnaExecutor {
 public:
  static constexpr uint64_t kHeapSize = 64u << 20, kHeapAddress = 0x4000000;  // dev_mem_size, AIE2_DEVM_BASE
  static constexpr uint32_t kPdiAlignment = 1u << 15;                         // dev_mem_buf_shift: the firmware is told addresses in this unit
  static constexpr uint32_t kMostPrograms = 32, kMostArguments = 5;           // MAX_NUM_CUS; the five buffers of a run
  static constexpr uint64_t kMostInstructions = 1u << 20;                     // bytes of one run's instructions

  AmdXdnaExecutor(AmdXdnaDevice& device, allocators::IAllocator& allocator, const IClock* clock);
  ~AmdXdnaExecutor();
  AmdXdnaExecutor(const AmdXdnaExecutor&) = delete;
  AmdXdnaExecutor& operator=(const AmdXdnaExecutor&) = delete;

  // Takes the array and gives the firmware the programs, which are copied. On failure everything is undone. The device must be running and an XDNA 2 with
  // all eight columns: that is what the programs are made for (Unsupported otherwise).
  AmdXdnaError start(ArrayView<const ConstByteView> programs);
  void stop();
  // Runs `instructions` on the array set up by program number `program` and waits for the end. `arguments` are bus addresses. The caller has flushed what the
  // NPU reads, and flushes what it wrote before reading it. After an error that leaves the array in an unknown state the context is closed: running() is false.
  AmdXdnaError run(uint32_t program, ConstByteView instructions, ArrayView<const uint64_t> arguments);

  bool running() const { return running_; }
  // The firmware did not confirm that it closed the context, so the NPU may still write to the memory of the last run: it must never be used again.
  bool memory_lost() const { return memory_lost_; }
  // The firmware's status word of the last command that failed, and where start() stopped ("" if it did not).
  uint32_t last_status() const { return last_status_; }
  const char* failed_step() const { return failed_step_; }
  // Microseconds spent in runs so far (0 without a clock).
  uint64_t busy_us() const { return __atomic_load_n(&busy_us_, __ATOMIC_RELAXED); }

 private:
  AmdXdnaError open_channel(const AmdXdnaContext& context);
  AmdXdnaError configure(ArrayView<const ConstByteView> programs);
  AmdXdnaError execute(uint32_t program, ConstByteView instructions, ArrayView<const uint64_t> arguments);

  AmdXdnaDevice& device_;
  allocators::IAllocator& allocator_;
  const IClock* clock_;
  AmdXdnaMailbox channel_;
  ArrayView<uint8_t> heap_;
  uint64_t command_offset_ = 0, instructions_offset_ = 0;  // in the heap
  uint32_t context_ = 0, programs_ = 0;
  uint32_t last_status_ = 0;
  const char* failed_step_ = "";
  uint64_t busy_us_ = 0;
  bool has_context_ = false, running_ = false, memory_lost_ = false;
};

}  // namespace hardware
