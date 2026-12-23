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

// Surfaces and samplers of the Sandy Bridge unit (Gen6SandyBridge.md 11.6, 11.7, 11.11, 16): SURFACE_STATE for textures (2D, arrays,
// cubes, 3D, mip ranges), render targets (cube faces, 3D slices, the multisample height quirk), level images as 2D surfaces, buffers
// and the null surface; binding tables and the pixel shader's binding layout; SAMPLER_STATE fields and SAMPLER_BORDER_COLOR_STATE in
// all six representations with the swizzles per base format; refusals of bad views and the rollback of a full state buffer.
#include "FakeIntelGen6Batch.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6StateTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Surface.hpp"

using namespace hardware::intel_gen6;
using namespace gen6_batch_test;
using hardware::intel_mem::MemStatus;

namespace {

namespace tcm = state::texture_coordinate_mode;

std::vector<uint32_t> dwords(const Packet& p) {
  std::vector<uint32_t> out;
  for (uint32_t i = 0; i < p.size(); ++i) out.push_back(p[i]);
  return out;
}

SurfaceLayout make(SurfaceDesc d) {
  SurfaceLayout l;
  CHECK(compute_layout(d, &l) == LayoutError::Ok);
  return l;
}

SurfaceDesc color(uint32_t w, uint32_t h, uint32_t levels = 1, uint32_t layers = 1, TileMode t = TileMode::Y,
                  uint16_t fmt = format::kR8g8b8a8Unorm) {
  SurfaceDesc d;
  d.format = fmt;
  d.width = w;
  d.height = h;
  d.levels = levels;
  d.layers = layers;
  d.tiling = t;
  return d;
}

void test_texture() {
  const SurfaceLayout l = make(color(256, 128, 4, 3));
  TextureView v;
  v.layout = &l;
  v.address = 0x100000;
  Packet p = Packet::structure(1);
  CHECK(texture_surface(v, &p) == MemStatus::Ok);
  const uint32_t d3 = 1u | 2u | ((l.row_pitch - 1u) << 3) | (2u << 21);
  CHECK(same(dwords(p), {(1u << 29) | (0xC7u << 18), 0x100000, (3u << 2) | (255u << 6) | (127u << 19), d3, 0,
                         l.vertical_alignment << 24}));
  // A sub-range: levels 1..2 of layers 1..2, viewed as sRGB (same size).
  v.base_level = 1;
  v.levels = 2;
  v.base_layer = 1;
  v.layers = 2;
  v.format = 0x0C8;   // R8G8B8A8_UNORM_SRGB
  CHECK(texture_surface(v, &p) == MemStatus::Ok);
  CHECK(p[0] == ((1u << 29) | (0xC8u << 18)) && p[2] == ((1u << 2) | (255u << 6) | (127u << 19)));
  CHECK((p[3] >> 21) == 1u && p[4] == ((1u << 28) | (1u << 17)));
  // Cube: all faces on; 3D: Depth is the depth; linear: untiled; X tiling: X walk.
  SurfaceDesc cd = color(64, 64, 1, 1);
  cd.dim = SurfaceDim::Cube;
  const SurfaceLayout cube = make(cd);
  TextureView cv;
  cv.layout = &cube;
  CHECK(texture_surface(cv, &p) == MemStatus::Ok && (p[0] >> 29) == 3u && (p[0] & 0x3Fu) == 0x3Fu);
  SurfaceDesc vd = color(32, 32, 1, 1);
  vd.dim = SurfaceDim::D3;
  vd.depth = 16;
  const SurfaceLayout vol = make(vd);
  TextureView vv;
  vv.layout = &vol;
  CHECK(texture_surface(vv, &p) == MemStatus::Ok && (p[0] >> 29) == 2u && (p[3] >> 21) == 15u);
  const SurfaceLayout lin = make(color(64, 4, 1, 1, TileMode::Linear));
  TextureView lv;
  lv.layout = &lin;
  lv.address = 0x1040;   // untiled surfaces need no page alignment
  CHECK(texture_surface(lv, &p) == MemStatus::Ok && (p[3] & 3u) == 0 && p[1] == 0x1040);
  const SurfaceLayout xt = make(color(64, 4, 1, 1, TileMode::X));
  TextureView xv;
  xv.layout = &xt;
  CHECK(texture_surface(xv, &p) == MemStatus::Ok && (p[3] & 3u) == 2u);
  // 4x multisampled.
  SurfaceDesc md = color(64, 64);
  md.samples = 4;
  const SurfaceLayout ms = make(md);
  TextureView mv;
  mv.layout = &ms;
  CHECK(texture_surface(mv, &p) == MemStatus::Ok && ((p[4] >> 4) & 7u) == 2u);
  // Refusals.
  Packet keep = p;
  TextureView bad = v;
  bad.levels = 4;   // 1 + 4 > 4
  CHECK(texture_surface(bad, &p) == MemStatus::BadArgument && p[4] == keep[4]);
  bad = v;
  bad.layers = 3;
  CHECK(texture_surface(bad, &p) == MemStatus::BadArgument);
  bad = v;
  bad.format = format::kR16Unorm;   // two bytes: not the same size
  CHECK(texture_surface(bad, &p) == MemStatus::BadArgument);
  bad = v;
  bad.format = 0x1FF;               // unknown
  CHECK(texture_surface(bad, &p) == MemStatus::BadArgument);
  bad = v;
  bad.address = 0x100800;           // tiled: page aligned
  CHECK(texture_surface(bad, &p) == MemStatus::BadArgument);
  bad = v;
  bad.address = (uint64_t{1} << 32) - 4096;   // does not fit below 4 GiB
  CHECK(texture_surface(bad, &p) == MemStatus::BadArgument);
  bad.layout = nullptr;
  CHECK(texture_surface(bad, &p) == MemStatus::BadArgument);
  // Depth needs an explicit format; R24_UNORM_X8_TYPELESS samples D24.
  SurfaceDesc dd;
  dd.usage = SurfaceUsage::Depth;
  dd.depth_format = DepthFormat::D24UnormX8;
  dd.width = 64;
  dd.height = 64;
  const SurfaceLayout depth = make(dd);
  TextureView dv;
  dv.layout = &depth;
  CHECK(texture_surface(dv, &p) == MemStatus::BadArgument);
  dv.format = format::kR24UnormX8Typeless;
  CHECK(texture_surface(dv, &p) == MemStatus::Ok && ((p[0] >> 18) & 0x1FFu) == format::kR24UnormX8Typeless);
  // Stencil (W tiled) and HiZ cannot be bound.
  SurfaceDesc sd;
  sd.usage = SurfaceUsage::Stencil;
  sd.tiling = TileMode::W;
  sd.width = 64;
  sd.height = 64;
  const SurfaceLayout stencil = make(sd);
  TextureView sv;
  sv.layout = &stencil;
  sv.format = format::kR8Unorm;
  CHECK(texture_surface(sv, &p) == MemStatus::BadArgument);
}

void test_render_target() {
  const SurfaceLayout l = make(color(256, 128, 2, 4));
  RenderTargetView v;
  v.layout = &l;
  v.address = 0x200000;
  v.level = 1;
  v.base_layer = 2;
  v.layers = 2;
  v.read_write = true;
  Packet p = Packet::structure(1);
  CHECK(render_target_surface(v, &p) == MemStatus::Ok);
  CHECK(same(dwords(p), {(1u << 29) | (0xC7u << 18) | (1u << 8), 0x200000, (1u << 2) | (255u << 6) | (127u << 19),
                         1u | 2u | ((l.row_pitch - 1u) << 3) | (3u << 21), (2u << 17) | (1u << 8), l.vertical_alignment << 24}));
  // A cube face is bound as a layer of a 2D array of 6.
  SurfaceDesc cd = color(64, 64);
  cd.dim = SurfaceDim::Cube;
  const SurfaceLayout cube = make(cd);
  RenderTargetView cv;
  cv.layout = &cube;
  cv.base_layer = 5;
  CHECK(render_target_surface(cv, &p) == MemStatus::Ok && (p[0] >> 29) == 1u && (p[3] >> 21) == 5u && ((p[4] >> 17) & 0x7FFu) == 5u);
  cv.base_layer = 6;
  CHECK(render_target_surface(cv, &p) == MemStatus::BadArgument);
  // 3D: slices of the level.
  SurfaceDesc vd = color(32, 32, 2);
  vd.dim = SurfaceDim::D3;
  vd.depth = 8;
  const SurfaceLayout vol = make(vd);
  RenderTargetView vv;
  vv.layout = &vol;
  vv.level = 1;
  vv.base_layer = 3;
  CHECK(render_target_surface(vv, &p) == MemStatus::Ok && (p[3] >> 21) == 3u);
  vv.base_layer = 4;   // level 1 has 4 slices
  CHECK(render_target_surface(vv, &p) == MemStatus::BadArgument);
  // Quirk: 4x with height % 4 == 1 is programmed one row taller.
  SurfaceDesc md = color(64, 61);
  md.samples = 4;
  const SurfaceLayout ms = make(md);
  RenderTargetView mv;
  mv.layout = &ms;
  CHECK(render_target_surface(mv, &p) == MemStatus::Ok && (p[2] >> 19) == 61u && ((p[4] >> 4) & 7u) == 2u);
  md.height = 62;
  const SurfaceLayout ms2 = make(md);
  mv.layout = &ms2;
  CHECK(render_target_surface(mv, &p) == MemStatus::Ok && (p[2] >> 19) == 61u);
  // Formats that cannot be rendered to: BC1 (a compressed layout).
  const SurfaceLayout bc = make(color(64, 64, 1, 1, TileMode::Y, format::kBc1Unorm));
  RenderTargetView bv;
  bv.layout = &bc;
  CHECK(render_target_surface(bv, &p) == MemStatus::BadArgument);
  RenderTargetView none = v;
  none.layers = 0;
  CHECK(render_target_surface(none, &p) == MemStatus::BadArgument);
  none = v;
  none.level = 2;
  CHECK(render_target_surface(none, &p) == MemStatus::BadArgument);
}

void test_image_and_buffer() {
  // Level 2 of a 256 x 256 RGBA8 surface sits right of level 1, below level 0: offsets in tiles plus x/y within.
  const SurfaceLayout l = make(color(256, 256, 4));
  Packet p = Packet::structure(1);
  ImageAddress a;
  CHECK(image_address(l, 2, 0, &a));
  CHECK(image_as_2d_surface(l, 0x400000, 2, 0, 0xFFFF, &p) == MemStatus::Ok);
  CHECK(p[1] == 0x400000u + a.offset && (p[2] >> 6 & 0x1FFFu) == 63u && (p[2] >> 19) == 63u);
  CHECK(((p[5] >> 25) & 0x7Fu) == a.x_elements / 4u && ((p[5] >> 20) & 0xFu) == a.y_rows / 2u);
  CHECK(image_as_2d_surface(l, 0x400000, 4, 0, 0xFFFF, &p) == MemStatus::BadArgument);
  SurfaceDesc md = color(64, 64);
  md.samples = 4;
  const SurfaceLayout ms = make(md);
  CHECK(image_as_2d_surface(ms, 0x400000, 0, 0, 0xFFFF, &p) == MemStatus::BadArgument);   // multisampled

  BufferView b;
  b.address = 0x10004;
  b.entries = 0x1234567;
  b.pitch = 16;
  b.format = format::kR32g32b32a32Float;
  CHECK(buffer_surface(b, &p) == MemStatus::Ok);
  const uint32_t n = 0x1234566;
  CHECK(same(dwords(p), {(4u << 29), 0x10004, ((n & 0x7Fu) << 6) | (((n >> 7) & 0x1FFFu) << 19), (15u << 3) | (((n >> 20) & 0x7Fu) << 21),
                         0, 0}));
  b.entries = 1u << 27;
  CHECK(buffer_surface(b, &p) == MemStatus::Ok && (p[3] >> 21) == 0x7Fu);
  b.entries = (1u << 27) + 1;
  CHECK(buffer_surface(b, &p) == MemStatus::BadArgument);
  b.entries = 1;
  b.pitch = 2049;
  CHECK(buffer_surface(b, &p) == MemStatus::BadArgument);
  b.pitch = 4;
  b.address = 0x10002;
  CHECK(buffer_surface(b, &p) == MemStatus::BadArgument);
  b.address = 0x10000;
  b.format = 0x1FF;
  CHECK(buffer_surface(b, &p) == MemStatus::BadArgument);

  CHECK(null_surface(800, 600, &p) == MemStatus::Ok &&
        same(dwords(p), {(7u << 29) | (0xD7u << 18), 0, (799u << 6) | (599u << 19), 3u, 0, 0}));
  CHECK(null_surface(0, 600, &p) == MemStatus::BadArgument && null_surface(8193, 1, &p) == MemStatus::BadArgument);
}

void test_binding_tables() {
  std::vector<uint32_t> space(256, 0xCCCCCCCCu);
  StateBuffer s(ArrayView<uint32_t>(space.data(), space.size()));
  Packet n = Packet::structure(1);
  CHECK(null_surface(4, 4, &n) == MemStatus::Ok);
  CHECK(s.allocate(1, 4));
  uint32_t at = 0;
  CHECK(write_surface(s, n, &at) == MemStatus::Ok && at == 32 && space[8] == n[0]);
  Packet short_packet = Packet::structure(4);
  CHECK(write_surface(s, short_packet, &at) == MemStatus::BadArgument);
  const uint32_t surfaces[3] = {32, 64, 0x7FE0};
  CHECK(write_binding_table(s, ArrayView<const uint32_t>(surfaces), &at) == MemStatus::Ok && at == 64);
  CHECK(space[16] == 32 && space[17] == 64 && space[18] == 0x7FE0);
  const uint32_t misaligned[1] = {48};
  CHECK(write_binding_table(s, ArrayView<const uint32_t>(misaligned), &at) == MemStatus::BadArgument);
  CHECK(write_binding_table(s, ArrayView<const uint32_t>(), &at) == MemStatus::BadArgument);
  std::vector<uint32_t> many(256, 32);
  CHECK(write_binding_table(s, ArrayView<const uint32_t>(many.data(), many.size()), &at) == MemStatus::BadArgument);
  CHECK(write_binding_table(s, ArrayView<const uint32_t>(many.data(), 240), &at) == MemStatus::NoSpace);

  PsBindingLayout b;
  CHECK(ps_binding_layout(0, 2, 1, &b) && b.render_targets == 1 && b.texture_base == 1 && b.constant_base == 3 && b.total == 4);
  CHECK(ps_binding_layout(8, 16, 2, &b) && b.texture_base == 8 && b.constant_base == 24 && b.total == 26);
  CHECK(!ps_binding_layout(9, 0, 0, &b) && !ps_binding_layout(8, 247, 1, &b) && ps_binding_layout(8, 246, 1, &b) && b.total == 255);
}

void test_border_colors() {
  Packet p = Packet::structure(1);
  BorderColor c;
  c.rgba[0] = 1.0f;
  c.rgba[1] = 0.5f;
  c.rgba[2] = -0.5f;
  c.rgba[3] = 0.25f;
  CHECK(border_color_state(c, &p) == MemStatus::Ok && p.size() == 12);
  CHECK(p[0] == (255u | (128u << 8) | (0u << 16) | (64u << 24)));
  CHECK(p[1] == 0x3F800000u && p[2] == 0x3F000000u && p[3] == 0xBF000000u && p[4] == 0x3E800000u);
  CHECK(p[5] == (0x3C00u | (0x3800u << 16)) && p[6] == (0xB800u | (0x3400u << 16)));
  CHECK(p[7] == (65535u | (32768u << 16)) && p[8] == (0u | (16384u << 16)));
  const uint32_t s_half = 16384u, s_neg = 0x10000u - 16384u, s_q = 8192u;   // round(0.5 * 32767) = 16384; 0.25 -> 8192
  CHECK(p[9] == (32767u | (s_half << 16)) && p[10] == (s_neg | (s_q << 16)));
  // snorm8 = snorm16 >> 8: 127, 64, -64, 32.
  CHECK(p[11] == (127u | (64u << 8) | (0xC0u << 16) | (32u << 24)));
  // Swizzles per base format.
  struct Case {
    BorderSwizzle s;
    float r, g, b, a;
  };
  const Case cases[] = {{BorderSwizzle::Rgb, 1, 0.5f, -0.5f, 1},       {BorderSwizzle::Alpha, 0, 0, 0, 0.25f},
                        {BorderSwizzle::Luminance, 1, 1, 1, 1},         {BorderSwizzle::LuminanceAlpha, 1, 1, 1, 0.25f},
                        {BorderSwizzle::Intensity, 1, 1, 1, 1},         {BorderSwizzle::Depth, 1, 1, 1, 1}};
  for (const Case& k : cases) {
    BorderColor sw = c;
    sw.swizzle = k.s;
    CHECK(border_color_state(sw, &p) == MemStatus::Ok);
    CHECK(p[1] == float_bits(k.r) && p[2] == float_bits(k.g) && p[3] == float_bits(k.b) && p[4] == float_bits(k.a));
  }
  // Out-of-range values clamp in the normalized forms and stay as given in the float forms.
  BorderColor big;
  big.rgba[0] = 4.0f;
  big.rgba[1] = -4.0f;
  CHECK(border_color_state(big, &p) == MemStatus::Ok && (p[0] & 0xFFFFu) == 0x00FFu && p[1] == 0x40800000u && (p[5] & 0xFFFFu) == 0x4400u);
  CHECK((p[9] >> 16) == (0x10000u - 32767u) && ((p[11] >> 8) & 0xFFu) == 0x80u);   // -32767 >> 8 = -128
  BorderColor nan;
  nan.rgba[2] = __builtin_nanf("");
  CHECK(border_color_state(nan, &p) == MemStatus::BadArgument);
}

void test_samplers() {
  Packet p = Packet::structure(1);
  SamplerDesc d;
  CHECK(sampler_state(d, 0x40, &p) == MemStatus::Ok);
  const uint32_t rounding = (0x3Fu << 13);
  CHECK(same(dwords(p), {(1u << 14) | (1u << 17) | (1u << 28), (832u << 12), 0x40, rounding}));
  // Anisotropic 16x, trilinear, wraps, bias, LOD range, base level, shadow compare, non-normalized.
  d.max_anisotropy = 16;
  d.mip = MipFilter::Linear;
  d.wrap_s = tcm::kMirror;
  d.wrap_t = tcm::kClampBorder;
  d.wrap_r = tcm::kMirrorOnce;
  d.lod_bias = -1.5f;
  d.min_lod = 1.25f;
  d.max_lod = 20.0f;
  d.base_level = 3;
  d.compare = true;
  d.compare_function = state::x3d_compare_function::kLess;
  d.non_normalized = true;
  CHECK(sampler_state(d, 0x80, &p) == MemStatus::Ok);
  CHECK(p[0] == (2u | ((0x800u - 96u) << 3) | (2u << 14) | (2u << 17) | (3u << 20) | (6u << 22) | (1u << 28)));
  CHECK(p[1] == (5u | (4u << 3) | (1u << 6) | (832u << 12) | (80u << 22)) && p[2] == 0x80);
  CHECK(p[3] == (1u | rounding | (7u << 19)));
  // Ratios 2:1 .. 16:1 -> 0..7; 3x rounds down to 2:1; 1x is not anisotropic.
  const uint32_t ratio[17] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7};
  for (uint32_t a = 2; a <= 16; ++a) {
    SamplerDesc s;
    s.max_anisotropy = a;
    CHECK(sampler_state(s, 0, &p) == MemStatus::Ok && ((p[3] >> 19) & 7u) == ratio[a] && ((p[0] >> 14) & 7u) == 2u);
  }
  // Nearest magnification with linear minification: not equal, rounding per filter; anisotropy only on the linear one.
  SamplerDesc mixed;
  mixed.mag = TexelFilter::Nearest;
  mixed.max_anisotropy = 4;
  CHECK(sampler_state(mixed, 0, &p) == MemStatus::Ok && ((p[0] >> 14) & 7u) == 2u && ((p[0] >> 17) & 7u) == 0u && (p[0] >> 27 & 1u) == 1u);
  CHECK((p[3] & rounding) == ((1u << 13) | (1u << 15) | (1u << 17)));
  // Cubes force CUBE (seamless) or CLAMP; 1D forces T to WRAP.
  SamplerDesc cube;
  cube.target = SamplerTarget::Cube;
  cube.wrap_s = tcm::kMirror;
  CHECK(sampler_state(cube, 0, &p) == MemStatus::Ok && (p[1] & 0x1FFu) == (3u | (3u << 3) | (3u << 6)));
  cube.seamless_cube = false;
  CHECK(sampler_state(cube, 0, &p) == MemStatus::Ok && (p[1] & 0x1FFu) == (2u | (2u << 3) | (2u << 6)));
  SamplerDesc d1;
  d1.target = SamplerTarget::D1;
  d1.wrap_t = tcm::kClamp;
  CHECK(sampler_state(d1, 0, &p) == MemStatus::Ok && ((p[1] >> 3) & 7u) == 0u);
  // Bias clamps to -16..15 (s4.6: -1024..960).
  SamplerDesc bias;
  bias.lod_bias = -40;
  CHECK(sampler_state(bias, 0, &p) == MemStatus::Ok && ((p[0] >> 3) & 0x7FFu) == 0x400u);
  bias.lod_bias = 40;
  CHECK(sampler_state(bias, 0, &p) == MemStatus::Ok && ((p[0] >> 3) & 0x7FFu) == 960u);
  // Refusals.
  SamplerDesc bad;
  bad.wrap_s = tcm::kCube;
  CHECK(sampler_state(bad, 0, &p) == MemStatus::BadArgument);
  bad = SamplerDesc{};
  bad.wrap_r = 6;
  CHECK(sampler_state(bad, 0, &p) == MemStatus::BadArgument);
  bad = SamplerDesc{};
  bad.max_anisotropy = 17;
  CHECK(sampler_state(bad, 0, &p) == MemStatus::BadArgument);
  bad.max_anisotropy = 0;
  CHECK(sampler_state(bad, 0, &p) == MemStatus::BadArgument);
  bad = SamplerDesc{};
  bad.base_level = 14;
  CHECK(sampler_state(bad, 0, &p) == MemStatus::BadArgument);
  bad = SamplerDesc{};
  bad.min_lod = __builtin_nanf("");
  CHECK(sampler_state(bad, 0, &p) == MemStatus::BadArgument);
  CHECK(sampler_state(SamplerDesc{}, 0x50, &p) == MemStatus::BadArgument);   // border colour 32-byte aligned

  // The array: border colours first (each 32-aligned), then the samplers pointing at them.
  std::vector<uint32_t> space(112, 0xCCCCCCCCu);
  StateBuffer s(ArrayView<uint32_t>(space.data(), space.size()));
  SamplerDesc two[2];
  two[1].border.rgba[0] = 1.0f;
  uint32_t at = 0;
  CHECK(write_samplers(s, ArrayView<const SamplerDesc>(two), &at) == MemStatus::Ok && at == 128);
  CHECK(space[32 + 2] == 0 && space[32 + 4 + 2] == 64 && space[16 + 1] == 0x3F800000u);
  CHECK(s.used_bytes() == 160);
  // Not enough room: nothing kept.
  CHECK(write_samplers(s, ArrayView<const SamplerDesc>(two), &at) == MemStatus::Ok);   // 64 + 64 + 32 = 160 more
  CHECK(s.used_bytes() == 320);
  const uint32_t before = s.used_bytes();
  CHECK(write_samplers(s, ArrayView<const SamplerDesc>(two), &at) == MemStatus::NoSpace && s.used_bytes() == before);
  SamplerDesc broken[2];
  broken[1].wrap_s = 7;
  CHECK(write_samplers(s, ArrayView<const SamplerDesc>(broken), &at) == MemStatus::BadArgument && s.used_bytes() == before);
  SamplerDesc many[17];
  CHECK(write_samplers(s, ArrayView<const SamplerDesc>(many), &at) == MemStatus::BadArgument);
}

}  // namespace

int main() {
  test_texture();
  test_render_target();
  test_image_and_buffer();
  test_binding_tables();
  test_border_colors();
  test_samplers();
  if (g_failed) {
    printf("IntelGen6SurfaceTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen6SurfaceTest: all passed\n");
  return 0;
}
