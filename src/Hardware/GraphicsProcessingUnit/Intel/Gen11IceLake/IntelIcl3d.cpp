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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIcl3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclRenderState.hpp"

namespace hardware::intel_icl {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

namespace e = enums;

// A packet or structure being built: `N` dwords, every field put through put_field (a value that does not fit marks it bad).
template <uint32_t N>
struct Dwords {
  uint32_t v[N] = {};
  bool ok = true;
  void put(CommandField f, uint64_t value) { ok = put_field(ArrayView<uint32_t>(v, N), f, value) && ok; }
  void address(CommandField f, uint64_t a) { ok = put_address(ArrayView<uint32_t>(v, N), f, a) && ok; }
  ArrayView<const uint32_t> view() const { return ArrayView<const uint32_t>(v, N); }
};

// A command's header with its DWord Length.
constexpr uint32_t header(uint32_t opcode, uint32_t length, uint32_t bias) { return opcode | command_length(length, bias); }

template <uint32_t N>
Dwords<N> packet(uint32_t opcode, uint32_t bias) {
  Dwords<N> p;
  p.v[0] = header(opcode, N, bias);
  return p;
}

uint32_t float_bits(float f) { return __builtin_bit_cast(uint32_t, f); }

// The writer has room for `dwords`; NoSpace (and the writer marked failed, as the 11.5 rule emitters do) when not.
MemStatus reserve(IntelMemCommandWriter& w, uint64_t dwords) {
  if (!w.room(dwords)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  return MemStatus::Ok;
}

template <uint32_t N>
MemStatus emit_one(IntelMemCommandWriter& w, const Dwords<N>& p) {
  if (!p.ok) [[unlikely]] return MemStatus::BadArgument;
  const MemStatus st = reserve(w, N);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return w.emit(p.view()) ? MemStatus::Ok : MemStatus::NoSpace;
}

// Several built packets, all or none.
MemStatus emit_all(IntelMemCommandWriter& w, ArrayView<const ArrayView<const uint32_t>> packets) {
  uint64_t total = 0;
  for (const ArrayView<const uint32_t>& p : packets) total += p.size();
  const MemStatus st = reserve(w, total);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  for (const ArrayView<const uint32_t>& p : packets)
    if (!w.emit(p)) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

constexpr bool blend_factor_ok(uint32_t f) { return (f >= 1 && f <= 10) || (f >= 17 && f <= 21) || (f >= 23 && f <= 26); }
constexpr bool blend_function_ok(uint32_t f) { return f <= e::gfx3d_color_buffer_blend_function::kMax; }
constexpr bool address_mode_ok(uint32_t m) { return m <= e::texture_coordinate_mode::kMirror101; }
bool finite(float f) { return f == f && f - f == 0.0f; }

}  // namespace

// ---------------------------------------------------------------- URB

MemStatus plan_urb(const IclTopology& topology, uint32_t vue_bytes, IclUrbPlan* out) {
  *out = IclUrbPlan{};
  if (vue_bytes == 0 || vue_bytes > 512u * kUrbRowBytes) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t rows = (vue_bytes + kUrbRowBytes - 1) / kUrbRowBytes;
  const uint32_t entry_bytes = rows * kUrbRowBytes;
  const uint32_t granularity = rows < 9 ? 8u : 1u;
  const uint32_t chunks = urb_kib(topology) / kUrbChunkKib;
  if (chunks <= kUrbPushConstantChunks) [[unlikely]] return MemStatus::NoSpace;
  const uint64_t bytes = uint64_t{chunks - kUrbPushConstantChunks} * kUrbChunkBytes;
  uint64_t entries = bytes / entry_bytes;
  entries = entries < kVsMaxUrbEntries ? entries : kVsMaxUrbEntries;
  entries -= entries % granularity;
  if (entries < kVsMinUrbEntries) [[unlikely]] return MemStatus::NoSpace;
  out->vs_start = kUrbPushConstantChunks;
  out->vs_entries = static_cast<uint32_t>(entries);
  out->vs_entry_rows = rows;
  return MemStatus::Ok;
}

MemStatus emit_urb(IntelMemCommandWriter& w, const IclUrbPlan& plan) {
  if (plan.vs_entry_rows == 0 || plan.vs_entries == 0) [[unlikely]] return MemStatus::BadArgument;
  namespace c = command;
  // 11.2: VS 0..16 KiB, PS 16..32 KiB; the stages that are off get none.
  auto alloc = [](uint32_t opcode, uint32_t offset_kib, uint32_t size_kib) {
    Dwords<2> p = packet<2>(opcode, c::gfx3dstate_push_constant_alloc_vs::kBias);
    p.put(c::gfx3dstate_push_constant_alloc_vs::kConstantBufferOffset, offset_kib);
    p.put(c::gfx3dstate_push_constant_alloc_vs::kConstantBufferSize, size_kib);
    return p;
  };
  const Dwords<2> a_vs = alloc(c::gfx3dstate_push_constant_alloc_vs::kHeader, 0, kVsPushConstantKib);
  const Dwords<2> a_hs = alloc(c::gfx3dstate_push_constant_alloc_hs::kHeader, 0, 0);
  const Dwords<2> a_ds = alloc(c::gfx3dstate_push_constant_alloc_ds::kHeader, 0, 0);
  const Dwords<2> a_gs = alloc(c::gfx3dstate_push_constant_alloc_gs::kHeader, 0, 0);
  const Dwords<2> a_ps = alloc(c::gfx3dstate_push_constant_alloc_ps::kHeader, kVsPushConstantKib, kPsPushConstantKib);
  Dwords<2> vs = packet<2>(c::gfx3dstate_urb_vs::kHeader, c::gfx3dstate_urb_vs::kBias);
  vs.put(c::gfx3dstate_urb_vs::kVsUrbStartingAddress, plan.vs_start);
  vs.put(c::gfx3dstate_urb_vs::kVsUrbEntryAllocationSize, plan.vs_entry_rows - 1);
  vs.put(c::gfx3dstate_urb_vs::kVsNumberOfUrbEntries, plan.vs_entries);
  // Disabled stages: the first valid chunk and no entries (11.2).
  Dwords<2> hs = packet<2>(c::gfx3dstate_urb_hs::kHeader, c::gfx3dstate_urb_hs::kBias);
  hs.put(c::gfx3dstate_urb_hs::kHsUrbStartingAddress, plan.vs_start);
  Dwords<2> ds = packet<2>(c::gfx3dstate_urb_ds::kHeader, c::gfx3dstate_urb_ds::kBias);
  ds.put(c::gfx3dstate_urb_ds::kDsUrbStartingAddress, plan.vs_start);
  Dwords<2> gs = packet<2>(c::gfx3dstate_urb_gs::kHeader, c::gfx3dstate_urb_gs::kBias);
  gs.put(c::gfx3dstate_urb_gs::kGsUrbStartingAddress, plan.vs_start);
  if (!(a_vs.ok && a_ps.ok && vs.ok && hs.ok && ds.ok && gs.ok)) [[unlikely]] return MemStatus::BadArgument;
  const ArrayView<const uint32_t> all[] = {a_vs.view(), a_hs.view(), a_ds.view(), a_gs.view(), a_ps.view(),
                                           vs.view(),   hs.view(),   ds.view(),   gs.view()};
  return emit_all(w, ArrayView<const ArrayView<const uint32_t>>(all));
}

// ---------------------------------------------------------------- stages

MemStatus emit_vs(IntelMemCommandWriter& w, const IclVsState& s) {
  namespace v = command::gfx3dstate_vs;
  if ((s.kernel_offset & 63) != 0 || s.binding_entries > 255 || s.urb_read_length == 0 || s.urb_read_length > 63 || s.grf_start > 31 ||
      s.vue_slots < 2 || s.vue_slots > 32 || s.scratch_encoding > 11 || (s.scratch_offset & 1023) != 0) [[unlikely]]
    return MemStatus::BadArgument;
  Dwords<v::kLength> p = packet<v::kLength>(v::kHeader, v::kBias);
  p.address(v::kKernelStartPointer, s.kernel_offset);
  p.put(v::kBindingTableEntryCount, s.binding_entries);
  p.put(v::kSamplerCount, 0);   // Wa_1606682166
  p.put(v::kFloatingPointMode, v::kFloatingPointMode_Ieee754);
  if (s.scratch_offset != 0) {
    p.put(v::kPerThreadScratchSpace, s.scratch_encoding);
    p.address(v::kScratchSpaceBasePointer, s.scratch_offset);
  }
  p.put(v::kDispatchGrfStartRegisterForUrbData, s.grf_start);
  p.put(v::kVertexUrbEntryReadLength, s.urb_read_length);
  p.put(v::kVertexUrbEntryReadOffset, 0);
  p.put(v::kEnable, 1);
  p.put(v::kSimd8DispatchEnable, 1);
  p.put(v::kStatisticsEnable, s.statistics ? 1 : 0);
  p.put(v::kMaximumNumberOfThreads, kVsMaxThreads - 1);
  // The part of the VUE after the header and the position (256-bit units: two slots), at least one unit.
  const uint32_t rest = (s.vue_slots - 2 + 1) / 2;
  p.put(v::kVertexUrbEntryOutputReadOffset, 1);
  p.put(v::kVertexUrbEntryOutputLength, rest == 0 ? 1 : rest);
  return emit_one(w, p);
}

MemStatus emit_disabled_stages(IntelMemCommandWriter& w) {
  namespace c = command;
  const Dwords<c::gfx3dstate_hs::kLength> hs = packet<c::gfx3dstate_hs::kLength>(c::gfx3dstate_hs::kHeader, c::gfx3dstate_hs::kBias);
  const Dwords<c::gfx3dstate_te::kLength> te = packet<c::gfx3dstate_te::kLength>(c::gfx3dstate_te::kHeader, c::gfx3dstate_te::kBias);
  const Dwords<c::gfx3dstate_ds::kLength> ds = packet<c::gfx3dstate_ds::kLength>(c::gfx3dstate_ds::kHeader, c::gfx3dstate_ds::kBias);
  const Dwords<c::gfx3dstate_gs::kLength> gs = packet<c::gfx3dstate_gs::kLength>(c::gfx3dstate_gs::kHeader, c::gfx3dstate_gs::kBias);
  const Dwords<c::gfx3dstate_streamout::kLength> so =
      packet<c::gfx3dstate_streamout::kLength>(c::gfx3dstate_streamout::kHeader, c::gfx3dstate_streamout::kBias);
  const ArrayView<const uint32_t> all[] = {hs.view(), te.view(), ds.view(), gs.view(), so.view()};
  return emit_all(w, ArrayView<const ArrayView<const uint32_t>>(all));
}

MemStatus emit_sbe(IntelMemCommandWriter& w, ArrayView<const IclSbeInput> inputs, uint32_t vue_slots) {
  namespace s = command::gfx3dstate_sbe;
  namespace z = command::gfx3dstate_sbe_swiz;
  namespace d = structure::sf_output_attribute_detail;
  if (inputs.size() > kSbeMaxInputs || vue_slots < 2 || vue_slots > 64) [[unlikely]] return MemStatus::BadArgument;
  uint32_t highest = 2;   // the highest slot read + 1 (at least the first slot past the position)
  for (const IclSbeInput& in : inputs) {
    if (in.vue_slot == -1) continue;
    if (in.vue_slot < 2 || static_cast<uint32_t>(in.vue_slot) >= vue_slots || in.vue_slot - 2 > 31) [[unlikely]] return MemStatus::BadArgument;
    const uint32_t end = static_cast<uint32_t>(in.vue_slot) + 1;
    highest = end > highest ? end : highest;
  }
  Dwords<s::kLength> sbe = packet<s::kLength>(s::kHeader, s::kBias);
  sbe.put(s::kNumberOfSfOutputAttributes, inputs.size());
  sbe.put(s::kAttributeSwizzleEnable, 1);
  sbe.put(s::kForceVertexUrbEntryReadOffset, 1);
  sbe.put(s::kForceVertexUrbEntryReadLength, 1);
  sbe.put(s::kVertexUrbEntryReadOffset, 1);   // past the header and the position (256-bit units)
  const uint32_t read_length = (highest - 2 + 1) / 2;
  sbe.put(s::kVertexUrbEntryReadLength, read_length == 0 ? 1 : read_length);
  sbe.put(s::kPointSpriteTextureCoordinateOrigin, s::kPointSpriteTextureCoordinateOrigin_Upperleft);
  uint32_t flat = 0;
  Dwords<z::kLength> swiz = packet<z::kLength>(z::kHeader, z::kBias);
  for (uint64_t k = 0; k < inputs.size(); ++k) {
    const IclSbeInput& in = inputs[k];
    flat |= (in.flat ? 1u : 0u) << k;
    // Active component format XYZW, two bits per attribute in the group from dword 4.
    const CommandField acf{static_cast<uint16_t>(s::kGroup0.dword + (k * s::kGroup0.bits) / 32), static_cast<uint16_t>((k * s::kGroup0.bits) % 32),
                           static_cast<uint16_t>(s::kGroup0AttributeActiveComponentFormat.width)};
    sbe.put(acf, s::kGroup0AttributeActiveComponentFormat_Xyzw);
    uint32_t detail = 0;
    if (in.vue_slot >= 2) {
      detail = d::kSourceAttribute.place(static_cast<uint32_t>(in.vue_slot - 2)) | d::kSwizzleSelect.place(d::kSwizzleSelect_Inputattr);
    } else {
      // No VS output: every component overridden with the constant (0, 0, 0, 0).
      detail = d::kConstantSource.place(d::kConstantSource_Const0000) | d::kComponentOverrideX.place(1) | d::kComponentOverrideY.place(1) |
               d::kComponentOverrideZ.place(1) | d::kComponentOverrideW.place(1);
    }
    if (k < z::kGroup0.count) {
      const CommandField attr{static_cast<uint16_t>(z::kGroup0.dword + (k * z::kGroup0.bits) / 32), static_cast<uint16_t>((k * z::kGroup0.bits) % 32),
                              static_cast<uint16_t>(z::kGroup0Attribute.width)};
      swiz.put(attr, detail);
    }
  }
  sbe.put(s::kConstantInterpolationEnable, flat);
  if (!sbe.ok || !swiz.ok) [[unlikely]] return MemStatus::BadArgument;
  const ArrayView<const uint32_t> all[] = {sbe.view(), swiz.view()};
  return emit_all(w, ArrayView<const ArrayView<const uint32_t>>(all));
}

MemStatus emit_ps(IntelMemCommandWriter& w, const IclPsState& s) {
  namespace p = command::gfx3dstate_ps;
  namespace x = command::gfx3dstate_ps_extra;
  namespace m = command::gfx3dstate_wm;
  if ((s.kernel_offset & 63) != 0 || s.binding_entries > 255 || s.grf_start > 127 || s.barycentric_modes > 63 || s.scratch_encoding > 11 ||
      (s.scratch_offset & 1023) != 0) [[unlikely]]
    return MemStatus::BadArgument;
  Dwords<p::kLength> ps = packet<p::kLength>(p::kHeader, p::kBias);
  ps.address(p::kKernelStartPointer0, s.kernel_offset);
  ps.put(p::kBindingTableEntryCount, s.binding_entries);
  ps.put(p::kSamplerCount, 0);   // Wa_1606682166
  ps.put(p::kFloatingPointMode, p::kFloatingPointMode_Ieee754);
  if (s.scratch_offset != 0) {
    ps.put(p::kPerThreadScratchSpace, s.scratch_encoding);
    ps.address(p::kScratchSpaceBasePointer, s.scratch_offset);
  }
  ps.put(p::k8PixelDispatchEnable, 1);
  ps.put(p::kPositionXyOffsetSelect, p::kPositionXyOffsetSelect_PosoffsetNone);
  ps.put(p::kPushConstantEnable, s.push_constants ? 1 : 0);
  ps.put(p::kMaximumNumberOfThreadsPerPsd, kPsMaxThreadsPerPsd - 1);
  ps.put(p::kDispatchGrfStartRegisterForConstantSetupData0, s.grf_start);
  Dwords<x::kLength> extra = packet<x::kLength>(x::kHeader, x::kBias);
  extra.put(x::kPixelShaderValid, 1);
  extra.put(x::kAttributeEnable, s.attributes ? 1 : 0);
  extra.put(x::kPixelShaderKillsPixel, s.kills ? 1 : 0);
  extra.put(x::kPixelShaderComputedDepthMode, s.computed_depth ? x::kPixelShaderComputedDepthMode_PscdepthOn : x::kPixelShaderComputedDepthMode_PscdepthOff);
  extra.put(x::kPixelShaderUsesSourceDepth, s.source_depth ? 1 : 0);
  extra.put(x::kPixelShaderUsesSourceW, s.source_w ? 1 : 0);
  extra.put(x::kPixelShaderDoesNotWriteToRt, s.writes_render_target ? 0 : 1);
  extra.put(x::kInputCoverageMaskState, x::kInputCoverageMaskState_None);
  Dwords<m::kLength> wm = packet<m::kLength>(m::kHeader, m::kBias);
  wm.put(m::kStatisticsEnable, s.statistics ? 1 : 0);
  wm.put(m::kBarycentricInterpolationMode, s.barycentric_modes);
  wm.put(m::kEarlyDepthStencilControl, m::kEarlyDepthStencilControl_EdscNormal);
  wm.put(m::kPositionZwInterpolationMode, m::kPositionZwInterpolationMode_InterpPixel);
  wm.put(m::kPointRasterizationRule, m::kPointRasterizationRule_RastruleUpperRight);
  wm.put(m::kLineAntialiasingRegionWidth, m::kLineAntialiasingRegionWidth_10Pixels);
  wm.put(m::kLineEndCapAntialiasingRegionWidth, m::kLineEndCapAntialiasingRegionWidth_05Pixels);
  if (!ps.ok || !extra.ok || !wm.ok) [[unlikely]] return MemStatus::BadArgument;
  const ArrayView<const uint32_t> all[] = {ps.view(), extra.view(), wm.view()};
  return emit_all(w, ArrayView<const ArrayView<const uint32_t>>(all));
}

// ---------------------------------------------------------------- rasteriser

MemStatus emit_raster(IntelMemCommandWriter& w, const IclRasterState& s) {
  namespace c = command::gfx3dstate_clip;
  namespace f = command::gfx3dstate_sf;
  namespace r = command::gfx3dstate_raster;
  if (static_cast<uint32_t>(s.cull) > static_cast<uint32_t>(IclCull::Front)) [[unlikely]] return MemStatus::BadArgument;
  // Provoking vertex: lists and strips take vertex 0 or 2 (1 for lines); fans take 1 or 2 (the first of a fan is the hub).
  const uint32_t tri = s.provoking_last ? 2u : 0u, line = s.provoking_last ? 1u : 0u, fan = s.provoking_last ? 2u : 1u;
  Dwords<c::kLength> clip = packet<c::kLength>(c::kHeader, c::kBias);
  clip.put(c::kStatisticsEnable, s.statistics ? 1 : 0);
  clip.put(c::kEarlyCullEnable, 1);
  clip.put(c::kVertexSubPixelPrecisionSelect, c::kVertexSubPixelPrecisionSelect_8Bit);
  clip.put(c::kTriangleStripListProvokingVertexSelect, tri);
  clip.put(c::kLineStripListProvokingVertexSelect, line);
  clip.put(c::kTriangleFanProvokingVertexSelect, fan);
  clip.put(c::kClipEnable, 1);
  clip.put(c::kApiMode, c::kApiMode_ApimodeD3d);   // clip space 0 <= z <= w
  clip.put(c::kViewportXyClipTestEnable, 1);
  clip.put(c::kGuardbandClipTestEnable, 1);
  clip.put(c::kClipMode, c::kClipMode_ClipmodeNormal);
  clip.put(c::kMinimumPointWidth, 1);      // 0.125 (u8.3)
  clip.put(c::kMaximumPointWidth, 2047);   // 255.875
  clip.put(c::kMaximumVpIndex, 0);
  Dwords<f::kLength> sf = packet<f::kLength>(f::kHeader, f::kBias);
  sf.put(f::kViewportTransformEnable, 1);
  sf.put(f::kStatisticsEnable, s.statistics ? 1 : 0);
  sf.put(f::kLineWidth, 1u << 7);   // 1.0 (u11.7)
  sf.put(f::kPointWidthSource, f::kPointWidthSource_State);
  sf.put(f::kPointWidth, 1u << 3);   // 1.0 (u8.3)
  sf.put(f::kAaLineDistanceMode, f::kAaLineDistanceMode_AalinedistanceTrue);
  sf.put(f::kTriangleStripListProvokingVertexSelect, tri);
  sf.put(f::kLineStripListProvokingVertexSelect, line);
  sf.put(f::kTriangleFanProvokingVertexSelect, fan);
  Dwords<r::kLength> rs = packet<r::kLength>(r::kHeader, r::kBias);
  constexpr uint32_t kCull[3] = {r::kCullMode_None, r::kCullMode_Back, r::kCullMode_Front};
  rs.put(r::kCullMode, kCull[static_cast<uint32_t>(s.cull)]);
  rs.put(r::kFrontWinding, s.front_ccw ? r::kFrontWinding_CounterClockwise : r::kFrontWinding_Clockwise);
  rs.put(r::kScissorRectangleEnable, 1);
  rs.put(r::kViewportZNearClipTestEnable, s.depth_clip ? 1 : 0);
  rs.put(r::kViewportZFarClipTestEnable, s.depth_clip ? 1 : 0);
  rs.put(r::kApiMode, r::kApiMode_Dx101);
  rs.put(r::kFrontFaceFillMode, r::kFrontFaceFillMode_Solid);
  rs.put(r::kBackFaceFillMode, r::kBackFaceFillMode_Solid);
  rs.put(r::kDxMultisampleRasterizationMode, r::kDxMultisampleRasterizationMode_MsrastmodeOffPixel);
  rs.put(r::kForcedSampleCount, r::kForcedSampleCount_Numrastsamples0);
  if (!clip.ok || !sf.ok || !rs.ok) [[unlikely]] return MemStatus::BadArgument;
  const ArrayView<const uint32_t> all[] = {clip.view(), sf.view(), rs.view()};
  return emit_all(w, ArrayView<const ArrayView<const uint32_t>>(all));
}

// ---------------------------------------------------------------- viewport and scissor

bool build_sf_clip_viewport(const IclViewport& v, ArrayView<uint32_t> dwords) {
  namespace s = structure::sf_clip_viewport;
  if (dwords.size() < s::kLength || !finite(v.x) || !finite(v.y) || !finite(v.width) || !finite(v.height) || !(v.width > 0.0f) ||
      !(v.height > 0.0f) || !finite(v.min_depth) || !finite(v.max_depth)) [[unlikely]]
    return false;
  const float sx = v.width * 0.5f, sy = v.height * 0.5f;
  const float cx = v.x + sx, cy = v.y + sy;
  // The guard band: the whole drawing area (-16384 .. 16384 pixels each way) in NDC, so that only primitives leaving it are clipped.
  constexpr float kGuard = 16384.0f;
  ArrayView<uint32_t> out = dwords.first(s::kLength);
  out.fill(0);
  out[s::kViewportMatrixElementM00.dword] = float_bits(sx);
  out[s::kViewportMatrixElementM11.dword] = float_bits(sy);
  out[s::kViewportMatrixElementM22.dword] = float_bits(v.max_depth - v.min_depth);
  out[s::kViewportMatrixElementM30.dword] = float_bits(cx);
  out[s::kViewportMatrixElementM31.dword] = float_bits(cy);
  out[s::kViewportMatrixElementM32.dword] = float_bits(v.min_depth);
  out[s::kXMinClipGuardband.dword] = float_bits((-kGuard - cx) / sx);
  out[s::kXMaxClipGuardband.dword] = float_bits((kGuard - cx) / sx);
  out[s::kYMinClipGuardband.dword] = float_bits((-kGuard - cy) / sy);
  out[s::kYMaxClipGuardband.dword] = float_bits((kGuard - cy) / sy);
  // The viewport's pixels in screen space, inside the drawing area.
  float x0 = v.x, y0 = v.y, x1 = v.x + v.width - 1.0f, y1 = v.y + v.height - 1.0f;
  x0 = x0 < 0.0f ? 0.0f : x0;
  y0 = y0 < 0.0f ? 0.0f : y0;
  x1 = x1 > kGuard - 1.0f ? kGuard - 1.0f : x1;
  y1 = y1 > kGuard - 1.0f ? kGuard - 1.0f : y1;
  out[s::kXMinViewport.dword] = float_bits(x0);
  out[s::kXMaxViewport.dword] = float_bits(x1);
  out[s::kYMinViewport.dword] = float_bits(y0);
  out[s::kYMaxViewport.dword] = float_bits(y1);
  return true;
}

bool build_cc_viewport(const IclViewport& v, ArrayView<uint32_t> dwords) {
  namespace c = structure::cc_viewport;
  if (dwords.size() < c::kLength || !finite(v.min_depth) || !finite(v.max_depth)) [[unlikely]] return false;
  const float lo = v.min_depth < v.max_depth ? v.min_depth : v.max_depth;
  const float hi = v.min_depth < v.max_depth ? v.max_depth : v.min_depth;
  dwords[c::kMinimumDepth.dword] = float_bits(lo);
  dwords[c::kMaximumDepth.dword] = float_bits(hi);
  return true;
}

bool build_scissor(int32_t x, int32_t y, uint32_t width, uint32_t height, ArrayView<uint32_t> dwords) {
  namespace s = structure::scissor_rect;
  if (dwords.size() < s::kLength) [[unlikely]] return false;
  // Clamp to the drawing area; what is left may be empty (min > max draws nothing).
  int64_t x0 = x, y0 = y, x1 = int64_t{x} + width - 1, y1 = int64_t{y} + height - 1;
  x0 = x0 < 0 ? 0 : x0;
  y0 = y0 < 0 ? 0 : y0;
  x1 = x1 > 16383 ? 16383 : x1;
  y1 = y1 > 16383 ? 16383 : y1;
  const bool empty = width == 0 || height == 0 || x1 < x0 || y1 < y0;
  const uint32_t ux0 = empty ? 1u : static_cast<uint32_t>(x0), uy0 = empty ? 1u : static_cast<uint32_t>(y0);
  const uint32_t ux1 = empty ? 0u : static_cast<uint32_t>(x1), uy1 = empty ? 0u : static_cast<uint32_t>(y1);
  dwords[0] = s::kScissorRectangleXMin.place(ux0) | s::kScissorRectangleYMin.place(uy0);
  dwords[1] = s::kScissorRectangleXMax.place(ux1) | s::kScissorRectangleYMax.place(uy1);
  return true;
}

MemStatus emit_viewport_pointers(IntelMemCommandWriter& w, uint32_t sf_clip, uint32_t cc, uint32_t scissor) {
  namespace c = command;
  if ((sf_clip & 63) != 0 || (cc & 31) != 0 || (scissor & 63) != 0) [[unlikely]] return MemStatus::BadArgument;
  Dwords<2> a = packet<2>(c::gfx3dstate_viewport_state_pointers_sf_clip::kHeader, c::gfx3dstate_viewport_state_pointers_sf_clip::kBias);
  a.address(c::gfx3dstate_viewport_state_pointers_sf_clip::kSfClipViewportPointer, sf_clip);
  Dwords<2> b = packet<2>(c::gfx3dstate_viewport_state_pointers_cc::kHeader, c::gfx3dstate_viewport_state_pointers_cc::kBias);
  b.address(c::gfx3dstate_viewport_state_pointers_cc::kCcViewportPointer, cc);
  Dwords<2> s = packet<2>(c::gfx3dstate_scissor_state_pointers::kHeader, c::gfx3dstate_scissor_state_pointers::kBias);
  s.address(c::gfx3dstate_scissor_state_pointers::kScissorRectPointer, scissor);
  if (!a.ok || !b.ok || !s.ok) [[unlikely]] return MemStatus::BadArgument;
  const ArrayView<const uint32_t> all[] = {a.view(), b.view(), s.view()};
  return emit_all(w, ArrayView<const ArrayView<const uint32_t>>(all));
}

// ---------------------------------------------------------------- blending

bool build_blend_state(ArrayView<const IclBlendTarget> targets, ArrayView<uint32_t> dwords) {
  namespace b = structure::blend_state;
  namespace t = structure::blend_state_entry;
  if (targets.size() > kMaxRenderTargets || dwords.size() < 1 + 2 * targets.size()) [[unlikely]] return false;
  bool independent_alpha = false;
  for (const IclBlendTarget& x : targets) {
    if (!blend_factor_ok(x.src_color) || !blend_factor_ok(x.dst_color) || !blend_factor_ok(x.src_alpha) || !blend_factor_ok(x.dst_alpha) ||
        !blend_function_ok(x.color_op) || !blend_function_ok(x.alpha_op) || x.write_mask > 0xF) [[unlikely]]
      return false;
    independent_alpha |= x.enable & ((x.src_alpha != x.src_color) | (x.dst_alpha != x.dst_color) | (x.alpha_op != x.color_op));
  }
  dwords[0] = b::kIndependentAlphaBlendEnable.place(independent_alpha ? 1u : 0u);
  for (uint64_t i = 0; i < targets.size(); ++i) {
    const IclBlendTarget& x = targets[i];
    uint32_t d0 = t::kColorBufferBlendEnable.place(x.enable ? 1u : 0u) | t::kSourceBlendFactor.place(x.src_color) |
                  t::kDestinationBlendFactor.place(x.dst_color) | t::kColorBlendFunction.place(x.color_op) |
                  t::kSourceAlphaBlendFactor.place(x.src_alpha) | t::kDestinationAlphaBlendFactor.place(x.dst_alpha) |
                  t::kAlphaBlendFunction.place(x.alpha_op);
    d0 |= t::kWriteDisableRed.place((x.write_mask & 1u) ? 0u : 1u) | t::kWriteDisableGreen.place((x.write_mask & 2u) ? 0u : 1u) |
          t::kWriteDisableBlue.place((x.write_mask & 4u) ? 0u : 1u) | t::kWriteDisableAlpha.place((x.write_mask & 8u) ? 0u : 1u);
    // Colours clamped to the target format's range before and after blending.
    const uint32_t d1 = t::kPreBlendColorClampEnable.place(1) | t::kPostBlendColorClampEnable.place(1) |
                        t::kColorClampRange.place(t::kColorClampRange_ColorclampRtformat);
    dwords[1 + 2 * i] = d0;
    dwords[2 + 2 * i] = d1;
  }
  return true;
}

bool build_color_calc_state(const float (&constant)[4], ArrayView<uint32_t> dwords) {
  namespace c = structure::color_calc_state;
  if (dwords.size() < c::kLength) [[unlikely]] return false;
  dwords.first(c::kLength).fill(0);
  dwords[c::kBlendConstantColorRed.dword] = float_bits(constant[0]);
  dwords[c::kBlendConstantColorGreen.dword] = float_bits(constant[1]);
  dwords[c::kBlendConstantColorBlue.dword] = float_bits(constant[2]);
  dwords[c::kBlendConstantColorAlpha.dword] = float_bits(constant[3]);
  return true;
}

MemStatus emit_blend(IntelMemCommandWriter& w, uint32_t blend_offset, uint32_t cc_offset, const IclBlendTarget& t0, bool has_target) {
  namespace c = command;
  namespace pb = command::gfx3dstate_ps_blend;
  if ((blend_offset & 63) != 0 || (cc_offset & 63) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (!blend_factor_ok(t0.src_color) || !blend_factor_ok(t0.dst_color) || !blend_factor_ok(t0.src_alpha) || !blend_factor_ok(t0.dst_alpha)) [[unlikely]]
    return MemStatus::BadArgument;
  Dwords<2> bp = packet<2>(c::gfx3dstate_blend_state_pointers::kHeader, c::gfx3dstate_blend_state_pointers::kBias);
  bp.address(c::gfx3dstate_blend_state_pointers::kBlendStatePointer, blend_offset);
  bp.put(c::gfx3dstate_blend_state_pointers::kBlendStatePointerValid, 1);
  Dwords<2> cp = packet<2>(c::gfx3dstate_cc_state_pointers::kHeader, c::gfx3dstate_cc_state_pointers::kBias);
  cp.address(c::gfx3dstate_cc_state_pointers::kColorCalcStatePointer, cc_offset);
  cp.put(c::gfx3dstate_cc_state_pointers::kColorCalcStatePointerValid, 1);
  Dwords<pb::kLength> ps = packet<pb::kLength>(pb::kHeader, pb::kBias);
  const bool blend = has_target && t0.enable;
  ps.put(pb::kColorBufferBlendEnable, blend ? 1 : 0);
  ps.put(pb::kSourceBlendFactor, t0.src_color);
  ps.put(pb::kDestinationBlendFactor, t0.dst_color);
  ps.put(pb::kSourceAlphaBlendFactor, t0.src_alpha);
  ps.put(pb::kDestinationAlphaBlendFactor, t0.dst_alpha);
  ps.put(pb::kIndependentAlphaBlendEnable, blend && ((t0.src_alpha != t0.src_color) | (t0.dst_alpha != t0.dst_color)) ? 1 : 0);
  if (!bp.ok || !cp.ok || !ps.ok) [[unlikely]] return MemStatus::BadArgument;
  const ArrayView<const uint32_t> all[] = {bp.view(), cp.view(), ps.view()};
  return emit_all(w, ArrayView<const ArrayView<const uint32_t>>(all));
}

// ---------------------------------------------------------------- depth

MemStatus emit_depth(IntelMemCommandWriter& w, const IclDepthState& s) {
  namespace c = command;
  namespace d = command::gfx3dstate_depth_buffer;
  namespace z = command::gfx3dstate_wm_depth_stencil;
  const bool present = s.address != 0;
  if (present && ((s.address & 4095) != 0 || s.pitch == 0 || (s.pitch & 127) != 0 || s.pitch > (1u << 18) || s.width == 0 || s.height == 0 ||
                  s.width > 16384 || s.height > 16384 || s.mocs == 0)) [[unlikely]]
    return MemStatus::BadArgument;
  if ((!present && (s.test || s.write)) || s.compare > e::gfx3d_compare_function::kGequal) [[unlikely]] return MemStatus::BadArgument;
  Dwords<d::kLength> db = packet<d::kLength>(d::kHeader, d::kBias);
  db.put(d::kSurfaceFormat, d::kSurfaceFormat_D32Float);
  if (present) {
    db.put(d::kSurfaceType, d::kSurfaceType_Surftype2d);
    db.put(d::kSurfacePitch, s.pitch - 1);
    db.put(d::kDepthWriteEnable, s.write ? 1 : 0);
    db.put(d::kSurfaceBaseAddress, s.address);
    db.put(d::kWidth, s.width - 1);
    db.put(d::kHeight, s.height - 1);
    db.put(d::kMocs, s.mocs);
  } else {
    db.put(d::kSurfaceType, d::kSurfaceType_SurftypeNull);
  }
  const Dwords<c::gfx3dstate_hier_depth_buffer::kLength> hiz =
      packet<c::gfx3dstate_hier_depth_buffer::kLength>(c::gfx3dstate_hier_depth_buffer::kHeader, c::gfx3dstate_hier_depth_buffer::kBias);
  const Dwords<c::gfx3dstate_stencil_buffer::kLength> stencil =
      packet<c::gfx3dstate_stencil_buffer::kLength>(c::gfx3dstate_stencil_buffer::kHeader, c::gfx3dstate_stencil_buffer::kBias);
  const Dwords<c::gfx3dstate_clear_params::kLength> clear =
      packet<c::gfx3dstate_clear_params::kLength>(c::gfx3dstate_clear_params::kHeader, c::gfx3dstate_clear_params::kBias);
  Dwords<z::kLength> ds = packet<z::kLength>(z::kHeader, z::kBias);
  ds.put(z::kDepthTestEnable, s.test ? 1 : 0);
  ds.put(z::kDepthBufferWriteEnable, s.write ? 1 : 0);
  ds.put(z::kDepthTestFunction, s.test ? s.compare : e::gfx3d_compare_function::kAlways);
  if (!db.ok || !ds.ok) [[unlikely]] return MemStatus::BadArgument;
  const ArrayView<const uint32_t> all[] = {db.view(), hiz.view(), stencil.view(), clear.view(), ds.view()};
  return emit_all(w, ArrayView<const ArrayView<const uint32_t>>(all));
}

// ---------------------------------------------------------------- surfaces

bool build_surface_state(const IclSurface& s, ArrayView<uint32_t> dwords) {
  namespace r = structure::render_surface_state;
  namespace sc = enums::shader_channel_select;
  if (dwords.size() < r::kLength || s.width == 0 || s.height == 0 || s.width > 16384 || s.height > 16384 || s.pitch == 0 ||
      s.pitch > (1u << 18) || s.levels == 0 || s.levels > 15 || s.mocs == 0 || format::caps_of(s.format) == 0) [[unlikely]]
    return false;
  if (s.tile == IclTile::Linear ? (s.pitch & 3) != 0 : ((s.pitch & 127) != 0 || (s.address & 4095) != 0)) [[unlikely]] return false;
  if (s.render_target && s.levels != 1) [[unlikely]] return false;
  Dwords<r::kLength> d;
  d.put(r::kSurfaceType, r::kSurfaceType_Surftype2d);
  d.put(r::kSurfaceFormat, s.format);
  d.put(r::kSurfaceHorizontalAlignment, r::kSurfaceHorizontalAlignment_Halign4);
  d.put(r::kSurfaceVerticalAlignment, r::kSurfaceVerticalAlignment_Valign4);
  d.put(r::kTileMode, s.tile == IclTile::Y ? r::kTileMode_Ymajor : r::kTileMode_Linear);
  d.put(r::kMocs, s.mocs);
  d.put(r::kWidth, s.width - 1);
  d.put(r::kHeight, s.height - 1);
  d.put(r::kSurfacePitch, s.pitch - 1);
  // A render target view names the level drawn (0); a sampled view the number of levels - 1.
  d.put(r::kMipCountLod, s.render_target ? 0 : s.levels - 1);
  d.put(r::kSurfaceBaseAddress, s.address);
  d.put(r::kShaderChannelSelectRed, sc::kRed);
  d.put(r::kShaderChannelSelectGreen, sc::kGreen);
  d.put(r::kShaderChannelSelectBlue, sc::kBlue);
  d.put(r::kShaderChannelSelectAlpha, sc::kAlpha);
  if (!d.ok) [[unlikely]] return false;
  for (uint32_t i = 0; i < r::kLength; ++i) dwords[i] = d.v[i];
  return true;
}

void build_null_surface_state(ArrayView<uint32_t> dwords) {
  namespace r = structure::render_surface_state;
  if (dwords.size() < r::kLength) [[unlikely]] return;
  dwords.first(r::kLength).fill(0);
  dwords[r::kSurfaceType.dword] = r::kSurfaceType.place(r::kSurfaceType_SurftypeNull) | r::kSurfaceFormat.place(format::kB8G8R8A8_UNORM);
}

bool build_binding_entry(uint32_t offset, uint32_t* entry) {
  namespace b = structure::binding_table_state;
  if ((offset & 63) != 0) [[unlikely]] return false;
  *entry = b::kSurfaceStatePointer.place(offset >> b::kSurfaceStatePointer.lo);
  return true;
}

MemStatus emit_constants_and_binding_tables(IntelMemCommandWriter& w, const IclConstants& k, uint32_t vs_table, uint32_t ps_table) {
  namespace c = command;
  namespace body = structure::gfx3dstate_constant_body;
  if ((vs_table & 31) != 0 || (ps_table & 31) != 0 || vs_table >= 65536 || ps_table >= 65536 || (k.vs_address & 31) != 0 ||
      (k.ps_address & 31) != 0 || (k.vs_length != 0 && k.vs_address == 0) || (k.ps_length != 0 && k.ps_address == 0) || k.vs_length > 0xFFFF ||
      k.ps_length > 0xFFFF || k.mocs == 0) [[unlikely]]
    return MemStatus::BadArgument;
  // The body starts at dword 1: read lengths of the four buffers in dwords 1-2, their addresses from dword 3.
  auto constant = [&](uint32_t opcode, uint64_t address, uint32_t length) {
    Dwords<c::gfx3dstate_constant_vs::kLength> p = packet<c::gfx3dstate_constant_vs::kLength>(opcode, c::gfx3dstate_constant_vs::kBias);
    p.put(c::gfx3dstate_constant_vs::kMocs, k.mocs);
    const uint16_t base = c::gfx3dstate_constant_vs::kConstantBody.dword;
    p.put(CommandField{static_cast<uint16_t>(base + body::kGroup0.dword), 0, static_cast<uint16_t>(body::kGroup0ReadLength.width)}, length);
    if (length != 0)
      p.address(CommandField{static_cast<uint16_t>(base + body::kGroup1.dword), body::kGroup1Buffer.lo, body::kGroup1Buffer.width}, address);
    return p;
  };
  const auto vs = constant(c::gfx3dstate_constant_vs::kHeader, k.vs_address, k.vs_length);
  const auto hs = constant(c::gfx3dstate_constant_hs::kHeader, 0, 0);
  const auto ds = constant(c::gfx3dstate_constant_ds::kHeader, 0, 0);
  const auto gs = constant(c::gfx3dstate_constant_gs::kHeader, 0, 0);
  const auto ps = constant(c::gfx3dstate_constant_ps::kHeader, k.ps_address, k.ps_length);
  Dwords<2> vp = packet<2>(c::gfx3dstate_binding_table_pointers_vs::kHeader, c::gfx3dstate_binding_table_pointers_vs::kBias);
  vp.address(c::gfx3dstate_binding_table_pointers_vs::kPointerToVsBindingTable, vs_table);
  Dwords<2> pp = packet<2>(c::gfx3dstate_binding_table_pointers_ps::kHeader, c::gfx3dstate_binding_table_pointers_ps::kBias);
  pp.address(c::gfx3dstate_binding_table_pointers_ps::kPointerToPsBindingTable, ps_table);
  if (!vs.ok || !hs.ok || !ds.ok || !gs.ok || !ps.ok || !vp.ok || !pp.ok) [[unlikely]] return MemStatus::BadArgument;
  const ArrayView<const uint32_t> constants[kStageCount] = {vs.view(), hs.view(), ds.view(), gs.view(), ps.view()};
  // Wa_1604061319, for each pointer packet; both fit or nothing is written.
  const MemStatus st = reserve(w, 2 * (5 * c::gfx3dstate_constant_vs::kLength + 2));
  if (st != MemStatus::Ok) [[unlikely]] return st;
  const MemStatus a = IntelIclDrawRules::emit_binding_table_pointers(w, constants, vp.view());
  if (a != MemStatus::Ok) [[unlikely]] return a;
  return IntelIclDrawRules::emit_binding_table_pointers(w, constants, pp.view());
}

// ---------------------------------------------------------------- samplers

bool build_sampler(const IclSampler& s, ArrayView<uint32_t> dwords) {
  namespace m = structure::sampler_state;
  if (dwords.size() < m::kLength || !address_mode_ok(s.address_u) || !address_mode_ok(s.address_v) || !address_mode_ok(s.address_w) ||
      (s.mip != m::kMipModeFilter_None && s.mip != m::kMipModeFilter_Nearest && s.mip != m::kMipModeFilter_Linear) || (s.border_offset & 63) != 0 ||
      !finite(s.min_lod) || !finite(s.max_lod) || !finite(s.lod_bias) || s.min_lod < 0.0f || s.max_lod > 14.0f || s.min_lod > s.max_lod ||
      s.lod_bias < -16.0f || s.lod_bias > 15.99f) [[unlikely]]
    return false;
  Dwords<m::kLength> d;
  d.put(m::kMinModeFilter, s.linear_min ? m::kMinModeFilter_Linear : m::kMinModeFilter_Nearest);
  d.put(m::kMagModeFilter, s.linear_mag ? m::kMagModeFilter_Linear : m::kMagModeFilter_Nearest);
  d.put(m::kMipModeFilter, s.mip);
  // LOD bias S4.8 (13 bits, two's complement), the LOD bounds U4.8.
  const int32_t bias = static_cast<int32_t>(s.lod_bias * 256.0f);
  d.put(m::kTextureLodBias, static_cast<uint32_t>(bias) & 0x1FFFu);
  d.put(m::kMinLod, static_cast<uint32_t>(s.min_lod * 256.0f));
  d.put(m::kMaxLod, static_cast<uint32_t>(s.max_lod * 256.0f));
  d.put(m::kLodPreclampMode, m::kLodPreclampMode_Ogl);
  d.put(m::kTextureBorderColorMode, m::kTextureBorderColorMode_Dx10Ogl);
  d.put(m::kBorderColorPointer, s.border_offset >> m::kBorderColorPointer.lo);
  d.put(m::kTcxAddressControlMode, s.address_u);
  d.put(m::kTcyAddressControlMode, s.address_v);
  d.put(m::kTczAddressControlMode, s.address_w);
  // Address rounding for the linear filters.
  const uint32_t min_round = s.linear_min ? 1u : 0u, mag_round = s.linear_mag ? 1u : 0u;
  d.put(m::kUAddressMinFilterRoundingEnable, min_round);
  d.put(m::kVAddressMinFilterRoundingEnable, min_round);
  d.put(m::kRAddressMinFilterRoundingEnable, min_round);
  d.put(m::kUAddressMagFilterRoundingEnable, mag_round);
  d.put(m::kVAddressMagFilterRoundingEnable, mag_round);
  d.put(m::kRAddressMagFilterRoundingEnable, mag_round);
  if (!d.ok) [[unlikely]] return false;
  for (uint32_t i = 0; i < m::kLength; ++i) dwords[i] = d.v[i];
  return true;
}

bool build_border_color(const float (&rgba)[4], ArrayView<uint32_t> dwords) {
  namespace b = structure::sampler_border_color_state;
  if (dwords.size() < b::kLength) [[unlikely]] return false;
  dwords[b::kBorderColorFloatRed.dword] = float_bits(rgba[0]);
  dwords[b::kBorderColorFloatGreen.dword] = float_bits(rgba[1]);
  dwords[b::kBorderColorFloatBlue.dword] = float_bits(rgba[2]);
  dwords[b::kBorderColorFloatAlpha.dword] = float_bits(rgba[3]);
  return true;
}

MemStatus emit_ps_samplers(IntelMemCommandWriter& w, uint32_t offset) {
  namespace s = command::gfx3dstate_sampler_state_pointers_ps;
  if ((offset & 31) != 0) [[unlikely]] return MemStatus::BadArgument;
  Dwords<s::kLength> p = packet<s::kLength>(s::kHeader, s::kBias);
  p.address(s::kPointerToPsSamplerState, offset);
  return emit_one(w, p);
}

// ---------------------------------------------------------------- vertex fetch

MemStatus emit_vertex_buffers(IntelMemCommandWriter& w, ArrayView<const IclVertexBuffer> buffers) {
  namespace v = command::gfx3dstate_vertex_buffers;
  namespace b = structure::vertex_buffer_state;
  if (buffers.size() == 0 || buffers.size() > 33) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t total = 1 + static_cast<uint32_t>(buffers.size()) * b::kLength;
  const MemStatus st = reserve(w, total);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t local[1 + 33 * b::kLength] = {};
  local[0] = header(v::kHeader, total, v::kBias);
  for (uint64_t i = 0; i < buffers.size(); ++i) {
    const IclVertexBuffer& x = buffers[i];
    if (x.index > 32 || x.pitch > 2048 || x.mocs == 0 || (x.address == 0 && x.size != 0)) [[unlikely]] return MemStatus::BadArgument;
    Dwords<b::kLength> d;
    d.put(b::kVertexBufferIndex, x.index);
    d.put(b::kAddressModifyEnable, 1);
    d.put(b::kMocs, x.mocs);
    d.put(b::kBufferPitch, x.pitch);
    d.put(b::kNullVertexBuffer, x.address == 0 ? 1 : 0);
    d.put(b::kBufferStartingAddress, x.address);
    d.put(b::kBufferSize, x.size);
    if (!d.ok) [[unlikely]] return MemStatus::BadArgument;
    for (uint32_t k = 0; k < b::kLength; ++k) local[1 + i * b::kLength + k] = d.v[k];
  }
  return w.emit(ArrayView<const uint32_t>(local, total)) ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus emit_vertex_elements(IntelMemCommandWriter& w, ArrayView<const IclVertexElement> elements) {
  namespace v = command::gfx3dstate_vertex_elements;
  namespace el = structure::vertex_element_state;
  namespace in = command::gfx3dstate_vf_instancing;
  if (elements.size() == 0 || elements.size() > kMaxVertexElements) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t count = static_cast<uint32_t>(elements.size());
  const uint32_t list = 1 + count * el::kLength;
  const uint32_t total = list + count * in::kLength;
  const MemStatus st = reserve(w, total);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t local[1 + kMaxVertexElements * (el::kLength + in::kLength)] = {};
  local[0] = header(v::kHeader, list, v::kBias);
  for (uint32_t i = 0; i < count; ++i) {
    const IclVertexElement& x = elements[i];
    if (x.valid && ((format::caps_of(x.format) & format::kCapVertex) == 0 || x.offset > 2047 || x.buffer > 32)) [[unlikely]] return MemStatus::BadArgument;
    for (uint32_t c : x.components)
      if (c > e::gfx3d_vertex_component_control::kStorePid || (!x.valid && c == e::gfx3d_vertex_component_control::kStoreSrc)) [[unlikely]]
        return MemStatus::BadArgument;
    if (x.per_instance && x.step_rate == 0) [[unlikely]] return MemStatus::BadArgument;
    Dwords<el::kLength> d;
    d.put(el::kValid, 1);   // (an element without a source is still valid: its components come from the controls)
    d.put(el::kVertexBufferIndex, x.valid ? x.buffer : 0);
    d.put(el::kSourceElementFormat, x.valid ? x.format : format::kR32G32B32A32_FLOAT);
    d.put(el::kSourceElementOffset, x.valid ? x.offset : 0);
    d.put(el::kComponent0Control, x.components[0]);
    d.put(el::kComponent1Control, x.components[1]);
    d.put(el::kComponent2Control, x.components[2]);
    d.put(el::kComponent3Control, x.components[3]);
    Dwords<in::kLength> p = packet<in::kLength>(in::kHeader, in::kBias);
    p.put(in::kVertexElementIndex, i);
    p.put(in::kInstancingEnable, x.per_instance ? 1 : 0);
    p.put(in::kInstanceDataStepRate, x.per_instance ? x.step_rate : 0);
    if (!d.ok || !p.ok) [[unlikely]] return MemStatus::BadArgument;
    for (uint32_t k = 0; k < el::kLength; ++k) local[1 + i * el::kLength + k] = d.v[k];
    for (uint32_t k = 0; k < in::kLength; ++k) local[list + i * in::kLength + k] = p.v[k];
  }
  return w.emit(ArrayView<const uint32_t>(local, total)) ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus emit_sgvs(IntelMemCommandWriter& w, uint32_t element, uint32_t vertex_id, uint32_t instance_id) {
  namespace s = command::gfx3dstate_vf_sgvs;
  const bool any = vertex_id != kSgvNone || instance_id != kSgvNone;
  if ((any && element >= kMaxVertexElements) || (vertex_id != kSgvNone && vertex_id > 3) || (instance_id != kSgvNone && instance_id > 3)) [[unlikely]]
    return MemStatus::BadArgument;
  Dwords<s::kLength> p = packet<s::kLength>(s::kHeader, s::kBias);
  if (vertex_id != kSgvNone) {
    p.put(s::kVertexidEnable, 1);
    p.put(s::kVertexidElementOffset, element);
    p.put(s::kVertexidComponentNumber, vertex_id);
  }
  if (instance_id != kSgvNone) {
    p.put(s::kInstanceidEnable, 1);
    p.put(s::kInstanceidElementOffset, element);
    p.put(s::kInstanceidComponentNumber, instance_id);
  }
  return emit_one(w, p);
}

MemStatus emit_index_buffer(IntelMemCommandWriter& w, uint64_t address, uint32_t size, bool dword_indices, uint32_t mocs) {
  namespace i = command::gfx3dstate_index_buffer;
  if (address == 0 || mocs == 0 || (address & (dword_indices ? 3u : 1u)) != 0) [[unlikely]] return MemStatus::BadArgument;
  Dwords<i::kLength> p = packet<i::kLength>(i::kHeader, i::kBias);
  p.put(i::kMocs, mocs);
  p.put(i::kIndexFormat, dword_indices ? i::kIndexFormat_Dword : i::kIndexFormat_Word);
  p.put(i::kBufferStartingAddress, address);
  p.put(i::kBufferSize, size);
  return emit_one(w, p);
}

MemStatus emit_draw(IntelMemCommandWriter& w, const IclDraw& d) {
  namespace t = command::gfx3dstate_vf_topology;
  namespace p = command::gfx3dprimitive;
  if (d.instances == 0 || d.topology == 0 || d.topology > e::gfx3d_prim_topo_type::kPatchlist32) [[unlikely]] return MemStatus::BadArgument;
  Dwords<t::kLength> topo = packet<t::kLength>(t::kHeader, t::kBias);
  topo.put(t::kPrimitiveTopologyType, d.topology);
  Dwords<p::kLength> prim = packet<p::kLength>(p::kHeader, p::kBias);
  prim.put(p::kPrimitiveTopologyType, d.topology);
  prim.put(p::kVertexAccessType, d.indexed ? p::kVertexAccessType_Random : p::kVertexAccessType_Sequential);
  prim.put(p::kVertexCountPerInstance, d.count);
  prim.put(p::kStartVertexLocation, d.first);
  prim.put(p::kInstanceCount, d.instances);
  prim.put(p::kStartInstanceLocation, d.first_instance);
  prim.put(p::kBaseVertexLocation, static_cast<uint32_t>(d.indexed ? d.base_vertex : 0));
  if (!topo.ok || !prim.ok) [[unlikely]] return MemStatus::BadArgument;
  const ArrayView<const uint32_t> all[] = {topo.view(), prim.view()};
  return emit_all(w, ArrayView<const ArrayView<const uint32_t>>(all));
}

MemStatus emit_static_3d(IntelMemCommandWriter& w) {
  namespace c = command;
  Dwords<c::gfx3dstate_multisample::kLength> ms = packet<c::gfx3dstate_multisample::kLength>(c::gfx3dstate_multisample::kHeader, c::gfx3dstate_multisample::kBias);
  ms.put(c::gfx3dstate_multisample::kNumberOfMultisamples, 0);   // 1 sample
  ms.put(c::gfx3dstate_multisample::kPixelLocation, c::gfx3dstate_multisample::kPixelLocation_Center);
  Dwords<c::gfx3dstate_sample_mask::kLength> mask = packet<c::gfx3dstate_sample_mask::kLength>(c::gfx3dstate_sample_mask::kHeader, c::gfx3dstate_sample_mask::kBias);
  mask.put(c::gfx3dstate_sample_mask::kSampleMask, 1);
  const Dwords<c::gfx3dstate_vf::kLength> vf = packet<c::gfx3dstate_vf::kLength>(c::gfx3dstate_vf::kHeader, c::gfx3dstate_vf::kBias);
  // 3DSTATE_VF_STATISTICS is one dword: the header with the enable bit.
  Dwords<1> stats;
  stats.v[0] = c::gfx3dstate_vf_statistics::kHeader | c::gfx3dstate_vf_statistics::kStatisticsEnable.place(1);
  const Dwords<c::gfx3dstate_wm_hz_op::kLength> hz = packet<c::gfx3dstate_wm_hz_op::kLength>(c::gfx3dstate_wm_hz_op::kHeader, c::gfx3dstate_wm_hz_op::kBias);
  const Dwords<c::gfx3dstate_aa_line_parameters::kLength> aa =
      packet<c::gfx3dstate_aa_line_parameters::kLength>(c::gfx3dstate_aa_line_parameters::kHeader, c::gfx3dstate_aa_line_parameters::kBias);
  const Dwords<c::gfx3dstate_wm_chromakey::kLength> ck =
      packet<c::gfx3dstate_wm_chromakey::kLength>(c::gfx3dstate_wm_chromakey::kHeader, c::gfx3dstate_wm_chromakey::kBias);
  if (!ms.ok || !mask.ok) [[unlikely]] return MemStatus::BadArgument;
  const ArrayView<const uint32_t> all[] = {ms.view(), mask.view(), vf.view(), stats.view(), hz.view(), aa.view(), ck.view()};
  return emit_all(w, ArrayView<const ArrayView<const uint32_t>>(all));
}

}  // namespace hardware::intel_icl
