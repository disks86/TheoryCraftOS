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

// The Mali Bifrost device (MaliBifrostDevice, MaliBifrostJobSlots) against docs/Hardware/Arm/MaliBifrost.md sections 7, 9, 10, 14 and 15, with
// tests/FakeMaliBifrostGpu.hpp and tests/FakeMaliBifrostJobManager.hpp, single-threaded (KernelStubs: no thread can start, so everything runs from poll()
// and wait()): bring-up and its failures, chains that really run (write-value jobs land in GPU memory), the exact slot programming, two chains per slot,
// job faults, heap growth on MMU faults, fatal MMU faults, soft stops with resubmission, the 500 ms timeout and the reset procedure, a GPU that ignores
// stops, a reset that fails (the device is lost), context destruction with hard stops, runtime autosuspend and system suspend, interrupt-driven
// completion, and out of memory at every allocation of start().
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <memory>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeMaliBifrostGpu.hpp"
#include "FakeMaliBifrostJobManager.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDevice.hpp"

using namespace hardware;
using namespace hardware::mali_bifrost;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kMiB = 1ull << 20;
constexpr uint32_t kJobLine = 40, kMmuLine = 41, kGpuLine = 42;

struct Power final : IMaliBifrostPlatformPower {
  uint32_t runtime_suspends = 0, runtime_resumes = 0, system_suspends = 0, system_resumes = 0;
  bool fail_resume = false;
  void runtime_suspend() override { ++runtime_suspends; }
  bool runtime_resume() override {
    ++runtime_resumes;
    return !fail_resume;
  }
  void system_suspend() override { ++system_suspends; }
  bool system_resume() override {
    ++system_resumes;
    return true;
  }
};

struct Rig {
  FakeDriverTime time;
  DmaArena arena{128 * kMiB};
  FakeMaliBifrostGpu gpu{time};
  FakeMaliBifrostJobManager jm{gpu, arena};
  FakeInterruptLines lines;
  Power power;
  MaliBifrostDevice device;

  DeviceConfig config(bool with_lines = false) {
    DeviceConfig c;
    c.allocator = &arena;
    c.registers = &gpu.regs;
    c.time = &time;
    c.power = &power;
    if (with_lines) {
      c.interrupts = &lines;
      c.job = LineSetup{true, kJobLine, true, true};
      c.mmu = LineSetup{true, kMmuLine, true, true};
      c.gpu = LineSetup{true, kGpuLine, true, true};
    }
    return c;
  }
  bool start(bool with_lines = false) { return device.start(config(with_lines)) == DeviceStartError::None; }
};

std::unique_ptr<Rig> make_rig() { return std::make_unique<Rig>(); }

// A chain at offset `at` of `jobs`: a write-value job storing `value` (32 bits) at `target`, then a null job.
uint64_t write_chain(MaliBifrostBuffer* jobs, uint64_t at, uint64_t target, uint32_t value) {
  const uint64_t va = jobs->gpu_va + at;
  JobHeader first;
  first.index = 1;
  first.next = va + kJobBytes;
  WriteValue write;
  write.address = target;
  write.type = desc::common::write_value_type::kImmediate32;
  write.immediate = value;
  CHECK(write_write_value_job(jobs->view().subview(at, kJobBytes), first, write));
  JobHeader second;
  second.index = 2;
  CHECK(write_null_job(jobs->view().subview(at + kJobBytes, kJobBytes), second));
  return va;
}

uint32_t read32(MaliBifrostBuffer* buffer, uint64_t offset) {
  uint32_t v;
  memcpy(&v, buffer->view().subview(offset, 4).data(), 4);
  return v;
}

void test_start() {
  auto rig = make_rig();
  CHECK(rig->start());
  MaliBifrostDevice& d = rig->device;
  CHECK(d.started() && !d.threaded() && d.powered() && !d.interrupt_driven(0) && !d.interrupt_driven(1));
  CHECK(d.properties().id.model && d.properties().core_mask == 0x3);
  CHECK(d.first_reset() == ResetResult::Soft && d.page_format() == PageFormat::MaliLpae);
  CHECK(rig->gpu.regs.peek(mbr::kJobIntMask) == 0x00070007u && rig->gpu.regs.peek(mbr::kMmuIntMask) == 0xFFFFFFFFu);
  CHECK(rig->gpu.ready(mbr::kShaderReadyLo) == 0x3 && rig->gpu.ready(mbr::kL2ReadyLo) == 1);
  d.stop();
  CHECK(!d.started() && rig->gpu.ready(mbr::kShaderReadyLo) == 0);
  CHECK(rig->arena.live_device_allocations() == 0 && rig->arena.live_heap_allocations() == 0);
  d.stop();   // idempotent
}

void test_start_failures() {
  {
    auto rig = make_rig();
    DeviceConfig c = rig->config();
    c.registers = nullptr;
    CHECK(rig->device.start(c) == DeviceStartError::BadConfig);
  }
  {
    auto rig = make_rig();
    rig->gpu.soft_reset_never_completes = rig->gpu.hard_reset_never_completes = true;
    CHECK(rig->device.start(rig->config()) == DeviceStartError::ResetFailed && !rig->device.started());
    CHECK(rig->arena.live_heap_allocations() == 0);
  }
  {
    FakeMaliBifrostGpu::Config cfg;
    cfg.gpu_id = 0x08600000;   // a Midgard id
    FakeDriverTime time;
    DmaArena arena;
    FakeMaliBifrostGpu gpu(time, cfg);
    auto device = std::make_unique<MaliBifrostDevice>();
    DeviceConfig c;
    c.allocator = &arena;
    c.registers = &gpu.regs;
    c.time = &time;
    CHECK(device->start(c) == DeviceStartError::NotBifrost);
    CHECK(arena.live_heap_allocations() == 0);
  }
  {
    FakeMaliBifrostGpu::Config cfg;
    cfg.shader_present = 0;
    FakeDriverTime time;
    DmaArena arena;
    FakeMaliBifrostGpu gpu(time, cfg);
    auto device = std::make_unique<MaliBifrostDevice>();
    DeviceConfig c;
    c.allocator = &arena;
    c.registers = &gpu.regs;
    c.time = &time;
    CHECK(device->start(c) == DeviceStartError::Unusable);
  }
  // Out of memory at every allocation of start().
  for (uint32_t fail = 0; fail < 8; ++fail) {
    auto rig = make_rig();
    rig->arena.fail_after(fail);
    const DeviceStartError error = rig->device.start(rig->config());
    rig->arena.clear_failures();
    CHECK(error == DeviceStartError::None || error == DeviceStartError::OutOfMemory);
    rig->device.stop();
    CHECK(rig->arena.live_heap_allocations() == 0 && rig->arena.live_device_allocations() == 0);
  }
}

void test_write_value_chain() {
  auto rig = make_rig();
  CHECK(rig->start());
  MaliBifrostDevice& d = rig->device;
  MaliBifrostContext* context = d.create_context();
  CHECK(context);
  MaliBifrostBuffer* jobs = nullptr;
  MaliBifrostBuffer* target = nullptr;
  CHECK(d.create_buffer(*context, 4096, bo_flag::kNoExec, &jobs) == VmError::None);
  CHECK(d.create_buffer(*context, 4096, bo_flag::kNoExec, &target) == VmError::None);
  const uint64_t head = write_chain(jobs, 0, target->gpu_va + 16, 0xC0FFEE11);
  JobHandle handle;
  CHECK(d.submit(*context, Submission{head, false, false}, &handle) == SubmitError::None && handle.slot == 1 && handle.fence == 1);
  CHECK(d.wait(handle, 1'000'000) == driver::FenceStatus::Done);
  CHECK(read32(target, 16) == 0xC0FFEE11);
  JobStatus status;
  CHECK(read_job_status(jobs->view(), &status) && status.exception() == reg::exception::kDone);
  CHECK(d.chain_failure(handle).error == ChainError::None);
  // Section 10 step 3 to 7: HEAD, AFFINITY = SHADER_PRESENT, CONFIG = AS | THREAD_PRI 8 | start/end flush clean+invalidate | flush reduction.
  CHECK(rig->jm.started.size() == 1);
  const auto& s = rig->jm.started[0];
  CHECK(s.slot == 1 && s.head == head && s.affinity == 0x3);
  CHECK((s.config & 0xF) == static_cast<uint32_t>(context->vm.bound_as));
  CHECK((s.config >> 16 & 0xFF) == 8 && (s.config >> 8 & 3) == 3 && (s.config >> 12 & 3) == 3);
  CHECK((s.config & reg::kJsConfigEnableFlushReduction) != 0 && (s.config & reg::kJsConfigJobChainFlag) == 0);
  // The next chain alternates the chain flag; a fragment chain goes to slot 0.
  const uint64_t head2 = write_chain(jobs, 256, target->gpu_va + 32, 0x22);
  CHECK(d.submit(*context, Submission{head2, false, false}, &handle) == SubmitError::None);
  CHECK(d.wait(handle, 1'000'000) == driver::FenceStatus::Done && read32(target, 32) == 0x22);
  CHECK((rig->jm.started[1].config & reg::kJsConfigJobChainFlag) != 0);
  const uint64_t head3 = write_chain(jobs, 512, target->gpu_va + 48, 0x33);
  CHECK(d.submit(*context, Submission{head3, true, false}, &handle) == SubmitError::None && handle.slot == 0);
  CHECK(d.wait(handle, 1'000'000) == driver::FenceStatus::Done && read32(target, 48) == 0x33);
  // Bad chains.
  CHECK(d.submit(*context, Submission{0, false, false}, &handle) == SubmitError::BadChain);
  CHECK(d.submit(*context, Submission{head + 8, false, false}, &handle) == SubmitError::BadChain);
  CHECK(d.submit(*context, Submission{0x7000'0000, false, false}, &handle) == SubmitError::BadChain);
  d.destroy_context(context);
  d.stop();
  CHECK(rig->arena.live_device_allocations() == 0 && rig->arena.live_heap_allocations() == 0);
}

void test_many_chains() {
  auto rig = make_rig();
  CHECK(rig->start());
  MaliBifrostDevice& d = rig->device;
  MaliBifrostContext* context = d.create_context();
  MaliBifrostBuffer* jobs = nullptr;
  MaliBifrostBuffer* target = nullptr;
  CHECK(d.create_buffer(*context, 64 * 1024, bo_flag::kNoExec, &jobs) == VmError::None);
  CHECK(d.create_buffer(*context, 4096, bo_flag::kNoExec, &target) == VmError::None);
  JobHandle handles[20];
  for (uint32_t i = 0; i < 20; ++i) {
    const uint64_t head = write_chain(jobs, i * 256, target->gpu_va + i * 4, 0x100 + i);
    CHECK(d.submit(*context, Submission{head, (i % 3) == 0, false}, &handles[i]) == SubmitError::None);
  }
  // Two in flight on a slot at most: the second waits in _NEXT and the hardware starts it.
  for (uint32_t i = 0; i < 20; ++i) CHECK(d.wait(handles[i], 2'000'000) == driver::FenceStatus::Done);
  for (uint32_t i = 0; i < 20; ++i) CHECK(read32(target, i * 4) == 0x100 + i);
  CHECK(d.statistics().chains_done == 20 && d.statistics().resets == 0);
  // The queue limit.
  rig->jm.hang_chains = 2;
  uint32_t accepted = 0;
  SubmitError last = SubmitError::None;
  for (uint32_t i = 0; i < kSlotQueueDepth + 4; ++i) {
    JobHandle h;
    last = d.submit(*context, Submission{write_chain(jobs, (i % 64) * 256, target->gpu_va, i), false, false}, &h);
    accepted += last == SubmitError::None;
  }
  CHECK(accepted == kSlotQueueDepth && last == SubmitError::QueueFull);
  d.stop();   // fails what is left (Lost)
  CHECK(rig->arena.live_device_allocations() == 0);
}

void test_job_fault() {
  auto rig = make_rig();
  CHECK(rig->start());
  MaliBifrostDevice& d = rig->device;
  MaliBifrostContext* context = d.create_context();
  MaliBifrostBuffer* jobs = nullptr;
  MaliBifrostBuffer* target = nullptr;
  CHECK(d.create_buffer(*context, 4096, bo_flag::kNoExec, &jobs) == VmError::None);
  CHECK(d.create_buffer(*context, 4096, bo_flag::kNoExec, &target) == VmError::None);
  // A fault code reported by the job manager.
  rig->jm.fail_next = reg::exception::kDataInvalidFault;
  JobHandle failed, after;
  CHECK(d.submit(*context, Submission{write_chain(jobs, 0, target->gpu_va, 1), false, false}, &failed) == SubmitError::None);
  CHECK(d.submit(*context, Submission{write_chain(jobs, 256, target->gpu_va + 4, 2), false, false}, &after) == SubmitError::None);
  CHECK(d.wait(failed, 1'000'000) == driver::FenceStatus::Failed);
  const ChainFailure why = d.chain_failure(failed);
  CHECK(why.error == ChainError::Fault && (why.status & 0xFF) == reg::exception::kDataInvalidFault);
  // The chain queued behind it was cancelled in _NEXT and started again: it runs.
  CHECK(d.wait(after, 1'000'000) == driver::FenceStatus::Done && read32(target, 4) == 2);
  // A job type the hardware does not know: JOB_CONFIG_FAULT.
  const uint64_t head = write_chain(jobs, 512, target->gpu_va, 3);
  jobs->view()[512 + 16] = static_cast<uint8_t>(1 | 0x7F << 1);   // type 127
  JobHandle bad;
  CHECK(d.submit(*context, Submission{head, false, false}, &bad) == SubmitError::None);
  CHECK(d.wait(bad, 1'000'000) == driver::FenceStatus::Failed && (d.chain_failure(bad).status & 0xFF) == reg::exception::kJobConfigFault);
  CHECK(d.statistics().chains_failed == 2 && d.statistics().resets == 0);
  d.stop();
}

void test_heap_growth_and_fatal_fault() {
  auto rig = make_rig();
  CHECK(rig->start());
  MaliBifrostDevice& d = rig->device;
  MaliBifrostContext* context = d.create_context();
  MaliBifrostBuffer* jobs = nullptr;
  MaliBifrostBuffer* heap = nullptr;
  CHECK(d.create_buffer(*context, 4096, bo_flag::kNoExec, &jobs) == VmError::None);
  CHECK(d.create_buffer(*context, 8 * kMiB, bo_flag::kNoExec | bo_flag::kHeap, &heap) == VmError::None);
  // The write lands in an unbacked heap chunk: MMU fault, the heap grows, the chain resumes and completes.
  JobHandle handle;
  CHECK(d.submit(*context, Submission{write_chain(jobs, 0, heap->gpu_va + 2 * kMiB + 8, 0xAB), false, false}, &handle) == SubmitError::None);
  CHECK(d.wait(handle, 1'000'000) == driver::FenceStatus::Done);
  CHECK(heap->backed_chunks() == 1 && d.statistics().heap_growths == 1 && rig->jm.faults == 1);
  uint8_t* host = rig->jm.host_address(static_cast<uint32_t>(context->vm.bound_as), heap->gpu_va + 2 * kMiB + 8, 4);
  CHECK(host && host[0] == 0xAB);
  // A write to an address nothing maps: fatal; the chain fails with the fault, the address space is disabled.
  JobHandle fatal;
  CHECK(d.submit(*context, Submission{write_chain(jobs, 256, 0x9000'0000, 1), false, false}, &fatal) == SubmitError::None);
  CHECK(d.wait(fatal, 1'000'000) == driver::FenceStatus::Failed);
  CHECK(d.chain_failure(fatal).error == ChainError::Fault && (d.chain_failure(fatal).status & 0xF8) == 0xC0);
  CHECK(d.statistics().fatal_faults == 1 && context->vm.fatal_faults == 1);
  // The next chain of the context binds the address space again and runs.
  CHECK(d.submit(*context, Submission{write_chain(jobs, 512, heap->gpu_va + 2 * kMiB + 64, 0xCD), false, false}, &handle) == SubmitError::None);
  CHECK(d.wait(handle, 1'000'000) == driver::FenceStatus::Done && d.statistics().resets == 0);
  d.stop();
  CHECK(rig->arena.live_device_allocations() == 0);
}

void test_timeout_and_reset() {
  auto rig = make_rig();
  CHECK(rig->start());
  MaliBifrostDevice& d = rig->device;
  MaliBifrostContext* context = d.create_context();
  MaliBifrostBuffer* jobs = nullptr;
  MaliBifrostBuffer* target = nullptr;
  CHECK(d.create_buffer(*context, 4096, bo_flag::kNoExec, &jobs) == VmError::None);
  CHECK(d.create_buffer(*context, 4096, bo_flag::kNoExec, &target) == VmError::None);
  rig->jm.hang_chains = 1;
  JobHandle hung, queued, other_slot;
  CHECK(d.submit(*context, Submission{write_chain(jobs, 0, target->gpu_va, 1), false, false}, &hung) == SubmitError::None);
  CHECK(d.submit(*context, Submission{write_chain(jobs, 256, target->gpu_va + 4, 2), false, false}, &queued) == SubmitError::None);
  CHECK(d.submit(*context, Submission{write_chain(jobs, 512, target->gpu_va + 8, 3), true, false}, &other_slot) == SubmitError::None);
  const uint64_t begin = rig->time.now_us();
  CHECK(d.wait(hung, 2'000'000) == driver::FenceStatus::Failed);
  CHECK(rig->time.now_us() - begin >= kChainTimeoutUs);
  CHECK(d.chain_failure(hung).error == ChainError::TimedOut);
  // The reset: the chain behind it (abandoned in _NEXT or never started) runs again afterwards.
  CHECK(d.wait(queued, 2'000'000) == driver::FenceStatus::Done && read32(target, 4) == 2);
  CHECK(d.wait(other_slot, 2'000'000) == driver::FenceStatus::Done && read32(target, 8) == 3);
  const DeviceStatistics st = d.statistics();
  CHECK(st.resets == 1 && st.chains_timed_out == 1 && st.failed_resets == 0);
  CHECK(rig->gpu.soft_resets >= 2);   // bring-up and recovery
  CHECK(rig->jm.soft_stops >= 1);     // the slots were soft-stopped before the reset
  // The GPU works after the reset.
  JobHandle h;
  CHECK(d.submit(*context, Submission{write_chain(jobs, 768, target->gpu_va + 12, 4), false, false}, &h) == SubmitError::None);
  CHECK(d.wait(h, 1'000'000) == driver::FenceStatus::Done && read32(target, 12) == 4);
  // A GPU deaf to stops: the quiesce times out, the reset goes ahead anyway.
  rig->jm.hang_chains = 1;
  rig->jm.ignore_stops = true;
  CHECK(d.submit(*context, Submission{write_chain(jobs, 1024, target->gpu_va + 16, 5), false, false}, &h) == SubmitError::None);
  CHECK(d.wait(h, 2'000'000) == driver::FenceStatus::Failed && d.chain_failure(h).error == ChainError::TimedOut);
  rig->jm.ignore_stops = false;
  CHECK(d.statistics().resets == 2 && !d.lost());
  d.stop();
}

void test_lost_device() {
  auto rig = make_rig();
  CHECK(rig->start());
  MaliBifrostDevice& d = rig->device;
  MaliBifrostContext* context = d.create_context();
  MaliBifrostBuffer* jobs = nullptr;
  CHECK(d.create_buffer(*context, 4096, bo_flag::kNoExec, &jobs) == VmError::None);
  rig->jm.hang_chains = 1;
  JobHandle hung, queued;
  CHECK(d.submit(*context, Submission{write_chain(jobs, 0, jobs->gpu_va + 2048, 1), false, false}, &hung) == SubmitError::None);
  CHECK(d.submit(*context, Submission{write_chain(jobs, 256, jobs->gpu_va + 2052, 2), false, false}, &queued) == SubmitError::None);
  rig->gpu.soft_reset_never_completes = rig->gpu.hard_reset_never_completes = true;
  CHECK(d.wait(hung, 2'000'000) == driver::FenceStatus::Failed);
  CHECK(d.wait(queued, 2'000'000) == driver::FenceStatus::Failed && d.chain_failure(queued).error == ChainError::Lost);
  CHECK(d.lost() && d.statistics().failed_resets == 1);
  JobHandle h;
  CHECK(d.submit(*context, Submission{write_chain(jobs, 512, jobs->gpu_va + 2048, 3), false, false}, &h) == SubmitError::Lost);
  d.stop();
  CHECK(rig->arena.live_device_allocations() == 0);
}

void test_soft_stop_resume() {
  auto rig = make_rig();
  CHECK(rig->start());
  MaliBifrostDevice& d = rig->device;
  MaliBifrostContext* context = d.create_context();
  MaliBifrostBuffer* jobs = nullptr;
  MaliBifrostBuffer* target = nullptr;
  CHECK(d.create_buffer(*context, 4096, bo_flag::kNoExec, &jobs) == VmError::None);
  CHECK(d.create_buffer(*context, 4096, bo_flag::kNoExec, &target) == VmError::None);
  rig->jm.hang_chains = 1;
  JobHandle h;
  const uint64_t head = write_chain(jobs, 0, target->gpu_va, 0x51);
  CHECK(d.submit(*context, Submission{head, false, false}, &h) == SubmitError::None);
  CHECK(d.wait(h, 10'000) == driver::FenceStatus::TimedOut);   // still running
  d.soft_stop(1);
  CHECK(d.wait(h, 1'000'000) == driver::FenceStatus::Done && read32(target, 0) == 0x51);
  CHECK(d.statistics().chains_stopped == 1 && d.statistics().chains_resubmitted == 1 && d.statistics().resets == 0);
  // It was started again from JS_TAIL (the job it stopped at: here the head).
  CHECK(rig->jm.started.size() == 2 && rig->jm.started[1].head == head);
  d.stop();
}

void test_destroy_context_hard_stop() {
  auto rig = make_rig();
  CHECK(rig->start());
  MaliBifrostDevice& d = rig->device;
  MaliBifrostContext* doomed = d.create_context();
  MaliBifrostContext* other = d.create_context();
  MaliBifrostBuffer* jobs = nullptr;
  MaliBifrostBuffer* other_jobs = nullptr;
  CHECK(d.create_buffer(*doomed, 4096, bo_flag::kNoExec, &jobs) == VmError::None);
  CHECK(d.create_buffer(*other, 4096, bo_flag::kNoExec, &other_jobs) == VmError::None);
  rig->jm.hang_chains = 1;
  JobHandle running, waiting, survivor;
  CHECK(d.submit(*doomed, Submission{write_chain(jobs, 0, jobs->gpu_va + 2048, 1), false, false}, &running) == SubmitError::None);
  CHECK(d.submit(*doomed, Submission{write_chain(jobs, 256, jobs->gpu_va + 2052, 2), true, false}, &waiting) == SubmitError::None);
  CHECK(d.submit(*other, Submission{write_chain(other_jobs, 0, other_jobs->gpu_va + 2048, 3), false, false}, &survivor) == SubmitError::None);
  d.destroy_context(doomed);
  CHECK(d.wait(running, 0) == driver::FenceStatus::Failed && d.chain_failure(running).error == ChainError::Cancelled);
  // Both of its chains were still on the hardware (slot 1 hung, slot 0 not yet finished): each hard-stopped, by its chain flag.
  CHECK(d.wait(waiting, 0) == driver::FenceStatus::Failed && d.chain_failure(waiting).error == ChainError::Cancelled);
  CHECK(rig->jm.hard_stops == 2 && rig->jm.soft_stops == 0);
  CHECK(d.wait(survivor, 1'000'000) == driver::FenceStatus::Done && read32(other_jobs, 2048) == 3);
  CHECK(d.statistics().resets == 0);
  CHECK(d.submit(*doomed, Submission{0x1000, false, false}, &running) == SubmitError::BadContext);
  d.stop();
  CHECK(rig->arena.live_device_allocations() == 0);
}

void test_power_management() {
  auto rig = make_rig();
  CHECK(rig->start());
  MaliBifrostDevice& d = rig->device;
  MaliBifrostContext* context = d.create_context();
  MaliBifrostBuffer* jobs = nullptr;
  CHECK(d.create_buffer(*context, 4096, bo_flag::kNoExec, &jobs) == VmError::None);
  // Idle for 50 ms: the GPU's domains go off and the platform is told.
  rig->time.advance(kAutosuspendUs + 1);
  d.poll();
  CHECK(!d.powered() && rig->gpu.ready(mbr::kShaderReadyLo) == 0 && rig->power.runtime_suspends == 1 && d.statistics().runtime_suspends == 1);
  // A submission brings it back with a full reset and runs.
  const uint32_t resets_before = rig->gpu.soft_resets;
  JobHandle h;
  CHECK(d.submit(*context, Submission{write_chain(jobs, 0, jobs->gpu_va + 2048, 0x77), false, false}, &h) == SubmitError::None);
  CHECK(d.powered() && rig->gpu.soft_resets == resets_before + 1 && rig->power.runtime_resumes == 1);
  CHECK(d.wait(h, 1'000'000) == driver::FenceStatus::Done && read32(jobs, 2048) == 0x77);
  // System suspend waits for the GPU to go idle; nothing is accepted until resume.
  CHECK(d.suspend());
  CHECK(!d.powered() && rig->power.system_suspends == 1);
  CHECK(d.submit(*context, Submission{write_chain(jobs, 256, jobs->gpu_va + 2052, 1), false, false}, &h) == SubmitError::Stopped);
  CHECK(d.resume() && d.powered() && rig->power.system_resumes == 1);
  CHECK(d.submit(*context, Submission{write_chain(jobs, 256, jobs->gpu_va + 2052, 0x78), false, false}, &h) == SubmitError::None);
  CHECK(d.wait(h, 1'000'000) == driver::FenceStatus::Done && read32(jobs, 2052) == 0x78);
  // A platform that cannot power the GPU again: the submission fails and the device is lost.
  rig->time.advance(kAutosuspendUs + 1);
  d.poll();
  CHECK(!d.powered());
  rig->power.fail_resume = true;
  CHECK(d.submit(*context, Submission{write_chain(jobs, 0, jobs->gpu_va + 2048, 1), false, false}, &h) == SubmitError::PowerFailed && d.lost());
  d.stop();
  CHECK(rig->arena.live_device_allocations() == 0);
}

void test_interrupt_driven() {
  auto rig = make_rig();
  rig->jm.raise = [&](uint32_t line) { (void)rig->lines.raise(line == 0 ? kJobLine : kMmuLine); };
  CHECK(rig->start(true));
  MaliBifrostDevice& d = rig->device;
  CHECK(d.interrupt_driven(0) && d.interrupt_driven(1) && d.interrupt_driven(2));
  MaliBifrostContext* context = d.create_context();
  MaliBifrostBuffer* jobs = nullptr;
  MaliBifrostBuffer* heap = nullptr;
  CHECK(d.create_buffer(*context, 4096, bo_flag::kNoExec, &jobs) == VmError::None);
  CHECK(d.create_buffer(*context, 4 * kMiB, bo_flag::kNoExec | bo_flag::kHeap, &heap) == VmError::None);
  JobHandle h;
  CHECK(d.submit(*context, Submission{write_chain(jobs, 0, heap->gpu_va + 8, 0x99), false, false}, &h) == SubmitError::None);
  CHECK(d.wait(h, 1'000'000) == driver::FenceStatus::Done);
  const DeviceStatistics st = d.statistics();
  CHECK(st.job_interrupts >= 1 && st.mmu_interrupts == 1 && st.heap_growths == 1);
  // The fast routine of a line that has nothing pending declines (a shared line).
  CHECK(!rig->lines.raise(kJobLine));
  d.stop();
  // The lines were given back.
  CHECK(!rig->lines.raise(kJobLine));
}

}  // namespace

int main() {
  test_start();
  test_start_failures();
  test_write_value_chain();
  test_many_chains();
  test_job_fault();
  test_heap_growth_and_fatal_fault();
  test_timeout_and_reset();
  test_lost_device();
  test_soft_stop_resume();
  test_destroy_context_hard_stop();
  test_power_management();
  test_interrupt_driven();
  if (g_failed) {
    printf("MaliBifrostDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliBifrostDeviceTest: all passed\n");
  return 0;
}
