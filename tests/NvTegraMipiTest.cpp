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

// Host test of the MIPI pad calibration block (Tegra.md 5.7, 6.6, 7.6): the per-SoC table against the document's rows, power-up and power-down by client
// count, the calibration sequence as exact register values on Tegra114 (no clock lanes), Tegra124 (shared CSI clock words), Tegra132 and Tegra210, the
// 250 ms timeout, clock failures, refused pad masks.
//
// Run: tests/run_host_tests.sh NvTegraMipiTest
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvTegraMipi.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraMipi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

namespace E = uapi_err;
using Soc = NvTegraSoc;
using RS = driver::ResourceStatus;

struct MipiBoard {
  EventLog log;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  FakeNvTegraMipi model{&log};
  driver::PlatformDevice node;
  NvTegraMipi mipi;
  NvTegraMipi::Config config;
  int clocks = 0;

  explicit MipiBoard(Soc soc) {
    node = FakePlatformBus::make("mipi@700e3000", "nvidia,tegra124-mipi");
    FakePlatformBus::add_range(node, "", 0x700e3000, 0x100);
    FakePlatformBus::add_reference(node, driver::PlatformReferenceKind::Clock, "mipi-cal", 1, {56});
    resources.observer = [this](const char* call, const driver::PlatformDevice&, const std::string&) {
      if (!strcmp(call, "clock_enable")) model.set_clock(++clocks > 0);
      if (!strcmp(call, "clock_disable")) model.set_clock(--clocks > 0);
    };
    config.device = &node;
    config.soc = soc_info(soc);
    config.registers = &model;
    config.resources = &resources;
    config.time = &time;
  }
};

constexpr uint32_t kSelect = 1u << 21;

void test_table() {
  CHECK(mipi_chip(Soc::Tegra20) == nullptr && mipi_chip(Soc::Tegra30) == nullptr && mipi_chip(Soc::Tegra186) == nullptr);
  const NvTegraMipiChip& t114 = *mipi_chip(Soc::Tegra114);
  CHECK(!t114.clock_lanes && t114.clock_enable_override && t114.needs_vclamp_ref && t114.drive_down_ref == 2 && t114.hspuos == 4 && t114.termos == 5 &&
        t114.hsclkpuos == 4 && t114.pad_count == 9);
  CHECK(t114.all_pads() == (kMipiCsiA | kMipiCsiB | kMipiCsiC | kMipiCsiD | kMipiCsiE | kMipiDsiA | kMipiDsiB | kMipiDsiC | kMipiDsiD));
  const NvTegraMipiChip& t124 = *mipi_chip(Soc::Tegra124);
  CHECK(t124.clock_lanes && t124.clock_enable_override && t124.needs_vclamp_ref && t124.drive_down_ref == 2 && t124.hsclkpdos == 1 && t124.hsclkpuos == 2);
  CHECK(t124.all_pads() == (kMipiCsiA | kMipiCsiB | kMipiCsiC | kMipiCsiD | kMipiCsiE | kMipiDsiA | kMipiDsiB));
  const NvTegraMipiChip& t132 = *mipi_chip(Soc::Tegra132);
  CHECK(t132.clock_lanes && !t132.clock_enable_override && !t132.needs_vclamp_ref && t132.drive_up_ref == 3 && t132.hsclkpdos == 3 && t132.hsclkpuos == 2);
  const NvTegraMipiChip& t210 = *mipi_chip(Soc::Tegra210);
  CHECK(t210.clock_lanes && t210.clock_enable_override && !t210.needs_vclamp_ref && t210.drive_up_ref == 3 && t210.vclamp == 1 && t210.vauxp == 1 &&
        t210.hspuos == 2 && t210.hsclkpuos == 2 && t210.pad_count == 10);
}

void test_power_by_clients() {
  MipiBoard b(Soc::Tegra124);
  CHECK(b.mipi.initialize(b.config) && !b.mipi.initialize(b.config));
  CHECK(b.mipi.calibrate(kMipiDsiA) == E::kEperm);   // no client
  b.model.set_clock(true);
  b.model.write(0x16 * 4, 4, 0x2);   // reset state: PDVCLAMP set
  b.model.write(0x18 * 4, 4, 0x2);   // PDVREG set
  b.model.set_clock(false);
  CHECK(b.mipi.get() == 0 && b.mipi.users() == 1);
  CHECK(b.model.reg(0x16) == 0x1 && b.model.reg(0x18) == 0 && b.clocks == 0);   // E_VCLAMP_REF set, PDVCLAMP and PDVREG clear, clock off again
  CHECK(b.log.in_order({"clock_enable mipi@700e3000 ", "m 0x16 0x1", "m 0x18 0x0", "clock_disable mipi@700e3000 "}));
  CHECK(b.mipi.get() == 0 && b.mipi.users() == 2);
  b.log.clear();
  b.mipi.put();
  CHECK(b.mipi.users() == 1 && b.log.size() == 0);
  b.mipi.put();
  CHECK(b.mipi.users() == 0 && b.model.reg(0x18) == 0x2 && b.model.reg(0x16) == 0x2);
  CHECK(b.log.in_order({"m 0x18 0x2", "m 0x16 0x2"}));
  b.mipi.put();   // unbalanced: ignored
  CHECK(b.mipi.users() == 0);
  // A clock that refuses.
  b.resources.fail("clock_enable", "", RS::Failed);
  CHECK(b.mipi.get() == E::kEio && b.mipi.users() == 0 && std::string(b.mipi.status()) == "mipi: clock: failed");
  CHECK(b.model.violations.empty());
  // Tegra210 needs no VCLAMP_REF.
  MipiBoard c(Soc::Tegra210);
  CHECK(c.mipi.initialize(c.config) && c.mipi.get() == 0 && c.model.reg(0x16) == 0);
}

void test_calibrate_tegra124() {
  MipiBoard b(Soc::Tegra124);
  CHECK(b.mipi.initialize(b.config) && b.mipi.get() == 0);
  CHECK(b.mipi.calibrate(0) == E::kEinval && b.mipi.calibrate(kMipiCsiF) == E::kEinval && b.mipi.calibrate(kMipiDsiC) == E::kEinval);
  b.log.clear();
  CHECK(b.mipi.calibrate(kMipiDsiA | kMipiCsiB) == 0);
  CHECK(b.model.calibrations == 1 && b.clocks == 0 && b.model.violations.empty());
  CHECK(b.model.reg(0x17) == (2u << 16));    // DRV_DN_REF 2, DRV_UP_REF 0
  CHECK(b.model.reg(0x18) == 0);
  // Data words: selected pads SELECT | 0, the others 0.
  CHECK(b.model.reg(0x05) == 0 && b.model.reg(0x06) == kSelect && b.model.reg(0x07) == 0 && b.model.reg(0x0e) == kSelect && b.model.reg(0x0f) == 0);
  // Clock words: DSIA_CLK selected; CSIAB_CLK selected through CSIB although CSIA (first in the list) is not; CSICD, CSIE, DSIB 0.
  const uint32_t clock = kSelect | 1u << 8 | 2u;
  CHECK(b.model.reg(0x19) == clock && b.model.reg(0x1b) == clock && b.model.reg(0x1a) == 0 && b.model.reg(0x1c) == 0 && b.model.reg(0x1d) == 0);
  // CTRL: noise filter 0xa, prescale 2, CLKEN_OVR; START set last.
  CHECK((b.model.reg(0x00) & ~1u) == (0xau << 26 | 2u << 24 | 1u << 4));
  CHECK(b.log.in_order({"clock_enable mipi@700e3000 ", "m 0x17 0x20000", "m 0x18 0x0", "m 0x5 0x0", "m 0x1b 0x200102", "m 0x6 0x200000",
                        "m 0x7 0x0", "m 0x1c 0x0", "m 0x8 0x0", "m 0x9 0x0", "m 0x1d 0x0", "m 0xe 0x200000", "m 0x19 0x200102", "m 0xf 0x0",
                        "m 0x1a 0x0", "m 0x0 0x2a000010", "m 0x2 0x0", "m 0x0 0x2a000011",
                        "delay 75", "clock_disable mipi@700e3000 "}));
  CHECK(b.log.find("m 0x1b 0x200102", static_cast<uint64_t>(b.log.find("m 0x1b 0x200102") + 1)) < 0);   // the shared word is written once
  // A second calibration clears the DONE of the first before START.
  CHECK(b.mipi.calibrate(kMipiCsiE) == 0 && b.model.calibrations == 2 && b.model.violations.empty());
  CHECK(b.model.reg(0x09) == kSelect && b.model.reg(0x1d) == clock && b.model.reg(0x19) == 0 && b.model.reg(0x06) == 0);
  // Timeout.
  b.model.stuck = true;
  const uint64_t before = b.time.now_us();
  CHECK(b.mipi.calibrate(kMipiDsiB) == E::kEtimedout && std::string(b.mipi.status()) == "mipi: calibration timed out");
  CHECK(b.time.now_us() - before >= 250'000 && b.clocks == 0);
  b.mipi.put();
}

void test_calibrate_others() {
  {
    MipiBoard b(Soc::Tegra114);
    CHECK(b.mipi.initialize(b.config) && b.mipi.get() == 0);
    CHECK(b.mipi.calibrate(kMipiDsiA | kMipiDsiB) == 0 && b.model.violations.empty());
    const uint32_t data = kSelect | 0u << 16 | 4u << 8 | 5u;
    CHECK(b.model.reg(0x0e) == data && b.model.reg(0x0f) == data && b.model.reg(0x05) == 0 && b.model.reg(0x10) == 0 && b.model.reg(0x11) == 0);
    CHECK(b.model.reg(0x19) == 0 && b.model.reg(0x1b) == 0);   // no clock-lane words on Tegra114
    CHECK(b.model.reg(0x17) == (2u << 16) && (b.model.reg(0x00) & (1u << 4)));
    CHECK(b.mipi.calibrate(kMipiCsiF) == E::kEinval);   // Tegra114 has CSIA-E
  }
  {
    MipiBoard b(Soc::Tegra132);
    CHECK(b.mipi.initialize(b.config) && b.mipi.get() == 0);
    CHECK(b.mipi.calibrate(kMipiDsiB) == 0);
    CHECK(b.model.reg(0x17) == (3u << 8) && (b.model.reg(0x00) & (1u << 4)) == 0);   // no CLKEN_OVR
    CHECK(b.model.reg(0x0f) == kSelect && b.model.reg(0x1a) == (kSelect | 3u << 8 | 2u));
  }
  {
    MipiBoard b(Soc::Tegra210);
    CHECK(b.mipi.initialize(b.config) && b.mipi.get() == 0);
    b.model.set_clock(true);
    b.model.write(0x18 * 4, 4, 0x00770077);   // other bits of CFG2 survive
    b.model.set_clock(false);
    CHECK(b.mipi.calibrate(kMipiDsiC | kMipiDsiD | kMipiCsiF) == 0);
    CHECK(b.model.reg(0x18) == ((0x00770077u & ~(7u << 16 | 7u << 4)) | 1u << 16 | 1u << 4));
    CHECK(b.model.reg(0x17) == (3u << 8));
    CHECK(b.model.reg(0x10) == (kSelect | 2u << 8) && b.model.reg(0x11) == (kSelect | 2u << 8) && b.model.reg(0x0a) == (kSelect | 2u << 8));
    CHECK(b.model.reg(0x1c) == (kSelect | 2u) && b.model.reg(0x1d) == (kSelect | 2u) && b.model.reg(0x19) == 0 && b.model.reg(0x1a) == 0);
    CHECK(b.model.violations.empty());
  }
}

}  // namespace

int main() {
  test_table();
  test_power_by_clients();
  test_calibrate_tegra124();
  test_calibrate_others();
  if (g_failed) {
    printf("NvTegraMipiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvTegraMipiTest: all passed\n");
  return 0;
}
