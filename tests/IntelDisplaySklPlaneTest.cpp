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

// Universal planes and the cursor (document 12.2, 9.1, 9.2): plane numbering, the format and modifier tables per version and plane,
// tile geometry and alignment, the size/stride/rotation limits and every refusal of check_plane, the register values (PLANE_CTL,
// PLANE_COLOR_CTL, the 90-degree worked example of the PRM), the arming order, the linked NV12 Y plane, asynchronous flips, the
// firmware read-out and the cursor.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlane.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::RegisterModel;
using P = IntelDisplaySklPlane;
using F = PixelFormat;
using M = Modifier;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_of(Platform platform, uint8_t version, uint8_t planes, uint8_t release = 0) {
  DisplayInfo info;
  info.platform = platform;
  info.version = version;
  info.release = release;
  info.pipe_mask = 0xF;
  for (uint8_t& p : info.planes_per_pipe) p = planes;
  return info;
}
const DisplayInfo kSkl = info_of(Platform::Skylake, 9, 3), kKbl = info_of(Platform::KabyLake, 9, 3), kGlk = info_of(Platform::GeminiLake, 10, 4),
                  kIcl = info_of(Platform::IceLake, 11, 7), kTgl = info_of(Platform::TigerLake, 12, 7), kRkl = info_of(Platform::RocketLake, 12, 5),
                  kAdl = info_of(Platform::AlderLakeP, 13, 5), kDg2 = info_of(Platform::Dg2, 13, 5), kMtl = info_of(Platform::MeteorLake, 14, 5),
                  kLnl = info_of(Platform::LunarLake, 20, 5), kPtl = info_of(Platform::PantherLake, 30, 5), kNvl = info_of(Platform::NovaLake, 35, 5);

PlaneState xrgb(uint32_t w, uint32_t h) {
  PlaneState s;
  s.format = F::Xrgb8888;
  s.fb_width = w, s.fb_height = h, s.pitch = (w * 4 + 63) / 64 * 64;
  s.src_w = w, s.src_h = h;
  s.surface = 0x100000;
  return s;
}

void test_numbering() {
  CHECK(format_info(F::Xrgb8888).cpp == 4 && format_info(F::Nv12).cpp == 1 && format_info(F::P010).cpp == 2 && format_info(F::Xrgb16161616F).cpp == 8);
  CHECK(format_info(F::Count).cpp == 0 && format_info(F::Argb8888).alpha && format_info(F::Nv12).semi_planar && format_info(F::Yuyv).yuv);
  CHECK(!plane_is_hdr(kGlk, 0) && plane_is_hdr(kIcl, 0) && plane_is_hdr(kIcl, 2) && !plane_is_hdr(kIcl, 3));
  CHECK(plane_is_nv12_y(kIcl, 5) && plane_is_nv12_y(kIcl, 6) && !plane_is_nv12_y(kIcl, 3));
  CHECK(plane_is_nv12_y(kRkl, 3) && plane_is_nv12_y(kAdl, 4) && !plane_is_nv12_y(kAdl, 5) && !plane_is_nv12_y(kGlk, 3));
  CHECK(nv12_y_plane(kIcl, 0, 0) == 5 && nv12_y_plane(kIcl, 0, 1) == 6 && nv12_y_plane(kMtl, 0, 0) == 3 && nv12_y_plane(kMtl, 0, 1) == 4);
  CHECK(nv12_y_plane(kGlk, 0, 0) == 0xFF && nv12_y_plane(kIcl, 0, 2) == 0xFF && nv12_y_plane(kIcl, 7, 0) == 0xFF);
  DisplayInfo short_pipe = kIcl;
  short_pipe.planes_per_pipe[1] = 5;
  CHECK(nv12_y_plane(short_pipe, 1, 0) == 0xFF);
}

void test_formats() {
  // NV12: not on Skylake/Broxton (#0870); Kaby Lake planes 1-2 of pipes A/B; Gemini Lake planes 1-2 with P01x.
  CHECK(!format_supported(kSkl, 0, 0, F::Nv12) && !format_supported(info_of(Platform::Broxton, 9, 4), 0, 0, F::Nv12));
  CHECK(format_supported(kKbl, 0, 0, F::Nv12) && format_supported(kKbl, 1, 1, F::Nv12) && !format_supported(kKbl, 0, 2, F::Nv12));
  CHECK(!format_supported(kKbl, 2, 0, F::Nv12) && !format_supported(kKbl, 0, 0, F::P010));
  CHECK(format_supported(kGlk, 2, 1, F::P010) && !format_supported(kGlk, 0, 2, F::P016));
  // 10-bit alpha and the 11+ YUV formats.
  CHECK(!format_supported(kGlk, 0, 0, F::Argb2101010) && format_supported(kIcl, 0, 3, F::Argb2101010));
  CHECK(format_supported(kIcl, 0, 4, F::Y210) && !format_supported(kGlk, 0, 0, F::Y210));
  // FP16 and Y412/Y416 on HDR planes only (11+); FP16 anywhere before.
  CHECK(format_supported(kGlk, 0, 3, F::Xrgb16161616F) && !format_supported(kIcl, 0, 3, F::Xrgb16161616F) && format_supported(kIcl, 0, 2, F::Xrgb16161616F));
  CHECK(format_supported(kIcl, 0, 0, F::Argb16161616F) && !format_supported(kGlk, 0, 0, F::Argb16161616F));
  CHECK(format_supported(kIcl, 0, 1, F::Xvyu16161616) && !format_supported(kIcl, 0, 4, F::Xvyu12_16161616));
  // Semi-planar not on the Y planes.
  CHECK(format_supported(kIcl, 0, 4, F::Nv12) && !format_supported(kIcl, 0, 5, F::Nv12) && !format_supported(kAdl, 0, 3, F::Nv12));
  CHECK(format_supported(kAdl, 0, 2, F::P016));
  // Everyone: the basic set; plane and pipe range.
  for (const DisplayInfo& info : {kSkl, kGlk, kIcl, kTgl, kAdl, kMtl, kLnl, kPtl, kNvl})
    for (F f : {F::C8, F::Rgb565, F::Xrgb8888, F::Abgr8888, F::Xbgr2101010, F::Yuyv, F::Vyuy, F::Xyuv8888}) CHECK(format_supported(info, 0, 0, f));
  CHECK(!format_supported(kSkl, 0, 3, F::Xrgb8888) && !format_supported(kSkl, 4, 0, F::Xrgb8888) && !format_supported(kSkl, 0, 0, F::Count));
}

void test_modifiers() {
  CHECK(modifier_supported(kSkl, 0, 0, M::Linear) && modifier_supported(kLnl, 0, 0, M::XTiled) && !modifier_supported(kPtl, 0, 0, M::XTiled));
  CHECK(modifier_supported(kAdl, 0, 0, M::YTiled) && !modifier_supported(kDg2, 0, 0, M::YTiled) && !modifier_supported(kMtl, 0, 0, M::YTiled));
  CHECK(modifier_supported(kIcl, 0, 0, M::YfTiled) && !modifier_supported(kTgl, 0, 0, M::YfTiled));
  // Gen9-11 CCS planes.
  CHECK(modifier_supported(kSkl, 1, 1, M::YTiledCcs) && !modifier_supported(kSkl, 0, 2, M::YTiledCcs) && !modifier_supported(kSkl, 2, 0, M::YTiledCcs));
  CHECK(modifier_supported(kGlk, 1, 3, M::YfTiledCcs) && !modifier_supported(kGlk, 2, 0, M::YfTiledCcs) && modifier_supported(kIcl, 3, 6, M::YTiledCcs));
  // Gen12 CCS; MC CCS planes 1-5 and Wa_14010477008.
  CHECK(modifier_supported(kTgl, 0, 6, M::YTiledGen12RcCcsCc) && !modifier_supported(kTgl, 0, 5, M::YTiledGen12McCcs) && !modifier_supported(kDg2, 0, 0, M::YTiledGen12RcCcs));
  DisplayInfo tgl_c = kTgl, tgl_d = kTgl;
  tgl_c.stepping = step('C', 0), tgl_d.stepping = step('D', 0);
  CHECK(!modifier_supported(tgl_c, 0, 0, M::YTiledGen12McCcs) && modifier_supported(tgl_d, 0, 0, M::YTiledGen12McCcs));
  CHECK(!modifier_supported(kRkl, 0, 0, M::YTiledGen12McCcs) && !modifier_supported(info_of(Platform::Dg1, 12, 5), 0, 0, M::YTiledGen12McCcs));
  CHECK(modifier_supported(kTgl, 0, 4, M::YTiledGen12McCcs));   // no stepping known: no workaround
  // Tile 4 families.
  CHECK(modifier_supported(kDg2, 0, 0, M::Tile4) && !modifier_supported(kAdl, 0, 0, M::Tile4) && modifier_supported(kMtl, 0, 0, M::Tile4));
  CHECK(modifier_supported(kDg2, 0, 0, M::Tile4Dg2RcCcsCc) && !modifier_supported(kMtl, 0, 0, M::Tile4Dg2RcCcs) && modifier_supported(kDg2, 0, 4, M::Tile4Dg2McCcs));
  CHECK(modifier_supported(kMtl, 0, 0, M::Tile4MtlMcCcs) && !modifier_supported(kLnl, 0, 0, M::Tile4MtlRcCcs) && modifier_supported(kLnl, 0, 0, M::Tile4LnlCcs));
  DisplayInfo bmg = info_of(Platform::Battlemage, 14, 5, 1);
  bmg.discrete = true;
  CHECK(modifier_supported(bmg, 0, 0, M::Tile4BmgCcs) && !modifier_supported(bmg, 0, 0, M::Tile4MtlRcCcs) && !modifier_supported(kMtl, 0, 0, M::Tile4BmgCcs));
  CHECK(!modifier_supported(kSkl, 0, 7, M::Linear) && modifier_is_ccs(M::Tile4LnlCcs) && !modifier_is_ccs(M::Tile4));
  // Tiles and alignment.
  CHECK(tile_shape(M::Linear, 4).width_bytes == 64 && tile_shape(M::XTiled, 4).width_bytes == 512 && tile_shape(M::XTiled, 4).height_rows == 8);
  CHECK(tile_shape(M::YTiled, 4).width_bytes == 128 && tile_shape(M::YTiled, 4).height_rows == 32 && tile_shape(M::Tile4, 8).width_bytes == 128);
  CHECK(tile_shape(M::YfTiled, 1).width_bytes == 64 && tile_shape(M::YfTiled, 1).height_rows == 64 && tile_shape(M::YfTiled, 8).width_bytes == 256);
  CHECK(tile_shape(M::YfTiled, 2).width_bytes == 128 && tile_shape(M::YfTiled, 8).height_rows == 16);
  CHECK(surface_alignment(kSkl, M::Linear, false, false, false) == 256 * 1024 && surface_alignment(kIcl, M::YTiled, false, false, false) == 1024 * 1024);
  CHECK(surface_alignment(kTgl, M::Linear, false, false, false) == 4096 && surface_alignment(kTgl, M::YTiledGen12RcCcs, false, false, false) == 16384);
  CHECK(surface_alignment(kAdl, M::XTiled, true, false, false) == 16384 && surface_alignment(kAdl, M::XTiled, false, false, true) == 4096 * 512);
  CHECK(surface_alignment(kAdl, M::Linear, false, false, true) == 4096);
  CHECK(cursor_alignment(kSkl, true) == 65536 && cursor_alignment(kSkl, false) == 4096 && cursor_alignment(kTgl, true) == 4096);
}

void test_limits() {
  CHECK(plane_max_width(kSkl, 0, M::Linear, F::Xrgb8888) == 5120 && plane_max_width(kSkl, 0, M::XTiled, F::Xrgb16161616F) == 4096);
  CHECK(plane_max_width(kSkl, 0, M::YTiled, F::Xrgb8888) == 4096 && plane_max_width(kSkl, 0, M::YfTiled, F::Xrgb16161616F) == 2048);
  CHECK(plane_max_width(kGlk, 0, M::YTiled, F::Xrgb8888) == 5120 && plane_max_width(kGlk, 0, M::YTiled, F::Xrgb16161616F) == 2048);
  CHECK(plane_max_width(kIcl, 0, M::Linear, F::Nv12) == 4096 && plane_max_width(kIcl, 3, M::Linear, F::Nv12) == 5120);
  CHECK(plane_max_width(kPtl, 0, M::Linear, F::Xrgb8888) == 6144 && plane_max_width(kPtl, 3, M::Linear, F::P010) == 4096);
  CHECK(plane_max_height(kGlk) == 4096 && plane_max_height(kIcl) == 4320);
  CHECK(plane_min_width(kGlk, F::Xrgb8888) == 1 && plane_min_width(kIcl, F::Xrgb8888) == 6 && plane_min_width(kIcl, F::Nv12) == 18);
  CHECK(plane_min_width(kAdl, F::Xrgb8888) == 4 && plane_min_width(kMtl, F::Xrgb16161616F) == 2);
  CHECK(plane_max_stride_bytes(kTgl, F::Xrgb8888, Rotation::R0) == 32768 && plane_max_stride_bytes(kTgl, F::C8, Rotation::R0) == 8192);
  CHECK(plane_max_stride_bytes(kAdl, F::Xrgb8888, Rotation::R0) == 131072 && plane_max_stride_bytes(kAdl, F::C8, Rotation::R0) == 65536);
  CHECK(!async_flip_allowed(kSkl, M::Linear) && async_flip_allowed(kSkl, M::XTiled) && !async_flip_allowed(kSkl, M::YfTiled));
  CHECK(async_flip_allowed(kIcl, M::YfTiledCcs) && async_flip_allowed(kTgl, M::Linear) && async_flip_allowed(kMtl, M::Tile4MtlRcCcs));
  CHECK(!async_flip_allowed(kTgl, M::YTiledGen12RcCcsCc) && !async_flip_allowed(kTgl, M::YTiledGen12McCcs));
}

void test_check() {
  PlaneState s = xrgb(1920, 1080);
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, s) == PlaneStatus::Ok);
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 7, s) == PlaneStatus::NoSuchPlane);
  PlaneState f = s;
  f.format = F::Nv12;
  CHECK(check_plane(kSkl, PchType::Spt, 0, 0, f) == PlaneStatus::BadFormat);
  f = s, f.modifier = M::Tile4;
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::BadModifier);
  f = s, f.modifier = M::YTiledGen12RcCcs, f.format = F::Xrgb2101010;
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::BadModifier);
  f = s, f.modifier = M::YTiledGen12McCcs;
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::BadModifier);
  // Sizes.
  f = s, f.src_w = 0;
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::BadSize);
  f = s, f.src_x = 10;
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::BadSize);
  f = xrgb(5121, 100);
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::BadSize);
  f = xrgb(100, 4321);
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::BadSize);
  f = xrgb(100, 100), f.src_w = 5;
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::BadSize);   // minimum 6 for 4 bytes per pixel
  CHECK(check_plane(kAdl, PchType::Adp, 0, 0, f) == PlaneStatus::Ok);       // 4 on ADL-P
  // Stride.
  f = s, f.pitch = 1920 * 4 + 32;
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::BadStride);
  f = s, f.pitch = 1024;
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::BadStride);
  f = xrgb(4096, 100), f.pitch = 65536;
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::BadStride && check_plane(kAdl, PchType::Adp, 0, 0, f) == PlaneStatus::Ok);
  f = s, f.modifier = M::YTiledGen12RcCcs, f.pitch = 128 * 61;
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::BadStride);
  f.pitch = 128 * 64;
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::Ok);
  // Rotation.
  f = s, f.rotation = Rotation::R90, f.rotated_height_tiles = 34;
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::BadRotation);   // linear
  f.modifier = M::YTiled;
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::Ok && check_plane(kAdl, PchType::Adp, 0, 0, f) == PlaneStatus::BadRotation);
  f.rotated_height_tiles = 0;
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::BadRotation);
  f.rotated_height_tiles = 34, f.format = F::Rgb565, f.pitch = 1920 * 2;
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::BadRotation);
  f = s, f.reflect_x = true;
  CHECK(check_plane(kGlk, PchType::None, 0, 0, f) == PlaneStatus::BadRotation && check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::Ok);
  f = s, f.rotation = Rotation::R180;
  CHECK(check_plane(kAdl, PchType::Adp, 0, 0, f) == PlaneStatus::Ok);
  // Workarounds: #1175, Wa_16023981245, Wa_1606054188.
  f = xrgb(100, 100), f.pipe_width = 1920, f.crtc_x = 1917;
  CHECK(check_plane(kGlk, PchType::None, 0, 0, f) == PlaneStatus::EdgeRestriction && check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::Ok);
  f.crtc_x = -97;
  CHECK(check_plane(kGlk, PchType::None, 0, 0, f) == PlaneStatus::EdgeRestriction);
  f.crtc_x = -96;
  CHECK(check_plane(kGlk, PchType::None, 0, 0, f) == PlaneStatus::Ok);
  PlaneState nv;
  nv.format = F::Nv12, nv.fb_width = 1920, nv.fb_height = 1080, nv.pitch = 1920, nv.uv_pitch = 1920, nv.src_x = 1, nv.src_w = 1918, nv.src_h = 1080;
  nv.surface = 0x200000, nv.uv_surface = 0x400000;
  CHECK(check_plane(kLnl, PchType::Lnl, 0, 0, nv) == PlaneStatus::OddSourceX && check_plane(kMtl, PchType::Mtl, 0, 0, nv) == PlaneStatus::Ok);
  CHECK(check_plane(kNvl, PchType::Lnl, 0, 0, nv) == PlaneStatus::OddSourceX);
  nv.src_x = 0, nv.src_y = 1, nv.src_h = 1078;
  CHECK(check_plane(kNvl, PchType::Lnl, 0, 0, nv) == PlaneStatus::OddSourceX && check_plane(kLnl, PchType::Lnl, 0, 0, nv) == PlaneStatus::Ok);
  nv.uv_pitch = 0;
  CHECK(check_plane(kLnl, PchType::Lnl, 0, 0, nv) == PlaneStatus::BadStride);
  PlaneState p010 = nv;
  p010.format = F::P010, p010.pitch = p010.uv_pitch = 3840, p010.src_y = 0, p010.src_h = 1080, p010.key = ColorKey::Source;
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, p010) == PlaneStatus::KeyNotAllowed && check_plane(kIcl, PchType::Icp, 0, 0, p010) == PlaneStatus::Ok);
  p010.key = ColorKey::Destination;
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, p010) == PlaneStatus::Ok);
  // Alignment and async.
  f = s, f.surface = 0x100800;
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::BadAlignment);
  f = s, f.surface = 0x100000000ull;
  CHECK(check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::BadAlignment);
  f = s, f.async_flip = true;
  CHECK(check_plane(kSkl, PchType::Spt, 0, 0, f) == PlaneStatus::NoAsyncFlip && check_plane(kTgl, PchType::Tgp, 0, 0, f) == PlaneStatus::Ok);
  f.modifier = M::YTiledCcs, f.pitch = 1920 * 4;
  CHECK(check_plane(kSkl, PchType::Spt, 0, 0, f) == PlaneStatus::NoAsyncFlip);   // #0731 (and not in the 9-10 list)
  CHECK(check_plane(kIcl, PchType::Icp, 0, 0, f) == PlaneStatus::Ok);
  for (PlaneStatus st : {PlaneStatus::Ok, PlaneStatus::NoSuchPlane, PlaneStatus::BadFormat, PlaneStatus::BadModifier, PlaneStatus::BadSize,
                         PlaneStatus::BadStride, PlaneStatus::BadRotation, PlaneStatus::EdgeRestriction, PlaneStatus::OddSourceX,
                         PlaneStatus::KeyNotAllowed, PlaneStatus::BadAlignment, PlaneStatus::NoAsyncFlip, PlaneStatus::NoYPlane,
                         PlaneStatus::BadCursor, PlaneStatus::DeviceNotAnswering})
    CHECK(std::string(plane_status_name(st)) != "?");
}

void test_regs() {
  PlaneRegisters r;
  // Version 9 XRGB8888 linear: plane gamma disabled in PLANE_CTL, stride in 64-byte units.
  PlaneState s = xrgb(1920, 1080);
  s.crtc_x = 16, s.crtc_y = 8, s.pipe_gamma = true;
  CHECK(plane_regs(kKbl, PchType::Spt, 0, 0, s, 0xFF, false, &r) == PlaneStatus::Ok);
  CHECK(r.ctl == (P::kEnable | 4u << 24 | 1u << 13 | 1u << 30) && !r.write_color_ctl && r.stride == 120);
  CHECK(r.pos == (8u << 16 | 16u) && r.size == (1079u << 16 | 1919u) && r.offset == 0 && r.surf == 0x100000);
  s.scaled = true;
  CHECK(plane_regs(kKbl, PchType::Spt, 0, 0, s, 0xFF, false, &r) == PlaneStatus::Ok && r.pos == 0);
  // Version 12 ABGR8888 X-tiled, premultiplied, destination key, horizontal flip.
  PlaneState a = xrgb(1920, 1080);
  a.format = F::Abgr8888, a.modifier = M::XTiled, a.pitch = 8192, a.key = ColorKey::Destination, a.key_value = 0x10, a.key_mask = 0x20,
  a.key_max = 0x30, a.reflect_x = true, a.src_x = 0, a.src_y = 0;
  CHECK(plane_regs(kTgl, PchType::Tgp, 1, 2, a, 0xFF, false, &r) == PlaneStatus::Ok);
  CHECK(r.ctl == (P::kEnable | 4u << 24 | 1u << 20 | 1u << 10 | 2u << 21 | 1u << 8) && r.stride == 16);
  CHECK(r.write_color_ctl && r.color_ctl == (1u << 13 | 2u << 4) && r.keyval == 0x10 && r.keymsk == 0x20 && r.keymax == 0x30);
  a.blend = BlendMode::Coverage;
  CHECK(plane_regs(kTgl, PchType::Tgp, 1, 2, a, 0xFF, false, &r) == PlaneStatus::Ok && (r.color_ctl & (3u << 4)) == 3u << 4);
  a.blend = BlendMode::None;
  CHECK(plane_regs(kTgl, PchType::Tgp, 1, 2, a, 0xFF, false, &r) == PlaneStatus::Ok && (r.color_ctl & (3u << 4)) == 0);
  // Rotation 90 (hardware 270) with the PRM's worked example: stride 50, size 1200x1920, offset (250, 100).
  const RotatedView v = rotated_view(50, 32, 100, 150, 1920, 1200);
  CHECK(v.stride == 50 && v.width == 1200 && v.height == 1920 && v.offset_x == 250 && v.offset_y == 100);
  PlaneState rot = xrgb(2048, 1600);
  rot.modifier = M::YTiled, rot.pitch = 8192, rot.src_x = 100, rot.src_y = 150, rot.src_w = 1920, rot.src_h = 1200, rot.rotation = Rotation::R90;
  rot.rotated_height_tiles = 50;
  CHECK(plane_regs(kTgl, PchType::Tgp, 0, 0, rot, 0xFF, false, &r) == PlaneStatus::Ok);
  CHECK((r.ctl & 3u) == 3u && r.stride == 50 && r.size == (1919u << 16 | 1199u) && r.offset == (100u << 16 | 250u));
  rot.rotation = Rotation::R270;
  CHECK(plane_regs(kTgl, PchType::Tgp, 0, 0, rot, 0xFF, false, &r) == PlaneStatus::Ok && (r.ctl & 3u) == 1u);
  rot.rotation = Rotation::R180;
  CHECK(plane_regs(kTgl, PchType::Tgp, 0, 0, rot, 0xFF, false, &r) == PlaneStatus::Ok && (r.ctl & 3u) == 2u && r.stride == 64);
  // YUV: version 9 BT.709 full range in PLANE_CTL; version 10 SDR plane CSC mode; version 11 HDR plane input CSC.
  PlaneState y = xrgb(1920, 1080);
  y.format = F::Uyvy, y.pitch = 3840, y.encoding = YuvEncoding::Bt709, y.yuv_full_range = true;
  CHECK(plane_regs(kKbl, PchType::Spt, 0, 0, y, 0xFF, false, &r) == PlaneStatus::Ok);
  CHECK(r.ctl == (P::kEnable | 1u << 16 | 1u << 13 | 1u << 18 | 1u << 28));
  CHECK(plane_regs(kGlk, PchType::None, 0, 0, y, 0xFF, false, &r) == PlaneStatus::Ok && r.color_ctl == (1u << 13 | 2u << 17 | 1u << 28));
  y.encoding = YuvEncoding::Bt2020, y.yuv_full_range = false;
  CHECK(plane_regs(kIcl, PchType::Icp, 0, 4, y, 0xFF, false, &r) == PlaneStatus::Ok && r.color_ctl == (1u << 13 | 3u << 17));
  CHECK(plane_regs(kIcl, PchType::Icp, 0, 0, y, 0xFF, false, &r) == PlaneStatus::Ok && r.color_ctl == (1u << 13 | 1u << 20));
  // Plane colour pipeline bits (10+) and the pre-11 pipe bits in PLANE_COLOR_CTL.
  PlaneState c = xrgb(64, 64);
  c.plane_degamma_lut = true, c.plane_ctm = true, c.plane_gamma_lut = true, c.pipe_csc = true;
  CHECK(plane_regs(kGlk, PchType::None, 0, 0, c, 0xFF, false, &r) == PlaneStatus::Ok && r.color_ctl == (1u << 14 | 1u << 21 | 1u << 15 | 1u << 23));
  CHECK(plane_regs(kTgl, PchType::Tgp, 0, 0, c, 0xFF, false, &r) == PlaneStatus::Ok && r.color_ctl == (1u << 14 | 1u << 21 | 1u << 15));
  // ADL-P arbitration slots: P010 1, NV12 0, 8 bytes 3, 4 bytes 1, 2 bytes 0.
  PlaneState arb = xrgb(64, 64);
  CHECK(plane_regs(kAdl, PchType::Adp, 0, 0, arb, 0xFF, false, &r) == PlaneStatus::Ok && (r.ctl >> 28 & 7u) == 1u);
  arb.format = F::Xrgb16161616F, arb.pitch = 512;
  CHECK(plane_regs(kAdl, PchType::Adp, 0, 0, arb, 0xFF, false, &r) == PlaneStatus::Ok && (r.ctl >> 28 & 7u) == 3u);
  arb.format = F::Rgb565, arb.pitch = 128;
  CHECK(plane_regs(kAdl, PchType::Adp, 0, 0, arb, 0xFF, false, &r) == PlaneStatus::Ok && (r.ctl >> 28 & 7u) == 0u);
  arb = xrgb(64, 64);
  CHECK(plane_regs(kTgl, PchType::Tgp, 0, 0, arb, 0xFF, false, &r) == PlaneStatus::Ok && (r.ctl >> 28 & 7u) == 0u);
  // Compression: Gen12 RC CCS with clear colour, MTL MC CCS, Gen9 CCS aux stride.
  PlaneState cc = xrgb(1920, 1080);
  cc.modifier = M::YTiledGen12RcCcsCc, cc.pitch = 8192, cc.aux_distance = 0x800000, cc.clear_color = 0x1122334455667788ull;
  CHECK(plane_regs(kTgl, PchType::Tgp, 0, 0, cc, 0xFF, false, &r) == PlaneStatus::Ok);
  CHECK(r.ctl == (P::kEnable | 4u << 24 | 4u << 10 | 1u << 15) && r.write_cc && r.cc_val == 0x1122334455667788ull && r.write_aux && r.aux_dist == 0x800000);
  cc.modifier = M::YTiledGen12RcCcs;
  CHECK(plane_regs(kTgl, PchType::Tgp, 0, 0, cc, 0xFF, false, &r) == PlaneStatus::Ok && (r.ctl & (1u << 13)) && !r.write_cc);
  cc.modifier = M::YTiledCcs, cc.aux_stride = 4;
  CHECK(plane_regs(kKbl, PchType::Spt, 0, 0, cc, 0xFF, false, &r) == PlaneStatus::Ok && r.aux_dist == (0x800000u | 4u));
  PlaneState mc = xrgb(1920, 1080);
  mc.format = F::Yuyv, mc.modifier = M::Tile4MtlMcCcs, mc.pitch = 4096;
  CHECK(plane_regs(kMtl, PchType::Mtl, 0, 3, mc, 0xFF, false, &r) == PlaneStatus::Ok && r.ctl == (P::kEnable | 5u << 10 | 1u << 4));
  // Version 30 async: PLANE_CTL bit 9 not used.
  PlaneState as = xrgb(64, 64);
  as.async_flip = true;
  CHECK(plane_regs(kTgl, PchType::Tgp, 0, 0, as, 0xFF, false, &r) == PlaneStatus::Ok && (r.ctl & P::kAsyncFlip));
  CHECK(plane_regs(kPtl, PchType::Lnl, 0, 0, as, 0xFF, false, &r) == PlaneStatus::Ok && !(r.ctl & P::kAsyncFlip));
  // Pixel normalise: FP16 on an HDR plane with FBC.
  PlaneState fp = xrgb(64, 64);
  fp.format = F::Xrgb16161616F, fp.pitch = 512;
  CHECK(plane_regs(kLnl, PchType::Lnl, 0, 1, fp, 0xFF, true, &r) == PlaneStatus::Ok && r.pixel_normalize);
  CHECK(plane_regs(kLnl, PchType::Lnl, 0, 1, fp, 0xFF, false, &r) == PlaneStatus::Ok && !r.pixel_normalize);
  CHECK(plane_regs(kTgl, PchType::Tgp, 0, 9, fp, 0xFF, false, &r) == PlaneStatus::NoSuchPlane);
}

void test_update() {
  // Arming order: unarmed registers, normalise, PLANE_CTL, PLANE_SURF last.
  {
    RegisterModel m("display", 0x100000);
    P p(m, kTgl, PchType::Tgp);
    PlaneState s = xrgb(1920, 1080);
    CHECK(p.update(1, 0, s) == PlaneStatus::Ok);
    const uint32_t base = 0x71180;
    const std::vector<RegisterModel::Write> w = m.writes();
    CHECK(!w.empty() && w.back().offset == base + 0x1C && w.back().value == 0x100000);
    CHECK(w.size() >= 2 && w[w.size() - 2].offset == base && (w[w.size() - 2].value & P::kEnable));
    CHECK(m.peek(base + 0x8) == 120 && m.peek(base + 0x10) == (1079u << 16 | 1919u) && m.peek(base + 0x4C) == 1u << 13);
    CHECK(m.writes_to(base + 0x48).size() == 1 && m.writes_to(base + 0x28).size() == 1 && m.writes_to(base + 0x40).empty());
    m.clear_log();
    p.disable(1, 0);
    CHECK(m.wrote_exactly({{base + 0x48, 0}, {base, 0}, {base + 0x1C, 0}}));
    m.clear_log();
    p.disable(1, 4);   // an SDR plane has no PLANE_CUS_CTL
    CHECK(m.wrote_exactly({{0x71580, 0}, {0x7159C, 0}}));
    p.disable(1, 9);
    CHECK(m.write_count() == 2);
    // A refusal writes nothing.
    m.clear_log();
    s.src_w = 0;
    CHECK(p.update(1, 0, s) == PlaneStatus::BadSize && m.write_count() == 0);
    CHECK(p.update(5, 0, s) == PlaneStatus::NoSuchPlane);
  }
  // NV12 on an Ice Lake SDR plane: the Y plane (6) programmed and armed first with bit 19 and the Y surface.
  {
    RegisterModel m("display", 0x100000);
    P p(m, kIcl, PchType::Icp);
    PlaneState nv;
    nv.format = F::Nv12, nv.fb_width = 1920, nv.fb_height = 1080, nv.pitch = 2048, nv.uv_pitch = 2048, nv.src_w = 1920, nv.src_h = 1080;
    nv.src_x = 2, nv.src_y = 4, nv.src_w = 1916, nv.src_h = 1076, nv.surface = 0x200000, nv.uv_surface = 0x400000, nv.scaled = true;
    CHECK(p.update(0, 3, nv) == PlaneStatus::NoYPlane);
    CHECK(p.update(0, 3, nv, 2) == PlaneStatus::NoYPlane);   // plane 3 is not a Y plane
    CHECK(p.update(0, 3, nv, 5) == PlaneStatus::Ok);
    const uint32_t y = 0x70180 + 5 * 0x100, uv = 0x70180 + 3 * 0x100;
    CHECK((m.peek(y) & P::kYuv420YPlane) && m.peek(y + 0x1C) == 0x200000 && m.peek(y + 0x24) == (4u << 16 | 2u) && m.peek(y + 0x8) == 32);
    CHECK(!(m.peek(uv) & P::kYuv420YPlane) && m.peek(uv + 0x1C) == 0x400000 && m.peek(uv + 0x24) == (2u << 16 | 1u));
    CHECK(m.peek(uv) == (P::kEnable | 1u << 24) && (m.peek(uv + 0x4C) & (7u << 17)) == 1u << 17);
    CHECK(m.wrote_in_order({{y + 0x1C, 0x200000}, {uv + 0x1C, 0x400000}}));
    // An HDR UV plane names the Y plane in PLANE_CUS_CTL: 6 -> 0, 7 -> bit 30.
    m.clear_log();
    CHECK(p.update(0, 1, nv, 6) == PlaneStatus::Ok);
    CHECK(m.peek(0x70280 + 0x48) == (P::kCusEnable | P::kCusYPlaneSecond) && (m.peek(0x70280 + 0x4C) & (1u << 20)));
    CHECK(p.update(0, 1, nv, 5) == PlaneStatus::Ok && m.peek(0x70280 + 0x48) == P::kCusEnable);
  }
  // NV12 on Kaby Lake: one plane, the UV surface through PLANE_AUX_DIST / PLANE_AUX_OFFSET.
  {
    RegisterModel m("display", 0x100000);
    P p(m, kKbl, PchType::Spt);
    PlaneState nv;
    nv.format = F::Nv12, nv.fb_width = 1920, nv.fb_height = 1080, nv.pitch = 2048, nv.uv_pitch = 2048, nv.src_x = 4, nv.src_y = 2, nv.src_w = 1916,
    nv.src_h = 1078, nv.surface = 0x200000, nv.uv_surface = 0x400000;
    CHECK(p.update(0, 0, nv) == PlaneStatus::Ok);
    CHECK(m.peek(0x701C0) == (0x200000u | 32u) && m.peek(0x701C4) == (1u << 16 | 2u) && m.peek(0x7019C) == 0x200000 && m.writes_to(0x701CC).empty());
  }
  // Clear colour, pixel normalise, async flips.
  {
    RegisterModel m("display", 0x100000);
    P p(m, kTgl, PchType::Tgp);
    PlaneState cc = xrgb(1920, 1080);
    cc.modifier = M::YTiledGen12RcCcsCc, cc.pitch = 8192, cc.aux_distance = 0x800000, cc.clear_color = 0xAABBCCDD11223344ull;
    CHECK(p.update(0, 0, cc) == PlaneStatus::Ok && m.peek(0x701B4) == 0x11223344u && m.peek(0x701B8) == 0xAABBCCDDu && m.peek(0x701C0) == 0x800000);
    PlaneState s = xrgb(1920, 1080);
    m.clear_log();
    s.surface = 0x300000;
    CHECK(p.async_flip(0, 0, s) == PlaneStatus::Ok);
    CHECK(m.wrote_exactly({{0x70180, m.peek(0x70180)}, {0x7019C, 0x300000}}) && (m.peek(0x70180) & P::kAsyncFlip));
    s.surface = 0x300800;
    CHECK(p.async_flip(0, 0, s) == PlaneStatus::BadAlignment);
    PlaneState ccs = s;
    ccs.modifier = M::YTiledGen12McCcs;
    CHECK(p.async_flip(0, 0, ccs) == PlaneStatus::NoAsyncFlip && p.async_flip(0, 9, s) == PlaneStatus::NoSuchPlane);
    m.set_dead(true);
    s.surface = 0x300000;
    CHECK(p.async_flip(0, 0, s) == PlaneStatus::DeviceNotAnswering);
  }
  {
    RegisterModel m("display", 0x100000);
    P p(m, kPtl, PchType::Lnl);
    PlaneState s = xrgb(64, 64);
    CHECK(p.async_flip(0, 0, s) == PlaneStatus::Ok && m.wrote_exactly({{0x7019C, 0x100001}}));
    s.async_flip = true;
    CHECK(p.update(0, 0, s) == PlaneStatus::Ok && m.peek(0x7019C) == 0x100001 && !(m.peek(0x70180) & P::kAsyncFlip));
    PlaneState fp = xrgb(64, 64);
    fp.format = F::Xrgb16161616F, fp.pitch = 512;
    CHECK(p.update(0, 1, fp, 0xFF, true) == PlaneStatus::Ok && m.peek(0x702A8) == (P::kNormalizeEnable | P::kNormalizeOne));
    CHECK(p.update(0, 1, fp) == PlaneStatus::Ok && m.peek(0x702A8) == 0);
  }
}

void test_firmware() {
  RegisterModel m("display", 0x100000);
  P p(m, kTgl, PchType::Tgp);
  CHECK(!p.read_firmware(0, 0).enabled);
  m.poke(0x70180, P::kEnable | 4u << 24 | 1u << 10);
  m.poke(0x7019C, 0x00A00000);
  m.poke(0x70188, 16);
  m.poke(0x70190, 1079u << 16 | 1919u);
  m.poke(0x701A4, 0);
  FirmwarePlane f = p.read_firmware(0, 0);
  CHECK(f.enabled && f.format_known && f.format == F::Xrgb8888 && f.modifier == M::XTiled && f.surface == 0xA00000 && f.pitch_bytes == 8192);
  CHECK(f.width == 1920 && f.height == 1080 && f.x == 0 && f.y == 0);
  m.poke(0x70180, P::kEnable | 4u << 24 | 1u << 20 | 5u << 10);
  m.poke(0x701CC, 2u << 4);
  f = p.read_firmware(0, 0);
  CHECK(f.format == F::Abgr8888 && f.modifier == M::YfTiled && f.pitch_bytes == 16 * 128);
  P dg2(m, kDg2, PchType::Dg2);
  CHECK(dg2.read_firmware(0, 0).modifier == M::Tile4);
  m.poke(0x70180, P::kEnable | 1u << 24);
  CHECK(!p.read_firmware(0, 0).format_known);
  m.poke(0x70180, P::kEnable | 2u << 10);
  CHECK(!p.read_firmware(0, 0).format_known);
  CHECK(!p.read_firmware(0, 9).enabled);
  m.set_dead(true);
  CHECK(!p.read_firmware(0, 0).enabled);
}

void test_cursor() {
  CursorState c;
  CHECK(P::cursor_ok(kTgl, c));
  c.width = 32;
  CHECK(!P::cursor_ok(kTgl, c));
  c.width = 256, c.height = 64;
  CHECK(P::cursor_ok(kAdl, c) && !P::cursor_ok(kMtl, c));
  c.rotate_180 = true;
  CHECK(!P::cursor_ok(kAdl, c));
  c.rotate_180 = false, c.height = 7;
  CHECK(!P::cursor_ok(kAdl, c));
  CHECK(P::cursor_pos(10, 20) == (20u << 16 | 10u) && P::cursor_pos(-5, -6) == ((0x8000u | 6u) << 16 | 0x8000u | 5u));
  {
    RegisterModel m("display", 0x100000);
    P p(m, kKbl, PchType::Spt);
    CursorState k;
    k.width = 128, k.height = 32, k.x = -3, k.y = 40, k.surface = 0x5000, k.pipe_gamma = true, k.pipe_csc = true;
    CHECK(p.cursor_update(1, k) == PlaneStatus::Ok);
    CHECK(m.wrote_exactly({{0x710A0, P::kCurFbcEnable | 31u}, {0x71080, P::kCursor128 | P::kCursorPipeGamma | P::kCursorPipeCsc},
                           {0x71088, 40u << 16 | 0x8000u | 3u}, {0x71084, 0x5000}}));
    m.clear_log();
    k.x = 5;
    CHECK(p.cursor_move(1, k) == PlaneStatus::Ok && m.wrote_exactly({{0x71088, 40u << 16 | 5u}, {0x71084, 0x5000}}));
    m.clear_log();
    p.cursor_disable(1);
    CHECK(m.wrote_exactly({{0x710A0, 0}, {0x71080, 0}, {0x71088, 0}, {0x71084, 0}}));
    k.surface = 0x5100;
    CHECK(p.cursor_update(1, k) == PlaneStatus::BadAlignment && p.cursor_move(1, k) == PlaneStatus::BadAlignment);
    k.width = 100;
    CHECK(p.cursor_update(1, k) == PlaneStatus::BadCursor && p.cursor_update(7, k) == PlaneStatus::NoSuchPlane);
    CHECK(p.cursor_move(7, k) == PlaneStatus::NoSuchPlane);
  }
  {
    RegisterModel m("display", 0x100000);
    P adl(m, kAdl, PchType::Adp), mtl(m, kMtl, PchType::Mtl);
    CursorState k;
    k.rotate_180 = true, k.pipe_gamma = true;
    CHECK(adl.cursor_ctl(k) == (P::kCursor64 | P::kCursorRotate180 | 1u << 28));
    k.width = k.height = 256;
    CHECK(mtl.cursor_ctl(k) == (P::kCursor256 | P::kCursorRotate180));
    CHECK(mtl.cursor_update(0, k) == PlaneStatus::Ok && m.writes_to(0x700A0).empty());
  }
}

}  // namespace

int main() {
  test_numbering();
  test_formats();
  test_modifiers();
  test_limits();
  test_check();
  test_regs();
  test_update();
  test_firmware();
  test_cursor();
  if (g_failed) {
    printf("IntelDisplaySklPlaneTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklPlaneTest: all passed\n");
  return 0;
}
