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

// Host test of the thermal block and the MP1 interrupt (AmdFwThermal) against docs/Hardware/AMD/FirmwarePspSmu.md sections 5.5, 14 and
// 15.4 to 15.5, on tests/FakeAmdFwGpu.hpp: THM layouts per version, interrupt thresholds, fan PWM/RPM, temperature and voltage decoding,
// the MP1 software interrupt per MP1 version, context dispatch, the software CTF check.
#include <stdio.h>
#include "FakeAmdFwGpu.hpp"
#include "FakeAmdFwSmc.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwThermal.hpp"

using namespace hardware::amd_fw;
using amd_fw_test::FakeAmdFwGpu;
using drivertest::FakeDriverTime;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kThmBase = 0x16600;

void test_layouts() {
  CHECK(thm_layout(ip(9, 0, 0)) == &thm::kThm9_0);
  CHECK(thm_layout(ip(11, 0, 2)) == &thm::kThm11_0_2);
  CHECK(thm_layout(ip(13, 0, 2))->cg_fdo_ctrl0 == 0x8B);
  CHECK(thm_layout(ip(14, 0, 2))->thm_baco_cntl == 0x2D);
  const thm::ThmLayout* raven = thm_layout(ip(10, 0, 0));
  CHECK(raven && raven->cg_mult_thermal_status == 0x5A && raven->cg_fdo_ctrl0 == thm::kNone && raven->thm_thermal_int_ctrl == 0x0B);
  const thm::ThmLayout* t15 = thm_layout(ip(15, 0, 0));
  CHECK(t15 && t15->cg_mult_thermal_status == 0x08 && t15->thm_thermal_int_ctrl == thm::kNone);
  CHECK(thm_layout(ip(12, 0, 0)) == nullptr);
}

void test_interrupts() {
  FakeAmdFwGpu gpu;
  gpu.set_segment(Ip::Thm, 0, kThmBase);
  AmdFwThermal thermal(gpu, thm::kThm13_0_2);
  const uint64_t ctrl = gpu.at(Ip::Thm, 0, 0x0B), ena = gpu.at(Ip::Thm, 0, 0x0A);
  gpu.mmio.poke(ctrl, 0x0F000000 | 0x00400000);   // all masks set, and a TEMP_THRESHOLD value kept
  CHECK(thermal.enable_interrupts(-273, 118) == ThermalStatus::Ok);
  // MAX_IH_CREDIT 5, IH_HW_ENA 1, INTH/INTL/TRIGGER masks 0, PROCHOT mask kept, INTH 118, INTL 0.
  CHECK_EQ(gpu.mmio.peek(ctrl), (5u << 29) | (1u << 28) | (1u << 27) | 0x00400000 | 118);
  CHECK_EQ(gpu.mmio.peek(ena), 0x38);
  CHECK(thermal.enable_interrupts(10, 400) == ThermalStatus::Ok);
  CHECK_EQ(gpu.mmio.peek(ctrl) & 0xFFFF, (10u << 8) | 255);
  CHECK(thermal.set_high_threshold(118 + 20) == ThermalStatus::Ok && (gpu.mmio.peek(ctrl) & 0xFF) == 138);
  CHECK(thermal.set_high_threshold(1000) == ThermalStatus::Ok && (gpu.mmio.peek(ctrl) & 0xFF) == 255);
  CHECK(thermal.disable_interrupts() == ThermalStatus::Ok);
  CHECK((gpu.mmio.peek(ctrl) & 0x03000000) == 0x03000000 && gpu.mmio.peek(ena) == 0);
  // THM 15.0.0 has no interrupt registers; a missing THM segment is reported.
  AmdFwThermal t15(gpu, *thm_layout(ip(15, 0, 0)));
  CHECK(t15.enable_interrupts(0, 100) == ThermalStatus::NotSupported);
  FakeAmdFwGpu bare;
  AmdFwThermal nothing(bare, thm::kThm9_0);
  CHECK(nothing.enable_interrupts(0, 100) == ThermalStatus::NoRegister);
  CHECK(gpu.mmio.violations().empty());
}

void test_fan() {
  FakeAmdFwGpu gpu;
  gpu.set_segment(Ip::Thm, 0, kThmBase);
  AmdFwThermal thermal(gpu, thm::kThm11_0_2);
  const uint64_t c0 = gpu.at(Ip::Thm, 0, 0x67), c1 = gpu.at(Ip::Thm, 0, 0x68), c2 = gpu.at(Ip::Thm, 0, 0x69);
  const uint64_t tach = gpu.at(Ip::Thm, 0, 0x6A), tach_status = gpu.at(Ip::Thm, 0, 0x6B), status = gpu.at(Ip::Thm, 0, 0x6C);
  CHECK(thermal.set_pwm(128) == ThermalStatus::NoDuty100);
  gpu.mmio.poke(c1, 0xAB0000C8);   // FMAX_DUTY100 = 200, upper byte undefined
  gpu.mmio.poke(c0, 0x12345600);
  gpu.mmio.poke(c2, 0xFFFFFFFF);
  CHECK(thermal.set_pwm(128) == ThermalStatus::Ok);
  CHECK_EQ(gpu.mmio.peek(c0), 0x12345600 | (128 * 200 / 255));
  CHECK_EQ(gpu.mmio.peek(c2), (0xFFFFFFFFu & ~0xFFu & ~0x3800u) | (1u << 11));
  CHECK(gpu.mmio.writes_to(c1).empty());   // CG_FDO_CTRL1 is only read
  CHECK(thermal.set_pwm(256) == ThermalStatus::BadArgument);
  CHECK(thermal.set_rpm(1500) == ThermalStatus::Ok);
  uint32_t period = 0;
  CHECK(fan_target_period(1500, &period) && period == 125000);
  CHECK_EQ(gpu.mmio.peek(tach), 125000u << 3);
  CHECK(((gpu.mmio.peek(c2) >> 11) & 7) == 5);
  CHECK(thermal.set_rpm(0) == ThermalStatus::BadArgument);
  CHECK(!fan_target_period(536870913, &period) && fan_target_period(536870912, &period) && period == 0);
  gpu.mmio.poke(status, 100u << 9);
  uint32_t pwm = 0, rpm = 0;
  CHECK(thermal.read_pwm(&pwm) == ThermalStatus::Ok && pwm == 100 * 255 / 200);
  gpu.mmio.poke(tach_status, 1000000);
  CHECK(thermal.read_rpm(&rpm) == ThermalStatus::Ok && rpm == 1500);
  gpu.mmio.poke(tach_status, 0);
  CHECK(thermal.read_rpm(&rpm) == ThermalStatus::Ok && rpm == 0);
  // Raven has no fan registers.
  AmdFwThermal raven(gpu, *thm_layout(ip(10, 0, 0)));
  CHECK(raven.set_pwm(1) == ThermalStatus::NotSupported && raven.read_rpm(&rpm) == ThermalStatus::NotSupported);
}

void test_temperatures() {
  FakeAmdFwGpu gpu;
  gpu.set_segment(Ip::Thm, 0, kThmBase);
  AmdFwThermal thermal(gpu, thm::kThm9_0);
  gpu.mmio.poke(gpu.at(Ip::Thm, 0, 0x5A), (63u << 9) | 0x1FF);
  uint32_t c = 0;
  CHECK(thermal.ctf_temperature(&c) == ThermalStatus::Ok && c == 63);
  CHECK(vddgfx_millivolts(0x00200000) == (6200 - 25 * 0x20) / 4);
  CHECK(vddgfx_millivolts(0x01FF0000) == 0);   // VID 255 (the low 8 bits of 0x1FF) would be negative
  // SMU 7: through the SMC.
  drivertest::RegisterModel mmio("mmio", 0x10000);
  const SmcAccessLayout l = smu7_access_layout();
  amd_fw_test::FakeAmdFwSmc fake(mmio, amd_fw_test::FakeAmdFwSmc::Layout{l.index, l.data, l.access_cntl, l.auto_increment});
  AmdFwSmc smc(mmio, l);
  fake.mem[0xC0300014] = 70u << 9;
  CHECK(smu7_ctf_temperature(smc) == 70);
}

void test_mp1_interrupt() {
  RegisterName a, b;
  CHECK(mp1_interrupt_registers(ip(13, 0, 0), &a, &b) && a.segment == 0 && a.offset == 0x2C2 && b.offset == 0x2C3);
  CHECK(mp1_interrupt_registers(ip(15, 0, 8), &a, &b) && a.segment == 2 && a.offset == 0x141 && b.offset == 0x142);
  CHECK(mp1_interrupt_registers(ip(15, 0, 0), &a, &b) && a.segment == 1);
  CHECK(!mp1_interrupt_registers(ip(13, 0, 7), &a, &b));
  FakeAmdFwGpu gpu;
  gpu.set_segment(Ip::Mp1, 0, 0x16000);
  AmdFwMp1Interrupt irq(gpu, ip(13, 0, 0));
  const uint64_t sw = gpu.at(Ip::Mp1, 0, 0x2C2), ctrl = gpu.at(Ip::Mp1, 0, 0x2C3);
  gpu.mmio.poke(sw, 0x1FF);
  gpu.mmio.poke(ctrl, 0x1);
  CHECK(irq.enable() == ThermalStatus::Ok);
  CHECK(gpu.mmio.peek(sw) == 0xFE && gpu.mmio.peek(ctrl) == 0);
  CHECK(irq.ack() == ThermalStatus::Ok && gpu.mmio.peek(ctrl) == 0x100);
  CHECK(irq.disable() == ThermalStatus::Ok && (gpu.mmio.peek(ctrl) & 1) == 1);
  AmdFwMp1Interrupt other(gpu, ip(11, 0, 7));
  CHECK(other.enable() == ThermalStatus::NotSupported);
  AmdFwMp1Interrupt no_segment(gpu, ip(15, 0, 8));
  CHECK(no_segment.enable() == ThermalStatus::NoRegister);
  // Context dispatch.
  CHECK(decode_mp1_context(3).action == Mp1Action::ReenableAcDc && decode_mp1_context(3).on_ac);
  CHECK(decode_mp1_context(4).action == Mp1Action::ReenableAcDc && !decode_mp1_context(4).on_ac);
  CHECK(decode_mp1_context(8).action == Mp1Action::LowerThreshold && decode_mp1_context(9).action == Mp1Action::RestoreThreshold);
  CHECK(decode_mp1_context(7).known && decode_mp1_context(7).action == Mp1Action::None);
  CHECK(!decode_mp1_context(1).known && !decode_mp1_context(10).known);
}

struct Sensor final : IHotspotSensor {
  bool ok = true;
  int32_t value = 0;
  bool hotspot_millidegrees(int32_t* v) override {
    *v = value;
    return ok;
  }
};

void test_software_ctf() {
  FakeDriverTime time;
  Sensor s;
  s.value = 99'999;
  const uint64_t before = time.total_delay_us();
  CHECK(software_ctf_check(time, s, 100) == CtfDecision::Spike);
  CHECK(time.total_delay_us() - before == 50'000);
  s.value = 100'000;
  CHECK(software_ctf_check(time, s, 100) == CtfDecision::PowerOff);
  s.ok = false;
  CHECK(software_ctf_check(time, s, 100) == CtfDecision::PowerOff);
}

}  // namespace

int main() {
  test_layouts();
  test_interrupts();
  test_fan();
  test_temperatures();
  test_mp1_interrupt();
  test_software_ctf();
  if (g_failed) {
    printf("AmdFwThermalTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwThermalTest: all passed\n");
  return 0;
}
