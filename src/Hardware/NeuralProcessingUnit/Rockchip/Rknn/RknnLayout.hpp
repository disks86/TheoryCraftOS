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

// The memory formats of the RKNN NPU (docs/Hardware/Rockchip/RknnNpu.md 9.4, 11.4, 11.6): feature maps, the single-channel raw input, weights and the
// bias table. The network side is 8-bit NHWC (row, column, channel; unsigned with a zero point); the hardware side is signed (value - 0x80).
//
// Naming here is the tensor's own: height = rows, width = columns, and the column is the innermost spatial index in memory, as the document's formula has it
// with W the hardware width. (The Mesa driver names the two the other way round and was only exercised with square tensors; which axis the hardware takes as
// its width for a tensor that is not square has not been checked on hardware.)
//
// Every function takes views and answers false, writing nothing beyond them, when one is too short for the shape given.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::rknn {

inline constexpr uint32_t kFeatureAtom = 16;   // channels stored together (one "feature atomic" of 16 bytes)

// --- feature maps: byte of (row, column, channel) = ((channel / 16) * height * width + row * width + column) * 16 + channel % 16

// Bytes the layout occupies: every 16-channel surface in full.
uint64_t feature_bytes(uint32_t height, uint32_t width, uint32_t channels);
// Bytes to allocate for a tensor: twice that (room for the channel padding to 32 that the hardware works with), as the reference driver does.
uint64_t feature_buffer_bytes(uint32_t height, uint32_t width, uint32_t channels);
constexpr uint64_t feature_offset(uint32_t height, uint32_t width, uint32_t row, uint32_t column, uint32_t channel) {
  return ((uint64_t{channel / kFeatureAtom} * height * width) + uint64_t{row} * width + column) * kFeatureAtom + channel % kFeatureAtom;
}
// NHWC to the hardware layout: value - 0x80, and zero_point - 0x80 in the channels that pad the last surface. Writes feature_bytes().
[[nodiscard]] bool pack_feature(ConstByteView nhwc, uint32_t height, uint32_t width, uint32_t channels, uint8_t zero_point, ByteView out);
// And back: value + 0x80. Reads feature_bytes(), writes height * width * channels.
[[nodiscard]] bool unpack_feature(ConstByteView hardware, uint32_t height, uint32_t width, uint32_t channels, ByteView nhwc);

// --- the raw input of a convolution whose input has one channel: unsigned bytes, one per pixel, row after row (the CNA's converter makes them signed)

// `widened`: the convolution has more than one output channel or an addition is involved; rows are then at least 16 bytes long, filled with the zero point.
constexpr uint32_t raw_row_bytes(uint32_t width, bool widened) { return widened && width < 16 ? 16u : width; }
uint64_t raw_input_bytes(uint32_t height, uint32_t width, bool widened);
[[nodiscard]] bool pack_raw_input(ConstByteView pixels, uint32_t height, uint32_t width, uint8_t zero_point, bool widened, ByteView out);

// --- weights

struct WeightShape {
  uint32_t output_channels = 0;   // real count (depthwise: the channel count; one kernel per channel is stored as one "kernel" over all channels)
  uint32_t kernel_height = 0, kernel_width = 0;
  uint32_t input_channels = 0;    // real count
  bool depthwise = false;
};
// The buffer the hardware is given: kernel_width * kernel_height * OC' * align(IC', 32) * 2, IC' = align(max(IC, 16), 16), OC' = align(OC, 2) (1 for depthwise).
// 0 if the shape has a zero or the size passes 2^32.
uint64_t weight_buffer_bytes(const WeightShape& shape);
// Packs `weights` ([output channel][kernel row][kernel column][input channel]; depthwise [kernel row][kernel column][channel]) as int8 (w - 0x80) in the
// hardware's order: output-channel groups of 32, input-channel groups of 32 (64 for depthwise), kernel row, kernel column, output channel in the group,
// input channel in the group, with the padding and skipping rules of 11.6. `written` gets the bytes produced (the skipped positions make the stream
// shorter than the buffer; the rest of `out` is not touched). False if `weights` is too short, or `out` shorter than the stream.
[[nodiscard]] bool pack_weights(ConstByteView weights, const WeightShape& shape, uint8_t weight_zero_point, ByteView out, uint64_t* written);
// The length of that stream (what pack_weights() writes), without writing it.
uint64_t weight_stream_bytes(const WeightShape& shape);
// The weights of an average pool done as a depthwise convolution: every one 0x90 (16 above the zero point 0x80). Fills kernel_height * kernel_width * channels.
[[nodiscard]] bool fill_average_pool_weights(uint32_t kernel_height, uint32_t kernel_width, uint32_t channels, ByteView out);

// --- bias

// What the stored input zero point contributes to output channel `channel` and has to be taken off its bias:
// the sum over the kernel (and the input channels; depthwise: the channel's own kernel) of (w - weight zero point) * (input zero point - 0x80).
// `weights` must hold the shape (the caller checked).
int64_t bias_correction(ConstByteView weights, const WeightShape& shape, uint8_t weight_zero_point, uint8_t input_zero_point, uint32_t channel);
// The table the DPU reads: one little-endian int32 per output channel, (bias - correction) / 2^truncate_bits rounded toward zero. An empty `bias` means
// zeros. `out` is filled completely: entries beyond the real channels are zero (the DPU is programmed with the padded channel count). False if `weights` or
// `bias` is short, `out` holds fewer than the real channels, or a value does not fit 32 bits.
[[nodiscard]] bool pack_bias_table(ArrayView<const int32_t> bias, ConstByteView weights, const WeightShape& shape, uint8_t weight_zero_point, uint8_t input_zero_point,
                                   uint32_t truncate_bits, ByteView out);

}  // namespace hardware::rknn
