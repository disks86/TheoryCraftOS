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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4UnitState.hpp"

namespace hardware::intel_gen4 {

namespace {

constexpr uint32_t kAlternateFloat = 1;

// The kernel dwords (0 to 2) that VS, GS, CLIP and SF states share.
struct KernelFields {
  const GenField& grf;
  const GenField& start;
  const GenField& float_mode;
  const GenField& single_flow;
  const GenField& scratch_space;
  const GenField& scratch_base;
};

void pack_kernel(Packer& p, const KernelFields& f, const KernelRef& k, bool single_flow, uint32_t float_mode) {
  uint32_t grf = 0, scratch = 0;
  if (!grf_count_field(k.grf_registers, &grf) || !scratch_space_code(k.scratch_bytes, &scratch)) [[unlikely]] {
    p.fail();
    return;
  }
  if (k.scratch_bytes == 0 && k.scratch_base != 0) [[unlikely]] p.fail();
  p.set(f.grf, grf)
      .address(f.start, k.start)
      .set(f.float_mode, float_mode)
      .flag(f.single_flow, single_flow)
      .set(f.scratch_space, scratch)
      .address(f.scratch_base, k.scratch_base);
}

template <uint32_t Max>
[[nodiscard]] MemStatus finish(const Packer& p, const uint32_t (&d)[Max], uint32_t dwords, ArrayView<uint32_t> out) {
  if (!p.ok() || out.size() != dwords || dwords > Max) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t i = 0; i < dwords; ++i) out[i] = d[i];
  return MemStatus::Ok;
}

uint32_t slots_to_256(uint32_t slots) { return (slots + 1u) / 2u; }

bool blend_factor_valid(uint32_t f) { return (f >= 1 && f <= 10) || (f >= 17 && f <= 21) || (f >= 23 && f <= 26); }
bool blend_function_valid(uint32_t f) { return f <= 4; }

float min3(float a, float b, float c) {
  const float m = a < b ? a : b;
  return m < c ? m : c;
}
float max3(float a, float b, float c) {
  const float m = a > b ? a : b;
  return m > c ? m : c;
}

}  // namespace

uint32_t vs_state_dwords(GenIndex gen) { return state::VsState::kDwords[gen_slot(gen)]; }
uint32_t gs_state_dwords(GenIndex gen) { return state::GsState::kDwords[gen_slot(gen)]; }
uint32_t clip_state_dwords(GenIndex gen) { return state::ClipState::kDwords[gen_slot(gen)]; }
uint32_t sf_state_dwords(GenIndex gen) { return state::SfState::kDwords[gen_slot(gen)]; }
uint32_t wm_state_dwords(GenIndex gen) { return state::WmState::kDwords[gen_slot(gen)]; }
uint32_t cc_state_dwords(GenIndex gen) { return state::ColorCalcState::kDwords[gen_slot(gen)]; }

// --- VS

uint32_t vs_thread_field(Group group, uint32_t nr_vs) {
  const uint32_t chip = features(group, false).max_vs_threads;
  uint32_t threads = nr_vs / 2;
  threads = threads < 1 ? 1 : threads;
  threads = threads > chip ? chip : threads;
  return threads - 1;
}

MemStatus build_vs_state(Group group, const VsStateDesc& d, const UrbLayout& urb, ArrayView<uint32_t> out) {
  const GenIndex gen = gen_index(group);
  const bool ilk = gen == GenIndex::Ironlake;
  if (urb.nr_vs == 0 || urb.vs_rows == 0 || d.kernel.start == 0) [[unlikely]] return MemStatus::BadArgument;
  if (ilk && (urb.nr_vs & 3u) != 0) [[unlikely]] return MemStatus::BadArgument;   // the field counts units of 4 entries
  namespace f = state::VsState;
  uint32_t dw[8] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  pack_kernel(p, {f::kGrfRegisterCount, f::kKernelStartPointer, f::kFloatingPointMode, f::kSingleProgramFlow, f::kPerThreadScratchSpace,
                  f::kScratchSpaceBasePointer},
              d.kernel, ilk || d.single_program_flow, kAlternateFloat);
  p.set(f::kBindingTableEntryCount, d.binding_table_entries)
      .set(f::kDispatchGrfStartRegisterForUrbData, d.dispatch_grf)
      .set(f::kVertexUrbEntryReadOffset, 0)
      .set(f::kVertexUrbEntryReadLength, d.vertex_read_length)
      .set(f::kConstantUrbEntryReadOffset, d.constant_read_offset)
      .set(f::kConstantUrbEntryReadLength, d.constant_read_length)
      .flag(f::kStatisticsEnable, d.statistics)
      .set(f::kNumberOfUrbEntries, ilk ? urb.nr_vs >> 2 : urb.nr_vs)
      .set(f::kUrbEntryAllocationSize, urb.vs_rows - 1u)
      .set(f::kMaximumNumberOfThreads, vs_thread_field(group, urb.nr_vs))
      .set(f::kSamplerCount, d.sampler_count)
      .address(f::kSamplerStatePointer, d.sampler_state)
      .flag(f::kEnable, true)
      .flag(f::kVertexCacheDisable, d.vertex_cache_disable);
  if (d.vertex_read_length == 0) [[unlikely]] p.fail();
  return finish(p, dw, vs_state_dwords(gen), out);
}

// --- GS

MemStatus build_gs_state(Group group, const GsStateDesc& d, const UrbLayout& urb, ArrayView<uint32_t> out) {
  const GenIndex gen = gen_index(group);
  if (urb.nr_gs == 0 || urb.vs_rows == 0 || d.kernel.start == 0 || d.vue_slots == 0) [[unlikely]] return MemStatus::BadArgument;
  namespace f = state::GsState;
  uint32_t dw[8] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  pack_kernel(p, {f::kGrfRegisterCount, f::kKernelStartPointer, f::kFloatingPointMode, f::kSingleProgramFlow, f::kPerThreadScratchSpace,
                  f::kScratchSpaceBasePointer},
              d.kernel, true, kAlternateFloat);
  p.set(f::kDispatchGrfStartRegisterForUrbData, 1)
      .set(f::kVertexUrbEntryReadOffset, 0)
      .set(f::kVertexUrbEntryReadLength, slots_to_256(d.vue_slots))
      .set(f::kNumberOfUrbEntries, urb.nr_gs)
      .set(f::kUrbEntryAllocationSize, urb.vs_rows - 1u)
      .set(f::kMaximumNumberOfThreads, urb.nr_gs >= 8 ? 1u : 0u)   // two threads with 8 or more entries
      .set(f::kMaximumVpindex, 0);
  if (gen == GenIndex::G4x) p.flag(f::kRenderingEnable, true);
  if (gen == GenIndex::Ironlake) p.flag(f::kRenderingEnabled, true);
  return finish(p, dw, gs_state_dwords(gen), out);
}

// --- CLIP

MemStatus build_clip_state(Group group, const ClipStateDesc& d, const UrbLayout& urb, ArrayView<uint32_t> out) {
  const GenIndex gen = gen_index(group);
  if (urb.vs_rows == 0 || d.kernel.start == 0 || d.vue_slots == 0 || d.clip_viewport == 0) [[unlikely]] return MemStatus::BadArgument;
  if (static_cast<uint32_t>(d.mode) > 5) [[unlikely]] return MemStatus::BadArgument;
  uint32_t threads = 1;
  if (urb.nr_clip >= 10) threads = gen == GenIndex::Ironlake ? 16u : 2u;
  else if (urb.nr_clip < 5) [[unlikely]] return MemStatus::BadArgument;
  if (threads > 1 && (urb.nr_clip & 1u) != 0) [[unlikely]] return MemStatus::BadArgument;   // each thread gets half the entries
  uint32_t user_flags = d.user_planes;
  if (negative_w_erratum(group)) {
    // Six user planes only on the 965, and bit 6 is the negative-W erratum flag (11.3, 11.8).
    if ((d.user_planes & ~0x3Fu) != 0) [[unlikely]] return MemStatus::BadArgument;
    user_flags = (d.user_planes & 0x3Fu) | 0x40u;
  }
  namespace f = state::ClipState;
  uint32_t dw[12] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  pack_kernel(p, {f::kGrfRegisterCount, f::kKernelStartPointer, f::kFloatingPointMode, f::kSingleProgramFlow, f::kPerThreadScratchSpace,
                  f::kScratchSpaceBasePointer},
              d.kernel, true, kAlternateFloat);
  p.set(f::kDispatchGrfStartRegisterForUrbData, 1)
      .set(f::kVertexUrbEntryReadOffset, 0)
      .set(f::kVertexUrbEntryReadLength, slots_to_256(d.vue_slots))
      .set(f::kConstantUrbEntryReadOffset, d.constant_read_offset)
      .set(f::kConstantUrbEntryReadLength, d.constant_read_length)
      .set(f::kNumberOfUrbEntries, urb.nr_clip)
      .set(f::kUrbEntryAllocationSize, urb.vs_rows - 1u)
      .set(f::kMaximumNumberOfThreads, threads - 1u)
      .set(f::kClipMode, static_cast<uint32_t>(d.mode))
      .set(f::kUserclipdistanceCliptestEnableBitmask, user_flags)
      .flag(f::kUserclipflagsMustclipEnable, true)
      .flag(f::kGuardbandCliptestEnable, true)
      .flag(f::kViewportXyCliptestEnable, true)
      .flag(f::kViewportZCliptestEnable, d.depth_clip)
      .set(f::kApiMode, d.d3d_mode ? 1u : 0u)
      .set(f::kVertexPositionSpace, 0)   // NDC
      .address(f::kClipperViewportStatePointer, d.clip_viewport)
      .raw(7, float_bits(-1.0f))
      .raw(8, float_bits(1.0f))
      .raw(9, float_bits(-1.0f))
      .raw(10, float_bits(1.0f));
  // The negative-W clip test: G45/GM45 only (11.8; the companion lists the field on Ironlake too, the document and the reference
  // set it on G4X only).
  if (gen == GenIndex::G4x) p.flag(f::kNegativeWCliptestEnable, true);
  return finish(p, dw, clip_state_dwords(gen), out);
}

GuardBand compute_guard_band(float m00, float m11, float m30, float m31, uint32_t fb_width, uint32_t fb_height) {
  GuardBand g;
  if (m00 == 0.0f || m11 == 0.0f) return g;   // degenerate viewport: all zero
  const float w = static_cast<float>(fb_width), h = static_cast<float>(fb_height);
  const float x0 = min3(0.0f, m30 + m00, m30 - m00), x1 = max3(w, m30 + m00, m30 - m00);
  const float y0 = min3(0.0f, m31 + m11, m31 - m11), y1 = max3(h, m31 + m11, m31 - m11);
  const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
  constexpr float kHalf = 8192.0f;   // half the 16384-pixel rasteriser limit
  const float xa = (cx - kHalf - m30) / m00, xb = (cx + kHalf - m30) / m00;
  const float ya = (cy - kHalf - m31) / m11, yb = (cy + kHalf - m31) / m11;
  g.xmin = xa < xb ? xa : xb;
  g.xmax = xa < xb ? xb : xa;
  g.ymin = ya < yb ? ya : yb;
  g.ymax = ya < yb ? yb : ya;
  return g;
}

MemStatus build_clip_viewport(const GuardBand& g, ArrayView<uint32_t> out) {
  if (out.size() != state::ClipViewport::kDwords[0]) [[unlikely]] return MemStatus::BadArgument;
  out[0] = float_bits(g.xmin);
  out[1] = float_bits(g.xmax);
  out[2] = float_bits(g.ymin);
  out[3] = float_bits(g.ymax);
  return MemStatus::Ok;
}

// --- SF

uint32_t sf_line_width_field(float width, bool smooth) {
  float wanted = width;
  if (!(wanted > 0.0f)) wanted = 1.0f;
  if (smooth) {
    wanted = wanted < 1.5f ? 1.5f : wanted;   // a 1-pixel anti-aliased line comes out as garbage
  } else {
    wanted = static_cast<float>(static_cast<uint32_t>(wanted + 0.5f));   // round to an integer width
    wanted = wanted < 1.0f ? 1.0f : wanted;
  }
  return to_ufixed(wanted, 1, 15);   // u3.1
}

MemStatus build_sf_state(Group group, const SfStateDesc& d, const UrbLayout& urb, ArrayView<uint32_t> out) {
  const GenIndex gen = gen_index(group);
  if (urb.nr_sf == 0 || urb.sf_rows == 0 || d.kernel.start == 0 || d.sf_viewport == 0) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t chip = gen == GenIndex::Ironlake ? 48u : 24u;
  const uint32_t threads = urb.nr_sf < chip ? urb.nr_sf : chip;
  namespace f = state::SfState;
  uint32_t dw[8] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  pack_kernel(p, {f::kGrfRegisterCount, f::kKernelStartPointer, f::kFloatingPointMode, f::kSingleProgramFlow, f::kPerThreadScratchSpace,
                  f::kScratchSpaceBasePointer},
              d.kernel, false, kAlternateFloat);
  // Provoking vertices (11.9): last-vertex convention triangles 2, fans 2, lines 1; first-vertex convention 0, 1, 0.
  const uint32_t tri = d.first_vertex_convention ? 0u : 2u;
  const uint32_t fan = d.first_vertex_convention ? 1u : 2u;
  const uint32_t line = d.first_vertex_convention ? 0u : 1u;
  p.set(f::kDispatchGrfStartRegisterForUrbData, 3)
      .set(f::kVertexUrbEntryReadOffset, 1)
      .set(f::kVertexUrbEntryReadLength, d.vertex_read_length)
      .set(f::kNumberOfUrbEntries, urb.nr_sf)
      .set(f::kUrbEntryAllocationSize, urb.sf_rows - 1u)
      .set(f::kMaximumNumberOfThreads, threads - 1u)
      .address(f::kSetupViewportStateOffset, d.sf_viewport)
      .flag(f::kViewportTransformEnable, true)
      .set(f::kFrontWinding, d.front_ccw ? 1u : 0u)
      .set(f::kCullMode, static_cast<uint32_t>(d.cull))
      .flag(f::kScissorRectangleEnable, d.scissor)
      .set(f::kDestinationOriginHorizontalBias, 8)   // 0.5 in u0.4
      .set(f::kDestinationOriginVerticalBias, 8)
      .set(f::kPointRasterizationRule, 1)            // upper right
      .set(f::kLineWidth, sf_line_width_field(d.line_width, d.line_smooth))
      .flag(f::kAntialiasingEnable, d.line_smooth)
      .set(f::kLineEndCapAntialiasingRegionWidth, d.line_smooth ? 1u : 0u)   // 1.0 pixel for smooth lines, else 0.5
      .flag(f::kLastPixelEnable, d.last_pixel)
      .set(f::kPointWidth, to_ufixed(d.point_width, 3, 2047))
      .set(f::kPointWidthSource, d.point_size_from_vertex ? 0u : 1u)
      .flag(f::kSpritePointEnable, d.sprite_points)
      .set(f::kTriangleStripListProvokingVertexSelect, tri)
      .set(f::kTriangleFanProvokingVertexSelect, fan)
      .set(f::kLineStripListProvokingVertexSelect, line);
  if (gen != GenIndex::Gen4) p.set(f::kAaLineDistanceMode, 1);   // "true" distance; the field does not exist on the 965
  if (d.vertex_read_length == 0) [[unlikely]] p.fail();
  return finish(p, dw, sf_state_dwords(gen), out);
}

MemStatus build_sf_viewport(const SfViewportDesc& d, ArrayView<uint32_t> out) {
  if (out.size() != state::SfViewport::kDwords[0]) [[unlikely]] return MemStatus::BadArgument;
  if (d.scissor.xmin > d.scissor.xmax || d.scissor.ymin > d.scissor.ymax) [[unlikely]] return MemStatus::BadArgument;
  out[0] = float_bits(d.m00);
  out[1] = float_bits(d.m11);
  out[2] = float_bits(d.m22);
  out[3] = float_bits(d.m30);
  out[4] = float_bits(d.m31);
  out[5] = float_bits(d.m32);
  uint32_t rect[2] = {};
  Packer p(ArrayView<uint32_t>(rect), GenIndex::Gen4);   // SCISSOR_RECT is the same in all three generations
  p.set(state::ScissorRect::kScissorRectangleXMin, d.scissor.xmin)
      .set(state::ScissorRect::kScissorRectangleYMin, d.scissor.ymin)
      .set(state::ScissorRect::kScissorRectangleXMax, d.scissor.xmax)
      .set(state::ScissorRect::kScissorRectangleYMax, d.scissor.ymax);
  out[6] = rect[0];
  out[7] = rect[1];
  return MemStatus::Ok;
}

// --- WM

WmSlots ironlake_wm_slots(bool simd8, bool simd16, bool simd32) {
  WmSlots s;
  const uint32_t count = uint32_t{simd8} + uint32_t{simd16} + uint32_t{simd32};
  if (simd8) s.width[0] = 8;
  else if (simd16 && count == 1) s.width[0] = 16;
  else if (simd32 && count == 1) s.width[0] = 32;
  if (simd32 && count > 1) s.width[1] = 32;
  if (simd16 && count > 1) s.width[2] = 16;
  return s;
}

MemStatus build_wm_state(Group group, const WmStateDesc& d, ArrayView<uint32_t> out) {
  const GenIndex gen = gen_index(group);
  const bool ilk = gen == GenIndex::Ironlake;
  const PixelKernels& k = d.kernels;
  const uint32_t widths = uint32_t{k.has_simd8} + uint32_t{k.has_simd16} + uint32_t{k.has_simd32};
  if (widths == 0 || d.program == 0) [[unlikely]] return MemStatus::BadArgument;
  // 965/G4X: exactly one width (the reference never builds the jump-table program that several dispatch widths would need).
  if (!ilk && widths != 1) [[unlikely]] return MemStatus::BadArgument;
  uint32_t scratch = 0;
  if (!scratch_space_code(d.scratch_bytes, &scratch) || (d.scratch_bytes == 0 && d.scratch_base != 0)) [[unlikely]]
    return MemStatus::BadArgument;
  namespace f = state::WmState;
  uint32_t dw[12] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  auto kernel_of = [&](uint32_t width, uint32_t* start, uint32_t* grf) {
    const uint32_t offset = width == 8 ? k.offset8 : width == 16 ? k.offset16 : k.offset32;
    const uint32_t regs = width == 8 ? k.grf8 : width == 16 ? k.grf16 : k.grf32;
    if (uint64_t{d.program} + offset > 0xFFFFFFFFull || !grf_count_field(regs, grf)) [[unlikely]] return false;
    *start = d.program + offset;
    return true;
  };
  uint32_t starts[3] = {}, grfs[3] = {};
  if (ilk) {
    const WmSlots slots = ironlake_wm_slots(k.has_simd8, k.has_simd16, k.has_simd32);
    for (uint32_t s = 0; s < 3; ++s)
      if (slots.width[s] != 0 && !kernel_of(slots.width[s], &starts[s], &grfs[s])) [[unlikely]] return MemStatus::BadArgument;
  } else {
    const uint32_t width = k.has_simd8 ? 8u : k.has_simd16 ? 16u : 32u;
    if (!kernel_of(width, &starts[0], &grfs[0])) [[unlikely]] return MemStatus::BadArgument;
  }
  const bool kills = d.discards || d.alpha_test;
  const bool dispatch = d.writes_color || d.depth_write || d.stencil_write || d.writes_depth_computed || kills;
  const uint32_t max_threads = features(group, false).max_wm_threads;
  p.set(f::kGrfRegisterCount0, grfs[0])
      .address(f::kKernelStartPointer0, starts[0])
      .set(f::kDepthCoefficientUrbReadOffset, 1)
      .set(f::kFloatingPointMode, d.ieee_float ? 0u : kAlternateFloat)
      .set(f::kBindingTableEntryCount, d.binding_table_entries)
      .set(f::kPerThreadScratchSpace, scratch)
      .address(f::kScratchSpaceBasePointer, d.scratch_base)
      .set(f::kDispatchGrfStartRegisterForConstantSetupData0, k.dispatch_grf)
      .set(f::kSetupUrbEntryReadOffset, 0)
      .set(f::kSetupUrbEntryReadLength, d.varying_slots * 2u)
      .set(f::kConstantUrbEntryReadOffset, d.constant_read_offset)
      .set(f::kConstantUrbEntryReadLength, d.constant_read_length)
      .flag(f::kStatisticsEnable, d.statistics)
      .set(f::kSamplerCount, d.sampler_count)
      .address(f::kSamplerStatePointer, d.sampler_state)
      .flag(f::kN8PixelDispatchEnable, k.has_simd8)
      .flag(f::kN16PixelDispatchEnable, k.has_simd16)
      .flag(f::kN32PixelDispatchEnable, k.has_simd32)
      .flag(f::kLineStippleEnable, d.line_stipple)
      .flag(f::kPolygonStippleEnable, d.polygon_stipple)
      .flag(f::kGlobalDepthOffsetEnable, d.polygon_offset)
      .set(f::kLineAntialiasingRegionWidth, 0)          // 0.5 pixel
      .set(f::kLineEndCapAntialiasingRegionWidth, 1)    // 1.0 pixel
      .flag(f::kEarlyDepthTestEnable, true)
      .flag(f::kThreadDispatchEnable, dispatch)
      .flag(f::kPixelShaderUsesSourceDepth, d.uses_source_depth)
      .flag(f::kPixelShaderComputedDepth, d.writes_depth_computed)
      .flag(f::kPixelShaderKillsPixel, kills)
      .set(f::kMaximumNumberOfThreads, max_threads - 1u)
      .raw(6, d.polygon_offset ? float_bits(d.offset_units * 2.0f) : 0u)
      .raw(7, d.polygon_offset ? float_bits(d.offset_factor) : 0u);
  if (ilk) {
    // Slots 1 and 2 are dwords 8 and 9 (Kernel Start Pointer 1 and 2); the companion's pointer 3 stays 0.
    p.set(f::kGrfRegisterCount1, grfs[1]).address(f::kKernelStartPointer1, starts[1]);
    p.set(f::kGrfRegisterCount2, grfs[2]).address(f::kKernelStartPointer2, starts[2]);
  }
  return finish(p, dw, wm_state_dwords(gen), out);
}

// --- CC

BlendSetting effective_blend(const CcStateDesc& d) {
  if (d.dual_source_kernel && !d.blend.enable) {
    BlendSetting b;
    b.enable = true;
    b.color_function = enums::ColorBufferBlendFunction3d::kAdd;
    b.color_src = enums::ColorBufferBlendFactor3d::kOne;
    b.color_dst = enums::ColorBufferBlendFactor3d::kZero;
    b.alpha_function = b.color_function;
    b.alpha_src = b.color_src;
    b.alpha_dst = b.color_dst;
    return b;
  }
  return d.blend;
}

MemStatus build_cc_state(Group group, const CcStateDesc& d, ArrayView<uint32_t> out) {
  const GenIndex gen = gen_index(group);
  if (d.logic_op && !d.target_is_unorm) [[unlikely]] return MemStatus::Unsupported;
  if (d.dual_source_kernel && gen == GenIndex::Gen4) [[unlikely]] return MemStatus::Unsupported;
  const BlendSetting b = effective_blend(d);
  if (!blend_factor_valid(b.color_src) || !blend_factor_valid(b.color_dst) || !blend_factor_valid(b.alpha_src) ||
      !blend_factor_valid(b.alpha_dst) || !blend_function_valid(b.color_function) || !blend_function_valid(b.alpha_function)) [[unlikely]]
    return MemStatus::BadArgument;
  const bool stencil_write = d.stencil && (d.front.write_mask != 0 || (d.two_sided && d.back.write_mask != 0));
  namespace f = state::ColorCalcState;
  uint32_t dw[8] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  if (d.stencil) {
    p.flag(f::kStencilTestEnable, true)
        .set(f::kStencilTestFunction, d.front.function)
        .set(f::kStencilFailOp, d.front.fail)
        .set(f::kStencilPassDepthFailOp, d.front.depth_fail)
        .set(f::kStencilPassDepthPassOp, d.front.pass)
        .set(f::kStencilReferenceValue, d.front.reference)
        .set(f::kStencilTestMask, d.front.test_mask)
        .set(f::kStencilWriteMask, d.front.write_mask)
        .flag(f::kStencilBufferWriteEnable, stencil_write);
    if (d.two_sided) {
      p.flag(f::kDoubleSidedStencilEnable, true)
          .set(f::kBackfaceStencilTestFunction, d.back.function)
          .set(f::kBackfaceStencilFailOp, d.back.fail)
          .set(f::kBackfaceStencilPassDepthFailOp, d.back.depth_fail)
          .set(f::kBackfaceStencilPassDepthPassOp, d.back.pass)
          .set(f::kBackfaceStencilReferenceValue, d.back.reference)
          .set(f::kBackfaceStencilTestMask, d.back.test_mask)
          .set(f::kBackfaceStencilWriteMask, d.back.write_mask);
    }
  }
  if (d.depth_test) p.flag(f::kDepthTestEnable, true).set(f::kDepthTestFunction, d.depth_function);
  p.flag(f::kDepthBufferWriteEnable, d.depth_write);
  if (d.alpha_test) {
    p.flag(f::kAlphaTestEnable, true).set(f::kAlphaTestFunction, d.alpha_function).set(f::kAlphaTestFormat, 1);   // FLOAT32 reference
    p.raw(7, float_bits(d.alpha_reference));
  }
  if (d.logic_op) p.flag(f::kLogicOpEnable, true).set(f::kLogicOpFunction, d.logic_function);
  p.flag(f::kColorDitherEnable, d.dither);
  if (b.enable) {
    p.flag(f::kColorBufferBlendEnable, true)
        .set(f::kColorBlendFunction, b.color_function)
        .set(f::kSourceBlendFactor, b.color_src)
        .set(f::kDestinationBlendFactor, b.color_dst)
        .flag(f::kIndependentAlphaBlendEnable, b.independent_alpha)
        .set(f::kAlphaBlendFunction, b.independent_alpha ? b.alpha_function : b.color_function)
        .set(f::kSourceAlphaBlendFactor, b.independent_alpha ? b.alpha_src : b.color_src)
        .set(f::kDestinationAlphaBlendFactor, b.independent_alpha ? b.alpha_dst : b.color_dst);
  }
  p.address(f::kCcViewportStatePointer, d.cc_viewport).flag(f::kStatisticsEnable, d.statistics);
  if (d.cc_viewport == 0) [[unlikely]] p.fail();
  return finish(p, dw, cc_state_dwords(gen), out);
}

MemStatus build_cc_viewport(float min_depth, float max_depth, ArrayView<uint32_t> out) {
  if (out.size() != state::CcViewport::kDwords[0] || !(min_depth <= max_depth)) [[unlikely]] return MemStatus::BadArgument;
  out[0] = float_bits(min_depth);
  out[1] = float_bits(max_depth);
  return MemStatus::Ok;
}

// --- commands

MemStatus emit_global_depth_offset_clamp(GenIndex gen, float clamp, IntelMemCommandWriter& w) {
  const uint32_t d[2] = {cmd::StateGlobalDepthOffsetClamp3d::kHeader[gen_slot(gen)], float_bits(clamp)};
  if (!w.emit(ArrayView<const uint32_t>(d))) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus emit_poly_stipple_pattern(GenIndex gen, const uint32_t (&rows)[32], IntelMemCommandWriter& w) {
  if (!w.room(33)) [[unlikely]] return MemStatus::NoSpace;
  bool ok = w.emit(cmd::StatePolyStipplePattern3d::kHeader[gen_slot(gen)]);
  ok &= w.emit(ArrayView<const uint32_t>(rows));
  return ok ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus emit_poly_stipple_offset(GenIndex gen, uint32_t x, uint32_t y, IntelMemCommandWriter& w) {
  namespace f = cmd::StatePolyStippleOffset3d;
  uint32_t d[2] = {};
  Packer p(ArrayView<uint32_t>(d), gen);
  p.raw(0, f::kHeader[gen_slot(gen)]).set(f::kPolygonStippleXOffset, x).set(f::kPolygonStippleYOffset, y);
  return emit_packed(p, d, 2, w);
}

uint32_t line_stipple_inverse_repeat(uint32_t repeat) { return repeat == 0 ? 0u : (1u << 13) / repeat; }

MemStatus emit_line_stipple(GenIndex gen, bool enable, uint16_t pattern, uint32_t repeat, IntelMemCommandWriter& w) {
  namespace f = cmd::StateLineStipple3d;
  uint32_t d[3] = {};
  Packer p(ArrayView<uint32_t>(d), gen);
  p.raw(0, f::kHeader[gen_slot(gen)]);
  if (enable) {
    if (repeat == 0 || repeat > 256) [[unlikely]] return MemStatus::BadArgument;
    p.set(f::kLineStipplePattern, pattern)
        .set(f::kLineStippleRepeatCount, repeat)
        .set(f::kLineStippleInverseRepeatCount, line_stipple_inverse_repeat(repeat));
  }
  return emit_packed(p, d, 3, w);
}

MemStatus emit_drawing_rectangle(GenIndex gen, uint32_t fb_width, uint32_t fb_height, IntelMemCommandWriter& w) {
  if (fb_width == 0 || fb_height == 0) [[unlikely]] return MemStatus::BadArgument;
  namespace f = cmd::StateDrawingRectangle3d;
  uint32_t d[4] = {};
  Packer p(ArrayView<uint32_t>(d), gen);
  p.raw(0, f::kHeader[gen_slot(gen)])
      .set(f::kClippedDrawingRectangleXMax, fb_width - 1u)
      .set(f::kClippedDrawingRectangleYMax, fb_height - 1u);
  return emit_packed(p, d, 4, w);
}

MemStatus emit_constant_color(GenIndex gen, float r, float g, float b, float a, IntelMemCommandWriter& w) {
  const uint32_t d[5] = {cmd::StateConstantColor3d::kHeader[gen_slot(gen)], float_bits(r), float_bits(g), float_bits(b), float_bits(a)};
  if (!w.emit(ArrayView<const uint32_t>(d))) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen4
