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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xVramTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xSdmaPackets.hpp"

namespace hardware::amd_navi4x {
namespace {

constexpr amd_core::GmcGeneration kGeneration = amd_core::GmcGeneration::kGc12_0;
constexpr uint64_t kPhysicalLimit = 0x0000FFFFFFFFFFFFull;   // 9.2: page addresses are bits 47:12
constexpr uint64_t kVaBytes = 1ull << 48;
constexpr uint64_t kLeafSpan = uint64_t{kVramTableEntries} * kGpuPageBytes;   // what one leaf table maps: 2 MiB
constexpr uint32_t kLeafLevel = kVramTableLevels - 1;

constexpr uint64_t page_round_up(uint64_t value) { return (value + kGpuPageBytes - 1) & ~(kGpuPageBytes - 1); }

// The pages of [address, end) that fall into the leaf table holding `address`.
constexpr uint64_t pages_in_slice(uint64_t address, uint64_t end) {
  const uint64_t slice_end = (address | (kLeafSpan - 1)) + 1;
  return ((slice_end < end ? slice_end : end) - address) / kGpuPageBytes;
}

}  // namespace

// --- the SDMA writer --------------------------------------------------------------------------------------------------------------------

uint32_t AmdNavi4xSdmaTableWriter::write_entries_per_packet() const {
  const uint32_t limit = ring_.max_fenced_dwords();
  const uint32_t by_ring = limit > sdma7::kWriteHeaderDwords ? (limit - sdma7::kWriteHeaderDwords) / 2 : 0;
  const uint32_t by_packet = sdma7::kMaxWriteDwords / 2;
  return by_ring < by_packet ? by_ring : by_packet;
}

bool AmdNavi4xSdmaTableWriter::send() {
  if (batch_.count() == 0) return true;
  const SdmaStatus status = ring_.submit_fenced(batch_.view());
  batch_.clear();
  ++submissions_;
  if (status != SdmaStatus::kOk) [[unlikely]] {
    failure_ = status;
    return false;
  }
  return true;
}

bool AmdNavi4xSdmaTableWriter::reserve(uint32_t dwords) {
  if (failure_ != SdmaStatus::kOk) [[unlikely]] return false;
  const uint64_t limit = ring_.max_fenced_dwords();
  if (dwords > limit) [[unlikely]] {
    failure_ = SdmaStatus::kBadConfig;
    return false;
  }
  if (batch_.count() + dwords > limit && !send()) [[unlikely]] return false;
  // The batch never holds more than the ring takes at once: room for that is allocated on first use and kept, so a later update
  // allocates no system memory for its packets.
  if (!batch_.reserve(limit)) [[unlikely]] {
    failure_ = SdmaStatus::kNoMemory;
    return false;
  }
  return true;
}

bool AmdNavi4xSdmaTableWriter::clear(uint64_t mc, uint64_t bytes) {
  if (bytes == 0 || ((mc | bytes) & 7) != 0) [[unlikely]] {
    failure_ = failure_ == SdmaStatus::kOk ? SdmaStatus::kBadConfig : failure_;
    return false;
  }
  uint64_t done = 0;
  while (done < bytes) {
    const uint64_t left = bytes - done;
    const uint64_t chunk = left < sdma7::kMaxFillBytes ? left : sdma7::kMaxFillBytes;
    if (!reserve(sdma7::kFillDwords)) [[unlikely]] return false;
    uint32_t packet[sdma7::kFillDwords];
    if (!sdma7::encode_fill(ArrayView<uint32_t>(packet, sdma7::kFillDwords), mc + done, 0, chunk) ||
        !batch_.append(ArrayView<const uint32_t>(packet, sdma7::kFillDwords))) [[unlikely]] {
      failure_ = SdmaStatus::kBadConfig;
      return false;
    }
    ++packets_;
    done += chunk;
  }
  return true;
}

bool AmdNavi4xSdmaTableWriter::write(uint64_t mc, ArrayView<const uint64_t> entries) {
  const uint32_t per_packet = write_entries_per_packet();
  if (entries.size() == 0 || (mc & 7) != 0 || per_packet == 0) [[unlikely]] {
    failure_ = failure_ == SdmaStatus::kOk ? SdmaStatus::kBadConfig : failure_;
    return false;
  }
  uint64_t done = 0;
  while (done < entries.size()) {
    const uint64_t left = entries.size() - done;
    const uint32_t count = static_cast<uint32_t>(left < per_packet ? left : per_packet);
    const uint32_t dwords = sdma7::kWriteHeaderDwords + count * 2;
    if (!reserve(dwords)) [[unlikely]] return false;
    // The packet is formed in place at the end of the batch (no 8 KiB of stack): the entries go into its data dwords first, and the
    // encoder then writes the header and copies each data dword onto itself.
    const uint64_t at = batch_.count();
    if (!batch_.resize(at + dwords)) [[unlikely]] {   // within the reserved room: not expected
      failure_ = SdmaStatus::kNoMemory;
      return false;
    }
    ArrayView<uint32_t> out = batch_.view().subview(at, dwords);
    uint64_t word = sdma7::kWriteHeaderDwords;
    for (const uint64_t entry : entries.subview(done, count)) {
      out[word++] = static_cast<uint32_t>(entry);
      out[word++] = static_cast<uint32_t>(entry >> 32);
    }
    const ArrayView<const uint32_t> data = out.subview(sdma7::kWriteHeaderDwords, uint64_t{count} * 2);
    if (!sdma7::encode_write(out, mc + done * 8, data)) [[unlikely]] {
      (void)batch_.resize(at);
      failure_ = SdmaStatus::kBadConfig;
      return false;
    }
    ++packets_;
    done += count;
  }
  return true;
}

bool AmdNavi4xSdmaTableWriter::generate(uint64_t mc, uint64_t first, uint32_t increment, uint64_t flags, uint64_t count) {
  if (count == 0 || (mc & 7) != 0) [[unlikely]] {
    failure_ = failure_ == SdmaStatus::kOk ? SdmaStatus::kBadConfig : failure_;
    return false;
  }
  uint64_t done = 0;
  while (done < count) {
    const uint64_t left = count - done;
    const uint32_t chunk = static_cast<uint32_t>(left < sdma7::kMaxPteGenEntries ? left : sdma7::kMaxPteGenEntries);
    if (!reserve(sdma7::kPteGenDwords)) [[unlikely]] return false;
    uint32_t packet[sdma7::kPteGenDwords];
    if (!sdma7::encode_pte_gen(ArrayView<uint32_t>(packet, sdma7::kPteGenDwords), mc + done * 8, flags, first + done * increment,
                               increment, chunk) ||
        !batch_.append(ArrayView<const uint32_t>(packet, sdma7::kPteGenDwords))) [[unlikely]] {
      failure_ = SdmaStatus::kBadConfig;
      return false;
    }
    ++packets_;
    done += chunk;
  }
  return true;
}

SdmaStatus AmdNavi4xSdmaTableWriter::finish() {
  if (failure_ == SdmaStatus::kOk) (void)send();
  batch_.clear();
  const SdmaStatus status = failure_;
  failure_ = SdmaStatus::kOk;
  return status;
}

// --- the address space ------------------------------------------------------------------------------------------------------------------

uint64_t AmdNavi4xVramAddressSpace::root() const { return root_ ? physical_of(*root_) : 0; }
uint64_t AmdNavi4xVramAddressSpace::root_mc() const { return root_ ? mc_of(*root_) : 0; }

AmdNavi4xVramAddressSpace::Table* AmdNavi4xVramAddressSpace::new_table(uint32_t level) {
  const Optional<uint64_t> offset = vram_.allocate(kVramTableBytes, kVramTableBytes);
  if (!offset.has_value()) [[unlikely]] return nullptr;
  Table* table = tables_.emplace();
  if (!table) [[unlikely]] {
    (void)vram_.release(offset.value());
    return nullptr;
  }
  table->vram_offset = offset.value();
  table->level = level;
  // A failed clear is reported by the writer's finish(); the table is kept, consistent in the CPU copy.
  (void)writer_.clear(mc_of(*table), kVramTableBytes);
  return table;
}

void AmdNavi4xVramAddressSpace::free_table(Table* table) {
  (void)vram_.release(table->vram_offset);
  (void)tables_.erase(table);
}

void AmdNavi4xVramAddressSpace::set_entry(Table& table, uint64_t index, uint64_t value) {
  const uint64_t old = table.entries[index];
  table.used += uint32_t{value != 0} - uint32_t{old != 0};
  table.entries[index] = value;
}

MemoryStatus AmdNavi4xVramAddressSpace::initialize() {
  if (root_) [[unlikely]] return MemoryStatus::kNotReady;
  const amd_core::ReservedVa reserved = amd_core::reserved_va(48);
  const uint64_t start = reserved.null_start + reserved.null_bytes;
  const bool va_ok = va_.reset(start, amd_core::va_hole_start(48) - start) && va_.reserve(reserved.trap_start, reserved.trap_bytes) &&
                     va_.reserve(reserved.seq64_start, reserved.seq64_bytes) && va_.reserve(reserved.csa_start, reserved.csa_bytes);
  if (!va_ok) [[unlikely]] return MemoryStatus::kOutOfMemory;
  Table* root = new_table(0);
  if (!root) [[unlikely]] {
    (void)writer_.finish();
    return MemoryStatus::kOutOfMemory;
  }
  if (writer_.finish() != SdmaStatus::kOk) [[unlikely]] {
    free_table(root);
    return MemoryStatus::kEngine;
  }
  root_ = root;
  stale_ = false;
  return MemoryStatus::kOk;
}

void AmdNavi4xVramAddressSpace::shutdown() {
  bound_ = false;
  root_ = nullptr;
  for (Table& table : tables_) (void)vram_.release(table.vram_offset);
  tables_.clear();
  stale_ = false;
}

Optional<uint64_t> AmdNavi4xVramAddressSpace::allocate(uint64_t bytes, uint64_t alignment) {
  if (!root_ || bytes == 0 || bytes > ~uint64_t{0} - (kGpuPageBytes - 1)) [[unlikely]] return {};
  return va_.allocate(page_round_up(bytes), alignment < kGpuPageBytes ? kGpuPageBytes : alignment);
}

bool AmdNavi4xVramAddressSpace::release(uint64_t address) {
  uint64_t bytes = 0;
  return va_.release(address, &bytes);
}

bool AmdNavi4xVramAddressSpace::range(uint64_t address, uint64_t bytes, uint64_t* folded) const {
  const Optional<uint64_t> first = amd_core::va_fold(address, 48);
  if (!first.has_value() || bytes == 0 || ((first.value() | bytes) & (kGpuPageBytes - 1)) != 0 || bytes > kVaBytes - first.value())
      [[unlikely]] {
    return false;
  }
  const Optional<uint64_t> last = amd_core::va_fold(address + (bytes - 1), 48);
  if (!last.has_value() || last.value() != first.value() + (bytes - 1)) [[unlikely]] return false;
  *folded = first.value();
  return true;
}

AmdNavi4xVramAddressSpace::Table* AmdNavi4xVramAddressSpace::walk(uint64_t address, bool create, bool* out_of_memory) {
  Table* table = root_;
  for (uint32_t level = 0; level < kLeafLevel; ++level) {
    const uint64_t index = index_of(address, level);
    Table* child = table->children[index];
    if (!child) {
      if (!create) return nullptr;
      child = new_table(level + 1);
      if (!child) [[unlikely]] {
        *out_of_memory = true;
        return nullptr;
      }
      table->children[index] = child;
      // 9.2: a directory entry to a table in video memory holds its physical address.
      const uint64_t entry = (physical_of(*child) & AmdNavi4xPageFormat::kDirectoryAddressMask) | amd_core::pte::kValid;
      set_entry(*table, index, entry);
      (void)writer_.write(mc_of(*table) + index * 8, ArrayView<const uint64_t>(&table->entries[index], 1));
    }
    table = child;
  }
  return table;
}

const AmdNavi4xVramAddressSpace::Table* AmdNavi4xVramAddressSpace::find_leaf(uint64_t address) const {
  const Table* table = root_;
  for (uint32_t level = 0; table && level < kLeafLevel; ++level) table = table->children[index_of(address, level)];
  return table;
}

MemoryStatus AmdNavi4xVramAddressSpace::flush_if_bound() {
  if (!bound_) return MemoryStatus::kOk;
  const HubStatus status = tlb_.flush(hub_, vmid_);
  return status == HubStatus::kOk || status == HubStatus::kPoweredOff ? MemoryStatus::kOk : MemoryStatus::kFlush;
}

MemoryStatus AmdNavi4xVramAddressSpace::repair_if_stale() {
  if (!stale_) return MemoryStatus::kOk;
  return rewrite();
}

MemoryStatus AmdNavi4xVramAddressSpace::map(uint64_t address, uint64_t physical, uint64_t bytes, const amd_core::MappingFlags& request,
                                            const amd_core::BufferKind& buffer) {
  if (!root_) [[unlikely]] return MemoryStatus::kNotReady;
  uint64_t start = 0;
  if (!range(address, bytes, &start) || (physical & (kGpuPageBytes - 1)) != 0 || physical > kPhysicalLimit ||
      bytes - 1 > kPhysicalLimit - physical) [[unlikely]] {
    return MemoryStatus::kBadRange;
  }
  uint64_t flags = 0;
  if (amd_core::user_pte_flags(kGeneration, IpVersion{12, 0, 0}, request, buffer, amd_core::Gc12_1Policy{}, &flags) !=
      amd_core::PteError::kNone) [[unlikely]] {
    return MemoryStatus::kBadRange;
  }
  const MemoryStatus repaired = repair_if_stale();
  if (repaired != MemoryStatus::kOk) [[unlikely]] return repaired;
  const uint64_t end = start + bytes;
  // Nothing of the range may be mapped already.
  for (uint64_t at = start; at < end;) {
    const uint64_t pages = pages_in_slice(at, end);
    if (const Table* leaf = find_leaf(at)) {
      const uint64_t first = index_of(at, kLeafLevel);
      for (uint64_t i = 0; i < pages; ++i) {
        if (leaf->entries[first + i] != 0) [[unlikely]] return MemoryStatus::kBadRange;
      }
    }
    at += pages * kGpuPageBytes;
  }
  // The tables on the way first, so that running out of memory leaves nothing of this call mapped (the empty tables made stay, written).
  for (uint64_t at = start; at < end;) {
    bool out_of_memory = false;
    if (!walk(at, true, &out_of_memory) && out_of_memory) [[unlikely]] {
      if (writer_.finish() != SdmaStatus::kOk) [[unlikely]] stale_ = true;
      return MemoryStatus::kOutOfMemory;
    }
    at += pages_in_slice(at, end) * kGpuPageBytes;
  }
  // The leaves: one PTEPDE GEN per leaf table, the address part counting up by a page.
  const uint64_t leaf_flags = (flags & ~AmdNavi4xPageFormat::kAddressMask) | amd_core::pte::kIsPteGc12;
  for (uint64_t at = start; at < end;) {
    const uint64_t pages = pages_in_slice(at, end);
    bool unused = false;
    Table* leaf = walk(at, false, &unused);
    if (!leaf) [[unlikely]] {   // made by the pass above; only a broken CPU copy gets here
      stale_ = true;
      (void)writer_.finish();
      return MemoryStatus::kNotReady;
    }
    const uint64_t first = index_of(at, kLeafLevel);
    const uint64_t page_physical = physical + (at - start);
    for (uint64_t i = 0; i < pages; ++i) set_entry(*leaf, first + i, (page_physical + i * kGpuPageBytes) | leaf_flags);
    (void)writer_.generate(mc_of(*leaf) + first * 8, page_physical, static_cast<uint32_t>(kGpuPageBytes), leaf_flags, pages);
    at += pages * kGpuPageBytes;
  }
  if (writer_.finish() != SdmaStatus::kOk) [[unlikely]] {
    // Not mapped after all: the CPU copy loses this call's entries, and the next change rewrites every table.
    for (uint64_t at = start; at < end;) {
      const uint64_t pages = pages_in_slice(at, end);
      bool unused = false;
      Table* leaf = walk(at, false, &unused);
      const uint64_t first = index_of(at, kLeafLevel);
      for (uint64_t i = 0; leaf && i < pages; ++i) set_entry(*leaf, first + i, 0);
      at += pages * kGpuPageBytes;
    }
    stale_ = true;
    return MemoryStatus::kEngine;
  }
  return flush_if_bound();
}

MemoryStatus AmdNavi4xVramAddressSpace::unmap(uint64_t address, uint64_t bytes) {
  if (!root_) [[unlikely]] return MemoryStatus::kNotReady;
  uint64_t start = 0;
  if (!range(address, bytes, &start)) [[unlikely]] return MemoryStatus::kBadRange;
  const MemoryStatus repaired = repair_if_stale();
  if (repaired != MemoryStatus::kOk) [[unlikely]] return repaired;
  const uint64_t end = start + bytes;
  bool changed = false;
  for (uint64_t at = start; at < end;) {
    const uint64_t pages = pages_in_slice(at, end);
    bool unused = false;
    if (Table* leaf = walk(at, false, &unused)) {
      const uint64_t first = index_of(at, kLeafLevel);
      // Runs of mapped entries are cleared; entries already empty are passed over.
      for (uint64_t i = 0; i < pages;) {
        if (leaf->entries[first + i] == 0) {
          ++i;
          continue;
        }
        uint64_t run = 0;
        while (i + run < pages && leaf->entries[first + i + run] != 0) {
          set_entry(*leaf, first + i + run, 0);
          ++run;
        }
        (void)writer_.clear(mc_of(*leaf) + (first + i) * 8, run * 8);
        changed = true;
        i += run;
      }
    }
    at += pages * kGpuPageBytes;
  }
  if (!changed) return MemoryStatus::kOk;
  if (writer_.finish() != SdmaStatus::kOk) [[unlikely]] {
    stale_ = true;   // the CPU copy says unmapped; rewrite() makes video memory agree
    return MemoryStatus::kEngine;
  }
  return flush_if_bound();
}

Optional<uint64_t> AmdNavi4xVramAddressSpace::translate(uint64_t address) const {
  uint64_t entry = 0;
  if (!entry_for(address, &entry) || (entry & amd_core::pte::kValid) == 0) return {};
  return (entry & AmdNavi4xPageFormat::kAddressMask) | (amd_core::va_fold(address, 48).value() & (kGpuPageBytes - 1));
}

bool AmdNavi4xVramAddressSpace::entry_for(uint64_t address, uint64_t* entry) const {
  const Optional<uint64_t> folded = amd_core::va_fold(address, 48);
  if (!root_ || !folded.has_value()) [[unlikely]] return false;
  const Table* leaf = find_leaf(folded.value());
  if (!leaf) return false;
  *entry = leaf->entries[index_of(folded.value(), kLeafLevel)];
  return true;
}

bool AmdNavi4xVramAddressSpace::leaf_table(uint64_t address, uint64_t* mc) const {
  const Optional<uint64_t> folded = amd_core::va_fold(address, 48);
  if (!root_ || !folded.has_value()) [[unlikely]] return false;
  const Table* leaf = find_leaf(folded.value());
  if (!leaf) return false;
  *mc = mc_of(*leaf);
  return true;
}

bool AmdNavi4xVramAddressSpace::emit_table(const Table& table) {
  const uint64_t mc = mc_of(table);
  for (uint64_t i = 0; i < kVramTableEntries;) {
    const uint64_t entry = table.entries[i];
    if (entry == 0) {
      ++i;
      continue;
    }
    uint64_t run = 1;
    if (table.level == kLeafLevel) {
      // A run of leaves whose addresses count up by a page with the same flags: one PTEPDE GEN.
      while (i + run < kVramTableEntries && table.entries[i + run] == entry + run * kGpuPageBytes) ++run;
      if (run > 1) {
        if (!writer_.generate(mc + i * 8, entry & AmdNavi4xPageFormat::kAddressMask, static_cast<uint32_t>(kGpuPageBytes),
                              entry & ~AmdNavi4xPageFormat::kAddressMask, run)) [[unlikely]] {
          return false;
        }
        i += run;
        continue;
      }
    }
    while (i + run < kVramTableEntries && table.entries[i + run] != 0) ++run;
    if (!writer_.write(mc + i * 8, ArrayView<const uint64_t>(&table.entries[i], run))) [[unlikely]] return false;
    i += run;
  }
  return true;
}

MemoryStatus AmdNavi4xVramAddressSpace::rewrite() {
  if (!root_) [[unlikely]] return MemoryStatus::kNotReady;
  bool queued = true;
  for (const Table& table : tables_) {
    queued = queued && writer_.clear(mc_of(table), kVramTableBytes) && emit_table(table);
    if (!queued) [[unlikely]] break;
  }
  if (writer_.finish() != SdmaStatus::kOk || !queued) [[unlikely]] {
    stale_ = true;
    return MemoryStatus::kEngine;
  }
  stale_ = false;
  return flush_if_bound();
}

HubStatus AmdNavi4xVramAddressSpace::bind(Hub hub, uint32_t vmid) {
  if (!root_) [[unlikely]] return HubStatus::kBadConfig;
  if (vmid == 0 || vmid >= kHubVmids) [[unlikely]] return HubStatus::kBadVmid;   // VMID 0 is the kernel's GART context
  const HubStatus status = tlb_.bind(hub, vmid, root());
  if (status != HubStatus::kOk && status != HubStatus::kPoweredOff) [[unlikely]] return status;
  hub_ = hub;
  vmid_ = vmid;
  bound_ = true;
  return status;
}

}  // namespace hardware::amd_navi4x
