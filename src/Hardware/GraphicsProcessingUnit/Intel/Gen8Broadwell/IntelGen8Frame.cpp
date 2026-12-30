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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Frame.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Formats.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Pack.hpp"

namespace hardware::intel_gen8 {

namespace st = intel_eu::shader_target;
namespace en = pkt::enums;

namespace {

constexpr uint32_t kTargetSlots = 8;   // binding table entries 0 to 7 are the render targets (kShaderTextureBindingBase)

[[nodiscard]] MemStatus put(IntelMemCommandWriter& w, ArrayView<const uint32_t> dwords) {
  if (!w.emit(dwords)) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

// A command of `n` dwords with its header: DW0 with the length field (bits 7:0) set for `n`.
template <uint32_t N>
struct Packet {
  uint32_t dw[N] = {};
  explicit Packet(uint32_t dw0, uint32_t bias = 2) { dw[0] = (dw0 & ~0xFFu) | (N - bias); }
  Gen8Pack pack() { return Gen8Pack(ArrayView<uint32_t>(dw, N)); }
  ArrayView<const uint32_t> view() const { return ArrayView<const uint32_t>(dw, N); }
};

uint32_t div_up(uint32_t a, uint32_t b) { return (a + b - 1u) / b; }

bool target_word(const gpu::ShaderMetadata& m, uint32_t word, uint32_t* out) {
  *out = m.target[word];
  return *out != st::kNone;
}

// The stage's per-thread scratch field and the bytes its buffer needs (11.6). Ok with field 0 and nothing needed when the kernel does not
// spill.
[[nodiscard]] MemStatus scratch_for(uint32_t per_thread, uint32_t threads, uint64_t have, uint32_t* field, bool* enabled) {
  *field = 0;
  *enabled = false;
  if (per_thread == 0) return MemStatus::Ok;
  uint32_t size = kScratchMinBytes;
  while (size < per_thread && size < kScratchMaxBytes) size <<= 1;
  uint64_t total = 0;
  if (size < per_thread || !gen8_scratch_field(size, field) || !gen8_scratch_buffer_bytes(size, threads, &total) || total > have)
    [[unlikely]]
    return MemStatus::BadArgument;
  *enabled = true;
  return MemStatus::Ok;
}

}  // namespace

MemStatus gen8_link_stages(const gpu::ShaderMetadata& vs, const gpu::ShaderMetadata& fs, Gen8FrameDraw* draw) {
  if (vs.stage != gpu::ShaderBackendStage::Vertex || fs.stage != gpu::ShaderBackendStage::Fragment ||
      fs.target[st::kSetupInputs] > kFrameMaxSetupInputs) [[unlikely]]
    return MemStatus::BadArgument;
  for (uint8_t& s : draw->setup_source) s = kFrameNoSource;
  draw->flat_inputs = 0;
  for (uint32_t i = 0; i < fs.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const gpu::ShaderLink& in = fs.inputs[i];
    if (in.location == gpu::ShaderLink::kNoLocation) continue;
    if (in.location >= kFrameMaxSetupInputs) [[unlikely]] return MemStatus::BadArgument;
    for (uint32_t o = 0; o < vs.output_count && o < gpu::ShaderMetadata::kMaxOutputs; ++o) {
      const gpu::ShaderLink& out = vs.outputs[o];
      if (out.location == gpu::ShaderLink::kNoLocation || out.semantic != in.semantic || out.semantic_index != in.semantic_index) continue;
      if (out.location < 2 || out.location > 63) [[unlikely]] return MemStatus::BadArgument;
      draw->setup_source[in.location] = static_cast<uint8_t>(out.location);
    }
    draw->flat_inputs |= in.flat ? 1u << in.location : 0u;
  }
  return MemStatus::Ok;
}

IntelGen8FrameEncoder::IntelGen8FrameEncoder(const Gen8DeviceInfo& device, const Gen8FrameMemory& memory, const Gen8FrameSetup& setup)
    : device_(device), limits_(gen8_limits(device)), memory_(memory), setup_(setup) {}

uint32_t IntelGen8FrameEncoder::vue_entry_units(const gpu::ShaderMetadata& vs) {
  const uint32_t slots = vs.target[st::kVueSlots] < 2 ? 2u : vs.target[st::kVueSlots];
  return div_up(slots * 16u, 64u);
}

bool IntelGen8FrameEncoder::take_surface(uint32_t bytes, uint32_t alignment, uint32_t* offset, ArrayView<uint32_t>* dwords) {
  const uint32_t at = (surface_used_ + alignment - 1u) & ~(alignment - 1u);
  if (at > kFrameSurfaceBytes || bytes > kFrameSurfaceBytes - at) [[unlikely]] return false;
  surface_used_ = at + bytes;
  *offset = at;
  *dwords = memory_.dwords.subview((kFrameSurfaceOffset + at) / 4u, bytes / 4u);
  for (uint32_t& d : *dwords) d = 0;
  return true;
}

bool IntelGen8FrameEncoder::take_dynamic(uint32_t bytes, uint32_t alignment, uint32_t* offset, ArrayView<uint32_t>* dwords) {
  // The scratch line at the end of the block is not dynamic state.
  constexpr uint32_t kLimit = kFrameDynamicBytes - 64u;
  const uint32_t at = (dynamic_used_ + alignment - 1u) & ~(alignment - 1u);
  if (at > kLimit || bytes > kLimit - at) [[unlikely]] return false;
  dynamic_used_ = at + bytes;
  *offset = at;
  *dwords = memory_.dwords.subview((kFrameDynamicOffset + at) / 4u, bytes / 4u);
  for (uint32_t& d : *dwords) d = 0;
  return true;
}

MemStatus IntelGen8FrameEncoder::encode(ArrayView<const Gen8FramePass> passes) {
  batch_dwords_ = 0;
  surface_used_ = dynamic_used_ = 0;
  vf_cache_.reset();
  pma_.reset();
  if (memory_.dwords.size() * 4u < kFrameBytes || (memory_.address & 0xFFFu) != 0 || (setup_.instruction_base & 0xFFFu) != 0 ||
      setup_.mocs == 0 || passes.size() == 0) [[unlikely]]
    return MemStatus::BadArgument;
  IntelMemCommandWriter w(memory_.dwords.first(kFrameBatchBytes / 4u));
  // A failed encode leaves a batch that ends at once.
  const auto failed = [&](MemStatus s) {
    memory_.dwords[0] = cmd::kMiBatchBufferEnd;
    return s;
  };

  Gen8L3Config l3{};
  Gen8RenderContextSetup context;
  if (!IntelGen8L3Urb::config(kDefault3dL3Config, device_.platform, &l3) || !IntelGen8L3Urb::cntlreg(l3, &context.l3_cntlreg)) [[unlikely]]
    return failed(MemStatus::BadArgument);
  urb_bytes_ = IntelGen8L3Urb::urb_bytes(device_, l3);
  context.bases.surface = surface_base();
  context.bases.dynamic = dynamic_base();
  context.bases.indirect_object = 0;
  context.bases.instruction = setup_.instruction_base;
  context.bases.mocs = setup_.mocs;
  context.scratch = scratch();
  MemStatus s = IntelGen8ContextSetup::emit_render(w, context);
  if (s != MemStatus::Ok) [[unlikely]] return failed(s);
  // Statistics on (the pipeline statistics registers count what the stages do).
  if (!w.emit(pkt::c3dstate_vf_statistics::kDw0 | 1u)) [[unlikely]] return failed(MemStatus::NoSpace);

  for (const Gen8FramePass& pass : passes) {
    s = encode_pass(w, pass);
    if (s != MemStatus::Ok) [[unlikely]] return failed(s);
  }
  // 11.4 rule 10: everything drawn has landed in memory before the request completes and the CPU reads it.
  s = IntelGen8PipeControl::emit_end_of_pipe_sync(w, Gen8Pipeline::Render3D, pc::kRenderTargetFlush | pc::kDepthCacheFlush | pc::kDcFlush,
                                                  scratch(), 1);
  if (s != MemStatus::Ok) [[unlikely]] return failed(s);
  if (!w.emit(cmd::kMiBatchBufferEnd) || !w.pad_to(2)) [[unlikely]] return failed(MemStatus::NoSpace);
  batch_dwords_ = static_cast<uint32_t>(w.count());
  return MemStatus::Ok;
}

MemStatus IntelGen8FrameEncoder::emit_urb(IntelMemCommandWriter& w, const Gen8FramePass& pass) {
  uint32_t units = 1;
  for (const Gen8FrameDraw& d : pass.draws) {
    if (!d.vs.metadata) [[unlikely]] return MemStatus::BadArgument;
    const uint32_t u = vue_entry_units(*d.vs.metadata);
    units = u > units ? u : units;
  }
  Gen8UrbStageRequest stages[4];
  stages[0].enabled = true;
  stages[0].entry_size = units;
  Gen8UrbAllocation urb;
  const MemStatus s = allocate_urb(limits_, urb_bytes_, stages, &urb);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const uint32_t headers[4] = {pkt::c3dstate_urb_vs::kDw0, pkt::c3dstate_urb_hs::kDw0, pkt::c3dstate_urb_ds::kDw0, pkt::c3dstate_urb_gs::kDw0};
  const Gen8Stage order[4] = {Gen8Stage::Vs, Gen8Stage::Hs, Gen8Stage::Ds, Gen8Stage::Gs};
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t d[2] = {headers[i], urb.dw1(order[i])};
    if (!w.emit(ArrayView<const uint32_t>(d))) [[unlikely]] return MemStatus::NoSpace;
  }
  return MemStatus::Ok;
}

MemStatus IntelGen8FrameEncoder::encode_pass(IntelMemCommandWriter& w, const Gen8FramePass& pass) {
  if (pass.draws.size() == 0 || pass.width == 0 || pass.height == 0 || pass.width > 16384 || pass.height > 16384 ||
      pass.color_count > kFrameMaxColorTargets) [[unlikely]]
    return MemStatus::BadArgument;
  MemStatus s = emit_urb(w, pass);
  if (s != MemStatus::Ok) [[unlikely]] return s;

  // One sample per pixel at the pixel centre; every sample enabled.
  Packet<2> ms(pkt::c3dstate_multisample::kDw0);
  if (!ms.pack().set(pkt::c3dstate_multisample::kPixelLocation, pkt::c3dstate_multisample::kPixelLocationCenter).ok()) [[unlikely]]
    return MemStatus::BadArgument;
  Packet<2> mask(pkt::c3dstate_sample_mask::kDw0);
  if (!mask.pack().set(pkt::c3dstate_sample_mask::kSampleMask, 1).ok()) [[unlikely]] return MemStatus::BadArgument;
  if ((s = put(w, ms.view())) != MemStatus::Ok || (s = put(w, mask.view())) != MemStatus::Ok) [[unlikely]] return s;

  // The depth packets of 11.5: the pass's D32 buffer, or a null one. Depth writes on when a draw writes depth.
  Gen8DepthStencil ds;
  ds.mocs = setup_.mocs;
  if (pass.has_depth) {
    if (pass.depth.format != fmt::kR32Float || pass.depth.tile_mode != pkt::render_surface_state::kTileModeYmajor ||
        pass.depth.width < pass.width || pass.depth.height < pass.height) [[unlikely]]
      return MemStatus::BadArgument;
    ds.depth.type = Gen8SurfaceType::Surface2D;
    ds.depth.format = Gen8DepthFormat::D32Float;
    ds.depth.width = pass.depth.width;
    ds.depth.height = pass.depth.height;
    ds.depth.pitch = pass.depth.pitch;
    ds.depth.address = pass.depth.address;
    for (const Gen8FrameDraw& d : pass.draws) ds.depth.depth_write = ds.depth.depth_write || d.depth_write;
  }
  if ((s = emit_depth_stencil(w, ds)) != MemStatus::Ok) [[unlikely]] return s;

  // The stages the device never enables: HS, TE, DS, GS and stream output off (their zeroed packets).
  {
    Packet<9> hs(pkt::c3dstate_hs::kDw0);
    Packet<4> te(pkt::c3dstate_te::kDw0);
    Packet<9> dss(pkt::c3dstate_ds::kDw0);
    Packet<10> gs(pkt::c3dstate_gs::kDw0);
    Packet<5> so(pkt::c3dstate_streamout::kDw0);
    if ((s = put(w, hs.view())) != MemStatus::Ok || (s = put(w, te.view())) != MemStatus::Ok || (s = put(w, dss.view())) != MemStatus::Ok ||
        (s = put(w, gs.view())) != MemStatus::Ok || (s = put(w, so.view())) != MemStatus::Ok) [[unlikely]]
      return s;
  }
  for (const Gen8FrameDraw& d : pass.draws) {
    s = encode_draw(w, pass, d);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  return MemStatus::Ok;
}

MemStatus IntelGen8FrameEncoder::emit_viewport_state(IntelMemCommandWriter& w, const Gen8FramePass& pass, const Gen8FrameDraw& d) {
  const float x = d.viewport[0], y = d.viewport[1], width = d.viewport[2], height = d.viewport[3];
  const float zmin = d.viewport[4], zmax = d.viewport[5];
  if (!(width > 0) || !(height > 0) || !(zmin >= 0 && zmin <= 1) || !(zmax >= 0 && zmax <= 1)) [[unlikely]] return MemStatus::BadArgument;
  // SF_CLIP_VIEWPORT: the viewport transform (clip-space y already points down, as the device's convention is Vulkan's), the guard
  // band (not tested: CLIP's guardband test is off) and the viewport extents, which clip to the viewport inside the render area.
  uint32_t off = 0;
  ArrayView<uint32_t> v;
  if (!take_dynamic(64, 64, &off, &v)) [[unlikely]] return MemStatus::NoSpace;
  namespace sv = pkt::sf_clip_viewport;
  float x0 = x, y0 = y, x1 = x + width - 1.0f, y1 = y + height - 1.0f;
  x0 = x0 < 0 ? 0 : x0;
  y0 = y0 < 0 ? 0 : y0;
  const float right = static_cast<float>(pass.width - 1u), bottom = static_cast<float>(pass.height - 1u);
  x1 = x1 > right ? right : x1;
  y1 = y1 > bottom ? bottom : y1;
  if (x1 < x0 || y1 < y0) {   // the viewport lies outside the render area: an empty extent (min above max) draws nothing
    x0 = 1, x1 = 0, y0 = 1, y1 = 0;
  }
  Gen8Pack p(v);
  p.set_float(sv::kViewportMatrixElementM00, width * 0.5f)
      .set_float(sv::kViewportMatrixElementM11, height * 0.5f)
      .set_float(sv::kViewportMatrixElementM22, zmax - zmin)
      .set_float(sv::kViewportMatrixElementM30, x + width * 0.5f)
      .set_float(sv::kViewportMatrixElementM31, y + height * 0.5f)
      .set_float(sv::kViewportMatrixElementM32, zmin)
      .set_float(sv::kXMinClipGuardband, -1.0f)
      .set_float(sv::kXMaxClipGuardband, 1.0f)
      .set_float(sv::kYMinClipGuardband, -1.0f)
      .set_float(sv::kYMaxClipGuardband, 1.0f)
      .set_float(sv::kXMinViewPort, x0)
      .set_float(sv::kXMaxViewPort, x1)
      .set_float(sv::kYMinViewPort, y0)
      .set_float(sv::kYMaxViewPort, y1);
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  Packet<2> sf(pkt::c3dstate_viewport_state_pointers_sf_clip::kDw0);
  if (!sf.pack().set_address(pkt::c3dstate_viewport_state_pointers_sf_clip::kSfClipViewportPointer, off).ok()) [[unlikely]]
    return MemStatus::BadArgument;

  // CC_VIEWPORT: the depth range the result is clamped to.
  uint32_t cc_off = 0;
  ArrayView<uint32_t> cc;
  if (!take_dynamic(8, 32, &cc_off, &cc)) [[unlikely]] return MemStatus::NoSpace;
  const float lo = zmin < zmax ? zmin : zmax, hi = zmin < zmax ? zmax : zmin;
  if (!Gen8Pack(cc).set_float(pkt::cc_viewport::kMinimumDepth, lo).set_float(pkt::cc_viewport::kMaximumDepth, hi).ok()) [[unlikely]]
    return MemStatus::BadArgument;
  Packet<2> ccp(pkt::c3dstate_viewport_state_pointers_cc::kDw0);
  if (!ccp.pack().set_address(pkt::c3dstate_viewport_state_pointers_cc::kCcViewportPointer, cc_off).ok()) [[unlikely]]
    return MemStatus::BadArgument;

  // SCISSOR_RECT (inclusive), always enabled in 3DSTATE_RASTER. An empty scissor (min above max) passes nothing.
  uint32_t sc_off = 0;
  ArrayView<uint32_t> sc;
  if (!take_dynamic(8, 32, &sc_off, &sc)) [[unlikely]] return MemStatus::NoSpace;
  if (d.scissor[0] > 0xFFFF || d.scissor[1] > 0xFFFF || d.scissor[2] > 0xFFFF || d.scissor[3] > 0xFFFF) [[unlikely]]
    return MemStatus::BadArgument;
  if (!Gen8Pack(sc)
           .set(pkt::scissor_rect::kScissorRectangleXMin, d.scissor[0])
           .set(pkt::scissor_rect::kScissorRectangleYMin, d.scissor[1])
           .set(pkt::scissor_rect::kScissorRectangleXMax, d.scissor[2])
           .set(pkt::scissor_rect::kScissorRectangleYMax, d.scissor[3])
           .ok()) [[unlikely]]
    return MemStatus::BadArgument;
  Packet<2> scp(pkt::c3dstate_scissor_state_pointers::kDw0);
  if (!scp.pack().set_address(pkt::c3dstate_scissor_state_pointers::kScissorRectPointer, sc_off).ok()) [[unlikely]]
    return MemStatus::BadArgument;
  MemStatus s;
  if ((s = put(w, sf.view())) != MemStatus::Ok || (s = put(w, ccp.view())) != MemStatus::Ok || (s = put(w, scp.view())) != MemStatus::Ok)
    [[unlikely]]
    return s;
  return MemStatus::Ok;
}

MemStatus IntelGen8FrameEncoder::emit_blend_state(IntelMemCommandWriter& w, const Gen8FramePass& pass, const Gen8FrameDraw& d) {
  // BLEND_STATE: the global dword, then one entry per render target (at least one, for the PS_BLEND facts of RT0).
  const uint32_t targets = pass.color_count ? pass.color_count : 1u;
  uint32_t off = 0;
  ArrayView<uint32_t> b;
  if (!take_dynamic(4u + 8u * targets, 64, &off, &b)) [[unlikely]] return MemStatus::NoSpace;
  namespace be = pkt::blend_state_entry;
  for (uint32_t t = 0; t < targets; ++t) {
    const Gen8FrameBlend& e = d.blend[t];
    const uint32_t base = pkt::blend_state::kArray.first_dword * 32u + t * pkt::blend_state::kArray.element_bits;
    Gen8Pack p(b, base);
    p.set(be::kColorBufferBlendEnable, e.enable)
        .set(be::kSourceBlendFactor, e.source)
        .set(be::kDestinationBlendFactor, e.destination)
        .set(be::kColorBlendFunction, e.color_function)
        .set(be::kSourceAlphaBlendFactor, e.source_alpha)
        .set(be::kDestinationAlphaBlendFactor, e.destination_alpha)
        .set(be::kAlphaBlendFunction, e.alpha_function)
        .set(be::kWriteDisableRed, (e.write_mask & 1u) == 0)
        .set(be::kWriteDisableGreen, (e.write_mask & 2u) == 0)
        .set(be::kWriteDisableBlue, (e.write_mask & 4u) == 0)
        .set(be::kWriteDisableAlpha, (e.write_mask & 8u) == 0)
        .set(be::kPreBlendColorClampEnable, 1)
        .set(be::kPostBlendColorClampEnable, 1)
        .set(be::kColorClampRange, be::kColorClampRangeColorclampRtformat);
    if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  }
  // Independent alpha blend when any target's alpha factors differ from its colour factors.
  bool independent = false;
  for (uint32_t t = 0; t < targets; ++t) {
    const Gen8FrameBlend& e = d.blend[t];
    independent = independent || (e.enable && (e.source != e.source_alpha || e.destination != e.destination_alpha ||
                                               e.color_function != e.alpha_function));
  }
  if (!Gen8Pack(b).set(pkt::blend_state::kIndependentAlphaBlendEnable, independent).ok()) [[unlikely]] return MemStatus::BadArgument;
  Packet<2> bp(pkt::c3dstate_blend_state_pointers::kDw0);
  if (!bp.pack()
           .set(pkt::c3dstate_blend_state_pointers::kBlendStatePointerValid, 1)
           .set_address(pkt::c3dstate_blend_state_pointers::kBlendStatePointer, off)
           .ok()) [[unlikely]]
    return MemStatus::BadArgument;

  // COLOR_CALC_STATE: the blend constant colour (stencil references 0: the device has no stencil).
  uint32_t cc_off = 0;
  ArrayView<uint32_t> cc;
  if (!take_dynamic(4u * pkt::color_calc_state::kLength, 64, &cc_off, &cc)) [[unlikely]] return MemStatus::NoSpace;
  if (!Gen8Pack(cc)
           .set(pkt::color_calc_state::kAlphaTestFormat, pkt::color_calc_state::kAlphaTestFormatAlphatestFloat32)
           .set_float(pkt::color_calc_state::kBlendConstantColorRed, d.blend_constant[0])
           .set_float(pkt::color_calc_state::kBlendConstantColorGreen, d.blend_constant[1])
           .set_float(pkt::color_calc_state::kBlendConstantColorBlue, d.blend_constant[2])
           .set_float(pkt::color_calc_state::kBlendConstantColorAlpha, d.blend_constant[3])
           .ok()) [[unlikely]]
    return MemStatus::BadArgument;
  Packet<2> ccp(pkt::c3dstate_cc_state_pointers::kDw0);
  if (!ccp.pack()
           .set(pkt::c3dstate_cc_state_pointers::kColorCalcStatePointerValid, 1)
           .set_address(pkt::c3dstate_cc_state_pointers::kColorCalcStatePointer, cc_off)
           .ok()) [[unlikely]]
    return MemStatus::BadArgument;
  MemStatus s;
  if ((s = put(w, bp.view())) != MemStatus::Ok || (s = put(w, ccp.view())) != MemStatus::Ok) [[unlikely]] return s;
  return MemStatus::Ok;
}

MemStatus IntelGen8FrameEncoder::emit_vertex_input(IntelMemCommandWriter& w, const Gen8FrameDraw& d) {
  const gpu::ShaderMetadata& vs = *d.vs.metadata;
  const uint32_t elements = vs.target[st::kVertexElements];
  uint32_t sgv = 0;
  const bool has_sgv = target_word(vs, st::kSgvElement, &sgv);
  // The kernel takes exactly the elements it was compiled for; the SGV element (when present) is the last of them and is filled by VF.
  if (elements == 0 || elements > kFrameMaxElements || elements > kMaxVertexElements || d.element_count != elements - (has_sgv ? 1u : 0u) ||
      (has_sgv && sgv != elements - 1u) || d.buffer_count == 0 || d.buffer_count > kFrameMaxVertexBuffers) [[unlikely]]
    return MemStatus::BadArgument;

  MemStatus s = emit_vertex_buffers(w, ArrayView<const Gen8VertexBuffer>(d.buffers, d.buffer_count));
  if (s != MemStatus::Ok) [[unlikely]] return s;
  for (uint32_t i = 0; i < d.buffer_count; ++i) (void)vf_cache_.bind(d.buffers[i].index, d.buffers[i].address);

  // 3DSTATE_VERTEX_ELEMENTS.
  uint32_t ve[1 + 2 * kFrameMaxElements] = {};
  const uint32_t n = 1u + 2u * elements;
  ve[0] = (pkt::c3dstate_vertex_elements::kDw0 & ~0xFFu) | (n - 2u);
  namespace vs_ = pkt::vertex_element_state;
  namespace cc = en::c3d_vertex_component_control;
  ArrayView<uint32_t> view(ve, n);
  for (uint32_t e = 0; e < elements; ++e) {
    Gen8Pack p(view, pkt::c3dstate_vertex_elements::kArray.first_dword * 32u + e * pkt::c3dstate_vertex_elements::kArray.element_bits);
    const pkt::Field controls[4] = {vs_::kComponent0Control, vs_::kComponent1Control, vs_::kComponent2Control, vs_::kComponent3Control};
    if (has_sgv && e == sgv) {
      // The VertexID / InstanceID element: no fetch; VF_SGVS writes its components.
      p.set(vs_::kValid, 1).set(vs_::kVertexBufferIndex, d.buffers[0].index).set(vs_::kSourceElementFormat, fmt::kR32g32b32a32Float);
      for (const pkt::Field& c : controls) p.set(c, cc::kStore0);
    } else {
      const Gen8FrameElement& el = d.elements[e];
      if (el.components == 0 || el.components > 4 || !gen8_vertex_element_offset_ok(el.offset)) [[unlikely]] return MemStatus::BadArgument;
      bool known = false;
      for (uint32_t b = 0; b < d.buffer_count; ++b) known = known || d.buffers[b].index == el.buffer;
      if (!known) [[unlikely]] return MemStatus::BadArgument;
      p.set(vs_::kValid, 1).set(vs_::kVertexBufferIndex, el.buffer).set(vs_::kSourceElementFormat, el.format).set(vs_::kSourceElementOffset, el.offset);
      for (uint32_t c = 0; c < 4; ++c) {
        const uint32_t control = c < el.components ? cc::kStoreSrc : c < 3 ? cc::kStore0 : el.integer ? cc::kStore1Int : cc::kStore1Fp;
        p.set(controls[c], control);
      }
    }
    if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  }
  if ((s = put(w, ArrayView<const uint32_t>(ve, n))) != MemStatus::Ok) [[unlikely]] return s;

  // 3DSTATE_VF_INSTANCING for every element (a per-instance element steps with the instance).
  for (uint32_t e = 0; e < elements; ++e) {
    const bool instanced = !(has_sgv && e == sgv) && d.elements[e].per_instance;
    Packet<3> inst(pkt::c3dstate_vf_instancing::kDw0);
    if (!inst.pack()
             .set(pkt::c3dstate_vf_instancing::kVertexElementIndex, e)
             .set(pkt::c3dstate_vf_instancing::kInstancingEnable, instanced)
             .set(pkt::c3dstate_vf_instancing::kInstanceDataStepRate, instanced ? d.elements[e].step_rate : 0)
             .ok()) [[unlikely]]
      return MemStatus::BadArgument;
    if ((s = put(w, inst.view())) != MemStatus::Ok) [[unlikely]] return s;
  }
  // 3DSTATE_VF_SGVS: the element and component of VertexID / InstanceID.
  uint32_t vid = 0, iid = 0;
  const bool want_vid = has_sgv && target_word(vs, st::kVertexIdComponent, &vid);
  const bool want_iid = has_sgv && target_word(vs, st::kInstanceIdComponent, &iid);
  Packet<2> sgvs(pkt::c3dstate_vf_sgvs::kDw0);
  namespace sg = pkt::c3dstate_vf_sgvs;
  Gen8Pack sp = sgvs.pack();
  if (want_vid) sp.set(sg::kVertexIDEnable, 1).set(sg::kVertexIDElementOffset, sgv).set(sg::kVertexIDComponentNumber, vid);
  if (want_iid) sp.set(sg::kInstanceIDEnable, 1).set(sg::kInstanceIDElementOffset, sgv).set(sg::kInstanceIDComponentNumber, iid);
  if (!sp.ok()) [[unlikely]] return MemStatus::BadArgument;
  Packet<2> vf(pkt::c3dstate_vf::kDw0);   // no primitive restart
  Packet<2> topo(pkt::c3dstate_vf_topology::kDw0);
  if (!topo.pack().set(pkt::c3dstate_vf_topology::kPrimitiveTopologyType, d.topology).ok()) [[unlikely]] return MemStatus::BadArgument;
  if ((s = put(w, sgvs.view())) != MemStatus::Ok || (s = put(w, vf.view())) != MemStatus::Ok || (s = put(w, topo.view())) != MemStatus::Ok)
    [[unlikely]]
    return s;

  if (d.indexed) {
    if ((s = emit_index_buffer(w, d.index_format, setup_.mocs, d.index_address, d.index_bytes)) != MemStatus::Ok) [[unlikely]] return s;
    (void)vf_cache_.bind(Gen8VfCacheTracker::kIndexSlot, d.index_address);
  }
  // 11.5: a slot whose address bits 47:32 changed gets the VF cache invalidated before the draw.
  return vf_cache_.emit_if_needed(w, scratch());
}

MemStatus IntelGen8FrameEncoder::emit_constants(IntelMemCommandWriter& w, uint32_t header, const Gen8FrameKernel& kernel,
                                                ConstByteView constants) {
  const gpu::ShaderMetadata& m = *kernel.metadata;
  const uint32_t regs = m.target[st::kConstantRegisters];
  Packet<11> c(header);
  if (regs) {
    // The block the kernel reads: CONST rows 0 up, two per 32-byte register, zero past what the command buffer pushed.
    uint32_t off = 0;
    ArrayView<uint32_t> dst;
    if (regs > 64 || !take_dynamic(regs * 32u, 32, &off, &dst)) [[unlikely]] return regs > 64 ? MemStatus::BadArgument : MemStatus::NoSpace;
    const uint64_t bytes = constants.size() < dst.size() * 4u ? constants.size() : dst.size() * 4u;
    for (uint64_t i = 0; i < bytes; ++i) {
      const uint32_t shift = static_cast<uint32_t>(i % 4u) * 8u;
      dst[i / 4u] |= uint32_t{constants[i]} << shift;
    }
    // INSTPM (11.2 step 4) makes buffer 0 an absolute graphics address.
    namespace body = pkt::c3dstate_constant_body;
    const uint32_t at = pkt::c3dstate_constant_vs::kConstantBody.bit;
    const uint64_t address = dynamic_base() + off;
    Gen8Pack p(ArrayView<uint32_t>(c.dw, 11), at);
    p.set(body::element0::kReadLength, regs);
    Gen8Pack b(ArrayView<uint32_t>(c.dw, 11), at + body::kArray1.first_dword * 32u);
    b.set_address(body::element1::kBuffer, address);
    if (!p.ok() || !b.ok()) [[unlikely]] return MemStatus::BadArgument;
  }
  return put(w, c.view());
}

MemStatus IntelGen8FrameEncoder::emit_surface_state(const Gen8FrameSurface& s, bool render_target, uint32_t* offset) {
  ArrayView<uint32_t> d;
  if (!take_surface(64, 64, offset, &d)) [[unlikely]] return MemStatus::NoSpace;
  if (s.width == 0 || s.height == 0 || s.width > 16384 || s.height > 16384 || s.pitch == 0 || s.levels == 0 || s.levels > 15 ||
      (render_target && s.levels != 1)) [[unlikely]]
    return MemStatus::BadArgument;
  namespace rs = pkt::render_surface_state;
  namespace scs = en::shader_channel_select;
  Gen8Pack p(d);
  p.set(rs::kSurfaceType, rs::kSurfaceTypeSurftype2d)
      .set(rs::kSurfaceFormat, s.format)
      .set(rs::kTileMode, s.tile_mode)
      .set(rs::kSurfaceHorizontalAlignment, rs::kSurfaceHorizontalAlignmentHalign4)
      .set(rs::kSurfaceVerticalAlignment, rs::kSurfaceVerticalAlignmentValign4)
      .set(rs::kSurfaceQPitch, s.qpitch / 4u)
      .set(rs::kMocs, s.mocs ? s.mocs : setup_.mocs)
      .set(rs::kWidth, s.width - 1u)
      .set(rs::kHeight, s.height - 1u)
      .set(rs::kSurfacePitch, s.pitch - 1u)
      .set(rs::kDepth, 0)
      .set(rs::kMipCountLod, render_target ? 0u : s.levels - 1u)
      .set(rs::kShaderChannelSelectRed, scs::kRed)
      .set(rs::kShaderChannelSelectGreen, scs::kGreen)
      .set(rs::kShaderChannelSelectBlue, scs::kBlue)
      .set(rs::kShaderChannelSelectAlpha, scs::kAlpha)
      .set_address(rs::kSurfaceBaseAddress, s.address);
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  return MemStatus::Ok;
}

MemStatus IntelGen8FrameEncoder::emit_null_surface(uint32_t width, uint32_t height, uint32_t* offset) {
  ArrayView<uint32_t> d;
  if (!take_surface(64, 64, offset, &d)) [[unlikely]] return MemStatus::NoSpace;
  namespace rs = pkt::render_surface_state;
  Gen8Pack p(d);
  p.set(rs::kSurfaceType, rs::kSurfaceTypeSurftypeNull)
      .set(rs::kSurfaceFormat, fmt::kB8g8r8a8Unorm)
      .set(rs::kWidth, width - 1u)
      .set(rs::kHeight, height - 1u)
      .set(rs::kMocs, setup_.mocs);
  return p.ok() ? MemStatus::Ok : MemStatus::BadArgument;
}

MemStatus IntelGen8FrameEncoder::emit_samplers(const Gen8FrameDraw& d, uint32_t* offset) {
  *offset = 0;
  if (d.texture_count == 0) return MemStatus::Ok;
  ArrayView<uint32_t> samplers;
  if (!take_dynamic(16u * d.texture_count, 32, offset, &samplers)) [[unlikely]] return MemStatus::NoSpace;
  namespace ss = pkt::sampler_state;
  namespace bc = pkt::sampler_border_color_state;
  for (uint32_t t = 0; t < d.texture_count; ++t) {
    const Gen8FrameSampler& s = d.textures[t].sampler;
    uint32_t border_off = 0;
    ArrayView<uint32_t> border;
    if (!take_dynamic(16, 64, &border_off, &border)) [[unlikely]] return MemStatus::NoSpace;
    Gen8Pack b(border);
    b.set_float(bc::kBorderColorFloatRed, s.border[0])
        .set_float(bc::kBorderColorFloatGreen, s.border[1])
        .set_float(bc::kBorderColorFloatBlue, s.border[2])
        .set_float(bc::kBorderColorFloatAlpha, s.border[3]);
    if (!b.ok() || !gen8_sampler_mip_filter_ok(false, s.mip_filter)) [[unlikely]] return MemStatus::BadArgument;
    Gen8Pack p(samplers, t * 128u);
    p.set(ss::kMinModeFilter, s.min_filter)
        .set(ss::kMagModeFilter, s.mag_filter)
        .set(ss::kMipModeFilter, s.mip_filter)
        .set(ss::kLodPreClampMode, ss::kLodPreClampModeOgl)
        .set(ss::kTextureBorderColorMode, ss::kTextureBorderColorModeDx10Ogl)
        .set_fixed(ss::kTextureLodBias, s.lod_bias)
        .set_fixed(ss::kMinLod, s.min_lod)
        .set_fixed(ss::kMaxLod, s.max_lod)
        .set_address(ss::kBorderColorPointer, border_off)
        .set(ss::kTcxAddressControlMode, s.address_u)
        .set(ss::kTcyAddressControlMode, s.address_v)
        .set(ss::kTczAddressControlMode, s.address_w);
    // Linear filters round the coordinates of every axis (what the reference drivers program with a linear filter).
    const bool linear_min = s.min_filter != ss::kMinModeFilterNearest, linear_mag = s.mag_filter != ss::kMagModeFilterNearest;
    p.set(ss::kUAddressMinFilterRoundingEnable, linear_min)
        .set(ss::kVAddressMinFilterRoundingEnable, linear_min)
        .set(ss::kRAddressMinFilterRoundingEnable, linear_min)
        .set(ss::kUAddressMagFilterRoundingEnable, linear_mag)
        .set(ss::kVAddressMagFilterRoundingEnable, linear_mag)
        .set(ss::kRAddressMagFilterRoundingEnable, linear_mag);
    if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  }
  return MemStatus::Ok;
}

MemStatus IntelGen8FrameEncoder::emit_vs(IntelMemCommandWriter& w, const Gen8FrameDraw& d) {
  const gpu::ShaderMetadata& m = *d.vs.metadata;
  if (m.stage != gpu::ShaderBackendStage::Vertex || m.target[st::kDispatchSimd] != 8 || (d.vs.offset & 63u) != 0) [[unlikely]]
    return MemStatus::BadArgument;
  MemStatus s = emit_constants(w, pkt::c3dstate_constant_vs::kDw0, d.vs, d.vs_constants);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  uint32_t scratch_field = 0;
  bool scratch_on = false;
  if ((s = scratch_for(m.target[st::kScratchBytes], limits_.max_vs_threads, setup_.vs_scratch_bytes, &scratch_field, &scratch_on)) !=
      MemStatus::Ok) [[unlikely]]
    return s;
  const uint32_t elements = m.target[st::kVertexElements];
  const uint32_t slots = m.target[st::kVueSlots] < 2 ? 2u : m.target[st::kVueSlots];
  const uint32_t output_length = div_up(slots, 2u) - 1u;
  Packet<9> vs(pkt::c3dstate_vs::kDw0);
  namespace v = pkt::c3dstate_vs;
  Gen8Pack p = vs.pack();
  p.set_address(v::kKernelStartPointer, d.vs.offset)
      .set(v::kBindingTableEntryCount, d.texture_count ? kTargetSlots + d.texture_count : 0)
      .set(v::kSamplerCount, div_up(d.texture_count, 4u))
      .set(v::kDispatchGrfStartRegisterForUrbData, m.target[st::kConstantStart])
      .set(v::kVertexUrbEntryReadOffset, 0)
      .set(v::kVertexUrbEntryReadLength, div_up(elements, 2u))
      .set(v::kEnable, 1)
      .set(v::kSimd8DispatchEnable, 1)
      .set(v::kStatisticsEnable, 1)
      .set(v::kMaximumNumberOfThreads, limits_.max_vs_threads - 1u)
      .set(v::kVertexUrbEntryOutputReadOffset, 1)
      .set(v::kVertexUrbEntryOutputLength, output_length ? output_length : 1u);
  if (scratch_on) p.set(v::kPerThreadScratchSpace, scratch_field).set_address(v::kScratchSpaceBasePointer, setup_.vs_scratch);
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  return put(w, vs.view());
}

MemStatus IntelGen8FrameEncoder::emit_fixed_stages(IntelMemCommandWriter& w, const Gen8FrameDraw& d) {
  const gpu::ShaderMetadata& fs = *d.ps.metadata;
  const uint32_t modes = fs.target[st::kBarycentricModes];
  const uint32_t first_vertex = d.provoking_last ? 2u : 0u;
  // CLIP: D3D clip space (z 0 to 1), the viewport XY extents as the clip rectangle, no guard band test.
  Packet<4> clip(pkt::c3dstate_clip::kDw0);
  namespace c = pkt::c3dstate_clip;
  if (!clip.pack()
           .set(c::kStatisticsEnable, 1)
           .set(c::kEarlyCullEnable, 1)
           .set(c::kClipEnable, 1)
           .set(c::kApiMode, c::kApiModeApimodeD3d)
           .set(c::kViewportXyClipTestEnable, 1)
           .set(c::kClipMode, c::kClipModeClipmodeNormal)
           .set(c::kNonPerspectiveBarycentricEnable, (modes & 0x38u) != 0)
           .set(c::kTriangleStripListProvokingVertexSelect, first_vertex)
           .set(c::kTriangleFanProvokingVertexSelect, d.provoking_last ? 2u : 1u)
           .set(c::kLineStripListProvokingVertexSelect, d.provoking_last ? 1u : 0u)
           .set_fixed(c::kMinimumPointWidth, 0.125f)
           .set_fixed(c::kMaximumPointWidth, 255.875f)
           .ok()) [[unlikely]]
    return MemStatus::BadArgument;
  // SF: the viewport transform; widths of one pixel (the CHV field on Cherryview, 16.4).
  Packet<4> sf(pkt::c3dstate_sf::kDw0);
  namespace f = pkt::c3dstate_sf;
  Gen8Pack sp = sf.pack();
  sp.set(f::kViewportTransformEnable, 1)
      .set(f::kStatisticsEnable, 1)
      .set_fixed(f::kPointWidth, 1.0f)
      .set(f::kPointWidthSource, f::kPointWidthSourceState)
      .set(f::kTriangleStripListProvokingVertexSelect, first_vertex)
      .set(f::kTriangleFanProvokingVertexSelect, d.provoking_last ? 2u : 1u)
      .set(f::kLineStripListProvokingVertexSelect, d.provoking_last ? 1u : 0u);
  if (device_.platform == Gen8Platform::Cherryview) sp.set_fixed(f::kChvLineWidth, 1.0f);
  else sp.set_fixed(f::kLineWidth, 1.0f);
  if (!sp.ok()) [[unlikely]] return MemStatus::BadArgument;
  // RASTER: culling, winding, the scissor, the depth clip.
  Packet<5> raster(pkt::c3dstate_raster::kDw0);
  namespace r = pkt::c3dstate_raster;
  if (!raster.pack()
           .set(r::kCullMode, d.cull_mode)
           .set(r::kFrontWinding, d.front_counter_clockwise ? r::kFrontWindingCounterClockwise : r::kFrontWindingClockwise)
           .set(r::kScissorRectangleEnable, 1)
           .set(r::kViewportZClipTestEnable, d.depth_clip)
           .ok()) [[unlikely]]
    return MemStatus::BadArgument;
  MemStatus s;
  if ((s = put(w, clip.view())) != MemStatus::Ok || (s = put(w, sf.view())) != MemStatus::Ok || (s = put(w, raster.view())) != MemStatus::Ok)
    [[unlikely]]
    return s;

  // SBE and SBE_SWIZ: the fragment kernel's setup inputs from the VUE (read offset 1 skips the header and the position slots).
  const uint32_t inputs = fs.target[st::kSetupInputs];
  if (inputs > kFrameMaxSetupInputs) [[unlikely]] return MemStatus::BadArgument;
  uint32_t highest = 2;
  for (uint32_t i = 0; i < inputs; ++i) {
    const uint8_t src = d.setup_source[i];
    if (src != kFrameNoSource && (src < 2 || src > 63)) [[unlikely]] return MemStatus::BadArgument;
    highest = src != kFrameNoSource && src > highest ? src : highest;
  }
  Packet<4> sbe(pkt::c3dstate_sbe::kDw0);
  namespace sb = pkt::c3dstate_sbe;
  if (!sbe.pack()
           .set(sb::kAttributeSwizzleEnable, 1)
           .set(sb::kNumberOfSfOutputAttributes, inputs)
           .set(sb::kVertexUrbEntryReadOffset, 1)
           .set(sb::kVertexUrbEntryReadLength, div_up(highest - 2u + 1u, 2u))
           .set(sb::kForceVertexUrbEntryReadOffset, 1)
           .set(sb::kForceVertexUrbEntryReadLength, 1)
           .set(sb::kConstantInterpolationEnable, d.flat_inputs & ((inputs >= 32 ? 0u : 1u << inputs) - 1u))
           .ok()) [[unlikely]]
    return MemStatus::BadArgument;
  Packet<11> swiz(pkt::c3dstate_sbe_swiz::kDw0);
  namespace sw = pkt::c3dstate_sbe_swiz;
  namespace ad = pkt::sf_output_attribute_detail;
  for (uint32_t i = 0; i < inputs; ++i) {
    Gen8Pack p(ArrayView<uint32_t>(swiz.dw, 11), sw::kArray0.first_dword * 32u + i * sw::kArray0.element_bits);
    const uint8_t src = d.setup_source[i];
    if (src == kFrameNoSource) {
      p.set(ad::kConstantSource, ad::kConstantSourceConst0000)
          .set(ad::kComponentOverrideX, 1)
          .set(ad::kComponentOverrideY, 1)
          .set(ad::kComponentOverrideZ, 1)
          .set(ad::kComponentOverrideW, 1);
    } else {
      p.set(ad::kSourceAttribute, src - 2u).set(ad::kSwizzleSelect, ad::kSwizzleSelectInputattr);
    }
    if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  }
  // WM: statistics, the barycentric modes the kernel's payload carries, depth/stencil tests where the pipeline puts them.
  Packet<2> wm(pkt::c3dstate_wm::kDw0);
  namespace m = pkt::c3dstate_wm;
  if (!wm.pack()
           .set(m::kStatisticsEnable, 1)
           .set(m::kBarycentricInterpolationMode, modes)
           .set(m::kEarlyDepthStencilControl, m::kEarlyDepthStencilControlEdscNormal)
           .ok()) [[unlikely]]
    return MemStatus::BadArgument;
  Packet<3> dsw(pkt::c3dstate_wm_depth_stencil::kDw0);
  namespace z = pkt::c3dstate_wm_depth_stencil;
  if (!dsw.pack()
           .set(z::kDepthTestEnable, d.depth_test)
           .set(z::kDepthBufferWriteEnable, d.depth_write)
           .set(z::kDepthTestFunction, d.depth_function)
           .ok()) [[unlikely]]
    return MemStatus::BadArgument;
  if ((s = put(w, sbe.view())) != MemStatus::Ok || (s = put(w, swiz.view())) != MemStatus::Ok || (s = put(w, wm.view())) != MemStatus::Ok ||
      (s = put(w, dsw.view())) != MemStatus::Ok) [[unlikely]]
    return s;
  return MemStatus::Ok;
}

MemStatus IntelGen8FrameEncoder::emit_ps(IntelMemCommandWriter& w, const Gen8FramePass& pass, const Gen8FrameDraw& d) {
  const gpu::ShaderMetadata& m = *d.ps.metadata;
  const uint32_t simd = m.target[st::kDispatchSimd];
  if (m.stage != gpu::ShaderBackendStage::Fragment || (simd != 8 && simd != 16 && simd != 32) || (d.ps.offset & 63u) != 0) [[unlikely]]
    return MemStatus::BadArgument;
  // Every render target the kernel writes must be bound.
  const uint32_t rt_mask = m.target[st::kRenderTargetMask];
  if ((rt_mask >> pass.color_count) != 0) [[unlikely]] return MemStatus::BadArgument;
  MemStatus s = emit_constants(w, pkt::c3dstate_constant_ps::kDw0, d.ps, d.ps_constants);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  uint32_t scratch_field = 0;
  bool scratch_on = false;
  if ((s = scratch_for(m.target[st::kScratchBytes], limits_.max_ps_threads, setup_.ps_scratch_bytes, &scratch_field, &scratch_on)) !=
      MemStatus::Ok) [[unlikely]]
    return s;
  const uint32_t entries = kTargetSlots + d.texture_count;
  Packet<12> ps(pkt::c3dstate_ps::kDw0);
  namespace p = pkt::c3dstate_ps;
  Gen8Pack pp = ps.pack();
  pp.set_address(p::kKernelStartPointer0, d.ps.offset)
      .set(p::kBindingTableEntryCount, entries)
      .set(p::kSamplerCount, div_up(d.texture_count, 4u))
      .set(p::kVectorMaskEnable, 1)
      .set(p::k8PixelDispatchEnable, simd == 8)
      .set(p::k16PixelDispatchEnable, simd == 16)
      .set(p::k32PixelDispatchEnable, simd == 32)
      .set(p::kPushConstantEnable, m.target[st::kConstantRegisters] != 0)
      .set(p::kMaximumNumberOfThreadsPerPsd, limits_.max_threads_per_psd - 2u)
      .set(p::kDispatchGrfStartRegisterForConstantSetupData0, m.target[st::kConstantStart]);
  if (scratch_on) pp.set(p::kPerThreadScratchSpace, scratch_field).set_address(p::kScratchSpaceBasePointer, setup_.ps_scratch);
  if (!pp.ok()) [[unlikely]] return MemStatus::BadArgument;
  Packet<2> extra(pkt::c3dstate_ps_extra::kDw0);
  namespace x = pkt::c3dstate_ps_extra;
  if (!extra.pack()
           .set(x::kPixelShaderValid, 1)
           .set(x::kAttributeEnable, m.target[st::kSetupInputs] != 0)
           .set(x::kPixelShaderKillsPixel, m.target[st::kKills] != 0)
           .set(x::kPixelShaderComputedDepthMode, m.target[st::kComputedDepth] ? x::kPixelShaderComputedDepthModePscdepthOn
                                                                                : x::kPixelShaderComputedDepthModePscdepthOff)
           .set(x::kPixelShaderUsesSourceDepth, m.target[st::kSourceDepth] != 0)
           .set(x::kPixelShaderUsesSourceW, m.target[st::kSourceW] != 0)
           .ok()) [[unlikely]]
    return MemStatus::BadArgument;
  // PS_BLEND: the facts of render target 0 the windower needs.
  const Gen8FrameBlend& b = d.blend[0];
  bool writeable = false;
  for (uint32_t t = 0; t < pass.color_count; ++t) writeable = writeable || (((rt_mask >> t) & 1u) && d.blend[t].write_mask != 0);
  Packet<2> pb(pkt::c3dstate_ps_blend::kDw0);
  namespace q = pkt::c3dstate_ps_blend;
  if (!pb.pack()
           .set(q::kHasWriteableRt, writeable)
           .set(q::kColorBufferBlendEnable, b.enable)
           .set(q::kSourceBlendFactor, b.source)
           .set(q::kDestinationBlendFactor, b.destination)
           .set(q::kSourceAlphaBlendFactor, b.source_alpha)
           .set(q::kDestinationAlphaBlendFactor, b.destination_alpha)
           .set(q::kIndependentAlphaBlendEnable, b.enable && (b.source != b.source_alpha || b.destination != b.destination_alpha))
           .ok()) [[unlikely]]
    return MemStatus::BadArgument;
  if ((s = put(w, ps.view())) != MemStatus::Ok || (s = put(w, extra.view())) != MemStatus::Ok || (s = put(w, pb.view())) != MemStatus::Ok)
    [[unlikely]]
    return s;
  return MemStatus::Ok;
}

MemStatus IntelGen8FrameEncoder::encode_draw(IntelMemCommandWriter& w, const Gen8FramePass& pass, const Gen8FrameDraw& d) {
  if (!d.vs.metadata || !d.ps.metadata || d.texture_count > kFrameMaxTextures || d.vertex_count == 0 || d.instance_count == 0) [[unlikely]]
    return MemStatus::BadArgument;
  // Textures the kernels sample must be bound, at the binding table entries the back end uses.
  const uint32_t sampled = d.vs.metadata->samplers_used | d.ps.metadata->samplers_used;
  if ((sampled >> d.texture_count) != 0 || d.ps.metadata->target[st::kTextureBindingBase] != kTargetSlots ||
      (d.texture_count && d.vs.metadata->target[st::kTextureBindingBase] != kTargetSlots)) [[unlikely]]
    return MemStatus::BadArgument;

  MemStatus s = emit_viewport_state(w, pass, d);
  if (s == MemStatus::Ok) s = emit_blend_state(w, pass, d);
  if (s == MemStatus::Ok) s = emit_vertex_input(w, d);
  if (s != MemStatus::Ok) [[unlikely]] return s;

  // The binding table: the render targets (null surfaces where none is bound), then the textures; one table for both stages.
  uint32_t surfaces[kTargetSlots + kFrameMaxTextures] = {};
  for (uint32_t t = 0; t < kTargetSlots; ++t) {
    s = t < pass.color_count ? emit_surface_state(pass.color[t], true, &surfaces[t]) : emit_null_surface(pass.width, pass.height, &surfaces[t]);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  for (uint32_t t = 0; t < d.texture_count; ++t)
    if ((s = emit_surface_state(d.textures[t].surface, false, &surfaces[kTargetSlots + t])) != MemStatus::Ok) [[unlikely]] return s;
  const uint32_t entries = kTargetSlots + d.texture_count;
  uint32_t table = 0;
  ArrayView<uint32_t> bt;
  if (!take_surface(4u * entries, 32, &table, &bt)) [[unlikely]] return MemStatus::NoSpace;
  for (uint32_t e = 0; e < entries; ++e)
    if (!Gen8Pack(bt, e * 32u).set_address(pkt::binding_table_state::kSurfaceStatePointer, surfaces[e]).ok()) [[unlikely]]
      return MemStatus::BadArgument;
  uint32_t samplers = 0;
  if ((s = emit_samplers(d, &samplers)) != MemStatus::Ok) [[unlikely]] return s;

  Packet<2> vs_bt(pkt::c3dstate_binding_table_pointers_vs::kDw0), ps_bt(pkt::c3dstate_binding_table_pointers_ps::kDw0);
  Packet<2> vs_ss(pkt::c3dstate_sampler_state_pointers_vs::kDw0), ps_ss(pkt::c3dstate_sampler_state_pointers_ps::kDw0);
  if (!vs_bt.pack().set_address(pkt::c3dstate_binding_table_pointers_vs::kPointerToVsBindingTable, table).ok() ||
      !ps_bt.pack().set_address(pkt::c3dstate_binding_table_pointers_ps::kPointerToPsBindingTable, table).ok() ||
      !vs_ss.pack().set_address(pkt::c3dstate_sampler_state_pointers_vs::kPointerToVsSamplerState, samplers).ok() ||
      !ps_ss.pack().set_address(pkt::c3dstate_sampler_state_pointers_ps::kPointerToPsSamplerState, samplers).ok()) [[unlikely]]
    return MemStatus::NoSpace;   // the table lies beyond the 64 KiB the pointers reach: the surface heap is full

  s = emit_vs(w, d);
  if (s == MemStatus::Ok) s = put(w, vs_bt.view());
  if (s == MemStatus::Ok) s = put(w, vs_ss.view());
  if (s == MemStatus::Ok) s = emit_fixed_stages(w, d);
  if (s == MemStatus::Ok) s = emit_ps(w, pass, d);
  if (s == MemStatus::Ok) s = put(w, ps_bt.view());
  if (s == MemStatus::Ok) s = put(w, ps_ss.view());
  if (s != MemStatus::Ok) [[unlikely]] return s;

  // 16.3: the PMA fix bits follow the draw's state (no HiZ buffer is ever bound here, so they stay clear).
  Gen8PmaState pma;
  pma.depth_buffer = pass.has_depth;
  pma.hiz = false;
  pma.depth_test = d.depth_test;
  pma.depth_write = d.depth_write;
  pma.ps_valid = true;
  pma.ps_computes_depth = d.ps.metadata->target[st::kComputedDepth] != 0;
  pma.ps_kills = d.ps.metadata->target[st::kKills] != 0;
  if ((s = pma_.update(w, gen8_pma_fix_wanted(pma))) != MemStatus::Ok) [[unlikely]] return s;

  Gen8Draw prim;
  prim.topology = 0;   // from 3DSTATE_VF_TOPOLOGY
  prim.indexed = d.indexed;
  prim.vertex_count = d.vertex_count;
  prim.start_vertex = d.first;
  prim.instance_count = d.instance_count;
  prim.start_instance = d.first_instance;
  prim.base_vertex = d.base_vertex;
  return emit_primitive(w, prim);
}

}  // namespace hardware::intel_gen8
