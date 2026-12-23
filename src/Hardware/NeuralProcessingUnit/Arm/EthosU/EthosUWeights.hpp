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

// What the NPU reads besides feature maps (docs/Hardware/Arm/EthosU.Formats.md 1-3, EthosU.md 11.7): the per-channel bias/scale records, the order
// in which a convolution's weights must be supplied (U55/U65 2.1, U85 2.2), and the MLW compressed weight stream ("standard" format, 3) that
// WEIGHT_BASE / WEIGHT_LENGTH point at.
//
// The encoder chooses, per slice, the coding that the document's decoder (3.4) reads back into the same values: Golomb-Rice weight divisor 0-5 (with
// truncated unary where every quotient is at most 2) or uncompressed indices, zero runs with divisor 0-3 or none, and a palette of the most frequent
// values or none, by an estimate of the bits each choice costs. Every slice carries a new palette, so slices never depend on one another.
#pragma once
#include <stdint.h>
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUIdentity.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::ethos_u {

// --- bias/scale records (Formats 1)

struct ScaleRecord {
  int64_t bias = 0;          // U55/U65: signed 40 bits; U85: signed 32 bits
  uint32_t multiplier = 0;   // U85: 31 bits
  uint8_t shift = 0;         // 0-63
};
inline constexpr uint32_t kScaleRecordBytes = 10;
// Bytes of the table for `channels` records: align(channels * 10, 16) on U55/U65, align(channels, 16) * 10 on U85.
uint64_t scale_table_bytes(Product product, uint32_t channels);
// Appends the table (zero padded to its length). False if a field does not fit the device's record, or out of memory (nothing appended then).
[[nodiscard]] bool encode_scale_records(Product product, ArrayView<const ScaleRecord> records, ByteBuffer& out);

// --- weight ordering (Formats 2)

enum class Traversal : uint8_t {
  DepthFirst,   // KERNEL_STRIDE bit 2 = 0
  PartKernel,   // KERNEL_STRIDE bit 2 = 1
  Depthwise,    // NPU_OP_DEPTHWISE
};

// The convolution the weights belong to. `ifm_depth` is the IFM depth of a standard convolution; for a depthwise one it is ignored (the source has one
// input channel per output channel).
struct WeightShape {
  uint32_t ofm_depth = 0, ifm_depth = 0;
  uint32_t kernel_height = 0, kernel_width = 0;   // undilated
  uint32_t dilation_x = 1, dilation_y = 1;        // 1 or 2
  uint32_t stride_x = 1, stride_y = 1;            // 1-3 (the U85 part-kernel order walks the stride phases)
};

// The block configuration the order depends on.
struct WeightLayout {
  Product product = Product::U65;
  Traversal traversal = Traversal::DepthFirst;
  uint32_t ofm_block_depth = 0;    // OFM_BLK_DEPTH
  uint32_t ofm_ublock_depth = 8;   // U55/U65: the configuration's OFM micro-block depth (4 on the U55-32, else 8); U85: of the chosen micro-block (8, 16)
  uint32_t ifm_block_depth = 0;    // U85 only: the IFM block depth of the block configuration
  bool ifm16 = false;              // a 16-bit IFM
  uint32_t macs = 256;             // U85: MACs (the depthwise padding count)
};

// Source weights after the zero point is subtracted (-255..255), OHWI: value (o, ky, kx, i) at ((o * kh + ky) * kw + kx) * I + i, with I = ifm_depth
// for a standard convolution and I = 1 for a depthwise one (then o is the channel). Appends the values in the order the NPU consumes them, zeros where
// the order runs past the tensor. False for a layout or shape the order does not cover, a source too short, or out of memory.
[[nodiscard]] bool order_weights(const WeightLayout& layout, const WeightShape& shape, ArrayView<const int16_t> source, List<int16_t>& out);

// --- MLW stream (Formats 3)

inline constexpr uint32_t kMlwMaxSliceWeights = 32768;   // SLICELEN is 15 bits
inline constexpr uint32_t kWeightStreamAlignment = 16;   // 9.2, 3.5
// Appends the compressed stream of `values` (each -255..255) padded with 0xff to a multiple of 16 bytes (3.5). False for a value out of range or out
// of memory (nothing appended then). `values` may be empty: the stream is then the end marker alone, padded.
[[nodiscard]] bool mlw_encode(ArrayView<const int16_t> values, ByteBuffer& out);

}  // namespace hardware::ethos_u
