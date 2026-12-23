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

// Host test: the Midgard GPU control block against FakeMaliMidgardGpu (docs/Hardware/Arm/MaliMidgard.md sections 6, 7, 15.1, 15.2 and 15.4):
// the reset with its fallback and timeouts, the order of the feature reads, the quirk writes per part and revision, power-up and power-down
// with their timeouts, the interrupt masks, the counted cycle counter and the torn-read-safe 64-bit reads, and a device that fell off the bus.
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeMaliMidgardGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRegisters.hpp"

using namespace hardware::mali_midgard;
using drivertest::FakeDriverTime;
using drivertest::FakeMaliMidgardGpu;

static int g_failed = 0;
#define CHECK(condition)                                              \
  do {                                                                \
    if (!(condition)) {                                               \
      printf("FAILED line %d: %s\n", __LINE__, #condition);           \
      ++g_failed;                                                     \
    }                                                                 \
  } while (0)

static bool no_violations(const FakeMaliMidgardGpu& gpu) {
  const std::vector<std::string> v = gpu.violations();
  for (const std::string& s : v) printf("  violation: %s\n", s.c_str());
  return v.empty();
}

static std::vector<uint64_t> values_of(const FakeMaliMidgardGpu& gpu, uint32_t offset) { return gpu.regs.writes_to(offset); }

static void test_initialize_t860() {
  FakeDriverTime time;
  FakeMaliMidgardGpu gpu(time);
  MaliMidgardControl control(gpu.regs, time);
  CHECK(control.initialize({}) == ControlStatus::kOk);
  CHECK(control.initialized() && control.powered());
  CHECK(control.last_reset() == ResetKind::kSoft);
  CHECK(gpu.soft_reset_requests() == 1 && gpu.hard_reset_requests() == 0);
  CHECK(control.identity().product_id() == 0x0860 && control.identity().v5());
  CHECK(control.core_mask() == 0xF && control.l2_mask() == 0x1);
  CHECK(control.features().core_count == 4 && control.features().pa_bits == 40);
  // Reset order: mask, clear RESET_COMPLETED, soft reset; after it clear all, mask running.
  CHECK(gpu.regs.wrote_in_order({{reg::kGpuIrqMask, 0}, {reg::kGpuIrqClear, 0x100}, {reg::kGpuCommand, 1}, {reg::kGpuIrqClear, 0x00030781},
                                 {reg::kGpuIrqMask, 0x00030081}}));
  // Power-up order and values: L2, shaders, tiler; then MMU and job interrupts.
  CHECK(gpu.regs.wrote_in_order({{reg::kL2PwronLo, 0x1}, {reg::kShaderPwronLo, 0xF}, {reg::kTilerPwronLo, 0x1}, {reg::kMmuIrqClear, 0xFFFFFFFF},
                                 {reg::kMmuIrqMask, 0xFFFFFFFF}, {reg::kJobIrqClear, 0x00070007}, {reg::kJobIrqMask, 0x00070007}}));
  // Quirks: T860 r2p0 gets JM_CONFIG; SHADER_CONFIG bit 16 (no GPUCORE_1619 on T860), TILER_CONFIG rewritten.
  CHECK(values_of(gpu, reg::kJmConfig) == std::vector<uint64_t>{0x1F8});
  CHECK(values_of(gpu, reg::kTilerConfig).size() == 1);
  const std::vector<uint64_t> shader = values_of(gpu, reg::kShaderConfig);
  CHECK(shader.size() == 1 && (shader[0] & (1u << 16)) != 0 && (shader[0] & (1u << 18)) == 0);
  CHECK(values_of(gpu, reg::kPwrKey).empty());
  // Feature reads in the order of section 7 step 4.
  std::vector<uint64_t> reads;
  for (const auto& a : gpu.regs.accesses())
    if (!a.write && a.offset < 0x130 && a.offset != reg::kGpuIrqRawstat) reads.push_back(a.offset);
  const std::vector<uint64_t> expected = {reg::kL2Features, reg::kSuspendSize, reg::kTilerFeatures, reg::kMemFeatures, reg::kMmuFeatures,
                                          reg::kThreadFeatures, reg::kThreadMaxThreads, reg::kThreadMaxWorkgroupSize, reg::kThreadMaxBarrierSize,
                                          reg::kTextureFeatures0, reg::kTextureFeatures1, reg::kTextureFeatures2, reg::kTextureFeatures3,
                                          reg::kAsPresent, reg::kJsPresent, reg::kJs0Features, reg::kJs0Features + 4, reg::kJs0Features + 8,
                                          reg::kShaderPresentLo, reg::kShaderPresentLo + 4, reg::kTilerPresentLo, reg::kTilerPresentLo + 4,
                                          reg::kL2PresentLo, reg::kL2PresentLo + 4, reg::kGpuId};
  CHECK(reads == expected);
  CHECK(no_violations(gpu));

  // Shutdown: interrupts masked job, MMU, GPU; then power-down shader, tiler, L2 with the full PRESENT maps.
  gpu.regs.clear_log();
  const PowerDownResult down = control.shutdown();
  CHECK(down.ok());
  CHECK(!control.powered());
  CHECK(gpu.regs.wrote_exactly({{reg::kJobIrqMask, 0}, {reg::kMmuIrqMask, 0}, {reg::kGpuIrqMask, 0}, {reg::kShaderPwroffLo, 0xF}, {reg::kTilerPwroffLo, 1},
                                {reg::kL2PwroffLo, 1}}));
  CHECK(gpu.regs.peek(reg::kShaderReadyLo) == 0 && gpu.regs.peek(reg::kL2ReadyLo) == 0);

  // Reinitialize (resume): reset, quirks, power, interrupts again, no feature reads.
  gpu.regs.clear_log();
  CHECK(control.reinitialize(false) == ControlStatus::kOk);
  CHECK(gpu.regs.read_count(reg::kL2Features) == 0);
  CHECK(values_of(gpu, reg::kJobIrqMask).empty());
  CHECK(values_of(gpu, reg::kJobIrqClear) == std::vector<uint64_t>{0x00070007});
  CHECK(gpu.regs.peek(reg::kShaderReadyLo) == 0xF);
  CHECK(no_violations(gpu));
}

static void test_hard_reset_fallback() {
  FakeDriverTime time;
  FakeMaliMidgardGpu gpu(time);
  gpu.soft_reset_works = false;
  MaliMidgardControl control(gpu.regs, time);
  const uint64_t before = time.now_us();
  CHECK(control.initialize({}) == ControlStatus::kOk);
  CHECK(control.last_reset() == ResetKind::kHard);
  CHECK(gpu.hard_reset_requests() == 1);
  CHECK(time.now_us() - before >= MaliMidgardControl::kSoftResetLimitUs);
  CHECK(gpu.regs.wrote_in_order({{reg::kGpuCommand, 1}, {reg::kGpuCommand, 2}}));
  CHECK(no_violations(gpu));
}

static void test_reset_timeout() {
  FakeDriverTime time;
  FakeMaliMidgardGpu gpu(time);
  gpu.soft_reset_works = false;
  gpu.hard_reset_works = false;
  MaliMidgardControl control(gpu.regs, time);
  const uint64_t before = time.now_us();
  CHECK(control.initialize({}) == ControlStatus::kResetTimeout);
  CHECK(control.status() == ControlStatus::kResetTimeout && !control.initialized() && !control.powered());
  const uint64_t spent = time.now_us() - before;
  // About 10 ms soft + 10 ms hard (+ the power-down of the cleanup, at most 3 x 2 ms).
  CHECK(spent >= 20'000 && spent < 30'000);
  // Nothing left unmasked.
  CHECK(gpu.regs.peek(reg::kGpuIrqMask) == 0 && gpu.regs.peek(reg::kJobIrqMask) == 0 && gpu.regs.peek(reg::kMmuIrqMask) == 0);
  CHECK(control.reinitialize() == ControlStatus::kNotInitialized);
}

static void test_slow_reset() {
  FakeDriverTime time;
  FakeMaliMidgardGpu gpu(time);
  gpu.reset_delay_us = 5'000;   // inside the 10 ms of the soft reset
  MaliMidgardControl control(gpu.regs, time);
  CHECK(control.initialize({}) == ControlStatus::kOk);
  CHECK(control.last_reset() == ResetKind::kSoft && gpu.hard_reset_requests() == 0);
  CHECK(no_violations(gpu));
}

static void test_not_midgard() {
  FakeDriverTime time;
  FakeMaliMidgardGpu::Config config;
  config.gpu_id = 0x60000000;   // Bifrost G71
  FakeMaliMidgardGpu gpu(time, nullptr, nullptr, config);
  MaliMidgardControl control(gpu.regs, time);
  CHECK(control.initialize({}) == ControlStatus::kNotMidgard);
  CHECK(values_of(gpu, reg::kL2PwronLo).empty());
  CHECK(gpu.regs.peek(reg::kGpuIrqMask) == 0);
}

static void test_no_cores() {
  for (int which = 0; which < 3; ++which) {
    FakeDriverTime time;
    FakeMaliMidgardGpu::Config config;
    if (which == 0) config.shader_present = 0;
    if (which == 1) config.tiler_present = 0;
    if (which == 2) config.l2_present = 0;
    FakeMaliMidgardGpu gpu(time, nullptr, nullptr, config);
    MaliMidgardControl control(gpu.regs, time);
    CHECK(control.initialize({}) == ControlStatus::kNoCores);
    CHECK(values_of(gpu, reg::kL2PwronLo).empty());
  }
}

static void test_power_timeouts() {
  struct Case {
    int which;
    ControlStatus expected;
    uint64_t limit;
  };
  const Case cases[] = {{0, ControlStatus::kL2Timeout, 20'000}, {1, ControlStatus::kShaderTimeout, 20'000}, {2, ControlStatus::kTilerTimeout, 1'000}};
  for (const Case& c : cases) {
    FakeDriverTime time;
    FakeMaliMidgardGpu gpu(time);
    gpu.l2_never_ready = c.which == 0;
    gpu.shaders_never_ready = c.which == 1;
    gpu.tiler_never_ready = c.which == 2;
    MaliMidgardControl control(gpu.regs, time);
    const uint64_t before = time.now_us();
    CHECK(control.initialize({}) == c.expected);
    CHECK(time.now_us() - before >= c.limit);
    CHECK(!control.powered() && !control.initialized());
    // The failure cleanup powered everything down and masked everything.
    CHECK(gpu.regs.peek(reg::kShaderReadyLo) == 0 && gpu.regs.peek(reg::kL2ReadyLo) == 0 && gpu.regs.peek(reg::kTilerReadyLo) == 0);
    CHECK(gpu.regs.peek(reg::kJobIrqMask) == 0 && gpu.regs.peek(reg::kGpuIrqMask) == 0);
    CHECK(control_status_name(c.expected) != nullptr);
  }
}

static void test_slow_power_up() {
  FakeDriverTime time;
  FakeMaliMidgardGpu gpu(time);
  gpu.power_delay_us = 500;
  MaliMidgardControl control(gpu.regs, time);
  CHECK(control.initialize({}) == ControlStatus::kOk);
  CHECK(no_violations(gpu));   // (the model reports shader power-on before the L2 is ready)
}

static void test_power_down_timeouts() {
  FakeDriverTime time;
  FakeMaliMidgardGpu gpu(time);
  MaliMidgardControl control(gpu.regs, time);
  CHECK(control.initialize({}) == ControlStatus::kOk);
  gpu.shader_pwrtrans_stuck = true;
  gpu.l2_pwrtrans_stuck = true;
  const uint64_t before = time.now_us();
  const PowerDownResult down = control.power_down();
  CHECK(down.shader_timeout && !down.tiler_timeout && down.l2_timeout && !down.ok());
  // Each stuck block took its 2 ms; the sequence went on to the end.
  CHECK(time.now_us() - before >= 4'000 && time.now_us() - before < 5'000);
  CHECK(values_of(gpu, reg::kL2PwroffLo).size() == 1);
}

static void test_v4_waits_for_power_transitions() {
  FakeDriverTime time;
  FakeMaliMidgardGpu::Config config;
  config.gpu_id = 0x06200000;   // T620 r0p0: no power-on during power-off
  config.pwron_during_pwroff = false;
  FakeMaliMidgardGpu gpu(time, nullptr, nullptr, config);
  MaliMidgardControl control(gpu.regs, time);
  CHECK(control.initialize({}) == ControlStatus::kOk);
  CHECK(control.identity().v4());
  (void)control.shutdown();
  // A power-off that never finishes: power-up must not start.
  gpu.tiler_pwrtrans_stuck = true;
  (void)control.power_down();
  gpu.regs.clear_log();
  CHECK(control.power_up() == ControlStatus::kPowerTransitionTimeout);
  CHECK(values_of(gpu, reg::kL2PwronLo).empty());
  CHECK(no_violations(gpu));
  // Once it settles, power-up goes ahead.
  gpu.tiler_pwrtrans_stuck = false;
  gpu.regs.poke(reg::kTilerPwrtransLo, 0);
  CHECK(control.power_up() == ControlStatus::kOk);
  CHECK(no_violations(gpu));
}

static void test_quirks_per_part() {
  struct Case {
    uint32_t gpu_id;
    bool meson;
    bool shader_written;
    uint32_t shader_bits_set, shader_bits_clear;
    bool jm_config;
    bool tiler_bit0;
  };
  const Case cases[] = {
      // T600 legacy id: bit 18 (no GPUCORE_1619, product < 0x750).
      {0x69560000, false, true, 1u << 18, 0, false, false},
      // T760 r0p0: product in 0x750..0x880, no GPUCORE_1619 → bit 16; T76X_3953 present on early T760 → TILER_CONFIG bit 0 (checked below).
      {0x07500000, false, true, 1u << 16, 1u << 18, false, false},
      // T860 r0p2: below r2p0, no JM_CONFIG.
      {0x08600020, false, true, 1u << 16, 0, false, false},
      // T880 r2p0 with the Meson GXM integration.
      {0x08802000, true, true, 1u << 16, 0, true, false},
  };
  for (const Case& c : cases) {
    FakeDriverTime time;
    FakeMaliMidgardGpu::Config config;
    config.gpu_id = c.gpu_id;
    FakeMaliMidgardGpu gpu(time, nullptr, nullptr, config);
    MaliMidgardControl control(gpu.regs, time);
    MaliMidgardControl::Config cfg;
    cfg.meson_gxm = c.meson;
    CHECK(control.initialize(cfg) == ControlStatus::kOk);
    const uint32_t expected = MaliMidgardControl::shader_config_for(control.identity());
    const std::vector<uint64_t> shader = values_of(gpu, reg::kShaderConfig);
    CHECK(shader.size() == (expected != 0 ? 1u : 0u));
    if (!shader.empty()) {
      CHECK(shader[0] == expected);
      CHECK((shader[0] & c.shader_bits_set) == c.shader_bits_set && (shader[0] & c.shader_bits_clear) == 0);
    }
    CHECK(values_of(gpu, reg::kJmConfig).size() == (c.jm_config ? 1u : 0u));
    const std::vector<uint64_t> tiler = values_of(gpu, reg::kTilerConfig);
    CHECK(tiler.size() == 1);
    if (!tiler.empty()) CHECK(((tiler[0] & 1) != 0) == control.identity().has(Issue::kT76x3953));
    if (c.meson) {
      CHECK(gpu.regs.wrote_in_order({{reg::kPwrKey, 0x2968A819}, {reg::kPwrOverride1, 0x00200FFF}}));
      // Before power-up.
      CHECK(gpu.regs.wrote_in_order({{reg::kPwrOverride1, 0x00200FFF}, {reg::kL2PwronLo, 1}}));
    } else {
      CHECK(values_of(gpu, reg::kPwrKey).empty());
    }
    CHECK(no_violations(gpu));
  }
  // Every revision of Arm's table: SHADER_CONFIG has exactly the bits the issues ask for.
  for (const tables::RevisionInfo& r : tables::kRevisions) {
    Identity id;
    CHECK(identify(r.gpu_id, &id));
    const uint32_t v = MaliMidgardControl::shader_config_for(id);
    if (id.has(Issue::kI10327)) CHECK((v & (1u << 6)) != 0);
    if (id.has(Issue::kI10797)) CHECK((v & (1u << 25)) != 0);
    if (id.has(Issue::kI8443) || id.has(Issue::kI11035)) CHECK((v & (1u << 16)) != 0);
    if (!id.has(Issue::kGpucore1619) && id.product_id() < 0x750) CHECK((v & (1u << 18)) != 0);
    if (id.has(Issue::kGpucore1619)) CHECK((v & (1u << 18)) == 0);
  }
}

static void test_core_groups_power() {
  FakeDriverTime time;
  FakeMaliMidgardGpu::Config config;
  config.shader_present = 0xF0F;
  config.l2_present = 0x101;
  FakeMaliMidgardGpu gpu(time, nullptr, nullptr, config);
  MaliMidgardControl control(gpu.regs, time);
  CHECK(control.initialize({}) == ControlStatus::kOk);
  CHECK(control.core_mask() == 0x00F && control.l2_mask() == 0x1);
  CHECK(values_of(gpu, reg::kL2PwronLo) == std::vector<uint64_t>{0x1});
  CHECK(values_of(gpu, reg::kShaderPwronLo) == std::vector<uint64_t>{0x00F});
  gpu.regs.clear_log();
  (void)control.power_down();
  // Power-down takes the full PRESENT maps.
  CHECK(values_of(gpu, reg::kShaderPwroffLo) == std::vector<uint64_t>{0xF0F});
  CHECK(values_of(gpu, reg::kL2PwroffLo) == std::vector<uint64_t>{0x101});
}

static void test_cycle_counter() {
  FakeDriverTime time;
  FakeMaliMidgardGpu gpu(time);
  MaliMidgardControl control(gpu.regs, time);
  CHECK(control.initialize({}) == ControlStatus::kOk);
  control.cycle_counter_get();
  control.cycle_counter_get();
  CHECK(gpu.cycle_counter_running() && control.cycle_counter_users() == 2);
  control.cycle_counter_put();
  CHECK(gpu.cycle_counter_running());
  // A reset stops the counter; reinitialize starts it again for its users.
  CHECK(control.reinitialize() == ControlStatus::kOk);
  CHECK(gpu.cycle_counter_running());
  control.cycle_counter_put();
  CHECK(!gpu.cycle_counter_running() && control.cycle_counter_users() == 0);
  control.cycle_counter_put();   // unbalanced: ignored, no STOP while stopped
  CHECK(no_violations(gpu));
  CHECK(values_of(gpu, reg::kGpuCommand).size() >= 3);

  gpu.set_cycle_count(0x0000000500000007ull);
  CHECK(control.read_cycle_count() == 0x0000000500000007ull);
  gpu.set_timestamp(0x123456789ull);
  CHECK(control.read_timestamp() == 0x123456789ull);
  // A carry between the reads: HI 4, LO 0xFFFFFFFF, HI 5 → read again: LO 0, HI 5.
  std::vector<uint64_t> hi = {4, 5, 5}, lo = {0xFFFFFFFF, 0x00000002};
  size_t hi_at = 0, lo_at = 0;
  gpu.regs.define(reg::kCycleCountHi).on_read([&](uint64_t) { return hi[hi_at < hi.size() ? hi_at++ : hi.size() - 1]; });
  gpu.regs.define(reg::kCycleCountLo).on_read([&](uint64_t) { return lo[lo_at < lo.size() ? lo_at++ : lo.size() - 1]; });
  CHECK(control.read_cycle_count() == 0x0000000500000002ull);
}

static void test_dead_device() {
  FakeDriverTime time;
  FakeMaliMidgardGpu gpu(time);
  gpu.regs.set_dead(true);
  MaliMidgardControl control(gpu.regs, time);
  // All-ones reads: RESET_COMPLETED appears set, GPU_ID 0xFFFFFFFF is not Midgard.
  CHECK(control.initialize({}) == ControlStatus::kNotMidgard);
  CHECK(!control.initialized());
}

static void test_bus_range() {
  FakeDriverTime time;
  FakeMaliMidgardGpu gpu(time);
  MaliMidgardControl control(gpu.regs, time);
  CHECK(!control.bus_range_ok(0, 4096));   // before initialize: no PA width known
  CHECK(control.initialize({}) == ControlStatus::kOk);
  CHECK(control.bus_range_ok(0, 4096));
  CHECK(control.bus_range_ok((1ull << 40) - 4096, 4096));
  CHECK(!control.bus_range_ok((1ull << 40) - 4096, 8192));
  CHECK(!control.bus_range_ok(1ull << 40, 1));
  CHECK(!control.bus_range_ok(0, 0));
  CHECK(!control.bus_range_ok(~0ull, 2));
}

// A "gpu" line that is wired: the routine sees STATUS (RAWSTAT AND MASK), takes RESET_COMPLETED and masks the line, as the device's does.
class WiredLine final : public IGpuInterruptWitness {
 public:
  explicit WiredLine(FakeMaliMidgardGpu& gpu, bool wired = true) : gpu_(gpu), wired_(wired) {}
  bool fired() override {
    if (!wired_) return false;
    const uint32_t status = gpu_.regs.read32(hardware::mali_midgard::reg::kGpuIrqStatus);
    if ((status & hardware::mali_midgard::reg::kGpuIrqResetCompleted) == 0) return false;
    gpu_.regs.write32(hardware::mali_midgard::reg::kGpuIrqMask, 0);
    return true;
  }

 private:
  FakeMaliMidgardGpu& gpu_;
  bool wired_;
};

static void test_interrupt_wiring() {
  namespace r = hardware::mali_midgard::reg;
  {
    FakeDriverTime time;
    FakeMaliMidgardGpu gpu(time);
    gpu.reset_delay_us = 300;
    MaliMidgardControl control(gpu.regs, time);
    WiredLine line(gpu);
    CHECK(control.check_interrupt_wiring(line) == WiringStatus::kWired);
    CHECK(control.last_reset() == ResetKind::kSoft && gpu.hard_reset_requests() == 0);
    CHECK(gpu.regs.wrote_in_order({{r::kGpuIrqMask, 0}, {r::kGpuIrqClear, r::kGpuIrqResetCompleted}, {r::kGpuIrqMask, r::kGpuIrqResetCompleted},
                                   {r::kGpuCommand, r::kGpuCommandSoftReset}, {r::kGpuIrqMask, 0}, {r::kGpuIrqClear, r::kGpuIrqAll}}));
    CHECK(gpu.regs.peek(r::kGpuIrqMask) == 0);
    CHECK(control.initialize({}) == ControlStatus::kOk);   // the normal bring-up follows
  }
  {
    // RAWSTAT bit 8 set, no interrupt: the line is not reaching the CPU (after the full 500 ms).
    FakeDriverTime time;
    FakeMaliMidgardGpu gpu(time);
    MaliMidgardControl control(gpu.regs, time);
    WiredLine broken(gpu, false);
    const uint64_t start = time.now_us();
    CHECK(control.check_interrupt_wiring(broken) == WiringStatus::kNotReachingCpu);
    CHECK(time.now_us() - start >= MaliMidgardControl::kWiringLimitUs && gpu.hard_reset_requests() == 0);
    CHECK(strcmp(wiring_status_name(WiringStatus::kNotReachingCpu), "unknown") != 0);
  }
  {
    // The soft reset never completes: hard reset, whose interrupt arrives.
    FakeDriverTime time;
    FakeMaliMidgardGpu gpu(time);
    gpu.soft_reset_works = false;
    MaliMidgardControl control(gpu.regs, time);
    WiredLine line(gpu);
    CHECK(control.check_interrupt_wiring(line) == WiringStatus::kWired);
    CHECK(control.last_reset() == ResetKind::kHard && gpu.hard_reset_requests() == 1);
  }
  {
    FakeDriverTime time;
    FakeMaliMidgardGpu gpu(time);
    gpu.soft_reset_works = gpu.hard_reset_works = false;
    MaliMidgardControl control(gpu.regs, time);
    WiredLine line(gpu);
    CHECK(control.check_interrupt_wiring(line) == WiringStatus::kResetTimeout);
    CHECK(control.last_reset() == ResetKind::kNone && time.now_us() >= 2 * MaliMidgardControl::kWiringLimitUs);
    CHECK(gpu.regs.peek(r::kGpuIrqMask) == 0);
  }
}

int main() {
  test_interrupt_wiring();
  test_initialize_t860();
  test_hard_reset_fallback();
  test_reset_timeout();
  test_slow_reset();
  test_not_midgard();
  test_no_cores();
  test_power_timeouts();
  test_slow_power_up();
  test_power_down_timeouts();
  test_v4_waits_for_power_transitions();
  test_quirks_per_part();
  test_core_groups_power();
  test_cycle_counter();
  test_dead_device();
  test_bus_range();
  if (g_failed) {
    printf("MaliMidgardControlTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliMidgardControlTest: all passed\n");
  return 0;
}
