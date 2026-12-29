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

// The GFX10.3 resource descriptors (docs/Hardware/AMD/Navi2x.md 11.6, with the MALL and big-page bits of 11.5): buffer (4 dwords),
// image (8 dwords) and sampler (4 dwords). Every field is range-checked: a value that does not fit its field refuses the whole
// descriptor (false) and nothing is written. The image descriptor applies the Navi 23 / Van Gogh / Rembrandt rule of 11.6 (no
// WRITE_COMPRESS_ENABLE in a descriptor used for reads).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi2x {

inline constexpr uint32_t kBufferDescriptorDwords = 4;
inline constexpr uint32_t kImageDescriptorDwords = 8;
inline constexpr uint32_t kSamplerDescriptorDwords = 4;

// Component selects (DST_SEL): 0 zero, 1 one, 4 X, 5 Y, 6 Z, 7 W.
enum DstSel : uint8_t { kSelZero = 0, kSelOne = 1, kSelX = 4, kSelY = 5, kSelZ = 6, kSelW = 7 };

struct BufferDescriptor {
  uint64_t address = 0;             // below 2^48
  uint32_t stride = 0;              // 14 bits
  bool cache_swizzle = false, swizzle_enable = false;
  uint32_t num_records = 0;
  uint8_t dst_sel[4] = {kSelX, kSelY, kSelZ, kSelW};
  uint32_t format = 0;              // 7 bits (GFX10.3 buffer-format enumeration)
  uint32_t index_stride = 0;        // 2 bits
  bool add_tid = false;
  uint32_t llc_noalloc = 0;         // 2 bits (11.5)
  uint32_t oob_select = 0;          // 2 bits
};
[[nodiscard]] bool pack_buffer_descriptor(const BufferDescriptor& d, ArrayView<uint32_t> out);

// Image types (dword 3 TYPE).
enum class ImageType : uint8_t { k1d = 8, k2d = 9, k3d = 10, kCube = 11, k1dArray = 12, k2dArray = 13, k2dMsaa = 14, k2dMsaaArray = 15 };

struct ImageDescriptor {
  uint64_t address = 0;             // 256-byte aligned, below 2^48
  uint32_t tile_swizzle = 0;        // ORed into the low bits of dword 0 (below 256 >> 8 positions: 8 bits)
  uint32_t min_lod = 0;             // 12 bits (fixed point)
  uint32_t format = 0;              // 9 bits (image-format enumeration)
  uint32_t width = 1, height = 1;   // 1 to 16384
  // DEPTH: depth - 1 (3D) or the last array slice. For a linear 2D image with an explicit pitch set `linear_pitch` instead: (pitch - 1) goes
  // into DEPTH [12:0] and PITCH_MSB.
  uint32_t depth_field = 0;         // 13 bits
  uint32_t linear_pitch = 0;        // 0: none; else 1 to 16384 (pixels)
  uint8_t dst_sel[4] = {kSelX, kSelY, kSelZ, kSelW};
  uint32_t base_level = 0, last_level = 0;   // 4 bits each
  uint32_t sw_mode = 0;             // 5 bits
  uint32_t bc_swizzle = 0;          // 3 bits
  ImageType type = ImageType::k2d;
  uint32_t base_array = 0;          // 13 bits
  uint32_t array_pitch = 0;         // 4 bits
  uint32_t max_mip = 0;             // 4 bits
  uint32_t min_lod_warn = 0;        // 12 bits
  uint32_t perf_mod = 0;            // 3 bits
  bool corner_samples = false, lod_hdw_cnt_en = false, prt_default = false;
  bool big_page = false;            // 11.5: only when big_page_allowed() holds for every page of the image
  uint32_t counter_bank_id = 0;     // 8 bits
  uint32_t llc_noalloc = 0;         // 2 bits (11.5)
  bool iterate_256 = false;
  uint32_t max_uncompressed_block_size = 0, max_compressed_block_size = 0;   // 2 bits each
  bool meta_pipe_aligned = false, write_compress_enable = false, compression_en = false, alpha_is_on_msb = false, color_transform = false;
  uint64_t meta_address = 0;        // 256-byte aligned, below 2^48 (DCC or HTILE)
};
// `for_reads`: the descriptor is used for image loads, samples or gathers; on Navi 23, Van Gogh and Rembrandt WRITE_COMPRESS_ENABLE is
// then written as 0 (11.6).
[[nodiscard]] bool pack_image_descriptor(Chip chip, const ImageDescriptor& d, bool for_reads, ArrayView<uint32_t> out);

struct SamplerDescriptor {
  uint32_t clamp_x = 0, clamp_y = 0, clamp_z = 0;   // 3 bits each
  uint32_t max_aniso_ratio = 0;                      // 3 bits
  uint32_t depth_compare_func = 0;                   // 3 bits
  bool force_unnormalized = false;
  uint32_t aniso_threshold = 0;                      // 3 bits
  bool mc_coord_trunc = false, force_degamma = false;
  uint32_t aniso_bias = 0;                           // 6 bits
  bool trunc_coord = false, disable_cube_wrap = false;
  uint32_t filter_mode = 0;                          // 2 bits
  bool skip_degamma = false;
  uint32_t min_lod = 0, max_lod = 0;                 // 12 bits each
  uint32_t perf_mip = 0, perf_z = 0;                 // 4 bits each
  uint32_t lod_bias = 0;                             // 14 bits (two's complement fixed point as the field holds it)
  uint32_t lod_bias_sec = 0;                         // 6 bits
  uint32_t xy_mag_filter = 0, xy_min_filter = 0, z_filter = 0, mip_filter = 0;   // 2 bits each
  bool mip_point_preclamp = false, aniso_override = false, blend_zero_prt = false;
  uint32_t border_color_ptr = 0;                     // 12 bits
  uint32_t border_color_type = 0;                    // 2 bits
};
[[nodiscard]] bool pack_sampler_descriptor(const SamplerDescriptor& d, ArrayView<uint32_t> out);

}  // namespace hardware::amd_navi2x
