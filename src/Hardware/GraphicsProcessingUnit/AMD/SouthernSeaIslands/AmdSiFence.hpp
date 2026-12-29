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

// The fence driver of the GFX6 / GFX7 rings (docs/Hardware/AMD/SouthernSeaIslands.md sections 10.4 and 14.2):
//   - one driver::FenceTimeline per ring that writes fences (the GFX6 CP rings 0 to 2, the GFX7 graphics ring, two GFX7 compute queues,
//     the two DMA / SDMA engines), each with its own 8-byte fence word in the write-back page;
//   - the 32-bit sequence a fence packet writes is the low half of the timeline's 64-bit number: process() widens the word it reads back
//     against the last number signalled and never signals beyond the last number created (a stale or garbage word is ignored);
//   - which rings an interrupt concerns (14.2: CP_INT 176-178 and EOP 181 on GFX6; EOP 181 by engine on GFX7; DMA traps 224 / 244);
//   - abandoning every outstanding fence of a ring as failed (hang recovery, device lost, stop);
//   - semaphore slots (10.4 MEM_SEMAPHORE, 10.8 / 10.9 SEMAPHORE) in the same page: a signal on one ring and a wait on another share an
//     8-byte word.
//
// process() reads the page and signals the timelines: it runs in a thread (the device's deferred work) or in a waiter's poll loop, never in
// the fast interrupt routine (FenceTimeline::signal takes a mutex). The timelines are thread-safe; the semaphore pool is lock-free.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRing.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_si {

enum class FenceRing : uint8_t { Cp0, Cp1, Cp2, Compute0, Compute1, Dma0, Dma1, Count };
inline constexpr uint32_t kFenceRingCount = static_cast<uint32_t>(FenceRing::Count);
const char* fence_ring_name(FenceRing ring);

// Whether the generation has the ring (GFX6: CP 0-2, DMA 0-1; GFX7: CP 0, compute 0-1, SDMA 0-1).
bool fence_ring_exists(Generation generation, FenceRing ring);

// 14.2: the rings an interrupt entry may have completed fences on, one bit per FenceRing. EndOfPipe and CpRing on GFX6 name their ring;
// on GFX7 engine 0 is the graphics ring and engines 1 and 2 (the MECs) mean the compute queues; DmaTrap names its engine. Everything else: 0.
uint32_t fence_rings_of(Generation generation, const IhEvent& event);

class AmdSiFences {
 public:
  // Fence words take write-back fence slots [first_slot, first_slot + kFenceRingCount); semaphore words the kSemaphores slots after them.
  static constexpr uint32_t kSemaphores = 16;
  static constexpr uint32_t kSlotsUsed = kFenceRingCount + kSemaphores;

  AmdSiFences() = default;
  AmdSiFences(const AmdSiFences&) = delete;
  AmdSiFences& operator=(const AmdSiFences&) = delete;

  // False when the page is not ready or the slots do not fit it.
  [[nodiscard]] bool init(Generation generation, AmdSiWriteback& writeback, uint32_t first_slot);
  bool ready() const { return writeback_ != nullptr; }
  // Forgets the page (before it goes back): every ring answers as if it did not exist until init() runs again. The timelines keep their
  // numbers, so fences created later are still newer than every earlier one. Abandon the rings first.
  void detach() { writeback_ = nullptr; }

  // The GPU address the ring's fence packets write (0 for a ring the generation lacks or before init).
  uint64_t address(FenceRing ring) const;
  // The next fence of the ring: its timeline number (the packet writes the low 32 bits: sequence_word()). 0 for a ring that does not exist.
  [[nodiscard]] uint64_t next(FenceRing ring);
  static uint32_t sequence_word(uint64_t fence) { return static_cast<uint32_t>(fence); }

  // Reads the ring's fence word and signals its timeline up to it. Returns the number signalled (unchanged when nothing new).
  uint64_t process(FenceRing ring);
  // process() for every ring in `mask` (bits of fence_rings_of), or every ring.
  void process_mask(uint32_t mask);
  void process_all() { process_mask((1u << kFenceRingCount) - 1); }

  // A look without waiting.
  [[nodiscard]] bool finished(FenceRing ring, uint64_t fence) const;
  [[nodiscard]] driver::FenceStatus status(FenceRing ring, uint64_t fence);
  // Blocks for up to `timeout_us` (real time, through the timeline's condition variable) until the fence is signalled by whoever processes
  // the ring (the device's deferred work). Failed for a ring that does not exist.
  [[nodiscard]] driver::FenceStatus wait(FenceRing ring, uint64_t fence, uint64_t timeout_us);
  // The write-back fence slot the ring's word occupies (what AmdSiWriteback::fence_gpu takes).
  uint32_t fence_slot(FenceRing ring) const { return slot(ring); }
  uint64_t last_created(FenceRing ring) const;
  uint64_t last_signalled(FenceRing ring) const;

  // Every fence created and not yet signalled is signalled as failed (hang recovery, device lost, stop): waiters return Failed.
  void abandon(FenceRing ring);
  void abandon_all();

  // A semaphore word (8-byte aligned, zeroed) for one signal / wait pair; empty when all are taken (an ordinary outcome: wait for a fence and
  // try again). Release it once the waiting ring's next fence has passed.
  struct Semaphore {
    uint32_t index = 0;
    uint64_t address = 0;
  };
  [[nodiscard]] Optional<Semaphore> acquire_semaphore();
  [[nodiscard]] bool release_semaphore(const Semaphore& semaphore);
  uint32_t semaphores_taken() const { return static_cast<uint32_t>(__builtin_popcount(__atomic_load_n(&semaphores_, __ATOMIC_ACQUIRE))); }

 private:
  uint32_t slot(FenceRing ring) const { return first_slot_ + static_cast<uint32_t>(ring); }
  Generation generation_ = Generation::Gfx6;
  AmdSiWriteback* writeback_ = nullptr;
  uint32_t first_slot_ = 0;
  uint32_t semaphores_ = 0;   // bit n: semaphore n taken
  driver::FenceTimeline timelines_[kFenceRingCount];
};

}  // namespace hardware::amd_si
