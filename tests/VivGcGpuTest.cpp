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

// One Vivante GC core as a device (VivGcGpu) on the board of tests/FakeVivGcBoard.hpp, without threads (tests/KernelStubs.cpp: the deferred
// work is pumped): start and its failures at every step, submission and completion with and without the interrupt line, 30 events and 4 jobs
// in flight, out-of-order and spurious event bits, the hang check (with and without progress) and the recovery with the dump and the
// resubmission, performance counters at the sync points around a job (section 15), MMU exceptions, runtime and system power management, thermal throttling, the MMUv1 stream check, MMUv2 and kernel-secure
// cores, a dead core, and stop() with work in flight. GCSeries.md sections 7, 9, 10, 14, 15.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeVivGcBoard.hpp"
#include "FakeVivGcProfile.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcDump.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using namespace drivertest;
using driver::FenceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMoreMinor = 1u << 21, kMc20 = 1u << 22, kMmuVersion = 1u << 28;

FakeVivGcBoard::Chip gc2000() { return {}; }   // GC2000 r5108, PIPE_3D, MMUv1 (not in the kernel database)
FakeVivGcBoard::Chip gc3000() {                  // MMUv2, non-secure, 3D and 2D
  FakeVivGcBoard::Chip chip;
  chip.model = 0x3000;
  chip.revision = 0x5450;
  chip.features = (1u << 2) | (1u << 9);
  chip.minor[0] = kMoreMinor | kMc20;
  chip.minor[1] = kMmuVersion;
  return chip;
}
FakeVivGcBoard::Chip gc7000_secure() {           // GC7000 r6214: kernel database, MMUv2, kernel-secure
  FakeVivGcBoard::Chip chip;
  chip.model = 0x7000;
  chip.revision = 0x6214;
  return chip;
}

SubmitStatus submit(VivGcGpu& gpu, uint32_t value, uint64_t* fence, Pipe pipe = Pipe::ThreeD) {
  const std::vector<uint32_t> words = FakeVivGcBoard::stream(value);
  VivGcJob job;
  job.stream = ArrayView<const uint32_t>(words.data(), words.size());
  job.pipe = pipe;
  return gpu.submit(job, fence);
}

uint32_t le32(ConstByteView bytes, uint64_t at) {
  return uint32_t(bytes[at]) | uint32_t(bytes[at + 1]) << 8 | uint32_t(bytes[at + 2]) << 16 | uint32_t(bytes[at + 3]) << 24;
}

struct DumpObject {
  uint32_t type, offset, size;
  uint64_t iova;
};
// Reads a devcoredump file back; empty when the layout is broken.
std::vector<DumpObject> parse_dump(ConstByteView file) {
  std::vector<DumpObject> out;
  for (uint64_t at = 0; at + kDumpHeaderBytes <= file.size(); at += kDumpHeaderBytes) {
    if (le32(file, at) != kDumpMagic) return {};
    DumpObject object{le32(file, at + 4), le32(file, at + 8), le32(file, at + 12), le32(file, at + 16) | uint64_t(le32(file, at + 20)) << 32};
    if (uint64_t(object.offset) + object.size > file.size()) return {};
    out.push_back(object);
    if (object.type == static_cast<uint32_t>(DumpType::End)) return object.offset == file.size() ? out : std::vector<DumpObject>{};
  }
  return {};
}

void test_start_submit_polled() {
  FakeVivGcBoard board(gc2000());
  VivGcGpu gpu;
  board.gpu = &gpu;
  CHECK(gpu.start(board.config(false)) == StartStatus::Done);
  CHECK(!gpu.interrupt_driven() && strcmp(gpu.status(), "running (polled)") == 0);
  CHECK(gpu.identity().model == 0x2000 && gpu.identity().mmu == MmuVersion::V1);
  CHECK(board.resets == 1 && board.starts == 0);   // the ring starts with the first job
  uint64_t fence = 0;
  CHECK(submit(gpu, 0x11, &fence) == SubmitStatus::Done && fence == 1);
  CHECK(gpu.wait(fence, 1'000'000) == FenceStatus::Done);
  CHECK(board.markers() == std::vector<uint32_t>{0x11});
  CHECK(board.violations().empty());
  // MMUv1 restore: the table went to the five MC_MMU registers.
  CHECK(board.gc.writes_to(reg::kMcMmuFePageTable).size() == 1 && board.gc.writes_to(reg::kMcMmuFePageTable)[0] == gpu.address_space()->root());
  CHECK(gpu.completed_fence() == 1 && gpu.jobs_in_flight() == 0);
  CHECK(submit(gpu, 0x12, &fence) == SubmitStatus::Done && fence == 2);
  CHECK(gpu.wait(fence, 1'000'000) == FenceStatus::Done);
  CHECK(board.markers() == (std::vector<uint32_t>{0x11, 0x12}));
  CHECK(board.starts == 1);   // the second job went in through the WAIT/LINK patch
  const VivGcStatistics stats = gpu.statistics();
  CHECK(stats.jobs_submitted == 2 && stats.jobs_done == 2 && stats.jobs_failed == 0 && stats.hangs == 0);
  gpu.stop();
  CHECK(board.resources.all_off());
  CHECK(board.arena.live_device_allocations() == 0);
}

void test_interrupts_and_in_flight_limit() {
  FakeVivGcBoard board(gc2000());
  VivGcGpu gpu;
  board.gpu = &gpu;
  CHECK(gpu.start(board.config(true)) == StartStatus::Done && gpu.interrupt_driven());
  board.event_delay_us = 300'000;   // each event reaches the interrupt word 300 ms after the FE raised it
  uint64_t fences[6] = {};
  for (uint32_t i = 0; i < 4; ++i) CHECK(submit(gpu, 0x100 + i, &fences[i]) == SubmitStatus::Done);
  CHECK(gpu.jobs_in_flight() == 4);
  // A fifth job waits for a slot until the first events come in.
  const uint64_t before = board.clock.now_us();
  CHECK(submit(gpu, 0x104, &fences[4]) == SubmitStatus::Done);
  CHECK(board.clock.now_us() - before >= 250'000);
  CHECK(submit(gpu, 0x105, &fences[5]) == SubmitStatus::Done);
  for (uint32_t i = 0; i < 6; ++i) CHECK(gpu.wait(fences[i], 2'000'000) == FenceStatus::Done);
  CHECK(gpu.statistics().hangs == 0);
  CHECK(gpu.statistics().interrupts > 0 && gpu.statistics().jobs_done == 6);
  CHECK(board.violations().empty());
  gpu.stop();
  CHECK(!board.lines.attached(FakeVivGcBoard::kLine));
}

void test_out_of_order_and_spurious_events() {
  FakeVivGcBoard board(gc2000());
  VivGcGpu gpu;
  board.gpu = &gpu;
  CHECK(gpu.start(board.config(true)) == StartStatus::Done);
  board.hold_events = true;
  uint64_t f1 = 0, f2 = 0, f3 = 0;
  CHECK(submit(gpu, 1, &f1) == SubmitStatus::Done && submit(gpu, 2, &f2) == SubmitStatus::Done && submit(gpu, 3, &f3) == SubmitStatus::Done);
  CHECK(gpu.wait(f3, 50'000) == FenceStatus::TimedOut);
  CHECK(board.held.size() == 3);
  // Only the last job's event: the fence jumps to 3, every job is retired, the two earlier events stay allocated until their bits come.
  const uint32_t first = board.held[0], second = board.held[1], third = board.held[2];
  board.held = {third};
  board.deliver_held();
  CHECK(gpu.wait(f3, 100'000) == FenceStatus::Done && gpu.wait(f1, 0) == FenceStatus::Done && gpu.jobs_in_flight() == 0);
  // A new job must not get the ids still out (their bits are late, not lost).
  board.hold_events = false;
  uint64_t f4 = 0;
  CHECK(submit(gpu, 4, &f4) == SubmitStatus::Done);
  CHECK(gpu.wait(f4, 100'000) == FenceStatus::Done);
  board.raise((1u << first) | (1u << second));   // the late bits: they free their ids and complete nothing new
  gpu.poll();
  CHECK(gpu.statistics().spurious_events == 0);
  // A bit for an id nobody holds is counted and changes nothing.
  board.raise(1u << 29);
  gpu.poll();
  CHECK(gpu.statistics().spurious_events == 1 && gpu.completed_fence() == f4);
  gpu.stop();
}

void test_hang_recovery_and_dump() {
  FakeVivGcBoard board(gc2000());
  VivGcGpu gpu;
  board.gpu = &gpu;
  CHECK(gpu.start(board.config(true)) == StartStatus::Done);
  board.hang_marker = 0xBAD;   // the FE stops after writing 0xBAD: the job hangs the core
  uint64_t f1 = 0, f2 = 0, f3 = 0;
  CHECK(submit(gpu, 0xBAD, &f1) == SubmitStatus::Done);
  CHECK(submit(gpu, 0x22, &f2) == SubmitStatus::Done && submit(gpu, 0x33, &f3) == SubmitStatus::Done);
  const uint64_t before = board.clock.now_us();
  CHECK(gpu.wait(f1, 5'000'000) == FenceStatus::Failed);
  // Two checks: the first sees the FE move from where the last one left it, the second sees nothing.
  CHECK(board.clock.now_us() - before >= kHangCheckUs && board.clock.now_us() - before < 3 * kHangCheckUs);
  CHECK(board.resets == 2);   // start + recovery
  // The others ran after the reset, in order.
  CHECK(gpu.wait(f2, 1'000'000) == FenceStatus::Done && gpu.wait(f3, 1'000'000) == FenceStatus::Done);
  const std::vector<uint32_t> markers = board.markers();
  CHECK(markers.size() >= 3 && markers[markers.size() - 2] == 0x22 && markers.back() == 0x33);
  const VivGcStatistics stats = gpu.statistics();
  CHECK(stats.hangs == 1 && stats.recoveries == 1 && stats.jobs_failed == 1 && stats.jobs_done == 2 && stats.dumps == 1);
  // The MMU was restored after the reset (second write of the table).
  CHECK(board.gc.writes_to(reg::kMcMmuFePageTable).size() == 2);
  // The dump: registers, MMU table, ring, the three command buffers in flight, END.
  const ConstByteView dump = gpu.last_dump();
  const std::vector<DumpObject> objects = parse_dump(dump);
  CHECK(objects.size() == 7);
  if (objects.size() == 7) {
    CHECK(objects[0].type == 0 && objects[0].size == kDumpRegisterCount * 8 && objects[0].offset == 7 * kDumpHeaderBytes);
    CHECK(le32(dump, objects[0].offset) == reg::kHiAxiStatus && le32(dump, objects[0].offset + 8 * 7) == reg::kHiChipModel);
    CHECK(le32(dump, objects[0].offset + 8 * 7 + 4) == 0x2000);
    CHECK(le32(dump, objects[0].offset + 8 * 36) == reg::kFeAutoFlush);
    CHECK(objects[1].type == 1 && objects[1].size == (512u * 1024u) * 4);   // the MMUv1 table: 512 Ki entries
    CHECK(objects[2].type == 2 && objects[2].size == VivGcRing::kBytes && objects[2].iova != 0);
    for (uint32_t i = 3; i < 6; ++i) CHECK(objects[i].type == 3 && objects[i].size == 6 * 4 + 8);
    CHECK(objects[6].type == 6 && objects[6].size == 0);
    // The first command buffer is the guilty job's stream.
    CHECK(le32(dump, objects[3].offset + 4) == 0xBAD);
  }
  gpu.stop();
  CHECK(board.arena.live_device_allocations() == 0);
}

void test_slow_jobs_are_not_hangs() {
  FakeVivGcBoard board(gc2000());
  VivGcGpu gpu;
  board.gpu = &gpu;
  CHECK(gpu.start(board.config(true)) == StartStatus::Done);
  board.event_delay_us = 400'000;   // each job takes 400 ms: more than 500 ms in total, but the fence moves
  uint64_t fences[3] = {};
  for (uint32_t i = 0; i < 3; ++i) CHECK(submit(gpu, 0x40 + i, &fences[i]) == SubmitStatus::Done);
  CHECK(gpu.wait(fences[2], 5'000'000) == FenceStatus::Done);
  CHECK(gpu.statistics().hangs == 0 && board.resets == 1);
  gpu.stop();
}

void test_mmu_exception() {
  FakeVivGcBoard board(gc3000());
  VivGcGpu gpu;
  board.gpu = &gpu;
  CHECK(gpu.start(board.config(true)) == StartStatus::Done);
  CHECK(gpu.identity().mmu == MmuVersion::V2 && gpu.identity().security == SecurityMode::None);
  board.hang_marker = 0xFA;
  uint64_t f1 = 0, f2 = 0;
  CHECK(submit(gpu, 0xFA, &f1) == SubmitStatus::Done && submit(gpu, 0x2, &f2) == SubmitStatus::Done);
  // The core reports a page-not-present fault of client 1 at 0x00ABC000.
  board.gc.poke(reg::kMmuv2Status, 2u << 4);
  board.gc.poke(reg::kMmuv2ExceptionAddr.at(1), 0x00ABC000);
  board.raise(1u << 30);
  CHECK(gpu.wait(f1, 1'000'000) == FenceStatus::Failed);
  CHECK(gpu.last_mmu_fault().codes[1] == 2 && gpu.last_mmu_fault().addresses[1] == 0x00ABC000);
  CHECK(gpu.statistics().mmu_faults == 1 && gpu.statistics().recoveries == 1 && gpu.statistics().hangs == 0);
  board.gc.poke(reg::kMmuv2Status, 0);
  CHECK(gpu.wait(f2, 1'000'000) == FenceStatus::Done);
  // The bootstrap ran twice (start of the ring, and after the reset).
  CHECK(board.fe.writes_to(reg::kMmuv2Configuration).size() == 2 * 2);   // one block per pipe (3D and 2D) each time
  gpu.stop();
}

void test_axi_error_is_recorded() {
  FakeVivGcBoard board(gc2000());
  VivGcGpu gpu;
  board.gpu = &gpu;
  CHECK(gpu.start(board.config(true)) == StartStatus::Done);
  board.gc.poke(reg::kHiAxiStatus, reg::kHiAxiStatus_DetRdErr.mask() | reg::kHiAxiStatus_RdErrId.place(5));
  board.raise(1u << 31);
  gpu.poll();
  CHECK(gpu.statistics().axi_errors == 1 && gpu.last_axi_error().read_error && gpu.last_axi_error().read_id == 5);
  gpu.stop();
}

void test_runtime_pm() {
  FakeVivGcBoard board(gc2000());
  VivGcGpu gpu;
  board.gpu = &gpu;
  CHECK(gpu.start(board.config(true)) == StartStatus::Done);
  uint64_t fence = 0;
  CHECK(submit(gpu, 1, &fence) == SubmitStatus::Done && gpu.wait(fence, 1'000'000) == FenceStatus::Done);
  // 200 ms idle: the FE is stopped (the final block ends in END), the clocks go off.
  board.clock.advance(kAutosuspendUs);
  gpu.poll();
  CHECK(gpu.runtime_suspended() && !gpu.powered());
  CHECK(board.resources.all_off() && board.power_cuts == 1);
  CHECK(gpu.statistics().runtime_suspends == 1);
  // The next job powers up, initialises, restores the MMU and starts the ring again.
  CHECK(submit(gpu, 2, &fence) == SubmitStatus::Done && gpu.wait(fence, 1'000'000) == FenceStatus::Done);
  CHECK(gpu.powered() && !gpu.runtime_suspended() && gpu.statistics().runtime_resumes == 1);
  CHECK(board.gc.writes_to(reg::kMcMmuFePageTable).size() == 2 && board.starts == 2);
  CHECK(board.markers().back() == 2 && board.violations().empty());
  // Runtime PM off: no autosuspend.
  gpu.set_runtime_pm(false);
  board.clock.advance(kAutosuspendUs * 2);
  gpu.poll();
  CHECK(gpu.powered());
  gpu.stop();
  CHECK(board.resources.all_off());
}

void test_system_suspend() {
  FakeVivGcBoard board(gc2000());
  VivGcGpu gpu;
  board.gpu = &gpu;
  CHECK(gpu.start(board.config(true)) == StartStatus::Done);
  gpu.set_runtime_pm(false);
  board.hold_events = true;
  uint64_t fence = 0;
  CHECK(submit(gpu, 1, &fence) == SubmitStatus::Done);
  CHECK(!gpu.suspend());                         // a job in flight
  board.hold_events = false;
  board.deliver_held();
  CHECK(gpu.wait(fence, 1'000'000) == FenceStatus::Done);
  // A unit other than FE and MC busy: refused.
  board.idle_state = 0x7FFFFFFF & ~reg::kHiIdleState_Pe.mask();
  CHECK(!gpu.suspend() && gpu.powered());
  board.idle_state = 0x7FFFFFFF;
  CHECK(gpu.suspend() && !gpu.powered() && board.resources.all_off());
  CHECK(submit(gpu, 2, &fence) == SubmitStatus::Suspended);
  CHECK(gpu.resume() && gpu.powered());
  CHECK(submit(gpu, 3, &fence) == SubmitStatus::Done && gpu.wait(fence, 1'000'000) == FenceStatus::Done);
  CHECK(board.markers().back() == 3);
  gpu.stop();
}

void test_freq_scale() {
  {
    FakeVivGcBoard board(gc2000());
    VivGcGpu gpu;
    board.gpu = &gpu;
    CHECK(gpu.start(board.config(true)) == StartStatus::Done);
    CHECK(gpu.freq_scale() == 0 && gpu.wait_cycles() == (100'000'000u >> 15));
    const size_t mark = board.gc.writes_to(reg::kHiClockControl).size();
    CHECK(gpu.set_freq_scale(3));
    const std::vector<uint64_t> writes = board.gc.writes_to(reg::kHiClockControl);
    CHECK(writes.size() == mark + 2);
    if (writes.size() == mark + 2) {
      CHECK(reg::kHiClockControl_FscaleVal.take(uint32_t(writes[mark])) == 8 && (writes[mark] & reg::kHiClockControl_FscaleCmdLoad.mask()));
      CHECK(reg::kHiClockControl_FscaleVal.take(uint32_t(writes[mark + 1])) == 8 && !(writes[mark + 1] & reg::kHiClockControl_FscaleCmdLoad.mask()));
    }
    CHECK(gpu.freq_scale() == 3 && gpu.wait_cycles() == (100'000'000u >> 12));
    CHECK(!gpu.set_freq_scale(7) && gpu.freq_scale() == 3);
    // The next idle loop waits the new length.
    uint64_t fence = 0;
    CHECK(submit(gpu, 1, &fence) == SubmitStatus::Done && gpu.wait(fence, 1'000'000) == FenceStatus::Done);
    gpu.stop();
  }
  {
    // DYNAMIC_FREQUENCY_SCALING: the SoC clocks instead of FSCALE.
    FakeVivGcBoard::Chip chip = gc2000();
    chip.minor[0] = kMoreMinor;
    chip.minor[2] = 1u << 14;
    FakeVivGcBoard board(chip);
    VivGcGpu gpu;
    board.gpu = &gpu;
    CHECK(gpu.start(board.config(true)) == StartStatus::Done);
    CHECK(gpu.set_freq_scale(2));
    CHECK(board.resources.rate(board.device, "core") == 100'000'000u >> 2 && board.resources.rate(board.device, "shader") == 100'000'000u >> 2);
    gpu.stop();
  }
}

void test_submit_refusals() {
  FakeVivGcBoard board(gc2000());
  VivGcGpu gpu;
  board.gpu = &gpu;
  uint64_t fence = 7;
  CHECK(submit(gpu, 1, &fence) == SubmitStatus::Stopped && fence == 0);
  CHECK(gpu.start(board.config(true)) == StartStatus::Done);
  CHECK(submit(gpu, 1, &fence, Pipe::TwoD) == SubmitStatus::BadPipe);
  CHECK(submit(gpu, 1, &fence, Pipe::None) == SubmitStatus::BadPipe);
  VivGcJob job;
  CHECK(gpu.submit(job, &fence) == SubmitStatus::BadStream);   // empty
  const uint32_t odd[3] = {0, 0, 0};
  job.stream = ArrayView<const uint32_t>(odd, 3);
  CHECK(gpu.submit(job, &fence) == SubmitStatus::BadStream);
  // MMUv1: a LINK in a user stream is refused by the stream check.
  const uint32_t link[2] = {(8u << 27) | 2u, 0x1000};
  job.stream = ArrayView<const uint32_t>(link, 2);
  CHECK(gpu.submit(job, &fence) == SubmitStatus::BadStream && gpu.last_stream_check().error == StreamError::ForbiddenCommand);
  CHECK(gpu.statistics().jobs_submitted == 0);
  gpu.stop();
}

void test_start_failures() {
  {
    FakeVivGcBoard::Chip chip;
    chip.model = 0;
    chip.revision = 0;
    FakeVivGcBoard board(chip);
    VivGcGpu gpu;
    CHECK(gpu.start(board.config()) == StartStatus::NoGpu);
    CHECK(board.resources.all_off() && board.arena.live_device_allocations() == 0 && !gpu.started());
    CHECK(strcmp(gpu.status(), "no GPU answered") == 0);
  }
  {
    // The reset never completes: the core is not idle.
    FakeVivGcBoard board(gc2000());
    board.idle_state = 0x7FFFFFFE;
    VivGcGpu gpu;
    board.gpu = &gpu;
    CHECK(gpu.start(board.config()) == StartStatus::ResetFailed);
    CHECK(board.resources.all_off() && board.arena.live_device_allocations() == 0);
  }
  {
    // The power-up fails.
    FakeVivGcBoard board(gc2000());
    board.resources.fail("clock_enable", "core", driver::ResourceStatus::Failed);
    VivGcGpu gpu;
    CHECK(gpu.start(board.config()) == StartStatus::PowerFailed && board.resources.all_off());
  }
  {
    VivGcGpu gpu;
    VivGcGpuConfig empty;
    CHECK(gpu.start(empty) == StartStatus::BadConfig);
  }
  // Memory running out at every allocation of start().
  for (uint32_t n = 0;; ++n) {
    FakeVivGcBoard board(gc3000());
    VivGcGpu gpu;
    board.gpu = &gpu;
    const uint64_t device_before = board.arena.live_device_allocations(), heap_before = board.arena.live_heap_allocations();
    board.arena.fail_after(n);
    const StartStatus status = gpu.start(board.config());
    if (status == StartStatus::Done) {
      gpu.stop();
      CHECK(n > 3);
      break;
    }
    CHECK(status == StartStatus::OutOfMemory);
    CHECK(board.resources.all_off());
    CHECK(board.arena.live_device_allocations() == device_before && board.arena.live_heap_allocations() == heap_before);
    if (n > 200) {
      CHECK(false);
      break;
    }
  }
}

void test_mmuv2_and_secure() {
  {
    FakeVivGcBoard board(gc3000());
    VivGcGpu gpu;
    board.gpu = &gpu;
    CHECK(gpu.start(board.config(true)) == StartStatus::Done);
    uint64_t f1 = 0, f2 = 0;
    CHECK(submit(gpu, 0x31, &f1) == SubmitStatus::Done);
    CHECK(submit(gpu, 0x32, &f2, Pipe::TwoD) == SubmitStatus::Done);
    CHECK(gpu.wait(f2, 1'000'000) == FenceStatus::Done);
    CHECK(board.markers() == (std::vector<uint32_t>{0x31, 0x32}) && board.violations().empty());
    CHECK((board.gc.peek(reg::kMmuv2Control) & 1) == 1);
    CHECK(board.fe.writes_to(reg::kMmuv2SafeAddress).size() == 2);
    gpu.stop();
  }
  {
    FakeVivGcBoard board(gc7000_secure());
    VivGcGpu gpu;
    board.gpu = &gpu;
    CHECK(gpu.start(board.config(true)) == StartStatus::Done);
    CHECK(gpu.identity().security == SecurityMode::KernelSecure && gpu.identity().from_kernel_database);
    uint64_t fence = 0;
    CHECK(submit(gpu, 0x71, &fence) == SubmitStatus::Done && gpu.wait(fence, 1'000'000) == FenceStatus::Done);
    CHECK(board.markers() == std::vector<uint32_t>{0x71} && board.violations().empty());
    CHECK((board.gc.peek(reg::kMmuv2SecControl) & 1) == 1 && board.fe_wrote(reg::kMmuv2PtaConfig));
    gpu.stop();
  }
}

void test_dead_core() {
  FakeVivGcBoard board(gc3000());
  VivGcGpu gpu;
  board.gpu = &gpu;
  CHECK(gpu.start(board.config(true)) == StartStatus::Done);
  uint64_t fence = 0;
  CHECK(submit(gpu, 1, &fence) == SubmitStatus::Done && gpu.wait(fence, 1'000'000) == FenceStatus::Done);
  board.hang = true;
  CHECK(submit(gpu, 2, &fence) == SubmitStatus::Done);
  board.gc.set_dead(true);   // all-ones: no interrupt is ours, and the reset cannot see the MMU off
  CHECK(gpu.wait(fence, 5'000'000) == FenceStatus::Failed);
  CHECK(gpu.statistics().recovery_failures == 1);
  CHECK(strcmp(gpu.status(), "lost: the reset after a hang failed") == 0);
  CHECK(submit(gpu, 3, &fence) == SubmitStatus::Stopped);
  gpu.stop();
  CHECK(board.resources.all_off() && board.arena.live_device_allocations() == 0);
}

// H3: a job with performance-counter requests runs between two sync points; the samples, the sequences and the clock gating.
void perf_case(FakeVivGcBoard::Chip chip, bool interrupts) {
  FakeVivGcBoard board(chip);
  FakeVivGcProfile profile(board.gc);
  VivGcGpu gpu;
  board.gpu = &gpu;
  CHECK(gpu.start(board.config(interrupts)) == StartStatus::Done);
  const uint32_t pipes = gpu.identity().pixel_pipes == 0 ? 1 : gpu.identity().pixel_pipes;
  uint32_t result[8] = {};
  VivGcPerfRequest requests[3];
  requests[0].flags = kPerfPre;
  requests[0].domain = 3;   // PA INPUT_PRIM_COUNTER
  requests[0].signal = 1;
  requests[1] = requests[0];
  requests[1].flags = kPerfPost;
  requests[2].flags = kPerfPost;
  requests[2].domain = 1;   // PE PIXEL_COUNT_DRAWN_BY_COLOR_PIPE, per pipe
  requests[2].signal = 2;
  for (uint32_t i = 0; i < 3; ++i) {
    requests[i].buffer = ArrayView<uint32_t>(result);
    requests[i].read_offset = 1 + i;
    requests[i].sequence = 0x5EC;
  }
  const std::vector<uint32_t> words = FakeVivGcBoard::stream(0x77);
  VivGcJob job;
  job.stream = ArrayView<const uint32_t>(words.data(), words.size());
  job.perf = ArrayView<const VivGcPerfRequest>(requests);
  uint64_t fence = 0;
  CHECK(gpu.submit(job, &fence) == SubmitStatus::Done);
  CHECK(gpu.wait(fence, 2'000'000) == FenceStatus::Done);
  CHECK(board.markers() == std::vector<uint32_t>{0x77});
  CHECK(result[1] == FakeVivGcProfile::value(reg::kMcProfilePaRead, 4, 0));
  CHECK(result[2] == FakeVivGcProfile::value(reg::kMcProfilePaRead, 4, 0));
  uint32_t drawn = 0;
  for (uint32_t pipe = 0; pipe < pipes; ++pipe) drawn += FakeVivGcProfile::value(reg::kMcProfilePeRead, 2, pipe);
  CHECK(result[3] == drawn);
  CHECK(result[0] == 0x5EC);
  // Every sample with gating off; gating on again afterwards; pipe 0 selected.
  const std::vector<FakeVivGcProfile::Read> reads = profile.reads();
  uint32_t perf_reads = 0;
  for (const FakeVivGcProfile::Read& read : reads) {
    if (read.reg == reg::kMcProfileFeRead) continue;   // (the hang check's primitive counter)
    ++perf_reads;
    CHECK(!read.gating);
  }
  CHECK(perf_reads == 2 + pipes);
  CHECK((board.gc.peek(reg::kPmPowerControls) & reg::kPmPowerControls_EnableModuleClockGating.mask()) != 0);
  CHECK(reg::kHiClockControl_DebugPixelPipe.take(static_cast<uint32_t>(board.gc.peek(reg::kHiClockControl))) == 0);
  CHECK(gpu.statistics().sync_points == 2 && gpu.statistics().perf_failures == 0);
  // The ring's start and one restart per sync point (FE_COMMAND_CONTROL; the MMUv2 bootstrap adds one): the last restart may still be
  // waiting for the FE to take it when the fence is signalled.
  CHECK(board.gc.writes_to(reg::kFeCommandControl).size() == (gpu.identity().mmu == MmuVersion::V1 ? 3u : 4u));
  // The ring goes on: a plain job after it, and a second counted one.
  CHECK(submit(gpu, 0x78, &fence) == SubmitStatus::Done && gpu.wait(fence, 1'000'000) == FenceStatus::Done);
  requests[0].sequence = requests[1].sequence = requests[2].sequence = 0x5ED;
  const size_t starts = board.gc.writes_to(reg::kFeCommandControl).size();
  CHECK(gpu.submit(job, &fence) == SubmitStatus::Done && gpu.wait(fence, 2'000'000) == FenceStatus::Done);
  CHECK(result[0] == 0x5ED && gpu.statistics().sync_points == 4 && board.gc.writes_to(reg::kFeCommandControl).size() == starts + 2);
  CHECK(board.markers() == (std::vector<uint32_t>{0x77, 0x78, 0x77}));
  CHECK(board.violations().empty());
  gpu.stop();
  CHECK(board.resources.all_off() && board.arena.live_device_allocations() == 0);
}

void test_perf_counters() {
  perf_case(gc2000(), true);
  perf_case(gc2000(), false);
  perf_case(gc3000(), true);
  perf_case(gc7000_secure(), true);

  // Refused requests: nothing reaches the ring.
  FakeVivGcBoard board(gc2000());
  VivGcGpu gpu;
  board.gpu = &gpu;
  CHECK(gpu.start(board.config(true)) == StartStatus::Done);
  uint32_t result[4] = {};
  VivGcPerfRequest request;
  request.flags = kPerfPre;
  request.domain = 8;
  request.buffer = ArrayView<uint32_t>(result);
  request.read_offset = 1;
  const std::vector<uint32_t> words = FakeVivGcBoard::stream(0x1);
  VivGcJob job;
  job.stream = ArrayView<const uint32_t>(words.data(), words.size());
  job.perf = ArrayView<const VivGcPerfRequest>(&request, 1);
  uint64_t fence = 0;
  CHECK(gpu.submit(job, &fence) == SubmitStatus::BadPerfRequest && fence == 0 && gpu.last_perf_error() == PerfRequestError::BadDomain);
  request.domain = 0;
  request.read_offset = 4;
  CHECK(gpu.submit(job, &fence) == SubmitStatus::BadPerfRequest && gpu.last_perf_error() == PerfRequestError::BadOffset);
  request.read_offset = 1;
  job.pipe = Pipe::TwoD;   // GC2000 has no 2D pipe
  CHECK(gpu.submit(job, &fence) == SubmitStatus::BadPipe || gpu.submit(job, &fence) == SubmitStatus::BadPerfRequest);
  CHECK(gpu.jobs_in_flight() == 0 && board.starts == 0);

  // A counted job that hangs: its fence fails, its sequence is never written, the gating is back on after the recovery.
  job.pipe = Pipe::ThreeD;
  const std::vector<uint32_t> bad = FakeVivGcBoard::stream(0xBAD);
  job.stream = ArrayView<const uint32_t>(bad.data(), bad.size());
  request.sequence = 0x99;
  board.hang_marker = 0xBAD;
  CHECK(gpu.submit(job, &fence) == SubmitStatus::Done);
  CHECK(gpu.wait(fence, 5'000'000) == FenceStatus::Failed);
  CHECK(result[0] == 0 && gpu.statistics().sync_points == 1 && gpu.statistics().recoveries == 1);
  CHECK((board.gc.peek(reg::kPmPowerControls) & reg::kPmPowerControls_EnableModuleClockGating.mask()) != 0);
  // The core works after it, counted jobs included.
  board.hang_marker = 0;
  job.stream = ArrayView<const uint32_t>(words.data(), words.size());
  request.sequence = 0x9A;
  CHECK(gpu.submit(job, &fence) == SubmitStatus::Done && gpu.wait(fence, 2'000'000) == FenceStatus::Done);
  CHECK(result[0] == 0x9A);
  gpu.stop();
}

void test_stop_with_jobs() {
  FakeVivGcBoard board(gc2000());
  VivGcGpu gpu;
  board.gpu = &gpu;
  CHECK(gpu.start(board.config(true)) == StartStatus::Done);
  board.hold_events = true;
  uint64_t f1 = 0, f2 = 0;
  CHECK(submit(gpu, 1, &f1) == SubmitStatus::Done && submit(gpu, 2, &f2) == SubmitStatus::Done);
  gpu.stop();
  CHECK(gpu.wait(f1, 0) == FenceStatus::Failed && gpu.wait(f2, 0) == FenceStatus::Failed);
  CHECK(!gpu.started() && board.resources.all_off() && board.arena.live_device_allocations() == 0);
  gpu.stop();   // idempotent
  // And it starts again.
  CHECK(gpu.start(board.config(true)) == StartStatus::Done);
  gpu.stop();
}

}  // namespace

int main() {
  test_start_submit_polled();
  test_interrupts_and_in_flight_limit();
  test_out_of_order_and_spurious_events();
  test_hang_recovery_and_dump();
  test_slow_jobs_are_not_hangs();
  test_mmu_exception();
  test_axi_error_is_recorded();
  test_runtime_pm();
  test_system_suspend();
  test_freq_scale();
  test_submit_refusals();
  test_start_failures();
  test_mmuv2_and_secure();
  test_dead_core();
  test_stop_with_jobs();
  test_perf_counters();
  if (g_failed) {
    printf("VivGcGpuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivGcGpuTest: all passed\n");
  return 0;
}
