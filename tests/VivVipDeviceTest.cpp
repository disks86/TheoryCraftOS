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

// Host test of the VIP NPU device and its neural-unit adapter (src/Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipDevice and VivVipNpu;
// VipNpu.md 3, 9.1, 14, 15, 16.3, 18) on the board of tests/FakeVivVipBoard.hpp: a GC core with the NN and TP engine models behind its FE.
//   - start() identifies the core and refuses a GPU, a core not in the database and a dead core with the core powered down, no FE start
//     and nothing allocated; memory running out at every allocation fails cleanly;
//   - convolutions and additions compiled by VivVipOperation run on the A311D (NN v7) and the i.MX 8M Plus (NN v8), interrupt-driven and
//     polled, within one output step of the CPU reference, with every buffer above the VIP SRAM window;
//   - the adapter (VivVipNpu): kept convolutions in hardware, refusals and failed jobs on the CPU, flat additions laid out as planes;
//   - an MMU fault (an unmapped descriptor), a hang, an AXI error, engines that stay busy: the job fails with the cause and the next job
//     runs (18 item 13);
//   - suspend refused while a job runs, work refused while suspended, resume;
//   - the vendor flop reset on the i.MX 8M Plus: after start, after a recovery, after a runtime resume, and never on the A311D.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeVivVipBoard.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipFlopReset.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipNpu.hpp"
#include "VivVipTestShapes.hpp"

using namespace hardware;
using namespace hardware::viv_vip;
using drivertest::FakeVivGcBoard;
using drivertest::FakeVivVipBoard;
using vivviptest::Convolution;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kWait = 2'000'000;

struct Rig {
  FakeVivVipBoard board;
  VivVipDevice device;
  explicit Rig(const FakeVivGcBoard::Chip& chip) : board(chip), device(board.gc.arena) { board.attach(device); }
  DeviceStart start(bool interrupts = true, bool flop = false) {
    VivVipDeviceConfig config = board.device_config(interrupts);
    config.vendor_flop_reset = flop;
    return device.start(config);
  }
};

// Compiles, fills and runs one convolution on the device; the output, or empty.
std::vector<uint8_t> run_convolution(Rig& rig, const Convolution& c, JobStatus* status = nullptr, VivVipJobReport* report = nullptr) {
  VivVipOperation op(rig.board.gc.arena);
  if (op.compile_convolution(c.description, rig.device.chip(), VivVipLoweringOptions()) != CompileError::None) return {};
  VivVipBuffer buffer;
  if (rig.device.create_buffer(op.layout().total, &op, &buffer) != JobStatus::Done) return {};
  std::vector<uint8_t> out;
  const ByteView memory = buffer.view();
  const VivVipLayout& l = op.layout();
  memcpy(memory.data() + l.input, c.input.data(), c.input.size());
  const JobStatus s = rig.device.run(op, buffer, kWait, report);
  if (status) *status = s;
  if (s == JobStatus::Done) out.assign(memory.data() + l.output, memory.data() + l.output + l.output_bytes);
  rig.device.destroy_buffer(buffer);
  return out;
}

bool convolution_matches(Rig& rig, uint32_t seed, const char* what) {
  vivviptest::Random random{seed};
  Convolution c;
  vivviptest::make_convolution(NpuConvolutionKind::Standard, 9, 9, 3, 10, 3, 1, 1, 1, random, c);
  JobStatus status = JobStatus::Done;
  const std::vector<uint8_t> got = run_convolution(rig, c, &status);
  const uint32_t bad = vivviptest::mismatches(got, vivviptest::reference(c));
  if (bad) printf("  %s: %u outputs off (%zu outputs, %s; %s)\n", what, bad, got.size(), job_status_name(status), rig.device.gpu().status());
  return bad == 0;
}

void test_refusals() {
  // A GPU (GC2000: the NPU database has no entry without NN cores, so a GPU is "not in the database"), an NPU revision not in it, a dead core: refused with the core powered down again, the FE never started,
  // nothing allocated.
  FakeVivGcBoard::Chip unknown = FakeVivVipBoard::a311d();
  unknown.revision = 0x7199;
  FakeVivGcBoard::Chip dead;
  dead.model = 0;
  dead.revision = 0;
  const struct {
    FakeVivGcBoard::Chip chip;
    DeviceStart expected;
  } cases[] = {{FakeVivVipBoard::gc2000(), DeviceStart::NotInDatabase}, {unknown, DeviceStart::NotInDatabase}, {dead, DeviceStart::NoCore}};
  for (const auto& c : cases) {
    Rig rig(c.chip);
    const DeviceStart s = rig.start();
    CHECK(s == c.expected);
    if (s != c.expected) printf("  start: %s\n", device_start_name(s));
    CHECK(!rig.device.started() && rig.board.gc.starts == 0 && rig.board.gc.resources.all_off());
    CHECK(rig.board.gc.arena.live_device_allocations() == 0 && !rig.board.gc.lines.attached(FakeVivGcBoard::kLine));
    // Nothing works on a device that did not start.
    VivVipBuffer buffer;
    CHECK(rig.device.create_buffer(4096, nullptr, &buffer) == JobStatus::NotStarted && !buffer.valid());
    const uint32_t words[2] = {0, 0};
    CHECK(rig.device.run_stream(ArrayView<const uint32_t>(words), kWait) == JobStatus::NotStarted);
  }
  // No register window.
  Rig rig(FakeVivVipBoard::a311d());
  VivVipDeviceConfig config = rig.board.device_config();
  config.gpu.registers = nullptr;
  CHECK(rig.device.start(config) == DeviceStart::BadConfig);
  // The core clock refusing to start: a power failure, nothing left on, and the next start works.
  rig.board.gc.resources.fail("clock_enable", "core", driver::ResourceStatus::Failed);
  CHECK(rig.start() == DeviceStart::PowerFailed && rig.board.gc.resources.all_off());
  CHECK(rig.start() == DeviceStart::Done && rig.device.started());
  rig.device.stop();
  CHECK(rig.board.gc.resources.all_off() && rig.board.gc.arena.live_device_allocations() == 0);
}

void test_out_of_memory() {
  for (const bool flop : {false, true}) {
    Rig rig(FakeVivVipBoard::imx8mp());
    const uint64_t heap_before = rig.board.gc.arena.live_heap_allocations();
    bool started = false;
    uint32_t n = 0;
    for (; n < 200 && !started; ++n) {
      rig.board.gc.arena.fail_after(n);
      const DeviceStart s = rig.start(true, flop);
      rig.board.gc.arena.clear_failures();
      started = s == DeviceStart::Done;
      if (!started) {
        CHECK(!rig.device.started() && rig.board.gc.resources.all_off() && rig.board.gc.arena.live_device_allocations() == 0);
        CHECK(rig.board.gc.arena.live_heap_allocations() == heap_before);
      }
    }
    CHECK(started && n > 1);
    CHECK(convolution_matches(rig, 7, "after out of memory"));
    // Buffers: every allocation of create_buffer failing leaves nothing behind.
    for (uint32_t i = 0; i < 4; ++i) {
      rig.board.gc.arena.fail_after(i);
      VivVipBuffer buffer;
      const JobStatus s = rig.device.create_buffer(64 * 1024, nullptr, &buffer);
      rig.board.gc.arena.clear_failures();
      if (s == JobStatus::Done) {
        rig.device.destroy_buffer(buffer);
        break;
      }
      CHECK(s == JobStatus::OutOfMemory && !buffer.valid());
    }
    rig.device.stop();
    CHECK(rig.board.gc.arena.live_device_allocations() == 0 && rig.board.gc.arena.live_heap_allocations() == heap_before);
  }
}

void test_convolutions(const FakeVivGcBoard::Chip& chip, const char* name, bool interrupts) {
  Rig rig(chip);
  const DeviceStart s = rig.start(interrupts);
  CHECK(s == DeviceStart::Done);
  if (s != DeviceStart::Done) {
    printf("  %s: start: %s (%s)\n", name, device_start_name(s), rig.device.status());
    return;
  }
  CHECK(rig.device.gpu().interrupt_driven() == interrupts);
  struct Shape {
    NpuConvolutionKind kind;
    uint32_t h, w, c, oc, k, stride, pad_before, pad_after;
    const char* what;
  };
  const Shape shapes[] = {
      {NpuConvolutionKind::Standard, 9, 9, 3, 10, 3, 1, 1, 1, "3x3 same"},
      {NpuConvolutionKind::Standard, 6, 6, 16, 20, 1, 1, 0, 0, "pointwise"},
      {NpuConvolutionKind::Standard, 12, 12, 3, 8, 3, 2, 0, 1, "stride 2"},
      {NpuConvolutionKind::Depthwise, 8, 8, 8, 8, 3, 1, 1, 1, "depthwise"},
      {NpuConvolutionKind::AveragePool, 8, 8, 8, 8, 2, 2, 0, 0, "average pool 2x2"},
  };
  vivviptest::Random random{0x5EED};
  const uint32_t window_end = (kSramWindowBase + rig.device.chip().vip_sram_bytes + 4095u) & ~4095u;
  for (const Shape& shape : shapes) {
    Convolution c;
    vivviptest::make_convolution(shape.kind, shape.h, shape.w, shape.c, shape.oc, shape.k, shape.stride, shape.pad_before, shape.pad_after, random, c);
    VivVipOperation op(rig.board.gc.arena);
    CHECK(op.compile_convolution(c.description, rig.device.chip(), VivVipLoweringOptions()) == CompileError::None);
    VivVipBuffer buffer;
    CHECK(rig.device.create_buffer(op.layout().total, &op, &buffer) == JobStatus::Done);
    // The VIP SRAM window stays free (9.1): every buffer lies above it.
    CHECK(buffer.gpu_address >= window_end);
    CHECK(rig.device.owner_of(buffer.gpu_address) == &op && rig.device.owner_of(buffer.gpu_address + op.layout().total - 1) == &op);
    const VivVipLayout& l = op.layout();
    memcpy(buffer.view().data() + l.input, c.input.data(), c.input.size());
    const uint32_t nn_before = rig.board.nn_jobs, tp_before = rig.board.tp_jobs;
    VivVipJobReport report;
    const JobStatus run = rig.device.run(op, buffer, kWait, &report);
    CHECK(run == JobStatus::Done);
    if (run != JobStatus::Done) printf("  %s %s: %s\n", name, shape.what, job_status_name(run));
    CHECK(rig.board.nn_jobs == nn_before + 1 && rig.board.tp_jobs - tp_before == op.tp_operations());
    const std::vector<uint8_t> got(buffer.view().data() + l.output, buffer.view().data() + l.output + l.output_bytes);
    const uint32_t bad = vivviptest::mismatches(got, vivviptest::reference(c));
    CHECK(bad == 0);
    if (bad) printf("  %s %s: %u outputs off\n", name, shape.what, bad);
    // And again in the same buffer (the descriptors are rewritten, the result is the same).
    CHECK(rig.device.run(op, buffer, kWait) == JobStatus::Done);
    CHECK(vivviptest::mismatches(std::vector<uint8_t>(buffer.view().data() + l.output, buffer.view().data() + l.output + l.output_bytes), got) == 0);
    rig.device.destroy_buffer(buffer);
    CHECK(rig.device.owner_of(l.total ? static_cast<uint32_t>(window_end) : 0) == nullptr);
  }
  // An addition of two 5 x 7 x 3 tensors.
  {
    VivVipOperation op(rig.board.gc.arena);
    const NpuQuantization qa{vivviptest::bits_of(0.03f), 120}, qb{vivviptest::bits_of(0.05f), 90}, qout{vivviptest::bits_of(0.06f), 128};
    CHECK(op.compile_addition(5, 7, 3, qa, qb, qout, false, rig.device.chip()) == CompileError::None);
    VivVipBuffer buffer;
    CHECK(rig.device.create_buffer(op.layout().total, &op, &buffer) == JobStatus::Done);
    std::vector<uint8_t> a(105), b(105), expected(105);
    for (uint8_t& v : a) v = static_cast<uint8_t>(random.next());
    for (uint8_t& v : b) v = static_cast<uint8_t>(random.next());
    memcpy(buffer.view().data() + op.layout().input, a.data(), 105);
    memcpy(buffer.view().data() + op.layout().input + 105, b.data(), 105);
    CHECK(rig.device.run(op, buffer, kWait) == JobStatus::Done);
    CHECK(quantized::add(ArrayView<const uint8_t>(a.data(), 105), qa, ArrayView<const uint8_t>(b.data(), 105), qb,
                         ArrayView<uint8_t>(expected.data(), 105), qout));
    const std::vector<uint8_t> got(buffer.view().data() + op.layout().output, buffer.view().data() + op.layout().output + 105);
    CHECK(vivviptest::mismatches(got, expected) == 0);
    rig.device.destroy_buffer(buffer);
  }
  CHECK(rig.board.model_errors.empty());
  for (const std::string& e : rig.board.model_errors) printf("  model: %s\n", e.c_str());
  CHECK(rig.board.gc.violations().empty());
  for (const std::string& v : rig.board.gc.violations()) printf("  FE: %s\n", v.c_str());
  const VivVipDeviceStatistics stats = rig.device.statistics();
  CHECK(stats.runs == stats.runs_done && stats.runs == 11 && stats.mmu_faults == 0 && stats.failures == 0);
  CHECK(rig.device.busy_us() > 0);
  rig.device.stop();
  CHECK(rig.board.gc.resources.all_off() && rig.board.gc.arena.live_device_allocations() == 0);
}

// A stream that starts an NN job with its descriptor at `descriptor`.
std::vector<uint32_t> nn_stream(uint32_t descriptor) {
  std::vector<uint32_t> words(kOperationStreamWords);
  viv_gc::VivGcCommandWriter writer{ArrayView<uint32_t>(words.data(), words.size())};
  append_nn_job(writer, descriptor, JobOptions());
  append_epilogue(writer);
  words.resize(writer.position());
  return words;
}

void test_failures() {
  Rig rig(FakeVivVipBoard::a311d());
  CHECK(rig.start() == DeviceStart::Done);
  // 1. An unmapped descriptor: an MMU exception with code 2 at that address, the job failed, the core recovered (18 item 13).
  const std::vector<uint32_t> bad = nn_stream(0x00300000);
  VivVipJobReport report;
  CHECK(rig.device.run_stream(ArrayView<const uint32_t>(bad.data(), bad.size()), kWait, &report) == JobStatus::MmuFault);
  CHECK(report.fault.codes[0] == 2 && report.fault.addresses[0] == 0x00300000 && report.fault_owner == nullptr);
  CHECK(rig.board.faults == 1 && rig.device.gpu().statistics().recoveries == 1 && rig.device.statistics().mmu_faults == 1);
  CHECK(convolution_matches(rig, 1, "after the MMU fault"));
  // 2. A descriptor in a buffer whose end runs into an unmapped page: the fault names the address past the buffer.
  {
    int tag = 0;
    VivVipBuffer buffer;
    CHECK(rig.device.create_buffer(4096, &tag, &buffer) == JobStatus::Done);
    const std::vector<uint32_t> edge = nn_stream(buffer.gpu_address + 4096 - 64);
    CHECK(rig.device.run_stream(ArrayView<const uint32_t>(edge.data(), edge.size()), kWait, &report) == JobStatus::MmuFault);
    CHECK(report.fault.addresses[0] == buffer.gpu_address + 4096);
    rig.device.destroy_buffer(buffer);
  }
  CHECK(convolution_matches(rig, 2, "after the second MMU fault"));
  // 3. A hang: the FE stops; the GC core's hang check fails the job and resets the core.
  {
    rig.board.gc.hang = true;
    vivviptest::Random random{3};
    Convolution c;
    vivviptest::make_convolution(NpuConvolutionKind::Standard, 9, 9, 3, 10, 3, 1, 1, 1, random, c);
    JobStatus status = JobStatus::Done;
    (void)run_convolution(rig, c, &status);
    CHECK(status == JobStatus::Hang && rig.device.statistics().hangs == 1);
  }
  CHECK(convolution_matches(rig, 4, "after the hang"));
  // 4. An AXI error during the job: reported, the job's result not trusted.
  {
    rig.board.axi_error_next = true;
    vivviptest::Random random{5};
    Convolution c;
    vivviptest::make_convolution(NpuConvolutionKind::Standard, 9, 9, 3, 10, 3, 1, 1, 1, random, c);
    JobStatus status = JobStatus::Done;
    (void)run_convolution(rig, c, &status, &report);
    CHECK(status == JobStatus::AxiError && report.axi.write_error && report.axi.write_id == 3 && rig.device.statistics().axi_errors == 1);
  }
  CHECK(convolution_matches(rig, 6, "after the AXI error"));
  // 5. Engines still busy after the event (3): the device waits for HI_IDLE_STATE bits 17 and 18.
  rig.board.busy_steps = 20;
  const uint32_t reads_before = rig.board.busy_reads;
  CHECK(convolution_matches(rig, 7, "with busy engines"));
  CHECK(rig.board.busy_reads >= reads_before + 19);
  // ... and engines that never become idle: the run times out.
  rig.board.busy_steps = 0xFFFFFFFFu;
  {
    vivviptest::Random random{8};
    Convolution c;
    vivviptest::make_convolution(NpuConvolutionKind::Standard, 9, 9, 3, 10, 3, 1, 1, 1, random, c);
    VivVipOperation op(rig.board.gc.arena);
    CHECK(op.compile_convolution(c.description, rig.device.chip(), VivVipLoweringOptions()) == CompileError::None);
    VivVipBuffer buffer;
    CHECK(rig.device.create_buffer(op.layout().total, &op, &buffer) == JobStatus::Done);
    CHECK(rig.device.run(op, buffer, 20'000) == JobStatus::TimedOut && rig.device.statistics().timeouts == 1);
    rig.board.busy_steps = 0;
    rig.device.destroy_buffer(buffer);
  }
  CHECK(convolution_matches(rig, 9, "after the timeout"));
  // 6. Bad calls: an uncompiled operation, a buffer too small, a buffer of an earlier start.
  {
    VivVipOperation op(rig.board.gc.arena);
    VivVipBuffer buffer;
    CHECK(rig.device.create_buffer(4096, &op, &buffer) == JobStatus::Done);
    CHECK(rig.device.run(op, buffer, kWait) == JobStatus::NotCompiled);
    vivviptest::Random random{10};
    Convolution c;
    vivviptest::make_convolution(NpuConvolutionKind::Standard, 20, 20, 2, 40, 3, 1, 1, 1, random, c);
    CHECK(op.compile_convolution(c.description, rig.device.chip(), VivVipLoweringOptions()) == CompileError::None);
    CHECK(op.layout().total > 4096 && rig.device.run(op, buffer, kWait) == JobStatus::BadBuffer);
    rig.device.destroy_buffer(buffer);
    CHECK(!buffer.valid());
    CHECK(rig.device.create_buffer(0, &op, &buffer) == JobStatus::BadBuffer);
  }
  CHECK(rig.board.gc.violations().empty());
  for (const std::string& v : rig.board.gc.violations()) printf("  FE: %s\n", v.c_str());
  rig.device.stop();
  CHECK(rig.board.gc.resources.all_off() && rig.board.gc.arena.live_device_allocations() == 0);
}

void test_power() {
  Rig rig(FakeVivVipBoard::a311d());
  CHECK(rig.start() == DeviceStart::Done);
  // Suspend while a job runs: refused (15.2), the job finishes.
  vivviptest::Random random{11};
  Convolution c;
  vivviptest::make_convolution(NpuConvolutionKind::Standard, 9, 9, 3, 10, 3, 1, 1, 1, random, c);
  uint32_t refused = 0, tried = 0;
  rig.board.after_step = [&] {
    ++tried;
    refused += !rig.device.suspend();
  };
  JobStatus status = JobStatus::Failed;
  const std::vector<uint8_t> got = run_convolution(rig, c, &status);
  rig.board.after_step = nullptr;
  CHECK(status == JobStatus::Done && tried > 0 && refused == tried);
  CHECK(vivviptest::mismatches(got, vivviptest::reference(c)) == 0);
  // Idle: suspended; work is refused until resume().
  CHECK(rig.device.suspend());
  CHECK(!rig.device.gpu().powered());
  (void)run_convolution(rig, c, &status);
  CHECK(status == JobStatus::Suspended);
  CHECK(rig.device.resume());
  CHECK(convolution_matches(rig, 11, "after resume"));
  // Runtime suspend (the GC core's 200 ms autosuspend, 15.2) and the next job powering it again.
  rig.board.gc.clock.delay_us(400'000);
  rig.device.gpu().poll();
  CHECK(rig.device.gpu().runtime_suspended());
  CHECK(convolution_matches(rig, 12, "after the runtime suspend"));
  rig.device.stop();
  CHECK(rig.board.gc.resources.all_off());
}

void test_flop_reset() {
  // The A311D has no stored jobs: the option does nothing.
  {
    Rig rig(FakeVivVipBoard::a311d());
    CHECK(rig.start(true, true) == DeviceStart::Done && !rig.device.has_flop_reset());
    CHECK(rig.device.statistics().flop_resets == 0 && rig.board.unmodelled == 0);
    rig.device.stop();
  }
  Rig rig(FakeVivVipBoard::imx8mp());
  CHECK(rig.start(true, true) == DeviceStart::Done && rig.device.has_flop_reset());
  // At the end of start(): one NN job and three TP jobs, from the flop-reset buffer (16.3 item 3).
  CHECK(rig.board.unmodelled == 4 && rig.board.nn_descriptors.size() == 1 && rig.board.tp_descriptors.size() == 3);
  CHECK(rig.device.owner_of(rig.board.nn_descriptors[0]) == rig.device.flop_owner());
  CHECK(rig.board.tp_descriptors[1] - rig.board.tp_descriptors[0] == 128);
  VivVipDeviceStatistics stats = rig.device.statistics();
  // (The engine models do not execute the stored jobs, so their outputs never match: counted, not a failure.)
  CHECK(stats.flop_resets == 1 && stats.flop_reset_failures == 0 && stats.flop_reset_mismatches == 1);
  // Not before every job: only after an initialisation.
  CHECK(convolution_matches(rig, 20, "i.MX 8M Plus with the flop reset"));
  CHECK(rig.device.statistics().flop_resets == 1 && rig.board.unmodelled == 4);
  // After a recovery (a hang), before the next job.
  rig.board.gc.hang = true;
  {
    vivviptest::Random random{21};
    Convolution c;
    vivviptest::make_convolution(NpuConvolutionKind::Standard, 9, 9, 3, 10, 3, 1, 1, 1, random, c);
    JobStatus status = JobStatus::Done;
    (void)run_convolution(rig, c, &status);
    CHECK(status == JobStatus::Hang);
  }
  CHECK(convolution_matches(rig, 22, "after the hang, with the flop reset"));
  CHECK(rig.device.statistics().flop_resets == 2 && rig.board.unmodelled == 8);
  // After a runtime resume.
  rig.board.gc.clock.delay_us(400'000);
  rig.device.gpu().poll();
  CHECK(rig.device.gpu().runtime_suspended());
  CHECK(convolution_matches(rig, 23, "after the runtime resume, with the flop reset"));
  CHECK(rig.device.statistics().flop_resets == 3);
  // After a system resume.
  CHECK(rig.device.suspend() && rig.device.resume());
  CHECK(rig.device.statistics().flop_resets == 4);
  // On request.
  CHECK(rig.device.flop_reset() && rig.device.statistics().flop_resets == 5);
  rig.device.stop();
  CHECK(rig.board.gc.resources.all_off() && rig.board.gc.arena.live_device_allocations() == 0);
}

void test_adapter() {
  Rig rig(FakeVivVipBoard::a311d());
  CHECK(rig.start() == DeviceStart::Done);
  {
    VivVipNpu npu(rig.device, rig.board.gc.arena);
    CHECK(npu.initialize() && npu.quantized_in_hardware() && !npu.computes_in_hardware() && npu.compute_units() == 8);
    vivviptest::Random random{30};
    // Kept convolutions in hardware.
    Convolution a, b;
    vivviptest::make_convolution(NpuConvolutionKind::Standard, 9, 9, 3, 10, 3, 1, 1, 1, random, a);
    vivviptest::make_convolution(NpuConvolutionKind::Depthwise, 8, 8, 8, 8, 3, 1, 1, 1, random, b);
    const INeuralProcessingUnit::ConvolutionId ia = npu.keep_convolution(a.description), ib = npu.keep_convolution(b.description);
    CHECK(ia && ib && ia != ib && npu.kept_in_hardware(ia) && npu.kept_in_hardware(ib));
    // The caller's tensors may change after keep_convolution(): the unit keeps its own copy.
    std::vector<uint8_t> expected_a = vivviptest::reference(a);
    a.weights.assign(a.weights.size(), 0);
    a.bias.assign(a.bias.size(), 0);
    std::vector<uint8_t> out(expected_a.size());
    CHECK(npu.run_convolution(ia, ArrayView<const uint8_t>(a.input.data(), a.input.size()), ArrayView<uint8_t>(out.data(), out.size())));
    CHECK(vivviptest::mismatches(out, expected_a) == 0);
    const std::vector<uint8_t> expected_b = vivviptest::reference(b);
    out.assign(expected_b.size(), 0);
    CHECK(npu.run_convolution(ib, ArrayView<const uint8_t>(b.input.data(), b.input.size()), ArrayView<uint8_t>(out.data(), out.size())));
    CHECK(vivviptest::mismatches(out, expected_b) == 0);
    CHECK(npu.hardware_runs() == 2 && npu.cpu_runs() == 0);
    // Short views are refused, unknown ids too.
    CHECK(!npu.run_convolution(ib, ArrayView<const uint8_t>(b.input.data(), b.input.size() - 1), ArrayView<uint8_t>(out.data(), out.size())));
    CHECK(!npu.run_convolution(999, ArrayView<const uint8_t>(b.input.data(), b.input.size()), ArrayView<uint8_t>(out.data(), out.size())));
    // A job that fails is computed on the CPU: the caller gets a correct result.
    rig.board.gc.hang = true;
    CHECK(npu.run_convolution(ib, ArrayView<const uint8_t>(b.input.data(), b.input.size()), ArrayView<uint8_t>(out.data(), out.size())));
    CHECK(vivviptest::mismatches(out, expected_b) == 0 && npu.failed_jobs() == 1 && npu.cpu_runs() == 1);
    CHECK(npu.last_failure().status == JobStatus::Hang && npu.quantized_in_hardware());
    // A convolution the compiler refuses (a 9 x 9 kernel, wider than the descriptor's kernel field allows on this core is not needed:
    // a 2 x 2 kernel with stride 3 has no lowering) is kept and computed on the CPU.
    Convolution r;
    vivviptest::make_convolution(NpuConvolutionKind::Standard, 9, 9, 2, 4, 2, 3, 0, 0, random, r);
    const INeuralProcessingUnit::ConvolutionId ir = npu.keep_convolution(r.description);
    CHECK(ir != 0);
    const std::vector<uint8_t> expected_r = vivviptest::reference(r);
    out.assign(expected_r.size(), 0);
    CHECK(npu.run_convolution(ir, ArrayView<const uint8_t>(r.input.data(), r.input.size()), ArrayView<uint8_t>(out.data(), out.size())));
    CHECK(vivviptest::mismatches(out, expected_r) == 0);
    if (!npu.kept_in_hardware(ir)) {
      CHECK(npu.last_refusal() != CompileError::None);
      printf("  refused: %s\n", compile_error_name(npu.last_refusal()));
    }
    npu.drop_convolution(ir);
    npu.drop_convolution(ia);
    CHECK(!npu.kept_in_hardware(ia));
    // Flat additions: planes of up to 1024 columns, the tail padded with the zero points.
    const NpuQuantization qa{vivviptest::bits_of(0.03f), 120}, qb{vivviptest::bits_of(0.05f), 90}, qout{vivviptest::bits_of(0.06f), 128};
    for (const uint32_t n : {1u, 3u, 1000u, 1025u, 5000u, 70'000u}) {
      std::vector<uint8_t> x(n), y(n), got(n), expected(n);
      for (uint8_t& v : x) v = static_cast<uint8_t>(random.next());
      for (uint8_t& v : y) v = static_cast<uint8_t>(random.next());
      const uint64_t before = npu.hardware_runs();
      CHECK(npu.add_quantized(ArrayView<const uint8_t>(x.data(), n), qa, ArrayView<const uint8_t>(y.data(), n), qb, ArrayView<uint8_t>(got.data(), n), qout));
      CHECK(quantized::add(ArrayView<const uint8_t>(x.data(), n), qa, ArrayView<const uint8_t>(y.data(), n), qb, ArrayView<uint8_t>(expected.data(), n), qout));
      CHECK(vivviptest::mismatches(got, expected) == 0);
      CHECK(npu.hardware_runs() == before + 1);
      // Again with the same shape: the compiled addition is reused.
      CHECK(npu.add_quantized(ArrayView<const uint8_t>(x.data(), n), qa, ArrayView<const uint8_t>(y.data(), n), qb, ArrayView<uint8_t>(got.data(), n), qout));
      CHECK(vivviptest::mismatches(got, expected) == 0);
    }
    uint32_t h = 0, w = 0, c = 0;
    CHECK(VivVipNpu::addition_shape(1025, &h, &w, &c) && w == 1024 && h == 2 && c == 1);
    CHECK(VivVipNpu::addition_shape(1024ull * 8191 + 1, &h, &w, &c) && c == 2 && h * uint64_t{w} * c >= 1024ull * 8191 + 1 && h <= 8191);
    CHECK(!VivVipNpu::addition_shape(0, &h, &w, &c) && !VivVipNpu::addition_shape(1024ull * 8191 * 64 + 1, &h, &w, &c));
    CHECK(!npu.add_quantized(ArrayView<const uint8_t>(), qa, ArrayView<const uint8_t>(), qb, ArrayView<uint8_t>(out.data(), 4), qout));
    // Three failures in a row: the hardware path is given up, the results stay correct.
    out.assign(expected_b.size(), 0);
    for (uint32_t i = 0; i < 3; ++i) {
      rig.board.gc.hang = true;
      const bool ran = npu.run_convolution(ib, ArrayView<const uint8_t>(b.input.data(), b.input.size()), ArrayView<uint8_t>(out.data(), out.size()));
      CHECK(ran);
      if (!ran) printf("  failure %u: %s, %s\n", i, job_status_name(npu.last_failure().status), rig.device.gpu().status());
      CHECK(vivviptest::mismatches(out, expected_b) == 0);
    }
    CHECK(!npu.quantized_in_hardware());
    const uint64_t hardware = npu.hardware_runs();
    CHECK(npu.run_convolution(ib, ArrayView<const uint8_t>(b.input.data(), b.input.size()), ArrayView<uint8_t>(out.data(), out.size())));
    CHECK(npu.hardware_runs() == hardware && vivviptest::mismatches(out, expected_b) == 0);
    // Matrix work goes to the fallback, of which there is none here.
    int8_t m[4] = {};
    int32_t sums[4] = {};
    CHECK(!npu.matmul_i8(ArrayView<const int8_t>(m, 4), ArrayView<const int8_t>(m, 4), ArrayView<int32_t>(sums, 4), 2, 2, 1));
    CHECK(npu.keep_matrix(ArrayView<const int8_t>(m, 4), 2, 2) == 0);
  }
  // The adapter gave everything back.
  CHECK(rig.device.statistics().runs > 0);
  rig.device.stop();
  CHECK(rig.board.gc.resources.all_off() && rig.board.gc.arena.live_device_allocations() == 0);
}

void test_adapter_restart() {
  // The device stopped and started under the adapter: the kept convolution and the compiled addition map new buffers and keep running
  // in hardware (their old mappings went with the old session).
  Rig rig(FakeVivVipBoard::a311d());
  CHECK(rig.start() == DeviceStart::Done);
  {
    VivVipNpu npu(rig.device, rig.board.gc.arena);
    CHECK(npu.initialize());
    vivviptest::Random random{31};
    Convolution a;
    vivviptest::make_convolution(NpuConvolutionKind::Standard, 9, 9, 3, 10, 3, 1, 1, 1, random, a);
    const INeuralProcessingUnit::ConvolutionId ia = npu.keep_convolution(a.description);
    CHECK(ia && npu.kept_in_hardware(ia));
    const std::vector<uint8_t> expected = vivviptest::reference(a);
    std::vector<uint8_t> out(expected.size());
    const NpuQuantization q{vivviptest::bits_of(0.04f), 100};
    std::vector<uint8_t> x(500), y(500), sum(500), sum_expected(500);
    for (uint8_t& v : x) v = static_cast<uint8_t>(random.next());
    for (uint8_t& v : y) v = static_cast<uint8_t>(random.next());
    CHECK(quantized::add(ArrayView<const uint8_t>(x.data(), 500), q, ArrayView<const uint8_t>(y.data(), 500), q,
                         ArrayView<uint8_t>(sum_expected.data(), 500), q));
    for (uint32_t round = 0; round < 2; ++round) {
      if (round == 1) {
        rig.device.stop();
        CHECK(rig.start() == DeviceStart::Done);
      }
      const uint64_t before = npu.hardware_runs();
      CHECK(npu.run_convolution(ia, ArrayView<const uint8_t>(a.input.data(), a.input.size()), ArrayView<uint8_t>(out.data(), out.size())));
      CHECK(vivviptest::mismatches(out, expected) == 0);
      CHECK(npu.add_quantized(ArrayView<const uint8_t>(x.data(), 500), q, ArrayView<const uint8_t>(y.data(), 500), q,
                              ArrayView<uint8_t>(sum.data(), 500), q));
      CHECK(vivviptest::mismatches(sum, sum_expected) == 0);
      CHECK(npu.hardware_runs() == before + 2 && npu.failed_jobs() == 0);
    }
  }
  rig.device.stop();
  CHECK(rig.board.gc.resources.all_off() && rig.board.gc.arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_refusals();
  test_out_of_memory();
  test_convolutions(FakeVivVipBoard::a311d(), "A311D", true);
  test_convolutions(FakeVivVipBoard::imx8mp(), "i.MX 8M Plus", true);
  test_convolutions(FakeVivVipBoard::a311d(), "A311D polled", false);
  test_failures();
  test_power();
  test_flop_reset();
  test_adapter();
  test_adapter_restart();
  if (g_failed) {
    printf("VivVipDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivVipDeviceTest: all passed\n");
  return 0;
}
