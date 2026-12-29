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

// Fast colour clear and multisample control surfaces (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 11 "Fast colour clear and
// multisample control surfaces (MCS)"):
//
//  - which surfaces get an MCS and its layout: multisampled colour (4x: 1 byte per pixel, 8x: 4 bytes, one level, every layer, Y
//    tiles; not for signed-integer formats) and single-sampled fast-clear targets (1 bit per block; formats of 32, 64 or 128 bits with
//    the Formats companion's "Fast clear" column, X or Y tiling, one level, one layer; the block, alignment and scale table, Haswell's
//    doubled alignment);
//  - the MCS fields of RENDER_SURFACE_STATE: DW6 (enable, pitch in tiles minus 1, page address) and the clear colour bits of DW7
//    (one per channel, so only channels of exactly 0 or 1; integer formats refused);
//  - the rectangles of a fast clear (single-sampled table, or 16 x 4 / 4 x 4 alignment and 8, 2 / 2, 2 scale for 4x / 8x) and of a
//    resolve (the whole surface, rounded up to and divided by the resolve factors);
//  - the MCS's initial contents (all ones for a multisampled surface: "fast-cleared"; zero for a fast-clear MCS: no block is clear);
//  - the operations themselves: a rectangle draw (IntelGen7RectDraw) to render target 0 with its MCS enabled, the pixel shader writing a
//    constant colour, blending off, every channel written, clamping to the render target format, with the fast clear or resolve bit of
//    3DSTATE_PS, then a render-target flush with a CS stall so that later reads see the result (the closing flush is this driver's
//    choice; the document does not name one).
//
// IntelGen7FastClearState keeps, per surface, whether blocks are marked clear and with which colour, and says when a resolve is due
// (before sampling, scan-out, CPU reads, or rendering through a surface state without the MCS or with another clear colour).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7RectDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Surface.hpp"

namespace hardware::intel_gen7 {

enum class McsKind : uint8_t { FastClear, Multisample };

struct McsPlan {
  McsKind kind = McsKind::FastClear;
  uint32_t samples = 1;
  uint32_t block_width = 0, block_height = 0;     // fast clear: the pixels one bit covers
  uint32_t align_width = 0, align_height = 0;     // the fast-clear rectangle's alignment
  uint32_t scale_x = 0, scale_y = 0;              // its divisors
  uint32_t resolve_x = 0, resolve_y = 0;          // the resolve's divisors (fast clear only)
  uint32_t pitch = 0;                             // bytes, a multiple of 128 (one Y tile)
  uint32_t rows = 0;                              // a multiple of 32
  uint64_t size = 0;
  uint8_t initial_byte = 0;                       // what a newly allocated MCS is filled with
};

// The MCS of a colour surface planned by plan_surface. Unsupported when the surface cannot have one (the rules above); BadArgument
// for a layout that does not belong to the description.
[[nodiscard]] intel_mem::MemStatus plan_mcs(const Gen7Variant& variant, const SurfaceDesc& desc, const SurfaceLayout& layout,
                                            McsPlan* out);

// RENDER_SURFACE_STATE DW6 with the MCS bound (`mcs_address` 4 KiB aligned). BadArgument for a misaligned address or a pitch that
// does not fit the field.
[[nodiscard]] intel_mem::MemStatus mcs_surface_dw6(const McsPlan& plan, uint32_t mcs_address, uint32_t* dw6);

// The clear colour bits of RENDER_SURFACE_STATE DW7 for a colour given as four float bit patterns (red, green, blue, alpha). False
// when it cannot be fast cleared: a channel that is not exactly 0.0 or 1.0, an integer format, or a format that has no fast clear.
[[nodiscard]] bool fast_clear_color(const Gen7Variant& variant, uint16_t format, const uint32_t (&rgba_bits)[4], uint32_t* dw7_bits);

struct ClearRect {
  uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};
// The fast-clear rectangle for the pixels (x0, y0)-(x1, y1): left / top rounded down and right / bottom up to the alignment, then
// divided by the scale. BadArgument for an empty rectangle.
[[nodiscard]] intel_mem::MemStatus fast_clear_rect(const McsPlan& plan, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, ClearRect* out);
// The resolve rectangle of a single-sampled surface of `width` x `height` pixels. BadArgument for a multisampled MCS (it is not
// resolved in place) or an empty surface.
[[nodiscard]] intel_mem::MemStatus resolve_rect(const McsPlan& plan, uint32_t width, uint32_t height, ClearRect* out);

// The BLEND_STATE entry of the colour operations: blending off, every channel written, pre- and post-blend clamping to the render
// target's format.
void color_op_blend_state(uint32_t (&entry)[2]);

// Where the colour operation's states, vertices and pixel shader are.
struct ColorOpPlacement {
  uint32_t depth_stencil_state = 0, color_calc_state = 0, blend_state = 0;   // dynamic-state offsets, 64-byte aligned
  uint32_t vertex_address = 0;
  uint8_t vertex_mocs = 0;
  uint32_t ps_kernel = 0;            // the constant-colour shader (instruction-base offset, 64-byte aligned)
  uint32_t ps_binding_table = 0;     // with render target 0's surface state (MCS enabled)
  uint32_t ps_binding_entries = 1;
  uint32_t ps_grf_start = 0;
  ConstantRange ps_constants;        // the colour (length 0: the shader has it)
  uint8_t constant_mocs = 0;
  bool gs_was_enabled = false;
};
inline constexpr uint32_t kColorOpMaxDwords = kRectDrawMaxDwords + IntelGen7PipeControl::kMaxCommands * pc::kDwords;

// The fast clear of `rect` (from fast_clear_rect) or the resolve of the surface (from resolve_rect), with the closing flush; all or
// nothing (NoSpace). BadArgument from the rectangle draw's checks (no pixel shader, a bad pointer, a bad sample count).
[[nodiscard]] intel_mem::MemStatus emit_fast_clear(intel_mem::IntelMemCommandWriter& writer, IntelGen7PipeControl& pipe_control,
                                                   const Gen7Variant& variant, const ScratchTarget& scratch, const McsPlan& plan,
                                                   const ClearRect& rect, const ColorOpPlacement& placement);
[[nodiscard]] intel_mem::MemStatus emit_resolve(intel_mem::IntelMemCommandWriter& writer, IntelGen7PipeControl& pipe_control,
                                                const Gen7Variant& variant, const ScratchTarget& scratch, const McsPlan& plan,
                                                const ClearRect& rect, const ColorOpPlacement& placement);

// The fast-clear state of one single-sampled surface with an MCS.
class IntelGen7FastClearState {
 public:
  enum class Use : uint8_t { Sample, Scanout, CpuRead, RenderWithMcs, RenderWithoutMcs };
  // After a fast clear with `dw7_bits` (fast_clear_color).
  void fast_cleared(uint32_t dw7_bits) {
    clear_blocks_ = true;
    color_ = dw7_bits;
  }
  void resolved() { clear_blocks_ = false; }
  // Whether `use` needs a resolve first. RenderWithMcs with `dw7_bits`: a surface state with another clear colour needs one.
  [[nodiscard]] bool needs_resolve(Use use, uint32_t dw7_bits = 0) const {
    if (!clear_blocks_) return false;
    return use != Use::RenderWithMcs || dw7_bits != color_;
  }
  bool has_clear_blocks() const { return clear_blocks_; }
  uint32_t color() const { return color_; }

 private:
  bool clear_blocks_ = false;
  uint32_t color_ = 0;
};

}  // namespace hardware::intel_gen7
