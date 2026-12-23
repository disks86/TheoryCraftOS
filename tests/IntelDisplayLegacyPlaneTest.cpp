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

// Primary planes, cursors, scan-line evasion (DisplayLegacy.md sections 5.2, 5.4, 6.1, 9) and the panel fitter (5.5) against a
// register model. Every expected value is worked out by hand from the document in the comment beside it.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPanelFitter.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlane.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using intel_display_legacy_test::display_writes;
using intel_display_legacy_test::make_chip;
using intel_display_legacy_test::Rig;
using intel_display_legacy_test::same_writes;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

static PrimaryPlane plane_of(uint8_t index, PixelFormat format, uint32_t stride, uint16_t w, uint16_t h, uint32_t surface) {
  PrimaryPlane p;
  p.plane = p.pipe = index;
  p.format = format;
  p.stride = stride;
  p.width = w;
  p.height = h;
  p.surface = surface;
  return p;
}

static void test_formats_and_limits() {
  CHECK(bytes_per_pixel(PixelFormat::C8) == 1 && bytes_per_pixel(PixelFormat::Rgb565) == 2 && bytes_per_pixel(PixelFormat::Xbgr16161616F) == 8);
  CHECK(*primary_format_bits(Platform::I830, PixelFormat::C8) == 0x08000000);
  CHECK(*primary_format_bits(Platform::I915G, PixelFormat::Xrgb1555) == 0x10000000);
  CHECK(!primary_format_bits(Platform::I965G, PixelFormat::Xrgb1555));
  CHECK(!primary_format_bits(Platform::G33, PixelFormat::Xbgr8888));
  CHECK(*primary_format_bits(Platform::I965G, PixelFormat::Xbgr8888) == 0x38000000);
  CHECK(!primary_format_bits(Platform::G45, PixelFormat::Argb8888));
  CHECK(*primary_format_bits(Platform::Valleyview, PixelFormat::Argb8888) == 0x1C000000);
  CHECK(*primary_format_bits(Platform::Cherryview, PixelFormat::Abgr2101010) == 0x24000000);
  CHECK(*primary_format_bits(Platform::Haswell, PixelFormat::Xrgb2101010) == 0x28000000);
  CHECK(*primary_format_bits(Platform::Broadwell, PixelFormat::Xbgr2101010) == 0x20000000);
  CHECK(!primary_format_bits(Platform::IvyBridge, PixelFormat::Xbgr16161616F));
  CHECK(*primary_format_bits(Platform::SandyBridge, PixelFormat::Xbgr16161616F) == 0x30000000);

  CHECK(max_primary_stride(Platform::I85x, PixelFormat::Xrgb8888, Tiling::Linear) == 8192);
  CHECK(max_primary_stride(Platform::I945G, PixelFormat::Xrgb8888, Tiling::X) == 8192);
  CHECK(max_primary_stride(Platform::I945G, PixelFormat::Xrgb8888, Tiling::Linear) == 16384);
  CHECK(max_primary_stride(Platform::G45, PixelFormat::Xrgb8888, Tiling::X) == 16384);
  CHECK(max_primary_stride(Platform::G45, PixelFormat::Rgb565, Tiling::X) == 8192);
  CHECK(max_primary_stride(Platform::Valleyview, PixelFormat::Xrgb8888, Tiling::Linear) == 32768);
  CHECK(max_primary_stride(Platform::IvyBridge, PixelFormat::Xrgb8888, Tiling::X) == 16384);
  CHECK(max_primary_stride(Platform::IvyBridge, PixelFormat::Xbgr16161616F, Tiling::X) == 32768);
  CHECK(max_primary_stride(Platform::Haswell, PixelFormat::C8, Tiling::Linear) == 8192);
  CHECK(max_primary_stride(Platform::Haswell, PixelFormat::Xrgb8888, Tiling::Linear) == 32768);

  CHECK(primary_surface_alignment(Platform::I915GM, Tiling::Linear, false, false) == 1);
  CHECK(primary_surface_alignment(Platform::I965GM, Tiling::Linear, false, false) == 128 * 1024);
  CHECK(primary_surface_alignment(Platform::I965G, Tiling::X, false, false) == 4096);
  CHECK(primary_surface_alignment(Platform::G45, Tiling::Linear, true, false) == 256 * 1024);
  CHECK(primary_surface_alignment(Platform::Ironlake, Tiling::X, false, false) == 4096);
  CHECK(primary_surface_alignment(Platform::SandyBridge, Tiling::X, false, true) == 256 * 1024);
  CHECK(primary_surface_alignment(Platform::Ironlake, Tiling::X, false, true) == 4096);   // VT-d rule: Sandy Bridge to Broadwell
  CHECK(primary_surface_alignment(Platform::Cherryview, Tiling::Linear, false, false) == 4096);
}

static void test_primary_programming() {
  {  // G45 plane A, x8r8g8b8 linear 1920x1080: stride, DSPLINOFF 0, DSPTILEOFF 0, DSPCNTR (enable | format 6 | gamma | trickle feed
     // disable | pipe A), then DSPSURF arms it.
    Rig rig(Platform::G45);
    CHECK(program_primary_plane(rig.io, plane_of(0, PixelFormat::Xrgb8888, 7680, 1920, 1080, 0x100000)) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x70188, 7680}, {0x70184, 0}, {0x701A4, 0}, {0x70180, 0xD8004000}, {0x7019C, 0x100000}}));
  }
  {  // i915GM plane B on pipe A (the swap of section 3.2), r5g6b5 at (8, 2) of a 2048-byte stride: DSPPOS/DSPSIZE for the window, then
     // DSPADDR = surface + 2 * 2048 + 8 * 2 (Gen3 has no DSPSURF), pipe select 0 in DSPCNTR.
    Rig rig(Platform::I915GM, Pch::None, true);
    PrimaryPlane p = plane_of(1, PixelFormat::Rgb565, 2048, 800, 600, 0x2000);
    p.pipe = 0;
    p.src_x = 8;
    p.src_y = 2;
    CHECK(program_primary_plane(rig.io, p) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x71188, 2048}, {0x7118C, 0}, {0x71190, 0x0257031F}, {0x71180, 0xD4000000}, {0x71184, 0x3010}}));
    // Plane A on pipe B: DISP_PIPE_SEL(1).
    Rig b(Platform::I915GM, Pch::None, true);
    PrimaryPlane q = plane_of(0, PixelFormat::Xrgb8888, 4096, 1024, 768, 0);
    q.pipe = 1;
    q.dst_x = 16;
    q.dst_y = 8;
    CHECK(program_primary_plane(b.io, q) == DisplayStatus::Ok);
    CHECK(b.mmio.peek(0x70180) == 0xD9000000 && b.mmio.peek(0x7018C) == 0x00080010);
  }
  {  // Ivy Bridge plane B, X-tiled, rotated: the offsets name the last pixel (x 1023, y 767): DSPLINOFF 767 * 4096 + 1023 * 4,
     // DSPTILEOFF 767 << 16 | 1023; DSPCNTR enable | format 6 | gamma | rotate | trickle | tiled.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    PrimaryPlane p = plane_of(1, PixelFormat::Xrgb8888, 4096, 1024, 768, 0x40000);
    p.tiling = Tiling::X;
    p.rotate_180 = true;
    CHECK(program_primary_plane(rig.io, p) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x71188, 4096}, {0x71184, 0x2FFFFC}, {0x711A4, 0x02FF03FF}, {0x71180, 0xD800C400}, {0x7119C, 0x40000}}));
  }
  {  // Haswell plane B rotated: the hardware finds the last pixel itself, DSPOFFSET is the plain source offset.
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    PrimaryPlane p = plane_of(1, PixelFormat::Xbgr2101010, 4096, 1024, 768, 0x40000);
    p.tiling = Tiling::X;
    p.rotate_180 = true;
    p.src_x = 4;
    p.src_y = 3;
    p.width = 1000;
    CHECK(program_primary_plane(rig.io, p) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x71188, 4096}, {0x711A4, 0x00030004}, {0x71180, 0xE0008400}, {0x7119C, 0x40000}}));
  }
  {  // Cherryview pipe B: PRIMPOS, PRIMSIZE, PRIMCNSTALPHA 0 in the transcoder block (0x180000 + 0x61A08..), mirror, alpha format.
    Rig rig(Platform::Cherryview);
    PrimaryPlane p = plane_of(1, PixelFormat::Argb8888, 2048, 256, 128, 0x1000);
    p.dst_x = 10;
    p.dst_y = 20;
    p.reflect_x = true;
    CHECK(program_primary_plane(rig.io, p) == DisplayStatus::Ok);
    // Mirror: x = 255; DSPLINOFF 255 * 4, DSPTILEOFF 255.
    CHECK(same_writes(display_writes(rig.mmio), {{0x1F1188, 2048}, {0x1E1A08, 0x0014000A}, {0x1E1A0C, 0x007F00FF}, {0x1E1A10, 0},
                                                 {0x1F1184, 1020}, {0x1F11A4, 255}, {0x1F1180, 0xDC000100}, {0x1F119C, 0x1000}}));
  }
  {  // Ironlake with CSC and asynchronous flip (256 KiB alignment).
    Rig rig(Platform::Ironlake, Pch::IbexPeak);
    PrimaryPlane p = plane_of(0, PixelFormat::Xrgb8888, 4096, 1024, 768, 0x40000);
    p.csc = true;
    p.async_flip = true;
    p.gamma = false;
    CHECK(program_primary_plane(rig.io, p) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x70180) == (0x80000000u | 0x18000000u | 0x01000000u | 0x4000u | 0x200u));
    p.surface = 0x41000;
    PlaneCheck why = PlaneCheck::Ok;
    CHECK(program_primary_plane(rig.io, p, &why) == DisplayStatus::InvalidArgument && why == PlaneCheck::SurfaceMisaligned);
  }
}

static void test_primary_refusals() {
  const Chip g45 = make_chip(Platform::G45);
  const Chip gen3 = make_chip(Platform::I945GM, Pch::None, true);
  const Chip ivb = make_chip(Platform::IvyBridge, Pch::CougarPoint);
  const Chip i965 = make_chip(Platform::I965GM, Pch::None, true);
  const Chip single = make_chip(Platform::I845G);
  PrimaryPlane p = plane_of(0, PixelFormat::Xrgb8888, 4096, 1024, 768, 0x100000);
  CHECK(check_primary_plane(g45, p) == PlaneCheck::Ok);
  PrimaryPlane q = p;
  q.pipe = 1;
  CHECK(check_primary_plane(g45, q) == PlaneCheck::NoSuchPlane);   // Gen4: plane N on pipe N
  q = p;
  q.plane = q.pipe = 1;
  CHECK(check_primary_plane(single, q) == PlaneCheck::NoSuchPlane);
  q = p;
  q.format = PixelFormat::Xbgr8888;
  CHECK(check_primary_plane(gen3, q) == PlaneCheck::FormatUnsupported);
  q = p;
  q.format = PixelFormat::Xbgr16161616F;
  q.stride = 8192;
  CHECK(check_primary_plane(ivb, q) == PlaneCheck::FormatUnsupported);
  q = p;
  q.width = 0;
  CHECK(check_primary_plane(g45, q) == PlaneCheck::EmptyPlane);
  q = p;
  q.stride = 16384 + 64;
  q.tiling = Tiling::X;
  CHECK(check_primary_plane(g45, q) == PlaneCheck::StrideTooLarge);
  q = p;
  q.stride = 4096 + 32;
  CHECK(check_primary_plane(g45, q) == PlaneCheck::StrideMisaligned);
  q = p;
  q.tiling = Tiling::X;
  q.stride = 4096 + 64;
  CHECK(check_primary_plane(g45, q) == PlaneCheck::StrideMisaligned);   // X-tiled: 512-byte tiles
  q = p;
  q.stride = 2048;
  CHECK(check_primary_plane(g45, q) == PlaneCheck::StrideTooSmall);
  q = p;
  q.surface = 0x101000;
  CHECK(check_primary_plane(i965, q) == PlaneCheck::SurfaceMisaligned);   // i965 linear: 128 KiB
  q = p;
  q.rotate_180 = true;
  CHECK(check_primary_plane(gen3, q) == PlaneCheck::RotationUnsupported);
  q = p;
  q.reflect_x = true;
  CHECK(check_primary_plane(g45, q) == PlaneCheck::RotationUnsupported);
  q = p;
  q.csc = true;
  CHECK(check_primary_plane(g45, q) == PlaneCheck::CscUnsupported);
  q = p;
  q.async_flip = true;
  CHECK(check_primary_plane(i965, q) == PlaneCheck::AsyncFlipUnsupported);
  q = p;
  q.dst_x = 4;
  CHECK(check_primary_plane(ivb, q) == PlaneCheck::WindowUnsupported);
  q = p;
  q.tiling = Tiling::X;
  q.src_y = 3500;
  CHECK(check_primary_plane(ivb, q) == PlaneCheck::OffsetTooLarge);   // y 3500 + 767 above 4095
  q = p;
  q.surface = 0xFFF00000;
  CHECK(check_primary_plane(g45, q) == PlaneCheck::OffsetTooLarge);   // the last byte beyond 4 GiB
  CHECK(plane_check_name(PlaneCheck::StrideMisaligned) != nullptr);
  // A refused plane leaves the registers alone.
  Rig rig(Platform::G45);
  q = p;
  q.stride = 4096 + 32;
  CHECK(program_primary_plane(rig.io, q) == DisplayStatus::InvalidArgument && display_writes(rig.mmio).empty());
}

static void test_primary_disable() {
  {  // G45: gamma and pipe-select bits kept, DSPSURF 0 arms.
    Rig rig(Platform::G45);
    rig.mmio.poke(0x71180, 0xD9004400);
    disable_primary_plane(rig.io, 1);
    CHECK(same_writes(display_writes(rig.mmio), {{0x71180, 0x41000000}, {0x7119C, 0}}));
  }
  {  // Gen3: DSPADDR is the arming register.
    Rig rig(Platform::I945G);
    rig.mmio.poke(0x70180, 0xD9000000);
    disable_primary_plane(rig.io, 0);
    CHECK(same_writes(display_writes(rig.mmio), {{0x70180, 0x41000000}, {0x70184, 0}}));
  }
  {  // Sandy Bridge: gamma and CSC kept.
    Rig rig(Platform::SandyBridge, Pch::CougarPoint);
    rig.mmio.poke(0x70180, 0xD9004400);
    disable_primary_plane(rig.io, 0);
    CHECK(same_writes(display_writes(rig.mmio), {{0x70180, 0x41000000}, {0x7019C, 0}}));
  }
}

static void test_cursor() {
  CHECK(*cursor_position(0, 0) == 0);
  CHECK(*cursor_position(-5, 10) == 0x000A8005);
  CHECK(*cursor_position(32767, -32767) == 0xFFFF7FFF);
  CHECK(!cursor_position(32768, 0) && !cursor_position(0, -32768));
  CHECK(cursor_base_alignment(Platform::I845G, false) == 32 && cursor_base_alignment(Platform::I830, false) == 16384);
  CHECK(cursor_base_alignment(Platform::I85x, false) == 256 && cursor_base_alignment(Platform::G33, false) == 4096);
  CHECK(cursor_base_alignment(Platform::Broadwell, true) == 65536 && cursor_base_alignment(Platform::Ironlake, true) == 4096);
  {  // i845G: off, base, size, position, control (CURSOR_ENABLE | ARGB | stride 256 (code 0) | gamma).
    Rig rig(Platform::I845G);
    Cursor c;
    c.base = 0x1020;
    c.x = -5;
    c.y = 10;
    CHECK(program_cursor(rig.io, c) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x70080, 0}, {0x70084, 0x1020}, {0x700A0, 0x40040}, {0x70088, 0x000A8005}, {0x70080, 0xC4000000}}));
    rig.mmio.clear_log();
    CHECK(move_cursor(rig.io, 0, 3, 4) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x70088, 0x00040003}}));   // a pure move is CURPOS alone
    rig.mmio.clear_log();
    disable_cursor(rig.io, 0);
    CHECK(same_writes(display_writes(rig.mmio), {{0x70080, 0}}));
    c.width = 128;
    CursorCheck why = CursorCheck::Ok;
    CHECK(program_cursor(rig.io, c, &why) == DisplayStatus::InvalidArgument && why == CursorCheck::BadSize);
    c.width = 64;
    c.base = 0x1010;
    CHECK(check_cursor(rig.chip, c) == CursorCheck::BaseMisaligned);
  }
  {  // i865G: 128 wide, 40 lines: stride 512 (code 1), CURSIZE 40 << 12 | 128.
    Rig rig(Platform::I865G);
    Cursor c;
    c.width = 128;
    c.height = 40;
    c.gamma = false;
    CHECK(program_cursor(rig.io, c) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x70080) == 0x94000000 && rig.mmio.peek(0x700A0) == 0x28080);
    c.width = 576;
    CHECK(check_cursor(rig.chip, c) == CursorCheck::BadSize);
    c.width = 192;
    c.height = 1024;
    CHECK(check_cursor(rig.chip, c) == CursorCheck::BadSize);
    c.height = 1023;   // 192 wide: a 1024-byte stride (code 2)
    CHECK(program_cursor(rig.io, c) == DisplayStatus::Ok && rig.mmio.peek(0x70080) == 0xA4000000 && rig.mmio.peek(0x700A0) == 0x3FF0C0);
    CHECK(i845_cursor_stride(64) == 256 && i845_cursor_stride(320) == 2048 && i845_cursor_stride(513) == 0);
  }
  {  // Ivy Bridge pipe B, 128 x 32: CUR_FBC_CTL = enable | 31 first, CURCNTR (128 ARGB | gamma | trickle feed), CURPOS, CURBASE.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    Cursor c;
    c.pipe = 1;
    c.base = 0x10000;
    c.width = 128;
    c.height = 32;
    CHECK(program_cursor(rig.io, c) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x710A0, 0x8000001F}, {0x71080, 0x04004022}, {0x71088, 0}, {0x71084, 0x10000}}));
    rig.mmio.clear_log();
    CHECK(move_cursor(rig.io, 1, -1, -2) == DisplayStatus::Ok);   // CURPOS, then CURBASE rewritten to arm it
    CHECK(same_writes(display_writes(rig.mmio), {{0x71088, 0x80028001}, {0x71084, 0x10000}}));
    rig.mmio.clear_log();
    disable_cursor(rig.io, 1);
    CHECK(same_writes(display_writes(rig.mmio), {{0x710A0, 0}, {0x71080, 0}, {0x71084, 0}}));
    c.height = 4;
    CHECK(check_cursor(rig.chip, c) == CursorCheck::BadSize);
  }
  {  // i965GM pipe B rotated: pipe select 1, the base moved to the last pixel (GMCH), cursor block B at 0x700C0.
    Rig rig(Platform::I965GM, Pch::None, true);
    Cursor c;
    c.pipe = 1;
    c.base = 0x4000;
    c.rotate_180 = true;
    CHECK(program_cursor(rig.io, c) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x700C0, 0x14008027}, {0x700C8, 0}, {0x700C4, 0x7FFC}}));
  }
  {  // G45: fixed cursor-to-pipe mapping (no select); 256 x 256; 128 x 64 refused (no CUR_FBC_CTL before Ivy Bridge).
    Rig rig(Platform::G45);
    Cursor c;
    c.pipe = 1;
    c.width = c.height = 256;
    CHECK(program_cursor(rig.io, c) == DisplayStatus::Ok && rig.mmio.peek(0x700C0) == 0x04000023);
    c.width = 128;
    c.height = 64;
    CHECK(check_cursor(rig.chip, c) == CursorCheck::BadSize);
    c.height = 128;
    c.csc = true;
    CHECK(check_cursor(rig.chip, c) == CursorCheck::CscUnsupported);
  }
  {  // i915GM: 64 only, no rotation; physical base alignment 4 KiB.
    const Chip chip = make_chip(Platform::I915GM, Pch::None, true);
    Cursor c;
    c.width = c.height = 128;
    CHECK(check_cursor(chip, c) == CursorCheck::BadSize);
    c.width = c.height = 64;
    c.rotate_180 = true;
    CHECK(check_cursor(chip, c) == CursorCheck::RotationUnsupported);
    c.rotate_180 = false;
    c.x = 40000;
    CHECK(check_cursor(chip, c) == CursorCheck::PositionOutOfRange);
    c.x = 0;
    c.pipe = 2;
    CHECK(check_cursor(chip, c) == CursorCheck::NoSuchPipe);
  }
}

class RecordingSection final : public IDisplayCriticalSection {
 public:
  int entered = 0, left = 0, depth = 0, max_depth = 0;
  void enter() override {
    ++entered;
    ++depth;
    max_depth = depth > max_depth ? depth : max_depth;
  }
  void leave() override {
    ++left;
    --depth;
  }
};

static void test_evasion() {
  // 1080p60: 148.5 MHz, htotal 2200: 100 us = 6.75 lines, 7 lines before vblank start 1080.
  const EvasionWindow w = *evasion_window(148500, 2200, 1080, false);
  CHECK(w.lines == 7 && w.first_line == 1073 && w.last_line == 1080);
  const EvasionWindow wi = *evasion_window(148500, 2200, 1080, true);
  CHECK(wi.first_line == 533 && wi.last_line == 540);
  const EvasionWindow slow = *evasion_window(25175, 800, 480, false);   // 3.1 lines: 4
  CHECK(slow.lines == 4 && slow.first_line == 476);
  const EvasionWindow tiny = *evasion_window(1000, 4000, 3, false);     // 0.025 lines: at least 1
  CHECK(tiny.lines == 1 && tiny.first_line == 2);
  CHECK(!evasion_window(0, 2200, 1080, false) && !evasion_window(148500, 0, 1080, false));
  {  // The line is in the window twice, then outside: the section is left while waiting and entered again.
    Rig rig(Platform::G45);
    const uint32_t lines[] = {1075, 1080, 1081};
    int reads = 0;
    rig.mmio.define(0x71000).on_read([&](uint64_t) -> uint64_t { return lines[reads < 2 ? reads++ : 2]; });
    RecordingSection section;
    int written = 0;
    CHECK(update_evading_vblank(rig.io, 1, true, w, &section, [&] { written = section.depth; }) == DisplayStatus::Ok);
    CHECK(written == 1 && section.entered == 3 && section.left == 3 && section.max_depth == 1 && section.depth == 0);
    CHECK(rig.time.total_delay_us() == 40);
  }
  {  // Always inside: Timeout after 100 ms with the section left, nothing written.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    rig.mmio.poke(0x70000, 1074);
    RecordingSection section;
    bool written = false;
    CHECK(update_evading_vblank(rig.io, 0, true, w, &section, [&] { written = true; }) == DisplayStatus::Timeout);
    CHECK(!written && section.depth == 0 && section.entered == section.left && rig.time.now_us() >= 100000);
  }
  {  // A pipe that does not run: no wait, no PIPEDSL read.
    Rig rig(Platform::Cherryview);
    RecordingSection section;
    CHECK(evade_vblank(rig.io, 2, false, w, &section) == DisplayStatus::Ok && section.depth == 1);
    section.leave();
    CHECK(rig.mmio.read_count(0x1F4000) == 0);
  }
  {  // Without a section: the same wait; the Cherryview pipe C scan line is at 0x180000 + 0x74000.
    Rig rig(Platform::Cherryview);
    rig.mmio.poke(0x1F4000, 100);
    CHECK(evade_vblank(rig.io, 2, true, w, nullptr) == DisplayStatus::Ok && rig.mmio.read_count(0x1F4000) == 1);
  }
}

static void test_panel_fitter() {
  CHECK(*gmch_ratio(800, 1024) == 3200 && *gmch_ratio(600, 768) == 3200 && *gmch_ratio(1, 3) == 1365);
  CHECK(!gmch_ratio(1025, 1024) && !gmch_ratio(10, 0));
  {  // i945GM pipe B, automatic scaling: BCLRPAT(B) 0, then PFIT_CONTROL = enable | both bilinear | both auto.
    Rig rig(Platform::I945GM, Pch::None, true);
    PanelFit fit{1, 800, 600, 1024, 768, FitMode::Full, false};
    CHECK(program_panel_fitter(rig.io, fit) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x61020, 0}, {0x61230, 0x80000660}}));
  }
  {  // Programmed ratios 3200 / 3200, 18-bit dithering.
    Rig rig(Platform::I945GM, Pch::None, true);
    PanelFit fit{1, 800, 600, 1024, 768, FitMode::Programmed, true};
    CHECK(program_panel_fitter(rig.io, fit) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x61020, 0}, {0x61234, 0xC800C800}, {0x61230, 0x80000448}}));
    FitCheck why = FitCheck::Ok;
    fit.source_width = 1280;   // a downscale does not fit the ratio field
    CHECK(program_panel_fitter(rig.io, fit, &why) == DisplayStatus::InvalidArgument && why == FitCheck::RatioOutOfRange);
    fit = {0, 800, 600, 1024, 768, FitMode::Full, false};
    CHECK(program_panel_fitter(rig.io, fit, &why) == DisplayStatus::InvalidArgument && why == FitCheck::NoSuchPipe);
    fit = {1, 800, 600, 1024, 768, FitMode::Aspect, false};
    CHECK(program_panel_fitter(rig.io, fit, &why) == DisplayStatus::InvalidArgument && why == FitCheck::ModeUnsupported);
    fit = {1, 0, 600, 1024, 768, FitMode::Full, false};
    CHECK(program_panel_fitter(rig.io, fit, &why) == DisplayStatus::InvalidArgument && why == FitCheck::EmptySize);
  }
  {  // The pipe is running: the fitter may not change.
    Rig rig(Platform::GM45, Pch::None, true);
    rig.mmio.poke(0x71008, 0x80000000);
    PanelFit fit{1, 1024, 768, 1280, 800, FitMode::Aspect, false};
    CHECK(program_panel_fitter(rig.io, fit) == DisplayStatus::WrongState && display_writes(rig.mmio).empty());
    rig.mmio.poke(0x71008, 0);
    CHECK(program_panel_fitter(rig.io, fit) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x61230) == 0xA8000000);   // enable | pipe B | pillarbox (4:3 on 16:10)
    fit = {1, 1280, 720, 1280, 800, FitMode::Aspect, false};
    CHECK(program_panel_fitter(rig.io, fit) == DisplayStatus::Ok && rig.mmio.peek(0x61230) == 0xAC000000);   // letterbox (16:9 on 16:10)
    fit = {1, 1280, 800, 1280, 1024, FitMode::Full, false};
    CHECK(program_panel_fitter(rig.io, fit) == DisplayStatus::Ok && rig.mmio.peek(0x61230) == 0xA0000000);   // auto
    FitCheck why = FitCheck::Ok;
    fit.mode = FitMode::Programmed;
    CHECK(program_panel_fitter(rig.io, fit, &why) == DisplayStatus::InvalidArgument && why == FitCheck::ModeUnsupported);
    // Disable: a fitter on pipe B is left alone for pipe A; turned off for pipe B, but not while the pipe runs.
    rig.mmio.clear_log();
    CHECK(disable_panel_fitter(rig.io, 0) == DisplayStatus::Ok && display_writes(rig.mmio).empty());
    rig.mmio.poke(0x71008, 0x80000000);
    CHECK(disable_panel_fitter(rig.io, 1) == DisplayStatus::WrongState && display_writes(rig.mmio).empty());
    rig.mmio.poke(0x71008, 0);
    CHECK(disable_panel_fitter(rig.io, 1) == DisplayStatus::Ok && same_writes(display_writes(rig.mmio), {{0x61230, 0}}));
  }
  {  // Valleyview: the fitter in the display block; source equal to the panel turns it off.
    Rig rig(Platform::Valleyview);
    PanelFit fit{0, 1024, 600, 1366, 768, FitMode::Full, false};
    CHECK(program_panel_fitter(rig.io, fit) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x1E0020, 0}, {0x1E1230, 0x80000000}}));
    rig.mmio.clear_log();
    FitCheck why = FitCheck::Ok;
    fit = {0, 1366, 768, 1366, 768, FitMode::Full, false};
    CHECK(program_panel_fitter(rig.io, fit, &why) == DisplayStatus::Ok && why == FitCheck::NoScaling);
    CHECK(same_writes(display_writes(rig.mmio), {{0x1E1230, 0}}));
  }
  {  // G33 has no LVDS and no fitter.
    Rig rig(Platform::G33);
    FitCheck why = FitCheck::Ok;
    PanelFit fit{1, 800, 600, 1024, 768, FitMode::Full, false};
    CHECK(program_panel_fitter(rig.io, fit, &why) == DisplayStatus::InvalidArgument && why == FitCheck::NoFitter);
  }
  {  // Ivy Bridge pipe C, 5:4 on 1920x1080: window 1350 x 1080 at x 285; PF_CTL enable | medium 3x3 | pipe C; PF_WIN_SZ last.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    PanelFit fit{2, 1280, 1024, 1920, 1080, FitMode::Aspect, false};
    const FitWindow w = fit_window(fit);
    CHECK(w.x == 285 && w.y == 0 && w.width == 1350 && w.height == 1080);
    CHECK(program_panel_fitter(rig.io, fit) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x69080, 0xC0800000}, {0x69070, 0x011D0000}, {0x69074, 0x05460438}}));
    rig.mmio.clear_log();
    CHECK(disable_panel_fitter(rig.io, 2) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x69080, 0}, {0x69070, 0}, {0x69074, 0}}));
    CHECK(disable_panel_fitter(rig.io, 3) == DisplayStatus::InvalidArgument);
  }
  {  // Sandy Bridge pipe A, letterbox 16:9 source on 4:3: no pipe select bits before Ivy Bridge.
    Rig rig(Platform::SandyBridge, Pch::CougarPoint, true);
    PanelFit fit{0, 1280, 720, 1024, 768, FitMode::Aspect, false};
    CHECK(program_panel_fitter(rig.io, fit) == DisplayStatus::Ok);
    // height = round(720 * 1024 / 1280) = 576, y = (768 - 576) / 2 = 96.
    CHECK(same_writes(display_writes(rig.mmio), {{0x68080, 0x80800000}, {0x68070, 96}, {0x68074, 0x04000240}}));
    FitCheck why = FitCheck::Ok;
    fit.mode = FitMode::Programmed;
    CHECK(program_panel_fitter(rig.io, fit, &why) == DisplayStatus::InvalidArgument && why == FitCheck::ModeUnsupported);
  }
}

int main() {
  test_formats_and_limits();
  test_primary_programming();
  test_primary_refusals();
  test_primary_disable();
  test_cursor();
  test_evasion();
  test_panel_fitter();
  if (g_failed) {
    printf("IntelDisplayLegacyPlaneTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyPlaneTest: all passed\n");
  return 0;
}
