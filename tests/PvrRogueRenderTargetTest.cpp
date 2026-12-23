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

// The PowerVR Rogue render-target memory sizing (PowerVrRogue/PvrRogueRenderTarget): two cores worked out by hand from section 11 (a full
// parameter format core at 1920x1080, one sample, one layer; a ROGUEXE simple-format v2 core with 16-pixel tiles at 800x600, 4 samples, 3 layers
// and BRN48545), the ISP merge values against float arithmetic on the host, the conditions that turn them off, and every refusal.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRenderTarget.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t bits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

PvrRogueDeviceInfo full_core() {
  PvrRogueDeviceInfo info;
  info.set(Feature::TileSizeX, 32);
  info.set(Feature::TileSizeY, 32);
  return info;
}

PvrRogueDeviceInfo simple_core() {
  PvrRogueDeviceInfo info;
  info.set(Feature::TileSizeX, 16);
  info.set(Feature::TileSizeY, 16);
  info.set(Feature::Roguexe);
  info.set(Feature::SimpleInternalParameterFormat);
  info.set(Feature::SimpleParameterFormatVersion, 2);
  info.set(Quirk::Brn48545);
  return info;
}

void check_merge(const RtSizing& r, uint32_t width, uint32_t height) {
  volatile float lower = 0.267949f, upper = 1.732051f, w = float(width), h = float(height);
  volatile float range = upper - lower;
  volatile float sx = w * 16.0f, sy = h * 16.0f;
  CHECK(r.isp_merge_lower_x == bits(lower / w) && r.isp_merge_upper_x == bits(upper / w));
  CHECK(r.isp_merge_lower_y == bits(lower / h) && r.isp_merge_upper_y == bits(upper / h));
  CHECK(r.isp_merge_scale_x == bits(sx / range) && r.isp_merge_scale_y == bits(sy / range));
}

void test_full_core() {
  const PvrRogueDeviceInfo info = full_core();
  RtSizingArgs a;
  a.width = 1920;
  a.height = 1080;
  a.samples = 1;
  a.layers = 1;
  a.free_list_pages = 5000;
  a.ern42307 = true;
  RtSizing r;
  CHECK(rt_sizing(info, a, &r));
  // 60 x 34 tiles; mtile_x1 = round_up(15, 4) = 16, mtile_y1 = round_up(9, 4) = 12; 4 x 4 macrotiles.
  CHECK(r.samples_x == 1 && r.samples_y == 1 && r.mtiles_x == 4 && r.mtiles_y == 4 && r.tiles_per_mtile_x == 16 && r.tiles_per_mtile_y == 12);
  CHECK(r.vheap_table_bytes == 1536 && r.rtc_offset == 0 && r.rtc_bytes == 0 && r.vheap_rtc_bytes == 1536);
  // Grid 64 x 48: nextpow2 64, 64^2 entries of 8 bytes.
  CHECK(r.tpc_size == 32768 && r.tpc_stride == 0 && r.tpc_buffer_bytes == 32768);
  // 5000 pages: 10 PT pages, 1 PD, 1 PC: 12 * 2 * 4 = 96 bytes, one page.
  CHECK(r.mlist_bytes == 4096);
  CHECK(r.macrotile_array_bytes == 128);
  CHECK(r.region_header_stride == 64 * 48 * 5 && r.region_header_bytes == 64 * 48 * 5);
  CHECK(r.rgn_header_size == 16 * 12 * 5 / 4);
  CHECK(r.isp_merge);
  check_merge(r, 1920, 1080);

  // Without ERN42307 the merge values stay zero.
  a.ern42307 = false;
  CHECK(rt_sizing(info, a, &r) && !r.isp_merge && r.isp_merge_scale_x == 0 && r.isp_merge_lower_y == 0);

  // 8 samples, 2 layers, an odd size and a large free list.
  a.samples = 8;
  a.layers = 2;
  a.width = 33;
  a.height = 1;
  a.free_list_pages = 2 * 524288;   // two lists of 2 GiB
  a.ern42307 = true;
  CHECK(rt_sizing(info, a, &r));
  // 2 x 1 tiles: mtile 4 x 4; samples 2 x 4: tiles per macrotile 8 x 16; grid 32 x 64.
  CHECK(r.samples_x == 2 && r.samples_y == 4 && r.tiles_per_mtile_x == 8 && r.tiles_per_mtile_y == 16);
  CHECK(r.rtc_offset == 1536 && r.rtc_bytes == 768 && r.vheap_rtc_bytes == 1536 + 768);
  // 64^2 * 8 = 32768, already page aligned: stride 8 pages, two layers.
  CHECK(r.tpc_stride == 8 && r.tpc_size == 65536 && r.tpc_buffer_bytes == 65536);
  // 1048576 pages: 2048 PT, 4 PD, 1 PC: 2053 * 8 = 16424 bytes, rounded to 20480.
  CHECK(r.mlist_bytes == 20480);
  // 32 * 64 * 5 = 10240, 4 KiB aligned for layers: 12288 per layer.
  CHECK(r.region_header_stride == 12288 && r.region_header_bytes == 24576);
  CHECK(r.rgn_header_size == 8 * 16 * 5 / 4);
  check_merge(r, 33, 1);
}

void test_simple_core() {
  const PvrRogueDeviceInfo info = simple_core();
  RtSizingArgs a;
  a.width = 800;
  a.height = 600;
  a.samples = 4;
  a.layers = 3;
  a.free_list_pages = 1000;
  a.ern42307 = true;
  RtSizing r;
  CHECK(rt_sizing(info, a, &r));
  // 50 x 38 tiles: mtile_x1 = ceil(50 / 8) * 2 = 14, mtile_y1 = 10; samples 2 x 2: 28 x 20 per macrotile; grid 112 x 80.
  CHECK(r.mtiles_x == 4 && r.tiles_per_mtile_x == 28 && r.tiles_per_mtile_y == 20);
  // Caches: TEAC + TE + VCE + the BRN48545 TE.
  CHECK(r.rtc_offset == 1536 && r.rtc_bytes == 1024 && r.vheap_rtc_bytes == 2560);
  // 128^2 / 4 * 8 = 32768: stride 8 pages, three layers.
  CHECK(r.tpc_stride == 8 && r.tpc_size == 98304 && r.tpc_buffer_bytes == 98304);
  CHECK(r.mlist_bytes == 4096 && r.macrotile_array_bytes == 0);
  // 56 * 40 * 6 = 13440 (64-aligned), then 16384 per layer.
  CHECK(r.region_header_stride == 16384 && r.region_header_bytes == 49152);
  CHECK(r.rgn_header_size == 28 * 20 * 16 / 4);
  // ROGUEXE with 16-pixel tiles: no merge values even with ERN42307.
  CHECK(!r.isp_merge && r.isp_merge_lower_x == 0);
  // One layer: no caches, no stride, the region headers only 64-aligned.
  a.layers = 1;
  a.samples = 1;
  CHECK(rt_sizing(info, a, &r));
  // 14 x 10 per macrotile, grid 56 x 40: 64^2 / 4 * 8 = 8192; 28 * 20 * 6 = 3360 -> 3392.
  CHECK(r.rtc_bytes == 0 && r.tpc_stride == 0 && r.tpc_size == 8192 && r.region_header_stride == 3392 && r.region_header_bytes == 3392);
  // Not ROGUEXE: the merge values are computed.
  PvrRogueDeviceInfo plain = info;
  PvrRogueDeviceInfo fresh;
  fresh.set(Feature::TileSizeX, 16);
  fresh.set(Feature::TileSizeY, 16);
  fresh.set(Feature::SimpleInternalParameterFormat);
  fresh.set(Feature::SimpleParameterFormatVersion, 2);
  CHECK(rt_sizing(fresh, a, &r) && r.isp_merge);
  check_merge(r, 800, 600);
  (void)plain;
}

void test_refusals() {
  RtSizingArgs a;
  a.width = 64;
  a.height = 64;
  a.samples = 1;
  a.layers = 1;
  a.free_list_pages = 64;
  RtSizing r;
  CHECK(rt_sizing(full_core(), a, &r));
  static const uint32_t kBadSamples[] = {0, 3, 5, 6, 7, 9, 16};
  for (uint32_t samples : kBadSamples) {
    RtSizingArgs b = a;
    b.samples = samples;
    CHECK(!rt_sizing(full_core(), b, &r));
  }
  RtSizingArgs b = a;
  b.width = 0;
  CHECK(!rt_sizing(full_core(), b, &r));
  b = a;
  b.height = 65537;
  CHECK(!rt_sizing(full_core(), b, &r));
  b = a;
  b.layers = 0;
  CHECK(!rt_sizing(full_core(), b, &r));
  b = a;
  b.layers = 2049;
  CHECK(!rt_sizing(full_core(), b, &r));
  b = a;
  b.free_list_pages = 0;
  CHECK(!rt_sizing(full_core(), b, &r));
  b = a;
  b.free_list_pages = 2 * 524288 + 1;
  CHECK(!rt_sizing(full_core(), b, &r));
  // A core without a tile size, or with a simple format other than version 2.
  PvrRogueDeviceInfo none;
  CHECK(!rt_sizing(none, a, &r));
  PvrRogueDeviceInfo v1 = full_core();
  v1.set(Feature::SimpleInternalParameterFormat);
  v1.set(Feature::SimpleParameterFormatVersion, 1);
  CHECK(!rt_sizing(v1, a, &r));
  PvrRogueDeviceInfo huge = full_core();
  huge.set(Feature::TileSizeX, 512);
  CHECK(!rt_sizing(huge, a, &r));
  // The largest size the function takes.
  b = a;
  b.width = b.height = 65536;
  b.samples = 8;
  b.layers = 2048;
  CHECK(rt_sizing(full_core(), b, &r) && r.region_header_bytes == r.region_header_stride * 2048);
}

}  // namespace

int main() {
  test_full_core();
  test_simple_core();
  test_refusals();
  if (g_failed) {
    printf("PvrRogueRenderTargetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("PvrRogueRenderTargetTest: all passed\n");
  return 0;
}
