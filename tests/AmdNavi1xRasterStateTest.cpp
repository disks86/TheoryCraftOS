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

// Host test of Navi1x.md 11.14: viewports worked by hand (scale and offset for both clip-space depth conventions, a flipped viewport, the
// depth clamp, the quantisation thresholds, the screen offset of one and of two viewports, its clamp at 8176, the guard band compared
// with the host's own IEEE arithmetic in the same order, window-space positions, scissors with and without an API scissor and the
// [0, 16384] clamp), the rasteriser registers (cull and face, polygon modes only for drawn faces, KEEP_TOGETHER, clip control, the 12.4
// sizes and their saturation, stipple, both edge rules, polygon offset per depth format), depth-stencil with one and two faces, the blend
// registers (separate alpha, masks, colour control, logic operations, alpha-to-mask, the DCC workaround) and every refusal with the
// output untouched.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRasterState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xViewport.hpp"

using namespace hardware::amd_navi1x;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t f(float v) { return __builtin_bit_cast(uint32_t, v); }

template <typename L>
uint32_t reg(const L& list, uint32_t offset) {
  const Optional<uint32_t> v = list.find(offset);
  return v ? *v : 0xBADBADu;
}

Viewport vp(float x, float y, float w, float h, float zmin = 0.0f, float zmax = 1.0f) {
  Viewport v;
  v.x = f(x);
  v.y = f(y);
  v.width = f(w);
  v.height = f(h);
  v.min_depth = f(zmin);
  v.max_depth = f(zmax);
  return v;
}

void test_quant_and_range() {
  CHECK(quant_mode_for(0) == 7 && quant_mode_for(1024) == 7 && quant_mode_for(1025) == 6 && quant_mode_for(4096) == 6 &&
        quant_mode_for(4097) == 5);
  CHECK(guard_band_range(7) == 2048 && guard_band_range(6) == 8192 && guard_band_range(5) == 32768);
  ViewportRect r;
  CHECK(viewport_rect(vp(0.5f, 0.25f, 10.0f, 10.0f), &r));
  CHECK(r.min_x == 0 && r.max_x == 11 && r.min_y == 0 && r.max_y == 11);
  CHECK(viewport_rect(vp(-10.0f, 600.0f, 20.0f, -600.0f), &r));
  CHECK(r.min_x == -10 && r.max_x == 10 && r.min_y == 0 && r.max_y == 600);
  Viewport nan = vp(0, 0, 1, 1);
  nan.width = 0x7FC00000;
  CHECK(!viewport_rect(nan, &r));
  CHECK(!viewport_rect(vp(3e9f, 0, 1, 1), &r));   // beyond int32
}

void test_single_viewport() {
  const Viewport v[] = {vp(0, 0, 1920, 1080)};
  ViewportSetup s;
  s.viewports = ArrayView<const Viewport>(v, 1);
  ViewportRegisters r;
  CHECK(viewport_registers(s, &r));
  CHECK(r.count == 7 + 10);
  CHECK(reg(r, st::kPaClVteCntl) == 0x43F);
  CHECK(reg(r, st::kPaSuVtxCntl) == (1u | 2u << 1 | 6u << 3));   // 14.10 for m = 1920
  CHECK(reg(r, st::kPaSuHardwareScreenOffset) == (60u | 33u << 16));   // 960 and 528
  CHECK(reg(r, st::kPaClVportXscale) == f(960) && reg(r, st::kPaClVportXoffset) == f(960));
  CHECK(reg(r, st::kPaClVportYscale) == f(540) && reg(r, st::kPaClVportYoffset) == f(540));
  CHECK(reg(r, st::kPaClVportZscale) == f(1) && reg(r, st::kPaClVportZoffset) == f(0));
  CHECK(reg(r, st::kPaScVportZmin0) == f(0) && reg(r, st::kPaScVportZmax0) == f(1));
  CHECK(reg(r, st::kPaScVportScissor0Tl) == 0x80000000u);
  CHECK(reg(r, st::kPaScVportScissor0Br) == (1920u | 1080u << 16));
  // Guard band: x shifted to -960..960 (t 0, s 960), y to -528..552 (t 12, s 540), range 8192.
  CHECK(reg(r, st::kPaClGbHorzClipAdj) == f(8191.0f / 960.0f));
  CHECK(reg(r, st::kPaClGbVertClipAdj) == f((8191.0f - 12.0f) / 540.0f));
  CHECK(reg(r, st::kPaClGbHorzDiscAdj) == f(1.0f + 1.0f / 1920.0f));
  CHECK(reg(r, st::kPaClGbVertDiscAdj) == f(1.0f + 1.0f / 1080.0f));
  // The four guard-band registers are written together, in order.
  CHECK(r.values[3].offset == st::kPaClGbVertClipAdj && r.values[4].offset == st::kPaClGbVertDiscAdj &&
        r.values[5].offset == st::kPaClGbHorzClipAdj && r.values[6].offset == st::kPaClGbHorzDiscAdj);

  // A wide point: the discard band grows to d / 2s but not past the clip band.
  s.max_point_line_size = f(64.0f);
  CHECK(viewport_registers(s, &r));
  CHECK(reg(r, st::kPaClGbHorzDiscAdj) == f(1.0f + 64.0f / 1920.0f));
  s.max_point_line_size = f(100000.0f);
  CHECK(viewport_registers(s, &r));
  CHECK(reg(r, st::kPaClGbHorzDiscAdj) == reg(r, st::kPaClGbHorzClipAdj));
}

void test_scissor_and_gl_depth() {
  const Viewport v[] = {vp(100, 50, 800, 600, 0.25f, 0.75f)};
  Scissor sc[1];
  sc[0].enabled = true;
  sc[0].width = 500;
  sc[0].height = 400;
  ViewportSetup s;
  s.viewports = ArrayView<const Viewport>(v, 1);
  s.scissors = ArrayView<const Scissor>(sc, 1);
  s.zero_to_one_depth = false;
  s.half_pixel_center = false;
  ViewportRegisters r;
  CHECK(viewport_registers(s, &r));
  CHECK(reg(r, st::kPaSuVtxCntl) == (2u << 1 | 7u << 3));   // 12.12 for m = 900
  CHECK(reg(r, st::kPaClVportZscale) == f(0.25f) && reg(r, st::kPaClVportZoffset) == f(0.5f));
  CHECK(reg(r, st::kPaClVportXoffset) == f(500) && reg(r, st::kPaClVportYoffset) == f(350));
  CHECK(reg(r, st::kPaSuHardwareScreenOffset) == (31u | 21u << 16));   // 496 and 336
  CHECK(reg(r, st::kPaScVportScissor0Tl) == (100u | 50u << 16 | 1u << 31));
  CHECK(reg(r, st::kPaScVportScissor0Br) == (500u | 400u << 16));
  // Range 2048: x -396..404 (t 4, s 400), y -286..314 (t 14, s 300).
  CHECK(reg(r, st::kPaClGbHorzClipAdj) == f((2047.0f - 4.0f) / 400.0f));
  CHECK(reg(r, st::kPaClGbVertClipAdj) == f((2047.0f - 14.0f) / 300.0f));

  // A scissor outside the viewport leaves an empty rectangle; a reversed depth range clamps the right way round.
  sc[0].x = 2000;
  sc[0].y = 2000;
  const Viewport reversed[] = {vp(100, 50, 800, 600, 0.75f, 0.25f)};
  s.viewports = ArrayView<const Viewport>(reversed, 1);
  CHECK(viewport_registers(s, &r));
  CHECK(reg(r, st::kPaScVportScissor0Tl) == (2000u | 2000u << 16 | 1u << 31) && reg(r, st::kPaScVportScissor0Br) == (2000u | 2000u << 16));
  CHECK(reg(r, st::kPaScVportZmin0) == f(0.25f) && reg(r, st::kPaScVportZmax0) == f(0.75f));
  CHECK(reg(r, st::kPaClVportZscale) == f(-0.25f));
  // A disabled scissor is the viewport.
  sc[0].enabled = false;
  CHECK(viewport_registers(s, &r));
  CHECK(reg(r, st::kPaScVportScissor0Br) == (900u | 650u << 16));
}

void test_multiple_and_far() {
  const Viewport v[] = {vp(0, 0, 100, 100), vp(5000, 0, 100, 100, 0.5f, 1.0f)};
  ViewportSetup s;
  s.viewports = ArrayView<const Viewport>(v, 2);
  ViewportRegisters r;
  CHECK(viewport_registers(s, &r));
  CHECK(r.count == 7 + 20);
  CHECK((reg(r, st::kPaSuVtxCntl) >> 3) == 5);   // m = 5100: 16.8
  CHECK(reg(r, st::kPaSuHardwareScreenOffset) == (159u | 3u << 16));   // union 0..5100 and 0..100: 2544 and 48
  CHECK(reg(r, st::kPaClVportXoffset + kViewportStride) == f(5050) && reg(r, st::kPaScVportZmin0 + 8) == f(0.5f));
  CHECK(reg(r, st::kPaScVportScissor0Br + 8) == (5100u | 100u << 16) && reg(r, st::kPaScVportScissor0Tl + 8) == (5000u | 1u << 31));
  // x shifted -2544..2556 (t 6, s 2550), range 32768.
  CHECK(reg(r, st::kPaClGbHorzClipAdj) == f((32767.0f - 6.0f) / 2550.0f));

  // A viewport past the scissor range: the offset clamps at 8176 and the scissor is empty at 16384.
  const Viewport far[] = {vp(20000, 0, 100, 100)};
  s.viewports = ArrayView<const Viewport>(far, 1);
  CHECK(viewport_registers(s, &r));
  CHECK(reg(r, st::kPaSuHardwareScreenOffset) == (511u | 3u << 16));
  CHECK(reg(r, st::kPaScVportScissor0Tl) == (16384u | 1u << 31) && reg(r, st::kPaScVportScissor0Br) == (16384u | 100u << 16));

  // Window-space positions: no transform, 16.8.
  const Viewport small[] = {vp(0, 0, 64, 64)};
  s.viewports = ArrayView<const Viewport>(small, 1);
  s.window_space = true;
  CHECK(viewport_registers(s, &r));
  CHECK(reg(r, st::kPaClVteCntl) == 0x300 && (reg(r, st::kPaSuVtxCntl) >> 3) == 5);

  // An empty axis uses s = 0.5.
  const GuardBand g = guard_band({0, 0, 0, 10}, 7, f(1.0f));
  CHECK(g.clip_x == f(2047.0f / 0.5f) && g.discard_x == f(2.0f));
  CHECK(g.clip_y == f((2047.0f - 5.0f) / 5.0f));
}

void test_viewport_refusals() {
  ViewportRegisters sentinel;
  sentinel.count = 99;
  const auto refused = [&](const ViewportSetup& s) {
    ViewportRegisters r = sentinel;
    return !viewport_registers(s, &r) && r.count == 99;
  };
  ViewportSetup s;
  CHECK(refused(s));   // no viewport
  Viewport many[17];
  for (Viewport& v : many) v = vp(0, 0, 10, 10);
  s.viewports = ArrayView<const Viewport>(many, 17);
  CHECK(refused(s));
  s.viewports = ArrayView<const Viewport>(many, 16);
  ViewportRegisters full;
  CHECK(viewport_registers(s, &full) && full.count == 7 + 160);
  const Scissor sc[2] = {};
  s.viewports = ArrayView<const Viewport>(many, 1);
  s.scissors = ArrayView<const Scissor>(sc, 2);
  CHECK(refused(s));
  Scissor negative[1];
  negative[0].enabled = true;
  negative[0].width = -1;
  s.scissors = ArrayView<const Scissor>(negative, 1);
  CHECK(refused(s));
  s.scissors = {};
  Viewport bad = vp(0, 0, 10, 10);
  bad.x = 0x7F800000;   // infinity
  s.viewports = ArrayView<const Viewport>(&bad, 1);
  CHECK(refused(s));
  bad = vp(0, 0, 10, 10);
  bad.max_depth = 0x7FC00000;
  CHECK(refused(s));
  bad = vp(0, 0, 10, 10, -3e38f, 3e38f);   // the depth range overflows
  CHECK(refused(s));
  s.viewports = ArrayView<const Viewport>(many, 1);
  s.max_point_line_size = f(-1.0f);
  CHECK(refused(s));
  s.max_point_line_size = 0x7FC00000;
  CHECK(refused(s));
  CHECK(!viewport_registers(s, nullptr));
}

void test_raster() {
  RasterRegisters r;
  CHECK(raster_registers(RasterSetup{}, &r));
  CHECK(r.count == 8);
  CHECK(reg(r, st::kPaSuScModeCntl) == (1u << 19));
  CHECK(reg(r, st::kPaClClipCntl) == (1u << 19 | 1u << 24));
  CHECK(reg(r, st::kPaSuPointSize) == 0x00080008 && reg(r, st::kPaSuPointMinmax) == 0x00080008);
  CHECK(reg(r, st::kPaSuLineCntl) == 8 && reg(r, st::kPaScLineStipple) == 0);
  CHECK(reg(r, st::kPaScModeCntl0) == 0x22);
  CHECK(reg(r, st::kPaScEdgerule) == 0xAA959A6A);
  CHECK(edge_rule(true) == 0xAAAAA95A);
  CHECK(!r.find(st::kPaSuPolyOffsetClamp));

  // Back faces culled: only the front face's mode counts.
  RasterSetup s;
  s.cull = CullMode::kBack;
  s.front_clockwise = true;
  s.front_mode = PolygonMode::kPoint;
  s.back_mode = PolygonMode::kLine;
  s.flat_first_vertex = true;
  CHECK(raster_registers(s, &r));
  CHECK(reg(r, st::kPaSuScModeCntl) == (2u | 4u | 1u << 3 | 0u << 5 | 1u << 8 | 1u << 24));
  s.cull = CullMode::kFront;
  s.front_mode = PolygonMode::kLine;
  s.back_mode = PolygonMode::kFill;
  CHECK(raster_registers(s, &r));
  CHECK(reg(r, st::kPaSuScModeCntl) == (1u | 4u));
  s.cull = CullMode::kFrontAndBack;
  s.back_mode = PolygonMode::kPoint;
  s.perpendicular_msaa_lines = true;
  CHECK(raster_registers(s, &r));
  CHECK(reg(r, st::kPaSuScModeCntl) == (3u | 4u | 1u << 24));

  // Clip control.
  RasterSetup c;
  c.zero_to_one_depth = false;
  c.depth_clip = false;
  c.rasterizer_discard = true;
  c.clip_planes = 0x3F;
  c.window_space = true;
  CHECK(raster_registers(c, &r));
  CHECK(reg(r, st::kPaClClipCntl) == (0x3Fu | 1u << 16 | 1u << 22 | 1u << 24 | 1u << 26 | 1u << 27));

  // Sizes in 12.4 of the half size.
  CHECK(half_size_12_4(f(4.5f)) == 36 && half_size_12_4(f(10000.0f)) == 0xFFFF && half_size_12_4(f(-1.0f)) == 0);
  CHECK(half_size_12_4(0x7FC00000) == 0 && half_size_12_4(f(0.0625f)) == 0 && half_size_12_4(f(0.125f)) == 1);
  RasterSetup p;
  p.point_size = f(4.5f);
  p.point_size_per_vertex = true;
  p.line_width = f(2.5f);
  p.line_stipple = true;
  p.stipple_pattern = 0xAAAA;
  p.stipple_factor = 3;
  p.msaa = true;
  p.bottom_left_rule = true;
  CHECK(raster_registers(p, &r));
  CHECK(reg(r, st::kPaSuPointSize) == (36u | 36u << 16) && reg(r, st::kPaSuPointMinmax) == (0u | 0x8000u << 16));
  CHECK(reg(r, st::kPaSuLineCntl) == 20 && reg(r, st::kPaScLineStipple) == (0xAAAAu | 2u << 16));
  CHECK(reg(r, st::kPaScModeCntl0) == (1u | 2u | 4u | 0x20u) && reg(r, st::kPaScEdgerule) == 0xAAAAA95A);
  p.stipple_factor = 256;
  CHECK(raster_registers(p, &r));
  CHECK(reg(r, st::kPaScLineStipple) == (0xAAAAu | 255u << 16));

  // Polygon offset by depth format.
  RasterSetup o;
  o.offset_front = o.offset_back = true;
  o.offset_slope = f(2.0f);
  o.offset_units = f(1.5f);
  o.offset_clamp = f(0.5f);
  o.depth_format = DepthFormat::kUnorm16;
  CHECK(raster_registers(o, &r));
  CHECK(r.count == 14);
  CHECK(reg(r, st::kPaSuScModeCntl) == (1u << 11 | 1u << 12 | 1u << 19));
  CHECK(reg(r, st::kPaSuPolyOffsetDbFmtCntl) == 0xF0 && reg(r, st::kPaSuPolyOffsetClamp) == f(0.5f));
  CHECK(reg(r, st::kPaSuPolyOffsetFrontScale) == f(32.0f) && reg(r, st::kPaSuPolyOffsetBackScale) == f(32.0f));
  CHECK(reg(r, st::kPaSuPolyOffsetFrontOffset) == f(6.0f) && reg(r, st::kPaSuPolyOffsetBackOffset) == f(6.0f));
  o.depth_format = DepthFormat::kUnorm24;
  CHECK(raster_registers(o, &r));
  CHECK(reg(r, st::kPaSuPolyOffsetDbFmtCntl) == 0xE8 && reg(r, st::kPaSuPolyOffsetFrontOffset) == f(3.0f));
  o.depth_format = DepthFormat::kFloat32;
  CHECK(raster_registers(o, &r));
  CHECK(reg(r, st::kPaSuPolyOffsetDbFmtCntl) == (0xE9u | 1u << 8) && reg(r, st::kPaSuPolyOffsetFrontOffset) == f(1.5f));

  // Refusals.
  const auto refused = [](const RasterSetup& s) {
    RasterRegisters out;
    out.count = 77;
    return !raster_registers(s, &out) && out.count == 77;
  };
  RasterSetup b;
  b.clip_planes = 0x40;
  CHECK(refused(b));
  b = {};
  b.stipple_factor = 0;
  CHECK(refused(b));
  b.stipple_factor = 257;
  CHECK(refused(b));
  b = {};
  b.stipple_pattern = 0x10000;
  CHECK(refused(b));
  b = {};
  b.offset_points_lines = true;   // no depth format
  CHECK(refused(b));
  b = {};
  b.line_width = 0x7FC00000;
  CHECK(refused(b));
  b = {};
  b.point_size = 0x7F800000;
  CHECK(refused(b));
  b = {};
  b.offset_slope = 0xFF800000;
  CHECK(refused(b));
  b = {};
  b.depth_format = DepthFormat::kUnorm16;
  b.offset_slope = f(3e38f);   // × 16 overflows
  CHECK(refused(b));
  b = {};
  b.cull = static_cast<CullMode>(4);
  CHECK(refused(b));
  b = {};
  b.front_mode = static_cast<PolygonMode>(3);
  CHECK(refused(b));
  b = {};
  b.depth_format = static_cast<DepthFormat>(4);
  CHECK(refused(b));
  CHECK(!raster_registers(RasterSetup{}, nullptr));
}

void test_depth_stencil() {
  namespace cf = st::en::CompareFrag;
  namespace so = st::en::StencilOp;
  DepthStencilSetup s;
  s.depth_test = s.depth_write = true;
  s.depth_func = cf::kFragLess;
  s.depth_bounds = true;
  s.bounds_min = f(0.1f);
  s.bounds_max = f(0.9f);
  s.stencil = true;
  s.two_sided = true;
  s.front = {cf::kFragAlways, so::kStencilKeep, so::kStencilReplaceTest, so::kStencilZero, 0x55, 0xF0, 0x0F};
  s.back = {cf::kFragEqual, so::kStencilInvert, so::kStencilAddWrap, so::kStencilSubClamp, 0x12, 0x34, 0x56};
  DepthStencilRegisters r;
  CHECK(depth_stencil_registers(s, &r));
  CHECK(r.count == 6);
  CHECK(reg(r, st::kDbDepthControl) == (1u | 2u | 4u | 8u | 1u << 4 | 1u << 7 | 7u << 8 | 2u << 20));
  CHECK(reg(r, st::kDbStencilControl) == (0u | 3u << 4 | 1u << 8 | 7u << 12 | 8u << 16 | 6u << 20));
  CHECK(reg(r, st::kDbStencilrefmask) == (0x55u | 0xF0u << 8 | 0x0Fu << 16 | 1u << 24));
  CHECK(reg(r, st::kDbStencilrefmaskBf) == (0x12u | 0x34u << 8 | 0x56u << 16 | 1u << 24));
  CHECK(reg(r, st::kDbDepthBoundsMin) == f(0.1f) && reg(r, st::kDbDepthBoundsMax) == f(0.9f));

  // One-sided: the back face repeats the front; a depth write without the test writes nothing.
  s.two_sided = false;
  s.depth_test = false;
  CHECK(depth_stencil_registers(s, &r));
  CHECK(reg(r, st::kDbDepthControl) == (1u | 8u | 1u << 4 | 7u << 8 | 7u << 20));
  CHECK(reg(r, st::kDbStencilControl) == (0u | 3u << 4 | 1u << 8 | 0u << 12 | 3u << 16 | 1u << 20));
  CHECK(reg(r, st::kDbStencilrefmaskBf) == reg(r, st::kDbStencilrefmask));

  const auto refused = [](const DepthStencilSetup& d) {
    DepthStencilRegisters out;
    out.count = 55;
    return !depth_stencil_registers(d, &out) && out.count == 55;
  };
  DepthStencilSetup b;
  b.depth_func = 8;
  CHECK(refused(b));
  b = {};
  b.front.func = 8;
  CHECK(refused(b));
  b = {};
  b.two_sided = true;
  b.back.depth_fail = 16;
  CHECK(refused(b));
  b = {};
  b.front.reference = 256;
  CHECK(refused(b));
  b = {};
  b.front.write_mask = 0x100;
  CHECK(refused(b));
  b = {};
  b.bounds_max = 0x7FC00000;
  CHECK(refused(b));
  b = {};
  b.back.func = 9;   // ignored without two-sided stencil
  CHECK(!refused(b));
}

void test_blend() {
  namespace bo = st::en::BlendOp;
  BlendSetup s;
  BlendTarget& t0 = s.targets[0];
  t0.enable = true;
  t0.color_src = t0.alpha_src = bo::kBlendSrcAlpha;
  t0.color_dst = t0.alpha_dst = bo::kBlendOneMinusSrcAlpha;
  t0.write_mask = 0xF;
  t0.shader_components = 0xF;
  BlendTarget& t1 = s.targets[1];
  t1.enable = true;
  t1.color_src = bo::kBlendOne;
  t1.color_dst = bo::kBlendZero;
  t1.alpha_src = bo::kBlendZero;
  t1.alpha_dst = bo::kBlendOne;
  t1.alpha_func = st::en::CombFunc::kCombSrcMinusDst;
  t1.write_mask = 0xF;
  t1.shader_components = 0x7;
  s.targets[2].write_mask = 0x3;
  s.targets[2].shader_components = 0x3;
  s.constant[0] = f(1.0f);
  s.constant[3] = f(0.5f);
  s.alpha_to_mask = true;
  s.samples_log2 = 1;
  BlendRegisters r;
  CHECK(blend_registers(s, &r));
  CHECK(r.count == 17);
  CHECK(reg(r, st::kCbBlend0Control) == 0x40000504);
  CHECK(reg(r, st::kCbBlend0Control + 4) == 0x61200001);
  CHECK(reg(r, st::kCbBlend0Control + 8) == 0 && reg(r, st::kCbBlend0Control + 28) == 0);
  CHECK(reg(r, st::kCbBlendRed) == f(1.0f) && reg(r, st::kCbBlendGreen) == 0 && reg(r, st::kCbBlendAlpha) == f(0.5f));
  CHECK(reg(r, st::kCbTargetMask) == 0x3FF && reg(r, st::kCbShaderMask) == 0x37F);
  CHECK(reg(r, st::kCbColorControl) == 0x00CC0010);
  CHECK(reg(r, st::kDbAlphaToMask) == 0x18701);
  CHECK(reg(r, st::kCbDccControl) == 0x419);

  // Logic operation, no blending, single sample.
  BlendSetup l;
  l.targets[0].write_mask = 0xF;
  l.logic_op_enable = true;
  l.logic_op = 6;   // XOR
  l.alpha_to_mask_dither = false;
  CHECK(blend_registers(l, &r));
  CHECK(reg(r, st::kCbColorControl) == (0x66u << 16 | 1u << 4) && reg(r, st::kDbAlphaToMask) == 0xAA00);
  CHECK(reg(r, st::kCbDccControl) == 0x418);
  l.samples_log2 = 3;   // multisampled with a logic operation on a written target
  CHECK(blend_registers(l, &r));
  CHECK(reg(r, st::kCbDccControl) == 0x419);
  // Nothing written: MODE disable; blending on an unwritten target does not trigger the workaround.
  BlendSetup none;
  none.targets[4].enable = true;
  none.samples_log2 = 2;
  CHECK(blend_registers(none, &r));
  CHECK(reg(r, st::kCbColorControl) == 0x00CC0000 && reg(r, st::kCbDccControl) == 0x418);
  CHECK(reg(r, st::kCbBlend0Control + 16) == (0x40000000u | 1u));

  const auto refused = [](const BlendSetup& b) {
    BlendRegisters out;
    out.count = 33;
    return !blend_registers(b, &out) && out.count == 33;
  };
  BlendSetup b;
  b.targets[3].enable = true;
  b.targets[3].color_src = 21;
  CHECK(refused(b));
  b = {};
  b.targets[0].enable = true;
  b.targets[0].alpha_func = 5;
  CHECK(refused(b));
  b = {};
  b.targets[0].color_src = 31;   // ignored while the target does not blend
  CHECK(!refused(b));
  b = {};
  b.targets[7].write_mask = 0x10;
  CHECK(refused(b));
  b = {};
  b.targets[7].shader_components = 0x10;
  CHECK(refused(b));
  b = {};
  b.logic_op = 16;
  CHECK(refused(b));
  b = {};
  b.samples_log2 = 5;
  CHECK(refused(b));
}

}  // namespace

int main() {
  test_quant_and_range();
  test_single_viewport();
  test_scissor_and_gl_depth();
  test_multiple_and_far();
  test_viewport_refusals();
  test_raster();
  test_depth_stencil();
  test_blend();
  if (g_failed != 0) {
    printf("AmdNavi1xRasterStateTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xRasterStateTest: all checks passed\n");
  return 0;
}
