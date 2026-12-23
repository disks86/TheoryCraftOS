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

// The hardware configuration table (docs/Hardware/Intel/GuCHuC.md 8.9, Abi section 8): on Alder Lake-P and graphics IP 12.55 and later the
// primary GT's GuC hands out a table of {u32 key, u32 length in dwords, values} describing the GT (slices, EUs, caches, memory, engines).
// Fetched over MMIO with GET_HWCONFIG, first with address and size 0 to learn the size, then into GGTT memory. The table is kept as a copy
// (the GGTT memory is given back) and passed unmodified to user space; the walk here only validates it and answers lookups.
//
// The table comes from firmware: it is untrusted input, validated as a whole once (uc_hwconfig_valid) before any lookup.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_uc {

inline constexpr uint32_t kHwconfigMaxBytes = 4096;   // xe's limit on the size the GuC reports

// Whether this GT's GuC has a table (Alder Lake-P, graphics IP 12.55 and later; primary GT only; not a VF, which asks the PF instead).
constexpr bool uc_hwconfig_available(const UcPlatform& p) {
  return !p.media_gt && !p.virtual_function && (p.platform == UcPlatformId::AlderLakeP || p.graphics_ip >= 1255);
}

enum class UcHwconfigStatus : uint8_t {
  Ok,
  NotAvailable,   // this GT has no table (nothing was sent)
  QueryFailed,    // the size query failed over MMIO
  BadSize,        // the GuC reported 0 bytes, more than 4 KiB, or not a whole number of dwords
  OutOfMemory,    // no GGTT memory or no memory for the copy
  FetchFailed,    // the second GET_HWCONFIG failed
  Malformed,      // the table does not walk (an entry runs past the end)
};
const char* uc_hwconfig_status_name(UcHwconfigStatus status);

// Every entry lies inside `table`, which is a whole number of dwords. An empty table is valid.
[[nodiscard]] bool uc_hwconfig_valid(ConstByteView table);
// The values of the first entry with `key` (dwords, little endian), in a table that passed uc_hwconfig_valid. False when there is none.
[[nodiscard]] bool uc_hwconfig_find(ConstByteView table, uint32_t key, ConstByteView* values);
// The first value of `key` as a u32 (an entry of length 0 has none: false).
[[nodiscard]] bool uc_hwconfig_value(ConstByteView table, uint32_t key, uint32_t* value);

class UcHwconfig {
 public:
  explicit UcHwconfig(allocators::IAllocator& allocator) : table_(allocator) {}

  // Queries, fetches, copies and validates the table. On any failure the kept table is empty and no GGTT memory stays allocated.
  [[nodiscard]] UcHwconfigStatus fetch(UcMmioTransport& mmio, IUcGgtt& ggtt, const UcPlatform& platform, uint64_t ggtt_floor, uint64_t ggtt_top);

  bool present() const { return table_.size() != 0; }
  ConstByteView table() const { return table_.view(); }
  [[nodiscard]] bool value(uint32_t key, uint32_t* out) const { return uc_hwconfig_value(table_.view(), key, out); }

 private:
  ByteBuffer table_;
};

}  // namespace hardware::intel_uc
