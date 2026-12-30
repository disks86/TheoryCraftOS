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

// The fixed-function unit states of the Gen4Gen5 unit (docs/Hardware/Intel/Gen4Gen5.md 11.6 to 11.11): VS, GS, CLIP (with the
// guard band and the 965's user-clip flags), SF (line-width rules, provoking vertices), WM (one width on 965/G4X, the Ironlake slots),
// COLOR_CALC_STATE (stencil write enable, the dual-source rule, logic ops), the viewports and the small state commands, with every
// refusal. Expected dwords are worked out by hand from the companion's field tables and the URB tiers of 11.3.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4UnitState.hpp"

using namespace hardware::intel_gen4;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Out {
  uint32_t d[12];
  uint32_t n;
  explicit Out(uint32_t dwords) : n(dwords) {
    for (uint32_t& x : d) x = 0xDEADBEEF;
  }
  ArrayView<uint32_t> view() { return ArrayView<uint32_t>(d, n); }
};

UrbLayout urb_for(Group group) {
  UrbLayout l;
  CHECK(allocate_urb(group, {2, 2, 2}, &l) == MemStatus::Ok);
  return l;
}

bool near(float a, float b) { return (a - b) < 0.001f && (b - a) < 0.001f; }

void test_vs() {
  VsStateDesc d;
  d.kernel.start = 0x10000;
  d.kernel.grf_registers = 32;
  d.vertex_read_length = 2;
  d.constant_read_length = 2;
  {
    Out o(vs_state_dwords(GenIndex::G4x));
    CHECK(build_vs_state(Group::G45, d, urb_for(Group::G45), o.view()) == MemStatus::Ok);
    CHECK(o.d[0] == 0x10002u && o.d[1] == 0x10000u && o.d[2] == 0 && o.d[3] == 0x04001001u && o.d[4] == 0x3E0A0000u && o.d[5] == 0 &&
          o.d[6] == 1u);
  }
  {
    // Ironlake: single program flow forced, entries in units of 4, 64 threads.
    Out o(vs_state_dwords(GenIndex::Ironlake));
    CHECK(build_vs_state(Group::Ironlake, d, urb_for(Group::Ironlake), o.view()) == MemStatus::Ok);
    CHECK(o.d[1] == 0x80010000u && o.d[4] == 0x7E090000u);
  }
  {
    // 965: 32 entries, at most 16 threads.
    Out o(vs_state_dwords(GenIndex::Gen4));
    CHECK(build_vs_state(Group::I965G, d, urb_for(Group::I965G), o.view()) == MemStatus::Ok);
    CHECK(o.d[4] == ((32u << 11) | (1u << 19) | (15u << 25)));
  }
  CHECK(vs_thread_field(Group::G45, 1) == 0 && vs_thread_field(Group::G45, 16) == 7 && vs_thread_field(Group::Ironlake, 200) == 71);
  CHECK(negative_w_erratum(Group::I965GM) && !negative_w_erratum(Group::GM45) && !negative_w_erratum(Group::Ironlake));
  // Refusals leave `out` untouched.
  Out o(vs_state_dwords(GenIndex::G4x));
  VsStateDesc x = d;
  x.kernel.start = 0x10020;   // not 64-byte aligned
  CHECK(build_vs_state(Group::G45, x, urb_for(Group::G45), o.view()) == MemStatus::BadArgument && o.d[0] == 0xDEADBEEF);
  x = d;
  x.kernel.grf_registers = 0;
  CHECK(build_vs_state(Group::G45, x, urb_for(Group::G45), o.view()) == MemStatus::BadArgument);
  x = d;
  x.kernel.scratch_bytes = 3000;
  CHECK(build_vs_state(Group::G45, x, urb_for(Group::G45), o.view()) == MemStatus::BadArgument);
  x = d;
  x.kernel.scratch_bytes = 2048;
  x.kernel.scratch_base = 0x400;
  CHECK(build_vs_state(Group::G45, x, urb_for(Group::G45), o.view()) == MemStatus::Ok && (o.d[2] == (0x400u | 1u)));
  x = d;
  x.vertex_read_length = 64;   // 6-bit field
  CHECK(build_vs_state(Group::G45, x, urb_for(Group::G45), o.view()) == MemStatus::BadArgument);
  x = d;
  x.vertex_read_length = 0;
  CHECK(build_vs_state(Group::G45, x, urb_for(Group::G45), o.view()) == MemStatus::BadArgument);
  UrbLayout odd = urb_for(Group::Ironlake);
  odd.nr_vs = 126;
  Out i(vs_state_dwords(GenIndex::Ironlake));
  CHECK(build_vs_state(Group::Ironlake, d, odd, i.view()) == MemStatus::BadArgument);
  Out wrong(5);
  CHECK(build_vs_state(Group::G45, d, urb_for(Group::G45), wrong.view()) == MemStatus::BadArgument && wrong.d[0] == 0xDEADBEEF);
}

void test_gs() {
  GsStateDesc d;
  d.kernel.start = 0x10400;
  d.vue_slots = 3;
  Out o(gs_state_dwords(GenIndex::G4x));
  CHECK(build_gs_state(Group::G45, d, urb_for(Group::G45), o.view()) == MemStatus::Ok);
  CHECK(o.d[0] == 0x10400u && o.d[1] == 0x80010000u && o.d[3] == 0x1001u && o.d[4] == 0x02084100u && o.d[6] == 0);
  Out g(gs_state_dwords(GenIndex::Gen4));
  CHECK(build_gs_state(Group::I965G, d, urb_for(Group::I965G), g.view()) == MemStatus::Ok && g.d[4] == 0x02084000u);
  Out i(gs_state_dwords(GenIndex::Ironlake));
  CHECK(build_gs_state(Group::Ironlake, d, urb_for(Group::Ironlake), i.view()) == MemStatus::Ok && (i.d[4] & (1u << 8)) != 0);
  UrbLayout few = urb_for(Group::G45);
  few.nr_gs = 4;
  CHECK(build_gs_state(Group::G45, d, few, o.view()) == MemStatus::Ok && ((o.d[4] >> 25) & 63u) == 0);   // one thread below 8 entries
  few.nr_gs = 0;
  CHECK(build_gs_state(Group::G45, d, few, o.view()) == MemStatus::BadArgument);
}

void test_clip() {
  ClipStateDesc d;
  d.kernel.start = 0x10800;
  d.vue_slots = 3;
  d.user_planes = 0x3;
  d.clip_viewport = 0x5000;
  d.constant_read_offset = 2;
  d.constant_read_length = 2;
  {
    Out o(clip_state_dwords(GenIndex::G4x));
    CHECK(build_clip_state(Group::G45, d, urb_for(Group::G45), o.view()) == MemStatus::Ok);
    CHECK(o.d[1] == 0x80010000u && o.d[3] == (1u | (2u << 11) | (2u << 18) | (2u << 25)) && o.d[4] == 0x02085000u);
    CHECK(o.d[5] == 0x1F030000u && o.d[6] == 0x5000u);
    CHECK(o.d[7] == 0xBF800000u && o.d[8] == 0x3F800000u && o.d[9] == 0xBF800000u && o.d[10] == 0x3F800000u);
  }
  {
    // 965: six planes, bit 6 for the negative-W erratum, no negative-W clip test.
    Out o(clip_state_dwords(GenIndex::Gen4));
    CHECK(build_clip_state(Group::I965GM, d, urb_for(Group::I965GM), o.view()) == MemStatus::Ok && o.d[5] == 0x1D430000u);
    ClipStateDesc x = d;
    x.user_planes = 0x40;
    CHECK(build_clip_state(Group::I965GM, x, urb_for(Group::I965GM), o.view()) == MemStatus::BadArgument);
  }
  {
    // Ironlake: 16 threads, no negative-W bit; depth clamp turns the Z test off; D3D mode.
    Out o(clip_state_dwords(GenIndex::Ironlake));
    ClipStateDesc x = d;
    x.depth_clip = false;
    x.d3d_mode = true;
    x.mode = ClipMode::KernelClip;
    x.user_planes = 0xFF;
    CHECK(build_clip_state(Group::Ironlake, x, urb_for(Group::Ironlake), o.view()) == MemStatus::Ok);
    CHECK(((o.d[4] >> 25) & 63u) == 15 && o.d[5] == (0x55FF0000u | (5u << 13)));
  }
  UrbLayout u = urb_for(Group::G45);
  Out o(clip_state_dwords(GenIndex::G4x));
  u.nr_clip = 11;   // several threads need an even count
  CHECK(build_clip_state(Group::G45, d, u, o.view()) == MemStatus::BadArgument);
  u.nr_clip = 4;    // one thread needs at least 5
  CHECK(build_clip_state(Group::G45, d, u, o.view()) == MemStatus::BadArgument);
  u.nr_clip = 5;
  CHECK(build_clip_state(Group::G45, d, u, o.view()) == MemStatus::Ok && ((o.d[4] >> 25) & 63u) == 0);
  ClipStateDesc x = d;
  x.clip_viewport = 0x5010;
  CHECK(build_clip_state(Group::G45, x, urb_for(Group::G45), o.view()) == MemStatus::BadArgument);
  x = d;
  x.mode = static_cast<ClipMode>(6);
  CHECK(build_clip_state(Group::G45, x, urb_for(Group::G45), o.view()) == MemStatus::BadArgument);

  // Guard band of an 800 x 600 viewport with the y axis flipped.
  const GuardBand g = compute_guard_band(400.0f, -300.0f, 400.0f, 300.0f, 800, 600);
  CHECK(near(g.xmin, -20.48f) && near(g.xmax, 20.48f) && near(g.ymin, -27.30667f) && near(g.ymax, 27.30667f));
  // A viewport larger than the framebuffer centres the band on the union.
  const GuardBand h = compute_guard_band(1000.0f, 1000.0f, 1000.0f, 1000.0f, 100, 100);
  CHECK(near(h.xmin, -8.192f) && near(h.xmax, 8.192f));
  const GuardBand z = compute_guard_band(0.0f, 1.0f, 0.0f, 0.0f, 100, 100);
  CHECK(z.xmin == 0 && z.xmax == 0 && z.ymin == 0 && z.ymax == 0);
  uint32_t cv[4] = {};
  CHECK(build_clip_viewport(g, ArrayView<uint32_t>(cv)) == MemStatus::Ok && bits_float(cv[0]) == g.xmin && bits_float(cv[3]) == g.ymax);
  uint32_t short_cv[3] = {};
  CHECK(build_clip_viewport(g, ArrayView<uint32_t>(short_cv)) == MemStatus::BadArgument);
}

void test_sf() {
  SfStateDesc d;
  d.kernel.start = 0x11000;
  d.vertex_read_length = 2;
  d.sf_viewport = 0x6000;
  {
    Out o(sf_state_dwords(GenIndex::G4x));
    CHECK(build_sf_state(Group::G45, d, urb_for(Group::G45), o.view()) == MemStatus::Ok);
    CHECK(o.d[0] == 0x11000u && o.d[1] == 0x10000u && o.d[3] == 0x1013u && o.d[4] == 0x0E084000u && o.d[5] == 0x6003u);
    CHECK(o.d[6] == 0x22131000u && o.d[7] == 0x4C004808u);
  }
  {
    // 965: no AA line distance mode. First-vertex convention: 0, 1, 0. Smooth line: 1.5 pixels, AA, 1.0-pixel end caps.
    Out o(sf_state_dwords(GenIndex::Gen4));
    SfStateDesc x = d;
    x.first_vertex_convention = true;
    x.line_smooth = true;
    x.line_width = 1.0f;
    x.cull = CullMode::Back;
    x.front_ccw = false;
    x.point_size_from_vertex = true;
    x.point_width = 4.0f;
    CHECK(build_sf_state(Group::I965G, x, urb_for(Group::I965G), o.view()) == MemStatus::Ok);
    CHECK(o.d[5] == 0x6002u);
    CHECK(o.d[6] == (0x80000000u | (3u << 29) | (3u << 24) | (1u << 22) | 0x131000u));
    CHECK(o.d[7] == ((1u << 25) | 32u));
  }
  {
    // Ironlake: 48 threads at most.
    Out o(sf_state_dwords(GenIndex::Ironlake));
    CHECK(build_sf_state(Group::Ironlake, d, urb_for(Group::Ironlake), o.view()) == MemStatus::Ok && ((o.d[4] >> 25) & 63u) == 47);
  }
  CHECK(sf_line_width_field(2.4f, false) == 4 && sf_line_width_field(0.2f, false) == 2 && sf_line_width_field(2.0f, true) == 4);
  CHECK(sf_line_width_field(1.2f, true) == 3 && sf_line_width_field(20.0f, false) == 15 && sf_line_width_field(-1.0f, false) == 2);
  Out o(sf_state_dwords(GenIndex::G4x));
  SfStateDesc x = d;
  x.sf_viewport = 0;
  CHECK(build_sf_state(Group::G45, x, urb_for(Group::G45), o.view()) == MemStatus::BadArgument);
  x = d;
  x.vertex_read_length = 0;
  CHECK(build_sf_state(Group::G45, x, urb_for(Group::G45), o.view()) == MemStatus::BadArgument);

  SfViewportDesc v;
  v.m00 = 400;
  v.scissor = {1, 2, 3, 4};
  uint32_t sv[8] = {};
  CHECK(build_sf_viewport(v, ArrayView<uint32_t>(sv)) == MemStatus::Ok && sv[0] == 0x43C80000u && sv[6] == 0x00020001u && sv[7] == 0x00040003u);
  v.scissor = {5, 0, 4, 0};
  CHECK(build_sf_viewport(v, ArrayView<uint32_t>(sv)) == MemStatus::BadArgument);
}

void test_wm() {
  WmStateDesc d;
  d.program = 0x12000;
  d.kernels.has_simd16 = true;
  d.kernels.grf16 = 40;
  d.kernels.dispatch_grf = 2;
  d.binding_table_entries = 3;
  d.sampler_count = 1;
  d.sampler_state = 0x7000;
  d.varying_slots = 2;
  d.constant_read_length = 2;
  d.writes_color = true;
  {
    Out o(wm_state_dwords(GenIndex::G4x));
    CHECK(build_wm_state(Group::GM45, d, o.view()) == MemStatus::Ok);
    CHECK(o.d[0] == 0x12004u && o.d[1] == 0xC0100u && o.d[2] == 0 && o.d[3] == 0x04002002u && o.d[4] == 0x7004u);
    CHECK(o.d[5] == 0x620D0002u && o.d[6] == 0 && o.d[7] == 0);
    WmStateDesc x = d;
    x.kernels.has_simd8 = true;   // two widths need a jump table: refused on G4X
    CHECK(build_wm_state(Group::GM45, x, o.view()) == MemStatus::BadArgument);
    x = d;
    x.writes_color = false;   // no effect: no thread dispatch
    CHECK(build_wm_state(Group::GM45, x, o.view()) == MemStatus::Ok && (o.d[5] & (1u << 19)) == 0);
    x.alpha_test = true;      // alpha test kills pixels: dispatch
    CHECK(build_wm_state(Group::GM45, x, o.view()) == MemStatus::Ok && (o.d[5] & (1u << 19)) != 0 && (o.d[5] & (1u << 22)) != 0);
    x = d;
    x.writes_color = false;
    x.stencil_write = true;   // a stencil write alone: dispatched too (status file, "Stencil-only draws")
    CHECK(build_wm_state(Group::GM45, x, o.view()) == MemStatus::Ok && (o.d[5] & (1u << 19)) != 0 && (o.d[5] & (1u << 22)) == 0);
    x = d;
    x.ieee_float = false;
    x.statistics = true;
    x.uses_source_depth = true;
    CHECK(build_wm_state(Group::GM45, x, o.view()) == MemStatus::Ok && (o.d[1] & (1u << 16)) != 0 && (o.d[4] & 1u) != 0 &&
          (o.d[5] & (1u << 20)) != 0);
  }
  {
    // 965: 32 threads.
    Out o(wm_state_dwords(GenIndex::Gen4));
    CHECK(build_wm_state(Group::I965G, d, o.view()) == MemStatus::Ok && (o.d[5] >> 25) == 31);
  }
  {
    // Ironlake with SIMD8 and SIMD16: slot 0 the SIMD8 kernel, slot 2 the SIMD16 one; the polygon offset.
    Out o(wm_state_dwords(GenIndex::Ironlake));
    WmStateDesc x = d;
    x.program = 0x100;
    x.kernels.has_simd8 = true;
    x.kernels.offset8 = 0;
    x.kernels.grf8 = 16;
    x.kernels.offset16 = 0x400;
    x.kernels.grf16 = 32;
    x.polygon_offset = true;
    x.offset_units = 2.0f;
    x.offset_factor = 1.5f;
    CHECK(build_wm_state(Group::Ironlake, x, o.view()) == MemStatus::Ok);
    CHECK(o.d[0] == 0x100u && o.d[8] == 0 && o.d[9] == 0x502u && o.d[10] == 0);
    CHECK((o.d[5] & 7u) == 3u && (o.d[5] >> 25) == 71 && (o.d[5] & (1u << 12)) != 0);
    CHECK(o.d[6] == 0x40800000u && o.d[7] == 0x3FC00000u);
  }
  WmSlots s = ironlake_wm_slots(true, true, true);
  CHECK(s.width[0] == 8 && s.width[1] == 32 && s.width[2] == 16);
  s = ironlake_wm_slots(false, true, false);
  CHECK(s.width[0] == 16 && s.width[1] == 0 && s.width[2] == 0);
  s = ironlake_wm_slots(false, false, true);
  CHECK(s.width[0] == 32 && s.width[1] == 0 && s.width[2] == 0);
  s = ironlake_wm_slots(false, true, true);
  CHECK(s.width[0] == 0 && s.width[1] == 32 && s.width[2] == 16);
  Out o(wm_state_dwords(GenIndex::G4x));
  WmStateDesc x = d;
  x.kernels.has_simd16 = false;
  CHECK(build_wm_state(Group::G45, x, o.view()) == MemStatus::BadArgument);
  x = d;
  x.scratch_bytes = 1024;
  x.scratch_base = 0x800;
  CHECK(build_wm_state(Group::G45, x, o.view()) == MemStatus::Ok && o.d[2] == 0x800u);
  x.scratch_base = 0x900;   // 1 KiB alignment
  CHECK(build_wm_state(Group::G45, x, o.view()) == MemStatus::BadArgument);
  x = d;
  x.binding_table_entries = 256;
  CHECK(build_wm_state(Group::G45, x, o.view()) == MemStatus::BadArgument);
}

void test_cc() {
  CcStateDesc d;
  d.cc_viewport = 0x8000;
  d.stencil = true;
  d.front = {3, 1, 2, 3, 0x12, 0xF0, 0x0F};
  {
    Out o(cc_state_dwords(GenIndex::G4x));
    CHECK(build_cc_state(Group::G45, d, o.view()) == MemStatus::Ok);
    CHECK(o.d[0] == 0xB29C0000u && o.d[1] == 0x12F00F00u && o.d[2] == 0 && o.d[3] == 0 && o.d[4] == 0x8000u);
    // A zero write mask on the only face: no stencil write.
    CcStateDesc x = d;
    x.front.write_mask = 0;
    CHECK(build_cc_state(Group::G45, x, o.view()) == MemStatus::Ok && (o.d[0] & (1u << 18)) == 0);
    // Two-sided with only the back mask nonzero: write enabled.
    x.two_sided = true;
    x.back = {2, 0, 0, 5, 0x34, 0xFF, 0x01};
    CHECK(build_cc_state(Group::G45, x, o.view()) == MemStatus::Ok && (o.d[0] & (1u << 18)) != 0 && (o.d[0] & (1u << 15)) != 0);
    CHECK((o.d[0] & 0xFFFFu) == ((2u << 12) | (5u << 3) | (1u << 15)) && (o.d[1] & 0xFFu) == 0x34u && (o.d[2] >> 16) == 0xFF01u);
  }
  {
    Out o(cc_state_dwords(GenIndex::Gen4));
    CcStateDesc x;
    x.cc_viewport = 0x8000;
    x.depth_test = true;
    x.depth_write = true;
    x.alpha_test = true;
    x.alpha_function = 5;
    x.alpha_reference = 0.5f;
    x.blend.enable = true;
    x.blend.color_src = 3;
    x.blend.color_dst = 19;
    x.dither = true;
    x.statistics = true;
    CHECK(build_cc_state(Group::I965G, x, o.view()) == MemStatus::Ok);
    CHECK(o.d[2] == 0xA800u && o.d[3] == (0x8D00u | 0x1000u) && o.d[7] == 0x3F000000u);
    CHECK(o.d[6] == 0x03980000u && o.d[5] == (0x1CCu | (1u << 15) | (1u << 31)));
    // Independent alpha: the alpha equation of its own.
    x.blend.independent_alpha = true;
    x.blend.alpha_function = 4;
    x.blend.alpha_src = 1;
    x.blend.alpha_dst = 1;
    CHECK(build_cc_state(Group::I965G, x, o.view()) == MemStatus::Ok && (o.d[3] & (1u << 13)) != 0);
    CHECK((o.d[5] & 0x7FFCu) == ((4u << 12) | (1u << 7) | (1u << 2)));
  }
  {
    // Dual-source kernel with blending off: ADD, ONE, ZERO on G4X/ILK; the 965 has no dual-source blending.
    Out o(cc_state_dwords(GenIndex::Ironlake));
    CcStateDesc x;
    x.cc_viewport = 0x8000;
    x.dual_source_kernel = true;
    CHECK(build_cc_state(Group::Ironlake, x, o.view()) == MemStatus::Ok && (o.d[3] & (1u << 12)) != 0 && o.d[6] == 0x01880000u);
    CHECK(effective_blend(x).enable && effective_blend(x).color_dst == 17);
    Out g(cc_state_dwords(GenIndex::Gen4));
    CHECK(build_cc_state(Group::I965G, x, g.view()) == MemStatus::Unsupported && g.d[0] == 0xDEADBEEF);
  }
  Out o(cc_state_dwords(GenIndex::G4x));
  CcStateDesc x;
  x.cc_viewport = 0x8000;
  x.logic_op = true;
  x.logic_function = 6;
  CHECK(build_cc_state(Group::G45, x, o.view()) == MemStatus::Ok && (o.d[2] & 1u) != 0 && ((o.d[5] >> 16) & 15u) == 6u);
  x.target_is_unorm = false;
  CHECK(build_cc_state(Group::G45, x, o.view()) == MemStatus::Unsupported);
  x = CcStateDesc{};
  x.cc_viewport = 0x8000;
  x.blend.enable = true;
  x.blend.color_src = 11;   // not a blend factor
  CHECK(build_cc_state(Group::G45, x, o.view()) == MemStatus::BadArgument);
  x.blend.color_src = 1;
  x.blend.color_function = 5;
  CHECK(build_cc_state(Group::G45, x, o.view()) == MemStatus::BadArgument);
  x = CcStateDesc{};
  CHECK(build_cc_state(Group::G45, x, o.view()) == MemStatus::BadArgument);   // no CC viewport
  x.cc_viewport = 0x8010;
  CHECK(build_cc_state(Group::G45, x, o.view()) == MemStatus::BadArgument);   // 32-byte aligned

  uint32_t vp[2] = {};
  CHECK(build_cc_viewport(0.0f, 1.0f, ArrayView<uint32_t>(vp)) == MemStatus::Ok && vp[0] == 0 && vp[1] == 0x3F800000u);
  CHECK(build_cc_viewport(1.0f, 0.0f, ArrayView<uint32_t>(vp)) == MemStatus::BadArgument);
}

void test_commands() {
  std::vector<uint32_t> space(128, 0xDEADBEEF);
  IntelMemCommandWriter w(ArrayView<uint32_t>(space.data(), space.size()));
  CHECK(emit_line_stipple(GenIndex::G4x, true, 0xF0F0, 3, w) == MemStatus::Ok);
  CHECK(space[0] == 0x79080001u && space[1] == 0xF0F0u && space[2] == (3u | (2730u << 16)));
  CHECK(emit_line_stipple(GenIndex::G4x, false, 0xF0F0, 3, w) == MemStatus::Ok && space[4] == 0 && space[5] == 0);
  CHECK(line_stipple_inverse_repeat(1) == 8192 && line_stipple_inverse_repeat(256) == 32);
  CHECK(emit_line_stipple(GenIndex::G4x, true, 1, 0, w) == MemStatus::BadArgument);
  CHECK(emit_line_stipple(GenIndex::G4x, true, 1, 257, w) == MemStatus::BadArgument);
  CHECK(emit_drawing_rectangle(GenIndex::Ironlake, 800, 600, w) == MemStatus::Ok);
  CHECK(space[6] == 0x79000002u && space[7] == 0 && space[8] == (799u | (599u << 16)) && space[9] == 0);
  CHECK(emit_drawing_rectangle(GenIndex::Ironlake, 0, 600, w) == MemStatus::BadArgument);
  CHECK(emit_poly_stipple_offset(GenIndex::Gen4, 3, 5, w) == MemStatus::Ok && space[10] == 0x79060000u && space[11] == (5u | (3u << 8)));
  CHECK(emit_poly_stipple_offset(GenIndex::Gen4, 32, 0, w) == MemStatus::BadArgument);
  uint32_t rows[32];
  for (uint32_t i = 0; i < 32; ++i) rows[i] = i * 0x01010101u;
  CHECK(emit_poly_stipple_pattern(GenIndex::Gen4, rows, w) == MemStatus::Ok && space[12] == 0x7907001Fu && space[13] == 0 &&
        space[44] == 31u * 0x01010101u);
  CHECK(emit_constant_color(GenIndex::G4x, 1.0f, 0.5f, 0.0f, -1.0f, w) == MemStatus::Ok);
  CHECK(space[45] == 0x79010003u && space[46] == 0x3F800000u && space[47] == 0x3F000000u && space[48] == 0 && space[49] == 0xBF800000u);
  CHECK(emit_global_depth_offset_clamp(GenIndex::G4x, 2.0f, w) == MemStatus::Ok && space[50] == 0x79090000u && space[51] == 0x40000000u);
  CHECK(w.count() == 52);
}

}  // namespace

int main() {
  test_vs();
  test_gs();
  test_clip();
  test_sf();
  test_wm();
  test_cc();
  test_commands();
  if (g_failed != 0) {
    printf("IntelGen4UnitStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4UnitStateTest: all passed\n");
  return 0;
}
