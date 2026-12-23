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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpAuxTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpTables.hpp"

namespace hardware::intel_xelp {

using intel_mem::MemStatus;

// ---------------------------------------------------------------- encoding

bool aux_bpp_code(uint32_t bits_per_block, uint8_t* code) {
  if (code == nullptr) [[unlikely]] return false;
  switch (bits_per_block) {
    case 16: *code = 0; return true;
    case 8: *code = 4; return true;
    case 32: *code = 5; return true;
    case 64: *code = 6; return true;
    case 128: *code = 7; return true;
    default: return false;
  }
}

uint8_t aux_bpp_code(AuxYuv kind) {
  // 9.4: packed 4:2:2 and 8-bit planar 4:2:0 3, 12-bit planar 2, 10-bit planar 1, 16-bit planar 0.
  static constexpr uint8_t kCodes[] = {3, 3, 1, 2, 0};
  const uint32_t i = static_cast<uint32_t>(kind);
  return i < sizeof(kCodes) ? kCodes[i] : 0;
}

bool aux_format_code(StringView format, uint8_t* code) {
  if (code == nullptr) [[unlikely]] return false;
  for (const tables::AuxFormatRow& row : tables::kAuxFormats) {
    if (format == StringView(row.format)) {
      *code = row.code;
      return true;
    }
  }
  return false;
}

namespace {

struct YuvName {
  const char* name;
  AuxYuv kind;
};
constexpr YuvName kYuvNames[] = {
    {"YcrcbNormal", AuxYuv::Packed422}, {"YcrcbSwapY", AuxYuv::Packed422}, {"Planar420_8", AuxYuv::Planar420_8},
    {"Planar420_10", AuxYuv::Planar10}, {"Planar420_12", AuxYuv::Planar12}, {"Planar420_16", AuxYuv::Planar16},
};

}  // namespace

bool aux_surface_format(StringView format, uint32_t bits_per_block, AuxTiling tiling, XeLpAuxFormat* out) {
  if (out == nullptr) [[unlikely]] return false;
  XeLpAuxFormat f;
  f.tiling = tiling;
  if (!aux_format_code(format, &f.format_code)) return false;
  bool yuv = false;
  for (const YuvName& y : kYuvNames) {
    if (format == StringView(y.name)) {
      f.bpp_code = aux_bpp_code(y.kind);
      yuv = true;
      break;
    }
  }
  if (!yuv && !aux_bpp_code(bits_per_block, &f.bpp_code)) [[unlikely]] return false;
  *out = f;
  return true;
}

// ---------------------------------------------------------------- placement

namespace {

// `value` rounded up to `alignment` (a power of two); false on overflow.
[[nodiscard]] bool align_up(uint64_t value, uint64_t alignment, uint64_t* out) {
  if (value > UINT64_MAX - (alignment - 1)) [[unlikely]] return false;
  *out = (value + alignment - 1) & ~(alignment - 1);
  return true;
}

[[nodiscard]] bool add(uint64_t a, uint64_t b, uint64_t* out) { return !__builtin_add_overflow(a, b, out); }

}  // namespace

MemStatus compressed_layout(uint64_t main_bytes, uint64_t extra_bytes, uint64_t extra_alignment, bool clear_color, bool clear_color_shared,
                            XeLpCompressedLayout* out) {
  if (out == nullptr || main_bytes == 0 || (main_bytes & (kCompressedBufferAlignment - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (extra_bytes != 0 && (extra_alignment == 0 || (extra_alignment & (extra_alignment - 1)) != 0)) [[unlikely]] return MemStatus::BadArgument;
  XeLpCompressedLayout l;
  uint64_t end = main_bytes;
  if (extra_bytes != 0) {
    if (!align_up(end, extra_alignment, &l.extra_offset) || !add(l.extra_offset, extra_bytes, &end)) [[unlikely]] return MemStatus::BadArgument;
  }
  l.ccs_bytes = main_bytes / 256;
  if (!align_up(end, kCcsAlignment, &l.ccs_offset) || !add(l.ccs_offset, l.ccs_bytes, &end)) [[unlikely]] return MemStatus::BadArgument;
  if (clear_color) {
    if (!align_up(end, clear_color_shared ? kCcsAlignment : kClearColorBytes, &l.clear_color_offset) ||
        !add(l.clear_color_offset, kClearColorBytes, &end)) [[unlikely]]
      return MemStatus::BadArgument;
  }
  l.total_bytes = end;
  *out = l;
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- the table

namespace {

// Table entries are written through the CPU and read by the GPU's walker: written lines are cleaned before anything that makes them reachable.
void clean(ArrayView<uint64_t> entries) { driver::dma_clean(entries.cast<uint8_t>()); }

}  // namespace

XeLpAuxTable::XeLpAuxTable(allocators::IAllocator& allocator, IXeLpAuxMemory& memory)
    : allocator_(allocator), memory_(memory), blocks_(allocator), l3_child_(allocator), l2_(allocator), l2_child_(allocator), l1_(allocator),
      l1_count_(allocator) {}

XeLpAuxTable::~XeLpAuxTable() {
  for (Block& b : blocks_)
    if (b.memory.valid()) memory_.unmap_tables(b.gpu, kBlockBytes);
}

bool XeLpAuxTable::ready() const {
  kernel::ScopedMutex lock(mutex_);
  return ready_;
}

uint64_t XeLpAuxTable::l3_address() const {
  kernel::ScopedMutex lock(mutex_);
  return l3_.gpu;
}

uint64_t XeLpAuxTable::generation() const {
  kernel::ScopedMutex lock(mutex_);
  return generation_;
}

uint32_t XeLpAuxTable::l2_tables() const {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(l2_.count());
}

uint32_t XeLpAuxTable::l1_tables() const {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(l1_.count());
}

uint32_t XeLpAuxTable::blocks() const {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(blocks_.count());
}

MemStatus XeLpAuxTable::carve(uint64_t bytes, uint64_t alignment, Table* out) {
  // From the newest block, or a new one. Tables of one kind are 8 or 32 KiB, so a 1 MiB block wastes at most one table's alignment.
  Block* block = blocks_.count() != 0 ? blocks_.get(blocks_.count() - 1) : nullptr;
  uint64_t at = block ? (block->used + alignment - 1) & ~(alignment - 1) : 0;
  if (block == nullptr || at > kBlockBytes - bytes) {
    Block fresh;
    if (!fresh.memory.allocate(allocator_, kBlockBytes, kBlockAlignment)) [[unlikely]] return MemStatus::OutOfMemory;
    const MemStatus st = memory_.map_tables(fresh.memory.bus(), kBlockBytes, kBlockAlignment, &fresh.gpu);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    if ((fresh.gpu & (kBlockAlignment - 1)) != 0 || fresh.gpu >= kSpace || kBlockBytes > kSpace - fresh.gpu) [[unlikely]] {
      memory_.unmap_tables(fresh.gpu, kBlockBytes);
      return MemStatus::Invalid;   // the address space broke the alignment the hardware needs
    }
    if (!blocks_.push_back(static_cast<Block&&>(fresh))) [[unlikely]] {
      memory_.unmap_tables(fresh.gpu, kBlockBytes);
      return MemStatus::OutOfMemory;
    }
    block = blocks_.get(blocks_.count() - 1);
    at = 0;
  }
  out->entries = block->memory.view().subview(at, bytes).cast<uint64_t>();
  out->gpu = block->gpu + at;
  block->used = at + bytes;
  return MemStatus::Ok;
}

MemStatus XeLpAuxTable::initialize() {
  kernel::ScopedMutex lock(mutex_);
  if (ready_) return MemStatus::Ok;
  if (!l3_child_.resize(kL3Entries)) [[unlikely]] return MemStatus::OutOfMemory;
  for (int32_t& c : l3_child_) c = -1;
  const MemStatus st = carve(kL3Bytes, kL3Bytes, &l3_);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  ready_ = true;
  return MemStatus::Ok;
}

bool XeLpAuxTable::range_ok(uint64_t main, uint64_t bytes) {
  return bytes != 0 && ((main | bytes) & (kMainPage - 1)) == 0 && main < kSpace && bytes <= kSpace - main;
}

int64_t XeLpAuxTable::find_l1(uint64_t main) const {
  const int32_t l2 = l3_child_[aux_l3_index(main)];
  if (l2 < 0) return -1;
  return l2_child_[uint64_t{static_cast<uint32_t>(l2)} * kL2Entries + aux_l2_index(main)];
}

MemStatus XeLpAuxTable::ensure_l1(uint64_t main, uint32_t* out) {
  const uint32_t i3 = aux_l3_index(main), i2 = aux_l2_index(main);
  int32_t l2 = l3_child_[i3];
  if (l2 < 0) {
    Table t;
    MemStatus st = carve(kL2Bytes, kL2Bytes, &t);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    const uint64_t first = l2_child_.count();
    if (!l2_child_.resize(first + kL2Entries)) [[unlikely]] return MemStatus::OutOfMemory;
    for (uint64_t k = first; k < first + kL2Entries; ++k) l2_child_[k] = -1;
    if (!l2_.push_back(t)) [[unlikely]] {
      (void)l2_child_.resize(first);
      return MemStatus::OutOfMemory;
    }
    l2 = static_cast<int32_t>(l2_.count() - 1);
    // The new table is zeroed (DmaBuffer) and cleaned before the entry that makes it reachable.
    clean(t.entries);
    l3_.entries[i3] = aux_l3_entry(t.gpu);
    clean(l3_.entries.subview(i3, 1));
    l3_child_[i3] = l2;
  }
  const uint64_t slot = uint64_t{static_cast<uint32_t>(l2)} * kL2Entries + i2;
  int32_t l1 = l2_child_[slot];
  if (l1 < 0) {
    Table t;
    MemStatus st = carve(kL1Bytes, kL1Bytes, &t);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    const uint64_t first = l1_count_.count();
    if (!l1_count_.resize(first + kL1Entries)) [[unlikely]] return MemStatus::OutOfMemory;
    for (uint64_t k = first; k < first + kL1Entries; ++k) l1_count_[k] = 0;
    if (!l1_.push_back(t)) [[unlikely]] {
      (void)l1_count_.resize(first);
      return MemStatus::OutOfMemory;
    }
    l1 = static_cast<int32_t>(l1_.count() - 1);
    clean(t.entries);
    Table& parent = l2_[static_cast<uint32_t>(l2)];
    parent.entries[i2] = aux_l2_entry(t.gpu);
    clean(parent.entries.subview(i2, 1));
    l2_child_[slot] = l1;
  }
  *out = static_cast<uint32_t>(l1);
  return MemStatus::Ok;
}

MemStatus XeLpAuxTable::map(uint64_t main, uint64_t bytes, uint64_t ccs, const XeLpAuxFormat& format, bool chroma) {
  if (!range_ok(main, bytes) || (ccs & (kCcsPerPage - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t steps = bytes / kMainPage;
  if (ccs >= kSpace || steps * kCcsPerPage > kSpace - ccs) [[unlikely]] return MemStatus::BadArgument;
  if (format.format_code > 0x3F || format.bpp_code > 7 || static_cast<uint8_t>(format.tiling) > 1) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  // Pass 1: every table made and every entry checked; no entry is written yet.
  for (uint64_t i = 0; i < steps; ++i) {
    const uint64_t at = main + i * kMainPage;
    uint32_t l1 = 0;
    const MemStatus st = ensure_l1(at, &l1);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    const uint32_t index = aux_l1_index(at);
    const uint64_t current = l1_[l1].entries[index];
    if ((current & kAuxValid) == 0) continue;
    if (current != aux_l1_entry(ccs + i * kCcsPerPage, format, chroma)) [[unlikely]] return MemStatus::BadArgument;
    if (l1_count_[uint64_t{l1} * kL1Entries + index] == 0xFFFF) [[unlikely]] return MemStatus::NoSpace;
  }
  // Pass 2: write. Tables exist for every step now.
  bool stale = false;
  for (uint64_t i = 0; i < steps; ++i) {
    const uint64_t at = main + i * kMainPage;
    const uint32_t l1 = static_cast<uint32_t>(find_l1(at));
    const uint32_t index = aux_l1_index(at);
    uint64_t& e = l1_[l1].entries[index];
    uint16_t& count = l1_count_[uint64_t{l1} * kL1Entries + index];
    const uint64_t value = aux_l1_entry(ccs + i * kCcsPerPage, format, chroma);
    if ((e & kAuxValid) == 0) {
      // Step 5: an entry used before for other data may still be cached.
      const uint64_t old = e & ~kAuxValid;
      stale = stale | (old != 0 && old != (value & ~kAuxValid));
      e = value;
      clean(l1_[l1].entries.subview(index, 1));
      count = 1;
    } else {
      ++count;
    }
  }
  generation_ += stale ? 1 : 0;
  return MemStatus::Ok;
}

void XeLpAuxTable::invalidate_entry(uint32_t l1, uint32_t index) {
  uint64_t& e = l1_[l1].entries[index];
  e &= ~kAuxValid;   // bits 63:1 stay as they were
  clean(l1_[l1].entries.subview(index, 1));
  // Step 5: what is left cannot be told apart from a never-used entry.
  generation_ += e == 0 ? 1 : 0;
}

MemStatus XeLpAuxTable::unmap(uint64_t main, uint64_t bytes) {
  if (!range_ok(main, bytes)) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  const uint64_t steps = bytes / kMainPage;
  for (uint64_t i = 0; i < steps; ++i) {
    const uint64_t at = main + i * kMainPage;
    const int64_t l1 = find_l1(at);
    if (l1 < 0) [[unlikely]] return MemStatus::BadArgument;
    const uint32_t index = aux_l1_index(at);
    if ((l1_[static_cast<uint32_t>(l1)].entries[index] & kAuxValid) == 0 || l1_count_[static_cast<uint64_t>(l1) * kL1Entries + index] == 0)
      [[unlikely]] return MemStatus::BadArgument;
  }
  for (uint64_t i = 0; i < steps; ++i) {
    const uint64_t at = main + i * kMainPage;
    const uint32_t l1 = static_cast<uint32_t>(find_l1(at));
    const uint32_t index = aux_l1_index(at);
    uint16_t& count = l1_count_[uint64_t{l1} * kL1Entries + index];
    if (--count == 0) invalidate_entry(l1, index);
  }
  return MemStatus::Ok;
}

MemStatus XeLpAuxTable::release(uint64_t main, uint64_t bytes) {
  if (!range_ok(main, bytes)) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  const uint64_t steps = bytes / kMainPage;
  for (uint64_t i = 0; i < steps; ++i) {
    const uint64_t at = main + i * kMainPage;
    const int64_t l1 = find_l1(at);
    if (l1 < 0) continue;   // never mapped
    const uint32_t index = aux_l1_index(at);
    if ((l1_[static_cast<uint32_t>(l1)].entries[index] & kAuxValid) == 0) continue;
    l1_count_[static_cast<uint64_t>(l1) * kL1Entries + index] = 0;
    invalidate_entry(static_cast<uint32_t>(l1), index);
  }
  return MemStatus::Ok;
}

Optional<uint64_t> XeLpAuxTable::entry(uint64_t main) const {
  kernel::ScopedMutex lock(mutex_);
  if (!ready_ || main >= kSpace) return {};
  const int64_t l1 = find_l1(main);
  if (l1 < 0) return {};
  return l1_[static_cast<uint32_t>(l1)].entries[aux_l1_index(main)];
}

uint32_t XeLpAuxTable::references(uint64_t main) const {
  kernel::ScopedMutex lock(mutex_);
  if (!ready_ || main >= kSpace) return 0;
  const int64_t l1 = find_l1(main);
  if (l1 < 0) return 0;
  return l1_count_[static_cast<uint64_t>(l1) * kL1Entries + aux_l1_index(main)];
}

}  // namespace hardware::intel_xelp
