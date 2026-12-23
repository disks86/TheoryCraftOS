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

// Feature-map descriptors (docs/Hardware/Arm/EthosU.md 9.2, 9.3, 10.4): what the IFM, IFM2 and OFM parameter commands describe, the strides of the two
// memory formats, where an element lies (the TILE2X2 rule), how many bytes a map reaches, and the alignment rules a map must meet before it goes into a
// stream.
//
//   FeatureMap ifm = packed_map(MapFormat::Nhwc, 1, 0x100, 8, 8, 16, ElementType::U8, zero_point);   // region 1 at offset 0x100
//   if (check_map(Product::U65, ifm) != MapError::None) ...
#pragma once
#include <stdint.h>
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUIdentity.hpp"

namespace hardware::ethos_u {

enum class MapFormat : uint8_t { Nhwc = 0, Nhcwb16 = 1 };   // PRECISION.format (10.4)

// Signedness and width (PRECISION.activation and .precision). 32-bit maps are OFMs only (11.1).
enum class ElementType : uint8_t { U8, S8, U16, S16, S32 };
constexpr uint32_t element_bytes(ElementType type) { return type == ElementType::S32 ? 4 : (type == ElementType::U16 || type == ElementType::S16) ? 2 : 1; }
constexpr bool element_signed(ElementType type) { return type != ElementType::U8 && type != ElementType::U16; }
// PRECISION.precision: 0 = 8-bit, 1 = 16-bit, 2 = 32-bit.
constexpr uint32_t precision_code(ElementType type) { return type == ElementType::S32 ? 2 : element_bytes(type) == 2 ? 1 : 0; }
// The value range of the type (the activation clamp of an operation without a fused activation: 10.4).
constexpr int32_t type_min(ElementType type) {
  return type == ElementType::S8 ? -128 : type == ElementType::S16 ? -32768 : type == ElementType::S32 ? INT32_MIN : 0;
}
constexpr int32_t type_max(ElementType type) {
  return type == ElementType::U8 ? 255 : type == ElementType::S8 ? 127 : type == ElementType::U16 ? 65535 : type == ElementType::S16 ? 32767 : INT32_MAX;
}

inline constexpr uint32_t kMaxMapDimension = 65536;   // 11.1, U55.md 3

// One feature map as the commands give it. Tile sizes are real sizes (the commands carry them minus one). A map of one tile has height0 = height1 =
// height and width0 = width, as Mesa writes it (9.3).
struct FeatureMap {
  uint8_t region = 0;
  uint64_t base[4] = {};
  uint32_t height = 1, width = 1, depth = 1;
  uint32_t height0 = 1, height1 = 1, width0 = 1;
  uint64_t stride_x = 0, stride_y = 0, stride_c = 0;
  MapFormat format = MapFormat::Nhwc;
  ElementType type = ElementType::U8;
  int32_t zero_point = 0;
};

// A single-tile map at `base` of region `region` with the strides Mesa writes (9.3): NHWC stride_c = element size, stride_x = depth * element size,
// stride_y = width * stride_x; NHCWB16 stride_x = 16 * element size, stride_c = width * 16 * element size, stride_y = width * align(depth, 16) *
// element size.
FeatureMap packed_map(MapFormat format, uint8_t region, uint64_t base, uint32_t height, uint32_t width, uint32_t depth, ElementType type,
                      int32_t zero_point);
// The bytes a packed map of that shape occupies: height * width * depth (NHWC) or height * width * align(depth, 16) (NHCWB16), times the element size.
uint64_t packed_bytes(MapFormat format, uint32_t height, uint32_t width, uint32_t depth, ElementType type);

// Where element (y, x, c) lies (9.3): the tile (TILE2X2: cut at x = width0 into two columns, the left column at y = height0, the right at y =
// height1) and the byte offset within the region (that tile's base plus the format's strides). False outside the map.
[[nodiscard]] bool element_address(const FeatureMap& map, uint32_t y, uint32_t x, uint32_t c, uint32_t* tile, uint64_t* offset);

// One past the highest byte the map's elements reach in its region, over every tile it uses (0 for a map with no element). Strides of 0 broadcast.
uint64_t map_end(const FeatureMap& map);

enum class MapError : uint8_t {
  None,
  BadShape,        // a dimension 0 or above 65536, or tile sizes larger than the map
  BadType,         // a 32-bit IFM where the operation reads it, or a type the device has not
  Misaligned,      // 9.2: base or stride not a multiple of the element size (NHWC) or of 16 bytes / 16 elements (NHCWB16), every used tile base
  NhwcTiles,       // 9.3: U55/U65 NHWC maps use tile 0 alone
  TooWide,         // a base or stride beyond the device's address width (40 bits; 32 on the U55)
};
const char* map_error_name(MapError error);

// The rules of 9.2 and 9.3 for a map on `product`.
[[nodiscard]] MapError check_map(Product product, const FeatureMap& map);
// Whether tile n of the map holds any element (tile 0 always; 1 when width0 < width; 2 when height0 < height; 3 when width0 < width and
// height1 < height).
bool tile_used(const FeatureMap& map, uint32_t tile);

}  // namespace hardware::ethos_u
