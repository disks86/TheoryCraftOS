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

// The GART of docs/Hardware/AMD/EvergreenNorthernIslands.md 9.3 (enable, TLB flush, disable) for both paths, with the Cayman-path
// contexts 1-7 and the page-table bases they keep across a disable (15.8), and the 64-bit entry format. The table itself (memory,
// entries) is RadeonKmsCore's GART layer; the VM page tables are its VM layer.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"

namespace hardware::amd_evergreen {

// 9.3 entry bits.
namespace gart_entry {
inline constexpr uint64_t kValid = 1u << 0, kSystem = 1u << 1, kSnooped = 1u << 2, kReadable = 1u << 5, kWriteable = 1u << 6;
inline constexpr uint64_t kAddressMask = 0x000000FFFFFFF000ull;   // bits 39:12
inline constexpr uint32_t kFragmentShift = 7;                       // bits 11:7
}  // namespace gart_entry
// A GART entry for a system page at bus address `address` (4 KiB aligned): valid, system, snooped, readable, writeable as asked.
constexpr uint64_t make_gart_entry(uint64_t address, bool snooped, bool readable, bool writeable) {
  return (address & gart_entry::kAddressMask) | gart_entry::kValid | gart_entry::kSystem | (snooped ? gart_entry::kSnooped : 0) |
         (readable ? gart_entry::kReadable : 0) | (writeable ? gart_entry::kWriteable : 0);
}

struct GartConfig {
  uint64_t gtt_start = 0;       // MC address of the GTT aperture (inclusive end)
  uint64_t gtt_end = 0;
  uint64_t table_address = 0;   // MC address of the entry table
  uint64_t dummy_page = 0;      // where faulting accesses go
  // Cayman path (VM contexts 1-7).
  uint64_t max_pfn = 0;         // pages of the VM address space
  uint32_t vm_block_size = 9;   // log2 of the page-table block in entries (9 .. 24)
};

enum class TlbFlush : uint8_t { Ok, Failed, TimedOut };

class AmdEvergreenGart {
 public:
  explicit AmdEvergreenGart(AmdEvergreenHardware& hw) : hw_(hw) {}
  AmdEvergreenGart(const AmdEvergreenGart&) = delete;
  AmdEvergreenGart& operator=(const AmdEvergreenGart&) = delete;

  // 9.3 enable for the chip's path, ending with a flush. False when the configuration is unusable (no table, an empty or reversed
  // aperture, a block size out of range or no VM space on the Cayman path) or the flush did not succeed; nothing is written for a
  // bad configuration.
  [[nodiscard]] bool enable(const GartConfig& config);
  // Evergreen: HDP flush and the request/response handshake. Cayman: HDP flush and VM_INVALIDATE_REQUEST for the contexts in
  // `contexts` (bit n = context n; context 0 is the GART).
  TlbFlush flush(uint32_t contexts = 1);
  // 15.8 (and 9.3): off. On the Cayman path the bases of contexts 1-7 are saved first, for the next enable.
  void disable();
  bool enabled() const { return enabled_; }
  uint32_t saved_base(uint32_t context) const { return context >= 1 && context < 8 ? saved_bases_[context] : 0; }

 private:
  [[nodiscard]] bool enable_evergreen(const GartConfig& config);
  [[nodiscard]] bool enable_cayman(const GartConfig& config);
  void write_evergreen_l1(uint32_t value);
  AmdEvergreenHardware& hw_;
  bool enabled_ = false;
  bool bases_saved_ = false;
  uint32_t saved_bases_[8] = {};
};

}  // namespace hardware::amd_evergreen
