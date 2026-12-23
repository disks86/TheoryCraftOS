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

// Host test of the lowering of operations to NN jobs (src/Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipLowering, VipNpu.md 11.1,
// 11.2, 11.4): hand-checked weight layouts (one-channel pointwise, v8 depthwise reorder, space-to-depth, fully connected shape), every
// refusal, and every lowering run end to end on the NN core model of tests/FakeVivVipEngine.hpp (descriptor packed, coefficients coded,
// tiling and SRAM planned) against the CPU reference hardware::quantized, which a result must equal or miss by one output step
// (DriverArchitecture 4.6), on an NN v7 chip (A311D, C7) and an NN v8 chip (i.MX 8M Plus, C10).
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeVivVipEngine.hpp"
#include "Hardware/NeuralProcessingUnit/QuantizedOps.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipLowering.hpp"

using namespace hardware;
using namespace hardware::viv_vip;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const unsigned long long va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, va, vb); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_arena;
uint32_t g_seed = 0xC0FFEE;
uint32_t next_random() {
  g_seed = g_seed * 1664525u + 1013904223u;
  return g_seed >> 8;
}
uint32_t bits_of(float f) { return __builtin_bit_cast(uint32_t, f); }

VivVipChip chip_of(const char* id) {
  VivVipChip chip;
  for (const VivVipChipEntry& entry : kChipTable)
    if (strcmp(entry.id, id) == 0) CHECK(describe_entry(entry, &chip) == ChipStatus::Npu);
  return chip;
}

struct Tensors {
  std::vector<uint8_t> input, weights;
  std::vector<int32_t> bias;
};

NpuConvolution make_conv(NpuConvolutionKind kind, uint32_t h, uint32_t w, uint32_t c, uint32_t oc, uint32_t k, uint32_t stride,
                         uint32_t pad_before, uint32_t pad_after, Tensors& t) {
  NpuConvolution conv;
  conv.kind = kind;
  conv.input_height = h;
  conv.input_width = w;
  conv.input_channels = c;
  conv.output_channels = kind == NpuConvolutionKind::Standard ? oc : c;
  conv.kernel_height = conv.kernel_width = k;
  conv.stride_x = conv.stride_y = stride;
  conv.pad_top = conv.pad_left = pad_before;
  conv.pad_bottom = conv.pad_right = pad_after;
  conv.output_height = (h + 2 * 0 + pad_before + pad_after - k) / stride + 1;
  conv.output_width = (w + pad_before + pad_after - k) / stride + 1;
  conv.input = {bits_of(0.02f), static_cast<uint8_t>(next_random())};
  conv.weights_quantization = {bits_of(0.004f), static_cast<uint8_t>(100 + next_random() % 56)};
  conv.output = {bits_of(kind == NpuConvolutionKind::AveragePool ? 0.02f : 0.05f + 0.01f * k), static_cast<uint8_t>(next_random())};
  t.input.resize(static_cast<size_t>(h) * w * c);
  for (uint8_t& v : t.input) v = static_cast<uint8_t>(next_random());
  const size_t weight_count = kind == NpuConvolutionKind::Standard ? static_cast<size_t>(oc) * k * k * c
                              : kind == NpuConvolutionKind::Depthwise ? static_cast<size_t>(k) * k * c : 0;
  t.weights.resize(weight_count);
  for (uint8_t& v : t.weights) v = static_cast<uint8_t>(next_random());
  t.bias.resize(kind == NpuConvolutionKind::AveragePool ? 0 : conv.output_channels);
  for (int32_t& b : t.bias) b = static_cast<int32_t>(next_random() % 4000) - 2000;
  conv.weights = ArrayView<const uint8_t>(t.weights.data(), t.weights.size());
  conv.bias = ArrayView<const int32_t>(t.bias.data(), t.bias.size());
  return conv;
}

// The planar image the NN core reads: NHWC -> [C][H][W].
std::vector<uint8_t> planar(const std::vector<uint8_t>& nhwc, uint32_t h, uint32_t w, uint32_t c) {
  std::vector<uint8_t> out(nhwc.size());
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x)
      for (uint32_t z = 0; z < c; ++z) out[(static_cast<size_t>(z) * h + y) * w + x] = nhwc[(static_cast<size_t>(y) * w + x) * c + z];
  return out;
}

// Space-to-depth as 11.4 step 5 states it: channel 4z + px + 2py at (y', x') holds input (z, 2y' + py - pad_y, 2x' + px - pad_x), the zero
// point outside the image.
std::vector<uint8_t> reshuffled(const std::vector<uint8_t>& plane_image, const VivVipNnJob& job) {
  std::vector<uint8_t> out(static_cast<size_t>(job.in_z) * job.in_y * job.in_x);
  for (uint32_t z = 0; z < job.in_z; ++z)
    for (uint32_t y = 0; y < job.in_y; ++y)
      for (uint32_t x = 0; x < job.in_x; ++x) {
        const int64_t sy = 2 * static_cast<int64_t>(y) + ((z >> 1) & 1) - job.reshuffle_pad_y;
        const int64_t sx = 2 * static_cast<int64_t>(x) + (z & 1) - job.reshuffle_pad_x;
        const bool inside = sy >= 0 && sx >= 0 && sy < job.source_y && sx < job.source_x;
        out[(static_cast<size_t>(z) * job.in_y + y) * job.in_x + x] =
            inside ? plane_image[(static_cast<size_t>(z / 4) * job.source_y + sy) * job.source_x + sx] : job.input_zero_point;
      }
  return out;
}

// Runs a lowered job on the NN core model: tiling, coefficients, SRAM plan, descriptor, memory. Returns the planar output (result planes).
bool run_job(const VivVipNnJob& job, const VivVipChip& chip, const std::vector<uint8_t>& planar_input, std::vector<uint8_t>* planar_output) {
  VivVipTiling tiling;
  const TilingError te = compute_tiling(tiling_input(job, chip), &tiling);
  if (te != TilingError::None) {
    printf("  tiling: %s\n", tiling_error_name(te));
    return false;
  }
  ByteBuffer coefficients(g_arena);
  VivVipCoefficientInfo info;
  const CoefficientError ce = chip.nn_version == 8 ? encode_coefficients_v8(job.kernel_set(), chip.nn_cores, tiling.superblocks, coefficients, &info)
                                                   : encode_coefficients_v7(job.kernel_set(), chip.nn_cores, chip.zrl_bits, tiling.superblocks, coefficients, &info);
  if (ce != CoefficientError::None) {
    printf("  coefficients: %s\n", coefficient_error_name(ce));
    return false;
  }
  VivVipSramInput si;
  si.nn_version = chip.nn_version;
  si.sram_bytes = chip.vip_sram_bytes;
  si.coefficient_cache = info.cache_bytes;
  si.tile_x = tiling.tile_x;
  si.tile_y = tiling.tile_y;
  si.superblocks = tiling.superblocks;
  si.kernel_xy = job.kernel_xy;
  si.input_channels = job.in_z;
  si.output_channels = job.out_z;
  VivVipSramPlan sram;
  if (plan_sram(si, &sram) != SramError::None) return false;
  const uint32_t planes = chip.nn_version == 8 ? job.out_z : info.padded_channels;
  const uint64_t plane = static_cast<uint64_t>(job.result_x) * job.result_y;
  vivvipmodel::DeviceMemory memory;
  const uint64_t input_at = 0, output_at = (planar_input.size() + 63) / 64 * 64, kernel_at = (output_at + plane * planes + 63) / 64 * 64;
  memory.bytes.assign(kernel_at + coefficients.size(), 0xCD);
  memcpy(memory.bytes.data(), planar_input.data(), planar_input.size());
  memcpy(memory.bytes.data() + kernel_at, coefficients.view().data(), coefficients.size());
  VivVipNnDescriptor d;
  fill_nn_descriptor(job, chip, tiling, sram, memory.base + static_cast<uint32_t>(input_at), memory.base + static_cast<uint32_t>(output_at),
                     memory.base + static_cast<uint32_t>(kernel_at), &d);
  uint32_t words[48] = {};
  const DescriptorResult packed = pack_nn_descriptor(d, ArrayView<uint32_t>(words, chip.nn_descriptor_bytes / 4));
  if (!packed) {
    printf("  descriptor: %s\n", packed.field);
    return false;
  }
  vivvipmodel::NnCore core;
  core.nn_version = chip.nn_version;
  core.nn_cores = chip.nn_cores;
  core.max_zrl_bits = chip.zrl_bits;
  core.offset_bits = d.offset_bits;
  core.coefficient_bytes = static_cast<uint32_t>(coefficients.size());
  core.pointwise = job.pointwise;
  core.depthwise_v7 = job.depthwise;
  if (!core.run(words, chip.nn_descriptor_bytes / 4, memory)) {
    printf("  model: %s\n", core.error.c_str());
    return false;
  }
  planar_output->assign(memory.bytes.begin() + output_at, memory.bytes.begin() + output_at + plane * job.out_z);
  return true;
}

// Lower, run on the model, compare with quantized::convolve.
bool check_convolution(const NpuConvolution& conv, const Tensors& t, const VivVipChip& chip, const VivVipLoweringOptions& options,
                       const char* what, bool expect_reshuffle = false) {
  VivVipNnJob job(g_arena);
  const LoweringError e = lower_convolution(conv, chip, options, &job);
  if (e != LoweringError::None) {
    printf("FAILED %s: lowering refused: %s\n", what, lowering_error_name(e));
    return false;
  }
  if (job.reshuffle != expect_reshuffle) {
    printf("FAILED %s: reshuffle %d\n", what, job.reshuffle);
    return false;
  }
  std::vector<uint8_t> in = planar(t.input, conv.input_height, conv.input_width, conv.input_channels);
  if (job.reshuffle) in = reshuffled(in, job);
  std::vector<uint8_t> out;
  if (!run_job(job, chip, in, &out)) {
    printf("FAILED %s: run\n", what);
    return false;
  }
  std::vector<uint8_t> expected(quantized::output_bytes(conv));
  if (!quantized::convolve(conv, ArrayView<const uint8_t>(t.input.data(), t.input.size()), ArrayView<uint8_t>(expected.data(), expected.size()))) {
    printf("FAILED %s: reference refused\n", what);
    return false;
  }
  const std::vector<uint8_t> nhwc_expected = planar(expected, conv.output_height, conv.output_width, conv.output_channels);
  uint32_t off_by_one = 0, worse = 0;
  for (size_t i = 0; i < out.size(); ++i) {
    const int diff = int(out[i]) - int(nhwc_expected[i]);
    off_by_one += diff == 1 || diff == -1;
    worse += diff > 1 || diff < -1;
  }
  if (worse) {
    printf("FAILED %s on v%u: %u of %zu outputs more than one step away\n", what, chip.nn_version, worse, out.size());
    return false;
  }
  // Varied outputs, not all clamped: the comparison means something.
  uint32_t distinct = 0;
  bool seen[256] = {};
  for (uint8_t v : out) distinct += !seen[v], seen[v] = true;
  if (out.size() > 16 && distinct < 8) {
    printf("FAILED %s: only %u distinct outputs\n", what, distinct);
    return false;
  }
  return true;
}

void test_end_to_end_convolutions() {
  for (const char* id : {"C7", "C10"}) {
    const VivVipChip chip = chip_of(id);
    const VivVipLoweringOptions plain;
    VivVipLoweringOptions s2d;
    s2d.space_to_depth = true;
    struct Shape {
      NpuConvolutionKind kind;
      uint32_t h, w, c, oc, k, stride, pad_before, pad_after;
      const char* what;
    };
    const Shape shapes[] = {
        {NpuConvolutionKind::Standard, 9, 9, 3, 10, 3, 1, 1, 1, "3x3 same"},
        {NpuConvolutionKind::Standard, 8, 8, 4, 16, 3, 1, 0, 0, "3x3 valid"},
        {NpuConvolutionKind::Standard, 7, 7, 2, 12, 5, 1, 2, 2, "5x5 same"},
        {NpuConvolutionKind::Standard, 6, 6, 1, 9, 3, 1, 1, 1, "one input channel"},
        {NpuConvolutionKind::Standard, 6, 6, 16, 20, 1, 1, 0, 0, "pointwise, core-6 order on v7"},
        {NpuConvolutionKind::Standard, 5, 5, 6, 4, 1, 1, 0, 0, "pointwise, few channels"},
        {NpuConvolutionKind::Standard, 5, 5, 1, 12, 1, 1, 0, 0, "pointwise with one input channel (2x2)"},
        {NpuConvolutionKind::Standard, 12, 12, 3, 8, 3, 2, 0, 1, "stride 2, first-pixel pooling"},
        {NpuConvolutionKind::Standard, 11, 11, 2, 6, 3, 2, 1, 1, "stride 2, odd size"},
        {NpuConvolutionKind::Depthwise, 8, 8, 8, 8, 3, 1, 1, 1, "depthwise"},
        {NpuConvolutionKind::Depthwise, 10, 10, 12, 12, 3, 2, 0, 1, "depthwise stride 2"},
        {NpuConvolutionKind::Depthwise, 6, 6, 1, 1, 3, 1, 1, 1, "depthwise, one channel"},
        {NpuConvolutionKind::Depthwise, 6, 6, 3, 3, 3, 1, 1, 1, "depthwise, fewer channels than cores"},
        {NpuConvolutionKind::AveragePool, 8, 8, 8, 8, 2, 2, 0, 0, "average pool 2x2"},
        {NpuConvolutionKind::AveragePool, 7, 7, 9, 9, 3, 1, 1, 1, "average pool 3x3"},
        {NpuConvolutionKind::Standard, 20, 20, 2, 40, 3, 1, 1, 1, "many channels (superblocks)"},
    };
    for (const Shape& s : shapes) {
      Tensors t;
      const NpuConvolution conv = make_conv(s.kind, s.h, s.w, s.c, s.oc, s.k, s.stride, s.pad_before, s.pad_after, t);
      // v7: a strided depthwise convolution 3 to 7 rows high goes through the reshuffle (11.4 step 5).
      const bool v7_reshuffle = chip.nn_version == 7 && s.kind != NpuConvolutionKind::Standard && s.stride == 2 && s.h >= 3 && s.h <= 7;
      if (!check_convolution(conv, t, chip, plain, s.what, v7_reshuffle)) ++g_failed;
      if (s.stride == 2 && !check_convolution(conv, t, chip, s2d, s.what, true)) ++g_failed;
    }
    // The v7 reshuffle case itself, and a 5x5 stride-2 through space-to-depth (kernel 3 after lowering, zero points at the edges).
    Tensors t;
    const NpuConvolution dw = make_conv(NpuConvolutionKind::Depthwise, 6, 6, 8, 8, 3, 2, 0, 1, t);
    if (!check_convolution(dw, t, chip, plain, "depthwise stride 2, 6 rows", chip.nn_version == 7)) ++g_failed;
    Tensors t5;
    const NpuConvolution c5 = make_conv(NpuConvolutionKind::Standard, 13, 13, 3, 7, 5, 2, 2, 2, t5);
    if (!check_convolution(c5, t5, chip, s2d, "5x5 stride 2 space-to-depth", true)) ++g_failed;
  }
}

void test_fully_connected() {
  uint32_t x, y, z;
  fully_connected_shape(1024, 15, &x, &y, &z);
  CHECK(x == 8 && y == 8 && z == 16);
  fully_connected_shape(1000, 15, &x, &y, &z);
  CHECK(x == 10 && y == 10 && z == 10);
  fully_connected_shape(17, 15, &x, &y, &z);
  CHECK(x == 1 && y == 1 && z == 17);
  fully_connected_shape(90, 15, &x, &y, &z);
  CHECK(x == 15 && y == 6 && z == 1);
  fully_connected_shape(1, 15, &x, &y, &z);
  CHECK(x == 1 && y == 1 && z == 1);
  fully_connected_shape(90, 11, &x, &y, &z);   // the A311D's kernel limit
  CHECK(x == 10 && y == 9 && z == 1);
  for (const char* id : {"C7", "C10"}) {
    const VivVipChip chip = chip_of(id);
    for (uint32_t inputs : {90u, 1000u, 64u, 17u}) {
      const uint32_t outputs = 13;
      std::vector<uint8_t> in(inputs), w(static_cast<size_t>(inputs) * outputs);
      std::vector<int32_t> bias(outputs);
      for (uint8_t& v : in) v = static_cast<uint8_t>(next_random());
      for (uint8_t& v : w) v = static_cast<uint8_t>(next_random());
      for (int32_t& b : bias) b = static_cast<int32_t>(next_random() % 1000) - 500;
      const NpuQuantization qi{bits_of(0.02f), 120}, qw{bits_of(0.003f), 131}, qo{bits_of(0.1f + inputs / 4000.0f), 128};
      VivVipNnJob job(g_arena);
      CHECK(lower_fully_connected(inputs, outputs, ArrayView<const uint8_t>(w.data(), w.size()), ArrayView<const int32_t>(bias.data(), bias.size()),
                                  qi, qw, qo, chip, &job) == LoweringError::None);
      CHECK(job.fully_connected);
      std::vector<uint8_t> out;
      CHECK(run_job(job, chip, in, &out));
      // Reference: a 1x1 convolution of a 1 x 1 x N input.
      NpuConvolution conv;
      conv.input_height = conv.input_width = conv.output_height = conv.output_width = 1;
      conv.input_channels = inputs;
      conv.output_channels = outputs;
      conv.kernel_height = conv.kernel_width = 1;
      conv.input = qi;
      conv.weights_quantization = qw;
      conv.output = qo;
      conv.weights = ArrayView<const uint8_t>(w.data(), w.size());
      conv.bias = ArrayView<const int32_t>(bias.data(), bias.size());
      std::vector<uint8_t> expected(outputs);
      CHECK(quantized::convolve(conv, ArrayView<const uint8_t>(in.data(), in.size()), ArrayView<uint8_t>(expected.data(), expected.size())));
      for (uint32_t i = 0; i < outputs && i < out.size(); ++i) {
        const int diff = int(out[i]) - int(expected[i]);
        if (diff > 1 || diff < -1) printf("FAILED fully connected %u on %s: output %u = %u, expected %u\n", inputs, id, i, out[i], expected[i]), ++g_failed;
      }
    }
    VivVipNnJob job(g_arena);
    std::vector<uint8_t> w(1280);
    CHECK(lower_fully_connected(1280, 1, ArrayView<const uint8_t>(w.data(), w.size()), ArrayView<const int32_t>(), {}, {}, {}, chip, &job) ==
          LoweringError::FullyConnectedInputs);
    CHECK(lower_fully_connected(10, 1, ArrayView<const uint8_t>(w.data(), 9), ArrayView<const int32_t>(), {}, {}, {}, chip, &job) ==
          LoweringError::BadDescription);
  }
}

void test_additions() {
  for (const char* id : {"C7", "C10"}) {
    const VivVipChip chip = chip_of(id);
    const float scales[][3] = {{0.02f, 0.02f, 0.04f}, {0.01f, 0.03f, 0.05f}, {0.05f, 0.01f, 0.06f}, {0.02f, 0.0201f, 0.039f}};
    for (const auto& sc : scales) {
      for (int subtract = 0; subtract < 2; ++subtract) {
        const uint32_t h = 6, w = 7, c = 3, n = h * w * c;
        std::vector<uint8_t> both(2 * n);
        for (uint8_t& v : both) v = static_cast<uint8_t>(next_random());
        const NpuQuantization qa{bits_of(sc[0]), static_cast<uint8_t>(next_random())}, qb{bits_of(sc[1]), static_cast<uint8_t>(next_random())};
        const NpuQuantization qo{bits_of(sc[2]), 128};
        VivVipNnJob job(g_arena);
        CHECK(lower_addition(h, w, c, qa, qb, qo, subtract, chip, &job) == LoweringError::None);
        std::vector<uint8_t> out;
        CHECK(run_job(job, chip, both, &out));
        // Reference: a + b (a - b as a + b with b's scale negated is not a valid scale: compute a + (-b) through b' = 2 zb - b, which is the
        // same real value when it does not saturate; skip the saturated elements).
        std::vector<uint8_t> expected(n);
        std::vector<uint8_t> b(both.begin() + n, both.end());
        std::vector<bool> usable(n, true);
        if (subtract) {
          for (uint32_t i = 0; i < n; ++i) {
            const int mirrored = 2 * int(qb.zero_point) - int(b[i]);
            usable[i] = mirrored >= 0 && mirrored <= 255;
            b[i] = static_cast<uint8_t>(mirrored < 0 ? 0 : mirrored > 255 ? 255 : mirrored);
          }
        }
        CHECK(quantized::add(ArrayView<const uint8_t>(both.data(), n), qa, ArrayView<const uint8_t>(b.data(), n), qb, ArrayView<uint8_t>(expected.data(), n), qo));
        uint32_t worse = 0;
        for (uint32_t i = 0; i < n && i < out.size(); ++i) {
          const int diff = int(out[i]) - int(expected[i]);
          worse += usable[i] && (diff > 1 || diff < -1);
        }
        if (worse) printf("FAILED addition on %s scales %g %g %g subtract %d: %u outputs off\n", id, sc[0], sc[1], sc[2], subtract, worse), ++g_failed;
      }
    }
  }
}

void test_weight_layouts() {
  const VivVipChip v7 = chip_of("C7"), v8 = chip_of("C10");
  // One-channel pointwise: 2x2 kernels, the real weight first.
  {
    Tensors t;
    const NpuConvolution conv = make_conv(NpuConvolutionKind::Standard, 4, 4, 1, 3, 1, 1, 0, 0, t);
    VivVipNnJob job(g_arena);
    CHECK(lower_convolution(conv, v7, {}, &job) == LoweringError::None);
    CHECK_EQ(job.kernel_xy, 2);
    CHECK(!job.pointwise);
    const ConstByteView w = job.weights.view();
    CHECK_EQ(w.size(), 12);
    const uint8_t zp = conv.weights_quantization.zero_point;
    for (uint32_t oc = 0; oc < 3; ++oc) {
      CHECK_EQ(w[4 * oc], t.weights[oc]);
      CHECK(w[4 * oc + 1] == zp && w[4 * oc + 2] == zp && w[4 * oc + 3] == zp);
    }
  }
  // v8 depthwise: [KH][KW][C] reordered to [C][KH][KW]; descriptor depthwise, kernel_z_size = C.
  {
    Tensors t;
    const NpuConvolution conv = make_conv(NpuConvolutionKind::Depthwise, 5, 5, 6, 6, 3, 1, 1, 1, t);
    VivVipNnJob job(g_arena);
    CHECK(lower_convolution(conv, v8, {}, &job) == LoweringError::None);
    CHECK(job.depthwise);
    CHECK_EQ(job.in_z, 6);
    const ConstByteView w = job.weights.view();
    CHECK_EQ(w.size(), 54);
    for (uint32_t c = 0; c < 6; ++c)
      for (uint32_t i = 0; i < 9; ++i) CHECK_EQ(w[c * 9 + i], t.weights[i * 6 + c]);
    // v7 expands: OC x C x 3 x 3 with the zero point off the diagonal.
    VivVipNnJob expanded(g_arena);
    CHECK(lower_convolution(conv, v7, {}, &expanded) == LoweringError::None);
    CHECK_EQ(expanded.weights.size(), 6 * 6 * 9);
    CHECK_EQ(expanded.weights.view()[(1 * 6 + 2) * 9 + 4], conv.weights_quantization.zero_point);
    CHECK_EQ(expanded.weights.view()[(2 * 6 + 2) * 9 + 4], t.weights[4 * 6 + 2]);
  }
  // Space-to-depth weights: channel 4z + px + 2py at (a', b') holds (2a' + py, 2b' + px), the zero point past the kernel.
  {
    Tensors t;
    const NpuConvolution conv = make_conv(NpuConvolutionKind::Standard, 9, 9, 2, 1, 3, 2, 1, 1, t);
    VivVipNnJob job(g_arena);
    VivVipLoweringOptions s2d;
    s2d.space_to_depth = true;
    CHECK(lower_convolution(conv, v8, s2d, &job) == LoweringError::None);
    CHECK(job.reshuffle);
    CHECK_EQ(job.kernel_xy, 2);
    CHECK_EQ(job.in_z, 8);
    CHECK_EQ(job.in_x, conv.output_width + 1);
    const ConstByteView w = job.weights.view();
    auto original = [&](uint32_t z, uint32_t kh, uint32_t kw) { return t.weights[(kh * 3 + kw) * 2 + z]; };
    CHECK_EQ(w[((4 * 1 + 3) * 2 + 0) * 2 + 0], original(1, 1, 1));   // z = 1, px = py = 1, (a', b') = (0, 0)
    CHECK_EQ(w[((4 * 0 + 1) * 2 + 1) * 2 + 0], original(0, 2, 1));   // px = 1: (2, 1)
    CHECK_EQ(w[((4 * 0 + 2) * 2 + 1) * 2 + 1], conv.weights_quantization.zero_point);   // py = 1, a' = 1: row 3 is past the kernel
    CHECK_EQ(job.in_x_offset, 0);
  }
  // Padding is the input offset; the v8 5-bit offsets reach -16, v7's 4-bit ones -8.
  {
    Tensors t;
    const NpuConvolution conv = make_conv(NpuConvolutionKind::Standard, 20, 20, 1, 1, 11, 1, 5, 5, t);
    VivVipNnJob job(g_arena);
    CHECK(lower_convolution(conv, v7, {}, &job) == LoweringError::None);
    CHECK_EQ(job.in_x_offset, -5);
    CHECK_EQ(job.in_y_offset, -5);
  }
}

void test_refusals() {
  const VivVipChip v7 = chip_of("C7"), v8 = chip_of("C10");
  VivVipNnJob job(g_arena);
  Tensors t;
  NpuConvolution conv = make_conv(NpuConvolutionKind::Standard, 9, 9, 2, 2, 3, 3, 0, 0, t);
  CHECK(lower_convolution(conv, v7, {}, &job) == LoweringError::Stride);
  conv = make_conv(NpuConvolutionKind::Standard, 9, 9, 2, 2, 3, 1, 0, 0, t);
  conv.stride_x = 2;
  conv.output_width = 4;
  CHECK(lower_convolution(conv, v7, {}, &job) == LoweringError::Stride);
  conv = make_conv(NpuConvolutionKind::Standard, 9, 9, 2, 2, 3, 1, 0, 0, t);
  conv.kernel_width = 2;
  conv.output_width = 8;
  t.weights.resize(2 * 3 * 2 * 2);
  conv.weights = ArrayView<const uint8_t>(t.weights.data(), t.weights.size());
  CHECK(lower_convolution(conv, v7, {}, &job) == LoweringError::NonSquareKernel);
  // 13 x 13: above the A311D's NN_KERNEL_X_SIZE of 11, accepted on v8 (15).
  Tensors big;
  conv = make_conv(NpuConvolutionKind::Standard, 20, 20, 1, 1, 13, 1, 0, 0, big);
  CHECK(lower_convolution(conv, v7, {}, &job) == LoweringError::KernelSize);
  CHECK(lower_convolution(conv, v8, {}, &job) == LoweringError::None);
  // Padding 9 does not fit 4 bits; 15 does not fit 5 bits... -15 does, -16 is the limit.
  Tensors p;
  conv = make_conv(NpuConvolutionKind::Standard, 20, 20, 1, 1, 11, 1, 9, 9, p);
  CHECK(lower_convolution(conv, v7, {}, &job) == LoweringError::Padding);
  CHECK(lower_convolution(conv, v8, {}, &job) == LoweringError::None);
  // An invalid description (wrong output shape).
  conv = make_conv(NpuConvolutionKind::Standard, 9, 9, 2, 2, 3, 1, 0, 0, t);
  conv.output_width = 9;
  CHECK(lower_convolution(conv, v7, {}, &job) == LoweringError::BadDescription);
  // Image too large for 13 bits.
  Tensors wide;
  conv = make_conv(NpuConvolutionKind::Standard, 1, 9000, 1, 1, 1, 1, 0, 0, wide);
  CHECK(lower_convolution(conv, v7, {}, &job) == LoweringError::ImageSize);
  CHECK(lower_addition(1, 9000, 1, {}, {}, {}, false, v7, &job) == LoweringError::ImageSize);
  CHECK(lower_addition(0, 9, 1, {}, {}, {}, false, v7, &job) == LoweringError::BadDescription);
  CHECK(lower_addition(2, 9, 1, {0, 0}, {}, {}, false, v7, &job) == LoweringError::Scale);
  // A requantisation the shift cannot hold: the output scale far below the product.
  Tensors q;
  conv = make_conv(NpuConvolutionKind::Standard, 5, 5, 1, 1, 3, 1, 0, 0, q);
  conv.output.scale_bits = bits_of(1e-30f);
  CHECK(lower_convolution(conv, v7, {}, &job) == LoweringError::Scale);
  CHECK(strcmp(lowering_error_name(LoweringError::Padding), "?") != 0);
}

void test_out_of_memory() {
  const VivVipChip v8 = chip_of("C10");
  Tensors t;
  const NpuConvolution conv = make_conv(NpuConvolutionKind::Standard, 9, 9, 3, 10, 3, 1, 1, 1, t);
  bool succeeded = false;
  for (uint32_t n = 0; n < 16 && !succeeded; ++n) {
    const uint64_t before = g_arena.live_heap_allocations();
    {
      VivVipNnJob job(g_arena);
      g_arena.fail_after(n);
      const LoweringError e = lower_convolution(conv, v8, {}, &job);
      g_arena.clear_failures();
      CHECK(e == LoweringError::None || e == LoweringError::OutOfMemory);
      succeeded = e == LoweringError::None;
    }
    CHECK_EQ(g_arena.live_heap_allocations(), before);
  }
  CHECK(succeeded);
}

}  // namespace

int main() {
  test_weight_layouts();
  test_end_to_end_convolutions();
  test_fully_connected();
  test_additions();
  test_refusals();
  test_out_of_memory();
  if (g_failed) {
    printf("VivVipLoweringTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivVipLoweringTest: all passed\n");
  return 0;
}
