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

// Clears (docs/Hardware/Qualcomm/AdrenoA2xx.md 11 "Clears"): one 3-vertex AUTO_INDEX RECTLIST with the solid-colour program over the helper buffer's
// positions, after the common clear state, in three forms:
//
//   A22x          CLEAR_COLOR, RB_COPY_CONTROL with DEPTH_CLEAR_ENABLE and the clear mask, RB_DEPTH_CLEAR, the index bounds, the stencil masks,
//                 A220_RB_LRZ_VSC_CONTROL 0x84 and VGT_VERTEX_REUSE_BLOCK_CNTL 0x28f around the draw, restored after it
//   A20x          the colour through PS C0, depth through the viewport Z offset, stencil through the reference; a CP_WAIT_FOR_IDLE after the draw
//   A20x fast     GMEM drawn as a 32-pixel-wide 4x MSAA surface of 1 KiB lines (colour and depth halves), one pass when colour and depth (with
//                 stencil) of the same size are cleared together, else one pass per buffer; afterwards the tile's screen scissor is reloaded from
//                 the helper buffer and the tile's surface registers rewritten
//
// The clears run in the tile IB, so the screen scissor and the surface registers of the tile are already set; the caller re-emits its own draw
// state afterwards. Arguments are checked and a refusal is recorded on the writer (BadArgument) with nothing appended.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxInternal.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxPackets.hpp"

namespace hardware::adreno_a2xx {

struct ClearRequest {
  bool color = false, depth = false, stencil = false;
  uint32_t color_rgba8 = 0;          // A22x CLEAR_COLOR: R8G8B8A8 (R in the low byte)
  uint32_t color_floats[4] = {};     // A20x PS C0: R, G, B, A as float bit patterns
  uint32_t depth_bits = 0;           // the depth value, a float in [0, 1]
  uint8_t stencil_value = 0;
  DepthFormat depth_format = DepthFormat::D24S8;
  uint32_t width = 0, height = 0;    // the framebuffer (window scissor and viewport), 1 .. 0x7fff
};

// RB_DEPTHCONTROL, RB_COLORCONTROL and PA_SU_SC_MODE_CNTL of the common clear state.
uint32_t clear_depth_control(bool depth, bool stencil);
uint32_t clear_color_control();
uint32_t clear_mode_control(bool msaa);
// A22x RB_COPY_CONTROL clear mask: 24/8: 0xe for depth, 0x1 for stencil (both 0xf); 16-bit depth: 0xf.
uint32_t a22x_clear_mask(DepthFormat format, bool depth, bool stencil);
// A22x RB_DEPTH_CLEAR: (depth x 0xffffff) << 8 | stencil for 24/8, depth x 0xffffffff for 16-bit (as Mesa computes it). Empty for a depth outside [0, 1].
[[nodiscard]] Optional<uint32_t> a22x_depth_clear_value(DepthFormat format, uint32_t depth_bits, uint8_t stencil);

// The plain clear of the chip's generation.
void emit_clear(StreamWriter& out, const ChipInfo& chip, const ClearRequest& request, const InternalPrograms& programs, uint32_t helper_address);

// --- The A20x fast clear ---
struct FastClearTile {
  uint32_t bin_w = 0, bin_h = 0;     // the full-size tile
  uint32_t color_cpp = 0;            // 0: no colour buffer; 2 or 4
  uint32_t depth_cpp = 0;            // 0: no depth buffer; 2 (D16) or 4 (D24S8)
  GmemTile gmem;                     // gmem_tile_layout(..., a20x_fast_clear = true)
  // The frame's per-tile values, written back after the passes.
  uint32_t surface_info = 0, color_info = 0, depth_info = 0;
};
// Whether the fast clear applies: A20x, and colour and/or depth (with stencil when the buffer is 24/8) cleared.
bool fast_clear_usable(const ChipInfo& chip, const ClearRequest& request, const FastClearTile& tile);
struct FastClearPass {
  uint32_t lines = 0;                // PA_SC_SCREEN_SCISSOR_BR.Y
  uint32_t color_base = 0, depth_base = 0;   // GMEM byte offsets (4 KiB aligned)
  uint32_t color_value = 0;          // written to the colour half (PS C0: its bytes / 255)
  uint32_t depth_value = 0;          // written to the depth half (Z offset (value >> 8) / 0xffffff, stencil reference value & 0xff)
};
// The colour value of the fast clear: 32-bit colour as it is, 16-bit colour duplicated into both halves (`packed_color` holds it in the low half).
constexpr uint32_t fast_clear_color_value(uint32_t packed_color, uint32_t cpp) { return cpp == 2 ? (packed_color & 0xFFFFu) * 0x10001u : packed_color; }
// The depth value: 16-bit (depth x 0xffff) duplicated, 24/8 (depth x 0xffffff) << 8 | stencil.
[[nodiscard]] Optional<uint32_t> fast_clear_depth_value(DepthFormat format, uint32_t depth_bits, uint8_t stencil);
// The passes (one or two) for `request` on `tile`; 0 when the fast clear does not apply.
uint32_t fast_clear_passes(const ClearRequest& request, const FastClearTile& tile, uint32_t packed_color, FastClearPass (&passes)[2]);
// The whole fast clear. `packed_color` is the colour in the colour buffer's format (R8G8B8A8, or the 16-bit pixel).
void emit_fast_clear_a20x(StreamWriter& out, const ChipInfo& chip, const ClearRequest& request, const FastClearTile& tile, uint32_t packed_color,
                          const InternalPrograms& programs, uint32_t helper_address);

}  // namespace hardware::adreno_a2xx
