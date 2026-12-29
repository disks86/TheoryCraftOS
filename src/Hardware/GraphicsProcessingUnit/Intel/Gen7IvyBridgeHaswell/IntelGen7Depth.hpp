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

// Depth, stencil and HiZ buffers (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 11 "Depth, stencil and HiZ buffers"):
//
//  - the binding: three PIPE_CONTROLs (depth stall; depth cache flush; depth stall), then 3DSTATE_DEPTH_BUFFER,
//    3DSTATE_HIER_DEPTH_BUFFER, 3DSTATE_STENCIL_BUFFER and 3DSTATE_CLEAR_PARAMS, always together; an absent buffer gets a null surface
//    type / zero address; the stencil pitch is twice the real one (IntelGen7Surface already gives it); Haswell's stencil enable bit;
//  - the HiZ buffer's layout: 16 bytes per 8 x 4 pixel block in Y tiles of 128 bytes x 32 rows holding 16 x 16 blocks, laid out like
//    the depth surface (one byte of pitch per pixel column, one row per two pixel rows);
//  - the clear value in the depth buffer's own format (3DSTATE_CLEAR_PARAMS DW1), from a float's bit pattern without floating point;
//  - the three HiZ operations (depth clear, depth resolve, HiZ resolve): the 3DSTATE_WM bit, the DEPTH_STENCIL_STATE and
//    COLOR_CALC_STATE they need, the rectangle (the whole level, right and bottom rounded up to 8 and 4 pixels), and the operation as a
//    whole: the binding for one layer with HiZ on, then the rectangle draw (IntelGen7RectDraw), then a depth-cache flush with a depth
//    stall so that the result is in memory before anything reads it (the flush after the draw is this driver's choice, not the
//    document's).
//
// When a level must be resolved (before sampling, CPU access, or rendering with HiZ off) and when HiZ must be re-derived is tracked by
// IntelGen7HizState, one record per level and layer.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7RectDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Surface.hpp"

namespace hardware::intel_gen7 {

struct HizLayout {
  uint32_t pitch = 0;       // bytes (a multiple of 128)
  uint32_t rows = 0;        // a multiple of 32
  uint64_t size = 0;        // pitch x rows
};
// The HiZ buffer of a depth surface planned by plan_surface (Y-tiled). BadArgument for another tiling or an empty layout.
[[nodiscard]] intel_mem::MemStatus plan_hiz(const SurfaceLayout& depth, HizLayout* out);

// The dimensions both buffers share (3DSTATE_DEPTH_BUFFER describes them even when only stencil is bound).
struct DepthView {
  SurfaceDim dim = SurfaceDim::D2;
  uint32_t width = 1, height = 1;      // level 0, logical pixels
  uint32_t depth = 1;                  // 3D: slices; arrays: layers (cubes: cubes, bound as 2D arrays of 6 x cubes faces)
  uint32_t lod = 0;                    // the level rendered
  uint32_t first_layer = 0;            // Minimum Array Element
  uint32_t layer_count = 1;            // Render Target View Extent + 1
};

struct DepthBuffer {
  bool present = false;
  uint32_t address = 0;                // 4 KiB aligned
  const SurfaceLayout* layout = nullptr;
  DepthFormat format = DepthFormat::D24UnormX8;
  uint8_t mocs = 0;
  bool write = true;
  bool hiz = false;                    // with the HiZ buffer below
  uint32_t hiz_address = 0;            // 4 KiB aligned
  HizLayout hiz_layout;
  uint8_t hiz_mocs = 0;
};

struct StencilBuffer {
  bool present = false;
  uint32_t address = 0;                // 4 KiB aligned
  const SurfaceLayout* layout = nullptr;   // W-tiled (hw_pitch is twice the real pitch)
  uint8_t mocs = 0;
  bool write = true;
};

struct DepthClearValue {
  uint32_t value = 0;                  // in the depth buffer's format (depth_clear_value)
  bool valid = false;
};

// A float's bit pattern as the clear value of `format`: D32_FLOAT unchanged; D24 and D16 as unsigned normalized values (clamped to
// [0, 1], NaN as 0, rounded to nearest).
uint32_t depth_clear_value(DepthFormat format, uint32_t float_bits);

inline constexpr uint32_t kDepthBindingDwords = 3 * IntelGen7PipeControl::kMaxCommands * pc::kDwords + 7 + 3 + 3 + 3;

// The binding group with its three PIPE_CONTROLs, all or nothing (NoSpace). BadArgument for a misaligned address, a depth buffer
// that is not Y-tiled or a stencil buffer that is not W-tiled, HiZ without a depth buffer, a value that does not fit its field.
[[nodiscard]] intel_mem::MemStatus emit_depth_binding(intel_mem::IntelMemCommandWriter& writer, IntelGen7PipeControl& pipe_control,
                                                      const Gen7Variant& variant, const DepthView& view, const DepthBuffer& depth,
                                                      const StencilBuffer& stencil, const DepthClearValue& clear);

enum class HizOp : uint8_t { DepthClear, DepthResolve, HizResolve };

struct HizOpState {
  uint32_t wm_bits = 0;                // the 3DSTATE_WM DW1 bit
  uint32_t depth_stencil[3] = {};      // DEPTH_STENCIL_STATE
  uint32_t color_calc[6] = {};         // COLOR_CALC_STATE (the stencil reference of a stencil clear)
  uint32_t x1 = 0, y1 = 0;             // the rectangle (0, 0)-(x1, y1)
};
// What the operation needs for a level of `level_width` x `level_height` pixels. A stencil clear (`stencil_mask` != 0) only goes with
// a depth clear: stencil test on, function ALWAYS, pass op REPLACE, the write mask, the reference value. BadArgument otherwise or for
// an empty level.
[[nodiscard]] intel_mem::MemStatus plan_hiz_op(HizOp op, uint32_t level_width, uint32_t level_height, uint8_t stencil_mask,
                                               uint8_t stencil_value, HizOpState* out);

// Where the operation's states and vertices were written (dynamic-state offsets, 64-byte aligned; a vertex buffer address).
struct HizOpPlacement {
  uint32_t depth_stencil_state = 0, color_calc_state = 0, blend_state = 0;
  uint32_t vertex_address = 0;
  uint8_t vertex_mocs = 0;
  bool gs_was_enabled = false;
};
inline constexpr uint32_t kHizOpMaxDwords = kDepthBindingDwords + kRectDrawMaxDwords + IntelGen7PipeControl::kMaxCommands * pc::kDwords;

// The operation on one layer of one level: the binding (HiZ on, the layer alone), the rectangle draw, the closing flush.
// `view.lod`/`view.first_layer` name the level and layer; the caller has written `state` (plan_hiz_op) and the vertices
// (rect_vertices) at `placement`. BadArgument when the depth buffer has no HiZ.
[[nodiscard]] intel_mem::MemStatus emit_hiz_op(intel_mem::IntelMemCommandWriter& writer, IntelGen7PipeControl& pipe_control,
                                               const Gen7Variant& variant, const ScratchTarget& scratch, uint32_t samples,
                                               const DepthView& view, const DepthBuffer& depth, const StencilBuffer& stencil,
                                               const DepthClearValue& clear, const HizOpState& state, const HizOpPlacement& placement);

// The resolve bookkeeping of section 11 for one depth surface: per level and layer, whether the depth buffer holds every value
// (else HiZ holds some that a resolve must write) and whether HiZ is valid.
class IntelGen7HizState {
 public:
  static constexpr uint32_t kMaxSlices = 2048;
  // BadArgument for no levels, more than kMaxSurfaceLevels or a slice count over kMaxSlices (records are levels x slices bits).
  [[nodiscard]] intel_mem::MemStatus reset(uint32_t levels, uint32_t slices);

  // Rendered with HiZ on, or fast-cleared: the depth buffer misses values until a depth resolve.
  void rendered_with_hiz(uint32_t level, uint32_t slice);
  // Written without HiZ (a draw with HiZ off, a blit, the CPU): HiZ is stale until a HiZ resolve.
  void written_without_hiz(uint32_t level, uint32_t slice);
  void resolved_depth(uint32_t level, uint32_t slice);   // after a depth resolve
  void resolved_hiz(uint32_t level, uint32_t slice);     // after a HiZ resolve
  // The operation a use needs first (false when none): sampling, CPU access and rendering with HiZ off need a depth resolve;
  // rendering with HiZ on needs a HiZ resolve.
  enum class Use : uint8_t { Sample, CpuAccess, RenderWithoutHiz, RenderWithHiz };
  [[nodiscard]] bool needs(uint32_t level, uint32_t slice, Use use, HizOp* op) const;

 private:
  [[nodiscard]] bool index(uint32_t level, uint32_t slice, uint32_t* bit) const;
  uint32_t levels_ = 0, slices_ = 0;
  // Bit per (level, slice): set when the depth buffer needs a resolve / when HiZ is stale.
  uint64_t needs_depth_resolve_[(kMaxSurfaceLevels * kMaxSlices + 63) / 64] = {};
  uint64_t hiz_stale_[(kMaxSurfaceLevels * kMaxSlices + 63) / 64] = {};
};

}  // namespace hardware::intel_gen7
