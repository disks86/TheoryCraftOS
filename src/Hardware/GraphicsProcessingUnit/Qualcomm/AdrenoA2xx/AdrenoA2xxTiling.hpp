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

// The GMEM tile passes of a frame and the direct (sysmem) path (docs/Hardware/Qualcomm/AdrenoA2xx.md 11 "GMEM tiling" steps 3 and 4):
//
//   frame state      once per frame: RB_SURFACE_INFO = the tile width, RB_COLOR_INFO = SWAP | FORMAT at GMEM 0, RB_DEPTH_INFO = the depth half,
//                    VGT_CURRENT_BIN_ID_MIN/MAX = 0
//   tile begin       per tile, before the restore: RB_COLOR_INFO = SWAP(1) | FORMAT, the screen scissor (0, 0)-(tile size)
//   mem2gmem         per tile, the restore of the surfaces whose earlier contents are needed (depth first): the blit program reading texture
//                    constant 0 over the tile's texture coordinates, one RECTLIST per surface
//   tile draw setup  per tile, before the draws: RB_COLOR_INFO, PA_SC_WINDOW_OFFSET = -tile origin, CP_MEM_WRITE of the screen scissor into the
//                    helper buffer (the A20x fast clear reloads it), RB_COPY_DEST_OFFSET = tile origin, on A20x PS C64 = tile origin
//   gmem2mem         once per frame, called by every tile: EDRAM_COPY of each stored surface (depth first) to its memory at the tile's offset
//   sysmem           rendering straight to memory: RB_SURFACE_INFO = pitch, RB_COLOR_INFO = address | LINEAR | SWAP | FORMAT, the screen scissor
//                    with WINDOW_OFFSET_DISABLE, window offset 0
//
// Surfaces in memory are linear (the driver never tiles a render target; AdrenoA2xxLayout). A depth buffer is restored and resolved through the
// colour path as a same-size colour format of 8-bit channels (COLORX_8_8_8_8 / FMT_8_8_8_8 for 24/8, COLORX_8_8 / FMT_8_8 for 16-bit), which copies
// its bits unchanged. Arguments are checked and a refusal is recorded on the writer (BadArgument) with nothing appended.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxInternal.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxPackets.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a2xx {

// One render-target surface in memory, as the tile passes see it.
struct GmemSurface {
  bool present = false;
  bool depth = false;          // a depth/stencil buffer (RB_DEPTH_INFO), else the colour buffer
  uint8_t colorx = 0;          // a2xx_colorformatx of the colour view (RB_COLOR_INFO, RB_COPY_DEST_INFO)
  uint8_t swap = 0;            // RB_COLOR_INFO.SWAP while drawing (1 for BGR-ordered formats; 0 for depth)
  uint8_t depthx = 0;          // RB_DEPTH_INFO.DEPTH_FORMAT (depth only)
  uint8_t cpp = 0;             // bytes per pixel in GMEM and memory
  FetchFormat fetch;           // the texture format that reads the memory copy (the restore)
  uint32_t address = 0;        // the level/layer in memory, 4 KiB aligned
  uint32_t pitch_pixels = 0;   // its row pitch in pixels, a multiple of 32
  bool restore = false;        // the earlier contents are needed: mem2gmem before the draws
  bool store = false;          // the contents are kept: gmem2mem after the draws
};
// The surface of a colour or depth format at `address` with `pitch_pixels`; empty when the address is not 4 KiB aligned, the pitch is not a
// multiple of 32 (at least 32) or does not fit the texture constant's PITCH (pitch / 32 in 9 bits: at most 16352 pixels), which the restore reads.
[[nodiscard]] Optional<GmemSurface> color_surface(ColorFormat format, uint32_t address, uint32_t pitch_pixels);
[[nodiscard]] Optional<GmemSurface> depth_surface(DepthFormat format, uint32_t address, uint32_t pitch_pixels);

struct GmemFrame {
  BinPlan plan;                // plan_bins() with the surfaces' cpp (gmem.depth_base is the depth half)
  uint32_t width = 0, height = 0;   // the surfaces' size: the restore's texture size and the resolve's window scissor (1 .. 8192)
  GmemSurface color;           // required
  GmemSurface depth;           // optional
  uint32_t helper_address = 0; // the 72-byte helper buffer (AdrenoA2xxInternal), 4-byte aligned
};
// Whether the frame can be drawn in tiles: a colour surface, a depth surface only of a depth format, a plan that the surfaces fit (bin sizes 32-pixel
// multiples, bin width at most 512, the depth half 4 KiB aligned and after the colour half), and an area inside the surfaces and inside the 13-bit
// RB_COPY_DEST_OFFSET.
bool gmem_frame_valid(const GmemFrame& frame);

// Register values the passes write.
uint32_t gmem_color_info(const GmemSurface& surface, uint32_t gmem_base, bool swap);
uint32_t gmem_depth_info(const GmemFrame& frame);
uint32_t restore_mode_control();     // PA_SU_SC_MODE_CNTL: PROVOKING_VTX_LAST | triangles
uint32_t restore_blend_control();    // ONE / ADD / ZERO for colour and alpha
uint32_t vte_restore();              // VTX_XY_FMT | VTX_Z_FMT | the X/Y scale and offset enables
uint32_t vte_normal();               // VTX_W0_FMT | all six enables
uint32_t resolve_dest_info(const GmemSurface& surface);   // FORMAT | LINEAR | the four WRITE bits

// --- The passes ---
void emit_gmem_frame_state(StreamWriter& out, const GmemFrame& frame);
void emit_tile_begin(StreamWriter& out, const GmemFrame& frame, const Tile& tile);
// The restore's texture coordinates for `tile`: (x0/W, y0/H), (x1/W, y0/H), (x0/W, y1/H) as six float bit patterns. False for a tile outside
// the frame.
[[nodiscard]] bool restore_texcoords(const GmemFrame& frame, const Tile& tile, uint32_t (&out)[6]);
// mem2gmem of the surfaces marked `restore` (nothing when none is); `texcoord_address` holds restore_texcoords() of this tile (24 bytes).
void emit_mem2gmem(StreamWriter& out, const ChipInfo& chip, const GmemFrame& frame, const Tile& tile, uint32_t texcoord_address,
                   const InternalPrograms& programs);
bool frame_needs_restore(const GmemFrame& frame);
void emit_tile_draw_setup(StreamWriter& out, const ChipInfo& chip, const GmemFrame& frame, const Tile& tile);
// gmem2mem of the surfaces marked `store`, for every tile (the tile's screen scissor and RB_COPY_DEST_OFFSET select the part); nothing is appended
// when no surface is stored.
void emit_gmem2mem(StreamWriter& out, const ChipInfo& chip, const GmemFrame& frame, const InternalPrograms& programs);

// One whole tile of a frame: begin, restore (when needed), draw setup, on A20x with binning the tile's bin code and stream (AdrenoA2xxBinning:
// emit_bin_tile), the draw IB, the resolve IB (each skipped when its size is 0).
struct TileStreams {
  uint32_t texcoord_address = 0;            // this tile's restore_texcoords() (needed when the frame restores)
  uint32_t bin_stream_address = 0;          // A20x binning: the stream of the tile's pipe (0: the frame does not bin)
  uint32_t draws_address = 0, draws_dwords = 0;
  uint32_t resolve_address = 0, resolve_dwords = 0;
};
void emit_tile(StreamWriter& out, const ChipInfo& chip, const GmemFrame& frame, const Tile& tile, const TileStreams& streams,
               const InternalPrograms& programs);

// --- Direct rendering (11 "GMEM tiling" step 4) ---
// RB_SURFACE_INFO = pitch, RB_COLOR_INFO = address | LINEAR | SWAP | FORMAT, PA_SC_SCREEN_SCISSOR_TL = WINDOW_OFFSET_DISABLE | (0, 0), BR = (width,
// height), PA_SC_WINDOW_OFFSET = 0, VGT_CURRENT_BIN_ID_MIN/MAX = 0, and on A20x PS C64 = 0 (the fragment-position offset of a tile at the origin).
// Colour only: the document gives no direct form of the depth buffer, so a frame with depth is drawn in tiles. Width and height 1 .. 0x7fff within the
// pitch (at most 0x3fff, RB_SURFACE_INFO.SURFACE_PITCH).
void emit_sysmem_setup(StreamWriter& out, const ChipInfo& chip, const GmemSurface& color, uint32_t width, uint32_t height);

}  // namespace hardware::adreno_a2xx
