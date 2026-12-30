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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Pack.hpp"

namespace hardware::intel_gen8 {

namespace {

constexpr uint64_t width_mask(uint32_t width) { return width >= 64 ? ~uint64_t{0} : (uint64_t{1} << width) - 1u; }

// The dwords [first, last] a field of `width` bits at absolute bit `bit` covers, inside `size` dwords.
bool span(uint64_t size, uint32_t bit, uint32_t width, uint32_t* first, uint32_t* last) {
  if (width == 0 || width > 64) [[unlikely]] return false;
  const uint32_t end = bit + width - 1u;
  *first = bit / 32u;
  *last = end / 32u;
  return *last < size;
}

}  // namespace

uint64_t gen8_field(ArrayView<const uint32_t> dwords, pkt::Field f, uint32_t base_bit) {
  const uint32_t bit = base_bit + f.bit;
  uint32_t first = 0, last = 0;
  if (!span(dwords.size(), bit, f.width, &first, &last)) [[unlikely]] return 0;
  // Up to three dwords (a 64-bit field that does not start on a dword boundary).
  uint64_t low = 0;
  uint32_t high = 0;
  low = dwords[first];
  if (last > first) low |= uint64_t{dwords[first + 1]} << 32;
  if (last > first + 1) high = dwords[first + 2];
  const uint32_t shift = bit % 32u;
  uint64_t value = low >> shift;
  if (shift && last > first + 1) value |= uint64_t{high} << (64u - shift);
  return value & width_mask(f.width);
}

int64_t gen8_field_signed(ArrayView<const uint32_t> dwords, pkt::Field f, uint32_t base_bit) {
  const uint64_t v = gen8_field(dwords, f, base_bit);
  if (f.width >= 64) return static_cast<int64_t>(v);
  const uint64_t sign = uint64_t{1} << (f.width - 1u);
  return static_cast<int64_t>((v ^ sign) - sign);
}

bool Gen8Pack::place(pkt::Field f, uint64_t bits) {
  const uint32_t bit = base_ + f.bit;
  uint32_t first = 0, last = 0;
  if (!span(dwords_.size(), bit, f.width, &first, &last)) [[unlikely]] return false;
  const uint32_t shift = bit % 32u;
  const uint64_t mask = width_mask(f.width);
  bits &= mask;
  // Bits of the field per dword: the low dword gets bits << shift, the next ones what is shifted out.
  for (uint32_t d = first; d <= last; ++d) {
    const uint32_t at = (d - first) * 32u;   // the dword's first bit relative to the field's dword-aligned start
    uint64_t dm = 0, dv = 0;
    if (at == 0) {
      dm = mask << shift;
      dv = bits << shift;
    } else {
      const uint32_t from = at - shift;   // the field bit that lands on this dword's bit 0
      dm = from >= 64 ? 0 : mask >> from;
      dv = from >= 64 ? 0 : bits >> from;
    }
    const uint32_t m32 = static_cast<uint32_t>(dm);
    dwords_[d] = (dwords_[d] & ~m32) | (static_cast<uint32_t>(dv) & m32);
  }
  return true;
}

Gen8Pack& Gen8Pack::set(pkt::Field f, uint64_t value) {
  if (!ok_) [[unlikely]] return *this;
  if ((value & ~width_mask(f.width)) != 0 || !place(f, value)) [[unlikely]] ok_ = false;
  return *this;
}

Gen8Pack& Gen8Pack::set_signed(pkt::Field f, int64_t value) {
  if (!ok_) [[unlikely]] return *this;
  if (f.width < 64) {
    const int64_t lo = -(int64_t{1} << (f.width - 1u)), hi = (int64_t{1} << (f.width - 1u)) - 1;
    if (value < lo || value > hi) [[unlikely]] {
      ok_ = false;
      return *this;
    }
  }
  if (!place(f, static_cast<uint64_t>(value))) [[unlikely]] ok_ = false;
  return *this;
}

Gen8Pack& Gen8Pack::set_address(pkt::Field f, uint64_t address) {
  if (!ok_) [[unlikely]] return *this;
  const uint32_t low = f.bit % 32u;
  if (low && (address & ((uint64_t{1} << low) - 1u)) != 0) [[unlikely]] {
    ok_ = false;
    return *this;
  }
  uint64_t field = address >> low;
  // A field that reaches bit 63 of its two dwords holds the canonical address: the sign bits above 47 are part of it.
  if (low + f.width < 64) {
    const uint64_t mask = width_mask(f.width);
    // A canonical 48-bit address (bits 63:48 copy bit 47) is cut to the field when the field ends at bit 47 or above.
    const bool canonical_high = (address >> 47) == 0x1FFFFu;
    if ((field & ~mask) != 0 && !(canonical_high && low + f.width >= 48)) [[unlikely]] {
      ok_ = false;
      return *this;
    }
    field &= mask;
  }
  if (!place(f, field)) [[unlikely]] ok_ = false;
  return *this;
}

Gen8Pack& Gen8Pack::set_float(pkt::Field f, float value) {
  if (!ok_) [[unlikely]] return *this;
  if (f.width != 32 || !place(f, __builtin_bit_cast(uint32_t, value))) [[unlikely]] ok_ = false;
  return *this;
}

Gen8Pack& Gen8Pack::set_fixed(pkt::Field f, float value) {
  if (!ok_) [[unlikely]] return *this;
  if (value != value || f.width > 32 || f.fraction >= 32) [[unlikely]] {
    ok_ = false;
    return *this;
  }
  const double scaled = static_cast<double>(value) * static_cast<double>(uint64_t{1} << f.fraction);
  const bool is_signed = f.kind == pkt::Kind::SFixed;
  const double lo = is_signed ? -static_cast<double>(uint64_t{1} << (f.width - 1u)) : 0.0;
  const double hi = is_signed ? static_cast<double>((uint64_t{1} << (f.width - 1u)) - 1u) : static_cast<double>(width_mask(f.width));
  if (scaled < lo - 0.5 || scaled > hi + 0.5) [[unlikely]] {
    ok_ = false;
    return *this;
  }
  int64_t n = static_cast<int64_t>(scaled < 0 ? scaled - 0.5 : scaled + 0.5);
  n = n < static_cast<int64_t>(lo) ? static_cast<int64_t>(lo) : n;
  n = n > static_cast<int64_t>(hi) ? static_cast<int64_t>(hi) : n;
  if (!place(f, static_cast<uint64_t>(n))) [[unlikely]] ok_ = false;
  return *this;
}

}  // namespace hardware::intel_gen8
