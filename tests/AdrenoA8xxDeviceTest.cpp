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

// The A8xx device (AdrenoA8xxDevice; docs/Hardware/Qualcomm/AdrenoA8xx.md sections 7, 10, 14 and 15) on the whole board: probe and first
// power-up of every chip, submission and retirement through the GPU line, a hang caught by the submission timeout and recovered (the in-flight
// fences fail, the next submission runs), a GMU watchdog bite recovered with the GMU forced off, suspend with the rings drained and resume, a
// suspend that cannot drain, a start failing at every allocation and at every GMU mapping with nothing left allocated, mapped, attached or on,
// missing firmware, a GMU that does not boot, polling without interrupt lines, and several threads submitting at once.
//
// Built twice: with HostThreads (the deferred work has a thread) and with ADRENO_A8XX_DEVICE_PUMP on KernelStubs (no thread: wait() and poll()
// pump the thread half).
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAdrenoA8xxDeviceBoard.hpp"

using namespace hardware;
using namespace hardware::adreno_a8xx;
using drivertest::FakeAdrenoA8xxDeviceBoard;
namespace cs = hardware::adreno_cs;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kIrqs[] = {FakeAdrenoA8xxDeviceBoard::kGpuIrq, FakeAdrenoA8xxDeviceBoard::kHfiIrq, FakeAdrenoA8xxDeviceBoard::kGmuIrq,
                              FakeAdrenoA8xxDeviceBoard::kSmmuIrq};

SubmitResult submit(FakeAdrenoA8xxDeviceBoard& board, uint32_t ring, uint32_t context = 1) {
  const cs::SubmitCmd cmd{0x10000000, 16, cs::CmdType::Buffer};
  SubmitRequest request;
  request.ring = ring;
  request.context_seqno = context;
  request.has_pagetable = true;
  request.ttbr0 = 0x8000'0000;
  request.cmds = ArrayView<const cs::SubmitCmd>(&cmd, 1);
  return board.device.submit(request);
}

// Nothing of the device is left anywhere.
void check_nothing_left(FakeAdrenoA8xxDeviceBoard& board, int line) {
  const bool clean = board.arena.live_device_allocations() == 0 && board.arena.live_heap_allocations() == 0 && board.resources.all_off() &&
                     board.gmu_memory.regions.empty() && board.lines.total_attached() == 0 && board.llcc.none_active();
  if (!clean) {
    printf("FAILED line %d: left: device %llu heap %llu off %d gmu %zu lines %u llc %d\n", line,
           static_cast<unsigned long long>(board.arena.live_device_allocations()),
           static_cast<unsigned long long>(board.arena.live_heap_allocations()), board.resources.all_off(), board.gmu_memory.regions.size(),
           board.lines.total_attached(), board.llcc.none_active());
    ++g_failed;
  }
}

void test_start_every_chip() {
  for (const ChipInfo& chip : chip_catalog()) {
    FakeAdrenoA8xxDeviceBoard board(chip);
    board.set_slice_fuse(all_slices(chip));
    CHECK(board.map_ok);
    const DeviceStep step = board.device.start(board.config());
    CHECK(step == DeviceStep::None);
    if (step != DeviceStep::None) {
      printf("  %s: start failed at %s (gmu %s, resume %s, cp %s)\n", chip.name, device_step_name(step),
             gmu_prepare_status_name(board.device.gmu_prepare().status), adreno_gmu::resume_step_name(board.device.gmu_resume().gmu.failed),
             cp_start_step_name(board.device.cp_start().failed));
      continue;
    }
    CHECK(board.device.state() == DeviceState::Running);
#ifndef ADRENO_A8XX_DEVICE_PUMP
    CHECK(board.device.threaded());
#else
    CHECK(!board.device.threaded());
#endif
    for (uint32_t i = 0; i < 4; ++i) CHECK(board.device.line_attached(i));
    for (uint32_t irq : kIrqs) CHECK(board.lines.attached(irq) == 1);
    CHECK(board.cp->started());
    CHECK(board.device.slice_mask() == all_slices(chip));
    CHECK(board.device.gmem_bytes() == gmem_bytes(chip, all_slices(chip)));
    CHECK(board.device.chip_id() == chip_id_with_slices(chip, chip.chip_id, all_slices(chip)));
    CHECK(board.violations().empty());
    for (const std::string& v : board.violations()) printf("  %s: %s\n", chip.name, v.c_str());
    board.device.stop();
    CHECK(board.device.state() == DeviceState::Off);
    check_nothing_left(board, __LINE__);
    board.device.stop();   // twice: nothing happens
  }
}

void test_submit_and_retire() {
  FakeAdrenoA8xxDeviceBoard board(chip_catalog()[0]);
  CHECK(board.device.start(board.config()) == DeviceStep::None);
  for (uint32_t ring = 0; ring < board.device.rings(); ++ring) {
    for (int i = 0; i < 3; ++i) {
      const SubmitResult result = submit(board, ring, 1 + i);
      CHECK(result.status == SubmitStatus::Ok);
      if (ring == 0) CHECK(result.doorbell);   // (another ring is reached through a preemption)
      CHECK(board.device.wait(ring, result.fence, 1'000'000) == driver::FenceStatus::Done);
    }
  }
  CHECK(board.lines.raised(FakeAdrenoA8xxDeviceBoard::kGpuIrq) > 0);
  CHECK(board.device.recoveries() == 0);
  // Refusals: a ring past the last, no command.
  CHECK(submit(board, board.device.rings()).status == SubmitStatus::BadRequest);
  SubmitRequest empty;
  empty.context_seqno = 1;
  CHECK(board.device.submit(empty).status == SubmitStatus::BadRequest);
  CHECK(board.device.wait(0, 0, 10) == driver::FenceStatus::Failed);
  CHECK(board.device.wait(9, 1, 10) == driver::FenceStatus::Failed);
  // Frequency: through the GMU.
  // (The GPU boots at its highest level: 900 MHz is the current one.)
  CHECK(board.device.set_frequency(900'000'000) == adreno_gmu::DcvsStatus::Unchanged);
  CHECK(board.device.set_frequency(300'000'000) == adreno_gmu::DcvsStatus::Ok);
  board.device.stop();
  check_nothing_left(board, __LINE__);
  CHECK(submit(board, 0).status == SubmitStatus::NotRunning);
}

void test_hang_recovery() {
  FakeAdrenoA8xxDeviceBoard board(chip_catalog()[0]);
  CHECK(board.device.start(board.config()) == DeviceStep::None);
  // The CP stops fetching: the fence does not move.
  board.cp->broken = true;
  const SubmitResult hung = submit(board, 0);
  CHECK(hung.status == SubmitStatus::Ok);
  CHECK(board.device.wait(0, hung.fence, 1'000) == driver::FenceStatus::TimedOut);
  CHECK(board.device.recoveries() == 0);
  // The CP comes back after the reset (the model's SQE runs again once hw_init rewrites it).
  board.cp->broken = false;
  // Past the submission timeout: the next housekeeping recovers.
  board.time.advance(kSubmitTimeoutUs + 1);
  board.device.poll();
  CHECK(board.device.wait(0, hung.fence, 2'000'000) == driver::FenceStatus::Failed);
  CHECK(board.device.recoveries() == 1);
  CHECK(board.device.state() == DeviceState::Running);
  CHECK(board.gpu.peek(reg::gpu::kCpSqeCntl) == 1);   // halted (3) for the reset, then started again by hw_init
  // Step 2: the state was captured before the reset. The board's CP has no crash dumper, so its first script timed out and the rest went over
  // AHB; the capture is whole all the same.
  CHECK(board.device.snapshots() == 1);
  CHECK(board.device.last_snapshot().ok());
  CHECK(board.device.last_snapshot().crash_dumper_failed);
  CHECK(board.device.last_snapshot().crash_dumper_status == AdrenoA8xxCrashDumper::Status::Timeout);
  CHECK(board.device.snapshot().size() > 1000 && board.device.snapshot()[0] == snapshot_format::kHeader);
  CHECK(board.device.snapshot()[2] == snapshot_format::kVersion && board.device.snapshot()[3] == board.device.chip_id());
  // Step 3's report is kept.
  CHECK(board.device.last_recovery().stop.ok());
  CHECK(board.device.cx_collapse_failures() == 0);
  // The next submission runs.
  const SubmitResult next = submit(board, 0);
  CHECK(next.status == SubmitStatus::Ok);
  CHECK(board.device.wait(0, next.fence, 1'000'000) == driver::FenceStatus::Done);
  CHECK(board.violations().empty());
  board.device.stop();
  check_nothing_left(board, __LINE__);
}

void test_gmu_watchdog_recovery() {
  FakeAdrenoA8xxDeviceBoard board(chip_catalog()[0]);
  CHECK(board.device.start(board.config()) == DeviceStep::None);
  const uint32_t slumbers = board.firmware.slumbers;
  // A watchdog bite on the GMU's AO line.
  board.gmu.poke(board.names.gmu_byte(adreno_gmu::reg::gmu::kGmuAoHostInterruptStatus), adreno_gmu::kAoWdogBite);
  CHECK(board.lines.raise(FakeAdrenoA8xxDeviceBoard::kGmuIrq));
  for (int i = 0; i < 200 && board.device.recoveries() == 0; ++i) {
    board.device.poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(board.device.recoveries() == 1);
  CHECK(board.device.gmu_faults() == 1);
  CHECK(board.firmware.slumbers == slumbers);   // forced off: no PREPARE_SLUMBER to a hung GMU
  CHECK(board.device.snapshots() == 0);         // a hung GMU cannot grant the GPU vote: no capture
  CHECK(board.device.state() == DeviceState::Running);
  const SubmitResult next = submit(board, 1);
  CHECK(next.status == SubmitStatus::Ok);
  CHECK(board.device.wait(1, next.fence, 1'000'000) == driver::FenceStatus::Done);
  board.device.stop();
  check_nothing_left(board, __LINE__);
}

void test_capture_state() {
  FakeAdrenoA8xxDeviceBoard board(chip_catalog()[0]);
  // Not running: refused.
  CHECK(board.device.capture_state().status == SnapshotStatus::GxOff);
  CHECK(board.device.start(board.config()) == DeviceStep::None);
  const SnapshotReport report = board.device.capture_state();
  CHECK(report.ok() && report.sections > 10 && board.device.snapshots() == 1);
  CHECK(report.dwords == board.device.snapshot().size());
  // Automatic captures off: recovery takes none, an explicit request still does.
  FakeAdrenoA8xxDeviceBoard quiet(chip_catalog()[0]);
  hardware::adreno_a8xx::DeviceConfig config = quiet.config();
  config.snapshot_parts = 0;
  CHECK(quiet.device.start(config) == DeviceStep::None);
  quiet.cp->broken = true;
  const SubmitResult hung = submit(quiet, 0);
  CHECK(hung.status == SubmitStatus::Ok);
  quiet.cp->broken = false;
  quiet.time.advance(kSubmitTimeoutUs + 1);
  quiet.device.poll();
  CHECK(quiet.device.wait(0, hung.fence, 2'000'000) == driver::FenceStatus::Failed);
  CHECK(quiet.device.recoveries() == 1 && quiet.device.snapshots() == 0);
  CHECK(quiet.device.capture_state().ok() && quiet.device.snapshots() == 1);
  board.device.stop();
  quiet.device.stop();
  check_nothing_left(board, __LINE__);
  check_nothing_left(quiet, __LINE__);
}

// A stalled SMMU fault the stall policy keeps for a dump: the state is captured over AHB while the transaction is held (no crash dumper), then
// the transaction is terminated.
void test_smmu_fault_dump() {
  FakeAdrenoA8xxDeviceBoard board(chip_catalog()[0]);
  CHECK(board.device.start(board.config()) == DeviceStep::None);
  const size_t resumes = board.bank.writes_to(cs::cb::kResume).size();
  board.bank.poke(cs::cb::kFsr, cs::fsr::kPf | cs::fsr::kSs);
  CHECK(board.lines.raise(FakeAdrenoA8xxDeviceBoard::kSmmuIrq));
  for (int i = 0; i < 5000 && board.bank.writes_to(cs::cb::kResume).size() == resumes; ++i) {
    board.device.poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(board.device.smmu_faults() == 1);
  CHECK(board.device.snapshots() == 1);
  CHECK(board.device.last_snapshot().ok() && board.device.last_snapshot().scripts == 0);
  if (!board.device.last_snapshot().ok()) printf("  snapshot: %s\n", snapshot_status_name(board.device.last_snapshot().status));
  CHECK(board.gpu.peek(reg::gpu::kCpCrashDumpCntl) == 0 && !board.gpu.written(reg::gpu::kCpCrashDumpCntl));
  // The dump was taken: the held transaction is terminated.
  CHECK(board.bank.writes_to(cs::cb::kResume).size() == resumes + 1);
  CHECK(!board.bank.writes_to(cs::cb::kResume).empty() && board.bank.writes_to(cs::cb::kResume).back() == cs::cb::kResumeTerminate);
  CHECK(board.device.state() == DeviceState::Running);
  board.device.stop();
  check_nothing_left(board, __LINE__);
}

void test_suspend_resume() {
  FakeAdrenoA8xxDeviceBoard board(chip_catalog()[0]);
  CHECK(board.device.start(board.config()) == DeviceStep::None);
  const SubmitResult done = submit(board, 0);
  CHECK(board.device.wait(0, done.fence, 1'000'000) == driver::FenceStatus::Done);
  CHECK(board.device.suspend());
  CHECK(board.device.state() == DeviceState::Suspended);
  CHECK(board.resources.all_off());
  CHECK(board.firmware.rsc_sleeps >= 1);
  CHECK(submit(board, 0).status == SubmitStatus::NotRunning);
  CHECK(board.device.suspend());   // already
  CHECK(board.device.resume());
  CHECK(board.device.state() == DeviceState::Running);
  CHECK(board.device.resume());    // already
  const SubmitResult after = submit(board, 2);
  CHECK(after.status == SubmitStatus::Ok);
  CHECK(board.device.wait(2, after.fence, 1'000'000) == driver::FenceStatus::Done);

  // A suspend with a ring that cannot drain: false, its submission failed, everything off; the resume brings it back.
  board.cp->broken = true;
  const SubmitResult stuck = submit(board, 0);
  CHECK(stuck.status == SubmitStatus::Ok);
  CHECK(!board.device.suspend());
  CHECK(board.device.state() == DeviceState::Suspended);
  CHECK(board.resources.all_off());
  CHECK(board.device.wait(0, stuck.fence, 1'000) == driver::FenceStatus::Failed);
  board.cp->broken = false;
  CHECK(board.device.resume());
  const SubmitResult again = submit(board, 0);
  CHECK(board.device.wait(0, again.fence, 1'000'000) == driver::FenceStatus::Done);

  // A resume whose GMU does not boot: Lost, everything off, work refused.
  CHECK(board.device.suspend());
  board.firmware.boots = false;
  CHECK(!board.device.resume());
  CHECK(board.device.state() == DeviceState::Lost);
  CHECK(board.device.failed_step() == DeviceStep::Resume);
  CHECK(board.resources.all_off());
  CHECK(submit(board, 0).status == SubmitStatus::NotRunning);
  CHECK(!board.device.suspend());
  board.device.stop();
  check_nothing_left(board, __LINE__);
}

void test_start_failures() {
  // Every allocation from the arena failing in turn, then none.
  bool reached = false;
  for (uint32_t n = 0; n < 400 && !reached; ++n) {
    FakeAdrenoA8xxDeviceBoard board(chip_catalog()[0]);
    board.arena.fail_after(n);
    const DeviceStep step = board.device.start(board.config());
    board.arena.clear_failures();
    if (step == DeviceStep::None) {
      reached = true;
      board.device.stop();
    } else {
      CHECK(board.device.state() == DeviceState::Off);
      CHECK(board.device.failed_step() == step);
    }
    check_nothing_left(board, __LINE__);
  }
  CHECK(reached);
  // Every GMU mapping failing in turn.
  reached = false;
  for (int n = 0; n < 16 && !reached; ++n) {
    FakeAdrenoA8xxDeviceBoard board(chip_catalog()[0]);
    board.gmu_memory.fail_at = n;
    const DeviceStep step = board.device.start(board.config());
    if (step == DeviceStep::None) {
      reached = true;
      board.device.stop();
    } else {
      CHECK(step == DeviceStep::Gmu);
    }
    check_nothing_left(board, __LINE__);
  }
  CHECK(reached);
  {
    // No firmware at all.
    FakeAdrenoA8xxDeviceBoard board(chip_catalog()[0]);
    hardware::driver::MemoryFirmwareSource none{ArrayView<const hardware::driver::MemoryFirmwareSource::Image>{}};
    DeviceConfig config = board.config();
    config.firmware = &none;
    CHECK(board.device.start(config) == DeviceStep::Firmware);
    CHECK(board.device.firmware_status() != FirmwareStatus::Ok);
    check_nothing_left(board, __LINE__);
    // Then with it: the same object starts.
    CHECK(board.device.start(board.config()) == DeviceStep::None);
    board.device.stop();
    check_nothing_left(board, __LINE__);
  }
  {
    // A GMU that never boots.
    FakeAdrenoA8xxDeviceBoard board(chip_catalog()[0]);
    board.firmware.boots = false;
    CHECK(board.device.start(board.config()) == DeviceStep::Resume);
    check_nothing_left(board, __LINE__);
  }
  {
    // A GEN2 chip whose slice fuse reads nothing.
    FakeAdrenoA8xxDeviceBoard board(drivertest::a8xx_chip(Chip::A840));
    board.set_slice_fuse(0);
    CHECK(board.device.start(board.config()) == DeviceStep::Resume);
    check_nothing_left(board, __LINE__);
  }
  {
    // A context bank whose TLB sync never finishes.
    FakeAdrenoA8xxDeviceBoard board(chip_catalog()[0]);
    board.bank.poke(cs::cb::kTlbStatus, 1);
    CHECK(board.device.start(board.config()) == DeviceStep::SmmuBank);
    check_nothing_left(board, __LINE__);
  }
  {
    // Incomplete configuration, and a second start of a running device.
    FakeAdrenoA8xxDeviceBoard board(chip_catalog()[0]);
    DeviceConfig config = board.config();
    config.gmu = nullptr;
    CHECK(board.device.start(config) == DeviceStep::Input);
    config = board.config();
    config.rings = 0;
    CHECK(board.device.start(config) == DeviceStep::Input);
    config = board.config();
    config.soc.command_db = nullptr;
    CHECK(board.device.start(config) == DeviceStep::Gmu);
    check_nothing_left(board, __LINE__);
    CHECK(board.device.start(board.config()) == DeviceStep::None);
    CHECK(board.device.start(board.config()) == DeviceStep::Input);
    board.device.stop();
    check_nothing_left(board, __LINE__);
  }
}

void test_polling() {
  // No interrupt lines: every routine is polled.
  FakeAdrenoA8xxDeviceBoard board(chip_catalog()[0]);
  board.lines.refuse_attach = true;
  CHECK(board.device.start(board.config()) == DeviceStep::None);
  for (uint32_t i = 0; i < 4; ++i) CHECK(!board.device.line_attached(i));
  for (int i = 0; i < 5; ++i) {
    const SubmitResult result = submit(board, 0);
    CHECK(result.status == SubmitStatus::Ok);
    CHECK(board.device.wait(0, result.fence, 1'000'000) == driver::FenceStatus::Done);
  }
  board.device.stop();
  check_nothing_left(board, __LINE__);
  // No IInterruptLines at all.
  DeviceConfig config = board.config();
  config.interrupts = nullptr;
  CHECK(board.device.start(config) == DeviceStep::None);
  const SubmitResult result = submit(board, 3);
  CHECK(board.device.wait(3, result.fence, 1'000'000) == driver::FenceStatus::Done);
  board.device.stop();
  check_nothing_left(board, __LINE__);
}

void test_threads() {
  FakeAdrenoA8xxDeviceBoard board(chip_catalog()[0]);
  CHECK(board.device.start(board.config()) == DeviceStep::None);
  constexpr int kPerThread = 40;
  std::atomic<int> done{0}, failed{0};
  std::vector<std::thread> threads;
  for (uint32_t ring = 0; ring < 4; ++ring) {
    threads.emplace_back([&, ring] {
      for (int i = 0; i < kPerThread; ++i) {
        SubmitResult result;
        do {
          result = submit(board, ring, 1 + (i & 3));
          if (result.status == SubmitStatus::Full) std::this_thread::yield();
        } while (result.status == SubmitStatus::Full);
        if (result.status != SubmitStatus::Ok) {
          ++failed;
          continue;
        }
        if (board.device.wait(ring, result.fence, 5'000'000) == driver::FenceStatus::Done) ++done;
        else ++failed;
      }
    });
  }
  // Another thread polls meanwhile (as a timer would).
  std::atomic<bool> stop{false};
  std::thread poller([&] {
    while (!stop.load()) {
      board.device.poll();
      std::this_thread::yield();
    }
  });
  for (std::thread& t : threads) t.join();
  stop = true;
  poller.join();
  CHECK(done.load() == 4 * kPerThread);
  CHECK(failed.load() == 0);
  CHECK(board.device.recoveries() == 0);
  board.device.stop();
  check_nothing_left(board, __LINE__);
}

}  // namespace

int main() {
  test_start_every_chip();
  test_submit_and_retire();
  test_hang_recovery();
  test_gmu_watchdog_recovery();
  test_capture_state();
  test_smmu_fault_dump();
  test_suspend_resume();
  test_start_failures();
  test_polling();
  test_threads();
  if (g_failed) {
    printf("AdrenoA8xxDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxDeviceTest: all passed\n");
  return 0;
}
