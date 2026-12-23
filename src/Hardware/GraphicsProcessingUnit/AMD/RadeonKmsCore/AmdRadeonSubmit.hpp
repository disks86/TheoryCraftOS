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

// Radeon IB scheduling (docs/Hardware/AMD/RadeonKmsCore.md 9.4, 10.2, 10.4 and 10.6): the IB pool in GTT and its release by fence, the
// buffer domains and the UVD segment rule, cross-ring synchronization with semaphores and the CPU fallback, the scheduling of one IB on
// a ring (room, VM ID, sync, VM flush, constant IB, IB call, fence, commit), and the ring and IB tests.
//
// The packets are the family's (IAmdRadeonCpPackets): this unit decides what is emitted in which order and with which room.
//
// Locking: the scheduler's lock is taken by schedule() and the tests and covers every ring it writes (as the reference's single ring
// lock does). Under it the scheduler may wait for a fence (room on a ring, a CPU sync); the fence completion path never takes it.
// The IB pool has its own lock and is called with or without the scheduler's.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonVm.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::amd_radeon {

// 9.4.
namespace domain {
inline constexpr uint32_t kCpu = 1, kGtt = 2, kVram = 4;
}
namespace ib_pool {
inline constexpr uint64_t kBytes = 16 * 64 * 1024;
inline constexpr uint64_t kAlignment = 256;
inline constexpr uint64_t kSemaphoreBytes = 8;
}  // namespace ib_pool
// The IB pool is mapped write-combined from Bonaire on.
inline bool ib_pool_write_combined(const AmdRadeonChip& chip) { return chip.at_least(Family::Bonaire); }
// 9.4: a buffer of a UVD stream [start, start + bytes) must not cross a 256 MiB boundary and must lie in the firmware buffer's segment.
[[nodiscard]] bool uvd_segment_ok(uint64_t start, uint64_t bytes, uint64_t firmware_address);

// A piece of the IB pool.
struct PoolAllocation {
  uint64_t offset = 0;        // inside the pool
  uint64_t bytes = 0;
  uint64_t gpu_address = 0;   // pool address + offset
  uint64_t vm_address = 0;    // inside every VM: 1 MiB + offset (10.2)
  ArrayView<uint32_t> words;  // the CPU's view
  bool valid() const { return bytes != 0; }
};

enum class PoolStatus : uint8_t { Ok, Full, BadSize, NotReady };

// 9.4 / 10.2: the IB pool (also the home of the 8-byte semaphores, 10.4). A piece is given back with the fence of the submission that
// used it and is reused once that fence has signalled.
class AmdRadeonIbPool {
 public:
  explicit AmdRadeonIbPool(allocators::IAllocator& allocator) : pending_(allocator) {}

  // `memory`: the pool as the CPU sees it (ib_pool::kBytes, 256-byte aligned GPU address `gpu_address`).
  [[nodiscard]] bool init(ArrayView<uint32_t> memory, uint64_t gpu_address);
  bool ready() const { return !memory_.empty(); }
  // `bytes` at `alignment` (256 for an IB, 8 for a semaphore). Full: nothing fits now (call reclaim() or wait for a fence).
  [[nodiscard]] PoolStatus allocate(uint64_t bytes, uint64_t alignment, PoolAllocation* out);
  // Gives a piece back once `fence` has signalled (an invalid fence: now).
  void release(const PoolAllocation& piece, const RingFence& fence);
  // Frees every piece whose fence has signalled; returns how many.
  uint32_t reclaim(IAmdRadeonFenceQuery& fences);
  uint32_t pending() const;
  // After a reset: every fence is complete or failed, so everything pending is free.
  void release_all_pending();

 private:
  struct Pending {
    uint64_t offset = 0;
    RingFence fence;
  };
  static constexpr uint32_t kPieces = 1024;

  mutable kernel::Mutex lock_;
  RangeAllocator<kPieces> space_;
  List<Pending> pending_;
  ArrayView<uint32_t> memory_;
  uint64_t gpu_address_ = 0;
};

// The family's CP packets used here.
struct IbCall {
  uint64_t address = 0;   // GPU address (pool address, or the VM address inside a VM)
  uint32_t words = 0;
  uint32_t vm_id = 0;     // 0 outside a VM
  bool constant = false;  // a constant-engine IB (Tahiti and later)
};
class IAmdRadeonCpPackets {
 public:
  // Whether the chip has semaphores (R600-class MEM_SEMAPHORE) and they are enabled.
  virtual bool semaphores() const = 0;
  // Signal (wait = false) or wait on the 8-byte semaphore at `address`. False: this ring cannot do it now, and nothing was written.
  [[nodiscard]] virtual bool emit_semaphore(AmdRadeonRing& ring, RingIndex index, uint64_t address, bool wait) = 0;
  virtual void emit_vm_flush(AmdRadeonRing& ring, RingIndex index, uint32_t vm_id, uint64_t directory_address) = 0;
  virtual void emit_ib(AmdRadeonRing& ring, RingIndex index, const IbCall& call) = 0;
  // The fence packet: writes `seq` to the ring's fence slot and raises the ring's interrupt.
  virtual void emit_fence(AmdRadeonRing& ring, RingIndex index, uint64_t seq) = 0;

 protected:
  IAmdRadeonCpPackets() = default;
  ~IAmdRadeonCpPackets() = default;
};

// 10.4: what one IB waits for: the latest needed fence of each ring, and the semaphores used for it (4 slots).
class AmdRadeonSync {
 public:
  static constexpr uint32_t kSlots = 4;
  // Keeps the later of the fence already needed on that ring and this one.
  void need(const RingFence& fence);
  RingFence needed(RingIndex ring) const { return needed_[static_cast<uint32_t>(ring)]; }
  uint32_t semaphores_used() const { return semaphore_count_; }
  uint32_t cpu_waits() const { return cpu_waits_; }

 private:
  friend class AmdRadeonScheduler;
  RingFence needed_[kRingCount];
  PoolAllocation semaphores_[kSlots];
  RingIndex signallers_[kSlots] = {};   // the ring that signals each semaphore
  uint32_t semaphore_count_ = 0;
  uint32_t cpu_waits_ = 0;
};

enum class ScheduleStatus : uint8_t { Ok, NotReady, TooBig, NoRoom, NoMemory, Deadlock, TimedOut, Invalid };
const char* schedule_status_name(ScheduleStatus status);

// One IB to schedule.
struct IbSubmission {
  RingIndex ring = RingIndex::Gfx;
  uint64_t address = 0;          // GPU address of the IB (or its VM address)
  uint32_t words = 0;
  uint64_t const_address = 0;    // constant-engine IB (Tahiti and later), 0 words: none
  uint32_t const_words = 0;
  VmClient* vm = nullptr;        // the VM of the submission, or null
  uint64_t directory_address = 0;
  uint64_t vm_generation = 0;
};

class AmdRadeonScheduler final : public IAmdRadeonFenceQuery {
 public:
  // Words reserved on the ring for one IB: semaphores, the flush, the call and the fence (10.2).
  static constexpr uint32_t kIbRingWords = 64 + 4 * 8;
  static constexpr uint32_t kSemaphoreRingWords = 16;

  AmdRadeonScheduler(const AmdRadeonChip& chip, IAmdRadeonCpPackets& packets, AmdRadeonIbPool& pool, AmdRadeonVmIds* vm_ids)
      : chip_(chip), packets_(packets), pool_(pool), vm_ids_(vm_ids) {}
  ~AmdRadeonScheduler() = default;

  // Makes a started ring known (after its ring test passed).
  void attach(RingIndex index, AmdRadeonRing& ring, AmdRadeonFenceRing& fences);
  void detach(RingIndex index);
  bool ready(RingIndex index) const;
  // The time a fence wait may take before the ring's lockup test decides (the "lockup timeout" option, 10 s by default).
  void set_wait_timeout(uint64_t timeout_us) { wait_timeout_us_ = timeout_us; }

  bool fence_signalled(const RingFence& fence) override;
  [[nodiscard]] ScheduleStatus wait(const RingFence& fence, uint64_t timeout_us);

  // 10.2 steps 1 to 7. On success `*fence` is the IB's fence; the semaphores of `sync` are released with it.
  [[nodiscard]] ScheduleStatus schedule(const IbSubmission& submission, AmdRadeonSync& sync, RingFence* fence);

 private:
  [[nodiscard]] ScheduleStatus allocate_locked(RingIndex index, uint32_t words);
  [[nodiscard]] ScheduleStatus sync_rings_locked(AmdRadeonSync& sync, RingIndex target);
  [[nodiscard]] ScheduleStatus wait_locked(const RingFence& fence);

  struct Slot {
    AmdRadeonRing* ring = nullptr;
    AmdRadeonFenceRing* fences = nullptr;
  };
  AmdRadeonChip chip_;
  IAmdRadeonCpPackets& packets_;
  AmdRadeonIbPool& pool_;
  AmdRadeonVmIds* vm_ids_;
  kernel::Mutex lock_;
  Slot slots_[kRingCount];
  uint64_t wait_timeout_us_ = 10'000'000;
};

// 10.6: the family's scratch register and the packet that writes it.
class IAmdRadeonScratchTest {
 public:
  virtual uint32_t read_scratch() = 0;
  virtual void write_scratch(uint32_t value) = 0;
  // Ring words of the scratch write packet.
  virtual uint32_t scratch_write_words() const = 0;
  virtual void emit_scratch_write(AmdRadeonRing& ring, uint32_t value) = 0;
  // Writes the same packet into an IB; returns the words written (0: no room).
  virtual uint32_t ib_scratch_write(ArrayView<uint32_t> ib, uint32_t value) = 0;

 protected:
  IAmdRadeonScratchTest() = default;
  ~IAmdRadeonScratchTest() = default;
};

namespace ring_test {
inline constexpr uint32_t kInitial = 0xCAFEDEAD;
inline constexpr uint32_t kWritten = 0xDEADBEEF;
inline constexpr uint64_t kRingTimeoutUs = 100'000;
inline constexpr uint64_t kIbTimeoutUs = 1'000'000;
}  // namespace ring_test
enum class RingTestStatus : uint8_t { Passed, NoRoom, TimedOut, Failed, NoMemory };
// Ring test: the scratch register gets kInitial, the ring writes kWritten, polled every microsecond for 100 ms.
[[nodiscard]] RingTestStatus run_ring_test(AmdRadeonRing& ring, IAmdRadeonScratchTest& scratch, driver::ITimeSource& time);
// IB test: the same write from an IB of the pool, the IB's fence waited for up to 1 s.
[[nodiscard]] RingTestStatus run_ib_test(AmdRadeonScheduler& scheduler, AmdRadeonIbPool& pool, RingIndex ring, IAmdRadeonScratchTest& scratch);

}  // namespace hardware::amd_radeon
