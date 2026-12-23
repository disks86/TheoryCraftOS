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

// Adreno A6xx surface layouts and the TILE6_3 address swizzle (AdrenoA6xxLayout; docs/Hardware/Qualcomm/AdrenoA6xx.md 9.4). Every expected
// offset, pitch and size below was worked out by hand from the rules of 9.4 (the arithmetic is in the comments): linear and imposed pitches,
// the tiled exceptions for 1-byte and R8G8 formats, the linear fallback and "tile all", array layers, 3D slice shrinking and its stop, UBWC
// metadata with and without mip levels, the UBWC eligibility rules per part, planar NV12, and every refusal. The swizzle is checked on hand
// values for both channel modes and the bank swizzle, then for being a bijection onto the macrotile rows for every cpp and configuration, and
// with a linear -> tiled -> linear round trip.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxUbwc.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

LayoutDevice device_of(uint16_t revn, uint32_t ubwc = kUbwc40) { return layout_device(*user_device(revn, 0)->properties, ubwc); }

LayoutRequest request(ApiFormat format, uint32_t w, uint32_t h, uint32_t levels = 1, bool tiled = false, bool ubwc = false) {
  LayoutRequest r;
  r.format = format;
  r.width = w;
  r.height = h;
  r.levels = levels;
  r.tiled = tiled;
  r.ubwc = ubwc;
  return r;
}

SurfaceLayout lay(const LayoutDevice& d, const LayoutRequest& r) {
  SurfaceLayout l;
  const LayoutError e = layout_surface(d, r, &l);
  if (e != LayoutError::None) printf("  layout error %u\n", static_cast<unsigned>(e));
  return l;
}

bool level_is(const SurfaceLayout& l, uint32_t level, uint64_t offset, uint32_t pitch, uint32_t rows, uint64_t slice, uint8_t tile) {
  const LevelLayout& v = l.level[level];
  const bool ok = v.offset == offset && v.pitch == pitch && v.rows == rows && v.slice_size == slice && v.tile_mode == tile;
  if (!ok) {
    printf("  level %u: offset %llu pitch %u rows %u slice %llu tile %u\n", level, static_cast<unsigned long long>(v.offset), v.pitch, v.rows,
           static_cast<unsigned long long>(v.slice_size), v.tile_mode);
  }
  return ok;
}

void test_linear() {
  const LayoutDevice d = device_of(630);
  // RGBA8 100 x 50: cpp 4, cpp_shift 2, pitchalign 2 -> 256-byte pitch unit; 400 -> 512. Rows 50, the last level aligned to 4: 52.
  const SurfaceLayout l = lay(d, request(ApiFormat::R8G8B8A8_UNORM, 100, 50));
  CHECK(!l.tiled && !l.ubwc && l.cpp == 4 && l.cpp_shift == 2 && l.pitchalign == 2 && l.base_align == 64 && l.pitch0 == 512);
  CHECK(level_is(l, 0, 0, 512, 52, 512 * 52, kTile6Linear));
  CHECK(l.layer_size == 28672 && l.size == 28672);   // 26624 aligned to 4096
  // RGB8 (cpp 3): cpp_shift 2 (next power of two 4), linear only even when tiling is asked for.
  const SurfaceLayout rgb = lay(d, request(ApiFormat::R8G8B8_UNORM, 100, 4, 1, true));
  CHECK(!rgb.tiled && rgb.cpp == 3 && rgb.cpp_shift == 2 && rgb.pitch0 == 512);   // 300 -> 512
  // Imposed pitches: cpp 4 -> pitchalign 0 (64-byte unit); cpp 8 -> cpp_shift 3 - 2 = 1 (128-byte unit).
  LayoutRequest r = request(ApiFormat::R8G8B8A8_UNORM, 100, 8);
  r.imposed_pitch = 448;
  SurfaceLayout imposed;
  CHECK(layout_surface(d, r, &imposed) == LayoutError::None && imposed.pitch0 == 448 && imposed.pitchalign == 0);
  r.imposed_pitch = 420;
  CHECK(layout_surface(d, r, &imposed) == LayoutError::BadPitch);
  r.imposed_pitch = 384;   // below 400
  CHECK(layout_surface(d, r, &imposed) == LayoutError::BadPitch);
  r = request(ApiFormat::R16G16B16A16_FLOAT, 100, 8);
  r.imposed_pitch = 896;
  CHECK(layout_surface(d, r, &imposed) == LayoutError::None && imposed.pitchalign == 1 && imposed.pitch0 == 896);
  r.imposed_pitch = 832;   // 6.5 x 128
  CHECK(layout_surface(d, r, &imposed) == LayoutError::BadPitch);
}

void test_tiled_mips() {
  const LayoutDevice d = device_of(630);
  // RGBA8 256 x 256, 9 levels, TILE6_3: pitch unit 256, height alignment 16.
  const SurfaceLayout l = lay(d, request(ApiFormat::R8G8B8A8_UNORM, 256, 256, 9, true));
  CHECK(l.tiled && !l.tile_all && l.base_align == 4096 && l.pitchalign == 2 && l.pitch0 == 1024);
  CHECK(level_is(l, 0, 0, 1024, 256, 262144, kTile6_3));
  CHECK(level_is(l, 1, 262144, 512, 128, 65536, kTile6_3));
  CHECK(level_is(l, 2, 327680, 256, 64, 16384, kTile6_3));
  CHECK(level_is(l, 3, 344064, 256, 32, 8192, kTile6_3));     // minify(1024, 3) = 128 -> 256
  CHECK(level_is(l, 4, 352256, 256, 16, 4096, kTile6_3));     // 16 wide: still tiled
  CHECK(level_is(l, 5, 356352, 256, 8, 2048, kTile6Linear));  // 8 wide: linear fallback, no 16-row alignment
  CHECK(level_is(l, 6, 358400, 256, 4, 1024, kTile6Linear));
  CHECK(level_is(l, 7, 359424, 256, 2, 512, kTile6Linear));
  CHECK(level_is(l, 8, 359936, 256, 4, 1024, kTile6Linear));  // last level: 1 row aligned to 4
  CHECK(l.layer_size == 364544 && l.size == 364544);          // 360960 aligned to 4096
  // R8 40 x 40: pitchalign 1 (128-byte unit), height alignment 32.
  const SurfaceLayout r8 = lay(d, request(ApiFormat::R8_UNORM, 40, 40, 1, true));
  CHECK(r8.tiled && r8.pitchalign == 1 && level_is(r8, 0, 0, 128, 64, 8192, kTile6_3));
  // R8G8 (two 8-bit channels): the same exceptions; R16 (cpp 2, one channel): pitchalign 2, height 16.
  const SurfaceLayout rg8 = lay(d, request(ApiFormat::R8G8_UNORM, 40, 40, 1, true));
  CHECK(rg8.two_channel_8 && rg8.pitchalign == 1 && level_is(rg8, 0, 0, 128, 64, 8192, kTile6_3));
  const SurfaceLayout r16 = lay(d, request(ApiFormat::R16_UNORM, 40, 40, 1, true));
  CHECK(!r16.two_channel_8 && r16.pitchalign == 2 && level_is(r16, 0, 0, 256, 48, 12288, kTile6_3));
  // RGBA32F (cpp 16): pitchalign 4 (1024-byte unit).
  const SurfaceLayout f32 = lay(d, request(ApiFormat::R32G32B32A32_FLOAT, 20, 20, 1, true));
  CHECK(f32.pitchalign == 4 && level_is(f32, 0, 0, 1024, 32, 32768, kTile6_3));
  // A level 0 narrower than 16 texels: linear throughout; depth/stencil stays tiled with tile_all.
  const SurfaceLayout narrow = lay(d, request(ApiFormat::R8G8B8A8_UNORM, 8, 64, 1, true, true));
  CHECK(!narrow.tiled && !narrow.ubwc && narrow.base_align == 64 && narrow.level[0].tile_mode == kTile6Linear);
  const SurfaceLayout ds = lay(d, request(ApiFormat::Z24_UNORM_S8_UINT, 8, 8, 4, true));
  CHECK(ds.tiled && ds.tile_all && ds.depth_stencil && ds.level[3].tile_mode == kTile6_3);
  // Compressed: blocks of 4 x 4, cpp 8 (DXT1) -> pitchalign 3; 64 x 64 -> 16 blocks wide, 128 bytes -> 512.
  const SurfaceLayout dxt = lay(d, request(ApiFormat::DXT1_RGB, 64, 64, 1, true));
  CHECK(dxt.tiled && dxt.cpp == 8 && dxt.block_w == 4 && level_is(dxt, 0, 0, 512, 16, 8192, kTile6_3));
}

void test_layers_and_3d() {
  const LayoutDevice d = device_of(630);
  // RGBA8 32 x 32, 2 levels, 3 layers: level 0 256 x 32 = 8192, level 1 256 x 16 = 4096; layer 12288.
  LayoutRequest r = request(ApiFormat::R8G8B8A8_UNORM, 32, 32, 2, true);
  r.layers = 3;
  const SurfaceLayout l = lay(d, r);
  CHECK(level_is(l, 0, 0, 256, 32, 8192, kTile6_3) && level_is(l, 1, 8192, 256, 16, 4096, kTile6_3));
  CHECK(l.layer_size == 12288 && l.size == 36864);
  uint64_t offset = 0;
  CHECK(slice_offset(l, 1, 2, 0, &offset) && offset == 8192 + 2 * 12288);
  CHECK(!slice_offset(l, 2, 0, 0, &offset) && !slice_offset(l, 0, 3, 0, &offset) && !slice_offset(l, 0, 0, 1, &offset));

  // 3D RGBA8 1024 x 1024 x 4, 11 levels: the slice size quarters while the pitch halves (4 MiB, 1 MiB, 256 KiB, 64 KiB, 16 KiB); at level 5 the
  // pitch stops halving (minify(4096, 5) = 128 -> 256, as level 4) and the size freezes at 256 x 32 = 8192.
  r = request(ApiFormat::R8G8B8A8_UNORM, 1024, 1024, 11, true);
  r.is_3d = true;
  r.depth = 4;
  const SurfaceLayout v = lay(d, r);
  CHECK(v.is_3d && v.level[0].slice_size == 4194304 && v.level[1].slice_size == 1048576 && v.level[2].slice_size == 262144);
  CHECK(v.level[3].slice_size == 65536 && v.level[4].slice_size == 16384 && v.level[5].slice_size == 8192 && v.level[10].slice_size == 8192);
  CHECK(v.min_layer_size == 8192 && v.layer_size == 4194304);
  // Offsets: level 0 has 4 slices, level 1 2, then 1 each.
  CHECK(v.level[1].offset == 4 * 4194304ull && v.level[2].offset == v.level[1].offset + 2 * 1048576ull);
  CHECK(v.level[3].offset == v.level[2].offset + 262144 && v.level[2].depth == 1 && v.level[1].depth == 2);
  CHECK(v.size == v.level[10].offset + 8192);
  CHECK(slice_offset(v, 1, 0, 1, &offset) && offset == v.level[1].offset + 1048576 && !slice_offset(v, 1, 0, 2, &offset));
  // 64 x 64 x 8: at level 1 the pitch does not halve (128 -> 256 = level 0's 256): frozen at once, 256 x 32 = 8192.
  r = request(ApiFormat::R8G8B8A8_UNORM, 64, 64, 7, true);
  r.is_3d = true;
  r.depth = 8;
  const SurfaceLayout s = lay(d, r);
  CHECK(s.level[0].slice_size == 16384 && s.level[1].slice_size == 8192 && s.level[6].slice_size == 8192 && s.min_layer_size == 8192);
  CHECK(s.level[1].offset == 8 * 16384 && s.level[2].offset == s.level[1].offset + 4 * 8192 && s.level[3].offset == s.level[2].offset + 2 * 8192);
  CHECK(s.size == s.level[6].offset + 8192);
}

void test_ubwc() {
  const LayoutDevice gen1 = device_of(630), gen3 = device_of(650), gen4 = device_of(660), a610 = device_of(610), none = device_of(630, kUbwcNone);
  // RGBA8 64 x 64, 2 levels (UBWC block 16 x 4). With mip levels the metadata uses the power-of-two size and height alignment 64:
  // meta pitch align(4, 64) = 64, rows align(16, 64) = 64 -> 4096 per level; level 1: pitch 64, rows align(32, 64) = 64 -> 4096.
  const SurfaceLayout l = lay(gen3, request(ApiFormat::R8G8B8A8_UNORM, 64, 64, 2, true, true));
  CHECK(l.ubwc && l.tile_all && l.ubwc_block_w == 16 && l.ubwc_block_h == 4 && l.ubwc_layer_size == 8192);
  CHECK(l.level[0].ubwc_offset == 0 && l.level[0].ubwc_pitch == 64 && l.level[0].ubwc_rows == 64 && l.level[0].ubwc_slice_size == 4096);
  CHECK(l.level[1].ubwc_offset == 4096 && l.level[1].ubwc_pitch == 64 && l.level[1].ubwc_rows == 64);
  // Pixels behind the metadata: level 0 256 x 64 = 16384, level 1 256 x 32 = 8192.
  CHECK(level_is(l, 0, 8192, 256, 64, 16384, kTile6_3) && level_is(l, 1, 8192 + 16384, 256, 32, 8192, kTile6_3));
  CHECK(l.layer_size == 24576 && l.size == 32768);
  uint64_t meta = 0;
  CHECK(ubwc_slice_offset(l, 1, 0, &meta) && meta == 4096);
  // One level: meta from the real size with height alignment 16: 100 x 30 -> pitch align(7, 64) = 64, rows align(8, 16) = 16 -> 1024 -> 4096.
  const SurfaceLayout one = lay(gen3, request(ApiFormat::R8G8B8A8_UNORM, 100, 30, 1, true, true));
  CHECK(one.ubwc && one.level[0].ubwc_pitch == 64 && one.level[0].ubwc_rows == 16 && one.ubwc_layer_size == 4096);
  // Linear-mipmap fallback (GEN4): not tile_all, the 8-wide level is linear and has no metadata.
  const SurfaceLayout g4 = lay(gen4, request(ApiFormat::R8G8B8A8_UNORM, 64, 64, 4, true, true));
  CHECK(g4.ubwc && !g4.tile_all && g4.level[2].tile_mode == kTile6_3 && g4.level[3].tile_mode == kTile6Linear);
  CHECK(g4.level[3].ubwc_slice_size == 0 && g4.level[2].ubwc_slice_size != 0 && !ubwc_slice_offset(g4, 3, 0, &meta));
  const SurfaceLayout g3 = lay(gen3, request(ApiFormat::R8G8B8A8_UNORM, 64, 64, 4, true, true));
  CHECK(g3.tile_all && g3.level[3].tile_mode == kTile6_3 && g3.level[3].ubwc_slice_size == 4096);
  // Eligibility.
  CHECK(!lay(none, request(ApiFormat::R8G8B8A8_UNORM, 64, 64, 1, true, true)).ubwc);         // the SoC has no UBWC
  CHECK(!lay(gen3, request(ApiFormat::R8G8B8A8_UNORM, 64, 64, 1, false, true)).ubwc);        // not tiled
  CHECK(!lay(gen3, request(ApiFormat::R8_UNORM, 64, 64, 1, true, true)).ubwc);               // no 8bpp UBWC on GEN3
  CHECK(lay(gen1, request(ApiFormat::R8_UNORM, 64, 64, 1, true, true)).ubwc);                // A630: a6xx_base has_8bpp_ubwc
  const SurfaceLayout r8 = lay(a610, request(ApiFormat::R8_UNORM, 64, 64, 1, true, true));
  CHECK(r8.ubwc && r8.ubwc_block_w == 16 && r8.ubwc_block_h == 4);
  const SurfaceLayout rg8 = lay(gen3, request(ApiFormat::R8G8_UNORM, 64, 64, 1, true, true));
  CHECK(rg8.ubwc && rg8.ubwc_block_w == 16 && rg8.ubwc_block_h == 8);
  CHECK(!lay(gen3, request(ApiFormat::DXT5_RGBA, 64, 64, 1, true, true)).ubwc);              // compressed
  const SurfaceLayout f32 = lay(gen3, request(ApiFormat::R32G32B32A32_FLOAT, 64, 64, 1, true, true));
  CHECK(f32.ubwc && f32.ubwc_block_w == 4 && f32.ubwc_block_h == 4);                       // cpp 16: 4 x 4
  LayoutRequest msaa = request(ApiFormat::R16_UNORM, 64, 64, 1, true, true);
  msaa.samples = 4;
  const SurfaceLayout m = lay(gen3, msaa);
  CHECK(m.ubwc && m.cpp == 8 && m.ubwc_block_w == 4 && m.ubwc_block_h == 4);
  msaa.format = ApiFormat::R16G16B16A16_FLOAT;   // 8 bytes x 4 = 32: 4 x 2
  const SurfaceLayout m32 = lay(gen3, msaa);
  CHECK(m32.ubwc && m32.cpp == 32 && m32.ubwc_block_w == 4 && m32.ubwc_block_h == 2);
  msaa.format = ApiFormat::R32G32B32A32_FLOAT;   // 64 bytes: tiled, no UBWC
  const SurfaceLayout m64 = lay(gen3, msaa);
  CHECK(m64.tiled && !m64.ubwc);
  LayoutRequest three_d = request(ApiFormat::R8G8B8A8_UNORM, 64, 64, 2, true, true);
  three_d.is_3d = true;
  three_d.depth = 4;
  CHECK(!lay(gen3, three_d).ubwc);   // 3D with mip levels
  three_d.levels = 1;
  const SurfaceLayout v = lay(gen3, three_d);
  CHECK(v.ubwc && v.size == v.ubwc_layer_size * 4 + 4 * v.level[0].slice_size && v.level[0].offset == v.ubwc_layer_size * 4);
  // Depth/stencil may be compressed.
  CHECK(lay(gen3, request(ApiFormat::Z24_UNORM_S8_UINT, 64, 64, 1, true, true)).ubwc);
}

void test_planar() {
  const LayoutDevice gen4 = device_of(660);
  // NV12 64 x 32, tiled with UBWC: Y plane cpp 1 (32 x 8 compression blocks), UV plane 32 x 16 at cpp 2 (R8G8 class, 16 x 8).
  PlanarLayout p;
  CHECK(layout_planar(gen4, request(ApiFormat::NV12, 64, 32, 1, true, true), &p) == LayoutError::None);
  CHECK(p.planes == 2 && p.plane[0].cpp == 1 && p.plane[1].cpp == 2 && p.plane[1].width0 == 32 && p.plane[1].height0 == 16);
  CHECK(p.plane[0].ubwc && p.plane[0].ubwc_block_w == 32 && p.plane[0].ubwc_block_h == 8);
  CHECK(p.plane[1].ubwc && p.plane[1].two_channel_8 && p.plane[1].ubwc_block_w == 16 && p.plane[1].ubwc_block_h == 8);
  // Y: metadata 4096, pixels pitch 128 x 32 rows = 4096 -> 8192; UV: metadata 4096, pixels pitch 128 x 32 rows (two-channel: 32) = 4096.
  CHECK(p.plane[0].size == 8192 && p.plane_offset[1] == 8192 && p.plane[1].size == 8192 && p.size == 16384);
  // Three planes, linear: 1-byte planes, 64-byte base alignment.
  PlanarLayout p3;
  CHECK(layout_planar(gen4, request(ApiFormat::G8_B8_R8_420_UNORM, 30, 10), &p3) == LayoutError::None);
  CHECK(p3.planes == 3 && p3.plane[1].width0 == 15 && p3.plane[2].height0 == 5 && !p3.plane[0].ubwc);
  CHECK(p3.plane_offset[1] == p3.plane[0].size && p3.plane_offset[2] == p3.plane_offset[1] + p3.plane[1].size);
  // P010-class planes get no UBWC.
  PlanarLayout p10;
  CHECK(layout_planar(gen4, request(ApiFormat::X6R10_X6G10X6B10_420_UNORM, 64, 32, 1, true, true), &p10) == LayoutError::None);
  CHECK(!p10.plane[0].ubwc && !p10.plane[1].ubwc && p10.plane[1].cpp == 4);
  // A plane the format lacks.
  LayoutRequest r = request(ApiFormat::R8G8B8A8_UNORM, 16, 16);
  r.plane = 1;
  SurfaceLayout l;
  CHECK(layout_surface(gen4, r, &l) == LayoutError::BadRequest);
}

void test_refusals() {
  const LayoutDevice d = device_of(630);
  SurfaceLayout l;
  l.size = 12345;
  LayoutRequest r = request(ApiFormat::R8G8B8A8_UNORM, 0, 16);
  CHECK(layout_surface(d, r, &l) == LayoutError::BadRequest && l.size == 12345);   // untouched on failure
  r = request(ApiFormat::R8G8B8A8_UNORM, 16, 16, 6);                                // 16 x 16 has 5 levels
  CHECK(layout_surface(d, r, &l) == LayoutError::BadRequest);
  r = request(ApiFormat::R8G8B8A8_UNORM, 16, 16);
  r.samples = 3;
  CHECK(layout_surface(d, r, &l) == LayoutError::BadRequest);
  r = request(ApiFormat::R8G8B8A8_UNORM, 16, 16);
  r.is_3d = true;
  r.layers = 2;
  CHECK(layout_surface(d, r, &l) == LayoutError::BadRequest);
  r = request(ApiFormat::R8G8B8A8_UNORM, 16, 16);
  r.depth = 2;   // depth without 3D
  CHECK(layout_surface(d, r, &l) == LayoutError::BadRequest);
  CHECK(layout_surface(d, request(ApiFormat::R8G8B8A8_UNORM, 16385, 16), &l) == LayoutError::BadRequest);
  CHECK(layout_surface(d, request(static_cast<ApiFormat>(static_cast<uint16_t>(ApiFormat::Count)), 16, 16), &l) == LayoutError::BadRequest);
  CHECK(layout_surface(d, request(ApiFormat::Z16_UNORM, 16, 16), &l) == LayoutError::Unsupported);   // linear depth
  r = request(ApiFormat::R8G8B8A8_UNORM, 16, 16, 1, true);
  r.imposed_pitch = 256;
  CHECK(layout_surface(d, r, &l) == LayoutError::Unsupported);
  r = request(ApiFormat::DXT1_RGB, 16, 16);
  r.samples = 2;
  CHECK(layout_surface(d, r, &l) == LayoutError::Unsupported);
  r = request(ApiFormat::R32G32B32A32_FLOAT, 16384, 16384, 1, true);
  r.layers = 2048;   // 4 GiB a layer x 2048 = 2^43
  CHECK(layout_surface(d, r, &l) == LayoutError::TooLarge);
  r = request(ApiFormat::R32G32B32A32_FLOAT, 16384, 16384, 1, true);
  r.samples = 8;     // cpp 128: linear, pitch 2 MiB fits; 16384 rows x 2 MiB = 32 GiB fits
  CHECK(layout_surface(d, r, &l) == LayoutError::None && !l.tiled);
}

// ---- swizzle ----

TilingConfig config(uint8_t hbb, uint8_t levels, uint8_t macrotile) {
  TilingConfig c;
  c.highest_bank_bit = hbb;
  c.swizzle_levels = levels;
  c.macrotile_mode = macrotile;
  return c;
}

void test_swizzle_values() {
  TileAddressing a;
  // cpp 4: 16 x 4 blocks; pitch 1024 -> macrotile stride 1024 / (4 x 16 x 4) = 4.
  CHECK(tile_addressing(4, false, 1024, config(13, kSwizzleLevel2 | kSwizzleLevel3, 0), &a));
  CHECK(a.block_w == 16 && a.block_h == 4 && a.macrotile_stride == 4 && a.bank_shift == 10);
  // Bank mask: level 2 (stride multiple of 2^(13 - 12) = 2) bit 0, level 3 (2^2 = 4) bit 1 -> 3, shifted by 2.
  CHECK(a.bank_mask == 0xc);
  // Inside the block: bit 0 = x0, 1 = y0, 2 = x1, 3 = y1, 4 = x2, 5 = x3 (times cpp 4).
  CHECK(tiled_offset(a, 0, 0) == 0 && tiled_offset(a, 1, 0) == 4 && tiled_offset(a, 0, 1) == 8 && tiled_offset(a, 2, 0) == 16);
  CHECK(tiled_offset(a, 0, 2) == 32 && tiled_offset(a, 4, 0) == 64 && tiled_offset(a, 8, 0) == 128 && tiled_offset(a, 15, 3) == 255 - 3);
  // Blocks: bx 1 -> 0b111 -> 0x700; bx 2 -> 0 ^ 0b010 ^ 1 << 3 = 10 -> 0xa00; bx 4 -> 2 << 3 = 16 -> 0x1000 (4-channel).
  CHECK(tiled_offset(a, 16, 0) == 0x700 && tiled_offset(a, 32, 0) == 0xa00 && tiled_offset(a, 64, 0) == 0x1000);
  // by 1 -> 0b110, by 2 -> 0b011, by 3 -> 0b101.
  CHECK(tiled_offset(a, 0, 4) == 0x600 && tiled_offset(a, 0, 8) == 0x300 && tiled_offset(a, 0, 12) == 0x500);
  // by 4: macrotile row 1 (4 x 4096) and the bank bit (4 & 0xc) << 10 = 4096.
  CHECK(tiled_offset(a, 0, 16) == 16384 + 4096);
  // 8-channel: bx & 0b110, and by & 0b100 into the slot.
  TileAddressing e;
  CHECK(tile_addressing(4, false, 1024, config(13, kSwizzleLevel2 | kSwizzleLevel3, 1), &e) && e.eight_channel);
  CHECK(tiled_offset(e, 32, 0) == 0xa00 && tiled_offset(e, 64, 0) == 0x1400 && tiled_offset(e, 0, 16) == 16384 + 4096 + 0x400);
  // cpp 16 ignores the channel bits.
  TileAddressing w;
  CHECK(tile_addressing(16, false, 1024, config(16, 0, 1), &w) && w.block_w == 4 && w.macrotile_stride == 4 && w.bank_mask == 0);
  CHECK(tiled_offset(w, 8, 0) == 0x800 && tiled_offset(w, 0, 16) == 16384);
  // Pixel order of a 32 x 8 block (cpp 1): bits x0 y0 x1 y1 x2 x3 x4 y2.
  TileAddressing b;
  CHECK(tile_addressing(1, false, 128, config(13, 0, 0), &b) && b.block_w == 32 && b.block_h == 8);
  CHECK(tiled_offset(b, 16, 0) == 64 && tiled_offset(b, 0, 4) == 128 && tiled_offset(b, 31, 7) == 255);
  // R8G8: 16 x 8 blocks (bits x0 y0 x1 y1 x2 x3 y2), cpp 2.
  TileAddressing g;
  CHECK(tile_addressing(2, true, 128, config(13, 0, 0), &g) && g.block_w == 16 && g.block_h == 8);
  CHECK(tiled_offset(g, 0, 4) == 64 * 2 && tiled_offset(g, 15, 7) == 127 * 2);
  // Level 1 swizzle with o = 1 (1-byte): level 1 needs stride multiple of 2^(13 - 10 + 1) = 16.
  TileAddressing one;
  CHECK(tile_addressing(1, false, 128 * 16, config(13, kSwizzleLevel1 | kSwizzleLevel2 | kSwizzleLevel3, 0), &one));
  CHECK(one.macrotile_stride == 16 && one.bank_mask == (7u << 2));
  CHECK(tile_addressing(1, false, 128 * 8, config(13, kSwizzleLevel1 | kSwizzleLevel2 | kSwizzleLevel3, 0), &one) && one.bank_mask == (3u << 2));
  // Refusals.
  CHECK(!tile_addressing(3, false, 1024, config(13, 0, 0), &a) && !tile_addressing(128, false, 1 << 20, config(13, 0, 0), &a));
  CHECK(!tile_addressing(4, false, 1000, config(13, 0, 0), &a) && !tile_addressing(4, false, 0, config(13, 0, 0), &a));
  CHECK(!tile_addressing(4, false, 1024, config(12, 0, 0), &a) && !tile_addressing(4, false, 1024, config(21, 0, 0), &a));
  CHECK(!tile_addressing(4, true, 1024, config(13, 0, 0), &a));   // two-channel 8-bit is cpp 2 only
}

void test_swizzle_bijection() {
  const uint32_t cpps[] = {1, 2, 4, 8, 16, 32, 64};
  uint32_t cases = 0;
  for (const uint32_t cpp : cpps) {
    for (int two = 0; two < 2; ++two) {
      if (two && cpp != 2) continue;
      for (uint8_t hbb = 13; hbb <= 17; hbb += 2) {
        for (uint8_t levels = 0; levels < 8; levels += 3) {
          for (uint8_t mode = 0; mode < 2; ++mode) {
            for (const uint32_t strides : {1u, 2u, 8u, 32u, 48u}) {
              TileAddressing a;
              uint32_t bw = 0;
              {
                TileAddressing probe;
                if (!tile_addressing(cpp, two != 0, 1u << 20, config(hbb, levels, mode), &probe)) continue;
                bw = probe.block_w;
              }
              const uint32_t pitch = strides * 4 * bw * cpp;
              if (!tile_addressing(cpp, two != 0, pitch, config(hbb, levels, mode), &a)) {
                CHECK(false);
                continue;
              }
              const uint32_t width = pitch / cpp, height = a.block_h * 4 * 3;   // three macrotile rows
              const uint64_t bytes = uint64_t{3} * a.macrotile_stride * 4096;
              std::vector<uint8_t> seen(bytes / cpp, 0);
              bool ok = true;
              for (uint32_t y = 0; y < height && ok; ++y) {
                for (uint32_t x = 0; x < width; ++x) {
                  const uint64_t off = tiled_offset(a, x, y);
                  if (off % cpp != 0 || off >= bytes || seen[off / cpp]) {
                    ok = false;
                    break;
                  }
                  seen[off / cpp] = 1;
                }
              }
              CHECK(ok);
              ++cases;
            }
          }
        }
      }
    }
  }
  CHECK(cases > 300);
}

void test_copy() {
  TileAddressing a;
  CHECK(tile_addressing(4, false, 512, config(14, kSwizzleLevel2 | kSwizzleLevel3, 1), &a));
  const uint32_t width = 100, height = 20, linear_pitch = 400;
  std::vector<uint8_t> linear(linear_pitch * height), back(linear_pitch * height, 0);
  for (size_t i = 0; i < linear.size(); ++i) linear[i] = static_cast<uint8_t>(i * 7 + 3);
  // 20 rows touch two macrotile rows of 2 x 4096 bytes each.
  std::vector<uint8_t> tiled(2 * 2 * 4096, 0);
  ByteView t(tiled.data(), tiled.size());
  CHECK(copy_to_tiled(a, t, ConstByteView(linear.data(), linear.size()), linear_pitch, width, height));
  CHECK(tiled[tiled_offset(a, 5, 3)] == linear[3 * linear_pitch + 5 * 4]);
  CHECK(copy_from_tiled(a, ByteView(back.data(), back.size()), linear_pitch, ConstByteView(tiled.data(), tiled.size()), width, height));
  CHECK(memcmp(back.data(), linear.data(), linear.size()) == 0);
  // Short views and bad rectangles are refused with nothing written.
  std::vector<uint8_t> small(4096 * 3, 0xee);
  CHECK(!copy_to_tiled(a, ByteView(small.data(), small.size()), ConstByteView(linear.data(), linear.size()), linear_pitch, width, height));
  CHECK(small[0] == 0xee && small[4095] == 0xee);
  CHECK(!copy_to_tiled(a, t, ConstByteView(linear.data(), linear.size() - 1), linear_pitch, width, height));
  CHECK(!copy_to_tiled(a, t, ConstByteView(linear.data(), linear.size()), 396, width, height));            // pitch below the row
  CHECK(!copy_to_tiled(a, t, ConstByteView(linear.data(), linear.size()), linear_pitch, 129, 1));            // wider than the level
  CHECK(!copy_from_tiled(a, ByteView(back.data(), back.size() - 1), linear_pitch, ConstByteView(tiled.data(), tiled.size()), width, height));
  // A layout's level.
  const SurfaceLayout l = lay(device_of(630), request(ApiFormat::R8G8B8A8_UNORM, 128, 64, 5, true));
  TileAddressing la;
  CHECK(level_tile_addressing(l, 0, config(15, 6, 0), &la) && la.pitch == 512 && la.macrotile_stride == 2);
  CHECK(level_tile_addressing(l, 3, config(15, 6, 0), &la));                                  // 16 wide: tiled
  CHECK(!level_tile_addressing(l, 4, config(15, 6, 0), &la) && !level_tile_addressing(l, 5, config(15, 6, 0), &la));   // linear; none
}

}  // namespace

int main() {
  test_linear();
  test_tiled_mips();
  test_layers_and_3d();
  test_ubwc();
  test_planar();
  test_refusals();
  test_swizzle_values();
  test_swizzle_bijection();
  test_copy();
  if (g_failed) {
    printf("AdrenoA6xxLayoutTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxLayoutTest: all passed\n");
  return 0;
}
