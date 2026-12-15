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

// Built with -mavx2 -mfma -mf16c (CMakeLists.txt, tests/run_host_tests.sh): nothing here may run before vector_math() has looked at the processor, and no
// function that other files may share (an inline one of a header) may end up compiled here, so this file keeps to intrinsics and its own functions.
#include "Ai/VectorMath.hpp"

#if defined(__x86_64__)
// (the intrinsics bring functions along that allocate with malloc, which the kernel does not have: these are the names that say they are there already)
#define _MM_MALLOC_H_INCLUDED 1
#define __MM_MALLOC_H 1
#include <immintrin.h>

namespace ai {

namespace {

float sum_8(__m256 v) {
  const __m128 half = _mm_add_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1)), quarter = _mm_add_ps(half, _mm_movehl_ps(half, half));
  return _mm_cvtss_f32(_mm_add_ss(quarter, _mm_movehdup_ps(quarter)));
}

float quantize_32(const float* x, int8_t* q, float* sums) {
  const __m256 magnitude = _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF));
  __m256 v[4], most = _mm256_setzero_ps();
  for (int i = 0; i < 4; ++i) {
    v[i] = _mm256_loadu_ps(x + i * 8);
    most = _mm256_max_ps(most, _mm256_and_ps(v[i], magnitude));
  }
  const __m128 m4 = _mm_max_ps(_mm256_castps256_ps128(most), _mm256_extractf128_ps(most, 1)), m2 = _mm_max_ps(m4, _mm_movehl_ps(m4, m4));
  const float largest = _mm_cvtss_f32(_mm_max_ss(m2, _mm_movehdup_ps(m2)));
  const __m256 inverse = _mm256_set1_ps(largest > 0 ? 127.0f / largest : 0);
  __m256i n[4];
  for (int i = 0; i < 4; ++i) n[i] = _mm256_cvtps_epi32(_mm256_mul_ps(v[i], inverse));
  const __m256i words = _mm256_packs_epi16(_mm256_packs_epi32(n[0], n[1]), _mm256_packs_epi32(n[2], n[3]));
  _mm256_storeu_si256(reinterpret_cast<__m256i*>(q), _mm256_permutevar8x32_epi32(words, _mm256_setr_epi32(0, 4, 1, 5, 2, 6, 3, 7)));
  sums[0] = sum_8(_mm256_add_ps(v[0], v[1]));
  sums[1] = sum_8(_mm256_add_ps(v[2], v[3]));
  return largest / 127.0f;
}

// The types models are mostly made of; the others are taken apart by the portable code.
void unpack_q4_k(const uint8_t* b, UnpackedWeights* out) {      // scale, offset, scales[12], q[128] (see TensorType.cpp)
  const __m256i low = _mm256_set1_epi8(15);
  for (int half = 0; half < 4; ++half) {
    const __m256i bytes = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b + 16 + half * 32));
    _mm256_store_si256(reinterpret_cast<__m256i*>(out->q + half * 64), _mm256_and_si256(bytes, low));
    _mm256_store_si256(reinterpret_cast<__m256i*>(out->q + half * 64 + 32), _mm256_and_si256(_mm256_srli_epi16(bytes, 4), low));
  }
  const float d = half_to_float(static_cast<uint16_t>(b[0] | b[1] << 8)), dmin = -half_to_float(static_cast<uint16_t>(b[2] | b[3] << 8));
  const uint8_t* s = b + 4;
  for (int i = 0; i < 4; ++i) {
    const float scale = d * static_cast<float>(s[i] & 63), offset = dmin * static_cast<float>(s[4 + i] & 63);
    const float late_scale = d * static_cast<float>((s[8 + i] & 15) | (s[i] >> 6) << 4), late_offset = dmin * static_cast<float>(s[8 + i] >> 4 | (s[4 + i] >> 6) << 4);
    out->scale[i * 2] = out->scale[i * 2 + 1] = scale, out->offset[i * 2] = out->offset[i * 2 + 1] = offset;
    out->scale[i * 2 + 8] = out->scale[i * 2 + 9] = late_scale, out->offset[i * 2 + 8] = out->offset[i * 2 + 9] = late_offset;
  }
}

void unpack_q6_k(const uint8_t* b, UnpackedWeights* out) {      // low bits[128], high bits[64], scales[16], scale
  const __m256i low = _mm256_set1_epi8(15), two = _mm256_set1_epi8(0x30), bias = _mm256_set1_epi8(32);
  for (int half = 0; half < 2; ++half) {
    const __m256i a = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b + half * 64)), c = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b + half * 64 + 32));
    const __m256i high = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b + 128 + half * 32));
    const __m256i parts[4] = {_mm256_or_si256(_mm256_and_si256(a, low), _mm256_and_si256(_mm256_slli_epi16(high, 4), two)),
                              _mm256_or_si256(_mm256_and_si256(c, low), _mm256_and_si256(_mm256_slli_epi16(high, 2), two)),
                              _mm256_or_si256(_mm256_and_si256(_mm256_srli_epi16(a, 4), low), _mm256_and_si256(high, two)),
                              _mm256_or_si256(_mm256_and_si256(_mm256_srli_epi16(c, 4), low), _mm256_and_si256(_mm256_srli_epi16(high, 2), two))};
    for (int i = 0; i < 4; ++i) _mm256_store_si256(reinterpret_cast<__m256i*>(out->q + half * 128 + i * 32), _mm256_sub_epi8(parts[i], bias));
  }
  const float d = half_to_float(static_cast<uint16_t>(b[208] | b[209] << 8));
  for (int g = 0; g < 16; ++g) out->scale[g] = d * static_cast<float>(static_cast<int8_t>(b[192 + g])), out->offset[g] = 0;
}

uint32_t unpack(TensorType type, ConstByteView blocks, UnpackedWeights* out) {
  const uint64_t room = blocks.size();
  const uint8_t* b = blocks.data();
  if (type == TensorType::Q4_K && room >= 144) {
    unpack_q4_k(b, out);
    return 256;
  }
  if (type == TensorType::Q6_K && room >= 210) {
    unpack_q6_k(b, out);
    return 256;
  }
  const bool eight = type == TensorType::Q8_0, four = type == TensorType::Q4_0;
  if (!eight && !four) return unpack_weights(type, blocks, out);
  const uint64_t bytes = eight ? 34 : 18;
  uint32_t count = 0;
  for (; count < 256 && (count / 32 + 1) * bytes <= room; count += 32) {
    const uint8_t* block = b + count / 32 * bytes;
    __m256i q;
    if (eight) {
      q = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(block + 2));
    } else {
      const __m128i packed = _mm_loadu_si128(reinterpret_cast<const __m128i*>(block + 2));
      q = _mm256_and_si256(_mm256_set_m128i(_mm_srli_epi16(packed, 4), packed), _mm256_set1_epi8(15));
      q = _mm256_sub_epi8(q, _mm256_set1_epi8(8));
    }
    _mm256_store_si256(reinterpret_cast<__m256i*>(out->q + count), q);
    const uint32_t g = count / 16;
    out->scale[g] = out->scale[g + 1] = half_to_float(static_cast<uint16_t>(block[0] | block[1] << 8));
    out->offset[g] = out->offset[g + 1] = 0;
  }
  return count;
}

float dot_unpacked(const UnpackedWeights& w, const int8_t* q, const float* scales, const float* sums, uint32_t count) {
  __m256 total = _mm256_setzero_ps();
  const __m256i ones = _mm256_set1_epi16(1);
  for (uint32_t i = 0; i < count; i += 32) {
    const __m256i a = _mm256_load_si256(reinterpret_cast<const __m256i*>(w.q + i)), b = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(q + i));
    // |a| * (b with a's sign): the first factor may be unsigned, and two products of at most 128 * 127 fit 16 bits
    const __m256i sum = _mm256_madd_epi16(_mm256_maddubs_epi16(_mm256_abs_epi8(a), _mm256_sign_epi8(b, a)), ones);
    const __m256 scale = _mm256_mul_ps(_mm256_set_m128(_mm_set1_ps(w.scale[i / 16 + 1]), _mm_set1_ps(w.scale[i / 16])), _mm256_set1_ps(scales[i / 32]));
    total = _mm256_fmadd_ps(_mm256_cvtepi32_ps(sum), scale, total);
  }
  const uint32_t groups = count / 16;
  uint32_t g = 0;
  for (; g + 8 <= groups; g += 8) total = _mm256_fmadd_ps(_mm256_load_ps(w.offset + g), _mm256_loadu_ps(sums + g), total);
  float result = sum_8(total);
  for (; g < groups; ++g) result += w.offset[g] * sums[g];
  return result;
}

float dot_f32(const float* a, const float* b, uint64_t count) {
  __m256 s[4] = {_mm256_setzero_ps(), _mm256_setzero_ps(), _mm256_setzero_ps(), _mm256_setzero_ps()};
  uint64_t i = 0;
  for (; i + 32 <= count; i += 32)
    for (int k = 0; k < 4; ++k) s[k] = _mm256_fmadd_ps(_mm256_loadu_ps(a + i + k * 8), _mm256_loadu_ps(b + i + k * 8), s[k]);
  float total = sum_8(_mm256_add_ps(_mm256_add_ps(s[0], s[1]), _mm256_add_ps(s[2], s[3])));
  for (; i < count; ++i) total += a[i] * b[i];
  return total;
}

__m256 load_halves(const uint16_t* p) { return _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p))); }

float dot_f16(const uint16_t* a, const float* b, uint64_t count) {
  __m256 s[4] = {_mm256_setzero_ps(), _mm256_setzero_ps(), _mm256_setzero_ps(), _mm256_setzero_ps()};
  uint64_t i = 0;
  for (; i + 32 <= count; i += 32)
    for (int k = 0; k < 4; ++k) s[k] = _mm256_fmadd_ps(load_halves(a + i + k * 8), _mm256_loadu_ps(b + i + k * 8), s[k]);
  float total = sum_8(_mm256_add_ps(_mm256_add_ps(s[0], s[1]), _mm256_add_ps(s[2], s[3])));
  for (; i < count; ++i) total += half_to_float(a[i]) * b[i];
  return total;
}

void add_scaled_f16(float* y, const uint16_t* x, float scale, uint64_t count) {
  const __m256 factor = _mm256_set1_ps(scale);
  uint64_t i = 0;
  for (; i + 8 <= count; i += 8) _mm256_storeu_ps(y + i, _mm256_fmadd_ps(load_halves(x + i), factor, _mm256_loadu_ps(y + i)));
  for (; i < count; ++i) y[i] += half_to_float(x[i]) * scale;
}

void to_f16(const float* x, uint16_t* out, uint64_t count) {
  uint64_t i = 0;
  for (; i + 8 <= count; i += 8) _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), _mm256_cvtps_ph(_mm256_loadu_ps(x + i), _MM_FROUND_TO_NEAREST_INT));
  for (; i < count; ++i) out[i] = float_to_half(x[i]);
}

constexpr VectorMath kAvx2 = {"AVX2", quantize_32, unpack, dot_unpacked, dot_f32, dot_f16, add_scaled_f16, to_f16};

}  // namespace

const VectorMath& avx2_math() { return kAvx2; }

}  // namespace ai
#endif
