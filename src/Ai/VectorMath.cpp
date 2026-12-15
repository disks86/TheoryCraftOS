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

#include "Ai/VectorMath.hpp"

namespace ai {

namespace {

float quantize_32(const float* x, int8_t* q, float* sums) {
  float most = 0;
  for (int i = 0; i < 32; ++i) {
    const float a = __builtin_fabsf(x[i]);
    most = a > most ? a : most;
  }
  const float scale = most / 127.0f, inverse = most > 0 ? 127.0f / most : 0;
  sums[0] = sums[1] = 0;
  for (int i = 0; i < 32; ++i) {
    const float v = x[i] * inverse;
    q[i] = static_cast<int8_t>(static_cast<int32_t>(v + (v >= 0 ? 0.5f : -0.5f)));
    sums[i / 16] += x[i];
  }
  return scale;
}

float dot_unpacked(const UnpackedWeights& w, const int8_t* q, const float* scales, const float* sums, uint32_t count) {
  float total = 0;
  for (uint32_t g = 0; g < count / 16; ++g) {
    int32_t sum = 0;
    for (uint32_t i = g * 16; i < g * 16 + 16; ++i) sum += w.q[i] * q[i];
    total += static_cast<float>(sum) * w.scale[g] * scales[g / 2] + w.offset[g] * sums[g];
  }
  return total;
}

float dot_f32(const float* a, const float* b, uint64_t count) {
  float lanes[8] = {}, total = 0;
  uint64_t i = 0;
  for (; i + 8 <= count; i += 8)
    for (int k = 0; k < 8; ++k) lanes[k] += a[i + k] * b[i + k];
  for (; i < count; ++i) total += a[i] * b[i];
  for (const float lane : lanes) total += lane;
  return total;
}

float dot_f16(const uint16_t* a, const float* b, uint64_t count) {
  float total = 0;
  for (uint64_t i = 0; i < count; ++i) total += half_to_float(a[i]) * b[i];
  return total;
}

void add_scaled_f16(float* y, const uint16_t* x, float scale, uint64_t count) {
  for (uint64_t i = 0; i < count; ++i) y[i] += half_to_float(x[i]) * scale;
}

void to_f16(const float* x, uint16_t* out, uint64_t count) {
  for (uint64_t i = 0; i < count; ++i) out[i] = float_to_half(x[i]);
}

constexpr VectorMath kPortable = {"portable", quantize_32, unpack_weights, dot_unpacked, dot_f32, dot_f16, add_scaled_f16, to_f16};

#if defined(__x86_64__)
bool has_avx2() {
  uint32_t a = 1, b = 0, c = 0, d = 0;
  __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
  constexpr uint32_t kFma = 1u << 12, kOsXsave = 1u << 27, kAvx = 1u << 28, kF16c = 1u << 29, kNeeded = kFma | kOsXsave | kAvx | kF16c;
  if ((c & kNeeded) != kNeeded) return false;
  a = 7, c = 0;
  __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
  if (!(b & 1u << 5)) return false;
  uint32_t low, high;
  __asm__ volatile("xgetbv" : "=a"(low), "=d"(high) : "c"(0));
  return (low & 6) == 6;      // (the system keeps the SSE and AVX registers)
}
#endif

}  // namespace

const VectorMath& portable_math() { return kPortable; }

const VectorMath& vector_math(bool wide) {
#if defined(__x86_64__)
  if (wide && has_avx2()) return avx2_math();
#endif
  (void)wide;
  return kPortable;
}

}  // namespace ai
