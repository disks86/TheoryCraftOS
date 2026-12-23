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

// MaliCsfDevice against the board of tests/FakeMaliCsfBoard.hpp (docs/Hardware/Arm/MaliValhallCsf.md 7.1, 7.6, 15.2, 15.3, 15.4, 17): the start
// sequence and its undoing after a failure at each step and at each allocation; runtime suspend and the fast and slow resumes; the watchdog and a
// firmware fatal error leading to a full reset; a reset deferred while suspended; a reset that fails leaving the device unusable; VMs and groups.
#include <stdio.h>
#include <string>
#include "FakeMaliCsfBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfDevice.hpp"

using namespace hardware::mali_csf;
using drivertest::FakeMaliCsfBoard;

namespace {

int failures = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
      ++failures;                                                      \
    }                                                                  \
  } while (0)

using Device = hardware::driver::PlatformDevice;

bool clean(FakeMaliCsfBoard& board) {
  bool ok = true;
  for (const std::string& v : board.violations()) {
    printf("  violation: %s\n", v.c_str());
    ok = false;
  }
  return ok;
}

// Everything given back: memory, clocks, supplies, domains, interrupt lines.
bool released(FakeMaliCsfBoard& board) {
  const bool memory = board.arena.live_device_allocations() == 0 && board.arena.live_heap_allocations() == 0;
  const bool resources = board.resources.all_off() && board.resources.unbalanced == 0;
  const bool lines = board.lines.total_attached() == 0;
  if (!memory) printf("  live: %llu device, %llu heap\n", (unsigned long long)board.arena.live_device_allocations(), (unsigned long long)board.arena.live_heap_allocations());
  if (!resources) printf("  resources left on\n");
  return memory && resources && lines;
}

DeviceGroup one_queue_group(uint32_t vm) {
  static const DeviceQueue queue{1, 4096};
  DeviceGroup g;
  g.vm = vm;
  g.priority = GroupPriority::Medium;
  g.compute_core_mask = g.fragment_core_mask = 0x50005;
  g.tiler_core_mask = 1;
  g.max_compute_cores = g.max_fragment_cores = 4;
  g.max_tiler_cores = 1;
  g.queues = ArrayView<const DeviceQueue>(&queue, 1);
  return g;
}

void test_start_and_stop() {
  FakeMaliCsfBoard board;
  MaliCsfDevice device;
  CHECK(device.state() == DeviceState::Off);
  MaliCsfDeviceConfig config = board.config();
  CHECK(board.described_ok);
  CHECK(device.start(config) == Status::Ok);
  CHECK(device.state() == DeviceState::Active);
  CHECK(device.failed_step() == StartStep::None);
  CHECK(StringView(device.firmware_name().view()).equals(StringView("arm/mali/arch10.8/mali_csffw.bin")));
  CHECK(board.mcu.boots == 1);
  CHECK(StringView(device.name()).equals(StringView("Mali-G610")));
  CHECK(device.interrupts() && device.interrupts()->polling());
  CHECK(!device.service_threaded());
  // The clocks run, the L2 is on, AS0 holds the MCU VM.
  CHECK(board.resources.enable_count(board.device(), "core") == 1);
  CHECK(device.mmu()->active_vm(0) != nullptr);
  CHECK(device.start(config) == Status::Busy);   // (already started)
  device.stop();
  CHECK(device.state() == DeviceState::Off);
  CHECK(released(board));
  CHECK(clean(board));
  // Started again on the same board: a second boot.
  CHECK(device.start(board.config()) == Status::Ok);
  CHECK(board.mcu.boots == 2);
  device.stop();
  CHECK(released(board));
}

void test_bad_config() {
  MaliCsfDevice device;
  MaliCsfDeviceConfig config;
  CHECK(device.start(config) == Status::InvalidArgument);
  CHECK(device.failed_step() == StartStep::Config);
  CHECK(device.state() == DeviceState::Off);
  device.stop();   // (nothing to stop)
}

void test_no_firmware() {
  FakeMaliCsfBoard::Options options;
  FakeMaliCsfBoard board(options);
  MaliCsfDevice device;
  MaliCsfDeviceConfig config = board.config();
  hardware::driver::MemoryFirmwareSource empty{ArrayView<const hardware::driver::MemoryFirmwareSource::Image>()};
  config.firmware = &empty;
  CHECK(device.start(config) == Status::NotFound);
  CHECK(device.failed_step() == StartStep::NoFirmware);
  CHECK(StringView(device.firmware_name().view()).equals(StringView("arm/mali/arch10.8/mali_csffw.bin")));
  CHECK(device.state() == DeviceState::Off);
  CHECK(released(board));
  // No source at all (the AArch64 host).
  config.firmware = nullptr;
  CHECK(device.start(config) == Status::NotFound && device.failed_step() == StartStep::NoFirmware);
  CHECK(released(board));
}

void test_bad_firmware() {
  FakeMaliCsfBoard::Options options;
  options.image.resize(16);   // (truncated header)
  FakeMaliCsfBoard board(options);
  MaliCsfDevice device;
  CHECK(device.start(board.config()) != Status::Ok);
  CHECK(device.failed_step() == StartStep::Firmware);
  CHECK(device.firmware_error() != FirmwareError::None);
  CHECK(released(board));
}

void test_unsupported_gpu() {
  FakeMaliCsfBoard::Options options;
  options.gpu_id = 0x9000'0000;   // (arch 9: Valhall job manager, not CSF)
  FakeMaliCsfBoard board(options);
  MaliCsfDevice device;
  CHECK(device.start(board.config()) == Status::Unsupported);
  CHECK(device.failed_step() == StartStep::Unsupported);
  CHECK(released(board));
}

void test_step_failures() {
  {
    FakeMaliCsfBoard board;
    board.resources.fail("clock_enable", "core", hardware::driver::ResourceStatus::Failed);
    MaliCsfDevice device;
    CHECK(device.start(board.config()) != Status::Ok);
    CHECK(device.failed_step() == StartStep::Clocks || device.failed_step() == StartStep::Resources);
    CHECK(released(board));
  }
  {
    FakeMaliCsfBoard board;
    board.gpu.reset_never = true;
    MaliCsfDevice device;
    CHECK(device.start(board.config()) == Status::Timeout);
    CHECK(device.failed_step() == StartStep::SoftReset);
    CHECK(released(board));
  }
  {
    FakeMaliCsfBoard board;
    board.gpu.l2_never = true;
    MaliCsfDevice device;
    CHECK(device.start(board.config()) == Status::Timeout);
    CHECK(device.failed_step() == StartStep::L2);
    CHECK(released(board));
  }
  {
    FakeMaliCsfBoard board;
    board.mcu.boot_never = true;
    MaliCsfDevice device;
    CHECK(device.start(board.config()) != Status::Ok);
    CHECK(device.failed_step() == StartStep::Boot);
    CHECK(released(board));
  }
}

// Every allocation of the start fails in turn; each failure leaves nothing behind.
void test_allocation_failures() {
  uint32_t tried = 0;
  for (uint32_t n = 0; n < 4000; ++n) {
    FakeMaliCsfBoard board;
    MaliCsfDevice device;
    board.arena.fail_after(n);
    const Status s = device.start(board.config());
    board.arena.clear_failures();
    if (s == Status::Ok) {
      device.stop();
      CHECK(released(board));
      break;
    }
    ++tried;
    CHECK(device.state() == DeviceState::Off);
    if (!released(board)) {
      printf("  (allocation %u, step %s)\n", n, start_step_name(device.failed_step()));
      ++failures;
      break;
    }
  }
  CHECK(tried > 10);
}

// 15.2: the idle suspend after kAutosuspendUs, the fast resume on wake(), the groups kept.
void test_autosuspend_and_fast_resume() {
  FakeMaliCsfBoard board;
  MaliCsfDevice device;
  CHECK(device.start(board.config()) == Status::Ok);
  uint32_t vm = 0, group = 0;
  CHECK(device.create_vm(0, &vm) == Status::Ok && vm == 1);
  CHECK(device.create_group(one_queue_group(vm), &group) == Status::Ok && group != 0);
  device.service();
  CHECK(device.state() == DeviceState::Active);
  board.time.advance(kAutosuspendUs + 1000);
  device.service();
  CHECK(device.state() == DeviceState::Suspended);
  CHECK(board.resources.enable_count(board.device(), "core") == 0);
  CHECK(board.mcu.halts == 1);
  CHECK(device.counters().runtime_suspends == 1 && device.counters().suspend_failures == 0);
  CHECK(device.next_service_us() == 0);
  // wake(): clocks on, the fast restart (no new boot of the firmware image), the group still there.
  CHECK(device.wake() == Status::Ok);
  CHECK(device.state() == DeviceState::Active);
  CHECK(device.counters().fast_resumes == 1 && device.counters().slow_resumes == 0);
  CHECK(board.resources.enable_count(board.device(), "core") == 1);
  DeviceQueueInfo info;
  CHECK(device.queue_info(group, 0, &info) == Status::Ok && info.ring_va != 0 && info.pointers_va != 0);
  // suspend() / resume() directly; a second suspend is a no-op.
  CHECK(device.suspend() == Status::Ok);
  CHECK(device.suspend() == Status::Ok);
  CHECK(device.counters().runtime_suspends == 2);
  CHECK(device.resume() == Status::Ok);
  CHECK(device.resume() == Status::Ok);
  CHECK(device.counters().resumes == 2);
  // Autosuspend off: no suspend however long it idles.
  device.set_autosuspend(false);
  board.time.advance(10 * kAutosuspendUs);
  device.service();
  CHECK(device.state() == DeviceState::Active);
  CHECK(device.destroy_vm(vm) == Status::Busy);   // (its group is alive)
  CHECK(device.destroy_group(group) == Status::Ok);
  CHECK(device.destroy_group(group) == Status::NotFound);
  CHECK(device.destroy_vm(vm) == Status::Ok);
  CHECK(device.destroy_vm(vm) == Status::NotFound);
  device.stop();
  CHECK(released(board));
  CHECK(clean(board));
}

// 15.2: a halt that does not finish leaves the device suspended with a full reset for the resume (a slow boot).
void test_failed_suspend_slow_resume() {
  FakeMaliCsfBoard board;
  MaliCsfDevice device;
  CHECK(device.start(board.config()) == Status::Ok);
  device.set_autosuspend(false);
  board.mcu.halt_never = true;
  CHECK(device.suspend() != Status::Ok);
  CHECK(device.state() == DeviceState::Suspended);
  CHECK(device.counters().suspend_failures == 1);
  CHECK(board.resources.enable_count(board.device(), "core") == 0);
  board.mcu.halt_never = false;
  const uint32_t boots = board.mcu.boots;
  CHECK(device.resume() == Status::Ok);
  CHECK(device.counters().slow_resumes == 1 && device.counters().fast_resumes == 0);
  CHECK(board.mcu.boots == boots + 1);
  device.stop();
  CHECK(released(board));
}

// 15.3: a PING not answered leads to the full reset of 15.4.
void test_watchdog_reset() {
  FakeMaliCsfBoard board;
  MaliCsfDevice device;
  CHECK(device.start(board.config()) == Status::Ok);
  device.set_autosuspend(false);
  CHECK(device.next_service_us() != 0);
  board.time.advance(13'000'000);
  device.service();
  CHECK(device.counters().watchdog_pings == 1 && device.counters().watchdog_timeouts == 0);
  CHECK(board.mcu.pings == 1);
  board.mcu.ignore_pings = true;
  const uint32_t boots = board.mcu.boots;
  board.time.advance(13'000'000);
  device.service();
  CHECK(device.counters().watchdog_timeouts == 1);
  CHECK(device.counters().resets == 1 && device.counters().failed_resets == 0);
  CHECK(device.state() == DeviceState::Active);
  CHECK(board.mcu.boots == boots + 1);   // (the slow restart)
  CHECK(!device.reset_pending());
  device.stop();
  CHECK(released(board));
}

// 9.4, 15.4: a group destroyed while the MMU is stuck. The unmap of its pointer page in the MCU VM (on AS0) cannot lock the AS: the entries go,
// but the memory is kept (the TLB may still reach it) until the reset that the stuck MMU asks for, and freed by that reset.
void test_stale_group_memory() {
  FakeMaliCsfBoard board;
  MaliCsfDevice device;
  CHECK(device.start(board.config()) == Status::Ok);
  device.set_autosuspend(false);
  uint32_t vm = 0, group = 0;
  CHECK(device.create_vm(0, &vm) == Status::Ok);
  CHECK(device.create_group(one_queue_group(vm), &group) == Status::Ok);
  const uint64_t before = board.arena.live_device_allocations();
  board.gpu.as_stuck = true;
  CHECK(device.destroy_group(group) == Status::Ok);
  CHECK(device.stale_group_count() == 1 && device.counters().stale_groups == 1);
  CHECK(board.arena.live_device_allocations() == before);   // (nothing of the group freed yet)
  board.gpu.as_stuck = false;
  device.service();
  CHECK(device.counters().resets == 1 && device.counters().failed_resets == 0 && device.state() == DeviceState::Active);
  CHECK(device.stale_group_count() == 0 && board.arena.live_device_allocations() < before);
  // A group made and destroyed afterwards is freed at once.
  CHECK(device.create_group(one_queue_group(vm), &group) == Status::Ok);
  CHECK(device.destroy_group(group) == Status::Ok && device.stale_group_count() == 0);
  // A stale group left at stop() goes with the teardown.
  CHECK(device.create_group(one_queue_group(vm), &group) == Status::Ok);
  board.gpu.as_stuck = true;
  CHECK(device.destroy_group(group) == Status::Ok && device.stale_group_count() == 1);
  board.gpu.as_stuck = false;
  device.stop();
  CHECK(released(board));
}

// 8.6: a fatal error raised by the firmware (GLB ack FATAL through the JOB IRQ) is a full reset.
void test_firmware_fatal_reset() {
  FakeMaliCsfBoard board;
  MaliCsfDevice device;
  CHECK(device.start(board.config()) == Status::Ok);
  device.set_autosuspend(false);
  board.mcu.inject_fatal(0x1234, 0x5678, true, true);
  device.service();
  CHECK(device.counters().firmware_fatals == 1);
  CHECK(device.counters().resets == 1);
  CHECK(device.state() == DeviceState::Active);
  device.stop();
  CHECK(released(board));
}

// 15.4: a reset asked for while suspended waits for the resume, which boots slowly.
void test_deferred_reset() {
  FakeMaliCsfBoard board;
  MaliCsfDevice device;
  CHECK(device.start(board.config()) == Status::Ok);
  device.set_autosuspend(false);
  CHECK(device.suspend() == Status::Ok);
  device.request_reset();
  device.service();
  CHECK(device.counters().deferred_resets == 1);
  CHECK(device.counters().resets == 0);
  CHECK(device.state() == DeviceState::Suspended);
  CHECK(device.resume() == Status::Ok);
  CHECK(device.counters().slow_resumes == 1);
  device.stop();
  CHECK(released(board));
}

// 15.4: a reset whose soft reset never finishes leaves the device unusable; its groups end.
void test_reset_failure_unusable() {
  FakeMaliCsfBoard board;
  MaliCsfDevice device;
  CHECK(device.start(board.config()) == Status::Ok);
  device.set_autosuspend(false);
  uint32_t vm = 0, group = 0;
  CHECK(device.create_vm(0, &vm) == Status::Ok);
  CHECK(device.create_group(one_queue_group(vm), &group) == Status::Ok);
  board.gpu.reset_never = true;
  device.request_reset();
  device.service();
  CHECK(device.state() == DeviceState::Unusable);
  CHECK(device.counters().failed_resets == 1);
  CHECK(board.resources.enable_count(board.device(), "core") == 0);
  uint32_t other = 0;
  CHECK(device.create_vm(0, &other) == Status::Lost);
  CHECK(device.create_group(one_queue_group(vm), &other) == Status::Lost);
  CHECK(device.resume() == Status::Lost);
  CHECK(device.wake() == Status::Lost);
  device.service();   // (nothing happens)
  device.stop();
  CHECK(device.state() == DeviceState::Off);
  CHECK(released(board));
}

// 17: the argument checks of GROUP_CREATE.
void test_group_checks() {
  FakeMaliCsfBoard board;
  MaliCsfDevice device;
  CHECK(device.start(board.config()) == Status::Ok);
  device.set_autosuspend(false);
  uint32_t vm = 0, group = 0;
  CHECK(device.create_vm(0, &vm) == Status::Ok);
  DeviceGroup g = one_queue_group(vm);
  g.compute_core_mask = 0x1'0000'0000ull;   // (not present)
  CHECK(device.create_group(g, &group) == Status::InvalidArgument);
  g = one_queue_group(vm);
  g.max_compute_cores = 5;                  // (more than the mask has)
  CHECK(device.create_group(g, &group) == Status::InvalidArgument);
  g = one_queue_group(vm);
  g.queues = ArrayView<const DeviceQueue>();
  CHECK(device.create_group(g, &group) == Status::InvalidArgument);
  const DeviceQueue bad_ring{1, 3000};
  g = one_queue_group(vm);
  g.queues = ArrayView<const DeviceQueue>(&bad_ring, 1);
  CHECK(device.create_group(g, &group) == Status::InvalidArgument);
  const DeviceQueue bad_priority{16, 4096};
  g.queues = ArrayView<const DeviceQueue>(&bad_priority, 1);
  CHECK(device.create_group(g, &group) == Status::InvalidArgument);
  g = one_queue_group(vm + 5);
  CHECK(device.create_group(g, &group) == Status::NotFound);
  // Allocation failures inside GROUP_CREATE give everything back. (A first group made and destroyed: the page tables of the VMs it used stay.)
  CHECK(device.create_group(one_queue_group(vm), &group) == Status::Ok);
  CHECK(device.destroy_group(group) == Status::Ok);
  const uint64_t before = board.arena.live_device_allocations();
  for (uint32_t n = 0; n < 64; ++n) {
    board.arena.fail_after(n);
    const Status s = device.create_group(one_queue_group(vm), &group);
    board.arena.clear_failures();
    if (s == Status::Ok) {
      CHECK(device.destroy_group(group) == Status::Ok);
      break;
    }
    CHECK(board.arena.live_device_allocations() == before);
  }
  CHECK(board.arena.live_device_allocations() == before);
  // A device that has not started refuses everything.
  MaliCsfDevice off;
  CHECK(off.create_vm(0, &vm) == Status::InvalidArgument);
  device.stop();
  CHECK(released(board));
}

// A job from submit to completion on a CSG of the board's firmware; the runtime suspend saves the resident group (CSG SUSPEND) and the fast
// resume gives it back (CSG RESUME).
void test_job_through_suspend() {
  constexpr uint32_t kCsgSyncUpdate = 1u << 28;
  FakeMaliCsfBoard board;
  MaliCsfDevice device;
  CHECK(device.start(board.config()) == Status::Ok);
  device.set_autosuspend(false);
  uint32_t vm = 0, group = 0;
  CHECK(device.create_vm(0, &vm) == Status::Ok);
  CHECK(device.create_group(one_queue_group(vm), &group) == Status::Ok);
  DeviceQueueInfo info;
  CHECK(device.queue_info(group, 0, &info) == Status::Ok && info.sync.size() == 16);
  CHECK(device.queue_info(group, 1, &info) == Status::InvalidArgument);
  CHECK(device.queue_info(group, 0, &info) == Status::Ok);
  SubmitRequest request;
  request.stream_addr = 0x40'0000'0000ull;
  request.stream_size = 0x100;
  SubmitResult result;
  CHECK(device.submit(group, 0, request, &result) == Status::Ok && result.fence == 1 && result.seqno == 1);
  device.service();
  CHECK(!device.idle());
  CHECK(board.csg && board.csg->groups[0].starts == 1 && board.csg->groups[0].running);
  CHECK(device.scheduler()->slot_of(group) == 0);
  // The group's AS is a user AS (not AS0) holding its VM.
  CHECK((board.csg->groups[0].config & 0xF) != 0);
  // The firmware finished the job: the seqno in the sync object, SYNC_UPDATE on the JOB IRQ.
  const uint64_t seqno = 1;
  info.sync.subview(0, 8).copy_from(bytes_of(seqno));
  board.raise_csg_event(0, kCsgSyncUpdate);
  device.service();
  hardware::driver::FenceStatus fence = hardware::driver::FenceStatus::TimedOut;
  CHECK(device.scheduler()->wait(group, 0, result.fence, 0, &fence) == Status::Ok && fence == hardware::driver::FenceStatus::Done);
  // A second job in flight across a suspend.
  CHECK(device.submit(group, 0, request, &result) == Status::Ok && result.fence == 2);
  device.service();
  CHECK(device.suspend() == Status::Ok);
  CHECK(board.csg->groups[0].suspends == 1 && !board.csg->groups[0].running);
  CHECK(device.resume() == Status::Ok);
  CHECK(device.counters().fast_resumes == 1);
  device.service();
  CHECK(board.csg->groups[0].resumes == 1 && board.csg->groups[0].running);
  const uint64_t two = 2;
  info.sync.subview(0, 8).copy_from(bytes_of(two));
  board.raise_csg_event(0, kCsgSyncUpdate);
  device.service();
  CHECK(device.scheduler()->wait(group, 0, result.fence, 0, &fence) == Status::Ok && fence == hardware::driver::FenceStatus::Done);
  // A full reset with the group resident: suspended for the reset (innocent), then resumed on the new firmware.
  device.request_reset();
  device.service();
  CHECK(device.counters().resets == 1 && device.state() == DeviceState::Active);
  device.service();
  CHECK(board.csg->groups[0].running);
  CHECK(device.destroy_group(group) == Status::Ok);
  CHECK(board.csg->groups[0].terminates >= 1);
  device.stop();
  CHECK(released(board));
  CHECK(clean(board));
}

// With interrupt lines: attached at start, detached at stop; the JOB line carries the firmware's events.
void test_interrupt_lines() {
  FakeMaliCsfBoard::Options options;
  options.interrupts = true;
  FakeMaliCsfBoard board(options);
  MaliCsfDevice device;
  CHECK(device.start(board.config()) == Status::Ok);
  device.set_autosuspend(false);
  CHECK(board.lines.attached(FakeMaliCsfBoard::kJobIrq) == 1);
  CHECK(board.lines.attached(FakeMaliCsfBoard::kMmuIrq) == 1);
  CHECK(board.lines.attached(FakeMaliCsfBoard::kGpuIrq) == 1);
  CHECK(!device.interrupts()->polling());
  board.mcu.inject_fatal(0x1, 0x2, true, true);
  board.pulse();
  device.interrupts()->run_work();
  device.service();
  CHECK(device.counters().firmware_fatals == 1 && device.counters().resets == 1);
  // Suspended: the lines are masked; the resume unmasks them again.
  CHECK(device.suspend() == Status::Ok);
  CHECK(device.resume() == Status::Ok);
  device.stop();
  CHECK(released(board));
}

// A service thread: started and stopped while the owner suspends and resumes.
void test_service_thread() {
  FakeMaliCsfBoard board;
  MaliCsfDevice device;
  MaliCsfDeviceConfig config = board.config();
  config.service_thread = true;
  CHECK(device.start(config) == Status::Ok);
  CHECK(device.service_threaded());
  for (int i = 0; i < 20; ++i) {
    CHECK(device.suspend() == Status::Ok);
    CHECK(device.resume() == Status::Ok);
  }
  device.stop();
  CHECK(!device.service_threaded());
  CHECK(released(board));
}

}  // namespace

int main() {
  test_start_and_stop();
  test_bad_config();
  test_no_firmware();
  test_bad_firmware();
  test_unsupported_gpu();
  test_step_failures();
  test_allocation_failures();
  test_autosuspend_and_fast_resume();
  test_failed_suspend_slow_resume();
  test_watchdog_reset();
  test_stale_group_memory();
  test_firmware_fatal_reset();
  test_deferred_reset();
  test_reset_failure_unusable();
  test_group_checks();
  test_job_through_suspend();
  test_interrupt_lines();
  test_service_thread();
  if (failures) {
    printf("MaliCsfDeviceTest: %d failures\n", failures);
    return 1;
  }
  printf("MaliCsfDeviceTest: all passed\n");
  return 0;
}
