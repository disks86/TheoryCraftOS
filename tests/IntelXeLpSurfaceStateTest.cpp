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

// The compression fields of docs/Hardware/Intel/Gen12XeLP.md 11.4: RENDER_SURFACE_STATE's auxiliary fields for every compression mode,
// the depth / HiZ / stencil packets' bits, the null stencil buffer and the sequence after depth/stencil state. Bit positions are those
// of the Structures and Commands companions, worked out by hand.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpSurfaceState.hpp"

using namespace hardware::intel_xelp;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(cond)                                                             \
  do {                                                                          \
    if (!(cond)) {                                                              \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                               \
    }                                                                           \
  } while (0)

// A surface state with recognisable bits everywhere the aux fields do not go, and the sample count (dword 4 bits 5:3) given.
static void base_state(uint32_t (&s)[16], uint32_t samples_code) {
  for (uint32_t i = 0; i < 16; ++i) s[i] = 0;
  s[0] = 0x2311c000;               // 2D, a format, Y tiled
  s[4] = samples_code << 3;
  s[6] = 0x00120040;               // YUV plane offsets (share bits with the aux pitch and QPitch)
  s[8] = 0x00100000;
}

static void test_modes() {
  CHECK(aux_surface_mode(XeLpAuxUsage::None) == 0 && aux_surface_mode(XeLpAuxUsage::Media) == 0);
  CHECK(aux_surface_mode(XeLpAuxUsage::CcsE) == 5 && aux_surface_mode(XeLpAuxUsage::FcvCcsE) == 5 && aux_surface_mode(XeLpAuxUsage::Mcs) == 5);
  CHECK(aux_surface_mode(XeLpAuxUsage::HizCcs) == 5 && aux_surface_mode(XeLpAuxUsage::StencilCcs) == 5);
  CHECK(aux_surface_mode(XeLpAuxUsage::McsCcs) == 4);
}

static void test_surface_aux() {
  uint32_t s[16];
  // CCS_E, fast-clearable: mode 5, the clear address with its enable, no aux base, the YUV bits of dword 6 untouched.
  base_state(s, 0);
  XeLpSurfaceAux a;
  a.usage = XeLpAuxUsage::CcsE;
  a.fast_clearable = true;
  a.clear_address = 0x12345678c0ull;
  CHECK(apply_surface_aux(s, a) == MemStatus::Ok);
  CHECK(s[6] == (0x00120040u | 5u) && s[7] == 0 && s[2] == 0 && s[4] == 0);
  CHECK(s[10] == (1u << 10) && s[11] == 0 && s[12] == 0x345678c0u && s[13] == 0x12u);
  CHECK(s[0] == 0x2311c000u && s[8] == 0x00100000u);
  // A view in another channel layout: decompress in L3.
  a.view_format_differs = true;
  CHECK(apply_surface_aux(s, a) == MemStatus::Ok && s[4] == (1u << 31));
  // Back to none: everything cleared again.
  XeLpSurfaceAux none;
  none.view_format_differs = true;   // ignored without compression
  CHECK(apply_surface_aux(s, none) == MemStatus::Ok);
  CHECK(s[6] == 0x00120040u && s[4] == 0 && s[10] == 0 && s[12] == 0 && s[13] == 0);

  // MCS + CCS at 4x: mode 4, the MCS base, pitch in tiles - 1, QPitch / 4.
  base_state(s, 2);
  XeLpSurfaceAux m;
  m.usage = XeLpAuxUsage::McsCcs;
  m.mcs_address = 0x40000000;
  m.mcs_pitch = 512;
  m.mcs_qpitch = 64;
  CHECK(apply_surface_aux(s, m) == MemStatus::Ok);
  CHECK((s[6] & 7u) == 4 && ((s[6] >> 3) & 0x1ffu) == 3 && ((s[6] >> 16) & 0x7fffu) == 16);
  CHECK(s[10] == 0x40000000u && s[11] == 0 && s[4] == (2u << 3));
  // MCS only.
  m.usage = XeLpAuxUsage::Mcs;
  CHECK(apply_surface_aux(s, m) == MemStatus::Ok && (s[6] & 7u) == 5);

  // Media compression: mode 0, memory compression enable.
  base_state(s, 0);
  XeLpSurfaceAux media;
  media.usage = XeLpAuxUsage::Media;
  CHECK(apply_surface_aux(s, media) == MemStatus::Ok && (s[6] & 7u) == 0 && s[7] == (1u << 30));
  // Sampled HiZ+CCS depth and CCS stencil: depth-stencil resource.
  XeLpSurfaceAux depth;
  depth.usage = XeLpAuxUsage::HizCcs;
  CHECK(apply_surface_aux(s, depth) == MemStatus::Ok && (s[6] & 7u) == 5 && s[2] == (1u << 31) && s[7] == 0);
  depth.usage = XeLpAuxUsage::StencilCcs;
  CHECK(apply_surface_aux(s, depth) == MemStatus::Ok && s[2] == (1u << 31));
  // A multisampled depth surface may be sampled with HiZ+CCS.
  base_state(s, 1);
  depth.usage = XeLpAuxUsage::HizCcs;
  CHECK(apply_surface_aux(s, depth) == MemStatus::Ok);
}

static void test_surface_aux_failures() {
  uint32_t s[16];
  uint32_t before[16];
  auto refused = [&](const XeLpSurfaceAux& a, uint32_t samples_code) {
    base_state(s, samples_code);
    for (uint32_t i = 0; i < 16; ++i) before[i] = s[i];
    const bool bad = apply_surface_aux(s, a) == MemStatus::BadArgument;
    bool same = true;
    for (uint32_t i = 0; i < 16; ++i) same = same && s[i] == before[i];
    return bad && same;
  };
  XeLpSurfaceAux a;
  a.usage = XeLpAuxUsage::CcsE;
  CHECK(refused(a, 2));               // CCS_E on a multisampled surface (its compression is the MCS)
  a.usage = XeLpAuxUsage::Mcs;
  a.mcs_address = 0x10000;
  a.mcs_pitch = 128;
  CHECK(refused(a, 0));               // MCS without samples
  a.mcs_address = 0;
  CHECK(refused(a, 1));               // no MCS
  a.mcs_address = 0x10800;
  CHECK(refused(a, 1));               // MCS not 4 KiB aligned
  a.mcs_address = uint64_t{1} << 48;
  CHECK(refused(a, 1));
  a.mcs_address = 0x10000;
  a.mcs_pitch = 100;
  CHECK(refused(a, 1));               // not whole tiles
  a.mcs_pitch = 128 * 513;
  CHECK(refused(a, 1));               // beyond the 9-bit field
  a.mcs_pitch = 0;
  CHECK(refused(a, 1));
  a.mcs_pitch = 128;
  a.mcs_qpitch = 6;
  CHECK(refused(a, 1));
  a.mcs_qpitch = 4u << 15;
  CHECK(refused(a, 1));               // beyond the 15-bit QPitch
  a.mcs_qpitch = 0;
  a.fast_clearable = true;
  CHECK(refused(a, 1));               // fast-clearable without the clear address (mandatory on Gen12)
  a.clear_address = 0x1020;
  CHECK(refused(a, 1));               // not 64-byte aligned
  a.clear_address = uint64_t{1} << 48;
  CHECK(refused(a, 1));
  a.clear_address = 0x1040;
  base_state(s, 1);
  CHECK(apply_surface_aux(s, a) == MemStatus::Ok);
  XeLpSurfaceAux media;
  media.usage = XeLpAuxUsage::Media;
  media.fast_clearable = true;
  media.clear_address = 0x1040;
  CHECK(refused(media, 0));           // media compression has no clear colour
  XeLpSurfaceAux none;
  none.fast_clearable = true;
  none.clear_address = 0x1040;
  CHECK(refused(none, 0));
  XeLpSurfaceAux bogus;
  bogus.usage = static_cast<XeLpAuxUsage>(9);
  CHECK(refused(bogus, 0));
  // A truncated state.
  uint32_t short_state[15] = {};
  CHECK(apply_surface_aux(short_state, XeLpSurfaceAux{}) == MemStatus::BadArgument);
}

static void test_depth_stencil() {
  uint32_t depth[8] = {0x78050006u, 0x10000000u | 0x7f, 0, 0, 0, 0, 0, 0};
  uint32_t hier[5] = {0x78070003u, 0, 0, 0, 0};
  XeLpDepthCompression c;
  c.hiz = true;
  c.ccs = true;
  c.write_through = true;
  CHECK(apply_depth_compression(depth, hier, c) == MemStatus::Ok);
  CHECK(depth[1] == (0x10000000u | 0x7fu | (1u << 19) | (1u << 21) | (1u << 22)) && hier[1] == (1u << 20));
  c.ccs = false;
  c.write_through = false;
  CHECK(apply_depth_compression(depth, hier, c) == MemStatus::Ok && depth[1] == (0x10000000u | 0x7fu | (1u << 22)) && hier[1] == 0);
  // Refusals, nothing changed.
  XeLpDepthCompression bad;
  bad.ccs = true;   // CCS without HiZ
  CHECK(apply_depth_compression(depth, hier, bad) == MemStatus::BadArgument && depth[1] == (0x10000000u | 0x7fu | (1u << 22)));
  bad = XeLpDepthCompression{};
  bad.hiz = true;
  bad.write_through = true;
  bad.samples = 4;   // write-through only single-sampled
  CHECK(apply_depth_compression(depth, hier, bad) == MemStatus::BadArgument);
  bad.samples = 3;
  bad.write_through = false;
  CHECK(apply_depth_compression(depth, hier, bad) == MemStatus::BadArgument);
  bad.samples = 1;
  CHECK(apply_depth_compression(depth, ArrayView<uint32_t>(hier, 4), bad) == MemStatus::BadArgument);
  CHECK(apply_depth_compression(ArrayView<uint32_t>(depth, 7), hier, XeLpDepthCompression{}) == MemStatus::BadArgument);
  // Without HiZ the HiZ packet is not needed.
  CHECK(apply_depth_compression(depth, ArrayView<uint32_t>(), XeLpDepthCompression{}) == MemStatus::Ok && depth[1] == (0x10000000u | 0x7fu));

  uint32_t stencil[8] = {0x78060006u, 0x10000000u | 0x3f, 0, 0, 0, 0, 0, 0};
  CHECK(apply_stencil_compression(stencil, true) == MemStatus::Ok && stencil[1] == (0x10000000u | 0x3fu | (3u << 24)));
  CHECK(apply_stencil_compression(stencil, false) == MemStatus::Ok && stencil[1] == (0x10000000u | 0x3fu));
  CHECK(apply_stencil_compression(ArrayView<uint32_t>(stencil, 1), true) == MemStatus::BadArgument);

  // The null stencil mirrors width 1919, height 1079, depth 5, LOD 2, minimum element 3, view extent 5, mip tail 7.
  uint32_t d[8] = {0x78050006u, 0, 0x1000, 0, (1919u << 1) | (1079u << 17), (3u << 8) | (5u << 20), 7u << 26, (2u << 16) | (5u << 21)};
  uint32_t ns[8];
  for (uint32_t& v : ns) v = 0xdeadbeef;
  CHECK(null_stencil_for_depth(d, ns));
  CHECK(ns[0] == 0x78060006u && ns[1] == (7u << 29) && ns[2] == 0 && ns[3] == 0 && ns[4] == d[4] && ns[5] == d[5] && ns[6] == d[6] && ns[7] == d[7]);
  CHECK(!null_stencil_for_depth(ArrayView<const uint32_t>(d, 7), ns) && !null_stencil_for_depth(d, ArrayView<uint32_t>(ns, 7)));
}

static void test_after_depth_stencil() {
  uint32_t space[16] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  CHECK(emit_after_depth_stencil(w, true, 0x8000) == MemStatus::Ok && w.count() == 9);
  CHECK(space[0] == 0x11000001u && space[1] == 0x7010 && space[2] == 0x02000200u);
  CHECK(space[3] == 0x7a000004u && space[4] == (1u << 14) && space[5] == 0x8000 && space[6] == 0 && space[7] == 0 && space[8] == 0);
  IntelMemCommandWriter w2{ArrayView<uint32_t>(space)};
  CHECK(emit_after_depth_stencil(w2, false, 0x8000) == MemStatus::Ok && space[2] == 0x02000000u);
  IntelMemCommandWriter w3{ArrayView<uint32_t>(space)};
  CHECK(emit_after_depth_stencil(w3, false, 0) == MemStatus::BadArgument && emit_after_depth_stencil(w3, false, 0x8004) == MemStatus::BadArgument);
  CHECK(emit_after_depth_stencil(w3, false, uint64_t{1} << 48) == MemStatus::BadArgument && w3.count() == 0);
  IntelMemCommandWriter w4{ArrayView<uint32_t>(space, 8)};
  CHECK(emit_after_depth_stencil(w4, false, 0x8000) == MemStatus::NoSpace && w4.count() == 0);
}

int main() {
  test_modes();
  test_surface_aux();
  test_surface_aux_failures();
  test_depth_stencil();
  test_after_depth_stencil();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpSurfaceStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeLpSurfaceStateTest: all passed\n");
  return 0;
}
