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

// Host test of the compiled operation (src/Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipCompile, VipNpu.md 9.4, 10.3 to 10.5): the
// buffer layout, the exact command stream of a convolution and an addition, and every operation emitted into device memory and run as a
// whole stream by the stream executor of tests/FakeVivVipEngine.hpp (the TP transposes, the reshuffle, the NN job) against
// hardware::quantized, within one output step, on NN v7 (A311D) and v8 (i.MX 8M Plus), in both job forms. Also every refusal and
// allocation failure at every index of a compile.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeVivVipEngine.hpp"
#include "Hardware/NeuralProcessingUnit/QuantizedOps.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipCompile.hpp"

using namespace hardware;
using namespace hardware::viv_vip;
using hardware::viv_gc::VivGcCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const unsigned long long va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, va, vb); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_arena;
uint32_t g_seed = 0xBADC0DE;
uint32_t next_random() {
  g_seed = g_seed * 1664525u + 1013904223u;
  return g_seed >> 8;
}
uint32_t bits_of(float f) { return __builtin_bit_cast(uint32_t, f); }
constexpr uint32_t kBase = 0x10000000;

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
  conv.output_height = (h + pad_before + pad_after - k) / stride + 1;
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

// Emits `op` into device memory with `input` in its input part, runs the stream on the executor and returns the output part.
bool run_operation(VivVipOperation& op, const VivVipChip& chip, const std::vector<uint8_t>& input, const JobOptions& options,
                   std::vector<uint8_t>* output, uint32_t* stream_words = nullptr) {
  const VivVipLayout& l = op.layout();
  vivvipmodel::DeviceMemory memory;
  memory.base = kBase;
  memory.bytes.assign(l.total, 0xCD);
  if (input.size() != l.input_bytes) {
    printf("  input size %zu, layout %llu\n", input.size(), static_cast<unsigned long long>(l.input_bytes));
    return false;
  }
  memcpy(memory.bytes.data() + l.input, input.data(), input.size());
  std::vector<uint32_t> stream(kOperationStreamWords);
  VivGcCommandWriter writer{ArrayView<uint32_t>(stream.data(), stream.size())};
  const CompileError e = op.emit(ByteView(memory.bytes.data(), memory.bytes.size()), kBase, options, writer);
  if (e != CompileError::None) {
    printf("  emit: %s\n", compile_error_name(e));
    return false;
  }
  if (stream_words) *stream_words = writer.position();
  vivvipmodel::StreamExecutor executor;
  executor.memory = &memory;
  executor.nn_descriptor_words = chip.nn_descriptor_bytes / 4;
  executor.nn.nn_version = chip.nn_version;
  executor.nn.nn_cores = chip.nn_cores;
  executor.nn.max_zrl_bits = chip.zrl_bits;
  executor.nn.offset_bits = chip.offset_bits;
  executor.nn.coefficient_bytes = static_cast<uint32_t>(l.coefficient_bytes);
  executor.nn.pointwise = op.job().pointwise;
  executor.nn.depthwise_v7 = op.job().depthwise;
  if (!executor.run(stream.data(), writer.position())) {
    printf("  stream: %s\n", executor.error.c_str());
    return false;
  }
  if (executor.nn_jobs != 1 || executor.tp_operations != op.tp_operations()) {
    printf("  %u NN jobs, %u TP operations\n", executor.nn_jobs, executor.tp_operations);
    return false;
  }
  output->assign(memory.bytes.begin() + l.output, memory.bytes.begin() + l.output + l.output_bytes);
  return true;
}

bool check_convolution(const NpuConvolution& conv, const Tensors& t, const VivVipChip& chip, const VivVipLoweringOptions& options,
                       const JobOptions& job_options, const char* what) {
  VivVipOperation op(g_arena);
  const CompileError e = op.compile_convolution(conv, chip, options);
  if (e != CompileError::None) {
    printf("FAILED %s: compile: %s (%s)\n", what, compile_error_name(e), lowering_error_name(op.lowering_error()));
    return false;
  }
  std::vector<uint8_t> out;
  if (!run_operation(op, chip, t.input, job_options, &out)) {
    printf("FAILED %s on v%u: run\n", what, chip.nn_version);
    return false;
  }
  std::vector<uint8_t> expected(quantized::output_bytes(conv));
  if (!quantized::convolve(conv, ArrayView<const uint8_t>(t.input.data(), t.input.size()), ArrayView<uint8_t>(expected.data(), expected.size())))
    return false;
  uint32_t worse = 0;
  for (size_t i = 0; i < out.size(); ++i) {
    const int diff = int(out[i]) - int(expected[i]);
    worse += diff > 1 || diff < -1;
  }
  if (out.size() != expected.size() || worse) {
    printf("FAILED %s on v%u: %u of %zu outputs more than one step away\n", what, chip.nn_version, worse, out.size());
    return false;
  }
  return true;
}

void test_convolutions_end_to_end() {
  struct Shape {
    NpuConvolutionKind kind;
    uint32_t h, w, c, oc, k, stride, pad_before, pad_after;
    const char* what;
  };
  const Shape shapes[] = {
      {NpuConvolutionKind::Standard, 9, 9, 3, 10, 3, 1, 1, 1, "3x3 same"},
      {NpuConvolutionKind::Standard, 7, 11, 4, 6, 3, 1, 1, 1, "3x3 same, not square"},
      {NpuConvolutionKind::Standard, 8, 8, 4, 16, 3, 1, 0, 0, "3x3 valid"},
      {NpuConvolutionKind::Standard, 6, 6, 16, 20, 1, 1, 0, 0, "pointwise"},
      {NpuConvolutionKind::Standard, 12, 12, 3, 8, 3, 2, 0, 1, "stride 2"},
      {NpuConvolutionKind::Standard, 11, 11, 2, 6, 3, 2, 1, 1, "stride 2, odd size"},
      {NpuConvolutionKind::Depthwise, 8, 8, 8, 8, 3, 1, 1, 1, "depthwise"},
      {NpuConvolutionKind::Depthwise, 6, 6, 8, 8, 3, 2, 0, 1, "depthwise stride 2, 6 high (v7: reshuffle)"},
      {NpuConvolutionKind::AveragePool, 8, 8, 8, 8, 2, 2, 0, 0, "average pool 2x2"},
      {NpuConvolutionKind::Standard, 20, 20, 2, 40, 3, 1, 1, 1, "many channels"},
  };
  uint32_t runs = 0;
  for (const char* id : {"C7", "C10"}) {
    const VivVipChip chip = chip_of(id);
    VivVipLoweringOptions s2d;
    s2d.space_to_depth = true;
    JobOptions mesa, vendor;
    vendor.form = JobForm::Vendor;
    vendor.nn_config = chip.nn_config;
    for (const Shape& s : shapes) {
      Tensors t;
      const NpuConvolution conv = make_conv(s.kind, s.h, s.w, s.c, s.oc, s.k, s.stride, s.pad_before, s.pad_after, t);
      if (!check_convolution(conv, t, chip, {}, mesa, s.what)) ++g_failed;
      if (!check_convolution(conv, t, chip, {}, vendor, s.what)) ++g_failed;
      ++runs;
      if (s.stride == 2) {
        if (!check_convolution(conv, t, chip, s2d, mesa, s.what)) ++g_failed;
        ++runs;
      }
    }
  }
  printf("  convolutions: %u compiled and run as whole streams\n", runs);
}

void test_additions_end_to_end() {
  for (const char* id : {"C7", "C10"}) {
    const VivVipChip chip = chip_of(id);
    for (int subtract = 0; subtract < 2; ++subtract) {
      const uint32_t h = 5, w = 9, c = 2, n = h * w * c;
      std::vector<uint8_t> both(2 * n);
      for (uint8_t& v : both) v = static_cast<uint8_t>(next_random());
      const NpuQuantization qa{bits_of(0.02f), static_cast<uint8_t>(next_random())}, qb{bits_of(0.03f), static_cast<uint8_t>(next_random())};
      const NpuQuantization qo{bits_of(0.05f), 128};
      VivVipOperation op(g_arena);
      CHECK(op.compile_addition(h, w, c, qa, qb, qo, subtract, chip) == CompileError::None);
      CHECK(op.is_addition());
      CHECK_EQ(op.tp_operations(), 0);
      CHECK_EQ(op.layout().input_bytes, 2 * n);
      CHECK_EQ(op.layout().output_bytes, n);
      std::vector<uint8_t> out;
      uint32_t words = 0;
      CHECK(run_operation(op, chip, both, JobOptions{}, &out, &words));
      CHECK_EQ(words, (5 + 2) * 2);   // the NN job start and the epilogue
      std::vector<uint8_t> b(both.begin() + n, both.end()), expected(n);
      std::vector<bool> usable(n, true);
      if (subtract)
        for (uint32_t i = 0; i < n; ++i) {
          const int mirrored = 2 * int(qb.zero_point) - int(b[i]);
          usable[i] = mirrored >= 0 && mirrored <= 255;
          b[i] = static_cast<uint8_t>(mirrored < 0 ? 0 : mirrored > 255 ? 255 : mirrored);
        }
      CHECK(quantized::add(ArrayView<const uint8_t>(both.data(), n), qa, ArrayView<const uint8_t>(b.data(), n), qb,
                           ArrayView<uint8_t>(expected.data(), n), qo));
      uint32_t worse = 0;
      for (uint32_t i = 0; i < n && i < out.size(); ++i) {
        const int diff = int(out[i]) - int(expected[i]);
        worse += usable[i] && (diff > 1 || diff < -1);
      }
      CHECK_EQ(worse, 0);
    }
  }
}

void test_layout_and_stream() {
  const VivVipChip chip = chip_of("C7");
  Tensors t;
  const NpuConvolution conv = make_conv(NpuConvolutionKind::Standard, 8, 8, 3, 5, 3, 1, 1, 1, t);
  VivVipOperation op(g_arena);
  CHECK(op.compile_convolution(conv, chip, {}) == CompileError::None);
  const VivVipLayout& l = op.layout();
  CHECK_EQ(l.input, 0);
  CHECK_EQ(l.input_bytes, 192);
  CHECK_EQ(l.planar_input, 192);
  CHECK_EQ(l.reshuffled_bytes, 0);
  CHECK_EQ(l.planar_output, 384);
  // v7 on 4 NN cores... the planar output holds the padded channels.
  CHECK_EQ(l.planar_output_bytes, static_cast<uint64_t>(op.coefficient_info().padded_channels) * 64);
  CHECK(l.output >= l.planar_output + l.planar_output_bytes);
  CHECK_EQ(l.output_bytes, 320);
  CHECK_EQ(l.coefficient_bytes, op.coefficients().size());
  CHECK_EQ(l.descriptor_bytes, 128 + 2 * kTpDescriptorBytes);
  for (uint64_t part : {l.input, l.planar_input, l.planar_output, l.output, l.coefficients, l.descriptors}) CHECK_EQ(part % 64, 0);
  CHECK_EQ(l.total, l.descriptors + l.descriptor_bytes);
  // The exact stream (Mesa form): transpose, NN job, detranspose, epilogue.
  std::vector<uint8_t> memory(l.total, 0);
  uint32_t stream[kOperationStreamWords];
  VivGcCommandWriter writer{ArrayView<uint32_t>(stream)};
  CHECK(op.emit(ByteView(memory.data(), memory.size()), kBase, JobOptions{}, writer) == CompileError::None);
  const uint32_t nn = kBase + static_cast<uint32_t>(l.descriptors), tp0 = nn + 128, tp1 = nn + 256;
  const uint32_t expected[][2] = {
      {reg::kGlOcbRemapStart, 0}, {reg::kGlOcbRemapEnd, 0}, {reg::kGlTpConfig, 0}, {reg::kGlUnk03950, 0}, {reg::kPsTpInstAddr, tp0},
      {reg::kPsUnk10a4, 0},
      {reg::kGlOcbRemapStart, 0}, {reg::kGlOcbRemapEnd, 0}, {reg::kGlNnConfig, 0x10}, {reg::kPsNnInstAddr, nn}, {reg::kPsUnk10a4, 0},
      {reg::kGlOcbRemapStart, 0}, {reg::kGlOcbRemapEnd, 0}, {reg::kGlTpConfig, 0}, {reg::kGlUnk03950, 0}, {reg::kPsTpInstAddr, tp1},
      {reg::kPsUnk10a4, 0},
      {reg::kGlFlushCache, 0xC23}, {reg::kGlFlushCache, 0xC23},
  };
  CHECK_EQ(writer.position(), 2 * (sizeof(expected) / sizeof(expected[0])));
  for (uint32_t i = 0; i < sizeof(expected) / sizeof(expected[0]) && 2 * i + 1 < writer.position(); ++i) {
    CHECK_EQ(stream[2 * i], 0x08010000u | (expected[i][0] >> 2));
    CHECK_EQ(stream[2 * i + 1], expected[i][1]);
  }
  // The coefficients landed in the buffer; the descriptors are where the stream points.
  CHECK(memcmp(memory.data() + l.coefficients, op.coefficients().data(), l.coefficient_bytes) == 0);
  uint32_t first_word = 0;
  memcpy(&first_word, memory.data() + l.descriptors + 128, 4);
  CHECK_EQ(first_word & 0xFFFF, 3);   // the transpose's in_image_x_size = C
  // A reshuffled stride-2 convolution has three TP operations and its reshuffle part.
  Tensors t2;
  const NpuConvolution strided = make_conv(NpuConvolutionKind::Standard, 12, 12, 3, 8, 3, 2, 0, 1, t2);
  VivVipLoweringOptions s2d;
  s2d.space_to_depth = true;
  CHECK(op.compile_convolution(strided, chip, s2d) == CompileError::None);
  CHECK_EQ(op.tp_operations(), 3);
  CHECK(op.layout().reshuffled_bytes == static_cast<uint64_t>(op.job().in_x) * op.job().in_y * op.job().in_z);
  CHECK_EQ(op.layout().descriptor_bytes, 128 + (2 + kMaxTpCores) * kTpDescriptorBytes);
}

void test_refusals() {
  VivVipOperation op(g_arena);
  Tensors t;
  NpuConvolution conv = make_conv(NpuConvolutionKind::Standard, 8, 8, 3, 5, 3, 1, 1, 1, t);
  std::vector<uint8_t> memory(1 << 16);
  uint32_t stream[kOperationStreamWords];
  // Emit before compile.
  {
    VivGcCommandWriter writer{ArrayView<uint32_t>(stream)};
    CHECK(op.emit(ByteView(memory.data(), memory.size()), kBase, JobOptions{}, writer) == CompileError::NotCompiled);
  }
  // A chip without TP cores, and one whose v8 header cannot describe its NN cores.
  bool saw_no_tp = false, saw_header = false;
  for (const VivVipChipEntry& entry : kChipTable) {
    VivVipChip chip;
    if (describe_entry(entry, &chip) != ChipStatus::Npu) continue;
    const CompileError e = op.compile_convolution(conv, chip, {});
    if (chip.tp_cores == 0) {
      CHECK(e == CompileError::NoTpCores);
      saw_no_tp = true;
    } else if (!chip.coefficient_header_fits) {
      CHECK(e == CompileError::HeaderCores);
      saw_header = true;
    }
  }
  CHECK(saw_no_tp && saw_header);
  CHECK(!op.compiled());
  // The lowering's refusal is passed on with its reason.
  const VivVipChip chip = chip_of("C7");
  NpuConvolution strided3 = conv;
  strided3.stride_x = strided3.stride_y = 3;
  strided3.output_height = strided3.output_width = 3;
  CHECK(op.compile_convolution(strided3, chip, {}) == CompileError::Lowering);
  CHECK(op.lowering_error() == LoweringError::Stride);
  CHECK(op.compile_addition(1, 9000, 1, {}, {}, {}, false, chip) == CompileError::Lowering);
  // The SRAM plan of a chip with 512 B of VIP SRAM (C1).
  const VivVipChip c1 = chip_of("C1");
  if (c1.tp_cores) {
    CHECK(op.compile_convolution(conv, c1, {}) == CompileError::Sram);
    CHECK(op.sram_error() == SramError::SramTooSmall);
  }
  // Emit into too little memory, too short a stream, past 4 GiB.
  CHECK(op.compile_convolution(conv, chip, {}) == CompileError::None);
  {
    VivGcCommandWriter writer{ArrayView<uint32_t>(stream)};
    CHECK(op.emit(ByteView(memory.data(), op.layout().total - 1), kBase, JobOptions{}, writer) == CompileError::BufferTooSmall);
  }
  {
    VivGcCommandWriter writer{ArrayView<uint32_t>(stream, 20)};
    CHECK(op.emit(ByteView(memory.data(), memory.size()), kBase, JobOptions{}, writer) == CompileError::Stream);
  }
  {
    VivGcCommandWriter writer{ArrayView<uint32_t>(stream)};
    CHECK(op.emit(ByteView(memory.data(), memory.size()), 0xFFFFFF00u, JobOptions{}, writer) == CompileError::TooLarge);
  }
  // A misaligned base: the descriptors cannot be started.
  {
    VivGcCommandWriter writer{ArrayView<uint32_t>(stream)};
    CHECK(op.emit(ByteView(memory.data(), memory.size()), kBase + 8, JobOptions{}, writer) == CompileError::Misaligned);
  }
  for (uint32_t e = 0; e <= static_cast<uint32_t>(CompileError::OutOfMemory); ++e)
    CHECK(strcmp(compile_error_name(static_cast<CompileError>(e)), "?") != 0);
}

void test_allocation_failures() {
  const VivVipChip chip = chip_of("C10");
  Tensors t;
  const NpuConvolution conv = make_conv(NpuConvolutionKind::Standard, 9, 9, 3, 10, 3, 1, 1, 1, t);
  const uint64_t heap = g_arena.live_heap_allocations(), device = g_arena.live_device_allocations();
  bool succeeded = false;
  for (uint32_t n = 0; n < 64 && !succeeded; ++n) {
    {
      VivVipOperation op(g_arena);
      g_arena.fail_after(n);
      const CompileError e = op.compile_convolution(conv, chip, {});
      g_arena.clear_failures();
      CHECK(e == CompileError::None || e == CompileError::OutOfMemory);
      succeeded = e == CompileError::None;
      if (!succeeded) CHECK(!op.compiled());
    }
    CHECK_EQ(g_arena.live_heap_allocations(), heap);
    CHECK_EQ(g_arena.live_device_allocations(), device);
  }
  CHECK(succeeded);
}

}  // namespace

int main() {
  test_layout_and_stream();
  test_convolutions_end_to_end();
  test_additions_end_to_end();
  test_refusals();
  test_allocation_failures();
  if (g_failed) {
    printf("VivVipCompileTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivVipCompileTest: all passed\n");
  return 0;
}
