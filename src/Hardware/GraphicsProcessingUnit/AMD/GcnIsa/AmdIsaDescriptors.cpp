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

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaDescriptors.hpp"

namespace hardware::amd_isa {

namespace {

constexpr uint64_t kNumRecordsLimit = 1ull << 45;

// Word-3 fields of the scratch descriptor (family register lists).
constexpr uint32_t kElementSize4 = 1u << 19;        // GFX6-8 ELEMENT_SIZE [20:19] = 1 (4 bytes)
constexpr uint32_t kIndexStrideShift = 21;          // INDEX_STRIDE [22:21]: 0 8, 1 16, 2 32, 3 64
constexpr uint32_t kAddTidEnable = 1u << 23;
constexpr uint32_t kResourceLevel = 1u << 24;       // GFX10/10.3, must be 1
constexpr uint32_t kOobSelectRaw = 3u << 28;        // GFX10+ OOB_SELECT [29:28]

void split_128(uint64_t lo, uint64_t hi, BufferDescriptor* out) {
  out->words[0] = static_cast<uint32_t>(lo);
  out->words[1] = static_cast<uint32_t>(lo >> 32);
  out->words[2] = static_cast<uint32_t>(hi);
  out->words[3] = static_cast<uint32_t>(hi >> 32);
  out->words[4] = 0;
  out->dword_count = 4;
}

// The 45-bit NumRecords split of GFX12.5 and GFX13: [6:0] at bits 63:57, [38:7] in word 2, [44:39] at word 3 [5:0].
constexpr uint64_t num_records_lo(uint64_t n) { return (n & 0x7Full) << 57; }
constexpr uint64_t num_records_hi(uint64_t n) { return ((n >> 7) & 0xFFFF'FFFFull) | ((n >> 39) & 0x3Full) << 32; }

}  // namespace

const char* descriptor_status_name(DescriptorStatus status) {
  switch (status) {
    case DescriptorStatus::Ok: return "ok";
    case DescriptorStatus::NotOnLevel: return "not on level";
    case DescriptorStatus::OutOfRange: return "out of range";
    case DescriptorStatus::NotAllowed: return "not allowed";
  }
  return "?";
}

DescriptorStatus scratch_buffer_descriptor(const IsaTarget& t, uint64_t base, bool wave32, BufferDescriptor* out) {
  if (at_least(t, GfxLevel::Gfx12_5)) [[unlikely]] return DescriptorStatus::NotOnLevel;
  if (wave32 && below(t, GfxLevel::Gfx10)) [[unlikely]] return DescriptorStatus::NotAllowed;
  if (base >= (1ull << 48)) [[unlikely]] return DescriptorStatus::OutOfRange;
  const bool two_bit_swizzle = at_least(t, GfxLevel::Gfx11);
  const uint32_t swizzle = two_bit_swizzle ? 1u << 30 : 1u << 31;
  uint32_t word3 = kAddTidEnable | (wave32 ? 2u : 3u) << kIndexStrideShift;
  if (below(t, GfxLevel::Gfx9)) word3 |= kElementSize4;
  if (t.level == GfxLevel::Gfx10 || t.level == GfxLevel::Gfx10_3) word3 |= kResourceLevel;
  if (at_least(t, GfxLevel::Gfx10)) word3 |= kOobSelectRaw;
  out->words[0] = static_cast<uint32_t>(base);
  out->words[1] = static_cast<uint32_t>(base >> 32) | swizzle;
  out->words[2] = 0xFFFF'FFFFu;
  out->words[3] = word3;
  out->words[4] = 0;
  out->dword_count = 4;
  return DescriptorStatus::Ok;
}

DescriptorStatus gfx125_buffer_descriptor(const IsaTarget& t, const Gfx125BufferArgs& a, BufferDescriptor* out) {
  if (t.level != GfxLevel::Gfx12_5) [[unlikely]] return DescriptorStatus::NotOnLevel;
  if (a.base >= (1ull << 57) || a.num_records >= kNumRecordsLimit || a.flags > 0xF) [[unlikely]] return DescriptorStatus::OutOfRange;
  const uint64_t lo = a.base | num_records_lo(a.num_records);
  const uint64_t hi = num_records_hi(a.num_records) | static_cast<uint64_t>(a.stride_field) << 44 | static_cast<uint64_t>(a.flags) << 60;
  split_128(lo, hi, out);
  return DescriptorStatus::Ok;
}

DescriptorStatus gfx13_buffer_descriptor(const IsaTarget& t, const Gfx13BufferArgs& a, BufferDescriptor* out) {
  if (t.level != GfxLevel::Gfx13) [[unlikely]] return DescriptorStatus::NotOnLevel;
  if (a.base >= (1ull << 48) || a.num_records >= kNumRecordsLimit) [[unlikely]] return DescriptorStatus::OutOfRange;
  if (a.compression_access_mode > 3 || a.stride > 0x3FFF || a.stride_scale > 3 || a.format > 0x7F) [[unlikely]] {
    return DescriptorStatus::OutOfRange;
  }
  uint32_t sel = 0;
  uint32_t shift = 0;
  for (const uint8_t s : a.dst_sel) {
    if (s > 7) [[unlikely]] return DescriptorStatus::OutOfRange;
    sel |= static_cast<uint32_t>(s) << shift;
    shift += 3;
  }
  const uint64_t lo = a.base | num_records_lo(a.num_records);
  // Word 3 above NUM_RECORDS_3: bits 38.. of `hi` are word 3 bits 6.. .
  const uint64_t word3_rest = (a.write_compress_enable ? 1ull : 0ull) << 6 | (a.compression_en ? 1ull : 0ull) << 7 |
                              static_cast<uint64_t>(a.compression_access_mode) << 8 | static_cast<uint64_t>(a.stride) << 12 |
                              static_cast<uint64_t>(a.stride_scale) << 26 | (a.swizzle_enable ? 1ull : 0ull) << 28 |
                              (a.oob_select ? 1ull : 0ull) << 29;
  const uint64_t hi = num_records_hi(a.num_records) | word3_rest << 32;
  split_128(lo, hi, out);
  if (a.formatted) {
    out->words[4] = sel | static_cast<uint32_t>(a.format) << 12;
    out->dword_count = 5;
  }
  return DescriptorStatus::Ok;
}

Optional<uint64_t> buffer_num_records_45(const IsaTarget& t, const BufferDescriptor& d) {
  if (t.level != GfxLevel::Gfx12_5 && t.level != GfxLevel::Gfx13) [[unlikely]] return {};
  return static_cast<uint64_t>(d.words[1] >> 25) | static_cast<uint64_t>(d.words[2]) << 7 | static_cast<uint64_t>(d.words[3] & 0x3Fu) << 39;
}

}  // namespace hardware::amd_isa
