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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7RectDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Layouts.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

namespace L = layout::gen7;
namespace H = layout::gen75;
namespace vs = L::gfx3dstate_vs;
namespace hs = L::gfx3dstate_hs;
namespace te = L::gfx3dstate_te;
namespace ds = L::gfx3dstate_ds;
namespace gs = L::gfx3dstate_gs;
namespace so = L::gfx3dstate_streamout;
namespace clip = L::gfx3dstate_clip;
namespace sf = L::gfx3dstate_sf;
namespace sbe = L::gfx3dstate_sbe;
namespace wm = L::gfx3dstate_wm;
namespace ps = L::gfx3dstate_ps;
namespace cps = L::gfx3dstate_constant_ps;
namespace body = L::gfx3dstate_constant_body;
namespace btp = L::gfx3dstate_binding_table_pointers_ps;
namespace ms = L::gfx3dstate_multisample;
namespace smask = L::gfx3dstate_sample_mask;
namespace dsp = L::gfx3dstate_depth_stencil_state_pointers;
namespace ccp = L::gfx3dstate_cc_state_pointers;
namespace bsp = L::gfx3dstate_blend_state_pointers;
namespace rect = L::gfx3dstate_drawing_rectangle;
namespace vb = L::gfx3dstate_vertex_buffers;
namespace vbs = L::vertex_buffer_state;
namespace ve = L::gfx3dstate_vertex_elements;
namespace ves = L::vertex_element_state;
namespace prim = L::gfx3dprimitive;
namespace topo = L::gfx3d_prim_topo_type;
namespace comp = L::gfx3d_vertex_component_control;

// The commands the draw writes have the same length and header on both generations, and the fields the draw sets the same place,
// except the PS thread count and Haswell's PS sample mask (chosen at run time).
static_assert(vs::kDwords == 6 && H::gfx3dstate_vs::kDwords == 6 && hs::kDwords == 7 && te::kDwords == 4 && ds::kDwords == 6);
static_assert(gs::kDwords == 7 && H::gfx3dstate_gs::kDwords == 7 && so::kDwords == 3 && clip::kDwords == 4 && sf::kDwords == 7);
static_assert(sbe::kDwords == 14 && wm::kDwords == 3 && ps::kDwords == 8 && H::gfx3dstate_ps::kDwords == 8 && cps::kDwords == 7);
static_assert(ms::kDwords == 4 && smask::kDwords == 2 && rect::kDwords == 4 && prim::kDwords == 7 && vbs::kDwords == 4 && ves::kDwords == 2);
static_assert(H::gfx3dstate_sf::kDepthBufferSurfaceFormat.mask() == sf::kDepthBufferSurfaceFormat.mask() &&
              H::gfx3dstate_sf::kCullMode.mask() == sf::kCullMode.mask() &&
              H::gfx3dstate_sf::kMultisampleRasterizationMode.mask() == sf::kMultisampleRasterizationMode.mask());
static_assert(H::gfx3dstate_wm::kThreadDispatchEnable.mask() == wm::kThreadDispatchEnable.mask() &&
              H::gfx3dstate_wm::kMultisampleRasterizationMode.mask() == wm::kMultisampleRasterizationMode.mask() &&
              H::gfx3dstate_wm::kDepthBufferClear.mask() == kWmDepthBufferClear &&
              H::gfx3dstate_wm::kDepthBufferResolveEnable.mask() == kWmDepthBufferResolve &&
              H::gfx3dstate_wm::kHierarchicalDepthBufferResolveEnable.mask() == kWmHizResolve);
static_assert(wm::kDepthBufferClear.mask() == kWmDepthBufferClear && wm::kDepthBufferResolveEnable.mask() == kWmDepthBufferResolve &&
              wm::kHierarchicalDepthBufferResolveEnable.mask() == kWmHizResolve);
static_assert(ps::kRenderTargetFastClearEnable.mask() == kPsFastClear && ps::kRenderTargetResolveEnable.mask() == kPsResolve &&
              H::gfx3dstate_ps::kRenderTargetFastClearEnable.mask() == kPsFastClear &&
              H::gfx3dstate_ps::kRenderTargetResolveEnable.mask() == kPsResolve);
static_assert(H::gfx3dstate_ps::kKernelStartPointer0.mask() == ps::kKernelStartPointer0.mask() &&
              H::gfx3dstate_ps::kF16PixelDispatchEnable.mask() == ps::kF16PixelDispatchEnable.mask() &&
              H::gfx3dstate_ps::kBindingTableEntryCount.mask() == ps::kBindingTableEntryCount.mask() &&
              H::gfx3dstate_ps::kPushConstantEnable.mask() == ps::kPushConstantEnable.mask() &&
              H::gfx3dstate_ps::kDispatchGrfStartRegisterForConstantSetupData0.mask() ==
                  ps::kDispatchGrfStartRegisterForConstantSetupData0.mask());
static_assert(H::gfx3dstate_clip::kPerspectiveDivideDisable.mask() == clip::kPerspectiveDivideDisable.mask());
static_assert(body::kGroup0.first_dword == 0 && body::kGroup0.count == 4 && body::kGroup0.element_bits == 16 &&
              body::kGroup1.first_dword == 2 && body::kGroup1.count == 4 && body::kGroup1.element_bits == 32);
static_assert(topo::kRectlist == 15 && comp::kStore0 == 2 && comp::kStoreSrc == 1 && comp::kStore1Fp == 3);

constexpr uint16_t kFormatR32G32B32A32Float = 0, kFormatR32G32B32Float = 64;
constexpr uint32_t kMaxRect = 16384;

constexpr uint32_t dw0(uint32_t header, uint32_t dwords, uint32_t bias) { return header | (dwords - bias); }

[[nodiscard]] bool put(intel_mem::IntelMemCommandWriter& w, ArrayView<const uint32_t> dwords) { return w.emit(dwords); }

// A command whose every field is 0 (a disabled stage).
[[nodiscard]] bool disabled(intel_mem::IntelMemCommandWriter& w, uint32_t header, uint32_t dwords, uint32_t bias) {
  if (!w.emit(dw0(header, dwords, bias))) [[unlikely]] return false;
  for (uint32_t i = 1; i < dwords; ++i)
    if (!w.emit(0)) [[unlikely]] return false;
  return true;
}

uint32_t log2_samples(uint32_t samples) { return samples == 8 ? 3 : samples == 4 ? 2 : 0; }

}  // namespace

uint32_t rect_vertex_allocation(const Gen7Variant& variant) {
  const uint32_t bytes = kRectVertexDwords * 4 + (variant.ivb() ? 2u : 0u);
  return (bytes + 3u) & ~3u;
}

uint32_t float_bits_of(uint32_t value) {
  if (value == 0) return 0;
  const uint32_t top = 31u - static_cast<uint32_t>(__builtin_clz(value));   // value != 0
  // Mantissa: the bits below the leading one, aligned to 23 bits (dropped bits truncate).
  const uint32_t mantissa = top <= 23 ? (value << (23 - top)) & 0x7fffffu : (value >> (top - 23)) & 0x7fffffu;
  return ((127u + top) << 23) | mantissa;
}

void rect_vertices(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t z_bits, uint32_t (&out)[kRectVertexDwords]) {
  const uint32_t fx0 = float_bits_of(x0), fy0 = float_bits_of(y0), fx1 = float_bits_of(x1), fy1 = float_bits_of(y1);
  const uint32_t v[kRectVertexDwords] = {fx1, fy1, z_bits, fx0, fy1, z_bits, fx0, fy0, z_bits};
  for (uint32_t i = 0; i < kRectVertexDwords; ++i) out[i] = v[i];
}

MemStatus encode_constants(const Gen7Variant& variant, ArrayView<const ConstantRange> ranges, uint8_t mocs, uint32_t (&out)[6]) {
  for (uint32_t& d : out) d = 0;
  if (ranges.size() > kConstantSlots || !body::kMocs.fits(mocs)) [[unlikely]] return MemStatus::BadArgument;
  uint32_t total = 0;
  for (const ConstantRange& r : ranges) {
    if (r.length == 0 || r.length > kMaxConstantUnits || (r.address & 31u) != 0) [[unlikely]] return MemStatus::BadArgument;
    total += r.length;
  }
  if (total > kMaxConstantUnits) [[unlikely]] return MemStatus::BadArgument;
  // Ivy Bridge and Bay Trail: slots from 0. Haswell: the highest slots first (a gap at slot 3 before a used slot 0 would need a flush).
  const uint32_t first = variant.hsw() ? kConstantSlots - static_cast<uint32_t>(ranges.size()) : 0;
  uint32_t slot = first;
  for (const ConstantRange& r : ranges) {
    out[slot / 2] |= (r.length & 0xffffu) << (16u * (slot % 2));
    out[2 + slot] |= body::kBuffer.place(r.address >> 5);
    ++slot;
  }
  out[2] |= body::kMocs.place(mocs);
  return MemStatus::Ok;
}

MemStatus emit_rect_draw(intel_mem::IntelMemCommandWriter& writer, IntelGen7PipeControl& pipe_control, const Gen7Variant& variant,
                         const ScratchTarget& scratch, const RectDraw& d) {
  const bool hsw = variant.hsw();
  const bool kernel = d.ps_kernel != 0;
  const uint32_t wm_ops = d.wm_bits & (kWmDepthBufferClear | kWmDepthBufferResolve | kWmHizResolve);
  const uint32_t ps_ops = d.ps_bits & (kPsFastClear | kPsResolve);
  if (d.x0 >= d.x1 || d.y0 >= d.y1 || d.x1 > kMaxRect || d.y1 > kMaxRect) [[unlikely]] return MemStatus::BadArgument;
  if (d.samples != 1 && d.samples != 4 && d.samples != 8) [[unlikely]] return MemStatus::BadArgument;
  if (wm_ops != d.wm_bits || ps_ops != d.ps_bits || __builtin_popcount(wm_ops) > 1 || __builtin_popcount(ps_ops) > 1) [[unlikely]]
    return MemStatus::BadArgument;
  if ((wm_ops != 0 && (kernel || ps_ops != 0)) || (ps_ops != 0 && !kernel)) [[unlikely]] return MemStatus::BadArgument;
  if (((d.depth_stencil_state | d.color_calc_state | d.blend_state | d.ps_kernel) & 63u) != 0 || (d.vertex_address & 3u) != 0 ||
      (d.ps_binding_table & 31u) != 0) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  if (!vbs::kMocs.fits(d.vertex_mocs) || !ps::kBindingTableEntryCount.fits(d.ps_binding_entries) ||
      !ps::kDispatchGrfStartRegisterForConstantSetupData0.fits(d.ps_grf_start) || !btp::kPointerToPsBindingTable.fits(d.ps_binding_table >> 5))
      [[unlikely]] {
    return MemStatus::BadArgument;
  }
  if (d.vertex_address > UINT32_MAX - kRectVertexDwords * 4) [[unlikely]] return MemStatus::BadArgument;
  uint32_t constants[6] = {};
  const bool push = d.ps_constants.length != 0;
  if (push) {
    if (!kernel) [[unlikely]] return MemStatus::BadArgument;
    const MemStatus c = encode_constants(variant, ArrayView<const ConstantRange>(&d.ps_constants, 1), d.constant_mocs, constants);
    if (c != MemStatus::Ok) [[unlikely]] return c;
  }
  uint32_t positions_low = 0, positions_high = 0;
  if (sample_position_words(d.samples, &positions_low, &positions_high) != MemStatus::Ok) [[unlikely]] return MemStatus::BadArgument;

  uint32_t staging[kRectDrawMaxDwords];
  intel_mem::IntelMemCommandWriter w{ArrayView<uint32_t>(staging)};
  IntelGen7PipeControl counter = pipe_control;

  // The Ivy Bridge GT2 rule: a CS stall before 3DSTATE_GS when its enable bit changes (the draw turns the GS off).
  if (variant.ivb() && variant.tier == 2 && d.gs_was_enabled) {
    const MemStatus s = counter.emit(w, PipeControlRequest{pc::kCsStall});
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  {
    const MemStatus s = emit_vs_state_workaround(w, counter, variant, scratch);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  bool ok = disabled(w, vs::kHeader, vs::kDwords, vs::kBias) && disabled(w, hs::kHeader, hs::kDwords, hs::kBias) &&
            disabled(w, te::kHeader, te::kDwords, te::kBias) && disabled(w, ds::kHeader, ds::kDwords, ds::kBias) &&
            disabled(w, gs::kHeader, gs::kDwords, gs::kBias) && disabled(w, so::kHeader, so::kDwords, so::kBias);

  const uint32_t msaa_mode = d.samples > 1 ? wm::kMultisampleRasterizationMode_MsrastmodeOnPattern
                                           : wm::kMultisampleRasterizationMode_MsrastmodeOffPixel;
  // Clipper off, with its perspective divide off.
  const uint32_t clip_cmd[clip::kDwords] = {dw0(clip::kHeader, clip::kDwords, clip::kBias), 0, clip::kPerspectiveDivideDisable.place(1), 0};
  // SF: no viewport transform, solid fill both faces, no culling, the depth format.
  const uint32_t sf_cmd[sf::kDwords] = {
      dw0(sf::kHeader, sf::kDwords, sf::kBias),
      sf::kViewportTransformEnable.place(0) | sf::kFrontfaceFillMode.place(0) | sf::kBackfaceFillMode.place(0) |
          sf::kDepthBufferSurfaceFormat.place(static_cast<uint32_t>(d.sf_depth_format)),
      sf::kCullMode.place(sf::kCullMode_None) | sf::kMultisampleRasterizationMode.place(msaa_mode),
      0, 0, 0, 0};
  // SBE: no attributes; the entry read starts after the header and position.
  uint32_t sbe_cmd[sbe::kDwords] = {};
  sbe_cmd[0] = dw0(sbe::kHeader, sbe::kDwords, sbe::kBias);
  sbe_cmd[1] = sbe::kVertexUrbEntryReadOffset.place(1) | sbe::kVertexUrbEntryReadLength.place(1) | sbe::kNumberOfSfOutputAttributes.place(0);
  const uint32_t wm_cmd[wm::kDwords] = {
      dw0(wm::kHeader, wm::kDwords, wm::kBias),
      wm_ops | wm::kThreadDispatchEnable.place(kernel ? 1 : 0) | wm::kMultisampleRasterizationMode.place(msaa_mode) |
          wm::kEarlyDepthStencilControl.place(wm::kEarlyDepthStencilControl_EdscNormal),
      wm::kMultisampleDispatchMode.place(wm::kMultisampleDispatchMode_MsdispmodePerpixel)};

  const doc::Resources& res = resources(variant);
  const uint32_t max_threads = res.max_ps_threads > 0 ? res.max_ps_threads - 1u : 0u;
  const layout::Field threads_field = hsw ? H::gfx3dstate_ps::kMaximumNumberOfThreads : ps::kMaximumNumberOfThreads;
  if (!threads_field.fits(max_threads)) [[unlikely]] return MemStatus::Invalid;
  uint32_t ps_dw4 = ps_ops | ps::kF16PixelDispatchEnable.place(1) | threads_field.place(max_threads) |
                    ps::kPushConstantEnable.place(push ? 1 : 0);
  if (hsw) ps_dw4 |= H::gfx3dstate_ps::kSampleMask.place(1);
  const uint32_t ps_cmd[ps::kDwords] = {
      dw0(ps::kHeader, ps::kDwords, ps::kBias),
      ps::kKernelStartPointer0.place(d.ps_kernel >> 6),
      ps::kBindingTableEntryCount.place(kernel ? d.ps_binding_entries : 0),
      0,
      ps_dw4,
      ps::kDispatchGrfStartRegisterForConstantSetupData0.place(kernel ? d.ps_grf_start : 0),
      0, 0};
  ok = ok && put(w, ArrayView<const uint32_t>(clip_cmd)) && put(w, ArrayView<const uint32_t>(sf_cmd)) &&
       put(w, ArrayView<const uint32_t>(sbe_cmd)) && put(w, ArrayView<const uint32_t>(wm_cmd)) && put(w, ArrayView<const uint32_t>(ps_cmd));
  if (push) {
    ok = ok && w.emit(dw0(cps::kHeader, cps::kDwords, cps::kBias)) && put(w, ArrayView<const uint32_t>(constants));
  }
  if (kernel) ok = ok && w.emit(dw0(btp::kHeader, btp::kDwords, btp::kBias)) && w.emit(btp::kPointerToPsBindingTable.place(d.ps_binding_table >> 5));

  const uint32_t ms_cmd[ms::kDwords] = {dw0(ms::kHeader, ms::kDwords, ms::kBias),
                                        ms::kNumberOfMultisamples.place(log2_samples(d.samples)), positions_low, positions_high};
  const uint32_t mask_cmd[smask::kDwords] = {dw0(smask::kHeader, smask::kDwords, smask::kBias),
                                             smask::kSampleMask.place((1u << d.samples) - 1u)};
  const uint32_t pointers[] = {
      dw0(dsp::kHeader, dsp::kDwords, dsp::kBias), dsp::kPointerToDepthStencilState.place(d.depth_stencil_state >> 6) | dsp::kMustBeOne.place(1),
      dw0(ccp::kHeader, ccp::kDwords, ccp::kBias), ccp::kColorCalcStatePointer.place(d.color_calc_state >> 6) | ccp::kMustBeOne.place(1),
      dw0(bsp::kHeader, bsp::kDwords, bsp::kBias), bsp::kBlendStatePointer.place(d.blend_state >> 6) | bsp::kMustBeOne.place(1)};
  const uint32_t rect_cmd[rect::kDwords] = {
      dw0(rect::kHeader, rect::kDwords, rect::kBias), 0,
      rect::kClippedDrawingRectangleXMax.place(d.x1 - 1) | rect::kClippedDrawingRectangleYMax.place(d.y1 - 1), 0};
  // One vertex buffer (the end address is inclusive) and two elements: the URB entry header, then the position with w = 1.0.
  const uint32_t vb_cmd[] = {
      dw0(vb::kHeader, 1 + vbs::kDwords, vb::kBias),
      vbs::kVertexBufferIndex.place(0) | vbs::kMocs.place(d.vertex_mocs) | vbs::kAddressModifyEnable.place(1) |
          vbs::kBufferPitch.place(kRectVertexPitch),
      d.vertex_address, d.vertex_address + kRectVertexDwords * 4 - 1, 0};
  const uint32_t ve_cmd[] = {
      dw0(ve::kHeader, 1 + 2 * ves::kDwords, ve::kBias),
      ves::kVertexBufferIndex.place(0) | ves::kValid.place(1) | ves::kSourceElementFormat.place(kFormatR32G32B32A32Float),
      ves::kComponent0Control.place(comp::kStore0) | ves::kComponent1Control.place(comp::kStore0) |
          ves::kComponent2Control.place(comp::kStore0) | ves::kComponent3Control.place(comp::kStore0),
      ves::kVertexBufferIndex.place(0) | ves::kValid.place(1) | ves::kSourceElementFormat.place(kFormatR32G32B32Float),
      ves::kComponent0Control.place(comp::kStoreSrc) | ves::kComponent1Control.place(comp::kStoreSrc) |
          ves::kComponent2Control.place(comp::kStoreSrc) | ves::kComponent3Control.place(comp::kStore1Fp)};
  const uint32_t prim_cmd[prim::kDwords] = {dw0(prim::kHeader, prim::kDwords, prim::kBias),
                                            prim::kPrimitiveTopologyType.place(topo::kRectlist), 3, 0, 1, 0, 0};
  ok = ok && put(w, ArrayView<const uint32_t>(ms_cmd)) && put(w, ArrayView<const uint32_t>(mask_cmd)) &&
       put(w, ArrayView<const uint32_t>(pointers)) && put(w, ArrayView<const uint32_t>(rect_cmd)) &&
       put(w, ArrayView<const uint32_t>(vb_cmd)) && put(w, ArrayView<const uint32_t>(ve_cmd)) && put(w, ArrayView<const uint32_t>(prim_cmd));
  if (!ok || !writer.room(w.count())) [[unlikely]] return MemStatus::NoSpace;
  if (!writer.emit(ArrayView<const uint32_t>(w.written()))) [[unlikely]] return MemStatus::NoSpace;
  pipe_control = counter;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen7
