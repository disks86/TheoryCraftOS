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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Blit3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6StateTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Vertex.hpp"

namespace hardware::intel_gen6 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

constexpr uint64_t k4G = uint64_t{1} << 32;
constexpr uint32_t minify(uint32_t x, uint32_t level) { return (x >> level) > 1u ? (x >> level) : 1u; }
constexpr bool finite(float v) { return v == v && v - v == 0.0f; }

// The commands of one rectangle draw are assembled here first, so that a failure leaves the caller's writer untouched.
constexpr uint32_t kScratchDwords = 320;

// 3DSTATE_VERTEX_ELEMENTS of a rectangle draw: the VUE header (four zeros), the position, then the attributes, each a vec4 of floats.
Packet rect_vertex_elements(uint32_t attributes) {
  namespace ve = state::vertex_element_state;
  namespace vcc = state::x3d_vertex_component_control;
  const uint32_t elements = 2u + attributes;
  Packet p = Packet::command(cmd::x3dstate_vertex_elements::kHeader, 1u + 2u * elements);
  for (uint32_t i = 0; i < elements; ++i) {
    const uint32_t base = 1u + 2u * i;
    const bool header = i == 0;
    const uint32_t control = header ? vcc::kStore0 : vcc::kStoreSrc;
    p.set(ve::kValid, 1, base);
    p.set(ve::kSourceElementFormat, format::kR32g32b32a32Float, base);
    p.set(ve::kSourceElementOffset, header ? 0u : 16u * (i - 1u), base);
    p.set(ve::kComponent0Control, control, base);
    p.set(ve::kComponent1Control, control, base);
    p.set(ve::kComponent2Control, control, base);
    p.set(ve::kComponent3Control, control, base);
  }
  return p;
}

}  // namespace

namespace {

// Writes the vertex data and viewports into `state` and the draw's commands into `t`, updating `urb` (a copy the caller commits).
// The caller rolls the state buffer back on failure.
MemStatus build_rect_draw(IntelMemCommandWriter& t, StateBuffer& state, UrbState& urb, const TierLimits& limits, const RectDraw& d,
                          uint64_t scratch) {
  const uint32_t attributes = static_cast<uint32_t>(d.attributes.size() < 0xFFFFu ? d.attributes.size() : 0xFFFFu);
  bool numbers = finite(d.x0) && finite(d.y0) && finite(d.x1) && finite(d.y1) && finite(d.z);
  for (const RectAttribute& a : d.attributes)
    for (const auto& vertex : a.value)
      for (float v : vertex) numbers = numbers && finite(v);
  const bool ok = numbers && attributes <= kMaxRectAttributes && d.width >= 1 && d.width <= PipelineLimits::kMax2dSize && d.height >= 1 &&
                  d.height <= PipelineLimits::kMax2dSize && d.state_address < k4G && (d.state_address & 0xFFFu) == 0 &&
                  (scratch & 7u) == 0 && scratch < k4G && PipelineLimits::sample_count_supported(d.samples);
  if (!ok) [[unlikely]] return MemStatus::BadArgument;

  // Vertex data: three vertices of position + attributes, in the order (x1, y1), (x0, y1), (x0, y0).
  const uint32_t stride_dwords = 4u * (1u + attributes);
  Optional<uint32_t> vertices = state.allocate(3u * stride_dwords, 32);
  if (!vertices) [[unlikely]] return MemStatus::NoSpace;
  ArrayView<uint32_t> data = state.at(*vertices, 3u * stride_dwords);
  const float xs[3] = {d.x1, d.x0, d.x0}, ys[3] = {d.y1, d.y1, d.y0};
  for (uint32_t v = 0; v < 3; ++v) {
    const uint32_t base = v * stride_dwords;
    data[base + 0] = float_bits(xs[v]);
    data[base + 1] = float_bits(ys[v]);
    data[base + 2] = float_bits(d.z);
    data[base + 3] = float_bits(1.0f);
    uint32_t a = 0;
    for (const RectAttribute& attr : d.attributes) {
      for (uint32_t c = 0; c < 4; ++c) data[base + 4u + 4u * a + c] = float_bits(attr.value[v][c]);
      ++a;
    }
  }
  // Viewports for the area (the CC viewport clamps depth to 0..1; SF and clip are bypassed) and the full-area scissor.
  const Viewport area{0.0f, 0.0f, static_cast<float>(d.width), static_cast<float>(d.height), 0.0f, 1.0f};
  ViewportSet vps;
  vps.viewports = ArrayView<const Viewport>(&area, 1);
  vps.mode = ApiMode::Direct3d;
  vps.framebuffer_width = d.width;
  vps.framebuffer_height = d.height;
  ViewportPointers vp;
  MemStatus st = write_viewports(state, vps, &vp);
  const Scissor full;
  uint32_t scissor = 0;
  if (st == MemStatus::Ok) st = write_scissors(state, ArrayView<const Scissor>(&full, 1), d.width, d.height, &scissor);
  if (st != MemStatus::Ok) [[unlikely]] return st;

  // The VUE: header and position slots, then the attributes, in 128-byte units of 8 slots.
  UrbRequest want;
  want.vs_size = (2u + attributes + 7u) / 8u;
  UrbConfig config;
  st = compute_urb(limits, want, &config);
  if (st != MemStatus::Ok) [[unlikely]] return st;

  CcPointers cc = d.cc;
  cc.blend_changed = cc.depth_stencil_changed = cc.color_calc_changed = true;
  StagePointers tables;
  tables.ps = d.ps_binding_table;
  StagePointers samplers;
  samplers.ps = d.ps_samplers;
  ClipDesc clip;
  clip.enabled = false;
  VsDesc vs;
  vs.enabled = false;
  GsDesc gs;
  SfInput inputs[kMaxRectAttributes];
  for (uint32_t i = 0; i < attributes; ++i) inputs[i] = SfInput{SfInput::Source::Vue, 2u + i, 0xF, false, false};
  SfDesc sf;
  sf.inputs = ArrayView<const SfInput>(inputs, attributes);
  sf.viewport_transform = false;
  sf.cull = CullMode::None;
  sf.samples = d.samples;
  WmDesc wm = d.wm;
  wm.sf_outputs = attributes;
  wm.samples = d.samples;
  const DepthBinding none;
  VertexBuffer vb;
  vb.index = 0;
  vb.pitch = stride_dwords * 4u;
  vb.address = d.state_address + *vertices;
  vb.size = 3u * stride_dwords * 4u;
  Primitive prim;
  prim.topology = state::x3d_prim_topo_type::kRectlist;
  prim.vertex_count = 3;

  st = emit_preamble(t, scratch);
  if (st == MemStatus::Ok) st = emit_viewport_pointers(t, vp);
  if (st == MemStatus::Ok) st = urb.emit(t, config, scratch);
  if (st == MemStatus::Ok) st = emit_cc_pointers(t, cc);
  if (st == MemStatus::Ok) st = emit_binding_table_pointers(t, tables);
  if (st == MemStatus::Ok) st = emit_sampler_pointers(t, samplers);
  if (st == MemStatus::Ok) st = emit_multisample(t, d.samples, (1u << d.samples) - 1u);
  if (st == MemStatus::Ok) st = emit_clip(t, clip);
  if (st == MemStatus::Ok) st = emit_constants(t, Stage::Vertex, 0, 0);
  if (st == MemStatus::Ok) st = emit_vs(t, limits, vs, scratch);
  if (st == MemStatus::Ok) st = emit_constants(t, Stage::Geometry, 0, 0);
  if (st == MemStatus::Ok) st = emit_gs(t, limits, gs);
  if (st == MemStatus::Ok) st = emit_sf(t, sf);
  if (st == MemStatus::Ok) st = emit_constants(t, Stage::Pixel, d.ps_constants, d.ps_constant_bytes);
  if (st == MemStatus::Ok) st = emit_wm(t, limits, wm);
  if (st == MemStatus::Ok) st = emit_scissor_pointers(t, scissor);
  if (st == MemStatus::Ok) st = emit_depth_buffers(t, d.depth != nullptr ? *d.depth : none, scratch);
  if (st == MemStatus::Ok) st = emit_drawing_rectangle(t, d.width, d.height);
  if (st == MemStatus::Ok) st = emit_vertex_buffers(t, ArrayView<const VertexBuffer>(&vb, 1));
  if (st == MemStatus::Ok) st = rect_vertex_elements(attributes).emit(t);
  if (st == MemStatus::Ok) st = emit_primitive(t, prim, false);
  return st;
}

}  // namespace

MemStatus emit_rect_draw(IntelMemCommandWriter& w, StateBuffer& state, UrbState& urb, DrawDirty& dirty, const TierLimits& limits,
                         const RectDraw& d, uint64_t scratch) {
  uint32_t buffer[kScratchDwords] = {};
  IntelMemCommandWriter t{ArrayView<uint32_t>(buffer)};
  UrbState urb_after = urb;
  const uint32_t mark = state.mark();
  MemStatus st = build_rect_draw(t, state, urb_after, limits, d, scratch);
  if (st == MemStatus::NoSpace && !t.ok()) [[unlikely]] st = MemStatus::BadArgument;   // the scratch is sized for every draw
  if (st == MemStatus::Ok && !w.room(t.count())) [[unlikely]] st = MemStatus::NoSpace;
  if (st == MemStatus::Ok && !w.emit(ArrayView<const uint32_t>(buffer, t.count()))) [[unlikely]] st = MemStatus::NoSpace;
  if (st != MemStatus::Ok) [[unlikely]] {
    state.rollback(mark);
    return st;
  }
  urb = urb_after;
  dirty.after_3d_blit();
  return MemStatus::Ok;
}

MemStatus emit_hiz_operation(IntelMemCommandWriter& w, StateBuffer& state, UrbState& urb, DrawDirty& dirty, const TierLimits& limits,
                             const HizRequest& r, uint64_t scratch, HizTracker* tracker) {
  const DepthBinding& b = r.binding;
  if (r.operation == HizOperation::None || b.depth == nullptr || b.hiz == nullptr || b.layers != 1 || b.level >= b.depth->levels ||
      (scratch & 7u) != 0 || scratch >= k4G) [[unlikely]]
    return MemStatus::BadArgument;
  const SurfaceLayout& depth = *b.depth;
  const uint32_t w_level = minify(depth.desc.width, b.level), h_level = minify(depth.desc.height, b.level);
  // HiZ operations are done on whole levels; a depth clear must also be allowed as a fast clear.
  if (r.operation == HizOperation::DepthClear && !fast_depth_clear_allowed(depth, b.level, 0, 0, w_level, h_level)) [[unlikely]]
    return MemStatus::BadArgument;

  const uint32_t mark = state.mark();
  DepthStencilDesc ds;
  ds.depth_write = true;
  ds.depth_test = r.operation == HizOperation::DepthResolve;
  // The resolve tests with NEVER (11.7); the clear and the HiZ resolve do not test, and their function stays 0.
  ds.depth_function = ds.depth_test ? state::x3d_compare_function::kNever : state::x3d_compare_function::kAlways;
  CcPointers cc;
  MemStatus st = write_depth_stencil(state, ds, &cc.depth_stencil);
  if (st == MemStatus::Ok) st = write_blend(state, BlendDesc{}, &cc.blend);
  if (st == MemStatus::Ok) st = write_color_calc(state, ColorCalcDesc{}, &cc.color_calc);
  if (st != MemStatus::Ok) [[unlikely]] {
    state.rollback(mark);
    return st;
  }
  RectDraw draw;
  draw.width = w_level;
  draw.height = h_level;
  draw.x0 = 0.0f;
  draw.y0 = 0.0f;
  draw.x1 = static_cast<float>(w_level);
  draw.y1 = static_cast<float>(h_level);
  draw.state_address = r.state_address;
  draw.samples = depth.desc.samples;
  draw.cc = cc;
  draw.wm.hiz = r.operation;
  draw.depth = &b;

  PipeControl before;
  before.flags = pc::kRenderTargetCacheFlush | pc::kDepthCacheFlush | pc::kCsStall;
  PipeControl stall;
  stall.flags = pc::kDepthStall;
  PipeControl flush;
  flush.flags = pc::kDepthCacheFlush | pc::kCsStall;
  // The flushes and the draw are assembled together, so that the whole operation is written or nothing.
  uint32_t buffer[kScratchDwords + 2 * kPreambleDwords + 12] = {};
  IntelMemCommandWriter t{ArrayView<uint32_t>(buffer)};
  UrbState urb_after = urb;
  st = emit_pipe_control_with_preamble(t, before, scratch);
  if (st == MemStatus::Ok) st = build_rect_draw(t, state, urb_after, limits, draw, scratch);
  if (st == MemStatus::Ok) st = emit_pipe_control_with_preamble(t, stall, scratch);
  if (st == MemStatus::Ok) st = emit_pipe_control(t, flush);
  if (st == MemStatus::NoSpace && !t.ok()) [[unlikely]] st = MemStatus::BadArgument;
  if (st == MemStatus::Ok && !w.room(t.count())) [[unlikely]] st = MemStatus::NoSpace;
  if (st == MemStatus::Ok && !w.emit(ArrayView<const uint32_t>(buffer, t.count()))) [[unlikely]] st = MemStatus::NoSpace;
  if (st != MemStatus::Ok) [[unlikely]] {
    state.rollback(mark);
    return st;
  }
  urb = urb_after;
  dirty.after_3d_blit();
  if (tracker != nullptr) {
    if (r.operation == HizOperation::DepthClear) tracker->depth_cleared(b.level, b.base_layer);
    else if (r.operation == HizOperation::DepthResolve) tracker->depth_resolved(b.level, b.base_layer);
    else tracker->hiz_resolved(b.level, b.base_layer);
  }
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen6
