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

// Shared pieces of the VIP NPU device tests: random quantized convolutions and their CPU reference (hardware::quantized).
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "Hardware/NeuralProcessingUnit/INeuralProcessingUnit.hpp"
#include "Hardware/NeuralProcessingUnit/QuantizedOps.hpp"

namespace vivviptest {

struct Random {
  uint32_t seed = 0xC0FFEE;
  uint32_t next() {
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
  }
};

inline uint32_t bits_of(float f) { return __builtin_bit_cast(uint32_t, f); }

struct Convolution {
  hardware::NpuConvolution description;
  std::vector<uint8_t> input, weights;
  std::vector<int32_t> bias;
};

// (The vectors are filled before the views are taken; the struct must not be copied afterwards.)
inline void make_convolution(hardware::NpuConvolutionKind kind, uint32_t h, uint32_t w, uint32_t c, uint32_t oc, uint32_t k, uint32_t stride,
                             uint32_t pad_before, uint32_t pad_after, Random& random, Convolution& out) {
  using hardware::NpuConvolutionKind;
  hardware::NpuConvolution& conv = out.description;
  conv.kind = kind;
  conv.input_height = h;
  conv.input_width = w;
  conv.input_channels = c;
  conv.output_channels = kind == NpuConvolutionKind::Standard ? oc : c;
  conv.kernel_height = conv.kernel_width = k;
  conv.stride_x = conv.stride_y = stride;
  conv.pad_top = conv.pad_left = pad_before;
  conv.pad_bottom = conv.pad_right = pad_after;
  conv.output_height = (h + pad_before + pad_after - k) / stride + 1;
  conv.output_width = (w + pad_before + pad_after - k) / stride + 1;
  conv.input = {bits_of(0.02f), static_cast<uint8_t>(random.next())};
  conv.weights_quantization = {bits_of(0.004f), static_cast<uint8_t>(100 + random.next() % 56)};
  conv.output = {bits_of(kind == NpuConvolutionKind::AveragePool ? 0.02f : 0.05f + 0.01f * k), static_cast<uint8_t>(random.next())};
  out.input.resize(static_cast<size_t>(h) * w * c);
  for (uint8_t& v : out.input) v = static_cast<uint8_t>(random.next());
  const size_t weight_count = kind == NpuConvolutionKind::Standard ? static_cast<size_t>(oc) * k * k * c
                              : kind == NpuConvolutionKind::Depthwise ? static_cast<size_t>(k) * k * c : 0;
  out.weights.resize(weight_count);
  for (uint8_t& v : out.weights) v = static_cast<uint8_t>(random.next());
  out.bias.resize(kind == NpuConvolutionKind::AveragePool ? 0 : conv.output_channels);
  for (int32_t& b : out.bias) b = static_cast<int32_t>(random.next() % 4000) - 2000;
  conv.weights = ArrayView<const uint8_t>(out.weights.data(), out.weights.size());
  conv.bias = ArrayView<const int32_t>(out.bias.data(), out.bias.size());
}

inline std::vector<uint8_t> reference(const Convolution& c) {
  std::vector<uint8_t> expected(hardware::quantized::output_bytes(c.description));
  if (!hardware::quantized::convolve(c.description, ArrayView<const uint8_t>(c.input.data(), c.input.size()),
                                     ArrayView<uint8_t>(expected.data(), expected.size())))
    expected.clear();
  return expected;
}

// The outputs more than one step away from the reference (the interface allows one), or the size difference.
inline uint32_t mismatches(const std::vector<uint8_t>& got, const std::vector<uint8_t>& expected) {
  if (got.size() != expected.size() || expected.empty()) return 0xFFFFFFFFu;
  uint32_t worse = 0;
  for (size_t i = 0; i < got.size(); ++i) {
    const int diff = int(got[i]) - int(expected[i]);
    worse += diff > 1 || diff < -1;
  }
  return worse;
}

}  // namespace vivviptest
