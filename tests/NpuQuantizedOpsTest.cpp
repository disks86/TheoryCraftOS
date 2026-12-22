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

// Host test of the quantized 8-bit reference (Hardware/NeuralProcessingUnit/QuantizedOps) against a double-precision computation written here, and of the
// software NPU's kept convolutions (several threads).
//   g++ ... tests/NpuQuantizedOpsTest.cpp tests/HostThreads.cpp src/Hardware/NeuralProcessingUnit/QuantizedOps.cpp
//       src/Hardware/NeuralProcessingUnit/Software/SoftwareNeuralProcessingUnit.cpp src/Math/FloatMath.cpp -pthread
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/NeuralProcessingUnit/QuantizedOps.hpp"
#include "Hardware/NeuralProcessingUnit/Software/SoftwareNeuralProcessingUnit.hpp"
#include "NpuTestCpu.hpp"

using namespace hardware;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

uint64_t g_seed = 0x243F6A8885A308D3ull;
uint32_t rnd() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 7;
  g_seed ^= g_seed << 17;
  return static_cast<uint32_t>(g_seed >> 16);
}
uint32_t rnd(uint32_t low, uint32_t high) { return low + rnd() % (high - low + 1); }
uint32_t bits_of(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}
float float_of(uint32_t b) {
  float f;
  memcpy(&f, &b, 4);
  return f;
}
float random_scale() { return ldexpf(0.5f + (rnd() % 100000) / 200000.0f, static_cast<int>(rnd(0, 12)) - 10); }

struct Case {
  NpuConvolution c;
  std::vector<uint8_t> weights, input;
  std::vector<int32_t> bias;
};

Case random_case(NpuConvolutionKind kind) {
  Case k;
  NpuConvolution& c = k.c;
  c.kind = kind;
  c.kernel_height = rnd(1, 4);
  c.kernel_width = rnd(1, 4);
  c.stride_y = rnd(1, 3);
  c.stride_x = rnd(1, 3);
  c.pad_top = rnd(0, c.kernel_height - 1);
  c.pad_bottom = rnd(0, c.kernel_height - 1);
  c.pad_left = rnd(0, c.kernel_width - 1);
  c.pad_right = rnd(0, c.kernel_width - 1);
  c.input_height = rnd(c.kernel_height, 9);
  c.input_width = rnd(c.kernel_width, 9);
  c.input_channels = rnd(1, 19);
  c.output_channels = kind == NpuConvolutionKind::Standard ? rnd(1, 9) : c.input_channels;
  c.output_height = (c.input_height + c.pad_top + c.pad_bottom - c.kernel_height) / c.stride_y + 1;
  c.output_width = (c.input_width + c.pad_left + c.pad_right - c.kernel_width) / c.stride_x + 1;
  c.input = {bits_of(random_scale()), static_cast<uint8_t>(rnd(0, 255))};
  c.weights_quantization = {bits_of(random_scale()), static_cast<uint8_t>(rnd(0, 255))};
  c.output = {bits_of(random_scale() * 4), static_cast<uint8_t>(rnd(0, 255))};
  if (kind != NpuConvolutionKind::AveragePool) {
    const size_t n = size_t{c.kernel_height} * c.kernel_width * c.input_channels * (kind == NpuConvolutionKind::Standard ? c.output_channels : 1);
    k.weights.resize(n);
    for (uint8_t& w : k.weights) w = static_cast<uint8_t>(rnd());
    if (rnd() % 4 != 0) {
      k.bias.resize(c.output_channels);
      for (int32_t& b : k.bias) b = static_cast<int32_t>(rnd() % 20001) - 10000;
    }
  } else {
    c.output.scale_bits = c.input.scale_bits;   // (the usual case; other scales are covered by the convolutions)
    if (rnd() % 2) c.output.scale_bits = bits_of(float_of(c.input.scale_bits) * 0.75f);
  }
  k.input.resize(size_t{c.input_height} * c.input_width * c.input_channels);
  for (uint8_t& x : k.input) x = static_cast<uint8_t>(rnd());
  c.weights = ArrayView<const uint8_t>(k.weights.data(), k.weights.size());
  c.bias = ArrayView<const int32_t>(k.bias.data(), k.bias.size());
  return k;
}

// The real-number result before rounding, straight from the definition.
long double exact(const Case& k, uint32_t oy, uint32_t ox, uint32_t oc) {
  const NpuConvolution& c = k.c;
  const bool pool = c.kind == NpuConvolutionKind::AveragePool;
  int64_t sum = k.bias.empty() ? 0 : k.bias[oc];
  for (uint32_t ky = 0; ky < c.kernel_height; ++ky) {
    for (uint32_t kx = 0; kx < c.kernel_width; ++kx) {
      const int64_t y = int64_t{oy} * c.stride_y + ky - c.pad_top, x = int64_t{ox} * c.stride_x + kx - c.pad_left;
      if (y < 0 || x < 0 || y >= c.input_height || x >= c.input_width) continue;
      if (c.kind == NpuConvolutionKind::Standard) {
        for (uint32_t ic = 0; ic < c.input_channels; ++ic) {
          const int w = k.weights[((size_t{oc} * c.kernel_height + ky) * c.kernel_width + kx) * c.input_channels + ic];
          sum += (int{k.input[(y * c.input_width + x) * c.input_channels + ic]} - c.input.zero_point) * (w - c.weights_quantization.zero_point);
        }
      } else {
        const int w = pool ? 144 : k.weights[(size_t{ky} * c.kernel_width + kx) * c.input_channels + oc];
        const int wz = pool ? 128 : c.weights_quantization.zero_point;
        sum += (int{k.input[(y * c.input_width + x) * c.input_channels + oc]} - c.input.zero_point) * (w - wz);
      }
    }
  }
  const long double ws = pool ? 1.0L / (c.kernel_width * c.kernel_height * 16) : static_cast<long double>(float_of(c.weights_quantization.scale_bits));
  return sum * static_cast<long double>(float_of(c.input.scale_bits)) * ws / static_cast<long double>(float_of(c.output.scale_bits));
}

int expected_byte(long double real, int zero_point, bool* near_tie) {
  const long double fraction = fabsl(real) - floorl(fabsl(real));
  *near_tie = fabsl(fraction - 0.5L) < 1e-6L;
  long double r = roundl(real) + zero_point;   // halves away from zero
  return r < 0 ? 0 : (r > 255 ? 255 : static_cast<int>(r));
}

void test_bit_helpers() {
  quantized::Scale s;
  CHECK(!quantized::split_scale(0, &s) && !quantized::split_scale(0x80000000u, &s) && !quantized::split_scale(bits_of(-1.0f), &s));
  CHECK(!quantized::split_scale(0x7F800000u, &s) && !quantized::split_scale(0x7FC00000u, &s));
  CHECK(quantized::split_scale(bits_of(1.0f), &s) && s.mantissa == 0x800000 && s.exponent == -23);
  CHECK(quantized::split_scale(1, &s) && s.mantissa == 0x800000 && s.exponent == -149 - 23);   // the smallest denormal
  for (int i = 0; i < 20000; ++i) {
    const float f = ldexpf(1.0f + (rnd() & 0x7FFFFF) / 8388608.0f, static_cast<int>(rnd(0, 60)) - 30);
    CHECK(quantized::split_scale(bits_of(f), &s) && ldexp(static_cast<double>(s.mantissa), s.exponent) == static_cast<double>(f));
    const uint32_t n = rnd() | 1, d = rnd() | 1;
    CHECK(quantized::float32_bits_of_ratio(n, d) == bits_of(static_cast<float>(static_cast<double>(n) / d)));
    const uint32_t small_n = rnd(1, 1000), small_d = rnd(1, 100000);
    CHECK(quantized::float32_bits_of_ratio(small_n, small_d) == bits_of(static_cast<float>(static_cast<double>(small_n) / small_d)));
  }
  CHECK(quantized::float32_bits_of_ratio(0, 5) == 0 && quantized::float32_bits_of_ratio(5, 0) == 0);
  CHECK(quantized::float32_bits_of_ratio(1, 1) == bits_of(1.0f) && quantized::float32_bits_of_ratio(0xFFFFFFFFu, 1) == bits_of(4294967296.0f));
  for (uint32_t kw = 1; kw <= 31; ++kw)
    for (uint32_t kh = 1; kh <= 31; ++kh) CHECK(quantized::average_pool_weight_scale_bits(kw, kh) == bits_of(1.0f / static_cast<float>(kw * kh * 16)));
  CHECK(quantized::average_pool_weight_scale_bits(0, 3) == 0 && quantized::average_pool_weight_scale_bits(65536, 65536) == 0);

  // Multipliers against long double.
  for (int i = 0; i < 20000; ++i) {
    const float a = random_scale(), b = random_scale(), c = random_scale();
    quantized::FixedMultiplier m;
    CHECK(quantized::multiplier_of_product_ratio(bits_of(a), bits_of(b), bits_of(c), &m));
    CHECK(m.multiplier >= (1u << 30) && m.multiplier < (1u << 31));
    const long double real = static_cast<long double>(a) * b / c, got = ldexpl(static_cast<long double>(m.multiplier), -m.shift);
    CHECK(fabsl(got - real) <= real * 0x1p-30L);
    CHECK(quantized::multiplier_of_ratio(bits_of(a), bits_of(c), &m));
    const long double real2 = static_cast<long double>(a) / c, got2 = ldexpl(static_cast<long double>(m.multiplier), -m.shift);
    CHECK(fabsl(got2 - real2) <= real2 * 0x1p-30L);
    const int64_t value = static_cast<int64_t>(static_cast<int32_t>(rnd() << 16 | rnd())) * (rnd() % 3 == 0 ? 4096 : 1);
    const long double scaled = static_cast<long double>(value) * got2;
    if (fabsl(scaled) < 0x1p62L) {
      const long double fraction = fabsl(scaled) - floorl(fabsl(scaled));
      if (fabsl(fraction - 0.5L) > 1e-9L) CHECK(m.apply(value) == static_cast<int64_t>(roundl(scaled)));
    }
  }
  quantized::FixedMultiplier m{1u << 30, 30};   // exactly 1
  CHECK(m.apply(5) == 5 && m.apply(-5) == -5 && m.apply(0) == 0 && m.apply(INT64_MAX) == INT64_MAX && m.apply(-INT64_MAX) == -INT64_MAX);
  m = {1u << 30, 31};   // a half: ties away from zero
  CHECK(m.apply(1) == 1 && m.apply(-1) == -1 && m.apply(2) == 1 && m.apply(3) == 2 && m.apply(-3) == -2);
  m = {1u << 30, 200};
  CHECK(m.apply(INT64_MAX) == 0 && m.apply(123) == 0);
  m = {1u << 30, -200};
  CHECK(m.apply(1) == INT64_MAX && m.apply(-1) == -INT64_MAX);
  m = {1u << 30, 93};   // 2^-63
  CHECK(m.apply(INT64_MAX) == 1 && m.apply(int64_t{1} << 62) == 1 && m.apply(int64_t{1} << 61) == 0);
  m = {1u << 30, 94};   // 2^-64
  CHECK(m.apply(INT64_MAX) == 0);
  quantized::FixedMultiplier out;
  CHECK(!quantized::multiplier_of_ratio(0, bits_of(1.0f), &out) && !quantized::multiplier_of_ratio(bits_of(1.0f), 0x7F800000u, &out));
  CHECK(!quantized::multiplier_of_product_ratio(bits_of(1.0f), bits_of(-2.0f), bits_of(1.0f), &out));
}

void test_convolutions() {
  uint64_t values = 0, ties = 0;
  const NpuConvolutionKind kinds[] = {NpuConvolutionKind::Standard, NpuConvolutionKind::Depthwise, NpuConvolutionKind::AveragePool};
  for (int round = 0; round < 900; ++round) {
    Case k = random_case(kinds[round % 3]);
    const NpuConvolution& c = k.c;
    CHECK(quantized::convolution_valid(c));
    CHECK(quantized::input_bytes(c) == k.input.size() && quantized::weight_bytes(c) == k.weights.size());
    std::vector<uint8_t> out(quantized::output_bytes(c) + 4, 0xA5);
    CHECK(quantized::convolve(c, ArrayView<const uint8_t>(k.input.data(), k.input.size()), ArrayView<uint8_t>(out.data(), out.size() - 4)));
    CHECK(out[out.size() - 4] == 0xA5 && out[out.size() - 1] == 0xA5);
    for (uint32_t oy = 0; oy < c.output_height; ++oy) {
      for (uint32_t ox = 0; ox < c.output_width; ++ox) {
        for (uint32_t oc = 0; oc < c.output_channels; ++oc) {
          bool near_tie = false;
          const int want = expected_byte(exact(k, oy, ox, oc), c.output.zero_point, &near_tie);
          const int got = out[(size_t{oy} * c.output_width + ox) * c.output_channels + oc];
          ++values;
          ties += near_tie;
          if (near_tie) CHECK(abs(got - want) <= 1);
          else CHECK(got == want);
        }
      }
    }
    // Views one byte short are refused, and nothing is written.
    std::vector<uint8_t> untouched(out.size(), 0x5A);
    CHECK(!quantized::convolve(c, ArrayView<const uint8_t>(k.input.data(), k.input.size() - 1), ArrayView<uint8_t>(untouched.data(), untouched.size())));
    CHECK(!quantized::convolve(c, ArrayView<const uint8_t>(k.input.data(), k.input.size()), ArrayView<uint8_t>(untouched.data(), quantized::output_bytes(c) - 1)));
    for (uint8_t b : untouched) CHECK(b == 0x5A);
    if (!k.weights.empty()) {
      NpuConvolution cut = c;
      cut.weights = c.weights.first(c.weights.size() - 1);
      CHECK(!quantized::convolution_valid(cut) && quantized::input_bytes(cut) == 0 && quantized::output_bytes(cut) == 0);
    }
    if (k.bias.size() > 1) {   // (an empty bias means zeros)
      NpuConvolution cut = c;
      cut.bias = c.bias.first(c.bias.size() - 1);
      CHECK(!quantized::convolution_valid(cut));
    }
  }
  printf("convolution values compared: %llu (%llu near ties)\n", static_cast<unsigned long long>(values), static_cast<unsigned long long>(ties));
}

void test_refusals() {
  Case k = random_case(NpuConvolutionKind::Standard);
  const NpuConvolution good = k.c;
  CHECK(quantized::convolution_valid(good));
  auto bad = [&](auto change) {
    NpuConvolution c = good;
    change(c);
    return !quantized::convolution_valid(c);
  };
  CHECK(bad([](NpuConvolution& c) { c.input_height = 0; }));
  CHECK(bad([](NpuConvolution& c) { c.input_width = 0; }));
  CHECK(bad([](NpuConvolution& c) { c.input_channels = 0; }));
  CHECK(bad([](NpuConvolution& c) { c.output_channels = 0; }));
  CHECK(bad([](NpuConvolution& c) { c.kernel_height = 0; }));
  CHECK(bad([](NpuConvolution& c) { c.kernel_width = 0; }));
  CHECK(bad([](NpuConvolution& c) { c.stride_x = 0; }));
  CHECK(bad([](NpuConvolution& c) { c.stride_y = 0; }));
  CHECK(bad([](NpuConvolution& c) { c.stride_y = 65536; }));
  CHECK(bad([](NpuConvolution& c) { c.input_width = 65536; }));
  CHECK(bad([](NpuConvolution& c) { c.output_height += 1; }));
  CHECK(bad([](NpuConvolution& c) { c.output_width += 1; }));
  CHECK(bad([](NpuConvolution& c) { c.pad_top = c.kernel_height; }));
  CHECK(bad([](NpuConvolution& c) { c.pad_right = c.kernel_width; }));
  CHECK(bad([](NpuConvolution& c) { c.input.scale_bits = 0; }));
  CHECK(bad([](NpuConvolution& c) { c.weights_quantization.scale_bits = 0x7F800000u; }));
  CHECK(bad([](NpuConvolution& c) { c.output.scale_bits = 0xBF800000u; }));
  CHECK(bad([](NpuConvolution& c) { c.kind = NpuConvolutionKind::AveragePool; }));   // (weights given)
  CHECK(bad([](NpuConvolution& c) { c.kind = NpuConvolutionKind::Depthwise; c.output_channels = c.input_channels + 1; }));
  CHECK(bad([](NpuConvolution& c) { c.kernel_height = 200; c.kernel_width = 200; c.input_height = 300; c.input_width = 300; c.pad_top = c.pad_bottom = c.pad_left = c.pad_right = 0;
                                    c.output_height = (300 - 200) / c.stride_y + 1; c.output_width = (300 - 200) / c.stride_x + 1; }));   // too many products for 32 bits
  NpuConvolution kernel_larger = good;
  kernel_larger.input_height = 1;
  kernel_larger.kernel_height = 3;
  kernel_larger.pad_top = kernel_larger.pad_bottom = 0;
  CHECK(!quantized::convolution_valid(kernel_larger));
  uint8_t byte = 0;
  CHECK(!quantized::convolve(kernel_larger, ArrayView<const uint8_t>(&byte, 1), ArrayView<uint8_t>(&byte, 1)));
}

void test_add() {
  uint64_t values = 0, ties = 0;
  for (int round = 0; round < 400; ++round) {
    const size_t n = rnd(1, 300);
    std::vector<uint8_t> a(n), b(n), out(n + 2, 0xA5);
    for (size_t i = 0; i < n; ++i) a[i] = static_cast<uint8_t>(rnd()), b[i] = static_cast<uint8_t>(rnd());
    const float sa = random_scale(), sb = round % 5 == 0 ? sa : random_scale(), so = (sa + sb) * (0.5f + (rnd() % 100) / 50.0f);
    const NpuQuantization qa{bits_of(sa), static_cast<uint8_t>(rnd())}, qb{bits_of(sb), static_cast<uint8_t>(rnd())}, qo{bits_of(so), static_cast<uint8_t>(rnd())};
    CHECK(quantized::add(ArrayView<const uint8_t>(a.data(), n), qa, ArrayView<const uint8_t>(b.data(), n), qb, ArrayView<uint8_t>(out.data(), n), qo));
    CHECK(out[n] == 0xA5 && out[n + 1] == 0xA5);
    for (size_t i = 0; i < n; ++i) {
      const long double real = (static_cast<long double>(sa) * (int{a[i]} - qa.zero_point) + static_cast<long double>(sb) * (int{b[i]} - qb.zero_point)) / so;
      bool near_tie = false;
      const int want = expected_byte(real, qo.zero_point, &near_tie);
      ++values;
      ties += near_tie;
      if (near_tie) CHECK(abs(int{out[i]} - want) <= 1);
      else CHECK(int{out[i]} == want);
    }
    CHECK(!quantized::add(ArrayView<const uint8_t>(a.data(), n - 1), qa, ArrayView<const uint8_t>(b.data(), n), qb, ArrayView<uint8_t>(out.data(), n), qo));
    CHECK(!quantized::add(ArrayView<const uint8_t>(a.data(), n), qa, ArrayView<const uint8_t>(b.data(), n - 1), qb, ArrayView<uint8_t>(out.data(), n), qo));
    CHECK(!quantized::add(ArrayView<const uint8_t>(a.data(), n), NpuQuantization{0, 0}, ArrayView<const uint8_t>(b.data(), n), qb, ArrayView<uint8_t>(out.data(), n), qo));
  }
  // Extreme scale ratios saturate instead of wrapping.
  uint8_t a = 255, b = 255, out = 7;
  CHECK(quantized::add(ArrayView<const uint8_t>(&a, 1), {bits_of(1e30f), 0}, ArrayView<const uint8_t>(&b, 1), {bits_of(1e30f), 0}, ArrayView<uint8_t>(&out, 1), {bits_of(1e-30f), 0}) && out == 255);
  CHECK(quantized::add(ArrayView<const uint8_t>(&a, 1), {bits_of(1e30f), 255}, ArrayView<const uint8_t>(&b, 1), {bits_of(1e30f), 0}, ArrayView<uint8_t>(&out, 1), {bits_of(1e-30f), 0}) && out == 255);
  a = 0;
  b = 0;
  CHECK(quantized::add(ArrayView<const uint8_t>(&a, 1), {bits_of(1e30f), 255}, ArrayView<const uint8_t>(&b, 1), {bits_of(1e30f), 255}, ArrayView<uint8_t>(&out, 1), {bits_of(1e-30f), 0}) && out == 0);
  CHECK(quantized::add(ArrayView<const uint8_t>(&a, 1), {bits_of(1e-30f), 255}, ArrayView<const uint8_t>(&b, 1), {bits_of(1e-30f), 255}, ArrayView<uint8_t>(&out, 1), {bits_of(1e30f), 9}) && out == 9);
  printf("addition values compared: %llu (%llu near ties)\n", static_cast<unsigned long long>(values), static_cast<unsigned long long>(ties));
}

void test_software_unit() {
  TestCpu cpu;
  TestScheduler scheduler;
  drivertest::DmaArena arena;
  {
    SoftwareNeuralProcessingUnit unit(cpu, scheduler);
    CHECK(!unit.quantized_in_hardware());
    Case k = random_case(NpuConvolutionKind::Standard);
    CHECK(unit.keep_convolution(k.c) == 0);   // no allocator yet
    unit.set_allocator(&arena);
    std::vector<uint8_t> want(quantized::output_bytes(k.c)), got(want.size());
    CHECK(quantized::convolve(k.c, ArrayView<const uint8_t>(k.input.data(), k.input.size()), ArrayView<uint8_t>(want.data(), want.size())));
    const INeuralProcessingUnit::ConvolutionId id = unit.keep_convolution(k.c);
    CHECK(id != 0);
    // The unit has its own copies: the caller's may go.
    std::vector<uint8_t> input = k.input;
    for (uint8_t& w : k.weights) w = 0;
    for (int32_t& b : k.bias) b = 0;
    CHECK(unit.run_convolution(id, ArrayView<const uint8_t>(input.data(), input.size()), ArrayView<uint8_t>(got.data(), got.size())) && got == want);
    CHECK(!unit.run_convolution(id, ArrayView<const uint8_t>(input.data(), input.size() - 1), ArrayView<uint8_t>(got.data(), got.size())));
    CHECK(!unit.run_convolution(id, ArrayView<const uint8_t>(input.data(), input.size()), ArrayView<uint8_t>(got.data(), got.size() - 1)));
    CHECK(!unit.run_convolution(0, ArrayView<const uint8_t>(input.data(), input.size()), ArrayView<uint8_t>(got.data(), got.size())));
    CHECK(!unit.run_convolution(id + 1, ArrayView<const uint8_t>(input.data(), input.size()), ArrayView<uint8_t>(got.data(), got.size())));
    unit.drop_convolution(id);
    unit.drop_convolution(id);   // twice: ignored
    unit.drop_convolution(0);
    CHECK(!unit.run_convolution(id, ArrayView<const uint8_t>(input.data(), input.size()), ArrayView<uint8_t>(got.data(), got.size())));
    CHECK(arena.live_heap_allocations() == 0);

    // A description that is not valid is not kept; neither is one when memory runs out (at each allocation), and nothing leaks.
    Case fresh = random_case(NpuConvolutionKind::Depthwise);
    while (fresh.bias.empty()) fresh = random_case(NpuConvolutionKind::Depthwise);
    NpuConvolution wrong = fresh.c;
    wrong.output_width += 1;
    CHECK(unit.keep_convolution(wrong) == 0);
    for (uint32_t fail = 0; fail < 3; ++fail) {
      arena.fail_after(fail);
      CHECK(unit.keep_convolution(fresh.c) == 0);
      arena.clear_failures();
      CHECK(arena.live_heap_allocations() == 0);
    }
    // The table fills, ids differ, and a dropped slot is used again under a new id.
    std::vector<INeuralProcessingUnit::ConvolutionId> ids;
    for (uint32_t i = 0; i < SoftwareNeuralProcessingUnit::kMostConvolutions; ++i) {
      ids.push_back(unit.keep_convolution(fresh.c));
      CHECK(ids.back() != 0 && ids.back() != id);
      for (size_t j = 0; j + 1 < ids.size(); ++j) CHECK(ids[j] != ids.back());
    }
    CHECK(unit.keep_convolution(fresh.c) == 0);
    unit.drop_convolution(ids[5]);
    const INeuralProcessingUnit::ConvolutionId again = unit.keep_convolution(fresh.c);
    CHECK(again != 0 && again != ids[5]);
    for (auto other : ids) CHECK(other != again);

    // Addition through the unit.
    uint8_t a[3] = {10, 20, 30}, b[3] = {1, 2, 3}, sum[3] = {};
    const NpuQuantization one{bits_of(1.0f), 0};
    CHECK(unit.add_quantized(ArrayView<const uint8_t>(a, 3), one, ArrayView<const uint8_t>(b, 3), one, ArrayView<uint8_t>(sum, 3), one) && sum[0] == 11 && sum[2] == 33);
    CHECK(!unit.add_quantized(ArrayView<const uint8_t>(a, 2), one, ArrayView<const uint8_t>(b, 3), one, ArrayView<uint8_t>(sum, 3), one));

    // Several threads keep, run and drop at once; two more run one shared convolution all the while.
    Case shared_case = random_case(NpuConvolutionKind::Standard);
    unit.drop_convolution(ids[6]);
    unit.drop_convolution(ids[7]);
    unit.drop_convolution(ids[8]);
    unit.drop_convolution(ids[9]);
    unit.drop_convolution(ids[10]);
    const INeuralProcessingUnit::ConvolutionId shared = unit.keep_convolution(shared_case.c);
    CHECK(shared != 0);
    std::vector<uint8_t> shared_want(quantized::output_bytes(shared_case.c));
    CHECK(quantized::convolve(shared_case.c, ArrayView<const uint8_t>(shared_case.input.data(), shared_case.input.size()), ArrayView<uint8_t>(shared_want.data(), shared_want.size())));
    std::vector<std::thread> threads;
    std::vector<Case> cases;
    for (int t = 0; t < 4; ++t) cases.push_back(random_case(t % 2 ? NpuConvolutionKind::Depthwise : NpuConvolutionKind::AveragePool));
    for (int t = 0; t < 4; ++t) {
      threads.emplace_back([&, t] {
        const Case& mine = cases[t];
        std::vector<uint8_t> expect(quantized::output_bytes(mine.c)), result(expect.size());
        CHECK(quantized::convolve(mine.c, ArrayView<const uint8_t>(mine.input.data(), mine.input.size()), ArrayView<uint8_t>(expect.data(), expect.size())));
        for (int i = 0; i < 300; ++i) {
          const INeuralProcessingUnit::ConvolutionId own = unit.keep_convolution(mine.c);
          CHECK(own != 0 && own != shared);
          CHECK(unit.run_convolution(own, ArrayView<const uint8_t>(mine.input.data(), mine.input.size()), ArrayView<uint8_t>(result.data(), result.size())) && result == expect);
          unit.drop_convolution(own);
          CHECK(!unit.run_convolution(own, ArrayView<const uint8_t>(mine.input.data(), mine.input.size()), ArrayView<uint8_t>(result.data(), result.size())));
        }
      });
    }
    for (int t = 0; t < 2; ++t) {
      threads.emplace_back([&] {
        std::vector<uint8_t> result(shared_want.size());
        for (int i = 0; i < 300; ++i)
          CHECK(unit.run_convolution(shared, ArrayView<const uint8_t>(shared_case.input.data(), shared_case.input.size()), ArrayView<uint8_t>(result.data(), result.size())) && result == shared_want);
      });
    }
    for (std::thread& thread : threads) thread.join();
  }
  CHECK(arena.live_heap_allocations() == 0);   // the unit's destructor gave the rest back
}

}  // namespace

int main() {
  test_bit_helpers();
  test_convolutions();
  test_refusals();
  test_add();
  test_software_unit();
  if (g_failed) {
    printf("NpuQuantizedOpsTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("NpuQuantizedOpsTest: all passed\n");
  return 0;
}
