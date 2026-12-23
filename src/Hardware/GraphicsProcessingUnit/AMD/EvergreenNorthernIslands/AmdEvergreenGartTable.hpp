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

// The memory side of docs/Hardware/AMD/EvergreenNorthernIslands.md 9.3 and 9.4:
//
// - AmdEvergreenGartTable: RadeonKmsCore's IAmdRadeonGartHardware (entry encoding in the 9.3 format, the entry stored in the table in
//   VRAM, the TLB flush through AmdEvergreenGart) and IAmdRadeonVmGart (where the table is and what an entry holds, for the VM updates
//   that copy GART entries, 9.4). RadeonKmsCore's AmdRadeonGart keeps the shadow, the dummy page and bind/unbind on top of it.
// - AmdEvergreenVramPool: the driver's own VRAM objects (the GART table, the VRAM scratch page of 7.2 step 2, the VM page directories
//   and page tables of 9.4) in a range of VRAM the CPU sees through the BAR0 window; RadeonKmsCore's IAmdRadeonVmTables.
// - submit_vm_update: a RadeonKmsCore VM update (AmdRadeonVmUpdate) as a DMA IB from the IB pool on a DMA ring (9.4, 10.8).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenGart.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonVm.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::amd_evergreen {

// 9.3: one 8-byte entry per 4 KiB GPU page of the GTT.
inline constexpr uint64_t kGartEntryBytes = 8;
constexpr uint64_t gart_table_bytes(uint64_t gtt_bytes) { return (gtt_bytes / amd_radeon::kGpuPageBytes) * kGartEntryBytes; }

class AmdEvergreenGartTable final : public amd_radeon::IAmdRadeonGartHardware, public amd_radeon::IAmdRadeonVmGart {
 public:
  // `table`: the CPU view of the table (the VRAM window), one entry per GTT page; `table_address`: its MC address; `gart`: the
  // registers whose flush makes a change visible. The table view must be 8-byte aligned (an entry is stored in one write so the GPU
  // never sees half of one); a misaligned view leaves the table empty and every write is refused.
  AmdEvergreenGartTable(AmdEvergreenGart& gart, ByteView table, uint64_t table_address);

  // --- IAmdRadeonGartHardware
  // 9.3: the page address in bits 39:12, system always set (a GART entry maps system memory), valid, snooped, readable and writeable
  // from the common flags (gart_flag::*), fragment 0.
  uint64_t encode(uint64_t address, uint32_t flags) override;
  void write_entry(uint32_t index, uint64_t entry) override;
  // HDP flush and the context-0 TLB flush of 9.3 (Evergreen handshake or Cayman invalidate request). A flush that failed or ran out
  // is counted (flush_failures()); the common GART cannot be told (the interface returns nothing).
  void flush_tlb() override;

  // --- IAmdRadeonVmGart
  uint64_t gart_table_address() override { return table_address_; }
  uint64_t gart_entry(uint64_t gtt_offset) override { return entry(static_cast<uint32_t>(gtt_offset / amd_radeon::kGpuPageBytes)); }

  bool valid() const { return !table_.empty(); }
  uint32_t entry_count() const { return static_cast<uint32_t>(table_.size()); }
  // The entry as the GPU reads it (little-endian in VRAM, 6.5); 0 outside the table.
  uint64_t entry(uint32_t index) const;
  uint32_t flush_failures() const { return __atomic_load_n(&flush_failures_, __ATOMIC_RELAXED); }
  uint32_t refused_writes() const { return __atomic_load_n(&refused_writes_, __ATOMIC_RELAXED); }

 private:
  AmdEvergreenGart& gart_;
  ArrayView<uint64_t> table_;
  uint64_t table_address_;
  uint32_t flush_failures_ = 0;
  uint32_t refused_writes_ = 0;
};

// The driver's VRAM objects in [mc_start, mc_start + window.size()), which the CPU sees as `window`. Thread-safe (one mutex).
class AmdEvergreenVramPool final : public amd_radeon::IAmdRadeonVmTables {
 public:
  static constexpr uint32_t kMaxObjects = 512;
  AmdEvergreenVramPool() = default;
  AmdEvergreenVramPool(const AmdEvergreenVramPool&) = delete;
  AmdEvergreenVramPool& operator=(const AmdEvergreenVramPool&) = delete;

  // False (the pool stays empty) for an empty window or one whose MC range would wrap.
  [[nodiscard]] bool init(ByteView window, uint64_t mc_start);
  bool ready() const { return !window_.empty(); }
  // `bytes` at `alignment` (a power of two of at least 4 KiB is used for every object); the MC address, empty when nothing fits.
  [[nodiscard]] Optional<uint64_t> allocate(uint64_t bytes, uint64_t alignment);
  // False when nothing was allocated at `mc_address`.
  [[nodiscard]] bool release(uint64_t mc_address);
  // The CPU view of [mc_address, mc_address + bytes); false outside the window.
  [[nodiscard]] bool cpu_view(uint64_t mc_address, uint64_t bytes, ByteView* out) const;
  uint64_t bytes_used() const;
  uint64_t mc_start() const { return mc_start_; }
  uint64_t bytes() const { return window_.size(); }

  // --- IAmdRadeonVmTables (9.4: the page directory and the page tables; RadeonKmsCore clears new tables itself through the GPU)
  bool allocate_table(uint64_t bytes, uint64_t alignment, uint64_t* gpu_address) override;
  void free_table(uint64_t gpu_address) override;

 private:
  mutable kernel::Mutex lock_;
  RangeAllocator<kMaxObjects> space_;
  ByteView window_;
  uint64_t mc_start_ = 0;
  uint64_t used_ = 0;
};

enum class VmUpdateStatus : uint8_t { Ok, Empty, TooBig, NoMemory, Refused, NotReady, Failed };
const char* vm_update_status_name(VmUpdateStatus status);

// 9.4: `update` as one IB on DMA ring `ring` (Dma0 or Dma1 on the Cayman path), built by dma_vm_update_ib in a piece of the IB pool.
// The piece is given back with the submission's fence. `fence` gets that fence. Empty: no operation (nothing submitted). TooBig: more
// than one pool piece can hold (the caller splits the update). Refused: dma_vm_update_ib refused an operation.
[[nodiscard]] VmUpdateStatus submit_vm_update(amd_radeon::AmdRadeonScheduler& scheduler, amd_radeon::AmdRadeonIbPool& pool,
                                              amd_radeon::RingIndex ring, const amd_radeon::AmdRadeonVmUpdate& update,
                                              amd_radeon::RingFence* fence);

}  // namespace hardware::amd_evergreen
