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

// The surface rules of docs/Hardware/Intel/Gen12XeLP.md 9.7 (G9): CCS eligibility, fast clear and resolve, image alignment, the
// framebuffer modifiers 6, 7, 8 (layouts worked out by hand from the rules, and the check of given layouts with every rule broken once),
// and the clear-colour block (with truncated and bit-flipped blocks).
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpSurface.hpp"

using namespace hardware::intel_xelp;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(cond)                                                             \
  do {                                                                          \
    if (!(cond)) {                                                              \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                               \
    }                                                                           \
  } while (0)

static XeLpSurfaceDesc colour() {
  XeLpSurfaceDesc s;
  s.address = 0x100000;
  s.width = 1920, s.height = 1080, s.pitch = 7680;
  return s;
}

static void test_ccs_rules() {
  XeLpSurfaceDesc s = colour();
  CHECK(ccs_allowed(s) == XeLpCcsVerdict::Allowed);
  for (XeLpTiling t : {XeLpTiling::Linear, XeLpTiling::X, XeLpTiling::Yf}) {
    s.tiling = t;
    CHECK(ccs_allowed(s) == XeLpCcsVerdict::NotYTiled);
  }
  s = colour();
  s.tiling = XeLpTiling::Ys;
  CHECK(ccs_allowed(s) == XeLpCcsVerdict::Allowed);
  s.address = 0x108000;
  CHECK(ccs_allowed(s) == XeLpCcsVerdict::Misaligned);
  s = colour();
  s.scanout = true;
  CHECK(ccs_allowed(s) == XeLpCcsVerdict::Allowed);   // 7680 = 15 x 512
  s.pitch = 7808;
  CHECK(ccs_allowed(s) == XeLpCcsVerdict::ScanoutPitch);
  s.scanout = false;
  CHECK(ccs_allowed(s) == XeLpCcsVerdict::Allowed);
  // 3D Ys at 64 bpp and more: none; at 32 bpp yes; Y-tiled 3D at 64 bpp yes.
  s = colour();
  s.dimension = XeLpDimension::D3, s.tiling = XeLpTiling::Ys, s.bits_per_pixel = 64;
  CHECK(ccs_allowed(s) == XeLpCcsVerdict::Ys3dWide);
  s.bits_per_pixel = 32;
  CHECK(ccs_allowed(s) == XeLpCcsVerdict::Allowed);
  s.mip_tail_last_slot = 12;
  CHECK(ccs_allowed(s) == XeLpCcsVerdict::MipTailTooLong);
  s.mip_tail_last_slot = 11;
  CHECK(ccs_allowed(s) == XeLpCcsVerdict::Allowed);
  s.tiling = XeLpTiling::Y, s.bits_per_pixel = 64, s.mip_tail_last_slot = 0xFF;
  CHECK(ccs_allowed(s) == XeLpCcsVerdict::Allowed);
  // Depth: HiZ needed; write-through not multisampled.
  s = colour();
  s.kind = XeLpSurfaceKind::Depth;
  CHECK(ccs_allowed(s) == XeLpCcsVerdict::DepthWithoutHiz);
  s.hiz = true;
  s.samples = 4;
  CHECK(ccs_allowed(s) == XeLpCcsVerdict::Allowed);
  s.hiz_write_through = true;
  CHECK(ccs_allowed(s) == XeLpCcsVerdict::MultisampledWriteThrough);
  s.samples = 1;
  CHECK(ccs_allowed(s) == XeLpCcsVerdict::Allowed);
  // Stencil: not multisampled.
  s = colour();
  s.kind = XeLpSurfaceKind::Stencil;
  CHECK(ccs_allowed(s) == XeLpCcsVerdict::Allowed);
  s.samples = 2;
  CHECK(ccs_allowed(s) == XeLpCcsVerdict::MultisampledStencil);
  s.samples = 3;
  CHECK(ccs_allowed(s) == XeLpCcsVerdict::BadArgument);
  s.samples = 1, s.bits_per_pixel = 0;
  CHECK(ccs_allowed(s) == XeLpCcsVerdict::BadArgument);
}

static void test_clear_rules() {
  XeLpSurfaceDesc s = colour();
  CHECK(fast_clear_allowed(s) && resolve_in_place_allowed(s));
  s.dimension = XeLpDimension::D3;
  CHECK(!fast_clear_allowed(s) && !resolve_in_place_allowed(s));
  // Wa_18020603990: up to 256 x 256 at 32 bpp or less is cleared slowly.
  s = colour();
  s.width = 256, s.height = 256;
  CHECK(!fast_clear_allowed(s));
  s.bits_per_pixel = 64;
  CHECK(fast_clear_allowed(s));
  s.bits_per_pixel = 32, s.width = 257;
  CHECK(fast_clear_allowed(s));
  s.tiling = XeLpTiling::Linear;
  CHECK(!fast_clear_allowed(s));   // (no CCS)
  // 16.5: no compression where atomics may run.
  s = colour();
  s.atomics = true;
  CHECK(ccs_allowed(s) == XeLpCcsVerdict::Atomics && !fast_clear_allowed(s));
  // Wa_14013111325: multisampled 8/16 bpp, fast-cleared: resolve before sampling.
  s = colour();
  s.samples = 4, s.bits_per_pixel = 16;
  CHECK(resolve_before_sampling(s, true) && !resolve_before_sampling(s, false));
  s.bits_per_pixel = 32;
  CHECK(!resolve_before_sampling(s, true));
  s.samples = 1, s.bits_per_pixel = 8;
  CHECK(!resolve_before_sampling(s, true));
}

static void test_fcv() {
  // Wa_1607794140: Tiger Lake up to C0 and DG1 use FCV; the others plain CCS_E.
  struct Case {
    uint16_t device;
    uint8_t revision;
    XeLpColorAux aux;
  };
  const Case cases[] = {{0x9a49, 0, XeLpColorAux::FcvCcsE}, {0x9a49, 3, XeLpColorAux::FcvCcsE}, {0x9a60, 1, XeLpColorAux::FcvCcsE},
                        {0x4905, 1, XeLpColorAux::FcvCcsE}, {0x46b2, 0, XeLpColorAux::CcsE},    {0x4c80, 0, XeLpColorAux::CcsE},
                        {0x4680, 0xc, XeLpColorAux::CcsE},  {0xa720, 0, XeLpColorAux::CcsE}};
  for (const Case& c : cases) {
    XeLpIdentity id;
    CHECK(identify(kIntelVendor, c.device, c.revision, &id));
    CHECK(color_ccs_usage(id) == c.aux);
  }
}

static XeLpAlignment align_of(XeLpSurfaceDesc s) {
  XeLpAlignment a;
  CHECK(image_alignment(s, &a) == MemStatus::Ok);
  return a;
}

static void test_alignment() {
  XeLpSurfaceDesc d = colour();
  d.kind = XeLpSurfaceKind::Depth;
  d.bits_per_pixel = 32;
  CHECK(align_of(d).width == 8 && align_of(d).height == 4);
  d.bits_per_pixel = 16;
  for (uint32_t s : {1u, 4u, 16u}) {
    d.samples = s;
    CHECK(align_of(d).width == 8 && align_of(d).height == 8);
  }
  for (uint32_t s : {2u, 8u}) {
    d.samples = s;
    CHECK(align_of(d).width == 16 && align_of(d).height == 4);
  }
  XeLpSurfaceDesc st = colour();
  st.kind = XeLpSurfaceKind::Stencil;
  CHECK(align_of(st).width == 16 && align_of(st).height == 8);
  // Ys / Yf colour: the tile shape.
  XeLpSurfaceDesc c = colour();
  c.tiling = XeLpTiling::Ys;
  c.bits_per_pixel = 32;
  CHECK(align_of(c).width == 128 && align_of(c).height == 128);
  c.bits_per_pixel = 128;
  CHECK(align_of(c).width == 64 && align_of(c).height == 64);
  c.bits_per_pixel = 8;
  CHECK(align_of(c).width == 256 && align_of(c).height == 256);
  c.bits_per_pixel = 32, c.samples = 8;   // divided by 4 and 2
  CHECK(align_of(c).width == 32 && align_of(c).height == 64);
  c.samples = 16;
  CHECK(align_of(c).width == 32 && align_of(c).height == 32);
  c.samples = 1, c.tiling = XeLpTiling::Yf, c.bits_per_pixel = 16;
  CHECK(align_of(c).width == 64 && align_of(c).height == 32);
  c.bits_per_pixel = 24;
  XeLpAlignment a;
  CHECK(image_alignment(c, &a) == MemStatus::BadArgument);
  // The Gen9 rules for the rest.
  c = colour();
  CHECK(align_of(c).width == 16 && align_of(c).height == 4);
  c.may_have_aux = false;
  CHECK(align_of(c).width == 4 && align_of(c).height == 4);
  c.block_compressed = true, c.may_have_aux = true;
  CHECK(align_of(c).width == 4 && align_of(c).height == 4);
  c = colour();
  c.dimension = XeLpDimension::D1, c.tiling = XeLpTiling::Linear;
  CHECK(align_of(c).width == 64 && align_of(c).height == 1);
  CHECK(image_alignment(c, nullptr) == MemStatus::BadArgument);
}

static void test_layouts() {
  XeLpFbLayout l;
  // Modifier 6, 1920 x 1080 XRGB: main pitch 7680 (15 x 512), 1088 rows; CCS pitch 960, 34 lines, right after the main plane (page aligned).
  XeLpFbRequest rc;
  rc.width = 1920, rc.height = 1080;
  CHECK(framebuffer_layout(rc, &l) == MemStatus::Ok && l.planes == 2);
  CHECK(l.plane[0].offset == 0 && l.plane[0].pitch == 7680 && l.plane[0].bytes == 7680u * 1088u);
  CHECK(l.plane[1].offset == 8355840 && l.plane[1].pitch == 960 && l.plane[1].bytes == 960u * 34u);
  CHECK(l.total_bytes == 8u << 20);
  CHECK(check_framebuffer(rc, l, l.total_bytes) == MemStatus::Ok);
  // Modifier 8: the clear-colour block after the CCS, 64-byte aligned.
  XeLpFbRequest cc = rc;
  cc.modifier = kModYTiledGen12RcCcsCc;
  CHECK(framebuffer_layout(cc, &l) == MemStatus::Ok && l.planes == 3);
  CHECK(l.plane[2].offset == 8388480 && l.plane[2].pitch == 64 && l.plane[2].bytes == 32 && l.total_bytes == (8u << 20));
  CHECK(check_framebuffer(cc, l, l.total_bytes) == MemStatus::Ok);
  // Modifier 7 with NV12: Y, UV (half height, the same pitch), Y CCS, UV CCS.
  XeLpFbRequest mc = rc;
  mc.modifier = kModYTiledGen12McCcs;
  mc.format = XeLpFbFormat::Nv12;
  CHECK(framebuffer_layout(mc, &l) == MemStatus::Ok && l.planes == 4);
  CHECK(l.plane[0].pitch == 2048 && l.plane[0].bytes == 2228224);
  CHECK(l.plane[1].offset == 2228224 && l.plane[1].pitch == 2048 && l.plane[1].bytes == 1114112);
  CHECK(l.plane[2].offset == 3342336 && l.plane[2].pitch == 256 && l.plane[2].bytes == 8704);
  CHECK(l.plane[3].offset == 3354624 && l.plane[3].pitch == 256 && l.plane[3].bytes == 4352);
  CHECK(l.total_bytes == 3362816);
  CHECK(check_framebuffer(mc, l, l.total_bytes) == MemStatus::Ok);
  // P010: twice the bytes per row.
  mc.format = XeLpFbFormat::P01x;
  CHECK(framebuffer_layout(mc, &l) == MemStatus::Ok && l.plane[0].pitch == 4096 && l.plane[1].pitch == 4096 && l.plane[2].pitch == 512);
  // Media compression of a packed format: two planes.
  mc.format = XeLpFbFormat::Packed;
  CHECK(framebuffer_layout(mc, &l) == MemStatus::Ok && l.planes == 2);
  // A small, odd surface: pitch rounded up to 512, one tile row.
  XeLpFbRequest tiny = rc;
  tiny.width = 1, tiny.height = 1, tiny.bits_per_pixel = 8;
  CHECK(framebuffer_layout(tiny, &l) == MemStatus::Ok && l.plane[0].pitch == 512 && l.plane[0].bytes == 512u * 32u && l.plane[1].pitch == 64 &&
        l.plane[1].bytes == 64);
  // Refused.
  XeLpFbRequest bad = rc;
  bad.format = XeLpFbFormat::Nv12;   // two-plane YUV needs media compression
  CHECK(framebuffer_layout(bad, &l) == MemStatus::Unsupported);
  bad = rc;
  bad.modifier = kModifierIntelVendor | 2;   // Y tiled, no CCS
  CHECK(framebuffer_layout(bad, &l) == MemStatus::Unsupported);
  bad = rc;
  bad.width = 0;
  CHECK(framebuffer_layout(bad, &l) == MemStatus::BadArgument);
  bad.width = 16385;
  CHECK(framebuffer_layout(bad, &l) == MemStatus::BadArgument);
  bad = rc;
  bad.bits_per_pixel = 24;
  CHECK(framebuffer_layout(bad, &l) == MemStatus::BadArgument);
  CHECK(framebuffer_layout(rc, nullptr) == MemStatus::BadArgument);
}

static void test_check() {
  XeLpFbRequest cc;
  cc.modifier = kModYTiledGen12RcCcsCc;
  cc.width = 1920, cc.height = 1080;
  XeLpFbLayout good;
  CHECK(framebuffer_layout(cc, &good) == MemStatus::Ok);
  const uint64_t size = good.total_bytes;
  XeLpFbLayout l = good;
  l.planes = 2;
  CHECK(check_framebuffer(cc, l, size) == MemStatus::Invalid);
  l = good;
  l.plane[0].pitch = 7680 + 256;   // not a multiple of 512
  CHECK(check_framebuffer(cc, l, size) == MemStatus::Invalid);
  l = good;
  l.plane[0].pitch = 7168;   // too narrow for 1920 pixels
  l.plane[1].pitch = 896;
  CHECK(check_framebuffer(cc, l, size) == MemStatus::Invalid);
  l = good;
  l.plane[0].pitch = 8192;   // wider is fine, the CCS pitch follows it, but the planes now overlap
  l.plane[1].pitch = 1024;
  CHECK(check_framebuffer(cc, l, 64u << 20) == MemStatus::Invalid);
  l.plane[1].offset = 8192u * 1088u;
  l.plane[2].offset = l.plane[1].offset + 1024u * 34u;
  CHECK(check_framebuffer(cc, l, 64u << 20) == MemStatus::Ok);
  l = good;
  l.plane[1].pitch = 961;   // CCS pitch not main / 8
  CHECK(check_framebuffer(cc, l, size) == MemStatus::Invalid);
  l = good;
  l.plane[1].offset += 32;   // not on a CCS line
  CHECK(check_framebuffer(cc, l, size) == MemStatus::Invalid);
  l = good;
  l.plane[0].offset = 4096;   // main not 64 KiB aligned
  CHECK(check_framebuffer(cc, l, size) == MemStatus::Invalid);
  l = good;
  l.plane[2].pitch = 32;   // clear-colour pitch not a multiple of 64
  CHECK(check_framebuffer(cc, l, size) == MemStatus::Invalid);
  l = good;
  l.plane[2].offset += 16;
  CHECK(check_framebuffer(cc, l, size) == MemStatus::Invalid);
  // Outside the buffer, also near the top of the address range.
  CHECK(check_framebuffer(cc, good, 8388500) == MemStatus::Invalid);   // the clear colour ends at 8388512
  CHECK(check_framebuffer(cc, good, 8388512) == MemStatus::Ok);
  l = good;
  l.plane[2].offset = ~uint64_t{0} - 63;   // (offset + size would wrap)
  CHECK(check_framebuffer(cc, l, size) == MemStatus::Invalid);
  // The clear colour inside the CCS.
  l = good;
  l.plane[2].offset = good.plane[1].offset;
  CHECK(check_framebuffer(cc, l, size) == MemStatus::Invalid);
  // The UV plane of a media-compressed NV12 buffer over the Y plane.
  XeLpFbRequest mc = cc;
  mc.modifier = kModYTiledGen12McCcs, mc.format = XeLpFbFormat::Nv12;
  CHECK(framebuffer_layout(mc, &l) == MemStatus::Ok);
  l.plane[1].offset = 0x10000;
  CHECK(check_framebuffer(mc, l, l.total_bytes) == MemStatus::Invalid);
}

static void test_clear_color() {
  XeLpClearColor c;
  c.raw[0] = 0x3f800000u, c.raw[1] = 0, c.raw[2] = 0x3f000000u, c.raw[3] = 0x3f800000u;
  c.converted = 0x11223344ff8000ffull;
  c.flags_3d = 0x8000000000000001ull;
  uint8_t block[32] = {};
  CHECK(write_clear_color(ArrayView<uint8_t>(block, 32), c));
  CHECK(block[0] == 0x00 && block[3] == 0x3f && block[16] == 0xff && block[19] == 0xff && block[20] == 0x44 && block[23] == 0x11 &&
        block[24] == 0x01 && block[31] == 0x80);
  XeLpClearColor back;
  CHECK(read_clear_color(ArrayView<const uint8_t>(block, 32), &back));
  CHECK(back.raw[0] == c.raw[0] && back.raw[2] == c.raw[2] && back.converted == c.converted && back.flags_3d == c.flags_3d);
  // Truncated.
  CHECK(!write_clear_color(ArrayView<uint8_t>(block, 31), c));
  CHECK(!read_clear_color(ArrayView<const uint8_t>(block, 31), &back) && !read_clear_color(ArrayView<const uint8_t>(block, 32), nullptr));
  // Every single bit flip changes exactly that bit of the decoded block.
  for (uint32_t bit = 0; bit < 256; ++bit) {
    uint8_t flipped[32];
    for (uint32_t i = 0; i < 32; ++i) flipped[i] = block[i];
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    XeLpClearColor f;
    CHECK(read_clear_color(ArrayView<const uint8_t>(flipped, 32), &f));
    const uint32_t dword = bit / 32, in = bit % 32;
    uint32_t got = 0, want = 0;
    if (dword < 4) {
      got = f.raw[dword], want = c.raw[dword];
    } else if (dword < 6) {
      got = static_cast<uint32_t>(f.converted >> (32 * (dword - 4))), want = static_cast<uint32_t>(c.converted >> (32 * (dword - 4)));
    } else {
      got = static_cast<uint32_t>(f.flags_3d >> (32 * (dword - 6))), want = static_cast<uint32_t>(c.flags_3d >> (32 * (dword - 6)));
    }
    CHECK((got ^ want) == (1u << in));
  }
}

int main() {
  test_ccs_rules();
  test_clear_rules();
  test_fcv();
  test_alignment();
  test_layouts();
  test_check();
  test_clear_color();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpSurfaceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeLpSurfaceTest: all passed\n");
  return 0;
}
