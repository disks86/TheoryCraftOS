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

// The rendering control list (docs/Hardware/Broadcom/VideoCoreIV.md section 10.4). The driver always builds it itself: from a description of the
// frame (size, tile range, the surfaces with their bus addresses, the clear values, the tile order and the binned tile lists) to the exact packet
// sequence of 10.4 - the clear colours and the dummy tile, TILE_RENDERING_MODE_CONFIG, then per tile the loads (with the extra coordinates and
// clear-preserving store between a colour and a Z/stencil load), TILE_COORDINATES, WAIT_ON_SEMAPHORE on the first tile of a job with a binning
// list, the branch into the tile's binned list, and the stores in their fixed order with the disable-clear and end-of-frame rules.
//
// The description is trusted: the job validator (Vc4V3dJob) has checked a user's surfaces before it builds one. build_render_list() still refuses a
// description that would make a list the hardware cannot run (no store at all, an empty or inverted tile range, misaligned addresses).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dControlList.hpp"

namespace hardware::vc4_v3d {

// The surface packets take the address word as address | flags; full-resolution surfaces add 16 KiB per tile (10.4).
struct RenderSurface {
  bool present = false;
  uint32_t address = 0;    // bus address, 16-byte aligned
  uint16_t bits = 0;       // general load/store: the low 16 payload bits (buffer, format, pixel format)
  bool full_res = false;   // reads only: the surface is a full-resolution tile-buffer image (LOAD_FULL_RES)
};

struct RenderFrame {
  uint16_t width = 0, height = 0;   // pixels
  uint8_t min_x_tile = 0, min_y_tile = 0, max_x_tile = 0, max_y_tile = 0;
  uint16_t mode_flags = 0;          // TILE_RENDERING_MODE_CONFIG payload bytes 8-9 (memory format, colour format, 4x MSAA, decimate)

  RenderSurface color_read, zs_read;
  RenderSurface zs_write;             // general store: bits as given
  bool color_write = false;           // the resolved colour store (STORE_MS_TILE_BUFFER) to color_write_address
  uint32_t color_write_address = 0;   // the address in TILE_RENDERING_MODE_CONFIG (0 without a colour store)
  RenderSurface msaa_color_write, msaa_zs_write;   // full-resolution stores

  bool clear = false;
  uint32_t clear_color[2] = {};
  uint32_t clear_z = 0;   // 24 bits
  uint8_t clear_s = 0;

  // The tile order (submit flags of section 17): by default rows in increasing Y, each in increasing X; with fixed_order a direction whose
  // increasing flag is clear is walked from max down to min.
  bool fixed_order = false, increasing_x = true, increasing_y = true;

  // A job with a binning list: the first tile waits on the semaphore and every tile branches into its binned list at
  // tile_alloc_base + (row * bin_tiles_x + column) * 32.
  bool has_bin = false;
  uint32_t tile_alloc_base = 0;
  uint8_t bin_tiles_x = 0;
};

enum class RenderListError : uint8_t { None, NoStore, BadTileRange, BadAddress, OutOfMemory };
const char* render_list_error_name(RenderListError error);

// Full-resolution address of tile (x, y): base + 16384 * (ceil(width / 32) * y + x) (10.4). Empty on overflow of 32 bits.
[[nodiscard]] Optional<uint32_t> full_res_tile_address(uint32_t base, uint16_t width, uint8_t x, uint8_t y);

// Appends the list to `out` (which should be empty). On failure `out` holds an unusable partial list.
[[nodiscard]] RenderListError build_render_list(const RenderFrame& frame, Vc4V3dControlList& out);

}  // namespace hardware::vc4_v3d
