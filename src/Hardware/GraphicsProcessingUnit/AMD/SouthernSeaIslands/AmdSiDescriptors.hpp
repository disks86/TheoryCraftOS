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

// The resource descriptors of 11.6 (docs/Hardware/AMD/SouthernSeaIslands.md; field layouts SQ_BUF_RSRC_WORD0..3, SQ_IMG_RSRC_WORD0..7 and
// SQ_IMG_SAMP_WORD0..3 of the StateRegisters companion): the in-memory words the shaders load with scalar-memory instructions. Each encoder
// checks every field against its width and refuses a description the hardware cannot hold.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDraw.hpp"

namespace hardware::amd_si {

// SQ_SEL_XYZW01: 0 = 0, 1 = 1, 4 = X, 5 = Y, 6 = Z, 7 = W (2 and 3 reserved).
struct Swizzle {
  uint8_t x = 4, y = 5, z = 6, w = 7;
};

struct BufferDescriptor {
  uint64_t base = 0;                // 48 bits
  uint32_t stride = 0;              // bytes, 14 bits; 0: num_records counts bytes
  uint32_t num_records = 0;         // in strides, or bytes when stride is 0. Section 16: never 0 for a buffer a shader may read
  Swizzle swizzle;
  uint32_t num_format = 0;          // BUF_NUM_FORMAT (0 to 7)
  uint32_t data_format = 0;         // BUF_DATA_FORMAT (1 to 14)
  uint32_t element_size = 0, index_stride = 0;   // 2 bits each (swizzled buffers)
  bool swizzle_enable = false, add_tid_enable = false, cache_swizzle = false;
};
[[nodiscard]] DrawStatus encode_buffer_descriptor(const BufferDescriptor& d, uint32_t (&out)[4]);

struct ImageDescriptor {
  uint64_t base = 0;                // 256-byte aligned, below 2^40 (word 0 = base >> 8, word 1 bits 7:0 = base >> 40)
  uint32_t min_lod = 0;             // 4.8 fixed point (12 bits)
  uint32_t data_format = 0;         // IMG_DATA_FORMAT (1 to 63, not the reserved values)
  uint32_t num_format = 0;          // IMG_NUM_FORMAT (not 8, 14, 15)
  uint32_t width = 0, height = 0;   // 1 to 16384
  uint32_t perf_mod = 0;            // 3 bits
  Swizzle swizzle;
  uint32_t base_level = 0, last_level = 0;   // 4 bits each, base <= last
  uint32_t tiling_index = 0;        // 5 bits
  bool pow2_pad = false;
  uint32_t type = 9;                // SQ_RSRC_IMG_TYPE 8 to 15
  uint32_t depth = 1;               // 1 to 8192 (3D depth, or layers of an array via last_array)
  uint32_t pitch = 0;               // elements, 1 to 16384
  uint32_t base_array = 0, last_array = 0;   // 13 bits each, base <= last
  uint32_t min_lod_warn = 0;        // 12 bits
};
[[nodiscard]] DrawStatus encode_image_descriptor(const ImageDescriptor& d, uint32_t (&out)[8]);

struct SamplerDescriptor {
  uint32_t clamp_x = 0, clamp_y = 0, clamp_z = 0;   // SQ_TEX_CLAMP 0 to 7
  uint32_t max_aniso_ratio = 0;     // 3 bits (log2)
  uint32_t depth_compare = 0;       // SQ_TEX_DEPTH_COMPARE 0 to 7
  bool force_unnormalized = false;
  uint32_t filter_mode = 0;         // SQ_IMG_FILTER_TYPE 0 to 2
  uint32_t min_lod = 0, max_lod = 0;   // 4.8 fixed point, min <= max
  uint32_t lod_bias = 0;            // 14 bits, signed 5.8 as the field holds it
  uint32_t mag_filter = 0, min_filter = 0;   // SQ_TEX_XY_FILTER 0 to 3
  uint32_t z_filter = 0, mip_filter = 0;     // 0 to 2
  uint32_t border_color_ptr = 0;    // 12 bits: entry of the TA_BC_BASE_ADDR table (4 floats each)
  uint32_t border_color_type = 0;   // SQ_TEX_BORDER_COLOR 0 to 3
};
[[nodiscard]] DrawStatus encode_sampler_descriptor(const SamplerDescriptor& d, uint32_t (&out)[4]);

}  // namespace hardware::amd_si
