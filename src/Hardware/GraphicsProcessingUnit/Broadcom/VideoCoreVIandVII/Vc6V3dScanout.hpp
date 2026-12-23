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

// Section 12: V3D has no display. What it shares with the display unit (Vc4Display) is memory: a buffer the HVS scans out is raster, or UIF at
// level 0 with the Broadcom UIF format modifier (DRM_FORMAT_MOD_BROADCOM_UIF, vendor 0x07, code 6). shared_image() lays out such a buffer
// (section 9.5 with step 3's "level 0 of a shared image is always UIF") and describes it the way an exporter hands it over: the modifier, the
// offset and stride of level 0, and the UIF column height in UIF blocks (the padded height). describe_shared() does the same for a layout
// already made with ImageDescription::shared.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dLayout.hpp"

namespace hardware::vc6_v3d {

inline constexpr uint64_t kModifierLinear = 0;
inline constexpr uint64_t kModifierVendorBroadcom = 0x07;
inline constexpr uint64_t kModifierBroadcomUif = (kModifierVendorBroadcom << 56) | 6;

struct SharedImage {
  uint64_t modifier = kModifierLinear;
  Tiling tiling = Tiling::Raster;   // Raster, UifNoXor or UifXor (step 4 picks XOR when the padded height is a multiple of 32 block rows)
  uint64_t offset = 0;              // level 0 from the start of the buffer (after the smaller levels)
  uint32_t stride = 0;              // bytes per row (raster) or per row of pixels across the aligned width (UIF: width in blocks * cpp)
  uint32_t width = 0, height = 0;   // pixels
  uint32_t cpp = 0;
  uint32_t padded_height_ub = 0;    // UIF: the column height in UIF blocks (what the HVS and the packets call the padded height); 0 for raster
  uint64_t bytes = 0;               // the whole buffer
};

enum class SharedError : uint8_t {
  None,
  Layout,       // layout_image refused the description (see the LayoutError)
  NotShareable, // more than one layer, a 3D or 1D image, MSAA, a compressed format, or (describe_shared) level 0 not raster or UIF
};
const char* shared_error_name(SharedError error);

// A single-layer 2D image of `width` x `height` pixels, `cpp` bytes each (1, 2, 4, 8 or 16), raster (`tiled` false) or UIF level 0, with `levels`
// mipmap levels. *layout_error is set when the layout itself was refused.
[[nodiscard]] SharedError shared_image(uint32_t width, uint32_t height, uint32_t cpp, bool tiled, uint32_t levels, ImageLayout* layout,
                                       SharedImage* out, LayoutError* layout_error = nullptr);
// The description of level 0 of `layout` (made from `image`).
[[nodiscard]] SharedError describe_shared(const ImageDescription& image, const ImageLayout& layout, SharedImage* out);

}  // namespace hardware::vc6_v3d
