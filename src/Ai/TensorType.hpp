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

// How the numbers of a model's tensors are stored: as floats, or quantized to a few bits each in blocks that share a scale. The numbers of the types are those
// of the GGUF file format.
//
// A quantized block holds `block_weights` weights. They come in groups (16 or 32 weights) with a scale and, in some types, an offset of their own:
//     weight = q * scale + offset,   q a small integer
// The "K" types pack 8 or 16 groups into a block of 256 weights, with the groups' scales themselves quantized against two floats of the block.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace ai {

enum class TensorType : uint32_t {
  F32 = 0, F16 = 1, Q4_0 = 2, Q4_1 = 3, Q5_0 = 6, Q5_1 = 7, Q8_0 = 8, Q2_K = 10, Q3_K = 11, Q4_K = 12, Q5_K = 13, Q6_K = 14, IQ2_XXS = 16, IQ2_XS = 17, IQ3_XXS = 18, IQ1_S = 19,
  IQ4_NL = 20, IQ3_S = 21, IQ2_S = 22, IQ4_XS = 23, IQ1_M = 29, BF16 = 30,
};

struct TensorTypeInfo {
  const char* name;
  uint32_t block_weights;      // weights in a block (1 for the float types)
  uint32_t block_bytes;
};
// nullptr for a type this engine does not know (a number out of a file).
const TensorTypeInfo* tensor_type_info(uint32_t type);
inline const TensorTypeInfo& tensor_type_info(TensorType type) { return *tensor_type_info(static_cast<uint32_t>(type)); }
// The bytes of a row of `columns` weights; 0 if that is no whole number of blocks.
uint64_t tensor_row_bytes(TensorType type, uint64_t columns);
inline bool is_float_type(TensorType type) { return type == TensorType::F32 || type == TensorType::F16 || type == TensorType::BF16; }

// The sixteen steps of the IQ4 types, which are not evenly spaced (part of the format).
inline constexpr int8_t kIq4Steps[16] = {-127, -104, -83, -65, -49, -35, -22, -10, 1, 13, 25, 38, 53, 69, 89, 113};

// A run of at most 256 weights taken apart: integers, with a scale and an offset for every 16 of them.
struct UnpackedWeights {
  static constexpr uint32_t kWeights = 256, kGroup = 16, kGroups = kWeights / kGroup;
  alignas(64) int8_t q[kWeights];
  alignas(64) float scale[kGroups];
  alignas(64) float offset[kGroups];
};
// Takes the blocks at the start of `blocks` apart, up to 256 weights; returns how many there were (a multiple of 32). Only for quantized types.
uint32_t unpack_weights(TensorType type, ConstByteView blocks, UnpackedWeights* out);
// Whether the type's offsets are always zero.
bool tensor_type_symmetric(TensorType type);

float half_to_float(uint16_t half);
uint16_t float_to_half(float value);      // rounds to nearest even

// A whole row as floats. False if `row` is not out.size() weights long.
[[nodiscard]] bool dequantize_row(TensorType type, ConstByteView row, ArrayView<float> out);

}  // namespace ai
