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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8L3Urb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8PipeControl.hpp"

namespace hardware::intel_gen8 {
namespace {

// 11.3, rows 1 to 8; the SLM column of rows 6 to 8 is filled in per platform.
constexpr Gen8L3Config kRows[kL3ConfigCount] = {
    {0, 48, 48, 0, 0}, {0, 48, 0, 16, 32}, {0, 32, 0, 16, 48}, {0, 32, 0, 0, 64},
    {0, 32, 64, 0, 0}, {1, 16, 48, 0, 0},  {1, 16, 0, 16, 32}, {1, 16, 0, 32, 16},
};

constexpr uint32_t ceil_div(uint64_t a, uint64_t b) { return static_cast<uint32_t>((a + b - 1) / b); }

}  // namespace

bool IntelGen8L3Urb::config(uint32_t row, Gen8Platform platform, Gen8L3Config* out) {
  if (row == 0 || row > kL3ConfigCount) [[unlikely]] return false;
  Gen8L3Config c = kRows[row - 1];
  if (c.slm != 0) c.slm = platform == Gen8Platform::Cherryview ? 32 : 24;
  *out = c;
  return true;
}

bool IntelGen8L3Urb::cntlreg(const Gen8L3Config& c, uint32_t* value) {
  if (c.urb > 127 || c.all > 127 || c.dc > 127 || c.ro > 127) [[unlikely]] return false;
  if (c.all != 0 && (c.dc != 0 || c.ro != 0)) [[unlikely]] return false;
  *value = (c.slm != 0 ? 1u : 0u) | (c.urb << 1) | (c.ro << 11) | (c.dc << 18) | (c.all << 25);
  return true;
}

uint32_t IntelGen8L3Urb::way_bytes(const Gen8DeviceInfo& device) { return (2u << 10) * gen8_limits(device).l3_banks; }

uint32_t IntelGen8L3Urb::urb_bytes(const Gen8DeviceInfo& device, const Gen8L3Config& config) { return config.urb * way_bytes(device); }

MemStatus IntelGen8L3Urb::emit_change(IntelMemCommandWriter& w, uint32_t cntlreg_value) {
  if (!w.room(6 * 3 + 3)) [[unlikely]] return MemStatus::NoSpace;
  const PipeControl flush{pc::kDcFlush | pc::kCsStall, 0, 0};
  MemStatus s = IntelGen8PipeControl::emit_checked(w, flush, Gen8Pipeline::Render3D, 0);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const PipeControl invalidate{pc::kTextureCacheInvalidate | pc::kConstantCacheInvalidate | pc::kInstructionCacheInvalidate |
                                   pc::kStateCacheInvalidate,
                               0, 0};
  if ((s = IntelGen8PipeControl::emit_checked(w, invalidate, Gen8Pipeline::Render3D, 0)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = IntelGen8PipeControl::emit_checked(w, flush, Gen8Pipeline::Render3D, 0)) != MemStatus::Ok) [[unlikely]] return s;
  const uint32_t lri[3] = {hw::mi_lri_header(1, false), hw::kL3cntlreg, cntlreg_value};
  return w.emit(ArrayView<const uint32_t>(lri)) ? MemStatus::Ok : MemStatus::NoSpace;
}

uint32_t Gen8UrbAllocation::dw1(Gen8Stage s) const {
  const Gen8UrbStage& st = stage[static_cast<uint32_t>(s) & 3u];
  return (st.start << 25) | ((st.entry_size - 1) << 16) | st.entries;
}

MemStatus allocate_urb(const Gen8Limits& limits, uint32_t urb_bytes, const Gen8UrbStageRequest (&stages)[4], Gen8UrbAllocation* out) {
  if (!stages[0].enabled) [[unlikely]] return MemStatus::BadArgument;
  if (stages[1].enabled != stages[2].enabled) [[unlikely]] return MemStatus::BadArgument;   // HS and DS come together
  for (const Gen8UrbStageRequest& r : stages)
    if (r.enabled && (r.entry_size == 0 || r.entry_size > 512)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t total_chunks = urb_bytes / kUrbChunkBytes;
  if (total_chunks <= kPushConstantChunks || total_chunks > 128) [[unlikely]] return MemStatus::BadArgument;   // 7-bit start field
  const uint32_t available = total_chunks - kPushConstantChunks;
  const bool tessellation = stages[1].enabled;

  uint32_t granularity[4] = {}, min_entries[4] = {}, min_chunks[4] = {}, want_chunks[4] = {}, max_entries[4] = {};
  uint32_t total_min = 0;
  uint64_t total_want = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    if (!stages[i].enabled) continue;
    const uint32_t size = stages[i].entry_size;
    const uint64_t entry_bytes = uint64_t{size} * 64;
    const uint32_t g = size < 9 ? 8u : 1u;
    granularity[i] = g;
    uint32_t minimum = limits.min_urb_entries[i];
    if (i == 0 && tessellation && minimum < kUrbVsMinWithTessellation) minimum = kUrbVsMinWithTessellation;
    if (minimum == 0) minimum = 1;   // an enabled stage needs an entry
    minimum = (minimum + g - 1) / g * g;
    const uint32_t maximum = limits.max_urb_entries[i] / g * g;
    if (minimum > maximum) [[unlikely]] return MemStatus::BadArgument;
    min_entries[i] = minimum;
    max_entries[i] = maximum;
    min_chunks[i] = ceil_div(uint64_t{minimum} * entry_bytes, kUrbChunkBytes);
    const uint32_t max_chunks = ceil_div(uint64_t{maximum} * entry_bytes, kUrbChunkBytes);
    want_chunks[i] = max_chunks - min_chunks[i];
    total_min += min_chunks[i];
    total_want += want_chunks[i];
  }
  if (total_min > available) [[unlikely]] return MemStatus::NoSpace;

  uint32_t chunks[4] = {};
  const uint32_t remaining = available - total_min;
  uint32_t handed = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    if (!stages[i].enabled) continue;
    uint32_t extra = want_chunks[i];
    if (total_want > remaining) extra = static_cast<uint32_t>(uint64_t{remaining} * want_chunks[i] / total_want);
    chunks[i] = min_chunks[i] + extra;
    handed += extra;
  }
  // Rounding left chunks over: hand them out in stage order to stages that can still use them.
  for (uint32_t i = 0; i < 4 && handed < remaining; ++i) {
    if (!stages[i].enabled) continue;
    const uint32_t room = min_chunks[i] + want_chunks[i] - chunks[i];
    const uint32_t give = room < remaining - handed ? room : remaining - handed;
    chunks[i] += give;
    handed += give;
  }

  Gen8UrbAllocation a;
  uint32_t start = kPushConstantChunks;
  for (uint32_t i = 0; i < 4; ++i) {
    Gen8UrbStage& st = a.stage[i];
    st.start = start;
    if (!stages[i].enabled) {
      st.start = kPushConstantChunks;   // disabled: 0 entries at the first stage's start
      continue;
    }
    const uint64_t entry_bytes = uint64_t{stages[i].entry_size} * 64;
    uint32_t entries = static_cast<uint32_t>(uint64_t{chunks[i]} * kUrbChunkBytes / entry_bytes);
    entries = entries > max_entries[i] ? max_entries[i] : entries;
    entries = entries / granularity[i] * granularity[i];
    if (entries < min_entries[i]) [[unlikely]] return MemStatus::Invalid;   // cannot happen: min_chunks holds the minimum
    st.entries = entries;
    st.entry_size = stages[i].entry_size;
    start += chunks[i];
  }
  *out = a;
  return MemStatus::Ok;
}

Gen8PushConstantSplit push_constant_split() {
  Gen8PushConstantSplit s{};
  for (uint32_t i = 0; i < 4; ++i) {
    s.offset_kib[i] = 6 * i;
    s.size_kib[i] = 6;
  }
  s.offset_kib[4] = 24;
  s.size_kib[4] = 8;
  return s;
}

}  // namespace hardware::intel_gen8
