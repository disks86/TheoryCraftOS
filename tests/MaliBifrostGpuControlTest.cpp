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

// The GPU control block of Mali Bifrost (MaliBifrostGpuControl) against tests/FakeMaliBifrostGpu.hpp: the reset sequence with its hard-reset fallback
// and TMIX_8463, the power-domain sequences and their timeouts, cache maintenance through the interrupt and by polling, the cycle counter, 64-bit live
// reads, and the "gpu" interrupt routine (faults, storms, a shared or dead line), including from several threads.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeMaliBifrostGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostGpuControl.hpp"

using namespace hardware;
using namespace hardware::mali_bifrost;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

void test_soft_reset() {
  FakeDriverTime time;
  FakeMaliBifrostGpu gpu(time);
  gpu.raise_gpu(reg::kGpuIrqResetCompleted | reg::kGpuIrqFault);   // stale bits from before
  MaliBifrostGpuControl control(gpu.regs, time);
  CHECK(control.reset(0) == ResetResult::Soft);
  CHECK(gpu.soft_resets == 1 && gpu.hard_resets == 0);
  CHECK(gpu.regs.wrote_exactly({{reg::kGpuIntMask, 0}, {reg::kGpuIntClear, 0x100}, {reg::kGpuCmd, 1}, {reg::kGpuIntClear, 0x30781}, {reg::kGpuIntMask, 0x30081}}));
  CHECK(gpu.raw_gpu_irq() == 0);
  // Polled every 10 us; the fake completes after 20 us.
  CHECK(time.total_delay_us() >= 20 && time.total_delay_us() <= 40);
  CHECK(gpu.regs.violations().empty());
}

void test_hard_reset_fallback() {
  FakeDriverTime time;
  FakeMaliBifrostGpu gpu(time);
  gpu.soft_reset_never_completes = true;
  MaliBifrostGpuControl control(gpu.regs, time);
  CHECK(control.reset(0) == ResetResult::Hard);
  CHECK(gpu.soft_resets == 1 && gpu.hard_resets == 1);
  CHECK(gpu.regs.writes_to(reg::kGpuCmd) == std::vector<uint64_t>{1, 2});
  CHECK(gpu.regs.peek(reg::kGpuIntMask) == 0x30081);
  // 10 ms of soft-reset polling, then the hard reset.
  CHECK(time.total_delay_us() >= 10'000 && time.total_delay_us() <= 10'200);
}

void test_reset_failures() {
  {
    FakeDriverTime time;
    FakeMaliBifrostGpu gpu(time);
    gpu.soft_reset_never_completes = gpu.hard_reset_never_completes = true;
    MaliBifrostGpuControl control(gpu.regs, time);
    CHECK(control.reset(0) == ResetResult::Failed);
    CHECK(gpu.regs.peek(reg::kGpuIntMask) == 0);   // left masked
    CHECK(time.total_delay_us() <= 20'400);         // bounded: 10 ms + 10 ms
    CHECK(reset_result_name(ResetResult::Failed)[0] != 0);
  }
  {
    FakeDriverTime time;
    FakeMaliBifrostGpu gpu(time);
    gpu.protected_survives_reset = true;
    gpu.protected_mode = true;
    MaliBifrostGpuControl control(gpu.regs, time);
    CHECK(control.reset(0) == ResetResult::ProtectedModeStuck);
    CHECK(gpu.regs.peek(reg::kGpuIntMask) == 0);
  }
  {
    FakeDriverTime time;
    FakeMaliBifrostGpu gpu(time);
    gpu.regs.set_dead(true);   // reads all ones: RESET_COMPLETED "set", but so is PROTECTED_MODE_ACTIVE
    MaliBifrostGpuControl control(gpu.regs, time);
    CHECK(control.reset(0) == ResetResult::ProtectedModeStuck);
  }
}

void test_reset_tmix_8463() {
  FakeDriverTime time;
  FakeMaliBifrostGpu gpu(time);
  MaliBifrostGpuControl control(gpu.regs, time);
  // L2 in a transition when the reset is asked for: the reset waits until it ends.
  gpu.regs.poke(reg::kL2PwrtransLo, 1);
  time.at(500, [&] { gpu.regs.poke(reg::kL2PwrtransLo, 0); });
  CHECK(control.reset(issue_bit(Issue::Tmix8463)) == ResetResult::Soft);
  const auto accesses = gpu.regs.accesses();
  bool saw_cmd = false, trans_before = false;
  for (const auto& a : accesses) {
    if (!a.write && a.offset == reg::kL2PwrtransLo && !saw_cmd) trans_before = true;
    if (a.write && a.offset == reg::kGpuCmd) saw_cmd = true;
  }
  CHECK(trans_before && saw_cmd);
  CHECK(time.total_delay_us() >= 500);
  // Without the erratum the register is not looked at.
  FakeDriverTime time2;
  FakeMaliBifrostGpu gpu2(time2);
  MaliBifrostGpuControl control2(gpu2.regs, time2);
  CHECK(control2.reset(0) == ResetResult::Soft);
  CHECK(gpu2.regs.read_count(reg::kL2PwrtransLo) == 0);
  // A transition that never ends: bounded, and the reset still happens.
  FakeDriverTime time3;
  FakeMaliBifrostGpu gpu3(time3);
  gpu3.regs.poke(reg::kL2PwrtransLo, 1);
  MaliBifrostGpuControl control3(gpu3.regs, time3);
  CHECK(control3.reset(issue_bit(Issue::Tmix8463)) == ResetResult::Soft);
  CHECK(time3.total_delay_us() >= gpu_control::kL2TransitionTimeoutUs && time3.total_delay_us() < gpu_control::kL2TransitionTimeoutUs + 1000);
}

void test_power_on_off() {
  FakeDriverTime time;
  FakeMaliBifrostGpu::Config cfg;
  cfg.shader_present = 0x7;
  FakeMaliBifrostGpu gpu(time, cfg);
  MaliBifrostGpuControl control(gpu.regs, time);
  CHECK(control.reset(0) == ResetResult::Soft);
  gpu.regs.clear_log();
  const PowerResult on = control.power_on(1, 0x7, 1);
  CHECK(on.ok());
  CHECK(control.l2_ready() == 1 && control.shader_ready() == 7 && control.tiler_ready() == 1);
  // L2 first, then the cores, then the tiler, each after the one before became ready.
  CHECK(gpu.regs.wrote_in_order({{reg::kL2PwronLo, 1}, {reg::kShaderPwronLo, 7}, {reg::kTilerPwronLo, 1}}));
  gpu.regs.clear_log();
  const uint32_t clean_before = gpu.clean_invalidates;
  const PowerOffResult off = control.power_off(1, 0x7, 1, issue_bit(Issue::Ttrx921));
  CHECK(off.ok());
  CHECK(gpu.clean_invalidates == clean_before + 1);
  CHECK(gpu.regs.wrote_in_order({{reg::kGpuCmd, 8}, {reg::kShaderPwroffLo, 7}, {reg::kTilerPwroffLo, 1}, {reg::kL2PwroffLo, 1}}));
  CHECK(control.l2_ready() == 0 && control.shader_ready() == 0 && control.tiler_ready() == 0);
  // Without TTRX_921 no clean.
  CHECK(control.power_on(1, 7, 1).ok());
  CHECK(control.power_off(1, 7, 1, 0).ok());
  CHECK(gpu.clean_invalidates == clean_before + 1);
}

void test_power_timeouts() {
  FakeDriverTime time;
  FakeMaliBifrostGpu gpu(time);
  MaliBifrostGpuControl control(gpu.regs, time);
  CHECK(control.reset(0) == ResetResult::Soft);
  gpu.stuck_on_shader = 0x2;
  const uint64_t before = time.total_delay_us();
  PowerResult on = control.power_on(1, 0x3, 1);
  CHECK(on.l2_ready && !on.shaders_ready && on.tiler_ready && !on.ok());
  CHECK(on.shaders_seen == 0x1);
  // The 20 ms shader wait ran out, and the tiler was still powered.
  CHECK(time.total_delay_us() - before >= 20'000 && time.total_delay_us() - before < 21'000);
  gpu.stuck_on_shader = 0;
  gpu.stuck_on_tiler = 1;
  gpu.regs.poke(reg::kTilerReadyLo, 0);   // (as if it had been powered off)
  on = control.power_on(1, 0x3, 1);
  CHECK(!on.tiler_ready && on.shaders_ready);
  gpu.stuck_off_l2 = 1;
  const PowerOffResult off = control.power_off(1, 3, 1, 0);
  CHECK(off.shaders_off && off.tiler_off && !off.l2_off && !off.ok());
}

void test_clean_caches() {
  // Interrupt-driven: the routine sees CLEAN_CACHES_COMPLETED.
  FakeDriverTime time;
  FakeMaliBifrostGpu gpu(time);
  MaliBifrostGpuControl control(gpu.regs, time);
  CHECK(control.reset(0) == ResetResult::Soft);
  control.set_quiet(false);
  control.set_interrupt_attached(false);   // polled: the waiter runs the routine
  CHECK(control.clean_caches(false));
  CHECK(gpu.cleans == 1 && control.clean_completions() == 1);
  CHECK(gpu.regs.wrote_in_order({{reg::kGpuIntClear, reg::kGpuIrqCleanCachesCompleted}, {reg::kGpuCmd, 7}}));
  CHECK(control.clean_caches(true));
  CHECK(gpu.clean_invalidates == 1 && control.clean_completions() == 2);
  CHECK(gpu.raw_gpu_irq() == 0);
  // The interrupt mask was cleared by a fault: the waiter takes the bit from RAWSTAT itself.
  gpu.regs.poke(reg::kGpuIntMask, 0);
  CHECK(control.clean_caches(true));
  CHECK(control.clean_completions() == 2 && gpu.raw_gpu_irq() == 0);
  // Never completes: 1 s, then false.
  gpu.clean_never_completes = true;
  gpu.regs.poke(reg::kGpuIntMask, 0x30081);
  const uint64_t before = time.total_delay_us();
  CHECK(!control.clean_caches(true));
  CHECK(time.total_delay_us() - before >= 1'000'000 && time.total_delay_us() - before < 1'001'000);
}

void test_cycle_counter() {
  FakeDriverTime time;
  FakeMaliBifrostGpu gpu(time);
  MaliBifrostGpuControl control(gpu.regs, time);
  control.cycle_counter_get();
  control.cycle_counter_get();
  CHECK(gpu.regs.writes_to(reg::kGpuCmd) == std::vector<uint64_t>{reg::kGpuCmdCycleCountStart});
  CHECK(control.cycle_counter_users() == 2);
  time.advance(1234);
  CHECK(control.cycle_count() == 1234);
  control.cycle_counter_put();
  CHECK(gpu.regs.writes_to(reg::kGpuCmd).size() == 1);
  control.cycle_counter_put();
  CHECK(gpu.regs.writes_to(reg::kGpuCmd) == (std::vector<uint64_t>{reg::kGpuCmdCycleCountStart, reg::kGpuCmdCycleCountStop}));
  control.cycle_counter_put();   // unbalanced: no write, no wrap
  CHECK(control.cycle_counter_users() == 0 && gpu.regs.writes_to(reg::kGpuCmd).size() == 2);
  // The timestamp: HI, LO, HI.
  CHECK(control.timestamp() == time.now_us());
}

void test_live_read_carry() {
  FakeDriverTime time;
  FakeMaliBifrostGpu gpu(time);
  MaliBifrostGpuControl control(gpu.regs, time);
  // HI moves from 1 to 2 between the reads; LO wrapped.
  gpu.regs.define(reg::kCycleCountHi).read_only().on_read(nullptr).script({1, 2, 2});
  gpu.regs.define(reg::kCycleCountLo).read_only().on_read(nullptr).script({0xFFFFFFFF, 0x00000005});
  CHECK(control.cycle_count() == (uint64_t{2} << 32 | 5));
}

void test_interrupt_routine() {
  FakeDriverTime time;
  FakeMaliBifrostGpu gpu(time);
  MaliBifrostGpuControl control(gpu.regs, time);
  // Quiet (before the first reset, or suspended): not ours, nothing read.
  gpu.raise_gpu(reg::kGpuIrqFault);
  gpu.regs.poke(reg::kGpuIntMask, 0x30081);
  CHECK(!control.handle_interrupt());
  CHECK(gpu.regs.read_count(reg::kGpuIntStat) == 0);
  CHECK(control.reset(0) == ResetResult::Soft);
  control.set_quiet(false);
  // Nothing pending: not ours.
  CHECK(!MaliBifrostGpuControl::interrupt_routine(&control));
  // A fault: recorded, every GPU interrupt masked, acknowledged.
  gpu.set_gpu_fault(0x00030258, 0x123456789ABCull);
  gpu.raise_gpu(reg::kGpuIrqFault | reg::kGpuIrqMultipleFault);
  CHECK(control.handle_interrupt());
  const GpuFault fault = control.last_fault();
  CHECK(fault.status == 0x00030258 && fault.address == 0x123456789ABCull && fault.multiple && fault.count == 1);
  CHECK(gpu.regs.peek(reg::kGpuIntMask) == 0 && gpu.raw_gpu_irq() == 0);
  // Masked: a second fault does not reach STAT.
  gpu.raise_gpu(reg::kGpuIrqFault);
  CHECK(!control.handle_interrupt());
  control.restore_interrupt_mask();
  CHECK(control.handle_interrupt());
  CHECK(control.last_fault().count == 2 && !control.last_fault().multiple);
  // A dead GPU reads all ones: not acted on.
  control.restore_interrupt_mask();
  gpu.regs.set_dead(true);
  CHECK(!control.handle_interrupt());
  gpu.regs.set_dead(false);
  // A counter sample.
  gpu.raise_gpu(reg::kGpuIrqPerfcntSampleCompleted);
  CHECK(control.handle_interrupt() && control.sample_completions() == 1);
}

void test_interrupt_threads() {
  // One thread runs the routine (an interrupt line is never handled on two cores at once) while the owner waits for cache cleans and two more threads
  // read the fault record: every completion is counted once, and no record is seen torn.
  FakeDriverTime time;
  FakeMaliBifrostGpu gpu(time);
  gpu.clean_delay_us = 0;
  MaliBifrostGpuControl control(gpu.regs, time);
  CHECK(control.reset(0) == ResetResult::Soft);
  control.set_quiet(false);
  control.set_interrupt_attached(true);
  bool stop = false;
  std::vector<std::thread> threads;
  for (int t = 0; t < 3; ++t)
    threads.emplace_back([&, t] {
      while (!__atomic_load_n(&stop, __ATOMIC_ACQUIRE)) {
        if (t == 0) (void)control.handle_interrupt();
        const GpuFault f = control.last_fault();
        if (f.count && !(f.status == 0x58 && f.address == 0x1000)) __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);
      }
    });
  gpu.set_gpu_fault(0x58, 0x1000);
  for (int i = 0; i < 50; ++i) {
    if (i % 10 == 0) {
      gpu.raise_gpu(reg::kGpuIrqFault);
      control.restore_interrupt_mask();
    }
    CHECK(control.clean_caches(i & 1));
  }
  __atomic_store_n(&stop, true, __ATOMIC_RELEASE);
  for (auto& t : threads) t.join();
  (void)control.handle_interrupt();
  CHECK(control.clean_completions() <= 50 && control.clean_completions() >= 1);
  CHECK(control.last_fault().count >= 1 && control.last_fault().count <= 5);
}

}  // namespace

int main() {
  test_soft_reset();
  test_hard_reset_fallback();
  test_reset_failures();
  test_reset_tmix_8463();
  test_power_on_off();
  test_power_timeouts();
  test_clean_caches();
  test_cycle_counter();
  test_live_read_carry();
  test_interrupt_routine();
  test_interrupt_threads();
  if (g_failed) {
    printf("MaliBifrostGpuControlTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliBifrostGpuControlTest: all passed\n");
  return 0;
}
