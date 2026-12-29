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

// Memory layouts of the A8xx 3D path. docs/Hardware/Qualcomm/AdrenoA8xx.md section 11 changes the GMEM facts of A7xx (generation parameters:
// GMEM size, CCU count, tile alignment and maximum tile size per device, the GEN1/GEN2 CCU cache sizes, the VPC cache classes) and keeps the
// surface rules of A6xx (AdrenoA6xx.md 9.4, 9.5, 11.3), which A7xx took unchanged:
//
//   surface_layout()      9.4 for the two kinds the 3D device uses: linear surfaces with mip levels (pitch alignment 2^(cpp_shift + 6) on
//                         every level, base 64 bytes) and single-level TILE6_3 depth or stencil surfaces ("tile all": the hardware has no
//                         linear depth/stencil; height aligned to 16 rows, 32 for 1 byte per pixel; base 4096). The CPU only addresses linear
//                         surfaces (linear_offset()); a depth or stencil surface is never read or written by the CPU.
//   gmem_cache_layout()   the CCU colour and depth caches and the three VPC caches (attribute, position, BV position) in GMEM, for GMEM or
//                         sysmem rendering. Section 11 gives their per-CCU sizes; their places (from the top of GMEM down: BV position,
//                         attribute, position, colour, depth, each num_ccu times its size) are a fact the document leaves open, taken from
//                         Mesa's fd6_gmem_cache.h (status file, open gaps). The space below the depth cache is free for bins.
//   gmem_layout()         11.3 steps 1-3 with the device's tile alignment and maxima: the bin size and count of a pass and where each
//                         attachment's bin sits (bases aligned to num_ccu * 4 KiB, colours in order, then depth, then the separate stencil).
//
// Pure functions: no device access, usable from any thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxUserInfo.hpp"

namespace hardware::adreno_a8xx {

enum class LayoutStatus : uint8_t {
  Ok,
  BadArgument,   // a zero size, an unsupported bytes-per-pixel, more levels than the size allows, a mip-mapped depth surface
  TooLarge,      // a size that overflows 32-bit pitches or the 64-bit total
  NoFit,         // gmem_layout: no bin size fits the usable GMEM within the device's tile limits; gmem_cache_layout: the caches exceed GMEM
};
const char* layout_status_name(LayoutStatus status);

inline constexpr uint32_t kMaxSurfaceLevels = 15;   // the descriptor's MIPLVLS holds levels - 1 in 4 bits
inline constexpr uint32_t kTiledBaseAlign = 4096, kLinearBaseAlign = 64;

struct SurfaceInput {
  uint32_t width = 0, height = 0;
  uint32_t bytes_per_pixel = 0;   // 1, 2, 4, 8 or 16
  uint32_t levels = 1;
  bool depth_stencil = false;     // a TILE6_3 "tile all" depth or stencil surface (one level)
};

struct SurfaceLevel {
  uint32_t width = 0, height = 0;   // pixels
  uint64_t offset = 0;              // from the surface base
  uint32_t pitch = 0;               // bytes per row
  uint32_t rows = 0;                // the rows the level holds
  uint64_t size = 0;                // pitch * rows
};

struct SurfaceLayout {
  uint32_t cpp = 0;
  uint32_t cpp_shift = 0;           // log2 of cpp
  uint32_t pitchalign = 0;          // pitches are multiples of 2^(pitchalign + 6)
  uint32_t levels = 0;
  uint8_t tile_mode = 0;            // TILE6_LINEAR or TILE6_3
  uint32_t base_align = kLinearBaseAlign;
  SurfaceLevel level[kMaxSurfaceLevels];
  uint64_t size = 0;                // every level
  // The descriptor's MIN_LINE_OFFSET input: log2 of the pitch alignment in bytes.
  uint32_t pitch_align_log2() const { return pitchalign + 6; }
};

[[nodiscard]] LayoutStatus surface_layout(const SurfaceInput& input, SurfaceLayout* out);

// The byte offset of pixel (x, y) of `level` from the surface base (linear surfaces only). False outside the surface or for a tiled one.
[[nodiscard]] bool linear_offset(const SurfaceLayout& layout, uint32_t level, uint32_t x, uint32_t y, uint64_t* offset);

// --- GMEM ---------------------------------------------------------------------------------------------------------------------------------

struct GmemCacheLayout {
  uint32_t color_offset = 0, color_bytes = 0, color_fraction = 0;   // RB_CCU_CACHE_CNTL COLOR_OFFSET (bytes) and COLOR_CACHE_SIZE
  uint32_t depth_offset = 0, depth_bytes = 0, depth_fraction = 0;
  uint32_t attr_offset = 0, attr_size = 0;       // VPC_ATTR_BUF_GMEM_BASE / _SIZE (the size register takes the per-CCU size)
  uint32_t pos_offset = 0, pos_size = 0;         // VPC_POS_BUF_GMEM_BASE / _SIZE
  uint32_t bv_pos_offset = 0, bv_pos_size = 0;   // VPC_BV_POS_BUF_GMEM_BASE / _SIZE
  uint32_t free_bytes = 0;                       // GMEM below the lowest cache (the depth cache)
};

// The a6xx_ccu_cache_size value of a section 11 fraction: FULL 0; EIGHTH and THREE_QUARTER both 3 (the Enums companion gives the two A8xx names
// the same value).
uint32_t ccu_fraction_value(CcuFraction fraction);

// `gmem`: the GMEM-mode placement (else sysmem). `gmem_bytes`: the GMEM of the enabled slices.
[[nodiscard]] LayoutStatus gmem_cache_layout(const UserDevice& device, uint32_t gmem_bytes, bool gmem, GmemCacheLayout* out);

// RB_CCU_CACHE_CNTL: COLOR_OFFSET and DEPTH_OFFSET are full offsets >> 12 (section 11: no separate high part on A8xx), 14 bits each. False for an
// offset that is not 4 KiB aligned or does not fit.
[[nodiscard]] bool rb_ccu_cache_cntl(const GmemCacheLayout& layout, uint32_t* value);

inline constexpr uint32_t kMaxGmemBuffers = 10;   // 8 colour, depth, stencil

struct GmemInput {
  uint32_t width = 0, height = 0;               // the render area: the whole framebuffer (A6xx 11.3)
  uint32_t buffer_cpp[kMaxGmemBuffers] = {};    // bytes per pixel of each attachment in GMEM order (colours, depth, stencil)
  uint32_t buffers = 0;
  uint32_t usable_bytes = 0;                    // GmemCacheLayout::free_bytes of the GMEM-mode placement
};

struct GmemLayout {
  uint32_t bin_w = 0, bin_h = 0;
  uint32_t nbins_x = 0, nbins_y = 0;
  uint32_t base[kMaxGmemBuffers] = {};          // GMEM offset of each buffer's bin
  uint32_t end = 0;                             // first byte past the last buffer
  uint32_t page_align = 0;                      // num_ccu * 4 KiB
  uint32_t bins() const { return nbins_x * nbins_y; }
};

[[nodiscard]] LayoutStatus gmem_layout(const UserDevice& device, const GmemInput& input, GmemLayout* out);

}  // namespace hardware::adreno_a8xx
