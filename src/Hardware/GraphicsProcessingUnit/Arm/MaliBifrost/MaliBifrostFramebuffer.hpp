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

// The framebuffer descriptor of a render pass and its fragment job (docs/Hardware/Arm/MaliBifrost.md section 11 "Framebuffer descriptor"): tile size
// selection, the Framebuffer Parameters, the ZS / CRC extension (depth, stencil and the transaction-elimination descriptor), one Render Target
// descriptor per target (linear, u-interleaved or AFBC, with the clear colour), the CRC and empty-tile rules, clean-tile writes, issue TSIX-2033, and the
// tagged framebuffer pointer of the fragment job.
//
//   FramebufferRequest request;  request.arch = 7;  request.width = 1920;  request.height = 1080;  ... request.colors[0] = target; request.color_count = 1;
//   FramebufferPlan plan;
//   if (plan_framebuffer(request, &plan) != FramebufferError::None) ...
//   if (plan.zero_crc_buffer) ... zero the chosen target's CRC buffer (v7, CPU-visible) before the job runs ...
//   uint64_t pointer = 0;
//   if (write_framebuffer(memory.subview(0, plan.descriptor_bytes), va, request, plan, &pointer) != FramebufferError::None) ...
//   if (!write_fragment_job(job, fragment_job_header(), request, pointer)) ...
//   ... after the pass: target n's CRC buffer holds valid checksums iff plan.crc_valid_after[n] ...
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostImageLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostJobs.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_bifrost {

inline constexpr uint32_t kMaxRenderTargets = 8;
inline constexpr uint32_t kMaxTilePixels = 256;                 // 16 x 16, the Bifrost maximum
inline constexpr uint32_t kCrcTileSide = 16;                    // CRC only with 16 x 16 tiles
inline constexpr uint32_t kV6CrcWriteBudget = 1600;             // v6 with several targets: the targets' write size per tile
inline constexpr uint32_t kColorBufferAllocationUnit = 1024;
inline constexpr uint32_t kFramebufferAlignment = 64;
inline constexpr uint32_t kTileShift = 4;                       // tile coordinates are pixel coordinates >> 4

// --- Tile size selection (steps 1 to 6).
struct TileTarget {
  const FormatInfo* format = nullptr;   // null: a missing target (it still takes 4 bytes per sample)
};
struct TileSizeChoice {
  uint32_t pixels = 0;                  // a power of two, 1 to 256
  uint32_t width = 0, height = 0;       // pixels = width x height, width = 2^ceil(log2(pixels) / 2)
  uint32_t color_bytes_per_pixel = 0;   // sum over the targets of tile-buffer bytes per sample x samples
  uint32_t color_buffer_allocation = 0; // color bytes per pixel x pixels, rounded up to 1024
};
// `color_budget` / `depth_budget`: the model's colour and depth tile-buffer bytes (MaliBifrostModel ModelData). `downscaling`: the pass writes to a
// smaller target than it renders (only v7 treats it). False for no target, more than eight, a target that is not renderable, zero samples or a
// budget too small for one pixel.
[[nodiscard]] bool select_tile_size(uint32_t arch, uint32_t color_budget, uint32_t depth_budget, ArrayView<const TileTarget> targets, uint32_t samples,
                                    bool downscaling, TileSizeChoice* out);

// --- The targets of a pass.
struct ColorTarget {
  const FormatInfo* format = nullptr;   // null: an unused slot (described as RGBA8, dithered, written nowhere)
  ImageLayout layout = ImageLayout::Linear;
  AfbcMode afbc;
  uint32_t samples = 1;                 // the image's samples: the pass's count, or 1 for a multisampled pass resolved on writeback
  // Linear and u-interleaved: the surface of the level and layer, its row stride and the stride between samples.
  uint64_t base = 0;
  uint32_t row_stride = 0;
  uint32_t surface_stride = 0;
  // AFBC: the header area, the body, and the superblocks per header row (LevelLayout::afbc_superblocks_x).
  uint64_t afbc_header = 0, afbc_body = 0;
  uint32_t afbc_row_superblocks = 0;
  bool write = true;                    // write the tile back (Write Enable)
  bool dithered = false;
  bool clear = false;                   // cleared at the start of the pass
  uint32_t clear_words[4] = {};         // the RT Clear words (pack_clear_color)
  // Transaction elimination: the target's CRC buffer (CrcLayout after level 0), whether it holds checksums of the current contents, and whether the
  // CPU can write it (v7 then zero-fills a buffer that is not valid).
  uint64_t crc_base = 0;
  uint32_t crc_row_stride = 0;
  bool crc_valid = false;
  bool crc_cpu_visible = false;
};

enum class DepthFormat : uint8_t { D16, D24X8, D24S8, D32 };
struct DepthStencilTarget {
  bool depth = false;
  DepthFormat format = DepthFormat::D32;
  ImageLayout layout = ImageLayout::Linear;   // AFBC only for D24S8 / D24X8 without a separate stencil target
  uint32_t samples = 1;
  uint64_t base = 0;                    // AFBC: the header
  uint32_t row_stride = 0;
  uint32_t surface_stride = 0;
  uint64_t afbc_body = 0;
  uint32_t afbc_row_superblocks = 0;
  bool depth_clear = false;
  uint32_t depth_clear_bits = 0x3F800000u;   // binary32
  bool depth_write = true;
  bool depth_preload = false;           // read the depth back into the tile buffer (not with a clear)
  // A separate S8 stencil plane (D32 / D16 depth), or the stencil of D24S8.
  bool stencil = false;
  bool separate_stencil = false;
  ImageLayout stencil_layout = ImageLayout::Linear;
  uint64_t stencil_base = 0;
  uint32_t stencil_row_stride = 0;
  uint32_t stencil_surface_stride = 0;
  bool stencil_clear = false;
  uint8_t stencil_clear_value = 0;
  bool stencil_write = true;
  bool stencil_preload = false;
};

// Pre Post Frame Shader Mode values (desc::common::pre_post_frame_shader_mode).
struct FrameShaders {
  uint32_t pre_frame0 = 0, pre_frame1 = 0, post_frame = 0;
  uint64_t dcds = 0;                    // the Frame Shader DCDs array (64-byte aligned; required when any mode is not Never)
};

struct FramebufferRequest {
  uint32_t arch = 7;
  uint32_t color_tile_buffer_bytes = 0, depth_tile_buffer_bytes = 0;   // ModelData
  uint32_t width = 0, height = 0;       // the render area's size (1 to 65536)
  // The bounding box drawn in pixels, inclusive (a pass covering everything: 0, 0, width - 1, height - 1).
  uint32_t min_x = 0, min_y = 0, max_x = 0, max_y = 0;
  uint32_t samples = 1;                 // 1, 4, 8 or 16 (the patterns of "Sample positions")
  bool downscaling = false;
  uint64_t sample_positions = 0;        // the sample-position buffer (write_sample_positions); the pattern's block is used
  uint64_t tiler_context = 0;           // the pass's Tiler Context
  FrameShaders frame_shaders;
  ColorTarget colors[kMaxRenderTargets];
  uint32_t color_count = 1;             // 1 to 8 (a pass without colour has one unused slot)
  DepthStencilTarget zs;
};

enum class FramebufferError : uint8_t {
  None,
  BadArguments,     // sizes, bounds, sample count, target count, alignment of an address, a missing address
  BadTarget,        // a colour target's format or layout cannot be a render target here, a sample count it cannot take
  BadDepth,         // a depth / stencil combination the descriptors cannot hold
  TileBuffer,       // the tile buffer cannot hold one pixel of the targets, or an offset is past its field
  ShortView,        // the descriptor view is smaller than plan.descriptor_bytes
};
const char* framebuffer_error_name(FramebufferError error);

struct FramebufferPlan {
  TileSizeChoice tile;
  uint32_t sample_pattern = 0;
  bool zs_crc_extension = false;
  uint64_t descriptor_bytes = 0;        // 128 + 64 with the extension + 64 per target
  uint32_t internal_offset[kMaxRenderTargets] = {};   // Internal Buffer Offset of each target
  bool clean_tile[kMaxRenderTargets] = {};
  bool zs_clean_tile = false, s_clean_tile = false;
  uint32_t pre_frame0 = 0, pre_frame1 = 0, post_frame = 0;   // after TSIX-2033
  // CRC.
  bool crc_read = false, crc_write = false;
  int32_t crc_target = -1;              // the target whose CRC buffer is used (-1: none)
  bool zero_crc_buffer = false;         // v7: the caller zero-fills that buffer before the pass
  uint64_t crc_clear_color = 0;         // v7
  bool empty_tile_read = false, empty_tile_write = false;
  bool crc_valid_after[kMaxRenderTargets] = {};   // what each target's CRC buffer holds after the pass
};

// Everything the descriptors depend on. The plan follows the document's rules; nothing is written.
[[nodiscard]] FramebufferError plan_framebuffer(const FramebufferRequest& request, FramebufferPlan* out);
// Writes the whole descriptor (Framebuffer Parameters, padding, the extension if planned, the targets) at `out` (GPU address `va`, 64-byte aligned)
// and gives the tagged pointer for the fragment job: bit 0 set, bit 1 the extension, bits [5:2] the target count - 1, the address above.
[[nodiscard]] FramebufferError write_framebuffer(ByteView out, uint64_t va, const FramebufferRequest& request, const FramebufferPlan& plan,
                                                 uint64_t* tagged_pointer);
// The fragment job (type 9) of the pass: the tile bounds (pixel bounds >> 4) and the tagged framebuffer pointer.
[[nodiscard]] bool write_fragment_job(ByteView job, const JobHeader& header, const FramebufferRequest& request, uint64_t tagged_pointer);

// The v7 CRC Clear Color: bit 62 set, bits [61:16] the hash of the cleared targets' clear words (clear[c] x prime[c] x (i + 1), XORed), bits 63 and
// [15:0] zero.
uint64_t crc_clear_color(const FramebufferRequest& request);
// Whether a colour target may carry a CRC buffer with this tile (16 x 16 tiles; AFBC only when its superblock fits in the tile).
bool crc_eligible(const ColorTarget& target, const TileSizeChoice& tile);

}  // namespace hardware::mali_bifrost
