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

// The framebuffer registers of a render pass (docs/Hardware/Qualcomm/AdrenoA6xx.md 11.5 step 4 "depth/stencil buffer, MRT and MSAA registers";
// the fields in AdrenoA6xx.Registers.md): the IB that GmemPass::buffers / SysmemPass::buffers call.
//
//   colour targets    RB_MRT[i].BUF_INFO (format, tile mode, swap), PITCH (bytes), ARRAY_PITCH (bytes), BASE, BASE_GMEM, and SP_PS_MRT[i].REG
//                     (format with the SINT / UINT flags); RB_SRGB_CNTL and SP_SRGB_CNTL per target
//   depth             RB_DEPTH_BUFFER_INFO and GRAS_SU_DEPTH_BUFFER_INFO (a6xx_depth_format), RB_DEPTH_BUFFER_PITCH / ARRAY_PITCH (>> 6),
//                     RB_DEPTH_BUFFER_BASE, RB_DEPTH_GMEM_BASE
//   separate stencil  RB_STENCIL_BUFFER_INFO SEPARATE_STENCIL, PITCH / ARRAY_PITCH (>> 6), RB_STENCIL_BUFFER_BASE, RB_STENCIL_GMEM_BASE
//   MSAA              GRAS_SC_RAS_MSAA_CNTL, GRAS_SC_DEST_MSAA_CNTL, RB_RAS_MSAA_CNTL and RB_DEST_MSAA_CNTL (MSAA_DISABLE for one sample)
//   flags             RB_RENDER_CNTL FLAG_MRTS / FLAG_DEPTH clear (no UBWC targets), with the binning pass's FS_DISABLE left to the pass
//
// In GMEM mode a colour target's BUF_INFO describes its bin buffer: the format with TILE6_2 and swap WZYX (Formats.md section 2, "GMEM stores
// colour as TILE6_2 with swap WZYX"); in sysmem mode the system surface's tile mode and swap. The system addresses are written in both modes,
// the GMEM offsets in both (sysmem rendering does not read them). Targets past `colors` are written with format 0 and address 0, so that no stale
// target of another stream is drawn into.
//
// Decisions the document leaves open (status file, open gaps): unbound targets keep their registers zero; RB_RENDER_CNTL is written with
// CCUSINGLECACHELINESIZE 2 to match GRAS_SC_CNTL of the state restore (11.1), the other fields zero.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFormat.hpp"

namespace hardware::adreno_a6xx {

struct FramebufferColor {
  uint8_t format = formats::kNoFormat;   // fmt6 (the system surface's, which is also the bin buffer's)
  uint8_t swap = formats::swap::kWZYX;   // the system surface's
  uint8_t tile_mode = kTile6Linear;      // the system surface's level 0
  bool sint = false, uint = false;       // a pure-integer format (SP_PS_MRT COLOR_SINT / COLOR_UINT)
  bool srgb = false;
  uint64_t base = 0;                     // 64-byte aligned, below 2^49
  uint32_t pitch = 0;                    // bytes, a multiple of 64
  uint64_t array_pitch = 0;              // bytes, a multiple of 64, below 2^32
  uint32_t gmem_offset = 0;              // 4 KiB aligned
};

struct FramebufferDepth {
  uint8_t format = 0;                    // a6xx_depth_format: DEPTH6_16, DEPTH6_24_8 or DEPTH6_32
  uint64_t base = 0;
  uint32_t pitch = 0;
  uint64_t array_pitch = 0;
  uint32_t gmem_offset = 0;
};

struct FramebufferStencil {
  uint64_t base = 0;
  uint32_t pitch = 0;
  uint64_t array_pitch = 0;
  uint32_t gmem_offset = 0;
};

struct FramebufferInput {
  bool gmem = true;                      // GMEM (bin) rendering, else sysmem
  uint32_t colors = 0;                   // 0 .. 8
  FramebufferColor color[kMaxColorBuffers];
  bool has_depth = false;
  FramebufferDepth depth;
  bool has_stencil = false;              // a separate stencil plane (needs a depth buffer)
  FramebufferStencil stencil;
};

// 11.5 step 4. Refused (nothing appended): more than 8 targets, a colour or depth format outside its enum or kNoFormat, a misaligned or
// oversized base, pitch, array pitch or GMEM offset, a stencil plane without depth, sint and uint both set.
void emit_framebuffer(StreamWriter& out, const FramebufferInput& input);

// The RB_RENDER_CNTL value emit_framebuffer() writes (GmemPass::rb_render_cntl, restored after the binning pass).
uint32_t framebuffer_render_cntl();

}  // namespace hardware::adreno_a6xx
