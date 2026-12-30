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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Draw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6StateTables.hpp"

namespace hardware::intel_gen6 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

constexpr uint64_t k4G = uint64_t{1} << 32;
constexpr uint32_t kMaxDimension = PipelineLimits::kMax2dSize;

constexpr bool finite(float v) { return v == v && v - v == 0.0f; }   // not NaN, not infinite
constexpr float min3(float a, float b, float c) { return a < b ? (a < c ? a : c) : (b < c ? b : c); }
constexpr float max3(float a, float b, float c) { return a > b ? (a > c ? a : c) : (b > c ? b : c); }

// Values of the State companion's enumerations.
constexpr bool blend_factor_valid(uint32_t f) { return (f >= 1 && f <= 10) || (f >= 17 && f <= 21) || (f >= 23 && f <= 26); }
constexpr bool blend_function_valid(uint32_t f) { return f <= 4; }
constexpr bool compare_valid(uint32_t f) { return f <= 7; }
constexpr bool stencil_op_valid(uint32_t f) { return f <= 7; }

}  // namespace

// ---------------------------------------------------------------- viewports

ViewportTransform viewport_transform(const Viewport& v, ApiMode mode, bool y_flip, uint32_t framebuffer_height) {
  ViewportTransform t;
  const float half_w = v.width * 0.5f, half_h = v.height * 0.5f;
  t.m00 = half_w;
  t.m30 = v.x + half_w;
  t.m11 = y_flip ? -half_h : half_h;
  t.m31 = y_flip ? static_cast<float>(framebuffer_height) - (v.y + half_h) : v.y + half_h;
  if (mode == ApiMode::OpenGl) {
    t.m22 = (v.max_depth - v.min_depth) * 0.5f;
    t.m32 = (v.max_depth + v.min_depth) * 0.5f;
  } else {
    t.m22 = v.max_depth - v.min_depth;
    t.m32 = v.min_depth;
  }
  return t;
}

GuardBand guard_band(const ViewportTransform& t, uint32_t x_min, uint32_t y_min, uint32_t x_max, uint32_t y_max) {
  // 1. Erratum: odd dimensions can hang the GPU with guard-band clipping; use the viewport itself.
  if (((x_min | y_min | x_max | y_max) & 1u) != 0) return GuardBand{-1.0f, 1.0f, -1.0f, 1.0f};
  // 2. Nothing is drawn.
  if (t.m00 == 0.0f || t.m11 == 0.0f) return GuardBand{};
  // 3. The screen-space render area.
  const float rx0 = min3(static_cast<float>(x_min), t.m30 + t.m00, t.m30 - t.m00);
  const float rx1 = max3(static_cast<float>(x_max), t.m30 + t.m00, t.m30 - t.m00);
  const float ry0 = min3(static_cast<float>(y_min), t.m31 + t.m11, t.m31 - t.m11);
  const float ry1 = max3(static_cast<float>(y_max), t.m31 + t.m11, t.m31 - t.m11);
  // 4. A 16384-pixel square centred on it.
  constexpr float kHalf = 8192.0f;
  const float cx = (rx0 + rx1) * 0.5f, cy = (ry0 + ry1) * 0.5f;
  // 5. In viewport units; m11 may be negative (y flip).
  GuardBand g;
  g.x_min = (cx - kHalf - t.m30) / t.m00;
  g.x_max = (cx + kHalf - t.m30) / t.m00;
  const float a = (cy - kHalf - t.m31) / t.m11, b = (cy + kHalf - t.m31) / t.m11;
  g.y_min = a < b ? a : b;
  g.y_max = a < b ? b : a;
  return g;
}

MemStatus write_viewports(StateBuffer& state, const ViewportSet& set, ViewportPointers* out) {
  const uint64_t n = set.viewports.size();
  const bool fb_ok = set.framebuffer_width >= 1 && set.framebuffer_width <= kMaxDimension && set.framebuffer_height >= 1 &&
                     set.framebuffer_height <= kMaxDimension;
  if (out == nullptr || n == 0 || n > PipelineLimits::kViewports || !fb_ok) [[unlikely]] return MemStatus::BadArgument;
  for (const Viewport& v : set.viewports) {
    const bool ok = finite(v.x) && finite(v.y) && finite(v.width) && finite(v.height) && finite(v.min_depth) && finite(v.max_depth) &&
                    v.width > 0.0f && v.height > 0.0f;
    if (!ok) [[unlikely]] return MemStatus::BadArgument;
  }
  const uint32_t count = static_cast<uint32_t>(n);
  const uint32_t mark = state.mark();
  Optional<uint32_t> cc = state.allocate(count * state::cc_viewport::kDwords, align::kViewport);
  Optional<uint32_t> sf = cc ? state.allocate(count * state::sf_viewport::kDwords, align::kViewport) : Optional<uint32_t>();
  Optional<uint32_t> clip = sf ? state.allocate(count * state::clip_viewport::kDwords, align::kViewport) : Optional<uint32_t>();
  if (!clip) [[unlikely]] {
    state.rollback(mark);
    return MemStatus::NoSpace;
  }
  ArrayView<uint32_t> cc_view = state.at(*cc, count * state::cc_viewport::kDwords);
  ArrayView<uint32_t> sf_view = state.at(*sf, count * state::sf_viewport::kDwords);
  ArrayView<uint32_t> clip_view = state.at(*clip, count * state::clip_viewport::kDwords);
  uint32_t i = 0;
  for (const Viewport& v : set.viewports) {
    const ViewportTransform t = viewport_transform(v, set.mode, set.y_flip, set.framebuffer_height);
    const GuardBand g = guard_band(t, 0, 0, set.framebuffer_width, set.framebuffer_height);
    const float lo = v.min_depth < v.max_depth ? v.min_depth : v.max_depth;
    const float hi = v.min_depth < v.max_depth ? v.max_depth : v.min_depth;
    cc_view[i * 2 + 0] = float_bits(lo);
    cc_view[i * 2 + 1] = float_bits(hi);
    const uint32_t sf_words[6] = {float_bits(t.m00), float_bits(t.m11), float_bits(t.m22),
                                  float_bits(t.m30), float_bits(t.m31), float_bits(t.m32)};
    for (uint32_t k = 0; k < 6; ++k) sf_view[i * 8 + k] = sf_words[k];
    clip_view[i * 4 + 0] = float_bits(g.x_min);
    clip_view[i * 4 + 1] = float_bits(g.x_max);
    clip_view[i * 4 + 2] = float_bits(g.y_min);
    clip_view[i * 4 + 3] = float_bits(g.y_max);
    ++i;
  }
  out->cc = *cc;
  out->sf = *sf;
  out->clip = *clip;
  return MemStatus::Ok;
}

MemStatus emit_viewport_pointers(IntelMemCommandWriter& w, const ViewportPointers& ptr) {
  namespace c = cmd::x3dstate_viewport_state_pointers;
  Packet p = Packet::command(c::kHeader, c::kDwords);
  p.set(c::kClipViewportStateChange, 1);
  p.set(c::kSfViewportStateChange, 1);
  p.set(c::kCcViewportStateChange, 1);
  p.set_offset(c::kPointerToClipViewport, ptr.clip);
  p.set_offset(c::kPointerToSfViewport, ptr.sf);
  p.set_offset(c::kPointerToCcViewport, ptr.cc);
  return p.emit(w);
}

// ---------------------------------------------------------------- scissor

MemStatus write_scissors(StateBuffer& state, ArrayView<const Scissor> scissors, uint32_t fb_width, uint32_t fb_height, uint32_t* offset) {
  const uint64_t n = scissors.size();
  const bool fb_ok = fb_width >= 1 && fb_width <= kMaxDimension && fb_height >= 1 && fb_height <= kMaxDimension;
  if (offset == nullptr || n == 0 || n > PipelineLimits::kViewports || !fb_ok) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t count = static_cast<uint32_t>(n);
  Optional<uint32_t> at = state.allocate(count * state::scissor_rect::kDwords, align::kScissor);
  if (!at) [[unlikely]] return MemStatus::NoSpace;
  ArrayView<uint32_t> view = state.at(*at, count * state::scissor_rect::kDwords);
  uint32_t i = 0;
  for (const Scissor& s : scissors) {
    uint32_t x0 = 0, y0 = 0, x1 = fb_width - 1u, y1 = fb_height - 1u;
    if (s.enabled) {
      const bool empty = s.width == 0 || s.height == 0 || s.x >= fb_width || s.y >= fb_height;
      // Inclusive maxima: an empty rectangle is a minimum above the maximum.
      const uint64_t right = uint64_t{s.x} + s.width - 1u, bottom = uint64_t{s.y} + s.height - 1u;
      x0 = empty ? 1u : s.x;
      y0 = empty ? 1u : s.y;
      x1 = empty ? 0u : static_cast<uint32_t>(right < x1 ? right : x1);
      y1 = empty ? 0u : static_cast<uint32_t>(bottom < y1 ? bottom : y1);
    }
    view[i * 2 + 0] = state::scissor_rect::kScissorRectangleXMin.place(x0) | state::scissor_rect::kScissorRectangleYMin.place(y0);
    view[i * 2 + 1] = state::scissor_rect::kScissorRectangleXMax.place(x1) | state::scissor_rect::kScissorRectangleYMax.place(y1);
    ++i;
  }
  *offset = *at;
  return MemStatus::Ok;
}

MemStatus emit_scissor_pointers(IntelMemCommandWriter& w, uint32_t offset) {
  namespace c = cmd::x3dstate_scissor_state_pointers;
  if ((offset & (align::kScissor - 1u)) != 0) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(c::kHeader, c::kDwords);
  p.set_offset(c::kScissorRectPointer, offset);
  return p.emit(w);
}

// ---------------------------------------------------------------- blend, colour calculator, depth/stencil

MemStatus write_blend(StateBuffer& state, const BlendDesc& d, uint32_t* offset) {
  namespace b = state::blend_state_entry;
  const uint64_t n = d.targets.size();
  if (offset == nullptr || n > PipelineLimits::kRenderTargets || !compare_valid(d.alpha_test_function)) [[unlikely]]
    return MemStatus::BadArgument;
  const uint32_t entries = n == 0 ? 1u : static_cast<uint32_t>(n);
  Packet p = Packet::structure(entries * b::kDwords);
  const BlendTarget kDefault;
  for (uint32_t i = 0; i < entries; ++i) {
    const BlendTarget& t = n == 0 ? kDefault : d.targets[i];
    const bool ok = blend_factor_valid(t.source) && blend_factor_valid(t.destination) && blend_function_valid(t.function) &&
                    blend_factor_valid(t.source_alpha) && blend_factor_valid(t.destination_alpha) &&
                    blend_function_valid(t.alpha_function) && t.logic_function <= 15 && t.write_disable <= 15 && t.clamp_range <= 2;
    if (!ok) [[unlikely]] return MemStatus::BadArgument;
    const uint32_t base = i * b::kDwords;
    p.set(b::kColorBufferBlendEnable, t.blend, base);
    p.set(b::kSourceBlendFactor, t.source, base);
    p.set(b::kDestinationBlendFactor, t.destination, base);
    p.set(b::kColorBlendFunction, t.function, base);
    p.set(b::kIndependentAlphaBlendEnable, t.independent_alpha, base);
    p.set(b::kSourceAlphaBlendFactor, t.independent_alpha ? t.source_alpha : t.source, base);
    p.set(b::kDestinationAlphaBlendFactor, t.independent_alpha ? t.destination_alpha : t.destination, base);
    p.set(b::kAlphaBlendFunction, t.independent_alpha ? t.alpha_function : t.function, base);
    p.set(b::kPreBlendColorClampEnable, t.pre_blend_clamp, base);
    p.set(b::kPostBlendColorClampEnable, t.post_blend_clamp, base);
    p.set(b::kColorClampRange, t.clamp_range, base);
    p.set(b::kLogicOpEnable, t.logic_op, base);
    p.set_if(t.logic_op, b::kLogicOpFunction, t.logic_function, base);
    p.set(b::kWriteDisableRed, (t.write_disable >> 0) & 1u, base);
    p.set(b::kWriteDisableGreen, (t.write_disable >> 1) & 1u, base);
    p.set(b::kWriteDisableBlue, (t.write_disable >> 2) & 1u, base);
    p.set(b::kWriteDisableAlpha, (t.write_disable >> 3) & 1u, base);
    p.set(b::kAlphaTestEnable, d.alpha_test, base);
    p.set(b::kAlphaTestFunction, d.alpha_test_function, base);
    p.set(b::kAlphatocoverageEnable, d.alpha_to_coverage, base);
    p.set(b::kAlphatocoverageDitherEnable, d.alpha_to_coverage_dither, base);
    p.set(b::kAlphatooneEnable, d.alpha_to_one, base);
    p.set(b::kColorDitherEnable, d.dither, base);
  }
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  Optional<uint32_t> at = state.write(p, align::kBlend);
  if (!at) [[unlikely]] return MemStatus::NoSpace;
  *offset = *at;
  return MemStatus::Ok;
}

MemStatus write_color_calc(StateBuffer& state, const ColorCalcDesc& d, uint32_t* offset) {
  namespace c = state::color_calc_state;
  bool ok = offset != nullptr && finite(d.alpha_reference);
  for (float v : d.blend_constant) ok = ok && finite(v);
  if (!ok) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::structure(c::kDwords);
  p.set(c::kAlphaTestFormat, c::kAlphaTestFormat_AlphatestFloat32);
  p.set(c::kStencilReferenceValue, d.stencil_reference);
  p.set(c::kBackfaceStencilReferenceValue, d.back_stencil_reference);
  p.set_float(c::kAlphaReferenceValueAsFloat32, d.alpha_reference);
  p.set_float(c::kBlendConstantColorRed, d.blend_constant[0]);
  p.set_float(c::kBlendConstantColorGreen, d.blend_constant[1]);
  p.set_float(c::kBlendConstantColorBlue, d.blend_constant[2]);
  p.set_float(c::kBlendConstantColorAlpha, d.blend_constant[3]);
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  Optional<uint32_t> at = state.write(p, align::kColorCalc);
  if (!at) [[unlikely]] return MemStatus::NoSpace;
  *offset = *at;
  return MemStatus::Ok;
}

MemStatus write_depth_stencil(StateBuffer& state, const DepthStencilDesc& d, uint32_t* offset) {
  namespace s = state::depth_stencil_state;
  auto face_ok = [](const StencilFace& f) {
    return compare_valid(f.function) && stencil_op_valid(f.fail) && stencil_op_valid(f.depth_fail) && stencil_op_valid(f.pass);
  };
  if (offset == nullptr || !compare_valid(d.depth_function) || !face_ok(d.front) || !face_ok(d.back)) [[unlikely]]
    return MemStatus::BadArgument;
  Packet p = Packet::structure(s::kDwords);
  p.set(s::kStencilTestEnable, d.stencil_test);
  p.set(s::kStencilBufferWriteEnable, d.stencil_write);
  p.set(s::kStencilTestFunction, d.front.function);
  p.set(s::kStencilFailOp, d.front.fail);
  p.set(s::kStencilPassDepthFailOp, d.front.depth_fail);
  p.set(s::kStencilPassDepthPassOp, d.front.pass);
  p.set(s::kStencilTestMask, d.front.test_mask);
  p.set(s::kStencilWriteMask, d.front.write_mask);
  if (d.double_sided) {
    p.set(s::kDoubleSidedStencilEnable, 1);
    p.set(s::kBackfaceStencilTestFunction, d.back.function);
    p.set(s::kBackfaceStencilFailOp, d.back.fail);
    p.set(s::kBackfaceStencilPassDepthFailOp, d.back.depth_fail);
    p.set(s::kBackfaceStencilPassDepthPassOp, d.back.pass);
    p.set(s::kBackfaceStencilTestMask, d.back.test_mask);
    p.set(s::kBackfaceStencilWriteMask, d.back.write_mask);
  }
  p.set(s::kDepthTestEnable, d.depth_test);
  p.set(s::kDepthTestFunction, d.depth_function);
  p.set(s::kDepthBufferWriteEnable, d.depth_write);
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  Optional<uint32_t> at = state.write(p, align::kDepthStencil);
  if (!at) [[unlikely]] return MemStatus::NoSpace;
  *offset = *at;
  return MemStatus::Ok;
}

MemStatus emit_cc_pointers(IntelMemCommandWriter& w, const CcPointers& ptr) {
  namespace c = cmd::x3dstate_cc_state_pointers;
  Packet p = Packet::command(c::kHeader, c::kDwords);
  p.set_offset(c::kPointerToBlendState, ptr.blend);
  p.set(c::kBlendStateChange, ptr.blend_changed);
  p.set_offset(c::kPointerToDepthStencilState, ptr.depth_stencil);
  p.set(c::kDepthStencilStateChange, ptr.depth_stencil_changed);
  p.set_offset(c::kColorCalcStatePointer, ptr.color_calc);
  p.set(c::kColorCalcStatePointerValid, ptr.color_calc_changed);
  return p.emit(w);
}

MemStatus emit_binding_table_pointers(IntelMemCommandWriter& w, const StagePointers& ptr) {
  namespace c = cmd::x3dstate_binding_table_pointers;
  Packet p = Packet::command(c::kHeader, c::kDwords);
  p.set(c::kVsBindingTableChange, ptr.vs_changed);
  p.set(c::kGsBindingTableChange, ptr.gs_changed);
  p.set(c::kPsBindingTableChange, ptr.ps_changed);
  p.set_offset(c::kPointerToVsBindingTable, ptr.vs);
  p.set_offset(c::kPointerToGsBindingTable, ptr.gs);
  p.set_offset(c::kPointerToPsBindingTable, ptr.ps);
  return p.emit(w);
}

MemStatus emit_sampler_pointers(IntelMemCommandWriter& w, const StagePointers& ptr) {
  namespace c = cmd::x3dstate_sampler_state_pointers;
  Packet p = Packet::command(c::kHeader, c::kDwords);
  p.set(c::kVsSamplerStateChange, ptr.vs_changed);
  p.set(c::kGsSamplerStateChange, ptr.gs_changed);
  p.set(c::kPsSamplerStateChange, ptr.ps_changed);
  p.set_offset(c::kPointerToVsSamplerState, ptr.vs);
  p.set_offset(c::kPointerToGsSamplerState, ptr.gs);
  p.set_offset(c::kPointerToPsSamplerState, ptr.ps);
  return p.emit(w);
}

// ---------------------------------------------------------------- multisampling

MemStatus emit_multisample(IntelMemCommandWriter& w, uint32_t samples, uint32_t mask, const SamplePosition (&positions)[4]) {
  namespace m = cmd::x3dstate_multisample;
  namespace k = cmd::x3dstate_sample_mask;
  if (!PipelineLimits::sample_count_supported(samples) || (mask >> samples) != 0) [[unlikely]] return MemStatus::BadArgument;
  Packet ms = Packet::command(m::kHeader, m::kDwords);
  ms.set(m::kPixelLocation, m::kPixelLocation_Center);
  if (samples == 4) {
    ms.set(m::kNumberOfMultisamples, m::kNumberOfMultisamples_Numsamples4);
    const cmd::Field xs[4] = {m::kSample0XOffset, m::kSample1XOffset, m::kSample2XOffset, m::kSample3XOffset};
    const cmd::Field ys[4] = {m::kSample0YOffset, m::kSample1YOffset, m::kSample2YOffset, m::kSample3YOffset};
    for (uint32_t i = 0; i < 4; ++i) {
      ms.set(xs[i], positions[i].x);
      ms.set(ys[i], positions[i].y);
    }
  }
  Packet sm = Packet::command(k::kHeader, k::kDwords);
  sm.set(k::kSampleMask, mask);
  if (!ms.ok() || !sm.ok()) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(kMultisampleDwords)) [[unlikely]] return MemStatus::NoSpace;
  MemStatus st = ms.emit(w);
  if (st == MemStatus::Ok) st = sm.emit(w);
  return st;
}

// ---------------------------------------------------------------- 3DSTATE_CLIP

MemStatus emit_clip(IntelMemCommandWriter& w, const ClipDesc& d) {
  namespace c = cmd::x3dstate_clip;
  if (d.viewport_count < 1 || d.viewport_count > PipelineLimits::kViewports) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(c::kHeader, c::kDwords);
  if (d.enabled) {
    const ProvokingSelects pv = provoking_selects(d.provoking);
    p.set(c::kClipEnable, 1);
    p.set(c::kApiMode, d.mode == ApiMode::OpenGl ? c::kApiMode_ApimodeOgl : c::kApiMode_ApimodeD3d);
    p.set(c::kGuardbandClipTestEnable, 1);
    p.set(c::kViewportZClipTestEnable, d.depth_clip);
    p.set(c::kUserClipDistanceClipTestEnableBitmask, d.user_clip_distances);
    p.set(c::kTriangleStripListProvokingVertexSelect, pv.triangle_strip_list);
    p.set(c::kTriangleFanProvokingVertexSelect, pv.triangle_fan);
    p.set(c::kLineStripListProvokingVertexSelect, pv.line_strip_list);
    p.set(c::kMinimumPointWidth, PipelineLimits::kMinPointSizeEighths);
    p.set(c::kMaximumPointWidth, PipelineLimits::kMaxPointSizeEighths);
    p.set(c::kMaximumVpIndex, d.viewport_count - 1u);
    p.set(c::kClipMode, d.reject_all ? c::kClipMode_ClipmodeRejectAll : c::kClipMode_ClipmodeNormal);
    p.set(c::kNonPerspectiveBarycentricEnable, d.non_perspective_barycentrics);
    p.set(c::kStatisticsEnable, 1);
  }
  return p.emit(w);
}

// ---------------------------------------------------------------- constants

MemStatus emit_constants(IntelMemCommandWriter& w, Stage stage, uint32_t offset, uint32_t bytes) {
  namespace b = state::x3dstate_constant_body;
  constexpr uint32_t kHeaders[3] = {cmd::x3dstate_constant_vs::kHeader, cmd::x3dstate_constant_gs::kHeader,
                                    cmd::x3dstate_constant_ps::kHeader};
  static_assert(cmd::x3dstate_constant_vs::kBuffer0Valid.shift == cmd::x3dstate_constant_ps::kBuffer0Valid.shift &&
                    cmd::x3dstate_constant_gs::kBuffer0Valid.shift == cmd::x3dstate_constant_ps::kBuffer0Valid.shift,
                "buffer 0 valid bit");
  const uint32_t index = static_cast<uint32_t>(stage);
  const bool sized = bytes == 0 || ((bytes & 31u) == 0 && bytes <= 32u * 32u);
  if (index > 2 || !sized || (bytes != 0 && (offset & (align::kConstants - 1u)) != 0)) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(kHeaders[index], kConstantDwords);
  if (bytes != 0) {
    p.set(cmd::x3dstate_constant_vs::kBuffer0Valid, 1);
    p.set_offset(b::kPointerToConstantBuffer0, offset, 1);
    p.set(b::kConstantBuffer0ReadLength, bytes / 32u - 1u, 1);
  }
  return p.emit(w);
}

// ---------------------------------------------------------------- scratch

bool scratch_field(const Scratch& s, uint32_t threads, uint32_t* field) {
  if (s.bytes_per_thread == 0) {
    *field = 0;
    return s.address == 0;
  }
  const uint32_t b = s.bytes_per_thread;
  const bool power = (b & (b - 1u)) == 0 && b >= 1024u && b <= (2u << 20);
  if (!power || (s.address & 1023u) != 0 || s.address >= k4G || s.size > k4G - s.address) [[unlikely]] return false;
  if (s.size < uint64_t{b} * threads) [[unlikely]] return false;
  *field = static_cast<uint32_t>(__builtin_ctz(b)) - 10u;
  return true;
}

// ---------------------------------------------------------------- 3DSTATE_VS

MemStatus emit_vs(IntelMemCommandWriter& w, const TierLimits& limits, const VsDesc& d, uint64_t scratch_address) {
  namespace v = cmd::x3dstate_vs;
  if ((scratch_address & 7u) != 0 || scratch_address >= k4G) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(v::kHeader, v::kDwords);
  if (d.enabled) {
    uint32_t scratch = 0;
    if (!scratch_field(d.scratch, limits.max_vs_threads, &scratch) || d.urb_read_length == 0) [[unlikely]] return MemStatus::BadArgument;
    p.set_offset(v::kKernelStartPointer, d.kernel);
    p.set(v::kBindingTableEntryCount, d.binding_table_entries);
    p.set(v::kFloatingPointMode, d.alternate_float_mode ? v::kFloatingPointMode_Alternate : v::kFloatingPointMode_Ieee754);
    p.set(v::kPerThreadScratchSpace, scratch);
    p.set_offset(v::kScratchSpaceBasePointer, d.scratch.address);
    p.set(v::kDispatchGrfStartRegisterForUrbData, d.grf_start);
    p.set(v::kVertexUrbEntryReadLength, d.urb_read_length);
    p.set(v::kMaximumNumberOfThreads, limits.max_vs_threads - 1u);
    p.set(v::kStatisticsEnable, 1);
    p.set(v::kEnable, 1);
  }
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(kVsDwords)) [[unlikely]] return MemStatus::NoSpace;
  PipeControl after;
  after.flags = pc::kDepthStall | pc::kInstructionCacheInvalidate | pc::kStateCacheInvalidate;
  MemStatus st = p.emit(w);
  if (st == MemStatus::Ok) st = emit_pipe_control_with_preamble(w, after, scratch_address);
  return st;
}

// ---------------------------------------------------------------- 3DSTATE_GS

MemStatus emit_gs(IntelMemCommandWriter& w, const TierLimits& limits, const GsDesc& d) {
  namespace g = cmd::x3dstate_gs;
  Packet p = Packet::command(g::kHeader, g::kDwords);
  p.set(g::kStatisticsEnable, d.statistics ? 1u : 0u);
  p.set(g::kRenderingEnabled, 1);
  if (d.kind == GsKind::None) {
    p.set(g::kDispatchGrfStartRegisterForUrbData, 1);
    return p.emit(w);
  }
  uint32_t scratch = 0;
  const bool so = d.kind == GsKind::StreamOutput;
  const bool so_ok = !so || (d.vertices_per_primitive >= 1 && d.vertices_per_primitive <= 3);
  if (!scratch_field(d.scratch, limits.max_gs_threads, &scratch) || d.urb_read_length == 0 || !so_ok) [[unlikely]]
    return MemStatus::BadArgument;
  p.set_offset(g::kKernelStartPointer, d.kernel);
  p.set(g::kBindingTableEntryCount, d.binding_table_entries);
  p.set(g::kFloatingPointMode, d.alternate_float_mode ? g::kFloatingPointMode_Alternate : g::kFloatingPointMode_Ieee754);
  p.set(g::kSingleProgramFlow, 1);
  p.set(g::kVectorMaskEnable, 1);
  p.set(g::kPerThreadScratchSpace, scratch);
  p.set_offset(g::kScratchSpaceBasePointer, d.scratch.address);
  p.set(g::kDispatchGrfStartRegisterForUrbData, so ? 2u : d.grf_start);
  p.set(g::kVertexUrbEntryReadLength, d.urb_read_length);
  p.set(g::kSoStatisticsEnable, 1);
  p.set(g::kMaximumNumberOfThreads, limits.max_gs_threads - 1u);
  p.set(g::kEnable, 1);
  if (so) {
    p.set(g::kSvbiPayloadEnable, 1);
    p.set(g::kSvbiPostIncrementEnable, 1);
    p.set(g::kSvbiPostIncrementValue, d.vertices_per_primitive);
  } else {
    p.set(g::kReorderMode, g::kReorderMode_Trailing);
    p.set(g::kSvbiPayloadEnable, d.writes_stream_output && d.stream_output_active);
  }
  return p.emit(w);
}

// ---------------------------------------------------------------- 3DSTATE_SF

bool plan_sf_inputs(ArrayView<const SfInput> inputs, SfPlan* plan) {
  if (plan == nullptr || inputs.size() > 16) [[unlikely]] return false;
  uint32_t lowest = 0xFFFFFFFFu;
  for (const SfInput& in : inputs) {
    if (in.source == SfInput::Source::Missing) continue;
    if (in.slot > 62 || in.components > 0xF) [[unlikely]] return false;
    lowest = in.slot < lowest ? in.slot : lowest;
  }
  const uint32_t offset = lowest == 0xFFFFFFFFu ? 0u : lowest / 2u;
  uint32_t highest = 0;
  uint32_t i = 0;
  for (const SfInput& in : inputs) {
    uint32_t relative = 0;
    if (in.source != SfInput::Source::Missing) {
      relative = in.slot - offset * 2u;
      const uint32_t selected = relative + (in.source == SfInput::Source::TwoSided ? 1u : 0u);
      if (selected > 31) [[unlikely]] return false;   // the 5-bit source attribute (and the facing attribute after it)
      highest = selected > highest ? selected : highest;
    }
    plan->source[i++] = relative;
  }
  for (; i < 16; ++i) plan->source[i] = 0;
  plan->read_offset = offset;
  plan->read_length = (highest + 2u) / 2u;   // ceil((highest + 1) / 2): the erratum of 11.4
  return true;
}

MemStatus emit_sf(IntelMemCommandWriter& w, const SfDesc& d) {
  namespace s = cmd::x3dstate_sf;
  namespace a = state::sf_output_attribute_detail;
  SfPlan plan;
  const bool numbers_ok = finite(d.depth_offset_constant) && finite(d.depth_offset_scale) && finite(d.depth_offset_clamp) &&
                          finite(d.line_width) && finite(d.point_width) && d.line_width >= 0.0f && d.point_width > 0.0f;
  if (!numbers_ok || !PipelineLimits::sample_count_supported(d.samples) || d.line_end_cap > 3 ||
      !plan_sf_inputs(d.inputs, &plan)) [[unlikely]]
    return MemStatus::BadArgument;
  const ProvokingSelects pv = provoking_selects(d.provoking);
  Packet p = Packet::command(s::kHeader, s::kDwords);
  p.set(s::kNumberOfSfOutputAttributes, d.inputs.size());
  p.set(s::kVertexUrbEntryReadLength, plan.read_length);
  p.set(s::kVertexUrbEntryReadOffset, plan.read_offset);
  p.set(s::kAttributeSwizzleEnable, 1);
  p.set(s::kPointSpriteTextureCoordinateOrigin, d.point_sprite_origin_lower_left ? s::kPointSpriteTextureCoordinateOrigin_Lowerleft
                                                                                  : s::kPointSpriteTextureCoordinateOrigin_Upperleft);
  p.set(s::kStatisticsEnable, 1);
  p.set(s::kViewportTransformEnable, d.viewport_transform);
  p.set(s::kFrontWinding, d.front_ccw ? s::kFrontWinding_FrontwindingCcw : s::kFrontWinding_FrontwindingCw);
  p.set(s::kFrontfaceFillMode, static_cast<uint32_t>(d.front_fill));
  p.set(s::kBackfaceFillMode, static_cast<uint32_t>(d.back_fill));
  p.set(s::kCullMode, static_cast<uint32_t>(d.cull));
  p.set(s::kGlobalDepthOffsetEnableSolid, d.depth_offset_solid);
  p.set(s::kGlobalDepthOffsetEnableWireframe, d.depth_offset_wireframe);
  p.set(s::kGlobalDepthOffsetEnablePoint, d.depth_offset_point);
  p.set_float(s::kGlobalDepthOffsetConstant, d.depth_offset_constant * 2.0f);
  p.set_float(s::kGlobalDepthOffsetScale, d.depth_offset_scale);
  p.set_float(s::kGlobalDepthOffsetClamp, d.depth_offset_clamp);
  p.set(s::kLineWidth, static_cast<uint32_t>(round_clamped(d.line_width * 128.0f, 0.0f, 1023.0f)));
  p.set(s::kAntialiasingEnable, d.antialiasing);
  p.set(s::kLineEndCapAntialiasingRegionWidth, d.line_end_cap);
  p.set(s::kLastPixelEnable, d.last_pixel);
  p.set(s::kScissorRectangleEnable, 1);
  p.set(s::kMultisampleRasterizationMode, multisample_rasterization(d.samples, d.multisample));
  p.set(s::kPointWidth, static_cast<uint32_t>(round_clamped(d.point_width * 8.0f, 1.0f, 2047.0f)));
  p.set(s::kPointWidthSource, d.point_width_from_state ? s::kPointWidthSource_State : s::kPointWidthSource_Vertex);
  p.set(s::kTriangleStripListProvokingVertexSelect, pv.triangle_strip_list);
  p.set(s::kTriangleFanProvokingVertexSelect, pv.triangle_fan);
  p.set(s::kLineStripListProvokingVertexSelect, pv.line_strip_list);
  p.set(s::kAaLineDistanceMode, s::kAaLineDistanceMode_AalinedistanceTrue);
  uint32_t sprites = 0, flats = 0;
  uint32_t i = 0;
  for (const SfInput& in : d.inputs) {
    uint32_t detail = 0;
    switch (in.source) {
      case SfInput::Source::Vue:
        detail = a::kSourceAttribute.place(plan.source[i]) | a::kSwizzleSelect.place(a::kSwizzleSelect_Inputattr);
        break;
      case SfInput::Source::TwoSided:
        detail = a::kSourceAttribute.place(plan.source[i]) | a::kSwizzleSelect.place(a::kSwizzleSelect_InputattrFacing);
        break;
      case SfInput::Source::Missing:
        detail = a::kComponentOverrideX.place(1) | a::kComponentOverrideY.place(1) | a::kComponentOverrideZ.place(1) |
                 a::kComponentOverrideW.place(1) | a::kConstantSource.place(a::kConstantSource_PrimId);
        break;
      case SfInput::Source::Header: {
        const uint32_t absent = ~in.components & 0xFu;
        detail = a::kSourceAttribute.place(plan.source[i]) | a::kComponentOverrideX.place(absent & 1u) |
                 a::kComponentOverrideY.place((absent >> 1) & 1u) | a::kComponentOverrideZ.place((absent >> 2) & 1u) |
                 a::kComponentOverrideW.place((absent >> 3) & 1u) | a::kConstantSource.place(a::kConstantSource_Const0000);
        break;
      }
    }
    const cmd::Field entry{static_cast<uint8_t>(s::kGroupStart + i / 2u), static_cast<uint8_t>((i & 1u) * 16u), 16};
    p.set(entry, detail);
    sprites |= uint32_t{in.point_sprite} << i;
    flats |= uint32_t{in.flat} << i;
    ++i;
  }
  p.set(s::kPointSpriteTextureCoordinateEnable, sprites);
  p.set(s::kConstantInterpolationEnable, flats);
  return p.emit(w);
}

// ---------------------------------------------------------------- 3DSTATE_WM

WmKernelSlots wm_kernel_slots(const WmDesc& d) {
  WmKernelSlots s;
  const bool k8 = d.simd8.present, k16 = d.simd16.present, k32 = d.simd32.present;
  if (k8) s.slot[0] = d.simd8;
  else if (k16 && !k32) s.slot[0] = d.simd16;
  else if (k32 && !k16) s.slot[0] = d.simd32;
  if (k32 && (k8 || k16)) s.slot[1] = d.simd32;
  if (k16 && (k8 || k32)) s.slot[2] = d.simd16;
  return s;
}

MemStatus emit_wm(IntelMemCommandWriter& w, const TierLimits& limits, const WmDesc& d) {
  namespace m = cmd::x3dstate_wm;
  const bool any_kernel = d.simd8.present || d.simd16.present || d.simd32.present;
  uint32_t scratch = 0;
  if (!scratch_field(d.scratch, limits.max_wm_threads, &scratch) || !PipelineLimits::sample_count_supported(d.samples) ||
      d.sf_outputs > 16 || d.barycentric_modes > 0x3F || (d.hiz != HizOperation::None && any_kernel)) [[unlikely]]
    return MemStatus::BadArgument;
  const WmKernelSlots slots = wm_kernel_slots(d);
  const bool kills = d.discards || d.alpha_test || d.alpha_to_coverage || d.writes_sample_mask;
  const bool effect = d.writable_render_target || d.writes_depth || kills || d.side_effects;
  const bool per_sample = d.samples == 1 || d.per_sample_shading;
  Packet p = Packet::command(m::kHeader, m::kDwords);
  p.set_offset(m::kKernelStartPointer0, slots.slot[0].offset);
  p.set_offset(m::kKernelStartPointer1, slots.slot[1].offset);
  p.set_offset(m::kKernelStartPointer2, slots.slot[2].offset);
  p.set(m::kDispatchGrfStartRegisterForConstantSetupData0, slots.slot[0].grf_start);
  p.set(m::kDispatchGrfStartRegisterForConstantSetupData1, slots.slot[1].grf_start);
  p.set(m::kDispatchGrfStartRegisterForConstantSetupData2, slots.slot[2].grf_start);
  p.set(m::kX8PixelDispatchEnable, d.simd8.present);
  p.set(m::kX16PixelDispatchEnable, d.simd16.present);
  p.set(m::kX32PixelDispatchEnable, d.simd32.present);
  p.set(m::kBindingTableEntryCount, d.binding_table_entries);
  p.set(m::kFloatingPointMode, d.alternate_float_mode ? m::kFloatingPointMode_Alternate : m::kFloatingPointMode_Ieee745);
  p.set(m::kPerThreadScratchSpace, scratch);
  p.set_offset(m::kScratchSpaceBasePointer, d.scratch.address);
  // Never zero, even with dispatch disabled, or the GPU hangs (16).
  p.set(m::kMaximumNumberOfThreads, limits.max_wm_threads - 1u);
  p.set(m::kThreadDispatchEnable, any_kernel && effect);
  p.set(m::kPixelShaderKillsPixel, any_kernel && kills);
  p.set(m::kPixelShaderComputedDepth, any_kernel && d.writes_depth);
  p.set(m::kPixelShaderUsesSourceDepth, any_kernel && d.uses_source_depth);
  p.set(m::kPixelShaderUsesSourceW, any_kernel && d.uses_source_w);
  p.set(m::kDualSourceBlendEnable, any_kernel && d.dual_source_blend);
  p.set(m::kOmaskPresentToRendertarget, any_kernel && d.writes_sample_mask);
  p.set(m::kNumberOfSfOutputAttributes, d.sf_outputs);
  p.set(m::kBarycentricInterpolationMode, d.barycentric_modes);
  p.set(m::kPositionXyOffsetSelect, d.per_sample_shading ? m::kPositionXyOffsetSelect_PosoffsetSample : m::kPositionXyOffsetSelect_PosoffsetNone);
  p.set(m::kLineAntialiasingRegionWidth, m::kLineAntialiasingRegionWidth_X10Pixels);
  p.set(m::kLineEndCapAntialiasingRegionWidth, m::kLineEndCapAntialiasingRegionWidth_X05Pixels);
  p.set(m::kPointRasterizationRule, m::kPointRasterizationRule_RastruleUpperRight);
  p.set(m::kLineStippleEnable, d.line_stipple);
  p.set(m::kPolygonStippleEnable, d.polygon_stipple);
  p.set(m::kStatisticsEnable, 1);
  p.set(m::kMultisampleRasterizationMode, multisample_rasterization(d.samples, d.multisample));
  p.set(m::kMultisampleDispatchMode, per_sample ? m::kMultisampleDispatchMode_MsdispmodePersample : m::kMultisampleDispatchMode_MsdispmodePerpixel);
  p.set(m::kDepthBufferClear, d.hiz == HizOperation::DepthClear);
  p.set(m::kDepthBufferResolveEnable, d.hiz == HizOperation::DepthResolve);
  p.set(m::kHierarchicalDepthBufferResolveEnable, d.hiz == HizOperation::HizResolve);
  return p.emit(w);
}

// ---------------------------------------------------------------- the rest

MemStatus emit_vf_statistics(IntelMemCommandWriter& w, bool enable) {
  Packet p = Packet::command(cmd::x3dstate_vf_statistics::kHeader, 1, 1);
  p.set(cmd::x3dstate_vf_statistics::kStatisticsEnable, enable);
  return p.emit(w);
}

MemStatus emit_drawing_rectangle(IntelMemCommandWriter& w, uint32_t width, uint32_t height) {
  namespace r = cmd::x3dstate_drawing_rectangle;
  if (width < 1 || width > kMaxDimension || height < 1 || height > kMaxDimension) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(r::kHeader, r::kDwords);
  p.set(r::kClippedDrawingRectangleXMax, width - 1u);
  p.set(r::kClippedDrawingRectangleYMax, height - 1u);
  return p.emit(w);
}

MemStatus emit_poly_stipple(IntelMemCommandWriter& w, const uint32_t (&rows)[32]) {
  Packet p = Packet::command(cmd::x3dstate_poly_stipple_pattern::kHeader, kPolyStippleDwords);
  for (uint32_t i = 0; i < 32; ++i) p.set_dword(1u + i, rows[i]);
  return p.emit(w);
}

MemStatus emit_line_stipple(IntelMemCommandWriter& w, uint16_t pattern, uint32_t repeat) {
  namespace l = cmd::x3dstate_line_stipple;
  if (repeat < 1 || repeat > 256) [[unlikely]] return MemStatus::BadArgument;
  Packet p = Packet::command(l::kHeader, l::kDwords);
  p.set(l::kLineStipplePattern, pattern);
  p.set(l::kLineStippleRepeatCount, repeat);
  p.set(l::kLineStippleInverseRepeatCount, (8192u + repeat / 2u) / repeat);   // 1 / repeat in u1.13, rounded
  return p.emit(w);
}

}  // namespace hardware::intel_gen6
