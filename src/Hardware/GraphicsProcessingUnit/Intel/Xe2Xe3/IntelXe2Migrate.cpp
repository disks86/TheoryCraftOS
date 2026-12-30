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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Migrate.hpp"

namespace hardware::intel_xe2 {

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t kTableSpan = uint64_t{1} << 21;   // what one level-0 table maps

constexpr Xe2MigrateWindowRange kWindows[] = {
    {0, 20},    // source: 40 MiB
    {20, 20},   // destination: 40 MiB
    {40, 8},    // CCS data: 16 MiB
};
static_assert(kWindows[2].first_table + kWindows[2].tables == kMigrateReservedTables, "the windows share out the reserved tables");
static_assert(uint64_t{kWindows[0].tables} * kTableSpan >= kMigrateMaxChunk, "a chunk fits the source window");
static_assert(uint64_t{kWindows[1].tables} * kTableSpan >= kMigrateMaxChunk, "a chunk fits the destination window");
static_assert(uint64_t{kWindows[2].tables} * kTableSpan >= kMigrateZeroBytes, "a chunk's CCS fits the CCS window");
static_assert(kMigrateTableMapBase + kMigrateReservedTables * kPage <= kMigrateZeroBase, "the table mapping ends before the zero page");
static_assert(kMigrateZeroBase + kMigrateZeroBytes <= kMigrateBatchBase, "the zero page ends before the batch slots");
static_assert(kMigrateBatchBase + kMigrateMaxBatchSlots * kMigrateBatchSlotBytes <= kMigrateWindowBase, "the slots end before the window");
static_assert(kMigrateWindowBase + kMigrateReservedTables * kTableSpan <= kMigrateIdentityBase, "the window ends below the identity map");

constexpr uint64_t pages_for(uint64_t bytes) { return (bytes + kPage - 1) / kPage; }
constexpr uint64_t ccs_bytes_for(uint64_t bytes) { return (bytes + kMigrateCcsRatio - 1) / kMigrateCcsRatio; }

}  // namespace

const char* migrate_status_name(MigrateStatus status) {
  switch (status) {
    case MigrateStatus::Ok: return "ok";
    case MigrateStatus::NotReady: return "not initialised";
    case MigrateStatus::BadArgument: return "bad argument";
    case MigrateStatus::OutOfRange: return "out of range";
    case MigrateStatus::NoFlatCcs: return "no flat CCS";
    case MigrateStatus::NoSpace: return "batch too small";
  }
  return "unknown";
}

Xe2MigrateWindowRange migrate_window(MigrateWindow window) { return kWindows[static_cast<uint32_t>(window) % 3]; }

uint64_t migrate_window_base(MigrateWindow window) {
  return kMigrateWindowBase + uint64_t{migrate_window(window).first_table} * kTableSpan;
}

uint64_t migrate_window_entry(MigrateWindow window, uint32_t page) {
  // The reserved tables are mapped one after another, so the entries of consecutive window pages are consecutive qwords.
  return kMigrateTableMapBase + uint64_t{migrate_window(window).first_table} * kPage + uint64_t{page} * 8;
}

MigrateClearCommand migrate_clear_command(EngineMask ip_engines) {
  EngineMask link_copy = 0;
  for (uint32_t id = static_cast<uint32_t>(EngineId::Bcs1); id <= static_cast<uint32_t>(EngineId::Bcs8); ++id) {
    link_copy |= engine_bit(static_cast<EngineId>(id));
  }
  return (ip_engines & link_copy) != 0 ? MigrateClearCommand::MemSet : MigrateClearCommand::FastColorBlt;
}

PtStatus IntelXe2Migrate::initialize(const Xe2MigrateConfig& config) {
  shutdown();
  const bool bad = config.graphics_version < 2000 || config.batch_slots > kMigrateMaxBatchSlots || config.mocs > 15 ||
                   config.local_pat_index > 31 || config.system_pat_index > 31 ||
                   (config.local_memory_bytes % kPage) != 0 || (!config.discrete && config.local_memory_bytes != 0);
  if (bad) [[unlikely]] return PtStatus::BadRange;
  Xe2PtOptions options;
  options.va_bits = config.va_bits;
  options.scratch = true;
  options.table_pat_index = config.uncached_pat_index;
  options.null_pat_index = config.write_back_pat_index;
  options.coherent_walker = config.coherent_walker;
  PtStatus status = vm_.initialize(options);
  if (status != PtStatus::Ok) [[unlikely]] return status;
  if (config.local_memory_bytes != 0) {
    if (config.local_memory_bytes > (uint64_t{1} << config.va_bits) - kMigrateIdentityBase) [[unlikely]] {
      vm_.shutdown();
      return PtStatus::BadRange;
    }
    Xe2PteFlags local;
    local.pat_index = config.local_pat_index;
    local.device_memory = true;
    status = vm_.map(kMigrateIdentityBase, 0, config.local_memory_bytes, local, Xe2PageSize::Size1G);
    if (status != PtStatus::Ok) [[unlikely]] {
      vm_.shutdown();
      return status;
    }
  }
  status = vm_.reserve_tables(kMigrateWindowBase, kMigrateReservedTables, ArrayView<uint64_t>(tables_, kMigrateReservedTables));
  if (status == PtStatus::Ok) {
    Xe2PteFlags own;
    own.pat_index = config.uncached_pat_index;
    for (uint32_t i = 0; i < kMigrateReservedTables && status == PtStatus::Ok; ++i) {
      status = vm_.map(kMigrateTableMapBase + uint64_t{i} * kPage, tables_[i], kPage, own, Xe2PageSize::Size4K);
    }
  }
  if (status == PtStatus::Ok && config.flat_ccs) {
    if (!zero_.allocate(allocator_, kMigrateZeroBytes, kPage)) [[unlikely]] {
      status = PtStatus::OutOfMemory;
    } else {
      zero_.clean();
      Xe2PteFlags zero;
      zero.pat_index = config.uncached_pat_index;
      zero.writable = false;
      status = vm_.map(kMigrateZeroBase, zero_.bus(), kMigrateZeroBytes, zero, Xe2PageSize::Size4K);
    }
  }
  if (status == PtStatus::Ok && config.batch_slots != 0) {
    const uint64_t bytes = uint64_t{config.batch_slots} * kMigrateBatchSlotBytes;
    if (!batches_.allocate(allocator_, bytes, kPage)) [[unlikely]] {
      status = PtStatus::OutOfMemory;
    } else {
      batches_.clean();
      Xe2PteFlags batch;
      batch.pat_index = config.uncached_pat_index;
      batch.writable = false;   // the engine only reads them
      status = vm_.map(kMigrateBatchBase, batches_.bus(), bytes, batch, Xe2PageSize::Size4K);
    }
  }
  if (status != PtStatus::Ok) [[unlikely]] {
    shutdown();
    return status;
  }
  config_ = config;
  clear_command_ = migrate_clear_command(graphics_ip_engines(config.graphics_version));
  ready_ = true;
  return PtStatus::Ok;
}

void IntelXe2Migrate::shutdown() {
  ready_ = false;
  vm_.shutdown();
  zero_.release();
  batches_.release();
  for (uint64_t& t : tables_) t = 0;
}

ByteView IntelXe2Migrate::batch_slot(uint32_t index) const {
  if (!ready_ || index >= config_.batch_slots) [[unlikely]] return ByteView();
  return batches_.view().subview(uint64_t{index} * kMigrateBatchSlotBytes, kMigrateBatchSlotBytes);
}

void IntelXe2Migrate::batch_written(uint32_t index) const {
  const ByteView slot = batch_slot(index);
  if (!slot.empty()) driver::dma_clean(slot);
}

MigrateStatus IntelXe2Migrate::check_side(const Xe2MigrateMemory& side, uint64_t bytes) const {
  if (side.local) {
    if (config_.local_memory_bytes == 0 || side.local_offset >= config_.local_memory_bytes ||
        bytes > config_.local_memory_bytes - side.local_offset) [[unlikely]] {
      return MigrateStatus::OutOfRange;
    }
    return MigrateStatus::Ok;
  }
  if (side.pages.size() != pages_for(bytes)) [[unlikely]] return MigrateStatus::BadArgument;
  for (const uint64_t page : side.pages) {
    if ((page & (kPage - 1)) != 0 || (page & ~pte::kAddressMask) != 0) [[unlikely]] return MigrateStatus::BadArgument;
  }
  return MigrateStatus::Ok;
}

bool IntelXe2Migrate::write_window(Xe2CommandWriter& update, MigrateWindow window, ArrayView<const uint64_t> pages) const {
  Xe2PteFlags flags;
  flags.pat_index = config_.system_pat_index;
  uint32_t done = 0;
  while (done < pages.size()) {
    const uint32_t left = static_cast<uint32_t>(pages.size()) - done;
    const uint32_t count = left < kMigrateMaxPteQwords ? left : kMigrateMaxPteQwords;
    ArrayView<uint32_t> dwords = update.take(3 + 2 * count);   // header, address low and high, then the qwords
    if (dwords.size() != 3 + 2 * count) [[unlikely]] return false;
    const uint64_t address = migrate_window_entry(window, done);
    dwords[0] = kMiStoreDataImm | kMiStoreQword | (1 + 2 * count);   // length: total dwords - 2
    dwords[1] = static_cast<uint32_t>(address);
    dwords[2] = static_cast<uint32_t>(address >> 32);
    for (uint32_t i = 0; i < count; ++i) {
      const uint64_t entry = pte_leaf(pages[done + i], 0, flags);
      dwords[3 + 2 * i] = static_cast<uint32_t>(entry);
      dwords[4 + 2 * i] = static_cast<uint32_t>(entry >> 32);
    }
    done += count;
  }
  return true;
}

uint64_t IntelXe2Migrate::address_of(const Xe2MigrateMemory& side, MigrateWindow window) const {
  return side.local ? kMigrateIdentityBase + side.local_offset : migrate_window_base(window);
}

bool IntelXe2Migrate::emit_clear(Xe2CommandWriter& copy, uint64_t address, uint64_t bytes, bool system_memory) const {
  if (clear_command_ == MigrateClearCommand::MemSet) return mem_set_clear(copy, address, bytes, config_.mocs);
  const uint32_t pitch = bytes % kPage == 0 ? static_cast<uint32_t>(kPage) : static_cast<uint32_t>(bytes);
  return xy_fast_color_clear(copy, address, bytes, pitch, config_.mocs, system_memory);
}

MigrateStatus IntelXe2Migrate::build_copy(Xe2CommandWriter& update, Xe2CommandWriter& copy, const Xe2MigrateMemory& source,
                                          const Xe2MigrateMemory& destination, uint64_t bytes, MigrateCcs ccs,
                                          ArrayView<const uint64_t> ccs_pages) const {
  if (!ready_) [[unlikely]] return MigrateStatus::NotReady;
  const bool with_ccs = ccs != MigrateCcs::None;
  if (bytes == 0 || bytes > migrate_chunk_bytes(bytes, with_ccs)) [[unlikely]] return MigrateStatus::BadArgument;
  if (with_ccs && !config_.flat_ccs) [[unlikely]] return MigrateStatus::NoFlatCcs;
  if (with_ccs && (bytes % kPage != 0 || ccs_pages.size() != pages_for(ccs_bytes_for(bytes)))) [[unlikely]] {
    return MigrateStatus::BadArgument;
  }
  if (!with_ccs && !ccs_pages.empty()) [[unlikely]] return MigrateStatus::BadArgument;
  MigrateStatus status = check_side(source, bytes);
  if (status == MigrateStatus::Ok) status = check_side(destination, bytes);
  if (status == MigrateStatus::Ok && with_ccs) status = check_side(Xe2MigrateMemory::in_system(ccs_pages), ccs_bytes_for(bytes));
  if (status != MigrateStatus::Ok) [[unlikely]] return status;

  bool ok = true;
  if (!source.local) ok = ok && write_window(update, MigrateWindow::Source, source.pages);
  if (!destination.local) ok = ok && write_window(update, MigrateWindow::Destination, destination.pages);
  if (with_ccs) ok = ok && write_window(update, MigrateWindow::Ccs, ccs_pages);
  ok = ok && mi_batch_buffer_end(update);

  const uint64_t from = address_of(source, MigrateWindow::Source);
  const uint64_t to = address_of(destination, MigrateWindow::Destination);
  ok = ok && mem_copy(copy, from, to, bytes, 1, config_.mocs, config_.mocs);
  const uint64_t ccs_data = migrate_window_base(MigrateWindow::Ccs);
  if (ccs == MigrateCcs::Save) ok = ok && xy_ctrl_surf_copy_blt(copy, from, false, ccs_data, true, bytes / kPage, config_.mocs);
  if (ccs == MigrateCcs::Restore) ok = ok && xy_ctrl_surf_copy_blt(copy, ccs_data, true, to, false, bytes / kPage, config_.mocs);
  ok = ok && mi_batch_buffer_end(copy);
  return ok ? MigrateStatus::Ok : MigrateStatus::NoSpace;
}

MigrateStatus IntelXe2Migrate::build_clear(Xe2CommandWriter& update, Xe2CommandWriter& copy, const Xe2MigrateMemory& destination,
                                           uint64_t bytes, bool clear_ccs) const {
  if (!ready_) [[unlikely]] return MigrateStatus::NotReady;
  if (bytes == 0 || bytes > migrate_chunk_bytes(bytes, clear_ccs)) [[unlikely]] return MigrateStatus::BadArgument;
  if (clear_ccs && !config_.flat_ccs) [[unlikely]] return MigrateStatus::NoFlatCcs;
  if (clear_ccs && bytes % kPage != 0) [[unlikely]] return MigrateStatus::BadArgument;
  if (clear_command_ == MigrateClearCommand::FastColorBlt && bytes % kPage != 0 && (bytes % 4 != 0 || bytes >= (uint64_t{1} << 18)))
      [[unlikely]] {
    return MigrateStatus::BadArgument;   // XY_FAST_COLOR_BLT clears whole 32-bit pixels, rows of at most 2^18 bytes
  }
  const MigrateStatus status = check_side(destination, bytes);
  if (status != MigrateStatus::Ok) [[unlikely]] return status;

  bool ok = true;
  if (!destination.local) ok = ok && write_window(update, MigrateWindow::Destination, destination.pages);
  ok = ok && mi_batch_buffer_end(update);
  const uint64_t to = address_of(destination, MigrateWindow::Destination);
  ok = ok && emit_clear(copy, to, bytes, !destination.local);
  if (clear_ccs) ok = ok && xy_ctrl_surf_copy_blt(copy, kMigrateZeroBase, true, to, false, bytes / kPage, config_.mocs);
  ok = ok && mi_batch_buffer_end(copy);
  return ok ? MigrateStatus::Ok : MigrateStatus::NoSpace;
}

}  // namespace hardware::intel_xe2
