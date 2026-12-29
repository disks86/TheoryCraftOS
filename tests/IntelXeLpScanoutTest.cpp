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

// Scan-out of Gen12 CCS framebuffers (docs/Hardware/Intel/Gen12XeLP.md 12, J1): the caching choice, the modifier and format maps, the
// plane state handed to the DisplaySkylakeAndLater unit for modifiers 6, 7 and 8 (checked with that unit's own check_plane and
// plane_regs: PLANE_CTL decompression bits, AUX_DIST, PLANE_CC_VAL), and every refusal, with truncated and bit-flipped clear-colour
// blocks.
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpMocs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpScanout.hpp"

using namespace hardware::intel_xelp;
using hardware::intel_mem::MemStatus;
namespace disp = hardware::intel_display_skl;

static int g_failed = 0;
#define CHECK(cond)                                                             \
  do {                                                                          \
    if (!(cond)) {                                                              \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                               \
    }                                                                           \
  } while (0)

static XeLpFeatures features_for(uint16_t device) {
  XeLpIdentity id;
  CHECK(identify(kIntelVendor, device, 0, &id));
  return features_of(id);
}

static disp::DisplayInfo tiger_lake_display() {
  disp::DisplayInfo info;
  info.platform = disp::Platform::TigerLake;
  info.version = 12;
  info.pipe_mask = 0xF;
  for (uint8_t& p : info.planes_per_pipe) p = 7;
  return info;
}

// A framebuffer laid out by framebuffer_layout, mapped at `ggtt`.
static XeLpScanoutFb fb_of(uint64_t modifier, disp::PixelFormat format, uint32_t w, uint32_t h, uint64_t ggtt) {
  XeLpScanoutFb fb;
  fb.format = format;
  fb.modifier = modifier;
  fb.width = w, fb.height = h;
  XeLpScanoutFormat f;
  CHECK(scanout_format(format, &f));
  XeLpFbRequest r;
  r.modifier = modifier;
  r.format = f.format;
  r.bits_per_pixel = f.format == XeLpFbFormat::Packed ? f.bits_per_pixel : 32;
  r.width = w, r.height = h;
  CHECK(framebuffer_layout(r, &fb.layout) == MemStatus::Ok);
  fb.buffer_bytes = fb.layout.total_bytes;
  fb.ggtt_address = ggtt;
  return fb;
}

static void test_caching() {
  const XeLpFeatures tgl = features_for(0x9a49), adls = features_for(0x4680), dg1 = features_for(0x4905);
  for (const XeLpFeatures* f : {&tgl, &adls}) {
    const XeLpScanoutCaching k = scanout_caching(*f, false), m = scanout_caching(*f, true);
    CHECK(k.mocs == 61 && k.pat == 2);
    CHECK(m.mocs == 61 && m.pat == 1);
  }
  const XeLpScanoutCaching d = scanout_caching(dg1, false);
  CHECK(d.mocs == mocs_usage(MocsTableKind::Dg1).displayable && d.mocs != 61 && d.pat == 2);
}

static void test_maps() {
  disp::Modifier m = disp::Modifier::Linear;
  CHECK(scanout_modifier(kModYTiledGen12RcCcs, &m) == MemStatus::Ok && m == disp::Modifier::YTiledGen12RcCcs);
  CHECK(scanout_modifier(kModYTiledGen12McCcs, &m) == MemStatus::Ok && m == disp::Modifier::YTiledGen12McCcs);
  CHECK(scanout_modifier(kModYTiledGen12RcCcsCc, &m) == MemStatus::Ok && m == disp::Modifier::YTiledGen12RcCcsCc);
  for (uint64_t bad : {uint64_t{0}, kModifierIntelVendor | 2, kModifierIntelVendor | 9, kModYTiledGen12RcCcs | (uint64_t{1} << 57)})
    CHECK(scanout_modifier(bad, &m) == MemStatus::Unsupported);
  CHECK(scanout_modifier(kModYTiledGen12RcCcs, nullptr) == MemStatus::BadArgument);

  XeLpScanoutFormat f;
  CHECK(scanout_format(disp::PixelFormat::Xrgb8888, &f) && f.format == XeLpFbFormat::Packed && f.bits_per_pixel == 32);
  CHECK(scanout_format(disp::PixelFormat::Rgb565, &f) && f.bits_per_pixel == 16);
  CHECK(scanout_format(disp::PixelFormat::Abgr16161616F, &f) && f.bits_per_pixel == 64);
  CHECK(scanout_format(disp::PixelFormat::Yuyv, &f) && f.format == XeLpFbFormat::Packed && f.bits_per_pixel == 16);
  CHECK(scanout_format(disp::PixelFormat::Y210, &f) && f.bits_per_pixel == 32);
  CHECK(scanout_format(disp::PixelFormat::Xvyu16161616, &f) && f.bits_per_pixel == 64);
  CHECK(scanout_format(disp::PixelFormat::Nv12, &f) && f.format == XeLpFbFormat::Nv12);
  CHECK(scanout_format(disp::PixelFormat::P016, &f) && f.format == XeLpFbFormat::P01x);
  CHECK(!scanout_format(disp::PixelFormat::Count, &f) && !scanout_format(disp::PixelFormat::Xrgb8888, nullptr));
  // Every display format agrees with the display unit's bytes per pixel.
  for (uint32_t i = 0; i < static_cast<uint32_t>(disp::PixelFormat::Count); ++i) {
    const auto pf = static_cast<disp::PixelFormat>(i);
    CHECK(scanout_format(pf, &f));
    const disp::FormatInfo fi = disp::format_info(pf);
    CHECK(fi.semi_planar == (f.format != XeLpFbFormat::Packed));
    if (!fi.semi_planar) CHECK(f.bits_per_pixel == uint32_t{fi.cpp} * 8);
  }
}

static void test_render_compressed() {
  const disp::DisplayInfo info = tiger_lake_display();
  XeLpScanoutFb fb = fb_of(kModYTiledGen12RcCcs, disp::PixelFormat::Xrgb8888, 1920, 1080, 0x1000000);
  disp::PlaneState s;
  s.crtc_x = 10, s.crtc_y = 20;
  CHECK(scanout_plane_state(fb, &s) == MemStatus::Ok);
  CHECK(s.modifier == disp::Modifier::YTiledGen12RcCcs && s.format == disp::PixelFormat::Xrgb8888);
  CHECK(s.fb_width == 1920 && s.fb_height == 1080 && s.pitch == 7680);
  CHECK(s.surface == 0x1000000 && s.src_w == 1920 && s.src_h == 1080 && s.crtc_x == 10 && s.crtc_y == 20);
  CHECK(s.aux_distance == fb.layout.plane[1].offset && (s.aux_distance & 0xfff) == 0 && s.aux_stride == 0 && s.clear_color == 0);
  CHECK(disp::check_plane(info, disp::PchType::Tgp, 0, 0, s) == disp::PlaneStatus::Ok);
  disp::PlaneRegisters r;
  CHECK(disp::plane_regs(info, disp::PchType::Tgp, 0, 0, s, 0xFF, false, &r) == disp::PlaneStatus::Ok);
  CHECK(r.write_aux && r.aux_dist == s.aux_distance && !r.write_cc);
  CHECK(r.surf == 0x1000000 && r.stride == 7680 / 128);

  // A source rectangle already set is kept.
  disp::PlaneState part;
  part.src_x = 64, part.src_y = 32, part.src_w = 640, part.src_h = 480;
  CHECK(scanout_plane_state(fb, &part) == MemStatus::Ok && part.src_x == 64 && part.src_w == 640 && part.src_h == 480);
}

static void test_media_compressed() {
  const disp::DisplayInfo info = tiger_lake_display();
  XeLpScanoutFb fb = fb_of(kModYTiledGen12McCcs, disp::PixelFormat::Yuyv, 1280, 720, 0x2000000);
  disp::PlaneState s;
  CHECK(scanout_plane_state(fb, &s) == MemStatus::Ok);
  CHECK(s.modifier == disp::Modifier::YTiledGen12McCcs && s.pitch == 2560 && s.aux_distance == fb.layout.plane[1].offset);
  CHECK(disp::check_plane(info, disp::PchType::Tgp, 0, 0, s) == disp::PlaneStatus::Ok);
  disp::PlaneRegisters r;
  CHECK(disp::plane_regs(info, disp::PchType::Tgp, 0, 0, s, 0xFF, false, &r) == disp::PlaneStatus::Ok && r.write_aux);

  // Two-plane YUV with media compression: laid out, but the display cannot take the Y plane's CCS (R10).
  XeLpScanoutFb nv12 = fb_of(kModYTiledGen12McCcs, disp::PixelFormat::Nv12, 1280, 720, 0x2000000);
  disp::PlaneState before;
  before.pitch = 1234;
  disp::PlaneState t = before;
  CHECK(scanout_plane_state(nv12, &t) == MemStatus::Unsupported && t.pitch == 1234);
}

static void test_clear_color() {
  const disp::DisplayInfo info = tiger_lake_display();
  XeLpScanoutFb fb = fb_of(kModYTiledGen12RcCcsCc, disp::PixelFormat::Argb8888, 800, 600, 0x3000000);
  CHECK(fb.layout.planes == 3);
  uint8_t block[32] = {};
  XeLpClearColor c;
  c.raw[0] = 0x3f800000, c.raw[3] = 0x3f800000;
  c.converted = 0x00000000ff0000ffull;
  c.flags_3d = 0xdeadbeefcafef00dull;
  CHECK(write_clear_color(ArrayView<uint8_t>(block, sizeof(block)), c));
  fb.clear_color_block = ArrayView<const uint8_t>(block, sizeof(block));
  disp::PlaneState s;
  CHECK(scanout_plane_state(fb, &s) == MemStatus::Ok && s.clear_color == 0x00000000ff0000ffull);
  CHECK(disp::check_plane(info, disp::PchType::Tgp, 0, 0, s) == disp::PlaneStatus::Ok);
  disp::PlaneRegisters r;
  CHECK(disp::plane_regs(info, disp::PchType::Tgp, 0, 0, s, 0xFF, false, &r) == disp::PlaneStatus::Ok);
  CHECK(r.write_cc && r.cc_val == 0x00000000ff0000ffull && r.write_aux);

  // Every bit flip of the converted colour reaches PLANE_CC_VAL; flips of the raw colour and 3D flags do not.
  for (uint32_t bit = 0; bit < 256; ++bit) {
    uint8_t flipped[32];
    memcpy(flipped, block, sizeof(flipped));
    flipped[bit / 8] ^= uint8_t(1u << (bit % 8));
    fb.clear_color_block = ArrayView<const uint8_t>(flipped, sizeof(flipped));
    disp::PlaneState f;
    CHECK(scanout_plane_state(fb, &f) == MemStatus::Ok);
    const bool converted = bit >= 128 && bit < 192;
    CHECK((f.clear_color != c.converted) == converted);
    if (converted) CHECK((f.clear_color ^ c.converted) == uint64_t{1} << (bit - 128));
  }
  // Truncated blocks.
  for (uint32_t n = 0; n < 32; ++n) {
    fb.clear_color_block = ArrayView<const uint8_t>(block, n);
    disp::PlaneState f;
    CHECK(scanout_plane_state(fb, &f) == MemStatus::BadArgument);
  }
}

static void test_refusals() {
  const XeLpScanoutFb good = fb_of(kModYTiledGen12RcCcs, disp::PixelFormat::Xrgb8888, 1024, 768, 0x1000000);
  disp::PlaneState s;
  CHECK(scanout_plane_state(good, nullptr) == MemStatus::BadArgument);

  XeLpScanoutFb fb = good;
  fb.modifier = kModifierIntelVendor | 2;   // Y-tiled without CCS: not this unit's hand-over
  CHECK(scanout_plane_state(fb, &s) == MemStatus::Unsupported);
  fb = good, fb.format = disp::PixelFormat::Count;
  CHECK(scanout_plane_state(fb, &s) == MemStatus::BadArgument);
  fb = good, fb.width = 0;
  CHECK(scanout_plane_state(fb, &s) == MemStatus::BadArgument);
  fb = good, fb.layout.plane[0].pitch = 4096 + 512 * 3;   // CCS pitch no longer main / 8
  CHECK(scanout_plane_state(fb, &s) == MemStatus::Invalid);
  fb = good, fb.buffer_bytes = good.layout.plane[1].offset;   // the CCS falls outside the buffer
  CHECK(scanout_plane_state(fb, &s) == MemStatus::Invalid);
  fb = good, fb.layout.planes = 3;
  CHECK(scanout_plane_state(fb, &s) == MemStatus::Invalid);

  // GGTT address: 64 KiB alignment, below 4 GiB with the whole buffer.
  fb = good, fb.ggtt_address = 0x1008000;
  CHECK(scanout_plane_state(fb, &s) == MemStatus::BadArgument);
  fb = good, fb.ggtt_address = uint64_t{1} << 32;
  CHECK(scanout_plane_state(fb, &s) == MemStatus::BadArgument);
  fb = good, fb.ggtt_address = (uint64_t{1} << 32) - 0x10000;   // aligned, but the buffer runs past 4 GiB
  CHECK(scanout_plane_state(fb, &s) == MemStatus::BadArgument);
  fb = good, fb.ggtt_address = ~uint64_t{0} & ~uint64_t{0xffff};   // no wrap-around in the check
  CHECK(scanout_plane_state(fb, &s) == MemStatus::BadArgument);
  fb = good, fb.ggtt_address = (uint64_t{1} << 32) - fb.buffer_bytes;
  fb.ggtt_address &= ~uint64_t{0xffff};
  CHECK(scanout_plane_state(fb, &s) == MemStatus::Ok);

  // A CCS plane on a 64-byte line but not a 4 KiB page (valid for 9.7, not for AUX_DIST), and one before its main plane.
  fb = good;
  fb.layout.plane[1].offset += 64;
  fb.buffer_bytes += 4096;
  CHECK(scanout_plane_state(fb, &s) == MemStatus::BadArgument);
  fb = good;
  {
    const uint64_t ccs_bytes = fb.layout.plane[1].pitch * uint64_t{768 / 32};
    fb.layout.plane[1].offset = 0;
    fb.layout.plane[0].offset = 0x10000;
    fb.buffer_bytes = 0x10000 + good.layout.plane[0].pitch * uint64_t{768};
    CHECK(ccs_bytes <= 0x10000);
  }
  CHECK(scanout_plane_state(fb, &s) == MemStatus::BadArgument);

  // Modifier 8 without its clear colour.
  XeLpScanoutFb cc = fb_of(kModYTiledGen12RcCcsCc, disp::PixelFormat::Xrgb8888, 256, 256, 0x1000000);
  CHECK(scanout_plane_state(cc, &s) == MemStatus::BadArgument);

  // A refused state leaves the caller's state untouched.
  disp::PlaneState keep;
  keep.pitch = 77, keep.surface = 0x5000;
  fb = good, fb.ggtt_address = 0x1008000;
  CHECK(scanout_plane_state(fb, &keep) == MemStatus::BadArgument && keep.pitch == 77 && keep.surface == 0x5000);
}

int main() {
  test_caching();
  test_maps();
  test_render_compressed();
  test_media_compressed();
  test_clear_color();
  test_refusals();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpScanoutTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeLpScanoutTest: all passed\n");
  return 0;
}
