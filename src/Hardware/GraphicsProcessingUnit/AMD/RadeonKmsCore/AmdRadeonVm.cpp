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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonVm.hpp"

namespace hardware::amd_radeon {

// While map() runs, the directory shadow marks the tables it created with bit 0 (table addresses are at least 4 KiB aligned), so that a
// failure gives back exactly those and a success clears the marks.
static constexpr uint64_t kNewTable = 1;

VmTableGeometry vm_table_geometry(const VmGeometry& geometry) {
  VmTableGeometry out;
  out.block_size = geometry.block_size;
  out.max_pfn = geometry.max_pfn;
  out.directory_entries = geometry.max_pfn >> geometry.block_size;
  out.directory_bytes = (out.directory_entries * vm::kEntryBytes + kGpuPageBytes - 1) & ~(kGpuPageBytes - 1);
  out.table_entries = uint64_t{1} << geometry.block_size;
  out.table_bytes = out.table_entries * vm::kEntryBytes;
  out.alignment = out.table_bytes < 32768 ? out.table_bytes : 32768;
  return out;
}

uint64_t vm_entry_flags(uint32_t user_flags, bool read_only_user_pointer, const VmPlacement& placement) {
  uint64_t flags = 0;
  flags |= (user_flags & vm::kPageReadable) != 0 ? pte::kReadable : 0;
  flags |= ((user_flags & vm::kPageWritable) != 0 && !read_only_user_pointer) ? pte::kWritable : 0;
  flags |= placement.domain != VmDomain::Cpu ? pte::kValid : 0;
  const bool gtt = placement.domain == VmDomain::Gtt;
  flags |= gtt ? pte::kSystem : 0;
  flags |= (gtt && !placement.write_combined && !placement.uncached) ? pte::kSnooped : 0;
  return flags;
}

VmUpdateKind vm_choose_update(uint64_t flags, uint32_t count) {
  constexpr uint64_t kGartLike = pte::kValid | pte::kSystem | pte::kReadable | pte::kWritable;
  if ((flags & kGartLike) == kGartLike) return VmUpdateKind::CopyFromGart;
  if ((flags & pte::kSystem) != 0 || count < 3) return VmUpdateKind::Write;
  return VmUpdateKind::Set;
}

uint64_t AmdRadeonVmUpdate::entries() const {
  uint64_t total = 0;
  for (const VmUpdateOp& op : ops_) total += op.count;
  return total;
}

bool AmdRadeonVmUpdate::set_pages(uint64_t pe, uint64_t address, uint32_t count, uint64_t increment, uint64_t flags, IAmdRadeonVmGart* gart) {
  if (count == 0) return true;
  if ((flags & pte::kSystem) != 0 && gart == nullptr) [[unlikely]] return false;
  VmUpdateOp op;
  op.kind = vm_choose_update(flags, count);
  op.count = count;
  op.pe = pe;
  op.flags = flags;
  switch (op.kind) {
    case VmUpdateKind::CopyFromGart:
      op.address = gart->gart_table_address() + (address >> 12) * vm::kEntryBytes;
      break;
    case VmUpdateKind::Set:
      op.address = address;
      op.increment = increment;
      break;
    case VmUpdateKind::Write: {
      op.first_value = values_.count();
      if (!values_.reserve(values_.count() + count)) [[unlikely]] return false;
      for (uint32_t i = 0; i < count; ++i) {
        uint64_t value = 0;
        if ((flags & pte::kSystem) != 0) value = gart->gart_entry(address) & pte::kAddressMask;
        else if ((flags & pte::kValid) != 0) value = address;
        (void)values_.push_back(value | flags);   // capacity reserved above
        address += increment;
      }
      break;
    }
  }
  if (!ops_.push_back(op)) [[unlikely]] {
    if (op.kind == VmUpdateKind::Write) (void)values_.resize(op.first_value);
    return false;
  }
  return true;
}

bool AmdRadeonVmUpdate::fragment_pages(const AmdRadeonChip& chip, uint64_t pe_start, uint64_t pe_end, uint64_t address, uint64_t flags,
                                       IAmdRadeonVmGart* gart) {
  const bool large = chip.is(Family::Cayman) || chip.is(Family::Aruba);
  const uint64_t fragment = uint64_t{large ? pte::kFragment256K : pte::kFragment64K} << pte::kFragmentShift;
  const uint64_t align = large ? 0x200 : 0x80;   // entry-address alignment: 64 or 16 entries
  const auto run = [&](uint64_t from, uint64_t to, uint64_t extra) {
    return set_pages(from, address, static_cast<uint32_t>((to - from) / vm::kEntryBytes), kGpuPageBytes, flags | extra, gart);
  };
  if ((flags & pte::kSystem) != 0 || (flags & pte::kValid) == 0) return run(pe_start, pe_end, 0);
  const uint64_t fragment_start = (pe_start + align - 1) & ~(align - 1);
  const uint64_t fragment_end = pe_end & ~(align - 1);
  if (fragment_start >= fragment_end) return run(pe_start, pe_end, 0);
  if (pe_start != fragment_start) {
    if (!run(pe_start, fragment_start, 0)) [[unlikely]] return false;
    address += (fragment_start - pe_start) / vm::kEntryBytes * kGpuPageBytes;
  }
  if (!run(fragment_start, fragment_end, fragment)) [[unlikely]] return false;
  address += (fragment_end - fragment_start) / vm::kEntryBytes * kGpuPageBytes;
  if (fragment_end != pe_end && !run(fragment_end, pe_end, 0)) [[unlikely]] return false;
  return true;
}

VmStatus AmdRadeonVm::init(const VmGeometry& geometry, uint64_t vram_base_offset) {
  if (ready()) [[unlikely]] return VmStatus::NotReady;
  if (geometry.max_pfn == 0 || geometry.block_size == 0 || geometry.block_size > 24) [[unlikely]] return VmStatus::BadRange;
  geometry_ = vm_table_geometry(geometry);
  if (geometry_.directory_entries == 0) [[unlikely]] return VmStatus::BadRange;
  if (!directory_.resize(geometry_.directory_entries)) [[unlikely]] return VmStatus::OutOfMemory;
  for (uint64_t& entry : directory_.view()) entry = 0;
  uint64_t address = 0;
  if (!tables_.allocate_table(geometry_.directory_bytes, geometry_.alignment, &address) || address == 0) [[unlikely]] {
    directory_.clear();
    return VmStatus::OutOfMemory;
  }
  directory_address_ = address;
  vram_base_offset_ = vram_base_offset;
  table_count_ = 0;
  generation_ = 0;
  return VmStatus::Ok;
}

void AmdRadeonVm::shutdown() {
  if (!ready()) return;
  for (uint64_t& table : directory_.view()) {
    if (table != 0) tables_.free_table(table);
    table = 0;
  }
  tables_.free_table(directory_address_);
  directory_address_ = 0;
  table_count_ = 0;
  directory_.clear();
}

uint64_t AmdRadeonVm::table_address(uint64_t index) const {
  const uint64_t* entry = directory_.get(index);
  return entry ? *entry : 0;
}

VmStatus AmdRadeonVm::check_range(uint64_t va, uint64_t bytes) const {
  if (!ready()) [[unlikely]] return VmStatus::NotReady;
  if (bytes == 0 || ((va | bytes) & (kGpuPageBytes - 1)) != 0) [[unlikely]] return VmStatus::BadRange;
  const uint64_t limit = geometry_.max_pfn * kGpuPageBytes;
  if (va >= limit || bytes > limit - va) [[unlikely]] return VmStatus::BadRange;
  return VmStatus::Ok;
}

void AmdRadeonVm::settle_tables(uint64_t first_pde, uint64_t last_pde, bool keep) {
  for (uint64_t pde = first_pde; pde <= last_pde; ++pde) {
    uint64_t& table = directory_[pde];
    if ((table & kNewTable) == 0) continue;
    if (keep) {
      table &= ~kNewTable;
    } else {
      tables_.free_table(table & ~kNewTable);
      table = 0;
      --table_count_;
    }
  }
}

VmStatus AmdRadeonVm::ensure_tables(uint64_t first_pde, uint64_t last_pde, AmdRadeonVmUpdate& update) {
  uint64_t pending_pe = 0, pending_table = 0;
  uint32_t pending = 0;
  for (uint64_t pde = first_pde; pde <= last_pde; ++pde) {
    if (directory_[pde] != 0) continue;
    uint64_t table = 0;
    if (!tables_.allocate_table(geometry_.table_bytes, geometry_.alignment, &table) || table == 0) [[unlikely]] return VmStatus::OutOfMemory;
    if ((table & (kGpuPageBytes - 1)) != 0) [[unlikely]] {
      tables_.free_table(table);
      return VmStatus::OutOfMemory;   // the family broke the alignment it was asked for
    }
    directory_[pde] = table | kNewTable;
    ++table_count_;
    // A new table is cleared with set-pages of zero before the directory points at it.
    if (!update.set_pages(table, 0, static_cast<uint32_t>(geometry_.table_entries), 0, 0, nullptr)) [[unlikely]] return VmStatus::OutOfMemory;
    const uint64_t pe = directory_address_ + pde * vm::kEntryBytes;
    if (pending != 0 && pending_pe + uint64_t{pending} * vm::kEntryBytes == pe &&
        pending_table + uint64_t{pending} * geometry_.table_bytes == table) {
      ++pending;
      continue;
    }
    if (pending != 0 && !update.set_pages(pending_pe, pending_table, pending, geometry_.table_bytes, pte::kValid, nullptr)) [[unlikely]] {
      return VmStatus::OutOfMemory;
    }
    pending_pe = pe;
    pending_table = table;
    pending = 1;
  }
  if (pending != 0 && !update.set_pages(pending_pe, pending_table, pending, geometry_.table_bytes, pte::kValid, nullptr)) [[unlikely]] {
    return VmStatus::OutOfMemory;
  }
  return VmStatus::Ok;
}

bool AmdRadeonVm::write_ptes(uint64_t first_pfn, uint64_t end_pfn, uint64_t address, uint64_t increment, uint64_t flags,
                             IAmdRadeonVmGart* gart, AmdRadeonVmUpdate& update) {
  const uint64_t mask = geometry_.table_entries - 1;
  uint64_t run_pe = 0, run_address = 0, run_count = 0;
  const auto flush = [&]() {
    if (run_count == 0) return true;
    const bool ok = update.fragment_pages(chip_, run_pe, run_pe + run_count * vm::kEntryBytes, run_address, flags, gart);
    run_count = 0;
    return ok;
  };
  for (uint64_t pfn = first_pfn; pfn < end_pfn;) {
    const uint64_t within = pfn & mask;
    const uint64_t left_in_table = geometry_.table_entries - within;
    const uint64_t count = end_pfn - pfn < left_in_table ? end_pfn - pfn : left_in_table;
    const uint64_t table = directory_[pfn >> geometry_.block_size] & ~kNewTable;
    if (table == 0) {
      // No table (only when unmapping a range that was never mapped): nothing to clear there.
      if (!flush()) [[unlikely]] return false;
    } else {
      const uint64_t pe = table + within * vm::kEntryBytes;
      if (run_count != 0 && run_pe + run_count * vm::kEntryBytes == pe && run_address + run_count * increment == address) {
        run_count += count;
      } else {
        if (!flush()) [[unlikely]] return false;
        run_pe = pe;
        run_address = address;
        run_count = count;
      }
    }
    address += count * increment;
    pfn += count;
  }
  return flush();
}

VmStatus AmdRadeonVm::map(uint64_t va, uint64_t bytes, const VmPlacement& placement, uint32_t user_flags, bool read_only_user_pointer,
                          IAmdRadeonVmGart* gart, AmdRadeonVmUpdate& update) {
  update.clear();
  const VmStatus range = check_range(va, bytes);
  if (range != VmStatus::Ok) [[unlikely]] return range;
  const uint64_t flags = vm_entry_flags(user_flags, read_only_user_pointer, placement);
  if ((flags & pte::kSystem) != 0 && gart == nullptr) [[unlikely]] return VmStatus::NotReady;
  if ((placement.offset & (kGpuPageBytes - 1)) != 0) [[unlikely]] return VmStatus::BadRange;
  const uint64_t first_pfn = va / kGpuPageBytes;
  const uint64_t end_pfn = first_pfn + bytes / kGpuPageBytes;
  const uint64_t first_pde = first_pfn >> geometry_.block_size, last_pde = (end_pfn - 1) >> geometry_.block_size;
  const VmStatus tables = ensure_tables(first_pde, last_pde, update);
  uint64_t address = 0;
  if (placement.domain == VmDomain::Vram) address = placement.offset + vram_base_offset_;
  else if (placement.domain == VmDomain::Gtt) address = placement.offset;
  if (tables != VmStatus::Ok || !write_ptes(first_pfn, end_pfn, address, kGpuPageBytes, flags, gart, update)) [[unlikely]] {
    settle_tables(first_pde, last_pde, false);   // the new tables hold nothing yet: give them back
    update.clear();
    return VmStatus::OutOfMemory;
  }
  settle_tables(first_pde, last_pde, true);
  ++generation_;
  return VmStatus::Ok;
}

VmStatus AmdRadeonVm::unmap(uint64_t va, uint64_t bytes, AmdRadeonVmUpdate& update) {
  update.clear();
  const VmStatus range = check_range(va, bytes);
  if (range != VmStatus::Ok) [[unlikely]] return range;
  const uint64_t first_pfn = va / kGpuPageBytes;
  if (!write_ptes(first_pfn, first_pfn + bytes / kGpuPageBytes, 0, kGpuPageBytes, 0, nullptr, update)) [[unlikely]] {
    update.clear();
    return VmStatus::OutOfMemory;
  }
  ++generation_;
  return VmStatus::Ok;
}

// --- VM IDs

AmdRadeonVmIds::Grab AmdRadeonVmIds::grab(VmClient& client, RingIndex ring) {
  kernel::ScopedMutex guard(lock_);
  VmIdState& state = client.rings[static_cast<uint32_t>(ring)];
  Grab result;
  if (state.id != 0 && state.last_use.valid()) {
    const RingFence& active = active_[state.id];
    if (active.seq == state.last_use.seq && active.ring == state.last_use.ring) {
      result.id = state.id;
      return result;   // still the last user: keep it, no wait
    }
  }
  result.changed = true;
  state.flushed = false;   // a new ID always needs the flush packet
  for (uint32_t id = 1; id < vm::kContexts; ++id) {
    if (!active_[id].valid()) {
      state.id = id;
      result.id = id;
      return result;
    }
  }
  // Steal: the oldest last use on the same ring (its wait is ordered by the ring itself), else the oldest among the other rings, rings
  // taken in index order (numbers of different rings are not comparable).
  uint32_t same = 0, other = 0;
  for (uint32_t id = 1; id < vm::kContexts; ++id) {
    const RingFence& fence = active_[id];
    if (fence.ring == ring) {
      if (same == 0 || fence.seq < active_[same].seq) same = id;
    } else if (other == 0 || (fence.ring == active_[other].ring ? fence.seq < active_[other].seq : fence.ring < active_[other].ring)) {
      other = id;
    }
  }
  const uint32_t chosen = same != 0 ? same : other;
  state.id = chosen;
  result.id = chosen;
  result.wait = active_[chosen];
  return result;
}

void AmdRadeonVmIds::used(VmClient& client, RingIndex ring, const RingFence& fence) {
  kernel::ScopedMutex guard(lock_);
  VmIdState& state = client.rings[static_cast<uint32_t>(ring)];
  if (state.id == 0 || state.id >= vm::kContexts) [[unlikely]] return;
  active_[state.id] = fence;
  state.last_use = fence;
}

bool AmdRadeonVmIds::needs_flush(VmClient& client, RingIndex ring, uint64_t directory_address, uint64_t generation) {
  kernel::ScopedMutex guard(lock_);
  VmIdState& state = client.rings[static_cast<uint32_t>(ring)];
  if (state.flushed && state.flushed_directory == directory_address && state.flushed_generation == generation) return false;
  state.flushed = true;
  state.flushed_directory = directory_address;
  state.flushed_generation = generation;
  return true;
}

void AmdRadeonVmIds::forget(VmClient& client) {
  kernel::ScopedMutex guard(lock_);
  for (VmIdState& state : client.rings) state = VmIdState{};
}

void AmdRadeonVmIds::reset() {
  kernel::ScopedMutex guard(lock_);
  for (RingFence& fence : active_) fence = RingFence{};
}

RingFence AmdRadeonVmIds::active(uint32_t id) const {
  kernel::ScopedMutex guard(lock_);
  return id < vm::kContexts ? active_[id] : RingFence{};
}

}  // namespace hardware::amd_radeon
