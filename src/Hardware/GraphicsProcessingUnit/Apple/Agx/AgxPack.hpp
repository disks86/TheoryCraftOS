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

// Bit packing for the structures of Agx.Structures.md (the generated AgxStructures.hpp uses it). A structure is a sequence of
// little-endian 32-bit words; bit n is bit n mod 32 of word n / 32 and fields wider than 32 bits continue into the next words. The field
// encodings of the companion's Conventions:
//   minus(n)  stores value - n (value >= n)
//   shr(n)    stores value >> n (the low n bits must be zero)
//   groups(n) stores ceil(value / n); 2^bits x n is stored as 0 and a value of 0 as 1
//   log2      stores log2(value) (value a nonzero power of two)
//   lod       an unsigned 4.6 fixed-point number, raw 0 to 0x380 (14.0)
// A packer fails (sticky) on a value that does not fit after its encoding, a misaligned shr value, a log2 of a non-power of two and an
// output view shorter than the structure. Fields that share bits are ORed, as the description's own packer does (the Texture's linear
// stride, bits 110..127, covers Page-aligned layers and Extended): the caller keeps such values apart. An unpacker fails on a short input and on a fixed field that
// differs.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::agx {

enum class AgxEncoding : uint8_t { None, Minus, Shr, Groups, Log2, Lod };

inline constexpr uint32_t kAgxLodMaxRaw = 0x380;   // 14.0 in 4.6 fixed point
inline constexpr uint32_t kAgxMaxStructureBytes = 32;

// A field that shares bits with another field of the same structure: written only when set.
template <class T>
struct AgxOptionalField {
  T value{};
  bool present = false;
  constexpr void set(T v) {
    value = v;
    present = true;
  }
  constexpr void clear() { present = false; }
};

// Encodes `value` for a field of `width` bits; false when it cannot be represented.
[[nodiscard]] constexpr bool agx_encode_field(uint32_t width, AgxEncoding encoding, uint32_t param, uint64_t value, uint64_t* raw) {
  const uint64_t limit = width >= 64 ? ~0ull : (1ull << width) - 1;   // largest raw value
  uint64_t stored = value;
  switch (encoding) {
    case AgxEncoding::None:
      break;
    case AgxEncoding::Minus:
      if (value < param) [[unlikely]] return false;
      stored = value - param;
      break;
    case AgxEncoding::Shr:
      if (param >= 64 || (value & ((1ull << param) - 1)) != 0) [[unlikely]] return false;
      stored = value >> param;
      break;
    case AgxEncoding::Groups: {
      if (param == 0 || width >= 63) [[unlikely]] return false;
      if (value == 0) {
        stored = 1;
        break;
      }
      const uint64_t groups = value / param + (value % param != 0);
      if (groups > (1ull << width)) [[unlikely]] return false;
      stored = groups == (1ull << width) ? 0 : groups;
      break;
    }
    case AgxEncoding::Log2:
      if (value == 0 || (value & (value - 1)) != 0) [[unlikely]] return false;
      stored = static_cast<uint64_t>(__builtin_ctzll(value));
      break;
    case AgxEncoding::Lod:
      if (value > kAgxLodMaxRaw) [[unlikely]] return false;
      break;
  }
  if (stored > limit) [[unlikely]] return false;
  *raw = stored;
  return true;
}

// The value a raw field holds (the inverse of agx_encode_field; a groups field reads back as a multiple of the group).
constexpr uint64_t agx_decode_field(uint32_t width, AgxEncoding encoding, uint32_t param, uint64_t raw) {
  switch (encoding) {
    case AgxEncoding::None:
    case AgxEncoding::Lod:
      return raw;
    case AgxEncoding::Minus:
      return raw + param;
    case AgxEncoding::Shr:
      return param >= 64 ? 0 : raw << param;
    case AgxEncoding::Groups:
      return (raw == 0 ? (width >= 63 ? 0 : (1ull << width)) : raw) * param;
    case AgxEncoding::Log2:
      return raw >= 64 ? 0 : 1ull << raw;
  }
  return raw;
}

class AgxPacker {
 public:
  explicit constexpr AgxPacker(uint32_t bytes) : bytes_(bytes), ok_(bytes <= kAgxMaxStructureBytes) {}

  // Writes an encoded field.
  constexpr void put(uint32_t first, uint32_t width, AgxEncoding encoding, uint32_t param, uint64_t value) {
    uint64_t raw = 0;
    if (!agx_encode_field(width, encoding, param, value, &raw)) [[unlikely]] {
      ok_ = false;
      return;
    }
    put_raw(first, width, raw);
  }

  // Writes raw bits (fixed values).
  constexpr void put_raw(uint32_t first, uint32_t width, uint64_t raw) {
    if (width == 0 || width > 64 || first + width > bytes_ * 8) [[unlikely]] {
      ok_ = false;
      return;
    }
    for (uint32_t done = 0; done < width;) {
      const uint32_t bit = first + done;
      const uint32_t word = bit / 32, shift = bit % 32;
      const uint32_t take = (32 - shift) < (width - done) ? (32 - shift) : (width - done);
      const uint32_t mask = (take == 32 ? 0xffffffffu : ((1u << take) - 1)) << shift;
      const uint32_t bits = static_cast<uint32_t>(raw >> done) << shift & mask;
      words_[word] |= bits;
      done += take;
    }
  }

  // Copies the structure out; false if any field failed or the view is too short.
  [[nodiscard]] bool finish(ByteView out) const {
    if (!ok_ || out.size() < bytes_) [[unlikely]] return false;
    for (uint32_t i = 0; i < bytes_; ++i) out[i] = static_cast<uint8_t>(words_[i / 4] >> (8 * (i % 4)));
    return true;
  }

  constexpr bool ok() const { return ok_; }

 private:
  uint32_t words_[kAgxMaxStructureBytes / 4] = {};
  uint32_t bytes_;
  bool ok_;
};

class AgxUnpacker {
 public:
  AgxUnpacker(ConstByteView in, uint32_t bytes) : in_(in), ok_(in.size() >= bytes && bytes <= kAgxMaxStructureBytes) {}

  uint64_t raw(uint32_t first, uint32_t width) {
    if (!ok_ || width == 0 || width > 64) [[unlikely]] {
      ok_ = false;
      return 0;
    }
    uint64_t value = 0;
    for (uint32_t i = 0; i < width; ++i) {
      const uint32_t bit = first + i;
      value |= static_cast<uint64_t>(in_[bit / 8] >> (bit % 8) & 1u) << i;
    }
    return value;
  }

  uint64_t get(uint32_t first, uint32_t width, AgxEncoding encoding, uint32_t param) {
    return agx_decode_field(width, encoding, param, raw(first, width));
  }

  void expect(uint32_t first, uint32_t width, uint64_t fixed) {
    if (raw(first, width) != fixed) [[unlikely]] ok_ = false;
  }

  bool ok() const { return ok_; }

 private:
  ConstByteView in_;
  bool ok_;
};

}  // namespace hardware::agx
