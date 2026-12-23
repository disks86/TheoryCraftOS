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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwif.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::pvr_rogue {
namespace {

using streams::Entry;
using streams::EntryKind;
using streams::HeaderBit;
using streams::HeaderType;
using streams::StreamDef;
using streams::StreamKind;

// The destination sizes the document gives are those of the generated firmware-interface layouts.
static_assert(streams::kStreams[0].dest_bytes == fwif::RogueFwifCmdGeom::kSize);
static_assert(streams::kStreams[1].dest_bytes == fwif::RogueFwifCmdFrag::kSize);
static_assert(streams::kStreams[2].dest_bytes == fwif::RogueFwifCmdCompute::kSize);
static_assert(streams::kStreams[3].dest_bytes == fwif::RogueFwifCmdTransfer::kSize);
static_assert(streams::kStreams[4].dest_bytes == fwif::RogueFwifGeomRegistersCaswitch::kSize);
static_assert(streams::kStreams[5].dest_bytes == fwif::RogueFwifCdmRegistersCswitch::kSize);

const StreamDef& def_of(StreamKind kind) { return ArrayView<const StreamDef>(streams::kStreams)[static_cast<uint32_t>(kind)]; }
ArrayView<const Entry> entries(uint32_t first, uint32_t count) { return ArrayView<const Entry>(streams::kEntries).subview(first, count); }
ArrayView<const HeaderType> headers_of(const StreamDef& def) { return ArrayView<const HeaderType>(streams::kHeaders).subview(def.header_first, def.header_count); }
ArrayView<const HeaderBit> bits_of(const HeaderType& header) { return ArrayView<const HeaderBit>(streams::kBits).subview(header.bit_first, header.bit_count); }

constexpr uint64_t alignment_of(EntryKind kind) { return kind == EntryKind::U32 ? 4 : 8; }

// Copies the present entries of `list` from `stream` at *position (each aligned first) into `dest`; every entry must end at or before `limit`.
bool process_entries(ArrayView<const Entry> list, const PvrRogueDeviceInfo& info, ConstByteView stream, uint64_t limit, uint64_t* position, ByteView dest) {
  for (const Entry& entry : list) {
    if (entry.offset >= dest.size()) [[unlikely]] return false;
    if (!stream_entry_present(entry, info)) continue;
    const uint64_t align = alignment_of(entry.kind);
    const uint64_t at = (*position + align - 1) & ~(align - 1);
    if (at > limit || entry.bytes > limit - at) [[unlikely]] return false;
    ConstByteView source;
    ByteView target;
    if (!stream.try_subview(at, entry.bytes, &source) || !dest.try_subview(entry.offset, entry.bytes, &target)) [[unlikely]] return false;
    if (!target.copy_from(source)) [[unlikely]] return false;   // little-endian values copied as they are (the firmware is little-endian too)
    *position = at + entry.bytes;
  }
  return true;
}

bool process_extensions(const StreamDef& def, const PvrRogueDeviceInfo& info, ConstByteView stream, uint64_t position, ByteView dest, StreamKind kind) {
  const ArrayView<const HeaderType> headers = headers_of(def);
  uint32_t musthave[8] = {};
  for (uint32_t type = 0; type < headers.size() && type < 8; ++type) musthave[type] = stream_musthave_mask(kind, type, info);
  uint32_t header = 0;
  do {
    position = (position + 3) & ~uint64_t{3};
    ConstByteView word;
    if (!stream.try_subview(position, 4, &word)) [[unlikely]] return false;
    header = ByteReader(word).le32();
    position += 4;
    const uint32_t type = header >> kStreamHeaderTypeShift;
    const uint32_t data = header & kStreamHeaderDataMask;
    if (type >= headers.size()) [[unlikely]] return false;
    const HeaderType& definition = headers[type];
    if ((data & ~definition.valid_mask) != 0) [[unlikely]] return false;
    musthave[type] &= ~data;
    for (const HeaderBit& bit : bits_of(definition)) {
      if ((data & bit.mask) == 0) continue;
      if (!has_uapi_quirk(info, bit.quirk)) [[unlikely]] return false;
      if (!process_entries(entries(bit.entry_first, bit.entry_count), info, stream, stream.size(), &position, dest)) [[unlikely]] return false;
    }
  } while ((header & kStreamHeaderContinuation) != 0);
  for (uint32_t mask : musthave) {
    if (mask != 0) [[unlikely]] return false;   // a must-have bit of this core was not sent
  }
  return true;
}

}  // namespace

uint32_t stream_dest_bytes(StreamKind kind) { return def_of(kind).dest_bytes; }

bool stream_entry_present(const Entry& entry, const PvrRogueDeviceInfo& info) {
  switch (entry.condition) {
    case streams::Condition::Always: return true;
    case streams::Condition::Feature: return info.has(entry.feature);
    case streams::Condition::FbCdcZlsSetup: return info.requires_fb_cdc_zls_setup();
    case streams::Condition::CdmUserModeQueue: return info.cdm_user_mode_queue();
    case streams::Condition::NotCdmUserModeQueue: return !info.cdm_user_mode_queue();
  }
  return false;
}

bool has_uapi_quirk(const PvrRogueDeviceInfo& info, uint32_t brn) {
  const ReportedQuirks reported = info.reported_quirks();
  for (uint32_t i = 0; i < reported.count && i < 5; ++i) {
    if (reported.numbers[i] == brn) return true;
  }
  return false;
}

uint32_t stream_musthave_mask(StreamKind kind, uint32_t type, const PvrRogueDeviceInfo& info) {
  const ArrayView<const HeaderType> headers = headers_of(def_of(kind));
  if (type >= headers.size()) return 0;
  const ReportedQuirks reported = info.reported_quirks();
  uint32_t mask = 0;
  for (const HeaderBit& bit : bits_of(headers[type])) {
    for (uint32_t i = 0; i < reported.musthave_count && i < 5; ++i) mask |= reported.numbers[i] == bit.quirk ? bit.mask : 0;
  }
  return mask;
}

GpuStatus process_stream(StreamKind kind, const PvrRogueDeviceInfo& info, ConstByteView stream, ByteView dest) {
  if (static_cast<uint32_t>(kind) >= static_cast<uint32_t>(StreamKind::Count)) [[unlikely]] return GpuStatus::Invalid;
  const StreamDef& def = def_of(kind);
  if (dest.size() != def.dest_bytes) [[unlikely]] return GpuStatus::Invalid;
  dest.fill(0);
  if (stream.size() < 8) [[unlikely]] return GpuStatus::Invalid;
  ByteReader head(stream.first(8));
  const uint32_t main_length = head.le32();
  const uint32_t padding = head.le32();
  if (main_length < 8 || main_length > stream.size() || padding != 0) [[unlikely]] return GpuStatus::Invalid;
  uint64_t position = 8;
  bool ok = process_entries(entries(def.main_first, def.main_count), info, stream, main_length, &position, dest);
  if (ok) {
    if (position < stream.size()) {
      ok = process_extensions(def, info, stream, position, dest, kind);
    } else {
      for (uint32_t type = 0; type < def.header_count; ++type) ok &= stream_musthave_mask(kind, type, info) == 0;
    }
  }
  if (!ok) [[unlikely]] {
    dest.fill(0);
    return GpuStatus::Invalid;
  }
  return GpuStatus::Ok;
}

}  // namespace hardware::pvr_rogue
