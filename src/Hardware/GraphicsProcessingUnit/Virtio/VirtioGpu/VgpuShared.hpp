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

// Loads and stores of little-endian fields in memory that the device reads or writes while the CPU does (the virtqueue rings, shared pages).
// This is the one place where the unit turns a byte offset into a typed pointer: each access is bounds-checked against the view and must be
// naturally aligned (the views start on DMA alignment and every field the virtio rings have is aligned to its size), so the atomic access is
// valid; the memory lives as long as the view's DmaBuffer, which the caller owns.
//
// Values are little-endian on the wire; every target this OS builds for is little-endian (the generated protocol tables say so), and a
// big-endian build would swap here.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::virtio_gpu::shared {

namespace detail {
template <class T>
inline T* field(ByteView memory, uint64_t offset) {
  ByteView part = memory.subview(offset, sizeof(T));   // out of range stops the OS: offsets are the driver's own, never the device's
  // Safe: the subview lies inside the buffer, and the alignment is checked below; T is a plain integer.
  T* pointer = reinterpret_cast<T*>(part.data());
  if ((reinterpret_cast<uintptr_t>(pointer) & (sizeof(T) - 1)) != 0) [[unlikely]] bounds_violation("virtio_gpu::shared misaligned", offset, sizeof(T));
  return pointer;
}
template <class T>
constexpr T to_le(T value) {
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
  return value;
#else
  if constexpr (sizeof(T) == 2) return __builtin_bswap16(value);
  else if constexpr (sizeof(T) == 4) return __builtin_bswap32(value);
  else return __builtin_bswap64(value);
#endif
}
}  // namespace detail

inline uint16_t load16_acquire(ByteView memory, uint64_t offset) { return detail::to_le(__atomic_load_n(detail::field<uint16_t>(memory, offset), __ATOMIC_ACQUIRE)); }
inline uint32_t load32_acquire(ByteView memory, uint64_t offset) { return detail::to_le(__atomic_load_n(detail::field<uint32_t>(memory, offset), __ATOMIC_ACQUIRE)); }
inline uint16_t load16(ByteView memory, uint64_t offset) { return detail::to_le(__atomic_load_n(detail::field<uint16_t>(memory, offset), __ATOMIC_RELAXED)); }
inline uint32_t load32(ByteView memory, uint64_t offset) { return detail::to_le(__atomic_load_n(detail::field<uint32_t>(memory, offset), __ATOMIC_RELAXED)); }
inline uint64_t load64(ByteView memory, uint64_t offset) { return detail::to_le(__atomic_load_n(detail::field<uint64_t>(memory, offset), __ATOMIC_RELAXED)); }

inline void store16(ByteView memory, uint64_t offset, uint16_t value) { __atomic_store_n(detail::field<uint16_t>(memory, offset), detail::to_le(value), __ATOMIC_RELAXED); }
inline void store32(ByteView memory, uint64_t offset, uint32_t value) { __atomic_store_n(detail::field<uint32_t>(memory, offset), detail::to_le(value), __ATOMIC_RELAXED); }
inline void store64(ByteView memory, uint64_t offset, uint64_t value) { __atomic_store_n(detail::field<uint64_t>(memory, offset), detail::to_le(value), __ATOMIC_RELAXED); }
// A store that publishes what was written before it (the available index after the ring entries).
inline void store16_release(ByteView memory, uint64_t offset, uint16_t value) { __atomic_store_n(detail::field<uint16_t>(memory, offset), detail::to_le(value), __ATOMIC_RELEASE); }
inline void store32_release(ByteView memory, uint64_t offset, uint32_t value) { __atomic_store_n(detail::field<uint32_t>(memory, offset), detail::to_le(value), __ATOMIC_RELEASE); }

// A store that is also ordered against the loads after it (the Venus ring's tail, then its status word).
inline void store32_seq_cst(ByteView memory, uint64_t offset, uint32_t value) { __atomic_store_n(detail::field<uint32_t>(memory, offset), detail::to_le(value), __ATOMIC_SEQ_CST); }
// Clears bits of a word the other side also writes (the Venus ring's ALIVE bit). Only on cacheable memory: Device and uncached memory on Arm
// and RISC-V do not support exclusive or atomic read-modify-write accesses.
inline uint32_t fetch_and32(ByteView memory, uint64_t offset, uint32_t mask) {
  return detail::to_le(__atomic_fetch_and(detail::field<uint32_t>(memory, offset), detail::to_le(mask), __ATOMIC_ACQ_REL));
}

// A full barrier between a store the device must see and a load of what the device wrote (the available index, then the used ring's NO_NOTIFY
// flag): without it the CPU may read the flag before its own store is visible and miss a needed notification.
inline void full_barrier() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

}  // namespace hardware::virtio_gpu::shared
