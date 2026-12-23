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

// Event stamps (Agx.md 10.12): the 128 slots, their two stamp arrays (driver-visible in the shared heap, the firmware's own in the private
// heap), slot assignment to work queues (a queue gets its previous slot back if it is free, otherwise the least recently released one),
// the value arithmetic (steps of 0x100, compared by signed difference so that values wrap), and the decoding of the event ring's Flag
// message (four 32-bit masks, bit j of word i = slot 32i + j).
//
// Thread-safe: slot assignment takes a mutex; stamp reads are single aligned atomic loads (the firmware writes them).
#pragma once
#include <stdint.h>
#include "AgxStatus.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::agx {

namespace event {
inline constexpr uint32_t kSlots = 128;
inline constexpr uint32_t kValueStep = 0x100;
inline constexpr uint64_t kStampArrayBytes = kSlots * 4;
inline constexpr uint32_t kNoSlot = 0xFFFFFFFFu;

constexpr uint32_t initial_value(uint32_t slot) { return slot << 24; }
constexpr uint32_t next_value(uint32_t value) { return value + kValueStep; }
// The signed distance from `b` to `a` in commands: positive when `a` is later. Wraps with the 32-bit values.
constexpr int32_t distance(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) >> 8; }
// Whether a stamp that reads `stamp` has reached `value` (the command that completes with `value` is done).
constexpr bool reached(uint32_t stamp, uint32_t value) { return distance(stamp, value) >= 0; }
}  // namespace event

class AgxEventSlots {
 public:
  // `shared`: 128 u32 driver-visible stamps at firmware address `shared_gpu`; `firmware`: the 128 u32 firmware stamps at `firmware_gpu`.
  // Both views are 4-byte aligned memory from the kernel heaps.
  AgxEventSlots(ByteView shared, uint64_t shared_gpu, ByteView firmware, uint64_t firmware_gpu);
  // Invalid views (too short or unaligned).
  [[nodiscard]] bool valid() const;
  // Writes slot << 24 into every driver-visible stamp; the firmware stamps start at zero (the document states no other value).
  void initialize();

  // A slot for `owner` (non-zero): `preferred` if that one is free, otherwise the least recently released. Busy when all 128 are in use
  // (the submitter waits for a work queue to drain).
  [[nodiscard]] Status acquire(uint64_t owner, uint32_t preferred, uint32_t* slot);
  // Gives a slot back (its queue drained). Invalid when it is not held by `owner`.
  [[nodiscard]] Status release(uint32_t slot, uint64_t owner);
  // The work queue that holds `slot`, 0 when it is free.
  uint64_t owner(uint32_t slot);
  uint32_t free_count();

  // The driver-visible stamp's value (what the firmware wrote last); the command values of the slot's queue continue from it.
  uint32_t stamp(uint32_t slot) const;
  uint64_t stamp_address(uint32_t slot) const { return shared_gpu_ + uint64_t{slot} * 4; }
  uint64_t firmware_stamp_address(uint32_t slot) const { return firmware_gpu_ + uint64_t{slot} * 4; }

 private:
  uint32_t* shared_slot(uint32_t slot) const;   // the one cast: 4-byte aligned inside a view checked by valid()

  ByteView shared_, firmware_;
  uint64_t shared_gpu_, firmware_gpu_;
  kernel::Mutex lock_;
  uint64_t owners_[event::kSlots] = {};
  uint8_t free_order_[event::kSlots] = {};   // free slots, least recently released first
  uint32_t free_count_ = 0;
};

// The Flag event (10.9): four u32 masks at payload offsets 4 to 0x13. Calls `fired(slot)` for each set bit, in slot order.
template <class Fired>
void agx_for_each_flagged_slot(const uint32_t (&masks)[4], Fired&& fired) {
  for (uint32_t word = 0; word < 4; ++word) {
    uint32_t bits = masks[word];
    while (bits != 0) {
      const uint32_t bit = static_cast<uint32_t>(__builtin_ctz(bits));
      bits &= bits - 1;
      fired(word * 32 + bit);
    }
  }
}

}  // namespace hardware::agx
