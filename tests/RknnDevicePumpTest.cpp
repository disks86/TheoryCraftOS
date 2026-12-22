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

// Host test of the RKNN unit where no thread can be started (early boot; here tests/KernelStubs.cpp, whose kernel::spawn answers nullptr): completions,
// timeouts and the idle power-down are then done by RknnDevice::poll(), which wait() calls while it waits on the time source. The board is that of
// tests/FakeRknnBoard.hpp with its virtual clock; nothing here sleeps.
//
// Run: tests/run_host_tests.sh RknnDevicePumpTest
#include <stdint.h>
#include <stdio.h>
#include "FakeRknnBoard.hpp"

using namespace hardware;
using namespace hardware::rknn;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void expect_clean_at(FakeRknnBoard& board, int line) {
  if (board.violations() == 0) return;
  printf("FAILED line %d: the device models report violations:\n", line);
  board.dump_violations();
  ++g_failed;
  board.clear_violations();
}
#define expect_clean(board) expect_clean_at(board, __LINE__)

uint32_t tasks_started(FakeRknnBoard& board) { return board.core[0]->tasks_started() + board.core[1]->tasks_started() + board.core[2]->tasks_started(); }

uint32_t run_case(INeuralProcessingUnit& npu, const RknnCase& test) {
  if (!test.valid) return 256;
  const INeuralProcessingUnit::ConvolutionId id = npu.keep_convolution(test.c);
  if (id == 0) return 256;
  std::vector<uint8_t> result(test.expected.size(), 0xEE);
  const bool ran = npu.run_convolution(id, test.input_view(), ArrayView<uint8_t>(result.data(), result.size()));
  npu.drop_convolution(id);
  return ran ? rknn_difference(result, test.expected) : 256;
}

void test_registry(bool interrupts) {
  FakeRknnBoard board;
  board.lines.refuse_attach = !interrupts;
  const uint64_t heap_before = board.arena.live_heap_allocations();
  driver::DriverRegistry registry;
  register_rknn(registry);
  {
    driver::DriverHost host(registry, board.services());
    const driver::DriverHost::Started started = host.start_platform_devices(board.bus);
    CHECK(started.matched == 3 && started.started == 3);
    CHECK(host.instance(0) && std::string(host.instance(0)->status()) == (interrupts ? "running: 3 of 3 cores, version 0x00010311, interrupts" : "running: 3 of 3 cores, version 0x00010311, polled"));
    CHECK(board.resources.all_off());
    INeuralProcessingUnit* npu = host.neural_processing_unit();
    CHECK(npu && npu->quantized_in_hardware());
    if (npu) {
      using K = NpuConvolutionKind;
      const uint64_t clock_before = board.time.now_us();
      CHECK(run_case(*npu, make_rknn_case("1x1", K::Standard, 8, 8, 16, 32, 1, 1, 1, 1, 0, 0, 0, 0, 1)) <= 1);
      CHECK(run_case(*npu, make_rknn_case("3x3 stride 2 padded", K::Standard, 17, 17, 16, 24, 3, 3, 2, 2, 1, 1, 1, 1, 2)) <= 1);
      CHECK(run_case(*npu, make_rknn_case("depthwise", K::Depthwise, 14, 14, 32, 32, 3, 3, 1, 1, 1, 1, 1, 1, 3)) <= 1);
      CHECK(run_case(*npu, make_rknn_case("raw", K::Standard, 20, 20, 1, 8, 3, 3, 1, 1, 0, 0, 0, 0, 4)) <= 1);
      CHECK(run_case(*npu, make_rknn_case("pool", K::AveragePool, 9, 9, 16, 16, 3, 3, 1, 1, 0, 0, 0, 0, 5)) <= 1);
      CHECK(run_case(*npu, make_rknn_case("split, weights reused", K::Standard, 96, 96, 64, 16, 3, 3, 1, 1, 1, 1, 1, 1, 6)) <= 1);
      CHECK(run_case(*npu, make_rknn_case("split, one job per task", K::Standard, 120, 120, 48, 8, 1, 1, 1, 1, 0, 0, 0, 0, 7)) <= 1);
      CHECK(tasks_started(board) == 5 + 2 + 6);
      CHECK(board.time.now_us() - clock_before < 10'000);   // (nothing waited for a timeout)
      uint8_t a[100], b[100], out[100], expected[100];
      for (uint32_t i = 0; i < 100; ++i) a[i] = static_cast<uint8_t>(i * 2), b[i] = static_cast<uint8_t>(255 - i);
      const NpuQuantization q{rknn_float_bits(0.05f), 128}, qout{rknn_float_bits(0.08f), 120};
      CHECK(quantized::add(ArrayView<const uint8_t>(a, 100), q, ArrayView<const uint8_t>(b, 100), q, ArrayView<uint8_t>(expected, 100), qout));
      CHECK(npu->add_quantized(ArrayView<const uint8_t>(a, 100), q, ArrayView<const uint8_t>(b, 100), q, ArrayView<uint8_t>(out, 100), qout));
      CHECK(rknn_difference(std::vector<uint8_t>(out, out + 100), std::vector<uint8_t>(expected, expected + 100)) <= 1);
      CHECK(tasks_started(board) == 14);
      CHECK(host.suspend_all() == 3 && board.resources.all_off() && host.resume_all() == 3);
      CHECK(run_case(*npu, make_rknn_case("1x1", K::Standard, 8, 8, 16, 32, 1, 1, 1, 1, 0, 0, 0, 0, 8)) <= 1);
    }
    expect_clean(board);
  }   // (the host stops its instances)
  CHECK(board.resources.all_off() && board.resources.unbalanced == 0 && board.lines.total_attached() == 0);
  CHECK(board.arena.live_device_allocations() == 0 && board.arena.live_heap_allocations() == heap_before);
  expect_clean(board);
}

void test_device(bool interrupts) {
  FakeRknnBoard board;
  board.lines.refuse_attach = !interrupts;
  RknnDevice device;
  CHECK(device.start(board.device_config()) == RknnDevice::StartError::None);
  CHECK(!device.threaded() && device.interrupt_driven(0) == interrupts && device.working_cores() == 3);
  RknnHandJob job(board.arena);
  CHECK(job.build(device, 900));
  RknnJobHandle handle;

  // A job that is done by the time wait() looks.
  CHECK(device.submit(job.job(1), &handle) == SubmitError::None);
  CHECK(device.wait(handle, 0) == driver::FenceStatus::Done && job.difference() <= 1);
  CHECK(device.statistics(1).jobs_done == 1 && !board.iommu[1]->paging());

  // A job that completes while wait() waits: wait() passes the time on the time source and looks again.
  job.clear_output();
  board.core[1]->hold_completions(true);
  CHECK(device.submit(job.job(1), &handle) == SubmitError::None);
  uint64_t before = board.time.now_us();
  CHECK(device.wait(handle, 5000) == driver::FenceStatus::TimedOut && board.time.now_us() - before >= 5000 && board.time.now_us() - before < 6000);
  board.time.at(2500, [&] { (void)board.core[1]->finish_pending(); });
  before = board.time.now_us();
  CHECK(device.wait(handle, 1'000'000) == driver::FenceStatus::Done && job.difference() <= 1);
  CHECK(board.time.now_us() - before >= 2500 && board.time.now_us() - before < 3500);
  board.core[1]->hold_completions(false);
  expect_clean(board);

  // A task that hangs: wait() itself finds the timeout, resets the core and reports the failure; the job queued behind it then runs.
  board.core[2]->hang_next(1);
  RknnJobHandle queued;
  CHECK(device.submit(job.job(2), &handle) == SubmitError::None && device.submit(job.job(2), &queued) == SubmitError::None);
  before = board.time.now_us();
  CHECK(device.wait(handle, 2'000'000) == driver::FenceStatus::Failed);
  CHECK(board.time.now_us() - before >= kJobTimeoutUs && board.time.now_us() - before < kJobTimeoutUs + 2000);
  CHECK(board.core[2]->resets() == 1 && board.reset_mistakes == 0 && device.statistics(2).jobs_timed_out == 1);
  CHECK(device.wait(queued, 1000) == driver::FenceStatus::Done && job.difference() <= 1);
  expect_clean(board);   // (cutting the hung task off with the reset is not something the models object to)

  // Idle for 50 ms: poll() takes the power away; the next job brings it back.
  for (int32_t c = 1; c <= 2; ++c) CHECK(device.submit(job.job(c), &handle) == SubmitError::None && device.wait(handle, 1000) == driver::FenceStatus::Done);
  CHECK(device.core_powered(1) && device.core_powered(2));
  board.time.advance(kAutosuspendUs - 1);
  device.poll();
  CHECK(device.core_powered(1));
  board.time.advance(1);
  device.poll();
  CHECK(!device.core_powered(0) && !device.core_powered(1) && !device.core_powered(2) && board.resources.all_off());
  board.core[1]->spurious_interrupt();   // (the line pulled while the core has no clock)
  CHECK(device.submit(job.job(1), &handle) == SubmitError::None && device.wait(handle, 1000) == driver::FenceStatus::Done && device.core_powered(1));
  CHECK(device.statistics(1).power_ups == 3 && device.statistics(1).power_downs == 2);
  expect_clean(board);

  // System sleep with a hung job, and wake.
  board.core[0]->hang_next(1);
  CHECK(device.submit(job.job(0), &handle) == SubmitError::None);
  CHECK(device.suspend() && board.resources.all_off() && device.wait(handle, 0) == driver::FenceStatus::Failed);
  CHECK(device.submit(job.job(0), &handle) == SubmitError::Stopped);
  device.resume();
  CHECK(device.submit(job.job(0), &handle) == SubmitError::None && device.wait(handle, 1000) == driver::FenceStatus::Done && job.difference() <= 1);
  expect_clean(board);

  // A full queue empties through poll().
  board.core[0]->hold_completions(true);
  RknnJobHandle handles[kJobQueueDepth];
  for (RknnJobHandle& h : handles) CHECK(device.submit(job.job(0), &h) == SubmitError::None);
  CHECK(device.submit(job.job(0), &handle) == SubmitError::QueueFull);
  for (RknnJobHandle& h : handles) {
    CHECK(board.core[0]->finish_pending());
    CHECK(device.wait(h, 1000) == driver::FenceStatus::Done);
  }
  board.core[0]->hold_completions(false);
  expect_clean(board);

  // stop() with jobs waiting.
  board.core[1]->hold_completions(true);
  RknnJobHandle left[3];
  for (RknnJobHandle& h : left) CHECK(device.submit(job.job(1), &h) == SubmitError::None);
  job.destroy(device);
  device.stop();
  for (RknnJobHandle& h : left) CHECK(device.wait(h, 0) == driver::FenceStatus::Failed);
  CHECK(board.resources.all_off() && board.resources.unbalanced == 0 && board.arena.live_device_allocations() == 0 && board.lines.total_attached() == 0);
}

}  // namespace

int main() {
  test_registry(true);
  test_registry(false);
  test_device(true);
  test_device(false);
  if (g_failed) {
    printf("RknnDevicePumpTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("RknnDevicePumpTest: all passed\n");
  return 0;
}
