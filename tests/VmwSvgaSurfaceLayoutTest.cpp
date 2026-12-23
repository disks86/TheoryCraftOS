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

// The surface backing layout (Svga.md 9.5) worked by hand for plain, block-compressed, planar, cube, array, multisampled and stream-output surfaces,
// and the refusals (unknown formats, impossible mip counts, sizes that overflow).
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaSurfaceLayout.hpp"

using namespace hardware::vmw_svga;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t bc1_format() {
  for (uint32_t f = 0; f < def::kFormatCount; ++f)
    if (def::kFormats[f].block_width == 4 && def::kFormats[f].block_height == 4 && def::kFormats[f].bytes_per_block == 8) return f;
  return 0;
}

void test_plain() {
  SurfaceDescription s;
  s.format = 2;   // A8R8G8B8
  s.width = 100;
  s.height = 50;
  s.mip_levels = 3;
  SurfaceMipLayout m;
  CHECK(surface_mip(s, 0, m) == SurfaceStatus::Ok && m.row_pitch == 400 && m.image_bytes == 400 * 50);
  CHECK(surface_mip(s, 1, m) == SurfaceStatus::Ok && m.width == 50 && m.height == 25 && m.image_bytes == 200 * 25);
  CHECK(surface_mip(s, 2, m) == SurfaceStatus::Ok && m.width == 25 && m.height == 12 && m.image_bytes == 100 * 12);
  CHECK(surface_mip(s, 3, m) == SurfaceStatus::BadSize);
  uint64_t total = 0;
  CHECK(surface_backing_bytes(s, total) == SurfaceStatus::Ok && total == 20000 + 5000 + 1200);
  uint64_t offset = 0;
  CHECK(surface_image_offset(s, 0, 2, offset) == SurfaceStatus::Ok && offset == 25000);
  CHECK(surface_image_offset(s, 1, 0, offset) == SurfaceStatus::BadSize);
  // 1 x 1 with every mip of a 1024 x 1 surface: 11 mips allowed, 12 not.
  SurfaceDescription line;
  line.format = 2;
  line.width = 1024;
  line.height = 1;
  line.mip_levels = 11;
  CHECK(surface_backing_bytes(line, total) == SurfaceStatus::Ok && total == (2048 - 1) * 4);
  line.mip_levels = 12;
  CHECK(surface_backing_bytes(line, total) == SurfaceStatus::BadSize);
}

void test_compressed_and_planar() {
  const uint32_t bc1 = bc1_format();
  CHECK(bc1 != 0);
  SurfaceDescription s;
  s.format = bc1;
  s.width = 10;
  s.height = 6;
  SurfaceMipLayout m;
  CHECK(surface_mip(s, 0, m) == SurfaceStatus::Ok);
  CHECK(m.row_pitch == 3 * 8 && m.image_bytes == 3 * 8 * 2);   // 3 x 2 blocks of 8 bytes
  // NV12 64 x 32: 32 x 16 blocks of 6 bytes; pitch 32 * 2 = 64 (luma row).
  SurfaceDescription nv;
  nv.format = def::kNv12;
  nv.width = 64;
  nv.height = 32;
  CHECK(surface_mip(nv, 0, m) == SurfaceStatus::Ok);
  CHECK(m.row_pitch == 64);
  CHECK(m.image_bytes == 32 * 16 * 6);   // = 64 * 32 * 1.5
  // Odd planar size rounds up to whole blocks.
  nv.width = 3;
  nv.height = 3;
  CHECK(surface_mip(nv, 0, m) == SurfaceStatus::Ok && m.image_bytes == 2 * 2 * 6);
  SurfaceDescription yv = nv;
  yv.format = def::kYv12;
  CHECK(surface_mip(yv, 0, m) == SurfaceStatus::Ok && m.image_bytes == 24);
}

void test_layers() {
  SurfaceDescription cube;
  cube.format = 2;
  cube.width = cube.height = 16;
  cube.mip_levels = 2;
  cube.flags = def::kSurfaceCubemap;
  CHECK(surface_layers(cube) == 6);
  uint64_t total = 0, offset = 0;
  const uint64_t chain = 16 * 16 * 4 + 8 * 8 * 4;
  CHECK(surface_backing_bytes(cube, total) == SurfaceStatus::Ok && total == chain * 6);
  CHECK(surface_image_offset(cube, 3, 1, offset) == SurfaceStatus::Ok && offset == chain * 3 + 16 * 16 * 4);
  CHECK(surface_image_offset(cube, 6, 0, offset) == SurfaceStatus::BadSize);
  // A cube array passes arraySize = 6 * cubes; no extra factor.
  cube.array_size = 12;
  CHECK(surface_layers(cube) == 12);
  CHECK(surface_backing_bytes(cube, total) == SurfaceStatus::Ok && total == chain * 12);
  // Multisample only with the flag and a count above 1.
  SurfaceDescription ms;
  ms.format = 2;
  ms.width = ms.height = 8;
  ms.multisample_count = 4;
  CHECK(surface_backing_bytes(ms, total) == SurfaceStatus::Ok && total == 256);
  ms.flags = def::kSurfaceMultisample;
  CHECK(surface_backing_bytes(ms, total) == SurfaceStatus::Ok && total == 1024);
  ms.multisample_count = 1;
  CHECK(surface_backing_bytes(ms, total) == SurfaceStatus::Ok && total == 256);
  // Stream output: 16 more bytes.
  SurfaceDescription so;
  so.format = def::kBuffer;
  so.width = 1000;
  so.height = 1;
  so.flags = def::kSurfaceBindStreamOutput;
  uint64_t plain = 0;
  SurfaceDescription no_so = so;
  no_so.flags = 0;
  CHECK(surface_backing_bytes(no_so, plain) == SurfaceStatus::Ok);
  CHECK(surface_backing_bytes(so, total) == SurfaceStatus::Ok && total == plain + 16);
  // 3D volume mips shrink in depth too.
  SurfaceDescription vol;
  vol.format = 2;
  vol.width = vol.height = 4;
  vol.depth = 8;
  vol.mip_levels = 4;
  SurfaceMipLayout m;
  CHECK(surface_mip(vol, 3, m) == SurfaceStatus::Ok && m.width == 1 && m.height == 1 && m.depth == 1);
  CHECK(surface_mip(vol, 2, m) == SurfaceStatus::Ok && m.depth == 2 && m.image_bytes == 1 * 1 * 4 * 2);
}

void test_refusals() {
  SurfaceDescription s;
  s.format = def::kFormatInvalid;
  s.width = s.height = 1;
  uint64_t total = 0;
  SurfaceMipLayout m;
  CHECK(surface_backing_bytes(s, total) == SurfaceStatus::UnknownFormat);
  s.format = 0xFFFF;
  CHECK(surface_mip(s, 0, m) == SurfaceStatus::UnknownFormat);
  s.format = 2;
  s.width = 0;
  CHECK(surface_backing_bytes(s, total) == SurfaceStatus::BadSize);
  s.width = 1;
  s.mip_levels = 0;
  CHECK(surface_backing_bytes(s, total) == SurfaceStatus::BadSize);
  // Overflow: the largest dimensions with many layers and samples.
  SurfaceDescription huge;
  huge.format = 2;
  huge.width = huge.height = huge.depth = 0xFFFFFFFF;
  CHECK(surface_backing_bytes(huge, total) == SurfaceStatus::TooLarge);
  SurfaceDescription layers;
  layers.format = 2;
  layers.width = layers.height = 65536;
  layers.array_size = 0xFFFFFFFF;
  layers.flags = def::kSurfaceMultisample;
  layers.multisample_count = 0xFFFFFFFF;
  CHECK(surface_backing_bytes(layers, total) == SurfaceStatus::TooLarge);
  uint64_t offset = 0;
  CHECK(surface_image_offset(layers, 0xFFFFFFFE, 0, offset) == SurfaceStatus::TooLarge || offset != 0);
}

}  // namespace

int main() {
  test_plain();
  test_compressed_and_planar();
  test_layers();
  test_refusals();
  if (g_failed) {
    printf("VmwSvgaSurfaceLayoutTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VmwSvgaSurfaceLayoutTest: all passed\n");
  return 0;
}
