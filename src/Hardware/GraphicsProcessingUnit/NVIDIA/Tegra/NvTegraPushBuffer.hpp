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

// A host1x channel's push buffer (docs/Hardware/Nvidia/Tegra.md 10.2): 511 slots of two words, then one word RESTART(0) so that the fetcher always
// wraps to the start. Commands go in as pairs (one slot) or as four words (two slots, "wide"); a wide push never straddles the end: when only the last
// slot is left, it is filled with (RESTART(0), 0xdead0000) first.
//
//   NvTegraPushBuffer pb;
//   if (!pb.initialize(allocator, zone)) return false;
//   NvTegraPushCounter count(pb.slot());   count.push(a, b); count.push_wide(c, d, e, f);     // how many slots a sequence takes from here
//   if (count.slots() > pb.free_slots()) return Busy;
//   pb.push(a, b);  pb.push_wide(c, d, e, f);  pb.clean();                      // then write DMAPUT = pb.position()
//   ... the job completed ...  pb.release_slots(n);
//
// One slot always stays free, so that the write position never catches up with the oldest unfinished slot (PUT == GET means "empty" to the
// fetcher). Not synchronized: the channel's mutex serializes every call.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"

namespace hardware::nv_tegra {

inline constexpr uint32_t kPushBufferSlots = 511;
inline constexpr uint32_t kPushBufferSlotBytes = 8;
inline constexpr uint32_t kPushBufferBytes = kPushBufferSlots * kPushBufferSlotBytes;   // 4088: the RESTART word follows
inline constexpr uint32_t kPushBufferDmaEnd = kPushBufferBytes + 4;                     // DMAEND = size + 4 (10.3)
inline constexpr uint32_t kPushBufferUsableSlots = kPushBufferSlots - 1;

// Counts the slots a sequence of pushes takes from a starting slot, padding included (a dry run of the same pushes).
class NvTegraPushCounter {
 public:
  explicit constexpr NvTegraPushCounter(uint32_t slot) : slot_(slot) {}
  constexpr void push(uint32_t = 0, uint32_t = 0) { advance(1); }
  constexpr void push_wide(uint32_t = 0, uint32_t = 0, uint32_t = 0, uint32_t = 0) {
    if (slot_ == kPushBufferSlots - 1) advance(1);   // the padding slot
    advance(2);
  }
  constexpr uint32_t slots() const { return slots_; }

 private:
  constexpr void advance(uint32_t n) {
    slots_ += n;
    slot_ = (slot_ + n) % kPushBufferSlots;
  }
  uint32_t slot_ = 0;
  uint32_t slots_ = 0;
};

class NvTegraPushBuffer {
 public:
  NvTegraPushBuffer() = default;
  NvTegraPushBuffer(const NvTegraPushBuffer&) = delete;
  NvTegraPushBuffer& operator=(const NvTegraPushBuffer&) = delete;

  // Device memory for the buffer, below 4 GiB when `below_4g` (the HW01-05 GATHER and DMASTART take 32-bit addresses, 4.1).
  [[nodiscard]] bool initialize(allocators::IAllocator& allocator, bool below_4g);
  void release();
  bool valid() const { return memory_.valid(); }

  uint64_t bus() const { return memory_.bus(); }
  uint32_t slot() const { return slot_; }                                // the next slot to be written
  uint32_t position() const { return slot_ * kPushBufferSlotBytes; }     // ... as DMAPUT takes it (bytes from DMASTART)
  uint32_t used_slots() const { return used_; }
  uint32_t free_slots() const { return kPushBufferUsableSlots - used_; }

  // The caller has checked free_slots() with an NvTegraPushCounter of the same pushes.
  void push(uint32_t first, uint32_t second);
  void push_wide(uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3);
  // Slots of finished jobs, oldest first.
  void release_slots(uint32_t count);
  // Back to an empty buffer at slot 0 (a channel that is started again).
  void reset();
  // Overwrites one slot already pushed (the timeout recovery's cancellation, 10.3).
  void rewrite_slot(uint32_t slot, uint32_t first, uint32_t second);
  uint32_t word(uint32_t index) const;   // (for dumps and tests; index < 1023)
  // Makes what the CPU wrote visible to host1x (it does not snoop the CPU's caches).
  void clean() const { memory_.clean(); }

 private:
  void store(uint32_t slot, uint32_t first, uint32_t second);
  driver::DmaBuffer memory_;
  uint32_t slot_ = 0;
  uint32_t used_ = 0;
};

}  // namespace hardware::nv_tegra
