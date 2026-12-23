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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpRender.hpp"

namespace hardware::intel_xelp {

using intel_mem::MemStatus;

namespace {

// 11.2: the validated list (ways).
constexpr XeLpL3Config kValidated[] = {
    {32, 0, 0, 88, false},
    {16, 0, 0, 104, false},
};
constexpr XeLpL3Config kFullWay = {0, 0, 0, 0, true};

// 11.2 entry limits per stage (VS, HS, DS, GS); HS has no minimum.
constexpr uint32_t kMinEntries[kUrbStages] = {XeLpLimits::kUrbMinVs, 0, XeLpLimits::kUrbMinDs, XeLpLimits::kUrbMinGs};
constexpr uint32_t kMaxEntries[kUrbStages] = {XeLpLimits::kUrbMaxVs, XeLpLimits::kUrbMaxHs, XeLpLimits::kUrbMaxDs, XeLpLimits::kUrbMaxGs};
constexpr uint32_t kMaxEntryRows = 1024;   // the 10-bit "entry allocation size" field holds rows - 1

// 11.1 / Commands companion: 3DSTATE_URB_ALLOC_VS, HS, DS, GS.
constexpr uint32_t kUrbAllocHeader[kUrbStages] = {0x78580001, 0x78590001, 0x785a0001, 0x785b0001};

constexpr uint32_t div_round_up(uint64_t n, uint64_t d) { return static_cast<uint32_t>((n + d - 1) / d); }

}  // namespace

// ---------------------------------------------------------------- L3

uint32_t l3_config_count(const XeLpFeatures& features) {
  return features.l3_full_way_only ? 1u : static_cast<uint32_t>(sizeof(kValidated) / sizeof(kValidated[0]));
}

bool l3_config(const XeLpFeatures& features, uint32_t index, XeLpL3Config* out) {
  if (out == nullptr || index >= l3_config_count(features)) [[unlikely]] return false;
  *out = features.l3_full_way_only ? kFullWay : kValidated[index];
  return true;
}

uint32_t l3alloc_value(const XeLpL3Config& c) {
  return (uint32_t{c.urb & 0x7Fu} << 1) | (c.full_way ? 1u << 9 : 0u) | (uint32_t{c.ro & 0x7Fu} << 11) | (uint32_t{c.dc & 0x7Fu} << 18) |
         (uint32_t{c.all & 0x7Fu} << 25);
}

uint32_t urb_bytes(const XeLpFeatures& features, const XeLpL3Config& config) {
  if (config.full_way) return features.urb_kib * 1024u;
  return uint32_t{config.urb} * kL3WayBytesPerBank * features.l3_banks;
}

// ---------------------------------------------------------------- URB

MemStatus urb_layout(uint32_t urb_size, const XeLpUrbRequest& request, XeLpUrbLayout* out) {
  if (out == nullptr || urb_size == 0 || (urb_size % kUrbChunkBytes) != 0) [[unlikely]] return MemStatus::BadArgument;
  const bool* active = request.active;
  if (!active[0] || active[1] != active[2]) [[unlikely]] return MemStatus::BadArgument;   // VS always; HS and DS together
  const uint32_t total_chunks = urb_size / kUrbChunkBytes;
  const uint32_t push_chunks = request.push_constants ? kUrbPushConstantChunks : 0u;
  if (push_chunks >= total_chunks) [[unlikely]] return MemStatus::NoSpace;

  uint32_t granularity[kUrbStages] = {}, min_entries[kUrbStages] = {}, max_entries[kUrbStages] = {};
  uint32_t chunks[kUrbStages] = {}, wants[kUrbStages] = {};
  uint64_t entry_bytes[kUrbStages] = {};
  uint32_t needed_total = 0;
  uint64_t wants_total = 0;
  for (uint32_t s = 0; s < kUrbStages; ++s) {
    if (!active[s]) continue;
    const uint32_t rows = request.entry_rows[s];
    if (rows == 0 || rows > kMaxEntryRows) [[unlikely]] return MemStatus::BadArgument;
    entry_bytes[s] = uint64_t{rows} * 64;
    granularity[s] = rows < 9 ? 8u : 1u;
    // Minimum rounded up to the granularity (one granule for a stage without a minimum); maximum rounded down.
    const uint32_t g = granularity[s];
    min_entries[s] = kMinEntries[s] == 0 ? g : (kMinEntries[s] + g - 1) / g * g;
    uint32_t max = kMaxEntries[s];
    if (s == static_cast<uint32_t>(UrbStage::Gs) && request.wa_18012660806) max = XeLpLimits::kUrbMaxGsWa18012660806;
    max_entries[s] = max / g * g;
    chunks[s] = div_round_up(min_entries[s] * entry_bytes[s], kUrbChunkBytes);
    const uint32_t max_chunks = div_round_up(max_entries[s] * entry_bytes[s], kUrbChunkBytes);
    wants[s] = max_chunks > chunks[s] ? max_chunks - chunks[s] : 0u;
    needed_total += chunks[s];
    wants_total += wants[s];
  }
  if (needed_total > total_chunks - push_chunks) [[unlikely]] return MemStatus::NoSpace;
  // The rest, shared in stage order in proportion to the wants; the last stage that wants any takes what is left.
  uint64_t remaining = total_chunks - push_chunks - needed_total;
  for (uint32_t s = 0; s < kUrbStages; ++s) {
    if (!active[s] || wants[s] == 0 || wants_total == 0) continue;
    const uint64_t share = remaining * wants[s] / wants_total;
    chunks[s] += static_cast<uint32_t>(share);
    remaining -= share;
    wants_total -= wants[s];
  }
  XeLpUrbLayout layout;
  uint32_t next = push_chunks;
  for (uint32_t s = 0; s < kUrbStages; ++s) {
    if (!active[s]) {
      layout.start_chunk[s] = push_chunks;   // (the start of the first chunk, no entries)
      layout.entries[s] = 0;
      layout.entry_rows[s] = 1;
      continue;
    }
    uint64_t entries = uint64_t{chunks[s]} * kUrbChunkBytes / entry_bytes[s];
    entries = entries < max_entries[s] ? entries : max_entries[s];
    entries = entries / granularity[s] * granularity[s];
    layout.start_chunk[s] = next;
    layout.entries[s] = static_cast<uint32_t>(entries);
    layout.entry_rows[s] = request.entry_rows[s];
    next += chunks[s];
  }
  *out = layout;
  return MemStatus::Ok;
}

MemStatus emit_urb_alloc(intel_mem::IntelMemCommandWriter& w, const XeLpUrbLayout& layout) {
  for (uint32_t s = 0; s < kUrbStages; ++s) {
    const uint32_t rows = layout.entry_rows[s];
    if (rows == 0 || rows > kMaxEntryRows || layout.start_chunk[s] > 0xFFu || layout.entries[s] > 0xFFFFu) [[unlikely]]
      return MemStatus::BadArgument;
  }
  if (!w.room(3 * kUrbStages)) [[unlikely]] return MemStatus::NoSpace;
  for (uint32_t s = 0; s < kUrbStages; ++s) {
    const uint32_t start = layout.start_chunk[s];
    const uint32_t dw1 = (layout.entry_rows[s] - 1) | (start << 10) | (start << 21);
    const uint32_t dw2 = layout.entries[s] | (layout.entries[s] << 16);
    const uint32_t packet[3] = {kUrbAllocHeader[s], dw1, dw2};
    if (!w.emit(ArrayView<const uint32_t>(packet, 3))) [[unlikely]] return MemStatus::NoSpace;
  }
  return MemStatus::Ok;
}

DerefBlockSize deref_block_size(bool geometry_shader, bool tessellation, uint32_t vs_entries, uint32_t ds_entries) {
  if (geometry_shader) return DerefBlockSize::PerPoly;
  if (tessellation) return ds_entries >= 324 ? DerefBlockSize::Block32 : DerefBlockSize::PerPoly;
  return vs_entries >= 192 ? DerefBlockSize::Block32 : DerefBlockSize::PerPoly;
}

// ---------------------------------------------------------------- pixel hashing

uint8_t hash_entry(uint32_t period, uint32_t special, uint32_t row, uint32_t column) {
  const uint32_t k = (row + column) % period;
  return static_cast<uint8_t>(k == special ? 2u : (k & 1u));
}

MemStatus pixel_hash(const XeLpTopology& topology, XeLpPixelHash* out) {
  if (out == nullptr) [[unlikely]] return MemStatus::BadArgument;
  uint32_t with[3] = {};   // pipes with 0, 1 and 2 DSS
  for (uint32_t p = 0; p < 3; ++p) ++with[topology.pipe_dss(p)];
  XeLpPixelHash h;
  if (with[2] == 3 || with[0] >= 2) {
    *out = h;   // balanced, or a single populated pipe
    return MemStatus::Ok;
  }
  h.needed = true;
  if (with[2] == 2 && with[0] == 1) {          // 2, 2, 0
    h.two_way_period = 2, h.two_way_special = 2, h.three_way_period = 2, h.three_way_special = 2;
  } else if (with[2] == 1 && with[1] == 1) {   // 2, 1, 0
    h.two_way_period = 3, h.two_way_special = 3, h.three_way_period = 3, h.three_way_special = 3;
  } else if (with[2] == 2 && with[1] == 1) {   // 2, 2, 1: the two-way table is left zero
    h.three_way_period = 5, h.three_way_special = 4;
  } else [[unlikely]] {
    return MemStatus::Invalid;
  }
  *out = h;
  return MemStatus::Ok;
}

MemStatus emit_pixel_hash(intel_mem::IntelMemCommandWriter& w, const XeLpPixelHash& hash) {
  if (!hash.needed) return MemStatus::Ok;
  if (!w.room(kSubsliceHashTableDwords + 2)) [[unlikely]] return MemStatus::NoSpace;
  uint32_t packet[kSubsliceHashTableDwords] = {};
  packet[0] = kSubsliceHashTableHeader;
  packet[1] = 2u;   // slice hash control [0] = TABLE_0, slice table mode = single table
  for (uint32_t row = 0; row < kHashRows; ++row) {
    for (uint32_t column = 0; column < kHashColumns; ++column) {
      if (hash.two_way_period != 0) {
        const uint32_t bit = hash_entry(hash.two_way_period, hash.two_way_special, row, column) & 1u;
        packet[2 + row / 2] |= bit << (16 * (row % 2) + column);
      }
      if (hash.three_way_period != 0) {
        const uint32_t entry = hash_entry(hash.three_way_period, hash.three_way_special, row, column);
        packet[6 + row] |= entry << (2 * column);
      }
    }
  }
  const uint32_t mode[2] = {k3dModeHeader, (1u << 5) | (1u << 21)};
  if (!w.emit(ArrayView<const uint32_t>(packet, kSubsliceHashTableDwords)) || !w.emit(ArrayView<const uint32_t>(mode, 2))) [[unlikely]]
    return MemStatus::NoSpace;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_xelp
