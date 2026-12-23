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

// LUT activations (K6: docs/Hardware/Arm/EthosU.md 11.5, EthosU.Formats.md 6): the integer e^x against the host's libm; every entry of sigmoid,
// tanh, exp and leaky ReLU tables (signed and unsigned, several scales and zero points) against the formula of Formats 6 evaluated with the host's
// doubles; the given-table copy; every refusal; the internal addresses of every device; attach_lut and its refusals; the waits it causes (the DMA
// before the operation, and on a 16 KiB U55 the operation before a later load); and whole operations with a table (an addition into sigmoid, a
// convolution into tanh, two tables in two slots in one stream) run on the board's compute model on the U55, U65 and U85.
//
// Run: scripts/driver-unit-check.sh src/Hardware/NeuralProcessingUnit/Arm/EthosU --test EthosULutTest
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeEthosUBoard.hpp"
#include "FakeEthosUCompute.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUCompiler.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosULut.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUMemory.hpp"
#include "Hardware/NeuralProcessingUnit/QuantizedOps.hpp"

using namespace hardware;
using namespace hardware::ethos_u;
using namespace drivertest;
using Kind = FakeEthosUNpu::Kind;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kWait = 2'000'000;

uint32_t bits_of(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}
uint64_t bits_of(double d) {
  uint64_t b;
  memcpy(&b, &d, 8);
  return b;
}
double double_of(uint64_t b) {
  double d;
  memcpy(&d, &b, 8);
  return d;
}

const char* kind_name(Kind k) { return k == Kind::U55 ? "U55" : k == Kind::U65 ? "U65" : "U85"; }

Identity identity_of(uint32_t id, uint32_t config) {
  Identity identity;
  IdentifyError error;
  if (!identify(id, config, &identity, &error)) abort();
  return identity;
}

// Formats 6 with the host's doubles: clamp(round(out_zp + f(in_scale (x - in_zp)) / out_scale)), round half away from zero.
std::vector<uint8_t> host_table(LutFunction function, bool is_signed, float in_scale, int in_zp, float out_scale, int out_zp, float alpha = 0) {
  std::vector<uint8_t> t(256);
  const int q_min = is_signed ? -128 : 0, q_max = is_signed ? 127 : 255;
  for (int i = 0; i < 256; ++i) {
    const double x = double(in_scale) * double(q_min + i - in_zp);
    double y = 0;
    switch (function) {
      case LutFunction::Sigmoid: y = 1.0 / (1.0 + exp(-x)); break;
      case LutFunction::Tanh: y = tanh(x); break;
      case LutFunction::Exp: y = exp(x); break;
      case LutFunction::LeakyRelu: y = x < 0 ? double(alpha) * x : x; break;
      case LutFunction::Table: break;
    }
    const double v = double(out_zp) + y / double(out_scale);
    double r = isinf(v) ? v : round(v);
    if (r < q_min) r = q_min;
    if (r > q_max) r = q_max;
    t[i] = uint8_t(int(r) & 0xFF);
  }
  return t;
}

// ------------------------------------------------------------------------------------------------------------------------------- exp

void test_exp() {
  CHECK(soft_exp(bits_of(0.0)) == bits_of(1.0));
  CHECK(soft_exp(bits_of(-0.0)) == bits_of(1.0));
  CHECK(double_of(soft_exp(bits_of(1000.0))) == INFINITY);
  CHECK(soft_exp(bits_of(-1000.0)) == 0);
  CHECK(isnan(double_of(soft_exp(bits_of(double(NAN))))));
  CHECK(double_of(soft_exp(bits_of(double(INFINITY)))) == INFINITY && soft_exp(bits_of(-double(INFINITY))) == 0);
  // Relative error against libm, over the range the tables use and the extremes.
  double worst = 0;
  uint64_t seed = 12345;
  for (int i = 0; i < 20000; ++i) {
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    const double x = (double(seed >> 11) / double(1ull << 53)) * 1400.0 - 700.0;
    const double want = exp(x), got = double_of(soft_exp(bits_of(x)));
    const double e = fabs(got - want) / want;
    worst = e > worst ? e : worst;
  }
  for (double x : {-20.0, -1.0, -0.5, -1e-9, 1e-9, 0.5, 0.6931471805599453, 1.0, 2.0, 20.0, 700.0, 709.7, -708.0}) {
    const double want = exp(x), got = double_of(soft_exp(bits_of(x)));
    const double e = fabs(got - want) / want;
    worst = e > worst ? e : worst;
  }
  if (worst > 1e-15) printf("  exp: worst relative error %g\n", worst);
  CHECK(worst <= 1e-15);
}

// ------------------------------------------------------------------------------------------------------------------------------ tables

void test_tables() {
  struct Case {
    LutFunction function;
    bool is_signed;
    float in_scale;
    int in_zp;
    float out_scale;
    int out_zp;
    float alpha;
  } cases[] = {
      {LutFunction::Sigmoid, false, 0.05f, 128, 1.0f / 256, 0, 0},     // the TFLite uint8 logistic output quantization
      {LutFunction::Sigmoid, true, 0.0625f, -3, 1.0f / 256, -128, 0},  // ... int8
      {LutFunction::Sigmoid, false, 0.4f, 100, 0.01f, 20, 0},
      {LutFunction::Tanh, false, 0.03f, 128, 1.0f / 128, 128, 0},
      {LutFunction::Tanh, true, 0.1f, 0, 1.0f / 128, 0, 0},
      {LutFunction::Tanh, true, 0.01f, 50, 0.002f, -20, 0},
      {LutFunction::Exp, false, 0.02f, 200, 0.05f, 0, 0},
      {LutFunction::Exp, true, 0.1f, 127, 1.0f, -128, 0},              // most entries saturate
      {LutFunction::LeakyRelu, false, 0.05f, 128, 0.04f, 100, 0.1f},
      {LutFunction::LeakyRelu, true, 0.02f, 10, 0.03f, -5, 0.25f},
      {LutFunction::LeakyRelu, true, 0.02f, 0, 0.02f, 0, -0.5f},       // a negative alpha is allowed (PReLU-like)
  };
  for (const Case& c : cases) {
    LutRequest r;
    r.function = c.function;
    r.is_signed = c.is_signed;
    r.input = LutQuantization{bits_of(c.in_scale), c.in_zp};
    r.output = LutQuantization{bits_of(c.out_scale), c.out_zp};
    r.alpha_bits = bits_of(c.alpha);
    uint8_t table[256];
    CHECK(build_lut8(r, ArrayView<uint8_t>(table, 256)) == LutError::None);
    const std::vector<uint8_t> want = host_table(c.function, c.is_signed, c.in_scale, c.in_zp, c.out_scale, c.out_zp, c.alpha);
    uint32_t wrong = 0;
    for (int i = 0; i < 256; ++i) wrong += table[i] != want[i];
    if (wrong) printf("  table function %d signed %d: %u entries differ\n", int(c.function), int(c.is_signed), wrong);
    CHECK(wrong == 0);
  }
  // Values worked out by hand: uint8 sigmoid, in 0.05 zp 128, out 1/256 zp 0: entry 128 is x = 0 -> 0.5 -> 128; entry 0 (x = -6.4) ->
  // 256 / (1 + e^6.4) = 0.4245... -> 0; entry 255 (x = 6.35) -> 256 * 0.99826 = 255.55 -> 255 (clamped from 256).
  LutRequest s;
  s.input = LutQuantization{bits_of(0.05f), 128};
  s.output = LutQuantization{bits_of(1.0f / 256), 0};
  uint8_t t[256];
  CHECK(build_lut8(s, ArrayView<uint8_t>(t, 256)) == LutError::None && t[128] == 128 && t[0] == 0 && t[255] == 255);
  // int8 tanh at zero: entry 128 is the value 0 -> 0.
  s.function = LutFunction::Tanh;
  s.is_signed = true;
  s.input = LutQuantization{bits_of(0.1f), 0};
  s.output = LutQuantization{bits_of(1.0f / 128), 0};
  CHECK(build_lut8(s, ArrayView<uint8_t>(t, 256)) == LutError::None && t[128] == 0 && int8_t(t[0]) == -128 && t[255] == 127);
  // A given table is copied as it is.
  std::vector<uint8_t> values(256);
  for (int i = 0; i < 256; ++i) values[i] = uint8_t(255 - i);
  LutRequest given;
  given.function = LutFunction::Table;
  given.values = ArrayView<const uint8_t>(values.data(), 256);
  CHECK(build_lut8(given, ArrayView<uint8_t>(t, 256)) == LutError::None && t[0] == 255 && t[255] == 0 && t[100] == 155);
  // Refusals.
  given.values = ArrayView<const uint8_t>(values.data(), 255);
  CHECK(build_lut8(given, ArrayView<uint8_t>(t, 256)) == LutError::BadTable);
  CHECK(build_lut8(s, ArrayView<uint8_t>(t, 255)) == LutError::BadTable);
  LutRequest bad = s;
  bad.input.scale_bits = 0;
  CHECK(build_lut8(bad, ArrayView<uint8_t>(t, 256)) == LutError::BadScale);
  bad = s;
  bad.output.scale_bits = bits_of(-0.5f);
  CHECK(build_lut8(bad, ArrayView<uint8_t>(t, 256)) == LutError::BadScale);
  bad = s;
  bad.output.scale_bits = 0x7F800000u;   // infinity
  CHECK(build_lut8(bad, ArrayView<uint8_t>(t, 256)) == LutError::BadScale);
  bad = s;
  bad.input.scale_bits = 0x7FC00000u;    // NaN
  CHECK(build_lut8(bad, ArrayView<uint8_t>(t, 256)) == LutError::BadScale);
  bad = s;
  bad.input.zero_point = 128;            // signed: beyond 127
  CHECK(build_lut8(bad, ArrayView<uint8_t>(t, 256)) == LutError::BadZeroPoint);
  bad = s;
  bad.is_signed = false;
  bad.output.zero_point = -1;
  CHECK(build_lut8(bad, ArrayView<uint8_t>(t, 256)) == LutError::BadZeroPoint);
  bad = s;
  bad.function = LutFunction::LeakyRelu;
  bad.alpha_bits = 0x7F800000u;
  CHECK(build_lut8(bad, ArrayView<uint8_t>(t, 256)) == LutError::BadScale);
  CHECK(strcmp(lut_error_name(LutError::BadSlot), "no such LUT slot") == 0);
}

// ---------------------------------------------------------------------------------------------------------------------- addresses, attach

void test_addresses() {
  const Identity u65 = identity_of(FakeEthosUNpu::kIdU65, FakeEthosUNpu::kConfigU65_256);
  const Identity u55 = identity_of(FakeEthosUNpu::kIdU55, FakeEthosUNpu::kConfigU55_256);
  const Identity u55_32 = identity_of(FakeEthosUNpu::kIdU55, 0x00001005);   // 32 MACs, 16 KiB (U55.md 1)
  const Identity u85 = identity_of(FakeEthosUNpu::kIdU85, FakeEthosUNpu::kConfigU85_256);
  CHECK(u55_32.shram_kib == 16 && u55_32.macs() == 32);
  uint64_t a = 0;
  for (uint32_t slot = 0; slot < kLutSlots; ++slot) {
    CHECK(lut_internal_address(u65, slot, &a) && a == 47104 + 256 * slot);   // 11.5
    CHECK(lut_internal_address(u55, slot, &a) && a == 47104 + 256 * slot);
    CHECK(lut_internal_address(u55_32, slot, &a) && a == 14336 + 256 * slot);
    CHECK(lut_internal_address(u85, slot, &a) && a == 256 * slot);
  }
  CHECK(!lut_internal_address(u65, 8, &a) && !lut_internal_address(u85, 8, &a));

  // attach_lut on an addition: the activation, the clamp, the block, the load.
  Placement p;
  p.ifm_base = 0;
  p.ifm2_base = 1024;
  p.ofm_base = 2048;
  const NpuQuantization q{bits_of(0.05f), 128};
  for (const Identity* id : {&u65, &u55, &u55_32, &u85}) {
    ComputeOp op;
    CHECK(plan_addition(*id, 4, 4, 16, q, q, NpuQuantization{bits_of(0.1f), 128}, p, &op) == CompileError::None);
    ComputeOp with = op;
    DmaOp load;
    CHECK(attach_lut(*id, 3, 0, 512, &with, &load) == CompileError::None);
    CHECK(with.lut_slot == 3 && with.activation_min == 0 && with.activation_max == 255);
    CHECK(load.src_region == 0 && load.src == 512 && load.dst_internal && load.length == 256);
    CHECK(lut_internal_address(*id, 3, &a) && load.dst == a);
    // The block keeps the LUT's banks free: the accumulators end below the LUT area (U55/U65).
    if (id->product != Product::U85) {
      const uint32_t banks = id->shram_kib / id->cores;
      CHECK(with.block.ib_end <= banks - 2 && with.block.ab_start <= banks - 2);
    }
    // Refusals: slot, alignment, region, a 16-bit OFM; the operation is left as it was.
    ComputeOp same = op;
    CHECK(attach_lut(*id, 8, 0, 512, &same, &load) == CompileError::Unsupported && same.lut_slot == kActivationLutNone);
    CHECK(attach_lut(*id, 0, 0, 520, &same, &load) == CompileError::BadMap && same.lut_slot == kActivationLutNone);
    CHECK(attach_lut(*id, 0, 8, 512, &same, &load) == CompileError::BadMap);
    same.ofm.type = ElementType::S16;
    CHECK(attach_lut(*id, 0, 0, 512, &same, &load) == CompileError::Unsupported && same.lut_slot == kActivationLutNone);
  }

  // The waits: a load, then the operation using it, waits for the DMA; on the 16 KiB U55 a load after an operation without a table waits for that
  // operation (its accumulators may lie over the LUT banks); with 48 KiB it does not.
  for (const Identity* id : {&u55_32, &u65}) {
    DmaArena arena;
    List<uint32_t> words(arena);
    EthosUStreamBuilder builder(*id, words);
    ComputeOp plain;
    CHECK(plan_addition(*id, 4, 4, 16, q, q, q, p, &plain) == CompileError::None);
    CHECK(builder.compute(plain) == CompileError::None);
    ComputeOp second;
    Placement p2 = p;
    p2.ofm_base = 4096;
    CHECK(plan_addition(*id, 4, 4, 16, q, q, NpuQuantization{bits_of(0.1f), 128}, p2, &second) == CompileError::None);
    DmaOp load;
    CHECK(attach_lut(*id, 0, 0, 0, &second, &load) == CompileError::None);
    CHECK(builder.dma(load) == CompileError::None);
    CHECK(builder.last_kernel_wait() == (id == &u55_32 ? 0 : -1));
    CHECK(builder.compute(second) == CompileError::None);
    CHECK(builder.last_dma_wait() == 0);
    // U55.md 2 rule 3: an operation without a LUT after one with a LUT must not start while the table is still read (its accumulators may cover the
    // LUT banks on 16 KiB): it waits for the LUT operation to end (KERNEL_WAIT 0, stronger than BLOCKDEP 0). With 48 KiB the banks stay reserved.
    ComputeOp third;
    Placement p3 = p;
    p3.ifm_base = 8192;
    p3.ifm2_base = 9216;
    p3.ofm_base = 10240;
    CHECK(plan_addition(*id, 4, 4, 16, q, q, q, p3, &third) == CompileError::None);
    CHECK(builder.compute(third) == CompileError::None);
    if (id == &u55_32) CHECK(builder.last_kernel_wait() == 0 || builder.last_blockdep() == 0);
    else CHECK(builder.last_kernel_wait() == -1 && builder.last_blockdep() > 0);
    CHECK(builder.finish() == CompileError::None);
  }
}

// ------------------------------------------------------------------------------------------------------------------------------ on the board

struct Rig {
  explicit Rig(Kind kind) : board(kind) {
    board.npu.compute = &model;
    if (device.start(board.config()) != EthosUDevice::StartError::None) abort();
    board.npu.compute_macs = device.identity().macs();
    board.npu.compute_shram_bytes = uint32_t{device.identity().shram_kib} * 1024 / device.identity().cores;
  }
  ~Rig() { device.stop(); }
  driver::DmaBuffer buffer(uint64_t bytes) {
    driver::DmaBuffer b;
    if (allocate_region_buffer(board.arena, board.product(), bytes < 64 ? 64 : bytes, b) != MemoryError::None) abort();
    return b;
  }
  bool run(const List<uint32_t>& words, const driver::DmaBuffer* r0, const driver::DmaBuffer* r1) {
    const std::vector<uint8_t> bytes = FakeEthosUBoard::bytes_of(words);
    EthosUJob job;
    job.stream = ConstByteView(bytes.data(), bytes.size());
    job.regions[0] = r0;
    job.regions[1] = r1;
    EthosUJobHandle handle;
    EthosUSubmitDetail detail;
    const JobError error = device.submit(job, &handle, &detail);
    if (error != JobError::None) {
      printf("  submit: %s (%s at word %u)\n", job_error_name(error), stream_error_name(detail.check.error), detail.check.word);
      return false;
    }
    return device.wait(handle, kWait) == driver::FenceStatus::Done && device.job_failure(handle) == JobFailure::None;
  }
  FakeEthosUBoard board;
  FakeEthosUCompute model;
  EthosUDevice device;
};

// got[i] is the table's entry for the reference's intermediate value or one step beside it (the operation before the table may be one step off).
bool through_table(const char* what, ArrayView<const uint8_t> got, const std::vector<uint8_t>& mid, const uint8_t* table) {
  for (uint64_t i = 0; i < mid.size(); ++i) {
    const int m = mid[i];
    bool ok = got[i] == table[m];
    if (m > 0) ok |= got[i] == table[m - 1];
    if (m < 255) ok |= got[i] == table[m + 1];
    if (!ok) {
      printf("  %s: element %u is %u; the table gives %u for the reference's %d\n", what, unsigned(i), got[i], table[m], m);
      return false;
    }
  }
  return true;
}

void test_on_board() {
  for (Kind kind : {Kind::U65, Kind::U85, Kind::U55}) {
    Rig rig(kind);
    const Identity& id = rig.device.identity();
    // An addition into a sigmoid (slot 2) and, in the same stream, a convolution into a tanh (slot 5).
    const uint32_t h = 5, w = 6, d = 16, n = h * w * d;
    const NpuQuantization qa{bits_of(0.02f), 128}, qb{bits_of(0.05f), 100}, qmid{bits_of(0.06f), 120};
    std::vector<uint8_t> a(n), b(n), mid(n);
    for (uint32_t i = 0; i < n; ++i) {
      a[i] = uint8_t(i * 37 + 11);
      b[i] = uint8_t(i * 101 + 3);
    }
    CHECK(quantized::add(ArrayView<const uint8_t>(a.data(), n), qa, ArrayView<const uint8_t>(b.data(), n), qb, ArrayView<uint8_t>(mid.data(), n), qmid));
    LutRequest sig;
    sig.input = LutQuantization{qmid.scale_bits, qmid.zero_point};
    sig.output = LutQuantization{bits_of(1.0f / 256), 0};
    uint8_t sig_table[256];
    CHECK(build_lut8(sig, ArrayView<uint8_t>(sig_table, 256)) == LutError::None);

    NpuConvolution c;
    c.kind = NpuConvolutionKind::Standard;
    c.input_height = c.input_width = 6;
    c.input_channels = 8;
    c.output_channels = 8;
    c.kernel_height = c.kernel_width = 3;
    c.pad_top = c.pad_bottom = c.pad_left = c.pad_right = 1;
    c.output_height = c.output_width = 6;
    c.input = NpuQuantization{bits_of(0.05f), 118};
    c.weights_quantization = NpuQuantization{bits_of(0.004f), 131};
    c.output = NpuQuantization{bits_of(0.03f), 128};
    std::vector<uint8_t> input(6 * 6 * 8), weights(8 * 3 * 3 * 8), conv_mid(6 * 6 * 8);
    std::vector<int32_t> bias(8);
    for (uint64_t i = 0; i < input.size(); ++i) input[i] = uint8_t(i * 13 + 7);
    for (uint64_t i = 0; i < weights.size(); ++i) weights[i] = uint8_t(i * 29 + 5);
    for (uint32_t o = 0; o < 8; ++o) bias[o] = int32_t(o * 300) - 1000;
    c.weights = ArrayView<const uint8_t>(weights.data(), weights.size());
    c.bias = ArrayView<const int32_t>(bias.data(), bias.size());
    CHECK(quantized::convolve(c, ArrayView<const uint8_t>(input.data(), input.size()), ArrayView<uint8_t>(conv_mid.data(), conv_mid.size())));
    LutRequest th;
    th.function = LutFunction::Tanh;
    th.input = LutQuantization{c.output.scale_bits, c.output.zero_point};
    th.output = LutQuantization{bits_of(1.0f / 128), 128};
    uint8_t tanh_table[256];
    CHECK(build_lut8(th, ArrayView<uint8_t>(tanh_table, 256)) == LutError::None);

    // Region 1: a, b, the sum's output, the convolution's input and output. Region 0: the convolution's coefficients, then the two tables.
    Placement pa;
    pa.ifm_base = 0;
    pa.ifm2_base = 512;
    pa.ofm_base = 1024;
    ComputeOp add;
    CHECK(plan_addition(id, h, w, d, qa, qb, qmid, pa, &add) == CompileError::None);
    Placement pc;
    pc.ifm_base = 2048;
    pc.ofm_base = 2560;
    ConvolutionPlan plan(rig.board.arena);
    CHECK(plan_convolution(id, c, pc, &plan) == CompileError::None);
    const uint64_t sig_offset = (plan.coefficients.size() + 15) / 16 * 16, tanh_offset = sig_offset + 256;
    DmaOp sig_load, tanh_load;
    CHECK(attach_lut(id, 2, 0, sig_offset, &add, &sig_load) == CompileError::None);
    CHECK(attach_lut(id, 5, 0, tanh_offset, &plan.op, &tanh_load) == CompileError::None);
    driver::DmaBuffer r0 = rig.buffer(tanh_offset + 256);
    driver::DmaBuffer r1 = rig.buffer(4096);
    for (uint64_t i = 0; i < plan.coefficients.size(); ++i) r0.view()[i] = plan.coefficients.view()[i];
    for (uint32_t i = 0; i < 256; ++i) {
      r0.view()[sig_offset + i] = sig_table[i];
      r0.view()[tanh_offset + i] = tanh_table[i];
    }
    for (uint32_t i = 0; i < n; ++i) {
      r1.view()[i] = a[i];
      r1.view()[512 + i] = b[i];
    }
    for (uint64_t i = 0; i < input.size(); ++i) r1.view()[2048 + i] = input[i];
    List<uint32_t> words(rig.board.arena);
    EthosUStreamBuilder builder(id, words);
    CHECK(builder.dma(sig_load) == CompileError::None);
    CHECK(builder.dma(tanh_load) == CompileError::None);
    CHECK(builder.compute(add) == CompileError::None);
    // The sigmoid's load, with the tanh's after it still allowed to run; the U55 has only DMA_WAIT 0 (wait for every transfer).
    CHECK(builder.last_dma_wait() == (kind == Kind::U55 ? 0 : 1));
    CHECK(builder.compute(plan.op) == CompileError::None);
    CHECK(builder.last_dma_wait() == 0);
    CHECK(builder.finish() == CompileError::None);
    const uint32_t computed = rig.board.npu.computed();
    CHECK(rig.run(words, &r0, &r1));
    CHECK(rig.board.npu.computed() == computed + 4);   // two table loads, two operations
    for (const std::string& note : rig.model.notes) printf("  %s: model: %s\n", kind_name(kind), note.c_str());
    CHECK(rig.model.notes.empty() && rig.board.npu.violations().empty());
    char what[64];
    snprintf(what, sizeof(what), "%s add into sigmoid", kind_name(kind));
    CHECK(through_table(what, ArrayView<const uint8_t>(r1.view().data() + 1024, n), mid, sig_table));
    snprintf(what, sizeof(what), "%s conv into tanh", kind_name(kind));
    CHECK(through_table(what, ArrayView<const uint8_t>(r1.view().data() + 2560, conv_mid.size()), conv_mid, tanh_table));
    // The tables really were used: the outputs are not the intermediate values.
    uint32_t differ = 0;
    for (uint32_t i = 0; i < n; ++i) differ += r1.view()[1024 + i] != mid[i];
    CHECK(differ > n / 2);
  }
}

}  // namespace

int main() {
  test_exp();
  test_tables();
  test_addresses();
  test_on_board();
  if (g_failed) {
    printf("EthosULutTest: %d failed\n", g_failed);
    return 1;
  }
  printf("EthosULutTest: all passed\n");
  return 0;
}
