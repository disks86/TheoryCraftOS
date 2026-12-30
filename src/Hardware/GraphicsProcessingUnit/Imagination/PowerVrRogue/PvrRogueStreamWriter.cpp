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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueStreamWriter.hpp"

namespace hardware::pvr_rogue {
namespace {

using streams::Entry;
using streams::EntryKind;
using streams::HeaderBit;
using streams::HeaderType;
using streams::StreamDef;
using streams::StreamKind;

constexpr uint32_t kKinds = static_cast<uint32_t>(StreamKind::Count);
constexpr uint32_t kMaxHeaderTypes = 8;   // three bits of type

const StreamDef& def_of(StreamKind kind) { return ArrayView<const StreamDef>(streams::kStreams)[static_cast<uint32_t>(kind)]; }
ArrayView<const Entry> entries(uint32_t first, uint32_t count) { return ArrayView<const Entry>(streams::kEntries).subview(first, count); }
ArrayView<const HeaderType> headers_of(const StreamDef& def) { return ArrayView<const HeaderType>(streams::kHeaders).subview(def.header_first, def.header_count); }
ArrayView<const HeaderBit> bits_of(const HeaderType& header) { return ArrayView<const HeaderBit>(streams::kBits).subview(header.bit_first, header.bit_count); }

constexpr uint64_t alignment_of(EntryKind kind) { return kind == EntryKind::U32 ? 4 : 8; }

[[nodiscard]] bool pad_to(ByteBuffer& out, uint64_t align) {
  const uint64_t pad = (align - (out.size() & (align - 1))) & (align - 1);
  return out.put_zeros(pad);
}

}  // namespace

PvrRogueStreamWriter::PvrRogueStreamWriter(StreamKind kind, const PvrRogueDeviceInfo& info) : kind_(kind), info_(info) {
  // An out-of-range kind gets no destination: every set() fails and write() answers Invalid.
  if (static_cast<uint32_t>(kind) < kKinds) dest_bytes_ = def_of(kind).dest_bytes;
}

// The entry that carries member `dest_offset` to the firmware on this core: a main entry present on the core, or an entry of an extension bit this
// core sends (a member can have both, as FRAG's isp_oclqry_stride has). Null when none does.
const Entry* PvrRogueStreamWriter::find(uint32_t dest_offset) const {
  if (dest_bytes_ == 0) [[unlikely]] return nullptr;
  const StreamDef& def = def_of(kind_);
  for (const Entry& entry : entries(def.main_first, def.main_count)) {
    if (entry.offset == dest_offset && stream_entry_present(entry, info_)) return &entry;
  }
  for (const HeaderType& header : headers_of(def)) {
    for (const HeaderBit& bit : bits_of(header)) {
      if (!sends(header, bit)) continue;
      for (const Entry& entry : entries(bit.entry_first, bit.entry_count)) {
        if (entry.offset == dest_offset && stream_entry_present(entry, info_)) return &entry;
      }
    }
  }
  return nullptr;
}

bool PvrRogueStreamWriter::sends(const HeaderType& header, const HeaderBit& bit) const {
  return has_uapi_quirk(info_, bit.quirk) && (bit.mask & header.valid_mask) != 0;
}

bool PvrRogueStreamWriter::present(uint32_t dest_offset) const { return find(dest_offset) != nullptr; }

bool PvrRogueStreamWriter::set(uint32_t dest_offset, uint64_t value) {
  const Entry* entry = find(dest_offset);
  if (!entry || entry->kind == EntryKind::Array) [[unlikely]] return false;
  if (entry->kind == EntryKind::U32 && value > 0xFFFF'FFFFu) [[unlikely]] return false;
  ByteView target;
  if (!ByteView(dest_, dest_bytes_).try_subview(entry->offset, entry->bytes, &target)) [[unlikely]] return false;
  for (uint32_t i = 0; i < entry->bytes; ++i) target[i] = static_cast<uint8_t>(value >> (8 * i));
  return true;
}

bool PvrRogueStreamWriter::set_array(uint32_t dest_offset, ConstByteView bytes, uint32_t byte_offset) {
  const Entry* entry = find(dest_offset);
  if (!entry || entry->kind != EntryKind::Array) [[unlikely]] return false;
  if (byte_offset > entry->bytes || bytes.size() > entry->bytes - byte_offset) [[unlikely]] return false;
  ByteView target;
  if (!ByteView(dest_, dest_bytes_).try_subview(entry->offset + byte_offset, bytes.size(), &target)) [[unlikely]] return false;
  return target.copy_from(bytes);
}

uint64_t PvrRogueStreamWriter::value(uint32_t dest_offset) const {
  const Entry* entry = find(dest_offset);
  if (!entry || entry->kind == EntryKind::Array) return 0;
  ConstByteView source;
  if (!ConstByteView(dest_, dest_bytes_).try_subview(entry->offset, entry->bytes, &source)) [[unlikely]] return 0;
  uint64_t v = 0;
  for (uint32_t i = 0; i < entry->bytes; ++i) v |= uint64_t{source[i]} << (8 * i);
  return v;
}

bool PvrRogueStreamWriter::write_entries(ArrayView<const Entry> list, ByteBuffer& out) const {
  for (const Entry& entry : list) {
    if (!stream_entry_present(entry, info_)) continue;
    ConstByteView source;
    if (!ConstByteView(dest_, dest_bytes_).try_subview(entry.offset, entry.bytes, &source)) [[unlikely]] return false;
    if (!pad_to(out, alignment_of(entry.kind)) || !out.append(source)) [[unlikely]] return false;
  }
  return true;
}

GpuStatus PvrRogueStreamWriter::write(ByteBuffer& out) const {
  out.clear();
  if (dest_bytes_ == 0) [[unlikely]] return GpuStatus::Invalid;
  const StreamDef& def = def_of(kind_);
  // The extension headers this core sends, decided before anything is written.
  const ArrayView<const HeaderType> headers = headers_of(def);
  uint32_t data[kMaxHeaderTypes] = {};
  uint32_t last = kMaxHeaderTypes;
  for (uint32_t type = 0; type < headers.size() && type < kMaxHeaderTypes; ++type) {
    const uint32_t musthave = stream_musthave_mask(kind_, type, info_);
    if ((musthave & ~headers[type].valid_mask) != 0) [[unlikely]] return GpuStatus::Invalid;
    for (const HeaderBit& bit : bits_of(headers[type])) data[type] |= sends(headers[type], bit) ? bit.mask : 0;
    if (data[type] != 0) last = type;
  }
  if (!out.put32(0) || !out.put32(0) || !write_entries(entries(def.main_first, def.main_count), out)) [[unlikely]] {
    out.clear();
    return GpuStatus::NoMemory;
  }
  const uint64_t main_length = out.size();
  if (main_length > 0xFFFF'FFFFu || !out.patch32(0, static_cast<uint32_t>(main_length))) [[unlikely]] {
    out.clear();
    return GpuStatus::NoMemory;
  }
  if (last == kMaxHeaderTypes) return GpuStatus::Ok;
  for (uint32_t type = 0; type <= last; ++type) {
    if (data[type] == 0) continue;
    uint32_t more = 0;
    for (uint32_t later = type + 1; later <= last; ++later) more |= data[later];
    const uint32_t header = type << kStreamHeaderTypeShift | (more != 0 ? kStreamHeaderContinuation : 0) | data[type];
    bool ok = pad_to(out, 4) && out.put32(header);
    for (const HeaderBit& bit : bits_of(headers[type])) {
      if (ok && (data[type] & bit.mask) != 0) ok = write_entries(entries(bit.entry_first, bit.entry_count), out);
    }
    if (!ok) [[unlikely]] {
      out.clear();
      return GpuStatus::NoMemory;
    }
  }
  return GpuStatus::Ok;
}

}  // namespace hardware::pvr_rogue
