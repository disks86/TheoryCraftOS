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

// MaliUtgardDevice and MaliUtgardResources against the board model (FakeMaliUtgardBoard), single-threaded (tests/KernelStubs.cpp: no thread starts,
// so the DeferredWork is pumped and every completion, timeout and power-down happens in poll(), which wait() calls on the virtual clock).
// Covers 4.3/7.1 (resources and their undo), 7 (start and its failures, allocation failure at every index), 10.1 (L2 flush, VM switch, soft reset after a
// job), 10.2/10.6 (GP, Mali-400 PP, Mali-450 broadcast and DLBU starts), 10.5 (heap growth), 14 (every line, polling, the combined line), 15.1
// (runtime PM, suspend/resume), 15.3 (timeouts, the hang limit, both recovery sequences, failed fences, a pipe that cannot be reset).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeMaliUtgardBoard.hpp"

using namespace hardware;
using namespace hardware::mali_utgard;
using drivertest::FakeMaliUtgardBoard;
using drivertest::FakeMaliUtgardGpu;
using Write = FakeMaliUtgardGpu::Write;
using Board = FakeMaliUtgardBoard;
using Status = driver::ResourceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kSecond = 1'000'000;

bool same(const std::vector<Write>& got, const std::vector<Write>& want) {
  bool ok = got.size() == want.size();
  for (size_t i = 0; ok && i < got.size(); ++i) ok = got[i].offset == want[i].offset && got[i].value == want[i].value;
  if (!ok) {
    printf("  writes:");
    for (const Write& w : got) printf(" %llx=%x", static_cast<unsigned long long>(w.offset), w.value);
    printf("\n");
  }
  return ok;
}

bool contains(const std::vector<Write>& writes, uint64_t offset, uint32_t value) {
  for (const Write& w : writes)
    if (w.offset == offset && w.value == value) return true;
  return false;
}

int64_t index_of(const std::vector<Write>& writes, uint64_t offset, uint32_t value, size_t from = 0) {
  for (size_t i = from; i < writes.size(); ++i)
    if (writes[i].offset == offset && writes[i].value == value) return static_cast<int64_t>(i);
  return -1;
}

void expect_clean(Board& board, int line) {
  const std::vector<std::string> v = board.gpu.violations();
  if (!v.empty()) {
    printf("FAILED line %d: %zu violations, first: %s\n", line, v.size(), v[0].c_str());
    ++g_failed;
  }
}

// A space, a 64 KiB buffer for the command lists and the job words over it.
struct Frame {
  UniquePointer<MaliUtgardAddressSpace> space;
  MaliUtgardBuffer lists;
  bool make(MaliUtgardDevice& device) { return device.create_address_space(&space) && device.create_buffer(*space, 64 * 1024, &lists); }
  GpSubmit gp() const {
    GpSubmit s;
    s.space = space.get();
    s.job.vs_start = lists.va, s.job.vs_end = lists.va + 0x100;
    s.job.plbu_start = lists.va + 0x1000, s.job.plbu_end = lists.va + 0x1100;
    s.job.heap_start = lists.va + 0x8000, s.job.heap_end = lists.va + 0x10000;
    return s;
  }
  PpSubmit pp(uint32_t count) const {
    PpSubmit s;
    s.space = space.get();
    s.pp_count = count;
    for (uint32_t k = 0; k < count; ++k) {
      s.tile_lists[k] = lists.va + 0x2000 + 0x100 * k;
      s.stacks[k] = lists.va + 0x4000 + 0x400 * k;
    }
    for (uint32_t w = 0; w < kPpFrameWords; ++w) s.frame.frame[w] = 0x100 + w;
    for (uint32_t u = 0; u < kPpWbUnits; ++u)
      for (uint32_t w = 0; w < reg::kWbWords; ++w) s.frame.wb[u][w] = 0x1000 * (u + 1) + w;
    return s;
  }
  void destroy(MaliUtgardDevice& device) {
    device.destroy_buffer(lists);
    CHECK(device.destroy_address_space(space));
  }
};

// --- 4.3 / 7.1: the resources.

void test_resources() {
  Board board(Model::Mali400, 0x1, true);
  MaliUtgardResources r;
  r.configure(&board.resources, board.device);
  CHECK(r.power_up() == Status::Ok && r.up() && r.assumed() == 0 && r.reset_count() == 1);
  CHECK(board.log.in_order({"power_on gpu@1c40000 ", "clock_enable gpu@1c40000 bus", "clock_enable gpu@1c40000 core", "reset_release gpu@1c40000 ",
                            "supply_enable gpu@1c40000 mali"}));
  board.log.clear();
  r.power_down();
  CHECK(board.log.in_order({"supply_disable gpu@1c40000 mali", "reset_assert gpu@1c40000 ", "clock_disable gpu@1c40000 core",
                            "clock_disable gpu@1c40000 bus", "power_off gpu@1c40000 "}));
  CHECK(board.resources.all_off() && !r.up() && board.resources.unbalanced == 0);
  r.power_down();   // idempotent
  CHECK(board.resources.unbalanced == 0);

  // A failure at each step undoes every earlier one.
  const char* steps[][2] = {{"power_on", ""}, {"clock_enable", "bus"}, {"clock_enable", "core"}, {"reset_release", ""}, {"supply_enable", "mali"}};
  const char* names[] = {"power domain", "clock bus", "clock core", "reset", "supply mali"};
  for (uint32_t i = 0; i < 5; ++i) {
    board.resources.fail(steps[i][0], steps[i][1], Status::Failed);
    CHECK(r.power_up() == Status::Failed && !r.up());
    CHECK(std::string(r.failed_step()) == names[i]);
    CHECK(board.resources.all_off() && board.resources.unbalanced == 0);
  }
  CHECK(r.power_up() == Status::Ok);
  r.power_down();
  // A timeout is a failure too.
  board.resources.fail("clock_enable", "core", Status::Timeout);
  CHECK(r.power_up() == Status::Timeout && board.resources.all_off());

  // Unsupported: left as the firmware set it, and named.
  board.resources.fail("clock_enable", "core", Status::Unsupported);
  board.resources.fail("supply_enable", "mali", Status::Unsupported);
  CHECK(r.power_up() == Status::Ok && r.assumed() == (MaliUtgardResources::kCoreClock | MaliUtgardResources::kSupply));
  r.power_down();
  CHECK(board.resources.all_off() && board.resources.unbalanced == 0);   // (the assumed ones are not switched off either)

  // The clocks are required (4.3); the rest is optional.
  driver::PlatformDevice bare = drivertest::FakePlatformBus::make("gpu@0", "arm,mali-400");
  MaliUtgardResources none;
  none.configure(&board.resources, bare);
  CHECK(none.power_up() == Status::NotFound && std::string(none.failed_step()) == "clock bus");
  drivertest::FakePlatformBus::add_reference(bare, driver::PlatformReferenceKind::Clock, "bus", 2);
  drivertest::FakePlatformBus::add_reference(bare, driver::PlatformReferenceKind::Clock, "core", 2);
  none.configure(&board.resources, bare);
  CHECK(none.power_up() == Status::Ok && none.assumed() == 0);
  none.power_down();
  CHECK(board.resources.all_off());

  // Several reset lines: by name; two unnamed lines are one line to the interface.
  driver::PlatformDevice hisi = drivertest::FakePlatformBus::make("gpu@1", "hisilicon,hi6220-mali");
  drivertest::FakePlatformBus::add_reference(hisi, driver::PlatformReferenceKind::Clock, "bus", 2);
  drivertest::FakePlatformBus::add_reference(hisi, driver::PlatformReferenceKind::Clock, "core", 2);
  drivertest::FakePlatformBus::add_reference(hisi, driver::PlatformReferenceKind::Reset, "ao_g3d", 3);
  drivertest::FakePlatformBus::add_reference(hisi, driver::PlatformReferenceKind::Reset, "media_g3d", 3);
  MaliUtgardResources two;
  two.configure(&board.resources, hisi);
  board.log.clear();
  CHECK(two.reset_count() == 2 && !two.resets_truncated() && two.power_up() == Status::Ok);
  CHECK(board.log.in_order({"reset_release gpu@1 ao_g3d", "reset_release gpu@1 media_g3d"}));
  board.resources.fail("reset_assert", "", Status::Failed);   // (a failure on the way down does not stop the rest)
  two.power_down();
  CHECK(board.log.in_order({"reset_assert gpu@1 media_g3d", "reset_assert gpu@1 ao_g3d", "clock_disable gpu@1 core", "clock_disable gpu@1 bus"}));
  drivertest::FakePlatformBus::add_reference(hisi, driver::PlatformReferenceKind::Reset, "", 3);
  drivertest::FakePlatformBus::add_reference(hisi, driver::PlatformReferenceKind::Reset, "", 3);
  two.configure(&board.resources, hisi);
  CHECK(two.reset_count() == 3 && two.resets_truncated());

  // No resource control: everything as the firmware set it.
  MaliUtgardResources firmware;
  firmware.configure(nullptr, board.device);
  CHECK(firmware.power_up() == Status::Ok && firmware.firmware_managed() && firmware.assumed() == 0x1F);
  firmware.power_down();
}

// --- 7: start and stop.

void test_start_mali400() {
  Board board(Model::Mali400, 0x3, true);
  const uint64_t heap_before = board.arena.live_heap_allocations(), device_before = board.arena.live_device_allocations();
  {
    MaliUtgardDevice device;
    CHECK(device.start(board.config()) == MaliUtgardDevice::StartError::None);
    CHECK(device.started() && device.powered() && !device.threaded());
    CHECK(device.topology().pp_count == 2 && device.topology().pp_mask == 0x3 && device.topology().has_pmu);
    CHECK(device.gp_version() == 0x0B070101 && device.pp_version() == 0xCD070101);
    CHECK(device.interrupt_driven(Pipe::Gp) && device.interrupt_driven(Pipe::Pp));
    CHECK(board.interrupts.attached(Board::kGpLine) == 1 && board.interrupts.attached(Board::kGpMmuLine) == 1);
    CHECK(board.interrupts.attached(Board::kPpLine) == 1 && board.interrupts.attached(Board::kPpLine + 1) == 1);
    CHECK(board.interrupts.attached(Board::kPpMmuLine) == 1 && board.interrupts.attached(Board::kPmuLine) == 0);   // (the PMU line is not used, 14)
    CHECK(board.gpu.pmu_off() == 0);
    // Every MMU translates through the empty space; the L2 is on; the processors are reset and armed.
    const uint32_t empty = board.gpu.mmu(0).dte;
    CHECK(empty != 0 && board.gpu.mmu(0).paging && board.gpu.mmu(1).dte == empty && board.gpu.mmu(2).dte == empty && board.gpu.mmu(2).paging);
    CHECK(board.gpu.mmu(0).int_mask == 3 && board.gpu.l2_enable(0) == 3 && board.gpu.l2_max_reads(0) == 0x1C);
    CHECK(board.gpu.gp_mask() == reg::kGpIrqMaskUsed && board.gpu.pp_int_mask(0) == reg::kPpIrqMaskUsed && board.gpu.pp_int_mask(1) == reg::kPpIrqMaskUsed);
    // 7.1 order: the PMU first, then the MMUs, the GP, the PPs, the L2 cache.
    const std::vector<Write> w = board.gpu.writes();
    const int64_t pmu = index_of(w, 0x2000 + reg::kPmuSwDelay, 0xFFFF), gp_mmu = index_of(w, 0x3000 + reg::kMmuCommand, reg::kMmuCommandHardReset),
                  gp = index_of(w, reg::kGpCmd, reg::kGpCmdSoftReset), pp = index_of(w, 0x8000 + reg::kPpCtrl, reg::kPpCtrlSoftReset),
                  l2 = index_of(w, 0x1000 + reg::kL2Enable, 3);
    CHECK(pmu >= 0 && pmu < gp_mmu && gp_mmu < gp && gp < pp && pp < l2);
    CHECK(board.resources.enable_count(board.device, "core") == 1 && board.resources.supply_count(board.device, "mali") == 1);
    CHECK(device.start(board.config()) == MaliUtgardDevice::StartError::BadConfig);   // (started already)
    device.stop();
    CHECK(!device.started() && !device.powered());
    CHECK(board.resources.all_off() && board.resources.unbalanced == 0 && board.interrupts.total_attached() == 0);
    device.stop();
  }
  CHECK(board.arena.live_heap_allocations() == heap_before && board.arena.live_device_allocations() == device_before);
  expect_clean(board, __LINE__);
}

void test_start_failures() {
  using E = MaliUtgardDevice::StartError;
  {
    Board board(Model::Mali400, 0x1, true);
    MaliUtgardDevice device;
    MaliUtgardDevice::Config c = board.config();
    c.time = nullptr;
    CHECK(device.start(c) == E::BadConfig);
    board.resources.fail("clock_enable", "core", Status::Failed);
    CHECK(device.start(board.config()) == E::Resources && std::string(device.failed_step()) == "clock core" && device.resource_status() == Status::Failed);
    CHECK(board.resources.all_off() && board.gpu.writes().empty());
    board.gpu.pmu_stuck = true;
    CHECK(device.start(board.config()) == E::PowerUp && board.resources.all_off() && board.interrupts.total_attached() == 0);
    board.gpu.pmu_stuck = false;
    board.gpu.mmu_reset_stuck = true;
    CHECK(device.start(board.config()) == E::UnitInit && std::string(device.failed_step()) == "GP MMU initialisation");
    CHECK(board.resources.all_off() && board.gpu.pmu_off() == 0x3F);   // the domains went off again
    board.gpu.mmu_reset_stuck = false;
    board.gpu.gp_soft_reset_stuck = true;
    CHECK(device.start(board.config()) == E::UnitInit && std::string(device.failed_step()) == "GP soft reset" && board.resources.all_off());
    board.gpu.gp_soft_reset_stuck = false;
    board.gpu.pp_soft_reset_stuck = true;
    CHECK(device.start(board.config()) == E::UnitInit && std::string(device.failed_step()) == "PP soft reset");
    board.gpu.pp_soft_reset_stuck = false;
    board.gpu.l2_stuck = true;
    CHECK(device.start(board.config()) == E::UnitInit && std::string(device.failed_step()) == "L2 cache initialisation");
    board.gpu.l2_stuck = false;
    // 1.3: a Mali-200 is refused, and so are versions that do not fit the compatible.
    board.gpu.gp_version = 0x0A070000;
    CHECK(device.start(board.config()) == E::Unsupported && std::string(device.failed_step()) == "Mali-200 is not supported");
    board.gpu.gp_version = 0x0D070100;   // a Mali-450 GP under arm,mali-400
    CHECK(device.start(board.config()) == E::Unsupported && board.resources.all_off());
    board.gpu.gp_version = 0x0B070101;
    CHECK(device.start(board.config()) == E::None);
    device.stop();
    CHECK(board.resources.all_off());
    expect_clean(board, __LINE__);
  }
  {
    // No gp line: discovery fails.
    Board board(Model::Mali400, 0x1, false);
    board.device.interrupt_count = 0;
    drivertest::FakePlatformBus::add_interrupt(board.device, "pp0", 70);
    MaliUtgardDevice device;
    CHECK(device.start(board.config()) == E::Discover && board.resources.all_off());
  }
  {
    // Memory running out at every allocation of start().
    Board board(Model::Mali450, 0x03, true, Board::Lines::Merged);
    const uint64_t heap_before = board.arena.live_heap_allocations(), device_before = board.arena.live_device_allocations();
    MaliUtgardDevice device;
    uint32_t n = 0;
    for (; n < 64; ++n) {
      board.arena.fail_after(n);
      const E result = device.start(board.config());
      board.arena.clear_failures();
      if (result == E::None) break;
      CHECK(result == E::OutOfMemory);
      CHECK(board.arena.live_heap_allocations() == heap_before && board.arena.live_device_allocations() == device_before);
      CHECK(board.resources.all_off() && board.interrupts.total_attached() == 0);
    }
    CHECK(n > 3 && n < 64 && device.started());
    device.stop();
    CHECK(board.arena.live_heap_allocations() == heap_before && board.arena.live_device_allocations() == device_before);
    expect_clean(board, __LINE__);
  }
}

// --- 10.1, 10.2: GP jobs.

void test_gp_jobs() {
  Board board(Model::Mali400, 0x1, true);
  MaliUtgardDevice device;
  CHECK(device.start(board.config()) == MaliUtgardDevice::StartError::None);
  Frame frame;
  CHECK(frame.make(device));
  const uint32_t flushes = board.gpu.l2_flushes(0);
  board.gpu.clear_log();
  MaliUtgardJobHandle job;
  CHECK(device.submit_gp(frame.gp(), &job) == SubmitError::None && job.pipe == Pipe::Gp && job.fence == 1);
  // 10.1: the L2 flush, then the VM switch (9.3), then the start (10.2).
  CHECK(board.gpu.l2_flushes(0) == flushes + 1 && board.gpu.mmu(0).dte == frame.space->directory());
  CHECK(same(board.gpu.writes_in(0x3000, 0x100), {{reg::kMmuCommand, reg::kMmuCommandEnableStall}, {reg::kMmuDteAddr, frame.space->directory()},
                                                 {reg::kMmuCommand, reg::kMmuCommandZapCache}, {reg::kMmuCommand, reg::kMmuCommandDisableStall}}));
  const std::vector<Write> w = board.gpu.writes();
  CHECK(index_of(w, 0x1000 + reg::kL2Command, reg::kL2CommandClearAll) < index_of(w, 0x3000 + reg::kMmuCommand, reg::kMmuCommandEnableStall));
  CHECK(board.gpu.gp_starts().size() == 1 && board.gpu.gp_starts()[0].vs_start == frame.lists.va && board.gpu.gp_starts()[0].heap_end == frame.lists.va + 0x10000);
  CHECK(device.wait(job, 1000) == driver::FenceStatus::TimedOut);
  board.gp_done();
  CHECK(device.wait(job, kSecond) == driver::FenceStatus::Done && device.failure(job) == JobFailure::None);
  // The soft reset after a good job is started at once, waited for before the next.
  CHECK(board.gpu.gp_soft_resets() == 2);
  // The same space again: ZAP_CACHE alone, no stall.
  board.gpu.clear_log();
  MaliUtgardJobHandle second;
  CHECK(device.submit_gp(frame.gp(), &second) == SubmitError::None && second.fence == 2);
  CHECK(same(board.gpu.writes_in(0x3000, 0x100), {{reg::kMmuCommand, reg::kMmuCommandZapCache}}));
  // Jobs queue behind the running one, in order.
  MaliUtgardJobHandle third;
  CHECK(device.submit_gp(frame.gp(), &third) == SubmitError::None && board.gpu.gp_starts().size() == 2);
  board.gp_done();
  CHECK(device.wait(second, kSecond) == driver::FenceStatus::Done && board.gpu.gp_starts().size() == 3);
  board.gp_done();
  CHECK(device.wait(third, kSecond) == driver::FenceStatus::Done);
  // A VS list ending first is not the end of the job.
  MaliUtgardJobHandle fourth;
  CHECK(device.submit_gp(frame.gp(), &fourth) == SubmitError::None);
  board.gpu.gp_complete(true, false);
  (void)board.interrupts.raise(Board::kGpLine);
  CHECK(device.wait(fourth, 1000) == driver::FenceStatus::TimedOut);
  board.gpu.gp_complete(false, true);
  (void)board.interrupts.raise(Board::kGpLine);
  CHECK(device.wait(fourth, kSecond) == driver::FenceStatus::Done);
  // An error: failed fence, Linux's recovery (a hard reset), and the next job runs.
  MaliUtgardJobHandle bad;
  CHECK(device.submit_gp(frame.gp(), &bad) == SubmitError::None);
  board.gpu.gp_raise(reg::kGpIrqAxiBusError);
  (void)board.interrupts.raise(Board::kGpLine);
  CHECK(device.wait(bad, kSecond) == driver::FenceStatus::Failed && device.failure(bad) == JobFailure::ProcessorError);
  CHECK(board.gpu.gp_hard_resets() == 1 && board.gpu.gp_mask() == reg::kGpIrqMaskUsed && device.statistics().recoveries == 1);
  MaliUtgardJobHandle after;
  board.gpu.clear_log();
  CHECK(device.submit_gp(frame.gp(), &after) == SubmitError::None);
  CHECK(contains(board.gpu.writes_in(0x3000, 0x100), reg::kMmuCommand, reg::kMmuCommandEnableStall));   // (the space was forgotten: switched again)
  board.gp_done();
  CHECK(device.wait(after, kSecond) == driver::FenceStatus::Done);
  // Bad submissions write nothing.
  board.gpu.clear_log();
  GpSubmit empty = frame.gp();
  empty.job.vs_end = empty.job.vs_start, empty.job.plbu_end = empty.job.plbu_start;
  MaliUtgardJobHandle none;
  CHECK(device.submit_gp(empty, &none) == SubmitError::BadJob && none.fence == 0);
  GpSubmit reversed = frame.gp();
  reversed.job.vs_end = reversed.job.vs_start - 8;
  CHECK(device.submit_gp(reversed, &none) == SubmitError::BadJob);
  GpSubmit odd = frame.gp();
  odd.job.plbu_end += 4;
  CHECK(device.submit_gp(odd, &none) == SubmitError::BadJob);
  GpSubmit spaceless = frame.gp();
  spaceless.space = nullptr;
  CHECK(device.submit_gp(spaceless, &none) == SubmitError::NoAddressSpace);
  CHECK(board.gpu.writes().empty());
  // The queue's depth.
  MaliUtgardJobHandle queued[kJobQueueDepth];
  for (uint32_t i = 0; i < kJobQueueDepth; ++i) CHECK(device.submit_gp(frame.gp(), &queued[i]) == SubmitError::None);
  CHECK(device.submit_gp(frame.gp(), &none) == SubmitError::QueueFull);
  for (uint32_t i = 0; i < kJobQueueDepth; ++i) {
    board.gp_done();
    CHECK(device.wait(queued[i], kSecond) == driver::FenceStatus::Done);
  }
  const MaliUtgardStatistics s = device.statistics();
  CHECK(s.jobs_done[0] == 5 + kJobQueueDepth && s.jobs_failed[0] == 1);
  frame.destroy(device);
  device.stop();
  expect_clean(board, __LINE__);
}

// --- 10.6, 10.8: Mali-400 PP jobs and their dependency on the GP job.

void test_pp_jobs_mali400() {
  Board board(Model::Mali400, 0x3, true);
  MaliUtgardDevice device;
  CHECK(device.start(board.config()) == MaliUtgardDevice::StartError::None);
  Frame frame;
  CHECK(frame.make(device));
  MaliUtgardJobHandle gp, pp;
  CHECK(device.submit_gp(frame.gp(), &gp) == SubmitError::None);
  PpSubmit render = frame.pp(2);
  render.after_gp = gp.fence;
  CHECK(device.submit_pp(render, &pp) == SubmitError::None && pp.pipe == Pipe::Pp && pp.fence == 1);
  CHECK(board.gpu.pp_starts().empty());   // waits for the GP job
  const uint32_t flushes = board.gpu.l2_flushes(0);
  board.gp_done();
  CHECK(device.wait(gp, kSecond) == driver::FenceStatus::Done);
  // Started now: the L2 flushed again, both PP MMUs on the space, each PP with its own tile stream and stack.
  CHECK(board.gpu.pp_starts().size() == 2 && board.gpu.l2_flushes(0) == flushes + 1);
  CHECK(board.gpu.mmu(1).dte == frame.space->directory() && board.gpu.mmu(2).dte == frame.space->directory());
  for (uint32_t k = 0; k < 2; ++k) {
    const FakeMaliUtgardGpu::PpStart start = board.gpu.pp_starts()[k];
    CHECK(start.pp == k && start.frame[0] == render.tile_lists[k] && start.frame[12] == render.stacks[k] && start.frame[5] == 0x105);
    CHECK(start.wb[0] == 0x1000 && start.wb[12 + 3] == 0x2003 && start.wb[24 + 11] == 0x300B);
  }
  // Done when both PPs have finished.
  board.gpu.pp_complete(0);
  (void)board.interrupts.raise(Board::kPpLine);
  CHECK(device.wait(pp, 1000) == driver::FenceStatus::TimedOut);
  board.gpu.pp_complete(1);
  (void)board.interrupts.raise(Board::kPpLine + 1);
  CHECK(device.wait(pp, kSecond) == driver::FenceStatus::Done);
  CHECK(board.gpu.pp_soft_resets(0) == 2 && board.gpu.pp_soft_resets(1) == 2);   // (the asynchronous soft reset after the job)
  // One PP only.
  MaliUtgardJobHandle one;
  CHECK(device.submit_pp(frame.pp(1), &one) == SubmitError::None && board.gpu.pp_starts().size() == 3 && board.gpu.pp_starts()[2].pp == 0);
  board.gpu.pp_complete(0);
  (void)board.interrupts.raise(Board::kPpLine);
  CHECK(device.wait(one, kSecond) == driver::FenceStatus::Done);
  // A failed GP job fails its PP job, which never starts.
  MaliUtgardJobHandle gp_bad, pp_after;
  CHECK(device.submit_gp(frame.gp(), &gp_bad) == SubmitError::None);
  render.after_gp = gp_bad.fence;
  CHECK(device.submit_pp(render, &pp_after) == SubmitError::None);
  board.gpu.gp_raise(reg::kGpIrqPlbInvalidCmd);
  (void)board.interrupts.raise(Board::kGpLine);
  CHECK(device.wait(pp_after, kSecond) == driver::FenceStatus::Failed && device.failure(pp_after) == JobFailure::Dependency);
  CHECK(device.failure(gp_bad) == JobFailure::ProcessorError && board.gpu.pp_starts().size() == 3);
  // A PP error: the job fails, every PP is hard reset (15.3 step 3).
  MaliUtgardJobHandle pp_bad;
  CHECK(device.submit_pp(frame.pp(2), &pp_bad) == SubmitError::None);
  board.gpu.pp_raise(1, reg::kPpIrqBusError);
  (void)board.interrupts.raise(Board::kPpLine + 1);
  CHECK(device.wait(pp_bad, kSecond) == driver::FenceStatus::Failed && device.failure(pp_bad) == JobFailure::ProcessorError);
  CHECK(board.gpu.pp_hard_resets(0) == 1 && board.gpu.pp_hard_resets(1) == 1);
  // Bad PP submissions.
  MaliUtgardJobHandle none;
  CHECK(device.submit_pp(frame.pp(3), &none) == SubmitError::BadJob);
  CHECK(device.submit_pp(frame.pp(0), &none) == SubmitError::BadJob);
  PpSubmit dlbu = frame.pp(1);
  dlbu.use_dlbu = true, dlbu.dlbu.plb_va = 0x100000;
  CHECK(device.submit_pp(dlbu, &none) == SubmitError::BadJob);   // no DLBU on Mali-400
  PpSubmit stack = frame.pp(1);
  stack.stacks[0] += 4;
  CHECK(device.submit_pp(stack, &none) == SubmitError::BadJob);
  PpSubmit tiles = frame.pp(1);
  tiles.tile_lists[0] = 0;
  CHECK(device.submit_pp(tiles, &none) == SubmitError::BadJob);
  PpSubmit future = frame.pp(1);
  future.after_gp = 100;
  CHECK(device.submit_pp(future, &none) == SubmitError::BadJob);
  frame.destroy(device);
  device.stop();
  expect_clean(board, __LINE__);
}

// --- 10.5: the tile heap.

void test_heap_growth() {
  Board board(Model::Mali400, 0x1, true);
  MaliUtgardDevice device;
  CHECK(device.start(board.config()) == MaliUtgardDevice::StartError::None);
  Frame frame;
  CHECK(frame.make(device));
  MaliUtgardHeap heap;
  CHECK(device.create_heap(*frame.space, 128 * 1024, &heap) && heap.backed() == kHeapInitialBytes && heap.size() == 128 * 1024);
  CHECK(frame.space->translate(heap.va()).has_value() && !frame.space->translate(heap.va() + kHeapInitialBytes).has_value());
  GpSubmit submit = frame.gp();
  submit.heap = &heap;
  MaliUtgardJobHandle job;
  CHECK(device.submit_gp(submit, &job) == SubmitError::None);
  CHECK(board.gpu.gp_latched_heap_start() == heap.va() && board.gpu.gp_latched_heap_end() == heap.va() + kHeapInitialBytes);
  // Out of memory at the end of the backed part: the heap doubles, the L2 is flushed, the GP MMU zapped, the range moved on.
  const uint32_t flushes = board.gpu.l2_flushes(0), zaps = board.gpu.mmu(0).zaps;
  board.gpu.gp_raise(reg::kGpIrqPlbuOutOfMem, heap.va() + kHeapInitialBytes);
  (void)board.interrupts.raise(Board::kGpLine);
  device.poll();
  CHECK(heap.backed() == 2 * kHeapInitialBytes && frame.space->translate(heap.va() + kHeapInitialBytes).has_value());
  CHECK(board.gpu.l2_flushes(0) == flushes + 1 && board.gpu.mmu(0).zaps == zaps + 1 && board.gpu.gp_mask() == reg::kGpIrqMaskUsed);
  CHECK(board.gpu.gp_latched_heap_start() == heap.va() + kHeapInitialBytes && board.gpu.gp_latched_heap_end() == heap.va() + 2 * kHeapInitialBytes);
  CHECK(device.statistics().heap_growths == 1);
  // Twice more: 128 KiB, the whole buffer.
  board.gpu.gp_raise(reg::kGpIrqPlbuOutOfMem);
  (void)board.interrupts.raise(Board::kGpLine);
  device.poll();
  CHECK(heap.backed() == 4 * kHeapInitialBytes && heap.piece_count() == 3);
  board.gp_done();
  CHECK(device.wait(job, kSecond) == driver::FenceStatus::Done);
  // The next job starts with the whole backed range; when that runs out the heap cannot grow: the job fails.
  CHECK(device.submit_gp(submit, &job) == SubmitError::None && board.gpu.gp_latched_heap_end() == heap.va() + heap.size());
  board.gpu.gp_raise(reg::kGpIrqPlbuOutOfMem);
  (void)board.interrupts.raise(Board::kGpLine);
  CHECK(device.wait(job, kSecond) == driver::FenceStatus::Failed && device.failure(job) == JobFailure::HeapExhausted);
  CHECK(board.gpu.gp_hard_resets() == 1);
  // A fixed heap cannot grow at all.
  MaliUtgardJobHandle fixed;
  CHECK(device.submit_gp(frame.gp(), &fixed) == SubmitError::None);
  board.gpu.gp_raise(reg::kGpIrqPlbuOutOfMem);
  (void)board.interrupts.raise(Board::kGpLine);
  CHECK(device.wait(fixed, kSecond) == driver::FenceStatus::Failed && device.failure(fixed) == JobFailure::HeapExhausted);
  // Growth that runs out of memory fails the job and leaves the heap as it was.
  MaliUtgardHeap big;
  CHECK(device.create_heap(*frame.space, 1 << 20, &big));
  submit.heap = &big;
  CHECK(device.submit_gp(submit, &job) == SubmitError::None);
  board.arena.fail_after(0, true);
  board.gpu.gp_raise(reg::kGpIrqPlbuOutOfMem);
  (void)board.interrupts.raise(Board::kGpLine);
  CHECK(device.wait(job, kSecond) == driver::FenceStatus::Failed && device.failure(job) == JobFailure::HeapExhausted && big.backed() == kHeapInitialBytes);
  board.arena.clear_failures();
  // A heap of another space is refused.
  Frame other;
  CHECK(other.make(device));
  GpSubmit foreign = other.gp();
  foreign.heap = &heap;
  MaliUtgardJobHandle none;
  CHECK(device.submit_gp(foreign, &none) == SubmitError::BadJob);
  device.destroy_heap(big);
  device.destroy_heap(heap);
  CHECK(!heap.valid() && frame.space->range_count() == 1);
  other.destroy(device);
  frame.destroy(device);
  device.stop();
  expect_clean(board, __LINE__);
}

// --- 14, 15.3: MMU faults and both recoveries.

void test_mmu_fault(MaliUtgardDevice::Recovery recovery) {
  Board board(Model::Mali400, 0x3, true);
  MaliUtgardDevice device;
  MaliUtgardDevice::Config config = board.config();
  config.recovery = recovery;
  CHECK(device.start(config) == MaliUtgardDevice::StartError::None);
  Frame frame;
  CHECK(frame.make(device));
  const uint32_t empty = board.gpu.mmu(0).dte;
  MaliUtgardJobHandle job;
  CHECK(device.submit_gp(frame.gp(), &job) == SubmitError::None);
  board.gpu.clear_log();
  board.gpu.mmu_fault(0, 0x00ABC123, true, 5);
  (void)board.interrupts.raise(Board::kGpMmuLine);
  CHECK(device.wait(job, kSecond) == driver::FenceStatus::Failed && device.failure(job) == JobFailure::MmuFault);
  const MmuFault fault = device.last_fault(0);
  CHECK(fault.page_fault && fault.address == 0x00ABC123 && fault.write && fault.bus_id == 5);
  const std::vector<Write> gp = board.gpu.writes_in(0, 0x100), mmu = board.gpu.writes_in(0x3000, 0x100);
  const std::vector<Write> all = board.gpu.writes();
  const int64_t stop = index_of(all, reg::kGpCmd, reg::kGpCmdStopBus), done = index_of(all, 0x3000 + reg::kMmuCommand, reg::kMmuCommandPageFaultDone),
                reset = index_of(all, reg::kGpCmd, reg::kGpCmdReset), mmu_reset = index_of(all, 0x3000 + reg::kMmuCommand, reg::kMmuCommandHardReset);
  if (recovery == MaliUtgardDevice::Recovery::Vendor) {
    // 15.3 vendor: stop the bus, the fault-flush directory, PAGE_FAULT_DONE, the hard reset, then the MMU reset.
    CHECK(stop >= 0 && stop < done && done < reset && reset < mmu_reset);
    // The write before PAGE_FAULT_DONE points the MMU at the fault-flush directory: neither the job's space nor the empty one.
    CHECK(all[static_cast<size_t>(done - 1)].offset == 0x3000 + reg::kMmuDteAddr && all[static_cast<size_t>(done - 1)].value != empty &&
          all[static_cast<size_t>(done - 1)].value != frame.space->directory());
  } else {
    // Linux: the hard reset (whose STOP_BUS comes after the mask), then the MMU reset; no PAGE_FAULT_DONE.
    CHECK(done < 0 && stop >= 0 && stop < reset && reset < mmu_reset);
  }
  CHECK(board.gpu.mmu(0).paging && !board.gpu.mmu(0).fault && board.gpu.mmu(0).dte == empty && board.gpu.mmu(0).int_mask == 3);
  CHECK(board.gpu.gp_hard_resets() == 1 && device.statistics().mmu_faults == 1);
  // The next job switches the MMU again and runs.
  MaliUtgardJobHandle next;
  CHECK(device.submit_gp(frame.gp(), &next) == SubmitError::None && board.gpu.mmu(0).dte == frame.space->directory());
  board.gp_done();
  CHECK(device.wait(next, kSecond) == driver::FenceStatus::Done);
  // A PP MMU fault: only the faulting MMU is reset, every PP is hard reset.
  MaliUtgardJobHandle pp;
  CHECK(device.submit_pp(frame.pp(2), &pp) == SubmitError::None);
  const uint32_t resets0 = board.gpu.mmu(1).resets, resets1 = board.gpu.mmu(2).resets;
  board.gpu.mmu_fault(2, 0x5000, false, 1);
  (void)board.interrupts.raise(Board::kPpMmuLine + 1);
  CHECK(device.wait(pp, kSecond) == driver::FenceStatus::Failed && device.failure(pp) == JobFailure::MmuFault);
  CHECK(board.gpu.mmu(1).resets == resets0 && board.gpu.mmu(2).resets == resets1 + 1 && board.gpu.mmu(2).dte == empty && board.gpu.mmu(2).paging);
  CHECK(board.gpu.pp_hard_resets(0) == 1 && board.gpu.pp_hard_resets(1) == 1 && device.last_fault(2).address == 0x5000);
  // A read bus error (no page-fault state) is a fault of the job too, and the MMU's interrupts come back with its reset.
  CHECK(device.submit_pp(frame.pp(2), &pp) == SubmitError::None);
  board.gpu.mmu_bus_error(1);
  (void)board.interrupts.raise(Board::kPpMmuLine);
  CHECK(device.wait(pp, kSecond) == driver::FenceStatus::Failed && board.gpu.mmu(1).int_mask == 3 && device.last_fault(1).bus_error);
  CHECK(device.submit_pp(frame.pp(2), &pp) == SubmitError::None);
  board.gpu.pp_complete(0);
  board.gpu.pp_complete(1);
  (void)board.interrupts.raise(Board::kPpLine);
  (void)board.interrupts.raise(Board::kPpLine + 1);
  CHECK(device.wait(pp, kSecond) == driver::FenceStatus::Done);
  frame.destroy(device);
  device.stop();
  expect_clean(board, __LINE__);
}

// --- 15.3: timeouts, the hang limit, a pipe that cannot be reset.

void test_timeouts() {
  Board board(Model::Mali400, 0x1, true);
  MaliUtgardDevice device;
  MaliUtgardDevice::Config config = board.config();
  config.hang_limit = 1;
  CHECK(device.start(config) == MaliUtgardDevice::StartError::None);
  Frame frame;
  CHECK(frame.make(device));
  MaliUtgardJobHandle job;
  CHECK(device.submit_gp(frame.gp(), &job) == SubmitError::None);
  const uint64_t begin = board.time.now_us();
  // Never ends: after 10 s a hard reset and a second run (hang_limit 1), after 10 s more the job fails.
  CHECK(device.wait(job, 30 * kSecond) == driver::FenceStatus::Failed && device.failure(job) == JobFailure::Timeout);
  const uint64_t took = board.time.now_us() - begin;
  CHECK(took >= 2 * kDefaultJobTimeoutUs && took < 2 * kDefaultJobTimeoutUs + kSecond);
  CHECK(board.gpu.gp_starts().size() == 2 && board.gpu.gp_hard_resets() == 2);
  const MaliUtgardStatistics s = device.statistics();
  CHECK(s.timeouts == 2 && s.resubmissions == 1 && s.recoveries == 2);
  // A job that finished but whose interrupt was never delivered is not taken for hung (15.3 step 1).
  CHECK(device.submit_gp(frame.gp(), &job) == SubmitError::None);
  board.gpu.gp_complete(true, true);   // (no raise)
  CHECK(device.wait(job, 11 * kSecond) == driver::FenceStatus::Done && device.statistics().timeouts == 2);
  // A pipe whose hard reset does not finish is lost: its queued jobs fail, the other pipe goes on, and a power cycle brings it back.
  MaliUtgardJobHandle stuck, behind;
  CHECK(device.submit_gp(frame.gp(), &stuck) == SubmitError::None && device.submit_gp(frame.gp(), &behind) == SubmitError::None);
  board.gpu.hard_reset_stuck = true;
  board.gpu.gp_raise(reg::kGpIrqAxiBusError);
  (void)board.interrupts.raise(Board::kGpLine);
  CHECK(device.wait(stuck, kSecond) == driver::FenceStatus::Failed && device.wait(behind, kSecond) == driver::FenceStatus::Failed);
  CHECK(device.failure(behind) == JobFailure::Stopped && device.lost(Pipe::Gp) && device.statistics().failed_recoveries == 1);
  MaliUtgardJobHandle pp;
  CHECK(device.submit_pp(frame.pp(1), &pp) == SubmitError::None);
  board.gpu.pp_complete(0);
  (void)board.interrupts.raise(Board::kPpLine);
  CHECK(device.wait(pp, kSecond) == driver::FenceStatus::Done);
  board.gpu.hard_reset_stuck = false;
  const uint64_t ups = device.statistics().power_ups;
  MaliUtgardJobHandle revived;
  CHECK(device.submit_gp(frame.gp(), &revived) == SubmitError::None && !device.lost(Pipe::Gp) && device.statistics().power_ups == ups + 1);
  board.gp_done();
  CHECK(device.wait(revived, kSecond) == driver::FenceStatus::Done);
  frame.destroy(device);
  device.stop();
  expect_clean(board, __LINE__);
}

// --- 14: no interrupt delivery, and the single combined line.

void test_polling() {
  Board board(Model::Mali400, 0x3, true);
  board.interrupts.refuse_attach = true;
  board.gpu.auto_complete = true;
  MaliUtgardDevice device;
  CHECK(device.start(board.config()) == MaliUtgardDevice::StartError::None);
  CHECK(!device.interrupt_driven(Pipe::Gp) && !device.interrupt_driven(Pipe::Pp) && board.interrupts.total_attached() == 0);
  Frame frame;
  CHECK(frame.make(device));
  for (uint32_t i = 0; i < 4; ++i) {
    MaliUtgardJobHandle gp, pp;
    CHECK(device.submit_gp(frame.gp(), &gp) == SubmitError::None);
    PpSubmit render = frame.pp(2);
    render.after_gp = gp.fence;
    CHECK(device.submit_pp(render, &pp) == SubmitError::None);
    CHECK(device.wait(pp, kSecond) == driver::FenceStatus::Done && device.wait(gp, 0) == driver::FenceStatus::Done);
  }
  frame.destroy(device);
  device.stop();
  expect_clean(board, __LINE__);
}

void test_combined_line() {
  // The DB8500: one `combined` line for every unit, no PMU (4.2).
  Board board(Model::Mali400, 0x1, false, Board::Lines::Combined);
  MaliUtgardDevice device;
  CHECK(device.start(board.config()) == MaliUtgardDevice::StartError::None);
  CHECK(board.interrupts.attached(Board::kCombinedLine) == 1 && board.interrupts.total_attached() == 1 && device.interrupt_driven(Pipe::Pp));
  CHECK(!device.topology().has_pmu);
  Frame frame;
  CHECK(frame.make(device));
  MaliUtgardJobHandle gp, pp;
  CHECK(device.submit_gp(frame.gp(), &gp) == SubmitError::None && device.submit_pp(frame.pp(1), &pp) == SubmitError::None);
  CHECK(!board.interrupts.raise(Board::kCombinedLine));   // nothing pending: not ours
  board.gpu.gp_complete(true, true);
  CHECK(board.interrupts.raise(Board::kCombinedLine));
  CHECK(device.wait(gp, kSecond) == driver::FenceStatus::Done);
  board.gpu.pp_complete(0);
  CHECK(board.interrupts.raise(Board::kCombinedLine));
  CHECK(device.wait(pp, kSecond) == driver::FenceStatus::Done);
  frame.destroy(device);
  device.stop();
  CHECK(board.interrupts.total_attached() == 0);
  expect_clean(board, __LINE__);
}

// --- 10.6, 7.7, 15.3: Mali-450 through the broadcast unit.

void test_mali450() {
  // (Two PPs: with the merged line and the PMU that is eight interrupts, as many as a PlatformDevice holds; see the status file, R1.)
  Board board(Model::Mali450, 0x03, true, Board::Lines::Merged);
  MaliUtgardDevice device;
  CHECK(device.start(board.config()) == MaliUtgardDevice::StartError::None);
  CHECK(device.topology().pp_count == 2 && device.topology().l2_mask == 0x3 && device.interrupt_driven(Pipe::Pp));
  CHECK(board.interrupts.attached(Board::kPpMergedLine) == 1 && board.interrupts.attached(Board::kPpLine) == 0);   // (the merged line instead)
  CHECK(board.gpu.bcast_mask() == 0x030000u && board.gpu.bcast_interrupts() == 0x03);
  CHECK(board.gpu.dlbu(1) == 0xFFF00000u && (board.gpu.dlbu(0) & 1u) == 1u);
  Frame frame;
  CHECK(frame.make(device));
  CHECK(frame.space->translate(kDlbuPageVa).has_value());   // 9.4
  // A per-PP tile stream on one PP.
  board.gpu.clear_log();
  const uint32_t flushes0 = board.gpu.l2_flushes(0), flushes1 = board.gpu.l2_flushes(1);
  MaliUtgardJobHandle pp;
  PpSubmit render = frame.pp(1);
  CHECK(device.submit_pp(render, &pp) == SubmitError::None);
  CHECK(board.gpu.l2_flushes(1) == flushes1 + 1 && board.gpu.l2_flushes(0) == flushes0);   // the PPs' cache only (10.1)
  CHECK(board.gpu.bcast_mask() == 0x030001u && board.gpu.dlbu(6) == 0);
  const std::vector<Write> bw = board.gpu.writes_in(0x16000, 0x1100);
  CHECK(bw.size() == kPpFrameWords + 36 + 1 && bw.back().offset == reg::kPpCtrl && bw.back().value == reg::kPpCtrlStartRendering);
  CHECK(board.gpu.pp_starts().size() == 1 && board.gpu.pp_starts()[0].pp == 0);
  {
    const FakeMaliUtgardGpu::PpStart start = board.gpu.pp_starts()[0];
    CHECK(start.frame[0] == render.tile_lists[0] && start.frame[12] == render.stacks[0] && start.frame[7] == 0x107 && start.wb[13] == 0x2001);
  }
  board.gpu.pp_complete(0);
  CHECK(board.interrupts.raise(Board::kPpMergedLine));
  CHECK(device.wait(pp, kSecond) == driver::FenceStatus::Done);
  CHECK(!board.interrupts.raise(Board::kPpMergedLine));   // no PP job: not ours
  // The soft reset after it went once through the broadcast region (7.5), to the job's PP only.
  CHECK(contains(board.gpu.writes_in(0x16000, 0x1100), reg::kPpCtrl, reg::kPpCtrlSoftReset));
  CHECK(board.gpu.pp_soft_resets(0) == 2 && board.gpu.pp_soft_resets(1) == 1);
  // Both PPs: done when both are.
  render = frame.pp(2);
  CHECK(device.submit_pp(render, &pp) == SubmitError::None && board.gpu.pp_starts().size() == 3);
  for (uint32_t k = 0; k < 2; ++k) {
    const FakeMaliUtgardGpu::PpStart start = board.gpu.pp_starts()[1 + k];
    CHECK(start.pp == k && start.frame[0] == render.tile_lists[k] && start.frame[12] == render.stacks[k]);
  }
  board.gpu.pp_complete(1);
  CHECK(board.interrupts.raise(Board::kPpMergedLine));
  CHECK(device.wait(pp, 1000) == driver::FenceStatus::TimedOut);
  board.gpu.pp_complete(0);
  CHECK(board.interrupts.raise(Board::kPpMergedLine));
  CHECK(device.wait(pp, kSecond) == driver::FenceStatus::Done);
  // With the DLBU: frame word 0 is the DLBU page, the DLBU gets the job's words.
  board.gpu.clear_log();
  PpSubmit dlbu = frame.pp(2);
  dlbu.use_dlbu = true;
  dlbu.tile_lists[0] = dlbu.tile_lists[1] = 0;
  dlbu.dlbu = DlbuJob{frame.lists.va, (2u << 16) | 3u, 0x30000001u, 0};
  MaliUtgardJobHandle balanced;
  CHECK(device.submit_pp(dlbu, &balanced) == SubmitError::None);
  CHECK(board.gpu.dlbu(6) == 0x03 && board.gpu.dlbu(2) == frame.lists.va && board.gpu.dlbu(3) == ((2u << 16) | 3u) && board.gpu.bcast_mask() == 0x030003u);
  const std::vector<FakeMaliUtgardGpu::PpStart> starts = board.gpu.pp_starts();
  CHECK(starts.size() == 5 && starts[3].frame[0] == kDlbuPageVa && starts[4].frame[0] == kDlbuPageVa);
  board.gpu.pp_complete(0);
  board.gpu.pp_complete(1);
  CHECK(board.interrupts.raise(Board::kPpMergedLine));
  CHECK(device.wait(balanced, kSecond) == driver::FenceStatus::Done);
  // A misaligned DLBU PLB is refused.
  dlbu.dlbu.plb_va += 0x100;
  MaliUtgardJobHandle none;
  CHECK(device.submit_pp(dlbu, &none) == SubmitError::BadJob);
  // A PP error: BCAST silenced (written to BCAST itself), every PP hard reset one by one, BCAST back.
  CHECK(device.submit_pp(frame.pp(2), &pp) == SubmitError::None);
  board.gpu.clear_log();
  board.gpu.pp_raise(1, reg::kPpIrqInvalidPlistCommand);
  CHECK(board.interrupts.raise(Board::kPpMergedLine));
  CHECK(device.wait(pp, kSecond) == driver::FenceStatus::Failed && device.failure(pp) == JobFailure::ProcessorError);
  CHECK(same(board.gpu.writes_in(0x13000, 0x1000), {{reg::kBcastBroadcastMask, 0}, {reg::kBcastInterruptMask, 0},
                                                    {reg::kBcastBroadcastMask, 0x030000}, {reg::kBcastInterruptMask, 0x03}}));
  CHECK(board.gpu.writes_in(0x16000, 0x1100).empty());   // (not the Linux quirk of 15.3)
  CHECK(board.gpu.pp_hard_resets(0) == 1 && board.gpu.pp_hard_resets(1) == 1);
  // A GP job and a PP job of the next frame run at the same time.
  MaliUtgardJobHandle gp;
  CHECK(device.submit_pp(frame.pp(2), &pp) == SubmitError::None && device.submit_gp(frame.gp(), &gp) == SubmitError::None);
  CHECK(board.gpu.gp_running() && board.gpu.pp_rendering(0) && board.gpu.pp_rendering(1));
  board.gp_done();
  board.gpu.pp_complete(0);
  board.gpu.pp_complete(1);
  CHECK(board.interrupts.raise(Board::kPpMergedLine));
  CHECK(device.wait(gp, kSecond) == driver::FenceStatus::Done && device.wait(pp, kSecond) == driver::FenceStatus::Done);
  // A PP MMU fault on Mali-450: each PP MMU reset through its own registers, never through the broadcast region.
  CHECK(device.submit_pp(frame.pp(2), &pp) == SubmitError::None);
  board.gpu.clear_log();
  board.gpu.mmu_fault(2, 0x9000, true, 3);
  (void)board.interrupts.raise(Board::kPpMmuLine + 1);
  CHECK(device.wait(pp, kSecond) == driver::FenceStatus::Failed && device.failure(pp) == JobFailure::MmuFault);
  CHECK(board.gpu.writes_in(0x15000, 0x100).empty() && contains(board.gpu.writes_in(0x05000, 0x100), reg::kMmuCommand, reg::kMmuCommandHardReset));
  frame.destroy(device);
  device.stop();
  CHECK(board.resources.all_off());
  expect_clean(board, __LINE__);
}

void test_mali450_two_groups() {
  // PP0 and PP4: L2 caches 1 and 2 are flushed for a PP job; the per-PP lines are used (no merged line listed).
  Board board(Model::Mali450, 0x11, true);
  MaliUtgardDevice device;
  CHECK(device.start(board.config()) == MaliUtgardDevice::StartError::None);
  CHECK(device.topology().pp_count == 2 && device.topology().l2_mask == 0x7 && board.interrupts.attached(Board::kPpLine + 4) == 1);
  Frame frame;
  CHECK(frame.make(device));
  const uint32_t f1 = board.gpu.l2_flushes(1), f2 = board.gpu.l2_flushes(2);
  MaliUtgardJobHandle pp;
  PpSubmit render = frame.pp(2);
  CHECK(device.submit_pp(render, &pp) == SubmitError::None);
  CHECK(board.gpu.l2_flushes(1) == f1 + 1 && board.gpu.l2_flushes(2) == f2 + 1 && board.gpu.bcast_mask() == 0x110011u);
  CHECK(board.gpu.pp_frame_word(4, 12) == render.stacks[1] && board.gpu.pp_frame_word(4, 0) == render.tile_lists[1]);
  for (const uint32_t i : {0u, 4u}) {
    board.gpu.pp_complete(i);
    (void)board.interrupts.raise(Board::kPpLine + i);
  }
  CHECK(device.wait(pp, kSecond) == driver::FenceStatus::Done);
  frame.destroy(device);
  device.stop();
  expect_clean(board, __LINE__);
}

// --- 15.1: runtime power management, suspend and resume.

void test_power() {
  Board board(Model::Mali400, 0x1, true);
  MaliUtgardDevice device;
  CHECK(device.start(board.config()) == MaliUtgardDevice::StartError::None);
  Frame frame;
  CHECK(frame.make(device));
  MaliUtgardJobHandle job;
  CHECK(device.submit_gp(frame.gp(), &job) == SubmitError::None);
  board.gp_done();
  CHECK(device.wait(job, kSecond) == driver::FenceStatus::Done);
  // 200 ms idle: powered down, the PMU last, then the resources.
  board.time.advance(kAutosuspendUs - 1000);
  device.poll();
  CHECK(device.powered());
  board.gpu.clear_log();
  board.log.clear();
  board.time.advance(2000);
  device.poll();
  CHECK(!device.powered() && board.resources.all_off() && board.gpu.pmu_off() == 0x3F && device.statistics().power_downs == 1);
  CHECK(board.gpu.writes().back().offset == 0x2000 + reg::kPmuIntClear);   // Mali-400: every domain off, no wait (7.3)
  CHECK(board.log.in_order({"supply_disable gpu@1c40000 mali", "power_off gpu@1c40000 "}));
  // Lines raised while powered down touch nothing.
  CHECK(!board.interrupts.raise(Board::kGpLine) && !board.interrupts.raise(Board::kPpMmuLine));
  // The next job powers up again (section 7) and runs.
  CHECK(device.submit_gp(frame.gp(), &job) == SubmitError::None);
  CHECK(device.powered() && board.gpu.pmu_off() == 0 && board.gpu.mmu(0).dte == frame.space->directory() && device.statistics().power_ups == 1);
  board.gp_done();
  CHECK(device.wait(job, kSecond) == driver::FenceStatus::Done);
  // Never while a job runs.
  CHECK(device.submit_gp(frame.gp(), &job) == SubmitError::None);
  board.time.advance(kSecond);
  device.poll();
  CHECK(device.powered());
  board.gp_done();
  CHECK(device.wait(job, kSecond) == driver::FenceStatus::Done);
  // A power-up that fails fails the job; the next one tries again.
  board.time.advance(kSecond);
  device.poll();
  CHECK(!device.powered());
  board.resources.fail("clock_enable", "core", Status::Failed);
  CHECK(device.submit_gp(frame.gp(), &job) == SubmitError::None);
  CHECK(device.wait(job, kSecond) == driver::FenceStatus::Failed && device.failure(job) == JobFailure::PowerFailed && board.resources.all_off());
  board.gpu.pmu_stuck = true;
  CHECK(device.submit_gp(frame.gp(), &job) == SubmitError::None);
  CHECK(device.wait(job, kSecond) == driver::FenceStatus::Failed && board.resources.all_off() && device.statistics().power_up_failures == 2);
  board.gpu.pmu_stuck = false;
  // Suspend waits for the jobs and powers down; nothing is taken until resume, which runs section 7 again.
  CHECK(device.submit_gp(frame.gp(), &job) == SubmitError::None);
  board.time.at(5000, [&] { board.gp_done(); });
  CHECK(device.suspend() && !device.powered() && board.resources.all_off() && device.wait(job, 0) == driver::FenceStatus::Done);
  MaliUtgardJobHandle none;
  CHECK(device.submit_gp(frame.gp(), &none) == SubmitError::Stopped);
  CHECK(device.resume() && device.powered() && board.gpu.pmu_off() == 0);
  CHECK(device.submit_gp(frame.gp(), &job) == SubmitError::None);
  board.gp_done();
  CHECK(device.wait(job, kSecond) == driver::FenceStatus::Done);
  // A resume that cannot power up refuses jobs.
  CHECK(device.suspend());
  board.resources.fail("power_on", "", Status::Failed);
  CHECK(!device.resume() && device.submit_gp(frame.gp(), &none) == SubmitError::Stopped);
  CHECK(device.resume());
  // A suspend whose job never ends gives up (and takes jobs again).
  MaliUtgardDevice::Config quick = board.config();
  frame.destroy(device);
  device.stop();
  quick.job_timeout_us = 2000;
  quick.autosuspend_us = 0;
  CHECK(device.start(quick) == MaliUtgardDevice::StartError::None);
  CHECK(frame.make(device));
  CHECK(device.submit_gp(frame.gp(), &job) == SubmitError::None);
  CHECK(device.suspend() && device.failure(job) == JobFailure::Timeout);   // (the timeout ends it, then the GPU goes down)
  CHECK(device.resume());
  board.time.advance(10 * kSecond);
  device.poll();
  CHECK(device.powered());   // (autosuspend 0: never)
  frame.destroy(device);
  device.stop();
  CHECK(board.resources.all_off() && board.resources.unbalanced == 0);
  expect_clean(board, __LINE__);
}

// --- 9.1, 9.3: address spaces and buffers.

void test_memory() {
  Board board(Model::Mali400, 0x1, true);
  MaliUtgardDevice device;
  UniquePointer<MaliUtgardAddressSpace> early;
  CHECK(!device.create_address_space(&early));   // (not started)
  CHECK(device.start(board.config()) == MaliUtgardDevice::StartError::None);
  const uint32_t empty = board.gpu.mmu(0).dte;
  Frame frame;
  CHECK(frame.make(device));
  CHECK(frame.space->translate(frame.lists.va).value() == frame.lists.memory.bus() && frame.lists.va != 0);
  CHECK(board.gpu.l2_pages_cleared(0).size() >= 1);   // the page table written was invalidated in the L2 (9.3)
  MaliUtgardJobHandle job;
  CHECK(device.submit_gp(frame.gp(), &job) == SubmitError::None);
  CHECK(!device.destroy_address_space(frame.space) && frame.space);   // a queued job uses it
  board.gp_done();
  CHECK(device.wait(job, kSecond) == driver::FenceStatus::Done);
  // A buffer destroyed while its space is loaded: the TLB is zapped.
  const uint32_t zaps = board.gpu.mmu(0).zaps;
  MaliUtgardBuffer extra;
  CHECK(device.create_buffer(*frame.space, 8192, &extra));
  device.destroy_buffer(extra);
  CHECK(board.gpu.mmu(0).zaps == zaps + 1 && !extra.valid());
  // The idle MMU goes back to the empty space before the directory is freed.
  device.destroy_buffer(frame.lists);
  CHECK(device.destroy_address_space(frame.space) && !frame.space && board.gpu.mmu(0).dte == empty);
  // Out of memory while making a buffer: nothing left behind.
  CHECK(device.create_address_space(&frame.space));
  const uint64_t live = board.arena.live_device_allocations();
  board.arena.fail_after(0, true);
  MaliUtgardBuffer failed;
  CHECK(!device.create_buffer(*frame.space, 4096, &failed) && !failed.valid());
  board.arena.clear_failures();
  CHECK(board.arena.live_device_allocations() == live);
  CHECK(device.destroy_address_space(frame.space));
  device.stop();
  expect_clean(board, __LINE__);
}

}  // namespace

int main() {
  test_resources();
  test_start_mali400();
  test_start_failures();
  test_gp_jobs();
  test_pp_jobs_mali400();
  test_heap_growth();
  test_mmu_fault(MaliUtgardDevice::Recovery::Vendor);
  test_mmu_fault(MaliUtgardDevice::Recovery::Linux);
  test_timeouts();
  test_polling();
  test_combined_line();
  test_mali450();
  test_mali450_two_groups();
  test_power();
  test_memory();
  if (g_failed) {
    printf("MaliUtgardDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliUtgardDeviceTest: all passed\n");
  return 0;
}
