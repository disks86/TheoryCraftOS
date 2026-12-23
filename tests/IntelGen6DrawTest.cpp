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

// The draw state of the Sandy Bridge unit (Gen6SandyBridge.md 11.4): the viewport matrix and the guard band computation (with its
// erratum), viewport, scissor, blend, colour-calculator and depth/stencil objects, the pointer commands, multisampling, and the exact
// dwords of 3DSTATE_CLIP, the constants, 3DSTATE_VS with its PIPE_CONTROL, the three 3DSTATE_GS cases, 3DSTATE_SF with the read-length
// erratum and the attribute table, 3DSTATE_WM with its kernel-pointer rules, and the remaining state; refusals write nothing.
#include <math.h>
#include "FakeIntelGen6Batch.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Draw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6StateTables.hpp"

using namespace hardware::intel_gen6;
using namespace gen6_batch_test;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

namespace {

constexpr uint64_t kScratch = 0x20000;
const std::vector<uint32_t> kPreamble = {0x7A000002, 0x00100002, 0, 0, 0x7A000002, 0x00004000, 0x00020004, 0};
const TierLimits& gt1() { return tier_limits(Tier::Gt1); }

bool near(float a, float b) { return fabsf(a - b) < 1e-3f; }
float as_float(uint32_t bits) { return __builtin_bit_cast(float, bits); }

struct State {
  explicit State(uint32_t dwords = 4096) : space(dwords, 0xCCCCCCCCu), buffer(ArrayView<uint32_t>(space.data(), space.size())) {}
  std::vector<uint32_t> space;
  StateBuffer buffer;
};

void test_viewport_math() {
  const Viewport v{0, 0, 800, 600, 0, 1};
  ViewportTransform t = viewport_transform(v, ApiMode::OpenGl, false, 600);
  CHECK(t.m00 == 400 && t.m11 == 300 && t.m22 == 0.5f && t.m30 == 400 && t.m31 == 300 && t.m32 == 0.5f);
  t = viewport_transform(v, ApiMode::Direct3d, false, 600);
  CHECK(t.m22 == 1.0f && t.m32 == 0.0f);
  const Viewport off{100, 50, 200, 100, 0.25f, 0.75f};
  t = viewport_transform(off, ApiMode::OpenGl, true, 600);
  CHECK(t.m11 == -50 && t.m31 == 600 - 100 && t.m30 == 200 && t.m22 == 0.25f && t.m32 == 0.5f);

  // Guard band for the full 800 x 600 framebuffer: a 16384 square centred on (400, 300), in units of the half-size.
  t = viewport_transform(v, ApiMode::OpenGl, false, 600);
  GuardBand g = guard_band(t, 0, 0, 800, 600);
  CHECK(near(g.x_min, -20.48f) && near(g.x_max, 20.48f) && near(g.y_min, -8192.0f / 300) && near(g.y_max, 8192.0f / 300));
  // The y flip: the same band, minimum and maximum swapped back into order.
  const ViewportTransform flipped = viewport_transform(v, ApiMode::OpenGl, true, 600);
  GuardBand gf = guard_band(flipped, 0, 0, 800, 600);
  CHECK(gf.y_min < gf.y_max && near(gf.y_min, g.y_min) && near(gf.y_max, g.y_max));
  // A viewport larger than the framebuffer widens the render area: centre (1000, 300).
  const Viewport wide{0, 0, 2000, 600, 0, 1};
  t = viewport_transform(wide, ApiMode::OpenGl, false, 600);
  g = guard_band(t, 0, 0, 800, 600);
  CHECK(near(g.x_min, (1000.0f - 8192 - 1000) / 1000) && near(g.x_max, 8.192f));
  // An off-centre viewport.
  t = viewport_transform(off, ApiMode::OpenGl, false, 600);
  g = guard_band(t, 0, 0, 800, 600);
  CHECK(near(g.x_min, (400.0f - 8192 - 200) / 100) && near(g.x_max, (400.0f + 8192 - 200) / 100));
  CHECK(near(g.y_min, (300.0f - 8192 - 100) / 50) && near(g.y_max, (300.0f + 8192 - 100) / 50));
  // Erratum: odd dimensions use the viewport itself.
  g = guard_band(t, 0, 0, 801, 600);
  CHECK(g.x_min == -1 && g.x_max == 1 && g.y_min == -1 && g.y_max == 1);
  g = guard_band(t, 1, 0, 800, 600);
  CHECK(g.x_min == -1 && g.y_max == 1);
  // Nothing drawn.
  ViewportTransform zero = t;
  zero.m11 = 0;
  g = guard_band(zero, 0, 0, 800, 600);
  CHECK(g.x_min == 0 && g.x_max == 0 && g.y_min == 0 && g.y_max == 0);
}

void test_viewport_state() {
  State s;
  const Viewport vps[2] = {{0, 0, 800, 600, 0, 1}, {10, 20, 100, 50, 0.9f, 0.1f}};
  ViewportSet set;
  set.viewports = ArrayView<const Viewport>(vps);
  set.framebuffer_width = 800;
  set.framebuffer_height = 600;
  ViewportPointers p;
  CHECK(write_viewports(s.buffer, set, &p) == MemStatus::Ok && p.cc == 0 && p.sf == 32 && p.clip == 96);
  CHECK(as_float(s.space[0]) == 0 && as_float(s.space[1]) == 1);
  CHECK(as_float(s.space[2]) == 0.1f && as_float(s.space[3]) == 0.9f);    // CC_VIEWPORT holds the ordered range
  CHECK(as_float(s.space[8]) == 400 && as_float(s.space[9]) == 300 && as_float(s.space[11]) == 400 && as_float(s.space[13]) == 0.5f);
  CHECK(s.space[14] == 0 && s.space[15] == 0);                             // SF_VIEWPORT's two spare dwords
  CHECK(as_float(s.space[16]) == 50 && as_float(s.space[19]) == 60);       // second viewport: m00, m30
  CHECK(near(as_float(s.space[24]), -20.48f) && near(as_float(s.space[25]), 20.48f));
  Buffer b;
  CHECK(emit_viewport_pointers(b.writer, p) == MemStatus::Ok && same(b.written(), {0x780D1C02, 96, 32, 0}));
  // Refusals: no viewport, 17, a zero width, NaN, a framebuffer of 0 or above 8192; a full buffer keeps nothing.
  ViewportSet bad = set;
  bad.viewports = ArrayView<const Viewport>();
  CHECK(write_viewports(s.buffer, bad, &p) == MemStatus::BadArgument);
  Viewport many[17] = {};
  for (Viewport& v : many) v = vps[0];
  bad.viewports = ArrayView<const Viewport>(many);
  CHECK(write_viewports(s.buffer, bad, &p) == MemStatus::BadArgument);
  Viewport z = vps[0];
  z.width = 0;
  bad.viewports = ArrayView<const Viewport>(&z, 1);
  CHECK(write_viewports(s.buffer, bad, &p) == MemStatus::BadArgument);
  z = vps[0];
  z.min_depth = __builtin_nanf("");
  CHECK(write_viewports(s.buffer, bad, &p) == MemStatus::BadArgument);
  bad = set;
  bad.framebuffer_width = 8193;
  CHECK(write_viewports(s.buffer, bad, &p) == MemStatus::BadArgument);
  State tight(30);   // room for the CC and SF arrays but not the clip array
  const uint32_t before = tight.buffer.used_bytes();
  CHECK(write_viewports(tight.buffer, set, &p) == MemStatus::NoSpace && tight.buffer.used_bytes() == before);
}

void test_scissor() {
  State s;
  const Scissor list[4] = {{false, 0, 0, 0, 0}, {true, 10, 20, 100, 50}, {true, 700, 580, 200, 100}, {true, 5, 5, 0, 10}};
  uint32_t offset = 0;
  CHECK(write_scissors(s.buffer, ArrayView<const Scissor>(list), 800, 600, &offset) == MemStatus::Ok && offset == 0);
  CHECK(s.space[0] == 0 && s.space[1] == (799u | (599u << 16)));            // off: the full framebuffer
  CHECK(s.space[2] == (10u | (20u << 16)) && s.space[3] == (109u | (69u << 16)));   // inclusive maxima
  CHECK(s.space[4] == (700u | (580u << 16)) && s.space[5] == (799u | (599u << 16)));   // clipped
  CHECK(s.space[6] == (1u | (1u << 16)) && s.space[7] == 0);                // empty: minimum above maximum
  const Scissor outside{true, 900, 0, 10, 10};
  CHECK(s.buffer.allocate(1, 4));
  CHECK(write_scissors(s.buffer, ArrayView<const Scissor>(&outside, 1), 800, 600, &offset) == MemStatus::Ok && offset == 64);
  CHECK(s.space[16] == 0x10001u && s.space[17] == 0);
  Buffer b;
  CHECK(emit_scissor_pointers(b.writer, 64) == MemStatus::Ok && same(b.written(), {0x780F0000, 64}));
  Buffer c;
  CHECK(emit_scissor_pointers(c.writer, 32) == MemStatus::BadArgument && c.untouched());
  CHECK(write_scissors(s.buffer, ArrayView<const Scissor>(), 800, 600, &offset) == MemStatus::BadArgument);
}

void test_cc_objects() {
  State s;
  uint32_t offset = 1;
  // No targets: one entry, ONE / ZERO / ADD for colour and alpha.
  CHECK(write_blend(s.buffer, BlendDesc{}, &offset) == MemStatus::Ok && offset == 0 && s.space[0] == 0x00188031u && s.space[1] == 0);
  BlendTarget t[2];
  t[0].blend = true;
  t[0].source = state::x3d_color_buffer_blend_factor::kSrcAlpha;
  t[0].destination = state::x3d_color_buffer_blend_factor::kInvSrcAlpha;
  t[0].function = state::x3d_color_buffer_blend_function::kAdd;
  t[0].write_disable = 0xA;   // green and alpha
  t[1].independent_alpha = true;
  t[1].source_alpha = state::x3d_color_buffer_blend_factor::kZero;
  t[1].destination_alpha = state::x3d_color_buffer_blend_factor::kOne;
  t[1].alpha_function = state::x3d_color_buffer_blend_function::kMax;
  t[1].logic_op = true;
  t[1].logic_function = state::x3d_logic_op_function::kXor;
  BlendDesc d;
  d.targets = ArrayView<const BlendTarget>(t);
  d.alpha_test = true;
  d.alpha_test_function = state::x3d_compare_function::kGreater;
  d.alpha_to_coverage = true;
  CHECK(write_blend(s.buffer, d, &offset) == MemStatus::Ok && offset == 64);
  // Entry 0: blend on, SRC_ALPHA (3) / INV_SRC_ALPHA (19), alpha factors follow the colour ones.
  CHECK(s.space[16] == (0x80000000u | 19u | (3u << 5) | (19u << 15) | (3u << 20)));
  CHECK(s.space[17] == (0x0A000000u | (1u << 16) | (5u << 13) | (1u << 31)));   // write disables, alpha test GREATER, alpha to coverage
  // Entry 1: independent alpha ZERO / ONE / MAX, logic op XOR.
  CHECK(s.space[18] == (17u | (1u << 5) | (1u << 15) | (17u << 20) | (4u << 26) | (1u << 30)));
  CHECK(s.space[19] == ((6u << 18) | (1u << 22) | (1u << 16) | (5u << 13) | (1u << 31)));
  BlendTarget bad;
  bad.source = 11;   // not a factor
  d.targets = ArrayView<const BlendTarget>(&bad, 1);
  const uint32_t used = s.buffer.used_bytes();
  CHECK(write_blend(s.buffer, d, &offset) == MemStatus::BadArgument && s.buffer.used_bytes() == used);
  BlendTarget nine[9];
  d.targets = ArrayView<const BlendTarget>(nine);
  CHECK(write_blend(s.buffer, d, &offset) == MemStatus::BadArgument);

  ColorCalcDesc cc;
  cc.stencil_reference = 0x12;
  cc.back_stencil_reference = 0x34;
  cc.alpha_reference = 0.5f;
  cc.blend_constant[2] = 1.0f;
  CHECK(write_color_calc(s.buffer, cc, &offset) == MemStatus::Ok && offset == 128);
  CHECK(s.space[32] == (1u | (0x34u << 16) | (0x12u << 24)) && s.space[33] == 0x3F000000u && s.space[36] == 0x3F800000u);
  cc.blend_constant[0] = __builtin_inff();
  CHECK(write_color_calc(s.buffer, cc, &offset) == MemStatus::BadArgument);

  DepthStencilDesc ds;
  ds.depth_test = true;
  ds.depth_write = true;
  ds.depth_function = state::x3d_compare_function::kLess;
  CHECK(write_depth_stencil(s.buffer, ds, &offset) == MemStatus::Ok && offset == 192);
  CHECK(s.space[48] == 0 && s.space[49] == 0xFFFF0000u && s.space[50] == 0x94000000u);
  ds.stencil_test = true;
  ds.stencil_write = true;
  ds.double_sided = true;
  ds.front = StencilFace{state::x3d_compare_function::kEqual, 1, 2, 3, 0x0F, 0xF0};
  ds.back = StencilFace{state::x3d_compare_function::kNever, 7, 6, 5, 0x11, 0x22};
  CHECK(write_depth_stencil(s.buffer, ds, &offset) == MemStatus::Ok && offset == 256);
  CHECK(s.space[64] == ((1u << 31) | (3u << 28) | (1u << 25) | (2u << 22) | (3u << 19) | (1u << 18) | (1u << 15) | (1u << 12) |
                        (7u << 9) | (6u << 6) | (5u << 3)));
  CHECK(s.space[65] == (0x22u | (0x11u << 8) | (0xF0u << 16) | (0x0Fu << 24)));
  ds.back.pass = 8;
  CHECK(write_depth_stencil(s.buffer, ds, &offset) == MemStatus::BadArgument);

  Buffer b;
  CcPointers p{0x40, 0x80, 0xC0, true, false, true};
  CHECK(emit_cc_pointers(b.writer, p) == MemStatus::Ok && same(b.written(), {0x780E0002, 0x41, 0x80, 0xC1}));
  Buffer c;
  p.blend = 0x60;   // 64-byte alignment
  CHECK(emit_cc_pointers(c.writer, p) == MemStatus::BadArgument && c.untouched());
  Buffer e;
  StagePointers sp{0x20, 0x40, 0x60, true, true, true};
  CHECK(emit_binding_table_pointers(e.writer, sp) == MemStatus::Ok && emit_sampler_pointers(e.writer, sp) == MemStatus::Ok);
  CHECK(same(e.written(), {0x78011302, 0x20, 0x40, 0x60, 0x78021302, 0x20, 0x40, 0x60}));
  Buffer f;
  sp.gs_changed = false;
  sp.vs = 0x30;
  CHECK(emit_binding_table_pointers(f.writer, sp) == MemStatus::BadArgument && f.untouched());
  sp.vs = 0x20;
  CHECK(emit_binding_table_pointers(f.writer, sp) == MemStatus::Ok && f.space[0] == 0x78011102u);
}

void test_multisample() {
  Buffer a;
  CHECK(emit_multisample(a.writer, 1, 1) == MemStatus::Ok && same(a.written(), {0x790D0001, 0, 0, 0x78180000, 1}));
  Buffer b;
  CHECK(emit_multisample(b.writer, 4, 0xF) == MemStatus::Ok && same(b.written(), {0x790D0001, 4, 0xAE2AE662, 0x78180000, 0xF}));
  Buffer c;
  CHECK(emit_multisample(c.writer, 2, 3) == MemStatus::BadArgument && emit_multisample(c.writer, 1, 3) == MemStatus::BadArgument &&
        c.untouched());
  every_short_writer(kMultisampleDwords, [](IntelMemCommandWriter& w) { return emit_multisample(w, 4, 5); });
  CHECK(multisample_rasterization(1, true) == 0 && multisample_rasterization(4, true) == 3 && multisample_rasterization(4, false) == 0);
}

void test_clip_constants() {
  ClipDesc d;
  Buffer a;
  CHECK(emit_clip(a.writer, d) == MemStatus::Ok && same(a.written(), {0x78120002, 0x400, 0x8C000026, 0x0003FFC0}));
  d.mode = ApiMode::Direct3d;
  d.depth_clip = false;
  d.user_clip_distances = 0x5;
  d.provoking = ProvokingVertex::First;
  d.viewport_count = 16;
  d.reject_all = true;
  d.non_perspective_barycentrics = true;
  Buffer b;
  CHECK(emit_clip(b.writer, d) == MemStatus::Ok &&
        same(b.written(), {0x78120002, 0x400, 0x80000000u | (1u << 30) | (1u << 26) | (5u << 16) | (3u << 13) | (1u << 8) | 1u,
                           0x0003FFC0 | 15u}));
  d.enabled = false;
  Buffer c;
  CHECK(emit_clip(c.writer, d) == MemStatus::Ok && same(c.written(), {0x78120002, 0, 0, 0}));
  d.viewport_count = 0;
  Buffer e;
  CHECK(emit_clip(e.writer, d) == MemStatus::BadArgument && e.untouched());
  CHECK(provoking_selects(ProvokingVertex::First).triangle_fan == 1 && provoking_selects(ProvokingVertex::First).triangle_strip_list == 0);
  CHECK(provoking_selects(ProvokingVertex::Last).triangle_strip_list == 2 && provoking_selects(ProvokingVertex::Last).line_strip_list == 1);

  Buffer f;
  CHECK(emit_constants(f.writer, Stage::Vertex, 0x40, 64) == MemStatus::Ok && same(f.written(), {0x78151003, 0x41, 0, 0, 0}));
  Buffer g;
  CHECK(emit_constants(g.writer, Stage::Pixel, 0x1000, 1024) == MemStatus::Ok && same(g.written(), {0x78171003, 0x101F, 0, 0, 0}));
  Buffer h;
  CHECK(emit_constants(h.writer, Stage::Geometry, 0, 0) == MemStatus::Ok && same(h.written(), {0x78160003, 0, 0, 0, 0}));
  Buffer i;
  CHECK(emit_constants(i.writer, Stage::Pixel, 0x40, 48) == MemStatus::BadArgument && emit_constants(i.writer, Stage::Pixel, 0x40, 1056) ==
        MemStatus::BadArgument && emit_constants(i.writer, Stage::Pixel, 0x50, 32) == MemStatus::BadArgument && i.untouched());
}

void test_scratch() {
  uint32_t f = 9;
  CHECK(scratch_field(Scratch{}, 24, &f) && f == 0);
  CHECK(scratch_field(Scratch{1024, 0x100000, 24 * 1024}, 24, &f) && f == 0);
  CHECK(scratch_field(Scratch{2u << 20, 0x100000, 24ull * (2u << 20)}, 24, &f) && f == 11);
  CHECK(scratch_field(Scratch{8192, 0x100400, 24 * 8192}, 24, &f) && f == 3);
  CHECK(!scratch_field(Scratch{3000, 0x100000, 1u << 20}, 24, &f));          // not a power of two
  CHECK(!scratch_field(Scratch{512, 0x100000, 1u << 20}, 24, &f));           // below 1 KiB
  CHECK(!scratch_field(Scratch{4u << 20, 0x100000, 1ull << 32}, 1, &f));     // above 2 MiB
  CHECK(!scratch_field(Scratch{1024, 0x100200, 1u << 20}, 24, &f));          // base 1 KiB aligned
  CHECK(!scratch_field(Scratch{1024, 0x100000, 23 * 1024}, 24, &f));         // too small for the threads
  CHECK(!scratch_field(Scratch{0, 0x100000, 0}, 24, &f));                    // a base without a size
}

void test_vs_gs() {
  VsDesc vs;
  vs.kernel = 0x40;
  vs.binding_table_entries = 4;
  vs.urb_read_length = 2;
  Buffer a;
  CHECK(emit_vs(a.writer, gt1(), vs, kScratch) == MemStatus::Ok &&
        same(a.written(), cat(cat({0x78100004, 0x40, 0x00100000, 0, 0x00101000, 0x2E000401}, kPreamble), {0x7A000002, 0x2804, 0, 0})));
  every_short_writer(kVsDwords, [&](IntelMemCommandWriter& w) { return emit_vs(w, gt1(), vs, kScratch); });
  VsDesc gt2_vs = vs;
  gt2_vs.alternate_float_mode = true;
  gt2_vs.scratch = Scratch{2048, 0x400000, 60 * 2048};
  Buffer b;
  CHECK(emit_vs(b.writer, tier_limits(Tier::Gt2), gt2_vs, kScratch) == MemStatus::Ok && b.space[2] == (0x00100000u | (1u << 16)) &&
        b.space[3] == (0x400000u | 1u) && b.space[5] == ((59u << 25) | 0x401u));
  VsDesc off;
  off.enabled = false;
  Buffer c;
  CHECK(emit_vs(c.writer, gt1(), off, kScratch) == MemStatus::Ok && c.space[5] == 0 && c.space[1] == 0 && c.writer.count() == kVsDwords);
  VsDesc bad = vs;
  bad.kernel = 0x48;
  Buffer d;
  CHECK(emit_vs(d.writer, gt1(), bad, kScratch) == MemStatus::BadArgument && d.untouched());
  bad = vs;
  bad.binding_table_entries = 256;
  CHECK(emit_vs(d.writer, gt1(), bad, kScratch) == MemStatus::BadArgument);
  bad = vs;
  bad.grf_start = 32;
  CHECK(emit_vs(d.writer, gt1(), bad, kScratch) == MemStatus::BadArgument);
  bad = vs;
  bad.urb_read_length = 0;
  CHECK(emit_vs(d.writer, gt1(), bad, kScratch) == MemStatus::BadArgument && d.untouched());

  GsDesc none;
  Buffer e;
  CHECK(emit_gs(e.writer, gt1(), none) == MemStatus::Ok && same(e.written(), {0x78110005, 0, 0, 0, 1, 0x500, 0}));
  GsDesc user;
  user.kind = GsKind::User;
  user.kernel = 0x80;
  user.binding_table_entries = 2;
  user.grf_start = 3;
  user.writes_stream_output = true;
  user.stream_output_active = true;
  Buffer f;
  CHECK(emit_gs(f.writer, gt1(), user) == MemStatus::Ok &&
        same(f.written(), {0x78110005, 0x80, 0xC0080000, 0, 0x803, 0x28000700, 0x50008000}));
  user.stream_output_active = false;
  Buffer g;
  CHECK(emit_gs(g.writer, gt1(), user) == MemStatus::Ok && g.space[6] == 0x40008000u);   // no SVBI payload without stream output
  GsDesc so;
  so.kind = GsKind::StreamOutput;
  so.kernel = 0x100;
  so.binding_table_entries = 4;
  so.grf_start = 9;   // forced to 2
  so.vertices_per_primitive = 3;
  Buffer h;
  CHECK(emit_gs(h.writer, gt1(), so) == MemStatus::Ok &&
        same(h.written(), {0x78110005, 0x100, 0xC0100000, 0, 0x802, 0x28000700, 0x18038000}));
  so.vertices_per_primitive = 4;
  Buffer i;
  CHECK(emit_gs(i.writer, gt1(), so) == MemStatus::BadArgument && i.untouched());
  user.grf_start = 16;   // the GS field has 4 bits
  CHECK(emit_gs(i.writer, gt1(), user) == MemStatus::BadArgument && i.untouched());
}

void test_sf() {
  // The read window: from half the first slot used to the highest selected source, not the VUE size (erratum).
  SfPlan plan;
  const SfInput a[4] = {{SfInput::Source::Vue, 4, 0xF, false, false},
                        {SfInput::Source::TwoSided, 5, 0xF, false, false},
                        {SfInput::Source::Missing, 30, 0xF, false, false},
                        {SfInput::Source::Vue, 7, 0xF, false, false}};
  CHECK(plan_sf_inputs(ArrayView<const SfInput>(a), &plan) && plan.read_offset == 2 && plan.read_length == 2);
  CHECK(plan.source[0] == 0 && plan.source[1] == 1 && plan.source[2] == 0 && plan.source[3] == 3);
  const SfInput b[2] = {{SfInput::Source::Vue, 3, 0xF, false, false}, {SfInput::Source::TwoSided, 6, 0xF, false, false}};
  CHECK(plan_sf_inputs(ArrayView<const SfInput>(b), &plan) && plan.read_offset == 1 && plan.read_length == 3);   // 6 - 2 + 1 = 5
  const SfInput header[2] = {{SfInput::Source::Header, 0, 0x2, false, false}, {SfInput::Source::Vue, 9, 0xF, false, false}};
  CHECK(plan_sf_inputs(ArrayView<const SfInput>(header), &plan) && plan.read_offset == 0 && plan.read_length == 5);
  CHECK(plan_sf_inputs(ArrayView<const SfInput>(), &plan) && plan.read_offset == 0 && plan.read_length == 1);
  const SfInput far[2] = {{SfInput::Source::Vue, 0, 0xF, false, false}, {SfInput::Source::TwoSided, 31, 0xF, false, false}};
  CHECK(!plan_sf_inputs(ArrayView<const SfInput>(far), &plan));   // the back colour would be source 32

  SfInput in[2] = {{SfInput::Source::Vue, 2, 0xF, true, false}, {SfInput::Source::TwoSided, 3, 0xF, false, false}};
  SfDesc d;
  d.inputs = ArrayView<const SfInput>(in);
  std::vector<uint32_t> want(20, 0);
  want[0] = 0x78130012;
  want[1] = 0x00A01010;
  want[2] = 0x403;
  want[3] = 0x22010800;
  want[4] = 0x4C004808;
  want[8] = 0x00410000;
  want[17] = 1;
  Buffer s;
  CHECK(emit_sf(s.writer, d) == MemStatus::Ok && same(s.written(), want));
  every_short_writer(kSfDwords, [&](IntelMemCommandWriter& w) { return emit_sf(w, d); });
  // Missing and header inputs, point sprites, depth offset, 4x, wide lines and points, culling and fill modes.
  SfInput more[3] = {{SfInput::Source::Missing, 0, 0xF, false, true},
                     {SfInput::Source::Header, 0, 0x2, false, false},
                     {SfInput::Source::Vue, 1, 0xF, true, true}};
  SfDesc e;
  e.inputs = ArrayView<const SfInput>(more);
  e.point_sprite_origin_lower_left = true;
  e.front_ccw = false;
  e.front_fill = FillMode::Wireframe;
  e.back_fill = FillMode::Point;
  e.cull = CullMode::Back;
  e.depth_offset_solid = true;
  e.depth_offset_constant = 1.5f;
  e.depth_offset_scale = 2.0f;
  e.depth_offset_clamp = 0.25f;
  e.line_width = 2.5f;
  e.antialiasing = true;
  e.samples = 4;
  e.point_width = 300.0f;   // clamped to 255.875
  e.point_width_from_state = false;
  e.provoking = ProvokingVertex::First;
  Buffer t;
  CHECK(emit_sf(t.writer, e) == MemStatus::Ok);
  CHECK(t.space[1] == ((3u << 22) | (1u << 21) | (1u << 20) | (1u << 11)));   // offset 0, length 1 (sources 0 and 1)
  CHECK(t.space[2] == ((1u << 1) | (2u << 3) | (1u << 5) | (1u << 9) | (1u << 10)));
  CHECK(t.space[3] == ((3u << 8) | (1u << 11) | (1u << 16) | (320u << 18) | (3u << 29) | (1u << 31)));
  CHECK(t.space[4] == (2047u | (1u << 14) | (1u << 25)));
  CHECK(as_float(t.space[5]) == 3.0f && as_float(t.space[6]) == 2.0f && as_float(t.space[7]) == 0.25f);
  // Missing: all components overridden from the primitive ID; header: x, z, w overridden to 0, source 0; Vue slot 1: source 1.
  CHECK(t.space[8] == ((0xF000u | (3u << 9)) | ((0xD000u) << 16)) && t.space[9] == 1u);
  CHECK(t.space[16] == 0x5 && t.space[17] == 0x4);
  SfDesc bad = d;
  bad.line_end_cap = 4;
  Buffer u;
  CHECK(emit_sf(u.writer, bad) == MemStatus::BadArgument && u.untouched());
  bad = d;
  bad.samples = 8;
  CHECK(emit_sf(u.writer, bad) == MemStatus::BadArgument);
  bad = d;
  bad.point_width = -1;
  CHECK(emit_sf(u.writer, bad) == MemStatus::BadArgument && u.untouched());
}

void test_wm() {
  // The kernel-pointer table for every combination of widths.
  const PsKernel k8{true, 0x100, 1}, k16{true, 0x200, 2}, k32{true, 0x300, 3};
  struct Case {
    bool a, b, c;
    uint32_t s0, s1, s2;
  };
  const Case cases[] = {{true, false, false, 0x100, 0, 0}, {false, true, false, 0x200, 0, 0}, {false, false, true, 0x300, 0, 0},
                        {true, true, false, 0x100, 0, 0x200}, {true, false, true, 0x100, 0x300, 0},
                        {false, true, true, 0, 0x300, 0x200}, {true, true, true, 0x100, 0x300, 0x200}, {false, false, false, 0, 0, 0}};
  for (const Case& c : cases) {
    WmDesc d;
    if (c.a) d.simd8 = k8;
    if (c.b) d.simd16 = k16;
    if (c.c) d.simd32 = k32;
    const WmKernelSlots s = wm_kernel_slots(d);
    CHECK(s.slot[0].offset == c.s0 && s.slot[1].offset == c.s1 && s.slot[2].offset == c.s2);
  }
  WmDesc d;
  d.simd8 = PsKernel{true, 0x200, 2};
  d.simd16 = PsKernel{true, 0x400, 3};
  d.writable_render_target = true;
  d.binding_table_entries = 3;
  d.sf_outputs = 2;
  d.barycentric_modes = 1;
  Buffer a;
  CHECK(emit_wm(a.writer, gt1(), d) == MemStatus::Ok &&
        same(a.written(), {0x78140007, 0x200, 0xC0000, 0, 0x80020003, 0x4E084003, 0x00200600, 0, 0x400}));
  every_short_writer(kWmDwords, [&](IntelMemCommandWriter& w) { return emit_wm(w, gt1(), d); });
  // Nothing to do: no dispatch, but the thread count stays non-zero.
  WmDesc idle = d;
  idle.writable_render_target = false;
  Buffer b;
  CHECK(emit_wm(b.writer, gt1(), idle) == MemStatus::Ok && (b.space[5] & (1u << 19)) == 0 && (b.space[5] >> 25) == 39);
  // Kills pixel: discard, alpha test, alpha to coverage, sample mask; each enables dispatch.
  for (int k = 0; k < 4; ++k) {
    WmDesc kill = idle;
    kill.discards = k == 0;
    kill.alpha_test = k == 1;
    kill.alpha_to_coverage = k == 2;
    kill.writes_sample_mask = k == 3;
    Buffer c;
    CHECK(emit_wm(c.writer, gt1(), kill) == MemStatus::Ok && (c.space[5] & (1u << 22)) != 0 && (c.space[5] & (1u << 19)) != 0);
    CHECK(((c.space[5] >> 9) & 1u) == (k == 3 ? 1u : 0u));   // oMask present
  }
  // 4x: ON_PATTERN, per pixel; per-sample shading: per sample with the sample offset.
  WmDesc ms = d;
  ms.samples = 4;
  Buffer e;
  CHECK(emit_wm(e.writer, gt1(), ms) == MemStatus::Ok && (e.space[6] & 7u) == ((3u << 1) | 1u));
  ms.per_sample_shading = true;
  Buffer f;
  CHECK(emit_wm(f.writer, gt1(), ms) == MemStatus::Ok && (f.space[6] & 7u) == (3u << 1) && ((f.space[6] >> 18) & 3u) == 3u);
  ms.multisample = false;
  ms.per_sample_shading = false;
  Buffer g;
  CHECK(emit_wm(g.writer, gt1(), ms) == MemStatus::Ok && (g.space[6] & 7u) == 1u);   // multisampling off: OFF_PIXEL, per pixel
  // HiZ operations: the pixel shader off, the operation bit, threads non-zero.
  WmDesc hiz;
  hiz.hiz = HizOperation::DepthClear;
  Buffer h;
  CHECK(emit_wm(h.writer, gt1(), hiz) == MemStatus::Ok &&
        same(h.written(), {0x78140007, 0, 0, 0, 0xC0000000, 0x4E004000, 0x200, 0, 0}));
  hiz.hiz = HizOperation::DepthResolve;
  Buffer i;
  CHECK(emit_wm(i.writer, tier_limits(Tier::Gt2), hiz) == MemStatus::Ok && i.space[4] == 0x90000000u && (i.space[5] >> 25) == 79);
  hiz.hiz = HizOperation::HizResolve;
  Buffer j;
  CHECK(emit_wm(j.writer, gt1(), hiz) == MemStatus::Ok && j.space[4] == 0x88000000u);
  hiz.simd8 = k8;   // a HiZ operation runs without a pixel shader
  Buffer k;
  CHECK(emit_wm(k.writer, gt1(), hiz) == MemStatus::BadArgument && k.untouched());
  WmDesc bad = d;
  bad.sf_outputs = 17;
  CHECK(emit_wm(k.writer, gt1(), bad) == MemStatus::BadArgument);
  bad = d;
  bad.simd8.offset = 0x210;
  CHECK(emit_wm(k.writer, gt1(), bad) == MemStatus::BadArgument);
  bad = d;
  bad.simd8.grf_start = 128;
  CHECK(emit_wm(k.writer, gt1(), bad) == MemStatus::BadArgument && k.untouched());
}

void test_rest() {
  Buffer a;
  CHECK(emit_vf_statistics(a.writer, true) == MemStatus::Ok && emit_vf_statistics(a.writer, false) == MemStatus::Ok &&
        same(a.written(), {0x680B0001, 0x680B0000}));
  Buffer b;
  CHECK(emit_drawing_rectangle(b.writer, 1920, 1080) == MemStatus::Ok && same(b.written(), {0x79000002, 0, 0x0437077F, 0}));
  Buffer c;
  CHECK(emit_drawing_rectangle(c.writer, 0, 10) == MemStatus::BadArgument && emit_drawing_rectangle(c.writer, 8193, 10) ==
        MemStatus::BadArgument && c.untouched());
  uint32_t rows[32];
  for (uint32_t i = 0; i < 32; ++i) rows[i] = 0x01010101u * i;
  Buffer d;
  CHECK(emit_poly_stipple(d.writer, rows) == MemStatus::Ok && d.writer.count() == 33 && d.space[0] == 0x7907001Fu &&
        d.space[32] == 0x01010101u * 31);
  every_short_writer(kPolyStippleDwords, [&](IntelMemCommandWriter& w) { return emit_poly_stipple(w, rows); });
  Buffer e;
  CHECK(emit_line_stipple(e.writer, 0xF0F0, 3) == MemStatus::Ok && same(e.written(), {0x79080001, 0xF0F0, 3u | (2731u << 16)}));
  Buffer f;
  CHECK(emit_line_stipple(f.writer, 0xFFFF, 1) == MemStatus::Ok && f.space[2] == (1u | (8192u << 16)));
  CHECK(emit_line_stipple(f.writer, 0xFFFF, 256) == MemStatus::Ok && f.space[5] == (256u | (32u << 16)));
  Buffer g;
  CHECK(emit_line_stipple(g.writer, 1, 0) == MemStatus::BadArgument && emit_line_stipple(g.writer, 1, 257) == MemStatus::BadArgument &&
        g.untouched());
}

}  // namespace

int main() {
  test_viewport_math();
  test_viewport_state();
  test_scissor();
  test_cc_objects();
  test_multisample();
  test_clip_constants();
  test_scratch();
  test_vs_gs();
  test_sf();
  test_wm();
  test_rest();
  if (g_failed) {
    printf("IntelGen6DrawTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen6DrawTest: all passed\n");
  return 0;
}
