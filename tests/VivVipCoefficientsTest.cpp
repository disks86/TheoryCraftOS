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

// Host test of the NN coefficient coders (src/Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipCoefficients, VipNpu.md 11.5 and 11.6):
// streams worked out by hand from the document, every encoded buffer decoded again by the decoder models of tests/FakeVivVipCoefficients.hpp
// (written from the document, not from the encoder), the z search, the v8 symbol code for every byte, every truncated prefix and every
// single-bit flip of encoded buffers through the decoders, and every refusal including memory running out at each allocation.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipCoefficients.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipTiling.hpp"
#include "DmaArena.hpp"
#include "FakeVivVipCoefficients.hpp"

using namespace hardware::viv_vip;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const unsigned long long va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, va, vb); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_arena;

uint32_t g_seed = 0x12345678;
uint32_t next_random() {
  g_seed = g_seed * 1664525u + 1013904223u;
  return g_seed >> 8;
}

struct Case {
  std::vector<uint8_t> weights;
  std::vector<int32_t> biases;
  VivVipKernelSet set;
  vivvipmodel::Shape shape;
};

// A kernel set with `zero_share` percent of zero-point weights.
Case make_case(uint32_t cores, uint32_t oc, uint32_t z, uint32_t k1, uint32_t k2, uint32_t superblocks, uint8_t wzp, uint8_t izp,
               uint32_t zero_share, bool depthwise_v8 = false) {
  Case c;
  const uint32_t values = (depthwise_v8 ? 1 : z) * k1 * k2;
  c.weights.resize(static_cast<size_t>(oc) * values);
  for (uint8_t& w : c.weights) w = next_random() % 100 < zero_share ? wzp : static_cast<uint8_t>(next_random());
  c.biases.resize(oc);
  for (int32_t& b : c.biases) b = static_cast<int32_t>(next_random() % 200000) - 100000;
  c.set.weights = ConstByteView(c.weights.data(), c.weights.size());
  c.set.biases = ArrayView<const int32_t>(c.biases.data(), c.biases.size());
  c.set.output_channels = oc;
  c.set.input_channels = z;
  c.set.kernel_xy = k1;
  c.set.kernel_y = k2;
  c.set.weight_zero_point = wzp;
  c.set.input_zero_point = izp;
  c.set.depthwise = depthwise_v8;
  c.set.output_plane = 49;
  c.set.input_x_size = 7;
  c.shape.nn_cores = cores;
  c.shape.output_channels = oc;
  c.shape.input_channels = z;
  c.shape.kernel_xy = k1;
  c.shape.kernel_y = k2;
  c.shape.superblocks = superblocks;
  c.shape.weight_zero_point = wzp;
  c.shape.depthwise = depthwise_v8;
  c.shape.input_x_size = 7;
  return c;
}

std::vector<uint8_t> contents_of(const ByteBuffer& b) {
  const ConstByteView v = b.view();
  return std::vector<uint8_t>(v.data(), v.data() + v.size());
}

uint32_t word(const std::vector<uint8_t>& b, uint64_t at) { return vivvipmodel::le32(b, at); }

// The bias fields the document defines, computed here independently.
uint32_t v7_bias_field(const Case& c, uint32_t oc) {
  const uint32_t values = c.set.input_channels * c.set.kernel_xy * c.set.kernel_y;
  int64_t sum = 0;
  for (uint32_t i = 0; i < values; ++i) sum += int(c.weights[oc * values + i]) - int(c.set.weight_zero_point);
  return static_cast<uint32_t>(c.biases[oc] - sum * c.set.input_zero_point);
}
uint32_t v8_bias_field(const Case& c, uint32_t oc) {
  const uint32_t values = static_cast<uint32_t>(c.weights.size() / c.set.output_channels);
  int64_t sum = 0;
  for (uint32_t i = 0; i < values; ++i) sum += int(c.weights[oc * values + i]) - int(c.set.weight_zero_point);
  return static_cast<uint32_t>(c.biases[oc] + sum * (128 - int(c.set.input_zero_point)));
}

// Encode with v7 at a fixed z, decode, and compare everything the stream carries.
bool v7_round_trip(Case& c, uint32_t zrl, bool check_flips = false) {
  ByteBuffer out(g_arena);
  VivVipCoefficientInfo info;
  const CoefficientError e = encode_coefficients_v7_with(c.set, c.shape.nn_cores, zrl, c.shape.superblocks, out, &info);
  if (e != CoefficientError::None) {
    printf("  v7 encode refused: %s\n", coefficient_error_name(e));
    return false;
  }
  const std::vector<uint8_t> buffer = contents_of(out);
  vivvipmodel::Decoded d;
  c.shape.max_zrl_bits = zrl;
  if (!vivvipmodel::decode_v7(buffer, c.shape, &d)) {
    printf("  v7 decode: %s\n", d.error.c_str());
    return false;
  }
  bool ok = info.total_bytes == buffer.size() && info.zrl_bits == zrl;
  const uint32_t oc_count = c.set.output_channels;
  const uint32_t values = c.set.input_channels * c.set.kernel_xy * c.set.kernel_y;
  ok &= d.weights.size() == info.padded_channels;
  for (uint32_t oc = 0; oc < d.weights.size(); ++oc) {
    for (uint32_t i = 0; i < values; ++i) {
      const uint8_t expected = oc < oc_count ? c.weights[oc * values + i] : c.set.weight_zero_point;
      ok &= d.weights[oc][i] == expected;
    }
    ok &= d.bias[oc] == (oc < oc_count ? v7_bias_field(c, oc) : 0u);
    ok &= d.offset[oc] == (c.set.addition ? static_cast<uint32_t>(c.set.addition_offset) : c.set.output_plane * oc);
  }
  // Header: core sizes, the cache size.
  uint32_t largest = 0;
  for (uint32_t core = 0; core < info.cores_used; ++core) {
    ok &= word(buffer, 4 * core) == info.stream_bytes[core];
    largest = info.stream_bytes[core] > largest ? info.stream_bytes[core] : largest;
  }
  ok &= info.cache_bytes == largest * info.cores_used;
  if (check_flips) {
    // Every truncated prefix and every single-bit flip: the decoder never reads outside, and rejects or decodes something else.
    for (size_t length = 0; length < buffer.size(); ++length) {
      std::vector<uint8_t> cut(buffer.begin(), buffer.begin() + length);
      vivvipmodel::Decoded t;
      if (vivvipmodel::decode_v7(cut, c.shape, &t)) {
        printf("  truncation to %zu accepted\n", length);
        ok = false;
      }
    }
    for (size_t bit = 0; bit < buffer.size() * 8; ++bit) {
      std::vector<uint8_t> flipped = buffer;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      vivvipmodel::Decoded f;
      if (vivvipmodel::decode_v7(flipped, c.shape, &f) && f.weights == d.weights && f.bias == d.bias && f.offset == d.offset &&
          f.zrl_bits == d.zrl_bits) {
        printf("  flip of bit %zu went unseen\n", bit);
        ok = false;
      }
    }
  }
  return ok;
}

bool v8_round_trip(Case& c, bool check_flips = false) {
  ByteBuffer out(g_arena);
  VivVipCoefficientInfo info;
  const CoefficientError e = encode_coefficients_v8(c.set, c.shape.nn_cores, c.shape.superblocks, out, &info);
  if (e != CoefficientError::None) {
    printf("  v8 encode refused: %s\n", coefficient_error_name(e));
    return false;
  }
  const std::vector<uint8_t> buffer = contents_of(out);
  vivvipmodel::Decoded d;
  if (!vivvipmodel::decode_v8(buffer, c.shape, &d)) {
    printf("  v8 decode: %s\n", d.error.c_str());
    return false;
  }
  bool ok = info.total_bytes == buffer.size() && info.cache_bytes == buffer.size() && d.symbol_map == info.symbol_map;
  const uint32_t values = static_cast<uint32_t>(c.weights.size() / c.set.output_channels);
  for (uint32_t oc = 0; oc < c.set.output_channels; ++oc) {
    for (uint32_t i = 0; i < values; ++i) ok &= d.weights[oc][i] == c.weights[oc * values + i];
    ok &= d.bias[oc] == v8_bias_field(c, oc);
  }
  for (uint32_t core = 0; core < info.cores_used; ++core) ok &= word(buffer, 0x1C + 4 * core) == info.stream_bytes[core];
  if (check_flips) {
    for (size_t length = 0; length < buffer.size(); ++length) {
      std::vector<uint8_t> cut(buffer.begin(), buffer.begin() + length);
      vivvipmodel::Decoded t;
      if (vivvipmodel::decode_v8(cut, c.shape, &t)) {
        printf("  truncation to %zu accepted\n", length);
        ok = false;
      }
    }
    for (size_t bit = 0; bit < buffer.size() * 8; ++bit) {
      std::vector<uint8_t> flipped = buffer;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      vivvipmodel::Decoded f;
      if (vivvipmodel::decode_v8(flipped, c.shape, &f) && f.weights == d.weights && f.bias == d.bias) {
        printf("  flip of bit %zu went unseen\n", bit);
        ok = false;
      }
    }
  }
  return ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------

void test_v7_hand_stream() {
  // One core, one 2x2 kernel of one channel, z = 0: z (8), kernels (16), w[0][0], bias (32), w[0][1], w[1][0], w[1][1], offset (32);
  // VendorReference 7.1 has the same shape.
  std::vector<uint8_t> weights = {1, 2, 3, 4};
  std::vector<int32_t> biases = {5};
  VivVipKernelSet k;
  k.weights = ConstByteView(weights.data(), 4);
  k.biases = ArrayView<const int32_t>(biases.data(), 1);
  k.output_channels = 1;
  k.input_channels = 1;
  k.kernel_xy = 2;
  k.kernel_y = 2;
  k.output_plane = 6;
  ByteBuffer out(g_arena);
  VivVipCoefficientInfo info;
  CHECK(encode_coefficients_v7(k, 1, 5, 1, out, &info) == CoefficientError::None);
  const std::vector<uint8_t> b = contents_of(out);
  CHECK_EQ(b.size(), 128);
  CHECK_EQ(word(b, 0), 64);                // header: core 0's stream rounded up to 64
  CHECK_EQ(word(b, 64), 0x01000100);       // z 0, kernels 1, w[0][0] = 1
  CHECK_EQ(word(b, 68), 5);                // bias
  CHECK_EQ(word(b, 72), 0x00040302);       // w[0][1], w[1][0], w[1][1], then the offset's low byte
  CHECK_EQ(word(b, 76), 0);
  for (size_t i = 80; i < b.size(); ++i) CHECK_EQ(b[i], 0);
  CHECK_EQ(info.cache_bytes, 64);
  CHECK_EQ(info.zrl_bits, 0);   // no zero points: z = 0 is the smallest

  // The same kernel with the zero point at 2 and z = 2: w 1, [record (0, 1)], bias, [w 2 is a zero point: pending], w 3 -> record (1, 3),
  // w 4 -> record (0, 4), offset. With input zero point 3 the bias is 5 - ((1-2)+(3-2)+(4-2)) x 3 = -1.
  weights[1] = 2;
  k.weight_zero_point = 2;
  k.input_zero_point = 3;
  CHECK(encode_coefficients_v7_with(k, 1, 2, 1, out, &info) == CoefficientError::None);
  const std::vector<uint8_t> z = contents_of(out);
  // bits: 0-7 z=2, 8-23 k=1, 24-25 run 0, 26-33 value 1, 34-65 bias 0xFFFFFFFF, 66-67 run 1, 68-75 value 3, 76-77 run 0, 78-85 value 4,
  // 86-117 offset 0.
  CHECK_EQ(word(z, 64), 0x04000102);               // z 2, k 1 (bits 8-23), run 0, value 1 bits 26-31 = 1 << 26
  CHECK_EQ(word(z, 68), 0xFFFFFFFCu);              // value bits 32-33 = 0, bias bits 34-63
  CHECK_EQ(word(z, 72), 0x00010037u);              // bias bits 64-65 = 3, run 1 at 66-67, value 3 at 68-75, run 0, value 4 at 78-85
  CHECK_EQ(word(z, 76), 0);
}

void test_v7_orders() {
  // Interleaved, one 3x5 kernel over 2 input channels, z = 0: for z, pairs of a (0-1, then 2): b 0..2 for each a, then b 3..4 for each a.
  {
    Case c = make_case(1, 1, 2, 3, 5, 1, 0, 0, 0);
    for (uint32_t i = 0; i < c.weights.size(); ++i) c.weights[i] = static_cast<uint8_t>(i + 1);
    ByteBuffer out(g_arena);
    VivVipCoefficientInfo info;
    CHECK(encode_coefficients_v7_with(c.set, 1, 0, 1, out, &info) == CoefficientError::None);
    const std::vector<uint8_t> b = contents_of(out);
    // Byte positions in the stream: 0 z, 1-2 kernels, 3 first weight, 4-7 bias, then 8 bits per weight.
    auto index = [](uint32_t z, uint32_t a, uint32_t bb) { return (z * 3 + a) * 5 + bb + 1; };
    std::vector<uint8_t> expected;
    for (uint32_t z = 0; z < 2; ++z)
      for (uint32_t a0 = 0; a0 < 3; a0 += 2) {
        for (uint32_t a = a0; a < a0 + 2 && a < 3; ++a)
          for (uint32_t bb = 0; bb < 3; ++bb) expected.push_back(static_cast<uint8_t>(index(z, a, bb)));
        for (uint32_t a = a0; a < a0 + 2 && a < 3; ++a)
          for (uint32_t bb = 3; bb < 5; ++bb) expected.push_back(static_cast<uint8_t>(index(z, a, bb)));
      }
    CHECK_EQ(b[64 + 3], expected[0]);
    for (size_t i = 1; i < expected.size(); ++i) CHECK_EQ(b[64 + 7 + i], expected[i]);
    CHECK(v7_round_trip(c, 0));
  }
  // Sequential 5x5 (one channel): b is split at 3 only for depthwise or wide inputs.
  for (int split = 0; split < 3; ++split) {
    Case c = make_case(1, 1, 1, 5, 5, 1, 0, 0, 0);
    for (uint32_t i = 0; i < c.weights.size(); ++i) c.weights[i] = static_cast<uint8_t>(i + 1);
    c.set.depthwise = split == 1;
    c.set.input_x_size = c.shape.input_x_size = split == 2 ? 65 : 64;
    c.shape.depthwise = c.set.depthwise;
    ByteBuffer out(g_arena);
    VivVipCoefficientInfo info;
    CHECK(encode_coefficients_v7_with(c.set, 1, 0, 1, out, &info) == CoefficientError::None);
    const std::vector<uint8_t> b = contents_of(out);
    std::vector<uint8_t> expected;
    const uint32_t low = split ? 3 : 5;
    for (uint32_t a0 = 0; a0 < 5; a0 += 2) {
      for (uint32_t a = a0; a < a0 + 2 && a < 5; ++a)
        for (uint32_t bb = 0; bb < low; ++bb) expected.push_back(static_cast<uint8_t>(a * 5 + bb + 1));
      for (uint32_t a = a0; a < a0 + 2 && a < 5; ++a)
        for (uint32_t bb = low; bb < 5; ++bb) expected.push_back(static_cast<uint8_t>(a * 5 + bb + 1));
    }
    CHECK_EQ(b[64 + 3], expected[0]);
    for (size_t i = 1; i < expected.size(); ++i) CHECK_EQ(b[64 + 7 + i], expected[i]);
    CHECK(v7_round_trip(c, 0));
  }
  // Core 6: 1x1, 9 output channels, 8 input channels on one core: block 0 (channels 0-5) of every kernel with the bias after the
  // first weight, then block 1 (6-7) of every kernel with the offset.
  {
    Case c = make_case(1, 9, 8, 1, 1, 1, 0, 0, 0);
    c.set.pointwise = c.shape.pointwise = true;
    for (uint32_t i = 0; i < c.weights.size(); ++i) c.weights[i] = static_cast<uint8_t>(i + 1);
    ByteBuffer out(g_arena);
    VivVipCoefficientInfo info;
    CHECK(encode_coefficients_v7(c.set, 1, 5, 1, out, &info) == CoefficientError::None);
    CHECK_EQ(info.zrl_bits, 0);   // 1x1 kernels: z = 0 without a search
    const std::vector<uint8_t> b = contents_of(out);
    uint32_t at = 64 + 3;
    for (uint32_t oc = 0; oc < 9; ++oc) {
      CHECK_EQ(b[at], oc * 8 + 1);
      CHECK_EQ(word(b, at + 1), static_cast<uint32_t>(v7_bias_field(c, oc)));
      for (uint32_t j = 1; j < 6; ++j) CHECK_EQ(b[at + 4 + j], oc * 8 + j + 1);
      at += 10;
    }
    for (uint32_t oc = 0; oc < 9; ++oc) {
      CHECK_EQ(b[at], oc * 8 + 7);
      CHECK_EQ(b[at + 1], oc * 8 + 8);
      CHECK_EQ(word(b, at + 2), 49 * oc);
      at += 6;
    }
    CHECK(v7_round_trip(c, 0));
    CHECK(v7_round_trip(c, 4));
  }
}

void test_v7_round_trips() {
  const uint32_t shapes[][6] = {
      // cores, oc, z, k1, k2, superblocks
      {1, 1, 1, 3, 3, 1}, {8, 64, 3, 3, 3, 2}, {8, 10, 1, 5, 5, 1}, {6, 10, 4, 3, 3, 1}, {8, 32, 16, 1, 1, 4},
      {2, 17, 2, 7, 7, 3}, {8, 3, 5, 2, 2, 1}, {8, 100, 1, 4, 4, 5}, {4, 24, 9, 1, 1, 2}, {8, 1, 32, 15, 15, 1},
  };
  for (const auto& s : shapes) {
    for (uint32_t zero_share : {0u, 60u, 97u}) {
      for (uint32_t zrl = 0; zrl <= 8; ++zrl) {
        Case c = make_case(s[0], s[1], s[2], s[3], s[4], s[5], static_cast<uint8_t>(next_random()), static_cast<uint8_t>(next_random()),
                           zero_share);
        c.set.pointwise = c.shape.pointwise = s[3] == 1 && s[4] == 1;
        if (!v7_round_trip(c, zrl)) printf("FAILED v7 shape %u %u %u %u %u %u zero %u z %u\n", s[0], s[1], s[2], s[3], s[4], s[5], zero_share, zrl), ++g_failed;
      }
    }
  }
  // Padded channels: 10 channels on 6 cores code 12 slots; the two past OC are zero-point kernels with bias 0 (status file, gaps).
  Case c = make_case(6, 10, 1, 3, 3, 1, 7, 3, 0);
  ByteBuffer out(g_arena);
  VivVipCoefficientInfo info;
  CHECK(encode_coefficients_v7(c.set, 6, 5, 1, out, &info) == CoefficientError::None);
  CHECK_EQ(info.cores_used, 6);
  CHECK_EQ(info.kernels_per_core, 2);
  CHECK_EQ(info.padded_channels, 12);
  // A v7 addition (11.4 step 7): one kernel, the offset replaced by addition_offset, z = 0 without a search.
  Case a = make_case(8, 1, 1, 2, 2, 1, 0, 9, 90);
  a.set.addition = a.shape.addition = true;
  a.set.addition_offset = -77;
  CHECK(encode_coefficients_v7(a.set, 8, 8, 1, out, &info) == CoefficientError::None);
  CHECK_EQ(info.zrl_bits, 0);
  CHECK(v7_round_trip(a, 0));
}

void test_v7_zrl_search() {
  for (int trial = 0; trial < 20; ++trial) {
    Case c = make_case(8, 16, 4, 3, 3, 1, 128, 0, trial * 5);
    ByteBuffer out(g_arena), probe(g_arena);
    VivVipCoefficientInfo info, each;
    CHECK(encode_coefficients_v7(c.set, 8, 5, 1, out, &info) == CoefficientError::None);
    // The search: from 5 down, keep the smallest (ties to the narrower), stop as soon as it grows. Sizes here are the 64-rounded
    // ones, so only check that the chosen z is no worse than every z the rule visited.
    uint64_t chosen = out.size();
    for (int32_t z = 5; z >= static_cast<int32_t>(info.zrl_bits); --z) {
      CHECK(encode_coefficients_v7_with(c.set, 8, static_cast<uint32_t>(z), 1, probe, &each) == CoefficientError::None);
      CHECK(chosen <= probe.size());
    }
    CHECK(v7_round_trip(c, info.zrl_bits));
  }
  // Mostly zero points: some z > 0 must beat z = 0.
  Case c = make_case(1, 4, 8, 5, 5, 1, 3, 0, 98);
  ByteBuffer out(g_arena), plain(g_arena);
  VivVipCoefficientInfo info, flat;
  CHECK(encode_coefficients_v7(c.set, 1, 8, 1, out, &info) == CoefficientError::None);
  CHECK(encode_coefficients_v7_with(c.set, 1, 0, 1, plain, &flat) == CoefficientError::None);
  CHECK(info.zrl_bits > 0);
  CHECK(out.size() < plain.size());
}

void test_v7_runs_at_limit() {
  // Runs longer than 2^z - 1 zero points: the record at the limit carries whatever byte follows, a zero point included.
  for (uint32_t zrl = 1; zrl <= 8; ++zrl) {
    Case c = make_case(1, 1, 1, 15, 15, 1, 42, 1, 100);   // 225 zero points
    c.weights[100] = 7;
    c.weights[224] = 9;
    if (!v7_round_trip(c, zrl)) printf("FAILED long run z %u\n", zrl), ++g_failed;
  }
}

void test_v7_corruption() {
  // Truncations and flips of three small buffers with each kernel order and zero runs.
  Case a = make_case(2, 3, 1, 3, 3, 1, 5, 2, 60);
  CHECK(v7_round_trip(a, 3, true));
  Case b = make_case(2, 2, 3, 2, 2, 1, 1, 2, 50);
  CHECK(v7_round_trip(b, 2, true));
  Case c = make_case(1, 9, 7, 1, 1, 1, 0, 0, 30);
  c.set.pointwise = c.shape.pointwise = true;
  CHECK(v7_round_trip(c, 0, true));
}

// ---------------------------------------------------------------------------------------------------------------------------------

void test_v8_code() {
  // Hand-worked codes under the identity map (symbol i codes length i).
  const uint32_t identity = 0x76543210;
  VivVipV8Code x = v8_code(0x05, identity);   // m = 5, L = 3, P = 0b010
  CHECK_EQ(x.part0, 3);
  CHECK(!x.has_part1);
  CHECK_EQ(x.part2, 2);
  CHECK_EQ(x.part2_bits, 3);
  x = v8_code(0xFA, identity);                // -6: m = 5, P = 0b011
  CHECK_EQ(x.part2, 3);
  x = v8_code(0x10, identity);                // L = 5: part 0 = 2, part 1 = 1 | lsb << 1, part 2 = P >> 1 (4 bits)
  CHECK_EQ(x.part0, 2);
  CHECK(x.has_part1);
  CHECK_EQ(x.part1, 1);
  CHECK_EQ(x.part2, 0);
  CHECK_EQ(x.part2_bits, 4);
  x = v8_code(0xEE, identity);                // ~0x11: sign 1, P = 0b0011 -> lsb 1
  CHECK_EQ(x.part1, 3);
  CHECK_EQ(x.part2, 1);
  x = v8_code(0x00, identity);                // L 0: symbol 0, the single sign bit in part 0
  CHECK_EQ(x.part0, 0);
  CHECK_EQ(x.part2_bits, 0);
  x = v8_code(0xFF, identity);                // L 0, sign 1
  CHECK_EQ(x.part0, 4);
  x = v8_code(0x01, identity);                // L 1: symbol 1
  CHECK_EQ(x.part0, 1);
  x = v8_code(0x40, identity);                // L 7: symbol 7: part 0 = 2, part 1 = 0, part 2 = P (7 bits)
  CHECK_EQ(x.part0, 2);
  CHECK_EQ(x.part1, 0);
  CHECK_EQ(x.part2_bits, 7);
  x = v8_code(0x20, identity);                // L 6: symbol 6: part 1 = 2
  CHECK_EQ(x.part1, 2);
  x = v8_code(0x02, identity);                // L 2: symbol 2, part 0 = 7
  CHECK_EQ(x.part0, 7);
  x = v8_code(0x08, identity);                // L 4: symbol 4, part 0 = 6
  CHECK_EQ(x.part0, 6);
  // Lengths 0..7 cover every byte: 2, 2, 4, ... 128 values.
  uint32_t per_length[8] = {};
  for (uint32_t v = 0; v < 256; ++v) ++per_length[v8_bit_length(static_cast<uint8_t>(v))];
  CHECK_EQ(per_length[0], 2);
  for (uint32_t l = 1; l < 8; ++l) CHECK_EQ(per_length[l], 1u << l);
  // The network sorts by descending count and keeps every length once.
  const uint32_t histogram[8] = {3, 50, 7, 7, 900, 0, 1, 2};
  const uint32_t map = v8_symbol_map(histogram);
  CHECK_EQ(map & 0xF, 4);
  CHECK_EQ((map >> 4) & 0xF, 1);
  uint32_t seen = 0;
  for (uint32_t i = 0; i < 8; ++i) seen |= 1u << ((map >> (4 * i)) & 0xF);
  CHECK_EQ(seen, 0xFF);
  for (uint32_t i = 1; i < 8; ++i) CHECK(histogram[(map >> (4 * (i - 1))) & 0xF] >= histogram[(map >> (4 * i)) & 0xF]);
  const uint32_t flat[8] = {};
  CHECK_EQ(v8_symbol_map(flat), identity);
}

void test_v8_hand_stream() {
  // One channel, one 1x1 kernel whose weight equals the zero point: values 1, 0 (the kernel count), then a block of 9 zeros: 11 values.
  // Lengths: ten of length 0, one of 1: the identity map. Every value is part 0 only (symbol 0 or 1, empty part 2). Odd: one more 0x00
  // and fillers of part 0 = 4: pairs (1,0) (0,0)x5 (4,4) (4,4) = 48 bits.
  std::vector<uint8_t> weights = {77};
  std::vector<int32_t> biases = {-5};
  VivVipKernelSet k;
  k.weights = ConstByteView(weights.data(), 1);
  k.biases = ArrayView<const int32_t>(biases.data(), 1);
  k.output_channels = k.input_channels = k.kernel_xy = k.kernel_y = 1;
  k.weight_zero_point = 77;
  k.input_zero_point = 128;
  ByteBuffer out(g_arena);
  VivVipCoefficientInfo info;
  CHECK(encode_coefficients_v8(k, 6, 1, out, &info) == CoefficientError::None);
  const std::vector<uint8_t> b = contents_of(out);
  CHECK_EQ(b.size(), 0x84);
  CHECK_EQ(b[0], 0x10);                     // version 1
  CHECK_EQ(word(b, 0x14), 0x76543210);      // symbol map
  CHECK_EQ(word(b, 0x1C), 48);              // stream_size[0]
  for (uint32_t c = 1; c < 9; ++c) CHECK_EQ(word(b, 0x1C + 4 * c), 0);
  CHECK_EQ(word(b, 0x40), 0x00000001);
  CHECK_EQ(word(b, 0x44), 0x00009240);      // fillers: part 0 = 4 at bits 36, 39, 42, 45
  for (uint32_t i = 0x48; i < 0x80; ++i) CHECK_EQ(b[i], 0);
  CHECK_EQ(word(b, 0x80), static_cast<uint32_t>(-5));
  CHECK_EQ(info.cache_bytes, 0x84);
}

void test_v8_round_trips() {
  const uint32_t shapes[][6] = {
      {6, 1, 1, 2, 2, 1}, {6, 64, 3, 3, 3, 3}, {8, 10, 1, 5, 5, 1}, {9, 100, 4, 1, 1, 2}, {3, 7, 2, 7, 7, 2},
      {6, 5, 16, 3, 3, 1}, {1, 20, 1, 15, 15, 4}, {4, 33, 2, 4, 4, 2},
  };
  for (const auto& s : shapes) {
    for (uint32_t zero_share : {0u, 50u, 95u}) {
      Case c = make_case(s[0], s[1], s[2], s[3], s[4], s[5], static_cast<uint8_t>(next_random()), static_cast<uint8_t>(next_random()),
                         zero_share);
      if (!v8_round_trip(c)) printf("FAILED v8 shape %u %u %u %u %u %u zero %u\n", s[0], s[1], s[2], s[3], s[4], s[5], zero_share), ++g_failed;
    }
  }
  // Depthwise: every channel count from 1 and from the core count up, every superblock count the split allows: each channel exactly once.
  uint32_t depthwise_cases = 0, depthwise_refused = 0;
  for (uint32_t cores : {1u, 4u, 6u, 8u, 9u}) {
    for (uint32_t oc = 1; oc <= 40; ++oc) {
      if (oc > 1 && oc < cores) continue;   // refused (below)
      const uint32_t per_core = (oc + cores - 1) / cores;
      for (uint32_t s = 1; s <= per_core && s <= 4; ++s) {
        for (uint32_t kk : {2u, 3u, 5u}) {
          Case c = make_case(cores, oc, oc, kk, kk, s, static_cast<uint8_t>(next_random()), 3, 30, true);
          ByteBuffer out(g_arena);
          VivVipCoefficientInfo info;
          const CoefficientError e = encode_coefficients_v8(c.set, cores, s, out, &info);
          if (e == CoefficientError::BadSuperblocks) {   // the last superblock would be negative: refused, never coded wrong
            ++depthwise_refused;
            continue;
          }
          ++depthwise_cases;
          if (!v8_round_trip(c)) printf("FAILED v8 depthwise cores %u oc %u s %u k %u\n", cores, oc, s, kk), ++g_failed;
        }
      }
    }
  }
  printf("  v8 depthwise: %u coded, %u refused\n", depthwise_cases, depthwise_refused);
  CHECK(depthwise_cases > 300);
  Case few = make_case(6, 3, 3, 3, 3, 1, 0, 0, 0, true);
  ByteBuffer out(g_arena);
  VivVipCoefficientInfo info;
  CHECK(encode_coefficients_v8(few.set, 6, 1, out, &info) == CoefficientError::BadShape);
  // Ordinary convolutions over every superblock count.
  for (uint32_t oc : {1u, 6u, 13u, 64u}) {
    for (uint32_t s = 1; s <= (oc + 5) / 6 && s <= 5; ++s) {
      Case c = make_case(6, oc, 2, 3, 3, s, 9, 200, 40);
      ByteBuffer o(g_arena);
      if (encode_coefficients_v8(c.set, 6, s, o, &info) == CoefficientError::BadSuperblocks) continue;
      if (!v8_round_trip(c)) printf("FAILED v8 oc %u s %u\n", oc, s), ++g_failed;
    }
  }
}

// Every superblock count the tiling of 11.9 produces must be one the coders take (the v8 split of 11.6 leaves the last superblock
// non-negative only for some S).
void test_tiling_superblocks_accepted() {
  uint32_t refused = 0, tried = 0;
  for (uint32_t version : {7u, 8u}) {
    for (uint32_t cores : {1u, 2u, 3u, 4u, 6u, 8u, 9u}) {
      for (uint32_t oc = 1; oc <= 260; ++oc) {
        for (uint32_t size : {1u, 7u, 28u, 112u}) {
          for (uint32_t kk : {1u, 3u}) {
            VivVipTilingInput in;
            in.nn_version = version;
            in.nn_cores = cores;
            in.input_buffer_depth = version == 8 ? 9 : 12;
            in.accum_buffer_depth = version == 8 ? 32 : 64;
            in.output_x = in.output_y = size;
            in.output_channels = oc;
            in.kernel_xy = in.kernel_y = kk;
            VivVipTiling t;
            if (compute_tiling(in, &t) != TilingError::None) continue;
            std::vector<uint8_t> w(static_cast<size_t>(oc) * kk * kk, 1);
            std::vector<int32_t> b(oc, 0);
            VivVipKernelSet k;
            k.weights = ConstByteView(w.data(), w.size());
            k.biases = ArrayView<const int32_t>(b.data(), b.size());
            k.output_channels = oc;
            k.input_channels = 1;
            k.kernel_xy = k.kernel_y = kk;
            ByteBuffer out(g_arena);
            VivVipCoefficientInfo info;
            ++tried;
            const CoefficientError e = version == 8 ? encode_coefficients_v8(k, cores, t.superblocks, out, &info)
                                                    : encode_coefficients_v7_with(k, cores, 0, t.superblocks, out, &info);
            if (e != CoefficientError::None) {
              if (refused < 5) printf("  v%u cores %u oc %u size %u k %u S %u: %s\n", version, cores, oc, size, kk, t.superblocks, coefficient_error_name(e));
              ++refused;
            }
          }
        }
      }
    }
  }
  printf("  tiling superblocks: %u tried, %u refused\n", tried, refused);
  CHECK_EQ(refused, 0);
}

void test_v8_corruption() {
  Case a = make_case(3, 4, 2, 3, 3, 1, 10, 100, 40);
  CHECK(v8_round_trip(a, true));
  Case b = make_case(2, 2, 2, 5, 5, 1, 0, 0, 30, true);
  CHECK(v8_round_trip(b, true));
}

// ---------------------------------------------------------------------------------------------------------------------------------

void test_refusals() {
  Case c = make_case(8, 16, 4, 3, 3, 1, 0, 0, 0);
  ByteBuffer out(g_arena);
  VivVipCoefficientInfo info;
  CHECK(encode_coefficients_v7(c.set, 0, 5, 1, out, &info) == CoefficientError::BadCores);
  CHECK(encode_coefficients_v7(c.set, 17, 5, 1, out, &info) == CoefficientError::BadCores);
  CHECK(encode_coefficients_v7(c.set, 8, 9, 1, out, &info) == CoefficientError::BadZrlBits);
  CHECK(encode_coefficients_v7_with(c.set, 8, 9, 1, out, &info) == CoefficientError::BadZrlBits);
  CHECK(encode_coefficients_v7(c.set, 8, 5, 0, out, &info) == CoefficientError::BadSuperblocks);
  CHECK(encode_coefficients_v7(c.set, 8, 5, 3, out, &info) == CoefficientError::BadSuperblocks);   // k = 2
  CHECK(encode_coefficients_v8(c.set, 8, 3, out, &info) == CoefficientError::BadSuperblocks);
  CHECK(encode_coefficients_v8(c.set, 12, 1, out, &info) == CoefficientError::HeaderCores);
  VivVipKernelSet bad = c.set;
  bad.weights = c.set.weights.first(c.set.weights.size() - 1);
  CHECK(encode_coefficients_v7(bad, 8, 5, 1, out, &info) == CoefficientError::BadShape);
  CHECK(encode_coefficients_v8(bad, 8, 1, out, &info) == CoefficientError::BadShape);
  bad = c.set;
  bad.biases = c.set.biases.first(15);
  CHECK(encode_coefficients_v7(bad, 8, 5, 1, out, &info) == CoefficientError::BadShape);
  bad = c.set;
  bad.kernel_xy = 16;
  CHECK(encode_coefficients_v7(bad, 8, 5, 1, out, &info) == CoefficientError::BadShape);
  bad = c.set;
  bad.input_channels = 0;
  CHECK(encode_coefficients_v8(bad, 8, 1, out, &info) == CoefficientError::BadShape);
  bad = c.set;
  bad.addition = true;   // an addition is one kernel of one channel
  CHECK(encode_coefficients_v7(bad, 8, 5, 1, out, &info) == CoefficientError::BadShape);
  // 16-bit kernel count: 65536 x 1 channels per core on one core.
  std::vector<uint8_t> big(65536, 0);
  std::vector<int32_t> big_bias(65536, 0);
  VivVipKernelSet many;
  many.weights = ConstByteView(big.data(), big.size());
  many.biases = ArrayView<const int32_t>(big_bias.data(), big_bias.size());
  many.output_channels = 65536;
  many.input_channels = many.kernel_xy = many.kernel_y = 1;
  CHECK(encode_coefficients_v7(many, 1, 5, 1, out, &info) == CoefficientError::TooManyKernels);
  CHECK(encode_coefficients_v8(many, 1, 1, out, &info) == CoefficientError::TooManyKernels);
  // An output offset past 32 bits.
  Case wide = make_case(8, 16, 1, 1, 1, 1, 0, 0, 0);
  wide.set.output_plane = 0x20000000;
  CHECK(encode_coefficients_v7(wide.set, 8, 5, 1, out, &info) == CoefficientError::TooLarge);
  CHECK(strcmp(coefficient_error_name(CoefficientError::HeaderCores), "?") != 0);
}

void test_out_of_memory() {
  for (int v8 = 0; v8 < 2; ++v8) {
    Case c = make_case(8, 40, 6, 3, 3, 2, 4, 9, 50);
    bool succeeded = false;
    for (uint32_t n = 0; n < 64 && !succeeded; ++n) {
      const uint64_t before = g_arena.live_heap_allocations();
      {
        ByteBuffer out(g_arena);
        VivVipCoefficientInfo info;
        g_arena.fail_after(n);
        const CoefficientError e = v8 ? encode_coefficients_v8(c.set, 8, 2, out, &info) : encode_coefficients_v7(c.set, 8, 5, 2, out, &info);
        g_arena.clear_failures();
        CHECK(e == CoefficientError::None || e == CoefficientError::OutOfMemory);
        succeeded = e == CoefficientError::None;
      }
      CHECK_EQ(g_arena.live_heap_allocations(), before);
    }
    CHECK(succeeded);
  }
}

}  // namespace

int main() {
  test_v7_hand_stream();
  test_v7_orders();
  test_v7_round_trips();
  test_v7_zrl_search();
  test_v7_runs_at_limit();
  test_v7_corruption();
  test_v8_code();
  test_v8_hand_stream();
  test_v8_round_trips();
  test_v8_corruption();
  test_tiling_superblocks_accepted();
  test_refusals();
  test_out_of_memory();
  if (g_failed) {
    printf("VivVipCoefficientsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivVipCoefficientsTest: all passed\n");
  return 0;
}
