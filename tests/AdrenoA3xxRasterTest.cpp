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

// Host test of the A3xx rasterizer, depth/stencil/alpha, blend and query streams (AdrenoA3xxRaster, AdrenoA3xxQuery) against
// docs/Hardware/Qualcomm/AdrenoA3xx.md 11.7, 11.12 and 16: the float bit-pattern conversions against the host's floats, the viewport after its WFI,
// GRAS_CL_CLIP_CNTL bit by bit, user planes after a WFI, depth clamp (the z range per depth format, the scissor clipped to the viewport), line
// width, point size in 12.4 with and without a VS point size, polygon offset in both fixed-point forms with clamping, PC_PRIM_VTX_CNTL, empty
// scissors, depth / stencil / alpha registers, RENDER_CONTROL and the BIN_WIDTH patch, RB_MRT CONTROL / BLEND_CONTROL with every format rule
// (integer, no alpha, narrow channels, logic ops, unbound), the constant colour, the occlusion-query sample point (CP_SET_CONSTANT with the
// scratch base), the per-bin base, the counter sum, truncated result buffers, and every refusal.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA3xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxQuery.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRaster.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a3xx;
using drivertest::A3xxStream;
using adreno_cs::Generation;
using adreno_cs::StreamWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_alloc(16ull << 20);

struct Stream {
  List<uint32_t> words{g_alloc};
  StreamWriter out{Generation::A3xx, words};
  A3xxStream decode() const {
    std::vector<uint32_t> copy;
    for (const uint32_t w : words.view()) copy.push_back(w);
    return A3xxStream(copy);
  }
};

uint32_t fb(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

ShaderInfo plain_fs() {
  ShaderInfo fs;
  fs.fragment = true;
  return fs;
}

void test_float_helpers() {
  CHECK(float_to_ufixed(fb(1.5f), 4, 0xffff) == 24 && float_to_ufixed(fb(-3.0f), 4, 0xffff) == 0 && float_to_ufixed(fb(1e9f), 4, 0xffff) == 0xffff);
  CHECK(float_to_ufixed(0x7fc00000, 4, 0xffff) == 0);   // NaN
  CHECK(float_to_sfixed(fb(-1.25f), 6, -1024, 1023) == 0xffffffb0u && float_to_sfixed(fb(100.0f), 6, -1024, 1023) == 1023 &&
        float_to_sfixed(fb(-100.0f), 6, -1024, 1023) == static_cast<uint32_t>(-1024));
  CHECK(float_to_half(fb(1.0f)) == 0x3c00 && float_to_half(fb(0.5f)) == 0x3800 && float_to_half(fb(-2.0f)) == 0xc000);
  CHECK(float_to_unorm8(fb(0.5f)) == 128 && float_to_unorm8(fb(1.0f)) == 255 && float_to_unorm8(fb(2.0f)) == 255 && float_to_unorm8(fb(-1.0f)) == 0 &&
        float_to_unorm8(fb(0.2f)) == 51);
  // Against the host for a sweep of values.
  for (int i = -40; i <= 40; ++i) {
    const float v = i * 0.37f;
    const float scaled = v * 16.0f;
    const uint32_t want = scaled <= 0 ? 0u : static_cast<uint32_t>(scaled + 0.5f);
    const uint32_t got = float_to_ufixed(fb(v), 4, 0xffff);
    CHECK(got == want || got + 1 == want || got == want + 1);   // ties may round to even
  }
}

void test_viewport_and_clip() {
  Viewport v;
  v.scale[0] = fb(100.0f);
  v.scale[1] = fb(-50.0f);
  v.scale[2] = fb(0.5f);
  v.translate[0] = fb(100.0f);
  v.translate[1] = fb(50.0f);
  v.translate[2] = fb(0.5f);
  Stream s;
  emit_viewport(s.out, v);
  const A3xxStream d = s.decode();
  CHECK(s.out.ok() && d.error.empty() && d.steps[0].opcode == pkt::kOpWaitForIdle);
  CHECK(d.reg(reg::kGrasClVportXoffset) == fb(99.5f) && d.reg(reg::kGrasClVportXscale) == fb(100.0f) && d.reg(reg::kGrasClVportYoffset) == fb(49.5f) &&
        d.reg(reg::kGrasClVportYscale) == fb(-50.0f) && d.reg(reg::kGrasClVportZoffset) == fb(0.5f) && d.reg(reg::kGrasClVportZscale) == fb(0.5f));

  RasterState r;
  ShaderInfo fs = plain_fs();
  CHECK(clip_control(r, fs) == 0);
  r.clip_halfz = true;
  r.depth_clip = false;
  r.user_planes = 3;
  fs.ij_persp_center = 0;
  fs.depth_regid = 8;
  CHECK(clip_control(r, fs) == (1u << 22 | 1u << 16 | 1u << 12 | 1u << 25 | 3u << 26));
  fs = plain_fs();
  fs.frag_coord_regid = 4;
  fs.frag_coord_mask = 0xc;
  r = RasterState();
  CHECK(clip_control(r, fs) == (1u << 12 | 1u << 23 | 1u << 24));
  fs.frag_coord_mask = 0x3;
  CHECK(clip_control(r, fs) == 1u << 12);
}

void test_rasterizer() {
  ShaderInfo fs = plain_fs();
  ProgramState program;
  program.fs = &fs;
  program.stride_in_vpc = 3;
  RasterContext c;
  c.program = &program;
  c.framebuffer_width = 256;
  c.framebuffer_height = 256;
  c.depth_format = enums::adreno_rb_depth_format::kDepthx248;
  Viewport v;

  RasterState r;
  r.cull_back = true;
  r.front_cw = true;
  r.line_width = fb(2.0f);
  r.poly_offset = true;
  r.poly_offset_scale = fb(1.0f);
  r.poly_offset_units = fb(2.0f);
  r.point_size = fb(2.0f);
  CHECK(su_mode_control(r) == (1u << 1 | 1u << 2 | 4u << 3 | 1u << 11));
  {
    Stream s;
    emit_rasterizer(s.out, r, v, c);
    const A3xxStream d = s.decode();
    CHECK(s.out.ok() && d.error.empty());
    CHECK(d.reg(reg::kGrasClClipCntl) == 0 && d.reg(reg::kGrasSuModeControl) == su_mode_control(r));
    CHECK(d.reg(reg::kGrasSuPointMinmax) == (32u | 32u << 16) && d.reg(reg::kGrasSuPointSize) == 32);
    CHECK(d.reg(reg::kGrasSuPolyOffsetScale) == 1u << 20 && d.reg(reg::kGrasSuPolyOffsetOffset) == 256);
    CHECK(d.reg(reg::kPcPrimVtxCntl) == (3u | 2u << 5 | 2u << 8 | 1u << 25));
    CHECK(d.reg(reg::kGrasScWindowScissorTl) == 0 && d.reg(reg::kGrasScWindowScissorBr) == (255u | 255u << 16));
    CHECK(!d.has(reg::kRbZClampMin) && d.packets(pkt::kOpWaitForIdle).empty() && !d.has(reg::kGrasClUserPlaneX.at(0)));
  }
  // Negative polygon offsets, clamping; a VS point size; line polygon mode; restart; first-vertex provoking; binning.
  r.poly_offset_scale = fb(-1.0f);
  r.poly_offset_units = fb(-1.0f);
  program.writes_point_size = true;
  r.front_mode = PolygonMode::Line;
  r.restart = true;
  r.provoking_first = true;
  {
    Stream s;
    emit_rasterizer(s.out, r, v, c);
    const A3xxStream d = s.decode();
    CHECK(d.reg(reg::kGrasSuPolyOffsetScale) == 0xf00000 && d.reg(reg::kGrasSuPolyOffsetOffset) == 0xffffff80u);
    CHECK(d.reg(reg::kGrasSuPointMinmax) == 0xffc00010);
    CHECK(d.reg(reg::kPcPrimVtxCntl) == (3u | 1u << 5 | 2u << 8 | 1u << 12 | 1u << 20 | 1u << 26));
  }
  r.poly_offset_scale = fb(100.0f);
  r.poly_offset_units = fb(1e6f);
  c.binning = true;
  {
    Stream s;
    emit_rasterizer(s.out, r, v, c);
    const A3xxStream d = s.decode();
    CHECK(d.reg(reg::kGrasSuPolyOffsetScale) == 0x7fffff && d.reg(reg::kGrasSuPolyOffsetOffset) == (512u << 6));
    CHECK(reg::kPcPrimVtxCntl_StrideInVpc.take(d.reg(reg::kPcPrimVtxCntl)) == 0);
  }
  c.binning = false;
  r.poly_offset = false;
  {
    Stream s;
    emit_rasterizer(s.out, r, v, c);
    const A3xxStream d = s.decode();
    CHECK(d.reg(reg::kGrasSuPolyOffsetScale) == 0 && d.reg(reg::kGrasSuPolyOffsetOffset) == 0);
  }

  // User clip planes after a WFI.
  RasterState planes;
  planes.user_planes = 2;
  planes.plane[0][0] = fb(1.0f);
  planes.plane[1][3] = fb(-2.0f);
  {
    Stream s;
    emit_rasterizer(s.out, planes, v, c);
    const A3xxStream d = s.decode();
    CHECK(s.out.ok() && reg::kGrasClClipCntl_NumUserClipPlanes.take(d.reg(reg::kGrasClClipCntl)) == 2);
    const int wfi = d.packet_index(pkt::kOpWaitForIdle);
    CHECK(wfi >= 0 && wfi < d.write_index(reg::kGrasClUserPlaneX.at(0)));
    CHECK(d.reg(reg::kGrasClUserPlaneX.at(0)) == fb(1.0f) && d.reg(reg::kGrasClUserPlaneW.at(1)) == fb(-2.0f) && !d.has(reg::kGrasClUserPlaneX.at(2)));
  }

  // Scissors.
  RasterState sc;
  sc.scissor = true;
  sc.scissor_rect = {10, 20, 300, 400};
  Rect w;
  CHECK(window_scissor(sc, v, c, &w) && w.x0 == 10 && w.y0 == 20 && w.x1 == 255 && w.y1 == 255);
  sc.scissor_rect = {300, 300, 400, 400};
  CHECK(!window_scissor(sc, v, c, &w));
  {
    Stream s;
    emit_rasterizer(s.out, sc, v, c);
    const A3xxStream d = s.decode();
    CHECK(d.reg(reg::kGrasScWindowScissorTl) == (1u | 1u << 16) && d.reg(reg::kGrasScWindowScissorBr) == 0);
  }
  // Depth clipping off: the scissor clipped to the viewport, the z clamp range.
  RasterState dc;
  dc.depth_clip = false;
  Viewport vp;
  vp.scale[0] = fb(50.0f);
  vp.scale[1] = fb(-50.25f);
  vp.translate[0] = fb(100.0f);
  vp.translate[1] = fb(100.0f);
  vp.scale[2] = fb(0.5f);
  vp.translate[2] = fb(0.5f);
  CHECK(window_scissor(dc, vp, c, &w) && w.x0 == 50 && w.x1 == 149 && w.y0 == 49 && w.y1 == 150);
  {
    Stream s;
    emit_rasterizer(s.out, dc, vp, c);
    const A3xxStream d = s.decode();
    CHECK(s.out.ok() && d.reg(reg::kRbZClampMin) == 0 && d.reg(reg::kRbZClampMax) == 0xffffff);
    CHECK(reg::kGrasClClipCntl_ClipDisable.take(d.reg(reg::kGrasClClipCntl)) == 1);
  }
  uint32_t lo = 0, hi = 0;
  z_clamp_range(vp, false, enums::adreno_rb_depth_format::kDepthx16, &lo, &hi);
  CHECK(lo == 0 && hi == 0xffff);
  z_clamp_range(vp, false, enums::adreno_rb_depth_format::kDepthx32, &lo, &hi);
  CHECK(lo == 0 && hi == 0xffffffffu);
  z_clamp_range(vp, false, fmt::kNone, &lo, &hi);
  CHECK(hi == 0xffffff);
  Viewport half;
  half.translate[2] = fb(0.25f);
  half.scale[2] = fb(0.5f);
  z_clamp_range(half, true, enums::adreno_rb_depth_format::kDepthx248, &lo, &hi);
  CHECK(lo == 4194304 && hi == 12582911);
  half.scale[2] = fb(-0.25f);   // an inverted range still gives min <= max
  z_clamp_range(half, false, enums::adreno_rb_depth_format::kDepthx16, &lo, &hi);
  CHECK(lo == 0 && hi == 32768);

  // Refusals.
  RasterState seven;
  seven.user_planes = 7;
  Stream a;
  emit_rasterizer(a.out, seven, v, c);
  CHECK(!a.out.ok() && a.words.count() == 0);
  RasterState mixed;
  mixed.user_planes = 1;
  mixed.depth_clip = false;
  Stream b;
  emit_rasterizer(b.out, mixed, v, c);
  CHECK(!b.out.ok());
  RasterContext none = c;
  none.program = nullptr;
  Stream e;
  emit_rasterizer(e.out, RasterState(), v, none);
  CHECK(!e.out.ok());
  RasterContext zero = c;
  zero.framebuffer_width = 0;
  Stream f;
  emit_rasterizer(f.out, RasterState(), v, zero);
  CHECK(!f.out.ok());

  // Screen scissor.
  Stream ss;
  emit_screen_scissor(ss.out, Rect{32, 64, 95, 127});
  const A3xxStream d = ss.decode();
  CHECK(d.reg(reg::kGrasScScreenScissorTl) == (32u | 64u << 16) && d.reg(reg::kGrasScScreenScissorBr) == (95u | 127u << 16));
  Stream bad;
  emit_screen_scissor(bad.out, Rect{10, 0, 9, 0});
  CHECK(!bad.out.ok());
  Stream bad2;
  emit_screen_scissor(bad2.out, Rect{0, 0, 0x8000, 0});
  CHECK(!bad2.out.ok());
}

void test_depth_stencil_alpha() {
  ShaderInfo fs = plain_fs();
  RasterState r;
  DepthStencilState d;
  CHECK(depth_control(d, r, fs) == 1u << 4);
  d.depth_test = true;
  d.depth_write = true;
  d.depth_func = 1;
  CHECK(depth_control(d, r, fs) == (1u << 4 | 1u << 1 | 1u << 31 | 1u << 2));
  DepthStencilState write_only;
  write_only.depth_write = true;
  CHECK(reg::kRbDepthControl_ZWriteEnable.take(depth_control(write_only, r, fs)) == 0);
  fs.discards = true;
  CHECK(depth_control(d, r, fs) == (1u << 4 | 1u << 1 | 1u << 31 | 1u << 2 | 1u << 3));
  fs = plain_fs();
  fs.depth_regid = 8;
  r.depth_clip = false;
  CHECK(depth_control(d, r, fs) == (1u << 4 | 1u << 1 | 1u << 31 | 1u << 2 | 1u << 0 | 1u << 3 | 1u << 7));
  fs = plain_fs();
  r = RasterState();
  DepthStencilState alpha;
  alpha.alpha_test = true;
  CHECK(reg::kRbDepthControl_EarlyZDisable.take(depth_control(alpha, r, fs)) == 1);

  DepthStencilState st;
  st.front = {true, 3, 1, 2, 3, 0x12, 0x34, 0x56};
  CHECK(stencil_control(st) == (1u | 4u | 3u << 8 | 1u << 11 | 2u << 14 | 3u << 17));
  st.back = {true, 4, 5, 6, 7, 0x9a, 0xbc, 0xde};
  CHECK(stencil_control(st) == (1u | 4u | 3u << 8 | 1u << 11 | 2u << 14 | 3u << 17 | 1u << 1 | 4u << 20 | 5u << 23 | 6u << 26 | 7u << 29));
  CHECK(stencil_refmask(st.front) == 0xff563412 && stencil_refmask(st.back) == 0xffdebc9a);
  CHECK(alpha_ref(fb(0.5f)) == 0x38008000 && alpha_ref(fb(1.0f)) == 0x3c00ff00 && alpha_ref(0) == 0);
  {
    Stream s;
    st.alpha_ref = fb(1.0f);
    emit_depth_stencil_alpha(s.out, st, r, fs);
    const A3xxStream dd = s.decode();
    CHECK(s.out.ok() && dd.reg(reg::kRbStencilControl) == stencil_control(st) && dd.reg(reg::kRbStencilrefmask) == 0xff563412 &&
          dd.reg(reg::kRbStencilrefmaskBf) == 0xffdebc9a && dd.reg(reg::kRbAlphaRef) == 0x3c00ff00 && dd.reg(reg::kRbDepthControl) == 1u << 4);
  }
  {
    // One-sided: the back register repeats the front values.
    DepthStencilState one;
    one.front = {true, 7, 0, 0, 2, 1, 0xff, 0x0f};
    Stream s;
    emit_depth_stencil_alpha(s.out, one, r, fs);
    CHECK(s.decode().reg(reg::kRbStencilrefmaskBf) == stencil_refmask(one.front));
  }
  DepthStencilState bad;
  bad.front.zfail = 8;
  Stream s;
  emit_depth_stencil_alpha(s.out, bad, r, fs);
  CHECK(!s.out.ok() && s.words.count() == 0);
  DepthStencilState bad2;
  bad2.depth_func = 8;
  Stream s2;
  emit_depth_stencil_alpha(s2.out, bad2, r, fs);
  CHECK(!s2.out.ok());
}

void test_render_control() {
  ShaderInfo fs = plain_fs();
  DepthStencilState d;
  RenderControlInputs in;
  CHECK(render_control(in, d, fs) == 7u << 24);
  in.gmem = true;
  in.dual_source = true;
  d.alpha_test = true;
  d.alpha_func = 4;
  fs.face_regid = 4;
  fs.frag_coord_regid = 8;
  fs.frag_coord_mask = 0x5;
  CHECK(render_control(in, d, fs) == (1u << 13 | 1u << 0 | 1u << 22 | 4u << 24 | 1u << 3 | 5u << 14));
  in = RenderControlInputs();
  in.disable_color = true;
  uint32_t v = render_control(in, DepthStencilState(), plain_fs());
  CHECK(v == (1u << 12 | 7u << 24));
  CHECK(patch_bin_width(&v, 256) && v == (1u << 12 | 7u << 24 | 8u << 4));
  uint32_t w = 0;
  CHECK(!patch_bin_width(&w, 0) && !patch_bin_width(&w, 33) && !patch_bin_width(&w, 8192) && w == 0);
  CHECK(patch_bin_width(&w, 8160) && w == 255u << 4);
}

void test_blend() {
  BlendState b;
  b.target[0].blend = true;
  b.target[0].rgb_src = enums::adreno_rb_blend_factor::kFactorSrcAlpha;
  b.target[0].rgb_dst = enums::adreno_rb_blend_factor::kFactorOneMinusSrcAlpha;
  b.target[0].alpha_src = enums::adreno_rb_blend_factor::kFactorSrcAlpha;
  b.target[0].alpha_dst = enums::adreno_rb_blend_factor::kFactorOneMinusSrcAlpha;
  b.target[0].alpha_op = 4;
  const uint32_t blended = 12u << 8 | 0xfu << 24 | 1u << 4 | 1u << 5 | 1u << 3;
  CHECK(mrt_control(b, 0, Format::R8g8b8a8Unorm) == blended);
  CHECK(mrt_blend_control(b, 0, Format::R8g8b8a8Unorm) == (6u | 7u << 8 | 6u << 16 | 4u << 21 | 7u << 24 | 1u << 29));
  CHECK(mrt_blend_control(b, 0, Format::R16g16b16a16Float) == (6u | 7u << 8 | 6u << 16 | 4u << 21 | 7u << 24));   // float: no clamp
  // No alpha: no BLEND2. Integer: ROP_COPY and the mask only, no blending.
  CHECK(mrt_control(b, 0, Format::B5g6r5Unorm) == (blended & ~(1u << 5)));
  CHECK(mrt_control(b, 0, Format::R8g8b8a8Uint) == (12u << 8 | 0xfu << 24));
  CHECK(mrt_blend_control(b, 0, Format::R8g8b8a8Uint) == (1u | 1u << 16 | 1u << 29));
  b.dither = true;
  CHECK(mrt_control(b, 0, Format::R8g8b8a8Uint) == (12u << 8 | 0xfu << 24 | 1u << 12));
  // Blending off.
  BlendState plain;
  CHECK(mrt_control(plain, 0, Format::R8g8b8a8Unorm) == (12u << 8 | 0xfu << 24));
  CHECK(mrt_blend_control(plain, 0, Format::R8g8b8a8Unorm) == (1u | 1u << 16 | 1u << 29));
  // Logic ops: XOR reads the destination, COPY_INVERTED does not; integer targets keep ROP_COPY.
  BlendState logic;
  logic.logic_op = true;
  logic.rop = enums::a3xx_rop_code::kRopXor;
  CHECK(mrt_control(logic, 0, Format::R8g8b8a8Unorm) == (6u << 8 | 0xfu << 24 | 1u << 3));
  logic.rop = enums::a3xx_rop_code::kRopCopyInverted;
  CHECK(mrt_control(logic, 0, Format::R8g8b8a8Unorm) == (3u << 8 | 0xfu << 24));
  CHECK(reg::kRbMrtControl_RopCode.take(mrt_control(logic, 0, Format::R16Uint)) == 12);
  // Partial write masks on narrow formats read the destination.
  BlendState mask;
  mask.target[1].write_mask = 0x7;
  CHECK(reg::kRbMrtControl_ReadDestEnable.take(mrt_control(mask, 1, Format::B4g4r4a4Unorm)) == 1);
  CHECK(reg::kRbMrtControl_ReadDestEnable.take(mrt_control(mask, 1, Format::B5g6r5Unorm)) == 0);   // all three channels written
  CHECK(reg::kRbMrtControl_ReadDestEnable.take(mrt_control(mask, 1, Format::R8g8b8a8Unorm)) == 0);
  mask.target[1].write_mask = 0x3;
  CHECK(reg::kRbMrtControl_ReadDestEnable.take(mrt_control(mask, 1, Format::B5g6r5Unorm)) == 1);
  CHECK(reg::kRbMrtControl_ComponentEnable.take(mrt_control(mask, 1, Format::B5g6r5Unorm)) == 0x3);
  // Unbound and depth targets.
  CHECK(mrt_control(b, 2, Format::Count) == 0 && mrt_blend_control(b, 2, Format::Count) == 0 && mrt_control(b, 0, Format::Z24x8Unorm) == 0);
  CHECK(mrt_control(b, 4, Format::R8g8b8a8Unorm) == 0);

  RenderTargetFormat targets[kMaxColourTargets];
  targets[0].format = Format::R8g8b8a8Unorm;
  targets[2].format = Format::R16Uint;
  BlendState full = b;
  full.dither = false;
  full.color[0] = fb(1.0f);
  full.color[1] = fb(0.5f);
  full.color[2] = 0;
  full.color[3] = fb(2.0f);
  Stream s;
  emit_blend(s.out, full, targets);
  const A3xxStream d = s.decode();
  CHECK(s.out.ok() && d.reg(reg::kRbMrtControl.at(0)) == blended && d.reg(reg::kRbMrtControl.at(1)) == 0 &&
        d.reg(reg::kRbMrtControl.at(2)) == (12u << 8 | 0xfu << 24) && d.reg(reg::kRbMrtControl.at(3)) == 0);
  CHECK(d.reg(reg::kRbMrtBlendControl.at(0)) == mrt_blend_control(full, 0, Format::R8g8b8a8Unorm) && d.reg(reg::kRbMrtBlendControl.at(3)) == 0);
  CHECK(d.reg(reg::kRbBlendRed) == (255u | 0x3c00u << 16) && d.reg(reg::kRbBlendGreen) == (128u | 0x3800u << 16) && d.reg(reg::kRbBlendBlue) == 0 &&
        d.reg(reg::kRbBlendAlpha) == (255u | 0x4000u << 16));
  // Refusals: factor 2 (not a factor), opcode 5, ROP 16.
  BlendState f = b;
  f.target[3].rgb_dst = 2;
  Stream s1;
  emit_blend(s1.out, f, targets);
  CHECK(!s1.out.ok() && s1.words.count() == 0);
  f = b;
  f.target[0].alpha_op = 5;
  Stream s2;
  emit_blend(s2.out, f, targets);
  CHECK(!s2.out.ok());
  f = b;
  f.rop = 16;
  Stream s3;
  emit_blend(s3.out, f, targets);
  CHECK(!s3.out.ok());
}

void put64(std::vector<uint8_t>& v, uint32_t index, uint64_t x) {
  for (uint32_t i = 0; i < 8; ++i) v[index * 8 + i] = static_cast<uint8_t>(x >> (8 * i));
}

void test_queries() {
  {
    Stream s;
    emit_query_sample(s.out, 0x80);
    const A3xxStream d = s.decode();
    CHECK(s.out.ok() && d.error.empty());
    CHECK(d.steps.size() >= 1 && d.steps[0].opcode == kOpSetConstant && d.steps[0].payload == std::vector<uint32_t>({0x80040111, 0x057c, 0x80}));
    CHECK(d.reg(reg::kRbSampleCountControl) == 2);
    const auto draws = d.packets(pkt::kOpDrawIndx);
    CHECK(draws.size() == 1 && draws[0] == std::vector<uint32_t>({0, 0x4281, 0}));
    const auto events = d.packets(pkt::kOpEventWrite);
    CHECK(events.size() == 1 && events[0][0] == 0x15);
    CHECK(d.packet_index(pkt::kOpDrawIndx) < d.packet_index(pkt::kOpEventWrite));
    CHECK(d.reg(reg::kRbbmPerfctrCtl) == 1 && d.reg(reg::kVbifPerfCntEn) == 0x1f);
    CHECK(d.write_index(reg::kRbbmPerfctrCtl) > d.packet_index(pkt::kOpEventWrite));
  }
  Stream bad;
  emit_query_sample(bad.out, 0x81);
  CHECK(!bad.out.ok() && bad.words.count() == 0);
  {
    Stream s;
    emit_query_base(s.out, 0x40000);
    const A3xxStream d = s.decode();
    CHECK(s.out.ok() && d.steps[0].opcode == pkt::kOpWaitForIdle && d.reg(reg::kCpScratchReg4) == 0x40000);
  }
  Stream b1, b2;
  emit_query_base(b1.out, 0);
  emit_query_base(b2.out, 0x40010);
  CHECK(!b1.out.ok() && !b2.out.ok());

  std::vector<uint8_t> start(128, 0), end(128, 0);
  for (uint32_t i = 0; i < 16; ++i) {
    put64(start, i, 1000 + i);
    put64(end, i, 5000 + i);
  }
  put64(start, 0, 1);
  put64(start, 4, 2);
  put64(start, 8, 3);
  put64(start, 12, 4);
  put64(end, 0, 10);
  put64(end, 4, 20);
  put64(end, 8, 30);
  put64(end, 12, 40);
  uint64_t passed = 7;
  CHECK(query_samples_passed(ConstByteView(start.data(), 128), ConstByteView(end.data(), 128), &passed) && passed == 90);
  // A counter that wrapped.
  put64(start, 0, 0xffffffffffffffffull);
  put64(end, 0, 4);
  CHECK(query_samples_passed(ConstByteView(start.data(), 128), ConstByteView(end.data(), 128), &passed) && passed == 5 + 18 + 27 + 36);
  // Truncated buffers.
  for (uint32_t n = 0; n < 128; ++n) {
    CHECK(!query_samples_passed(ConstByteView(start.data(), n), ConstByteView(end.data(), 128), &passed) && passed == 0);
    CHECK(!query_samples_passed(ConstByteView(start.data(), 128), ConstByteView(end.data(), n), &passed));
  }
}

}  // namespace

int main() {
  test_float_helpers();
  test_viewport_and_clip();
  test_rasterizer();
  test_depth_stencil_alpha();
  test_render_control();
  test_blend();
  test_queries();
  if (g_failed) {
    printf("AdrenoA3xxRasterTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA3xxRasterTest: all passed\n");
  return 0;
}
