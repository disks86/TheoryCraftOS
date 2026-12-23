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

// The Ethos-U behind INeuralProcessingUnit (EthosUNpu, U1): kept convolutions (standard, depthwise, average pool, a padded average pool planned as a
// depthwise convolution) and additions of many sizes run on the board of tests/FakeEthosUBoard.hpp with the compute model of tests/FakeEthosUCompute.hpp,
// compared with hardware::quantized (at most one step); on the U55, U65 and U85. Then what goes to the CPU and why: refusals (exact results, the
// fallback's own kept convolution), failed jobs (computed again, the hardware path given up after three in a row), a stopped device; the calls passed
// on to the fallback; bad arguments; a full table; and five threads keeping, running, adding and dropping at once.
//
// Run: scripts/driver-unit-check.sh src/Hardware/NeuralProcessingUnit/Arm/EthosU --test EthosUNpuTest
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeEthosUBoard.hpp"
#include "FakeEthosUCompute.hpp"
#include "FakeEthosUCpuUnit.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUNpu.hpp"
#include "Hardware/NeuralProcessingUnit/QuantizedOps.hpp"

using namespace hardware;
using namespace hardware::ethos_u;
using namespace drivertest;
using Kind = FakeEthosUNpu::Kind;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

uint32_t bits_of(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

struct Rng {
  uint64_t s;
  uint32_t next() {
    s = s * 6364136223846793005ull + 1442695040888963407ull;
    return uint32_t(s >> 33);
  }
};

const char* kind_name(Kind k) { return k == Kind::U55 ? "U55" : k == Kind::U65 ? "U65" : "U85"; }

struct Rig {
  explicit Rig(Kind kind) : board(kind) {
    board.npu.compute = &model;
    if (device.start(board.config()) != EthosUDevice::StartError::None) abort();
    board.npu.compute_macs = device.identity().macs();
    board.npu.compute_shram_bytes = uint32_t{device.identity().shram_kib} * 1024 / device.identity().cores;
  }
  ~Rig() {
    npu.shutdown();
    device.stop();
  }
  FakeEthosUBoard board;
  FakeEthosUCompute model;
  EthosUDevice device;
  EthosUNpu npu{device, board.arena};
};

// A convolution of the interface with its own storage.
struct Conv {
  NpuConvolution c;
  std::vector<uint8_t> weights, input;
  std::vector<int32_t> bias;
  std::vector<uint8_t> want;
};

void make_conv(Conv& out, NpuConvolutionKind kind, uint32_t ih, uint32_t iw, uint32_t ic, uint32_t oc, uint32_t k, uint32_t stride, uint32_t pad, uint64_t seed) {
  NpuConvolution& c = out.c;
  c = NpuConvolution{};
  c.kind = kind;
  c.input_height = ih;
  c.input_width = iw;
  c.input_channels = ic;
  c.output_channels = kind == NpuConvolutionKind::Standard ? oc : ic;
  c.kernel_height = c.kernel_width = k;
  c.stride_y = c.stride_x = stride;
  c.pad_top = c.pad_bottom = c.pad_left = c.pad_right = pad;
  c.output_height = (ih + 2 * pad - k) / stride + 1;
  c.output_width = (iw + 2 * pad - k) / stride + 1;
  c.input = NpuQuantization{bits_of(0.05f), 118};
  c.weights_quantization = NpuQuantization{bits_of(0.004f), 131};
  c.output = NpuQuantization{kind == NpuConvolutionKind::AveragePool ? bits_of(0.04f) : bits_of(0.07f), 97};
  Rng rng{seed};
  out.input.resize(uint64_t{ih} * iw * ic);
  for (uint8_t& b : out.input) b = uint8_t(rng.next());
  out.weights.clear();
  out.bias.clear();
  if (kind != NpuConvolutionKind::AveragePool) {
    out.weights.resize(uint64_t{c.output_channels} * k * k * (kind == NpuConvolutionKind::Standard ? ic : 1));
    for (uint8_t& b : out.weights) b = uint8_t(rng.next());
    for (uint32_t o = 0; o < c.output_channels; ++o) out.bias.push_back(int32_t(rng.next() % 4001) - 2000);
  }
  c.weights = ArrayView<const uint8_t>(out.weights.data(), out.weights.size());
  c.bias = ArrayView<const int32_t>(out.bias.data(), out.bias.size());
  out.want.resize(uint64_t{c.output_height} * c.output_width * c.output_channels);
  if (!quantized::convolve(c, ArrayView<const uint8_t>(out.input.data(), out.input.size()), ArrayView<uint8_t>(out.want.data(), out.want.size()))) abort();
}

uint32_t worst_step(const std::vector<uint8_t>& got, const std::vector<uint8_t>& want) {
  uint32_t worst = 0;
  for (uint64_t i = 0; i < want.size(); ++i) {
    const uint32_t d = got[i] > want[i] ? got[i] - want[i] : want[i] - got[i];
    worst = d > worst ? d : worst;
  }
  return worst;
}

bool run(INeuralProcessingUnit& npu, INeuralProcessingUnit::ConvolutionId id, const Conv& conv, std::vector<uint8_t>& got) {
  got.assign(conv.want.size(), 0xEE);
  return npu.run_convolution(id, ArrayView<const uint8_t>(conv.input.data(), conv.input.size()), ArrayView<uint8_t>(got.data(), got.size()));
}

// ------------------------------------------------------------------------------------------------------------------------- the hardware path

void test_convolutions_on_hardware() {
  struct Case {
    const char* name;
    NpuConvolutionKind kind;
    uint32_t ih, iw, ic, oc, k, stride, pad;
  } cases[] = {
      {"conv 3x3 pad 1", NpuConvolutionKind::Standard, 8, 8, 16, 24, 3, 1, 1},
      {"conv 1x1", NpuConvolutionKind::Standard, 5, 7, 40, 9, 1, 1, 0},
      {"conv 5x5 rgb stride 2", NpuConvolutionKind::Standard, 12, 12, 3, 8, 5, 2, 2},
      {"depthwise 3x3", NpuConvolutionKind::Depthwise, 10, 10, 24, 0, 3, 1, 1},
      {"average 2x2 stride 2", NpuConvolutionKind::AveragePool, 8, 8, 5, 0, 2, 2, 0},
      {"average 9x9 padded", NpuConvolutionKind::AveragePool, 9, 9, 8, 0, 9, 1, 4},
  };
  uint64_t seed = 500;
  for (Kind kind : {Kind::U65, Kind::U85, Kind::U55}) {
    Rig rig(kind);
    CHECK(rig.npu.initialize() && rig.npu.quantized_in_hardware() && !rig.npu.computes_in_hardware());
    CHECK(rig.npu.compute_units() == 1 && rig.npu.memory_bytes() == 0);
    std::vector<Conv> convs(sizeof(cases) / sizeof(cases[0]));
    std::vector<INeuralProcessingUnit::ConvolutionId> ids;
    for (uint32_t i = 0; i < convs.size(); ++i) {
      const Case& c = cases[i];
      make_conv(convs[i], c.kind, c.ih, c.iw, c.ic, c.oc, c.k, c.stride, c.pad, ++seed);
      ids.push_back(rig.npu.keep_convolution(convs[i].c));
      CHECK(ids.back() != 0 && rig.npu.kept_in_hardware(ids.back()));
      // The adapter keeps its own copies: the caller's weights may go away.
      std::fill(convs[i].weights.begin(), convs[i].weights.end(), 0);
      if (!convs[i].bias.empty()) convs[i].bias[0] = 1 << 20;
    }
    for (uint32_t round = 0; round < 2; ++round) {
      for (uint32_t i = 0; i < convs.size(); ++i) {
        const uint32_t computed = rig.board.npu.computed();
        std::vector<uint8_t> got;
        CHECK(run(rig.npu, ids[i], convs[i], got));
        CHECK(rig.board.npu.computed() == computed + 1);
        const uint32_t worst = worst_step(got, convs[i].want);
        if (worst > 1) printf("  %s %s: %u steps from the reference\n", kind_name(kind), cases[i].name, worst);
        CHECK(worst <= 1);
      }
    }
    for (const std::string& n : rig.model.notes) printf("  %s: model: %s\n", kind_name(kind), n.c_str());
    CHECK(rig.model.notes.empty());
    CHECK(rig.npu.hardware_runs() == 2 * convs.size() && rig.npu.cpu_runs() == 0 && rig.npu.failed_jobs() == 0);
    CHECK(rig.board.npu.violations().empty());
    for (INeuralProcessingUnit::ConvolutionId id : ids) rig.npu.drop_convolution(id);
    for (INeuralProcessingUnit::ConvolutionId id : ids) CHECK(!rig.npu.kept_in_hardware(id));
    std::vector<uint8_t> got;
    CHECK(!run(rig.npu, ids[0], convs[0], got));   // dropped
  }
}

void test_additions_on_hardware() {
  for (Kind kind : {Kind::U65, Kind::U85, Kind::U55}) {
    Rig rig(kind);
    const NpuQuantization qa{bits_of(0.02f), 128}, qb{bits_of(0.05f), 100}, qo{bits_of(0.06f), 120};
    Rng rng{uint64_t(kind) + 77};
    uint64_t runs = 0;
    // One element, less than one 16-channel atom, exactly one, one more, many columns, more than one row of 1024 columns, a larger one after a smaller
    // (the buffer grows), then a smaller one again.
    for (uint32_t n : {1u, 15u, 16u, 17u, 1000u, 16u * 1024u + 5u, 40000u, 33u}) {
      std::vector<uint8_t> a(n + 3), b(n + 9), want(n), got(n, 0xEE);
      for (uint8_t& v : a) v = uint8_t(rng.next());
      for (uint8_t& v : b) v = uint8_t(rng.next());
      CHECK(quantized::add(ArrayView<const uint8_t>(a.data(), n), qa, ArrayView<const uint8_t>(b.data(), n), qb, ArrayView<uint8_t>(want.data(), n), qo));
      const uint32_t computed = rig.board.npu.computed();
      // (Longer inputs than the output: only the first n elements count.)
      CHECK(rig.npu.add_quantized(ArrayView<const uint8_t>(a.data(), a.size()), qa, ArrayView<const uint8_t>(b.data(), b.size()), qb,
                                  ArrayView<uint8_t>(got.data(), n), qo));
      CHECK(rig.board.npu.computed() == computed + 1);
      ++runs;
      const uint32_t worst = worst_step(got, want);
      if (worst > 1) printf("  %s add of %u: %u steps from the reference\n", kind_name(kind), n, worst);
      CHECK(worst <= 1);
    }
    CHECK(rig.npu.hardware_runs() == runs && rig.npu.cpu_runs() == 0);
    // Zero points of the other extreme and equal scales.
    const NpuQuantization z0{bits_of(0.04f), 0}, z255{bits_of(0.04f), 255};
    std::vector<uint8_t> a(300), b(300), want(300), got(300);
    for (uint32_t i = 0; i < 300; ++i) {
      a[i] = uint8_t(i);
      b[i] = uint8_t(255 - i);
    }
    CHECK(quantized::add(ArrayView<const uint8_t>(a.data(), 300), z0, ArrayView<const uint8_t>(b.data(), 300), z255, ArrayView<uint8_t>(want.data(), 300), z0));
    CHECK(rig.npu.add_quantized(ArrayView<const uint8_t>(a.data(), 300), z0, ArrayView<const uint8_t>(b.data(), 300), z255, ArrayView<uint8_t>(got.data(), 300), z0));
    CHECK(worst_step(got, want) <= 1);
    CHECK(rig.model.notes.empty() && rig.board.npu.violations().empty());
  }
}

// Memory running out at every allocation index (contract 7.3) of keep_convolution, run_convolution and add_quantized: the call either refuses
// (keep: 0) or still gives the right answer (the CPU computes what the hardware could not), and nothing is left allocated afterwards.
void test_allocation_failures() {
  Rig rig(Kind::U65);
  Conv conv;
  make_conv(conv, NpuConvolutionKind::Standard, 6, 6, 16, 12, 3, 1, 1, 4242);
  const uint64_t heap = rig.board.arena.live_heap_allocations(), device_memory = rig.board.arena.live_device_allocations();
  bool kept_on_hardware = false;
  for (uint32_t n = 0; n < 200 && !kept_on_hardware; ++n) {
    rig.board.arena.fail_after(n);
    const INeuralProcessingUnit::ConvolutionId id = rig.npu.keep_convolution(conv.c);
    rig.board.arena.clear_failures();
    if (id != 0) {
      kept_on_hardware = rig.npu.kept_in_hardware(id);
      std::vector<uint8_t> got;
      CHECK(run(rig.npu, id, conv, got));
      CHECK(worst_step(got, conv.want) <= (kept_on_hardware ? 1u : 0u));
      rig.npu.drop_convolution(id);
    }
    CHECK(rig.board.arena.live_heap_allocations() == heap && rig.board.arena.live_device_allocations() == device_memory);
  }
  CHECK(kept_on_hardware);
  // A kept convolution whose run cannot have its stream copied (submit out of memory): computed on the CPU, exactly.
  const INeuralProcessingUnit::ConvolutionId id = rig.npu.keep_convolution(conv.c);
  CHECK(id != 0 && rig.npu.kept_in_hardware(id));
  const uint64_t kept_heap = rig.board.arena.live_heap_allocations(), kept_device = rig.board.arena.live_device_allocations();
  for (uint32_t n = 0; n < 8; ++n) {
    rig.board.arena.fail_after(n);
    std::vector<uint8_t> got;
    const bool ran = run(rig.npu, id, conv, got);
    rig.board.arena.clear_failures();
    CHECK(ran && worst_step(got, conv.want) <= 1);
    CHECK(rig.board.arena.live_heap_allocations() == kept_heap && rig.board.arena.live_device_allocations() == kept_device);
  }
  rig.npu.drop_convolution(id);
  // add_quantized: the stream, its words and the kept buffer each failing in turn.
  const NpuQuantization qa{bits_of(0.02f), 128}, qb{bits_of(0.05f), 100}, qo{bits_of(0.06f), 120};
  std::vector<uint8_t> a(100), b(100), want(100);
  for (uint32_t i = 0; i < 100; ++i) {
    a[i] = uint8_t(i * 7);
    b[i] = uint8_t(255 - i * 3);
  }
  CHECK(quantized::add(ArrayView<const uint8_t>(a.data(), 100), qa, ArrayView<const uint8_t>(b.data(), 100), qb, ArrayView<uint8_t>(want.data(), 100), qo));
  for (uint32_t n = 0; n < 32; ++n) {
    std::vector<uint8_t> got(100, 0xEE);
    rig.board.arena.fail_after(n);
    const bool ok = rig.npu.add_quantized(ArrayView<const uint8_t>(a.data(), 100), qa, ArrayView<const uint8_t>(b.data(), 100), qb,
                                          ArrayView<uint8_t>(got.data(), 100), qo);
    rig.board.arena.clear_failures();
    CHECK(ok && worst_step(got, want) <= 1);
    rig.npu.shutdown();   // (gives the kept addition buffer back)
    CHECK(rig.board.arena.live_heap_allocations() == heap && rig.board.arena.live_device_allocations() == device_memory);
  }
  CHECK(rig.npu.quantized_in_hardware() && rig.npu.failed_jobs() == 0);
  CHECK(rig.board.npu.violations().empty());
}

// ---------------------------------------------------------------------------------------------------------------------------- the CPU path

void test_refusals() {
  Rig rig(Kind::U65);
  FakeEthosUCpuUnit cpu;
  // Stride 4 is beyond the NPU (EthosUCompiler.hpp): kept, computed on the CPU, exactly.
  Conv conv;
  make_conv(conv, NpuConvolutionKind::Standard, 12, 12, 8, 8, 3, 4, 0, 9);
  const INeuralProcessingUnit::ConvolutionId alone = rig.npu.keep_convolution(conv.c);
  CHECK(alone != 0 && !rig.npu.kept_in_hardware(alone) && rig.npu.last_refusal() == CompileError::Unsupported);
  std::vector<uint8_t> got;
  const uint32_t starts = rig.board.npu.starts();
  CHECK(run(rig.npu, alone, conv, got) && got == conv.want);
  CHECK(rig.board.npu.starts() == starts && rig.npu.cpu_runs() == 1 && rig.npu.hardware_runs() == 0);
  // With a fallback: it keeps the refused convolution and runs it; dropping gives it back.
  rig.npu.set_fallback(&cpu);
  const INeuralProcessingUnit::ConvolutionId passed = rig.npu.keep_convolution(conv.c);
  CHECK(passed != 0 && cpu.kept == 1 && cpu.live() == 1);
  CHECK(run(rig.npu, passed, conv, got) && got == conv.want && cpu.runs == 1);
  rig.npu.drop_convolution(passed);
  CHECK(cpu.dropped == 1 && cpu.live() == 0);
  // A fallback that will not keep it: the reference computes.
  cpu.refuse_keep = true;
  const INeuralProcessingUnit::ConvolutionId refused = rig.npu.keep_convolution(conv.c);
  CHECK(refused != 0 && run(rig.npu, refused, conv, got) && got == conv.want && cpu.runs == 1);
  cpu.refuse_keep = false;
  // A convolution the NPU does is not given to the fallback.
  Conv fine;
  make_conv(fine, NpuConvolutionKind::Standard, 6, 6, 8, 8, 3, 1, 1, 10);
  const INeuralProcessingUnit::ConvolutionId hw = rig.npu.keep_convolution(fine.c);
  CHECK(hw != 0 && rig.npu.kept_in_hardware(hw) && cpu.kept == 1);
  // An addition whose scales no 6-bit shift can hold goes to the fallback.
  const NpuQuantization tiny{bits_of(1e-30f), 128}, big{bits_of(1e+30f), 128};
  std::vector<uint8_t> a(40, 3), b(40, 200), out(40), want(40);
  const uint32_t additions = cpu.additions;
  CHECK(quantized::add(ArrayView<const uint8_t>(a.data(), 40), big, ArrayView<const uint8_t>(b.data(), 40), big, ArrayView<uint8_t>(want.data(), 40), tiny));
  CHECK(rig.npu.add_quantized(ArrayView<const uint8_t>(a.data(), 40), big, ArrayView<const uint8_t>(b.data(), 40), big, ArrayView<uint8_t>(out.data(), 40), tiny));
  CHECK(out == want && cpu.additions == additions + 1);
  CHECK(rig.npu.last_refusal() == CompileError::Scale);
  // What the NPU never does goes to the fallback; without one it is "cannot".
  int8_t m8[4] = {};
  int32_t m32[4] = {};
  float f[4] = {};
  const uint32_t matrix = cpu.matrix_calls;
  CHECK(rig.npu.matmul_i8(ArrayView<const int8_t>(m8, 4), ArrayView<const int8_t>(m8, 4), ArrayView<int32_t>(m32, 4), 2, 2, 2));
  CHECK(rig.npu.matmul_f32(ArrayView<const float>(f, 4), ArrayView<const float>(f, 4), ArrayView<float>(f, 4), 2, 2, 2));
  CHECK(rig.npu.keep_matrix(ArrayView<const int8_t>(m8, 4), 2, 2) == 77);
  CHECK(rig.npu.multiply_matrix(77, ArrayView<const int8_t>(m8, 2), 1));
  rig.npu.drop_matrix(77);
  CHECK(rig.npu.matrix_sums(0, ArrayView<int32_t>(m32, 2)));
  CHECK(cpu.matrix_calls == matrix + 5);
  CHECK(rig.npu.activate(ArrayView<float>(f, 4), NpuActivation::Relu) && rig.npu.softmax(ArrayView<float>(f, 4)) && cpu.float_calls == 2);
  rig.npu.set_fallback(nullptr);
  CHECK(!rig.npu.matmul_i8(ArrayView<const int8_t>(m8, 4), ArrayView<const int8_t>(m8, 4), ArrayView<int32_t>(m32, 4), 2, 2, 2));
  CHECK(rig.npu.keep_matrix(ArrayView<const int8_t>(m8, 4), 2, 2) == 0 && !rig.npu.matrix_sums(0, ArrayView<int32_t>(m32, 2)));
  CHECK(!rig.npu.activate(ArrayView<float>(f, 4), NpuActivation::Relu) && !rig.npu.softmax(ArrayView<float>(f, 4)));
  rig.npu.set_fallback(&cpu);
  rig.npu.shutdown();   // drops everything, the fallback's kept convolutions included
  CHECK(cpu.live() == 0 && !rig.npu.kept_in_hardware(hw));
}

void test_failed_jobs() {
  Rig rig(Kind::U85);
  Conv conv;
  make_conv(conv, NpuConvolutionKind::Depthwise, 7, 7, 16, 0, 3, 1, 1, 21);
  const INeuralProcessingUnit::ConvolutionId id = rig.npu.keep_convolution(conv.c);
  CHECK(id != 0 && rig.npu.kept_in_hardware(id));
  std::vector<uint8_t> got;
  // A bus error on the stream: the job fails, the result is computed again on the CPU (exactly), the device resets itself.
  rig.board.npu.bus_error = true;
  CHECK(run(rig.npu, id, conv, got) && got == conv.want);
  CHECK(rig.npu.failed_jobs() == 1 && rig.npu.cpu_runs() == 1 && rig.npu.quantized_in_hardware());
  // A success in between starts the count again.
  rig.board.npu.bus_error = false;
  CHECK(run(rig.npu, id, conv, got) && worst_step(got, conv.want) <= 1 && rig.npu.hardware_runs() == 1);
  // Three failures in a row (an addition counts too) give the hardware path up.
  rig.board.npu.bus_error = true;
  std::vector<uint8_t> a(100, 7), b(100, 9), out(100), want(100);
  const NpuQuantization q{bits_of(0.03f), 128};
  CHECK(quantized::add(ArrayView<const uint8_t>(a.data(), 100), q, ArrayView<const uint8_t>(b.data(), 100), q, ArrayView<uint8_t>(want.data(), 100), q));
  CHECK(run(rig.npu, id, conv, got) && got == conv.want);
  CHECK(rig.npu.add_quantized(ArrayView<const uint8_t>(a.data(), 100), q, ArrayView<const uint8_t>(b.data(), 100), q, ArrayView<uint8_t>(out.data(), 100), q));
  CHECK(out == want && rig.npu.quantized_in_hardware());
  CHECK(run(rig.npu, id, conv, got) && got == conv.want);
  CHECK(rig.npu.failed_jobs() == 4 && !rig.npu.quantized_in_hardware());
  // From now on nothing is submitted, even with the bus healthy again.
  rig.board.npu.bus_error = false;
  const uint32_t starts = rig.board.npu.starts();
  CHECK(run(rig.npu, id, conv, got) && got == conv.want);
  CHECK(rig.npu.add_quantized(ArrayView<const uint8_t>(a.data(), 100), q, ArrayView<const uint8_t>(b.data(), 100), q, ArrayView<uint8_t>(out.data(), 100), q));
  CHECK(out == want && rig.board.npu.starts() == starts);
  const EthosUStatistics s = rig.device.statistics();
  CHECK(s.jobs_failed == 4 && s.error_resets == 4);
}

void test_stopped_device() {
  Rig rig(Kind::U65);
  Conv conv;
  make_conv(conv, NpuConvolutionKind::Standard, 5, 5, 4, 4, 3, 1, 1, 31);
  const INeuralProcessingUnit::ConvolutionId before = rig.npu.keep_convolution(conv.c);
  CHECK(before != 0 && rig.npu.kept_in_hardware(before));
  rig.device.stop();
  CHECK(!rig.npu.quantized_in_hardware() && !rig.npu.initialize() && rig.npu.compute_units() == 0);
  std::vector<uint8_t> got;
  CHECK(run(rig.npu, before, conv, got) && got == conv.want);   // the CPU
  const INeuralProcessingUnit::ConvolutionId after = rig.npu.keep_convolution(conv.c);
  CHECK(after != 0 && !rig.npu.kept_in_hardware(after) && run(rig.npu, after, conv, got) && got == conv.want);
  std::vector<uint8_t> a(20, 1), out(20), want(20);
  const NpuQuantization q{bits_of(0.03f), 128};
  CHECK(quantized::add(ArrayView<const uint8_t>(a.data(), 20), q, ArrayView<const uint8_t>(a.data(), 20), q, ArrayView<uint8_t>(want.data(), 20), q));
  CHECK(rig.npu.add_quantized(ArrayView<const uint8_t>(a.data(), 20), q, ArrayView<const uint8_t>(a.data(), 20), q, ArrayView<uint8_t>(out.data(), 20), q));
  CHECK(out == want && rig.npu.cpu_runs() == 3 && rig.npu.failed_jobs() == 0);
}

void test_bad_arguments() {
  Rig rig(Kind::U55);
  Conv conv;
  make_conv(conv, NpuConvolutionKind::Standard, 5, 5, 4, 4, 3, 1, 1, 41);
  NpuConvolution invalid = conv.c;
  invalid.output_height = 9;   // not what the shape gives
  CHECK(rig.npu.keep_convolution(invalid) == 0);
  NpuConvolution short_weights = conv.c;
  short_weights.weights = ArrayView<const uint8_t>(conv.weights.data(), conv.weights.size() - 1);
  CHECK(rig.npu.keep_convolution(short_weights) == 0);
  const INeuralProcessingUnit::ConvolutionId id = rig.npu.keep_convolution(conv.c);
  CHECK(id != 0);
  std::vector<uint8_t> out(conv.want.size());
  CHECK(!rig.npu.run_convolution(id, ArrayView<const uint8_t>(conv.input.data(), conv.input.size() - 1), ArrayView<uint8_t>(out.data(), out.size())));
  CHECK(!rig.npu.run_convolution(id, ArrayView<const uint8_t>(conv.input.data(), conv.input.size()), ArrayView<uint8_t>(out.data(), out.size() - 1)));
  CHECK(!rig.npu.run_convolution(0, ArrayView<const uint8_t>(conv.input.data(), conv.input.size()), ArrayView<uint8_t>(out.data(), out.size())));
  CHECK(!rig.npu.run_convolution(id + 1000, ArrayView<const uint8_t>(conv.input.data(), conv.input.size()), ArrayView<uint8_t>(out.data(), out.size())));
  rig.npu.drop_convolution(0);
  rig.npu.drop_convolution(id + 1000);
  CHECK(rig.npu.kept_in_hardware(id));
  std::vector<uint8_t> a(10), b(10), o(10);
  const NpuQuantization q{bits_of(0.03f), 128}, nan{0x7FC00000u, 0}, zero{0, 0};
  CHECK(!rig.npu.add_quantized(ArrayView<const uint8_t>(a.data(), 9), q, ArrayView<const uint8_t>(b.data(), 10), q, ArrayView<uint8_t>(o.data(), 10), q));
  CHECK(!rig.npu.add_quantized(ArrayView<const uint8_t>(a.data(), 10), q, ArrayView<const uint8_t>(b.data(), 9), q, ArrayView<uint8_t>(o.data(), 10), q));
  CHECK(!rig.npu.add_quantized(ArrayView<const uint8_t>(a.data(), 10), nan, ArrayView<const uint8_t>(b.data(), 10), q, ArrayView<uint8_t>(o.data(), 10), q));
  CHECK(!rig.npu.add_quantized(ArrayView<const uint8_t>(a.data(), 10), q, ArrayView<const uint8_t>(b.data(), 10), q, ArrayView<uint8_t>(o.data(), 10), zero));
  const uint32_t starts = rig.board.npu.starts();
  CHECK(rig.npu.add_quantized(ArrayView<const uint8_t>(), q, ArrayView<const uint8_t>(), q, ArrayView<uint8_t>(), q));   // nothing to do
  CHECK(rig.board.npu.starts() == starts && rig.npu.hardware_runs() == 0 && rig.npu.cpu_runs() == 0);
}

void test_full_table() {
  Rig rig(Kind::U65);
  FakeEthosUCpuUnit cpu;
  rig.npu.set_fallback(&cpu);
  Conv conv;
  make_conv(conv, NpuConvolutionKind::Standard, 4, 4, 4, 4, 1, 1, 0, 51);
  Conv refused;
  make_conv(refused, NpuConvolutionKind::Standard, 9, 9, 4, 4, 1, 4, 0, 52);
  std::vector<INeuralProcessingUnit::ConvolutionId> ids;
  for (uint32_t i = 0; i < EthosUNpu::kMaxKept; ++i) ids.push_back(rig.npu.keep_convolution(conv.c));
  for (INeuralProcessingUnit::ConvolutionId id : ids) CHECK(id != 0);
  CHECK(rig.npu.keep_convolution(conv.c) == 0);
  // A refused one that does not fit gives the fallback's copy back at once.
  CHECK(rig.npu.keep_convolution(refused.c) == 0 && cpu.kept == 1 && cpu.live() == 0);
  rig.npu.drop_convolution(ids[17]);
  const INeuralProcessingUnit::ConvolutionId again = rig.npu.keep_convolution(conv.c);
  CHECK(again != 0 && again != ids[17]);
  std::vector<uint8_t> got;
  CHECK(run(rig.npu, again, conv, got) && worst_step(got, conv.want) <= 1);
  CHECK(run(rig.npu, ids[255], conv, got) && worst_step(got, conv.want) <= 1);
}

// Five threads: four keep, run and drop convolutions of their own while one adds; every result checked.
void test_threads() {
  Rig rig(Kind::U85);
  std::atomic<uint32_t> bad{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&rig, &bad, t] {
      for (uint32_t round = 0; round < 6; ++round) {
        Conv conv;
        make_conv(conv, t & 1 ? NpuConvolutionKind::Depthwise : NpuConvolutionKind::Standard, 6 + t, 6, 8, 8, 3, 1, 1, 1000 + t * 10 + round);
        const INeuralProcessingUnit::ConvolutionId id = rig.npu.keep_convolution(conv.c);
        if (id == 0 || !rig.npu.kept_in_hardware(id)) {
          ++bad;
          continue;
        }
        for (uint32_t r = 0; r < 3; ++r) {
          std::vector<uint8_t> got;
          if (!run(rig.npu, id, conv, got) || worst_step(got, conv.want) > 1) ++bad;
        }
        rig.npu.drop_convolution(id);
      }
    });
  }
  threads.emplace_back([&rig, &bad] {
    Rng rng{99};
    const NpuQuantization qa{bits_of(0.02f), 120}, qb{bits_of(0.03f), 130}, qo{bits_of(0.05f), 128};
    for (uint32_t round = 0; round < 20; ++round) {
      const uint32_t n = 1 + rng.next() % 3000;
      std::vector<uint8_t> a(n), b(n), want(n), got(n);
      for (uint32_t i = 0; i < n; ++i) {
        a[i] = uint8_t(rng.next());
        b[i] = uint8_t(rng.next());
      }
      if (!quantized::add(ArrayView<const uint8_t>(a.data(), n), qa, ArrayView<const uint8_t>(b.data(), n), qb, ArrayView<uint8_t>(want.data(), n), qo)) ++bad;
      if (!rig.npu.add_quantized(ArrayView<const uint8_t>(a.data(), n), qa, ArrayView<const uint8_t>(b.data(), n), qb, ArrayView<uint8_t>(got.data(), n), qo) ||
          worst_step(got, want) > 1) {
        ++bad;
      }
    }
  });
  for (std::thread& t : threads) t.join();
  CHECK(bad == 0);
  CHECK(rig.npu.hardware_runs() == 4 * 6 * 3 + 20 && rig.npu.cpu_runs() == 0 && rig.npu.failed_jobs() == 0);
  CHECK(rig.board.npu.violations().empty());
}

}  // namespace

int main() {
  test_convolutions_on_hardware();
  test_additions_on_hardware();
  test_allocation_failures();
  test_refusals();
  test_failed_jobs();
  test_stopped_device();
  test_bad_arguments();
  test_full_table();
  test_threads();
  if (g_failed) {
    printf("EthosUNpuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("EthosUNpuTest: all passed\n");
  return 0;
}
