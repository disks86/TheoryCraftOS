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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2AccessCounter.hpp"

namespace hardware::intel_xe2 {

namespace {

constexpr uint64_t kRegionBytes[4] = {128ull << 10, 2ull << 20, 16ull << 20, 64ull << 20};

}  // namespace

const char* access_counter_decode_name(AccessCounterDecode status) {
  switch (status) {
    case AccessCounterDecode::Ok: return "ok";
    case AccessCounterDecode::Truncated: return "truncated";
    case AccessCounterDecode::BadGranularity: return "undefined granularity";
  }
  return "unknown";
}

uint64_t access_counter_region_bytes(uint32_t granularity) { return granularity < 4 ? kRegionBytes[granularity] : 0; }

bool Xe2AccessCounter::first_counted(uint64_t* address) const {
  if (sub_regions == 0 || region_bytes == 0) return false;
  *address = region_base + uint64_t{static_cast<uint32_t>(__builtin_ctz(sub_regions))} * sub_region_bytes();
  return true;
}

AccessCounterDecode decode_access_counter(ArrayView<const uint32_t> descriptor, Xe2AccessCounter* out) {
  if (descriptor.size() < kAccessCounterDwords) [[unlikely]] return AccessCounterDecode::Truncated;
  const uint32_t d0 = descriptor[0], d1 = descriptor[1], d2 = descriptor[2], d3 = descriptor[3];
  Xe2AccessCounter c;
  c.type = static_cast<AccessCounterType>(d0 & 1u);
  c.sub_regions = (d0 >> 1) | ((d1 & 1u) << 31);
  c.engine_instance = static_cast<uint8_t>((d1 >> 3) & 0x3Fu);
  c.engine_class = static_cast<uint8_t>((d1 >> 9) & 0x7u);
  c.asid = d1 >> 12;
  c.vf = static_cast<uint8_t>(d2 & 0x3Fu);
  c.granularity = static_cast<uint8_t>((d2 >> 8) & 0x7u);
  c.region_bytes = access_counter_region_bytes(c.granularity);
  if (c.region_bytes == 0) [[unlikely]] return AccessCounterDecode::BadGranularity;
  c.region_base = (uint64_t{d3} << 32) | (d2 & 0xFFFE0000u);
  *out = c;
  return AccessCounterDecode::Ok;
}

}  // namespace hardware::intel_xe2
