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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Urb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Layouts.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

namespace u7 = layout::gen7::gfx3dstate_urb_vs;
namespace u75 = layout::gen75::gfx3dstate_urb_vs;
namespace p7 = layout::gen7::gfx3dstate_push_constant_alloc_vs;
namespace p75 = layout::gen75::gfx3dstate_push_constant_alloc_vs;

constexpr uint32_t kUrbHeaders[kUrbStageCount] = {layout::gen7::gfx3dstate_urb_vs::kHeader, layout::gen7::gfx3dstate_urb_hs::kHeader,
                                                   layout::gen7::gfx3dstate_urb_ds::kHeader, layout::gen7::gfx3dstate_urb_gs::kHeader};
constexpr uint32_t kPushHeaders[kPushStageCount] = {
    layout::gen7::gfx3dstate_push_constant_alloc_vs::kHeader, layout::gen7::gfx3dstate_push_constant_alloc_hs::kHeader,
    layout::gen7::gfx3dstate_push_constant_alloc_ds::kHeader, layout::gen7::gfx3dstate_push_constant_alloc_gs::kHeader,
    layout::gen7::gfx3dstate_push_constant_alloc_ps::kHeader};
static_assert(kUrbHeaders[kUrbVs] == 0x78300000u && kUrbHeaders[kUrbGs] == 0x78330000u);
static_assert(kPushHeaders[kPushVs] == 0x79120000u && kPushHeaders[kPushPs] == 0x79160000u);
static_assert(layout::gen75::gfx3dstate_urb_gs::kHeader == kUrbHeaders[kUrbGs] &&
              layout::gen75::gfx3dstate_push_constant_alloc_ps::kHeader == kPushHeaders[kPushPs]);
// Every one of these commands is two dwords with a length bias of 2: DW0 is the header itself.
static_assert(u7::kDwords == 2 && u7::kBias == 2 && p7::kDwords == 2 && p7::kBias == 2);
// The stage commands share the VS layout (the HS, DS and GS fields sit at the same places).
static_assert(layout::gen7::gfx3dstate_urb_gs::kGsUrbStartingAddress.mask() == u7::kVsUrbStartingAddress.mask() &&
              layout::gen75::gfx3dstate_urb_gs::kGsUrbStartingAddress.mask() == u75::kVsUrbStartingAddress.mask());

uint64_t div_round_up(uint64_t a, uint64_t b) { return (a + b - 1) / b; }

// Chunks needed for `entries` entries of `size` 64-byte units.
uint32_t chunks_for(uint32_t entries, uint32_t size) {
  return static_cast<uint32_t>(div_round_up(uint64_t{entries} * size * kUrbEntryUnitBytes, kUrbChunkBytes));
}

template <typename Writer>
[[nodiscard]] MemStatus commit(intel_mem::IntelMemCommandWriter& writer, const Writer& local, IntelGen7PipeControl& pipe_control,
                               const IntelGen7PipeControl& counter) {
  if (!local.ok() || !writer.room(local.count())) [[unlikely]] return MemStatus::NoSpace;
  if (!writer.emit(ArrayView<const uint32_t>(local.written()))) [[unlikely]] return MemStatus::NoSpace;
  pipe_control = counter;
  return MemStatus::Ok;
}

PipeControlRequest scratch_write(uint32_t flags, const ScratchTarget& scratch) {
  PipeControlRequest r;
  r.flags = flags;
  r.post = PostSync::WriteImmediate;
  r.address = scratch.address;
  r.ggtt = scratch.ggtt;
  r.data = 0;
  return r;
}

}  // namespace

MemStatus allocate_urb(const Gen7Variant& variant, const UrbRequest& request, UrbAllocation* out) {
  if (!request.active[kUrbVs]) [[unlikely]] return MemStatus::BadArgument;
  if (request.urb_kib == 0 || request.urb_kib % 8 != 0) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t s = 0; s < kUrbStageCount; ++s)
    if (request.active[s] && (request.entry_size[s] == 0 || request.entry_size[s] > kUrbMaxEntrySize)) [[unlikely]]
      return MemStatus::BadArgument;

  const doc::UrbLimits& limits = urb_limits(variant);
  // Step 1.
  const uint32_t urb_chunks = request.urb_kib / 8;
  const uint32_t push_chunks = push_constant_kib(variant) / 8;

  // Steps 2 to 4.
  uint32_t granularity[kUrbStageCount], chunks[kUrbStageCount], wants[kUrbStageCount];
  uint32_t size[kUrbStageCount];
  uint64_t chunk_sum = 0, total_wants = 0;
  for (uint32_t s = 0; s < kUrbStageCount; ++s) {
    const bool active = request.active[s];
    size[s] = active ? request.entry_size[s] : 1u;
    granularity[s] = size[s] < 9 ? 8u : 1u;
    uint32_t minimum = active ? limits.min_entries[s] : 0u;
    if (active && s == kUrbHs && minimum < 1) minimum = 1;
    minimum = (minimum + granularity[s] - 1) / granularity[s] * granularity[s];
    if (active && minimum == 0) minimum = granularity[s];
    chunks[s] = active ? chunks_for(minimum, size[s]) : 0u;
    wants[s] = active ? chunks_for(limits.max_entries[s], size[s]) - chunks[s] : 0u;
    chunk_sum += chunks[s];
    total_wants += wants[s];
  }
  if (uint64_t{push_chunks} + chunk_sum > urb_chunks) [[unlikely]] return MemStatus::NoSpace;

  // Step 5: share out what is left in proportion to what each stage wants, VS, HS and DS first, the rest to GS.
  uint64_t free_chunks = urb_chunks - push_chunks - chunk_sum;
  uint64_t remaining = free_chunks < total_wants ? free_chunks : total_wants;
  for (uint32_t s = kUrbVs; s <= kUrbDs; ++s) {
    if (total_wants == 0) break;
    // round(wants x remaining / total_wants), halves up.
    const uint64_t extra = (2 * uint64_t{wants[s]} * remaining + total_wants) / (2 * total_wants);
    chunks[s] += static_cast<uint32_t>(extra);
    remaining -= extra;
    total_wants -= wants[s];
  }
  if (request.active[kUrbGs]) chunks[kUrbGs] += static_cast<uint32_t>(remaining);

  // Steps 6 and 7.
  UrbAllocation a;
  uint32_t next = push_chunks;
  for (uint32_t s = 0; s < kUrbStageCount; ++s) {
    a.entry_size[s] = size[s];
    a.chunks[s] = chunks[s];
    if (!request.active[s]) {
      a.entries[s] = 0;
      a.start[s] = push_chunks;
      continue;
    }
    uint32_t entries = static_cast<uint32_t>(uint64_t{chunks[s]} * kUrbChunkBytes / (uint64_t{size[s]} * kUrbEntryUnitBytes));
    if (entries > limits.max_entries[s]) entries = limits.max_entries[s];
    entries = entries / granularity[s] * granularity[s];
    a.entries[s] = entries;
    if (entries == 0) {
      a.start[s] = push_chunks;
      continue;
    }
    a.start[s] = next;
    next += chunks[s];
  }
  const layout::Field start_field = variant.hsw() ? u75::kVsUrbStartingAddress : u7::kVsUrbStartingAddress;
  for (uint32_t s = 0; s < kUrbStageCount; ++s)
    if (!start_field.fits(a.start[s]) || !u7::kVsNumberOfUrbEntries.fits(a.entries[s])) [[unlikely]] return MemStatus::Invalid;
  *out = a;
  return MemStatus::Ok;
}

uint32_t push_constant_kib(const Gen7Variant& variant) { return facts(variant).push_constant_kib; }

uint32_t push_constant_granularity_kib(const Gen7Variant& variant) { return variant.hsw() && variant.tier == 3 ? 2u : 1u; }

PushConstantAllocation default_push_constants(const Gen7Variant& variant) {
  const uint32_t space = push_constant_kib(variant), granularity = push_constant_granularity_kib(variant);
  const uint32_t fifth = space / 5 / granularity * granularity;
  PushConstantAllocation a;
  uint32_t offset = 0;
  for (uint32_t s = kPushVs; s <= kPushGs; ++s) {
    a.offset_kib[s] = static_cast<uint8_t>(offset);
    a.size_kib[s] = static_cast<uint8_t>(fifth);
    offset += fifth;
  }
  a.offset_kib[kPushPs] = static_cast<uint8_t>(offset);
  a.size_kib[kPushPs] = static_cast<uint8_t>(space - offset);
  return a;
}

MemStatus check_push_constants(const Gen7Variant& variant, const PushConstantAllocation& a) {
  const uint32_t space = push_constant_kib(variant), granularity = push_constant_granularity_kib(variant);
  const layout::Field size_field = variant.hsw() ? p75::kConstantBufferSize : p7::kConstantBufferSize;
  const layout::Field offset_field = variant.hsw() ? p75::kConstantBufferOffset : p7::kConstantBufferOffset;
  for (uint32_t s = 0; s < kPushStageCount; ++s) {
    const uint32_t offset = a.offset_kib[s], size = a.size_kib[s];
    if (offset % granularity != 0 || size % granularity != 0) [[unlikely]] return MemStatus::BadArgument;
    if (size > space || offset > space - size) [[unlikely]] return MemStatus::BadArgument;
    if (!size_field.fits(size) || !offset_field.fits(offset)) [[unlikely]] return MemStatus::BadArgument;
    if (size == 0) continue;
    for (uint32_t t = 0; t < s; ++t) {
      const uint32_t o2 = a.offset_kib[t], s2 = a.size_kib[t];
      if (s2 != 0 && offset < o2 + s2 && o2 < offset + size) [[unlikely]] return MemStatus::BadArgument;
    }
  }
  return MemStatus::Ok;
}

MemStatus emit_vs_state_workaround(intel_mem::IntelMemCommandWriter& writer, IntelGen7PipeControl& pipe_control,
                                   const Gen7Variant& variant, const ScratchTarget& scratch) {
  if (!variant.ivb()) return MemStatus::Ok;
  return pipe_control.emit(writer, scratch_write(pc::kDepthStall, scratch));
}

MemStatus emit_urb(intel_mem::IntelMemCommandWriter& writer, IntelGen7PipeControl& pipe_control, const Gen7Variant& variant,
                   const UrbAllocation& a, const ScratchTarget& scratch) {
  const layout::Field start_field = variant.hsw() ? u75::kVsUrbStartingAddress : u7::kVsUrbStartingAddress;
  uint32_t dw1[kUrbStageCount];
  for (uint32_t s = 0; s < kUrbStageCount; ++s) {
    if (a.entry_size[s] == 0 || a.entry_size[s] > kUrbMaxEntrySize) [[unlikely]] return MemStatus::Invalid;
    if (!start_field.fits(a.start[s]) || !u7::kVsNumberOfUrbEntries.fits(a.entries[s])) [[unlikely]] return MemStatus::Invalid;
    dw1[s] = start_field.place(a.start[s]) | u7::kVsUrbEntryAllocationSize.place(a.entry_size[s] - 1) |
             u7::kVsNumberOfUrbEntries.place(a.entries[s]);
  }
  uint32_t staging[kUrbSequenceMaxDwords];
  intel_mem::IntelMemCommandWriter local{ArrayView<uint32_t>(staging)};
  IntelGen7PipeControl counter = pipe_control;
  const MemStatus status = emit_vs_state_workaround(local, counter, variant, scratch);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  for (uint32_t s = 0; s < kUrbStageCount; ++s) {
    if (!local.emit(kUrbHeaders[s]) || !local.emit(dw1[s])) [[unlikely]] return MemStatus::NoSpace;
  }
  return commit(writer, local, pipe_control, counter);
}

MemStatus emit_push_constants(intel_mem::IntelMemCommandWriter& writer, IntelGen7PipeControl& pipe_control, const Gen7Variant& variant,
                              const PushConstantAllocation& a, const ScratchTarget& scratch) {
  const MemStatus checked = check_push_constants(variant, a);
  if (checked != MemStatus::Ok) [[unlikely]] return checked;
  const layout::Field size_field = variant.hsw() ? p75::kConstantBufferSize : p7::kConstantBufferSize;
  const layout::Field offset_field = variant.hsw() ? p75::kConstantBufferOffset : p7::kConstantBufferOffset;
  uint32_t staging[kPushSequenceMaxDwords];
  intel_mem::IntelMemCommandWriter local{ArrayView<uint32_t>(staging)};
  IntelGen7PipeControl counter = pipe_control;
  for (uint32_t s = 0; s < kPushStageCount; ++s) {
    if (!local.emit(kPushHeaders[s]) || !local.emit(offset_field.place(a.offset_kib[s]) | size_field.place(a.size_kib[s]))) [[unlikely]]
      return MemStatus::NoSpace;
  }
  if (variant.ivb()) {
    const MemStatus s = counter.emit(local, scratch_write(pc::kCsStall, scratch));
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  return commit(writer, local, pipe_control, counter);
}

}  // namespace hardware::intel_gen7
