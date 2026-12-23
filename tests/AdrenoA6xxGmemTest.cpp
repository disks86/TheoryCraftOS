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

// GMEM use of the Adreno A6xx (AdrenoA6xxGmem; docs/Hardware/Qualcomm/AdrenoA6xx.md 9.5, 11.3, 11.4): RB_CCU_CNTL in sysmem and GMEM mode on
// A630, A610 (HALF colour fraction, no fast clear, a depth offset inside a page) and A690 (offsets above 2 MiB), the usable GMEM per pass
// kind, a 1080p bin layout worked through every retry of 11.3 step 2 and both neighbours of step 3 by hand, the odd tpp_y steps of the pipe
// assignment, planar YUV alignment and the UV buffer, separate stencil, unbound slots, binning on and off, and the refusals; then a sweep
// over many sizes and parts checking the invariants (fits, page alignment, every bin in exactly one pipe, pipe count).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxGmem.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

GmemDevice dev(uint16_t revn) {
  const Optional<UserDevice> u = user_device(revn, 0);
  return gmem_device(*u->params, *u->properties);
}

void test_ccu() {
  const GmemDevice a630 = dev(630);
  CHECK(a630.gmem_bytes == 1048576 && a630.num_ccu == 2 && a630.color_cache_per_ccu == 65536 && a630.gmem_fast_clear);
  CcuPlacement p;
  // GMEM: colour 128 KiB / 4 at 1 MiB - 32 KiB, depth 32 KiB below it.
  CHECK(ccu_placement(a630, CcuMode::Gmem, false, &p));
  CHECK(p.color_offset == 0xf8000 && p.depth_offset == 0xf0000 && p.color_size == 32768 && p.depth_size == 32768);
  CHECK(p.rb_ccu_cntl == 0x7c4f0800u);
  CHECK(ccu_placement(a630, CcuMode::Gmem, true, &p) && p.rb_ccu_cntl == (0x7c4f0800u | 4u));
  // Sysmem: depth at 0, colour after the full 128 KiB depth cache, sizes FULL.
  CHECK(ccu_placement(a630, CcuMode::Sysmem, false, &p) && p.depth_offset == 0 && p.color_offset == 0x20000 && p.rb_ccu_cntl == 0x10000000u);
  // A610: 8 KiB caches, colour HALF (4 KiB at 128 KiB), depth QUARTER (2 KiB: 0x1f800 rounded down to 0x1f000), no fast clear.
  const GmemDevice a610 = dev(610);
  CHECK(a610.gmem_bytes == 135168 && a610.gmem_color_fraction == tables::kCcuFractionHalf && !a610.gmem_fast_clear);
  CHECK(ccu_placement(a610, CcuMode::Gmem, false, &p) && p.color_offset == 0x20000 && p.depth_offset == 0x1f000);
  CHECK(p.rb_ccu_cntl == 0x1021f801u);
  CHECK(ccu_placement(a610, CcuMode::Sysmem, false, &p) && p.color_offset == 8192 && p.rb_ccu_cntl == (1u | (2u << 23)));
  // A690: 8 CCUs, 4 MiB: offsets above 2 MiB use the high bits.
  CHECK(ccu_placement(dev(690), CcuMode::Gmem, false, &p) && p.color_offset == 0x3e0000 && p.depth_offset == 0x3c0000);
  CHECK(p.rb_ccu_cntl == 0xf05c0a80u);
  // Usable GMEM.
  uint32_t bytes = 0;
  CHECK(usable_gmem(a630, GmemUse::Full, &bytes) && bytes == 1048576);
  CHECK(usable_gmem(a630, GmemUse::AvoidColorCache, &bytes) && bytes == 0xf8000);
  CHECK(usable_gmem(a630, GmemUse::AvoidCcu, &bytes) && bytes == 0xf0000);
  // A device whose caches exceed GMEM.
  GmemDevice broken = a630;
  broken.gmem_bytes = 32768;   // below both the sysmem caches (256 KiB) and the GMEM-mode ones (64 KiB)
  CHECK(!ccu_placement(broken, CcuMode::Sysmem, false, &p) && !usable_gmem(broken, GmemUse::AvoidCcu, &bytes));
  broken = a630;
  broken.gmem_color_fraction = 4;
  CHECK(!ccu_placement(broken, CcuMode::Gmem, false, &p));
}

void test_1080p() {
  const GmemDevice a630 = dev(630);
  const uint32_t color[] = {4};
  BinRequest r;
  r.width = 1920;
  r.height = 1080;
  r.color_cpp = ArrayView<const uint32_t>(color);
  r.depth_cpp = 4;
  r.usable_gmem = a630.gmem_bytes;
  BinLayout l;
  // Step 1: 2 x 2. Step 2: 960 x 544 (no), 3 rows 960 x 368 (no), 3 x 3 640 x 368 (no), 3 x 4 640 x 272 (no), 4 x 4 480 x 272: colour
  // 522240 bytes at 0, depth at 524288 (64 x 8 KiB), end 1046528 <= 1 MiB. Step 3: 3 x 5 (640 x 224) ends at 1146880, 5 x 3 (384 x 368) at
  // 1130496: neither fits.
  CHECK(bin_layout(a630, r, &l) == BinError::None);
  CHECK(l.bin_w == 480 && l.bin_h == 272 && l.nbins_x == 4 && l.nbins_y == 4);
  CHECK(l.buffers == 2 && l.color_buffers == 1 && l.depth_buffer == 1 && l.stencil_buffer == 0xffffffffu && l.uv_buffer == 0xffffffffu);
  CHECK(l.buffer_offset[0] == 0 && l.buffer_bytes[0] == 522240 && l.buffer_offset[1] == 524288 && l.end == 1046528);
  // Step 4: 16 bins in 16 pipes of 1 x 1.
  CHECK(l.tpp_x == 1 && l.tpp_y == 1 && l.pipes == 16 && l.pipe[5].x == 1 && l.pipe[5].y == 1);
  CHECK(l.pipe[5].config == (1u | (1u << 10) | (1u << 20) | (1u << 26)) && l.binning);
  // Less GMEM (the pass avoids the CCU): 4 x 4 ends past 0xf0000, so the search goes on to more bins.
  r.usable_gmem = 0xf0000;
  BinLayout small;
  CHECK(bin_layout(a630, r, &small) == BinError::None && small.end <= 0xf0000 && small.nbins_x * small.nbins_y > 16);
  // No draws: no binning.
  r.usable_gmem = a630.gmem_bytes;
  r.has_draws = false;
  CHECK(bin_layout(a630, r, &l) == BinError::None && !l.binning);
}

void test_pipes() {
  // A610 (16 pipes): a 32 x 320 target at 256 bytes per pixel needs 32 x 16 bins (131072 bytes): 1 x 20 bins. tpp_y steps 1 -> 3
  // (ceil(20 / 3) = 7 <= 16), tpp_x 1: seven pipes, the last covering two rows.
  const GmemDevice a610 = dev(610);
  const uint32_t color[] = {256};
  BinRequest r;
  r.width = 32;
  r.height = 320;
  r.color_cpp = ArrayView<const uint32_t>(color);
  r.usable_gmem = a610.gmem_bytes;
  BinLayout l;
  CHECK(bin_layout(a610, r, &l) == BinError::None);
  CHECK(l.bin_w == 32 && l.bin_h == 16 && l.nbins_x == 1 && l.nbins_y == 20 && l.tpp_y == 3 && l.tpp_x == 1 && l.pipes == 7);
  CHECK(l.pipe[6].y == 18 && l.pipe[6].h == 2 && l.pipe[0].h == 3 && l.binning);
  CHECK(l.pipe[6].config == ((18u << 10) | (1u << 20) | (2u << 26)));
  // One bin: no binning.
  const uint32_t rgba[] = {4};
  r.color_cpp = ArrayView<const uint32_t>(rgba);
  r.width = r.height = 64;
  CHECK(bin_layout(a610, r, &l) == BinError::None && l.nbins_x * l.nbins_y == 1 && !l.binning && l.pipes == 1);
  // 512 bytes per pixel cannot fit even a minimal 32 x 16 bin in 132 KiB.
  const uint32_t huge[] = {512};
  r.color_cpp = ArrayView<const uint32_t>(huge);
  CHECK(bin_layout(a610, r, &l) == BinError::DoesNotFit);
}

void test_buffers() {
  const GmemDevice a630 = dev(630);
  // Unbound slots count 4 bytes; separate stencil after depth; every base at 8 KiB (2 CCUs).
  const uint32_t color[] = {8, 0, 2};
  BinRequest r;
  r.width = 100;
  r.height = 50;
  r.color_cpp = ArrayView<const uint32_t>(color);
  r.depth_cpp = 4;
  r.stencil_cpp = 1;
  r.usable_gmem = a630.gmem_bytes;
  BinLayout l;
  CHECK(bin_layout(a630, r, &l) == BinError::None && l.bin_w == 128 && l.bin_h == 64 && l.nbins_x == 1 && l.nbins_y == 1);
  const uint32_t area = 128 * 64;
  CHECK(l.buffers == 5 && l.color_buffers == 3 && l.depth_buffer == 3 && l.stencil_buffer == 4);
  CHECK(l.buffer_bytes[0] == 8 * area && l.buffer_bytes[1] == 4 * area && l.buffer_bytes[2] == 2 * area && l.buffer_bytes[4] == area);
  CHECK(l.buffer_offset[1] == 65536 && l.buffer_offset[2] == 98304 && l.buffer_offset[3] == 114688 && l.buffer_offset[4] == 147456);
  for (uint32_t i = 0; i < l.buffers; ++i) CHECK(l.buffer_offset[i] % 8192 == 0);
  // Planar YUV (cpp 1): bin width a multiple of lcm(32, 64) = 64; the UV buffer has half the rows.
  const uint32_t y[] = {1};
  BinRequest yuv;
  yuv.width = 100;
  yuv.height = 64;
  yuv.color_cpp = ArrayView<const uint32_t>(y);
  yuv.yuv_two_plane = true;
  yuv.usable_gmem = a630.gmem_bytes;
  CHECK(bin_layout(a630, yuv, &l) == BinError::None && l.bin_w == 128 && l.bin_h == 64 && l.uv_buffer == 1);
  CHECK(l.buffer_bytes[0] == 8192 && l.buffer_offset[1] == 8192 && l.buffer_bytes[1] == 4096 && l.end == 12288);
  // cpp 2 planes (P010-class Y): 64 / 2 = 32 -> lcm(32, 32) = 32.
  const uint32_t y16[] = {2};
  yuv.color_cpp = ArrayView<const uint32_t>(y16);
  CHECK(bin_layout(a630, yuv, &l) == BinError::None && l.bin_w == 128);
  yuv.width = 40;
  CHECK(bin_layout(a630, yuv, &l) == BinError::None && l.bin_w == 64);
}

void test_refusals() {
  const GmemDevice a630 = dev(630);
  const uint32_t color[] = {4, 4};
  BinRequest r;
  r.width = 0;
  r.height = 10;
  r.usable_gmem = a630.gmem_bytes;
  BinLayout l;
  l.nbins_x = 77;
  CHECK(bin_layout(a630, r, &l) == BinError::BadRequest && l.nbins_x == 77);
  r.width = 16385;
  CHECK(bin_layout(a630, r, &l) == BinError::BadRequest);
  const uint32_t nine[9] = {4, 4, 4, 4, 4, 4, 4, 4, 4};
  r.width = 64;
  r.color_cpp = ArrayView<const uint32_t>(nine);
  CHECK(bin_layout(a630, r, &l) == BinError::BadRequest);
  r.color_cpp = ArrayView<const uint32_t>(color);
  r.yuv_two_plane = true;   // more than one colour buffer
  CHECK(bin_layout(a630, r, &l) == BinError::BadRequest);
  r.yuv_two_plane = false;
  r.depth_cpp = 513;
  CHECK(bin_layout(a630, r, &l) == BinError::BadRequest);
  r.depth_cpp = 0;
  r.usable_gmem = 0;
  CHECK(bin_layout(a630, r, &l) == BinError::DoesNotFit);
  GmemDevice bad = a630;
  bad.vsc_pipes = 33;
  r.usable_gmem = a630.gmem_bytes;
  CHECK(bin_layout(bad, r, &l) == BinError::BadRequest);
  bad = a630;
  bad.tile_align_w = 2048;
  CHECK(bin_layout(bad, r, &l) == BinError::TooLarge);
}

void test_sweep() {
  const uint16_t parts[] = {610, 618, 630, 640, 650, 660, 680, 690, 702};
  const uint32_t sizes[][2] = {{1, 1}, {17, 9}, {640, 480}, {1024, 1024}, {1080, 2400}, {2560, 1440}, {3840, 2160}, {4096, 4096}, {7680, 33}};
  const uint32_t colors[][3] = {{4, 0, 0}, {8, 8, 4}, {16, 0, 0}, {4, 4, 4}};
  uint32_t ran = 0;
  for (const uint16_t part : parts) {
    const GmemDevice d = dev(part);
    for (const auto& size : sizes) {
      for (const auto& c : colors) {
        uint32_t count = c[1] == 0 ? 1 : 3;
        BinRequest r;
        r.width = size[0];
        r.height = size[1];
        r.color_cpp = ArrayView<const uint32_t>(c, count);
        r.depth_cpp = 4;
        r.usable_gmem = d.gmem_bytes;
        BinLayout l;
        const BinError e = bin_layout(d, r, &l);
        // DoesNotFit: not even minimal bins fit; TooLarge: more bins per pipe than VSC_PIPE_CONFIG's 6-bit W / H can say.
        if (e == BinError::DoesNotFit || e == BinError::TooLarge) continue;
        CHECK(e == BinError::None);
        if (e != BinError::None) continue;
        ++ran;
        CHECK(l.end <= r.usable_gmem && l.bin_w <= d.tile_max_w && l.bin_h <= d.tile_max_h);
        CHECK(l.bin_w % d.tile_align_w == 0 && l.bin_h % d.tile_align_h == 0);
        CHECK(uint64_t{l.bin_w} * l.nbins_x >= r.width && uint64_t{l.bin_w} * (l.nbins_x - 1) < r.width);
        CHECK(uint64_t{l.bin_h} * l.nbins_y >= r.height && uint64_t{l.bin_h} * (l.nbins_y - 1) < r.height);
        for (uint32_t i = 0; i < l.buffers; ++i) CHECK(l.buffer_offset[i] % (d.num_ccu * 4096) == 0);
        CHECK(l.pipes <= d.vsc_pipes && l.tpp_y % 2 == 1);
        std::vector<int> covered(l.nbins_x * l.nbins_y, 0);
        for (uint32_t p = 0; p < l.pipes; ++p) {
          for (uint32_t y = l.pipe[p].y; y < l.pipe[p].y + l.pipe[p].h; ++y) {
            for (uint32_t x = l.pipe[p].x; x < l.pipe[p].x + l.pipe[p].w; ++x) ++covered[y * l.nbins_x + x];
          }
        }
        bool once = true;
        for (const int v : covered) once = once && v == 1;
        CHECK(once);
      }
    }
  }
  CHECK(ran > 200);
}

}  // namespace

int main() {
  test_ccu();
  test_1080p();
  test_pipes();
  test_buffers();
  test_refusals();
  test_sweep();
  if (g_failed) {
    printf("AdrenoA6xxGmemTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxGmemTest: all passed\n");
  return 0;
}
