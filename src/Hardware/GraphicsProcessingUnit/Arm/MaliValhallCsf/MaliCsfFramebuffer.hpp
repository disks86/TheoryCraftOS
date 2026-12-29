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

// The fragment side of a render pass on the Mali CSF GPUs (docs/Hardware/Arm/MaliValhallCsf.md 10.10, 11; the Descriptors companion's
// Framebuffer, Render Target, ZS CRC Extension and Fragment Flags; MaliValhallJm.md 11.8 for what the fields mean):
//
//   - The tile size (MaliValhallJm.md 11.8): half of the model's colour tile buffer >> ceil(log2(colour bytes per pixel x samples)), limited by half
//     of the depth tile buffer >> ceil(log2(ZS bytes per pixel x samples)), doubled when below 16 pixels, at most 16 x 16; the colour buffer
//     allocation is the colour bytes of one tile rounded up to 1 KiB.
//   - The sample-position buffer: one 256-byte table per Sample Pattern (enum order), 32 (x, y) u16 pairs in 1/256 pixel, the pixel centre at pair 32.
//   - v10..v13: the framebuffer descriptor in memory (Framebuffer Parameters, the padding to 128 bytes, the 64-byte ZS CRC Extension when there is a
//     depth target, then one 64-byte Render Target per colour target), and the FRAGMENT staging registers r40 (the tagged Framebuffer pointer), r42/r43
//     (bounding box, y << 16 | x, the maximum inclusive), r44/r46 (no tile enable map) before RUN_FRAGMENT.
//   - v14: the fragment state is the FRAGMENT staging registers themselves (r0..r55, the v14 enum): their image is written to memory (the "FBD"
//     whose address is FBD_POINTER, r54), loaded with LOAD_MULTIPLE and run with RUN_FRAGMENT2 (base register 0, staging count 56). The render
//     targets (RTD_POINTER) and the ZS target (DBD_POINTER) are the same descriptors as on v13.
//   - Then FINISH_FRAGMENT with the tiler context's completed chunk range (words 10..13, loaded into registers) and "increment fragment completed",
//     which gives the chunks of the pass back to the heap (10.10).
//
// Unit decisions (the document does not say them; recorded in the status file): a clear colour is the tile buffer's 32-bit word of the target's
// internal format, replicated into the four RT Clear words; a target's Internal Buffer Offset is the colour bytes of the tile of the targets before it;
// a depth target that is not cleared is loaded with Z Preload Enable (MaliValhallJm.md); FINISH_FRAGMENT takes First Heap Chunk = completed top and
// Last Heap Chunk = completed bottom; on v14 RTD_POINTER and DBD_POINTER are plain addresses, Fragment Flags 0's colour write mask names the stored
// targets and Fragment Flags 2's clean-tile mask the cleared and stored ones; a cleared and stored target (and depth) has Clean Tile Write Enable, so
// tiles that no primitive touched are written with the clear value; the RGB Render Target's swizzle maps output channel i (memory order) to tile
// buffer channel swizzle[i].
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfGpuId.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStream.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_csf {

inline constexpr uint32_t kMaxColorTargets = 8;
inline constexpr uint32_t kSamplePatterns = 5;                     // Single, Ordered 4x, Rotated 4x, D3D 8x, D3D 16x (v12+ adds Rotated 2x: not used)
inline constexpr uint32_t kSampleTableBytes = 256;
inline constexpr uint32_t kSamplePositionBytes = kSamplePatterns * kSampleTableBytes;
inline constexpr uint32_t kMaxTilePixels = 256;                     // 16 x 16 (MaliValhallJm.md 11.8)
inline constexpr uint32_t kMinTilePixels = 16;
inline constexpr uint32_t kFbdHeaderBytes = 128;                    // Parameters and padding (the Framebuffer aggregate)
inline constexpr uint32_t kRenderTargetBytes = 64;
inline constexpr uint32_t kZsExtensionBytes = 64;
inline constexpr uint32_t kFragmentImageRegisters = 56;             // v14: r0..r55 (RUN_FRAGMENT2's default staging count)

// The colour formats a render target takes (8 bits per channel, linear, one sample).
enum class ColorFormat : uint8_t { R8G8B8A8Unorm, B8G8R8A8Unorm, R8G8B8A8Srgb, B8G8R8A8Srgb };
constexpr uint32_t color_bytes_per_pixel(ColorFormat) { return 4; }
constexpr bool color_is_srgb(ColorFormat f) { return f == ColorFormat::R8G8B8A8Srgb || f == ColorFormat::B8G8R8A8Srgb; }
constexpr bool color_is_bgra(ColorFormat f) { return f == ColorFormat::B8G8R8A8Unorm || f == ColorFormat::B8G8R8A8Srgb; }
// The 22-bit Pixel Format of a colour format (MaliValhallJm.md 11.11: format in [19:12], component order in [11:0], sRGB in bit 20), for the blend
// descriptor's Internal Conversion. -1 when the architecture's enums lack it.
int64_t color_pixel_format(ColorFormat format, uint32_t arch);
// The RGB Render Target's 12-bit swizzle (3 bits per output channel, enum Channel): identity for RGBA, R and B swapped for BGRA.
uint32_t color_swizzle(ColorFormat format);

enum class DepthFormat : uint8_t { None, D32Float, D24UnormS8 };
constexpr uint32_t depth_bytes_per_pixel(DepthFormat f) { return f == DepthFormat::None ? 0 : 4; }

struct ColorTarget {
  ColorFormat format = ColorFormat::R8G8B8A8Unorm;
  uint64_t va = 0;                 // the first pixel (64-byte aligned)
  uint32_t row_stride = 0;         // bytes (a multiple of 16, at least width x 4)
  bool clear = false;              // clear at the start of the pass (else the pass keeps what is there: a pre-frame shader must load it)
  uint32_t clear_rgba8 = 0;        // the clear colour, R in bits 7:0 .. A in bits 31:24 (already sRGB-encoded for an sRGB target)
  bool store = true;               // written back at the end
};

struct DepthTarget {
  DepthFormat format = DepthFormat::None;
  uint64_t va = 0;                 // 64-byte aligned
  uint32_t row_stride = 0;
  bool clear = false;
  uint32_t clear_depth_bits = 0;   // the clear depth as an IEEE-754 single bit pattern (0.0 .. 1.0)
  uint8_t clear_stencil = 0;
  bool store = true;
};

// Half of each tile buffer is the budget (two tiles in flight).
struct TileBudget {
  uint32_t color_bytes = 0, depth_bytes = 0;
};
// The tile buffers of the model (model_constants(); the G310v1 row, the smallest known, when Mesa has none: section 19).
TileBudget tile_budget(const GpuId& id, const GpuInfo& info);

struct TileSize {
  uint32_t tile_pixels = 0;              // a power of two, 16..256
  uint32_t color_buffer_allocation = 0;  // bytes, a multiple of 1024
};
// The tile size for `color_bytes` (all colour targets' bytes per pixel summed) and `depth_bytes` per pixel at `samples` samples. InvalidArgument for 0
// samples or an empty budget; Unsupported when even a 16-pixel tile does not fit or the allocation exceeds the field (255 KiB).
[[nodiscard]] Status select_tile_size(const TileBudget& budget, uint32_t color_bytes, uint32_t depth_bytes, uint32_t samples, TileSize* out);

// Fills `out` (kSamplePositionBytes) with the sample-position tables. False when `out` is too small.
[[nodiscard]] bool write_sample_positions(ByteView out);
// The Sample Pattern for a sample count (1 single, 4 rotated 4x, 8 D3D 8x, 16 D3D 16x); -1 for another count.
int32_t sample_pattern_for(uint32_t samples);

// Pre- and post-frame shader modes (enum Pre Post Frame Shader Mode).
enum class FrameShaderMode : uint8_t { Never, Always, Intersect };

struct FramebufferDesc {
  uint32_t width = 0, height = 0;           // 1..65536
  ArrayView<const ColorTarget> colors;      // 1..8 targets (index = render target)
  DepthTarget depth;
  uint32_t samples = 1;                     // 1 (the targets are single-sampled)
  TileSize tile;                            // select_tile_size()
  uint64_t tiler_context_va = 0;            // the pass's Tiler Context (encode_tiler)
  uint64_t sample_positions_va = 0;         // the buffer of write_sample_positions() (the pattern's table is used)
  // Frame shaders (MaliValhallJm.md 11.8): a pointer to three Draw records (pre 0, pre 1, post); Never when there are none.
  uint64_t frame_shader_dcds_va = 0;
  FrameShaderMode pre_frame_0 = FrameShaderMode::Never, pre_frame_1 = FrameShaderMode::Never, post_frame = FrameShaderMode::Never;
  uint64_t frame_argument = 0;
  bool first_provoking_vertex = true;       // the API's provoking-vertex convention (the Tiler Context must say the same)
  // The bounding box (pixels, inclusive); max 0 means the whole frame.
  uint32_t bound_min_x = 0, bound_min_y = 0, bound_max_x = 0, bound_max_y = 0;
};

struct FramebufferEncoded {
  uint64_t fbd_va = 0;            // v10..v13: the descriptor; v14: the staging-register image
  uint64_t fbd_pointer = 0;       // v10..v13: the tagged Framebuffer pointer (FBD_POINTER); v14: fbd_va
  uint64_t render_targets_va = 0, zs_va = 0;
  uint32_t bbox_min = 0, bbox_max = 0;
  uint32_t render_target_count = 0;
  bool zs_extension = false;
};

// Writes the pass's fragment descriptors into `arena` (64-byte aligned pieces). InvalidArgument for a bad description (sizes, strides, alignment,
// target count, a tile size that does not match the targets, a depth target without its format); OutOfMemory when the arena is full; Unsupported for an
// architecture outside 10..14.
[[nodiscard]] Status encode_framebuffer(uint32_t arch, const FramebufferDesc& desc, DescriptorArena& arena, FramebufferEncoded* out);

// The fragment job's instructions, appended to `stream`: the staging registers and RUN_FRAGMENT (v10..v13) or the image's LOAD_MULTIPLE and
// RUN_FRAGMENT2 (v14), signalling the endpoint scoreboard entry; then the completed chunk range loaded from `tiler_context_va` + 40 into `range_reg`
// .. `range_reg` + 3 (even; outside the staging registers) and FINISH_FRAGMENT waiting on `wait_mask` (it must hold the endpoint and other entries)
// and signalling `signal`. `scratch_reg` (even) holds addresses. Unsupported when the stream fails (CsBuilder::error()).
struct FragmentJob {
  uint64_t tiler_context_va = 0;
  uint32_t range_reg = 0, scratch_reg = 0;
  uint32_t endpoint_slot = 1, other_slot = 2;
  uint32_t finish_wait_mask = 0, finish_signal = 0;
};
[[nodiscard]] Status encode_fragment_job(uint32_t arch, const FramebufferEncoded& fb, const FragmentJob& job, CsBuilder& stream);

}  // namespace hardware::mali_csf
