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

// The posting stage of the device (MaxwellPascal.md 7 step 3, 7.2) on an unposted GM200+ board: the VBIOS's PMU devinit (BIT 'I' and
// BIT 'p') run on the board's PMU (tests/FakeNvMaxwellPmuDevinit.hpp) by the whole device, before the frame buffer. What is checked:
//   - GM204 and GP104 boards that the firmware did not post: the PMU reset of the chip (PMC_ENABLE bit 0x2000 on GM204, falcon 0x3c0 on
//     GP104), DEVINIT loaded and run with its tables and boot scripts, completion by 0x10a040 bit 13, PRE_OS loaded and started, all
//     before the first FB register; the device then runs, 0x000260 is never written; a resume runs the devinit again although
//     0x02240c bit 1 says posted;
//   - a posted board with the same VBIOS: the PMU is left alone;
//   - a VBIOS without PRE_OS: the devinit runs and PRE_OS is not started;
//   - failures before any PMU write: no BIT 'I' (no init table), no BIT 'p' (no falcon table), no DEVINIT entry;
//   - a devinit that never completes: the start fails after the 2 s wait, the PMU is reset again, and nothing of the device is left.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeNvMaxwellBoard.hpp"
#include "FakeNvMaxwellPmuDevinit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDevice.hpp"

using namespace hardware;
using namespace hardware::nv_maxwell;
using nvmtest::FakeNvMaxwellBoard;
using nvmtest::FakeNvMaxwellPmuDevinit;
using S = NvMaxwellStatus;
using D = hardware::nv_vbios::NvVbiosDevinitStatus;

namespace {

NvMaxwellDeviceConfig config_for(FakeNvMaxwellBoard& b, uint16_t device, bool resumed = false) {
  NvMaxwellDeviceConfig c;
  c.allocator = &b.arena;
  c.bar0 = &b.bar0;
  c.time = &b.time;
  c.firmware = &b.firmware;
  c.pci_device = device;
  c.subsystem_vendor = 0x1043;
  c.subsystem_device = 0x8517;
  c.bar1_bytes = nvmtest::kBoardBar1Bytes;
  c.bar2_bytes = nvmtest::kBoardBar2Bytes;
  c.resumed = resumed;
  return c;
}

bool starts(const char* text, const char* prefix) { return strncmp(text, prefix, strlen(prefix)) == 0; }

size_t first_write(const FakeNvMaxwellBoard& b, uint64_t offset, uint64_t value, bool any_value = false) {
  const auto w = b.bar0.writes();
  for (size_t i = 0; i < w.size(); ++i) {
    if (w[i].offset == offset && (any_value || w[i].value == value)) return i;
  }
  return SIZE_MAX;
}

void no_violations(const FakeNvMaxwellPmuDevinit& pmu) {
  const std::vector<std::string> v = pmu.violations();
  CHECK(v.empty());
  for (const std::string& s : v) printf("  violation: %s\n", s.c_str());
}

// The chip's PMU reset (7.2 step 3 = 8.7 step 1) seen in the log.
void reset_seen(const FakeNvMaxwellBoard& b) {
  if (b.chipset >= 0x132) {
    const auto engine = b.bar0.writes_to(0x10a3c0);
    CHECK(engine.size() >= 2 && engine[0] == 1 && engine[1] == 0);
  } else {
    bool off = false;
    for (uint64_t v : b.bar0.writes_to(0x000200)) off |= (v & 0x2000) == 0;
    CHECK(off);
  }
}

void unposted(uint16_t chipset, uint16_t device) {
  FakeNvMaxwellBoard b(chipset, device);
  b.unpost();
  b.model_gr();
  nvmtest::install_pmu_vbios(b);
  FakeNvMaxwellPmuDevinit pmu(b);
  {
    NvMaxwellDevice d(config_for(b, device));
    const S s = d.start();
    if (s != S::Ok) printf("  %03x: %s\n", chipset, d.status());
    CHECK(s == S::Ok && d.running());
    const NvMaxwellDevinitReport& r = d.devinit_report();
    CHECK(r.ran && r.pmu == D::Done && r.pre_os_started);
    CHECK(pmu.devinit_runs == 1 && pmu.pre_os_starts == 1);
    no_violations(pmu);
    reset_seen(b);
    // 7.2 step 6: the mailbox armed, the entry, DMA control 0, the start; then PRE_OS at its own entry. Both before the FB (7.4).
    CHECK(b.bar0.wrote_in_order({{0x10a040, 0x5000}, {0x10a104, nvmtest::kDevinitEntry}, {0x10a10c, 0}, {0x10a100, 2},
                                 {0x10a104, nvmtest::kPreOsEntry}, {0x10a10c, 0}, {0x10a100, 2}}));
    const size_t devinit_start = first_write(b, 0x10a100, 2), fb = first_write(b, 0x100c10, 0, true);
    CHECK(devinit_start != SIZE_MAX && fb != SIZE_MAX && devinit_start < fb);
    CHECK((b.bar0.peek(0x02240c) & 2) != 0);
    CHECK(b.bar0.writes_to(0x000260).empty());   // section 16
    // 15: no open clock control on GM200..GP108: no performance levels, the boot clocks kept.
    CHECK(d.perf() == nullptr);
    CHECK(strstr(d.perf_missing(), "no open clock control") != nullptr);
    CHECK(d.set_performance_level(0) == S::Unsupported);
    d.stop();
  }
  CHECK(b.untouched());
  {  // Resume (7.2 step 3): posted by the bit, yet the devinit runs again.
    NvMaxwellDevice d(config_for(b, device, true));
    CHECK(d.start() == S::Ok && d.running());
    CHECK(d.devinit_report().ran && pmu.devinit_runs == 2 && pmu.pre_os_starts == 2);
    no_violations(pmu);
    d.stop();
  }
  {  // A cold start of the posted board: the PMU is left alone.
    b.bar0.clear_log();
    NvMaxwellDevice d(config_for(b, device));
    CHECK(d.start() == S::Ok && d.running());
    CHECK(!d.devinit_report().ran && pmu.devinit_runs == 2);
    CHECK(b.bar0.writes_to(0x10a100).empty() && b.bar0.writes_to(0x10a1c0).empty());
    d.stop();
  }
  CHECK(b.untouched());
}

void without_pre_os() {
  FakeNvMaxwellBoard b(0x124, 0x13c0);
  b.unpost();
  b.model_gr();
  nvmtest::PmuVbiosOptions o;
  o.pre_os = false;
  nvmtest::install_pmu_vbios(b, o);
  FakeNvMaxwellPmuDevinit pmu(b);
  NvMaxwellDevice d(config_for(b, 0x13c0));
  CHECK(d.start() == S::Ok && d.running());
  CHECK(d.devinit_report().pmu == D::Done && !d.devinit_report().pre_os_started);
  CHECK(pmu.devinit_runs == 1 && pmu.pre_os_starts == 0 && b.bar0.writes_to(0x10a100).size() == 1);
  no_violations(pmu);
  d.stop();
}

// Each image that cannot post the board: the start fails before the PMU is touched, and nothing of the device is left.
void refused(const nvmtest::PmuVbiosOptions& o, const char* prefix) {
  FakeNvMaxwellBoard b(0x124, 0x13c0);
  b.unpost();
  b.model_gr();
  nvmtest::install_pmu_vbios(b, o);
  FakeNvMaxwellPmuDevinit pmu(b);
  {
    NvMaxwellDevice d(config_for(b, 0x13c0));
    CHECK(d.start() == S::NoFirmware && !d.running());
    if (!starts(d.status(), prefix)) printf("  refused: %s\n", d.status());
    CHECK(starts(d.status(), prefix));
    CHECK(pmu.devinit_runs == 0 && b.bar0.writes_to(0x10a100).empty() && b.bar0.writes_to(0x10a1c0).empty() &&
          b.bar0.writes_to(0x10a180).empty());
    CHECK(b.bar0.writes_to(0x100c10).empty());
  }
  CHECK(b.untouched());
}

void never_completes(uint16_t chipset, uint16_t device) {
  FakeNvMaxwellBoard b(chipset, device);
  b.unpost();
  b.model_gr();
  nvmtest::install_pmu_vbios(b);
  FakeNvMaxwellPmuDevinit pmu(b);
  pmu.completes = false;
  {
    NvMaxwellDevice d(config_for(b, device));
    const uint64_t before = b.time.now_us();
    CHECK(d.start() == S::Timeout && !d.running());
    CHECK(starts(d.status(), "devinit: "));
    CHECK(b.time.now_us() - before >= 2'000'000);
    CHECK(d.devinit_report().pmu == D::Timeout && !d.devinit_report().pre_os_started);
    CHECK(pmu.devinit_runs == 1 && pmu.pre_os_starts == 0);
    // The program that never finished is not left running: the PMU is reset again after the wait.
    const size_t start = first_write(b, 0x10a100, 2);
    bool reset_after = false;
    const auto w = b.bar0.writes();
    for (size_t i = start == SIZE_MAX ? w.size() : start + 1; i < w.size(); ++i) {
      if (chipset >= 0x132) reset_after |= w[i].offset == 0x10a3c0 && w[i].value == 1;
      else reset_after |= w[i].offset == 0x000200 && (w[i].value & 0x2000) == 0;
    }
    CHECK(reset_after);
    CHECK(b.bar0.writes_to(0x100c10).empty());
    no_violations(pmu);
  }
  CHECK(b.untouched());
}

}  // namespace

int main() {
  unposted(0x124, 0x13c0);
  unposted(0x134, 0x1b80);
  without_pre_os();
  {
    nvmtest::PmuVbiosOptions o;
    o.init = false;
    refused(o, "not posted and no init table in the VBIOS: ");
  }
  {
    nvmtest::PmuVbiosOptions o;
    o.falcons = false;
    refused(o, "devinit: ");
  }
  {
    nvmtest::PmuVbiosOptions o;
    o.devinit = false;
    refused(o, "devinit: ");
  }
  never_completes(0x124, 0x13c0);
  never_completes(0x134, 0x1b80);
  return nvmaxtest::report("NvMaxwellDevicePostTest");
}
