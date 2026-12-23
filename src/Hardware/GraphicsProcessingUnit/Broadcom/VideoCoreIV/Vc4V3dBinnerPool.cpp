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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dBinnerPool.hpp"

namespace hardware::vc4_v3d {

Vc4V3dBinnerPool::Error Vc4V3dBinnerPool::allocate(allocators::IAllocator& allocator, const DmaWindow& window) {
  release();
  // Tries that did not fit stay allocated until the end, so that the allocator does not hand the same range out again.
  driver::DmaBuffer rejected[kMaxTries];
  for (uint32_t attempt = 0; attempt < kMaxTries; ++attempt) {
    driver::DmaBuffer candidate;
    if (!candidate.allocate(allocator, kBytes, 4096, driver::DmaZone::Below4G)) [[unlikely]] return Error::OutOfMemory;
    const Optional<uint32_t> bus = bus_address(window, candidate.bus(), kBytes);
    if (bus && (*bus & kWindowMask) == ((*bus + (kBytes - 1)) & kWindowMask)) {
      buffer_ = static_cast<driver::DmaBuffer&&>(candidate);
      bus_ = *bus;
      __atomic_store_n(&used_, 0u, __ATOMIC_RELEASE);
      return Error::None;   // (the rejected tries are freed on the way out)
    }
    rejected[attempt] = static_cast<driver::DmaBuffer&&>(candidate);
  }
  return Error::NoFit;
}

void Vc4V3dBinnerPool::release() {
  buffer_.release();
  bus_ = 0;
  __atomic_store_n(&used_, 0u, __ATOMIC_RELEASE);
}

Optional<uint32_t> Vc4V3dBinnerPool::take() {
  if (!valid()) [[unlikely]] return {};
  uint32_t used = __atomic_load_n(&used_, __ATOMIC_ACQUIRE);
  for (;;) {
    const uint32_t free = ~used;
    if (free == 0) return {};
    const uint32_t slot = static_cast<uint32_t>(__builtin_ctz(free));
    if (__atomic_compare_exchange_n(&used_, &used, used | (1u << slot), true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return slot;
  }
}

void Vc4V3dBinnerPool::give_back(uint32_t mask) { __atomic_fetch_and(&used_, ~mask, __ATOMIC_ACQ_REL); }

}  // namespace hardware::vc4_v3d
