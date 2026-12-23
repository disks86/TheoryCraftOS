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

// XY_BLOCK_COPY_BLT and XY_FAST_COLOR_BLT (docs/Hardware/Intel/Gen12XeLP.md 13.1, Commands companion) with the 12.0 limits, and the
// BLIT_CCTL value. Dwords worked out by hand from the companion's bit positions.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpBlitter.hpp"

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

static XeLpBlitSurface linear(uint64_t address, uint32_t pitch) { return {address, pitch, XeLpBlitTiling::Linear, 4, 0, 0}; }
static XeLpBlitSurface ytiled(uint64_t address, uint32_t pitch) { return {address, pitch, XeLpBlitTiling::Y, 4, 0, 0}; }

static void test_fields() {
  uint32_t c = 9;
  CHECK(blit_color_depth(8, &c) && c == 0 && blit_color_depth(32, &c) && c == 2 && blit_color_depth(96, &c) && c == 4 &&
        blit_color_depth(128, &c) && c == 5);
  CHECK(!blit_color_depth(24, &c) && !blit_color_depth(0, &c) && !blit_color_depth(32, nullptr));
  uint32_t f = 0;
  CHECK(blit_pitch_field(linear(0, 4096), &f) && f == 4095);
  CHECK(blit_pitch_field(ytiled(0, 512), &f) && f == 127);
  CHECK(blit_pitch_field(linear(0, 1u << 18), &f) && f == (1u << 18) - 1);
  CHECK(!blit_pitch_field(linear(0, (1u << 18) + 4), &f));
  CHECK(blit_pitch_field(ytiled(0, 1u << 20), &f) && f == (1u << 18) - 1);
  CHECK(!blit_pitch_field(ytiled(0, (1u << 20) + 128), &f));
  CHECK(!blit_pitch_field(ytiled(0, 192), &f) && !blit_pitch_field(linear(0, 6), &f) && !blit_pitch_field(linear(0, 0), &f));
  CHECK(blit_cctl_value(3, 2) == ((6u << 8) | 4u) && blit_cctl_value(61, 61) == ((122u << 8) | 122u));
}

static void test_block_copy() {
  uint32_t space[32] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  XeLpBlitSurface dst = ytiled(0x1234560000ull, 512);
  dst.x_offset = 3;
  dst.y_offset = 5;
  const XeLpBlitSurface src = linear(0x200000, 4096);
  CHECK(emit_block_copy(w, 32, dst, XeLpBlitRect{10, 20, 110, 220}, src, 7, 9) == MemStatus::Ok && w.count() == 12);
  CHECK(space[0] == 0x5050000au);
  CHECK(space[1] == (127u | (4u << 21) | (1u << 30)));
  CHECK(space[2] == (10u | (20u << 16)) && space[3] == (110u | (220u << 16)));
  CHECK(space[4] == 0x34560000u && space[5] == 0x12u && space[6] == (3u | (5u << 16)));
  CHECK(space[7] == (7u | (9u << 16)) && space[8] == (4095u | (4u << 21)) && space[9] == 0x200000u && space[10] == 0 && space[11] == 0);
  // 96 bits per pixel between linear surfaces only.
  CHECK(emit_block_copy(w, 96, linear(0x1000, 3 * 256), XeLpBlitRect{0, 0, 4, 4}, src, 0, 0) == MemStatus::Ok && w.count() == 24);
  CHECK((space[12] >> 19 & 7u) == 4);
  IntelMemCommandWriter w2{ArrayView<uint32_t>(space)};
  const XeLpBlitRect r{0, 0, 16, 16};
  CHECK(emit_block_copy(w2, 96, dst, r, src, 0, 0) == MemStatus::BadArgument);
  CHECK(emit_block_copy(w2, 24, dst, r, src, 0, 0) == MemStatus::BadArgument);
  CHECK(emit_block_copy(w2, 32, dst, XeLpBlitRect{16, 0, 16, 16}, src, 0, 0) == MemStatus::BadArgument);   // empty
  CHECK(emit_block_copy(w2, 32, dst, XeLpBlitRect{0, 20, 16, 10}, src, 0, 0) == MemStatus::BadArgument);   // reversed
  CHECK(emit_block_copy(w2, 32, dst, XeLpBlitRect{0, 0, 65536, 16}, src, 0, 0) == MemStatus::BadArgument);
  CHECK(emit_block_copy(w2, 32, dst, r, src, 65530, 0) == MemStatus::BadArgument);   // the source rectangle passes 16 bits
  XeLpBlitSurface bad = dst;
  bad.address += 0x800;   // a Y-tiled surface off its tile
  CHECK(emit_block_copy(w2, 32, bad, r, src, 0, 0) == MemStatus::BadArgument);
  bad = dst;
  bad.mocs = 0;
  CHECK(emit_block_copy(w2, 32, bad, r, src, 0, 0) == MemStatus::BadArgument);
  bad.mocs = 0x80;   // beyond the 7-bit field
  CHECK(emit_block_copy(w2, 32, bad, r, src, 0, 0) == MemStatus::BadArgument);
  bad = dst;
  bad.x_offset = 1u << 14;
  CHECK(emit_block_copy(w2, 32, bad, r, src, 0, 0) == MemStatus::BadArgument);
  bad = dst;
  bad.address = uint64_t{1} << 48;
  CHECK(emit_block_copy(w2, 32, bad, r, src, 0, 0) == MemStatus::BadArgument);
  bad = dst;
  bad.tiling = static_cast<XeLpBlitTiling>(2);   // X tiling is not a 12.0 block-copy layout
  CHECK(emit_block_copy(w2, 32, bad, r, src, 0, 0) == MemStatus::BadArgument && w2.count() == 0);
  IntelMemCommandWriter w3{ArrayView<uint32_t>(space, 11)};
  CHECK(emit_block_copy(w3, 32, dst, r, src, 0, 0) == MemStatus::NoSpace && w3.count() == 0);
}

static void test_fast_color() {
  uint32_t space[16] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  XeLpBlitSurface dst = ytiled(0x40000, 1024);
  dst.mocs = 0;   // allowed on the fill
  const uint32_t colour[4] = {0xff00ff00u, 1, 2, 3};
  CHECK(emit_fast_color(w, 64, dst, XeLpBlitRect{0, 0, 256, 64}, colour) == MemStatus::Ok && w.count() == 11);
  CHECK(space[0] == (0x51000009u | (3u << 19)) && space[1] == (255u | (1u << 30)) && space[2] == 0 && space[3] == (256u | (64u << 16)));
  CHECK(space[4] == 0x40000 && space[5] == 0 && space[6] == 0 && space[7] == 0xff00ff00u && space[8] == 1 && space[9] == 2 && space[10] == 3);
  IntelMemCommandWriter w2{ArrayView<uint32_t>(space)};
  CHECK(emit_fast_color(w2, 96, dst, XeLpBlitRect{0, 0, 1, 1}, colour) == MemStatus::BadArgument);
  CHECK(emit_fast_color(w2, 32, dst, XeLpBlitRect{0, 0, 0, 1}, colour) == MemStatus::BadArgument);
  dst.pitch = 1000;
  CHECK(emit_fast_color(w2, 32, dst, XeLpBlitRect{0, 0, 1, 1}, colour) == MemStatus::BadArgument && w2.count() == 0);
  dst.pitch = 1024;
  IntelMemCommandWriter w3{ArrayView<uint32_t>(space, 10)};
  CHECK(emit_fast_color(w3, 32, dst, XeLpBlitRect{0, 0, 1, 1}, colour) == MemStatus::NoSpace && w3.count() == 0);
}

int main() {
  test_fields();
  test_block_copy();
  test_fast_color();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpBlitterTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeLpBlitterTest: all passed\n");
  return 0;
}
