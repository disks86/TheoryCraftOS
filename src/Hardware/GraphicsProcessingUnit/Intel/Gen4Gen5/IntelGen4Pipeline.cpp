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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Pipeline.hpp"

namespace hardware::intel_gen4 {

namespace {
bool page_aligned(uint32_t a) { return (a & 0xFFFu) == 0; }
}  // namespace

MemStatus emit_state_base_address(GenIndex gen, const BaseAddressSetting& s, IntelMemCommandWriter& w) {
  const bool ilk = gen == GenIndex::Ironlake;
  if (!page_aligned(s.general) || !page_aligned(s.surface) || !page_aligned(s.indirect_object) || !page_aligned(s.instruction) ||
      !page_aligned(s.general_upper_bound)) [[unlikely]]
    return MemStatus::BadArgument;
  if (!ilk && s.instruction != 0) [[unlikely]] return MemStatus::BadArgument;
  namespace f = cmd::StateBaseAddress;
  uint32_t d[kStateBaseAddressMaxDwords] = {};
  Packer p(ArrayView<uint32_t>(d), gen);
  p.raw(0, f::kHeader[gen_slot(gen)]);
  p.flag(f::kGeneralStateBaseAddressModifyEnable, true)
      .address(f::kGeneralStateBaseAddress, s.general)
      .flag(f::kSurfaceStateBaseAddressModifyEnable, true)
      .address(f::kSurfaceStateBaseAddress, s.surface)
      .flag(f::kIndirectObjectBaseAddressModifyEnable, true)
      .address(f::kIndirectObjectBaseAddress, s.indirect_object)
      .flag(f::kGeneralStateAccessUpperBoundModifyEnable, true)
      .address(f::kGeneralStateAccessUpperBound, s.general_upper_bound)
      .flag(f::kIndirectObjectAccessUpperBoundModifyEnable, true)
      .address(f::kIndirectObjectAccessUpperBound, 0);
  if (ilk) {
    p.flag(f::kInstructionBaseAddressModifyEnable, true)
        .address(f::kInstructionBaseAddress, s.instruction)
        .flag(f::kInstructionAccessUpperBoundModifyEnable, true)
        .address(f::kInstructionAccessUpperBound, 0);
  }
  return emit_packed(p, d, f::kDwords[gen_slot(gen)], w);
}

uint32_t prologue_dwords(GenIndex gen) {
  const uint32_t aa = gen == GenIndex::Gen4 ? 0u : cmd::StateAaLineParameters3d::kDwords[gen_slot(gen)];
  return 1u + 1u + 2u + aa + 2u + cmd::StateBaseAddress::kDwords[gen_slot(gen)] + 1u;
}

MemStatus emit_batch_prologue(GenIndex gen, const BatchPrologue& prologue, IntelMemCommandWriter& w) {
  if (!w.room(prologue_dwords(gen))) [[unlikely]] return MemStatus::NoSpace;
  // Validate the base addresses before anything is written, so a refusal leaves the writer as it was.
  const BaseAddressSetting& b = prologue.bases;
  if (!page_aligned(b.general) || !page_aligned(b.surface) || !page_aligned(b.indirect_object) || !page_aligned(b.instruction) ||
      !page_aligned(b.general_upper_bound) || (gen != GenIndex::Ironlake && b.instruction != 0)) [[unlikely]]
    return MemStatus::BadArgument;
  MemStatus st = mi_flush(gen, 0, w);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  bool ok = w.emit(cmd::PipelineSelect::kHeader[gen_slot(gen)]);   // pipeline 0 = 3D
  ok &= w.emit(cmd::StateSip::kHeader[gen_slot(gen)]);
  ok &= w.emit(0u);                                                  // no system routine
  if (gen != GenIndex::Gen4) {
    ok &= w.emit(cmd::StateAaLineParameters3d::kHeader[gen_slot(gen)]);
    ok &= w.emit(0u);
    ok &= w.emit(0u);
  }
  ok &= w.emit(cmd::StatePolyStippleOffset3d::kHeader[gen_slot(gen)]);
  ok &= w.emit(0u);
  if (!ok) [[unlikely]] return MemStatus::NoSpace;
  st = emit_state_base_address(gen, b, w);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t vf[1] = {};
  Packer p(ArrayView<uint32_t>(vf), gen);
  p.raw(0, cmd::StateVfStatistics3d::kHeader[gen_slot(gen)]).flag(cmd::StateVfStatistics3d::kStatisticsEnable, prologue.statistics);
  return emit_packed(p, vf, 1, w);
}

MemStatus emit_pipelined_pointers(GenIndex gen, const StateBases& bases, const UnitStatePointers& u, IntelMemCommandWriter& w) {
  uint32_t vs = 0, gs = 0, clip = 0, sf = 0, wm = 0, cc = 0;
  if (u.vs == 0 || u.sf == 0 || u.wm == 0 || u.cc == 0) [[unlikely]] return MemStatus::BadArgument;
  if (!general_pointer(bases, u.vs, 32, &vs) || !general_pointer(bases, u.sf, 32, &sf) || !general_pointer(bases, u.wm, 32, &wm) ||
      !general_pointer(bases, u.cc, 64, &cc)) [[unlikely]]
    return MemStatus::BadArgument;
  if (u.gs_enable && u.gs == 0) [[unlikely]] return MemStatus::BadArgument;
  if (u.clip_enable && u.clip == 0) [[unlikely]] return MemStatus::BadArgument;
  if (u.gs != 0 && !general_pointer(bases, u.gs, 32, &gs)) [[unlikely]] return MemStatus::BadArgument;
  if (u.clip != 0 && !general_pointer(bases, u.clip, 32, &clip)) [[unlikely]] return MemStatus::BadArgument;
  namespace f = cmd::StatePipelinedPointers3d;
  uint32_t d[7] = {};
  Packer p(ArrayView<uint32_t>(d), gen);
  p.raw(0, f::kHeader[gen_slot(gen)]);
  p.address(f::kPointerToVsState, vs)
      .flag(f::kGsEnable, u.gs_enable)
      .address(f::kPointerToGsState, gs)
      .flag(f::kClipEnable, u.clip_enable)
      .address(f::kPointerToClipState, clip)
      .address(f::kPointerToSfState, sf)
      .address(f::kPointerToWmState, wm)
      .address(f::kPointerToColorCalcState, cc);
  return emit_packed(p, d, 7, w);
}

MemStatus emit_binding_table_pointers(GenIndex gen, const StateBases& bases, const BindingTables& t, IntelMemCommandWriter& w) {
  uint32_t vs = 0, ps = 0;
  if (t.vs != 0 && !surface_offset(bases, t.vs, &vs)) [[unlikely]] return MemStatus::BadArgument;
  if (t.ps != 0 && !surface_offset(bases, t.ps, &ps)) [[unlikely]] return MemStatus::BadArgument;
  namespace f = cmd::StateBindingTablePointers3d;
  uint32_t d[6] = {};
  Packer p(ArrayView<uint32_t>(d), gen);
  p.raw(0, f::kHeader[gen_slot(gen)]);
  // GS, CLIP and SF tables are unused (11.1): 0.
  p.address(f::kPointerToVsBindingTable, vs).address(f::kPointerToPsBindingTable, ps);
  return emit_packed(p, d, 6, w);
}

MemStatus emit_draw_state(Group group, const StateBases& bases, const DrawStateBlock& block, uint64_t batch_dword_offset,
                          IntelMemCommandWriter& w) {
  const GenIndex gen = gen_index(group);
  const ConstantBufferSetting& c = block.curbe;
  if (c.valid && (c.units != block.urb.cs_rows || c.units > kCurbeMaxUnits || c.address == 0 || (c.address & 63u) != 0)) [[unlikely]]
    return MemStatus::BadArgument;
  if (block.urb.urb_rows == 0 || block.urb.cs_rows == 0) [[unlikely]] return MemStatus::BadArgument;
  // Worst case: MI_FLUSH, 7 + 6, 15 padding + 3 + 2, 2, 2.
  if (!w.room(1u + 7u + 6u + 15u + 5u + 2u + 2u)) [[unlikely]] return MemStatus::NoSpace;
  // A scratch writer validates the pointer commands before the real one gets anything (nothing is written on a refusal).
  uint32_t scratch[13] = {};
  IntelMemCommandWriter probe{ArrayView<uint32_t>(scratch)};
  MemStatus st = emit_pipelined_pointers(gen, bases, block.units, probe);
  if (st == MemStatus::Ok) st = emit_binding_table_pointers(gen, bases, block.binding, probe);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (gen == GenIndex::Ironlake) {
    // Ironlake mishandles a change of the clip unit's maximum thread count without a flush right before the pointers (11.1).
    st = mi_flush(gen, 0, w);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  if (!w.emit(probe.written())) [[unlikely]] return MemStatus::NoSpace;
  st = emit_urb(gen, block.urb, batch_dword_offset, w);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = emit_constant_buffer(gen, c.valid, c.valid ? c.address : 0u, c.valid ? c.units : 0u, w);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return emit_curbe_depth_workaround(group, c.valid && c.kernel_reads_source_depth, w);
}

// --- RenderFlushTracker

RenderFlushTracker::Writer RenderFlushTracker::writer_of(uint32_t surface) const {
  for (uint32_t i = 0; i < count_; ++i)
    if (entries_[i].surface == surface) return entries_[i].writer;
  return Writer::None;
}

void RenderFlushTracker::remember(uint32_t surface, Writer writer) {
  for (uint32_t i = 0; i < count_; ++i) {
    if (entries_[i].surface == surface) {
      entries_[i].writer = writer;
      return;
    }
  }
  if (count_ < kTracked) {
    entries_[count_++] = Entry{surface, writer};
    return;
  }
  if (writer == Writer::Render) overflow_render_ = true;
  else overflow_blt_ = true;
}

void RenderFlushTracker::forget_all() {
  count_ = 0;
  overflow_render_ = false;
  overflow_blt_ = false;
}

void RenderFlushTracker::reset() {
  forget_all();
  flushes_ = 0;
}

MemStatus RenderFlushTracker::render_cache_flush(IntelMemCommandWriter& w) {
  PipeControl pc;
  pc.write_cache_flush = true;
  pc.texture_cache_flush = gen_ != GenIndex::Gen4;   // the texture-cache invalidate exists from G4X on (11.15)
  const MemStatus st = pipe_control(gen_, pc, w);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // The render cache is clean: drop the render writes, keep the BLT ones (they need MI_FLUSH).
  uint32_t kept = 0;
  for (uint32_t i = 0; i < count_; ++i)
    if (entries_[i].writer == Writer::Blt) entries_[kept++] = entries_[i];
  count_ = kept;
  overflow_render_ = false;
  ++flushes_;
  return MemStatus::Ok;
}

MemStatus RenderFlushTracker::engine_switch_flush(IntelMemCommandWriter& w) {
  const MemStatus st = mi_flush(gen_, 0, w);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  forget_all();
  ++flushes_;
  return MemStatus::Ok;
}

MemStatus RenderFlushTracker::render_to(uint32_t surface, IntelMemCommandWriter& w) {
  if (writer_of(surface) == Writer::Blt || overflow_blt_) {
    const MemStatus st = engine_switch_flush(w);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  remember(surface, Writer::Render);
  return MemStatus::Ok;
}

MemStatus RenderFlushTracker::sample_from(uint32_t surface, IntelMemCommandWriter& w) {
  const Writer writer = writer_of(surface);
  if (writer == Writer::Blt || overflow_blt_) return engine_switch_flush(w);
  if (writer == Writer::Render || overflow_render_) return render_cache_flush(w);
  return MemStatus::Ok;
}

MemStatus RenderFlushTracker::blt_access(uint32_t surface, bool writes, IntelMemCommandWriter& w) {
  if (writer_of(surface) == Writer::Render || overflow_render_) {
    const MemStatus st = engine_switch_flush(w);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  if (writes) remember(surface, Writer::Blt);
  return MemStatus::Ok;
}

MemStatus RenderFlushTracker::read_after_blt(uint32_t surface, IntelMemCommandWriter& w) {
  if (writer_of(surface) == Writer::Blt || overflow_blt_) return engine_switch_flush(w);
  return MemStatus::Ok;
}

// --- 11.16

MemStatus emit_occlusion_snapshot(GenIndex gen, uint32_t slot, IntelMemCommandWriter& w) {
  if (slot == 0 || (slot & 7u) != 0) [[unlikely]] return MemStatus::BadArgument;
  PipeControl pc;
  pc.post_sync = PostSync::WriteDepthCount;
  pc.depth_stall = true;
  pc.address = slot;
  return pipe_control(gen, pc, w);
}

MemStatus emit_timestamp_snapshot(GenIndex gen, uint32_t slot, IntelMemCommandWriter& w) {
  if (slot == 0 || (slot & 7u) != 0) [[unlikely]] return MemStatus::BadArgument;
  PipeControl pc;
  pc.post_sync = PostSync::WriteTimestamp;
  pc.address = slot;
  return pipe_control(gen, pc, w);
}

MemStatus timestamp_delta_ns(Group group, uint64_t fsb_hz, uint64_t start, uint64_t end, uint64_t* ns) {
  *ns = 0;
  if (is_gen4(group)) {
    if (fsb_hz == 0) [[unlikely]] return MemStatus::Unsupported;
    const uint64_t mask = (uint64_t{1} << kTimestampBits965) - 1u;
    const uint64_t ticks = ((end & mask) - (start & mask)) & mask;   // adds 2^36 when the end is below the start
    // The counter runs at FSB / 4: ns = ticks * 4e9 / fsb, split so that no product exceeds 64 bits (ticks < 2^36, fsb < 2^32).
    constexpr uint64_t kScale = 4'000'000'000ull;
    if (fsb_hz > 0xFFFFFFFFull) [[unlikely]] return MemStatus::BadArgument;
    *ns = (ticks / fsb_hz) * kScale + ((ticks % fsb_hz) * kScale) / fsb_hz;
    return MemStatus::Ok;
  }
  const uint32_t ticks = static_cast<uint32_t>(end >> 32) - static_cast<uint32_t>(start >> 32);   // 32-bit wrap
  *ns = uint64_t{ticks} * (group == Group::Ironlake ? 1000u : 1024u);
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen4
