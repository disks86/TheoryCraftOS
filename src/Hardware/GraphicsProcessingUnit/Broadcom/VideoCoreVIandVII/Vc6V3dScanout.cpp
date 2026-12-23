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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dScanout.hpp"

namespace hardware::vc6_v3d {

const char* shared_error_name(SharedError error) {
  static constexpr const char* kNames[] = {"none", "layout refused", "not shareable"};
  const uint32_t i = static_cast<uint32_t>(error);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "unknown";
}

SharedError describe_shared(const ImageDescription& image, const ImageLayout& layout, SharedImage* out) {
  *out = SharedImage{};
  if (image.layers != 1 || image.depth != 1 || image.three_dimensional || image.one_dimensional || image.msaa || image.block_width != 1 ||
      image.block_height != 1 || layout.level_count == 0 || layout.cpp != image.cpp) [[unlikely]] {
    return SharedError::NotShareable;
  }
  const LevelLayout& level = layout.levels[0];
  const bool uif = level.tiling == Tiling::UifNoXor || level.tiling == Tiling::UifXor;
  if (!uif && level.tiling != Tiling::Raster) [[unlikely]] return SharedError::NotShareable;
  out->modifier = uif ? kModifierBroadcomUif : kModifierLinear;
  out->tiling = level.tiling;
  out->offset = level.offset;
  out->stride = level.stride;
  out->width = image.width;
  out->height = image.height;
  out->cpp = layout.cpp;
  out->padded_height_ub = uif ? level.padded_height_ub : 0;
  out->bytes = layout.bytes;
  return SharedError::None;
}

SharedError shared_image(uint32_t width, uint32_t height, uint32_t cpp, bool tiled, uint32_t levels, ImageLayout* layout, SharedImage* out,
                         LayoutError* layout_error) {
  *out = SharedImage{};
  ImageDescription image;
  image.width = width;
  image.height = height;
  image.cpp = cpp;
  image.levels = levels;
  image.tiled = tiled;
  image.shared = true;
  const LayoutError error = layout_image(image, layout);
  if (layout_error) *layout_error = error;
  if (error != LayoutError::None) [[unlikely]] return SharedError::Layout;
  return describe_shared(image, *layout, out);
}

}  // namespace hardware::vc6_v3d
