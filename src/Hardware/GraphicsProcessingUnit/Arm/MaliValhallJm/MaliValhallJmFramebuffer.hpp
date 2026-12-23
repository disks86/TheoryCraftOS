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

// The framebuffer descriptor and the fragment job of a v9 render pass (docs/Hardware/Arm/MaliValhallJm.md 10.5, 11.8): the tile-size rule and
// the colour buffer allocation, the sample-position buffer, clear colours in the tile-buffer formats, the render-target, depth/stencil and CRC
// descriptors, the tagged framebuffer pointer and the fragment job that renders the tiles of a bounding box.
//
// Layout of a framebuffer descriptor (64-byte aligned): 64 bytes of Framebuffer Parameters, 64 bytes of padding, the 64-byte ZS/CRC extension when
// there is a depth/stencil target or a CRC buffer, then one 64-byte Render Target per colour target (one disabled target when there is none).
//
//   state::ColourTarget rt;  rt.base = image_va;  rt.row_stride = 4 * width;  rt.clear = true;
//   (void)state::pack_clear_unorm(rt.format, {0xFFFF, 0, 0, 0xFFFF}, true, rt.clear_words);
//   state::FramebufferDesc fb;  fb.width = width;  fb.height = height;  fb.colour = ArrayView<const state::ColourTarget>(&rt, 1);
//   fb.sample_positions = positions_va;
//   state::FramebufferResult result;
//   if (state::write_framebuffer(view, fb_va, fb, *identity.model, &result) != state::StateError::None) [[unlikely]] return false;
//   state::FragmentJobDesc job;  job.framebuffer_pointer = result.pointer;  job.max_x = width - 1;  job.max_y = height - 1;
//   (void)state::add_fragment_job(chain, job);
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmChain.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmImageLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmShaderState.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_valhall_jm::state {

inline constexpr uint32_t kMaxColourTargets = 8;
inline constexpr uint32_t kTilePixels = 16;                 // one tile of the fragment job's bounding box
inline constexpr uint32_t kMaxEffectiveTilePixels = 256;    // 16 x 16 on v9
inline constexpr uint32_t kMinEffectiveTilePixels = 16;
inline constexpr uint32_t kColourAllocationAlign = 1024;
inline constexpr uint32_t kFramebufferHeaderBytes = desc::FramebufferParameters::kBytes + desc::FramebufferPadding::kBytes;   // 128
inline constexpr uint32_t kZsCrcExtensionBytes = desc::ZsCrcExtension::kBytes;                                                // 64
inline constexpr uint32_t kRenderTargetBytes = desc::RenderTarget::kBytes;                                                    // 64

// --- 11.8 Tile size
// Bytes one pixel of a render target takes in the tile buffer per sample: 4 for a blendable fixed-point format (the extra bits pad or dither), else
// the next power of two of its bytes (float and RAW formats). Empty for a format that cannot be rendered to.
Optional<uint32_t> tile_buffer_bytes_per_pixel(formats::PixelFormat format);
struct TileSizeRequest {
  uint32_t colour_bytes_per_pixel = 4;   // summed over the colour targets, each times its sample count
  uint32_t zs_bytes_per_pixel = 0;       // depth/stencil bytes per pixel times the sample count; 0 without depth/stencil
  bool downscale = false;                // a render target is being downscaled
};
struct TileSize {
  uint32_t pixels = 0;                   // the effective tile size (a power of two, 16..256)
  uint32_t colour_buffer_allocation = 0; // bytes per pixel x pixels, rounded up to 1024
};
// Half of each tile buffer of `model` (two tiles in flight); the colour budget >> ceil(log2(colour bytes)), limited by the depth budget >>
// ceil(log2(ZS bytes)); doubled when below 16 pixels or below 32 x 32 while downscaling; clamped to 256. Empty when even the doubled tile does
// not fit the tile buffer (the colour allocation above the whole colour buffer, or a tile below 16 pixels).
Optional<TileSize> select_tile_size(const ModelInfo& model, const TileSizeRequest& request);

// --- 11.8 Sample positions: one 256-byte table per Sample Pattern, in pattern order.
inline constexpr uint32_t kSamplePositionTableBytes = 256;
inline constexpr uint32_t kSamplePatternCount = 5;
inline constexpr uint32_t kSamplePositionBufferBytes = kSamplePositionTableBytes * kSamplePatternCount;   // 1280
// Writes the whole buffer (Mesa uploads it once per device).
[[nodiscard]] StateError write_sample_positions(ByteView out);
// The Sample Locations address for a framebuffer of `samples`: buffer + 256 x pattern. Empty without a pattern or a buffer.
Optional<uint64_t> sample_locations(uint64_t buffer, uint32_t samples);

// --- Clear colours (the RT Clear words, in the tile buffer's internal format)
// A RAW or float target: the pixel as it lies in memory (1, 2, 3, 4, 6, 8, 12 or 16 bytes), repeated to fill the 16 bytes as the tile buffer holds
// it (1 byte: every byte; 2 bytes: every half word; up to 4: every word; up to 8: both double words).
[[nodiscard]] StateError pack_clear_raw(ConstByteView pixel, uint32_t (&words)[4]);
// A blendable fixed-point target (internal R8G8B8A8, R10G10B10A2, R8G8B8A2, R4G4B4A4, R5G6B5A0, R5G5B5A1): channels in UNORM16 (0 = 0.0, 65535 =
// 1.0), already sRGB-encoded for an sRGB format; alpha is forced to one for a format without alpha. Each channel is rounded to its integer bits (to
// its integer and fraction bits when `dithered`) and packed R, G, B, A from bit 0; the word fills all four. Unsupported: a float or RAW format
// (use pack_clear_raw) or a format that cannot be rendered to.
[[nodiscard]] StateError pack_clear_unorm(formats::PixelFormat format, const uint16_t (&rgba)[4], bool dithered, uint32_t (&words)[4]);

// The render target's Swizzle: memory slot i receives the tile-buffer channel the format's component order puts there (R, G, B, A, or the
// constant 0 or 1). Empty for a format without a render binding or with a component order a render target cannot use.
Optional<uint32_t> render_target_swizzle(formats::PixelFormat format);

// The AFBC Compression Mode of a colour format whose writeback the blendable table lists (render targets and AFBC texture planes). Empty for every
// other format (RAW formats are never AFBC-compressed by the unit).
Optional<uint32_t> afbc_compression_mode_of(formats::PixelFormat format);

// --- Targets
struct ColourTarget {
  formats::PixelFormat format = formats::PixelFormat::kR8G8B8A8_UNORM;
  layout::Modifier modifier = layout::Modifier::Linear;
  uint32_t samples = 1;              // the image's samples: 1 (resolved when the framebuffer has more) or the framebuffer's count
  uint64_t base = 0;                 // linear and U-interleaved: the surface of the level and layer; AFBC: its header
  uint64_t row_stride = 0;           // linear: bytes per row; U-interleaved: bytes per row of tiles; AFBC: the header row stride
  uint64_t surface_stride = 0;       // bytes between samples (linear and U-interleaved)
  uint64_t afbc_body_offset = 0;     // AFBC: the body's offset from the header
  layout::AfbcOptions afbc{};
  bool afbc_split_block = false, afbc_yuv_transform = false;
  bool clear = false;                // write clear_words to every pixel before the draws (clean tiles are then written back too)
  uint32_t clear_words[4] = {};
  bool write = true;                 // false: discarded, nothing is written back
  bool dithering = true;
};

struct DepthStencilTarget {
  formats::PixelFormat format = formats::PixelFormat::kZ24_UNORM_S8_UINT;   // a format with the Z binding
  layout::Modifier modifier = layout::Modifier::UInterleaved;               // AFBC for depth-only and depth/stencil interleaved formats
  uint32_t samples = 1;
  uint64_t base = 0, row_stride = 0, surface_stride = 0, afbc_body_offset = 0;
  // The separate stencil plane of Z32_FLOAT_S8X24_UINT, and the plane of a stencil-only format (S8_UINT, X24S8_UINT): linear or U-interleaved.
  uint64_t stencil_base = 0, stencil_row_stride = 0, stencil_surface_stride = 0;
  layout::Modifier stencil_modifier = layout::Modifier::UInterleaved;
  bool clear_depth = false, clear_stencil = false;
  uint32_t depth_clear = 0x3F800000u;   // IEEE fp32 bits (1.0)
  uint8_t stencil_clear = 0;
  bool write_depth = true, write_stencil = true;      // Z/S Write Enable: written back at the end of the tile
  bool preload_depth = false, preload_stencil = false, unload_depth = false, unload_stencil = false;
};

struct CrcBuffer {             // transaction elimination for one colour target (9.6 CRC layout)
  uint64_t base = 0;
  uint64_t row_stride = 0;     // 64-byte aligned
  uint32_t render_target = 0;
  uint64_t clear_value = 0;
  bool read = true, write = true, empty_tile_read = false, empty_tile_write = false;
};

struct FrameShaders {          // the pre-frame and post-frame Draw records (11.8): pre 0 colour preload, pre 1 depth/stencil preload, post
  uint32_t pre_frame0 = desc::PrePostFrameShaderMode::kNever;
  uint32_t pre_frame1 = desc::PrePostFrameShaderMode::kNever;
  uint32_t post_frame = desc::PrePostFrameShaderMode::kNever;
  uint64_t draws = 0;          // the array of three 128-byte Draw records (64-byte aligned); required when any mode is not Never
};

struct FramebufferDesc {
  uint32_t width = 0, height = 0;                           // pixels, 1..65536
  // Bounding box in pixels (inclusive); a maximum above the extent means the extent's last pixel.
  uint32_t bound_min_x = 0, bound_min_y = 0, bound_max_x = ~0u, bound_max_y = ~0u;
  uint32_t samples = 1;                                     // 1, 4, 8 or 16
  uint64_t sample_positions = 0;                            // the buffer of write_sample_positions() (the table of the pattern is chosen here)
  uint64_t tiler = 0;                                       // the Tiler Context; 0 for a pass without draws
  ArrayView<const ColourTarget> colour;                     // 0..8 targets
  const DepthStencilTarget* zs = nullptr;
  const CrcBuffer* crc = nullptr;
  FrameShaders frame_shaders{};
  uint64_t frame_argument = 0;                              // passed to frame shaders in r62-r63 (Mesa: the layer index)
  uint32_t internal_layer_index = 0;
  bool first_provoking_vertex = true, point_sprite_origin_max_y = true;
  bool downscale = false;
};

struct FramebufferResult {
  uint64_t pointer = 0;        // the tagged pointer for the fragment job (bit 0, ZS/CRC extension bit 1, render targets - 1 in bits 5:2)
  uint32_t bytes = 0;          // bytes written at the descriptor's address
  uint32_t render_targets = 0; // the Render Target descriptors written (at least one)
  TileSize tile{};
};

// Bytes of a framebuffer descriptor with `colour_targets` targets (a disabled one counts when there are none).
constexpr uint32_t framebuffer_bytes(uint32_t colour_targets, bool zs_crc_extension) {
  return kFramebufferHeaderBytes + (zs_crc_extension ? kZsCrcExtensionBytes : 0) + kRenderTargetBytes * (colour_targets ? colour_targets : 1);
}
// The Framebuffer pointer word: `address` (64-byte aligned) | type | extension << 1 | (targets - 1) << 2. Empty for a misaligned address or a
// target count outside 1..8.
Optional<uint64_t> framebuffer_pointer(uint64_t address, bool zs_crc_extension, uint32_t render_targets);

// Writes the whole descriptor at `out` (the GPU sees it at `gpu_address`, 64-byte aligned). Refused (nothing written): an extent, bound, sample
// count or target count outside the rules, a target whose format cannot be rendered to in its layout, a misaligned or missing address, a sample
// count that differs between the framebuffer and a target (other than a resolved single-sampled target), a tile buffer too small for the targets.
[[nodiscard]] StateError write_framebuffer(ByteView out, uint64_t gpu_address, const FramebufferDesc& framebuffer, const ModelInfo& model,
                                           FramebufferResult* result);

// --- 10.5 Fragment job (type 9)
struct FragmentJobDesc {
  uint64_t framebuffer_pointer = 0;                // framebuffer_pointer() / FramebufferResult::pointer
  uint32_t min_x = 0, min_y = 0, max_x = 0, max_y = 0;   // the draw extent in pixels (inclusive); the job holds it in 16-pixel tiles
  uint32_t tile_render_order = desc::TileRenderOrder::kZOrder;
  uint64_t tile_enable_map = 0;                    // optional: a bitmap of the tiles to render
  uint32_t tile_enable_map_row_stride = 0;         // bytes per row of the map, 1..255, with a map
};
[[nodiscard]] ChainError add_fragment_job(MaliValhallJmChainBuilder& chain, const FragmentJobDesc& job, const JobOptions& options = JobOptions(),
                                          uint64_t* job_address = nullptr);

}  // namespace hardware::mali_valhall_jm::state
