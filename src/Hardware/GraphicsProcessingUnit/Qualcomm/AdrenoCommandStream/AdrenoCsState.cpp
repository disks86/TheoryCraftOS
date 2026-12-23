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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

namespace hardware::adreno_cs {

namespace {

constexpr uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr bool fits(PacketField field, uint32_t value) { return field.bits >= 32 || value < (uint32_t{1} << field.bits); }

constexpr uint32_t kKnownDrawStateFlags = kDrawStateFlagDirty | kDrawStateFlagDisable | kDrawStateFlagDisableAll | kDrawStateFlagLoadImmediate |
                                          kDrawStateFlagBinning | kDrawStateFlagGmem | kDrawStateFlagSysmem;
constexpr uint32_t kA6xxDrawStateFlags = kDrawStateFlagBinning | kDrawStateFlagGmem | kDrawStateFlagSysmem;

uint32_t draw_state_stride(Generation generation) { return generation == Generation::A4xx ? 2 : 3; }

bool draw_state_group_valid(Generation generation, const DrawStateGroup& g, uint8_t max_groups) {
  const bool disabling = (g.flags & (kDrawStateFlagDisable | kDrawStateFlagDisableAll)) != 0;
  bool ok = g.id < max_groups;
  ok &= (g.flags & ~kKnownDrawStateFlags) == 0;
  ok &= g.dwords <= kDrawStateMaxDwords;
  ok &= disabling ? (g.dwords == 0 && g.address == 0) : (g.dwords != 0 && (g.address & 3) == 0 && g.address != 0);
  ok &= (g.flags & kDrawStateFlagLoadImmediate) == 0 || generation == Generation::A5xx;
  ok &= (g.flags & kA6xxDrawStateFlags) == 0 || generation >= Generation::A6xx;
  ok &= generation != Generation::A4xx || g.address <= 0xFFFFFFFFull;
  return ok;
}

}  // namespace

// --- 11.1 ---

void set_draw_state(StreamWriter& out, ArrayView<const DrawStateGroup> groups, uint8_t max_groups) {
  if (!out.ok() || !out.require_generation(Generation::A4xx)) [[unlikely]] return;
  const Generation generation = out.generation();
  const uint32_t stride = draw_state_stride(generation);
  const bool max_ok = max_groups == 32 || max_groups == 64;
  if (groups.empty() || groups.size() > pkt::cp_set_draw_state::kEntryRepeats || !max_ok) [[unlikely]] return out.reject(WriterError::BadArgument);
  uint32_t words[3 * pkt::cp_set_draw_state::kEntryRepeats];
  uint32_t n = 0;
  const PacketField id_field{0, 24, draw_state_group_id_bits(max_groups)};
  for (const DrawStateGroup& g : groups) {
    if (!draw_state_group_valid(generation, g, max_groups)) [[unlikely]] return out.reject(WriterError::BadArgument);
    words[n++] = pkt::cp_set_draw_state::kCount.place(g.dwords) | g.flags | id_field.place(g.id);
    words[n++] = lo(g.address);
    if (stride == 3) words[n++] = hi(g.address);
  }
  out.packet(op::kCpSetDrawState, ArrayView<const uint32_t>(words, n));
}

void disable_all_draw_state_groups(StreamWriter& out) {
  if (!out.ok() || !out.require_generation(Generation::A4xx)) [[unlikely]] return;
  if (out.generation() == Generation::A4xx) return out.packet(op::kCpSetDrawState, {kDrawStateFlagDisableAll, 0});
  out.packet(op::kCpSetDrawState, {kDrawStateFlagDisableAll, 0, 0});
}

void set_draw_state_enable_mask(StreamWriter& out, uint32_t mask) {
  if (!out.ok() || !out.require_generation(Generation::A5xx)) [[unlikely]] return;
  out.packet(op::kCpSetDrawStateEnableMask, {mask});
}

Optional<uint32_t> draw_state_group_count(uint32_t dwords, Generation generation) {
  if (generation < Generation::A4xx) [[unlikely]] return {};
  const uint32_t stride = draw_state_stride(generation);
  if (dwords == 0 || dwords % stride != 0) [[unlikely]] return {};
  return dwords / stride;
}

Optional<DrawStateGroup> decode_draw_state_group(ArrayView<const uint32_t> payload, uint32_t index, Generation generation, uint8_t max_groups) {
  if (generation < Generation::A4xx) [[unlikely]] return {};
  const uint64_t stride = draw_state_stride(generation);
  const uint64_t at = uint64_t{index} * stride;
  if (at >= payload.size() || payload.size() - at < stride) [[unlikely]] return {};
  const uint32_t word = payload[at];
  const PacketField id_field{0, 24, draw_state_group_id_bits(max_groups)};
  DrawStateGroup g;
  g.id = static_cast<uint8_t>(id_field.take(word));
  g.flags = word & kKnownDrawStateFlags;
  g.dwords = pkt::cp_set_draw_state::kCount.take(word);
  g.address = payload[at + 1] | (stride == 3 ? uint64_t{payload[at + 2]} << 32 : 0);
  return g;
}

// --- 11.2 ---

Optional<uint32_t> marker_render_mode(Generation generation, uint32_t mode, bool uses_gmem) {
  if (generation < Generation::A6xx) [[unlikely]] return {};
  using namespace enums::a6xx_marker;
  const bool a8 = generation >= Generation::A8xx;
  bool known = (mode >= kRm6DirectRender && mode <= kRm6Compute) || (mode >= kRm6Blit2dscale && mode <= kRm6Ib1listEnd);
  known |= mode == kRm7BinVisibilityEnd && generation >= Generation::A7xx;
  known |= a8 && mode >= kRm8DepthPassStart && mode <= kRm8PgmemOff;
  if (!known) [[unlikely]] return {};
  const PacketField gmem = a8 ? pkt::cp_set_marker::kUsesGmemSetRenderModeDw0A8xx : pkt::cp_set_marker::kUsesGmemSetRenderModeDw0A6xxA7xx;
  return mode | (uses_gmem ? gmem.place(1) : 0u);
}

Optional<uint32_t> marker_ray_tracing(Generation generation, uint32_t marker, bool shader_uses_rt, bool rt_wa_start, bool rt_wa_end) {
  if (generation != Generation::A7xx) [[unlikely]] return {};
  return marker | pkt::cp_set_marker::kShaderUsesRt.place(shader_uses_rt) | pkt::cp_set_marker::kRtWaStart.place(rt_wa_start) |
         pkt::cp_set_marker::kRtWaEnd.place(rt_wa_end);
}

DecodedMarker decode_marker(Generation generation, uint32_t value) {
  const bool a8 = generation >= Generation::A8xx;
  DecodedMarker m;
  m.ifpc = pkt::cp_set_marker::kMarkerModeA6xxA7xx.take(value) != 0;
  if (m.ifpc) {
    m.forbid_ifpc = (value & 1) != 0;
    return m;
  }
  m.mode = (a8 ? pkt::cp_set_marker::kModeSetRenderModeDw0A8xx : pkt::cp_set_marker::kModeSetRenderModeDw0A6xxA7xx).take(value);
  m.uses_gmem = (a8 ? pkt::cp_set_marker::kUsesGmemSetRenderModeDw0A8xx : pkt::cp_set_marker::kUsesGmemSetRenderModeDw0A6xxA7xx).take(value) != 0;
  return m;
}

void set_render_mode(StreamWriter& out, uint32_t mode, bool uses_gmem) {
  if (!out.ok() || !out.require_generation(Generation::A6xx)) [[unlikely]] return;
  const Optional<uint32_t> value = marker_render_mode(out.generation(), mode, uses_gmem);
  if (!value.has_value()) [[unlikely]] return out.reject(WriterError::BadArgument);
  out.set_marker(*value);
}

// --- 11.3 ---

Optional<VscLayout> vsc_layout(uint32_t pipes, uint64_t draw_estimate, uint64_t prim_estimate) {
  if (pipes == 0 || pipes > kVscMaxPipes) [[unlikely]] return {};
  auto pitch = [](uint64_t estimate, uint32_t initial) -> uint64_t {
    if (estimate == 0) return initial;
    if (estimate > 0xFFFFFFFFull) return uint64_t{1} << 33;   // too large either way
    return (estimate + kVscPresizeAlign - 1) & ~uint64_t{kVscPresizeAlign - 1};
  };
  const uint64_t draw = pitch(draw_estimate, kVscInitialDrawPitch), prim = pitch(prim_estimate, kVscInitialPrimPitch);
  if (draw > 0xFFFFFFFFull || prim > 0xFFFFFFFFull) [[unlikely]] return {};
  VscLayout layout;
  layout.pipes = pipes;
  layout.draw_pitch = static_cast<uint32_t>(draw);
  layout.prim_pitch = static_cast<uint32_t>(prim);
  return layout;
}

namespace {

bool bin_data_valid(Generation generation, const BinData5& bin) {
  bool ok = bin.tiles_in_pipe != 0 && bin.tiles_in_pipe <= kVscMaxTilesPerPipe && bin.tile < bin.tiles_in_pipe;
  ok &= fits(pkt::cp_set_bin_data5::kVscN, bin.tile);
  ok &= bin.absolute_mask ? generation >= Generation::A7xx : bin.vsc_mask <= 0xFFFF;
  return ok;
}

uint32_t bin_data_dword0(const BinData5& bin) {
  using namespace pkt::cp_set_bin_data5;
  return (bin.absolute_mask ? 0u : kVscMask.place(bin.vsc_mask)) | kVscSize.place(bin.tiles_in_pipe) | kVscN.place(bin.tile) |
         kAbsMask.place(bin.absolute_mask ? 1u : 0u);
}

}  // namespace

void set_bin_data5(StreamWriter& out, const BinData5& bin) {
  if (!out.ok() || !out.require_generation(Generation::A5xx)) [[unlikely]] return;
  const bool aligned = ((bin.draw_stream | bin.size_dword | bin.prim_stream) & 3) == 0;
  if (!bin_data_valid(out.generation(), bin) || !aligned) [[unlikely]] return out.reject(WriterError::BadArgument);
  uint32_t words[8];
  uint32_t n = 0;
  words[n++] = bin_data_dword0(bin);
  if (bin.absolute_mask) words[n++] = bin.vsc_mask;
  for (uint64_t address : {bin.draw_stream, bin.size_dword, bin.prim_stream}) {
    words[n++] = lo(address);
    words[n++] = hi(address);
  }
  out.packet(op::kCpSetBinData5, ArrayView<const uint32_t>(words, n));
}

void set_bin_data5_offset(StreamWriter& out, const BinData5& bin, uint32_t draw_offset, uint32_t size_offset, uint32_t prim_offset) {
  if (!out.ok() || !out.require_generation(Generation::A6xx)) [[unlikely]] return;
  if (!bin_data_valid(out.generation(), bin) || ((draw_offset | size_offset | prim_offset) & 3) != 0) [[unlikely]] {
    return out.reject(WriterError::BadArgument);
  }
  if (bin.absolute_mask) return out.packet(op::kCpSetBinData5Offset, {bin_data_dword0(bin), bin.vsc_mask, draw_offset, size_offset, prim_offset});
  out.packet(op::kCpSetBinData5Offset, {bin_data_dword0(bin), draw_offset, size_offset, prim_offset});
}

void emit_vsc_overflow_check(StreamWriter& out, const VscLayout& layout, uint32_t draw_size_reg, uint32_t prim_size_reg, uint64_t overflow_word) {
  if (!out.ok() || !out.require_generation(Generation::A6xx)) [[unlikely]] return;
  bool ok = layout.pipes != 0 && layout.pipes <= kVscMaxPipes && layout.draw_pitch > kVscLimitSlack && layout.prim_pitch > kVscLimitSlack;
  ok &= (layout.draw_pitch & 3) == 0 && (layout.prim_pitch & 3) == 0 && (overflow_word & 3) == 0;
  ok &= layout.draw_pitch <= 0xFFFFFFFFu - 1 && layout.prim_pitch <= 0xFFFFFFFFu - 3;
  ok &= draw_size_reg <= kPkt4MaxRegister - layout.pipes && prim_size_reg <= kPkt4MaxRegister - layout.pipes;
  if (!ok) [[unlikely]] return out.reject(WriterError::BadArgument);
  for (uint32_t pipe = 0; pipe < layout.pipes; ++pipe) {
    cond_write(out, Compare::GreaterEqual, false, draw_size_reg + pipe, layout.draw_limit(), 0xFFFFFFFFu, overflow_word, 1 + layout.draw_pitch);
    cond_write(out, Compare::GreaterEqual, false, prim_size_reg + pipe, layout.prim_limit(), 0xFFFFFFFFu, overflow_word, 3 + layout.prim_pitch);
  }
  out.wait_mem_writes();
  set_visibility_override(out, false);
  set_mode(out, 0);
  if (out.generation() >= Generation::A7xx) out.set_marker(enums::a6xx_marker::kRm7BinVisibilityEnd);
}

VscOverflowResult decode_vsc_overflow(uint32_t word, const VscLayout& current) {
  VscOverflowResult r;
  if (word == 0) return r;
  const uint32_t which = word & 3;
  r.pitch_at_overflow = word & ~3u;
  const uint32_t current_pitch = which == 1 ? current.draw_pitch : current.prim_pitch;
  if ((which != 1 && which != 3) || r.pitch_at_overflow == 0 || r.pitch_at_overflow > current_pitch) [[unlikely]] {
    r.kind = VscOverflow::Corrupt;
    return r;
  }
  r.kind = r.pitch_at_overflow < current_pitch ? VscOverflow::Stale : (which == 1 ? VscOverflow::Draw : VscOverflow::Prim);
  return r;
}

Optional<VscLayout> grow_vsc_layout(const VscLayout& current, VscOverflowResult overflow) {
  VscLayout next = current;
  if (overflow.kind == VscOverflow::Draw) {
    if (current.draw_pitch > 0x7FFFFFFFu) [[unlikely]] return {};
    next.draw_pitch = current.draw_pitch * 2;
  } else if (overflow.kind == VscOverflow::Prim) {
    if (current.prim_pitch > 0x7FFFFFFFu) [[unlikely]] return {};
    next.prim_pitch = current.prim_pitch * 2;
  }
  return next;
}

void set_visibility_override(StreamWriter& out, bool override_stream) {
  if (!out.ok() || !out.require_generation(Generation::A5xx)) [[unlikely]] return;
  out.packet(op::kCpSetVisibilityOverride, {override_stream ? 1u : 0u});
}

void set_mode(StreamWriter& out, uint32_t mode) {
  if (!out.ok() || !out.require_generation(Generation::A6xx)) [[unlikely]] return;
  out.packet(op::kCpSetMode, {mode});
}

void skip_ib2_enable(StreamWriter& out, bool global, bool enable) {
  if (!out.ok() || !out.require_generation(Generation::A5xx)) [[unlikely]] return;
  out.packet(global ? op::kCpSkipIb2EnableGlobal : op::kCpSkipIb2EnableLocal, {enable ? 1u : 0u});
}

// --- 11.4 ---

Optional<uint32_t> draw_initiator(Generation generation, const DrawInitiator& init) {
  if (generation <= Generation::A3xx) {
    using namespace bitset::vgt_draw_initiator;
    bool ok = fits(kPrimType, init.prim_type) && fits(kSourceSelect, init.source) && fits(kVisCull, init.vis_cull) && init.index_size <= 1;
    ok &= fits(kNumInstances, init.num_instances);
    ok &= init.patch_type == 0 && !init.gs_enable && !init.tess_enable;
    if (!ok) [[unlikely]] return {};
    return kPrimType.place(init.prim_type) | kSourceSelect.place(init.source) | kVisCull.place(init.vis_cull) | kIndexSize.place(init.index_size) |
           kNotEop.place(init.not_eop) | kSmallIndex.place(init.small_index) | kPreDrawInitiatorEnable.place(init.pre_draw_initiator) |
           kNumInstances.place(init.num_instances);
  }
  using namespace bitset::vgt_draw_initiator_a4xx;
  bool ok = fits(kPrimType, init.prim_type) && fits(kSourceSelect, init.source) && fits(kVisCull, init.vis_cull) && init.index_size <= 2;
  ok &= init.patch_type <= 2;
  ok &= !init.not_eop && !init.small_index && !init.pre_draw_initiator && init.num_instances == 0;
  if (!ok) [[unlikely]] return {};
  return kPrimType.place(init.prim_type) | kSourceSelect.place(init.source) | kVisCull.place(init.vis_cull) | kIndexSize.place(init.index_size) |
         kPatchType.place(init.patch_type) | kGsEnable.place(init.gs_enable) | kTessEnable.place(init.tess_enable);
}

DrawInitiator decode_draw_initiator(Generation generation, uint32_t dword) {
  DrawInitiator d;
  if (generation <= Generation::A3xx) {
    using namespace bitset::vgt_draw_initiator;
    d.prim_type = kPrimType.take(dword);
    d.source = kSourceSelect.take(dword);
    d.vis_cull = kVisCull.take(dword);
    d.index_size = kIndexSize.take(dword);
    d.not_eop = kNotEop.take(dword) != 0;
    d.small_index = kSmallIndex.take(dword) != 0;
    d.pre_draw_initiator = kPreDrawInitiatorEnable.take(dword) != 0;
    d.num_instances = kNumInstances.take(dword);
    return d;
  }
  using namespace bitset::vgt_draw_initiator_a4xx;
  d.prim_type = kPrimType.take(dword);
  d.source = kSourceSelect.take(dword);
  d.vis_cull = kVisCull.take(dword);
  d.index_size = kIndexSize.take(dword);
  d.patch_type = kPatchType.take(dword);
  d.gs_enable = kGsEnable.take(dword) != 0;
  d.tess_enable = kTessEnable.take(dword) != 0;
  return d;
}

void draw_indx_offset(StreamWriter& out, const IndexedDraw& draw) {
  if (!out.ok() || !out.require_generation(Generation::A4xx)) [[unlikely]] return;
  const Optional<uint32_t> initiator = draw_initiator(out.generation(), draw.initiator);
  const bool dma = draw.initiator.source == enums::pc_di_src_sel::kDiSrcSelDma;
  bool ok = initiator.has_value() && draw.instances != 0;
  ok &= !dma || (draw.index_base != 0 && draw.index_size_or_max != 0);
  ok &= out.generation() != Generation::A4xx || draw.index_base <= 0xFFFFFFFFull;
  if (!ok) [[unlikely]] return out.reject(WriterError::BadArgument);
  if (out.generation() == Generation::A4xx) {
    return out.packet(op::kCpDrawIndxOffset, {*initiator, draw.instances, draw.count, draw.first_index, lo(draw.index_base), draw.index_size_or_max});
  }
  out.packet(op::kCpDrawIndxOffset,
             {*initiator, draw.instances, draw.count, draw.first_index, lo(draw.index_base), hi(draw.index_base), draw.index_size_or_max});
}

void draw_indx(StreamWriter& out, uint32_t viz_query, const DrawInitiator& init, uint32_t count, uint32_t index_base, uint32_t index_bytes) {
  if (!out.ok() || !out.require_generation(Generation::A2xx, Generation::A3xx)) [[unlikely]] return;
  const Optional<uint32_t> initiator = draw_initiator(out.generation(), init);
  const bool dma = init.source == enums::pc_di_src_sel::kDiSrcSelDma;
  if (!initiator.has_value() || (dma && (index_base == 0 || index_bytes == 0))) [[unlikely]] return out.reject(WriterError::BadArgument);
  if (dma) return out.packet(op::kCpDrawIndx, {viz_query, *initiator, count, index_base, index_bytes});
  out.packet(op::kCpDrawIndx, {viz_query, *initiator, count});
}

void exec_cs(StreamWriter& out, uint32_t x, uint32_t y, uint32_t z) {
  if (!out.ok() || !out.require_generation(Generation::A4xx)) [[unlikely]] return;
  if (x == 0 || y == 0 || z == 0) [[unlikely]] return out.reject(WriterError::BadArgument);
  out.packet(op::kCpExecCs, {0, x, y, z});
}

uint32_t load_state_header(Generation generation, const LoadState& s, uint32_t (&out)[3]) {
  if (generation < Generation::A3xx) [[unlikely]] return 0;
  const bool indirect = s.source == LoadStateSource::Indirect;
  if (indirect && ((s.ext_address & 3) != 0 || s.ext_address == 0)) [[unlikely]] return 0;
  if (!indirect && s.ext_address != 0) [[unlikely]] return 0;
  if (generation == Generation::A3xx) {
    using namespace pkt::cp_load_state;
    using namespace enums::adreno_state_src;
    if (s.source != LoadStateSource::Direct && !indirect) [[unlikely]] return 0;
    if (!fits(kDstOff, s.dst_offset) || !fits(kStateBlock, s.block) || !fits(kNumUnit, s.num_units) || !fits(kStateType, s.type)) [[unlikely]] return 0;
    if (s.ext_address > 0xFFFFFFFFull) [[unlikely]] return 0;
    out[0] = kDstOff.place(s.dst_offset) | kStateSrc.place(indirect ? kSsIndirect : kSsDirect) | kStateBlock.place(s.block) | kNumUnit.place(s.num_units);
    out[1] = kStateType.place(s.type) | kExtSrcAddr.place(lo(s.ext_address) >> 2);
    return 2;
  }
  if (generation <= Generation::A5xx) {
    using namespace pkt::cp_load_state4;
    using namespace enums::a4xx_state_src;
    if (s.source != LoadStateSource::Direct && !indirect) [[unlikely]] return 0;
    if (!fits(kDstOff, s.dst_offset) || !fits(kStateBlock, s.block) || !fits(kNumUnit, s.num_units) || !fits(kStateType, s.type)) [[unlikely]] return 0;
    if (generation == Generation::A4xx && s.ext_address > 0xFFFFFFFFull) [[unlikely]] return 0;
    out[0] = kDstOff.place(s.dst_offset) | kStateSrc.place(indirect ? kSs4Indirect : kSs4Direct) | kStateBlock.place(s.block) | kNumUnit.place(s.num_units);
    out[1] = kStateType.place(s.type) | kExtSrcAddr.place(lo(s.ext_address) >> 2);
    if (generation == Generation::A4xx) return 2;
    out[2] = hi(s.ext_address);
    return 3;
  }
  using namespace pkt::cp_load_state6;
  using namespace enums::a6xx_state_src;
  constexpr uint32_t kSources[] = {kSs6Direct, kSs6Indirect, kSs6Bindless, kSs6Ubo};
  if (!fits(kDstOff, s.dst_offset) || !fits(kStateBlock, s.block) || !fits(kNumUnit, s.num_units) || !fits(kStateType, s.type)) [[unlikely]] return 0;
  out[0] = kDstOff.place(s.dst_offset) | kStateType.place(s.type) | kStateSrc.place(kSources[static_cast<uint8_t>(s.source) & 3]) |
           kStateBlock.place(s.block) | kNumUnit.place(s.num_units);
  out[1] = lo(s.ext_address);
  out[2] = hi(s.ext_address);
  return 3;
}

void load_state(StreamWriter& out, const LoadState& state, ArrayView<const uint32_t> inline_data, uint8_t opcode) {
  if (!out.ok() || !out.require_generation(Generation::A3xx)) [[unlikely]] return;
  const Generation generation = out.generation();
  uint32_t header[3];
  const uint32_t n = load_state_header(generation, state, header);
  const bool direct = state.source == LoadStateSource::Direct;
  const bool data_ok = direct ? !inline_data.empty() : inline_data.empty();
  const bool opcode_ok = opcode == 0 || (generation >= Generation::A6xx &&
                                         (opcode == op::kCpLoadState6 || opcode == op::kCpLoadState6Geom || opcode == op::kCpLoadState6Frag));
  if (n == 0 || !data_ok || !opcode_ok || inline_data.size() > kPkt7MaxCount - n) [[unlikely]] return out.reject(WriterError::BadArgument);
  const uint8_t chosen = opcode != 0 ? opcode : generation == Generation::A3xx ? op::kCpLoadState : generation <= Generation::A5xx ? op::kCpLoadState4
                                                                                                                                 : op::kCpLoadState6;
  out.packet_parts(chosen, ArrayView<const uint32_t>(header, n), inline_data);
}

}  // namespace hardware::adreno_cs
