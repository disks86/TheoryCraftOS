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

// Host test of the RKNN unit as a whole (src/Hardware/NeuralProcessingUnit/Rockchip/Rknn: RknnCore, RknnDevice, RknnNpu, RknnRegistration) on the test
// board of tests/FakeRknnBoard.hpp, with real threads: the life cycle through the driver registry, the exact register writes of a task start, convolutions
// and additions end to end against the CPU reference, three cores at once, polling without interrupts, and the failure paths.
//
// Every run that is expected to succeed must leave no violation in any device model (expect_clean()). The models are an independent reading of
// docs/Hardware/Rockchip/RknnNpu.md, not the hardware: see their headers for what they assume.
//
// Run: tests/run_host_tests.sh RknnDeviceTest
#include <stdint.h>
#include <stdio.h>
#include <chrono>
#include <functional>
#include <thread>
#include "FakeRknnBoard.hpp"

using namespace hardware;
using namespace hardware::rknn;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

bool eventually(const std::function<bool()>& condition, uint32_t milliseconds = 5000) {
  for (uint32_t i = 0; i < milliseconds * 4; ++i) {
    if (condition()) return true;
    std::this_thread::sleep_for(std::chrono::microseconds(250));
  }
  return condition();
}

// Lets the board's clock run (5 ms of it every 200 us) while a test waits for something the driver times.
struct TimePump {
  explicit TimePump(FakeDriverTime& time) : time_(time), thread_([this] {
    while (running_.load()) {
      time_.advance(5000);
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
  }) {}
  ~TimePump() {
    running_.store(false);
    thread_.join();
  }
  FakeDriverTime& time_;
  std::atomic<bool> running_{true};
  std::thread thread_;
};

void expect_clean_at(FakeRknnBoard& board, int line) {
  if (board.violations() == 0) return;
  printf("FAILED line %d: the device models report violations:\n", line);
  board.dump_violations();
  ++g_failed;
  board.clear_violations();
}
#define expect_clean(board) expect_clean_at(board, __LINE__)

// After an induced failure: what the device models noted must be exactly of the expected kinds (every violation contains one of `kinds`, and every kind
// was seen at least once; no kinds: nothing may have been noted). Then the notes are cleared, so that the next expect_clean() speaks of what follows.
void expect_only_at(FakeRknnBoard& board, int line, const std::vector<std::string>& kinds) {
  std::vector<std::string> all;
  for (uint32_t c = 0; c < FakeRknnBoard::kCores; ++c) {
    for (const std::string& v : board.core[c]->violations()) all.push_back("core" + std::to_string(c) + ": " + v);
    for (const std::string& v : board.iommu[c]->violations()) all.push_back(v);
  }
  std::vector<bool> seen(kinds.size(), false);
  bool ok = board.reset_mistakes.load() == 0;
  for (const std::string& v : all) {
    bool expected = false;
    for (size_t k = 0; k < kinds.size(); ++k) {
      if (v.find(kinds[k]) != std::string::npos) expected = seen[k] = true;
    }
    ok &= expected;
  }
  for (const bool s : seen) ok &= s;
  if (!ok) {
    printf("FAILED line %d: the device models' violations are not exactly the expected kinds (%zu noted):\n", line, all.size());
    for (const std::string& v : all) printf("  %s\n", v.c_str());
    for (size_t k = 0; k < kinds.size(); ++k) printf("  expected kind%s: %s\n", seen[k] ? "" : " (NOT seen)", kinds[k].c_str());
    if (board.reset_mistakes.load()) printf("  board: %u reset lines not pulsed together\n", board.reset_mistakes.load());
    ++g_failed;
  }
  board.clear_violations();
}
#define expect_only(board, ...) expect_only_at(board, __LINE__, std::vector<std::string>{__VA_ARGS__})

// Waits until the cores in `mask` have lost their power for being idle, clocks and domain given back. The clock is moved at every look: a core notes when
// it became idle just after it signalled its job's fence, which may be after a single move; and it reads as not powered a moment before its clocks and
// its domain are released.
bool cores_idle_off(FakeRknnBoard& board, RknnDevice& device, uint32_t mask = 7) {
  return eventually([&] {
    board.time.advance(kAutosuspendUs);
    bool off = true;
    for (uint32_t c = 0; c < 3; ++c)
      if ((mask >> c) & 1) off &= !device.core_powered(c) && !board.core[c]->powered();
    return off && (mask != 7 || board.resources.all_off());
  });
}

// Device memory in use that is not the address space's own page tables (those stay until the device stops): the buffers.
uint64_t buffers_live(FakeRknnBoard& board, RknnDevice& device) {
  return board.arena.live_device_allocations() - (device.address_space() ? device.address_space()->table_count() : 0);
}

// Ends a fail_after() and says whether its limit was not reached: an allocation of the failing kind still works, so no allocation of the operation that
// ran under it failed. (At the limit exactly the operation got through too, but that cannot be told apart here: the walk goes one step further.)
bool limit_not_reached(DmaArena& arena, bool device_only) {
  void* const probe = device_only ? arena.allocate_dma(4096, 4096) : arena.allocate(16);
  arena.clear_failures();
  if (probe) arena.deallocate(probe);
  return probe != nullptr;
}

uint32_t tasks_started(FakeRknnBoard& board) { return board.core[0]->tasks_started() + board.core[1]->tasks_started() + board.core[2]->tasks_started(); }

// Keeps, runs and drops one convolution on `npu`; the largest difference from the CPU's result (256: it did not run).
uint32_t run_case(INeuralProcessingUnit& npu, const RknnCase& test, uint32_t runs = 1) {
  if (!test.valid) return 256;
  const INeuralProcessingUnit::ConvolutionId id = npu.keep_convolution(test.c);
  if (id == 0) return 256;
  uint32_t most = 0;
  for (uint32_t i = 0; i < runs; ++i) {
    std::vector<uint8_t> result(test.expected.size(), 0xEE);
    if (!npu.run_convolution(id, test.input_view(), ArrayView<uint8_t>(result.data(), result.size()))) most = 256;
    const uint32_t d = rknn_difference(result, test.expected);
    most = d > most ? d : most;
  }
  npu.drop_convolution(id);
  return most;
}

std::vector<RknnCase> all_cases() {
  using K = NpuConvolutionKind;
  std::vector<RknnCase> cases;
  cases.push_back(make_rknn_case("1x1", K::Standard, 8, 8, 16, 32, 1, 1, 1, 1, 0, 0, 0, 0, 1));
  cases.push_back(make_rknn_case("3x3 stride 2 padded", K::Standard, 17, 17, 16, 24, 3, 3, 2, 2, 1, 1, 1, 1, 2));
  cases.push_back(make_rknn_case("3x3 same", K::Standard, 12, 12, 32, 16, 3, 3, 1, 1, 1, 1, 1, 1, 3));
  cases.push_back(make_rknn_case("depthwise 3x3", K::Depthwise, 14, 14, 32, 32, 3, 3, 1, 1, 1, 1, 1, 1, 4));
  cases.push_back(make_rknn_case("depthwise stride 2", K::Depthwise, 15, 15, 48, 48, 3, 3, 2, 2, 0, 0, 0, 0, 5));
  cases.push_back(make_rknn_case("raw single channel", K::Standard, 20, 20, 1, 8, 3, 3, 1, 1, 0, 0, 0, 0, 6));
  cases.push_back(make_rknn_case("raw single channel stride 2 padded", K::Standard, 21, 21, 1, 16, 3, 3, 2, 2, 1, 1, 1, 1, 7));
  cases.push_back(make_rknn_case("average pool 3x3", K::AveragePool, 9, 9, 16, 16, 3, 3, 1, 1, 0, 0, 0, 0, 8));
  cases.push_back(make_rknn_case("average pool 7x7 global", K::AveragePool, 7, 7, 40, 40, 7, 7, 1, 1, 0, 0, 0, 0, 9));
  cases.push_back(make_rknn_case("odd channels 3 to 5", K::Standard, 10, 10, 3, 5, 3, 3, 1, 1, 0, 0, 0, 0, 10));
  cases.push_back(make_rknn_case("odd channels 17 to 33", K::Standard, 9, 9, 17, 33, 1, 1, 1, 1, 0, 0, 0, 0, 11));
  cases.push_back(make_rknn_case("odd depthwise 19", K::Depthwise, 9, 9, 19, 19, 3, 3, 1, 1, 1, 1, 1, 1, 12));
  cases.push_back(make_rknn_case("non-square input", K::Standard, 6, 22, 16, 16, 3, 3, 1, 1, 1, 1, 1, 1, 13));
  cases.push_back(make_rknn_case("non-square input tall", K::Standard, 23, 5, 8, 12, 1, 1, 1, 1, 0, 0, 0, 0, 14));
  cases.push_back(make_rknn_case("non-square kernel 1x3", K::Standard, 10, 12, 16, 16, 1, 3, 1, 1, 0, 0, 1, 1, 15));
  cases.push_back(make_rknn_case("non-square kernel 5x3", K::Standard, 11, 13, 8, 8, 5, 3, 1, 1, 2, 2, 1, 1, 16));
  cases.push_back(make_rknn_case("uneven padding", K::Standard, 16, 16, 16, 8, 3, 3, 2, 2, 0, 1, 0, 1, 17));
  cases.push_back(make_rknn_case("split into tasks", K::Standard, 96, 96, 64, 16, 3, 3, 1, 1, 1, 1, 1, 1, 18));
  cases.push_back(make_rknn_case("split depthwise", K::Depthwise, 112, 112, 96, 96, 3, 3, 2, 2, 0, 1, 0, 1, 19));
  cases.push_back(make_rknn_case("split 1x1 wide", K::Standard, 120, 120, 48, 8, 1, 1, 1, 1, 0, 0, 0, 0, 20));
  return cases;
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------
// The life cycle through the registry, as the kernel runs it.
void test_registry_life_cycle() {
  FakeRknnBoard board;
  CHECK(board.built && board.node[0] && board.node[1] && board.node[2]);
  const uint64_t heap_before = board.arena.live_heap_allocations();
  driver::DriverRegistry registry;
  register_rknn(registry);
  CHECK(registry.count() == 1);
  {
    driver::DriverHost host(registry, board.services());
    const driver::DriverHost::Started started = host.start_platform_devices(board.bus);
    CHECK(started.matched == 3 && started.started == 3 && host.count() == 3);
    driver::IDriverInstance* device = host.instance(0);
    CHECK(device && std::string(device->name()) == "Rockchip RKNN NPU");
    CHECK(device && std::string(device->status()) == "running: 3 of 3 cores, version 0x00010311, interrupts");
    if (device) printf("  status: %s\n", device->status());
    CHECK(host.instance(1) && std::string(host.instance(1)->name()) == "RKNN NPU core 1" && std::string(host.instance(1)->status()) == "core 1 of rknn");
    CHECK(host.instance(2) && std::string(host.instance(2)->name()) == "RKNN NPU core 2" && std::string(host.instance(2)->status()) == "core 2 of rknn");
    CHECK(host.instance(1) && !host.instance(1)->neural_processing_unit() && host.instance(2) && !host.instance(2)->neural_processing_unit());
    // 7.1: each core was powered, asked for its version and powered down again, in the documented order.
    CHECK(board.resources.all_off() && board.resources.unbalanced == 0);
    for (uint32_t c = 0; c < 3; ++c) {
      const std::string n = std::string(board.node[c]->name.c_str());
      CHECK(board.log.in_order({"power_on " + n + " ", "clock_enable " + n + " aclk", "clock_enable " + n + " hclk", "clock_enable " + n + " npu", "clock_enable " + n + " pclk",
                                "clock_disable " + n + " pclk", "clock_disable " + n + " npu", "clock_disable " + n + " hclk", "clock_disable " + n + " aclk", "power_off " + n + " "}));
      CHECK(board.lines.attached(board.line[c]) == 2);   // the core's routine and its IOMMU's
      CHECK(board.core[c]->tasks_started() == 0 && !board.core[c]->powered());
    }
    INeuralProcessingUnit* npu = host.neural_processing_unit();
    CHECK(npu && npu == device->neural_processing_unit() && host.neural_processing_unit(1) == nullptr);
    if (npu) {
      CHECK(std::string(npu->name()) == "Rockchip RKNN NPU" && npu->compute_units() == 3 && npu->memory_bytes() == 0);
      CHECK(!npu->computes_in_hardware() && npu->quantized_in_hardware() && npu->keep_matrix(ArrayView<const int8_t>(), 1, 1) == 0);
      const RknnCase test = make_rknn_case("3x3", NpuConvolutionKind::Standard, 12, 12, 16, 16, 3, 3, 1, 1, 1, 1, 1, 1, 77);
      CHECK(run_case(*npu, test, 3) <= 1);
      CHECK(tasks_started(board) == 3);
      CHECK(npu->busy_us() == 0);   // (the board's clock stood still)
      // System sleep and wake.
      CHECK(host.suspend_all() == 3 && board.resources.all_off());
      CHECK(std::string(device->status()) == "suspended");
      CHECK(host.resume_all() == 3 && host.count() == 3);
      CHECK(run_case(*npu, test) <= 1 && tasks_started(board) == 4);
    }
    expect_clean(board);
    host.stop_all();
    CHECK(board.resources.all_off() && board.resources.unbalanced == 0 && board.lines.total_attached() == 0);
    for (uint32_t c = 0; c < 3; ++c) CHECK(!board.iommu[c]->paging() && board.iommu[c]->programmed_identically());
  }
  CHECK(board.arena.live_device_allocations() == 0 && board.arena.live_heap_allocations() == heap_before);
  expect_clean(board);

  // One core disabled in the tree: the device is the first enabled node, and takes the two that are left.
  {
    FakeRknnBoard two(0b110);
    driver::DriverHost host(registry, two.services());
    const driver::DriverHost::Started started = host.start_platform_devices(two.bus);
    CHECK(started.matched == 2 && started.started == 2 && host.count() == 2);
    CHECK(host.instance(0) && std::string(host.instance(0)->status()) == "running: 2 of 2 cores, version 0x00010311, interrupts");
    CHECK(host.instance(1) && std::string(host.instance(1)->name()) == "RKNN NPU core 2");
    INeuralProcessingUnit* npu = host.neural_processing_unit();
    CHECK(npu && npu->compute_units() == 2);
    const RknnCase test = make_rknn_case("1x1", NpuConvolutionKind::Standard, 6, 6, 16, 16, 1, 1, 1, 1, 0, 0, 0, 0, 78);
    if (npu) CHECK(run_case(*npu, test, 4) <= 1);
    CHECK(two.core[0]->tasks_started() == 0 && two.core[1]->tasks_started() + two.core[2]->tasks_started() == 4);
    CHECK(two.core[0]->accesses().empty());   // a disabled core is never touched
    expect_clean(two);
  }

  // Nothing answers: the device does not start, nothing stays on, and the other nodes do not start either.
  {
    FakeRknnBoard dead;
    for (uint32_t c = 0; c < 3; ++c) dead.core[c]->set_version(0xFFFFFFFF, 0xFFFFFFFF);
    const uint64_t before = dead.arena.live_heap_allocations();
    driver::DriverHost host(registry, dead.services());
    const driver::DriverHost::Started started = host.start_platform_devices(dead.bus);
    CHECK(started.matched == 3 && started.started == 0 && host.count() == 0 && host.neural_processing_unit() == nullptr);
    CHECK(dead.resources.all_off() && dead.resources.unbalanced == 0 && dead.lines.total_attached() == 0);
    CHECK(dead.arena.live_device_allocations() == 0 && dead.arena.live_heap_allocations() == before);
    expect_clean(dead);
  }
  // The platform has no interrupts for the unit: it runs polled, and says so.
  {
    FakeRknnBoard polled;
    polled.lines.refuse_attach = true;
    driver::DriverHost host(registry, polled.services());
    CHECK(host.start_platform_devices(polled.bus).started == 3);
    CHECK(host.instance(0) && std::string(host.instance(0)->status()) == "running: 3 of 3 cores, version 0x00010311, polled");
    INeuralProcessingUnit* npu = host.neural_processing_unit();
    const RknnCase test = make_rknn_case("1x1", NpuConvolutionKind::Standard, 6, 6, 16, 16, 1, 1, 1, 1, 0, 0, 0, 0, 79);
    if (npu) CHECK(run_case(*npu, test, 3) <= 1);
    CHECK(tasks_started(polled) == 3 && polled.lines.total_attached() == 0);
    expect_clean(polled);
  }
  // The "npu" clock is the firmware's: a platform that cannot switch it is taken to have left it on.
  {
    FakeRknnBoard scmi;
    scmi.resources.fail("clock_enable", "npu", driver::ResourceStatus::Unsupported, false);
    driver::DriverHost host(registry, scmi.services());
    CHECK(host.start_platform_devices(scmi.bus).started == 3);
    CHECK(host.instance(0) && std::string(host.instance(0)->status()) == "running: 3 of 3 cores, version 0x00010311, interrupts, npu clock left to the firmware");
    INeuralProcessingUnit* npu = host.neural_processing_unit();
    const RknnCase test = make_rknn_case("1x1", NpuConvolutionKind::Standard, 6, 6, 16, 16, 1, 1, 1, 1, 0, 0, 0, 0, 80);
    if (npu) CHECK(run_case(*npu, test) <= 1);
    host.stop_all();
    CHECK(scmi.resources.all_off() && scmi.resources.unbalanced == 0 && !scmi.log.contains("clock_disable " + std::string(scmi.node[0]->name.c_str()) + " npu"));
    expect_clean(scmi);
  }
  // A step of the power-up fails for good: the status names it.
  {
    FakeRknnBoard broken;
    broken.resources.fail("clock_enable", "hclk", driver::ResourceStatus::Timeout, false);
    driver::DriverHost host(registry, broken.services());
    CHECK(host.start_platform_devices(broken.bus).started == 0 && host.count() == 0);
    CHECK(broken.resources.all_off() && broken.resources.unbalanced == 0);
    expect_clean(broken);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------
// The register writes of a task start and of its end, for every core index (10.3, 10.4, 14).
void test_start_sequence() {
  FakeRknnBoard board;
  RknnDevice device;
  CHECK(device.start(board.device_config()) == RknnDevice::StartError::None);
  CHECK(device.core_count() == 3 && device.working_cores() == 3 && device.threaded());
  using W = FakeRknnCore::Window;
  for (uint32_t c = 0; c < 3; ++c) {
    CHECK(device.version(c) == 0x00010311 && device.interrupt_driven(c) && device.core_error(c) == CoreError::None);
    RknnHandJob job(board.arena);
    CHECK(job.build(device, 100 + c));
    board.core[c]->hold_completions(true);
    const uint64_t before = board.core[c]->accesses().size();
    RknnJobHandle handle;
    CHECK(device.submit(job.job(static_cast<int32_t>(c)), &handle) == SubmitError::None && handle.core == c && handle.fence != 0);
    CHECK(board.core[c]->task_pending() && board.iommu[c]->paging() && board.iommu[c]->programmed_identically());
    std::vector<FakeRknnCore::Access> writes;
    for (const FakeRknnCore::Access& a : board.core[c]->accesses())
      if (a.write) writes.push_back(a);
    uint64_t first = 0;
    {
      uint64_t seen = 0, index = 0;
      for (const FakeRknnCore::Access& a : board.core[c]->accesses()) {
        if (index++ == before) first = seen;
        seen += a.write;
      }
    }
    const uint32_t pointer = 0xEu | (0x10000000u * c);
    const uint32_t words = static_cast<uint32_t>(job.words.count());
    const FakeRknnCore::Access expected[10] = {{W::Pc, 0x10, 1, true},         {W::Cna, 0x04, pointer, true}, {W::Core, 0x04, pointer, true}, {W::Pc, 0x10, job.list.iova, true},
                                               {W::Pc, 0x14, (words + 1) / 2 - 1, true}, {W::Pc, 0x20, 0x300, true},    {W::Pc, 0x24, 0x300, true},     {W::Pc, 0x30, 0x7001, true},
                                               {W::Pc, 0x34, 0, true},         {W::Pc, 0x08, 1, true}};
    CHECK(writes.size() == first + 10);
    for (uint32_t i = 0; i < 10 && first + i < writes.size(); ++i) {
      const FakeRknnCore::Access& w = writes[first + i];
      if (w.window != expected[i].window || w.offset != expected[i].offset || w.value != expected[i].value) {
        printf("FAILED: core %u start write %u is window %d offset 0x%x value 0x%x\n", c, i, static_cast<int>(w.window), w.offset, w.value);
        ++g_failed;
      }
    }
    CHECK(device.wait(handle, 20'000) == driver::FenceStatus::TimedOut);   // still running
    CHECK(board.core[c]->finish_pending());
    CHECK(device.wait(handle, 5'000'000) == driver::FenceStatus::Done && job.difference() <= 1);
    // The end: the routine masks the interrupts, the thread half stops the core and clears every status bit; the IOMMU is detached.
    writes.clear();
    for (const FakeRknnCore::Access& a : board.core[c]->accesses())
      if (a.write) writes.push_back(a);
    CHECK(writes.size() == first + 13);
    if (writes.size() == first + 13) {
      CHECK(writes[first + 10].window == W::Pc && writes[first + 10].offset == 0x20 && writes[first + 10].value == 0);
      CHECK(writes[first + 11].window == W::Pc && writes[first + 11].offset == 0x08 && writes[first + 11].value == 0);
      CHECK(writes[first + 12].window == W::Pc && writes[first + 12].offset == 0x24 && writes[first + 12].value == 0x1FFFF);
    }
    CHECK(eventually([&] { return !board.iommu[c]->paging(); }));
    CHECK(board.core[c]->stopped_while_running() == 0 && board.core[c]->raw_status() == 0);
    board.core[c]->hold_completions(false);
    const RknnCoreStatistics s = device.statistics(c);
    CHECK(s.jobs_done == 1 && s.jobs_failed == 0 && s.tasks == 1 && s.power_ups == 1 && s.resets == 0);
    job.destroy(device);
  }
  expect_clean(board);
  device.stop();
  CHECK(board.resources.all_off() && board.arena.live_device_allocations() == 0 && board.lines.total_attached() == 0);
  expect_clean(board);
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------
// Convolutions and additions end to end: the NPU's results against the CPU's.
void test_convolutions() {
  FakeRknnBoard board;
  RknnDevice device;
  CHECK(device.start(board.device_config()) == RknnDevice::StartError::None);
  CountingCpuUnit cpu;
  const uint64_t buffers_before = buffers_live(board, device);
  {
    RknnNpu npu(device, board.arena, &cpu);
    CHECK(npu.initialize() && npu.quantized_in_hardware());
    uint64_t expected_runs = 0;
    for (const RknnCase& test : all_cases()) {
      CHECK(test.valid);
      const INeuralProcessingUnit::ConvolutionId id = npu.keep_convolution(test.c);
      CHECK(id != 0);
      const bool hardware = npu.kept_in_hardware(id);
      if (!hardware) {
        printf("FAILED: \"%s\" is not kept for the NPU: %s\n", test.name.c_str(), compile_error_name(npu.last_refusal()));
        ++g_failed;
      }
      const uint32_t before = tasks_started(board);
      for (uint32_t run = 0; run < 2; ++run) {
        std::vector<uint8_t> result(test.expected.size(), 0xEE);
        CHECK(npu.run_convolution(id, test.input_view(), ArrayView<uint8_t>(result.data(), result.size())));
        const uint32_t d = rknn_difference(result, test.expected);
        if (d > 1) {
          printf("FAILED: \"%s\" differs from the CPU's result by %u steps\n", test.name.c_str(), d);
          ++g_failed;
        }
        expected_runs += hardware;
      }
      printf("  %-36s %u task(s) per run\n", test.name.c_str(), (tasks_started(board) - before) / 2);
      if (board.violations() != 0) printf("  (violations while running \"%s\")\n", test.name.c_str());
      expect_clean(board);
      // Short views are refused, not read past.
      std::vector<uint8_t> result(test.expected.size());
      CHECK(!npu.run_convolution(id, test.input_view().first(test.input.size() - 1), ArrayView<uint8_t>(result.data(), result.size())));
      CHECK(!npu.run_convolution(id, test.input_view(), ArrayView<uint8_t>(result.data(), result.size() - 1)));
      npu.drop_convolution(id);
      CHECK(!npu.run_convolution(id, test.input_view(), ArrayView<uint8_t>(result.data(), result.size())));
    }
    CHECK(npu.hardware_runs() == expected_runs && npu.cpu_runs() == 0 && npu.failed_jobs() == 0 && cpu.runs == 0 && cpu.kept == 0);
    CHECK(board.core[0]->tasks_started() != 0 && board.core[1]->tasks_started() != 0 && board.core[2]->tasks_started() != 0);
    CHECK(buffers_live(board, device) == buffers_before);

    // Additions: flat views of any length, mapped onto a cube of 16 channels.
    std::mt19937 random(5);
    const float scale = 0.02f;
    for (const uint64_t count : {uint64_t{1}, uint64_t{15}, uint64_t{16}, uint64_t{100}, uint64_t{16 * 1024}, uint64_t{16 * 1024 + 5}, uint64_t{50'000}, uint64_t{200'003}}) {
      std::vector<uint8_t> a(count), b(count), result(count, 0xEE), expected(count);
      for (uint8_t& v : a) v = static_cast<uint8_t>(random());
      for (uint8_t& v : b) v = static_cast<uint8_t>(random());
      const NpuQuantization qa{rknn_float_bits(scale), static_cast<uint8_t>(120 + random() % 16)}, qb{rknn_float_bits(scale * (count % 2 ? 1.0f : 0.75f)), static_cast<uint8_t>(100 + random() % 50)},
          qout{rknn_float_bits(scale * 1.5f), static_cast<uint8_t>(110 + random() % 30)};
      CHECK(quantized::add(ArrayView<const uint8_t>(a.data(), count), qa, ArrayView<const uint8_t>(b.data(), count), qb, ArrayView<uint8_t>(expected.data(), count), qout));
      const uint64_t hardware_before = npu.hardware_runs();
      CHECK(npu.add_quantized(ArrayView<const uint8_t>(a.data(), count), qa, ArrayView<const uint8_t>(b.data(), count), qb, ArrayView<uint8_t>(result.data(), count), qout));
      const uint32_t d = rknn_difference(result, expected);
      if (d > 1 || npu.hardware_runs() != hardware_before + 1) {
        printf("FAILED: addition of %llu values: difference %u, %s (%s)\n", static_cast<unsigned long long>(count), d, npu.hardware_runs() == hardware_before + 1 ? "on the NPU" : "on the CPU",
               compile_error_name(npu.last_refusal()));
        ++g_failed;
      }
      expect_clean(board);
    }
    CHECK(cpu.additions == 0);
    // A short operand is refused; an empty result is nothing to do.
    uint8_t one[4] = {}, out[8] = {};
    CHECK(!npu.add_quantized(ArrayView<const uint8_t>(one, 4), NpuQuantization{rknn_float_bits(scale), 0}, ArrayView<const uint8_t>(one, 4), NpuQuantization{rknn_float_bits(scale), 0},
                             ArrayView<uint8_t>(out, 8), NpuQuantization{rknn_float_bits(scale), 0}));
    CHECK(npu.add_quantized(ArrayView<const uint8_t>(), NpuQuantization{rknn_float_bits(scale), 0}, ArrayView<const uint8_t>(), NpuQuantization{rknn_float_bits(scale), 0}, ArrayView<uint8_t>(),
                            NpuQuantization{rknn_float_bits(scale), 0}));

    // What the NPU does not do goes to the unit behind it, under the same numbers.
    const uint32_t started = tasks_started(board);
    const RknnCase unequal = make_rknn_case("unequal strides", NpuConvolutionKind::Standard, 12, 12, 16, 16, 3, 3, 2, 1, 0, 0, 0, 0, 30);
    const RknnCase padded_pool = make_rknn_case("padded pool", NpuConvolutionKind::AveragePool, 8, 8, 16, 16, 3, 3, 1, 1, 1, 1, 1, 1, 31);
    const RknnCase even_pool = make_rknn_case("2x2 pool", NpuConvolutionKind::AveragePool, 8, 8, 16, 16, 2, 2, 2, 2, 0, 0, 0, 0, 32);
    CHECK(unequal.valid && padded_pool.valid && even_pool.valid);
    const INeuralProcessingUnit::ConvolutionId first = npu.keep_convolution(unequal.c);
    CHECK(first != 0 && !npu.kept_in_hardware(first) && npu.last_refusal() == CompileError::UnequalStrides && cpu.kept == 1);
    CHECK(run_case(npu, unequal, 2) <= 0 && run_case(npu, padded_pool) <= 0 && run_case(npu, even_pool) <= 0);
    CHECK(cpu.kept == 4 && cpu.runs == 4 && cpu.dropped == 3 && npu.cpu_runs() == 4 && tasks_started(board) == started);
    std::vector<uint8_t> result(unequal.expected.size());
    CHECK(npu.run_convolution(first, unequal.input_view(), ArrayView<uint8_t>(result.data(), result.size())) && result == unequal.expected && cpu.runs == 5);
    // Matrices, activations: the unit behind.
    float values[4] = {1, 2, 3, 4};
    CHECK(npu.softmax(ArrayView<float>(values, 4)) && npu.activate(ArrayView<float>(values, 4), NpuActivation{}) && cpu.matrix_calls == 2);
    // Not a convolution at all: refused by both.
    NpuConvolution bad = unequal.c;
    bad.output_width += 1;
    CHECK(npu.keep_convolution(bad) == 0);
    // shutdown() (here: the destructor) drops what is still kept, on both sides.
    CHECK(cpu.live() == 1);
  }
  CHECK(cpu.live() == 0 && buffers_live(board, device) == buffers_before);
  // Without a unit behind it the adapter computes refusals itself.
  {
    RknnNpu alone(device, board.arena);
    const RknnCase unequal = make_rknn_case("unequal strides", NpuConvolutionKind::Standard, 12, 12, 16, 16, 3, 3, 2, 1, 0, 0, 0, 0, 33);
    CHECK(run_case(alone, unequal) == 0 && alone.cpu_runs() == 1 && alone.hardware_runs() == 0);
    float values[2] = {1, 2};
    CHECK(!alone.softmax(ArrayView<float>(values, 2)) && alone.keep_matrix(ArrayView<const int8_t>(), 1, 1) == 0);
  }
  expect_clean(board);
  device.stop();
  CHECK(board.resources.all_off() && board.resources.unbalanced == 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------
// Three cores worked from several threads at once.
void test_concurrency() {
  FakeRknnBoard board;
  RknnDevice device;
  CHECK(device.start(board.device_config()) == RknnDevice::StartError::None);
  {
    RknnNpu npu(device, board.arena);
    const std::vector<RknnCase> cases = all_cases();
    std::atomic<uint32_t> wrong{0};
    std::vector<std::thread> threads;
    for (uint32_t t = 0; t < 6; ++t) {
      threads.emplace_back([&, t] {
        for (uint32_t round = 0; round < 6; ++round) {
          const RknnCase& test = cases[(t * 5 + round * 3) % 17];   // (the small ones)
          if (run_case(npu, test, 3) > 1) ++wrong;
        }
      });
    }
    // One convolution shared by two threads: its runs take turns.
    const RknnCase shared = cases[1];
    const INeuralProcessingUnit::ConvolutionId id = npu.keep_convolution(shared.c);
    for (uint32_t t = 0; t < 2; ++t) {
      threads.emplace_back([&] {
        for (uint32_t round = 0; round < 20; ++round) {
          std::vector<uint8_t> result(shared.expected.size());
          if (!npu.run_convolution(id, shared.input_view(), ArrayView<uint8_t>(result.data(), result.size())) || rknn_difference(result, shared.expected) > 1) ++wrong;
        }
      });
    }
    for (std::thread& thread : threads) thread.join();
    CHECK(wrong == 0 && npu.cpu_runs() == 0 && npu.failed_jobs() == 0 && npu.hardware_runs() == 6 * 6 * 3 + 40);
    CHECK(board.core[0]->tasks_started() != 0 && board.core[1]->tasks_started() != 0 && board.core[2]->tasks_started() != 0);
    printf("  tasks per core: %u %u %u\n", board.core[0]->tasks_started(), board.core[1]->tasks_started(), board.core[2]->tasks_started());

    // Dropped while another thread runs it: the run in flight ends well, later ones are refused, nothing is used after it is freed.
    std::atomic<bool> stop{false};
    std::atomic<uint32_t> good{0}, refused{0};
    std::thread runner([&] {
      while (!stop.load()) {
        std::vector<uint8_t> result(shared.expected.size());
        if (npu.run_convolution(id, shared.input_view(), ArrayView<uint8_t>(result.data(), result.size()))) {
          if (rknn_difference(result, shared.expected) > 1) ++wrong;
          ++good;
        } else {
          ++refused;
        }
      }
    });
    CHECK(eventually([&] { return good.load() >= 5; }));
    npu.drop_convolution(id);
    CHECK(eventually([&] { return refused.load() >= 5; }));
    stop.store(true);
    runner.join();
    CHECK(wrong == 0);
  }
  for (uint32_t c = 0; c < 3; ++c) CHECK(board.core[c]->stopped_while_running() == 0);
  expect_clean(board);
  device.stop();
  CHECK(board.resources.all_off() && board.resources.unbalanced == 0 && board.arena.live_device_allocations() == 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------
// Jobs that go wrong.
void test_failures() {
  FakeRknnBoard board;
  RknnDevice device;
  CHECK(device.start(board.device_config()) == RknnDevice::StartError::None);
  RknnHandJob job(board.arena);
  CHECK(job.build(device, 200));
  RknnJobHandle handle;
  auto run_ok = [&](int32_t core) {
    job.clear_output();
    RknnJobHandle h;
    return device.submit(job.job(core), &h) == SubmitError::None && device.wait(h, 5'000'000) == driver::FenceStatus::Done && job.difference() <= 1;
  };
  CHECK(run_ok(0) && run_ok(1) && run_ok(2));
  expect_clean(board);

  // --- A task that never completes: 500 ms, a reset pulse, a failed fence; the next job runs.
  {
    board.core[1]->hang_next(1);
    CHECK(device.submit(job.job(1), &handle) == SubmitError::None);
    RknnJobHandle queued;
    CHECK(device.submit(job.job(1), &queued) == SubmitError::None);   // waits behind the hung one
    CHECK(device.wait(handle, 30'000) == driver::FenceStatus::TimedOut && board.core[1]->resets() == 0);
    board.time.advance(kJobTimeoutUs - 1000);
    CHECK(device.wait(handle, 30'000) == driver::FenceStatus::TimedOut && board.core[1]->resets() == 0);   // not yet
    board.time.advance(1000);
    CHECK(device.wait(handle, 5'000'000) == driver::FenceStatus::Failed);
    CHECK(board.core[1]->resets() == 1 && board.reset_mistakes == 0);
    CHECK(device.wait(queued, 5'000'000) == driver::FenceStatus::Done && job.difference() <= 1);
    const std::string n = board.node[1]->name.c_str();
    CHECK(board.log.in_order({"reset_assert " + n + " srst_a", "reset_assert " + n + " srst_h", "reset_release " + n + " srst_a", "reset_release " + n + " srst_h"}));
    const RknnCoreStatistics s = device.statistics(1);
    CHECK(s.jobs_timed_out == 1 && s.jobs_failed == 1 && s.resets == 1 && s.jobs_done == 2);
    CHECK(device.job_errors(handle) == 0 && run_ok(1));
    expect_clean(board);
  }
  // --- Addresses that are not mapped are refused before the hardware sees them.
  {
    const uint32_t started = tasks_started(board);
    RknnJobDescription wild = job.job(0);
    wild.tasks[0].regcmd = 0x7FF00000;
    CHECK(device.submit(wild, &handle) == SubmitError::NotMapped && handle.fence == 0);
    wild = job.job(0);
    wild.tasks[0].regcmd += 8;   // not 16-byte aligned
    CHECK(device.submit(wild, &handle) == SubmitError::BadTask);
    // The list is fine but programs a feature address nobody mapped.
    std::vector<uint64_t> saved_words;
    for (const uint64_t w : job.words) saved_words.push_back(w);
    uint32_t patched = 0;
    for (uint64_t i = 0; i < job.words.count(); ++i) {
      if (static_cast<uint16_t>(job.words[i]) == reg::kCnaFeatureDataAddr && static_cast<uint16_t>(job.words[i] >> 48) == reg::kTargetCna) {
        job.words[i] = (job.words[i] & ~(uint64_t{0xFFFFFFFF} << 16)) | (uint64_t{0x7FF00000} << 16);
        ++patched;
      }
    }
    CHECK(patched == 1);
    job.store();
    CHECK(device.submit(job.job(0), &handle) == SubmitError::NotMapped);
    // A list the checker refuses: a command for a register that does not exist.
    for (uint64_t i = 0; i < job.words.count(); ++i) job.words[i] = saved_words[i];
    job.words[3] = (uint64_t{reg::kTargetCna} << 48) | 0x1FFC;
    job.store();
    CHECK(device.submit(job.job(0), &handle) == SubmitError::BadTask);
    for (uint64_t i = 0; i < job.words.count(); ++i) job.words[i] = saved_words[i];
    job.store();
    // No tasks, too many, a core that does not exist.
    RknnJobDescription none;
    CHECK(device.submit(none, &handle) == SubmitError::BadTask);
    none.task_count = kMaxTasksPerJob + 1;
    CHECK(device.submit(none, &handle) == SubmitError::BadTask);
    CHECK(device.submit(job.job(3), &handle) == SubmitError::NoCore);
    CHECK(tasks_started(board) == started && device.wait(handle, 0) == driver::FenceStatus::Failed);
    CHECK(run_ok(0));
    expect_clean(board);
  }
  // --- A mapping removed behind the driver's back: the core faults, the IOMMU says where, the job times out and fails.
  {
    RknnBuffer extra;
    CHECK(device.create_buffer(job.input.memory.size(), &extra));
    extra.view().copy_from(job.input.view());
    extra.clean();
    for (uint64_t i = 0; i < job.words.count(); ++i) {
      if (static_cast<uint16_t>(job.words[i]) == reg::kCnaFeatureDataAddr && static_cast<uint16_t>(job.words[i] >> 48) == reg::kTargetCna)
        job.words[i] = (job.words[i] & ~(uint64_t{0xFFFFFFFF} << 16)) | (uint64_t{extra.iova} << 16);
    }
    job.store();
    CHECK(run_ok(2));
    expect_clean(board);
    board.core[2]->hold_completions(true);
    CHECK(device.submit(job.job(2), &handle) == SubmitError::None);
    CHECK(device.address_space()->unmap(extra.iova, extra.memory.size()));
    board.iommu[2]->instance(0).write32(0x08, 4);   // (what the driver's own unmap would have done: the IOMMU model forgets its cached translations)
    const uint32_t faults_before = board.iommu[2]->faults();
    CHECK(!board.core[2]->finish_pending() || true);
    board.deliver(2);
    CHECK(board.iommu[2]->faults() == faults_before + 1 && board.core[2]->faults() >= 1);
    CHECK(eventually([&] { return device.statistics(2).page_faults == 1; }));
    CHECK(device.core(2)->iommu().last_fault().valid && device.core(2)->iommu().last_fault().address == extra.iova && !device.core(2)->iommu().last_fault().write);
    CHECK(device.wait(handle, 30'000) == driver::FenceStatus::TimedOut);
    board.time.advance(kJobTimeoutUs);
    CHECK(device.wait(handle, 5'000'000) == driver::FenceStatus::Failed && board.core[2]->resets() == 1);
    board.core[2]->hold_completions(false);
    expect_only(board);
    device.destroy_buffer(extra);
    job.words.clear();
    CHECK(job.build(device, 201) || true);
  }
  device.stop();
}

void test_failures_two() {
  FakeRknnBoard board;
  RknnDevice device;
  CHECK(device.start(board.device_config()) == RknnDevice::StartError::None);
  RknnHandJob job(board.arena);
  CHECK(job.build(device, 300));
  RknnJobHandle handle;
  auto run_ok = [&](int32_t core) {
    job.clear_output();
    RknnJobHandle h;
    return device.submit(job.job(core), &h) == SubmitError::None && device.wait(h, 5'000'000) == driver::FenceStatus::Done && job.difference() <= 1;
  };
  // --- A bus error bit instead of a completion: no DPU bit, so no interrupt; the timeout finds the bit and records it for the job.
  {
    board.core[0]->fail_next_with(FakeRknnCore::DmaError::Read);
    CHECK(device.submit(job.job(0), &handle) == SubmitError::None);
    CHECK(device.wait(handle, 30'000) == driver::FenceStatus::TimedOut);
    board.time.advance(kJobTimeoutUs);
    CHECK(device.wait(handle, 5'000'000) == driver::FenceStatus::Failed);
    CHECK(device.job_errors(handle) == reg::kInterruptDmaReadError && device.statistics(0).bus_errors == 1 && board.core[0]->resets() == 1);
    board.core[0]->fail_next_with(FakeRknnCore::DmaError::Write);
    CHECK(device.submit(job.job(0), &handle) == SubmitError::None);
    board.time.advance(kJobTimeoutUs);
    CHECK(device.wait(handle, 5'000'000) == driver::FenceStatus::Failed && device.job_errors(handle) == reg::kInterruptDmaWriteError);
    CHECK(run_ok(0) && device.job_errors(handle) == reg::kInterruptDmaWriteError);
    expect_only(board);
  }
  // --- Interrupts that are not a completion: the line pulled with nothing pending (core off, core on), and the IOMMU's own interrupt.
  {
    CHECK(cores_idle_off(board, device));
    const uint32_t started = tasks_started(board);
    board.core[0]->spurious_interrupt();   // (the core has no clock: the routine must not touch it)
    CHECK(run_ok(0));
    board.core[0]->spurious_interrupt();   // (powered, idle: not ours)
    board.core[0]->hold_completions(true);
    CHECK(device.submit(job.job(0), &handle) == SubmitError::None);
    board.core[0]->spurious_interrupt();   // (a task runs, but has not completed)
    board.iommu[0]->inject_bus_error();
    board.deliver(0);
    CHECK(eventually([&] { return device.statistics(0).iommu_bus_errors == 2; }));   // (core 0's IOMMU has two instances, and the model raises it in both)
    CHECK(board.iommu[0]->raw_interrupts(0) == 0 && board.iommu[0]->raw_interrupts(1) == 0);
    CHECK(device.wait(handle, 20'000) == driver::FenceStatus::TimedOut);
    CHECK(board.core[0]->finish_pending() && device.wait(handle, 5'000'000) == driver::FenceStatus::Done && job.difference() <= 1);
    board.core[0]->hold_completions(false);
    CHECK(tasks_started(board) == started + 2);
    expect_clean(board);
  }
  // --- A full queue.
  {
    board.core[1]->hold_completions(true);
    RknnJobHandle handles[kJobQueueDepth];
    for (uint32_t i = 0; i < kJobQueueDepth; ++i) CHECK(device.submit(job.job(1), &handles[i]) == SubmitError::None && handles[i].fence == (i ? handles[i - 1].fence + 1 : handles[0].fence));
    CHECK(device.submit(job.job(1), &handle) == SubmitError::QueueFull);
    for (uint32_t i = 0; i < kJobQueueDepth; ++i) {
      CHECK(eventually([&] { return board.core[1]->task_pending(); }));
      CHECK(board.core[1]->finish_pending());
      CHECK(device.wait(handles[i], 5'000'000) == driver::FenceStatus::Done);
    }
    board.core[1]->hold_completions(false);
    CHECK(run_ok(1));
    // With no core named, jobs go to an idle core first, else to the shortest queue.
    board.core[0]->hold_completions(true), board.core[1]->hold_completions(true), board.core[2]->hold_completions(true);
    RknnJobHandle spread[7];
    uint32_t per_core[3] = {};
    for (RknnJobHandle& h : spread) {
      CHECK(device.submit(job.job(-1), &h) == SubmitError::None);
      ++per_core[h.core % 3];
    }
    CHECK(per_core[0] >= 2 && per_core[1] >= 2 && per_core[2] >= 2);
    // (One at a time: the jobs are the same job, with one output buffer.)
    for (RknnJobHandle& h : spread) {
      CHECK(eventually([&] { return board.core[h.core]->task_pending(); }));
      CHECK(board.core[h.core]->finish_pending() && device.wait(h, 5'000'000) == driver::FenceStatus::Done);
    }
    for (uint32_t c = 0; c < 3; ++c) board.core[c]->hold_completions(false);
    expect_clean(board);
  }
  // --- Power that does not come back for a job.
  {
    CHECK(cores_idle_off(board, device, 1));
    board.resources.fail("power_on", "", driver::ResourceStatus::Timeout);
    CHECK(device.submit(job.job(0), &handle) == SubmitError::None && device.wait(handle, 5'000'000) == driver::FenceStatus::Failed);
    CHECK(!device.core_powered(0) && run_ok(0) && device.core_powered(0));
    CHECK(cores_idle_off(board, device, 1));
    board.resources.fail("clock_enable", "pclk", driver::ResourceStatus::Failed);
    CHECK(device.submit(job.job(0), &handle) == SubmitError::None && device.wait(handle, 5'000'000) == driver::FenceStatus::Failed);
    CHECK(board.resources.all_off() && run_ok(0));
    expect_clean(board);
  }
  // --- Runtime power: a core idle for 50 ms loses its power, and gets it back with the next job.
  {
    CHECK(run_ok(0) && run_ok(1) && device.core_powered(0) && device.core_powered(1));
    const RknnCoreStatistics before = device.statistics(0);
    (void)device.statistics(1);   // (behind core 1's lock: it has noted by now when it became idle)
    board.time.advance(kAutosuspendUs - 1000);
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    CHECK(device.core_powered(0) && device.core_powered(1));
    board.time.advance(1000);
    CHECK(eventually([&] { return !device.core_powered(0) && !device.core_powered(1) && !device.core_powered(2) && board.resources.all_off(); }));
    CHECK(board.resources.all_off() && !board.core[0]->powered() && device.statistics(0).power_downs == before.power_downs + 1);
    CHECK(run_ok(0) && device.statistics(0).power_ups == before.power_ups + 1 && board.core[0]->powered() && !board.core[1]->powered());
    expect_clean(board);
  }
  // --- System sleep: nothing is taken, what runs ends or times out, everything is off; resume takes jobs again.
  {
    CHECK(device.suspend() && board.resources.all_off());
    CHECK(device.submit(job.job(0), &handle) == SubmitError::Stopped);
    device.resume();
    CHECK(run_ok(0));
    board.core[0]->hang_next(1);
    CHECK(device.submit(job.job(0), &handle) == SubmitError::None);
    CHECK(device.suspend());   // (waits out the hung job's timeout on the board's clock)
    CHECK(device.wait(handle, 0) == driver::FenceStatus::Failed && board.resources.all_off());
    device.resume();
    device.resume();
    CHECK(run_ok(0) && run_ok(1) && run_ok(2));
    expect_clean(board);
  }
  // --- stop() with jobs queued and one on the hardware: every fence is signalled as failed, nothing stays on or allocated.
  {
    board.core[1]->hold_completions(true);
    RknnJobHandle handles[4];
    for (RknnJobHandle& h : handles) CHECK(device.submit(job.job(1), &h) == SubmitError::None);
    job.destroy(device);
    device.stop();
    for (RknnJobHandle& h : handles) CHECK(device.wait(h, 0) == driver::FenceStatus::Failed);
    CHECK(!device.started() && board.resources.all_off() && board.resources.unbalanced == 0 && board.lines.total_attached() == 0);
    CHECK(board.arena.live_device_allocations() == 0);
    RknnBuffer buffer;
    CHECK(device.submit(RknnJobDescription{}, &handle) == SubmitError::Stopped && !device.create_buffer(4096, &buffer));
    device.stop();
    device.poll();
    board.core[1]->hold_completions(false);
    expect_only(board);
    // ... and it starts again.
    CHECK(device.start(board.device_config()) == RknnDevice::StartError::None);
    RknnHandJob again(board.arena);
    CHECK(again.build(device, 301));
    RknnJobHandle h;
    CHECK(device.submit(again.job(1), &h) == SubmitError::None && device.wait(h, 5'000'000) == driver::FenceStatus::Done && again.difference() <= 1);
    again.destroy(device);
    device.stop();
    expect_clean(board);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------
// Every failure switch of the IOMMU model by itself, on core 0 (whose IOMMU has two instances) and on core 1: what the IOMMU told the core, what became
// of the job, that nothing stays on, and that the core works again once the IOMMU does.
//
// A job turns the IOMMU on from cold (the IOMMU is off between jobs, 10.4) and off again when its last task has completed. So a switch that breaks the
// turn-on sequence (9.2 steps 2 to 4) fails the job before any task starts; a switch that only breaks the turn-off sequence bites after the result is
// there: the job is done and keeps its result, the failure is counted (iommu_detach_failures), and the force reset of the next turn-on clears what the
// IOMMU kept.
void test_iommu_switches() {
  struct Switch {
    const char* name;
    bool FakeRknnIommu::* flag;   // nullptr: FakeRknnBoard::iommu_broken (the model's `dead`, which otherwise follows the clocks)
    bool job_fails;
    IommuStatus attach, detach;
    bool paging_left, stall_left;
  };
  static const Switch kSwitches[] = {
      // A cold turn-on never asks for stall (stall exists only with paging on), so the job runs; the turn-off asks, gets no stall within 1 ms, and goes on.
      {"never_stalls", &FakeRknnIommu::never_stalls, false, IommuStatus::Ok, IommuStatus::StallTimeout, false, false},
      {"reset_never_completes", &FakeRknnIommu::reset_never_completes, true, IommuStatus::ResetFailed, IommuStatus::Ok, false, false},
      // DTE_ADDR is not 0 at the first look but is at the second, 25 ms later: the document's sequence succeeds.
      {"reset_is_slow", &FakeRknnIommu::reset_is_slow, false, IommuStatus::Ok, IommuStatus::Ok, false, false},
      {"dte_readback_wrong", &FakeRknnIommu::dte_readback_wrong, true, IommuStatus::NotResponding, IommuStatus::Ok, false, false},
      {"paging_never_enables", &FakeRknnIommu::paging_never_enables, true, IommuStatus::EnableTimeout, IommuStatus::Ok, false, false},
      // The turn-on works and the tasks run; only the turn-off finds paging still on. The job has its result.
      {"paging_never_disables", &FakeRknnIommu::paging_never_disables, false, IommuStatus::Ok, IommuStatus::DisableTimeout, true, false},
      // Likewise: a cold turn-on has no stall to end; the turn-off stalls and cannot end it.
      {"stall_never_ends", &FakeRknnIommu::stall_never_ends, false, IommuStatus::Ok, IommuStatus::UnstallTimeout, false, true},
      {"dead", nullptr, true, IommuStatus::NotResponding, IommuStatus::Ok, false, false},
  };
  FakeRknnBoard board;
  RknnDevice device;
  CHECK(device.start(board.device_config()) == RknnDevice::StartError::None);
  RknnHandJob job(board.arena);
  CHECK(job.build(device, 300));
  auto run_ok = [&](int32_t core) {
    job.clear_output();
    RknnJobHandle h;
    return device.submit(job.job(core), &h) == SubmitError::None && device.wait(h, 5'000'000) == driver::FenceStatus::Done && job.difference() <= 1;
  };
  auto all_cold = [&] { return cores_idle_off(board, device); };
  for (const uint32_t c : {0u, 1u}) {
    FakeRknnIommu& mmu = *board.iommu[c];
    CHECK(mmu.instance_count() == (c == 0 ? 2u : 1u));
    for (const Switch& sw : kSwitches) {
      CHECK(all_cold());
      if (sw.flag) mmu.*sw.flag = true;
      else board.iommu_broken[c] = true;
      const RknnCoreStatistics before = device.statistics(c);
      const uint32_t started = board.core[c]->tasks_started();
      const uint64_t delayed = board.time.total_delay_us();
      job.clear_output();
      RknnJobHandle handle;
      CHECK(device.submit(job.job(static_cast<int32_t>(c)), &handle) == SubmitError::None);
      const driver::FenceStatus status = device.wait(handle, 5'000'000);
      const RknnCoreStatistics after = device.statistics(c);
      // What became of the job.
      CHECK(status == (sw.job_fails ? driver::FenceStatus::Failed : driver::FenceStatus::Done));
      CHECK(board.core[c]->tasks_started() == started + (sw.job_fails ? 0u : 1u));
      CHECK(after.jobs_failed == before.jobs_failed + sw.job_fails && after.jobs_done == before.jobs_done + !sw.job_fails && after.jobs_timed_out == before.jobs_timed_out);
      if (!sw.job_fails) CHECK(job.difference() <= 1);
      // What the IOMMU told the core.
      CHECK(device.core(c)->iommu_status() == sw.attach);
      CHECK(after.iommu_attach_failures == before.iommu_attach_failures + (sw.attach != IommuStatus::Ok));
      if (sw.attach != IommuStatus::Ok) CHECK(after.last_attach_failure == sw.attach);
      CHECK(after.iommu_detach_failures == before.iommu_detach_failures + (sw.detach != IommuStatus::Ok));
      if (sw.detach != IommuStatus::Ok) CHECK(after.last_detach_failure == sw.detach && device.core(c)->detach_status() == sw.detach);
      if (sw.flag == &FakeRknnIommu::reset_is_slow) CHECK(board.time.total_delay_us() - delayed >= 25'000);   // (the second look)
      // Nothing is left on: the IOMMU is not enabled and takes no interrupt, and the core loses its power as an idle core does.
      CHECK(!device.core(c)->iommu().enabled() && mmu.programmed_identically());
      for (uint32_t i = 0; i < mmu.instance_count(); ++i) {
        CHECK(mmu.interrupt_mask(i) == 0);
        CHECK(mmu.paging(i) == sw.paging_left && mmu.stalled(i) == sw.stall_left);
      }
      CHECK(all_cold() && !device.core(c)->iommu().enabled());
      CHECK(board.core[c]->resets() == 0 && device.statistics(c).resets == 0);
      expect_only(board);   // (no switch makes the driver touch a register it must not)
      printf("  core %u %-22s job %-6s turn-on %-15s turn-off %s\n", c, sw.name, sw.job_fails ? "failed" : "done", iommu_status_name(sw.attach), iommu_status_name(sw.detach));
      // The IOMMU works again: so does the core, from the first job on, and what the IOMMU kept is gone.
      if (sw.flag) mmu.*sw.flag = false;
      else board.iommu_broken[c] = false;
      CHECK(run_ok(static_cast<int32_t>(c)) && device.core(c)->iommu_status() == IommuStatus::Ok && device.core(c)->detach_status() == IommuStatus::Ok);
      for (uint32_t i = 0; i < mmu.instance_count(); ++i) CHECK(!mmu.paging(i) && !mmu.stalled(i) && mmu.interrupt_mask(i) == 0);
      CHECK(run_ok(2) && run_ok(static_cast<int32_t>(c)));
      const RknnCoreStatistics healed = device.statistics(c);
      CHECK(healed.iommu_attach_failures == after.iommu_attach_failures && healed.iommu_detach_failures == after.iommu_detach_failures && healed.jobs_done == after.jobs_done + 2);
      expect_clean(board);
    }
    CHECK(device.statistics(c).iommu_attach_failures == 4 && device.statistics(c).iommu_detach_failures == 3);
  }
  CHECK(device.statistics(2).iommu_attach_failures == 0 && device.statistics(2).iommu_detach_failures == 0);
  job.destroy(device);
  device.stop();
  CHECK(board.resources.all_off() && board.resources.unbalanced == 0 && board.arena.live_device_allocations() == 0 && board.lines.total_attached() == 0);
  expect_clean(board);
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------
// Starting: every way a core can fail to come up, and memory running out at every allocation.
void test_start_failures() {
  // Each step of the power-up fails once: that core is left out, with everything it had taken given back.
  const struct {
    const char* call;
    const char* resource;
    const char* step;
  } steps[] = {{"power_on", "", "power domain"}, {"clock_enable", "aclk", "aclk"}, {"clock_enable", "hclk", "hclk"}, {"clock_enable", "npu", "npu"},
               {"clock_enable", "pclk", "pclk"}, {"reset_release", "srst_a", "reset"}, {"reset_release", "srst_h", "reset"}};
  for (const auto& step : steps) {
    FakeRknnBoard board;
    board.resources.fail(step.call, step.resource, driver::ResourceStatus::Failed);   // (once: core 0's)
    RknnDevice device;
    CHECK(device.start(board.device_config()) == RknnDevice::StartError::None);
    CHECK(device.working_cores() == 2 && device.core_error(0) == CoreError::NoPower && std::string(device.core_failed_step(0)) == step.step);
    CHECK(device.core_resource_status(0) == driver::ResourceStatus::Failed && board.resources.all_off() && board.resources.unbalanced == 0);
    CHECK(board.core[0]->tasks_started() == 0 && board.lines.attached(board.line[0]) == 0 && board.lines.attached(board.line[1]) == 2);
    RknnHandJob job(board.arena);
    RknnJobHandle handle;
    CHECK(job.build(device, 400));
    CHECK(device.submit(job.job(0), &handle) == SubmitError::NoCore);
    for (uint32_t i = 0; i < 4; ++i) CHECK(device.submit(job.job(-1), &handle) == SubmitError::None && handle.core != 0 && device.wait(handle, 5'000'000) == driver::FenceStatus::Done);
    job.destroy(device);
    device.stop();
    CHECK(board.resources.all_off() && board.resources.unbalanced == 0);
    expect_clean(board);
    // ... and for every core: no device.
    FakeRknnBoard none;
    none.resources.fail(step.call, step.resource, driver::ResourceStatus::Timeout, false);
    RknnDevice dead;
    CHECK(dead.start(none.device_config()) == RknnDevice::StartError::NoCore && !dead.started());
    CHECK(dead.core_error(0) == CoreError::NoPower && dead.core_resource_status(2) == driver::ResourceStatus::Timeout);
    CHECK(none.resources.all_off() && none.resources.unbalanced == 0 && none.lines.total_attached() == 0 && none.arena.live_device_allocations() == 0);
    expect_clean(none);
  }
  // One core does not answer.
  {
    FakeRknnBoard board;
    board.core[1]->set_version(0xFFFFFFFF, 0xFFFFFFFF);
    RknnDevice device;
    CHECK(device.start(board.device_config()) == RknnDevice::StartError::None && device.working_cores() == 2 && device.core_error(1) == CoreError::NoAnswer);
    CHECK(board.resources.all_off());
    device.stop();
    expect_clean(board);
  }
  // A description that cannot be a device.
  {
    FakeRknnBoard board;
    RknnDevice device;
    RknnDevice::Config config = board.device_config();
    config.core_count = 0;
    CHECK(device.start(config) == RknnDevice::StartError::BadConfig);
    config = board.device_config();
    config.cores[1].core.cna = nullptr;
    CHECK(device.start(config) == RknnDevice::StartError::BadConfig);
    config = board.device_config();
    config.time = nullptr;
    CHECK(device.start(config) == RknnDevice::StartError::BadConfig && !device.started());
    CHECK(board.core[0]->accesses().empty());
  }
  // Memory runs out at the n-th allocation, for every n from 0 until the operation gets through with no allocation failing, once with every allocation
  // failing from there on and once with device memory alone (the address space's tables, the buffers) failing. After every attempt: the operation said it
  // failed, or its result is right all the same; nothing it allocated is left; the device models saw nothing wrong; and the same operation, with memory
  // back, works on the hardware.
  for (const bool device_only : {false, true}) {
    const char* const which = device_only ? "device memory" : "all memory";
    // --- start()
    {
      FakeRknnBoard board;
      const uint64_t heap = board.arena.live_heap_allocations();
      uint32_t refused = 0, degraded = 0;
      bool reached = false;
      for (uint32_t n = 0; n < 400 && !reached; ++n) {
        RknnDevice device;
        board.arena.fail_after(n, device_only);
        const RknnDevice::StartError error = device.start(board.device_config());
        reached = limit_not_reached(board.arena, device_only);
        if (error != RknnDevice::StartError::None) {
          ++refused;
          CHECK(!reached && error == RknnDevice::StartError::OutOfMemory && !device.started() && device.working_cores() == 0);
          CHECK(board.resources.all_off() && board.resources.unbalanced == 0 && board.lines.total_attached() == 0);
          CHECK(board.arena.live_device_allocations() == 0 && board.arena.live_heap_allocations() == heap);
          expect_clean(board);
          CHECK(device.start(board.device_config()) == RknnDevice::StartError::None);   // the same object, with memory back
        } else {
          degraded += !reached;   // (the last allocation it needs was the last one allowed, or it started without a thread, which poll() stands in for)
        }
        CHECK(device.started() && device.working_cores() == 3);
        {
          RknnHandJob job(board.arena);
          RknnJobHandle handle;
          const uint32_t started = tasks_started(board);
          CHECK(job.build(device, 500 + n) && device.submit(job.job(), &handle) == SubmitError::None && device.wait(handle, 5'000'000) == driver::FenceStatus::Done);
          CHECK(job.difference() <= 1 && tasks_started(board) == started + 1);
          job.destroy(device);
        }
        device.stop();
        CHECK(board.resources.all_off() && board.resources.unbalanced == 0 && board.lines.total_attached() == 0);
        CHECK(board.arena.live_device_allocations() == 0 && board.arena.live_heap_allocations() == heap);
        expect_clean(board);
      }
      printf("  start(), %s: %u attempts refused, %u started at the limit\n", which, refused, degraded);
      CHECK(reached && refused >= 1);
    }
    FakeRknnBoard board;
    RknnDevice device;
    CHECK(device.start(board.device_config()) == RknnDevice::StartError::None);
    const RknnCase test = make_rknn_case("3x3", NpuConvolutionKind::Standard, 40, 40, 32, 16, 3, 3, 1, 1, 1, 1, 1, 1, 600);
    // --- a job by hand: its buffers (create_buffer) and submit()
    {
      const uint64_t heap = board.arena.live_heap_allocations(), memory = buffers_live(board, device);
      uint32_t refused = 0;
      bool reached = false;
      for (uint32_t n = 0; n < 400 && !reached; ++n) {
        for (const bool fail : {true, false}) {
          RknnHandJob job(board.arena);
          RknnJobHandle handle;
          const uint32_t started = tasks_started(board);
          if (fail) board.arena.fail_after(n, device_only);
          const bool built = job.build(device, 700 + n);
          const bool ran = built && device.submit(job.job(), &handle) == SubmitError::None && device.wait(handle, 5'000'000) == driver::FenceStatus::Done;
          if (fail) reached = limit_not_reached(board.arena, device_only);
          CHECK(built == ran && tasks_started(board) == started + ran);
          if (ran) CHECK(job.difference() <= 1);
          if (!fail || reached) CHECK(ran);
          refused += fail && !ran;
          job.destroy(device);
          CHECK(buffers_live(board, device) == memory);
          expect_clean(board);
        }
        CHECK(board.arena.live_heap_allocations() == heap);
      }
      printf("  buffers and submit(), %s: %u attempts refused\n", which, refused);
      CHECK(reached && refused >= 1);
    }
    // --- keep_convolution(): refused, or kept for the CPU, or kept for the NPU
    {
      RknnNpu npu(device, board.arena);
      const uint64_t heap = board.arena.live_heap_allocations(), memory = buffers_live(board, device);
      uint32_t refused = 0, on_cpu = 0;
      bool reached = false;
      for (uint32_t n = 0; n < 400 && !reached; ++n) {
        for (const bool fail : {true, false}) {
          if (fail) board.arena.fail_after(n, device_only);
          const INeuralProcessingUnit::ConvolutionId id = npu.keep_convolution(test.c);
          if (fail) reached = limit_not_reached(board.arena, device_only);
          const bool hardware = id != 0 && npu.kept_in_hardware(id);
          if (!fail || reached) CHECK(hardware);
          refused += id == 0;
          on_cpu += id != 0 && !hardware;
          if (id != 0) {
            std::vector<uint8_t> result(test.expected.size(), 0xEE);
            const uint64_t by_npu = npu.hardware_runs(), by_cpu = npu.cpu_runs();
            const uint32_t started = tasks_started(board);
            CHECK(npu.run_convolution(id, test.input_view(), ArrayView<uint8_t>(result.data(), result.size())) && rknn_difference(result, test.expected) <= 1);
            CHECK(npu.hardware_runs() == by_npu + hardware && npu.cpu_runs() == by_cpu + !hardware && (tasks_started(board) != started) == hardware);
            npu.drop_convolution(id);
          }
          CHECK(board.arena.live_heap_allocations() == heap && buffers_live(board, device) == memory);
          expect_clean(board);
        }
      }
      printf("  keep_convolution(), %s: %u attempts refused, %u kept for the CPU\n", which, refused, on_cpu);
      CHECK(reached && npu.failed_jobs() == 0 && npu.quantized_in_hardware());
      CHECK(device_only ? (refused == 0 && on_cpu >= 5) : (refused >= 2 && on_cpu >= 5));
    }
    // --- run_convolution() of a convolution the NPU has, and add_quantized() (whose buffers are made at the first addition)
    {
      RknnNpu npu(device, board.arena);
      const INeuralProcessingUnit::ConvolutionId id = npu.keep_convolution(test.c);
      CHECK(id != 0 && npu.kept_in_hardware(id));
      const uint64_t heap = board.arena.live_heap_allocations(), memory = buffers_live(board, device);
      uint32_t short_of_memory = 0, by_cpu = 0;
      bool reached = false;
      for (uint32_t n = 0; n < 400 && !reached; ++n) {
        for (const bool fail : {true, false}) {
          std::vector<uint8_t> result(test.expected.size(), 0xEE);
          const uint64_t npu_before = npu.hardware_runs(), cpu_before = npu.cpu_runs();
          if (fail) board.arena.fail_after(n, device_only);
          const bool ran = npu.run_convolution(id, test.input_view(), ArrayView<uint8_t>(result.data(), result.size()));
          if (fail) reached = limit_not_reached(board.arena, device_only);
          if (ran) CHECK(rknn_difference(result, test.expected) <= 1);
          if (!fail || reached) CHECK(ran && npu.hardware_runs() == npu_before + 1 && npu.cpu_runs() == cpu_before);
          short_of_memory += fail && !reached;
          by_cpu += npu.cpu_runs() != cpu_before;
          CHECK(board.arena.live_heap_allocations() == heap && buffers_live(board, device) == memory);
          expect_clean(board);
        }
      }
      printf("  run_convolution(), %s: %u attempts with memory failing, %u computed by the CPU\n", which, short_of_memory, by_cpu);
      CHECK(reached && npu.failed_jobs() == 0 && npu.quantized_in_hardware());
      npu.drop_convolution(id);

      uint8_t a[200], b[200], expected[200];
      for (uint32_t i = 0; i < 200; ++i) a[i] = static_cast<uint8_t>(i * 3), b[i] = static_cast<uint8_t>(250 - i);
      const NpuQuantization q{rknn_float_bits(0.05f), 128}, qout{rknn_float_bits(0.08f), 120};
      CHECK(quantized::add(ArrayView<const uint8_t>(a, 200), q, ArrayView<const uint8_t>(b, 200), q, ArrayView<uint8_t>(expected, 200), qout));
      const uint64_t heap_before_add = board.arena.live_heap_allocations(), memory_before_add = buffers_live(board, device);
      uint32_t add_by_cpu = 0;
      reached = false;
      for (uint32_t n = 0; n < 400 && !reached; ++n) {
        for (const bool fail : {true, false}) {
          RknnNpu adder(device, board.arena);   // (a new one each time: the addition's buffers are made at its first addition)
          uint8_t out[200] = {};
          if (fail) board.arena.fail_after(n, device_only);
          const bool ran = adder.add_quantized(ArrayView<const uint8_t>(a, 200), q, ArrayView<const uint8_t>(b, 200), q, ArrayView<uint8_t>(out, 200), qout);
          if (fail) reached = limit_not_reached(board.arena, device_only);
          if (ran) CHECK(rknn_difference(std::vector<uint8_t>(out, out + 200), std::vector<uint8_t>(expected, expected + 200)) <= 1);
          if (!fail || reached) CHECK(ran && adder.hardware_runs() == 1 && adder.cpu_runs() == 0);
          CHECK(adder.hardware_runs() + adder.cpu_runs() == ran && adder.failed_jobs() == 0);
          add_by_cpu += adder.cpu_runs() != 0;
          adder.shutdown();
          CHECK(board.arena.live_heap_allocations() == heap_before_add && buffers_live(board, device) == memory_before_add);
          expect_clean(board);
        }
      }
      printf("  add_quantized(), %s: %u computed by the CPU\n", which, add_by_cpu);
      CHECK(reached && add_by_cpu >= 1);
    }
    expect_clean(board);
    device.stop();
    CHECK(board.arena.live_device_allocations() == 0 && board.resources.all_off() && board.resources.unbalanced == 0);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------
// The adapter when the hardware lets it down: every result is still right, and after kBreakAfter failures in a row the NPU is given up.
void test_fallback_after_failures() {
  FakeRknnBoard board;
  RknnDevice device;
  CHECK(device.start(board.device_config()) == RknnDevice::StartError::None);
  CountingCpuUnit cpu;
  {
    RknnNpu npu(device, board.arena, &cpu);
    const RknnCase test = make_rknn_case("3x3", NpuConvolutionKind::Standard, 10, 10, 16, 16, 3, 3, 1, 1, 1, 1, 1, 1, 700);
    const INeuralProcessingUnit::ConvolutionId id = npu.keep_convolution(test.c);
    CHECK(id != 0 && npu.kept_in_hardware(id) && cpu.kept == 0);
    auto run = [&] {
      std::vector<uint8_t> result(test.expected.size(), 0xEE);
      return npu.run_convolution(id, test.input_view(), ArrayView<uint8_t>(result.data(), result.size())) && rknn_difference(result, test.expected) <= 1;
    };
    CHECK(run() && npu.hardware_runs() == 1);
    TimePump pump(board.time);
    // One hung task: the run takes the job timeout, then the CPU computes it. The next run is the NPU's again.
    for (uint32_t c = 0; c < 3; ++c) board.core[c]->hang_next(1);
    CHECK(run() && npu.failed_jobs() == 1 && npu.cpu_runs() == 1 && npu.quantized_in_hardware());
    for (uint32_t c = 0; c < 3; ++c) board.core[c]->hang_next(0);
    CHECK(run() && run() && npu.hardware_runs() == 3 && npu.failed_jobs() == 1);
    // Two failures, a success, two failures: not yet given up (the count is of failures in a row).
    for (uint32_t round = 0; round < 2; ++round) {
      for (uint32_t c = 0; c < 3; ++c) board.core[c]->hang_next(2);
      CHECK(run() && run());
      for (uint32_t c = 0; c < 3; ++c) board.core[c]->hang_next(0);
      CHECK(npu.quantized_in_hardware() && run());
    }
    CHECK(npu.failed_jobs() == 5 && npu.cpu_runs() == 5 && npu.hardware_runs() == 5);
    // Three in a row.
    for (uint32_t c = 0; c < 3; ++c) board.core[c]->hang_next(100);
    CHECK(run() && run() && npu.quantized_in_hardware());
    CHECK(run() && !npu.quantized_in_hardware() && npu.failed_jobs() == 8);
    for (uint32_t c = 0; c < 3; ++c) board.core[c]->hang_next(0);
    const uint32_t started = tasks_started(board);
    CHECK(run() && run() && tasks_started(board) == started && npu.cpu_runs() == 10 && npu.failed_jobs() == 8);
    // Additions too.
    uint8_t a[40], b[40], out[40], expected[40];
    for (uint32_t i = 0; i < 40; ++i) a[i] = static_cast<uint8_t>(i * 5), b[i] = static_cast<uint8_t>(200 - i);
    const NpuQuantization q{rknn_float_bits(0.05f), 128};
    CHECK(quantized::add(ArrayView<const uint8_t>(a, 40), q, ArrayView<const uint8_t>(b, 40), q, ArrayView<uint8_t>(expected, 40), q));
    CHECK(npu.add_quantized(ArrayView<const uint8_t>(a, 40), q, ArrayView<const uint8_t>(b, 40), q, ArrayView<uint8_t>(out, 40), q) && memcmp(out, expected, 40) == 0);
    CHECK(cpu.additions == 1 && tasks_started(board) == started);
    // A convolution kept now is still kept (for when it is run), and computed on the CPU.
    CHECK(run_case(npu, test) == 0 && tasks_started(board) == started);
    npu.drop_convolution(id);
  }
  expect_only(board);
  device.stop();
  CHECK(board.resources.all_off() && board.resources.unbalanced == 0 && board.arena.live_device_allocations() == 0 && board.reset_mistakes == 0);
}

}  // namespace

int main() {
  const struct {
    const char* name;
    void (*run)();
  } tests[] = {{"registry life cycle", test_registry_life_cycle}, {"start sequence", test_start_sequence}, {"convolutions", test_convolutions},
               {"concurrency", test_concurrency},               {"failures", test_failures},             {"failures two", test_failures_two},
               {"IOMMU failure switches", test_iommu_switches},
               {"start failures", test_start_failures},         {"fallback after failures", test_fallback_after_failures}};
  for (const auto& test : tests) {
    printf("%s\n", test.name);
    fflush(stdout);
    test.run();
  }
  if (g_failed) {
    printf("RknnDeviceTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("RknnDeviceTest: all passed\n");
  return 0;
}
