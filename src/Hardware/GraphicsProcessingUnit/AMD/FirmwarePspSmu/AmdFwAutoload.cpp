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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwAutoload.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwEnums.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_fw {

const char* layout_error_name(LayoutError error) {
  switch (error) {
    case LayoutError::None: return "none";
    case LayoutError::Overflow: return "overflow";
    case LayoutError::TooMany: return "too many images";
    case LayoutError::Truncated: return "truncated";
    case LayoutError::BadId: return "bad id";
    case LayoutError::TooLarge: return "image too large";
    case LayoutError::BufferTooSmall: return "buffer too small";
  }
  return "?";
}

namespace {

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
constexpr uint64_t kMax32 = 0xFFFFFFFFull;

}  // namespace

// ------------------------------------------------------------------------------------------------------------------------------------------ 8.6.1

LayoutError FirmwareBufferLayout::add(uint32_t bytes, Placement* out) {
  if (count_ >= kMaxImages) [[unlikely]] return LayoutError::TooMany;
  const uint64_t offset = align_up(end_, kFwPageBytes);
  const uint64_t end = align_up(offset + bytes, kFwPageBytes);
  if (end > kMax32) [[unlikely]] return LayoutError::Overflow;
  *out = Placement{static_cast<uint32_t>(offset), bytes};
  end_ = static_cast<uint32_t>(end);
  ++count_;
  return LayoutError::None;
}

LayoutError FirmwareBufferLayout::add_mec(uint32_t code_bytes, uint32_t jump_table_bytes, Placement* code, Placement* jump_table) {
  if (count_ >= kMaxImages) [[unlikely]] return LayoutError::TooMany;
  const uint64_t offset = align_up(end_, kFwPageBytes);
  const uint64_t jt_offset = offset + align_up(code_bytes, kFwPageBytes);
  const uint64_t end = align_up(jt_offset + jump_table_bytes, kFwPageBytes);
  if (end > kMax32) [[unlikely]] return LayoutError::Overflow;
  *code = Placement{static_cast<uint32_t>(offset), code_bytes};
  *jump_table = Placement{static_cast<uint32_t>(jt_offset), jump_table_bytes};
  end_ = static_cast<uint32_t>(end);
  ++count_;
  return LayoutError::None;
}

// ------------------------------------------------------------------------------------------------------------------------------------------ jump tables

uint64_t cp_jump_tables_bytes(const ConstByteView (&tables)[5]) {
  uint64_t total = 0;
  for (const ConstByteView& t : tables) total += t.size();
  return total;
}

LayoutError build_cp_jump_tables(const ConstByteView (&tables)[5], ByteView out, uint64_t* written) {
  const uint64_t total = cp_jump_tables_bytes(tables);
  if (total > out.size()) [[unlikely]] return LayoutError::BufferTooSmall;
  uint64_t at = 0;
  for (const ConstByteView& t : tables) {
    if (t.empty()) continue;
    (void)out.subview(at, t.size()).copy_from(t);   // fits: total <= out.size() checked above
    at += t.size();
  }
  *written = at;
  return LayoutError::None;
}

// ------------------------------------------------------------------------------------------------------------------------------------------ autoload TOC

uint64_t AutoloadToc::buffer_bytes(uint64_t image_bytes) const {
  uint64_t end = 0;
  for (uint32_t id = 0; id < id_count; ++id) {
    const AutoloadEntry& e = entries[id];
    const uint64_t entry_end = e.present ? uint64_t{e.offset} + e.bytes : 0;
    end = entry_end > end ? entry_end : end;
  }
  uint64_t bytes = image_bytes > end ? image_bytes : end;
  if (gc == AutoloadGc::Gc12 && bytes < kAutoloadGc12MinBytes) bytes = kAutoloadGc12MinBytes;
  return align_up(bytes, buffer_alignment());
}

uint32_t AutoloadToc::buffer_alignment() const { return gc == AutoloadGc::Gc10 ? kFwPageBytes : 64u * 1024; }

namespace {

uint32_t id_count_of(AutoloadGc gc) {
  switch (gc) {
    case AutoloadGc::Gc10: return static_cast<uint32_t>(RlcAutoloadIdGc10::Max);
    case AutoloadGc::Gc11: return static_cast<uint32_t>(RlcAutoloadIdGc11::Max);
    case AutoloadGc::Gc12: return static_cast<uint32_t>(RlcAutoloadIdGc12::Max);
  }
  return 0;
}

// GC 10: the CP images have their offsets rounded up to a page (8.7 table).
bool gc10_cp_image(uint32_t id) {
  constexpr uint32_t kCe = static_cast<uint32_t>(RlcAutoloadIdGc10::CpCe), kMes = static_cast<uint32_t>(RlcAutoloadIdGc10::CpMes);
  return id - kCe <= kMes - kCe;   // CE, PFP, ME, MEC, MES are consecutive
}

}  // namespace

LayoutError parse_autoload_toc(ConstByteView toc, AutoloadGc gc, AutoloadToc* out) {
  static_assert(static_cast<uint32_t>(RlcAutoloadIdGc12::Max) == kAutoloadMaxIds, "the largest id count");
  AutoloadToc result;
  result.gc = gc;
  result.id_count = id_count_of(gc);
  const bool v2 = gc == AutoloadGc::Gc12;
  const uint64_t entry_bytes = v2 ? 8 : 16;
  ByteReader reader(toc);
  uint64_t last_end = 0;
  for (uint32_t n = 0; n < kAutoloadMaxEntries; ++n) {
    if (reader.remaining() == 0) break;
    if (reader.remaining() < entry_bytes) [[unlikely]] return LayoutError::Truncated;
    const uint32_t d0 = reader.le32();
    const uint32_t d1 = reader.le32();
    if (!v2) (void)reader.skip(8);   // the indirect register and index words
    const uint32_t id = d0 >> 25;
    if (id == 0 || id >= result.id_count) break;
    uint64_t offset, bytes;
    const uint64_t size = d1 >> 14;
    if (v2) {
      offset = uint64_t{d0 & 0x1FFFFFF} * 32;
      bytes = (d1 & (1u << 12)) ? size * 1024 * 4 : size * 4;
    } else {
      offset = uint64_t{d0 & 0x1FFFFFF} * 4;
      bytes = size * 4;
      if (gc == AutoloadGc::Gc10 && gc10_cp_image(id)) offset = align_up(offset, kFwPageBytes);
    }
    if (offset + bytes > kMax32) [[unlikely]] return LayoutError::Overflow;
    AutoloadEntry& e = result.entries[id];
    e.present = true;
    e.offset = static_cast<uint32_t>(offset);
    e.bytes = static_cast<uint32_t>(bytes);
    ++result.entry_count;
    if (offset + bytes >= last_end) {
      last_end = offset + bytes;
      result.last_id = id;
    }
  }
  *out = result;
  return LayoutError::None;
}

LayoutError autoload_copy(const AutoloadToc& toc, uint32_t id, ConstByteView image, ByteView buffer) {
  if (id >= toc.id_count || !toc.entries[id].present) [[unlikely]] return LayoutError::BadId;
  const AutoloadEntry& e = toc.entries[id];
  if (image.size() > e.bytes) [[unlikely]] return LayoutError::TooLarge;
  ByteView target;
  if (!buffer.try_subview(e.offset, image.size(), &target)) [[unlikely]] return LayoutError::BufferTooSmall;
  (void)target.copy_from(image);   // same size
  return LayoutError::None;
}

LayoutError autoload_patch_toc(AutoloadGc gc, ByteView toc_copy, uint64_t loaded_ids) {
  if (gc == AutoloadGc::Gc11) {
    if (toc_copy.size() < 8) [[unlikely]] return LayoutError::BufferTooSmall;
    ByteWriter w(toc_copy.subview(toc_copy.size() - 8, 8));
    w.le64(loaded_ids | 1);
  } else if (gc == AutoloadGc::Gc12) {
    if (toc_copy.size() < 8) [[unlikely]] return LayoutError::BufferTooSmall;
    // The dword two before the end: dword index n - 2 of the n dwords.
    const uint64_t dwords = toc_copy.size() / 4;
    ByteWriter w(toc_copy.subview((dwords - 2) * 4, 4));
    w.le32(kAutoloadGc12TocMagic);
  }
  return LayoutError::None;
}

}  // namespace hardware::amd_fw
