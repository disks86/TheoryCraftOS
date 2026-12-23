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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPpgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPat.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_mem {

namespace {

constexpr uint64_t kAddressMask = 0x000FFFFFFFFFF000ull;   // bits 51:12
constexpr uint64_t kPresent = 1u << 0, kWritable = 1u << 1, kHuge = 1u << 7, kPs64 = 1u << 8, kNull = 1u << 9, kLocal = 1u << 11;
constexpr uint64_t kIps = 1u << 11;   // directory entry, gen 8 to 12.50

// The tables are device memory the CPU wrote through dma_pointer: the views below are the only access to their entries.
ArrayView<uint64_t> table64(uint64_t table, uint64_t entries) { return ByteView(driver::dma_pointer(table), entries * 8).cast<uint64_t>(); }
ArrayView<uint32_t> table32(uint64_t table, uint64_t entries) { return ByteView(driver::dma_pointer(table), entries * 4).cast<uint32_t>(); }

MemStatus from_builder(driver::PageTableBuilder::Result result) {
  switch (result) {
    case driver::PageTableBuilder::Result::Done: return MemStatus::Ok;
    case driver::PageTableBuilder::Result::OutOfMemory: return MemStatus::OutOfMemory;
    case driver::PageTableBuilder::Result::BadRange: return MemStatus::BadArgument;
    case driver::PageTableBuilder::Result::AlreadyMapped: return MemStatus::Busy;
    case driver::PageTableBuilder::Result::NotReady: return MemStatus::NotReady;
  }
  return MemStatus::Invalid;
}

}  // namespace

// ---------------------------------------------------------------- gen 6 and 7 (9.3.1)

uint64_t IntelMemAliasingPpgtt::Format::table_entry(uint64_t table, uint32_t) const {
  return (table & 0xFFFFF000u) | ((table >> 28) & 0xFF0u) | 1u;
}

uint64_t IntelMemAliasingPpgtt::Format::leaf_entry(uint64_t physical, uint64_t flags, uint32_t) const {
  GgttPage page;
  page.address = physical;
  page.cache = static_cast<CacheLevel>(flags & 3u);
  uint64_t entry = 0;
  (void)ggtt_encode(device, page, &entry);   // map() has encoded the range once already: it cannot fail here
  return entry;
}

bool IntelMemAliasingPpgtt::Format::present(uint64_t entry, uint32_t level) const {
  return (entry & 1u) != 0 && entry != empty_entry(level);
}

uint64_t IntelMemAliasingPpgtt::Format::table_address(uint64_t entry, uint32_t) const { return gen6_entry_address(static_cast<uint32_t>(entry)); }

uint64_t IntelMemAliasingPpgtt::Format::leaf_address(uint64_t entry, uint32_t) const { return ggtt_decode(device, entry).address; }

IntelMemAliasingPpgtt::IntelMemAliasingPpgtt(IntelMemGgtt& ggtt, IntelMemUncore& uncore, allocators::IAllocator& allocator)
    : ggtt_(ggtt), uncore_(uncore), allocator_(allocator), tables_(allocator, format_) {
  format_.device = uncore.device();
}

MemStatus IntelMemAliasingPpgtt::initialize() {
  const IntelMemDevice& d = uncore_.device();
  if (d.graphics_version < 600 || d.graphics_version >= 800) [[unlikely]] return MemStatus::Unsupported;
  ready_ = false;
  if (!scratch_page_.allocate(allocator_, 4096, 4096, driver::DmaZone::Below4G)) [[unlikely]] return MemStatus::OutOfMemory;
  if (!scratch_table_.allocate(allocator_, 4096, 4096, driver::DmaZone::Below4G)) [[unlikely]] return MemStatus::OutOfMemory;
  GgttPage page;
  page.address = scratch_page_.bus();
  page.cache = CacheLevel::Uncached;
  MemStatus st = ggtt_encode(d, page, &format_.scratch_pte);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  for (uint32_t& e : table32(scratch_table_.bus(), 1024)) e = static_cast<uint32_t>(format_.scratch_pte);
  scratch_table_.clean();
  format_.scratch_pde = format_.table_entry(scratch_table_.bus(), 0);
  driver::PageTableShape shape;
  shape.levels = 2;
  shape.index_bits[0] = 9;
  shape.index_bits[1] = 10;
  shape.page_shift = 12;
  shape.entry_bytes = 4;
  if (!tables_.initialize(shape, true)) [[unlikely]] return MemStatus::OutOfMemory;
  GgttPlacement placement;
  placement.alignment = 64 * 1024;
  placement.cache = CacheLevel::Uncached;
  uint64_t address = 0;
  st = ggtt_.allocate(uint64_t{kDirectoryEntries} * 4096, placement, &address);
  if (st != MemStatus::Ok) [[unlikely]] {
    tables_.shutdown();
    return st;
  }
  directory_index_ = address / 4096;
  for (uint64_t& m : mirrored_) m = ~uint64_t{0};   // force the first write
  st = sync_directory();
  if (st != MemStatus::Ok) [[unlikely]] {
    (void)ggtt_.release(address);
    tables_.shutdown();
    return st;
  }
  ready_ = true;
  return MemStatus::Ok;
}

MemStatus IntelMemAliasingPpgtt::sync_directory() {
  const ArrayView<uint32_t> root = table32(tables_.root(), kDirectoryEntries);
  bool changed = false;
  uint64_t entries[kDirectoryEntries];
  for (uint32_t i = 0; i < kDirectoryEntries; ++i) {
    entries[i] = root[i];
    changed |= entries[i] != mirrored_[i];
  }
  if (!changed) return MemStatus::Ok;
  const MemStatus st = ggtt_.bind_raw(directory_index_ * 4096, ArrayView<const uint64_t>(entries, kDirectoryEntries));
  if (st != MemStatus::Ok) [[unlikely]] return st;
  for (uint32_t i = 0; i < kDirectoryEntries; ++i) mirrored_[i] = entries[i];
  reload_ = true;
  return MemStatus::Ok;
}

MemStatus IntelMemAliasingPpgtt::enable(ArrayView<const uint32_t> engine_bases) {
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  const IntelMemDevice& d = uncore_.device();
  auto update = [&](uint32_t offset, uint32_t set, uint32_t clear) -> MemStatus {
    uint32_t value = 0;
    if (!uncore_.read32(offset, &value)) [[unlikely]] return MemStatus::NoWake;
    if (value == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    if (!uncore_.write32(offset, (value & ~clear) | set)) [[unlikely]] return MemStatus::NoWake;
    return MemStatus::Ok;
  };
  auto write = [&](uint32_t offset, uint32_t value) { return uncore_.write32(offset, value) ? MemStatus::Ok : MemStatus::NoWake; };
  constexpr uint32_t kPpgttEnable = 1u << 9;
  MemStatus st = MemStatus::Ok;
  if (d.platform == Platform::SandyBridge) {
    st = update(kGacEcoBits, (1u << 13) | (3u << 8), 0);
    if (st == MemStatus::Ok) st = update(kGabCtl, 1u << 8, 0);
    if (st == MemStatus::Ok) st = update(kGamEcochk, (1u << 10) | (3u << 3), 0);
    if (st == MemStatus::Ok) st = write(kGfxMode, (kPpgttEnable << 16) | kPpgttEnable);
  } else {
    st = update(kGacEcoBits, 3u << 8, 0);
    if (st == MemStatus::Ok) st = d.platform == Platform::Haswell ? update(kGamEcochk, 3u << 3, 0) : update(kGamEcochk, 1u << 3, 1u << 4);
    for (const uint32_t base : engine_bases) {
      if (st != MemStatus::Ok) break;
      st = write(base + kRingMode, (kPpgttEnable << 16) | kPpgttEnable);
    }
  }
  for (const uint32_t base : engine_bases) {
    if (st != MemStatus::Ok) break;
    st = write(base + kPpDirDclv, 0xFFFFFFFFu);
    if (st == MemStatus::Ok) st = write(base + kPpDirBase, directory_base());
  }
  return st;
}

MemStatus IntelMemAliasingPpgtt::map(uint64_t address, uint64_t physical, uint64_t bytes, CacheLevel cache) {
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  if (bytes == 0 || (bytes & 4095) != 0 || (physical & 4095) != 0 || physical > UINT64_MAX - bytes) [[unlikely]] return MemStatus::BadArgument;
  // Every page must be encodable in this GGTT format (address width).
  GgttPage last;
  last.address = physical + bytes - 4096;
  last.cache = cache;
  uint64_t probe = 0;
  if (ggtt_encode(uncore_.device(), last, &probe) != MemStatus::Ok) [[unlikely]] return MemStatus::BadArgument;
  const MemStatus st = from_builder(tables_.map(address, physical, bytes, static_cast<uint64_t>(cache)));
  if (st != MemStatus::Ok) [[unlikely]] return st;
  reload_ = true;
  return sync_directory();
}

MemStatus IntelMemAliasingPpgtt::unmap(uint64_t address, uint64_t bytes) {
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  if (!tables_.unmap(address, bytes)) [[unlikely]] return MemStatus::BadArgument;
  reload_ = true;
  return sync_directory();
}

// ---------------------------------------------------------------- gen 8 and later (9.3.2)

IntelMemPpgtt::IntelMemPpgtt(const IntelMemDevice& device, allocators::IAllocator& allocator)
    : device_(device), allocator_(allocator), tables_(allocator, format_) {
  format_.owner = this;
}

uint64_t IntelMemPpgtt::address_bits() const { return levels_ == 0 ? 0 : tables_.shape().address_bits(); }

uint64_t IntelMemPpgtt::leaf_bits(uint32_t level, uint32_t pat, bool read_only, bool local) const {
  const uint32_t v = device_.graphics_version;
  uint64_t bits = kPresent | (read_only && v < 1100 ? 0u : kWritable);
  bits |= uint64_t{pat & 1u} << 3;
  bits |= uint64_t{(pat >> 1) & 1u} << 4;
  bits |= uint64_t{(pat >> 2) & 1u} << (level == 0 ? 7 : 12);
  if (v >= 1270) bits |= uint64_t{(pat >> 3) & 1u} << 62;
  if (v >= 2000) bits |= uint64_t{(pat >> 4) & 1u} << 61;
  if (level != 0) bits |= kHuge;
  if (local) bits |= kLocal;
  return bits;
}

uint64_t IntelMemPpgtt::directory_bits() const {
  const uint32_t pat = IntelMemPat::directory_index(device_);
  return kPresent | kWritable | (uint64_t{pat & 1u} << 3) | (uint64_t{(pat >> 1) & 1u} << 4);
}

uint64_t IntelMemPpgtt::Format::table_entry(uint64_t table, uint32_t) const { return (table & kAddressMask) | owner->directory_bits(); }

uint64_t IntelMemPpgtt::Format::leaf_entry(uint64_t physical, uint64_t flags, uint32_t level) const {
  const uint32_t doc = owner->doc_level(level);
  if (flags & kFlagNull) return kPresent | kWritable | kNull;
  uint64_t entry = (physical & kAddressMask) | owner->leaf_bits(doc, static_cast<uint32_t>(flags & kFlagPat), (flags & kFlagReadOnly) != 0, (flags & kFlagLocal) != 0);
  if ((flags & kFlagPs64) && doc == 0) entry |= kPs64;
  return entry;
}

bool IntelMemPpgtt::Format::present(uint64_t entry, uint32_t level) const { return (entry & kPresent) != 0 && entry != empty[level]; }

bool IntelMemPpgtt::Format::is_block(uint64_t entry, uint32_t level) const { return owner->doc_level(level) != 0 && (entry & kHuge) != 0; }

uint64_t IntelMemPpgtt::Format::table_address(uint64_t entry, uint32_t) const { return entry & kAddressMask; }

uint64_t IntelMemPpgtt::Format::leaf_address(uint64_t entry, uint32_t level) const {
  const uint32_t doc = owner->doc_level(level);
  return entry & kAddressMask & ~((uint64_t{1} << (12 + 9 * doc)) - 1);
}

MemStatus IntelMemPpgtt::initialize(const PpgttOptions& options) {
  if (device_.graphics_version < 800) [[unlikely]] return MemStatus::Unsupported;
  ready_ = false;
  tables_.shutdown();
  for (driver::DmaBuffer& b : scratch_) b.release();
  PpgttKind kind = ppgtt_kind(device_);
  if (options.legacy_32bit && device_.graphics_version < 1000) kind = PpgttKind::Full3;
  levels_ = kind == PpgttKind::Full3 ? 3 : kind == PpgttKind::Full5 ? 5 : 4;
  scratch_kind_ = options.scratch;
  const driver::DmaZone zone = options.tables_below_4g ? driver::DmaZone::Below4G : driver::DmaZone::Anywhere;
  // The scratch structure, bottom up: the page (or a null entry), then one table per directory level whose entries all point one level down.
  uint64_t below = 0;   // the entry every slot of the next table holds
  if (scratch_kind_ == ScratchKind::Page) {
    if (!scratch_[0].allocate(allocator_, 4096, 4096, zone)) [[unlikely]] return MemStatus::OutOfMemory;
    below = (scratch_[0].bus() & kAddressMask) | leaf_bits(0, IntelMemPat::index_for(device_, CacheLevel::Uncached), false, false);
  } else if (scratch_kind_ == ScratchKind::Null) {
    below = kPresent | kWritable | kNull;
  }
  uint64_t empty_by_doc[driver::PageTableShape::kMaxLevels] = {};
  empty_by_doc[0] = below;
  for (uint32_t doc = 1; doc < levels_; ++doc) {
    if (scratch_kind_ == ScratchKind::None) break;
    driver::DmaBuffer& table = scratch_[doc];
    if (!table.allocate(allocator_, 4096, 4096, zone)) [[unlikely]] {
      for (driver::DmaBuffer& b : scratch_) b.release();
      return MemStatus::OutOfMemory;
    }
    for (uint64_t& e : table64(table.bus(), 512)) e = empty_by_doc[doc - 1];
    table.clean();
    empty_by_doc[doc] = (table.bus() & kAddressMask) | directory_bits();
  }
  for (uint32_t bl = 0; bl < levels_; ++bl) format_.empty[bl] = empty_by_doc[levels_ - 1 - bl];
  driver::PageTableShape shape;
  shape.levels = static_cast<uint8_t>(levels_);
  for (uint32_t bl = 0; bl < levels_; ++bl) shape.index_bits[bl] = 9;
  if (kind == PpgttKind::Full3) shape.index_bits[0] = 2;   // four PDP entries: a 32-bit space
  shape.page_shift = 12;
  shape.entry_bytes = 8;
  if (!tables_.initialize(shape, options.tables_below_4g)) [[unlikely]] {
    for (driver::DmaBuffer& b : scratch_) b.release();
    return MemStatus::OutOfMemory;
  }
  if (kind == PpgttKind::Full3) {
    // The four directories are loaded into PDP0..3 from the context image, so all four exist from the start: map one page in each and take
    // it out again (the builder keeps emptied tables).
    for (uint64_t i = 0; i < 4; ++i) {
      const driver::PageTableBuilder::Result r = tables_.map(i << 30, 0, 4096, 0);
      if (r != driver::PageTableBuilder::Result::Done || !tables_.unmap(i << 30, 4096)) [[unlikely]] {
        tables_.shutdown();
        for (driver::DmaBuffer& b : scratch_) b.release();
        return r == driver::PageTableBuilder::Result::OutOfMemory ? MemStatus::OutOfMemory : MemStatus::Invalid;
      }
    }
  }
  ready_ = true;
  return MemStatus::Ok;
}

bool IntelMemPpgtt::pdp(uint32_t index, uint64_t* address) const {
  if (!ready_ || levels_ != 3 || index > 3) return false;
  const uint64_t entry = table64(tables_.root(), 4)[index];
  if (!format_.present(entry, 0)) return false;
  *address = entry & kAddressMask;
  return true;
}

MemStatus IntelMemPpgtt::map(uint64_t address, uint64_t physical, uint64_t bytes, const PpgttMapping& m, PageSize size) {
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  const uint32_t v = device_.graphics_version;
  uint32_t doc = 0;
  uint64_t align = 4096;
  switch (size) {
    case PageSize::Size4K: break;
    case PageSize::Size64K: align = 64 * 1024; break;
    case PageSize::Size2M: doc = 1; align = 2ull << 20; break;
    case PageSize::Size1G:
      if (v < 1200 || levels_ < 4) [[unlikely]] return MemStatus::Unsupported;
      doc = 2;
      align = 1ull << 30;
      break;
  }
  if (bytes == 0 || ((address | physical | bytes) & (align - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (physical > (uint64_t{1} << 52) || bytes > (uint64_t{1} << 52) - physical) [[unlikely]] return MemStatus::BadArgument;
  if (m.read_only && v >= 1100) [[unlikely]] return MemStatus::BadArgument;
  if (m.local && !platform_info(device_.platform).discrete) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t pat = m.pat_index < 0 ? IntelMemPat::index_for(device_, m.cache) : static_cast<uint32_t>(m.pat_index);
  const uint32_t pat_limit = v >= 2000 ? 31 : v >= 1270 ? 15 : 7;
  if (pat > pat_limit) [[unlikely]] return MemStatus::BadArgument;
  uint64_t flags = pat | (m.read_only ? kFlagReadOnly : 0) | (m.local ? kFlagLocal : 0);
  const bool ps64 = size == PageSize::Size64K && v >= 1255;
  if (ps64) flags |= kFlagPs64;
  const MemStatus st = from_builder(tables_.map(address, physical, bytes, flags, levels_ - 1 - doc));
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (size == PageSize::Size64K && !ps64) {
    // Before 12.55: IPS in every directory entry whose whole 2 MiB is now backed by 64 KiB blocks.
    const uint64_t first = address & ~((2ull << 20) - 1);
    for (uint64_t at = first; at < address + bytes; at += 2ull << 20) set_ips_if_complete(at);
  }
  return MemStatus::Ok;
}

MemStatus IntelMemPpgtt::map_null(uint64_t address, uint64_t bytes) {
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  if (device_.graphics_version < 1200) [[unlikely]] return MemStatus::Unsupported;
  if (bytes == 0 || ((address | bytes) & 4095) != 0) [[unlikely]] return MemStatus::BadArgument;
  return from_builder(tables_.map(address, 0, bytes, kFlagNull));
}

MemStatus IntelMemPpgtt::unmap(uint64_t address, uint64_t bytes) {
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  if (bytes == 0 || ((address | bytes) & 4095) != 0) [[unlikely]] return MemStatus::BadArgument;
  clear_ips(address, bytes);
  if (!tables_.unmap(address, bytes)) [[unlikely]] return MemStatus::BadArgument;
  return MemStatus::Ok;
}

ArrayView<uint64_t> IntelMemPpgtt::pde_slot(uint64_t address) const {
  if (!ready_ || levels_ < 2) return {};
  const driver::PageTableShape& shape = tables_.shape();
  uint64_t table = tables_.root();
  const uint32_t target = levels_ - 2;   // the builder level of the page directory
  for (uint32_t bl = 0;; ++bl) {
    const uint64_t entries = uint64_t{1} << shape.index_bits[bl];
    const uint64_t index = (address >> shape.span_shift(bl)) & (entries - 1);
    const ArrayView<uint64_t> view = table64(table, entries);
    if (bl == target) return view.subview(index, 1);
    const uint64_t entry = view[index];
    if (!format_.present(entry, bl) || format_.is_block(entry, bl)) return {};
    table = entry & kAddressMask;
  }
}

bool IntelMemPpgtt::ips(uint64_t address) const {
  const ArrayView<uint64_t> slot = pde_slot(address);
  return !slot.empty() && (slot[0] & kHuge) == 0 && (slot[0] & kIps) != 0;
}

void IntelMemPpgtt::set_ips_if_complete(uint64_t address_2m) {
  const ArrayView<uint64_t> slot = pde_slot(address_2m);
  if (slot.empty()) return;
  const uint64_t pde = slot[0];
  const uint32_t pd_level = levels_ - 2;
  if (!format_.present(pde, pd_level) || format_.is_block(pde, pd_level)) return;
  const ArrayView<uint64_t> pt = table64(pde & kAddressMask, 512);
  for (uint32_t block = 0; block < 32; ++block) {
    const uint64_t head = pt[block * 16];
    if (!format_.present(head, levels_ - 1) || (head & kNull) != 0 || (head & kAddressMask & 0xFFFF) != 0) return;
    for (uint32_t k = 1; k < 16; ++k) {
      if (pt[block * 16 + k] != head + uint64_t{k} * 4096) return;   // same bits, the next 4 KiB of the block
    }
  }
  slot[0] = pde | kIps;
  driver::dma_clean(ByteView(driver::dma_pointer(driver::dma_bus_address(slot.data())), 8));
}

void IntelMemPpgtt::clear_ips(uint64_t address, uint64_t bytes) {
  if (device_.graphics_version >= 1255) return;
  const uint64_t first = address & ~((2ull << 20) - 1);
  for (uint64_t at = first; at < address + bytes && at >= first; at += 2ull << 20) {
    const ArrayView<uint64_t> slot = pde_slot(at);
    if (slot.empty() || (slot[0] & kHuge) != 0 || (slot[0] & kIps) == 0) continue;
    slot[0] &= ~kIps;
    driver::dma_clean(ByteView(driver::dma_pointer(driver::dma_bus_address(slot.data())), 8));
  }
}

}  // namespace hardware::intel_mem
