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

// GMEM use of an Adreno A6xx render pass (docs/Hardware/Qualcomm/AdrenoA6xx.md 9.5, 11.3, 11.4): where the CCU colour and depth caches sit
// (RB_CCU_CNTL in sysmem and GMEM mode), how much GMEM the bin buffers may use, the bin layout (bin size, bin counts, buffer offsets at the
// GMEM page alignment num_ccu x 4 KiB) and the VSC pipe assignment, and whether hardware binning is used.
//
// Points the document leaves open, decided here (status file): the sysmem depth cache uses the FULL size (no property gives a sysmem
// fraction); a planar YUV target's UV buffer follows colour buffer 0; when the retry rule of 11.3 step 2 would grow a dimension that is
// already at its minimum bin size the other dimension grows, and the layout fails when both are at the minimum; CONCURRENT_RESOLVE is the
// caller's (no table property names it); a GMEM-mode cache offset that the formula of 11.4 puts inside a 4 KiB page is rounded down to the
// page, the unit of the RB_CCU_CNTL offset fields.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxTables.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a6xx {

inline constexpr uint32_t kMaxColorBuffers = 8;
inline constexpr uint32_t kMaxVscPipes = 32;
inline constexpr uint32_t kGmemPageBytes = 4096;   // times num_ccu: the bin buffer alignment
inline constexpr uint32_t kUnboundColorCpp = 4;

// The device-table values the GMEM code reads (Tables.md section 3).
struct GmemDevice {
  uint32_t gmem_bytes = 0;
  uint32_t num_ccu = 1;
  uint32_t tile_align_w = 32, tile_align_h = 16;
  uint32_t tile_max_w = 1024, tile_max_h = 1024;
  uint32_t vsc_pipes = 32;
  uint32_t color_cache_per_ccu = 0, depth_cache_per_ccu = 0;   // sysmem_per_ccu_*_cache_size
  uint8_t gmem_color_fraction = tables::kCcuFractionQuarter, gmem_depth_fraction = tables::kCcuFractionQuarter;
  bool gmem_fast_clear = false;
};
GmemDevice gmem_device(const tables::DeviceParams& params, const tables::DeviceProperties& properties);

// ---- 11.4 CCU placement ----
enum class CcuMode : uint8_t { Sysmem, Gmem };
struct CcuPlacement {
  uint32_t color_offset = 0, depth_offset = 0;
  uint32_t color_size = 0, depth_size = 0;        // bytes the caches occupy (size / 2^fraction)
  uint8_t color_fraction = 0, depth_fraction = 0; // a6xx_ccu_cache_size
  uint32_t rb_ccu_cntl = 0;
};
// False when the caches do not fit in GMEM (a device row with inconsistent sizes).
[[nodiscard]] bool ccu_placement(const GmemDevice& device, CcuMode mode, bool concurrent_resolve, CcuPlacement* out);

// How much of GMEM the bin buffers may use (11.4): all of it when bins are written back only with CCU_RESOLVE events; below the colour cache
// when the pass writes memory through the CCU while bins are live; below the depth cache too when depth/stencil is resolved through the CCU.
enum class GmemUse : uint8_t { Full, AvoidColorCache, AvoidCcu };
[[nodiscard]] bool usable_gmem(const GmemDevice& device, GmemUse use, uint32_t* bytes);

// ---- 11.3 bin layout ----
struct BinRequest {
  uint32_t width = 0, height = 0;
  ArrayView<const uint32_t> color_cpp;   // per colour slot, bytes x samples; 0: unbound (counts kUnboundColorCpp)
  uint32_t depth_cpp = 0;                // 0: no depth buffer
  uint32_t stencil_cpp = 0;              // 0: no separate stencil buffer
  bool yuv_two_plane = false;            // colour 0 is a two-plane YUV target and the only colour buffer
  uint32_t usable_gmem = 0;
  bool has_draws = true;
};

struct VscPipe {
  uint32_t x = 0, y = 0, w = 0, h = 0;   // in bins
  uint32_t config = 0;                   // VSC_PIPE_CONFIG[i]
};

struct BinLayout {
  uint32_t bin_w = 0, bin_h = 0;
  uint32_t nbins_x = 0, nbins_y = 0;
  uint32_t buffers = 0;                  // colour buffers (+ UV), then depth, then stencil
  uint32_t buffer_offset[kMaxColorBuffers + 3] = {};
  uint32_t buffer_bytes[kMaxColorBuffers + 3] = {};
  uint32_t color_buffers = 0;
  uint32_t uv_buffer = 0xffffffffu, depth_buffer = 0xffffffffu, stencil_buffer = 0xffffffffu;   // indices, or ~0
  uint32_t end = 0;                      // end of the last buffer
  uint32_t tpp_x = 0, tpp_y = 0;         // bins per pipe
  uint32_t pipes = 0;
  VscPipe pipe[kMaxVscPipes];
  bool binning = false;
};

enum class BinError : uint8_t { None, BadRequest, TooLarge, DoesNotFit };
// 11.3 steps 1-5. `out` is written only on success.
[[nodiscard]] BinError bin_layout(const GmemDevice& device, const BinRequest& request, BinLayout* out);

}  // namespace hardware::adreno_a6xx
