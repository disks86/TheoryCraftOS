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

// The v14 PWR_CONTROL block (MaliValhallCsf/MaliCsfPwr) against tests/FakeMaliCsfGpu.hpp: soft reset (7.4), domain transitions with the RTU
// subdomain (7.5), delegation and retraction, L2 power on with the rollback of the SHADER delegation, the forced power-off (7.6), INSPECT, the
// interrupt bits and every timeout.
#include <stdint.h>
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "FakeMaliCsfGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfPwr.hpp"

using namespace hardware;
using namespace hardware::mali_csf;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kAllowL2 = 1, kAllowTiler = 2, kAllowShader = 1u << 8, kDelegatedTiler = 1u << 17, kDelegatedShader = 1u << 24;

FakeMaliCsfGpu::Config v14() {
  FakeMaliCsfGpu::Config c;
  c.gpu_id = 0xE8000000;
  c.shader_present = 0xFF;
  c.tiler_present = 1;
  c.l2_present = 1;
  return c;
}

void test_helpers() {
  CHECK(pwr_command(0x10, PwrDomain::Shader, 1) == 0x10810 && pwr_command(0x31, PwrDomain::L2) == 0x31 && pwr_command(0x21, PwrDomain::Tiler) == 0x121);
  CHECK(pwr_allow_bit(PwrDomain::Stack) == (1u << 15) && pwr_delegated_bit(PwrDomain::Shader) == (1u << 24) && pwr_domain_base(PwrDomain::Base) == 0xB80);
  CHECK(pwr_domain_base(PwrDomain::Neural) == 0xA40 && kPwrIrqEnabled == 0xC00000FFu);
}

void test_soft_reset() {
  FakeDriverTime time;
  FakeMaliCsfGpu gpu(v14(), &time);
  MaliCsfPwr pwr(gpu.registers(), time, false);
  gpu.registers().clear_log();
  CHECK(pwr.soft_reset() == Status::Ok);
  CHECK(gpu.registers().wrote_exactly({{0x804, 8}, {0x828, 0x31}, {0x804, 8}}));
  gpu.reset_never = true;
  const uint64_t before = time.total_delay_us();
  CHECK(pwr.soft_reset() == Status::Timeout && time.total_delay_us() - before >= kPwrResetTimeoutUs);
  // Interrupt thread hand-over.
  time.at(100, [&] { pwr.note_interrupt_bits(1u << 3); });
  CHECK(pwr.soft_reset() == Status::Ok);
  // Soft reset not allowed: nothing written.
  gpu.set_pwr_status(gpu.pwr_status() & ~(uint64_t{1} << 33));
  gpu.registers().clear_log();
  CHECK(pwr.soft_reset() == Status::NotAllowed && gpu.registers().write_count() == 0);
}

void test_l2_power_on_and_off() {
  FakeDriverTime time;
  FakeMaliCsfGpu gpu(v14(), &time);
  MaliCsfPwr pwr(gpu.registers(), time, true);   // RAY_TRAVERSAL: SHADER commands carry the RTU subdomain
  gpu.registers().clear_log();
  CHECK(pwr.l2_power_on() == Status::Ok);
  // POWER_UP L2 with CMDARG = L2_PRESENT, DELEGATE SHADER (no CMDARG), DELEGATE TILER.
  CHECK(gpu.registers().wrote_exactly({{0x830, 1}, {0x834, 0}, {0x828, 0x10}, {0x828, 0x820}, {0x828, 0x120}}));
  CHECK(gpu.read64(0x908) == 1);
  CHECK((gpu.pwr_status() & (kDelegatedShader | kDelegatedTiler)) == (kDelegatedShader | kDelegatedTiler));
  CHECK((gpu.pwr_status() & (kAllowShader | kAllowTiler)) == 0);
  // Again: the L2 is up and both are delegated already, so nothing is written.
  gpu.registers().clear_log();
  CHECK(pwr.l2_power_on() == Status::Ok && gpu.registers().writes_to(0x828).empty());

  // Power off with the firmware having left shader cores 0x0F and the tiler on: retract TILER, power it down, retract SHADER, power down with the
  // RTU subdomain, then the L2.
  gpu.set64(0x948, 1);
  gpu.set64(0xA08, 0x0F);
  gpu.registers().clear_log();
  CHECK(pwr.power_off() == Status::Ok);
  CHECK(gpu.registers().wrote_exactly({{0x828, 0x121}, {0x830, 1}, {0x834, 0}, {0x828, 0x111}, {0x828, 0x821}, {0x830, 0xF}, {0x834, 0}, {0x828, 0x10811},
                                       {0x830, 1}, {0x834, 0}, {0x828, 0x11}}));
  CHECK(gpu.read64(0x908) == 0 && gpu.read64(0x948) == 0 && gpu.read64(0xA08) == 0);
  CHECK((gpu.pwr_status() & (kAllowShader | kAllowTiler)) == (kAllowShader | kAllowTiler));
  // Nothing on: only the L2 power-down (which then has nothing to do either).
  gpu.registers().clear_log();
  CHECK(pwr.power_off() == Status::Ok && gpu.registers().writes_to(0x828).empty());
  // ALLOW_L2 clear: nothing is done.
  gpu.set_pwr_status(gpu.pwr_status() & ~kAllowL2);
  CHECK(pwr.l2_power_on() == Status::NotAllowed && pwr.power_off() == Status::NotAllowed && gpu.registers().writes_to(0x828).empty());
  CHECK(gpu.registers().violations().empty());
}

void test_failures() {
  // (one clock per case: a model's pending completions must not outlive it)
  {
    FakeDriverTime time;
    // TILER may not be delegated: SHADER is retracted again and the failure reported.
    FakeMaliCsfGpu gpu(v14(), &time);
    gpu.set_pwr_status(gpu.pwr_status() & ~kAllowTiler);
    MaliCsfPwr pwr(gpu.registers(), time, false);
    CHECK(pwr.l2_power_on() == Status::NotAllowed);
    CHECK(gpu.pwr_commands.size() == 3 && gpu.pwr_commands[1] == 0x820 && gpu.pwr_commands[2] == 0x821);
    CHECK((gpu.pwr_status() & kDelegatedShader) == 0 && (gpu.pwr_status() & kAllowShader) != 0);
  }
  {
    FakeDriverTime time;
    // The delegation never shows: timeout after 2 s, SHADER retraction attempted (that times out too).
    FakeMaliCsfGpu gpu(v14(), &time);
    gpu.delegation_delay_us = 10'000'000;
    MaliCsfPwr pwr(gpu.registers(), time, false);
    const uint64_t before = time.total_delay_us();
    CHECK(pwr.l2_power_on() == Status::Timeout && time.total_delay_us() - before >= kPwrDelegationTimeoutUs);
  }
  {
    FakeDriverTime time;
    // The L2 never comes up.
    FakeMaliCsfGpu gpu(v14(), &time);
    gpu.pwr_delay_us = 10'000'000;
    MaliCsfPwr pwr(gpu.registers(), time, false);
    CHECK(pwr.l2_power_on() == Status::Timeout);
    // PWRTRANS busy for ever: the transition does not start.
    gpu.set64(0x910, 1);
    gpu.registers().clear_log();
    CHECK(pwr.power_up(PwrDomain::L2, 1) == Status::Timeout && gpu.registers().writes_to(0x828).empty());
  }
  {
    FakeDriverTime time;
    // RETRACT_PENDING stuck: the force-off of TILER fails and the L2 stays on.
    FakeMaliCsfGpu gpu(v14(), &time);
    MaliCsfPwr pwr(gpu.registers(), time, false);
    CHECK(pwr.l2_power_on() == Status::Ok);
    gpu.set64(0x948, 1);
    gpu.set_pwr_status(gpu.pwr_status() | (uint64_t{1} << 43));
    gpu.registers().clear_log();
    const uint64_t before = time.total_delay_us();
    CHECK(pwr.power_off() == Status::Timeout && time.total_delay_us() - before >= kPwrRetractPendingTimeoutUs);
    CHECK(gpu.registers().writes_to(0x828).empty() && gpu.read64(0x908) == 1);
  }
  {
    // A POWER_UP the block refuses (not allowed): READY never matches; the COMMAND_NOT_ALLOWED bit is reported, at 30 or at 6.
    for (uint32_t bit : {30u, 6u}) {
      FakeDriverTime time;
      FakeMaliCsfGpu gpu(v14(), &time);
      gpu.not_allowed_bit = bit;
      gpu.set_pwr_status(gpu.pwr_status() | kDelegatedShader);
      MaliCsfPwr pwr(gpu.registers(), time, false);
      pwr.enable_interrupts();
      CHECK(gpu.registers().peek(0x808) == kPwrIrqEnabled);
      CHECK(pwr.power_up(PwrDomain::Shader, 0xF) == Status::Timeout);
      CHECK(pwr.take_command_errors() == (1u << bit) && pwr.take_command_errors() == 0);
      pwr.mask_interrupts();
      CHECK(gpu.registers().peek(0x808) == 0);
    }
  }
  {
    FakeDriverTime time;
    // Invalid requests.
    FakeMaliCsfGpu gpu(v14(), &time);
    MaliCsfPwr pwr(gpu.registers(), time, false);
    CHECK(pwr.delegate(PwrDomain::L2) == Status::InvalidArgument && pwr.retract(PwrDomain::L2) == Status::InvalidArgument);
    uint32_t result = 0;
    CHECK(pwr.inspect(PwrDomain::Shader, 64, &result) == Status::InvalidArgument);
  }
}

void test_transition_rules_and_inspect() {
  FakeDriverTime time;
  FakeMaliCsfGpu gpu(v14(), &time);
  MaliCsfPwr pwr(gpu.registers(), time, false);
  // Already in the target state: nothing written. Mask 0: no CMDARG write.
  gpu.set64(0xA08, 0x3);
  gpu.registers().clear_log();
  CHECK(pwr.power_up(PwrDomain::Shader, 0x3) == Status::Ok && gpu.registers().write_count() == 0);
  CHECK(pwr.power_down(PwrDomain::Shader, 0x0) == Status::Ok && gpu.registers().write_count() == 0);
  CHECK(pwr.power_up(PwrDomain::Shader, 0xC) == Status::Ok);
  CHECK(gpu.registers().wrote_exactly({{0x830, 0xC}, {0x834, 0}, {0x828, 0x810}}) && gpu.read64(0xA08) == 0xF);
  // INSPECT: CMDARG = 1 << endpoint, the command, wait for INSPECT_PENDING to clear, the result from CMDARG.
  gpu.registers().clear_log();
  uint32_t result = 0;
  CHECK(pwr.inspect(PwrDomain::Shader, 3, &result) == Status::Ok && result == 0x5A5A);
  CHECK(gpu.registers().wrote_exactly({{0x830, 8}, {0x834, 0}, {0x828, 0x8F0}}));
  gpu.pwr_delay_us = 10'000'000;
  CHECK(pwr.inspect(PwrDomain::Shader, 3, &result) == Status::Timeout);
  CHECK(gpu.registers().violations().empty());
}

}  // namespace

int main() {
  test_helpers();
  test_soft_reset();
  test_l2_power_on_and_off();
  test_failures();
  test_transition_rules_and_inspect();
  if (g_failed) {
    printf("MaliCsfPwrTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliCsfPwrTest: all passed\n");
  return 0;
}
