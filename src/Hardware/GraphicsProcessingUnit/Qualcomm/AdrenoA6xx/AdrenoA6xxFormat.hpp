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

// Format selection of the Adreno A6xx user-space library (docs/Hardware/Qualcomm/AdrenoA6xx.Formats.md, AdrenoA6xx.md 9.4 and 11.11): the
// hardware format and swap of an API format for one use, with the rules of Formats.md section 2 that override its table:
//
//   - tiled (TILE6_3) or UBWC surfaces that are not mutable use swap WZYX (the CCU ignores swap for tiled surfaces);
//   - linear A1R5G5B5 / A1B5G5R5 sample as 1_5_5_5_UNORM, linear Y8 samples as 8_UNORM;
//   - D24S8 sampled or rendered as colour: Z24_UNORM_S8_UINT_AS_R8G8B8A8 with UBWC, 8_8_8_8_UNORM without; the 2D engine uses
//     Z24_UNORM_S8_UINT;
//   - R9G9B9E5 is not renderable; A702/A704 (is_a702) have no BPTC; parts without ASTC HDR have no ASTC *_FLOAT formats;
//   - GMEM stores colour as TILE6_2 with swap WZYX.
//
// The device is the Mesa device-table row's resolved properties (adreno_a6xx::user_device()).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFormatTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxTables.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_a6xx {

using formats::ApiFormat;

// a6xx_tile_mode.
inline constexpr uint8_t kTile6Linear = 0, kTile6_2 = 2, kTile6_3 = 3;

enum class FormatUse : uint8_t {
  Vertex,    // VFD_DECODE (always linear)
  Texture,   // texture descriptor dword 0
  Color,     // RB_MRT_BUF_INFO, resolve destination
  TwoD,      // the 2D engine (A2D) source and destination
};

// How the surface is stored. `tile_mode` is the tile mode of the level that is accessed (a linear fallback level of a tiled image is linear).
struct FormatContext {
  uint8_t tile_mode = kTile6Linear;
  bool ubwc = false;
  bool mutable_format = false;   // the image may be viewed with other formats (Vulkan MUTABLE_FORMAT): keeps the table's swap when tiled
  bool depth_as_color = false;   // a depth/stencil image read or written through a colour format (blits, copies)
};

struct FormatChoice {
  uint8_t format = formats::kNoFormat;   // formats::fmt6 code
  uint8_t swap = formats::swap::kWZYX;
};

// The table row of a format; `format` must be below ApiFormat::Count (every enumerator is).
const formats::FormatRow& format_row(ApiFormat format);
// The API format with this table name ("R8G8B8A8_UNORM"). Empty: no such row.
Optional<ApiFormat> find_format(StringView name);

// Whether the part can use the format at all (the per-part limits above), whatever the use.
bool format_available(const tables::DeviceProperties& device, ApiFormat format);

// The hardware format and swap for `use`. Empty when the format is not supported for that use on this part (a "-" in the table, a per-part
// limit, R9G9B9E5 as colour, or a vertex format on a tiled surface).
Optional<FormatChoice> choose_format(const tables::DeviceProperties& device, ApiFormat format, FormatUse use, const FormatContext& context);

// GMEM (bin) storage of a colour attachment: the colour format with swap WZYX; the tile mode is kTile6_2. Empty when the format is not renderable.
Optional<FormatChoice> gmem_format(const tables::DeviceProperties& device, ApiFormat format);
inline constexpr uint8_t kGmemTileMode = kTile6_2;

// a6xx_depth_format of a depth format (RB_DEPTH_BUFFER_INFO): DEPTH6_16, DEPTH6_24_8, DEPTH6_32; DEPTH6_NONE for the others. Z32_FLOAT_S8X24
// uses DEPTH6_32 and a separate 8-bit stencil buffer (has_separate_stencil).
uint8_t depth_format(ApiFormat format);
bool is_depth_or_stencil(ApiFormat format);
bool has_separate_stencil(ApiFormat format);

}  // namespace hardware::adreno_a6xx
