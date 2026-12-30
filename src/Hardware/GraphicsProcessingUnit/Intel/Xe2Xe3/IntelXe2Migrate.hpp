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
// Kernel copies and clears on a copy engine (docs/Hardware/Intel/Xe2Xe3.md 9.8): the driver's private migration VM and the two batches
// of one migration job (10.6: the page-table update batch, then the copy batch).
//
// The VM (9.8):
//   - on discrete parts all usable local memory is identity-mapped at 256 GiB with the largest pages that fit (1 GiB, then 2 MiB), so
//     local memory needs no per-job mapping;
//   - 48 level-0 tables are reserved for the source and destination of a job. Their entries are written by the job's update batch
//     with MI_STORE_DATA_IMM (at most 0x1FE qwords per command), through a mapping of the tables themselves into the same VM.
// Where the tables, the window they map and the zeroed CCS source sit in the VM is this unit's choice (9.8 does not fix it): see the
// constants below. The 48 tables are split into three windows: source (tables 0 to 19), destination (20 to 39) and CCS data (40 to 47).
//
// One job moves at most 8 MiB, or 4 MiB when the CCS goes with it (one XY_CTRL_SURF_COPY_BLT covers 4 MiB of main surface). The copy
// is one MEM_COPY (graphics 20 and later), a clear one MEM_SET in matrix mode (whenever the IP's engine list has one of bcs1 to bcs8;
// else XY_FAST_COLOR_BLT), a CCS clear a CCS copy from a zeroed direct source, a CCS save "indirect source, direct destination" and a
// restore the reverse (10.7).
//
// Jobs of one migration context run one after another on one engine, so every job may rewrite the same windows: the ring's
// TLB-invalidating flush between the two batches (emit_migration_job) makes the new entries visible before the copy starts.
//
// Not synchronized: the owner of the migration context serialises the build calls (one job at a time is built into the ring).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2PageTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xe2 {

inline constexpr uint64_t kMigrateIdentityBase = uint64_t{256} << 30;   // 9.8
inline constexpr uint32_t kMigrateReservedTables = 48;                  // 9.8
inline constexpr uint64_t kMigrateMaxChunk = uint64_t{8} << 20;         // 9.8
inline constexpr uint64_t kMigrateMaxChunkCcs = uint64_t{4} << 20;      // 9.8: what one CCS copy command covers
inline constexpr uint32_t kMigrateMaxPteQwords = 0x1FE;                 // 9.8: entries per MI_STORE_DATA_IMM
inline constexpr uint64_t kMigrateCcsRatio = 512;                       // 9.1: one CCS byte per 512 bytes of main memory

// This unit's layout of the rest of the VM.
inline constexpr uint64_t kMigrateTableMapBase = uint64_t{1} << 30;            // the 48 reserved tables, 4 KiB each
inline constexpr uint64_t kMigrateZeroBase = kMigrateTableMapBase + (uint64_t{1} << 20);   // the zeroed CCS source
inline constexpr uint64_t kMigrateZeroBytes = kMigrateMaxChunkCcs / kMigrateCcsRatio;     // 8 KiB
inline constexpr uint64_t kMigrateWindowBase = uint64_t{2} << 30;              // what the reserved tables map (96 MiB)
// Batch slots (optional, Xe2MigrateConfig::batch_slots): system memory mapped into the VM for the batches of the jobs the driver
// builds at run time (clears of new memory, moves). Each slot holds one job: the update batch in its first kMigrateUpdateBytes, the
// copy batch after it. Both run from the VM (Xe2MigrationJob::update_batch_ppgtt).
inline constexpr uint64_t kMigrateBatchBase = kMigrateTableMapBase + (uint64_t{2} << 20);
inline constexpr uint32_t kMigrateMaxBatchSlots = 16;
inline constexpr uint64_t kMigrateBatchSlotBytes = uint64_t{64} << 10;
inline constexpr uint64_t kMigrateUpdateBytes = uint64_t{48} << 10;   // two windows of 2048 entries with their headers fit

enum class MigrateWindow : uint8_t { Source, Destination, Ccs };
struct Xe2MigrateWindowRange {
  uint32_t first_table;
  uint32_t tables;
};
Xe2MigrateWindowRange migrate_window(MigrateWindow window);
// The VM address of `window`'s first page.
uint64_t migrate_window_base(MigrateWindow window);
// The VM address of the entry that maps page `page` of `window` (through the mapping of the tables at kMigrateTableMapBase).
uint64_t migrate_window_entry(MigrateWindow window, uint32_t page);

// The bytes one job moves of `remaining` (9.8).
constexpr uint64_t migrate_chunk_bytes(uint64_t remaining, bool with_ccs) {
  const uint64_t limit = with_ccs ? kMigrateMaxChunkCcs : kMigrateMaxChunk;
  return remaining < limit ? remaining : limit;
}

// 9.8 and 10.7: which command copies and which clears.
enum class MigrateCopyCommand : uint8_t { MemCopy, FastCopyBlt };
enum class MigrateClearCommand : uint8_t { MemSet, FastColorBlt };
constexpr MigrateCopyCommand migrate_copy_command(uint16_t graphics_version) {
  return graphics_version >= 2000 ? MigrateCopyCommand::MemCopy : MigrateCopyCommand::FastCopyBlt;
}
// MEM_SET whenever `ip_engines` (the IP's engine list, 7.4) includes one of bcs1 to bcs8.
MigrateClearCommand migrate_clear_command(EngineMask ip_engines);

struct Xe2MigrateConfig {
  uint16_t graphics_version = 2000;   // 20.00 and later (1.3)
  bool discrete = false;
  uint64_t local_memory_bytes = 0;    // usable local memory (9.1), identity-mapped; a multiple of 4 KiB (discrete only)
  bool flat_ccs = false;
  uint8_t va_bits = 48;
  uint8_t uncached_pat_index = 3;     // tables and their own mapping (9.5)
  uint8_t write_back_pat_index = 0;   // null entries (9.5)
  uint8_t local_pat_index = 3;        // the identity map: an uncompressed index (9.5)
  uint8_t system_pat_index = 0;       // the window entries written for system memory pages (9.5)
  uint32_t mocs = 0;                  // the uncached MOCS index of the copy commands (9.6)
  bool coherent_walker = false;       // 9.4.2
  uint32_t batch_slots = 0;           // batch slots to map at kMigrateBatchBase (0 to kMigrateMaxBatchSlots)
};

// One side of a job: local memory at an offset, or system memory as a list of 4 KiB pages.
struct Xe2MigrateMemory {
  bool local = false;
  uint64_t local_offset = 0;
  ArrayView<const uint64_t> pages;    // bus address of each 4 KiB page, (bytes + 4095) / 4096 of them, each 4 KiB aligned

  static Xe2MigrateMemory in_local(uint64_t offset) {
    Xe2MigrateMemory m;
    m.local = true;
    m.local_offset = offset;
    return m;
  }
  static Xe2MigrateMemory in_system(ArrayView<const uint64_t> pages) {
    Xe2MigrateMemory m;
    m.pages = pages;
    return m;
  }
};

enum class MigrateCcs : uint8_t {
  None,
  Save,      // the source's CCS goes to `ccs_pages` (indirect source, direct destination)
  Restore,   // `ccs_pages` goes to the destination's CCS (direct source, indirect destination)
};

enum class MigrateStatus : uint8_t {
  Ok,
  NotReady,        // initialize() has not succeeded
  BadArgument,     // empty, larger than a chunk, pages missing or misaligned, CCS operands that do not fit the request
  OutOfRange,      // local memory beyond the usable size, or local memory on an integrated part
  NoFlatCcs,       // a CCS operation on a device without flat CCS
  NoSpace,         // a batch buffer is too small (what was written is to be discarded)
};
const char* migrate_status_name(MigrateStatus status);

class IntelXe2Migrate {
 public:
  explicit IntelXe2Migrate(allocators::IAllocator& allocator) : allocator_(allocator), vm_(allocator) {}
  IntelXe2Migrate(const IntelXe2Migrate&) = delete;
  IntelXe2Migrate& operator=(const IntelXe2Migrate&) = delete;

  // Builds the VM: the identity map, the 48 reserved tables, their own mapping and the zeroed CCS source. Again after shutdown().
  [[nodiscard]] PtStatus initialize(const Xe2MigrateConfig& config);
  void shutdown();
  bool ready() const { return ready_; }
  // The VM's root for the migration context's image (10.3).
  uint64_t vm_root() const { return vm_.root(); }
  const IntelXe2PageTable& vm() const { return vm_; }
  // The bus address of reserved table `index` (0 to 47).
  uint64_t reserved_table(uint32_t index) const { return index < kMigrateReservedTables ? tables_[index] : 0; }
  // Batch slot `index` (below batch_slots): its CPU view (the caller writes the job's batches, then cleans it with
  // batch_written) and its VM address. The caller decides which slot is free: a slot is in use until its job has finished.
  uint32_t batch_slots() const { return ready_ ? config_.batch_slots : 0; }
  ByteView batch_slot(uint32_t index) const;
  uint64_t batch_slot_address(uint32_t index) const { return kMigrateBatchBase + uint64_t{index} * kMigrateBatchSlotBytes; }
  void batch_written(uint32_t index) const;

  // One copy job of `bytes` (at most one chunk) from `source` to `destination`, with the CCS saved to or restored from `ccs_pages`
  // (system memory, (bytes / 512 + 4095) / 4096 pages; `bytes` then a multiple of 4 KiB). The update batch gets the window entries
  // and MI_BATCH_BUFFER_END, the copy batch the commands and MI_BATCH_BUFFER_END.
  [[nodiscard]] MigrateStatus build_copy(Xe2CommandWriter& update, Xe2CommandWriter& copy, const Xe2MigrateMemory& source,
                                         const Xe2MigrateMemory& destination, uint64_t bytes, MigrateCcs ccs = MigrateCcs::None,
                                         ArrayView<const uint64_t> ccs_pages = {}) const;
  // One clear job: `bytes` of `destination` set to zero, and with `clear_ccs` its CCS too (`bytes` a multiple of 4 KiB).
  [[nodiscard]] MigrateStatus build_clear(Xe2CommandWriter& update, Xe2CommandWriter& copy, const Xe2MigrateMemory& destination,
                                          uint64_t bytes, bool clear_ccs) const;

 private:
  [[nodiscard]] MigrateStatus check_side(const Xe2MigrateMemory& side, uint64_t bytes) const;
  [[nodiscard]] bool write_window(Xe2CommandWriter& update, MigrateWindow window, ArrayView<const uint64_t> pages) const;
  uint64_t address_of(const Xe2MigrateMemory& side, MigrateWindow window) const;
  [[nodiscard]] bool emit_clear(Xe2CommandWriter& copy, uint64_t address, uint64_t bytes, bool system_memory) const;

  allocators::IAllocator& allocator_;
  IntelXe2PageTable vm_;
  driver::DmaBuffer zero_;
  driver::DmaBuffer batches_;
  uint64_t tables_[kMigrateReservedTables] = {};
  Xe2MigrateConfig config_;
  MigrateClearCommand clear_command_ = MigrateClearCommand::MemSet;
  bool ready_ = false;
};

}  // namespace hardware::intel_xe2
