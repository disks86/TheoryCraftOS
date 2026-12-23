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

// Little-endian field access on byte views, for the structures this unit builds in memory it shares with GSP. Every access goes through the
// view's bounds-checked subview(): an offset outside the view is a programming error and stops the OS, so callers check untrusted offsets
// first (with try_subview or ByteReader). The shared_* helpers are the one place a word of shared DMA memory is loaded or stored as an
// atomic: GSP writes those words concurrently, so the access must be a single naturally aligned load or store the compiler cannot split
// or cache. They require 4-byte (8-byte for 64-bit) alignment of the address, which every caller has: the shared buffers are page-aligned
// and every field offset in them is a multiple of the field's size.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::nv_gsp {

inline void put8(ByteView view, uint64_t offset, uint8_t value) { view.subview(offset, 1)[0] = value; }
inline void put16(ByteView view, uint64_t offset, uint16_t value) {
  const ByteView bytes = view.subview(offset, 2);
  bytes[0] = static_cast<uint8_t>(value);
  bytes[1] = static_cast<uint8_t>(value >> 8);
}
inline void put32(ByteView view, uint64_t offset, uint32_t value) {
  const ByteView bytes = view.subview(offset, 4);
  for (uint32_t i = 0; i < 4; ++i) bytes[i] = static_cast<uint8_t>(value >> (8 * i));
}
inline void put64(ByteView view, uint64_t offset, uint64_t value) {
  const ByteView bytes = view.subview(offset, 8);
  for (uint32_t i = 0; i < 8; ++i) bytes[i] = static_cast<uint8_t>(value >> (8 * i));
}
inline uint8_t get8(ConstByteView view, uint64_t offset) { return view.subview(offset, 1)[0]; }
inline uint16_t get16(ConstByteView view, uint64_t offset) {
  const ConstByteView bytes = view.subview(offset, 2);
  return static_cast<uint16_t>(bytes[0] | bytes[1] << 8);
}
inline uint32_t get32(ConstByteView view, uint64_t offset) {
  const ConstByteView bytes = view.subview(offset, 4);
  uint32_t value = 0;
  for (uint32_t i = 0; i < 4; ++i) value |= uint32_t{bytes[i]} << (8 * i);
  return value;
}
inline uint64_t get64(ConstByteView view, uint64_t offset) {
  const ConstByteView bytes = view.subview(offset, 8);
  uint64_t value = 0;
  for (uint32_t i = 0; i < 8; ++i) value |= uint64_t{bytes[i]} << (8 * i);
  return value;
}

// A word of shared memory written by the other side (see the header comment for why the casts are safe). Acquire: the data the word
// publishes is read after it.
inline uint32_t shared_load32(ByteView view, uint64_t offset) {
  const ByteView bytes = view.subview(offset, 4);
  return __atomic_load_n(reinterpret_cast<const uint32_t*>(bytes.data()), __ATOMIC_ACQUIRE);
}
// Release: the data the word publishes is visible before it.
inline void shared_store32(ByteView view, uint64_t offset, uint32_t value) {
  const ByteView bytes = view.subview(offset, 4);
  __atomic_store_n(reinterpret_cast<uint32_t*>(bytes.data()), value, __ATOMIC_RELEASE);
}
inline uint64_t shared_load64(ByteView view, uint64_t offset) {
  const ByteView bytes = view.subview(offset, 8);
  return __atomic_load_n(reinterpret_cast<const uint64_t*>(bytes.data()), __ATOMIC_ACQUIRE);
}
inline void shared_store64(ByteView view, uint64_t offset, uint64_t value) {
  const ByteView bytes = view.subview(offset, 8);
  __atomic_store_n(reinterpret_cast<uint64_t*>(bytes.data()), value, __ATOMIC_RELEASE);
}

inline constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
inline constexpr uint64_t align_down(uint64_t value, uint64_t alignment) { return value & ~(alignment - 1); }

}  // namespace hardware::nv_gsp
