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

// The inner loops of inference on the CPU, in a version for every processor and one for x86 processors with AVX2. The wide registers need
// the kernel to keep them per thread, which it does only for threads made after that was turned on: WorkerPool sees to it, and nothing outside a
// WorkerPool worker may call what vector_math() returns. The functions of portable_math() run anywhere.
#pragma once
#include <stdint.h>
#include "Ai/TensorType.hpp"

namespace ai {

struct VectorMath {
  const char* name;
  // Quantizes 32 floats to -127 .. 127 and returns the scale; *sums gets the sum of the floats for each 16 of them.
  float (*quantize_32)(const float* x, int8_t* q, float* sums);
  // As unpack_weights().
  uint32_t (*unpack)(TensorType type, ConstByteView blocks, UnpackedWeights* out);
  // The product of `count` (a multiple of 32, at most 256) unpacked weights with quantized values: for each group of 16 the integer sum times the group's
  // scale times the values' scale (one for each 32), plus the group's offset times the group's sum.
  float (*dot_unpacked)(const UnpackedWeights& w, const int8_t* q, const float* scales, const float* sums, uint32_t count);
  float (*dot_f32)(const float* a, const float* b, uint64_t count);
  float (*dot_f16)(const uint16_t* a, const float* b, uint64_t count);
  void (*add_scaled_f16)(float* y, const uint16_t* x, float scale, uint64_t count);      // y += x * scale
  void (*to_f16)(const float* x, uint16_t* out, uint64_t count);
};

const VectorMath& portable_math();
// The best version for this processor; `wide`: the AVX registers may be used (see above).
const VectorMath& vector_math(bool wide);
#if defined(__x86_64__)
const VectorMath& avx2_math();      // (VectorMathAvx2.cpp; only on a processor that has AVX2, FMA and F16C)
#endif

}  // namespace ai
