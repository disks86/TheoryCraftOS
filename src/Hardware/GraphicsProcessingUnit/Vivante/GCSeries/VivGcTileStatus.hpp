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

// Tile status (GCSeries.md section 11 "Tile status (fast clear and compression)"): which images get a TS buffer, its entry size and
// granule, its size, the clear pattern, the 128B/256B mode and compression choice, and the TS / PE_MEM_CONFIG states of a framebuffer
// (colour target 0 in the TS_COLOR_* states, targets 1-7 in TS_RT_*, depth in TS_DEPTH_*), with AUTO_DISABLE counts.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGc3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcLayout.hpp"

namespace hardware::viv_gc {

enum class TsMode : uint8_t { Mode128B = 0, Mode256B = 1 };
// The TS part of an image's modifier: none (driver's choice), or a modifier that fixes the mode.
enum class TsModifier : uint8_t { None, Ts128, Ts256 };

struct VivGcTsImage {
  uint32_t format = 0;          // index into kFormats
  Tiling tiling = Tiling::Linear;
  uint32_t bpp = 4;             // bytes per pixel as stored
  uint32_t stride = 0;          // row stride in bytes
  uint64_t layer_size = 0;      // bytes of one layer of the level
  uint32_t samples = 1;
  uint32_t layers = 1;
  bool is_2d = true;            // a plain 2D image (not 3D, cube or array)
  bool has_modifier = false;    // created with an explicit layout modifier
  TsModifier ts_modifier = TsModifier::None;
  bool dec400_modifier = false; // the modifier asks for DEC400 compression
};

struct VivGcTsPlan {
  TsMode mode = TsMode::Mode128B;
  bool compressed = false;
  uint32_t compression_format = 0;   // COMPRESSION_FORMAT_* when compressed
  uint32_t bits_per_entry = 2;
  uint32_t covered_bytes = 64;       // surface bytes one entry covers
  uint64_t size = 0;                 // bytes of TS buffer per layer
  uint32_t clear_pattern = 0;        // fill that marks every block cleared
};

uint32_t ts_bits_per_entry(const VivGc3dCaps& caps);
uint32_t ts_covered_bytes(const VivGc3dCaps& caps, uint32_t samples, TsMode mode);
uint32_t ts_clear_pattern(const VivGc3dCaps& caps);
// align(ceil(layer_size / (covered x 8 / bits)), 256 x pixel_pipes); empty when it overflows.
Optional<uint64_t> ts_size(const VivGc3dCaps& caps, uint64_t layer_size, uint32_t covered_bytes, uint32_t bits_per_entry);
// Whether Mesa gives the image a TS buffer at all.
bool image_wants_ts(const VivGc3dCaps& caps, const VivGcTsImage& image);
// The whole plan for an image that wants TS; empty for one that does not (or whose size overflows).
Optional<VivGcTsPlan> plan_tile_status(const VivGc3dCaps& caps, const VivGcTsImage& image);

struct VivGcTsTarget {
  uint32_t status_base = 0;          // GPU address of the TS buffer of this level and layer
  uint32_t surface_base = 0;         // the surface (pipe 0 address)
  uint64_t clear_value = 0;          // the colour / depth clear value (upper half for 64-bpp colour)
  bool fast_clear = false;           // the TS buffer holds a valid fast clear: enable it
  bool compressed = false;
  uint32_t compression_format = 0;
  bool bpp64 = false;
  TsMode mode = TsMode::Mode128B;
  uint32_t padded_width = 0, padded_height = 0;   // for the AUTO_DISABLE tile count
  bool auto_disable = false;         // count tiles after a fast clear (with AUTO_DISABLE)
};

struct VivGcTsState {
  ArrayView<const VivGcTsTarget> colors;   // per colour target; a target without TS has status_base 0
  const VivGcTsTarget* depth = nullptr;
  uint32_t depth_bits = 0;                 // 16 or 24 when there is a depth target
};

// TS_MEM_CONFIG, TS_COLOR_* / TS_DEPTH_* bases and clear values, TS_COLOR_CLEAR_VALUE_EXT, the AUTO_DISABLE counts, TS_RT_* for targets
// 1-7, and PE_MEM_CONFIG on HALTI3 and later. Refused: more than 8 targets, a target that is compressed with a format code above 0xF,
// fast clear on a core without FAST_CLEAR, AUTO_DISABLE without the feature, 256B mode on a core without CACHE128B256BPERLINE or
// SMALL_MSAA.
[[nodiscard]] bool emit_tile_status(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcTsState& state);

}  // namespace hardware::viv_gc
