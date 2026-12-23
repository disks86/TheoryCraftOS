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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Urb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Pack.hpp"

namespace hardware::intel_gen4 {

namespace {
struct Counts {
  uint32_t vs, gs, clip, sf, cs;
};
constexpr Counts kTablePreferred{32, 8, 10, 8, 4};
constexpr Counts kMinimum{16, 4, 5, 1, 1};

Counts chip_preferred(Group group) {
  Counts c = kTablePreferred;
  if (is_g4x(group)) c.vs = 64;
  if (group == Group::Ironlake) {
    c.vs = 128;
    c.sf = 48;
  }
  return c;
}

bool place(const Counts& c, const UrbSizes& s, uint32_t urb_rows, UrbLayout* out) {
  // All terms are small (counts <= 128, rows <= 32): no overflow in 32 bits.
  const uint32_t gs_start = c.vs * s.vs_rows;
  const uint32_t clip_start = gs_start + c.gs * s.vs_rows;
  const uint32_t sf_start = clip_start + c.clip * s.vs_rows;
  const uint32_t cs_start = sf_start + c.sf * s.sf_rows;
  if (cs_start + c.cs * s.cs_rows > urb_rows) return false;
  out->nr_vs = c.vs;
  out->nr_gs = c.gs;
  out->nr_clip = c.clip;
  out->nr_sf = c.sf;
  out->nr_cs = c.cs;
  out->vs_rows = s.vs_rows;
  out->sf_rows = s.sf_rows;
  out->cs_rows = s.cs_rows;
  out->gs_start = gs_start;
  out->clip_start = clip_start;
  out->sf_start = sf_start;
  out->cs_start = cs_start;
  out->urb_rows = urb_rows;
  return true;
}

constexpr uint32_t kMiNoop = 0;
constexpr uint32_t kFloatOne = 0x3F800000u, kFloatMinusOne = 0xBF800000u;

uint32_t units_for(uint32_t floats) { return (floats + kCurbeFloatsPerUnit - 1) / kCurbeFloatsPerUnit; }
}  // namespace

const uint32_t kFixedClipPlaneBits[kFixedClipPlanes][4] = {
    {0, 0, kFloatMinusOne, kFloatOne}, {0, 0, kFloatOne, kFloatOne}, {0, kFloatMinusOne, 0, kFloatOne},
    {0, kFloatOne, 0, kFloatOne},      {kFloatMinusOne, 0, 0, kFloatOne}, {kFloatOne, 0, 0, kFloatOne},
};

uint32_t vue_rows(uint32_t slots) {
  const uint32_t rows = (slots + 3) / 4;
  return rows == 0 ? 1u : rows;
}

MemStatus allocate_urb(Group group, const UrbSizes& sizes, UrbLayout* out) {
  if (sizes.vs_rows - 1 >= 5 || sizes.sf_rows - 1 >= 12 || sizes.cs_rows - 1 >= 32) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t urb_rows = features(group, false).urb_rows;
  if (place(chip_preferred(group), sizes, urb_rows, out)) {
    out->tier = UrbLayout::Tier::ChipPreferred;
    return MemStatus::Ok;
  }
  if (place(kTablePreferred, sizes, urb_rows, out)) {
    out->tier = UrbLayout::Tier::TablePreferred;
    return MemStatus::Ok;
  }
  if (place(kMinimum, sizes, urb_rows, out)) {
    out->tier = UrbLayout::Tier::Minimum;
    return MemStatus::Ok;
  }
  return MemStatus::NoSpace;
}

MemStatus emit_urb(GenIndex gen, const UrbLayout& l, uint64_t batch_dword_offset, IntelMemCommandWriter& w) {
  const uint32_t padding = urb_fence_padding(batch_dword_offset + w.count());
  if (!w.room(padding + kUrbFenceDwords + 2)) [[unlikely]] return MemStatus::NoSpace;
  for (uint32_t i = 0; i < padding; ++i)
    if (!w.emit(kMiNoop)) [[unlikely]] return MemStatus::NoSpace;

  uint32_t fence[kUrbFenceDwords] = {};
  Packer p(ArrayView<uint32_t>(fence), gen);
  p.raw(0, cmd::UrbFence::kHeader[gen_slot(gen)]);
  p.flag(cmd::UrbFence::kVsUnitUrbReallocationRequest, true)
      .flag(cmd::UrbFence::kGsUnitUrbReallocationRequest, true)
      .flag(cmd::UrbFence::kClipUnitUrbReallocationRequest, true)
      .flag(cmd::UrbFence::kSfUnitUrbReallocationRequest, true)
      .flag(cmd::UrbFence::kVfeUnitUrbReallocationRequest, true)
      .flag(cmd::UrbFence::kCsUnitUrbReallocationRequest, true)
      .set(cmd::UrbFence::kVsFence, l.gs_start)
      .set(cmd::UrbFence::kGsFence, l.clip_start)
      .set(cmd::UrbFence::kClipFence, l.sf_start)
      .set(cmd::UrbFence::kSfFence, l.cs_start)
      .set(cmd::UrbFence::kVfeFence, 0)
      .set(cmd::UrbFence::kCsFence, l.urb_rows);
  uint32_t cs[2] = {};
  Packer q(ArrayView<uint32_t>(cs), gen);
  q.raw(0, cmd::CsUrbState::kHeader[gen_slot(gen)]);
  q.set(cmd::CsUrbState::kNumberOfUrbEntries, l.nr_cs).set(cmd::CsUrbState::kUrbEntryAllocationSize, l.cs_rows == 0 ? 0 : l.cs_rows - 1);
  if (!p.ok() || !q.ok() || l.cs_rows == 0) [[unlikely]] return MemStatus::BadArgument;
  if (!w.emit(ArrayView<const uint32_t>(fence)) || !w.emit(ArrayView<const uint32_t>(cs))) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus layout_curbe(const CurbeRequest& r, CurbeLayout* out) {
  if (r.user_planes > kMaxUserClipPlanes || (!r.user_clip && r.user_planes != 0)) [[unlikely]] return MemStatus::BadArgument;
  if (r.wm_floats > kCurbeMaxUnits * kCurbeFloatsPerUnit || r.vs_floats > kCurbeMaxUnits * kCurbeFloatsPerUnit) [[unlikely]]
    return MemStatus::NoSpace;
  CurbeLayout l;
  l.wm_start = 0;
  l.wm_units = units_for(r.wm_floats);
  l.clip_start = l.wm_units;
  l.clip_units = r.user_clip ? units_for((kFixedClipPlanes + r.user_planes) * 4) : 0u;
  l.vs_start = l.clip_start + l.clip_units;
  const uint32_t vs = units_for(r.vs_floats);
  l.vs_units = vs == 0 ? 1u : vs;
  l.total_units = l.vs_start + l.vs_units;
  if (l.total_units > kCurbeMaxUnits) [[unlikely]] return MemStatus::NoSpace;
  *out = l;
  return MemStatus::Ok;
}

MemStatus fill_curbe(const CurbeLayout& l, ArrayView<const uint32_t> wm, ArrayView<const uint32_t> user_planes, ArrayView<const uint32_t> vs,
                     ArrayView<uint32_t> out) {
  if (out.size() != uint64_t{l.total_units} * kCurbeFloatsPerUnit) [[unlikely]] return MemStatus::BadArgument;
  if (wm.size() > uint64_t{l.wm_units} * kCurbeFloatsPerUnit || vs.size() > uint64_t{l.vs_units} * kCurbeFloatsPerUnit) [[unlikely]]
    return MemStatus::BadArgument;
  const uint64_t clip_floats = uint64_t{l.clip_units} * kCurbeFloatsPerUnit;
  if (l.clip_units == 0 ? user_planes.size() != 0 : user_planes.size() + kFixedClipPlanes * 4 > clip_floats) [[unlikely]]
    return MemStatus::BadArgument;
  if ((user_planes.size() & 3u) != 0) [[unlikely]] return MemStatus::BadArgument;
  out.fill(0);
  uint64_t i = uint64_t{l.wm_start} * kCurbeFloatsPerUnit;
  for (uint32_t v : wm) out[i++] = v;
  if (l.clip_units != 0) {
    i = uint64_t{l.clip_start} * kCurbeFloatsPerUnit;
    for (const auto& plane : kFixedClipPlaneBits)
      for (uint32_t v : plane) out[i++] = v;
    for (uint32_t v : user_planes) out[i++] = v;
  }
  i = uint64_t{l.vs_start} * kCurbeFloatsPerUnit;
  for (uint32_t v : vs) out[i++] = v;
  return MemStatus::Ok;
}

MemStatus emit_constant_buffer(GenIndex gen, bool valid, uint32_t address, uint32_t units, IntelMemCommandWriter& w) {
  uint32_t d[2] = {};
  Packer p(ArrayView<uint32_t>(d), gen);
  p.raw(0, cmd::ConstantBuffer::kHeader[gen_slot(gen)]);
  if (valid) {
    if (units == 0 || units > kCurbeMaxUnits || address == 0 || (address & 63u) != 0) [[unlikely]] return MemStatus::BadArgument;
    p.flag(cmd::ConstantBuffer::kValid, true).set(cmd::ConstantBuffer::kBufferLength, units - 1).address(cmd::ConstantBuffer::kBufferStartingAddress, address);
  } else if (address != 0 || units != 0) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  if (!w.emit(ArrayView<const uint32_t>(d))) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus emit_curbe_depth_workaround(Group group, bool kernel_reads_depth, IntelMemCommandWriter& w) {
  if (!is_gen4(group) || !kernel_reads_depth) return MemStatus::Ok;
  const uint32_t d[2] = {cmd::StateGlobalDepthOffsetClamp3d::kHeader[0], 0u};
  if (!w.emit(ArrayView<const uint32_t>(d))) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen4
