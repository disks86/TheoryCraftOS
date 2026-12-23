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

// The two job descriptors of the VIP NPU (VipNpu.Descriptors.md; VipNpu.md 11.2, 11.3, 11.7, 11.11): what a job is, as values, and their
// packing into the words the NN and TP engines fetch. Every value is checked against the width of its field (a value that does not fit is
// an error, never truncated), and the fields the layout splits over several words are put together here: the input offsets (bits 2:0 in
// word 2, bit 3 in word 4, bit 4 in word 18), the data types (bits 1:0 in word 1, bit 2 in word 15, bit 3 in words 18, 19 and 20), the
// requantisation multiplier (bit 0 in word 2, bits 6:1 in word 15, 14:7 in word 17, 22:15 in word 22) and shift (bits 4:0 in word 2, 6:5
// in word 15), the kernel depth (bits 13:0 in word 0, 19:14 in word 5).
//
// The packers clear the whole output view first, so the words a form does not use (Mesa's words 32 and 33, bytes 128 to 191 of the 192-byte
// form, TP word 31) read 0.
#pragma once
#include <stdint.h>
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipFields.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::viv_vip {

// The 4-bit data-type codes of 11.11 (galcore's order; Mesa's comment swaps 0 and 2, its code agrees with galcore).
enum class DataType : uint8_t { Uint8 = 0, Fp16 = 1, Int8 = 2, Uint16 = 3, Int16 = 4, Uint4 = 5, Int4 = 6, Bf16 = 7 };
// Bytes per element: 1 for the 8-bit codes, 2 for the 16-bit ones, 0 for the 4-bit codes (listed only).
uint32_t data_type_bytes(DataType type);

enum class Pooling : uint8_t { None = 0, Max = 1, Average = 2, FirstPixel = 3 };
enum class CacheMode : uint8_t { None = 0, Full = 1, Partial = 2 };

// Values that mean "no circular buffer" (Descriptors words 19 and 21, TP 26 and 28).
inline constexpr uint32_t kNoCircularBufferEnd = 0x3FFFFFF;
// Mesa's words 28 to 30 (galcore writes 0 there; both work on the i.MX 8M Plus, 11.11).
inline constexpr uint32_t kMesaWord28 = 0x03FFFFFF, kMesaWord29 = 0x7F800000, kMesaWord30 = 0xFF800000;

inline constexpr uint32_t kNnDescriptorMinWords = 32;   // what v7 and v8 cores fetch (128 bytes)
inline constexpr uint32_t kNnDescriptorMaxWords = 48;   // the 192-byte form
inline constexpr uint32_t kTpDescriptorWords = 32;      // 128 bytes; Mesa writes 31, word 31 is 0
inline constexpr uint32_t kDescriptorAlignment = 64;    // both instruction-address registers hold address bits 31:6

struct VivVipNnDescriptor {
  // word 0
  bool fully_connected = false;            // layer_type (Mesa: 0 for every layer)
  bool no_z_offset = false;                // 1 on NN v8
  uint32_t kernel_xy_size = 0;             // 4 bits
  uint32_t kernel_z_size = 0;              // 20 bits (13:0 in word 0, 19:14 in word 5)
  uint32_t kernels_per_core = 0;           // 7 bits
  Pooling pooling = Pooling::None;
  uint32_t pooling_xy_size = 1;            // Mesa: 1 without pooling, 0 with first-pixel pooling
  bool prelu = false;
  bool layer_flush = true;                 // nn_layer_flush
  // data types
  DataType kernel_type = DataType::Uint8, input_type = DataType::Uint8, output_type = DataType::Uint8;
  // input image
  uint32_t in_x_size = 0, in_y_size = 0;   // 13 bits each
  uint32_t in_x_stride = 0, in_y_stride = 0;   // 16 bits each
  int32_t in_x_offset = 0, in_y_offset = 0;    // two's complement in `offset_bits` (3, 4 or 5) bits
  uint32_t offset_bits = 4;
  uint32_t in_address = 0;
  uint32_t border_mode = 0;                // 2 bits
  uint32_t border_const = 0;               // 16 bits: the input zero point
  // requantisation (11.3)
  bool relu = false;
  uint32_t post_multiplier = 0;            // 23 bits (v7 uses 15)
  uint32_t post_shift = 0;                 // 7 bits
  bool per_channel_post_mul = false;
  uint32_t rounding_mode = 1;              // 2 bits
  uint8_t coef_zero_point = 0, out_zero_point = 0;
  // output image
  bool no_flush = false;
  uint32_t out_x_size = 0, out_y_size = 0;     // 13 bits each
  uint32_t out_z_size = 0;                 // 14 bits
  uint32_t out_x_stride = 0, out_y_stride = 0;   // 16 bits each
  uint32_t tile_x = 0, tile_y = 0;         // 7 bits each
  uint32_t out_address = 0;
  // kernel
  uint32_t kernel_y_size = 0;              // 4 bits
  uint32_t kernel_address = 0;             // 64-byte aligned
  bool depthwise = false;
  bool kernel_from_sram = false;           // kernel_direct_stream_from_VIP_sram
  // VIP SRAM caching (11.10)
  CacheMode image_caching = CacheMode::None, kernel_caching = CacheMode::None;
  uint32_t partial_cache_data_unit = 0;    // 2 bits
  uint32_t kernel_pattern_msb = 0;         // 6 bits
  uint32_t kernel_pattern_low = 0, kernel_pattern_high = 0;
  uint32_t kernel_cache_start = 0, kernel_cache_end = 0, image_cache_start = 0, image_cache_end = 0;
  // circular buffers (sizes and ends >> 6, 26 bits)
  uint32_t out_circular_size = 0, out_circular_end = kNoCircularBufferEnd;
  uint32_t in_circular_size = 0, in_circular_end = kNoCircularBufferEnd;
  // brick mode (never programmed by either driver: 19, "Unused descriptor features")
  bool brick_mode = false;
  uint32_t brick_distance = 0;             // 16 bits
  // word 18 bit 28 (Mesa unused7_1): 1 in galcore's stored v8 job, an unnamed bit
  bool vendor_word18_bit28 = false;
  // words 28-30: Mesa's 0x03FFFFFF, +infinity, -infinity (true) or galcore's zeros (false)
  bool mesa_words_28_30 = true;
};

struct VivVipTpDescriptor {
  // input
  uint32_t in_x_size = 0, in_y_size = 0, in_z_size = 0;   // 16 bits each
  uint32_t in_stride = 0;                  // 16 bits
  uint32_t in_slice = 0;
  int32_t in_window_x_start = 0, in_window_y_start = 0;   // signed 16-bit
  int32_t in_window_x_end = 0, in_window_y_end = 0;       // signed 16-bit (inclusive)
  uint32_t in_tile_sequence = 0;           // 2 bits (galcore's fully connected: 3)
  bool in_tile_global_mem = false;
  bool in_image_global_mem = true;
  uint32_t in_tile_list_address = 0;
  uint32_t in_tile_x_size = 1, in_tile_y_size = 1, in_tile_x_inc = 1, in_tile_y_inc = 1;   // 16 bits each
  uint32_t in_address = 0;
  uint32_t in_window_z_start_overfetch = 0, in_window_z_end_overfetch = 0;   // 2 bits each
  DataType in_type = DataType::Uint8, out_type = DataType::Uint8;            // 3-bit fields
  uint32_t border_mode = 0, border_const = 0;
  uint32_t in_circular_size = 0, in_circular_end = kNoCircularBufferEnd;
  // ALU
  bool alu_i2f = true, alu_square = false, alu_nms = false, alu_pwl = false, alu_mult = false, alu_f2i = true;
  uint32_t alu_horz_processing = 0, alu_horz_proc_count = 0;   // 3 and 6 bits
  bool alu_horz_proc_stride = false;
  uint32_t alu_vert_processing = 0, alu_vert_proc_count = 0;   // 2 and 6 bits
  bool alu_vert_proc_stride = false;
  bool alu_load_pwl_lut = false, alu_load_pwl_lut_global_mem = false;
  uint32_t alu_load_pwl_lut_address = 0;   // the lookup table, or (fully connected) the core's weight block
  bool alu_pwl_sign_support = false, alu_relu = false, alu_z_filter = false, alu_filter_pwl_swap = false;
  uint32_t alu_square_preshift = 0;        // 4 bits
  uint32_t alu_input_preshift = 0;         // 5 bits
  uint32_t alu_output_postshift = 0;       // 7 bits (4:0 at word 24 bits 14:10, 6:5 at bits 27:26)
  uint32_t alu_output_post_multiplier = 0; // 15 bits
  uint32_t alu_reorder_bits_used = 0;      // 4 bits
  bool alu_reorder_loop_2_mode = false;
  uint32_t flat_rounding_mode = 1, integer_rounding_mode = 1;   // 2 bits each
  uint8_t coef_zp = 0, in_zp = 0, out_zp = 0;
  // output
  bool out_tile_skip_at_border = false, out_image_global_mem = true, out_brick_mode = false;
  bool out_loop_1_reset = false, out_loop_2_reset = false, out_loop_3_reset = false;
  bool no_flush = false, last = true;
  uint32_t out_address = 0;
  uint32_t out_loop_inc[7] = {0, 0, 0, 0, 0, 0, 0};       // loops 0..6 (output address step per iteration)
  uint32_t out_loop_count[6] = {1, 1, 1, 1, 1, 1};        // loops 0..5 (16 bits each; loop 6 has none)
  uint32_t out_circular_size = 0, out_circular_end = kNoCircularBufferEnd;
};

// What a packer refused: the first field whose value does not fit, an output view too short, a misaligned address.
struct DescriptorResult {
  bool ok = false;
  const char* field = nullptr;     // the offending field (Mesa's name), or "view" / "alignment"
  explicit operator bool() const { return ok; }
};

// NN descriptor into `out`: at least kNnDescriptorMinWords words (a 192-byte form passes 48). Words 32 and 33 are written only when the view
// has them (zero either way).
[[nodiscard]] DescriptorResult pack_nn_descriptor(const VivVipNnDescriptor& descriptor, ArrayView<uint32_t> out);
// TP descriptor into `out`: at least kTpDescriptorWords words.
[[nodiscard]] DescriptorResult pack_tp_descriptor(const VivVipTpDescriptor& descriptor, ArrayView<uint32_t> out);

// The inverse, for dumps, the tests and the engine model: every field read back. Returns false on a short view.
[[nodiscard]] bool unpack_nn_descriptor(ArrayView<const uint32_t> words, uint32_t offset_bits, VivVipNnDescriptor* out);
[[nodiscard]] bool unpack_tp_descriptor(ArrayView<const uint32_t> words, VivVipTpDescriptor* out);

// Two's-complement helpers for the split offsets.
constexpr uint32_t twos_complement(int32_t value, uint32_t bits) { return static_cast<uint32_t>(value) & ((1u << bits) - 1u); }
constexpr int32_t sign_extend(uint32_t value, uint32_t bits) {
  const uint32_t sign = 1u << (bits - 1);
  return static_cast<int32_t>((value ^ sign) - sign);
}

}  // namespace hardware::viv_vip
