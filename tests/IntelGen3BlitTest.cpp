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

// The command encoders of the Gen3 unit that do not need a device: the blitter (docs/Hardware/Intel/Gen3.md 10.4, 9.3), the display flip
// and scan-line waits (10.1, 12) and the clock decode (15.3), dword by dword, with every rule that makes an encoder refuse and the proof
// that a refused or truncated command writes nothing.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Blit.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Clocks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Flip.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::intel_gen3;
using drivertest::RegisterModel;
using intel_mem::IntelMemCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Chip chip_of(uint16_t id) {
  Chip c;
  if (!identify(id, &c)) printf("no chip %04x\n", id);
  return c;
}

std::vector<uint32_t> words(const IntelMemCommandWriter& w) {
  std::vector<uint32_t> out;
  for (uint32_t d : w.written()) out.push_back(d);
  return out;
}

BlitSurface surface(uint64_t address, uint32_t pitch, uint64_t bytes, BlitDepth depth = BlitDepth::Bpp32) {
  BlitSurface s;
  s.address = address;
  s.pitch = pitch;
  s.bytes = bytes;
  s.depth = depth;
  return s;
}

void test_xy_color_blt() {
  const Chip c = chip_of(0x2772);
  uint32_t space[16] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 16));
  const BlitSurface dst = surface(0x100000, 4096, 4096 * 768);
  CHECK(emit_xy_color_blt(c, w, dst, {10, 20, 110, 70}, 0x11223344) == Status::Ok);
  // 10.4: header with write alpha/RGB at 32 bpp, BR13 = pitch | ROP 0xf0 << 16 | depth 3 << 24, the corners, the address, the colour.
  CHECK(words(w) == (std::vector<uint32_t>{0x54300004, 0x03f01000, (20u << 16) | 10u, (70u << 16) | 110u, 0x100000, 0x11223344}));
  // 16 bpp 565: no write bits, the colour's low 16 bits, depth 1.
  IntelMemCommandWriter w2(ArrayView<uint32_t>(space, 16));
  CHECK(emit_xy_color_blt(c, w2, surface(0x200000, 2048, 2048 * 600, BlitDepth::Rgb565), {0, 0, 1024, 600}, 0xABCD1234) == Status::Ok);
  CHECK(words(w2) == (std::vector<uint32_t>{0x54000004, 0x01f00800, 0, (600u << 16) | 1024u, 0x200000, 0x1234}));
  // 8 bpp and 1555.
  IntelMemCommandWriter w3(ArrayView<uint32_t>(space, 16));
  CHECK(emit_xy_color_blt(c, w3, surface(0x300000, 64, 64 * 4, BlitDepth::Bpp8), {0, 0, 64, 4}, 0x1FF, 0x55) == Status::Ok);
  CHECK(space[1] == 0x00550040 && space[5] == 0xFF);
  IntelMemCommandWriter w4(ArrayView<uint32_t>(space, 16));
  CHECK(emit_xy_color_blt(c, w4, surface(0x300000, 64, 64 * 4, BlitDepth::Argb1555), {0, 0, 32, 4}, 0x18001) == Status::Ok);
  CHECK(space[1] == 0x02f00040 && space[5] == 0x8001);
}

void test_xy_src_copy_blt() {
  const Chip c = chip_of(0x2582);
  uint32_t space[16] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 16));
  const BlitSurface dst = surface(0x100000, 4096, 4096 * 768), src = surface(0x400000, 2048, 2048 * 100);
  CHECK(emit_xy_src_copy_blt(c, w, dst, {100, 200, 164, 232}, src, 5, 6) == Status::Ok);
  CHECK(words(w) == (std::vector<uint32_t>{0x54f00006, 0x03cc1000, (200u << 16) | 100u, (232u << 16) | 164u, 0x100000, (6u << 16) | 5u, 2048,
                                           0x400000}));
  // The source rectangle must lie inside the source; the depths must match.
  IntelMemCommandWriter w2(ArrayView<uint32_t>(space, 16));
  CHECK(emit_xy_src_copy_blt(c, w2, dst, {0, 0, 64, 32}, src, 0, 70) == Status::BadArgument);
  CHECK(emit_xy_src_copy_blt(c, w2, dst, {0, 0, 64, 32}, src, 2000, 0) == Status::BadArgument);   // runs past the source pitch
  CHECK(emit_xy_src_copy_blt(c, w2, dst, {0, 0, 64, 32}, surface(0x400000, 2048, 2048 * 100, BlitDepth::Rgb565), 0, 0) == Status::BadArgument);
  CHECK(emit_xy_src_copy_blt(c, w2, dst, {0, 0, 64, 32}, src, 0xFFF0, 0) == Status::BadArgument);   // coordinates beyond 16 bits
  CHECK(w2.count() == 0);
}

void test_linear_blts() {
  const Chip c = chip_of(0x3582);
  uint32_t space[16] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 16));
  const BlitSurface dst = surface(0x10000, 4096, 4096 * 16);
  CHECK(emit_color_blt(c, w, dst, 16, 2, 0xdeadbeef) == Status::Ok);
  CHECK(words(w) == (std::vector<uint32_t>{0x50300003, 0x03f01000, (2u << 16) | 16u, 0x10000, 0xdeadbeef}));
  IntelMemCommandWriter w2(ArrayView<uint32_t>(space, 16));
  CHECK(emit_src_copy_blt(c, w2, dst, 4096, 3, surface(0x40000, 4096, 4096 * 3)) == Status::Ok);
  // 16: the i830 batch copy form (0x50f00004, BR13 0x03cc1000) is what this encoder gives for 32 bpp.
  CHECK(words(w2) == (std::vector<uint32_t>{0x50f00004, 0x03cc1000, (3u << 16) | 4096u, 0x10000, 4096, 0x40000}));
  IntelMemCommandWriter w3(ArrayView<uint32_t>(space, 16));
  CHECK(emit_color_blt(c, w3, dst, 6, 1, 0) == Status::BadArgument);   // not whole pixels
  CHECK(emit_color_blt(c, w3, dst, 4096, 17, 0) == Status::BadArgument);   // past the surface
  CHECK(emit_color_blt(c, w3, dst, 0, 1, 0) == Status::BadArgument);
  CHECK(emit_src_copy_blt(c, w3, dst, 4096, 4, surface(0x40000, 4096, 4096 * 3)) == Status::BadArgument);
  CHECK(w3.count() == 0);
}

void test_surface_rules() {
  const Chip g945 = chip_of(0x2772), g915 = chip_of(0x2582), g2 = chip_of(0x2572);
  BlitSurface s = surface(0x100000, 4096, 4096 * 64);
  CHECK(blit_check_surface(g945, s) == Status::Ok);
  s.tiling = Tiling::X;
  CHECK(blit_check_surface(g945, s) == Status::BadArgument);   // tiled without a fence
  s.fenced = true;
  CHECK(blit_check_surface(g945, s) == Status::Ok);
  s.pitch = 3072;
  CHECK(blit_check_surface(g945, s) == Status::BadArgument);   // not a power of two
  s.pitch = 16384;
  CHECK(blit_check_surface(g945, s) == Status::BadArgument);   // above 8192
  s.pitch = 256;
  CHECK(blit_check_surface(g945, s) == Status::BadArgument);   // below the 512-byte X tile
  CHECK(blit_check_surface(g2, s) == Status::Ok);              // Gen2 X tiles are 128 bytes wide
  s.tiling = Tiling::Y;
  CHECK(blit_check_surface(g945, s) == Status::Ok);            // 128-byte Y tiles
  CHECK(blit_check_surface(g915, s) == Status::BadArgument);   // 915: 512-byte Y tiles
  BlitSurface far = surface(0xFFFFF000, 4096, 8192);
  CHECK(blit_check_surface(g945, far) == Status::BadArgument);   // runs past 4 GiB
  CHECK(blit_check_surface(g945, surface(0x1000, 0, 4096)) == Status::BadArgument);
  CHECK(blit_check_surface(g945, surface(0x1000, 0x10000, 1 << 20)) == Status::BadArgument);   // pitch above BR13's 16 bits
  CHECK(blit_check_surface(g945, surface(0x1000, 64, 0)) == Status::BadArgument);
  // Rectangles.
  uint32_t space[16] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 16));
  const BlitSurface dst = surface(0x100000, 1024, 1024 * 10);
  CHECK(emit_xy_color_blt(g945, w, dst, {5, 0, 5, 1}, 0) == Status::BadArgument);       // empty
  CHECK(emit_xy_color_blt(g945, w, dst, {0, 3, 10, 2}, 0) == Status::BadArgument);      // y2 < y1
  CHECK(emit_xy_color_blt(g945, w, dst, {0, 0, 257, 1}, 0) == Status::BadArgument);     // past the pitch
  CHECK(emit_xy_color_blt(g945, w, dst, {0, 0, 256, 11}, 0) == Status::BadArgument);    // past the bytes
  CHECK(emit_xy_color_blt(g945, w, dst, {0, 9, 256, 10}, 0) == Status::Ok);             // the last row exactly
  CHECK(w.count() == 6);
}

void test_no_space() {
  const Chip c = chip_of(0x2772);
  uint32_t space[16] = {};
  for (uint32_t room = 0; room < 8; ++room) {
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, room));
    const BlitSurface dst = surface(0x100000, 4096, 4096 * 768);
    const Status a = emit_xy_color_blt(c, w, dst, {0, 0, 8, 8}, 1);
    CHECK((room >= 6) == (a == Status::Ok));
    if (a != Status::Ok) CHECK(a == Status::NoSpace && w.count() == 0);
    IntelMemCommandWriter w2(ArrayView<uint32_t>(space, room));
    const Status b = emit_xy_src_copy_blt(c, w2, dst, {0, 0, 8, 8}, dst, 100, 100);
    CHECK((room >= 8) == (b == Status::Ok));
    if (b != Status::Ok) CHECK(b == Status::NoSpace && w2.count() == 0);
    IntelMemCommandWriter w3(ArrayView<uint32_t>(space, room));
    const Status f = emit_display_flip(c, w3, DisplayPlane::A, 4096, 0x1000, 1 << 28);
    CHECK((room >= 6) == (f == Status::Ok));
    if (f != Status::Ok) CHECK(f == Status::NoSpace && w3.count() == 0);
  }
}

void test_batch_end() {
  uint32_t space[4] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 4));
  CHECK(emit_batch_end(w) == Status::Ok && words(w) == (std::vector<uint32_t>{0x05000000, 0}));
  IntelMemCommandWriter w2(ArrayView<uint32_t>(space, 4));
  CHECK(w2.emit(0x02000000));
  CHECK(emit_batch_end(w2) == Status::Ok && w2.count() == 2 && space[1] == 0x05000000);   // already odd: no pad
  IntelMemCommandWriter w3(ArrayView<uint32_t>(space, 1));
  CHECK(emit_batch_end(w3) == Status::NoSpace && w3.count() == 0);
}

void test_display_flip() {
  uint32_t space[8] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 8));
  CHECK(emit_display_flip(chip_of(0x3582), w, DisplayPlane::B, 5120, 0x00400000, 64 << 20) == Status::Ok);
  // Gen2: wait for plane B's flip (bit 6), MI_NOOP, the 4-dword flip with plane 1 in bits 21:20 and the auxiliary base 0.
  CHECK(words(w) == (std::vector<uint32_t>{0x01800040, 0, 0x0a100002, 5120, 0x00400000, 0}));
  IntelMemCommandWriter w2(ArrayView<uint32_t>(space, 8));
  CHECK(emit_display_flip(chip_of(0x29c2), w2, DisplayPlane::A, 8192, 0x00800000 + 64, 256 << 20) == Status::Ok);
  CHECK(words(w2) == (std::vector<uint32_t>{0x01800004, 0, 0x0a000001, 8192, 0x00800040, 0}));
  IntelMemCommandWriter w3(ArrayView<uint32_t>(space, 8));
  CHECK(emit_display_flip(chip_of(0x2772), w3, DisplayPlane::A, 4096, 256 << 20, 256 << 20) == Status::BadArgument);   // not mappable
  CHECK(emit_display_flip(chip_of(0x2772), w3, DisplayPlane::A, 0, 0, 256 << 20) == Status::BadArgument);
  CHECK(w3.count() == 0);
}

void test_scanline_wait() {
  ScanlineWindow window;
  CHECK(scanline_window(100, 299, 768, false, &window) && window.first == 100 && window.last == 299);
  CHECK(scanline_window(0, 767, 768, false, &window) && window.first == 0 && window.last == 765);   // ends 2 lines early
  CHECK(scanline_window(100, 301, 1080, true, &window) && window.first == 50 && window.last == 150);  // field lines
  CHECK(scanline_window(0, 1079, 1080, true, &window) && window.last == 537);
  CHECK(!scanline_window(10, 5, 768, false, &window));
  CHECK(!scanline_window(0, 768, 768, false, &window));
  CHECK(!scanline_window(0, 1, 2, false, &window));
  CHECK(!scanline_window(0, 0, 0, false, &window));
  uint32_t space[8] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 8));
  CHECK(scanline_window(10, 400, 600, false, &window));
  CHECK(emit_scanline_wait(w, DisplayPipe::B, window) == Status::Ok);
  // Twice MI_LOAD_SCAN_LINES_INCL with pipe B (bit 20), then MI_WAIT_FOR_EVENT on pipe B's scan-line window (bit 5).
  CHECK(words(w) == (std::vector<uint32_t>{0x09100000, (10u << 16) | 400u, 0x09100000, (10u << 16) | 400u, 0x01800020, 0}));
  IntelMemCommandWriter w2(ArrayView<uint32_t>(space, 8));
  CHECK(emit_scanline_wait(w2, DisplayPipe::A, {0, 100}) == Status::Ok && space[0] == 0x09000000 && space[4] == 0x01800002);
  IntelMemCommandWriter w3(ArrayView<uint32_t>(space, 5));
  CHECK(emit_scanline_wait(w3, DisplayPipe::A, {0, 100}) == Status::NoSpace && w3.count() == 0);
  CHECK(emit_scanline_wait(w3, DisplayPipe::A, {9, 8}) == Status::BadArgument);
}

void test_clocks() {
  const Chip g915 = chip_of(0x2592), g945 = chip_of(0x27a2), pnv = chip_of(0xa011), g33 = chip_of(0x29c2), g2 = chip_of(0x3582);
  const uint32_t r915[8] = {166, 200, 0, 0, 333, 0, 0, 0}, r945[8] = {166, 200, 0, 250, 0, 400, 0, 0};
  const uint32_t dpnv[8] = {267, 333, 444, 0, 0, 200, 133, 167};
  for (uint16_t code = 0; code < 8; ++code) {
    CHECK(decode_gcfgc(g915, code).render_mhz == r915[code]);
    CHECK(decode_gcfgc(g945, code).render_mhz == r945[code]);
    CHECK(decode_gcfgc(g33, code).render_mhz == 0);
    CHECK(decode_gcfgc(pnv, static_cast<uint16_t>(code << 4)).display_core_mhz == dpnv[code]);
    CHECK(decode_gcfgc(g945, static_cast<uint16_t>(code << 4)).display_core_mhz == 0);
  }
  CHECK(decode_gcfgc(g945, 0x85).low_frequency_mode && decode_gcfgc(g945, 0x85).render_mhz == 400);
  RegisterModel bridge("bridge", 256);
  bridge.define(0xf0).width(2).reset_value(0x0013);
  RenderClocks c;
  CHECK(read_render_clocks(g945, bridge, &c) == Status::Ok && c.render_mhz == 250 && c.gcfgc == 0x13 && !c.low_frequency_mode);
  CHECK(read_render_clocks(g2, bridge, &c) == Status::Unsupported && c.gcfgc == 0);
  bridge.set_dead(true);
  CHECK(read_render_clocks(g945, bridge, &c) == Status::Dead);
  CHECK(bridge.violations().empty());
}

}  // namespace

int main() {
  test_xy_color_blt();
  test_xy_src_copy_blt();
  test_linear_blts();
  test_surface_rules();
  test_no_space();
  test_batch_end();
  test_display_flip();
  test_scanline_wait();
  test_clocks();
  if (g_failed) {
    printf("IntelGen3BlitTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelGen3BlitTest: all checks passed\n");
  return 0;
}
