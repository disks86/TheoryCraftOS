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

// The R7xx VDDC and MVDD tables (R600R700/AmdR600Rv770Voltage, docs/Hardware/AMD/R600R700.Dpm.md 7.2) and the voltage half of the 7.6
// table header, with FakeAmdR600DpmBios answering for ATOM. Checked: the entry count, voltages, pins and the index rule (shared pins share
// an index), the VDDC mask, the lookup (first entry at or above, the value kept, nothing above), no voltage control, MVDD by the split
// frequency, the initial MVDD from the saved SMIO register, no GDDR3, the header SMIO/mask/max-index fields, the thermal type and every
// flag, and the refusals (no range, zero step, maximum below minimum, more than 32 steps, a GPIO query that fails, a table VDDC above the
// regulator).
#include <stdint.h>
#include <stdio.h>
#include "FakeAmdR600DpmBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600PowerStates.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Rv770Voltage.hpp"

using namespace hardware::amd_r600;
using namespace amd_r600_test;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using S = AmdR600Rv770VoltageStatus;

void test_vddc_table() {
  {
    FakeAmdR600DpmBios bios;   // 800..1300 by 25: 21 entries, pins mv / 25, all different
    AmdR600Rv770Voltages v;
    CHECK(!v.voltage_control());
    CHECK(v.build_vddc(bios) == S::Ok && v.voltage_control());
    CHECK(v.vddc_count() == 21 && v.vddc_mask() == 0xFF);
    for (uint32_t i = 0; i < 21; ++i) {
      const AmdR600Rv770VddcEntry& e = v.vddc_entry(i);
      CHECK(e.vddc == 800 + 25 * i && e.index == i && e.high_smio == 0 && e.low_smio == ((800 + 25 * i) / 25 & 0xFF));
    }
  }
  {
    FakeAmdR600DpmBios bios;
    bios.gpio_divisor = 50;   // 800, 825 -> 16; 850, 875 -> 17; ...
    AmdR600Rv770Voltages v;
    CHECK(v.build_vddc(bios) == S::Ok && v.vddc_count() == 21);
    CHECK(v.vddc_entry(0).index == 0 && v.vddc_entry(1).index == 0 && v.vddc_entry(2).index == 1 && v.vddc_entry(3).index == 1);
    CHECK(v.vddc_entry(20).index == 10);
    AmdR600SmcVoltage out;
    CHECK(v.vddc(1000, &out) == S::Ok && out.index == 4 && out.value == 1000);
    CHECK(v.vddc(1010, &out) == S::Ok && out.index == 4 && out.value == 1010);   // 1025 is entry 9, index 4
    CHECK(v.vddc(1030, &out) == S::Ok && out.index == 5 && out.value == 1030);
    CHECK(v.vddc(0, &out) == S::Ok && out.index == 0 && out.value == 0);
    CHECK(v.vddc(1300, &out) == S::Ok && out.index == 10);
    out.index = 9;
    CHECK(v.vddc(1301, &out) == S::NotInTable && out.index == 0 && out.value == 0);
  }
  {
    FakeAmdR600DpmBios bios;
    bios.range_min = 700;
    bios.range_max = 700 + 31 * 25;   // exactly 32
    AmdR600Rv770Voltages v;
    CHECK(v.build_vddc(bios) == S::Ok && v.vddc_count() == 32);
    bios.range_max = 700 + 32 * 25;   // 33
    CHECK(v.build_vddc(bios) == S::TooManySteps && v.vddc_count() == 0 && !v.voltage_control());
    bios.range_max = 600;
    CHECK(v.build_vddc(bios) == S::NoRange);
    bios.range_max = 900;
    bios.step_mv = 0;
    CHECK(v.build_vddc(bios) == S::NoRange);
    bios.step_mv = 25;
    bios.fail_step = true;
    CHECK(v.build_vddc(bios) == S::NoRange);
    bios.fail_step = false;
    bios.fail_gpio_at = 800;
    CHECK(v.build_vddc(bios) == S::NoGpio && v.vddc_count() == 0 && !v.voltage_control());
    bios.fail_gpio_at = -1;
    CHECK(v.build_vddc(bios) == S::Ok && v.vddc_count() == 9);
  }
  {
    AmdR600Rv770Voltages v;   // no voltage control: index and value 0, whatever the voltage
    AmdR600SmcVoltage out;
    out.value = 5;
    CHECK(v.vddc(5000, &out) == S::Ok && out.index == 0 && out.value == 0);
  }
}

void test_mvdd() {
  {
    FakeAmdR600DpmBios bios;
    bios.zero_mv_pins = true;
    bios.mvdd_high_value = 0x31;   // masked by 0x30
    AmdR600Rv770Voltages v;
    CHECK(v.build_mvdd(bios, true) == S::Ok && v.mvdd_control());
    CHECK(v.mvdd_mask() == 0x30 && v.mvdd_low_smio(kMvddHighIndex) == 0x30 && v.mvdd_low_smio(kMvddLowIndex) == 0);
    AmdR600SmcVoltage m = v.mvdd(30000);
    CHECK(m.index == 0 && m.value == 0);
    m = v.mvdd(30001);
    CHECK(m.index == 1 && m.value == 0xFFFF);
    m = v.initial_mvdd(0xFFFFFF0F);   // pins 0x30 clear: low
    CHECK(m.index == 0 && m.value == 0);
    m = v.initial_mvdd(0x10);
    CHECK(m.index == 1 && m.value == 0xFFFF);
    CHECK(v.build_mvdd(bios, false) == S::Ok && !v.mvdd_control() && v.mvdd_mask() == 0);
    m = v.mvdd(100);
    CHECK(m.index == 1 && m.value == 0xFFFF);   // without control: high
    m = v.initial_mvdd(0);
    CHECK(m.index == 1);
  }
  {
    FakeAmdR600DpmBios bios;   // no pins for MVDD low
    AmdR600Rv770Voltages v;
    CHECK(v.build_mvdd(bios, true) == S::NoGpio && !v.mvdd_control());
    CHECK(v.mvdd(100).index == 1);
  }
}

void test_header() {
  FakeAmdR600DpmBios bios;
  bios.gpio_divisor = 50;
  bios.zero_mv_pins = true;
  bios.mvdd_high_value = 0x30;
  bios.mvdd_mask = 0x300;   // pins outside the VDDC mask
  bios.mvdd_high_value = 0x100;
  AmdR600Rv770Voltages v;
  CHECK(v.build_vddc(bios) == S::Ok);
  CHECK(v.build_mvdd(bios, true) == S::Ok);
  AmdR600SmcStateTable t;
  t.low_smio[20] = 0xDEAD;
  t.high_smio[3] = 9;
  AmdR600Rv770HeaderInputs in;
  in.max_vddc_in_table = 1110;   // first entry at or above: 1125 (entry 13, index 6)
  in.platform_caps = dpm_caps::kHardwareDc | dpm_caps::kStepVddc | kCapGotoBootOnAlert | kCapDontWaitForVblankOnAlert;
  in.sensor = AmdR600Rv770Sensor::Internal;
  in.gddr5 = true;
  CHECK(v.fill_header(in, &t) == S::Ok);
  // Indices 0..10; entries 2k and 2k+1 share pins (800 + 50k) / 50.
  CHECK(t.low_smio[0] == (16u | 0x0) && t.low_smio[1] == (17u | 0x100));   // MVDD low pins (0) into 0, high into 1
  for (uint32_t i = 2; i <= 10; ++i) CHECK(t.low_smio[i] == 16 + i);
  for (uint32_t i = 11; i < kSmcSmioEntries; ++i) CHECK(t.low_smio[i] == 0);
  for (uint32_t i = 0; i < kSmcSmioEntries; ++i) CHECK(t.high_smio[i] == 0);
  CHECK(t.low_mask[kVoltageMaskVddc] == 0xFF && t.low_mask[kVoltageMaskMvdd] == 0x300 && t.low_mask[2] == 0 && t.low_mask[3] == 0);
  CHECK(t.high_mask[0] == 0 && t.high_mask[1] == 0);
  CHECK(t.max_vddc_index == 6);
  CHECK(t.thermal_protect_type == smc_table::kThermalInternal);
  CHECK(t.system_flags == (smc_table::kSystemGpioDc | smc_table::kSystemStepVddc | smc_table::kSystemGddr5));
  CHECK(t.extra_flags == (smc_table::kExtraDontWaitForVblank | smc_table::kExtraGotoInitialOnAlert));

  // The alert flags only with the hardware DC capability.
  in.platform_caps = kCapGotoBootOnAlert | kCapDontWaitForVblankOnAlert;
  in.sensor = AmdR600Rv770Sensor::External;
  in.gddr5 = false;
  CHECK(v.fill_header(in, &t) == S::Ok);
  CHECK(t.system_flags == 0 && t.extra_flags == 0 && t.thermal_protect_type == smc_table::kThermalExternal);
  in.platform_caps = dpm_caps::kHardwareDc | kCapGotoBootOnAlert;
  in.sensor = AmdR600Rv770Sensor::None;
  CHECK(v.fill_header(in, &t) == S::Ok);
  CHECK(t.system_flags == smc_table::kSystemGpioDc && t.extra_flags == smc_table::kExtraGotoInitialOnAlert &&
        t.thermal_protect_type == smc_table::kThermalNone);
  // Exactly the top entry, and above it.
  in.max_vddc_in_table = 1300;
  CHECK(v.fill_header(in, &t) == S::Ok && t.max_vddc_index == 10);
  in.max_vddc_in_table = 1301;
  CHECK(v.fill_header(in, &t) == S::NotInTable);

  // Without voltage and MVDD control: no pins, no masks, index 0.
  AmdR600Rv770Voltages none;
  in.max_vddc_in_table = 5000;
  CHECK(none.fill_header(in, &t) == S::Ok);
  for (uint32_t i = 0; i < kSmcSmioEntries; ++i) CHECK(t.low_smio[i] == 0 && t.high_smio[i] == 0);
  CHECK(t.low_mask[0] == 0 && t.low_mask[1] == 0 && t.max_vddc_index == 0);
}

}  // namespace

int main() {
  test_vddc_table();
  test_mvdd();
  test_header();
  if (g_failed != 0) {
    printf("AmdR600Rv770VoltageTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600Rv770VoltageTest: passed\n");
  return 0;
}
