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

// Host test of the GPU control block of the Mali Valhall JM driver (MaliValhallJmGpuControl.*) against the device model in
// tests/FakeMaliValhallJmGpu.hpp: the soft reset with its hard-reset fallback (docs/Hardware/Arm/MaliValhallJm.md 7.3), the configuration writes
// in their order (7.3 step 6, 16), power on and off with their timeouts (7.4, 7.5), cache cleans by interrupt and by polling, the cycle counter,
// and the `gpu` interrupt routine with faults, a dead device and an interrupt that is not ours. Links tests/HostThreads.cpp: cleans and cycle-counter
// users race from several threads.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeMaliValhallJmGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmGpuControl.hpp"

using namespace hardware::mali_valhall_jm;
using drivertest::FakeDriverTime;
using drivertest::FakeMaliValhallJmGpu;
using Write = drivertest::RegisterModel::Write;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Rig {
  FakeMaliValhallJmGpu gpu;
  FakeDriverTime time;
  MaliValhallJmGpuControl control;
  RawFeatures raw;
  uint64_t start;
  explicit Rig(const FakeMaliValhallJmGpu::Config& config = FakeMaliValhallJmGpu::Config())
      : gpu(config), control(gpu.registers(), time), start(time.now_us()) {}
  uint64_t elapsed() const { return time.now_us() - start; }
  bool identify_now() {
    control.read_features(raw);
    Optional<Identity> id = identify(raw.gpu_id, technology_from(raw.thread_features));
    if (!id.has_value()) return false;
    control.set_identity(*id, raw);
    return true;
  }
};

void test_soft_reset() {
  Rig rig;
  rig.gpu.registers().poke(reg::kGpuIrqRawstat, kGpuIrqResetCompleted | kGpuIrqFault);   // left over from before
  rig.gpu.registers().clear_log();
  CHECK(rig.control.soft_reset() == ResetResult::Soft);
  CHECK(rig.gpu.registers().wrote_exactly({{reg::kGpuIrqMask, 0},
                                           {reg::kGpuIrqClear, kGpuIrqResetCompleted},
                                           {reg::kGpuCommand, reg::kGpuCommandSoftReset},
                                           {reg::kGpuIrqClear, 0xFFFFFFFFu},
                                           {reg::kGpuIrqMask, 0x00010081u}}));
  CHECK(rig.gpu.soft_resets() == 1 && rig.gpu.hard_resets() == 0);
  CHECK(rig.gpu.registers().peek(reg::kGpuIrqRawstat) == 0);
  CHECK(rig.gpu.violations().empty());
  CHECK((kGpuIrqNormalMask | kGpuIrqCleanCachesCompleted) == kGpuIrqDocumentedMask);
}

void test_reset_completes_late() {
  // The soft reset completes after 5 ms: no hard reset.
  Rig rig;
  rig.gpu.soft_reset_works = false;
  rig.time.at(5000, [&] { rig.gpu.registers().poke_bits(reg::kGpuIrqRawstat, kGpuIrqResetCompleted); });
  CHECK(rig.control.soft_reset() == ResetResult::Soft);
  CHECK(rig.gpu.hard_resets() == 0);
}

void test_hard_reset_fallback() {
  Rig rig;
  rig.gpu.soft_reset_works = false;
  rig.gpu.registers().clear_log();
  CHECK(rig.control.soft_reset() == ResetResult::Hard);
  CHECK(rig.gpu.soft_resets() == 1 && rig.gpu.hard_resets() == 1);
  CHECK(rig.gpu.registers().wrote_in_order({{reg::kGpuCommand, reg::kGpuCommandSoftReset}, {reg::kGpuCommand, reg::kGpuCommandHardReset},
                                            {reg::kGpuIrqClear, 0xFFFFFFFFu}, {reg::kGpuIrqMask, 0x00010081u}}));
  // The soft reset was given its 10 ms before the hard one.
  CHECK(rig.elapsed() >= 10'000 && rig.elapsed() < 10'200);
}

void test_reset_timeout() {
  Rig rig;
  rig.gpu.soft_reset_works = false;
  rig.gpu.hard_reset_works = false;
  CHECK(rig.control.soft_reset() == ResetResult::Timeout);
  CHECK(rig.elapsed() >= 20'000 && rig.elapsed() < 20'400);
  // Interrupts stay masked: nothing is enabled on a GPU that did not come back.
  CHECK(rig.gpu.registers().peek(reg::kGpuIrqMask) == 0);
  // A dead device: every read all-ones, RESET_COMPLETED "set". The caller sees GPU_ID 0xFFFFFFFF afterwards and refuses it.
  Rig dead;
  dead.gpu.registers().set_dead(true);
  (void)dead.control.soft_reset();
  RawFeatures raw;
  dead.control.read_features(raw);
  CHECK(raw.gpu_id == 0xFFFFFFFFu && !identify(raw.gpu_id).has_value());
}

void test_features() {
  Rig rig;
  CHECK(rig.identify_now());
  CHECK(rig.raw.gpu_id == 0x90010010u && rig.raw.shader_present == 0x1F && rig.raw.as_present == 0xFF && rig.raw.js_present == 7);
  CHECK(rig.raw.js_features[0] == 0x20E && rig.raw.js_features[3] == 0 && rig.raw.texture_features[0] == 0x00FE001E);
  CHECK(rig.control.identity().model->product == Product::G57);
}

void test_configure_g57() {
  Rig rig;
  CHECK(rig.identify_now());
  rig.gpu.registers().clear_log();
  GpuConfig config;
  config.coherency = select_coherency(true, {}, rig.raw.coherency_features);
  rig.control.configure(config);
  // SHADER_CONFIG = VAR_ALGORITHM; TILER_CONFIG written back as read; L2_MMU_CONFIG with [12:7] and [17:13] cleared; JM_CONFIG with the IDVS size
  // 0xF in [21:16] and the rest as read; COHERENCY_ENABLE ACE-Lite.
  const uint32_t l2 = 0x0003FFE0u & ~((0x3Fu << 7) | (0x1Fu << 13));
  CHECK(rig.gpu.registers().wrote_exactly({{reg::kShaderConfig, 0x20000000u},
                                           {reg::kTilerConfig, 0x1},
                                           {reg::kL2MmuConfig, l2},
                                           {reg::kJmConfig, 0x000F0104u},
                                           {reg::kCoherencyEnable, kCoherencyAceLite}}));
}

void test_configure_g68_ace_and_overrides() {
  Rig rig(FakeMaliValhallJmGpu::g68_r1p1());
  rig.gpu.registers().poke(reg::kJmConfig, 0x003F0104u);   // a firmware-set group size is replaced
  CHECK(rig.identify_now());
  rig.gpu.registers().clear_log();
  GpuConfig config;
  config.coherency.protocol = kCoherencyAce;
  config.idvs_group_size = 0x40;   // too big: the default
  rig.control.configure(config);
  const uint32_t l2 = (0x0001FFE0u & ~((0x3Fu << 5) | (0x1Fu << 12))) | kL2MmuConfigAllowSnoopDisparity;
  CHECK(rig.gpu.registers().wrote_exactly({{reg::kShaderConfig, 0x20000000u},
                                           {reg::kTilerConfig, 0x1},
                                           {reg::kL2MmuConfig, l2},
                                           {reg::kJmConfig, 0x000F0104u},
                                           {reg::kCoherencyEnable, kCoherencyAce}}));
  // The devicetree's quirk overrides replace the computed values.
  rig.gpu.registers().clear_log();
  config.jm_config = 0x1234u;
  config.shader_config = 0u;
  config.tiler_config = 0x7u;
  config.l2_mmu_config = 0x55u;
  config.coherency.protocol = kCoherencyNone;
  rig.control.configure(config);
  CHECK(rig.gpu.registers().wrote_exactly({{reg::kShaderConfig, 0},
                                           {reg::kTilerConfig, 7},
                                           {reg::kL2MmuConfig, 0x55},
                                           {reg::kJmConfig, 0x1234},
                                           {reg::kCoherencyEnable, kCoherencyNone}}));
}

void test_power_on_off() {
  Rig rig;
  CHECK(rig.control.power_on() == PowerResult::NotIdentified && rig.control.power_off() == PowerResult::NotIdentified);
  CHECK(rig.identify_now());
  rig.gpu.registers().clear_log();
  CHECK(rig.control.power_on() == PowerResult::Ok);
  CHECK(rig.gpu.registers().wrote_exactly({{reg::kL2Pwron, 1}, {reg::kShaderPwron, 0x1F}, {reg::kTilerPwron, 1}}));
  CHECK(rig.control.powered_core_mask() == 0x1F);
  CHECK(rig.gpu.registers().peek(reg::kShaderReady) == 0x1F && rig.gpu.registers().peek(reg::kL2Ready) == 1);
  // Off: TTRX_921 (every v9 part) cleans first, then shader cores, tiler, L2.
  rig.gpu.registers().clear_log();
  CHECK(rig.control.power_off() == PowerResult::Ok);
  CHECK(rig.gpu.registers().wrote_in_order({{reg::kGpuCommand, reg::kGpuCommandCleanInvCaches}, {reg::kShaderPwroff, 0x1F}, {reg::kTilerPwroff, 1},
                                            {reg::kL2Pwroff, 1}}));
  CHECK(rig.gpu.cleans() == 1 && rig.control.powered_core_mask() == 0);
  CHECK(rig.gpu.registers().peek(reg::kShaderReady) == 0 && rig.gpu.registers().peek(reg::kL2Ready) == 0);
  CHECK(rig.gpu.registers().writes_to(reg::kShaderPwron + 4).empty());   // fewer than 32 cores: the HI word is never written
}

void test_power_timeouts() {
  {
    Rig rig;
    CHECK(rig.identify_now());
    rig.gpu.l2_power_stuck = true;
    CHECK(rig.control.power_on() == PowerResult::L2Timeout);
    CHECK(rig.elapsed() >= 20'000 && rig.elapsed() < 20'100);
    CHECK(rig.gpu.registers().writes_to(reg::kShaderPwron).empty());   // nothing after the L2
  }
  {
    Rig rig;
    CHECK(rig.identify_now());
    rig.gpu.shader_power_stuck = true;
    CHECK(rig.control.power_on() == PowerResult::ShaderTimeout && rig.control.powered_core_mask() == 0);
  }
  {
    Rig rig;
    CHECK(rig.identify_now());
    rig.gpu.tiler_power_stuck = true;
    CHECK(rig.control.power_on() == PowerResult::TilerTimeout);
    CHECK(rig.elapsed() >= 1'000 && rig.elapsed() < 1'100);
    CHECK(strcmp(power_result_name(PowerResult::TilerTimeout), "the tiler did not power on") == 0);
  }
  {
    // A stuck power-down and a clean that never completes: every step still runs, the first failure is reported.
    Rig rig;
    CHECK(rig.identify_now());
    CHECK(rig.control.power_on() == PowerResult::Ok);
    rig.gpu.power_off_stuck = true;
    rig.gpu.clean_completes = false;
    CHECK(rig.control.power_off() == PowerResult::ShaderTimeout);
    CHECK(rig.gpu.registers().writes_to(reg::kL2Pwroff).size() == 1 && rig.gpu.registers().writes_to(reg::kTilerPwroff).size() == 1);
  }
  {
    // A 40-core part: both words of the masks.
    FakeMaliValhallJmGpu::Config config;
    config.shader_present = 0xFF'FFFFFFFFULL;
    Rig rig(config);
    CHECK(rig.identify_now());
    CHECK(rig.control.power_on() == PowerResult::Ok);
    CHECK(rig.gpu.registers().writes_to(reg::kShaderPwron) == std::vector<uint64_t>{0xFFFFFFFFu});
    CHECK(rig.gpu.registers().writes_to(reg::kShaderPwron + 4) == std::vector<uint64_t>{0xFF});
    CHECK(rig.control.powered_core_mask() == 0xFF'FFFFFFFFULL);
  }
}

void test_manual_core_stacks() {
  // 7.4 "Core stacks": JM_CONFIG bit 8; the stacks on after the L2 and before the cores, off after the cores.
  FakeMaliValhallJmGpu::Config config;
  config.stack_present = 0x3;
  Rig rig(config);
  CHECK(rig.identify_now());
  GpuConfig gc;
  gc.manual_stack_power = true;
  rig.control.configure(gc);
  CHECK((rig.gpu.registers().peek(reg::kJmConfig) & kJmConfigManualPowerControl) != 0);
  CHECK((rig.gpu.registers().peek(reg::kJmConfig) & kJmConfigIdvsGroupMask) == (0xFu << 16));
  rig.gpu.registers().clear_log();
  CHECK(rig.control.power_on() == PowerResult::Ok);
  CHECK(rig.gpu.registers().wrote_in_order({{reg::kL2Pwron, 1}, {reg::kStackPwron, 0x3}, {reg::kShaderPwron, 0x1F}, {reg::kTilerPwron, 1}}));
  CHECK(rig.gpu.registers().peek(reg::kStackReady) == 0x3);
  rig.gpu.registers().clear_log();
  CHECK(rig.control.power_off() == PowerResult::Ok);
  CHECK(rig.gpu.registers().wrote_in_order({{reg::kShaderPwroff, 0x1F}, {reg::kStackPwroff, 0x3}, {reg::kL2Pwroff, 1}}));
  CHECK(rig.gpu.registers().peek(reg::kStackReady) == 0);
  // The stacks do not come up: StackTimeout after 20 ms, and no shader core was asked to power on.
  rig.gpu.stack_power_stuck = true;
  rig.gpu.registers().clear_log();
  const uint64_t before = rig.time.now_us();
  CHECK(rig.control.power_on() == PowerResult::StackTimeout);
  CHECK(rig.time.now_us() - before >= kStackPowerOnTimeoutUs);
  CHECK(rig.gpu.registers().writes_to(reg::kShaderPwron).empty());
  CHECK(strcmp(power_result_name(PowerResult::StackTimeout), "the core stacks did not power on") == 0);
  // The stacks do not power off: reported, the L2 still goes off.
  rig.gpu.stack_power_stuck = false;
  CHECK(rig.control.power_on() == PowerResult::Ok);
  rig.gpu.power_off_stuck = true;
  CHECK(rig.control.power_off() != PowerResult::Ok);
  CHECK(rig.gpu.registers().peek(reg::kL2Ready) == 0);
  // By default the stacks are not touched, and bits 2..8 stay as read after reset (the model's reset value 0x104 has bit 8 set: the driver
  // neither clears it nor takes it as a request to power the stacks).
  Rig plain(config);
  CHECK(plain.identify_now());
  plain.control.configure(GpuConfig());
  CHECK((plain.gpu.registers().peek(reg::kJmConfig) & 0x1FCu) == (config.jm_config & 0x1FCu));
  CHECK(plain.control.power_on() == PowerResult::Ok);
  CHECK(plain.gpu.registers().writes_to(reg::kStackPwron).empty());
  CHECK(plain.control.power_off() == PowerResult::Ok);
  CHECK(plain.gpu.registers().writes_to(reg::kStackPwroff).empty());
  CHECK(rig.gpu.violations().empty() && plain.gpu.violations().empty());
}

void test_clean() {
  {
    // No interrupt line: the raw status is polled and cleared.
    Rig rig;
    rig.gpu.registers().clear_log();
    CHECK(rig.control.clean_caches(false));
    CHECK(rig.gpu.registers().wrote_exactly({{reg::kGpuIrqClear, kGpuIrqCleanCachesCompleted},
                                             {reg::kGpuCommand, reg::kGpuCommandCleanCaches},
                                             {reg::kGpuIrqClear, kGpuIrqCleanCachesCompleted}}));
  }
  {
    // With the interrupt routine running on the completion: the bit is masked, so the routine finds nothing and leaves it to the waiter.
    Rig rig;
    (void)rig.control.soft_reset();
    rig.control.set_powered(true);
    rig.gpu.on_gpu_interrupt = [&] { CHECK(!rig.control.handle_interrupt()); };
    CHECK(rig.control.clean_caches(true));
    CHECK(rig.gpu.registers().peek(reg::kGpuIrqRawstat) == 0);
  }
  {
    Rig rig;
    rig.gpu.clean_completes = false;
    CHECK(!rig.control.clean_caches(true));
    CHECK(rig.elapsed() >= kCleanTimeoutUs && rig.elapsed() < kCleanTimeoutUs + 100);
  }
}

void test_cycle_counter() {
  Rig rig;
  rig.control.cycle_counter_get();
  rig.control.cycle_counter_get();
  CHECK(rig.gpu.cycle_counter_running() && rig.control.cycle_counter_users() == 2);
  CHECK(rig.gpu.registers().writes_to(reg::kGpuCommand) == std::vector<uint64_t>{reg::kGpuCommandCycleCountStart});
  rig.control.cycle_counter_put();
  CHECK(rig.gpu.cycle_counter_running());
  rig.control.cycle_counter_put();
  CHECK(!rig.gpu.cycle_counter_running());
  rig.control.cycle_counter_put();   // one too many: ignored
  CHECK(rig.control.cycle_counter_users() == 0 && rig.gpu.registers().writes_to(reg::kGpuCommand).size() == 2);
  // The HI/LO/HI read across a carry: LO wraps between the reads of HI, so the value is re-read.
  rig.gpu.counter_step = 0x80000000u;
  const uint64_t a = rig.control.cycle_count();
  const uint64_t b = rig.control.cycle_count();
  CHECK(b > a);
  CHECK((a >> 32) <= 2 && (b >> 32) <= 3);
  rig.gpu.counter_step = 1;
  const uint64_t t = rig.control.timestamp();
  CHECK(rig.control.timestamp() == t + 1);
}

void test_interrupts() {
  Rig rig;
  (void)rig.control.soft_reset();
  // Unpowered: not ours, nothing read.
  rig.gpu.registers().clear_log();
  CHECK(!rig.control.handle_interrupt());
  CHECK(rig.gpu.registers().read_count(reg::kGpuIrqStatus) == 0);
  rig.control.set_powered(true);
  CHECK(!rig.control.handle_interrupt());   // nothing pending: the shared line is someone else's
  // A fault: recorded, every interrupt masked, the bits cleared.
  rig.gpu.raise_gpu_fault(0x88, 0x1234'5678'9000ULL, true);
  CHECK(rig.control.handle_interrupt());
  GpuFault fault = rig.control.last_fault();
  CHECK(fault.valid && fault.multiple && fault.status == 0x88 && fault.address == 0x1234'5678'9000ULL && rig.control.fault_count() == 1);
  CHECK(rig.gpu.registers().peek(reg::kGpuIrqMask) == 0 && rig.gpu.registers().peek(reg::kGpuIrqRawstat) == 0);
  CHECK(!rig.control.handle_interrupt());   // masked now
  // A sample completion after the next reset.
  (void)rig.control.soft_reset();
  rig.gpu.sample_writes = false;   // (no counter session here: only the bit)
  rig.gpu.registers().write32(reg::kGpuCommand, reg::kGpuCommandPerfcntSample);
  CHECK(rig.control.handle_interrupt() && rig.control.perfcnt_samples_completed() == 1 && rig.control.fault_count() == 1);
  // Dead device: all-ones is not taken for a status.
  rig.gpu.registers().set_dead(true);
  CHECK(!rig.control.handle_interrupt());
  CHECK(MaliValhallJmGpuControl::interrupt_routine(&rig.control) == false);
}

void test_threads() {
  Rig rig;
  (void)rig.control.soft_reset();
  rig.control.set_powered(true);
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> failures{0};
  // An "interrupt line" thread runs the routine while four threads clean and take the cycle counter.
  std::thread line([&] {
    while (!stop.load()) (void)rig.control.handle_interrupt();
  });
  std::vector<std::thread> workers;
  for (int t = 0; t < 4; ++t) {
    workers.emplace_back([&] {
      for (int i = 0; i < 200; ++i) {
        rig.control.cycle_counter_get();
        if (!rig.control.clean_caches(i & 1)) failures.fetch_add(1);
        (void)rig.control.cycle_count();
        rig.control.cycle_counter_put();
      }
    });
  }
  for (std::thread& w : workers) w.join();
  stop.store(true);
  line.join();
  CHECK(failures.load() == 0);
  CHECK(rig.control.cycle_counter_users() == 0 && !rig.gpu.cycle_counter_running());
  CHECK(rig.gpu.cleans() == 800);
  // Starts and stops alternate.
  const std::vector<uint64_t> commands = rig.gpu.registers().writes_to(reg::kGpuCommand);
  int64_t depth = 0;
  for (uint64_t c : commands) {
    if (c == reg::kGpuCommandCycleCountStart) ++depth;
    if (c == reg::kGpuCommandCycleCountStop) --depth;
    CHECK(depth == 0 || depth == 1);
  }
}

}  // namespace

int main() {
  test_soft_reset();
  test_reset_completes_late();
  test_hard_reset_fallback();
  test_reset_timeout();
  test_features();
  test_configure_g57();
  test_configure_g68_ace_and_overrides();
  test_power_on_off();
  test_power_timeouts();
  test_manual_core_stacks();
  test_clean();
  test_cycle_counter();
  test_interrupts();
  test_threads();
  if (g_failed) {
    printf("MaliValhallJmGpuControlTest: %d check(s) FAILED\n", g_failed.load());
    return 1;
  }
  printf("MaliValhallJmGpuControlTest: all passed\n");
  return 0;
}
