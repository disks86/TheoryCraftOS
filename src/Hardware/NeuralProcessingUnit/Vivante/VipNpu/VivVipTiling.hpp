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

// Output tiles, superblocks (VipNpu.md 11.9) and the VIP SRAM caching fields (11.10) of one NN job: the vendor compiler's heuristics as
// the document gives them, from the descriptor's output sizes, the two kernel extents and the chip's NNInputBufferDepth and
// NNAccumBufferDepth. Pure integer functions.
#pragma once
#include <stdint.h>
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipDescriptor.hpp"

namespace hardware::viv_vip {

struct VivVipTilingInput {
  uint32_t nn_version = 0;          // 7 or 8
  uint32_t nn_cores = 0;
  uint32_t input_buffer_depth = 0;  // I
  uint32_t accum_buffer_depth = 0;  // A
  uint32_t output_x = 0, output_y = 0;   // the descriptor's out_image_x_size / y_size (doubled for first-pixel pooling)
  uint32_t output_channels = 0;
  uint32_t kernel_xy = 0;           // K1
  uint32_t kernel_y = 0;            // K2
  uint32_t stride = 1;              // the convolution's own stride
  bool addition = false;            // a v7 addition: OC counts as 1
};

struct VivVipTiling {
  uint32_t interleave_mode = 0;     // m
  uint32_t tile_x = 0, tile_y = 0;  // out_image_tile_x_size / y_size
  uint32_t superblocks = 0;         // S
  uint32_t kernels_per_core = 0;    // the descriptor field: ceil(ceil(OC / NN cores) / S)
};

enum class TilingError : uint8_t {
  None,
  BadInput,       // a zero size or depth, a version other than 7 or 8
  NoKernelGroup,  // the accumulation buffer holds no group of kernels (g = 0): the buffer depths are too small for the tile
  FieldRange,     // a tile size or kernels_per_core above its 7-bit field
};
const char* tiling_error_name(TilingError error);

// m of 11.9 for tile width t and kernel_y K2.
uint32_t interleave_mode(uint32_t nn_version, uint32_t tile_x, uint32_t kernel_y);

[[nodiscard]] TilingError compute_tiling(const VivVipTilingInput& input, VivVipTiling* out);

struct VivVipSramInput {
  uint32_t nn_version = 0;
  uint32_t sram_bytes = 0;          // VIP_SRAM_SIZE
  uint32_t coefficient_cache = 0;   // VivVipCoefficientInfo::cache_bytes
  uint32_t tile_x = 0, tile_y = 0;
  uint32_t superblocks = 0;
  uint32_t kernel_xy = 0;           // K1, for both directions
  uint32_t input_channels = 0;      // Z
  uint32_t output_channels = 0;     // selects the partial-cache pattern
};

struct VivVipSramPlan {
  CacheMode kernel_caching = CacheMode::None;
  CacheMode image_caching = CacheMode::None;
  uint32_t kernel_pattern_msb = 0, kernel_pattern_low = 0, kernel_pattern_high = 0;
  uint32_t kernel_cache_start = 0, kernel_cache_end = 0;
  uint32_t image_cache_start = 0, image_cache_end = 0;
  uint32_t image_bytes = 0;         // the image cache size the rules settled on (0: none)
};

enum class SramError : uint8_t {
  None,
  BadInput,        // a version other than 7 or 8, zero tile or kernel sizes
  SramTooSmall,    // VIP_SRAM_SIZE does not reach past the reserved first 0x800 bytes (C1 stores 512 B: 1.3)
  TooLarge,        // a size computation that leaves 32 bits
};
const char* sram_error_name(SramError error);

[[nodiscard]] SramError plan_sram(const VivVipSramInput& input, VivVipSramPlan* out);

// Copies the plan into a descriptor's caching fields (11.10; partial_cache_data_unit stays 0).
void apply_sram_plan(const VivVipSramPlan& plan, VivVipNnDescriptor* descriptor);
void apply_tiling(const VivVipTiling& tiling, VivVipNnDescriptor* descriptor);

}  // namespace hardware::viv_vip
