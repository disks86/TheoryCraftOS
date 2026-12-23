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

// The MDSS + DPU bring-up as one sequence (DisplayMdpDpu.md 7.1, 7.2) against register models of the wrapper, the DPU and its VBIF,
// and FakeResourceControl: the order of the steps (wrapper power and UBWC, DPU clocks, `core` operating point and rate, revision,
// splash stop before the IOMMU attach, VBIF memory types, SC8180X routing, interrupt reset, limits), a failure at every step with
// everything undone, Unsupported resources, suspend (state lost with the GDSC) and resume (UBWC, VBIF and interrupts written again).
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpuRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::EventLog;
using drivertest::FakeDriverTime;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;
using hardware::driver::PlatformDevice;
using hardware::driver::PlatformReferenceKind;
using hardware::driver::ResourceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static constexpr UbwcConfig kUbwc4{ubwc::k4p0, 16, false, false};

// The events that start with each of `prefixes`, in this order (others may lie between them).
static bool in_order_prefix(const EventLog& log, const std::vector<std::string>& prefixes) {
  uint64_t at = 0;
  for (const std::string& p : prefixes) {
    while (at < log.events.size() && log.events[at].compare(0, p.size(), p) != 0) ++at;
    if (at == log.events.size()) return false;
    ++at;
  }
  return true;
}
static bool has_prefix(const EventLog& log, const std::string& prefix) { return in_order_prefix(log, {prefix}); }

static PlatformDevice make_mdss(const char* soc) {
  PlatformDevice d = FakePlatformBus::make("display-subsystem@ae00000", (std::string("qcom,") + soc + "-mdss").c_str());
  FakePlatformBus::add_reference(d, PlatformReferenceKind::PowerDomain, "", 1);
  for (const char* c : {"iface", "bus", "core"}) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, c, 2);
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Interconnect, "mdp0-mem", 3);
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Interconnect, "cpu-cfg", 3);
  return d;
}

static PlatformDevice make_dpu(const char* soc, bool core = true) {
  PlatformDevice d = FakePlatformBus::make("display-controller@ae01000", (std::string("qcom,") + soc + "-dpu").c_str());
  for (const char* c : {"bus", "iface", "core", "vsync"}) {
    if (!core && std::string(c) == "core") continue;
    FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, c, 2);
  }
  return d;
}

// The machine: the wrapper reads `mdss_version`, TOP reads `revision`, INTF1 runs a splash screen. The GDSC going off loses the
// wrapper's UBWC registers, the VBIF memory types and the DPU interrupt enables (all registers back to reset).
struct Board {
  EventLog log;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  PlatformDevice mdss_device, dpu_device;
  RegisterModel mdss{"mdss", 0x1000, &log}, mdp{"mdp", 0x100000, &log}, vbif{"vbif", 0x1000, &log};
  DpuCore core;
  const Catalog& catalog;
  bool attached = false;
  int attach_calls = 0, detach_calls = 0;
  bool refuse_attach = false;
  uint32_t splash_running_at_attach = 0;

  Board(const char* soc, uint32_t mdss_version, bool core_clock = true)
      : mdss_device(make_mdss(soc)), dpu_device(make_dpu(soc, core_clock)),
        core(DpuSpaces{mdss, mdp, vbif, nullptr}, resources, mdss_device, dpu_device, time), catalog(*find_catalog_by_soc(soc)) {
    mdss.define(mdss_reg::kHwVersion).reset_value(mdss_version).read_only();
    mdp.define(top_reg::kHwRevision).reset_value(mdss_version).read_only();
    resources.observer = [this](const char* call, const PlatformDevice&, const std::string&) {
      if (std::string(call) == "power_off") {
        mdss.reset();
        mdp.reset();
        vbif.reset();
      }
    };
  }
  uint32_t intf_enable(uint8_t n) const { return catalog.find_intf(n)->base + dpu_reg::intf::kIntfTimingEngineEn; }
  DpuPlatform platform(const char* soc) {
    DpuPlatform p;
    p.soc = soc;
    p.ubwc = kUbwc4;
    p.cpu_cfg_peak_kbytes = 76800;
    p.max_core_clk_hz = 460'000'000;
    p.max_core_microvolts = 816'000;
    p.iommu_context = this;
    p.attach_iommu = [](void* context) {
      Board* b = static_cast<Board*>(context);
      ++b->attach_calls;
      b->log.add("attach_iommu");
      b->splash_running_at_attach = 0;
      for (const IntfConfig& intf : b->catalog.intf) b->splash_running_at_attach += (b->mdp.peek(intf.base + dpu_reg::intf::kIntfTimingEngineEn) & 1) != 0;
      b->attached = !b->refuse_attach;
      return !b->refuse_attach;
    };
    p.detach_iommu = [](void* context) {
      Board* b = static_cast<Board*>(context);
      ++b->detach_calls;
      b->attached = false;
    };
    return p;
  }
};

static uint32_t top_clear() {
  IrqRegisterSet set{};
  (void)irq_register_set(IrqLayout::Legacy, 0, &set);
  return set.clear;
}

static uint32_t top_en() {
  IrqRegisterSet set{};
  (void)irq_register_set(IrqLayout::Legacy, 0, &set);
  return set.enable;
}

static void test_bring_up_order() {
  Board b("sm8250", 0x60000000);
  b.mdp.poke(b.intf_enable(1), 1);   // the bootloader's splash on INTF1
  CHECK(b.core.bring_up(b.platform("sm8250")) == DpuStep::None && b.core.running());
  CHECK(b.core.catalog() == &b.catalog && b.core.version_matches() && b.core.top_revision() == 0x60000000 && b.core.mdss_hw_version() == 0x60000000);
  CHECK(b.core.splash_intfs_stopped() == 1 && b.attach_calls == 1 && b.splash_running_at_attach == 0);
  CHECK(in_order_prefix(b.log, {"power_on display-subsystem@ae00000 ", "clock_enable display-subsystem@ae00000 iface", "set_bandwidth display-subsystem@ae00000 mdp0-mem",
                        "mdss r 0x0 0x60000000", "mdss w 0x144", "clock_enable display-controller@ae01000 bus", "clock_enable display-controller@ae01000 iface",
                        "clock_enable display-controller@ae01000 core", "clock_enable display-controller@ae01000 vsync",
                        "set_operating_point display-controller@ae01000 460000000 816000", "clock_set_rate display-controller@ae01000 core 460000000",
                        "mdp r 0x0 0x60000000", "delay 16000", "attach_iommu", "vbif w", "mdp w " + drivertest::hex(top_clear()) + " 0xffffffff"}));
  // VBIF memory types of the catalog (SDM845 VBIF: client memtypes into CONF0/CONF1).
  CHECK(!b.vbif.writes_to(vbif_reg::kAmemtypeConf0).empty());
  uint32_t expect0 = 0;
  for (uint32_t i = 0; i < 8 && i < b.catalog.vbif->memtype.size(); ++i) expect0 |= uint32_t{b.catalog.vbif->memtype[i] & 7u} << (4 * i);
  CHECK(b.vbif.peek(vbif_reg::kAmemtypeConf0) == expect0);
  // Interrupts: every present register cleared and disabled.
  CHECK(b.core.interrupts() != nullptr && b.mdp.writes_to(top_clear()).back() == 0xffffffff);
  // Limits from the catalog and the core clock.
  CHECK(b.core.limits().max_core_clk_hz == 460'000'000 && b.core.limits().max_bw_high_kbps == b.catalog.perf->max_bw_high &&
        b.core.limits().min_dram_ib_kbps == b.catalog.perf->min_dram_ib && b.core.unsupported_clocks() == 0);
  // No SC8180X routing on SM8250.
  CHECK(b.mdp.writes_to(top_reg::kMdpDpPhyIntfSel).empty());
  CHECK(b.core.bring_up(b.platform("sm8250")) == DpuStep::None && b.attach_calls == 1);   // twice: nothing new

  b.core.shut_down();
  CHECK(!b.core.running() && b.detach_calls == 1 && b.resources.all_off() && b.resources.unbalanced == 0);
  CHECK(b.log.in_order({"clock_disable display-controller@ae01000 vsync", "clock_disable display-controller@ae01000 bus", "power_off display-subsystem@ae00000 "}));
}

static void test_no_splash_and_routing() {
  Board b("sc8180x", 0x50010000);
  DpuPlatform p = b.platform("sc8180x");
  p.attach_iommu = nullptr;   // the platform attaches nothing
  CHECK(b.core.bring_up(p) == DpuStep::None && b.core.splash_intfs_stopped() == 0 && !b.log.contains("delay 16000"));
  uint32_t routing = 0;
  CHECK(encode_dp_phy_intf_sel(p.dp_phy_of_intf, &routing) == BlockError::None && b.mdp.peek(top_reg::kMdpDpPhyIntfSel) == routing);
  b.core.shut_down();
  CHECK(b.resources.all_off() && b.detach_calls == 0);
}

static void test_failures() {
  {
    Board b("sm8250", 0x60000000);
    CHECK(b.core.bring_up(b.platform("")) == DpuStep::BadArgument && b.core.bring_up(b.platform("msm8974")) == DpuStep::NoCatalog);
    CHECK(b.log.size() == 0);
  }
  {
    Board b("sm8250", 0x60000000);
    b.resources.fail("power_on", "", ResourceStatus::Failed);
    CHECK(b.core.bring_up(b.platform("sm8250")) == DpuStep::MdssPower && b.core.mdss_result().failed_step == MdssPowerStep::PowerDomain);
    CHECK(b.resources.all_off() && !b.core.running());
  }
  {
    Board b("sm8250", 0x60000000);
    b.resources.fail("clock_enable", "vsync", ResourceStatus::Timeout);
    CHECK(b.core.bring_up(b.platform("sm8250")) == DpuStep::Clock && b.core.clock_status() == ResourceStatus::Timeout);
    CHECK(b.resources.all_off() && b.resources.unbalanced == 0 && b.attach_calls == 0);
  }
  {
    Board b("sm8250", 0x60000000);
    b.resources.fail("clock_set_rate", "core", ResourceStatus::Failed);
    CHECK(b.core.bring_up(b.platform("sm8250")) == DpuStep::Clock && b.resources.all_off());
  }
  {
    Board b("sm8250", 0x60000000);
    b.resources.fail("set_operating_point", "", ResourceStatus::Failed);
    CHECK(b.core.bring_up(b.platform("sm8250")) == DpuStep::Clock && b.resources.all_off());
  }
  {
    Board b("sm8250", 0x60000000);
    b.refuse_attach = true;
    b.mdp.poke(b.intf_enable(0), 1);
    CHECK(b.core.bring_up(b.platform("sm8250")) == DpuStep::Iommu && b.detach_calls == 0 && b.resources.all_off());
    CHECK(b.mdp.peek(b.intf_enable(0)) == 0);   // the splash was stopped before the attach was tried
  }
  {
    // A dead DPU: TOP reads all ones.
    Board b("sm8250", 0x60000000);
    b.mdp.define(top_reg::kHwRevision).reset_value(0xffffffff).read_only();
    CHECK(b.core.bring_up(b.platform("sm8250")) == DpuStep::DeviceGone && b.resources.all_off());
  }
  {
    // MDSS_HW_VERSION of another DPU: the compatible decides, the mismatch is reported.
    Board b("sm8250", 0x50000000);
    CHECK(b.core.bring_up(b.platform("sm8250")) == DpuStep::None && !b.core.version_matches());
  }
}

static void test_unsupported() {
  // The `core` rate belongs to the firmware: the running rate is taken as the maximum.
  Board b("sm8250", 0x60000000);
  b.resources.set_rate(b.dpu_device, "core", 300'000'000);
  b.resources.fail("clock_set_rate", "core", ResourceStatus::Unsupported);
  b.resources.fail("set_operating_point", "", ResourceStatus::Unsupported);
  b.resources.fail("clock_enable", "vsync", ResourceStatus::Unsupported);
  CHECK(b.core.bring_up(b.platform("sm8250")) == DpuStep::None && b.core.limits().max_core_clk_hz == 300'000'000);
  CHECK((b.core.unsupported_clocks() & (1u << 31)) != 0 && (b.core.unsupported_clocks() & (1u << 3)) != 0);
  b.core.shut_down();
  CHECK(b.resources.all_off() && b.resources.unbalanced == 0);
  // No OPP maximum given: the rate the clock runs at.
  Board c("sm8250", 0x60000000);
  c.resources.set_rate(c.dpu_device, "core", 200'000'000);
  DpuPlatform p = c.platform("sm8250");
  p.max_core_clk_hz = 0;
  CHECK(c.core.bring_up(p) == DpuStep::None && c.core.limits().max_core_clk_hz == 200'000'000 && !has_prefix(c.log, "clock_set_rate"));
  // A DPU node without `core`.
  Board d("sm8250", 0x60000000, false);
  CHECK(d.core.bring_up(d.platform("sm8250")) == DpuStep::None && d.core.limits().max_core_clk_hz == 460'000'000 && !has_prefix(d.log, "clock_set_rate"));
}

static void test_suspend_resume() {
  Board b("sm8250", 0x60000000);
  CHECK(b.core.bring_up(b.platform("sm8250")) == DpuStep::None);
  const uint32_t ubwc = static_cast<uint32_t>(b.mdss.peek(mdss_reg::kUbwcStatic));
  const uint32_t conf0 = static_cast<uint32_t>(b.vbif.peek(vbif_reg::kAmemtypeConf0));
  CHECK(ubwc != 0 && conf0 != 0);
  b.mdp.poke(top_en(), 0x5);   // an interrupt left enabled before suspend
  b.core.suspend();
  CHECK(b.core.suspended() && b.resources.all_off());
  CHECK(b.mdss.peek(mdss_reg::kUbwcStatic) == 0 && b.vbif.peek(vbif_reg::kAmemtypeConf0) == 0);   // lost with the GDSC
  b.core.suspend();   // twice: nothing
  b.mdp.poke(top_en(), 0xffff);   // garbage after power-up
  CHECK(b.core.resume() == DpuStep::None && !b.core.suspended());
  CHECK(b.mdss.peek(mdss_reg::kUbwcStatic) == ubwc && b.vbif.peek(vbif_reg::kAmemtypeConf0) == conf0 && b.mdp.peek(top_en()) == 0);
  CHECK(b.resources.enable_count(b.dpu_device, "core") == 1 && b.resources.rate(b.dpu_device, "core") == 460'000'000);
  CHECK(b.core.resume() == DpuStep::None);   // not suspended: nothing
  // A resume that fails stays suspended with nothing on; the next one works.
  b.core.suspend();
  b.resources.fail("clock_enable", "iface", ResourceStatus::Failed);
  CHECK(b.core.resume() == DpuStep::MdssPower && b.core.suspended() && b.resources.all_off());
  b.resources.fail("clock_enable", "core", ResourceStatus::Failed);   // the wrapper's `core` first, then the DPU's
  b.resources.clear_failures();
  b.resources.fail("clock_set_rate", "core", ResourceStatus::Failed);
  CHECK(b.core.resume() == DpuStep::Clock && b.core.suspended() && b.resources.all_off() && b.resources.unbalanced == 0);
  CHECK(b.core.resume() == DpuStep::None && b.core.running() && !b.core.suspended());
  b.core.shut_down();
  CHECK(b.resources.all_off() && b.resources.unbalanced == 0);
  DpuCore idle(DpuSpaces{b.mdss, b.mdp, b.vbif, nullptr}, b.resources, b.mdss_device, b.dpu_device, b.time);
  CHECK(idle.resume() == DpuStep::BadArgument);
}

int main() {
  test_bring_up_order();
  test_no_splash_and_routing();
  test_failures();
  test_unsupported();
  test_suspend_resume();
  if (g_failed) {
    printf("QcomDisplayDpuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayDpuTest: all passed\n");
  return 0;
}
