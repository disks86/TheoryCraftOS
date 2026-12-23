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

// Section 12: shared (scanout) images, raster or UIF level 0 with the Broadcom UIF modifier; values worked by hand from section 9.5.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dScanout.hpp"

using namespace hardware::vc6_v3d;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

int main() {
  CHECK(kModifierBroadcomUif == 0x0700000000000006ull);   // fourcc_mod_code(BROADCOM, 6)
  ImageLayout layout;
  SharedImage s;
  // 1920x1080 RGBA8: UIF blocks of 8x8 pixels, 240 x 135 blocks; 135 mod 32 = 7 (no pad), not a multiple of 32: UIF without XOR.
  CHECK(shared_image(1920, 1080, 4, true, 1, &layout, &s) == SharedError::None);
  CHECK(s.modifier == kModifierBroadcomUif && s.tiling == Tiling::UifNoXor && s.offset == 0 && s.stride == 7680 && s.padded_height_ub == 135);
  CHECK(s.width == 1920 && s.height == 1080 && s.cpp == 4 && s.bytes == 7680ull * 1080);
  // 256x256: 32 block rows, padded height a multiple of 32: UIF XOR.
  CHECK(shared_image(256, 256, 4, true, 1, &layout, &s) == SharedError::None && s.tiling == Tiling::UifXor && s.padded_height_ub == 32);
  // A small shared image is still UIF at level 0 (16x16: width aligned to 4 blocks = 32 pixels).
  CHECK(shared_image(16, 16, 4, true, 1, &layout, &s) == SharedError::None && s.tiling == Tiling::UifNoXor && s.stride == 128 && s.padded_height_ub == 2);
  // Mipmapped: level 0 lies after the smaller levels, on a 4 KiB boundary.
  CHECK(shared_image(1024, 1024, 4, true, 11, &layout, &s) == SharedError::None && s.offset == layout.levels[0].offset && s.offset > 0 &&
        s.offset % 4096 == 0 && s.bytes == layout.bytes);
  // Raster.
  CHECK(shared_image(100, 50, 4, false, 1, &layout, &s) == SharedError::None && s.modifier == kModifierLinear && s.tiling == Tiling::Raster &&
        s.stride == 400 && s.padded_height_ub == 0 && s.bytes == 20000);
  // Refusals.
  LayoutError le = LayoutError::None;
  CHECK(shared_image(100, 50, 3, true, 1, &layout, &s, &le) == SharedError::Layout && le == LayoutError::BadFormat && s.modifier == 0 && s.bytes == 0);
  CHECK(shared_image(0, 50, 4, true, 1, &layout, &s, &le) == SharedError::Layout && le == LayoutError::BadSize);
  ImageDescription small;
  small.width = 16;
  small.height = 16;
  CHECK(layout_image(small, &layout) == LayoutError::None && layout.levels[0].tiling == Tiling::UbLinear2);
  CHECK(describe_shared(small, layout, &s) == SharedError::NotShareable && s.bytes == 0);   // not laid out as shared: UB-linear, 2 columns
  ImageDescription msaa = small;
  msaa.msaa = true;
  CHECK(layout_image(msaa, &layout) == LayoutError::None && describe_shared(msaa, layout, &s) == SharedError::NotShareable);
  ImageDescription array = small;
  array.layers = 2;
  array.shared = true;
  CHECK(layout_image(array, &layout) == LayoutError::None && describe_shared(array, layout, &s) == SharedError::NotShareable);
  ImageDescription bc = small;
  bc.block_width = bc.block_height = 4;
  bc.cpp = 8;
  bc.shared = true;
  CHECK(layout_image(bc, &layout) == LayoutError::None && describe_shared(bc, layout, &s) == SharedError::NotShareable);
  CHECK(shared_error_name(SharedError::NotShareable)[0] == 'n' && shared_error_name(static_cast<SharedError>(9))[0] == 'u');
  if (g_failed) {
    printf("Vc6V3dScanoutTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc6V3dScanoutTest: all passed\n");
  return 0;
}
