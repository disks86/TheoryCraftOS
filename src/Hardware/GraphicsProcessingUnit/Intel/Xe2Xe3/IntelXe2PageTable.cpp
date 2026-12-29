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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2PageTable.hpp"

namespace hardware::intel_xe2 {

namespace {

constexpr uint64_t span_of(uint32_t level) { return uint64_t{1} << pt_shift(level); }
constexpr uint64_t align_down(uint64_t value, uint64_t alignment) { return value & ~(alignment - 1); }
constexpr bool aligned(uint64_t value, uint64_t alignment) { return (value & (alignment - 1)) == 0; }
constexpr uint64_t min64(uint64_t a, uint64_t b) { return a < b ? a : b; }
constexpr uint64_t max64(uint64_t a, uint64_t b) { return a > b ? a : b; }

// A table is a 4 KiB-aligned DmaBuffer owned by its node (or one of the scratch buffers): entry i is the 8-byte-aligned word at offset
// 8i and lives as long as that buffer. It is read and written as one 64-bit access, so the walker never sees half of an entry.
uint64_t* entry_slot(const driver::DmaBuffer& table, uint32_t index) {
  return reinterpret_cast<uint64_t*>(table.view().subview(uint64_t{index} * 8, 8).data());
}

constexpr uint64_t pat_bits(uint32_t pat, bool huge) {
  return (uint64_t{pat & 1u} << 3) | (uint64_t{(pat >> 1) & 1u} << 4) | (uint64_t{(pat >> 2) & 1u} << (huge ? 12 : 7)) |
         (uint64_t{(pat >> 3) & 1u} << 62) | (uint64_t{(pat >> 4) & 1u} << 61);
}

}  // namespace

const char* pt_status_name(PtStatus status) {
  switch (status) {
    case PtStatus::Ok: return "ok";
    case PtStatus::NotReady: return "not initialised";
    case PtStatus::BadRange: return "bad range";
    case PtStatus::BadAlignment: return "bad alignment";
    case PtStatus::AlreadyMapped: return "already mapped";
    case PtStatus::WouldSplit: return "would split a page";
    case PtStatus::OutOfMemory: return "out of memory";
  }
  return "unknown";
}

uint64_t pte_leaf(uint64_t address, uint32_t level, const Xe2PteFlags& flags) {
  const bool huge = level != 0;
  uint64_t entry = pte::kPresent | (address & pte::kAddressMask & ~(span_of(level) - 1)) | pat_bits(flags.pat_index, huge);
  entry |= flags.writable ? pte::kWritable : 0u;
  entry |= flags.device_memory ? pte::kDevice : 0u;
  entry |= flags.atomic ? pte::kAtomic : 0u;
  entry |= huge ? pte::kHuge : 0u;
  return entry;
}

uint64_t pte_table(uint64_t table_address, uint8_t pat_index, bool compact) {
  return pte::kPresent | pte::kWritable | (table_address & pte::kAddressMask) | (uint64_t{pat_index & 1u} << 3) |
         (uint64_t{(pat_index >> 1) & 1u} << 4) | (compact ? pte::kCompactTable : 0u);
}

uint64_t pte_null(uint32_t level, uint8_t pat_index) {
  const bool huge = level != 0;
  return pte::kPresent | pte::kWritable | pte::kNull | pat_bits(pat_index, huge) | (huge ? pte::kHuge : 0u);
}

uint8_t pte_pat_index(uint64_t leaf, uint32_t level) {
  const uint32_t bit2 = level == 0 ? 7 : 12;
  return static_cast<uint8_t>(((leaf >> 3) & 1u) | (((leaf >> 4) & 1u) << 1) | (((leaf >> bit2) & 1u) << 2) |
                              (((leaf >> 62) & 1u) << 3) | (((leaf >> 61) & 1u) << 4));
}

uint64_t pte_address(uint64_t leaf, uint32_t level) { return leaf & pte::kAddressMask & ~(span_of(level) - 1); }

void IntelXe2PageTable::Node::set_live(uint32_t i) {
  if (!is_live(i)) {
    live[i / 64] |= uint64_t{1} << (i % 64);
    ++live_count;
  }
}

void IntelXe2PageTable::Node::clear_live(uint32_t i) {
  if (is_live(i)) {
    live[i / 64] &= ~(uint64_t{1} << (i % 64));
    --live_count;
  }
}

uint64_t IntelXe2PageTable::load(const Node& node, uint32_t index) {
  return __atomic_load_n(entry_slot(node.table, index), __ATOMIC_RELAXED);
}

void IntelXe2PageTable::store(Node& node, uint32_t index, uint64_t value) const {
  __atomic_store_n(entry_slot(node.table, index), value, __ATOMIC_RELAXED);
}

void IntelXe2PageTable::clean(const Node& node, uint32_t first, uint32_t last) const {
  if (options_.coherent_walker || last < first) return;
  driver::dma_clean(node.table.view().subview(uint64_t{first} * 8, uint64_t{last - first + 1} * 8));
}

IntelXe2PageTable::Node* IntelXe2PageTable::create(uint8_t level, bool compact) {
  Node* node = nodes_.emplace();
  if (!node) [[unlikely]] return nullptr;
  node->level = level;
  node->compact = compact;
  if (!node->table.allocate(allocator_, 4096, 4096, options_.zone)) [[unlikely]] {
    (void)nodes_.erase(node);
    return nullptr;
  }
  if (level > 0) {
    node->children = UniquePointer<Children>::make(allocator_);
    if (!node->children) [[unlikely]] {
      (void)nodes_.erase(node);
      return nullptr;
    }
  }
  const uint64_t empty = empty_[level];
  if (empty != 0) {
    for (uint32_t i = 0; i < node->entries(); ++i) store(*node, i, empty);
  }
  // A fresh table is cleaned before anything points at it.
  if (!options_.coherent_walker) node->table.clean();
  return node;
}

void IntelXe2PageTable::destroy(Node* node) {
  if (node->children) {
    for (Node* child : node->children->at) {
      if (child) destroy(child);
    }
  }
  (void)nodes_.erase(node);
}

PtStatus IntelXe2PageTable::initialize(const Xe2PtOptions& options) {
  shutdown();
  if ((options.va_bits != 48 && options.va_bits != 57) || options.table_pat_index > 31 || options.null_pat_index > 31) [[unlikely]] {
    return PtStatus::BadRange;
  }
  options_ = options;
  for (uint64_t& e : empty_) e = 0;
  if (options.scratch) {
    empty_[0] = pte_null(0, options.null_pat_index);
    empty_[1] = pte_null(1, options.null_pat_index);
    empty_[2] = pte_null(2, options.null_pat_index);
    for (driver::DmaBuffer& table : scratch_) {
      if (!table.allocate(allocator_, 4096, 4096, options.zone)) [[unlikely]] {
        for (driver::DmaBuffer& t : scratch_) t.release();
        return PtStatus::OutOfMemory;
      }
    }
    for (uint32_t i = 0; i < kPtEntries; ++i) __atomic_store_n(entry_slot(scratch_[0], i), empty_[2], __ATOMIC_RELAXED);
    empty_[3] = pte_table(scratch_[0].bus(), options.table_pat_index, false);
    for (uint32_t i = 0; i < kPtEntries; ++i) __atomic_store_n(entry_slot(scratch_[1], i), empty_[3], __ATOMIC_RELAXED);
    empty_[4] = pte_table(scratch_[1].bus(), options.table_pat_index, false);
    if (!options.coherent_walker) {
      scratch_[0].clean();
      scratch_[1].clean();
    }
  }
  root_ = create(kPtLevels - 1, false);
  if (!root_) [[unlikely]] {
    for (driver::DmaBuffer& t : scratch_) t.release();
    return PtStatus::OutOfMemory;
  }
  return PtStatus::Ok;
}

void IntelXe2PageTable::shutdown() {
  nodes_.clear();
  root_ = nullptr;
  for (driver::DmaBuffer& t : scratch_) t.release();
}

uint64_t IntelXe2PageTable::root() const { return root_ ? root_->table.bus() : 0; }

PtStatus IntelXe2PageTable::check_range(uint64_t va, uint64_t bytes) const {
  if (!root_) [[unlikely]] return PtStatus::NotReady;
  if (bytes == 0) [[unlikely]] return PtStatus::BadRange;
  if (!aligned(va, 4096) || !aligned(bytes, 4096)) [[unlikely]] return PtStatus::BadAlignment;
  const uint64_t limit = uint64_t{1} << options_.va_bits;
  if (va >= limit || bytes > limit - va) [[unlikely]] return PtStatus::BadRange;
  return PtStatus::Ok;
}

bool IntelXe2PageTable::any_live(const Node& node, uint64_t base, uint64_t va, uint64_t end) const {
  const uint64_t span = node.compact ? kPage64K : span_of(node.level);
  const uint32_t first = static_cast<uint32_t>((max64(va, base) - base) / span);
  for (uint32_t i = first; i < node.entries(); ++i) {
    const uint64_t start = base + uint64_t{i} * span;
    if (start >= end) break;
    if (!node.is_live(i)) continue;
    const Node* child = node.children ? node.children->at[i] : nullptr;
    if (!child || child->pinned) return true;   // a leaf or a reserved table in the range
    if (any_live(*child, start, va, end)) return true;
  }
  return false;
}

bool IntelXe2PageTable::would_split(const Node& node, uint64_t base, uint64_t va, uint64_t end) const {
  const uint64_t span = node.compact ? kPage64K : span_of(node.level);
  const uint32_t first = static_cast<uint32_t>((max64(va, base) - base) / span);
  for (uint32_t i = first; i < node.entries(); ++i) {
    const uint64_t start = base + uint64_t{i} * span;
    if (start >= end) break;
    if (!node.is_live(i)) continue;
    const bool partial = start < va || start + span > end;
    if (node.level == 0) {
      if (node.compact) {
        if (partial) return true;
        continue;
      }
      if ((load(node, i) & pte::kGroup64K) != 0) {
        const uint64_t group = align_down(start, kPage64K);
        if (group < va || group + kPage64K > end) return true;
      }
      continue;
    }
    const Node* child = node.children->at[i];
    if (!child) {
      if (partial) return true;   // a huge leaf cut by the range
      continue;
    }
    if (child->compact && partial) return true;
    if (would_split(*child, start, va, end)) return true;
  }
  return false;
}

struct IntelXe2PageTable::MapCall {
  uint64_t va = 0, physical = 0, end = 0;
  Xe2PteFlags flags;
  bool null = false;
  uint32_t largest_huge_level = 0;   // 0: no huge leaves, 1: up to 2 MiB, 2: up to 1 GiB
  bool groups_64k = false;           // 64 KiB groups allowed
  bool compact = false;              // compact tables allowed
  uint64_t progress = 0;             // everything below this has been written
  uint64_t physical_at(uint64_t address) const { return null ? 0 : physical + (address - va); }
};

PtStatus IntelXe2PageTable::map_node(Node& node, uint64_t base, MapCall& c) {
  const uint64_t span = span_of(node.level);
  const uint32_t first = static_cast<uint32_t>((max64(c.va, base) - base) / span);
  uint32_t written_first = kPtEntries, written_last = 0;
  PtStatus status = PtStatus::Ok;
  for (uint32_t i = first; i < kPtEntries; ++i) {
    const uint64_t start = base + uint64_t{i} * span;
    if (start >= c.end) break;
    const uint64_t lo = max64(start, c.va), hi = min64(start + span, c.end);
    if (node.level == 0) {
      uint64_t entry;
      if (c.null) {
        entry = pte_null(0, options_.null_pat_index);
      } else {
        entry = pte_leaf(c.physical_at(lo), 0, c.flags);
        const uint64_t group = align_down(lo, kPage64K);
        if (c.groups_64k && group >= c.va && group + kPage64K <= c.end && aligned(c.physical_at(group), kPage64K)) {
          entry |= pte::kGroup64K;
        }
      }
      store(node, i, entry);
      node.set_live(i);
      written_first = written_first < i ? written_first : i;
      written_last = i;
      c.progress = hi;
      continue;
    }
    const bool whole = lo == start && hi == start + span;
    Node* child = node.children->at[i];
    if (!child && whole && node.level <= c.largest_huge_level && aligned(c.physical_at(start), span)) {
      store(node, i, c.null ? pte_null(node.level, options_.null_pat_index) : pte_leaf(c.physical_at(start), node.level, c.flags));
      node.set_live(i);
      written_first = written_first < i ? written_first : i;
      written_last = i;
      c.progress = hi;
      continue;
    }
    if (!child && whole && node.level == 1 && c.compact && aligned(c.physical_at(start), kPage64K)) {
      Node* table = create(0, true);
      if (!table) [[unlikely]] {
        status = PtStatus::OutOfMemory;
        break;
      }
      for (uint32_t j = 0; j < kPtCompactEntries; ++j) {
        store(*table, j, pte_leaf(c.physical_at(start + uint64_t{j} * kPage64K), 0, c.flags));
        table->set_live(j);
      }
      clean(*table, 0, kPtCompactEntries - 1);
      node.children->at[i] = table;
      store(node, i, pte_table(table->table.bus(), options_.table_pat_index, true));
      node.set_live(i);
      written_first = written_first < i ? written_first : i;
      written_last = i;
      c.progress = hi;
      continue;
    }
    if (!child) {
      child = create(static_cast<uint8_t>(node.level - 1), false);
      if (!child) [[unlikely]] {
        status = PtStatus::OutOfMemory;
        break;
      }
      // The child is filled before the entry points at it.
      status = map_node(*child, start, c);
      if (child->live_count == 0) {
        destroy(child);   // nothing was written in it (memory ran out at once)
      } else {
        node.children->at[i] = child;
        store(node, i, pte_table(child->table.bus(), options_.table_pat_index, false));
        node.set_live(i);
        written_first = written_first < i ? written_first : i;
        written_last = i;
      }
    } else {
      status = map_node(*child, start, c);
    }
    if (status != PtStatus::Ok) [[unlikely]] break;
  }
  clean(node, written_first, written_last);
  return status;
}

PtStatus IntelXe2PageTable::map_common(MapCall& c) {
  if (any_live(*root_, 0, c.va, c.end)) [[unlikely]] return PtStatus::AlreadyMapped;
  c.progress = c.va;
  const PtStatus status = map_node(*root_, 0, c);
  if (status != PtStatus::Ok) [[unlikely]] {
    if (c.progress > c.va) (void)unmap(c.va, c.progress - c.va);   // take out what this call wrote
    return status;
  }
  return PtStatus::Ok;
}

PtStatus IntelXe2PageTable::map(uint64_t va, uint64_t physical, uint64_t bytes, const Xe2PteFlags& flags, Xe2PageSize largest) {
  const PtStatus range = check_range(va, bytes);
  if (range != PtStatus::Ok) [[unlikely]] return range;
  if (!aligned(physical, 4096) || flags.pat_index > 31) [[unlikely]] return PtStatus::BadAlignment;
  if ((physical & ~pte::kAddressMask) != 0 || bytes - 1 > pte::kAddressMask - physical) [[unlikely]] return PtStatus::BadRange;
  if (flags.device_memory && options_.require_64k_device &&
      (largest == Xe2PageSize::Size4K || !aligned(va, kPage64K) || !aligned(physical, kPage64K) || !aligned(bytes, kPage64K)))
      [[unlikely]] {
    return PtStatus::BadAlignment;
  }
  MapCall c;
  c.va = va;
  c.physical = physical;
  c.end = va + bytes;
  c.flags = flags;
  c.largest_huge_level = largest == Xe2PageSize::Size1G ? 2 : largest == Xe2PageSize::Size2M ? 1 : 0;
  c.groups_64k = largest != Xe2PageSize::Size4K;
  c.compact = flags.device_memory && largest != Xe2PageSize::Size4K;
  return map_common(c);
}

PtStatus IntelXe2PageTable::map_null(uint64_t va, uint64_t bytes) {
  const PtStatus range = check_range(va, bytes);
  if (range != PtStatus::Ok) [[unlikely]] return range;
  MapCall c;
  c.va = va;
  c.end = va + bytes;
  c.null = true;
  c.largest_huge_level = 2;
  return map_common(c);
}

struct IntelXe2PageTable::UnmapCall {
  uint64_t va = 0, end = 0;
  Xe2PageReclaimList* reclaim = nullptr;
};

void IntelXe2PageTable::unmap_node(Node& node, uint64_t base, UnmapCall& u) {
  const uint64_t span = node.compact ? kPage64K : span_of(node.level);
  const uint32_t first = static_cast<uint32_t>((max64(u.va, base) - base) / span);
  uint32_t written_first = kPtEntries, written_last = 0;
  for (uint32_t i = first; i < node.entries(); ++i) {
    const uint64_t start = base + uint64_t{i} * span;
    if (start >= u.end) break;
    if (!node.is_live(i)) continue;
    const uint64_t entry = load(node, i);
    Node* child = node.level > 0 ? node.children->at[i] : nullptr;
    if (child) {
      unmap_node(*child, start, u);
      if (child->live_count != 0 || child->pinned) continue;
      node.children->at[i] = nullptr;
      destroy(child);
    } else if (u.reclaim) {
      // 9.4.1 steps 2 to 4.
      const bool skip = (entry & pte::kNull) != 0 || ((options_.reclaim_skip_pat_mask >> pte_pat_index(entry, node.level)) & 1u) != 0;
      if (entry == 0) [[unlikely]] {
        u.reclaim->abandon(ReclaimAbandon::UnwrittenEntry);
      } else if (!skip) {
        if (node.level == 2) {
          u.reclaim->abandon(ReclaimAbandon::UnsupportedSize);   // a 1 GiB page cannot be listed
        } else if (node.level == 1) {
          u.reclaim->add(pte_address(entry, 1), kReclaimCode2M);
        } else if (node.compact) {
          u.reclaim->add(entry & pte::kAddressMask & ~(kPage64K - 1), kReclaimCode64K);
        } else if ((entry & pte::kGroup64K) != 0) {
          if (aligned(start, kPage64K)) u.reclaim->add(entry & pte::kAddressMask & ~(kPage64K - 1), kReclaimCode64K);
        } else {
          u.reclaim->add(pte_address(entry, 0), kReclaimCode4K);
        }
      }
    }
    store(node, i, empty_[node.level]);
    node.clear_live(i);
    written_first = written_first < i ? written_first : i;
    written_last = i;
  }
  clean(node, written_first, written_last);
}

PtStatus IntelXe2PageTable::unmap(uint64_t va, uint64_t bytes, Xe2PageReclaimList* reclaim) {
  const PtStatus range = check_range(va, bytes);
  if (range != PtStatus::Ok) [[unlikely]] return range;
  const uint64_t end = va + bytes;
  if (would_split(*root_, 0, va, end)) [[unlikely]] return PtStatus::WouldSplit;
  UnmapCall u;
  u.va = va;
  u.end = end;
  u.reclaim = reclaim;
  unmap_node(*root_, 0, u);
  return PtStatus::Ok;
}

PtStatus IntelXe2PageTable::reserve_tables(uint64_t va, uint32_t count, ArrayView<uint64_t> tables) {
  constexpr uint64_t kSpan = uint64_t{1} << 21;
  if (count == 0 || tables.size() < count) [[unlikely]] return PtStatus::BadRange;
  const PtStatus range = check_range(va, uint64_t{count} * kSpan);
  if (range != PtStatus::Ok) [[unlikely]] return range;
  if (!aligned(va, kSpan)) [[unlikely]] return PtStatus::BadAlignment;
  const uint64_t end = va + uint64_t{count} * kSpan;
  if (any_live(*root_, 0, va, end)) [[unlikely]] return PtStatus::AlreadyMapped;
  for (uint32_t t = 0; t < count; ++t) {
    const uint64_t at = va + uint64_t{t} * kSpan;
    Node* node = root_;
    bool failed = false;
    while (node->level > 1) {
      const uint32_t index = static_cast<uint32_t>((at >> pt_shift(node->level)) & (kPtEntries - 1));
      Node* child = node->children->at[index];
      if (!child) {
        child = create(static_cast<uint8_t>(node->level - 1), false);
        if (!child) [[unlikely]] {
          failed = true;
          break;
        }
        node->children->at[index] = child;
        store(*node, index, pte_table(child->table.bus(), options_.table_pat_index, false));
        node->set_live(index);
        clean(*node, index, index);
      }
      node = child;
    }
    Node* table = failed ? nullptr : create(0, false);
    if (!table) [[unlikely]] {
      // Unpin what this call made: unmap then frees the tables and every table above them that is left empty.
      unpin(va, at);
      (void)unmap(va, at + kSpan - va);
      return PtStatus::OutOfMemory;
    }
    const uint32_t index = static_cast<uint32_t>((at >> pt_shift(1)) & (kPtEntries - 1));
    table->pinned = true;
    node->children->at[index] = table;
    store(*node, index, pte_table(table->table.bus(), options_.table_pat_index, false));
    node->set_live(index);
    clean(*node, index, index);
    tables[t] = table->table.bus();
  }
  return PtStatus::Ok;
}

void IntelXe2PageTable::unpin(uint64_t va, uint64_t end) {
  constexpr uint64_t kSpan = uint64_t{1} << 21;
  for (uint64_t at = va; at < end; at += kSpan) {
    Node* node = root_;
    while (node && node->level > 0) {
      const uint32_t index = static_cast<uint32_t>((at >> pt_shift(node->level)) & (kPtEntries - 1));
      node = node->children->at[index];
    }
    if (node) node->pinned = false;
  }
}

Xe2PtLookup IntelXe2PageTable::lookup(uint64_t va) const {
  Xe2PtLookup out;
  if (!root_ || (options_.va_bits < 64 && va >= (uint64_t{1} << options_.va_bits))) [[unlikely]] return out;
  const Node* node = root_;
  for (;;) {
    const uint32_t shift = node->compact ? 16 : pt_shift(node->level);
    const uint32_t index = static_cast<uint32_t>((va >> shift) & (node->entries() - 1));
    const uint64_t entry = load(*node, index);
    const Node* child = node->level > 0 ? node->children->at[index] : nullptr;
    if (child && node->is_live(index)) {
      node = child;
      continue;
    }
    out.mapped = node->is_live(index);
    out.entry = entry;
    out.level = node->level;
    out.compact = node->compact;
    out.null = (entry & pte::kNull) != 0;
    if (!out.mapped && node->level > 2) out.null = options_.scratch;   // a scratch table further down
    return out;
  }
}

Optional<uint64_t> IntelXe2PageTable::translate(uint64_t va) const {
  const Xe2PtLookup l = lookup(va);
  if (!l.mapped || l.null) return {};
  const uint64_t page = l.compact ? kPage64K : span_of(l.level);
  const uint64_t address = l.entry & pte::kAddressMask & ~(page - 1);
  return address + (va & (page - 1));
}

}  // namespace hardware::intel_xe2
