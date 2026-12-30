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

// Where the 3D device of Navi 1x (AmdNavi1xGraphicsDevice) gets its memory and runs its work (docs/Hardware/AMD/Navi1x.md 9.2, 10.4,
// 10.6): IAmdNavi1xGdQueue is what the device needs; AmdNavi1xGdRingQueue is the queue of a running chip: GTT buffers from the unit's
// memory layer (CPU-visible and snooped, so the CPU's writes need no flush before a submit and its reads none after one), and one job a
// run on the kernel graphics ring: CONTEXT_CONTROL with the preamble bits of 10.4 (a context switch on the first job), the indirect
// buffer at VMID 0 and the 32-bit fence of 10.4, then a wait for that fence.
//
// The queue keeps no state between runs other than its buffers and the ring's fence sequence; it is used by one thread at a time (the
// device's caller serialises, contract 4.3), while the ring's submitter takes its own mutex against the kernel's other users of the ring.
#pragma once

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xSubmit.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi1x {

// GPU memory as the queue gives it: the CPU view (zeroed) and the GPU address (aligned as asked).
struct GdMemory {
  ByteView cpu;
  uint64_t gpu = 0;
  bool valid() const { return !cpu.empty(); }
};

class IAmdNavi1xGdQueue {
 public:
  // `bytes` of GPU memory at an `alignment` (a power of two, at most 64 KiB). False when none is left.
  [[nodiscard]] virtual bool allocate(uint64_t bytes, uint64_t alignment, GdMemory* out) = 0;
  // Gives back a block allocate() handed out (found by its GPU address); `memory` is emptied.
  virtual void release(GdMemory& memory) = 0;
  // Runs the indirect buffer of `dwords` at `address` and waits for it. False when it was refused, failed or timed out.
  [[nodiscard]] virtual bool run(uint64_t address, uint32_t dwords) = 0;

 protected:
  constexpr IAmdNavi1xGdQueue() = default;
  ~IAmdNavi1xGdQueue() = default;
};

// Why the last run of AmdNavi1xGdRingQueue failed.
enum class GdQueueStatus : uint8_t {
  kOk,
  kNoFences,       // the ring has no fence slot in the write-back pages (init)
  kSubmit,         // the ring's submitter refused the job (`submit_status`)
  kTimedOut,       // the fence did not arrive within the timeout
  kFailed,         // the fence was abandoned (a reset)
  kBadRequest,     // a run without init(), an empty or oversized buffer
  kLost,           // an earlier job never signalled its fence: the queue refuses work and keeps every block (see lost())
};
const char* gd_queue_status_name(GdQueueStatus status);

class AmdNavi1xGdRingQueue final : public IAmdNavi1xGdQueue {
 public:
  AmdNavi1xGdRingQueue(allocators::IAllocator& allocator, IAmdNavi1xGpuMemory& memory, amd_core::AmdCoreRing& ring,
                       amd_core::AmdCoreWriteback& writeback, driver::ITimeSource& time, uint64_t timeout_us = 10'000'000)
      : memory_(memory), ring_(ring), writeback_(writeback), time_(time), timeout_us_(timeout_us), blocks_(allocator) {}
  ~AmdNavi1xGdRingQueue();
  AmdNavi1xGdRingQueue(const AmdNavi1xGdRingQueue&) = delete;
  AmdNavi1xGdRingQueue& operator=(const AmdNavi1xGdRingQueue&) = delete;

  // The fences of the graphics ring (its slot in the write-back pages). False: the ring has none (kNoFences).
  [[nodiscard]] bool init();

  [[nodiscard]] bool allocate(uint64_t bytes, uint64_t alignment, GdMemory* out) override;
  void release(GdMemory& memory) override;
  [[nodiscard]] bool run(uint64_t address, uint32_t dwords) override;

  GdQueueStatus last_status() const { return status_; }
  SubmitStatus submit_status() const { return submit_status_; }
  uint64_t runs() const { return runs_; }
  uint64_t blocks() const { return blocks_.count(); }
  // True once a submitted job's fence timed out or was abandoned. The CP may still be reading that job's IB and data, or
  // writing into any block, so from then on release() keeps each block allocated (nothing is handed out again while the ring
  // may use it), and allocate() and run() refuse (kLost). The blocks go back to the memory layer in the destructor, which the
  // device runs on stop()/suspend() right before the graphics core is halted.
  bool lost() const { return lost_; }

 private:
  IAmdNavi1xGpuMemory& memory_;
  amd_core::AmdCoreRing& ring_;
  amd_core::AmdCoreWriteback& writeback_;
  driver::ITimeSource& time_;
  uint64_t timeout_us_;
  Optional<amd_core::AmdCoreFences> fences_;
  Optional<AmdNavi1xRingSubmitter> submitter_;
  Hive<amd_fw::GpuBuffer> blocks_;
  bool first_job_ = true;
  bool lost_ = false;
  uint64_t runs_ = 0;
  GdQueueStatus status_ = GdQueueStatus::kOk;
  SubmitStatus submit_status_ = SubmitStatus::kOk;
};

}  // namespace hardware::amd_navi1x
