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

// Tiled (GMEM) and system-memory rendering of the A4xx user-side driver (docs/Hardware/Qualcomm/AdrenoA4xx.md 11 "Tiled rendering (GMEM)"):
//
//   - layout_bins: the bin layout algorithm (steps 1-9: bin size, GMEM fit, the (nx -/+ 1, ny +/- 1) improvement, VSC pipes, raster bins with
//     their pipe and index, the serpentine walk) and the hardware binning decision;
//   - the per-batch tile setup (VSC registers, the binning pass, ENABLE_GMEM) and the system-memory (bypass) setup;
//   - per bin: tile prep (the depth buffer at the full bin width), restore state and coordinates, render prep (visibility stream, CP_SET_BIN, MRTs
//     in GMEM, bin offset and screen scissor), and resolve (the common state, RB_COPY_* per buffer, the rectangle draw).
//
// The restore and resolve programs, their vertex fetch and the restore textures are emitted by the caller between these steps (they need a
// compiled shader; see AdrenoA4xxState for the load-state helpers).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::adreno_a4xx {

inline constexpr uint32_t kBinAlignment = 32, kMaxBinWidth = 1024, kMaxBinHeight = 992, kVscPipes = 8, kGmemPageAlignment = 16 * 1024;
inline constexpr uint32_t kVscSizeBufferBytes = 4096, kVscPipeDataBytes = 0x40000;
inline constexpr uint32_t kMaxFramebufferDimension = 0x3fff;

struct BinRequest {
  Rect area;                                // the render area: the union of the batch's scissors, or the whole framebuffer
  uint32_t color_cpp[kMaxRenderTargets] = {};   // bytes per pixel of every colour buffer in MRT order (0: unbound)
  uint32_t depth_cpp = 0;                   // 0: no depth buffer
  uint32_t stencil_cpp = 0;                 // the separate stencil plane (Z32F_S8X24: 1)
  uint32_t gmem_bytes = 0;
};
struct VscPipe {
  uint16_t x = 0, y = 0, w = 0, h = 0;      // first bin (column, row) and bins
};
struct Bin {
  uint16_t x = 0, y = 0;                    // pixels
  uint16_t width = 0, height = 0;           // clipped to the render area
  uint16_t pipe = 0, index = 0;             // the VSC pipe and the bin's index inside it
};
struct BinLayout {
  uint32_t minx = 0, miny = 0, width = 0, height = 0;
  uint32_t bin_width = 0, bin_height = 0;   // full (unclipped) bin size
  uint32_t nx = 0, ny = 0, tpp_x = 0, tpp_y = 0;
  VscPipe pipes[kVscPipes];
  uint32_t color_base[kMaxRenderTargets] = {};   // GMEM offsets, 16 KiB aligned
  uint32_t depth_base = 0, stencil_base = 0;
  bool binning = false;                     // hardware binning (the conditions of section 11)
};
// The layout, and the bins in walk order. False: an empty or too large area, a cpp above 16, no room in GMEM even at 32 x 32, or no memory
// for the bin list.
[[nodiscard]] bool layout_bins(const BinRequest& request, BinLayout& layout, List<Bin>& bins);

// GRAS_SC_CONTROL values of the passes (RENDER_MODE, MSAA_DISABLE, one sample, RASTER_MODE).
uint32_t sc_control(uint32_t render_mode, bool msaa_disable, uint32_t raster_mode);
// RB_MODE_CONTROL with the bin size (>> 5) and optionally ENABLE_GMEM.
uint32_t mode_control(const BinLayout& layout, bool gmem);

struct TileSetup {
  uint32_t framebuffer_width = 0, framebuffer_height = 0;
  uint32_t size_address = 0;                // the 4 KiB VSC size buffer
  uint32_t pipe_data[kVscPipes] = {};       // the per-pipe 256 KiB visibility stream buffers
  uint32_t binning_ib = 0, binning_ib_dwords = 0;   // the binning command buffer (used when layout.binning)
};
// Steps 2-7 of the per-batch tile setup (after the batch start state). With binning, the caller then patches the rendering command buffer's
// draw initiators to USE_VISIBILITY, otherwise to IGNORE_VISIBILITY (patch_draw_visibility).
void emit_tile_setup(adreno_cs::StreamWriter& out, const BinLayout& layout, const TileSetup& setup);
// System-memory rendering: RB_FRAME_BUFFER_DIMENSION, the MRTs (linear), RB_BIN_OFFSET 0, the whole-framebuffer screen scissor,
// RB_MODE_CONTROL 0x00c00000 and RB_RENDER_CONTROL 0x8. Every draw initiator is then patched to IGNORE_VISIBILITY.
void emit_sysmem_setup(adreno_cs::StreamWriter& out, uint32_t framebuffer_width, uint32_t framebuffer_height, const MrtState& mrt);

// Tile prep: the depth buffer registers at the full bin width.
void emit_tile_prep(adreno_cs::StreamWriter& out, const BinLayout& layout, Optional<formats::ApiFormat> depth_format);
// Render prep of one bin: the visibility stream (binning) or PC_VSTREAM_CONTROL 0, CP_SET_BIN, the MRTs in GMEM mode (`mrt.gmem` must be
// set), RB_BIN_OFFSET, the bin's screen scissor, RB_RENDER_CONTROL 0x8.
void emit_render_prep(adreno_cs::StreamWriter& out, const BinLayout& layout, const Bin& bin, const TileSetup& setup, const MrtState& mrt);

// Restore: the four texture coordinates of the bin (x0, y0, x1, y1 as binary32 ratios of the framebuffer size), written with CP_MEM_WRITE.
void emit_restore_coordinates(adreno_cs::StreamWriter& out, uint32_t address, const Bin& bin, uint32_t framebuffer_width, uint32_t framebuffer_height);
// The restore state for `bound_targets` colour buffers (everything of step 2 but the program, the vertex fetch and the textures).
void emit_restore_state(adreno_cs::StreamWriter& out, const BinLayout& layout, const Bin& bin, uint32_t bound_targets);
// A Z32_FLOAT / Z32F_S8X24 depth restore: depth test and write ALWAYS with early Z off, the alpha test on, GRAS_CL_CLIP_CNTL 0x80000.
void emit_restore_depth_state(adreno_cs::StreamWriter& out);
// After the restore: GRAS_SC_CONTROL rendering pass without MSAA_DISABLE, RB_MODE_CONTROL with ENABLE_GMEM.
void emit_restore_end(adreno_cs::StreamWriter& out, const BinLayout& layout);

// Resolve: the common state (step 5) for a framebuffer of the given size; the caller then emits the solid program and its vertex fetch.
void emit_resolve_state(adreno_cs::StreamWriter& out, uint32_t framebuffer_width, uint32_t framebuffer_height);
struct ResolveTarget {
  formats::ApiFormat format = formats::ApiFormat::R8G8B8A8_UNORM;
  uint32_t gmem_base = 0;                   // 16 KiB aligned
  uint32_t address = 0;                     // the surface at the level and layer, 32-byte aligned
  uint32_t pitch = 0;                       // bytes, a multiple of 32
  bool stencil_plane = false;               // the Z32F_S8X24 stencil plane (S8_UINT)
};
// RB_COPY_CONTROL, DEST_BASE, DEST_PITCH, DEST_INFO in one packet, then the rectangle draw.
void emit_resolve_target(adreno_cs::StreamWriter& out, const ResolveTarget& target);
// GRAS_SC_CONTROL back to the rendering pass.
void emit_resolve_end(adreno_cs::StreamWriter& out);

// The binary32 bit pattern of n / 2 (exact for every n below 2^24).
uint32_t half_of(int32_t n);

}  // namespace hardware::adreno_a4xx
