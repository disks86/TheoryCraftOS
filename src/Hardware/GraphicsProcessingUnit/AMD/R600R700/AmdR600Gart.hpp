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

// The GART of an R600/R700 (docs/Hardware/AMD/R600R700.md section 9.3): VM context 0 translating the GTT range through a flat table
// of 64-bit entries in VRAM, its enable and disable sequences for both generations, and the TLB flush with the HDP workaround.
//
// The table is written through the CPU's window onto VRAM (BAR 0), given as an IRegisterSpace whose offset 0 is the first entry. A
// shadow copy in system memory keeps every entry, so that the table can be written again after a suspend (resume) or a reset.
//
// The entry encoding is the RadeonKmsCore unit's (amd_radeon::r600_pte, the same 64-bit format). Its AmdRadeonGart is not used,
// because it fills unused entries with a valid, readable, writable dummy entry, while this document's unused entry carries only the
// system bit (9.3): an access through it faults to the default page instead of reaching the dummy page.
//
// Locking: one kernel::Mutex around the shadow, the table writes and the flush. Threads only.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonMemory.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::amd_r600 {

enum class AmdR600GartStatus : uint8_t {
  Ok,
  OutOfMemory,     // the shadow could not be allocated
  BadRange,        // GTT range, offset, page address or table window wrong
  NotReady,        // init() did not succeed
  FlushTimeout,    // VM_CONTEXT0_REQUEST_RESPONSE stayed pending
  FlushFailed,     // the response field said 2 (failure)
  DeviceLost,      // VM_CONTEXT0_REQUEST_RESPONSE read all-ones (the device fell off the bus)
};
const char* gart_status_name(AmdR600GartStatus status);

inline constexpr uint64_t kGartPageBytes = 4096;
inline constexpr uint64_t kGartFlushTimeoutUs = 100'000;

class AmdR600Gart {
 public:
  AmdR600Gart(AmdR600Mmio& mmio, allocators::IAllocator& allocator) : mmio_(mmio), shadow_(allocator) {}
  AmdR600Gart(const AmdR600Gart&) = delete;
  AmdR600Gart& operator=(const AmdR600Gart&) = delete;

  // `table`: the CPU window of the page table (at least 8 bytes per GTT page; must outlive this object); `table_mc`: its MC address
  // (4 KiB aligned); `gtt_start`, `gtt_bytes`: the GTT range (4 KiB multiples); `dummy_bus`: the bus address of the dummy page;
  // `fault_page_mc`: the page VM_CONTEXT0_PROTECTION_FAULT_DEFAULT_ADDR names (the doc uses the dummy page). Fills the shadow and the
  // table with dummy entries. Touches no register.
  [[nodiscard]] AmdR600GartStatus init(driver::IRegisterSpace& table, uint64_t table_mc, uint64_t gtt_start, uint64_t gtt_bytes,
                                       uint64_t dummy_bus, uint64_t fault_page);
  bool ready() const { return table_ != nullptr; }
  uint32_t entry_count() const { return entries_; }
  uint64_t gtt_start() const { return gtt_start_; }
  uint64_t gtt_end() const { return gtt_start_ + uint64_t{entries_} * kGartPageBytes - 1; }

  // 9.3 "Enable": the table from the shadow, the L2/L1/context registers of the chip's generation, then a TLB flush.
  [[nodiscard]] AmdR600GartStatus enable();
  // 9.3 "Disable". The shadow is kept.
  void disable();
  bool enabled() const { return enabled_; }

  // Maps the 4 KiB pages `pages` (bus addresses) from GTT byte offset `gtt_offset` on, with amd_radeon::gart_flag bits; then flushes
  // when enabled. A page above the chip's DMA mask, or a range beyond the GTT, is refused and nothing changes.
  [[nodiscard]] AmdR600GartStatus bind(uint64_t gtt_offset, ArrayView<const uint64_t> pages, uint32_t flags);
  // Points `count` entries from `gtt_offset` at the dummy page again; flushes when enabled.
  [[nodiscard]] AmdR600GartStatus unbind(uint64_t gtt_offset, uint64_t count);
  // 9.3 "TLB flush".
  [[nodiscard]] AmdR600GartStatus flush();

  uint64_t shadow_entry(uint32_t index) const;
  uint64_t dummy_entry() const { return dummy_entry_; }
  // A GART entry: the page address with the system bit, plus valid/readable/writable/snooped from `flags`, fragment 0 (9.3).
  static uint64_t encode(uint64_t bus, uint32_t flags);

 private:
  [[nodiscard]] AmdR600GartStatus range(uint64_t gtt_offset, uint64_t count, uint32_t* first) const;
  void write_entry(uint32_t index, uint64_t entry);
  [[nodiscard]] AmdR600GartStatus flush_locked();
  void program_enable();

  AmdR600Mmio& mmio_;
  mutable kernel::Mutex lock_;
  List<uint64_t> shadow_;
  driver::IRegisterSpace* table_ = nullptr;
  uint64_t table_mc_ = 0, gtt_start_ = 0, dummy_entry_ = 0, fault_page_ = 0;
  uint32_t entries_ = 0;
  bool enabled_ = false;
};

}  // namespace hardware::amd_r600
