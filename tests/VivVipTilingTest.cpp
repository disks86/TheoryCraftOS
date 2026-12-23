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

// Host test of tiling, superblocks and VIP SRAM caching (src/Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipTiling, VipNpu.md 11.9 and
// 11.10): the interleave table, cases worked out by hand from the formulas (one of them galcore's stored job), every row of the
// partial-cache pattern table and each branch of the caching rules, and the refusals.
#include <stdio.h>
#include <string.h>
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipTiling.hpp"

using namespace hardware::viv_vip;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const unsigned long long va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, va, vb); ++g_failed; } } while (0)

namespace {

void test_interleave() {
  // v7: b = 8, 4, 2, 1 by tile width; capped at 2 (r <= 18) or 4 (r <= 36); 1 above.
  CHECK_EQ(interleave_mode(7, 8, 1), 2);     // r = 8: min(8, 2)
  CHECK_EQ(interleave_mode(7, 8, 12), 4);    // r = 19: min(8, 4)
  CHECK_EQ(interleave_mode(7, 12, 1), 2);    // b = 4
  CHECK_EQ(interleave_mode(7, 20, 1), 2);    // r = 20, b = 2 (16 < t <= 32): min(2, 4)
  CHECK_EQ(interleave_mode(7, 33, 1), 1);    // r = 33, b = 1
  CHECK_EQ(interleave_mode(7, 30, 8), 1);    // r = 37
  CHECK_EQ(interleave_mode(7, 16, 3), 2);    // r = 18
  CHECK_EQ(interleave_mode(7, 16, 4), 4);    // r = 19, b = 4
  // v8
  CHECK_EQ(interleave_mode(8, 16, 3), 4);    // r = 18, t <= 16
  CHECK_EQ(interleave_mode(8, 17, 2), 2);    // r = 18, t > 16
  CHECK_EQ(interleave_mode(8, 16, 4), 2);    // r = 19, t <= 32
  CHECK_EQ(interleave_mode(8, 33, 4), 1);    // r = 36, t > 32
  CHECK_EQ(interleave_mode(8, 34, 4), 1);    // r = 37
}

void test_tiling_cases() {
  VivVipTiling t;
  // galcore's stored i.MX 8M Plus job (VendorReference 2): v8, 6 cores, I = 9, A = 32; 2 x 1 output, one channel, 2 x 2 kernel: a 2 x 1
  // tile, one superblock, one kernel per core, as the stored descriptor has.
  VivVipTilingInput in;
  in.nn_version = 8;
  in.nn_cores = 6;
  in.input_buffer_depth = 9;
  in.accum_buffer_depth = 32;
  in.output_x = 2;
  in.output_y = 1;
  in.output_channels = 1;
  in.kernel_xy = in.kernel_y = 2;
  CHECK(compute_tiling(in, &t) == TilingError::None);
  CHECK_EQ(t.tile_x, 2);
  CHECK_EQ(t.tile_y, 1);
  CHECK_EQ(t.interleave_mode, 4);
  CHECK_EQ(t.superblocks, 1);
  CHECK_EQ(t.kernels_per_core, 1);

  // A311D (v7, 8 cores, I = 12, A = 64): 112 x 112 x 64, 3 x 3. t = 64, r = 66: m = 1; h = 12 - 3 + 1 = 10; k = 8, g = 6, k2 = 2,
  // n = 4, S = 2, kernels per core 4.
  VivVipTilingInput a;
  a.nn_version = 7;
  a.nn_cores = 8;
  a.input_buffer_depth = 12;
  a.accum_buffer_depth = 64;
  a.output_x = a.output_y = 112;
  a.output_channels = 64;
  a.kernel_xy = a.kernel_y = 3;
  CHECK(compute_tiling(a, &t) == TilingError::None);
  CHECK_EQ(t.tile_x, 64);
  CHECK_EQ(t.interleave_mode, 1);
  CHECK_EQ(t.tile_y, 10);
  CHECK_EQ(t.superblocks, 2);
  CHECK_EQ(t.kernels_per_core, 4);

  // v7 pointwise 14 x 14 x 256: t = 14, r = 14: b = 4, m = 2; h = 24 -> 14; k = 32, g = 128 / 14 = 9 (A / 3 = 21), k2 = 4, n = 8,
  // S = 4, kernels per core 8.
  a.output_x = a.output_y = 14;
  a.output_channels = 256;
  a.kernel_xy = a.kernel_y = 1;
  CHECK(compute_tiling(a, &t) == TilingError::None);
  CHECK_EQ(t.tile_x, 14);
  CHECK_EQ(t.interleave_mode, 2);
  CHECK_EQ(t.tile_y, 14);
  CHECK_EQ(t.superblocks, 4);
  CHECK_EQ(t.kernels_per_core, 8);

  // Stride 2 drops an odd tile height: 7 rows -> 6.
  a.output_x = 64;
  a.output_y = 7;
  a.output_channels = 8;
  a.kernel_xy = a.kernel_y = 3;
  a.stride = 2;
  CHECK(compute_tiling(a, &t) == TilingError::None);
  CHECK_EQ(t.tile_y, 6);
  a.stride = 1;
  CHECK(compute_tiling(a, &t) == TilingError::None);
  CHECK_EQ(t.tile_y, 7);
  // ... but never below 1.
  a.output_y = 1;
  a.stride = 2;
  CHECK(compute_tiling(a, &t) == TilingError::None);
  CHECK_EQ(t.tile_y, 1);
  // A v7 addition counts one output channel.
  a.stride = 1;
  a.addition = true;
  a.output_channels = 500;
  CHECK(compute_tiling(a, &t) == TilingError::None);
  CHECK_EQ(t.superblocks, 1);
  CHECK_EQ(t.kernels_per_core, 1);

  // v8 (6 cores, I = 9, A = 32): 56 x 56 x 128, 3 x 3, stride 2. t = 56, m = 1; h = 7 -> 4 (Mesa's cap), even; k = 22;
  // g = 32 / (ceil(ceil(4 x 56 / 2) / 64) x 2) = 8 (6A / 9 = 21); k2 = 3, n = 8, S = 3, kernels per core 8.
  in.output_x = in.output_y = 56;
  in.output_channels = 128;
  in.kernel_xy = in.kernel_y = 3;
  in.stride = 2;
  CHECK(compute_tiling(in, &t) == TilingError::None);
  CHECK_EQ(t.tile_x, 56);
  CHECK_EQ(t.tile_y, 4);
  CHECK_EQ(t.superblocks, 3);
  CHECK_EQ(t.kernels_per_core, 8);
  // v8 tile width splits evenly: 100 -> 2 tiles of 50.
  in.output_x = 100;
  CHECK(compute_tiling(in, &t) == TilingError::None);
  CHECK_EQ(t.tile_x, 50);
  // v8 1x1: g = A / ceil(h / m).
  in.output_x = in.output_y = 14;
  in.kernel_xy = in.kernel_y = 1;
  in.stride = 1;
  in.output_channels = 600;
  CHECK(compute_tiling(in, &t) == TilingError::None);
  CHECK_EQ(t.interleave_mode, 4);   // t = 14, r = 14
  CHECK_EQ(t.tile_y, 4);
  // g = 32 / 1 = 32 -> min(21, k = 100) = 21; k2 = ceil(600 / 126) = 5; n = ceil(600 / 30) = 20; S = ceil(100 / 20) = 5.
  CHECK_EQ(t.superblocks, 5);
  CHECK_EQ(t.kernels_per_core, 20);
}

void test_tiling_refusals() {
  VivVipTiling t;
  VivVipTilingInput in;
  in.nn_version = 7;
  in.nn_cores = 8;
  in.input_buffer_depth = 12;
  in.accum_buffer_depth = 2;   // A / 3 = 0 for a 1x1 kernel: no kernel group
  in.output_x = in.output_y = 8;
  in.output_channels = 8;
  in.kernel_xy = in.kernel_y = 1;
  CHECK(compute_tiling(in, &t) == TilingError::NoKernelGroup);
  in.accum_buffer_depth = 64;
  in.nn_version = 6;
  CHECK(compute_tiling(in, &t) == TilingError::BadInput);
  in.nn_version = 7;
  in.output_channels = 0;
  CHECK(compute_tiling(in, &t) == TilingError::BadInput);
  in.output_channels = 8;
  in.stride = 0;
  CHECK(compute_tiling(in, &t) == TilingError::BadInput);
  // Deep buffers let the v7 tile height pass the 7-bit out_image_tile_y_size field (kernels_per_core cannot: it is at most g <= 127).
  in.stride = 1;
  in.accum_buffer_depth = 4096;
  in.input_buffer_depth = 4096;
  in.output_channels = 8 * 128;
  in.kernel_xy = in.kernel_y = 3;
  in.output_y = 200;
  CHECK(compute_tiling(in, &t) == TilingError::FieldRange);
  CHECK(strcmp(tiling_error_name(TilingError::FieldRange), "?") != 0);
}

VivVipSramInput sram_input(uint32_t version, uint32_t sram, uint32_t coef, uint32_t tx, uint32_t ty, uint32_t s, uint32_t k1, uint32_t z,
                           uint32_t oc) {
  VivVipSramInput in;
  in.nn_version = version;
  in.sram_bytes = sram;
  in.coefficient_cache = coef;
  in.tile_x = tx;
  in.tile_y = ty;
  in.superblocks = s;
  in.kernel_xy = k1;
  in.input_channels = z;
  in.output_channels = oc;
  return in;
}

void test_sram() {
  VivVipSramPlan p;
  // v8, the stored job's shape: image = align128(align16(3 x 2) x 1) = 128; full kernel cache to Mesa's 0xA00 minimum; a small image
  // cache is mode 1 over 0..0x800.
  CHECK(plan_sram(sram_input(8, 256 * 1024, 0xC0, 2, 1, 1, 2, 1, 1), &p) == SramError::None);
  CHECK(p.kernel_caching == CacheMode::Full);
  CHECK_EQ(p.kernel_cache_start, 0x800);
  CHECK_EQ(p.kernel_cache_end, 0xA00);
  CHECK(p.image_caching == CacheMode::Full);
  CHECK_EQ(p.image_cache_start, 0);
  CHECK_EQ(p.image_cache_end, 0x800);
  CHECK_EQ(p.image_bytes, 128);
  CHECK_EQ(p.kernel_pattern_msb, 0);
  // v7, one superblock: no image cache.
  CHECK(plan_sram(sram_input(7, 512 * 1024, 0x1000, 64, 10, 1, 3, 32, 64), &p) == SramError::None);
  CHECK(p.kernel_caching == CacheMode::Full);
  CHECK_EQ(p.kernel_cache_end, 0x1800);
  CHECK(p.image_caching == CacheMode::None);
  CHECK_EQ(p.image_cache_start, 0);
  CHECK_EQ(p.image_cache_end, 0x800);
  // v7, two superblocks: image = align128(align16(66 x 12) x 32) = 25600, after the kernels.
  CHECK(plan_sram(sram_input(7, 512 * 1024, 0x10000, 64, 10, 2, 3, 32, 64), &p) == SramError::None);
  CHECK(p.kernel_caching == CacheMode::Full);
  CHECK_EQ(p.kernel_cache_end, 0x10800);
  CHECK(p.image_caching == CacheMode::Full);
  CHECK_EQ(p.image_cache_start, 0x10800);
  CHECK_EQ(p.image_cache_end, 0x10800 + 25600);
  // Partial: the kernels alone fill the SRAM: kernel end = SRAM, no image.
  CHECK(plan_sram(sram_input(7, 0x20000, 0x30000, 8, 8, 2, 1, 64, 300), &p) == SramError::None);
  CHECK(p.kernel_caching == CacheMode::Partial);
  CHECK_EQ(p.kernel_cache_end, 0x20000);
  CHECK(p.image_caching == CacheMode::None);
  CHECK_EQ(p.kernel_pattern_msb, 0x3E);
  CHECK_EQ(p.kernel_pattern_low, 0xFFFFAAAAu);
  CHECK_EQ(p.kernel_pattern_high, 0x7FFFFFFFu);
  // Partial with room for the image at the top: kernel end = SRAM - image.
  CHECK(plan_sram(sram_input(7, 0x20000, 0x1F000, 8, 8, 2, 1, 64, 1024), &p) == SramError::None);
  CHECK(p.kernel_caching == CacheMode::Partial);
  CHECK_EQ(p.kernel_cache_end, 0x1F000);
  CHECK(p.image_caching == CacheMode::Full);
  CHECK_EQ(p.image_cache_start, 0x1F000);
  CHECK_EQ(p.image_cache_end, 0x20000);
  CHECK_EQ(p.kernel_pattern_msb, 0x13);
  CHECK_EQ(p.kernel_pattern_low, 0x00080000u);
  CHECK_EQ(p.kernel_pattern_high, 0);
  // Partial, image larger than the SRAM: no image, the kernel end stays 0.
  const uint32_t rows[][4] = {{512, 0x3D, 0x00000000, 0x2AAAAAA0}, {160, 0x06, 0x7E, 0}, {159, 0x3F, 0xFFFFFFFE, 0xFFFFFFFF},
                              {1, 0x3F, 0xFFFFFFFE, 0xFFFFFFFF}, {1023, 0x3D, 0, 0x2AAAAAA0}, {255, 0x06, 0x7E, 0}};
  for (const auto& row : rows) {
    CHECK(plan_sram(sram_input(7, 0x20000, 0x100, 64, 64, 2, 15, 64, row[0]), &p) == SramError::None);
    CHECK(p.kernel_caching == CacheMode::Partial);
    CHECK_EQ(p.kernel_cache_end, 0);
    CHECK(p.image_caching == CacheMode::None);
    CHECK_EQ(p.image_cache_end, 0x800);
    CHECK_EQ(p.kernel_pattern_msb, row[1]);
    CHECK_EQ(p.kernel_pattern_low, row[2]);
    CHECK_EQ(p.kernel_pattern_high, row[3]);
  }
  // v8 never uses a partial kernel cache: both modes off, the rest as computed.
  CHECK(plan_sram(sram_input(8, 0x20000, 0x1F000, 8, 8, 2, 1, 64, 1024), &p) == SramError::None);
  CHECK(p.kernel_caching == CacheMode::None);
  CHECK(p.image_caching == CacheMode::None);
  CHECK_EQ(p.kernel_cache_end, 0x1F000);
  CHECK_EQ(p.kernel_pattern_msb, 0x13);
  // The descriptor receives every field.
  VivVipNnDescriptor d;
  apply_sram_plan(p, &d);
  CHECK_EQ(d.kernel_cache_start, 0x800);
  CHECK_EQ(d.kernel_cache_end, 0x1F000);
  CHECK_EQ(d.image_cache_start, 0x1F000);
  CHECK_EQ(d.kernel_pattern_low, 0x00080000u);
  CHECK(d.kernel_caching == CacheMode::None);
  VivVipTiling t;
  t.tile_x = 2;
  t.tile_y = 1;
  t.kernels_per_core = 1;
  apply_tiling(t, &d);
  CHECK_EQ(d.tile_x, 2);
  CHECK_EQ(d.kernels_per_core, 1);
  // Refusals: C1's stored 512 bytes and exactly the reserved 0x800.
  CHECK(plan_sram(sram_input(7, 0x200, 0x100, 8, 8, 1, 1, 1, 1), &p) == SramError::SramTooSmall);
  CHECK(plan_sram(sram_input(7, 0x800, 0x100, 8, 8, 1, 1, 1, 1), &p) == SramError::SramTooSmall);
  CHECK(plan_sram(sram_input(6, 0x20000, 0x100, 8, 8, 1, 1, 1, 1), &p) == SramError::BadInput);
  CHECK(plan_sram(sram_input(7, 0x20000, 0x100, 0, 8, 1, 1, 1, 1), &p) == SramError::BadInput);
  CHECK(plan_sram(sram_input(8, 0x20000, 0x100, 127, 127, 1, 15, 0xFFFFF, 1), &p) == SramError::TooLarge);
  CHECK(strcmp(sram_error_name(SramError::SramTooSmall), "?") != 0);
}

}  // namespace

int main() {
  test_interleave();
  test_tiling_cases();
  test_tiling_refusals();
  test_sram();
  if (g_failed) {
    printf("VivVipTilingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivVipTilingTest: all passed\n");
  return 0;
}
