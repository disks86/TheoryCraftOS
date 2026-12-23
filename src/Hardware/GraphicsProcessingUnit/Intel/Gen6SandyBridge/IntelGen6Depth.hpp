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

// Depth, stencil and HiZ on Sandy Bridge (docs/Hardware/Intel/Gen6SandyBridge.md section 11.7):
//
//  - the four buffer commands, always together and in order (3DSTATE_DEPTH_BUFFER, 3DSTATE_STENCIL_BUFFER, 3DSTATE_HIER_DEPTH_BUFFER,
//    3DSTATE_CLEAR_PARAMS) after the preamble and the depth stall / depth cache flush / depth stall triple; HiZ and separate stencil
//    enabled together; the stencil and HiZ base addresses moved to the level for LOD > 0;
//  - the depth clear value as the raw bits of the buffer's format;
//  - the rules of a fast depth clear (whole level, not D16 with a width that is not a multiple of 16);
//  - `HizTracker`: per level and layer, whether the depth buffer and the HiZ buffer hold valid data, and which resolve an access needs.
// The HiZ operations themselves are rectangle draws (IntelGen6Blit3d.hpp).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Layout.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Render.hpp"

namespace hardware::intel_gen6 {

// The buffers bound for a draw. Each layout pointer may be null (absent). A depth buffer needs its HiZ buffer (Mesa always uses the pair,
// and the hardware wants HiZ and separate stencil enabled together); a stencil buffer may stand alone.
struct DepthBinding {
  const SurfaceLayout* depth = nullptr;     // usage Depth, Y-tiled
  uint64_t depth_address = 0;
  const SurfaceLayout* hiz = nullptr;       // usage HiZ, same size as the depth buffer
  uint64_t hiz_address = 0;
  const SurfaceLayout* stencil = nullptr;   // usage Stencil, W-tiled, same size as the depth buffer when both exist
  uint64_t stencil_address = 0;
  uint32_t level = 0;
  uint32_t base_layer = 0, layers = 1;      // 3D: slices
  float clear_value = 1.0f;                 // 0 to 1
};

// The raw bits 3DSTATE_CLEAR_PARAMS takes: float bits for D32_FLOAT, value * (2^24 - 1) for D24, value * 65535 for D16 (rounded, the
// value clamped to 0..1 for the normalised formats).
uint32_t depth_clear_bits(DepthFormat format, float value);

// Preamble, the depth stall / depth cache flush / depth stall triple, then the four commands.
inline constexpr uint32_t kDepthBuffersDwords = kPreambleDwords + 3 * 4 + 7 + 3 + 3 + 2;
[[nodiscard]] intel_mem::MemStatus emit_depth_buffers(intel_mem::IntelMemCommandWriter& w, const DepthBinding& binding, uint64_t scratch);

// Whether a depth clear of the rectangle (x0, y0) to (x1, y1) (exclusive maxima, in pixels) of `level` may be a HiZ fast clear: it covers
// the whole level, and the buffer is not D16_UNORM with a level width that is not a multiple of 16.
bool fast_depth_clear_allowed(const SurfaceLayout& depth, uint32_t level, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1);

// The state of one depth buffer's levels and layers (11.7). A new buffer starts with both valid (its content is undefined). Owned by the
// thread that builds the batches using the buffer (a resource is bound by one context at a time).
class HizTracker {
 public:
  enum class Need : uint8_t { None, DepthResolve, HizResolve };
  static constexpr uint32_t kMaxLayers = PipelineLimits::kMaxArrayLayers;

  // False for more than 14 levels or 512 layers (a cube counts its six faces).
  [[nodiscard]] bool init(uint32_t levels, uint32_t layers);

  // A fast clear set HiZ to "cleared" (the depth buffer itself was not written), or rendering with HiZ left it ahead of the depth buffer.
  void depth_cleared(uint32_t level, uint32_t layer, uint32_t count = 1) { mark(level, layer, count, false, true); }
  void rendered_with_hiz(uint32_t level, uint32_t layer, uint32_t count = 1) { mark(level, layer, count, false, true); }
  // The depth buffer was written without HiZ (CPU, blitter, a draw with HiZ off): HiZ is stale.
  void written_without_hiz(uint32_t level, uint32_t layer, uint32_t count = 1) { mark(level, layer, count, true, false); }
  void depth_resolved(uint32_t level, uint32_t layer, uint32_t count = 1) { mark(level, layer, count, true, true); }
  void hiz_resolved(uint32_t level, uint32_t layer, uint32_t count = 1) { mark(level, layer, count, true, true); }

  // Texturing or CPU access needs the depth buffer valid; rendering with HiZ needs HiZ valid.
  Need for_sampling(uint32_t level, uint32_t layer) const;
  Need for_hiz_rendering(uint32_t level, uint32_t layer) const;
  bool depth_valid(uint32_t level, uint32_t layer) const { return bit(depth_valid_, level, layer); }
  bool hiz_valid(uint32_t level, uint32_t layer) const { return bit(hiz_valid_, level, layer); }

 private:
  static constexpr uint32_t kWords = kMaxLayers / 64u;
  bool bit(const uint64_t (&set)[kMaxLevels][kWords], uint32_t level, uint32_t layer) const;
  void mark(uint32_t level, uint32_t layer, uint32_t count, bool depth, bool hiz);

  uint64_t depth_valid_[kMaxLevels][kWords] = {};
  uint64_t hiz_valid_[kMaxLevels][kWords] = {};
  uint32_t levels_ = 0, layers_ = 0;
};

}  // namespace hardware::intel_gen6
