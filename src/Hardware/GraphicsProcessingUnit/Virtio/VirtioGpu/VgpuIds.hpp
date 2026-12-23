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

// The guest-chosen IDs of a virtio-gpu (docs/Hardware/Virtual/VirtioGpu.md section 9 "Resource IDs and context IDs").
//
// Resource IDs: non-zero and never reused (section 9 and 16: virglrenderer 0.7.0 and older fail when an ID comes back), one counter for the
// whole device, so that the display, the cursor, 3D resources and blobs never collide. Context IDs: an allocator index plus one, reused
// after CTX_DESTROY was answered (section 9), from a fixed bitmap. Both are lock-free.
#pragma once
#include <stdint.h>

namespace hardware::virtio_gpu {

class VgpuIdSource {
 public:
  // The next resource ID: never 0 and never handed out twice. 0 once the 32-bit space is spent (the device must then be reset... it never is
  // in practice: four billion resources).
  [[nodiscard]] uint32_t allocate() {
    uint32_t id = __atomic_load_n(&next_, __ATOMIC_RELAXED);
    for (;;) {
      if (id == 0) [[unlikely]] return 0;   // spent (the counter wrapped and stays at 0)
      const uint32_t following = id + 1;    // wraps to 0 after 0xFFFFFFFF: that one is the last
      if (__atomic_compare_exchange_n(&next_, &id, following, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return id;
    }
  }
  uint32_t peek() const { return __atomic_load_n(&next_, __ATOMIC_RELAXED); }

 private:
  uint32_t next_ = 1;
};

class VgpuContextIds {
 public:
  static constexpr uint32_t kMaxContexts = 1024;

  // The lowest free index plus one; 0 when every ID is in use.
  [[nodiscard]] uint32_t allocate() {
    for (uint32_t word = 0; word < kWords; ++word) {
      uint64_t bits = __atomic_load_n(&used_[word], __ATOMIC_RELAXED);
      while (bits != ~uint64_t{0}) {
        const uint32_t bit = static_cast<uint32_t>(__builtin_ctzll(~bits));
        if (__atomic_compare_exchange_n(&used_[word], &bits, bits | (uint64_t{1} << bit), true, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
          return word * 64 + bit + 1;
      }
    }
    return 0;
  }
  void release(uint32_t id) {
    if (id == 0 || id > kMaxContexts) [[unlikely]] return;
    const uint32_t index = id - 1;
    __atomic_fetch_and(&used_[index / 64], ~(uint64_t{1} << (index % 64)), __ATOMIC_ACQ_REL);
  }
  bool in_use(uint32_t id) const {
    if (id == 0 || id > kMaxContexts) return false;
    const uint32_t index = id - 1;
    return (__atomic_load_n(&used_[index / 64], __ATOMIC_ACQUIRE) >> (index % 64)) & 1;
  }

 private:
  static constexpr uint32_t kWords = kMaxContexts / 64;
  uint64_t used_[kWords] = {};
};

}  // namespace hardware::virtio_gpu
