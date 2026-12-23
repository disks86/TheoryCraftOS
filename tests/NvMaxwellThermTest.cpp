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

// Temperature, fan and thermal slowdown of the Maxwell/Pascal unit against section 15 of docs/Hardware/Nvidia/MaxwellPascal.md (and the
// tachometer read-out of NVE0Kepler.md 15.2): the sensor of each chip with its fuse, the set-up writes and the 20 ms settle, the GM107
// tachometer and PWM, the interrupt shutdown, the Tegra slowdown sequence and the engine idle filters, and the failure paths.
#include "FakeDriverTime.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellTherm.hpp"

using namespace hardware::nv_maxwell;
using drivertest::FakeDriverTime;
using nvmaxtest::chip;

namespace {

void test_temperature_maxwell() {
  for (uint16_t chipset : {0x117, 0x118, 0x120, 0x124, 0x126}) {
    nvmaxtest::Bar0 bar0;
    NvMaxwellTemperature t;
    bar0.poke(reg::kThermTempMaxwell, 47);
    CHECK(nvmaxwell_temperature(chip(chipset), bar0, &t) == NvMaxwellStatus::Unsupported);   // fuse not 1: no usable sensor
    bar0.poke(reg::kFuseSensorCalibrated, 2);
    CHECK(nvmaxwell_temperature(chip(chipset), bar0, &t) == NvMaxwellStatus::Unsupported);
    bar0.poke(reg::kFuseSensorCalibrated, 1);
    CHECK(nvmaxwell_temperature(chip(chipset), bar0, &t) == NvMaxwellStatus::Ok);
    CHECK_EQ(t.millicelsius, 47'000);
    CHECK(!t.shadow);
    CHECK_EQ(bar0.read_count(reg::kThermTsensePascal), 0u);
    bar0.poke(reg::kThermTempMaxwell, 0xbadf1001);
    CHECK(nvmaxwell_temperature(chip(chipset), bar0, &t) == NvMaxwellStatus::PrivError);
    bar0.poke(reg::kThermTempMaxwell, 0x10000);
    CHECK(nvmaxwell_temperature(chip(chipset), bar0, &t) == NvMaxwellStatus::BadArgument);
    CHECK(bar0.writes().empty());
  }
  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  NvMaxwellTemperature t;
  CHECK(nvmaxwell_temperature(chip(0x117), dead, &t) == NvMaxwellStatus::DeviceLost);
  CHECK(nvmaxwell_temperature(chip(0x117), dead, nullptr) == NvMaxwellStatus::BadArgument);
}

void test_temperature_pascal() {
  for (uint16_t chipset : {0x130, 0x132, 0x134, 0x136, 0x137, 0x138}) {
    nvmaxtest::Bar0 bar0;
    NvMaxwellTemperature t;
    bar0.poke(reg::kThermTsensePascal, 61u << 8);
    CHECK(nvmaxwell_temperature(chip(chipset), bar0, &t) == NvMaxwellStatus::Unsupported);   // bit 29 clear: no reading
    bar0.poke(reg::kThermTsensePascal, 1u << 29 | 61u << 8 | 16u << 3);   // 61.5 degrees
    CHECK(nvmaxwell_temperature(chip(chipset), bar0, &t) == NvMaxwellStatus::Ok);
    CHECK_EQ(t.millicelsius, 61'500);
    CHECK_EQ(t.millicelsius / 1000, static_cast<int32_t>(((1u << 29 | 61u << 8 | 16u << 3) & 0x1fff8) >> 8));   // nouveau's form
    CHECK(!t.shadow);
    bar0.poke(reg::kThermTsensePascal, 3u << 29 | 40u << 8);
    CHECK(nvmaxwell_temperature(chip(chipset), bar0, &t) == NvMaxwellStatus::Ok);
    CHECK_EQ(t.millicelsius, 40'000);
    CHECK(t.shadow);
    const uint32_t minus_ten = ((0x4000u - 10u * 32u) & 0x3fffu) << 3;   // -10 degrees in the signed field
    bar0.poke(reg::kThermTsensePascal, 1u << 29 | minus_ten);
    CHECK(nvmaxwell_temperature(chip(chipset), bar0, &t) == NvMaxwellStatus::Ok);
    CHECK_EQ(t.millicelsius, -10'000);
    CHECK_EQ(bar0.read_count(reg::kFuseSensorCalibrated), 0u);
    CHECK_EQ(bar0.read_count(reg::kThermTempMaxwell), 0u);
  }
  for (uint16_t chipset : {0x12b, 0x13b}) {
    nvmaxtest::Bar0 bar0;
    NvMaxwellTemperature t;
    CHECK(nvmaxwell_temperature(chip(chipset), bar0, &t) == NvMaxwellStatus::Unsupported);
    CHECK(bar0.accesses().empty());
  }
}

void test_therm_init() {
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  bar0.poke(reg::kThermSensorCtrl0, 0x0000ffff);
  bar0.poke(reg::kThermSensorCtrl1, 0xffffffff);
  CHECK(nvmaxwell_therm_init(chip(0x124), bar0, time) == NvMaxwellStatus::Unsupported);   // no fuse: nothing written
  CHECK(bar0.writes().empty());
  CHECK_EQ(time.total_delay_us(), 0u);
  bar0.poke(reg::kFuseSensorCalibrated, 1);
  CHECK(nvmaxwell_therm_init(chip(0x124), bar0, time) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{reg::kThermSensorCtrl0, 0x80007fff}, {reg::kThermSensorCtrl1, 0x7ffffffc}}));
  CHECK_EQ(time.total_delay_us(), kThermSettleUs);

  nvmaxtest::Bar0 pascal;
  pascal.poke(reg::kFuseSensorCalibrated, 1);
  CHECK(nvmaxwell_therm_init(chip(0x134), pascal, time) == NvMaxwellStatus::Unsupported);
  CHECK(nvmaxwell_therm_init(chip(0x12b), pascal, time) == NvMaxwellStatus::Unsupported);
  CHECK(pascal.writes().empty());

  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  CHECK(nvmaxwell_therm_init(chip(0x117), dead, time) == NvMaxwellStatus::DeviceLost);
}

void test_fan_tach() {
  nvmaxtest::Bar0 bar0;
  const uint8_t line = 0x0d;
  bar0.poke(reg::kFanTachGpio, 0xabcd00ff);
  CHECK(nvmaxwell_fan_tach_init(chip(0x117), bar0, 0x00400000, &line) == NvMaxwellStatus::Ok);   // 27 MHz crystal
  CHECK(bar0.wrote_exactly({{reg::kFanTachCtrl, 0x2},
                            {reg::kFanTachGpio, 0xabcd000d},
                            {reg::kFanTachPeriod, 27'000'000},
                            {reg::kFanTachCtrl, 0x3},
                            {reg::kFanTachCtrl, 0x1}}));
  bar0.poke(reg::kFanTachCount, 0xffff0032);
  uint32_t rpm = 0;
  CHECK(nvmaxwell_fan_rpm(chip(0x117), bar0, &rpm) == NvMaxwellStatus::Ok);
  CHECK_EQ(rpm, 50u * 30u);

  nvmaxtest::Bar0 no_line;
  CHECK(nvmaxwell_fan_tach_init(chip(0x118), no_line, 0x00000040, nullptr) == NvMaxwellStatus::Ok);
  CHECK(no_line.wrote_exactly({{reg::kFanTachCtrl, 0x2}, {reg::kFanTachCtrl, 0x0}}));
  CHECK(nvmaxwell_fan_rpm(chip(0x118), no_line, &rpm) == NvMaxwellStatus::Unsupported);   // not counting
  CHECK(nvmaxwell_fan_rpm(chip(0x118), no_line, nullptr) == NvMaxwellStatus::BadArgument);

  nvmaxtest::Bar0 other;
  CHECK(nvmaxwell_fan_tach_init(chip(0x120), other, 0, &line) == NvMaxwellStatus::Unsupported);
  CHECK(nvmaxwell_fan_rpm(chip(0x134), other, &rpm) == NvMaxwellStatus::Unsupported);
  CHECK(other.accesses().empty());

  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  CHECK(nvmaxwell_fan_tach_init(chip(0x117), dead, 0, &line) == NvMaxwellStatus::DeviceLost);
  CHECK(nvmaxwell_fan_rpm(chip(0x117), dead, &rpm) == NvMaxwellStatus::DeviceLost);
}

void test_fan_pwm() {
  nvmaxtest::Bar0 bar0;
  bar0.poke(reg::kFanPwmDivider, 0xffffe800);
  bar0.poke(reg::kFanPwmDuty, 0x80000400);
  NvMaxwellFanPwm pwm;
  CHECK(nvmaxwell_fan_pwm_get(chip(0x117), bar0, &pwm) == NvMaxwellStatus::Ok);
  CHECK_EQ(pwm.divider, 0x0800u);
  CHECK_EQ(pwm.duty, 0x0400u);
  bar0.poke(reg::kFanPwmDividerSet, 0xffff0000);
  CHECK(nvmaxwell_fan_pwm_set(chip(0x117), bar0, {0x1000, 0x0300}) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{reg::kFanPwmDividerSet, 0xffff1000}, {reg::kFanPwmDutySet, 0x80000300}}));
  const uint64_t writes = bar0.write_count();
  CHECK(nvmaxwell_fan_pwm_set(chip(0x117), bar0, {0, 0}) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_fan_pwm_set(chip(0x117), bar0, {0x2000, 0}) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_fan_pwm_set(chip(0x117), bar0, {0x100, 0x101}) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_fan_pwm_set(chip(0x124), bar0, {0x100, 0x10}) == NvMaxwellStatus::Unsupported);
  CHECK(nvmaxwell_fan_pwm_get(chip(0x134), bar0, &pwm) == NvMaxwellStatus::Unsupported);
  CHECK(nvmaxwell_fan_pwm_get(chip(0x117), bar0, nullptr) == NvMaxwellStatus::BadArgument);
  CHECK_EQ(bar0.write_count(), writes);
  bar0.poke(reg::kFanPwmDuty, 0xbadf5100);
  CHECK(nvmaxwell_fan_pwm_get(chip(0x117), bar0, &pwm) == NvMaxwellStatus::PrivError);
}

void test_shutdown() {
  for (uint16_t chipset : {0x117, 0x124, 0x130, 0x138}) {
    nvmaxtest::Bar0 bar0;
    CHECK(nvmaxwell_therm_shutdown(chip(chipset), bar0) == NvMaxwellStatus::Ok);
    CHECK(bar0.wrote_exactly({{reg::kThermIntrEnable, 0}, {reg::kThermIntrStatus, 0xffffffff}, {reg::kPbusIntr, 0x00010000}}));
  }
  nvmaxtest::Bar0 tegra;
  CHECK(nvmaxwell_therm_shutdown(chip(0x12b), tegra) == NvMaxwellStatus::Unsupported);
  CHECK(tegra.writes().empty());
}

void test_tegra_slowdown() {
  for (uint16_t chipset : {0x12b, 0x13b}) {
    nvmaxtest::Bar0 bar0;
    bar0.poke(reg::kThermClkTiming0, 0x00000005);
    bar0.poke(reg::kThermConfig2, 0x00000100);
    bar0.poke(reg::kThermGradStepping0, 0x00000010);
    CHECK(nvmaxwell_tegra_slowdown_init(chip(chipset), bar0) == NvMaxwellStatus::Ok);
    const uint32_t table0 = 0x1 | 0x2 << 6 | 0x6 << 12 | 0xe << 18 | 0xe << 24;
    const uint32_t table1 = 0xe | 0xe << 6 | 0xe << 12 | 0xe << 18 | 0xe << 24;
    CHECK(bar0.wrote_exactly({{reg::kThermUseA, 0x7},
                              {0x020700, 0x0200},
                              {0x020704, 0x0600},
                              {0x020708, 0x0e00},
                              {0x0202c8, table0},
                              {0x0202cc, table1},
                              {reg::kThermClkTiming0, 0x00010005},
                              {reg::kThermConfig2, 0x81000100},
                              {reg::kThermGradStepping1, 32},
                              {reg::kThermGradStepping0, 0x00000011}}));
  }
  nvmaxtest::Bar0 dgpu;
  CHECK(nvmaxwell_tegra_slowdown_init(chip(0x136), dgpu) == NvMaxwellStatus::Unsupported);
  CHECK(dgpu.writes().empty());
  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  CHECK(nvmaxwell_tegra_slowdown_init(chip(0x12b), dead) == NvMaxwellStatus::DeviceLost);
}

void test_idle_slowdown_and_filters() {
  nvmaxtest::Bar0 bar0;
  bar0.poke(reg::kThermClkSlowdown + 8, 0xffffffff & ~0x00100000u);
  CHECK(nvmaxwell_set_idle_slowdown(bar0, 2, 0) == NvMaxwellStatus::Ok);
  CHECK_EQ(bar0.peek(reg::kThermClkSlowdown + 8), 0xffc0ffffu);
  CHECK(nvmaxwell_set_idle_slowdown(bar0, 2, 0x3f) == NvMaxwellStatus::Ok);
  CHECK_EQ(bar0.peek(reg::kThermClkSlowdown + 8), 0xffffffffu);
  CHECK(nvmaxwell_set_idle_slowdown(bar0, kMaxSlowdownClocks, 1) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_set_idle_slowdown(bar0, 0, 0x40) == NvMaxwellStatus::BadArgument);

  static constexpr uint8_t kEngines[] = {0, 1, 4};
  for (uint16_t chipset : {0x12b, 0x13b, 0x136}) {
    nvmaxtest::Bar0 gates;
    gates.poke(reg::kThermGateCtrl + 4, 0xffffffff);
    gates.poke(reg::kThermFecsIdleFilter, 0x1234);
    CHECK(nvmaxwell_engine_idle_filters(chip(chipset), gates, ArrayView<const uint8_t>(kEngines)) == NvMaxwellStatus::Ok);
    const uint32_t field = chipset == 0x136 ? (2u << 8 | 1u << 13) : (9u << 8 | 2u << 13);
    CHECK(gates.wrote_exactly({{reg::kThermGateCtrl + 0, field},
                               {reg::kThermGateCtrl + 4, (0xffffffffu & ~0xff00u) | field},
                               {reg::kThermGateCtrl + 16, field},
                               {reg::kThermFecsIdleFilter, 0},
                               {reg::kThermHubmmuIdleFilter, 0}}));
  }
  static constexpr uint8_t kBad[] = {0, 16};
  nvmaxtest::Bar0 bad;
  CHECK(nvmaxwell_engine_idle_filters(chip(0x12b), bad, ArrayView<const uint8_t>(kBad)) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_engine_idle_filters(chip(0x134), bad, ArrayView<const uint8_t>(kEngines)) == NvMaxwellStatus::Unsupported);
  CHECK(bad.writes().empty());
}

}  // namespace

int main() {
  test_temperature_maxwell();
  test_temperature_pascal();
  test_therm_init();
  test_fan_tach();
  test_fan_pwm();
  test_shutdown();
  test_tegra_slowdown();
  test_idle_slowdown_and_filters();
  return nvmaxtest::report("NvMaxwellThermTest");
}
