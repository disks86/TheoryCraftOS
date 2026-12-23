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

// The frame geometry rules of V3D 4.2 and 7.1 (docs/Hardware/Broadcom/VideoCoreVIandVII.md sections 11.2 and 11.4 step 6.2, 11.7): the tile size
// chosen from the render targets, tiles per frame, the supertile configuration with its 256 limits, the 7.1 tile-buffer placement of each render
// target, the split of a clear colour over the Part1-3 packets, the 4.2 rule for when Part3 carries the UIF padded height, and the compute
// dispatch configuration (supergroups, CFG0-CFG5).
//
// The hardware computes the 4.2 tile size itself from the configuration packets, so these functions must agree with it: the driver uses them to
// count tiles and size the bin buffers (section 9.6).
#pragma once
#include <stdint.h>

namespace hardware::vc6_v3d {

// The "Internal BPP" enumeration: 0 = 32, 1 = 64, 2 = 128 bits per pixel.
enum class InternalBpp : uint8_t { Bpp32 = 0, Bpp64 = 1, Bpp128 = 2 };
constexpr uint32_t internal_bytes(InternalBpp bpp) { return 4u << static_cast<uint32_t>(bpp); }

inline constexpr uint32_t kMaxRenderTargets71 = 8, kMaxRenderTargets42 = 4;

struct TileSize {
  uint32_t width = 0, height = 0;
  uint32_t log2_width_code = 0, log2_height_code = 0;   // 7.1 config fields: 8 -> 0, 16 -> 1, 32 -> 2, 64 -> 3
  uint32_t index = 0;                                    // in the table 64x64, 64x32, 32x32, 32x16, 16x16, 16x8, 8x8
};

struct TileConfig {
  uint32_t render_targets = 1;                   // 1 .. 4 (4.2) or 1 .. 8 (7.1); 0 is taken as 1 (a depth-only pass still has a tile)
  InternalBpp bpp[kMaxRenderTargets71] = {};     // each target's internal bpp
  bool msaa = false;                             // 4x
  bool double_buffer = false;                    // cannot be combined with MSAA
};

// Section 11.2. False when the configuration is not possible (too many targets for the version, MSAA with double-buffering, or no entry fits).
[[nodiscard]] bool tile_size(uint32_t version, const TileConfig& config, TileSize* out);

struct FrameTiles {
  uint32_t tiles_x = 0, tiles_y = 0;
  uint32_t supertile_width = 1, supertile_height = 1;   // in tiles
  uint32_t frame_width_supertiles = 0, frame_height_supertiles = 0;
};
inline constexpr uint32_t kMaxSupertiles = 256;
// tiles_x = ceil(width / tile width), tiles_y likewise; then the supertile grows, in width and height alternately, until there are at most 256
// supertiles and neither frame dimension in supertiles is 256 or more (section 11.4 step 6.2 and section 16). False for a zero or oversize frame.
[[nodiscard]] bool frame_tiles(uint32_t width, uint32_t height, const TileSize& tile, uint32_t max_framebuffer, FrameTiles* out);

// 7.1: where each render target sits in the tile buffer (Render Target Part1): stride = tile width * bpp words / 2 (128-bit units, two pixel rows),
// base of target n = sum over the targets before it of tile height * stride / 8.
struct RenderTargetPlacement {
  uint32_t base = 0;
  uint32_t stride = 0;   // the packet stores stride - 1
};
[[nodiscard]] bool place_render_targets_71(const TileSize& tile, const TileConfig& config, RenderTargetPlacement* out, uint32_t count);

// The four 32-bit words of a clear colour split over the Part1, Part2 and Part3 packets (section 11.2 table). Fields are the packet fields' values.
struct ClearColorParts42 {
  uint32_t part1_low = 0;        // c0
  uint32_t part1_next24 = 0;     // c1 bits 23:0
  uint32_t part2_mid_low = 0;    // c1 bits 31:24 | c2 bits 23:0 << 8
  uint32_t part2_mid_high24 = 0; // c2 bits 31:24 | c3 bits 15:0 << 8
  uint32_t part3_high16 = 0;     // c3 bits 31:16
};
ClearColorParts42 split_clear_color_42(const uint32_t color[4]);
struct ClearColorParts71 {
  uint32_t part1_low = 0;        // c0
  uint64_t part2_40 = 0;         // c1 | c2 bits 7:0 << 32
  uint64_t part3_56 = 0;         // c2 bits 31:8 | c3 << 24
};
ClearColorParts71 split_clear_color_71(const uint32_t color[4]);
// Which of Part2/Part3 a target needs for its bpp (4.2 and 7.1 alike): 64 bpp Part2, 128 bpp Part2 and Part3.
constexpr bool needs_part2(InternalBpp bpp) { return bpp != InternalBpp::Bpp32; }
constexpr bool needs_part3(InternalBpp bpp) { return bpp == InternalBpp::Bpp128; }
// 4.2: a UIF render target whose padded height (UIF blocks) is at least 15 blocks more than the frame height rounded up to UIF blocks gets Part3 with the
// full padded height, whatever its bpp.
inline constexpr uint32_t kPart3PadThresholdBlocks = 15;
constexpr bool part3_carries_padded_height_42(uint32_t padded_height_ub, uint32_t frame_height, uint32_t uif_block_height) {
  const uint32_t frame_ub = (frame_height + uif_block_height - 1) / uif_block_height;
  return padded_height_ub >= frame_ub && padded_height_ub - frame_ub >= kPart3PadThresholdBlocks;
}

// --- 11.7 compute dispatch

struct ComputeDispatch {
  uint32_t groups[3] = {1, 1, 1};        // workgroups in x, y, z (1 .. 65535 each)
  uint32_t base[3] = {0, 0, 0};          // dispatch-base offsets (16 bits)
  uint32_t local_size[3] = {1, 1, 1};    // lx * ly * lz at most 256
  bool supergroups_allowed = true;       // the shader can be packed into supergroups
  bool has_barrier = false;              // limits a supergroup to half of qpus * threads batches
  uint32_t qpus = 8;                     // QPUs of the core
  uint32_t threads = 4;                  // threads per QPU the shader runs with (1, 2 or 4)
  uint32_t max_workgroups_per_supergroup = 16;   // the caller's shared-memory limit (1 .. 16)
  uint32_t shader_address = 0;           // 8-byte aligned
  uint32_t uniforms_address = 0;         // 4-byte aligned
  bool four_threads = false;             // CFG5 THREADING
  bool single_segment = false;           // CFG5 SINGLE_SEG
  bool propagate_nans = false;           // CFG5 PROPAGATE_NANS (4.2 only)
};

struct ComputeConfig {
  uint32_t cfg[7] = {};                  // QUEUED_CFG0 .. QUEUED_CFG6
  uint32_t workgroup_size = 0;
  uint32_t workgroups_per_supergroup = 0;
  uint32_t batches_per_supergroup = 0;
  uint64_t total_batches = 0;
  bool empty = false;                    // a workgroup count is 0: the job completes at once (section 10.6 step 1)
};

enum class ComputeError : uint8_t { None, BadSize, BadAddress, TooManyBatches };
const char* compute_error_name(ComputeError error);

// The supergroup size Mesa picks (section 11.7).
uint32_t choose_workgroups_per_supergroup(uint32_t workgroup_size, uint64_t total_workgroups, const ComputeDispatch& dispatch);
// CFG0-CFG6. `batch_count_field` is Vc6V3dFeatures::csd_cfg4_is_batch_count (7.1 rev 6 and later: CFG4 is the number itself, else minus 1).
[[nodiscard]] ComputeError compute_config(uint32_t version, bool batch_count_field, const ComputeDispatch& dispatch, ComputeConfig* out);
// Section 17.4, indirect CSD: CFG4 for counts (x, y, z) and a workgroup size: ceil(wg_size / 16) * x * y * z batches, minus 1 unless batch_count_field.
// False when a count is 0 or the result does not fit 32 bits.
[[nodiscard]] bool indirect_cfg4(uint32_t workgroup_size, uint32_t x, uint32_t y, uint32_t z, bool batch_count_field, uint32_t* out);

}  // namespace hardware::vc6_v3d
