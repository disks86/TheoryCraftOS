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

// The DX (VGPU10) pipeline state of VmwSvgaDxState (Svga.md 11.3) against the device model: the encodings, the COTable entries each object takes,
// the binding checks, the device limits, failures (submission, memory, an unbound context) and several threads on one context.
#include <atomic>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <thread>
#include <vector>
#include "FakeVmwSvgaRig.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaContexts.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaDxState.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaShaders.hpp"

using namespace hardware;
using namespace hardware::vmw_svga;
using namespace vmwsvgatest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

DeviceConfig sm_config(ShaderModel model, bool provoking = false, bool logic = false) {
  DeviceConfig c = svga3_gb_config();
  c.capabilities2 = reg::kCap2GrowOtable | reg::kCap2Dx2 | reg::kCap2Dx3;
  if (model >= ShaderModel::Sm41) c.devcaps[reg::kDevcapSm41] = 1;
  if (model >= ShaderModel::Sm50) c.devcaps[reg::kDevcapSm5] = 1;
  c.devcaps[reg::kDevcapDxProvokingVertex] = provoking ? 1 : 0;
  c.devcaps[reg::kDevcapLogicBlendops] = logic ? 1 : 0;
  return c;
}

// The command buffers as the DX sink, or a sink that refuses every buffer (a submission that fails at once).
struct SwitchedDxSink final : IVmwSvgaDxSink {
  explicit SwitchedDxSink(VmwSvgaCommandBuffers& cbs) : real(cbs) {}
  bool submit_dx(uint32_t cid, ConstByteView commands) override { return !refuse && real.submit_dx(cid, commands); }
  VmwSvgaCbDxSink real;
  std::atomic<bool> refuse{false};
};

struct RigDx : CbRig {
  explicit RigDx(const DeviceConfig& c = sm_config(ShaderModel::Sm50), uint64_t arena_bytes = 64ull << 20)
      : CbRig(c, arena_bytes), mobs(arena, cbs, fences), dx(cbs), contexts(arena, cbs, fences, &mobs, &dx), switched(cbs), state(&switched, contexts) {}
  ~RigDx() {
    state.forget_all();
    contexts.forget_all();
    mobs.release_all();
  }
  bool up() {
    return bring_up() && mobs.start(info) == MobLifeStatus::Ok && mobs.setup_otables() == MobLifeStatus::Ok &&
           contexts.start(info, true, true) == ContextStatus::Ok && state.start(info) == DxStateStatus::Ok;
  }
  // A surface the model knows (the views and buffers name it).
  void surface(uint32_t sid) { device.gb_surfaces[sid] = FakeVmwSvgaDevice::GbSurface{}; }
  VmwSvgaMobs mobs;
  VmwSvgaCbDxSink dx;
  VmwSvgaContexts contexts;
  SwitchedDxSink switched;
  VmwSvgaDxState state;
};

std::vector<uint32_t> words_of(const VmwSvgaCommandWriter& w) {
  std::vector<uint32_t> out(w.size() / 4);
  memcpy(out.data(), w.written().data(), w.size());
  return out;
}

bool no_errors(const FakeVmwSvgaDevice& d) {
  for (const auto& e : d.object_errors) printf("  model: %s\n", e.c_str());
  return d.object_errors.empty();
}

// The last DX state command the model recorded for `cid`.
std::pair<uint32_t, std::vector<uint32_t>> last_state(FakeVmwSvgaDevice& d, uint32_t cid) {
  const auto& v = d.dx_contexts[cid].dx_state;
  return v.empty() ? std::pair<uint32_t, std::vector<uint32_t>>{0, {}} : v.back();
}

void test_encodings() {
  uint8_t buffer[1024];
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    DxRenderTargetView rtv;
    rtv.sid = 7, rtv.format = def::kR8g8b8a8Unorm, rtv.dimension = def::kResourceTexture2d, rtv.desc[0] = 1, rtv.desc[1] = 2, rtv.desc[2] = 3;
    CHECK(write_dx_define_rtview(w, 5, rtv));
    const auto x = words_of(w);
    CHECK(x.size() == 2 + 7 && x[0] == cmd::k3dDxDefineRendertargetView && x[1] == 28 && x[2] == 5 && x[3] == 7 && x[4] == def::kR8g8b8a8Unorm);
    CHECK(x[5] == def::kResourceTexture2d && x[6] == 1 && x[7] == 2 && x[8] == 3);
  }
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    DxDepthStencilView dsv;
    dsv.sid = 9, dsv.format = def::kD24UnormS8Uint, dsv.dimension = def::kResourceTexture2d, dsv.flags = def::kDxdsviewCreateReadOnlyStencil;
    CHECK(write_dx_define_dsview(w, 1, dsv));
    const auto x = words_of(w);
    CHECK(x[1] == 32 && x[2] == 1 && x[3] == 9 && x[8] == 1 && x[9] == def::kDxdsviewCreateReadOnlyStencil);
  }
  {
    // The blend state's bytes: {id, a2c, independent, pad, 8 x 12-byte per-target blocks}.
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    DxBlendState blend;
    blend.alpha_to_coverage = true;
    blend.targets[0].blend_enable = true;
    blend.targets[0].src_blend = def::kBlendopSrcalpha;
    blend.targets[0].dest_blend = def::kBlendopInvsrcalpha;
    blend.targets[0].write_mask = 0x7;
    blend.targets[1].logic_op_enable = true;
    blend.targets[1].logic_op = def::kDx11LogicopXor;
    CHECK(write_dx_define_blend_state(w, 3, blend));
    const auto x = words_of(w);
    CHECK(x.size() == 2 + 26 && x[1] == 104 && x[2] == 3 && x[3] == 0x00000001u);
    CHECK(x[4] == (1u | def::kBlendopSrcalpha << 8 | def::kBlendopInvsrcalpha << 16 | def::kBlendeqAdd << 24));
    CHECK(x[5] == (def::kBlendopOne | def::kBlendopZero << 8 | def::kBlendeqAdd << 16 | 0x7u << 24));
    CHECK(x[6] == (0u | def::kDx11LogicopCopy << 8));
    CHECK(x[9] == (1u | def::kDx11LogicopXor << 8));   // target 1's logic op word (perRT + 12 + 8)
  }
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    DxDepthStencilState ds;
    ds.stencil_enable = true;
    ds.front_pass = def::kStencilopReplace;
    CHECK(write_dx_define_depthstencil_state(w, 2, ds));
    DxRasterizerState rs;
    rs.depth_bias = -3;
    rs.line_stipple_pattern = 0xABCD;
    CHECK(write_dx_define_rasterizer_state(w, 4, rs));
    const auto x = words_of(w);
    CHECK(x[1] == 20 && x[2] == 2 && x[3] == (1u | 1u << 8 | def::kComparisonLess << 16 | 1u << 24));
    CHECK(x[4] == (1u | 1u << 8 | 0xFFu << 16 | 0xFFu << 24));
    CHECK(x[5] == (def::kStencilopKeep | def::kStencilopKeep << 8 | def::kStencilopReplace << 16 | def::kComparisonAlways << 24));
    CHECK(x[7] == cmd::k3dDxDefineRasterizerState && x[8] == 32 && x[9] == 4 && x[10] == (def::kFillmodeFill | def::kCullBack << 8));
    CHECK(x[11] == 0xFFFFFFFDu && x[14] == 1u && x[15] == 0x3F800000u && x[16] == 0xABCD0000u);
  }
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    DxSamplerState s;
    s.filter = def::kFilterMinLinear | def::kFilterMagLinear;
    s.address_u = def::kTexAddressWrap;
    s.border_color[3] = 0x3F800000u;
    CHECK(write_dx_define_sampler_state(w, 6, s));
    const auto x = words_of(w);
    CHECK(x[1] == 44 && x[2] == 6 && x[3] == 0x14 && x[4] == (def::kTexAddressWrap | def::kTexAddressClamp << 8 | def::kTexAddressClamp << 16));
    CHECK(x[6] == (1u | def::kComparisonNever << 8) && x[10] == 0x3F800000u && x[12] == 0x7F7FFFFFu);
  }
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    const DxInputElement e[2] = {{0, 0, def::kR32g32b32Float, 0, 0, 0}, {1, 12, def::kR8g8b8a8Unorm, def::kInputPerInstanceData, 1, 3}};
    CHECK(write_dx_define_element_layout(w, 8, ArrayView<const DxInputElement>(e, 2)));
    const uint32_t ids[2] = {4, def::kInvalidId};
    CHECK(write_dx_set_rendertargets(w, 2, ArrayView<const uint32_t>(ids, 2)));
    const DxVertexBuffer vb[1] = {{11, 16, 32}};
    CHECK(write_dx_set_vertex_buffers(w, 1, ArrayView<const DxVertexBuffer>(vb, 1)));
    CHECK(write_dx_set_single_constant_buffer(w, 2, def::kShadertypePs, 12, 256, 64));
    const auto x = words_of(w);
    CHECK(x[0] == cmd::k3dDxDefineElementlayout && x[1] == 4 + 48 && x[2] == 8 && x[3] == 0 && x[5] == def::kR32g32b32Float);
    CHECK(x[9] == 1 && x[10] == 12 && x[12] == 1 && x[13] == 1 && x[14] == 3);
    CHECK(x[15] == cmd::k3dDxSetRendertargets && x[16] == 12 && x[17] == 2 && x[18] == 4 && x[19] == def::kInvalidId);
    CHECK(x[20] == cmd::k3dDxSetVertexBuffers && x[21] == 16 && x[22] == 1 && x[23] == 11 && x[24] == 16 && x[25] == 32);
    CHECK(x[26] == cmd::k3dDxSetSingleConstantBuffer && x[27] == 20 && x[28] == 2 && x[29] == 2 && x[30] == 12 && x[31] == 256 && x[32] == 64);
  }
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    CHECK(write_dx_draw(w, 3, 1) && write_dx_draw_indexed(w, 6, 2, -1) && write_dx_draw_instanced(w, 3, 4, 0, 1) &&
          write_dx_draw_indexed_instanced(w, 6, 2, 0, 5, 1) && write_dx_draw_auto(w));
    const uint32_t rgba[4] = {0x3F800000u, 0, 0, 0x3F800000u};
    CHECK(write_dx_clear_rtview(w, 1, rgba) && write_dx_clear_dsview(w, def::kClearDepth | def::kClearStencil, 0x80, 2, 0x3F800000u));
    const auto x = words_of(w);
    CHECK(x[0] == cmd::k3dDxDraw && x[1] == 8 && x[4] == cmd::k3dDxDrawIndexed && x[7] == 2 && x[8] == 0xFFFFFFFFu);
    CHECK(x[9] == cmd::k3dDxDrawInstanced && x[10] == 16 && x[15] == cmd::k3dDxDrawIndexedInstanced && x[16] == 20 && x[20] == 5);
    CHECK(x[22] == cmd::k3dDxDrawAuto && x[23] == 4 && x[25] == cmd::k3dDxClearRendertargetView && x[26] == 20 && x[27] == 1 && x[31] == 0x3F800000u);
    CHECK(x[32] == cmd::k3dDxClearDepthstencilView && x[33] == 12 && x[34] == ((def::kClearDepth | def::kClearStencil) | 0x80u << 16) && x[35] == 2);
  }
  // Too many entries is not written.
  {
    VmwSvgaCommandWriter w(ByteView(buffer, sizeof(buffer)));
    DxViewport v[17];
    CHECK(!write_dx_set_viewports(w, ArrayView<const DxViewport>(v, 17)) && w.size() == 0);
    DxInputElement e[33];
    CHECK(!write_dx_define_element_layout(w, 0, ArrayView<const DxInputElement>(e, 33)));
  }
}

// A whole pipeline set up, drawn with and torn down.
void test_pipeline() {
  RigDx rig;
  CHECK(rig.up());
  CHECK(rig.state.vertex_buffer_slots() == 32 && rig.state.constant_buffer_slots() == 16 && rig.state.vertex_input_registers() == 32);
  VmwSvgaContext* c = nullptr;
  CHECK(rig.contexts.create(ContextKind::Dx, &c) == ContextStatus::Ok);
  rig.surface(100);   // colour target
  rig.surface(101);   // depth
  rig.surface(102);   // vertex buffer
  rig.surface(103);   // index buffer
  rig.surface(104);   // constant buffer
  rig.surface(105);   // texture

  DxRenderTargetView rtv;
  rtv.sid = 100, rtv.format = def::kR8g8b8a8Unorm, rtv.dimension = def::kResourceTexture2d, rtv.desc[2] = 1;
  DxDepthStencilView dsv;
  dsv.sid = 101, dsv.format = def::kD24UnormS8Uint, dsv.dimension = def::kResourceTexture2d;
  DxShaderResourceView srv;
  srv.sid = 105, srv.format = def::kR8g8b8a8Unorm, srv.dimension = def::kResourceTexture2d, srv.desc[2] = 1, srv.desc[3] = 1;
  uint32_t rt = 0, ds = 0, sr = 0, layout = 0, blend = 0, depth = 0, raster = 0, sampler = 0;
  CHECK(rig.state.define_render_target_view(c, rtv, &rt) == DxStateStatus::Ok && rt == 0);
  CHECK(rig.state.define_depth_stencil_view(c, dsv, &ds) == DxStateStatus::Ok && ds == 0);
  CHECK(rig.state.define_shader_resource_view(c, srv, &sr) == DxStateStatus::Ok && sr == 0);
  const DxInputElement elements[2] = {{0, 0, def::kR32g32b32Float, 0, 0, 0}, {0, 12, def::kR32g32Float, 0, 0, 1}};
  CHECK(rig.state.define_element_layout(c, ArrayView<const DxInputElement>(elements, 2), &layout) == DxStateStatus::Ok);
  DxBlendState bs;
  CHECK(rig.state.define_blend_state(c, bs, &blend) == DxStateStatus::Ok);
  CHECK(rig.state.define_depth_stencil_state(c, DxDepthStencilState{}, &depth) == DxStateStatus::Ok);
  CHECK(rig.state.define_rasterizer_state(c, DxRasterizerState{}, &raster) == DxStateStatus::Ok);
  CHECK(rig.state.define_sampler(c, DxSamplerState{}, &sampler) == DxStateStatus::Ok);
  // A second view takes the next id.
  uint32_t rt2 = 0;
  CHECK(rig.state.define_render_target_view(c, rtv, &rt2) == DxStateStatus::Ok && rt2 == 1);
  CHECK(rig.state.defined(c, DxObject::RenderTargetView, 1) && !rig.state.defined(c, DxObject::RenderTargetView, 2));
  CHECK(rig.cbs.drain());
  CHECK(rig.device.dx_contexts[c->cid].cotables[def::kCotableRtview].entries.size() == 2);
  CHECK(rig.device.dx_contexts[c->cid].cotables[def::kCotableElementlayout].entries.count(layout) == 1);

  const uint32_t targets[2] = {rt, rt2};
  CHECK(rig.state.set_render_targets(c, ds, ArrayView<const uint32_t>(targets, 2)) == DxStateStatus::Ok);
  DxViewport vp;
  vp.width = 0x44000000u, vp.height = 0x43F00000u;
  CHECK(rig.state.set_viewports(c, ArrayView<const DxViewport>(&vp, 1)) == DxStateStatus::Ok);
  const DxRect scissor{0, 0, 512, 480};
  CHECK(rig.state.set_scissor_rects(c, ArrayView<const DxRect>(&scissor, 1)) == DxStateStatus::Ok);
  const DxVertexBuffer vb{102, 20, 0};
  CHECK(rig.state.set_vertex_buffers(c, 0, ArrayView<const DxVertexBuffer>(&vb, 1)) == DxStateStatus::Ok);
  CHECK(rig.state.set_index_buffer(c, 103, def::kR16Uint, 0) == DxStateStatus::Ok);
  CHECK(rig.state.set_topology(c, def::kPrimitiveTrianglelist) == DxStateStatus::Ok);
  CHECK(rig.state.set_input_layout(c, layout) == DxStateStatus::Ok);
  const uint32_t factor[4] = {0, 0, 0, 0};
  CHECK(rig.state.set_blend_state(c, blend, factor, 0xFFFFFFFFu) == DxStateStatus::Ok);
  CHECK(rig.state.set_depth_stencil_state(c, depth, 0) == DxStateStatus::Ok);
  CHECK(rig.state.set_rasterizer_state(c, raster) == DxStateStatus::Ok);
  CHECK(rig.state.set_shader_resources(c, def::kShadertypePs, 0, ArrayView<const uint32_t>(&sr, 1)) == DxStateStatus::Ok);
  CHECK(rig.state.set_samplers(c, def::kShadertypePs, 0, ArrayView<const uint32_t>(&sampler, 1)) == DxStateStatus::Ok);
  CHECK(rig.state.set_constant_buffer(c, def::kShadertypeVs, 0, 104, 0, 256) == DxStateStatus::Ok);
  const uint32_t clear[4] = {0, 0, 0, 0x3F800000u};
  CHECK(rig.state.clear_render_target_view(c, rt, clear) == DxStateStatus::Ok);
  CHECK(rig.state.clear_depth_stencil_view(c, ds, def::kClearDepth, 0x3F800000u, 0) == DxStateStatus::Ok);
  CHECK(rig.state.draw_indexed(c, 6, 0, 0) == DxStateStatus::Ok);
  CHECK(rig.state.draw(c, 3, 0) == DxStateStatus::Ok && rig.state.draw_instanced(c, 3, 2, 0, 0) == DxStateStatus::Ok);
  CHECK(rig.state.draw_indexed_instanced(c, 6, 2, 0, 0, 0) == DxStateStatus::Ok && rig.state.draw_auto(c) == DxStateStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(no_errors(rig.device));
  const auto last = last_state(rig.device, c->cid);
  CHECK(last.first == cmd::k3dDxDrawAuto);
  CHECK(rig.device.dx_contexts[c->cid].constants.count(def::kShadertypeVs << 16 | 0) == 1);
  CHECK(rig.device.dx_contexts[c->cid].constants[def::kShadertypeVs << 16].at(2) == 256);
  // Unbinding the slots.
  CHECK(rig.state.set_constant_buffer(c, def::kShadertypeVs, 0, def::kInvalidId, 0, 0) == DxStateStatus::Ok);
  CHECK(rig.state.set_render_targets(c, def::kInvalidId, {}) == DxStateStatus::Ok);
  CHECK(rig.state.set_index_buffer(c, def::kInvalidId, 0, 0) == DxStateStatus::Ok);

  // The objects survive an eviction of the context (their COTable entries are read back and come back, which the model compares).
  CHECK(rig.contexts.unbind(c, true) == ContextStatus::Ok);
  CHECK(rig.state.draw(c, 3, 0) == DxStateStatus::NotBound && rig.state.destroy(c, DxObject::Sampler, sampler) == DxStateStatus::NotBound);
  CHECK(rig.contexts.rebind(c) == ContextStatus::Ok);
  CHECK(rig.state.set_samplers(c, def::kShadertypePs, 0, ArrayView<const uint32_t>(&sampler, 1)) == DxStateStatus::Ok);

  // Destroy one, then all: the ids come back and the model forgets the entries.
  CHECK(rig.state.destroy(c, DxObject::RenderTargetView, rt2) == DxStateStatus::Ok && !rig.state.defined(c, DxObject::RenderTargetView, rt2));
  CHECK(rig.state.destroy(c, DxObject::RenderTargetView, rt2) == DxStateStatus::NotLive);
  CHECK(rig.state.destroy_all_of(c) == DxStateStatus::Ok);
  CHECK(rig.cbs.drain());
  for (uint32_t k = 0; k < kDxObjectKinds; ++k) CHECK(rig.device.dx_contexts[c->cid].cotables[kDxObjectCotable[k]].entries.empty());
  CHECK(rig.state.define_sampler(c, DxSamplerState{}, &sampler) == DxStateStatus::Ok && sampler == 0);
  CHECK(rig.contexts.destroy(c) == ContextStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(no_errors(rig.device));
}

// Every check that refuses a call, and that a refused call sends nothing.
void test_checks() {
  RigDx rig(sm_config(ShaderModel::Sm40));
  CHECK(rig.up());
  CHECK(rig.state.vertex_input_registers() == 16);
  VmwSvgaContext* c = nullptr;
  CHECK(rig.contexts.create(ContextKind::Dx, &c) == ContextStatus::Ok);
  rig.surface(100);
  CHECK(rig.cbs.drain());
  const size_t executed = rig.device.executed.size();
  uint32_t id = 0;
  // Views.
  DxRenderTargetView rtv;
  CHECK(rig.state.define_render_target_view(c, rtv, &id) == DxStateStatus::BadArgument && id == def::kInvalidId);   // no surface
  rtv.sid = 100, rtv.dimension = 0;
  CHECK(rig.state.define_render_target_view(c, rtv, &id) == DxStateStatus::BadArgument);
  rtv.dimension = def::kResourceTexture2d, rtv.format = def::kFormatMax;
  CHECK(rig.state.define_render_target_view(c, rtv, &id) == DxStateStatus::BadArgument);
  DxDepthStencilView dsv;
  dsv.sid = 100, dsv.dimension = def::kResourceBuffer;
  CHECK(rig.state.define_depth_stencil_view(c, dsv, &id) == DxStateStatus::BadArgument);
  dsv.dimension = def::kResourceTexture2d, dsv.flags = 4;
  CHECK(rig.state.define_depth_stencil_view(c, dsv, &id) == DxStateStatus::BadArgument);
  DxShaderResourceView srv;
  srv.sid = 100, srv.dimension = def::kResourceBufferex, srv.desc[2] = 2;
  CHECK(rig.state.define_shader_resource_view(c, srv, &id) == DxStateStatus::BadArgument);
  // Element layouts: SM 4.0 has 16 input registers; slots below the vertex-buffer slots; a step rate only per instance.
  DxInputElement e[17] = {};
  CHECK(rig.state.define_element_layout(c, ArrayView<const DxInputElement>(e, 17), &id) == DxStateStatus::BadArgument);
  e[0].input_register = 16;
  CHECK(rig.state.define_element_layout(c, ArrayView<const DxInputElement>(e, 1), &id) == DxStateStatus::BadArgument);
  e[0].input_register = 0, e[0].input_slot = 32;
  CHECK(rig.state.define_element_layout(c, ArrayView<const DxInputElement>(e, 1), &id) == DxStateStatus::BadArgument);
  e[0].input_slot = 0, e[0].instance_data_step_rate = 1;
  CHECK(rig.state.define_element_layout(c, ArrayView<const DxInputElement>(e, 1), &id) == DxStateStatus::BadArgument);
  e[0].input_slot_class = 2;
  CHECK(rig.state.define_element_layout(c, ArrayView<const DxInputElement>(e, 1), &id) == DxStateStatus::BadArgument);
  // Blend: ranges, independent blending without SM 4.1, logic ops without the devcap.
  DxBlendState bs;
  bs.targets[2].src_blend = 0;
  CHECK(rig.state.define_blend_state(c, bs, &id) == DxStateStatus::BadArgument);
  bs.targets[2].src_blend = def::kBlendopOne, bs.targets[2].write_mask = 0x10;
  CHECK(rig.state.define_blend_state(c, bs, &id) == DxStateStatus::BadArgument);
  bs.targets[2].write_mask = 0xF, bs.targets[2].blend_enable = true, bs.independent_blend = true;
  CHECK(rig.state.define_blend_state(c, bs, &id) == DxStateStatus::Unsupported);
  bs = DxBlendState{};
  bs.targets[0].logic_op_enable = true;
  CHECK(rig.state.define_blend_state(c, bs, &id) == DxStateStatus::Unsupported);
  // Depth-stencil, rasterizer, sampler ranges; provoking vertex last without the devcap.
  DxDepthStencilState ds;
  ds.depth_func = 0;
  CHECK(rig.state.define_depth_stencil_state(c, ds, &id) == DxStateStatus::BadArgument);
  ds.depth_func = def::kComparisonLess, ds.back_pass = def::kStencilopMax;
  CHECK(rig.state.define_depth_stencil_state(c, ds, &id) == DxStateStatus::BadArgument);
  ds.back_pass = def::kStencilopKeep, ds.depth_write_mask = 2;
  CHECK(rig.state.define_depth_stencil_state(c, ds, &id) == DxStateStatus::BadArgument);
  DxRasterizerState rs;
  rs.cull_mode = 0;
  CHECK(rig.state.define_rasterizer_state(c, rs, &id) == DxStateStatus::BadArgument);
  rs.cull_mode = def::kCullNone, rs.fill_mode = def::kFillmodeMax;
  CHECK(rig.state.define_rasterizer_state(c, rs, &id) == DxStateStatus::BadArgument);
  rs.fill_mode = def::kFillmodeFill, rs.provoking_vertex_last = true;
  CHECK(rig.state.define_rasterizer_state(c, rs, &id) == DxStateStatus::Unsupported);
  DxSamplerState ss;
  ss.filter = 0x100;
  CHECK(rig.state.define_sampler(c, ss, &id) == DxStateStatus::BadArgument);
  ss.filter = 0, ss.address_w = def::kTexAddressMax;
  CHECK(rig.state.define_sampler(c, ss, &id) == DxStateStatus::BadArgument);
  ss.address_w = def::kTexAddressClamp, ss.max_anisotropy = 17;
  CHECK(rig.state.define_sampler(c, ss, &id) == DxStateStatus::BadArgument);
  ss.max_anisotropy = 1, ss.comparison_func = 0;
  CHECK(rig.state.define_sampler(c, ss, &id) == DxStateStatus::BadArgument);
  // Binding: undefined ids, counts and slots, stages and topologies the device does not have.
  const uint32_t undefined[1] = {3};
  CHECK(rig.state.set_render_targets(c, def::kInvalidId, ArrayView<const uint32_t>(undefined, 1)) == DxStateStatus::NotLive);
  CHECK(rig.state.set_render_targets(c, 3, {}) == DxStateStatus::NotLive);
  const uint32_t nine[9] = {def::kInvalidId, def::kInvalidId, def::kInvalidId, def::kInvalidId, def::kInvalidId,
                            def::kInvalidId, def::kInvalidId, def::kInvalidId, def::kInvalidId};
  CHECK(rig.state.set_render_targets(c, def::kInvalidId, ArrayView<const uint32_t>(nine, 9)) == DxStateStatus::BadArgument);
  CHECK(rig.state.set_input_layout(c, 0) == DxStateStatus::NotLive && rig.state.set_rasterizer_state(c, 0) == DxStateStatus::NotLive);
  const uint32_t factor[4] = {};
  CHECK(rig.state.set_blend_state(c, 0, factor, 0) == DxStateStatus::NotLive && rig.state.set_depth_stencil_state(c, 0, 0) == DxStateStatus::NotLive);
  CHECK(rig.state.set_shader_resources(c, def::kShadertypePs, 0, ArrayView<const uint32_t>(undefined, 1)) == DxStateStatus::NotLive);
  CHECK(rig.state.set_shader_resources(c, def::kShadertypePs, 128, ArrayView<const uint32_t>(nine, 1)) == DxStateStatus::BadArgument);
  CHECK(rig.state.set_shader_resources(c, def::kShadertypeHs, 0, ArrayView<const uint32_t>(nine, 1)) == DxStateStatus::Unsupported);
  CHECK(rig.state.set_samplers(c, def::kShadertypeVs, 10, ArrayView<const uint32_t>(nine, 7)) == DxStateStatus::BadArgument);
  CHECK(rig.state.set_samplers(c, 0, 0, ArrayView<const uint32_t>(nine, 1)) == DxStateStatus::BadArgument);
  CHECK(rig.state.set_samplers(c, def::kShadertypeVs, 0, {}) == DxStateStatus::BadArgument);
  const DxVertexBuffer vb[2] = {{100, 4, 0}, {100, 4, 0}};
  CHECK(rig.state.set_vertex_buffers(c, 31, ArrayView<const DxVertexBuffer>(vb, 2)) == DxStateStatus::BadArgument);
  CHECK(rig.state.set_vertex_buffers(c, 32, ArrayView<const DxVertexBuffer>(vb, 1)) == DxStateStatus::BadArgument);
  CHECK(rig.state.set_index_buffer(c, 100, def::kR8Uint, 0) == DxStateStatus::BadArgument);
  CHECK(rig.state.set_index_buffer(c, 100, def::kR32Uint, 2) == DxStateStatus::BadArgument);
  CHECK(rig.state.set_topology(c, def::kPrimitiveTrianglefan) == DxStateStatus::BadArgument);
  CHECK(rig.state.set_topology(c, 0) == DxStateStatus::BadArgument && rig.state.set_topology(c, def::kPrimitiveMax) == DxStateStatus::BadArgument);
  CHECK(rig.state.set_topology(c, def::kPrimitive3ControlPointPatch) == DxStateStatus::Unsupported);
  CHECK(rig.state.set_constant_buffer(c, def::kShadertypeVs, 16, 100, 0, 16) == DxStateStatus::BadArgument);
  CHECK(rig.state.set_constant_buffer(c, def::kShadertypeVs, 0, 100, 0, 0) == DxStateStatus::BadArgument);
  CHECK(rig.state.set_constant_buffer(c, def::kShadertypeVs, 0, 100, 0, 65537) == DxStateStatus::BadArgument);
  CHECK(rig.state.set_constant_buffer(c, def::kShadertypeVs, 0, def::kInvalidId, 16, 0) == DxStateStatus::BadArgument);
  CHECK(rig.state.set_constant_buffer(c, def::kShadertypeCs, 0, 100, 0, 16) == DxStateStatus::Unsupported);
  const DxRect inverted{10, 10, 5, 20};
  CHECK(rig.state.set_scissor_rects(c, ArrayView<const DxRect>(&inverted, 1)) == DxStateStatus::BadArgument);
  const uint32_t rgba[4] = {};
  CHECK(rig.state.clear_render_target_view(c, 0, rgba) == DxStateStatus::NotLive);
  CHECK(rig.state.clear_depth_stencil_view(c, 0, def::kClearDepth, 0, 0) == DxStateStatus::NotLive);
  dsv.flags = 0;
  CHECK(rig.state.define_depth_stencil_view(c, dsv, &id) == DxStateStatus::Ok);
  CHECK(rig.state.clear_depth_stencil_view(c, id, 0, 0, 0) == DxStateStatus::BadArgument);
  CHECK(rig.state.clear_depth_stencil_view(c, id, def::kClearColor, 0, 0) == DxStateStatus::BadArgument);
  CHECK(rig.state.clear_depth_stencil_view(c, id, def::kClearStencil, 0, 0x100) == DxStateStatus::BadArgument);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.executed.size() == executed + 1);   // (only the one define)
  // Not a DX context, or not live.
  VmwSvgaContext* gb = nullptr;
  CHECK(rig.contexts.create(ContextKind::GuestBacked, &gb) == ContextStatus::Ok);
  CHECK(rig.state.draw(gb, 3, 0) == DxStateStatus::NotLive && rig.state.draw(nullptr, 3, 0) == DxStateStatus::NotLive);
  CHECK(rig.state.destroy_all_of(c) == DxStateStatus::Ok);
  CHECK(rig.contexts.destroy(gb) == ContextStatus::Ok && rig.contexts.destroy(c) == ContextStatus::Ok);
  CHECK(rig.state.draw(c, 3, 0) == DxStateStatus::NotLive);
  CHECK(rig.cbs.drain());
  CHECK(no_errors(rig.device));
}

// The devcaps that widen what is allowed: provoking vertex last, logic ops, independent blending (SM 4.1), the slot counts.
void test_devcaps() {
  DeviceConfig config = sm_config(ShaderModel::Sm41, true, true);
  config.devcaps[reg::kDevcapDxMaxVertexbuffers] = 8;
  config.devcaps[reg::kDevcapDxMaxConstantBuffers] = 64;   // (above the header's 16: clamped)
  RigDx rig(config);
  CHECK(rig.up());
  CHECK(rig.state.vertex_buffer_slots() == 8 && rig.state.constant_buffer_slots() == 16 && rig.state.vertex_input_registers() == 32);
  VmwSvgaContext* c = nullptr;
  CHECK(rig.contexts.create(ContextKind::Dx, &c) == ContextStatus::Ok);
  rig.surface(100);
  uint32_t id = 0;
  DxRasterizerState rs;
  rs.provoking_vertex_last = true;
  CHECK(rig.state.define_rasterizer_state(c, rs, &id) == DxStateStatus::Ok);
  DxBlendState bs;
  bs.independent_blend = true;
  bs.targets[3].blend_enable = true;
  bs.targets[3].logic_op_enable = true;
  CHECK(rig.state.define_blend_state(c, bs, &id) == DxStateStatus::Ok);
  const DxVertexBuffer vb{100, 4, 0};
  CHECK(rig.state.set_vertex_buffers(c, 8, ArrayView<const DxVertexBuffer>(&vb, 1)) == DxStateStatus::BadArgument);
  CHECK(rig.state.set_vertex_buffers(c, 7, ArrayView<const DxVertexBuffer>(&vb, 1)) == DxStateStatus::Ok);
  // GS is a DX 10 stage; HS / DS / CS and patch lists need SM 5.
  CHECK(rig.state.set_constant_buffer(c, def::kShadertypeGs, 15, 100, 0, 16) == DxStateStatus::Ok);
  CHECK(rig.state.set_constant_buffer(c, def::kShadertypeDs, 0, 100, 0, 16) == DxStateStatus::Unsupported);
  CHECK(rig.state.set_topology(c, def::kPrimitiveTrianglestripAdj) == DxStateStatus::Ok);
  CHECK(rig.state.destroy_all_of(c) == DxStateStatus::Ok && rig.contexts.destroy(c) == ContextStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(no_errors(rig.device));
  // SM 5: the patch lists and the compute stage.
  RigDx sm5;
  CHECK(sm5.up());
  CHECK(sm5.contexts.create(ContextKind::Dx, &c) == ContextStatus::Ok);
  sm5.surface(100);
  CHECK(sm5.state.set_topology(c, def::kPrimitive32ControlPointPatch) == DxStateStatus::Ok);
  CHECK(sm5.state.set_constant_buffer(c, def::kShadertypeCs, 0, 100, 0, 65536) == DxStateStatus::Ok);
  CHECK(sm5.contexts.destroy(c) == ContextStatus::Ok);
  CHECK(sm5.cbs.drain());
  CHECK(no_errors(sm5.device));
}

// COTable growth for many objects, and failures: the submission, the memory a growth needs, a device without DX.
void test_growth_and_failures() {
  {
    RigDx rig;
    CHECK(rig.up());
    VmwSvgaContext* c = nullptr;
    CHECK(rig.contexts.create(ContextKind::Dx, &c) == ContextStatus::Ok);
    // Samplers are 64-byte entries: 64 to a page, so the 65th grows the table (the model checks the entries against the new MOB).
    std::vector<uint32_t> ids;
    for (uint32_t i = 0; i < 130; ++i) {
      uint32_t id = 0;
      CHECK(rig.state.define_sampler(c, DxSamplerState{}, &id) == DxStateStatus::Ok && id == i);
      ids.push_back(id);
    }
    CHECK(c->cotables[def::kCotableSampler].entries() >= 130);
    CHECK(rig.state.set_samplers(c, def::kShadertypePs, 0, ArrayView<const uint32_t>(ids.data() + 120, 10)) == DxStateStatus::Ok);
    // A refused submission leaves nothing defined and gives the id back; a refused destroy keeps the object; a refused SET is reported.
    rig.switched.refuse = true;
    uint32_t id = 0;
    CHECK(rig.state.define_sampler(c, DxSamplerState{}, &id) == DxStateStatus::SinkFailed && id == def::kInvalidId);
    CHECK(!rig.state.defined(c, DxObject::Sampler, 130));
    CHECK(rig.state.destroy(c, DxObject::Sampler, 5) == DxStateStatus::SinkFailed && rig.state.defined(c, DxObject::Sampler, 5));
    CHECK(rig.state.draw(c, 3, 0) == DxStateStatus::SinkFailed && rig.state.destroy_all_of(c) == DxStateStatus::SinkFailed);
    rig.switched.refuse = false;
    CHECK(rig.state.define_sampler(c, DxSamplerState{}, &id) == DxStateStatus::Ok && id == 130);
    CHECK(rig.state.destroy_all_of(c) == DxStateStatus::Ok && rig.contexts.destroy(c) == ContextStatus::Ok);
    CHECK(rig.cbs.drain());
    CHECK(no_errors(rig.device));
  }
  // Out of memory at the growth: NoMemory, the id given back, the table as it was.
  for (uint32_t n = 0; n < 6; ++n) {
    RigDx rig;
    CHECK(rig.up());
    VmwSvgaContext* c = nullptr;
    CHECK(rig.contexts.create(ContextKind::Dx, &c) == ContextStatus::Ok);
    uint32_t id = 0;
    for (uint32_t i = 0; i < 64; ++i) CHECK(rig.state.define_sampler(c, DxSamplerState{}, &id) == DxStateStatus::Ok);
    rig.arena.fail_after(n, true);
    const DxStateStatus status = rig.state.define_sampler(c, DxSamplerState{}, &id);
    rig.arena.clear_failures();
    CHECK(status == DxStateStatus::Ok ? id == 64 : (id == def::kInvalidId && !rig.state.defined(c, DxObject::Sampler, 64)));
    CHECK(rig.state.define_sampler(c, DxSamplerState{}, &id) == DxStateStatus::Ok);
    CHECK(rig.state.destroy_all_of(c) == DxStateStatus::Ok && rig.contexts.destroy(c) == ContextStatus::Ok);
    CHECK(rig.cbs.drain());
    CHECK(no_errors(rig.device));
  }
  // No DX contexts (no SM 4.0): nothing starts.
  {
    DeviceConfig config = svga3_gb_config();
    config.devcaps[reg::kDevcapDxcontext] = 0;
    RigDx rig(config);
    CHECK(rig.bring_up() && rig.mobs.start(rig.info) == MobLifeStatus::Ok && rig.mobs.setup_otables() == MobLifeStatus::Ok);
    CHECK(rig.contexts.start(rig.info, true, true) == ContextStatus::Ok && !rig.contexts.has(ContextKind::Dx));
    CHECK(rig.state.start(rig.info) == DxStateStatus::NotStarted && !rig.state.started());
    CHECK(rig.state.draw(nullptr, 3, 0) == DxStateStatus::NotStarted);
  }
  CHECK(std::string(dx_state_status_name(DxStateStatus::NotBound)) == "DX context not bound");
}

// Several threads defining, binding and destroying in one context: the ids stay unique and the model sees no error.
void test_threads() {
  RigDx rig;
  CHECK(rig.up());
  VmwSvgaContext* c = nullptr;
  CHECK(rig.contexts.create(ContextKind::Dx, &c) == ContextStatus::Ok);
  std::atomic<int> bad{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t)
    threads.emplace_back([&] {
      for (int i = 0; i < 40; ++i) {
        uint32_t sampler = 0, raster = 0;
        if (rig.state.define_sampler(c, DxSamplerState{}, &sampler) != DxStateStatus::Ok) ++bad;
        if (rig.state.define_rasterizer_state(c, DxRasterizerState{}, &raster) != DxStateStatus::Ok) ++bad;
        if (rig.state.set_samplers(c, def::kShadertypePs, 0, ArrayView<const uint32_t>(&sampler, 1)) != DxStateStatus::Ok) ++bad;
        if (rig.state.set_rasterizer_state(c, raster) != DxStateStatus::Ok) ++bad;
        if (rig.state.draw(c, 3, 0) != DxStateStatus::Ok) ++bad;
        if (rig.state.destroy(c, DxObject::Sampler, sampler) != DxStateStatus::Ok) ++bad;
        if (rig.state.destroy(c, DxObject::RasterizerState, raster) != DxStateStatus::Ok) ++bad;
      }
    });
  for (auto& t : threads) t.join();
  CHECK(bad == 0);
  CHECK(rig.cbs.drain());
  CHECK(rig.device.dx_contexts[c->cid].cotables[def::kCotableSampler].entries.empty());
  CHECK(rig.contexts.destroy(c) == ContextStatus::Ok);
  CHECK(rig.cbs.drain());
  CHECK(no_errors(rig.device));
}

}  // namespace

int main() {
  test_encodings();
  test_pipeline();
  test_checks();
  test_devcaps();
  test_growth_and_failures();
  test_threads();
  if (g_failed == 0) printf("VmwSvgaDxStateTest: all passed\n");
  else printf("VmwSvgaDxStateTest: %d failed\n", g_failed);
  return g_failed == 0 ? 0 : 1;
}
