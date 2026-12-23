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
// The access-counter notification of an Xe2/Xe3 device (docs/Hardware/Intel/Xe2Xe3.md 9.4.3): the 4-dword descriptor the GuC forwards
// as ACCESS_COUNTER_NOTIFY (0x6004) through its access-counter queue, and the address of the first counted sub-region.
//
// Every graphics version except 35.11 has access counters (Xe2GraphicsIp::access_counters). The descriptor comes from the GuC, so it is
// untrusted input: decode_access_counter() checks its length and its granularity code and never reads past the view. The
// document states no alignment of the region base; it is taken as given (bits 16:0 are not part of it).
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xe2 {

inline constexpr uint16_t kActionAccessCounterNotify = 0x6004;
inline constexpr uint32_t kAccessCounterDwords = 4;
inline constexpr uint32_t kAccessCounterSubRegions = 32;

enum class AccessCounterType : uint8_t { Trigger = 0, Notify = 1 };

struct Xe2AccessCounter {
  AccessCounterType type = AccessCounterType::Trigger;
  uint32_t sub_regions = 0;        // the 32-bit vector: bit n names sub-region n
  uint8_t engine_instance = 0;     // dword 1 bits 8:3
  uint8_t engine_class = 0;        // dword 1 bits 11:9
  uint32_t asid = 0;               // dword 1 bits 31:12
  uint8_t vf = 0;                  // dword 2 bits 5:0
  uint8_t granularity = 0;         // dword 2 bits 10:8: 0 = 128 KiB, 1 = 2 MiB, 2 = 16 MiB, 3 = 64 MiB
  uint64_t region_base = 0;        // bits 63:17 (dword 3 and dword 2 bits 31:17)
  uint64_t region_bytes = 0;
  uint64_t sub_region_bytes() const { return region_bytes / kAccessCounterSubRegions; }
  // The address of the lowest counted sub-region; false for an empty vector.
  [[nodiscard]] bool first_counted(uint64_t* address) const;
};

enum class AccessCounterDecode : uint8_t {
  Ok,
  Truncated,          // fewer than four dwords
  BadGranularity,     // a granularity code of 4 to 7 (undefined)
};
const char* access_counter_decode_name(AccessCounterDecode status);

// The region size of a granularity code; 0 for an undefined code.
uint64_t access_counter_region_bytes(uint32_t granularity);

[[nodiscard]] AccessCounterDecode decode_access_counter(ArrayView<const uint32_t> descriptor, Xe2AccessCounter* out);

}  // namespace hardware::intel_xe2
