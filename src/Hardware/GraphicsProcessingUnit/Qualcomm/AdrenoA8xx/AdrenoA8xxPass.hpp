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

// The A8xx stream start and GMEM render pass as PM4: docs/Hardware/Qualcomm/AdrenoA8xx.md section 11 ("Registers written at the start of
// every command stream", "Generation parameters", "Binning and GMEM") and section 10 ("New and changed packets and events") over the pass of
// AdrenoA6xx.md 11.5, 11.7 and 11.8:
//
//   emit_stream_start()     BR alone with concurrent binning off (the kernel's default, section 3 and hw_init step 26), the raw values of the
//                           stream_preamble() table in the document's order, SP_MODE_CNTL.
//   emit_cache_placement()  the CCU clean and invalidate (A6xx 11.8: clean before invalidate), RB_CCU_CACHE_CNTL with full offsets, and the
//                           VPC and PC attribute, position and BV position buffers of gmem_cache_layout() (base and per-CCU size).
//   emit_bin_size()         the bin size to every unit section 11 lists: GRAS_SC_BIN_CNTL, RB_CNTL, TPL1_BIN_SIZE, TPL1_A2D_BIN_SIZE,
//                           SP_BIN_SIZE, RB_MRT_GMEM_DIMENSION[0..7], RB_DEPTH_GMEM_DIMENSION, RB_STENCIL_GMEM_DIMENSION; plus
//                           RB_RESOLVE_CNTL_3 and VFD_RENDER_MODE (A6xx 11.5).
//   emit_render_pass()      a pass without hardware binning, after emit_stream_start() in the same stream: BR with concurrent binning off,
//                           the GMEM cache placement, the attachments' system and GMEM
//                           addresses, single-sample MSAA, LRZ off, the bin size with RENDERING_PASS; per bin the A8xx CP_SET_MARKER
//                           (USES_GMEM bit 7), the window scissor and offsets, CCU_RESOLVE loads and clears, the draw IB2, the stores; at
//                           the end the blit-cache clean and the barrier flush order.
//   emit_barrier()          the A6xx 11.8 flush order: CCU colour clean, depth clean, colour invalidate, depth invalidate, UCHE clean,
//                           UCHE invalidate, wait for idle.
//
// Pure functions over adreno_cs::StreamWriter: no device access, no floating point (builds for the AArch64 kernel), usable from any thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxUserInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"

namespace hardware::adreno_a8xx {

// RB_RESOLVE_OPERATION BUFFER_ID: colour attachments 0-7, depth 8, separate stencil 9.
inline constexpr uint32_t kDepthBufferId = 8, kStencilBufferId = 9;

// The thread selection every A8xx stream of this unit runs with: BR, concurrent binning disabled (bit 27).
inline constexpr uint32_t kStreamThreads = adreno_cs::kThreadBr | adreno_cs::kThreadConcurrentBinDisable;

void emit_stream_start(adreno_cs::StreamWriter& out);

// `caches` from gmem_cache_layout() (GMEM or sysmem placement). BadArgument for a placement RB_CCU_CACHE_CNTL cannot hold.
[[nodiscard]] StateStatus emit_cache_placement(const GmemCacheLayout& caches, adreno_cs::StreamWriter& out);

// `bin_w` a multiple of 32 and at most 0x3ff << 5, `bin_h` a multiple of 16 and at most 0x7ff << 4 (the BINW/BINH fields); both at most
// 0x7fff (the GMEM_DIMENSION fields). `render_mode` an a6xx_render_mode. FORCE_LRZ_WRITE_DIS is set in GRAS_SC_BIN_CNTL and RB_CNTL when
// `force_lrz_write_disable`.
[[nodiscard]] StateStatus emit_bin_size(uint32_t bin_w, uint32_t bin_h, uint32_t render_mode, bool force_lrz_write_disable,
                                        adreno_cs::StreamWriter& out);

struct PassAttachment {
  bool present = false;
  uint8_t format = 0;          // a6xx_format (FMT6_32_FLOAT for depth, FMT6_8_UINT for separate stencil)
  uint8_t swap = 0;            // a3xx_color_swap of the system surface
  bool srgb = false;
  uint8_t tile_mode = 0;       // a6xx_tile_mode of the system surface
  uint64_t address = 0;        // the system surface (64-byte aligned, 49 bits)
  uint32_t pitch = 0;          // bytes
  uint32_t array_pitch = 0;    // bytes
  bool load = false;           // GMEM restore before the draws
  bool clear = false;          // clear in GMEM before the draws (instead of a load)
  uint32_t clear_value[4] = {};   // the clear packed as the format's components (RB_RESOLVE_CLEAR_COLOR_DW0..3)
  bool store = true;           // resolve to memory after the draws
};

struct PassInput {
  const UserDevice* device = nullptr;   // user_device() of the chip
  uint32_t gmem_bytes = 0;              // GMEM of the enabled slices
  uint32_t width = 0, height = 0;       // the framebuffer (the render area), 1 .. 16384
  uint32_t colors = 0;
  PassAttachment color[kMaxColorTargets];
  PassAttachment depth;                 // FMT6_32_FLOAT, DEPTH6_32
  PassAttachment stencil;               // separate FMT6_8_UINT
  const GmemLayout* gmem = nullptr;     // gmem_layout() of exactly these attachments (colours, depth, stencil) with the GMEM-mode free bytes
  uint64_t draws = 0;                   // the IB2 run in every bin (0: no draws)
  uint32_t draw_dwords = 0;
};

// The pass's commands into `out` (the IB1; emit_stream_start() comes once before the first pass of a stream). Unsupported when the device's GMEM caches do not fit; BadArgument
// for an attachment or bin layout the registers cannot hold or that overlaps the caches.
[[nodiscard]] StateStatus emit_render_pass(const PassInput& input, adreno_cs::StreamWriter& out);

void emit_barrier(adreno_cs::StreamWriter& out);

}  // namespace hardware::adreno_a8xx
