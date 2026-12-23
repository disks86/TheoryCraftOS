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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4StateCommon.hpp"

namespace hardware::intel_gen4 {

uint32_t to_ufixed(float value, uint32_t frac, uint32_t max_value) {
  const double v = static_cast<double>(value);
  if (!(v > 0.0)) return 0;   // negative, zero and NaN
  const double scaled = v * static_cast<double>(uint64_t{1} << frac);
  if (scaled >= static_cast<double>(max_value)) return max_value;
  return static_cast<uint32_t>(scaled + 0.5);
}

int32_t to_sfixed(float value, uint32_t frac, int32_t min_value, int32_t max_value) {
  const double v = static_cast<double>(value);
  if (v != v) return 0;
  const double scaled = v * static_cast<double>(uint64_t{1} << frac);
  if (scaled >= static_cast<double>(max_value)) return max_value;
  if (scaled <= static_cast<double>(min_value)) return min_value;
  return scaled >= 0.0 ? static_cast<int32_t>(scaled + 0.5) : -static_cast<int32_t>(-scaled + 0.5);
}

uint16_t float_to_half(float value) {
  const uint32_t f = float_bits(value);
  const uint32_t sign = (f >> 16) & 0x8000u;
  const uint32_t exponent = (f >> 23) & 0xFFu;
  uint32_t mantissa = f & 0x7FFFFFu;
  if (exponent == 0xFF) return static_cast<uint16_t>(sign | 0x7C00u | (mantissa != 0 ? 0x200u | (mantissa >> 13) : 0u));
  const int32_t e = static_cast<int32_t>(exponent) - 127 + 15;
  if (e >= 31) return static_cast<uint16_t>(sign | 0x7C00u);   // overflow to infinity
  if (e <= 0) {
    // Subnormal half (or zero): shift the full mantissa (with the implicit one) into place, rounding to nearest even.
    if (e < -10) return static_cast<uint16_t>(sign);
    mantissa |= 0x800000u;
    const uint32_t shift = static_cast<uint32_t>(14 - e);
    uint32_t half = mantissa >> shift;
    const uint32_t rest = mantissa & ((1u << shift) - 1u);
    const uint32_t halfway = 1u << (shift - 1u);
    half += (rest > halfway) | ((rest == halfway) & (half & 1u));
    return static_cast<uint16_t>(sign | half);
  }
  uint32_t half = (static_cast<uint32_t>(e) << 10) | (mantissa >> 13);
  const uint32_t rest = mantissa & 0x1FFFu;
  half += (rest > 0x1000u) | ((rest == 0x1000u) & (half & 1u));   // a carry into the exponent is the correct rounding
  return static_cast<uint16_t>(sign | half);
}

bool grf_count_field(uint32_t registers, uint32_t* field) {
  if (registers == 0 || registers > 128) [[unlikely]] return false;
  *field = (registers + 15) / 16 - 1;
  return true;
}

bool scratch_space_code(uint32_t bytes, uint32_t* code) {
  if (bytes == 0) {
    *code = 0;
    return true;
  }
  if (bytes < 1024 || (bytes & (bytes - 1)) != 0) [[unlikely]] return false;
  const uint32_t c = static_cast<uint32_t>(__builtin_ctz(bytes)) - 10u;
  if (c > 11) [[unlikely]] return false;
  *code = c;
  return true;
}

bool kernel_pointer(GenIndex gen, const StateBases& bases, uint32_t address, uint32_t* pointer) {
  const uint32_t base = gen == GenIndex::Ironlake ? bases.instruction : bases.general;
  if (address < base || ((address - base) & 63u) != 0) [[unlikely]] return false;
  *pointer = address - base;
  return true;
}

bool general_pointer(const StateBases& bases, uint32_t address, uint32_t alignment, uint32_t* pointer) {
  if (address < bases.general || alignment == 0 || ((address - bases.general) & (alignment - 1u)) != 0) [[unlikely]] return false;
  *pointer = address - bases.general;
  return true;
}

bool surface_offset(const StateBases& bases, uint32_t address, uint32_t* offset) {
  if (address < bases.surface || ((address - bases.surface) & 31u) != 0) [[unlikely]] return false;
  *offset = address - bases.surface;
  return true;
}

}  // namespace hardware::intel_gen4
