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

// EthosUDevice (D1-D5) on the board of tests/FakeEthosUBoard.hpp. Built twice by the manifest: EthosUDeviceTest with real threads
// (tests/HostThreads.cpp: the completion thread and the housekeeping thread run), EthosUDevicePumpTest without (tests/KernelStubs.cpp: every completion,
// timeout and autosuspend happens in poll(), which wait() calls). The cases are the same; only the threaded build also runs the case with several
// submitting threads.
//
// Covered: the start sequence (power domain, clocks, reset) and its failure at every step and at every allocation with nothing left on; jobs from
// NPU_OP_STOP alone and a DMA copy (byte-exact, through the model), the cache maintenance around them (clean before the start, invalidate of the written
// regions only, before the fence); the submit refusals (validator, region checks, unreachable buffers, queue full, out of memory); error bits recovered by
// a soft reset at once and the queue going on; the 500 ms timeout with the progress test (a moving stream is extended, a stuck one power-cycled), the
// recovery failing and the device given up; NPU_OP_IRQ not ending a job; polling without a line; autosuspend after 50 ms and the reset at resume, a
// resume that fails; resources the platform cannot switch; no resource control; suspend()/resume(); stop() with jobs queued; the PMU totals across a
// power cycle; the SRAM zeroed at every power-up.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeEthosUBoard.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUDevice.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUMemory.hpp"

using namespace hardware;
using namespace hardware::ethos_u;
using namespace drivertest;
using Kind = FakeEthosUNpu::Kind;
using Status = driver::ResourceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kWait = 2'000'000;

ConstByteView view_of(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

driver::DmaBuffer region_buffer(FakeEthosUBoard& board, uint64_t bytes) {
  driver::DmaBuffer buffer;
  if (allocate_region_buffer(board.arena, board.product(), bytes, buffer) != MemoryError::None) abort();
  return buffer;
}

EthosUJobHandle submit_ok(EthosUDevice& device, const std::vector<uint8_t>& stream, const driver::DmaBuffer* r0 = nullptr, const driver::DmaBuffer* r1 = nullptr) {
  EthosUJob job;
  job.stream = view_of(stream);
  job.regions[0] = r0;
  job.regions[1] = r1;
  EthosUJobHandle handle;
  EthosUSubmitDetail detail;
  const JobError error = device.submit(job, &handle, &detail);
  if (error != JobError::None) printf("  submit: %s (%s, %s)\n", job_error_name(error), stream_error_name(detail.check.error), submit_error_name(detail.regions));
  return handle;
}

void expect_clean(FakeEthosUBoard& board) {
  const std::vector<std::string> violations = board.npu.violations();
  for (const std::string& v : violations) printf("  violation: %s\n", v.c_str());
  CHECK(violations.empty());
  CHECK(board.sram_window.violations().empty());
  CHECK(board.resources.unbalanced == 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------- life cycle

void test_start_and_stop() {
  FakeEthosUBoard board;
  const uint64_t heap = board.arena.live_heap_allocations(), device_memory = board.arena.live_device_allocations();
  {
    EthosUDevice device;
    CHECK(device.start(board.config()) == EthosUDevice::StartError::None);
    CHECK(device.started() && device.powered() && device.interrupt_driven() && !device.clocks_assumed());
    CHECK(device.identity().product == Product::U65 && device.pmu_counters() == 4);
    CHECK(board.npu_powered());
    // 7.1 step 3 then step 4: domain, clocks, then the reset (RESET written after the last enable).
    CHECK(board.log.in_order({"power_on npu@4a900000 ", "clock_enable npu@4a900000 core", "clock_enable npu@4a900000 apb", "ethosu w 0xc 0x3"}));
    CHECK(board.lines.attached(FakeEthosUBoard::kLine) == 1);
    CHECK(device.start(board.config()) == EthosUDevice::StartError::BadConfig);   // already started
    device.stop();
    CHECK(!device.started() && !device.powered());
    CHECK(board.resources.all_off() && !board.npu_powered());
    CHECK(board.lines.attached(FakeEthosUBoard::kLine) == 0);
    // 7.3: the power-down writes power_q_enable before the clocks go.
    CHECK(board.log.in_order({"ethosu w 0x8 0xc", "clock_disable npu@4a900000 apb", "clock_disable npu@4a900000 core", "power_off npu@4a900000 "}));
    device.stop();   // idempotent
  }
  CHECK(board.arena.live_heap_allocations() == heap && board.arena.live_device_allocations() == device_memory);
  expect_clean(board);
}

void test_start_failures() {
  struct Case {
    const char* call;
    const char* resource;
    const char* step;
  };
  const Case cases[] = {{"power_on", "", "power domain"}, {"clock_enable", "core", "core clock"}, {"clock_enable", "apb", "apb clock"}};
  for (const Case& c : cases) {
    FakeEthosUBoard board;
    board.resources.fail(c.call, c.resource, Status::Failed);
    EthosUDevice device;
    CHECK(device.start(board.config()) == EthosUDevice::StartError::NoPower);
    CHECK(strcmp(device.failed_step(), c.step) == 0);
    CHECK(device.resource_status() == Status::Failed);
    CHECK(board.resources.all_off() && board.lines.total_attached() == 0 && !device.started());
    CHECK(board.npu.starts() == 0);
    expect_clean(board);
  }
  {
    FakeEthosUBoard board;
    board.npu.reset_never_completes = true;   // 7.2 step 2: 1 s, then the failure
    EthosUDevice device;
    CHECK(device.start(board.config()) == EthosUDevice::StartError::NoDevice);
    CHECK(strcmp(device.failed_step(), "reset") == 0 && device.core_error() == CoreError::ResetTimeout);
    CHECK(board.time.total_delay_us() >= kResetTimeoutUs);
    CHECK(board.resources.all_off() && board.lines.total_attached() == 0);
  }
  {
    FakeEthosUBoard board;
    board.set_absent(true);   // all-ones with power on
    EthosUDevice device;
    CHECK(device.start(board.config()) == EthosUDevice::StartError::NoDevice);
    CHECK(device.core_error() == CoreError::NoAnswer);
    CHECK(board.resources.all_off() && board.lines.total_attached() == 0);
  }
  {
    FakeEthosUBoard board;
    board.npu.por_privileged = false;
    board.npu.host_privileged = false;   // the RESET write cannot raise the privilege: PROT shows user level
    EthosUDevice device;
    CHECK(device.start(board.config()) == EthosUDevice::StartError::NoDevice && device.core_error() == CoreError::Protection);
    CHECK(board.resources.all_off());
  }
  {
    FakeEthosUBoard board;
    EthosUDevice device;
    EthosUDevice::Config config = board.config();
    config.registers = nullptr;
    CHECK(device.start(config) == EthosUDevice::StartError::BadConfig);
    config = board.config();
    config.device = nullptr;   // resources without the device they name
    CHECK(device.start(config) == EthosUDevice::StartError::BadConfig);
    EthosUSram empty;
    config = board.config();
    config.sram = &empty;
    CHECK(device.start(config) == EthosUDevice::StartError::BadConfig);
    CHECK(board.resources.all_off() && board.lines.total_attached() == 0);
  }
  // Memory running out at every allocation of start().
  for (uint32_t n = 0;; ++n) {
    FakeEthosUBoard board;
    const uint64_t heap = board.arena.live_heap_allocations(), device_memory = board.arena.live_device_allocations();
    EthosUDevice device;
    board.arena.fail_after(n);
    const EthosUDevice::StartError error = device.start(board.config());
    board.arena.clear_failures();
    if (error == EthosUDevice::StartError::None) {
      CHECK(n >= 2);   // the core and the validator
      device.stop();
      CHECK(board.arena.live_heap_allocations() == heap && board.arena.live_device_allocations() == device_memory);
      break;
    }
    CHECK(error == EthosUDevice::StartError::OutOfMemory);
    CHECK(strcmp(device.failed_step(), "memory") == 0);
    CHECK(board.resources.all_off() && board.lines.total_attached() == 0);
    CHECK(board.arena.live_heap_allocations() == heap && board.arena.live_device_allocations() == device_memory);
    if (n > 16) {
      CHECK(false);
      break;
    }
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------- jobs

void test_jobs() {
  FakeEthosUBoard board;
  EthosUDevice device;
  CHECK(device.start(board.config()) == EthosUDevice::StartError::None);

  // 18 item 4: NPU_OP_STOP alone.
  const std::vector<uint8_t> stop = FakeEthosUBoard::stop_stream();
  EthosUJobHandle first = submit_ok(device, stop);
  CHECK(first.fence != 0);
  CHECK(device.wait(first, kWait) == driver::FenceStatus::Done);
  CHECK(device.job_failure(first) == JobFailure::None);
  CHECK(board.npu.starts() == 1);

  // 18 item 5: a DMA copy from region 0 to region 1.
  driver::DmaBuffer source = region_buffer(board, 4096), target = region_buffer(board, 8192);
  for (uint32_t i = 0; i < 256; ++i) source.view()[64 + i] = static_cast<uint8_t>(i * 7 + 1);
  const std::vector<uint8_t> dma = board.dma_stream(0, 64, 1, 512, 256);
  EthosUJobHandle copy = submit_ok(device, dma, &source, &target);
  CHECK(device.wait(copy, kWait) == driver::FenceStatus::Done);
  CHECK(board.npu.dma_copies() == 1);
  bool same = true;
  for (uint32_t i = 0; i < 256; ++i) same &= target.view()[512 + i] == source.view()[64 + i];
  CHECK(same);
  CHECK(target.view()[511] == 0 && target.view()[768] == 0);
  // Clean of both buffers before the start; invalidate of the written region only, after it.
  CHECK(board.cache.cleaned(source.bus(), source.size()) == 1 && board.cache.cleaned(target.bus(), target.size()) == 1);
  CHECK(board.cache.invalidated(target.bus(), target.size()) == 1 && board.cache.invalidated(source.bus(), source.size()) == 0);
  CHECK(board.log.in_order({EthosUCacheRecorder::line("clean", target.bus(), target.size()), "ethosu w 0x8 0x1",
                            EthosUCacheRecorder::line("invalidate", target.bus(), target.size())}));
  // BASEP of the two regions, low then high, before QBASE (10.1).
  const uint32_t lo0 = static_cast<uint32_t>(source.bus()), lo1 = static_cast<uint32_t>(target.bus());
  CHECK(board.log.in_order({"ethosu w 0x80 " + hex(lo0), "ethosu w 0x84 " + hex(source.bus() >> 32), "ethosu w 0x88 " + hex(lo1)}));

  // The fence numbers follow the queue; several jobs in a row.
  EthosUJobHandle handles[5];
  for (EthosUJobHandle& h : handles) h = submit_ok(device, stop);
  for (const EthosUJobHandle& h : handles) CHECK(device.wait(h, kWait) == driver::FenceStatus::Done);
  for (uint32_t i = 1; i < 5; ++i) CHECK(handles[i].fence == handles[i - 1].fence + 1);
  const EthosUStatistics s = device.statistics();
  CHECK(s.jobs_done == 7 && s.jobs_failed == 0 && s.power_ups == 1);
  CHECK(device.wait(EthosUJobHandle{}, 0) == driver::FenceStatus::Failed);
  CHECK(device.wait(EthosUJobHandle{999}, 0) == driver::FenceStatus::Failed);   // never handed out
  device.stop();
  CHECK(board.resources.all_off());
  expect_clean(board);
}

void test_submit_refusals() {
  FakeEthosUBoard board;
  EthosUDevice device;
  EthosUJob job;
  EthosUJobHandle handle;
  EthosUSubmitDetail detail;
  const std::vector<uint8_t> stop = FakeEthosUBoard::stop_stream();
  job.stream = view_of(stop);
  CHECK(device.submit(job, &handle, &detail) == JobError::Stopped);   // not started
  CHECK(device.start(board.config()) == EthosUDevice::StartError::None);
  job.stream = ConstByteView();
  CHECK(device.submit(job, &handle, &detail) == JobError::BadStream && detail.check.error == StreamError::BadLength && handle.fence == 0);
  const std::vector<uint8_t> odd = {0x00, 0x00, 0xFF, 0xFF, 0x00};
  job.stream = view_of(odd);
  CHECK(device.submit(job, &handle, &detail) == JobError::BadStream && detail.check.error == StreamError::BadLength);
  const std::vector<uint8_t> no_stop = FakeEthosUBoard::bytes_of({0x00000001u});   // NPU_OP_IRQ alone
  job.stream = view_of(no_stop);
  CHECK(device.submit(job, &handle, &detail) == JobError::BadStream && detail.check.error == StreamError::MissingStop);
  const std::vector<uint8_t> branch = FakeEthosUBoard::bytes_of({0x00004100u, 0u, 0xFFFF0000u});
  job.stream = view_of(branch);
  CHECK(device.submit(job, &handle, &detail) == JobError::BadStream);

  driver::DmaBuffer source = region_buffer(board, 4096), target = region_buffer(board, 4096), small = region_buffer(board, 4096);
  const uint64_t device_memory = board.arena.live_device_allocations();   // nothing a refusal allocates stays
  const std::vector<uint8_t> dma = board.dma_stream(0, 0, 1, 0, 4096);
  job = EthosUJob{};
  job.stream = view_of(dma);
  job.regions[0] = &source;
  CHECK(device.submit(job, &handle, &detail) == JobError::BadRegions && detail.regions == SubmitError::MissingBuffer && detail.region == 1);
  job.regions[1] = &target;
  job.regions[3] = &small;
  CHECK(device.submit(job, &handle, &detail) == JobError::BadRegions && detail.regions == SubmitError::UnusedBuffer && detail.region == 3);
  job.regions[3] = nullptr;
  const std::vector<uint8_t> too_far = board.dma_stream(0, 0, 1, 16, 4096);
  job.stream = view_of(too_far);
  CHECK(device.submit(job, &handle, &detail) == JobError::BadRegions && detail.regions == SubmitError::BufferTooSmall && detail.region == 1);
  // The stream inside a region's buffer (17: a command stream bound to a region).
  for (uint64_t i = 0; i < dma.size(); ++i) source.view()[i] = dma[i];
  job.stream = ConstByteView(source.view().data(), dma.size());
  CHECK(device.submit(job, &handle, &detail) == JobError::BadRegions && detail.regions == SubmitError::StreamAsRegion && detail.region == 0);
  job.stream = view_of(dma);
  job.sram_bytes = 4096;   // the board has no SRAM bound
  CHECK(device.submit(job, &handle, &detail) == JobError::BadRegions && detail.regions == SubmitError::SramTooLarge);
  job.sram_bytes = 0;
  driver::DmaBuffer empty;
  job.regions[1] = &empty;
  CHECK(device.submit(job, &handle, &detail) == JobError::Unreachable);
  job.regions[1] = &target;
  // Out of memory for the stream's copy.
  board.arena.fail_after(0);
  CHECK(device.submit(job, &handle, &detail) == JobError::OutOfMemory);
  board.arena.clear_failures();
  CHECK(board.arena.live_device_allocations() == device_memory);
  CHECK(board.npu.starts() == 0);

  // Queue full: the first job hangs on the hardware, kJobQueueDepth jobs fill the queue.
  board.npu.hang = true;
  job = EthosUJob{};
  job.stream = view_of(stop);
  std::vector<EthosUJobHandle> queued;
  for (uint32_t i = 0; i < kJobQueueDepth; ++i) {
    CHECK(device.submit(job, &handle) == JobError::None);
    queued.push_back(handle);
  }
  CHECK(device.submit(job, &handle) == JobError::QueueFull && handle.fence == 0);
  board.npu.hang = false;
  board.time.advance(kJobTimeoutUs + 1);   // the hung one times out, the rest run
  for (const EthosUJobHandle& h : queued) CHECK(device.wait(h, kWait) != driver::FenceStatus::TimedOut);
  CHECK(device.job_failure(queued[0]) == JobFailure::Timeout);
  for (uint32_t i = 1; i < queued.size(); ++i) CHECK(device.wait(queued[i], 0) == driver::FenceStatus::Done);
  device.stop();
  CHECK(board.resources.all_off());
  expect_clean(board);
}

// ---------------------------------------------------------------------------------------------------------------------------- errors and hangs

void test_error_bits() {
  struct Case {
    Kind kind;
    uint32_t bits;
    bool parse_error;
  };
  const Case cases[] = {{Kind::U65, status::kEccFault, false}, {Kind::U65, status::kWeightDecoderFault, false}, {Kind::U85, status::kBranchFault, false},
                        {Kind::U65, 0, true}};
  for (const Case& c : cases) {
    FakeEthosUBoard board(c.kind);
    EthosUDevice device;
    CHECK(device.start(board.config()) == EthosUDevice::StartError::None);
    const uint32_t resets = board.npu.resets();
    board.npu.fault_bits = c.bits;
    if (c.parse_error) board.npu.parse_error_at = 0;
    const std::vector<uint8_t> stop = FakeEthosUBoard::stop_stream();
    const EthosUJobHandle bad = submit_ok(device, stop);
    CHECK(device.wait(bad, kWait) == driver::FenceStatus::Failed);
    uint32_t seen = 0;
    CHECK(device.job_failure(bad, &seen) == JobFailure::ErrorBits);
    CHECK((seen & (c.parse_error ? status::kParseError : c.bits)) != 0);
    // D3: the soft reset at once, not a power cycle.
    CHECK(board.npu.resets() == resets + 1 && board.power_cycles() == 0);
    CHECK(device.statistics().error_resets == 1 && device.statistics().recoveries == 0);
    board.npu.fault_bits = 0;
    board.npu.parse_error_at = UINT32_MAX;
    const EthosUJobHandle good = submit_ok(device, stop);
    CHECK(device.wait(good, kWait) == driver::FenceStatus::Done);
    device.stop();
    expect_clean(board);
  }
  // A bus error on the DMA (the target region's base outside device memory is not reachable here: a source the model cannot read instead).
  {
    FakeEthosUBoard board;
    EthosUDevice device;
    CHECK(device.start(board.config()) == EthosUDevice::StartError::None);
    driver::DmaBuffer source = region_buffer(board, 4096), target = region_buffer(board, 4096);
    const std::vector<uint8_t> dma = board.dma_stream(0, 0, 1, 0, 4096);
    board.npu.memory_ok = [](uint64_t, uint64_t) { return false; };
    const EthosUJobHandle bad = submit_ok(device, dma, &source, &target);
    CHECK(device.wait(bad, kWait) == driver::FenceStatus::Failed);
    uint32_t seen = 0;
    CHECK(device.job_failure(bad, &seen) == JobFailure::ErrorBits && (seen & status::kBusError));
    CHECK(board.cache.invalidated(target.bus(), target.size()) == 1);   // the written region, whatever the outcome
    device.stop();
  }
}

void test_timeout() {
  FakeEthosUBoard board;
  EthosUDevice device;
  CHECK(device.start(board.config()) == EthosUDevice::StartError::None);
  const std::vector<uint8_t> stop = FakeEthosUBoard::stop_stream();
  board.npu.hang = true;
  const EthosUJobHandle hung = submit_ok(device, stop);
  const EthosUJobHandle behind = submit_ok(device, stop);
  board.npu.hang = false;   // (the next start runs normally)
  board.time.advance(kJobTimeoutUs + 1);
  CHECK(device.wait(hung, kWait) == driver::FenceStatus::Failed);
  CHECK(device.job_failure(hung) == JobFailure::Timeout);
  CHECK(device.wait(behind, kWait) == driver::FenceStatus::Done);   // 15.2: the jobs behind it run normally
  const EthosUStatistics s = device.statistics();
  CHECK(s.jobs_timed_out == 1 && s.recoveries == 1 && s.extensions == 0);
  CHECK(board.power_cycles() == 1);   // the power cycle of 15.2 step 3
  CHECK(s.hang_offset == 0 && s.hang_word == 0xFFFF0000u);
  device.stop();
  CHECK(board.resources.all_off());
  expect_clean(board);
}

void test_timeout_moving() {
  FakeEthosUBoard board;
  EthosUDevice device;
  CHECK(device.start(board.config()) == EthosUDevice::StartError::None);
  const std::vector<uint8_t> stop = FakeEthosUBoard::stop_stream();
  board.npu.hang = true;
  board.npu.hang_moving = true;   // QREAD moves: 15.2 step 2 keeps waiting
  const EthosUJobHandle job = submit_ok(device, stop);
  board.time.advance(kJobTimeoutUs + 1);
  device.poll();
  CHECK(device.wait(job, 0) == driver::FenceStatus::TimedOut);
  CHECK(device.statistics().extensions >= 1 && device.statistics().jobs_timed_out == 0);
  board.npu.hang_moving = false;   // now it is stuck
  board.time.advance(kJobTimeoutUs + 1);
  CHECK(device.wait(job, kWait) == driver::FenceStatus::Failed);
  CHECK(device.job_failure(job) == JobFailure::Timeout);
  device.stop();
  expect_clean(board);
}

void test_recovery_fails() {
  FakeEthosUBoard board;
  EthosUDevice device;
  CHECK(device.start(board.config()) == EthosUDevice::StartError::None);
  const std::vector<uint8_t> stop = FakeEthosUBoard::stop_stream();
  board.npu.hang = true;
  const EthosUJobHandle hung = submit_ok(device, stop);
  const EthosUJobHandle behind = submit_ok(device, stop);
  board.resources.fail("clock_enable", "core", Status::Timeout, false);   // the power cycle cannot bring the clock back
  board.time.advance(kJobTimeoutUs + 1);
  CHECK(device.wait(hung, kWait) == driver::FenceStatus::Failed);
  CHECK(device.wait(behind, kWait) == driver::FenceStatus::Failed);
  CHECK(device.job_failure(behind) == JobFailure::PowerFailed);
  CHECK(device.broken() && strcmp(device.failed_step(), "core clock") == 0);
  EthosUJob job;
  job.stream = view_of(stop);
  EthosUJobHandle handle;
  CHECK(device.submit(job, &handle) == JobError::Broken);
  device.stop();
  board.resources.clear_failures();
  CHECK(board.resources.all_off());
  expect_clean(board);
}

void test_irq_op_and_polling() {
  for (const bool attach : {true, false}) {
    FakeEthosUBoard board;
    board.lines.refuse_attach = !attach;
    EthosUDevice device;
    CHECK(device.start(board.config()) == EthosUDevice::StartError::None);
    CHECK(device.interrupt_driven() == attach);
    // NPU_OP_IRQ in the middle (10.3): an interrupt that is not the end of the job. The model pauses there until run().
    const std::vector<uint8_t> stream = FakeEthosUBoard::bytes_of({0x00010001u, 0xFFFF0000u});
    const EthosUJobHandle job = submit_ok(device, stream);
    device.poll();
    CHECK(device.wait(job, 20'000) == driver::FenceStatus::TimedOut);
    for (uint32_t i = 0; i < 1000 && device.statistics().irq_events == 0; ++i) {
      device.poll();
      std::this_thread::yield();
    }
    CHECK(device.statistics().irq_events == 1);
    CHECK(board.npu.run());
    CHECK(device.wait(job, kWait) == driver::FenceStatus::Done);
    if (!attach) CHECK(board.lines.raised(FakeEthosUBoard::kLine) == 0);
    device.stop();
    expect_clean(board);
  }
}

// ----------------------------------------------------------------------------------------------------------------------------------------- power

void test_autosuspend() {
  FakeEthosUBoard board;
  EthosUDevice device;
  CHECK(device.start(board.config(true, true)) == EthosUDevice::StartError::None);
  CHECK(device.sram_bytes() == FakeEthosUBoard::kSramBytes);
  const std::vector<uint8_t> stop = FakeEthosUBoard::stop_stream();
  CHECK(device.wait(submit_ok(device, stop), kWait) == driver::FenceStatus::Done);
  board.time.advance(kAutosuspendUs - 1000);
  device.poll();
  CHECK(device.powered());
  board.time.advance(2000);
  device.poll();
  CHECK(!device.powered() && board.resources.all_off() && !board.npu_powered());
  // The next job brings power back and runs the reset (15.1) with the SRAM zeroed again.
  board.sram_window.fill(0x5A);
  const uint32_t resets = board.npu.resets();
  CHECK(device.wait(submit_ok(device, stop), kWait) == driver::FenceStatus::Done);
  CHECK(board.npu.resets() > resets && board.sram_window.all_zero());
  CHECK(device.statistics().power_ups == 2 && device.statistics().power_downs == 1);
  // A resume that fails: the job fails, the clocks are off again, the next job works.
  board.time.advance(kAutosuspendUs + 1);
  device.poll();
  CHECK(!device.powered());
  board.resources.fail("clock_enable", "apb", Status::Failed);
  const EthosUJobHandle failed = submit_ok(device, stop);
  CHECK(device.wait(failed, kWait) == driver::FenceStatus::Failed && device.job_failure(failed) == JobFailure::PowerFailed);
  CHECK(board.resources.all_off());
  CHECK(device.wait(submit_ok(device, stop), kWait) == driver::FenceStatus::Done);
  device.stop();
  CHECK(board.resources.all_off());
  expect_clean(board);
}

void test_resources_not_switchable() {
  {
    // The platform cannot switch the core clock: taken as on, the others are still switched.
    FakeEthosUBoard board;
    board.resources.fail("clock_enable", "core", Status::Unsupported, false);
    board.resources.observer = nullptr;
    board.npu.set_dead(false);
    EthosUDevice device;
    CHECK(device.start(board.config()) == EthosUDevice::StartError::None);
    CHECK(device.clocks_assumed());
    CHECK(board.resources.enable_count(board.device, "core") == 0 && board.resources.enable_count(board.device, "apb") == 1);
    CHECK(device.wait(submit_ok(device, FakeEthosUBoard::stop_stream()), kWait) == driver::FenceStatus::Done);
    board.time.advance(kAutosuspendUs + 1);
    device.poll();
    CHECK(!device.powered() && board.resources.all_off());
    device.stop();
    CHECK(board.resources.unbalanced == 0);
  }
  {
    // No resource control at all: the firmware's clocks, never switched; no autosuspend.
    FakeEthosUBoard board;
    board.npu.set_dead(false);
    EthosUDevice device;
    CHECK(device.start(board.config(false)) == EthosUDevice::StartError::None);
    CHECK(device.clocks_assumed());
    CHECK(device.wait(submit_ok(device, FakeEthosUBoard::stop_stream()), kWait) == driver::FenceStatus::Done);
    board.time.advance(10 * kAutosuspendUs);
    device.poll();
    CHECK(device.powered());
    device.stop();
    CHECK(!board.log.contains("clock_enable npu@4a900000 core"));
    expect_clean(board);
  }
}

void test_suspend_resume() {
  FakeEthosUBoard board;
  EthosUDevice device;
  CHECK(device.start(board.config()) == EthosUDevice::StartError::None);
  const std::vector<uint8_t> stop = FakeEthosUBoard::stop_stream();
  board.npu.hang = true;
  const EthosUJobHandle hung = submit_ok(device, stop);
  board.npu.hang = false;
  const EthosUJobHandle behind = submit_ok(device, stop);
  // suspend() waits for the queue: the hung job runs into its timeout on the way (the waits move the clock), the other finishes.
  if (!device.threaded()) CHECK(device.suspend());
  else {
    std::atomic<bool> done{false};
    std::thread advancer([&] {
      while (!done.load()) {
        board.time.advance(10'000);
        std::this_thread::sleep_for(std::chrono::microseconds(200));
      }
    });
    CHECK(device.suspend());
    done.store(true);
    advancer.join();
  }
  CHECK(device.wait(hung, 0) == driver::FenceStatus::Failed && device.wait(behind, 0) == driver::FenceStatus::Done);
  CHECK(!device.powered() && board.resources.all_off());
  EthosUJob job;
  job.stream = view_of(stop);
  EthosUJobHandle handle;
  CHECK(device.submit(job, &handle) == JobError::Stopped);
  device.resume();
  CHECK(device.submit(job, &handle) == JobError::None);
  CHECK(device.wait(handle, kWait) == driver::FenceStatus::Done);
  CHECK(device.powered());
  CHECK(device.suspend());
  CHECK(device.suspend());   // twice: nothing to do
  device.resume();
  device.stop();
  CHECK(board.resources.all_off());
  expect_clean(board);
}

void test_stop_with_jobs() {
  FakeEthosUBoard board;
  EthosUDevice device;
  CHECK(device.start(board.config()) == EthosUDevice::StartError::None);
  const uint64_t device_memory = board.arena.live_device_allocations();
  const std::vector<uint8_t> stop = FakeEthosUBoard::stop_stream();
  board.npu.hang = true;
  EthosUJobHandle handles[3];
  for (EthosUJobHandle& h : handles) h = submit_ok(device, stop);
  CHECK(board.arena.live_device_allocations() == device_memory + 3);   // the stream copies
  device.stop();
  for (const EthosUJobHandle& h : handles) {
    CHECK(device.wait(h, 0) == driver::FenceStatus::Failed);
    CHECK(device.job_failure(h) == JobFailure::Stopped);
  }
  CHECK(board.arena.live_device_allocations() == device_memory);
  CHECK(board.resources.all_off() && board.lines.total_attached() == 0);
  expect_clean(board);
}

void test_counters_across_power() {
  FakeEthosUBoard board;
  EthosUDevice device;
  CHECK(device.start(board.config()) == EthosUDevice::StartError::None);
  PmuCounterSet set;
  set.count = 1;
  set.events[0] = 0x11;
  CHECK(device.count_events(set) == PmuError::None);
  board.npu.tick(100, 5);
  board.time.advance(kAutosuspendUs + 1);
  device.poll();
  CHECK(!device.powered());   // the counts were collected before the power went
  CHECK(device.wait(submit_ok(device, FakeEthosUBoard::stop_stream()), kWait) == driver::FenceStatus::Done);
  CHECK(board.npu.event_type(0) == 0x11);   // re-programmed after the reset
  board.npu.tick(50, 3);
  uint64_t events[1] = {};
  uint64_t cycles = 0;
  device.counter_totals(events, 1, &cycles);
  CHECK(events[0] == 8 && cycles == 150);
  set.count = 9;
  CHECK(device.count_events(set) == PmuError::TooManyCounters);
  device.stop_counting();
  device.stop();
  expect_clean(board);
}

// --------------------------------------------------------------------------------------------------------------------------------------- threads

void test_threads() {
  FakeEthosUBoard board;
  EthosUDevice device;
  CHECK(device.start(board.config()) == EthosUDevice::StartError::None);
  if (!device.threaded()) {
    device.stop();
    return;
  }
  std::atomic<uint32_t> done{0}, failed{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      driver::DmaBuffer source, target;
      if (allocate_region_buffer(board.arena, board.product(), 4096, source) != MemoryError::None ||
          allocate_region_buffer(board.arena, board.product(), 4096, target) != MemoryError::None) {
        failed.fetch_add(1);
        return;
      }
      const std::vector<uint8_t> dma = board.dma_stream(0, 0, 1, 0, 256);
      for (uint32_t round = 0; round < 25; ++round) {
        for (uint32_t i = 0; i < 256; ++i) source.view()[i] = static_cast<uint8_t>(t * 31 + round + i);
        EthosUJob job;
        job.stream = view_of(dma);
        job.regions[0] = &source;
        job.regions[1] = &target;
        EthosUJobHandle handle;
        JobError error;
        while ((error = device.submit(job, &handle)) == JobError::QueueFull) std::this_thread::yield();
        if (error != JobError::None || device.wait(handle, kWait) != driver::FenceStatus::Done) {
          failed.fetch_add(1);
          continue;
        }
        bool same = true;
        for (uint32_t i = 0; i < 256; ++i) same &= target.view()[i] == source.view()[i];
        (same ? done : failed).fetch_add(1);
      }
    });
  }
  for (std::thread& thread : threads) {
    device.poll();
    thread.join();
  }
  CHECK(done.load() == 100 && failed.load() == 0);
  CHECK(device.statistics().jobs_done == 100);
  device.stop();
  expect_clean(board);
}

}  // namespace

#ifdef ETHOSU_DEVICE_PUMP
constexpr const char* kTestName = "EthosUDevicePumpTest";
#else
constexpr const char* kTestName = "EthosUDeviceTest";
#endif

int main() {
  test_start_and_stop();
  test_start_failures();
  test_jobs();
  test_submit_refusals();
  test_error_bits();
  test_timeout();
  test_timeout_moving();
  test_recovery_fails();
  test_irq_op_and_polling();
  test_autosuspend();
  test_resources_not_switchable();
  test_suspend_resume();
  test_stop_with_jobs();
  test_counters_across_power();
  test_threads();
  if (g_failed) {
    printf("%s: %d failed\n", kTestName, g_failed);
    return 1;
  }
  printf("%s: all passed\n", kTestName);
  return 0;
}
