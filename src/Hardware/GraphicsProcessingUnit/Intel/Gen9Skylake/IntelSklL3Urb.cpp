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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklL3Urb.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacketBuilder.hpp"

namespace hardware::intel_skl {

using intel_mem::IntelMemCommands;
using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
namespace cmd = intel_mem::cmd;

namespace {

// 11.1, in ways: SLM, URB, All, DC, RO.
constexpr L3Config kMultiBank[] = {
    {0, 48, 48, 0, 0}, {0, 48, 0, 16, 32}, {0, 32, 0, 16, 48}, {0, 32, 0, 0, 64},
    {0, 32, 64, 0, 0}, {32, 16, 48, 0, 0}, {32, 16, 0, 16, 32}, {32, 16, 0, 32, 16},
};
constexpr L3Config kSingleBank[] = {
    {0, 32, 48, 0, 0}, {0, 32, 0, 8, 40}, {0, 32, 0, 32, 16}, {16, 16, 48, 0, 0}, {16, 16, 0, 40, 8}, {16, 16, 0, 16, 32},
};

constexpr uint32_t kWeightScale = 1u << 16;
constexpr uint32_t kIdleFlush = cmd::kPipeControlCsStall | cmd::kPipeControlRenderTargetCacheFlush | cmd::kPipeControlDepthCacheFlush |
                                cmd::kPipeControlDcFlushEnable;

bool single_bank(const IntelSklLimits& limits) { return limits.l3_banks == 1; }

// Each partition's share of the total, scaled to kWeightScale.
void normalise(const uint32_t (&in)[5], uint32_t (&out)[5]) {
  uint64_t total = 0;
  for (uint32_t v : in) total += v;
  for (uint32_t i = 0; i < 5; ++i) out[i] = total ? static_cast<uint32_t>(uint64_t{in[i]} * kWeightScale / total) : 0;
}

uint32_t ceil_div(uint64_t a, uint64_t b) { return static_cast<uint32_t>((a + b - 1) / b); }

}  // namespace

ArrayView<const L3Config> l3_configs(const IntelSklLimits& limits) {
  if (single_bank(limits)) return ArrayView<const L3Config>(kSingleBank);
  return ArrayView<const L3Config>(kMultiBank);
}

uint32_t l3_way_kib(const IntelSklLimits& limits) { return (single_bank(limits) ? 4u : 2u) * limits.l3_banks; }

const L3Config& default_l3_config(const IntelSklLimits& limits) { return single_bank(limits) ? kSingleBank[0] : kMultiBank[0]; }

const L3Config* choose_l3_config(const IntelSklLimits& limits, const L3Weights& wanted) {
  const uint32_t want_raw[5] = {wanted.slm, wanted.urb, wanted.all, wanted.dc, wanted.ro};
  uint32_t want[5];
  normalise(want_raw, want);
  if ((want_raw[0] | want_raw[1] | want_raw[2] | want_raw[3] | want_raw[4]) == 0) [[unlikely]] return nullptr;
  const bool need_slm = wanted.slm != 0;
  const L3Config* best = nullptr;
  uint64_t best_distance = ~uint64_t{0};
  for (const L3Config& c : l3_configs(limits)) {
    if ((c.slm != 0) != need_slm) continue;
    const uint32_t row_raw[5] = {c.slm, c.urb, c.all, c.dc, c.ro};
    uint32_t row[5];
    normalise(row_raw, row);
    uint64_t distance = 0;
    for (uint32_t i = 0; i < 5; ++i) distance += row[i] > want[i] ? row[i] - want[i] : want[i] - row[i];
    if (distance < best_distance) {
      best_distance = distance;
      best = &c;
    }
  }
  return best;
}

uint32_t l3cntlreg_value(const L3Config& config) {
  return (config.slm ? kL3SlmEnable : 0u) | (uint32_t{config.urb} & kL3WayMask) << kL3UrbShift | (uint32_t{config.ro} & kL3WayMask) << kL3RoShift |
         (uint32_t{config.dc} & kL3WayMask) << kL3DcShift | (uint32_t{config.all} & kL3WayMask) << kL3AllShift;
}

bool l3_config_from_value(const IntelSklLimits& limits, uint32_t value, const L3Config** out) {
  if (!out) [[unlikely]] return false;
  for (const L3Config& c : l3_configs(limits)) {
    if (l3cntlreg_value(c) == value) {
      *out = &c;
      return true;
    }
  }
  return false;
}

MemStatus emit_l3_config(const IntelMemCommands& commands, IntelMemCommandWriter& w, const IntelSklLimits& limits, const L3Config& config,
                         bool pipeline_may_be_busy) {
  const L3Config* listed = nullptr;
  if (!l3_config_from_value(limits, l3cntlreg_value(config), &listed)) [[unlikely]] return MemStatus::BadArgument;
  if (pipeline_may_be_busy) {
    const MemStatus flushed = commands.pipe_control(w, kIdleFlush);
    if (flushed != MemStatus::Ok) [[unlikely]] return flushed;
  }
  return commands.load_register_imm(w, kL3Cntlreg, l3cntlreg_value(config));
}

uint32_t urb_size_kib(const IntelSklLimits& limits, const L3Config& config) {
  uint32_t kib = uint32_t{config.urb} * l3_way_kib(limits);
  kib = kib < kUrbMaxKib ? kib : kUrbMaxKib;
  return limits.design_slices ? kib / limits.design_slices : 0;
}

MemStatus allocate_urb(const IntelSklLimits& limits, uint32_t urb_kib, const UrbRequest& request, UrbAllocation* out) {
  if (!out) [[unlikely]] return MemStatus::BadArgument;
  *out = UrbAllocation{};
  const uint32_t total = urb_kib * 1024 / kUrbChunkBytes;
  const uint32_t push = limits.push_constant_kib * 1024 / kUrbChunkBytes;
  if (total < push) [[unlikely]] return MemStatus::BadArgument;
  out->total_chunks = total;
  out->push_chunks = push;

  uint32_t granularity[kUrbStageCount] = {};
  uint32_t min_entries[kUrbStageCount] = {};
  uint32_t need[kUrbStageCount] = {};
  uint32_t want[kUrbStageCount] = {};
  uint64_t need_total = 0;
  uint64_t want_total = 0;
  for (uint32_t s = 0; s < kUrbStageCount; ++s) {
    if (!request.active[s]) {
      out->entry_rows[s] = 1;
      continue;
    }
    const uint32_t rows = request.entry_rows[s];
    if (rows == 0 || rows > kUrbMaxEntryRows) [[unlikely]] return MemStatus::BadArgument;
    out->entry_rows[s] = rows;
    const uint32_t bytes = rows * kUrbRowBytes;
    // Step 1: granularity 8 below 9 rows, else 1; the minimum rounded up to it, at least one granule.
    granularity[s] = rows < 9 ? 8 : 1;
    const uint32_t g = granularity[s];
    uint32_t m = (limits.urb_min[s] + g - 1) / g * g;
    m = m ? m : g;
    min_entries[s] = m;
    // Step 2.
    need[s] = ceil_div(uint64_t{m} * bytes, kUrbChunkBytes);
    const uint32_t max_chunks = ceil_div(uint64_t{limits.urb_max[s]} * bytes, kUrbChunkBytes);
    want[s] = max_chunks > need[s] ? max_chunks - need[s] : 0;
    need_total += need[s];
    want_total += want[s];
  }
  if (need_total > total - push) [[unlikely]] return MemStatus::NoSpace;

  // Step 3: what remains after the push constants and the needs, shared in proportion to the wants; the rest to the GS.
  const uint64_t remaining = total - push - need_total;
  uint64_t given = 0;
  for (uint32_t s = 0; s < kUrbStageCount; ++s) {
    const uint64_t extra = want_total ? remaining * want[s] / want_total : 0;
    out->chunks[s] = need[s] + static_cast<uint32_t>(extra);
    given += extra;
  }
  out->chunks[kUrbGs] += static_cast<uint32_t>(remaining - given);

  // Step 4: entries from the chunks, clamped to the maximum, rounded down to the granularity.
  for (uint32_t s = 0; s < kUrbStageCount; ++s) {
    if (!request.active[s]) continue;
    const uint32_t bytes = out->entry_rows[s] * kUrbRowBytes;
    uint32_t entries = static_cast<uint32_t>(uint64_t{out->chunks[s]} * kUrbChunkBytes / bytes);
    entries = entries < limits.urb_max[s] ? entries : limits.urb_max[s];
    entries = entries / granularity[s] * granularity[s];
    if (entries < min_entries[s]) [[unlikely]] return MemStatus::NoSpace;
    out->entries[s] = entries;
  }

  // Step 5: each stage follows the previous one from the end of the push constants; a stage without entries starts at the first.
  uint32_t next = push;
  for (uint32_t s = 0; s < kUrbStageCount; ++s) {
    out->start[s] = out->entries[s] ? next : push;
    next += out->chunks[s];
  }
  return MemStatus::Ok;
}

MemStatus emit_urb(IntelMemCommandWriter& w, const UrbAllocation& a) {
  for (uint32_t s = 0; s < kUrbStageCount; ++s)
    if (a.entry_rows[s] == 0 || a.entry_rows[s] > kUrbMaxEntryRows) [[unlikely]] return MemStatus::BadArgument;
  PacketBuilder b(w);
  if (b.begin<packet::State3dUrbVs>()) {
    b.set(packet::State3dUrbVs::kVsUrbStartingAddress, a.start[kUrbVs]);
    b.set(packet::State3dUrbVs::kVsUrbEntryAllocationSize, a.entry_rows[kUrbVs] - 1);
    b.set(packet::State3dUrbVs::kVsNumberOfUrbEntries, a.entries[kUrbVs]);
  }
  if (b.begin<packet::State3dUrbHs>()) {
    b.set(packet::State3dUrbHs::kHsUrbStartingAddress, a.start[kUrbHs]);
    b.set(packet::State3dUrbHs::kHsUrbEntryAllocationSize, a.entry_rows[kUrbHs] - 1);
    b.set(packet::State3dUrbHs::kHsNumberOfUrbEntries, a.entries[kUrbHs]);
  }
  if (b.begin<packet::State3dUrbDs>()) {
    b.set(packet::State3dUrbDs::kDsUrbStartingAddress, a.start[kUrbDs]);
    b.set(packet::State3dUrbDs::kDsUrbEntryAllocationSize, a.entry_rows[kUrbDs] - 1);
    b.set(packet::State3dUrbDs::kDsNumberOfUrbEntries, a.entries[kUrbDs]);
  }
  if (b.begin<packet::State3dUrbGs>()) {
    b.set(packet::State3dUrbGs::kGsUrbStartingAddress, a.start[kUrbGs]);
    b.set(packet::State3dUrbGs::kGsUrbEntryAllocationSize, a.entry_rows[kUrbGs] - 1);
    b.set(packet::State3dUrbGs::kGsNumberOfUrbEntries, a.entries[kUrbGs]);
  }
  return b.status();
}

MemStatus emit_push_constant_alloc(IntelMemCommandWriter& w, const IntelSklLimits& limits, const PushConstantSplit& split) {
  uint32_t sum = 0;
  for (uint8_t kib : split.kib) sum += kib;
  if (sum > limits.push_constant_kib) [[unlikely]] return MemStatus::BadArgument;
  uint32_t offset[kPushStageCount] = {};
  uint32_t next = 0;
  for (uint32_t s = 0; s < kPushStageCount; ++s) {
    offset[s] = split.kib[s] ? next : 0;
    next += split.kib[s];
  }
  PacketBuilder b(w);
  if (b.begin<packet::State3dPushConstantAllocVs>()) {
    b.set(packet::State3dPushConstantAllocVs::kConstantBufferOffset, offset[kPushVs]);
    b.set(packet::State3dPushConstantAllocVs::kConstantBufferSize, split.kib[kPushVs]);
  }
  if (b.begin<packet::State3dPushConstantAllocHs>()) {
    b.set(packet::State3dPushConstantAllocHs::kConstantBufferOffset, offset[kPushHs]);
    b.set(packet::State3dPushConstantAllocHs::kConstantBufferSize, split.kib[kPushHs]);
  }
  if (b.begin<packet::State3dPushConstantAllocDs>()) {
    b.set(packet::State3dPushConstantAllocDs::kConstantBufferOffset, offset[kPushDs]);
    b.set(packet::State3dPushConstantAllocDs::kConstantBufferSize, split.kib[kPushDs]);
  }
  if (b.begin<packet::State3dPushConstantAllocGs>()) {
    b.set(packet::State3dPushConstantAllocGs::kConstantBufferOffset, offset[kPushGs]);
    b.set(packet::State3dPushConstantAllocGs::kConstantBufferSize, split.kib[kPushGs]);
  }
  if (b.begin<packet::State3dPushConstantAllocPs>()) {
    b.set(packet::State3dPushConstantAllocPs::kConstantBufferOffset, offset[kPushPs]);
    b.set(packet::State3dPushConstantAllocPs::kConstantBufferSize, split.kib[kPushPs]);
  }
  return b.status();
}

}  // namespace hardware::intel_skl
