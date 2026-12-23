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

// The MDSS wrapper power path (DisplayMdpDpu.md 4.3, 4.4, 4.5, 7.1 steps 1 to 3) against FakeResourceControl and a register model
// that loses its UBWC values with the GDSC: the order GDSC, clocks, interconnect votes, UBWC; the reverse on power-down; the rewrite
// after every resume; a failure at every step with everything undone; Unsupported resources left as the firmware set them.
#include <stdio.h>
#include <string>
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdssPower.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::EventLog;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;
using hardware::driver::PlatformDevice;
using hardware::driver::PlatformReferenceKind;
using hardware::driver::ResourceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static constexpr uint32_t kSm8250Version = 0x60000000;   // MDSS 6.0
static constexpr UbwcConfig kUbwc4{ubwc::k4p0, 16, false, false};

// An MDSS node as on SM8250: GDSC, clocks iface/bus/core, interconnects mdp0-mem, mdp1-mem, cpu-cfg.
static PlatformDevice make_mdss(bool mdp1 = true, bool cpu_cfg = true, uint32_t clocks = 3) {
  PlatformDevice d = FakePlatformBus::make("mdss@ae00000", "qcom,sm8250-mdss");
  FakePlatformBus::add_range(d, "mdss", 0xae00000, 0x1000);
  FakePlatformBus::add_reference(d, PlatformReferenceKind::PowerDomain, "", 1);
  static const char* const kClocks[] = {"iface", "bus", "core", "c3", "c4", "c5", "c6", "c7", "c8"};
  for (uint32_t i = 0; i < clocks; ++i) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, kClocks[i], 2);
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Interconnect, "mdp0-mem", 3);
  if (mdp1) FakePlatformBus::add_reference(d, PlatformReferenceKind::Interconnect, "mdp1-mem", 3);
  if (cpu_cfg) FakePlatformBus::add_reference(d, PlatformReferenceKind::Interconnect, "cpu-cfg", 3);
  return d;
}

// The wrapper's registers: HW_VERSION reads `version`; the UBWC registers lose their value when the GDSC goes off (the observer).
struct Board {
  EventLog log;
  RegisterModel regs{"mdss", 0x1000, &log, true};
  FakeResourceControl resources{log};
  PlatformDevice device;
  Mdss mdss{regs};

  explicit Board(PlatformDevice d, uint32_t version = kSm8250Version) : device(d) {
    regs.define(mdss_reg::kHwVersion).reset_value(version).read_only();
    regs.define(mdss_reg::kHwIntrStatus).read_only();
    regs.define(mdss_reg::kUbwcStatic);
    regs.define(mdss_reg::kUbwcCtrl2);
    regs.define(mdss_reg::kUbwcPredictionMode);
    resources.observer = [this](const char* call, const PlatformDevice&, const std::string&) {
      if (std::string(call) == "power_off") {
        regs.poke(mdss_reg::kUbwcStatic, 0);
        regs.poke(mdss_reg::kUbwcCtrl2, 0);
        regs.poke(mdss_reg::kUbwcPredictionMode, 0);
      }
    };
  }
  bool voted_zero(const char* path) const {
    return log.contains(std::string("set_bandwidth mdss@ae00000 ") + path + " 0 0");
  }
};

static void test_order() {
  Board b(make_mdss());
  MdssPower power(b.resources, b.device, b.mdss, kUbwc4, 76800);
  const MdssPowerResult r = power.power_up();
  CHECK(r.ok() && r.ubwc == UbwcStatus::Ok && power.powered() && power.unsupported() == 0);
  // 7.1 step 1 (GDSC, clocks in device-tree order, 4.4 votes in kbit/s: 400 MB/s = 3200000), then steps 2 and 3.
  CHECK(b.log.in_order({"power_on mdss@ae00000 ", "clock_enable mdss@ae00000 iface", "clock_enable mdss@ae00000 bus",
                        "clock_enable mdss@ae00000 core", "set_bandwidth mdss@ae00000 mdp0-mem 0 3200000",
                        "set_bandwidth mdss@ae00000 mdp1-mem 0 3200000", "set_bandwidth mdss@ae00000 cpu-cfg 0 614400",
                        "mdss r 0x0 0x60000000", "mdss w 0x144 " + drivertest::hex(b.regs.peek(mdss_reg::kUbwcStatic))}));
  CHECK(b.regs.peek(mdss_reg::kUbwcStatic) != 0);
  CHECK(b.regs.writes_to(mdss_reg::kUbwcCtrl2).size() == 1 && b.regs.peek(mdss_reg::kUbwcCtrl2) == 2);   // UBWC 4.0 tag
  CHECK(b.regs.peek(mdss_reg::kUbwcPredictionMode) == 1);
  CHECK(b.resources.powered(b.device) && b.resources.enable_count(b.device, "core") == 1);

  // Powering up twice changes nothing.
  const uint64_t before = b.log.size();
  CHECK(power.power_up().ok() && b.log.size() == before);

  // Power-down: votes to 0 (reverse order), clocks off in reverse order, then the GDSC.
  CHECK(power.power_down() == 0 && !power.powered());
  CHECK(b.log.in_order({"set_bandwidth mdss@ae00000 cpu-cfg 0 0", "set_bandwidth mdss@ae00000 mdp1-mem 0 0",
                        "set_bandwidth mdss@ae00000 mdp0-mem 0 0", "clock_disable mdss@ae00000 core", "clock_disable mdss@ae00000 bus",
                        "clock_disable mdss@ae00000 iface", "power_off mdss@ae00000 "}));
  CHECK(b.resources.all_off() && b.resources.unbalanced == 0);
  CHECK(power.power_down() == 0 && b.resources.unbalanced == 0);   // a second power-down does nothing
  CHECK(b.regs.violations().empty());
}

static void test_resume_rewrites_ubwc() {
  Board b(make_mdss());
  MdssPower power(b.resources, b.device, b.mdss, kUbwc4, 76800);
  CHECK(power.power_up().ok());
  const uint32_t value = static_cast<uint32_t>(b.regs.peek(mdss_reg::kUbwcStatic));
  CHECK(power.power_down() == 0);
  CHECK(b.regs.peek(mdss_reg::kUbwcStatic) == 0);   // the GDSC took it
  CHECK(power.power_up().ok());
  CHECK(b.regs.peek(mdss_reg::kUbwcStatic) == value && b.regs.peek(mdss_reg::kUbwcCtrl2) == 2 && b.regs.peek(mdss_reg::kUbwcPredictionMode) == 1);
  CHECK(b.regs.writes_to(mdss_reg::kUbwcStatic).size() == 2);
  CHECK(power.power_down() == 0 && b.resources.all_off());
}

static void test_optional_paths() {
  // No mdp1-mem and no cpu-cfg in the node: only mdp0-mem is voted.
  Board b(make_mdss(false, false));
  MdssPower power(b.resources, b.device, b.mdss, kUbwc4, 76800);
  CHECK(power.power_up().ok());
  CHECK(b.log.contains("set_bandwidth mdss@ae00000 mdp0-mem 0 3200000"));
  CHECK(!b.log.contains("set_bandwidth mdss@ae00000 mdp1-mem 0 3200000") && !b.log.contains("set_bandwidth mdss@ae00000 cpu-cfg 0 614400"));
  CHECK(power.power_down() == 0 && b.resources.all_off());

  // cpu-cfg named but the SoC has no peak: no vote.
  Board c(make_mdss(true, true));
  MdssPower power_c(c.resources, c.device, c.mdss, kUbwc4, 0);
  CHECK(power_c.power_up().ok());
  for (uint64_t i = 0; i < c.log.size(); ++i) CHECK(c.log.events[i].find("cpu-cfg") == std::string::npos);
  CHECK(power_c.power_down() == 0);
  CHECK(kbytes_to_kbits(0xffffffffu) == 0xffffffffu && kbytes_to_kbits(153600) == 1228800);
}

static void test_old_mdss() {
  // MDSS 3.x: the wrapper has no UBWC registers (9.3): powered, nothing written.
  Board b(make_mdss(), 0x30000000);
  MdssPower power(b.resources, b.device, b.mdss, kUbwc4, 14000);
  const MdssPowerResult r = power.power_up();
  CHECK(r.ok() && r.ubwc == UbwcStatus::NotWritten && power.powered());
  CHECK(b.regs.writes().empty());
  CHECK(power.power_down() == 0 && b.resources.all_off());
}

// `failed_path`: the vote that was refused (its request is in the log, but nothing was voted).
static void expect_undone(Board& b, MdssPower& power, const char* failed_path = "") {
  CHECK(!power.powered());
  CHECK(b.resources.all_off());
  CHECK(b.resources.unbalanced == 0);
  for (const char* path : {"mdp0-mem", "mdp1-mem", "cpu-cfg"}) {
    const bool voted = b.log.contains(std::string("set_bandwidth mdss@ae00000 ") + path + " 0 " + std::to_string(std::string(path) == "cpu-cfg" ? 614400 : 3200000));
    CHECK(!voted || std::string(path) == failed_path || b.voted_zero(path));
    if (std::string(path) == failed_path) CHECK(!b.voted_zero(path));
  }
  CHECK(power.power_down() == 0);   // nothing left to undo
  CHECK(b.resources.unbalanced == 0);
}

static void test_failures() {
  {  // The GDSC.
    Board b(make_mdss());
    MdssPower power(b.resources, b.device, b.mdss, kUbwc4, 76800);
    b.resources.fail("power_on", "", ResourceStatus::Timeout);
    const MdssPowerResult r = power.power_up();
    CHECK(r.failed_step == MdssPowerStep::PowerDomain && r.resource == ResourceStatus::Timeout);
    CHECK(!b.log.contains("clock_enable mdss@ae00000 iface"));
    expect_undone(b, power);
  }
  // Each clock.
  for (const char* clock : {"iface", "bus", "core"}) {
    Board b(make_mdss());
    MdssPower power(b.resources, b.device, b.mdss, kUbwc4, 76800);
    b.resources.fail("clock_enable", clock, ResourceStatus::Failed);
    const MdssPowerResult r = power.power_up();
    CHECK(r.failed_step == MdssPowerStep::Clock && r.resource == ResourceStatus::Failed);
    CHECK(b.log.contains("power_off mdss@ae00000 "));
    CHECK(b.regs.writes().empty());
    expect_undone(b, power);
    // The retry after the failure succeeds and is balanced.
    CHECK(power.power_up().ok() && power.power_down() == 0 && b.resources.all_off());
  }
  // Each vote.
  for (const char* path : {"mdp0-mem", "mdp1-mem", "cpu-cfg"}) {
    Board b(make_mdss());
    MdssPower power(b.resources, b.device, b.mdss, kUbwc4, 76800);
    b.resources.fail("set_bandwidth", path, ResourceStatus::Failed);
    const MdssPowerResult r = power.power_up();
    CHECK(r.failed_step == MdssPowerStep::Bandwidth && r.resource == ResourceStatus::Failed);
    CHECK(b.regs.writes().empty());
    expect_undone(b, power, path);
  }
  {  // The wrapper reads all ones after power-up: everything goes off again.
    Board b(make_mdss());
    b.regs.set_dead(true);
    MdssPower power(b.resources, b.device, b.mdss, kUbwc4, 76800);
    const MdssPowerResult r = power.power_up();
    CHECK(r.failed_step == MdssPowerStep::Ubwc && r.ubwc == UbwcStatus::DeviceGone);
    CHECK(b.voted_zero("mdp0-mem") && b.voted_zero("mdp1-mem") && b.voted_zero("cpu-cfg"));
    expect_undone(b, power);
  }
  {  // A highest bank bit the field cannot hold.
    Board b(make_mdss());
    MdssPower power(b.resources, b.device, b.mdss, UbwcConfig{ubwc::k4p0, 12, false, false}, 76800);
    const MdssPowerResult r = power.power_up();
    CHECK(r.failed_step == MdssPowerStep::Ubwc && r.ubwc == UbwcStatus::BadHighestBankBit);
    CHECK(b.regs.writes().empty());
    expect_undone(b, power);
  }
  {  // More clocks than the object tracks: refused before any clock is touched, the GDSC undone.
    Board b(make_mdss(true, true, 9));
    MdssPower power(b.resources, b.device, b.mdss, kUbwc4, 76800);
    const MdssPowerResult r = power.power_up();
    CHECK(r.failed_step == MdssPowerStep::Clock && r.resource == ResourceStatus::NotFound);
    CHECK(!b.log.contains("clock_enable mdss@ae00000 iface"));
    expect_undone(b, power);
  }
  {  // Power-down failures are counted, the rest still runs.
    Board b(make_mdss());
    MdssPower power(b.resources, b.device, b.mdss, kUbwc4, 76800);
    CHECK(power.power_up().ok());
    b.resources.fail("clock_disable", "bus", ResourceStatus::Failed);
    b.resources.fail("set_bandwidth", "mdp1-mem", ResourceStatus::Failed);
    CHECK(power.power_down() == 2 && !power.powered());
    CHECK(b.log.contains("clock_disable mdss@ae00000 iface") && b.log.contains("power_off mdss@ae00000 "));
  }
}

static void test_unsupported() {
  {  // A GDSC the firmware owns: left alone, never powered off.
    Board b(make_mdss());
    MdssPower power(b.resources, b.device, b.mdss, kUbwc4, 76800);
    b.resources.fail("power_on", "", ResourceStatus::Unsupported);
    CHECK(power.power_up().ok());
    CHECK(power.unsupported() == MdssPower::kUnsupportedPowerDomain);
    CHECK(power.power_down() == 0);
    CHECK(!b.log.contains("power_off mdss@ae00000 ") && b.resources.all_off());
  }
  {  // The second clock and the interconnect: recorded, not switched back.
    Board b(make_mdss());
    MdssPower power(b.resources, b.device, b.mdss, kUbwc4, 76800);
    b.resources.fail("clock_enable", "bus", ResourceStatus::Unsupported);
    b.resources.fail("set_bandwidth", "", ResourceStatus::Unsupported, false);
    CHECK(power.power_up().ok());
    CHECK(power.unsupported() == ((MdssPower::kUnsupportedClockFirst << 1) | MdssPower::kUnsupportedBandwidth));
    b.resources.clear_failures();
    CHECK(power.power_down() == 0);
    CHECK(!b.log.contains("clock_disable mdss@ae00000 bus") && !b.voted_zero("mdp0-mem"));
    CHECK(b.resources.all_off() && b.resources.unbalanced == 0);
  }
  {  // A node without a power domain: no GDSC call at all.
    PlatformDevice d = FakePlatformBus::make("mdss@ae00000", "qcom,sm8250-mdss");
    FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "iface", 2);
    Board b(d);
    MdssPower power(b.resources, b.device, b.mdss, kUbwc4, 76800);
    CHECK(power.power_up().ok());
    CHECK(!b.log.contains("power_on mdss@ae00000 "));
    CHECK(power.power_down() == 0 && b.resources.all_off());
  }
}

int main() {
  test_order();
  test_resume_rewrites_ubwc();
  test_optional_paths();
  test_old_mdss();
  test_failures();
  test_unsupported();
  if (g_failed != 0) {
    printf("QcomDisplayMdssPowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayMdssPowerTest: all passed\n");
  return 0;
}
