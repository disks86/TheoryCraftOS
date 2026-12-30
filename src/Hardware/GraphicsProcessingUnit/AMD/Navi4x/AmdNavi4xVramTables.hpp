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

// Per-process page tables in video memory, written by SDMA (docs/Hardware/AMD/Navi4x.md 9.1, 9.2, 9.4, 10.6):
//
// - AmdNavi4xSdmaTableWriter: the page-table updates of 9.2 as SDMA 7.0 packets on a kernel SDMA ring: CONSTANT_FILL to clear a new
//   table or a range of entries, WRITE of literal entries (directory entries, and entries that do not form a run), PTEPDE GEN for a run
//   of leaf entries (first value, increment, flags). Packets are gathered in a batch and sent with AmdNavi4xSdmaRing::submit_fenced,
//   which waits until the engine has written the fence behind them; a batch that would not fit the ring is sent in pieces, each packet
//   whole.
// - AmdNavi4xVramAddressSpace: a GC 12 address space (four levels of 512 8-byte entries, 4 KiB pages, 48 bits) whose tables are 4 KiB
//   blocks of video memory from AmdNavi4xVram. Directory entries hold the next table's physical address (MC address - video memory
//   start + physical offset, 9.2 rules) | VALID; leaves carry amd_core::user_pte_flags for GC 12.0 and IS_PTE. A CPU copy of every
//   table is kept: it answers translate() and entry_for() without reading video memory, decides what an update must write, and lets
//   rewrite() put every table back after video memory was lost (15.5 suspend, BACO). Binding (9.4) writes the root's physical address
//   | 1 to the context's base register; every change of a bound space is followed by that VMID's flush.
//
// Failures: an update the engine did not complete (time-out, no room, no memory for the batch) leaves the CPU copy with the entries of
// that call taken out again and marks the space stale; the next map() or unmap() first rewrites every table (rewrite()), so video
// memory and the CPU copy agree again before anything else is changed. A table whose video memory cannot be allocated fails the map()
// with kOutOfMemory and nothing of that call stays mapped.
//
// Not synchronized: the owner (the process VM) serializes calls, as for AmdNavi4xAddressSpace. map() allocates and waits for the
// engine, so it must not run under a spin lock or in an interrupt handler.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xSdma.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::amd_navi4x {

inline constexpr uint32_t kVramTableLevels = 4;
inline constexpr uint32_t kVramTableEntries = 512;
inline constexpr uint64_t kVramTableBytes = uint64_t{kVramTableEntries} * 8;   // one 4 KiB page

// --- the SDMA writer --------------------------------------------------------------------------------------------------------------------
class AmdNavi4xSdmaTableWriter {
 public:
  AmdNavi4xSdmaTableWriter(allocators::IAllocator& allocator, AmdNavi4xSdmaRing& ring) : ring_(ring), batch_(allocator) {}
  AmdNavi4xSdmaTableWriter(const AmdNavi4xSdmaTableWriter&) = delete;
  AmdNavi4xSdmaTableWriter& operator=(const AmdNavi4xSdmaTableWriter&) = delete;

  // Each call adds packets to the batch (sending what came before when the ring could not take both) and returns false once the writer
  // has failed: then nothing more is gathered until finish() reports the failure.
  // CONSTANT_FILL of 0 over `bytes` (a multiple of 8) at MC address `mc` (8-byte aligned).
  [[nodiscard]] bool clear(uint64_t mc, uint64_t bytes);
  // WRITE of `entries` at `mc` (8-byte aligned), cut into packets that fit the ring.
  [[nodiscard]] bool write(uint64_t mc, ArrayView<const uint64_t> entries);
  // PTEPDE GEN of `count` entries at `mc`: entry i = (first + i x increment) | flags, cut at sdma7::kMaxPteGenEntries per packet.
  [[nodiscard]] bool generate(uint64_t mc, uint64_t first, uint32_t increment, uint64_t flags, uint64_t count);
  // Sends what is left and waits for it. The first failure since the last finish() (kNoMemory for the batch, the ring's kFull, kTimeout,
  // kNotReady, kBadConfig); the writer is ready for new work afterwards.
  [[nodiscard]] SdmaStatus finish();

  // For the tests: packets sent, submissions made.
  uint64_t packets() const { return packets_; }
  uint64_t submissions() const { return submissions_; }

 private:
  // Room for a packet of `dwords` in the batch (the batch sent first when the ring could not take both). False once failed.
  [[nodiscard]] bool reserve(uint32_t dwords);
  [[nodiscard]] bool send();
  // The most 64-bit entries one WRITE may carry on this ring.
  uint32_t write_entries_per_packet() const;

  AmdNavi4xSdmaRing& ring_;
  List<uint32_t> batch_;
  SdmaStatus failure_ = SdmaStatus::kOk;
  uint64_t packets_ = 0, submissions_ = 0;
};

// --- the address space ------------------------------------------------------------------------------------------------------------------
class AmdNavi4xVramAddressSpace {
 public:
  // `plan` and `vram` are the memory manager's (AmdNavi4xMemory::plan() / vram()); `ring` a started kernel SDMA ring.
  AmdNavi4xVramAddressSpace(allocators::IAllocator& allocator, AmdNavi4xVram& vram, const MemoryPlan& plan, AmdNavi4xSdmaRing& ring,
                            AmdNavi4xTlb& tlb)
      : vram_(vram), plan_(plan), tlb_(tlb), writer_(allocator, ring), tables_(allocator) {}
  ~AmdNavi4xVramAddressSpace() { shutdown(); }
  AmdNavi4xVramAddressSpace(const AmdNavi4xVramAddressSpace&) = delete;
  AmdNavi4xVramAddressSpace& operator=(const AmdNavi4xVramAddressSpace&) = delete;

  // The root table (cleared by the engine) and the 48-bit space minus amd_core::reserved_va for the VA allocator. kNotReady when already
  // initialised; kOutOfMemory when video memory or system memory runs out; kEngine when the engine did not clear the root. On failure
  // everything is given back.
  [[nodiscard]] MemoryStatus initialize();
  // Every table's video memory given back and the CPU copy dropped. The space must be unbound (or the VMID's hub disabled) first.
  void shutdown();
  bool ready() const { return root_ != nullptr; }
  // The root's physical address (the value of the context base register without its valid bit) and its MC address.
  uint64_t root() const;
  uint64_t root_mc() const;
  uint32_t table_count() const { return static_cast<uint32_t>(tables_.count()); }
  bool stale() const { return stale_; }

  // A free virtual range (4 KiB aligned unless asked for more); empty when the space is full.
  [[nodiscard]] Optional<uint64_t> allocate(uint64_t bytes, uint64_t alignment = kGpuPageBytes);
  [[nodiscard]] bool release(uint64_t address);

  // Maps `bytes` at `address` (canonical form; the upper half folds onto bit 47) to `physical` (a video memory physical address or a bus
  // address, as `buffer` says) with the flags of amd_core::user_pte_flags for GC 12.0. kBadRange for a range in the VA hole, misaligned,
  // too wide, refused flags, or a page of it already mapped (nothing changed); kOutOfMemory when a table cannot be placed; kEngine when
  // the engine did not complete the update; kFlush when the bound VMID's flush failed (the entries are written).
  [[nodiscard]] MemoryStatus map(uint64_t address, uint64_t physical, uint64_t bytes, const amd_core::MappingFlags& request,
                                 const amd_core::BufferKind& buffer);
  // Clears the entries of [address, address + bytes); pages that are not mapped are passed over. Tables that become empty are kept.
  [[nodiscard]] MemoryStatus unmap(uint64_t address, uint64_t bytes);
  [[nodiscard]] Optional<uint64_t> translate(uint64_t address) const;
  // The leaf entry for `address` as the CPU copy holds it (0 when not mapped); false when a table on the way does not exist.
  [[nodiscard]] bool entry_for(uint64_t address, uint64_t* entry) const;
  // The MC address of the leaf table that holds the entry for `address`, for tests and fault reports. False when it does not exist.
  [[nodiscard]] bool leaf_table(uint64_t address, uint64_t* mc) const;

  // Every table cleared and written again from the CPU copy (after video memory was lost, or to repair a stale space), then the bound
  // VMID flushed. kEngine when the engine did not complete it (the space stays stale).
  [[nodiscard]] MemoryStatus rewrite();

  // 9.4: binds the root to VMID n (1..15) on `hub` (physical address | 1, then a flush). Later changes flush that VMID.
  [[nodiscard]] HubStatus bind(Hub hub, uint32_t vmid);
  void unbind() { bound_ = false; }

 private:
  struct Table {
    uint64_t vram_offset = 0;
    uint32_t level = 0;
    uint32_t used = 0;                              // non-zero entries
    uint64_t entries[kVramTableEntries] = {};       // the CPU copy of what video memory holds
    Table* children[kVramTableEntries] = {};        // directory levels: the next table of each present entry
  };

  uint64_t index_of(uint64_t address, uint32_t level) const { return (address >> (12 + 9 * (kVramTableLevels - 1 - level))) & 511; }
  uint64_t mc_of(const Table& table) const { return plan_.mc_address(table.vram_offset); }
  uint64_t physical_of(const Table& table) const { return plan_.physical(table.vram_offset); }
  // A new, cleared table of `level` (the clear queued); null when video or system memory runs out.
  [[nodiscard]] Table* new_table(uint32_t level);
  void free_table(Table* table);
  // The leaf table for `address` (level 3), creating the tables on the way (their clears and directory entries queued) when `create`.
  [[nodiscard]] Table* walk(uint64_t address, bool create, bool* out_of_memory);
  const Table* find_leaf(uint64_t address) const;
  void set_entry(Table& table, uint64_t index, uint64_t value);
  // Queues one table's full contents (after a clear): runs of leaves as PTEPDE GEN, the rest as WRITE.
  [[nodiscard]] bool emit_table(const Table& table);
  [[nodiscard]] MemoryStatus finish_update();
  [[nodiscard]] MemoryStatus flush_if_bound();
  [[nodiscard]] MemoryStatus repair_if_stale();
  [[nodiscard]] bool range(uint64_t address, uint64_t bytes, uint64_t* folded) const;

  AmdNavi4xVram& vram_;
  const MemoryPlan& plan_;
  AmdNavi4xTlb& tlb_;
  AmdNavi4xSdmaTableWriter writer_;
  Hive<Table> tables_;
  Table* root_ = nullptr;
  RangeAllocator<512> va_;
  Hub hub_ = Hub::kGfx;
  uint32_t vmid_ = 0;
  bool bound_ = false, stale_ = false;
};

}  // namespace hardware::amd_navi4x
