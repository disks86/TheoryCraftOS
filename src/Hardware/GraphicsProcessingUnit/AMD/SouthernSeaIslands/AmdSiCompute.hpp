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

// The GFX7 compute queues (docs/Hardware/AMD/SouthernSeaIslands.md sections 6.5, 7.9, 10.2, 7.11 and the MQD of the Structures
// companion, generated into AmdSiMqdLayout.hpp):
//   - AmdSiMec: 7.9 steps 1 to 3: the MEC un-halted, CP_CPF_DEBUG bit 23, and an end-of-pipe buffer (2 * 2048 bytes, zeroed, through
//     the GART) programmed for every pipe in use, each selected through SRBM_GFX_CNTL;
//   - AmdSiComputeQueue: one hardware queue (MEC 1 or 2, pipe 0-3, queue 0-7): its ring and a descriptor page through the GART, the queue
//     programming of 7.9 step 4 in amdgpu's order (the MQD filled in memory first, from the values of step 4 and the current contents of
//     the other CP_HQD_* registers; then words 54-85 written to CP_HQD_VMID .. CP_MQD_CONTROL and last words 51-53, so the queue becomes
//     active only when everything else is in place), submission through the write-pointer shadow and the doorbell (6.5, 10.2), the read
//     pointer from its report word, and the dequeue of 7.9 step 4.3 before the queue's memory goes back;
//   - the compute ring test of 7.11 (SET_UCONFIG_REG of the scratch register, polled by MMIO).
//
// The descriptor page holds the MQD (512 bytes) at 0, the read-pointer report at 2048 and the write-pointer shadow at 2304, each on lines of
// its own (the CP writes the report, the CPU the shadow). Only GFX7 has these queues; on GFX6 every call refuses.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPageTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRing.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_si {

inline constexpr uint32_t kMecPipes = 4;           // per MEC (7.9)
inline constexpr uint32_t kMecQueuesPerPipe = 8;
inline constexpr uint32_t kMaxMecs = 2;            // Kaveri
inline constexpr uint32_t kEopBytesPerPipe = 2 * 2048;
inline constexpr uint32_t kComputeDoorbellBase = 0x10;  // 6.5: amdgpu's slot of compute ring n is 0x10 + n

// A hardware queue: `me` is the MEC (1, or 2 on Kaveri), as SRBM_GFX_CNTL's MEID takes it.
struct ComputeQueueId {
  uint32_t me = 1;
  uint32_t pipe = 0;
  uint32_t queue = 0;
};
// True when the chip has that MEC, pipe and queue.
bool compute_queue_valid(Chip chip, ComputeQueueId id);

class AmdSiMec {
 public:
  AmdSiMec(AmdSiRegisterAccess& access, Chip chip) : access_(access), chip_(chip) {}
  ~AmdSiMec() { stop(); }
  AmdSiMec(const AmdSiMec&) = delete;
  AmdSiMec& operator=(const AmdSiMec&) = delete;

  // 7.9 steps 1 to 3 for the pipes in `pipe_mask` (bit (me - 1) * 4 + pipe). False, with the MEC halted again and nothing kept, on GFX6,
  // for a pipe the chip lacks, an empty mask, or when memory or the GART runs out.
  [[nodiscard]] bool start(allocators::IAllocator& allocator, AmdSiGart& gart, uint32_t pipe_mask);
  // Halts the MEC (CP_MEC_CNTL) and gives the end-of-pipe buffers back. The queues must have been destroyed first.
  void stop();
  bool started() const { return pipe_mask_ != 0; }
  uint32_t pipe_mask() const { return pipe_mask_; }
  // The GPU address of a pipe's end-of-pipe buffer (0 for a pipe not in use).
  uint64_t eop_gpu(uint32_t me, uint32_t pipe) const;
  ByteView eop_memory(uint32_t me, uint32_t pipe) const;   // for the test models

 private:
  static constexpr uint32_t kSlots = kMaxMecs * kMecPipes;
  AmdSiRegisterAccess& access_;
  Chip chip_;
  AmdSiGart* gart_ = nullptr;
  uint32_t pipe_mask_ = 0;
  driver::DmaBuffer eop_[kSlots];
  uint64_t eop_gpu_[kSlots] = {};
};

enum class ComputeProgramStatus : uint8_t {
  Programmed,
  DequeueTimedOut,   // a queue left active did not dequeue within the time-out; programmed anyway, as the drivers do (7.9 step 4.3)
  NotCreated,
  BadDoorbell,       // no doorbell space, or the slot is beyond it or beyond DOORBELL_OFFSET
};

class AmdSiComputeQueue {
 public:
  static constexpr uint32_t kMinBytes = 4096;
  static constexpr uint32_t kMaxBytes = 8u << 20;
  static constexpr uint32_t kAlignWords = 16;        // 10.2
  static constexpr uint32_t kMqdOffset = 0;
  static constexpr uint32_t kRptrReportOffset = 2048;
  static constexpr uint32_t kWptrShadowOffset = 2304;

  AmdSiComputeQueue(AmdSiRegisterAccess& access, Chip chip, ComputeQueueId id) : access_(access), chip_(chip), id_(id) {}
  ~AmdSiComputeQueue() { destroy(); }
  AmdSiComputeQueue(const AmdSiComputeQueue&) = delete;
  AmdSiComputeQueue& operator=(const AmdSiComputeQueue&) = delete;

  // The ring (a power of two from 4 KiB to 8 MiB) and the descriptor page, both through `gart`. False (nothing kept) on GFX6, for a queue
  // the chip lacks, a bad size, or when memory or the GART runs out.
  [[nodiscard]] bool create(allocators::IAllocator& allocator, AmdSiGart& gart, uint32_t ring_bytes);
  // Dequeues the queue if it was programmed (7.9 step 4.3), then gives the memory back.
  void destroy();
  bool ready() const { return gart_ != nullptr; }
  ComputeQueueId id() const { return id_; }
  uint64_t ring_gpu() const { return ring_gpu_; }
  uint64_t descriptor_gpu() const { return page_gpu_; }
  uint32_t bytes() const { return bytes_; }
  uint32_t doorbell() const { return doorbell_; }
  ByteView ring_memory() const { return ring_.view(); }      // for the test models
  ByteView descriptor_memory() const { return page_.view(); }

  // 7.9 step 4 with the doorbell `slot` of `doorbells` (the doorbell BAR, 6.5). The MEC must have been started.
  [[nodiscard]] ComputeProgramStatus program(driver::IRegisterSpace* doorbells, uint32_t slot);
  // Copies `packets` to the ring, pads to 16 words with the GFX7 filler, stores the write pointer in the shadow word and rings the
  // doorbell. False (nothing written) when not programmed, for an empty list, or when the ring has not room for them.
  [[nodiscard]] bool submit(ArrayView<const uint32_t> packets);
  // Words free between the write pointer and the reported read pointer (one word is kept back).
  uint32_t free_words();
  uint32_t read_pointer();
  uint32_t write_pointer() const { return wptr_; }
  // The MQD word `index` as it is in memory (0 beyond it).
  uint32_t mqd_word(uint32_t index) const;

 private:
  // 7.9 step 4.3 with the queue selected: dequeue when active; false when the time-out passed.
  [[nodiscard]] bool dequeue_selected();
  void release();

  AmdSiRegisterAccess& access_;
  Chip chip_;
  ComputeQueueId id_;
  AmdSiGart* gart_ = nullptr;
  driver::IRegisterSpace* doorbells_ = nullptr;
  driver::DmaBuffer ring_;
  driver::DmaBuffer page_;
  uint64_t ring_gpu_ = 0;
  uint64_t page_gpu_ = 0;
  uint32_t bytes_ = 0;
  uint32_t wptr_ = 0;
  uint32_t doorbell_ = 0;
  bool programmed_ = false;
  kernel::Mutex mutex_;
};

// 7.11 on a compute queue: 0xCAFEDEAD to SCRATCH_REG0 by MMIO, a SET_UCONFIG_REG of 0xDEADBEEF through the queue, polled 1 us per step.
[[nodiscard]] RingTestStatus compute_ring_test(AmdSiRegisterAccess& access, AmdSiComputeQueue& queue);

}  // namespace hardware::amd_si
