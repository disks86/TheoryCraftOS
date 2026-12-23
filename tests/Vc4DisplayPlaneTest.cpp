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

// Vc4DisplayPlane: formats, the scaling choice, PPF and TPZ words, source offsets for linear, T-format and SAND layouts, the GEN4, GEN5 and GEN6 plane
// entries, the Raspberry Pi kernel's corrections, clipping, TV margins, every refusal, and the load and core-clock arithmetic
// (docs/Hardware/Broadcom/Vc4Display.md sections 9, 10.1 to 10.4, 15; Vc4Display.Downstream.md section 4). Every expected word is worked out by hand from
// the document (the arithmetic is in the comments), not taken from the code.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayPlane.hpp"

using namespace hardware;
using namespace hardware::vc4_display;
using table::Format;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t fx(uint32_t pixels) { return pixels << 16; }

const ChipInfo& gen4() { return chip_info(Chip::Bcm2835); }
const ChipInfo& gen5() { return chip_info(Chip::Bcm2711); }
const ChipInfo& c0() { return chip_info(Chip::Bcm2712C0); }
const ChipInfo& d0() { return chip_info(Chip::Bcm2712D0); }

CrtcGeometry screen(uint32_t w = 1920, uint32_t h = 1080) {
  CrtcGeometry g;
  g.hdisplay = w;
  g.vdisplay = h;
  return g;
}

// A full-screen plane of `format` at 1:1.
PlaneState rgb_plane(Format format, uint32_t w, uint32_t h, uint32_t cpp, uint64_t address) {
  PlaneState s;
  s.format = format;
  s.fb_width = w;
  s.fb_height = h;
  s.pitch[0] = w * cpp;
  s.address[0] = address;
  s.src_w = fx(w);
  s.src_h = fx(h);
  s.crtc_w = w;
  s.crtc_h = h;
  return s;
}

std::vector<uint32_t> words(const PlaneEntry& e) { return std::vector<uint32_t>(e.words, e.words + e.count); }

KernelWords kernels() {
  KernelWords k;
  k.default_kernel = 32;
  return k;
}

void formats() {
  CHECK(!format_info(Format::P030, Generation::Gen4));
  CHECK(!format_info(Format::Xrgb2101010, Generation::Gen4));
  CHECK(format_info(Format::P030, Generation::Gen5).has_value());
  const FormatInfo x4 = *format_info(Format::Xrgb8888, Generation::Gen4);
  CHECK(x4.order == 3 && x4.hvs == table::HvsFormat::Rgba8888 && x4.planes == 1 && x4.cpp[0] == 4 && !x4.has_alpha && !x4.yuv);
  CHECK(format_info(Format::Xrgb8888, Generation::Gen5)->order == 2);
  const FormatInfo nv12 = *format_info(Format::Nv12, Generation::Gen6);
  CHECK(nv12.planes == 2 && nv12.hsub == 2 && nv12.vsub == 2 && nv12.cpp[0] == 1 && nv12.cpp[1] == 2 && nv12.yuv);
  const FormatInfo nv16 = *format_info(Format::Nv16, Generation::Gen4);
  CHECK(nv16.hsub == 2 && nv16.vsub == 1);
  CHECK(format_info(Format::Yuv444, Generation::Gen4)->hsub == 1 && format_info(Format::Yvu420, Generation::Gen4)->order == 1);
  CHECK(format_info(Format::Argb1555, Generation::Gen4)->has_alpha && format_info(Format::Rgb888, Generation::Gen4)->cpp[0] == 3);
  CHECK(!format_info(static_cast<Format>(200), Generation::Gen5));
  // The GEN6 16-bit-container YUV 4:2:0 formats (Vc4Display.Downstream.md section 1): GEN6 only, pixel order XYCBCR.
  CHECK(!format_info(Format::P010, Generation::Gen4) && !format_info(Format::P010, Generation::Gen5) && !format_info(Format::S010, Generation::Gen5));
  const FormatInfo p010 = *format_info(Format::P010, Generation::Gen6);
  CHECK(p010.hvs == table::HvsFormat::Yuv4201562plane && static_cast<uint32_t>(p010.hvs) == 24 && p010.order == reg::kHvsPixelOrderXycbcr);
  CHECK(p010.planes == 2 && p010.hsub == 2 && p010.vsub == 2 && p010.cpp[0] == 2 && p010.cpp[1] == 4 && p010.yuv);
  CHECK(format_info(Format::P012, Generation::Gen6)->hvs == table::HvsFormat::Yuv4201562plane &&
        format_info(Format::P016, Generation::Gen6)->hvs == table::HvsFormat::Yuv4201562plane);
  CHECK(static_cast<uint32_t>(format_info(Format::S016, Generation::Gen6)->hvs) == 25 &&
        static_cast<uint32_t>(format_info(Format::S012, Generation::Gen6)->hvs) == 29 &&
        static_cast<uint32_t>(format_info(Format::S010, Generation::Gen6)->hvs) == 31);
  const FormatInfo s010 = *format_info(Format::S010, Generation::Gen6);
  CHECK(s010.planes == 3 && s010.cpp[0] == 2 && s010.cpp[1] == 2 && s010.cpp[2] == 2 && s010.hsub == 2 && s010.vsub == 2);
}

// A cropped linear P010 and S010 plane on BCM2712: 2-byte luma samples, 4-byte CbCr pairs, CTL0 PIXEL_FORMAT 24 / 31.
void gen6_yuv16() {
  PlaneState s;
  s.format = Format::P010;
  s.fb_width = 1920;
  s.fb_height = 1080;
  s.address[0] = 0x10000000;
  s.address[1] = 0x10400000;
  s.pitch[0] = s.pitch[1] = 3840;
  s.src_x = fx(64);
  s.src_y = fx(32);
  s.src_w = fx(1280);
  s.src_h = fx(720);
  s.crtc_w = 1280;
  s.crtc_h = 720;
  PlanePlan plan;
  CHECK(plan_plane(c0(), PlaneRules::Downstream, s, screen(), plan) == PlaneError::Ok);
  CHECK(plan.pointer[0] == 0x10000000ull + 32 * 3840 + 64 * 2 && plan.pointer[1] == 0x10400000ull + 16 * 3840 + 32 * 4);
  PlaneEntry e;
  CHECK(build_entry(c0(), kernels(), plan, e) && reg::kScaler6Ctl0PixelFormat.take(e.words[0]) == 24 && reg::kScaler6Ctl0Orderrgba.take(e.words[0]) == 0);
  CHECK(plan_plane(d0(), PlaneRules::Downstream, s, screen(), plan) == PlaneError::Ok && build_entry(d0(), kernels(), plan, e));
  CHECK(plan_plane(gen5(), PlaneRules::Downstream, s, screen(), plan) == PlaneError::BadFormat);
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::BadFormat);

  s.format = Format::S010;
  s.address[2] = 0x10600000;
  s.pitch[1] = s.pitch[2] = 1920;
  CHECK(plan_plane(c0(), PlaneRules::Downstream, s, screen(), plan) == PlaneError::Ok);
  CHECK(plan.pointer[1] == 0x10400000ull + 16 * 1920 + 32 * 2 && plan.pointer[2] == 0x10600000ull + 16 * 1920 + 32 * 2);
  CHECK(build_entry(c0(), kernels(), plan, e) && reg::kScaler6Ctl0PixelFormat.take(e.words[0]) == 31);
  // A chroma plane without a pitch is refused.
  s.pitch[2] = 0;
  CHECK(plan_plane(c0(), PlaneRules::Downstream, s, screen(), plan) == PlaneError::BadFramebuffer);
}

void scaling_choice() {
  CHECK(scaling_mode(fx(1920), 1920) == Filter::None);
  CHECK(scaling_mode(fx(1920), 1280) == Filter::Ppf);    // 3 * 1280 = 3840 >= 2 * 1920
  CHECK(scaling_mode(fx(1920), 1279) == Filter::Tpz);
  CHECK(scaling_mode(fx(100), 200) == Filter::Ppf);      // up-scale
  CHECK(scaling_mode(fx(100) + 0x8000, 100) == Filter::None);   // the integer part decides
  CHECK(scl_code(Filter::Ppf, Filter::Ppf) == 0 && scl_code(Filter::Tpz, Filter::Ppf) == 1 && scl_code(Filter::Ppf, Filter::Tpz) == 2);
  CHECK(scl_code(Filter::Tpz, Filter::Tpz) == 3 && scl_code(Filter::Ppf, Filter::None) == 4 && scl_code(Filter::None, Filter::Ppf) == 5);
  CHECK(scl_code(Filter::None, Filter::Tpz) == 6 && scl_code(Filter::Tpz, Filter::None) == 7);
}

void scaling_words() {
  // Mainline channel 0, 1920 -> 1280 from 0: scale 0x18000, offset -32, offset2 0 -> phase 0x60.
  CHECK(ppf_word(PlaneRules::Mainline, fx(1920), 1280, 0, false, false, 0, false) == 0x41800060);
  // Downstream adds scale >> 11 = 48: phase 16.
  CHECK(ppf_word(PlaneRules::Downstream, fx(1920), 1280, 0, false, false, 0, false) == 0x41800010);
  // Chroma 960 -> 1280: scale 0xc000. Mainline: ((0 >> 10) >> 1) - 16 = -16 -> 0x70. Downstream horizontal siting 0: (-32 >> 1) + 24 = 8.
  CHECK(ppf_word(PlaneRules::Mainline, fx(960), 1280, 0, true, true, 0, false) == 0x40c00070);
  CHECK(ppf_word(PlaneRules::Downstream, fx(960), 1280, 0, true, true, 0, false) == 0x40c00008);
  // Downstream vertical siting 0x8000: (0 - 32 - 32) >> 1 = -32, + 24 = -8 -> 0x78.
  CHECK(ppf_word(PlaneRules::Downstream, fx(960), 1280, 0, true, true, 0x8000, false) == 0x40c00078);
  // Channel 0 rounds the scale down to even: 100 -> 60: 109226.67 -> 109226. Mainline start 0xffff: 63 - 32 = 31.
  CHECK(ppf_word(PlaneRules::Mainline, fx(100), 60, 0xffff, false, false, 0, false) == (0x40000000u | (109226u << 8) | 31));
  // Downstream: 31 + (109226 >> 11 = 53) = 84, clamped to 63; nearest adds NOINTERP.
  CHECK(ppf_word(PlaneRules::Downstream, fx(100), 60, 0xffff, false, false, 0, false) == 0x41aaaa3f);
  CHECK(ppf_word(PlaneRules::Downstream, fx(100), 60, 0xffff, false, false, 0, true) == 0xc1aaaa3f);
  CHECK(ppf_word(PlaneRules::Mainline, fx(100), 60, 0xffff, false, false, 0, true) == (0x40000000u | (109226u << 8) | 31));   // no NOINTERP
  CHECK(ppf_word(PlaneRules::Mainline, fx(100), 0, 0, false, false, 0, false) == 0);

  // TPZ 1920 -> 600: scale 209715 = 0x33333, recip 0xffffffff / 209715 = 0x5000.
  const Optional<TpzWords> t = tpz_words(PlaneRules::Mainline, fx(1920), 600);
  CHECK(t && t->scale_word == 0x03333300 && t->recip_word == 0x5000);
  CHECK(!tpz_words(PlaneRules::Mainline, fx(8192), 1));       // 0x20000000 > the 21-bit SCALE
  CHECK(!tpz_words(PlaneRules::Downstream, fx(8192), 1));
  CHECK(!tpz_words(PlaneRules::Mainline, fx(1), 0));
  // An up-scaling TPZ: mainline scale 0x8000, recip 0x1ffff truncated to 0xffff; downstream 0x10001 / 0xffff.
  const Optional<TpzWords> up_m = tpz_words(PlaneRules::Mainline, fx(100), 200);
  CHECK(up_m && up_m->scale_word == 0x00800000 && up_m->recip_word == 0xffff);
  const Optional<TpzWords> up_d = tpz_words(PlaneRules::Downstream, fx(100), 200);
  CHECK(up_d && up_d->scale_word == 0x01000100 && up_d->recip_word == 0xffff);
}

void gen4_rgb_unity() {
  PlaneState s = rgb_plane(Format::Xrgb8888, 1920, 1080, 4, 0x40000000);
  PlanePlan plan;
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::Ok);
  CHECK(plan.visible && plan.unity && plan.lbm_size == 0 && plan.width == 1920 && plan.height == 1080);
  PlaneEntry e;
  CHECK(build_entry(gen4(), kernels(), plan, e));
  // CTL0: VALID | SIZE 7 | ORDER 3 (ABGR) | RGBA_EXPAND round | UNITY | RGBA8888 (7).
  const std::vector<uint32_t> expected = {0x47007817, 0xff000000, 0x44380780, 0xc0c0c0c0, 0x40000000, 0xc0c0c0c0, 0x1e00};
  CHECK(words(e) == expected);
  CHECK(e.pos0 == 1 && e.pos2 == 2 && e.ptr0 == 4 && e.lbm == kNoWord && e.pointers == 1);
  CHECK(!fill_lbm(e, 64));
  // Reflected: CTL0 HFLIP | VFLIP, the pointer at the last line (1079 * 7680).
  s.reflect_x = s.reflect_y = true;
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::Ok);
  CHECK(build_entry(gen4(), kernels(), plan, e));
  CHECK(e.words[0] == (0x47007817u | (1u << 16) | (1u << 15)) && e.words[4] == 0x40000000u + 1079u * 7680u);
  CHECK(plan.source_offset == 1079u * 7680u);
}

void gen5_rgb_alpha() {
  PlaneState s = rgb_plane(Format::Argb8888, 640, 480, 4, 0xc0001000);
  s.crtc_x = 100;
  s.crtc_y = 50;
  s.alpha = 0x8000;
  s.blend = BlendMode::Coverage;
  PlanePlan plan;
  CHECK(plan_plane(gen5(), PlaneRules::Downstream, s, screen(), plan) == PlaneError::Ok);
  PlaneEntry e;
  CHECK(build_entry(gen5(), kernels(), plan, e));
  // CTL0 VALID | SIZE 8 | ORDER 2 | ALPHA_EXPAND | RGB_EXPAND | UNITY (15) | 7; POS0 Y 50, X 100; CTL2 PIPELINE, MIX, ALPHA 0x800; POS2 480/640.
  const std::vector<uint32_t> expected = {0x4800d807, 0x00320064, 0x10008000, 0x01e00280, 0xc0c0c0c0, 0xc0001000, 0xc0c0c0c0, 0xa00};
  CHECK(words(e) == expected);
  // Premultiplied: PIPELINE | PREMULT; blending "none": FIXED; opaque: no MIX.
  s.blend = BlendMode::Premultiplied;
  s.alpha = kOpaque;
  CHECK(plan_plane(gen5(), PlaneRules::Downstream, s, screen(), plan) == PlaneError::Ok && build_entry(gen5(), kernels(), plan, e));
  CHECK(e.words[2] == (0x20000000u | 0xfff0u));
  s.blend = BlendMode::None;
  CHECK(plan_plane(gen5(), PlaneRules::Downstream, s, screen(), plan) == PlaneError::Ok && build_entry(gen5(), kernels(), plan, e));
  CHECK(e.words[2] == (0x40000000u | 0xfff0u));
  // Reflection lives in POS0 on GEN5.
  s.reflect_x = s.reflect_y = true;
  CHECK(plan_plane(gen5(), PlaneRules::Downstream, s, screen(), plan) == PlaneError::Ok && build_entry(gen5(), kernels(), plan, e));
  CHECK(e.words[1] == (0x80000000u | 0x00320064u | 0x8000u) && (e.words[0] & 0x18000u) == 0x8000u);
  CHECK(e.words[5] == 0xc0001000u + 479u * 2560u);
}

void gen6_rgb() {
  PlaneState s = rgb_plane(Format::Xrgb8888, 1920, 1080, 4, 0x123456000ull);
  PlanePlan plan;
  CHECK(plan_plane(c0(), PlaneRules::Downstream, s, screen(), plan) == PlaneError::Ok);
  // UPM: (7680 + 62) / 32 = 241 words, 7712 bytes, two lines 15424, rounded to 256: 15616.
  CHECK(plan.upm_bytes[0] == 15616 && plan.lbm_size == 0);
  PlaneEntry e;
  CHECK(build_entry(c0(), kernels(), plan, e));
  // CTL0 VALID | NEXT 9 | UNITY | ORDERRGBA 2 | 7; POS0 0; CTL2 FIXED | ALPHA 0xfff; POS2 1079/1919; POS3; PTR0 upper 1; PTR1; PTR2 7680; END.
  std::vector<uint32_t> expected = {0x4900c007, 0, 0x4000fff0, 0x0437077f, 0xc0c0c0c0, 0x01, 0x23456000, 7680, 0x80000000};
  CHECK(words(e) == expected);
  CHECK(e.pointer[0] == 5 && e.upm_bytes[0] == 15616);
  CHECK(fill_upm(e, 0, 5, 3, 0) && e.words[5] == 0x00050801);   // UPM_BASE 5, HANDLE 2, BUFF_SIZE 0, UPPER 1
  CHECK(!fill_upm(e, 1, 5, 3, 0) && !fill_upm(e, 0, 5, 0, 0) && !fill_upm(e, 0, 5, 33, 0) && !fill_upm(e, 0, 0x2000, 1, 0) && !fill_upm(e, 0, 1, 1, 4));

  // D0: ALPHA_MASK FIXED for a format without alpha; CTL2 has no ALPHA_MODE, and PREMULT only with alpha in the format (downstream).
  CHECK(plan_plane(d0(), PlaneRules::Downstream, s, screen(), plan) == PlaneError::Ok && build_entry(d0(), kernels(), plan, e));
  CHECK(e.words[0] == (0x4900c007u | (3u << 18)) && e.words[2] == 0x0000fff0);
  CHECK(plan_plane(d0(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::Ok && build_entry(d0(), kernels(), plan, e));
  CHECK(e.words[2] == (0x20000000u | 0xfff0u));   // mainline sets PREMULT for premultiplied blending whatever the format
  s.format = Format::Argb8888;
  CHECK(plan_plane(d0(), PlaneRules::Downstream, s, screen(), plan) == PlaneError::Ok && build_entry(d0(), kernels(), plan, e));
  CHECK(e.words[0] == 0x4900c007u && e.words[2] == (0x20000000u | 0xfff0u));
  // Vertical reflection: VFLIP in PTR0 of the plane; HFLIP in POS0.
  s.reflect_y = s.reflect_x = true;
  CHECK(plan_plane(c0(), PlaneRules::Downstream, s, screen(), plan) == PlaneError::Ok && build_entry(c0(), kernels(), plan, e));
  CHECK(e.words[1] == 0x8000 && e.words[5] == 0x80000001u && e.words[6] == static_cast<uint32_t>(0x123456000ull + 1079ull * 7680));
  // Addresses beyond 40 bits are refused.
  s.address[0] = 0x10000000000ull;
  CHECK(plan_plane(c0(), PlaneRules::Downstream, s, screen(), plan) == PlaneError::BadPosition);
  CHECK(plan_plane(gen5(), PlaneRules::Downstream, rgb_plane(Format::Xrgb8888, 64, 64, 4, 0x100000000ull), screen(), plan) == PlaneError::BadPosition);
}

void gen4_nv12_scaled() {
  PlaneState s;
  s.format = Format::Nv12;
  s.fb_width = 1920;
  s.fb_height = 1080;
  s.address[0] = 0x40000000;
  s.address[1] = 0x40200000;
  s.pitch[0] = s.pitch[1] = 1920;
  s.src_w = fx(1920);
  s.src_h = fx(1080);
  s.crtc_w = 960;
  s.crtc_h = 540;
  PlanePlan plan;
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::Ok);
  CHECK(plan.x[0] == Filter::Tpz && plan.y[0] == Filter::Tpz && plan.x[1] == Filter::Ppf && plan.y[1] == Filter::Ppf && !plan.unity);
  // LBM GEN4: channel 0 horizontal TPZ -> crtc_w 960 pixels, 16 bytes (YUV): 15360 -> /2 = 7680 words.
  CHECK(plan.lbm_size == 7680);
  PlaneEntry e;
  CHECK(build_entry(gen4(), kernels(), plan, e));
  const std::vector<uint32_t> expected = {
      0x5b001b09,                                  // VALID | SIZE 27 | RGBA_EXPAND | SCL1 3 (luma TPZ/TPZ) | SCL0 0 (chroma PPF/PPF) | YUV420 2-plane (9)
      0xff000000,                                  // POS0: FIXED_ALPHA 0xff
      0x021c03c0,                                  // POS1: 540 x 960
      0x44380780,                                  // POS2: FIXED, 1080 x 1920
      0xc0c0c0c0,                                  // POS3
      0x40000000, 0x40200000,                      // pointers
      0xc0c0c0c0, 0xc0c0c0c0,                      // pointer contexts
      0x780, 0x780,                                // pitches
      0x00f00000, 0xe73304a8, 0x00066604,          // BT.601 limited
      0,                                           // LBM, filled at commit
      0x41000070, 0x41000070, 0xc0c0c0c0,          // chroma H-PPF, V-PPF + context (scale 1.0, phase -16)
      0x02000000, 0x7fff, 0x02000000, 0x7fff, 0xc0c0c0c0,   // luma H-TPZ, V-TPZ + context (scale 2.0, recip 0x7fff)
      0x20, 0x20, 0x20, 0x20,                      // PPF kernel at word 32
  };
  CHECK(words(e) == expected);
  CHECK(e.lbm == 14 && e.lbm_size == 7680 && fill_lbm(e, 0x1240) && e.words[14] == 0x1240);
  // BT.709 full range.
  s.encoding = ColorEncoding::Bt709;
  s.range = ColorRange::Full;
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::Ok && build_entry(gen4(), kernels(), plan, e));
  CHECK(e.words[11] == 0 && e.words[12] == 0xf4388400 && e.words[13] == 0x00064ddb);
  // Load: shift 1 (scaled). membus (1920 * 1080 * 2 * 1 + 960 * 540 * 1 * 2) * 60; hvs 2 * 960 * 540 * 60 >> 1.
  const PlaneLoad load = plane_load(plan, 60);
  CHECK(load.membus == 311040000ull && load.hvs == 31104000ull && load_acceptable(load));
  PlaneLoad heavy{0x60000001ull, 1};
  CHECK(!load_acceptable(heavy));
  heavy = PlaneLoad{1, 240000001ull};
  CHECK(!load_acceptable(heavy));
  // Downstream on GEN4: a chroma down-scale of exactly 1.5 is TPZ. 1440 -> 480: chroma 720 * 2 == 480 * 3.
  s.src_w = fx(1440);
  s.crtc_w = 480;
  CHECK(plan_plane(gen4(), PlaneRules::Downstream, s, screen(), plan) == PlaneError::Ok && plan.x[1] == Filter::Tpz);
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::Ok && plan.x[1] == Filter::Ppf);
  CHECK(plan_plane(gen5(), PlaneRules::Downstream, s, screen(), plan) == PlaneError::Ok && plan.x[1] == Filter::Ppf);   // GEN4 only
}

void tformat() {
  // 256 x 128 XRGB8888 T-format: 8 tiles of 32 pixels per row, pitch 1024. Source at (40, 40), 100 x 50.
  PlaneState s = rgb_plane(Format::Xrgb8888, 256, 128, 4, 0x40100000);
  s.layout = Layout::TFormat;
  s.pitch[0] = 1024;
  s.src_x = fx(40);
  s.src_y = fx(40);
  s.src_w = fx(100);
  s.src_h = fx(50);
  s.crtc_w = 100;
  s.crtc_h = 50;
  PlanePlan plan;
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::Ok);
  // tiles_l 1, tiles_r 7, tile row 1 (odd), tile_y 0, subtile_y 2, utile_y 0, x_off 8, y_off 40.
  CHECK(plan.pitch_word[0] == 0x20016807);
  // 1 * (8 << 12) + (2 << 8) = 33280; odd row: + 7 << 12 = 61952; - 2 << 10 = 59904.
  CHECK(plan.pointer[0] == 0x40100000u + 59904u && plan.tiling == 3);
  PlaneEntry e;
  CHECK(build_entry(gen4(), kernels(), plan, e) && ((e.words[0] >> 20) & 3) == 3);
  // Reflected: y = 89, tile row 2 (even), tile_y 1, subtile_y 2, utile_y 1, y_off 63 - 25 = 38, LINE_DIR.
  s.reflect_y = true;
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::Ok);
  CHECK(plan.pitch_word[0] == 0x2001a607);
  CHECK(plan.pointer[0] == 0x40100000u + 71184u);   // 65536 + 512 + 16 + 4096 + 1024
  // 16 bpp: 64-pixel tiles.
  PlaneState s16 = s;
  s16.format = Format::Rgb565;
  s16.reflect_y = false;
  s16.src_x = fx(70);
  CHECK(plan_plane(gen5(), PlaneRules::Mainline, s16, screen(), plan) == PlaneError::Ok);
  CHECK((plan.pitch_word[0] >> 26) == 6 && ((plan.pitch_word[0] >> 16) & 0x7f) == 1);
  // Refused: GEN6, a YUV format, a 24-bit format, a start beyond the pitch.
  CHECK(plan_plane(c0(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::BadLayout);
  PlaneState s24 = s;
  s24.format = Format::Rgb888;
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, s24, screen(), plan) == PlaneError::BadLayout);
  PlaneState narrow = s;
  narrow.pitch[0] = 128;   // one tile per row, the start in the second
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, narrow, screen(), plan) == PlaneError::BadPitch);
}

PlaneState sand_plane(Format format, Layout layout) {
  PlaneState s;
  s.format = format;
  s.layout = layout;
  s.sand_height = 1088;
  s.fb_width = 1920;
  s.fb_height = 1080;
  s.address[0] = 0x10000000;
  s.address[1] = 0x20000000;
  s.pitch[0] = s.pitch[1] = 128;
  s.src_x = fx(200);
  s.src_y = fx(10);
  s.src_w = fx(640);
  s.src_h = fx(360);
  s.crtc_w = 640;
  s.crtc_h = 360;
  return s;
}

void sand() {
  PlaneState s = sand_plane(Format::Nv12, Layout::Sand128);
  PlanePlan plan;
  CHECK(plan_plane(gen5(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::Ok);
  // 128 pixels per column: luma 1088 * 128 * 1 + 10 * 128 + 72 = 140616; chroma 1088 * 128 + 5 * 128 + 72 = 139976.
  CHECK(plan.pointer[0] == 0x10000000u + 140616u && plan.pointer[1] == 0x20000000u + 139976u);
  CHECK(plan.pitch_word[0] == 1088 && plan.pitch_word[1] == 1088 && plan.tiling == 2);
  PlaneEntry e;
  CHECK(build_entry(gen5(), kernels(), plan, e));
  CHECK(((e.words[0] >> 20) & 3) == 2 && (e.words[0] & 0x1f) == 9);
  // SAND64 / SAND256 tiling codes on GEN4/GEN5.
  s.layout = Layout::Sand64;
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::Ok && plan.tiling == 1);
  // 64 pixels per column: x 200 -> column 3, 8 in: 1088 * 64 * 3 + 10 * 64 + 8.
  CHECK(plan.pointer[0] == 0x10000000u + 1088u * 64u * 3u + 640u + 8u);
  s.layout = Layout::Sand256;
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::Ok && plan.tiling == 3);
  // GEN6: ADDR_MODE 1, PTR2 = PITCH 1088 | FETCH_COUNT ceil((640 + 200 % 32) / 32) - 1 = 20.
  s.layout = Layout::Sand128;
  CHECK(plan_plane(c0(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::Ok);
  CHECK(plan.tiling == 1 && plan.pitch_word[0] == 0x00140440 && plan.pitch_word[1] == 0x00140440);
  s.layout = Layout::Sand256;
  CHECK(plan_plane(c0(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::Ok && plan.tiling == 2);
  s.layout = Layout::Sand64;
  CHECK(plan_plane(c0(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::BadLayout);
  // Column height limits.
  s.layout = Layout::Sand128;
  s.sand_height = 0;
  CHECK(plan_plane(gen5(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::BadSandHeight);
  s.sand_height = 0x10000;
  CHECK(plan_plane(gen5(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::BadSandHeight);
  // Only NV12/NV21 (and P030 with SAND128).
  PlaneState rgb = sand_plane(Format::Xrgb8888, Layout::Sand128);
  CHECK(plan_plane(gen5(), PlaneRules::Mainline, rgb, screen(), plan) == PlaneError::BadLayout);

  // P030 at x = 230 on GEN6: column 2, r = 38. Mainline 12 per 128 bits: 3 * 16 + 2 = 50; downstream 24 per 256 bits: 32 + 14 = 46.
  PlaneState p = sand_plane(Format::P030, Layout::Sand128);
  p.src_x = fx(230);
  p.src_y = 0;
  CHECK(plan_plane(c0(), PlaneRules::Mainline, p, screen(), plan) == PlaneError::Ok);
  CHECK(plan.pointer[0] == 0x10000000u + 1088u * 128u * 2u + 50u && plan.pointer[1] == 0x20000000u + 1088u * 128u * 2u + 50u);
  CHECK(plan_plane(c0(), PlaneRules::Downstream, p, screen(), plan) == PlaneError::Ok);
  CHECK(plan.pointer[0] == 0x10000000u + 1088u * 128u * 2u + 46u);
  // FETCH_COUNT with 24 pixels per word: ceil((640 + 14) / 24) - 1 = 27. UPM stride downstream: align(1920, 96) * 4 / 3 = 2560 -> 5376 bytes.
  CHECK(plan.pitch_word[0] == 0x001b0440 && plan.upm_bytes[0] == 5376 && plan.upm_bytes[1] == 5376);
  CHECK(plan_plane(gen5(), PlaneRules::Mainline, p, screen(), plan) == PlaneError::Ok);
  CHECK(plan.pointer[0] == 0x10000000u + 1088u * 128u * 2u + 50u && plan.format.hvs == table::HvsFormat::Ycbcr10bit);
  p.layout = Layout::Sand256;
  CHECK(plan_plane(gen5(), PlaneRules::Mainline, p, screen(), plan) == PlaneError::BadLayout);
  p.layout = Layout::Linear;
  CHECK(plan_plane(gen5(), PlaneRules::Mainline, p, screen(), plan) == PlaneError::BadLayout);
  p.layout = Layout::Uif;
  CHECK(plan_plane(c0(), PlaneRules::Mainline, p, screen(), plan) == PlaneError::BadLayout);
  // Downstream NV12 SAND128 UPM stride: align(1920, 128) = 1920 -> (1982 / 32 = 61) * 32 * 2 = 3904 -> 4096.
  PlaneState n = sand_plane(Format::Nv12, Layout::Sand128);
  CHECK(plan_plane(c0(), PlaneRules::Downstream, n, screen(), plan) == PlaneError::Ok && plan.upm_bytes[0] == 4096);
}

void clipping_and_margins() {
  PlaneState s = rgb_plane(Format::Xrgb8888, 400, 300, 4, 0x40000000);
  s.crtc_x = -100;
  PlanePlan plan;
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::Ok);
  CHECK(plan.crtc_x == 0 && plan.crtc_w == 300 && plan.src_x == fx(100) && plan.src_w[0] == fx(300) && plan.unity);
  CHECK(plan.pointer[0] == 0x40000000u + 100u * 4u);
  s.reflect_x = true;   // the cut comes off the other end of the source
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::Ok && plan.src_x == 0 && plan.src_w[0] == fx(300));
  s.reflect_x = false;
  s.crtc_x = 1800;      // the right part is cut
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::Ok && plan.crtc_w == 120 && plan.src_w[0] == fx(120));
  s.crtc_x = 2000;      // off screen: nothing, and no error
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::Ok && !plan.visible);
  PlaneEntry e;
  CHECK(!build_entry(gen4(), kernels(), plan, e) && e.count == 0);
  CHECK(plane_load(plan, 60).hvs == 0);
  s.crtc_x = 0;
  s.crtc_w = 0;         // empty
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, s, screen(), plan) == PlaneError::Ok && !plan.visible);

  // TV margins 20/20/10/10 on 720 x 480: a full-screen plane goes to (20, 10) 680 x 460 and scales with PPF.
  PlaneState tv = rgb_plane(Format::Xrgb8888, 720, 480, 4, 0x40000000);
  CrtcGeometry g = screen(720, 480);
  g.margin_left = g.margin_right = 20;
  g.margin_top = g.margin_bottom = 10;
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, tv, g, plan) == PlaneError::Ok);
  CHECK(plan.crtc_x == 20 && plan.crtc_y == 10 && plan.crtc_w == 680 && plan.crtc_h == 460 && plan.x[0] == Filter::Ppf && !plan.unity);
  // A small plane at (700, 470): x = round(700 * 680 / 720) + 20 = 681 (<= 700), y = round(470 * 460 / 480) + 10 = 460.
  tv.crtc_x = 700;
  tv.crtc_y = 470;
  tv.crtc_w = 20;
  tv.crtc_h = 10;
  tv.src_w = fx(20);
  tv.src_h = fx(10);
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, tv, g, plan) == PlaneError::Ok && plan.crtc_x == 681 && plan.crtc_y == 460);
  CHECK(plan.crtc_w == 19 && plan.crtc_h == 10);   // round(20 * 680 / 720) = 19, round(10 * 460 / 480) = 10
  g.margin_left = g.margin_right = 300;
  tv.crtc_w = 1;
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, tv, g, plan) == PlaneError::BadMargins);   // round(1 * 120 / 720) = 0
  g.margin_left = 360;
  g.margin_right = 360;
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, tv, g, plan) == PlaneError::BadMargins);
}

void refusals() {
  PlanePlan plan;
  PlaneState s = rgb_plane(Format::Xrgb8888, 1920, 1080, 4, 0x40000000);
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, s, screen(0, 0), plan) == PlaneError::BadCrtc);
  PlaneState p030 = sand_plane(Format::P030, Layout::Sand128);
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, p030, screen(), plan) == PlaneError::BadFormat);
  PlaneState big = rgb_plane(Format::Xrgb8888, 2049, 100, 4, 0x40000000);
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, big, screen(), plan) == PlaneError::BadFramebuffer);
  CHECK(plan_plane(gen5(), PlaneRules::Mainline, big, screen(), plan) == PlaneError::Ok);
  PlaneState outside = s;
  outside.src_x = fx(1);   // 1 + 1920 > 1920
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, outside, screen(), plan) == PlaneError::BadFramebuffer);
  PlaneState no_pitch = s;
  no_pitch.pitch[0] = 0;
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, no_pitch, screen(), plan) == PlaneError::BadFramebuffer);
  PlaneState nv12 = sand_plane(Format::Nv12, Layout::Linear);
  nv12.pitch[1] = 0;
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, nv12, screen(), plan) == PlaneError::BadFramebuffer);
  // GEN4/GEN5 pitch is 16 bits, GEN6 17 bits.
  PlaneState wide = rgb_plane(Format::Xrgb8888, 1920, 16, 4, 0x40000000);
  wide.pitch[0] = 0x10000;
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, wide, screen(), plan) == PlaneError::BadPitch);
  CHECK(plan_plane(c0(), PlaneRules::Mainline, wide, screen(), plan) == PlaneError::Ok && plan.pitch_word[0] == 0x10000);
  wide.pitch[0] = 0x20000;
  CHECK(plan_plane(c0(), PlaneRules::Mainline, wide, screen(), plan) == PlaneError::BadPitch);
  // A TPZ ratio above SCALE: 2048 -> 1 horizontally.
  PlaneState squeeze = rgb_plane(Format::Xrgb8888, 2048, 16, 4, 0x40000000);
  squeeze.crtc_w = 1;
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, squeeze, screen(), plan) == PlaneError::ScaleTooLarge);
  CHECK(plan_plane(gen4(), PlaneRules::Downstream, squeeze, screen(), plan) == PlaneError::ScaleTooLarge);
  // Downstream: a source smaller than one chroma sample.
  PlaneState tiny = sand_plane(Format::Nv12, Layout::Linear);
  tiny.pitch[0] = tiny.pitch[1] = 1920;
  tiny.src_w = fx(1);
  CHECK(plan_plane(gen5(), PlaneRules::Downstream, tiny, screen(), plan) == PlaneError::SourceTooSmall);
  CHECK(plan_plane(gen5(), PlaneRules::Mainline, tiny, screen(), plan) == PlaneError::Ok);
  // A start beyond the 12-bit GEN4 START_X (a CRTC wider than GEN4 shows, refused rather than wrapped).
  PlaneState far = rgb_plane(Format::Xrgb8888, 100, 100, 4, 0x40000000);
  far.crtc_x = 4500;
  CHECK(plan_plane(gen4(), PlaneRules::Mainline, far, screen(5000, 100), plan) == PlaneError::BadPosition);
  CHECK(plan_plane(gen5(), PlaneRules::Mainline, far, screen(5000, 100), plan) == PlaneError::Ok);
  for (uint32_t e = 0; e <= static_cast<uint32_t>(PlaneError::BadCrtc); ++e) CHECK(plane_error_name(static_cast<PlaneError>(e))[0] != 'u');
}

void downstream_rules() {
  PlanePlan m, d;
  // A fractional start: mainline keeps NONE (unity) and grows the fetched width by both fractional edges; downstream forces PPF and fetches the span.
  PlaneState s = rgb_plane(Format::Xrgb8888, 200, 100, 4, 0x40000000);
  s.src_x = 0x8000;
  s.src_w = fx(100);
  s.crtc_w = 100;
  s.src_h = fx(50);
  s.crtc_h = 50;
  CHECK(plan_plane(gen5(), PlaneRules::Mainline, s, screen(), m) == PlaneError::Ok && m.unity && m.width == 102);
  CHECK(plan_plane(gen5(), PlaneRules::Downstream, s, screen(), d) == PlaneError::Ok && !d.unity && d.x[0] == Filter::Ppf && d.y[0] == Filter::None);
  CHECK(d.width == 101);
  PlaneEntry e;
  CHECK(build_entry(gen5(), kernels(), d, e));
  // POS1 present (not unity), H-PPF only, no LBM (no vertical scaling), kernel words.
  CHECK(e.lbm == kNoWord && e.count == 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 4);

  // Vertical decimation: 1080 -> 100 on GEN5, pitch 7680: vds = ((1080 << 16) / 300 >> 16) + 1 = 4 (limit 65535 / 7680 = 8).
  PlaneState v = rgb_plane(Format::Xrgb8888, 1920, 1080, 4, 0x40000000);
  v.crtc_h = 100;
  CHECK(plan_plane(gen5(), PlaneRules::Downstream, v, screen(), d) == PlaneError::Ok);
  CHECK(d.vds == 4 && d.height == 270 && d.pitch_word[0] == 30720 && d.y[0] == Filter::Tpz);
  // The vertical TPZ uses 1080 / 4 lines: scale 0x2b333, recip 0x5ed0.
  CHECK(d.tpz[0][1].scale_word == 0x02b33300 && d.tpz[0][1].recip_word == 0x5ed0);
  CHECK(plan_plane(gen5(), PlaneRules::Mainline, v, screen(), m) == PlaneError::Ok && m.vds == 1 && m.height == 1080 && m.pitch_word[0] == 7680);
  // Pitch limits the decimation: 30000-byte lines allow 2 on GEN5.
  v.pitch[0] = 30000;
  v.fb_width = 1920;
  CHECK(plan_plane(gen5(), PlaneRules::Downstream, v, screen(), d) == PlaneError::Ok && d.vds == 2 && d.pitch_word[0] == 60000);
  // T-format never decimates.
  PlaneState t = rgb_plane(Format::Xrgb8888, 256, 1080, 4, 0x40000000);
  t.layout = Layout::TFormat;
  t.pitch[0] = 1024;
  t.crtc_h = 100;
  CHECK(plan_plane(gen5(), PlaneRules::Downstream, t, screen(), d) == PlaneError::Ok && d.vds == 1);
  // SAND on GEN4/GEN5 writes TILE_SKIP_0 = vds - 1; on GEN6 PTR2 LSKIP.
  PlaneState sd = sand_plane(Format::Nv12, Layout::Sand128);
  sd.src_y = 0;
  sd.src_h = fx(1080);
  sd.crtc_h = 60;   // luma 18:1: vds 7 by luma; chroma (540 / 60) = 9 -> 7; SAND limit 8
  CHECK(plan_plane(gen5(), PlaneRules::Downstream, sd, screen(), d) == PlaneError::Ok && d.vds == 7);
  CHECK(d.pitch_word[0] == (1088u | (6u << 16)) && d.pitch_word[1] == d.pitch_word[0]);
  CHECK(plan_plane(c0(), PlaneRules::Downstream, sd, screen(), d) == PlaneError::Ok && d.vds == 7 && (d.pitch_word[0] >> 29) == 6);

  // YVU420 on GEN6 downstream: the Cb and Cr pointers swap.
  PlaneState yvu;
  yvu.format = Format::Yvu420;
  yvu.fb_width = 64;
  yvu.fb_height = 64;
  yvu.address[0] = 0x1000;
  yvu.address[1] = 0x2000;
  yvu.address[2] = 0x3000;
  yvu.pitch[0] = 64;
  yvu.pitch[1] = yvu.pitch[2] = 32;
  yvu.src_w = fx(64);
  yvu.src_h = fx(64);
  yvu.crtc_w = yvu.crtc_h = 64;
  CHECK(plan_plane(c0(), PlaneRules::Downstream, yvu, screen(), d) == PlaneError::Ok && d.pointer[1] == 0x3000 && d.pointer[2] == 0x2000);
  CHECK(plan_plane(c0(), PlaneRules::Mainline, yvu, screen(), m) == PlaneError::Ok && m.pointer[1] == 0x2000 && m.pointer[2] == 0x3000);
  CHECK(build_entry(c0(), kernels(), d, e));
  // GEN6 YUV: CTL2 CSC_ENABLE (C0 bit 25) | matrix 0; the entry carries LBM, scaling and kernel words although luma is unity.
  CHECK((e.words[2] & (1u << 25)) && ((e.words[2] >> 16) & 7) == 0 && e.lbm != kNoWord && (e.words[0] & 0x8000));
  PlaneState yvu709 = yvu;
  yvu709.encoding = ColorEncoding::Bt709;
  yvu709.range = ColorRange::Full;
  CHECK(plan_plane(d0(), PlaneRules::Downstream, yvu709, screen(), d) == PlaneError::Ok && build_entry(d0(), kernels(), d, e));
  CHECK((e.words[2] & (1u << 19)) && ((e.words[2] >> 20) & 7) == 4);   // D0: CSC_ENABLE bit 19, matrix 1 + 3

  // YUV444 on GEN6 downstream at unity: channel 0 runs PPF with NOINTERP; POS2's width is doubled.
  PlaneState y444 = yvu;
  y444.format = Format::Yuv444;
  y444.pitch[1] = y444.pitch[2] = 64;
  CHECK(plan_plane(c0(), PlaneRules::Downstream, y444, screen(), d) == PlaneError::Ok);
  CHECK(!d.unity && d.x[0] == Filter::Ppf && (d.ppf[0][0] & 0x80000000u) && (d.ppf[1][0] & 0x80000000u) == 0 && d.pos2_width == 128);
  CHECK(plan_plane(c0(), PlaneRules::Mainline, y444, screen(), m) == PlaneError::Ok && m.unity && m.pos2_width == 128);
  // Downstream UPM doubles plane 0's stride for YUV444: 128 -> (190 / 32 = 5) * 32 * 2 = 320 -> 512.
  CHECK(d.upm_bytes[0] == 512 && m.upm_bytes[0] == 256);

  // The nearest-neighbour filter selects the nearest kernel when one is loaded, NOINTERP in every PPF word.
  PlaneState n = rgb_plane(Format::Xrgb8888, 100, 100, 4, 0x40000000);
  n.crtc_w = 200;
  n.filter = ScalingFilter::Nearest;
  CHECK(plan_plane(gen5(), PlaneRules::Downstream, n, screen(), d) == PlaneError::Ok && (d.ppf[0][0] & 0x80000000u));
  KernelWords k = kernels();
  k.nearest_kernel = 43;
  CHECK(build_entry(gen5(), k, d, e) && e.words[e.count - 1] == 43);
  CHECK(build_entry(gen5(), kernels(), d, e) && e.words[e.count - 1] == 32);
}

void lbm_sizes() {
  // GEN6 downstream RGB vertical PPF, 1920 -> 1080 lines from 720: width min(1920, 1920) = 1920; 4 words; 3 components (XRGB).
  PlaneState s = rgb_plane(Format::Xrgb8888, 1920, 720, 4, 0x40000000);
  s.crtc_h = 1080;
  PlanePlan plan;
  CHECK(plan_plane(c0(), PlaneRules::Downstream, s, screen(), plan) == PlaneError::Ok);
  CHECK(plan.y[0] == Filter::Ppf && plan.lbm_size == (1920u * 4u * 3u + 127u) / 128u);
  // GEN5: RGB with vertical PPF -> 16 bytes per pixel: 1920 * 16 = 30720 -> / 4 = 7680 words.
  CHECK(plan_plane(gen5(), PlaneRules::Downstream, s, screen(), plan) == PlaneError::Ok && plan.lbm_size == 7680);
  PlaneEntry e;
  CHECK(build_entry(gen5(), kernels(), plan, e) && e.lbm != kNoWord && e.lbm_size == 7680);
}

void clocks() {
  CHECK(fifo_load_hz(true, 148500, 1920, 2200) == 137600000ull);   // 129600 + 8000 > 133650
  CHECK(fifo_load_hz(true, 148500, 1000, 2200) == 133650000ull);   // the 90 % floor
  CHECK(fifo_load_hz(false, 148500, 1920, 2200) == 148500000ull);
  CHECK(fifo_load_hz(true, 148500, 1920, 0) == 148500000ull);
  const uint64_t one[3] = {137600000, 0, 0};
  CHECK(required_core_clock(one, 300000000) == 180000000ull);       // one output: 60 %
  const uint64_t two[3] = {137600000, 74250000, 0};
  CHECK(required_core_clock(two, 300000000) == 137600000ull);       // two outputs: 40 % = 120 MHz
  CHECK(commit_core_clock(100000000, 200000000, 550000000) == 500000000ull);
  CHECK(commit_core_clock(600000000, 200000000, 550000000) == 550000000ull);
  CHECK(settled_core_clock(200000000, 550000000) == 200000000ull && settled_core_clock(700000000, 550000000) == 550000000ull);
}

}  // namespace

int main() {
  formats();
  scaling_choice();
  scaling_words();
  gen4_rgb_unity();
  gen5_rgb_alpha();
  gen6_rgb();
  gen4_nv12_scaled();
  gen6_yuv16();
  tformat();
  sand();
  clipping_and_margins();
  refusals();
  downstream_rules();
  lbm_sizes();
  clocks();
  if (g_failed) {
    printf("Vc4DisplayPlaneTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayPlaneTest: all passed\n");
  return 0;
}
