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

// A fixed-size pool of object ids (GMR ids, MOB ids, ...): ids 0 .. limit - 1, the lowest free one handed out first. Not locked: its owner holds its
// own lock around every call.
#pragma once
#include <stdint.h>
#include "Utility/Optional.hpp"

namespace hardware::vmw_svga {

template <uint32_t Capacity>
class VmwSvgaIdPool {
 public:
  static constexpr uint32_t kCapacity = Capacity;

  // Ids 0 .. limit - 1 (at most Capacity), all free.
  void reset(uint32_t limit) {
    limit_ = limit < Capacity ? limit : Capacity;
    for (uint64_t& w : words_) w = 0;
    used_ = 0;
    hint_ = 0;
  }
  // Raises the limit (at most Capacity), keeping the ids in use.
  void raise_limit(uint32_t limit) {
    if (limit > Capacity) limit = Capacity;
    if (limit > limit_) limit_ = limit;
  }
  uint32_t limit() const { return limit_; }
  uint32_t used() const { return used_; }

  [[nodiscard]] Optional<uint32_t> allocate() {
    for (uint32_t pass = 0; pass < 2; ++pass) {
      const uint32_t first = pass == 0 ? hint_ : 0;
      const uint32_t end = pass == 0 ? kWords : hint_;
      for (uint32_t w = first; w < end; ++w) {
        const uint64_t free_bits = ~words_[w];
        if (free_bits == 0) continue;
        const uint32_t id = w * 64 + static_cast<uint32_t>(__builtin_ctzll(free_bits));
        if (id >= limit_) break;   // (the bits past the limit are never set, so the first free one past it ends the search)
        words_[w] |= uint64_t{1} << (id % 64);
        ++used_;
        hint_ = w;
        return id;
      }
    }
    return {};
  }
  // False if `id` was not allocated.
  [[nodiscard]] bool release(uint32_t id) {
    if (!allocated(id)) [[unlikely]] return false;
    words_[id / 64] &= ~(uint64_t{1} << (id % 64));
    --used_;
    if (id / 64 < hint_) hint_ = id / 64;
    return true;
  }
  bool allocated(uint32_t id) const { return id < limit_ && (words_[id / 64] >> (id % 64) & 1u) != 0; }

 private:
  static constexpr uint32_t kWords = (Capacity + 63) / 64;
  uint64_t words_[kWords] = {};
  uint32_t limit_ = 0;
  uint32_t used_ = 0;
  uint32_t hint_ = 0;
};

}  // namespace hardware::vmw_svga
