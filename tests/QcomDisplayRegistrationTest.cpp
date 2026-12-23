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

// The QcomDisplay unit through the driver registry on an SC7280 board described as a platform bus: the MDSS node matched (and only it),
// the DPU and DisplayPort controller found beside it, the QMP combo PHY through the controller's `phys` reference, everything mapped
// through the register-space source, a monitor shown at start, the MDSS interrupt line attached with the DP controller on its child
// bit (and polling when the line cannot be attached), suspend and resume of the instance, stop, and boards the unit refuses honestly
// (no DPU node, no DP controller, an unknown PHY, an SoC outside the catalog, a missing register window). Then an MSM8998 board whose
// only output is HDMI: the HDMI transmitter and its 8998 PHY (six regions) found, the monitor shown on the HDMI INTF, the HDMI child
// bit of the MDSS line delivering hot plug and DDC, suspend, resume, unplug, an unknown HDMI PHY refused.
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeQcomDisplayBoard.hpp"
#include "FakeQcomDisplayDpLinkSink.hpp"
#include "FakeQcomDisplayDpSink.hpp"
#include "FakeQcomDisplayHdmiDdcBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpPhyTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiEdpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdss.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayTop.hpp"

using namespace hardware;
using namespace hardware::qcom_display;
using namespace drivertest;
using hardware::driver::PlatformDevice;
using hardware::driver::PlatformReferenceKind;
using Bytes = std::vector<uint8_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kMdssBase = 0xae00000, kMdpBase = 0xae01000, kVbifBase = 0xaeb0000;
constexpr uint64_t kDpBase = 0xae90000, kPhyBase = 0x88e8000;
constexpr uint32_t kMdssIrq = 115, kPhyPhandle = 10;

void put_dtd(Bytes& edid, uint32_t at, uint32_t pixel_khz, uint32_t ha, uint32_t hb, uint32_t ho, uint32_t hw, uint32_t va, uint32_t vb,
             uint32_t vo, uint32_t vw) {
  const uint32_t clock = pixel_khz / 10;
  edid[at + 0] = clock & 0xff, edid[at + 1] = clock >> 8;
  edid[at + 2] = ha & 0xff, edid[at + 3] = hb & 0xff, edid[at + 4] = ((ha >> 8) << 4) | (hb >> 8);
  edid[at + 5] = va & 0xff, edid[at + 6] = vb & 0xff, edid[at + 7] = ((va >> 8) << 4) | (vb >> 8);
  edid[at + 8] = ho & 0xff, edid[at + 9] = hw & 0xff, edid[at + 10] = ((vo & 0xf) << 4) | (vw & 0xf);
  edid[at + 11] = ((ho >> 8) << 6) | ((hw >> 8) << 4) | ((vo >> 4) << 2) | (vw >> 4);
  edid[at + 17] = 0x1e;
}

Bytes monitor_edid() {
  Bytes e(128, 0);
  const uint8_t header[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
  for (uint32_t i = 0; i < 8; ++i) e[i] = header[i];
  e[18] = 1, e[19] = 4, e[20] = 0xa5;
  put_dtd(e, 54, 148'500, 1920, 280, 88, 44, 1080, 45, 4, 5);
  return e;
}

struct Options {
  const char* soc = "sc7280";
  bool dpu = true, dp = true, monitor = true, interrupts = true, map_vbif = true;
  const char* phy = "qcom,sc7280-qmp-usb3-dp-phy";
};

struct Board {
  Options options;
  const Catalog& catalog = *find_catalog_by_soc("sc7280");
  EventLog log;
  FakeDriverTime time;
  DmaArena arena;
  FakeResourceControl resources{log};
  FakeInterruptLines lines;
  FakePlatformBus bus;
  // Models.
  RegisterModel mdss{"mdss", 0x1000};
  FakeQcomDisplayDpuModel dpu{catalog, time};
  FakeQcomDisplayDpSink ctrl;
  FakeQcomDisplayDpLinkSink sink{time};
  RegisterModel p0{"p0", 0x400}, p1{"p1", 0x400};
  const QmpComboConfig& combo = *find_qmp_combo_config("qcom,sc7280-qmp-usb3-dp-phy");
  RegisterModel qmp{"qmp", QmpDpPhyWindows::region_bytes(*combo.offsets)};
  uint32_t opened = 0, refused = 0;

  class Source final : public driver::IRegisterSpaceSource {
   public:
    explicit Source(Board& b) : b_(b) {}
    driver::IRegisterSpace* open(uint64_t physical, uint64_t) override {
      ++b_.opened;
      driver::IRegisterSpace* space = nullptr;
      if (physical == kMdssBase) space = &b_.mdss;
      else if (physical == kMdpBase) space = &b_.dpu.mdp;
      else if (physical == kVbifBase && b_.options.map_vbif) space = &b_.dpu.vbif;
      else if (physical == kDpBase) space = &b_.ctrl.ahb;
      else if (physical == kDpBase + 0x200) space = &b_.ctrl.aux;
      else if (physical == kDpBase + 0x400) space = &b_.sink.link;
      else if (physical == kDpBase + 0x1000) space = &b_.p0;
      else if (physical == kDpBase + 0x1400) space = &b_.p1;
      else if (physical == kPhyBase) space = &b_.qmp;
      b_.refused += space == nullptr;
      return space;
    }

   private:
    Board& b_;
  } source{*this};

  explicit Board(const Options& o = Options()) : options(o) {
    const std::string soc = o.soc;
    // MDSS (4.1, 4.2): hardware version of DPU 7.2; the HW_INTR_STATUS children from the DPU model and the DP controller model.
    mdss.define(mdss_reg::kHwVersion).reset_value(0x70020000).read_only();
    mdss.define(mdss_reg::kHwIntrStatus).on_read([this](uint64_t) -> uint64_t {
      const bool dp_pending = (ctrl.status1 | ctrl.status2 | ctrl.status4 | ctrl.hpd_events) != 0;
      return (dpu.any_pending() ? 1u : 0u) | (dp_pending ? 1u << 12 : 0u);
    });
    dpu.mdp.define(top_reg::kHwRevision).reset_value(0x70020000).read_only();
    // The MDSS line is level-triggered: while a child reports a pending interrupt it is raised again (every kLineUs of virtual time,
    // which passes only inside the driver's waits, as a real interrupt arrives while the driver waits).
    lines.refuse_attach = !o.interrupts;
    if (o.interrupts) level_line();
    // The QMP PHY: its PLL and PHY ready at once.
    const QmpDpLayout& l = *combo.layout;
    qmp.define(combo.offsets->serdes + l.c_ready_status).reset_value(1).read_only();
    qmp.define(combo.offsets->serdes + l.cmn_status).reset_value(3).read_only();
    qmp.define(combo.offsets->dp_phy + l.dp_phy_status).reset_value(3).read_only();
    // The monitor.
    ctrl.native = &sink;
    sink.intr_status2 = &ctrl.status2;
    sink.set_caps(0x14, 0x1e, 4, true, true, true, true);
    sink.dpcd[0x200] = 1;
    ctrl.edid = monitor_edid();
    ctrl.hpd_state = o.monitor ? 2 : 0;

    PlatformDevice m = FakePlatformBus::make("display-subsystem@ae00000", ("qcom," + soc + "-mdss").c_str());
    FakePlatformBus::add_range(m, "mdss", kMdssBase, 0x1000);
    FakePlatformBus::add_interrupt(m, "", kMdssIrq);
    FakePlatformBus::add_reference(m, PlatformReferenceKind::PowerDomain, "", 1);
    for (const char* c : {"iface", "bus", "core"}) FakePlatformBus::add_reference(m, PlatformReferenceKind::Clock, c, 2);
    FakePlatformBus::add_reference(m, PlatformReferenceKind::Interconnect, "mdp0-mem", 3);
    (void)bus.add(m);
    if (o.dpu) {
      PlatformDevice d = FakePlatformBus::make("display-controller@ae01000", ("qcom," + soc + "-dpu").c_str());
      FakePlatformBus::add_range(d, "mdp", kMdpBase, 0x8f000);
      FakePlatformBus::add_range(d, "vbif", kVbifBase, 0x1000);
      for (const char* c : {"bus", "iface", "core", "vsync", "lut"}) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, c, 2);
      (void)bus.add(d);
    }
    if (o.dp) {
      PlatformDevice d = FakePlatformBus::make("displayport-controller@ae90000", ("qcom," + soc + "-dp").c_str());
      FakePlatformBus::add_range(d, "ahb", kDpBase, 0x100);
      FakePlatformBus::add_range(d, "aux", kDpBase + 0x200, 0x100);
      FakePlatformBus::add_range(d, "link", kDpBase + 0x400, 0x1000);
      FakePlatformBus::add_range(d, "p0", kDpBase + 0x1000, 0x400);
      FakePlatformBus::add_range(d, "p1", kDpBase + 0x1400, 0x400);
      FakePlatformBus::add_interrupt(d, "", 12);   // the MDSS child bit
      for (const char* c : {"core_iface", "core_aux", "ctrl_link", "ctrl_link_iface", "stream_pixel"})
        FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, c, 2);
      FakePlatformBus::add_reference(d, PlatformReferenceKind::Phy, "dp", kPhyPhandle, {1});
      (void)bus.add(d);
      PlatformDevice p = FakePlatformBus::make("phy@88e8000", o.phy);
      p.phandle = kPhyPhandle;
      FakePlatformBus::add_range(p, "", kPhyBase, QmpDpPhyWindows::region_bytes(*combo.offsets));
      for (const char* c : {"aux", "ref", "com_aux"}) FakePlatformBus::add_reference(p, PlatformReferenceKind::Clock, c, 2);
      (void)bus.add(p);
    }
  }

  static constexpr uint64_t kLineUs = 50;
  bool mdss_pending() const {
    return dpu.any_pending() || (ctrl.status1 | ctrl.status2 | ctrl.status4 | ctrl.hpd_events) != 0;
  }
  void level_line() {
    time.at(kLineUs, [this] {
      if (mdss_pending()) (void)lines.raise(kMdssIrq);
      level_line();
    });
  }

  driver::DriverServices services() {
    driver::DriverServices s;
    s.allocator = &arena;
    s.register_spaces = &source;
    s.time = &time;
    s.interrupts = &lines;
    s.resources = &resources;
    s.platform = &bus;
    return s;
  }
  bool scanning() const { return dpu.timing_engine_on(catalog.find_intf_for(IntfType::Dp, 0)->id); }
};

}  // namespace

static void test_registry_entry() {
  driver::DriverRegistry registry;
  register_qcom_display(registry);
  // The DPU description (one compatible per SoC) and the MDP5 / MDP4 one.
  CHECK(registry.count() == 2);
  const driver::DriverDescription* d = registry.at(0);
  CHECK(d && d->compatible.size() >= 30);
  bool sc7280 = false, x1e = false;
  for (const StringView& c : d->compatible) {
    sc7280 |= c == StringView("qcom,sc7280-mdss");
    x1e |= c == StringView("qcom,x1e80100-mdss");
    CHECK(c.ends_with(StringView("-mdss")));
  }
  CHECK(sc7280 && x1e);
  const driver::DriverDescription* legacy = registry.at(1);
  CHECK(legacy && legacy->compatible.size() == 2 && legacy->compatible[0] == StringView("qcom,mdss") &&
        legacy->compatible[1] == StringView("qcom,mdp4"));
  CHECK(soc_of_mdss_compatible("qcom,sm8650-mdss") == StringView("sm8650"));
  CHECK(soc_of_mdss_compatible("qcom,mdss").empty() && soc_of_mdss_compatible("qcom,sm8650-dpu").empty() &&
        soc_of_mdss_compatible("vendor,x-mdss").empty());
}

static void test_board(bool interrupts) {
  Options o;
  o.interrupts = interrupts;
  Board b(o);
  driver::DriverRegistry registry;
  register_qcom_display(registry);
  {
    driver::DriverHost host(registry, b.services());
    const driver::DriverHost::Started started = host.start_platform_devices(b.bus);
    // Only the MDSS node is claimed: the DPU, the controller and the PHY are its children.
    CHECK(started.matched == 1 && started.started == 1 && host.count() == 1);
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance != nullptr);
    if (!instance) return;
    printf("  status: %s\n", instance->status());
    CHECK(std::string(instance->status()) == "running");
    CHECK(b.refused == 0);
    IGraphicsProcessingUnit* gpu = instance->display();
    CHECK(gpu && gpu->width() == 1920 && gpu->height() == 1080 && b.scanning());
    CHECK(b.lines.attached(kMdssIrq) == (interrupts ? 1u : 0u));
    CHECK(b.sink.lanes() == 2);   // the combo PHY leaves two lanes to USB 3
    if (interrupts) CHECK(b.lines.raised(kMdssIrq) != 0 && b.lines.unhandled(kMdssIrq) == 0);
    // The monitor source.
    IMonitorSource* monitor = gpu ? gpu->monitor_source() : nullptr;
    CHECK(monitor && monitor->connector_count() == 1 && monitor->mode_available(0, 640, 480));
    // Drawing and present.
    if (gpu) {
      gpu->fill_rect(0, 0, 64, 64, 0x00ff00);
      gpu->present();
    }
    // Suspend: the display and the DPU down; resume: the same mode again.
    CHECK(instance->suspend());
    CHECK(!b.scanning() && std::string(instance->status()) == "suspended");
    CHECK(instance->resume());
    CHECK(b.scanning() && gpu->width() == 1920);
    // An unplug through HPD while running, seen on the next present after the service interval.
    b.ctrl.hpd_state = 0;
    b.ctrl.raise_hpd(dp_hpd_event::kUnplug);
    if (interrupts) (void)b.lines.raise(kMdssIrq);
    b.time.advance(QcomDisplayDevice::kServiceIntervalUs + 1);
    gpu->present();
    CHECK(!b.scanning());
    instance->stop();
    CHECK(instance->display() == nullptr && b.lines.attached(kMdssIrq) == 0);
    CHECK(std::string(instance->status()) == "stopped");
    // Started again from the beginning.
    b.ctrl.hpd_state = 2;
    CHECK(instance->start() && instance->display() != nullptr && b.scanning());
  }
  // The host stopped the instance on its way out: nothing runs, every clock it took is given back.
  CHECK(!b.scanning() && b.resources.unbalanced == 0);
}

static void test_refusals() {
  struct Case {
    const char* what;
    Options options;
    const char* status_prefix;
  };
  std::vector<Case> cases;
  { Options o; o.dpu = false; cases.push_back({"no DPU", o, "no DPU node"}); }
  { Options o; o.dp = false; cases.push_back({"no DP", o, "no DisplayPort, eDP or HDMI controller"}); }
  { Options o; o.phy = "qcom,unknown-phy"; cases.push_back({"unknown PHY", o, "PHY not known"}); }
  { Options o; o.soc = "msm8916"; cases.push_back({"not in the catalog", o, "no DPU node"}); }
  { Options o; o.map_vbif = false; cases.push_back({"vbif missing", o, "display registers could not be mapped"}); }
  for (const Case& c : cases) {
    Board b(c.options);
    driver::DriverRegistry registry;
    register_qcom_display(registry);
    const PlatformDevice* node = b.bus.device(0);
    const driver::DriverRegistry::Match match = registry.match_platform(*node, 0);
    if (std::string(c.options.soc) == "msm8916") {
      CHECK(!match);   // an MDP5 SoC: not this unit's binding
      continue;
    }
    CHECK(match);
    if (!match) continue;
    driver::DriverBindContext context;
    context.services = b.services();
    context.platform_device = node;
    UniquePointer<driver::IDriverInstance> instance = match.description->create(context);
    CHECK(instance);
    if (!instance) continue;
    CHECK(!instance->start());
    printf("  %s: %s\n", c.what, instance->status());
    CHECK(std::string(instance->status()).compare(0, std::string(c.status_prefix).size(), c.status_prefix) == 0);
    CHECK(instance->display() == nullptr && !b.scanning() && b.lines.attached(kMdssIrq) == 0);
    CHECK(b.resources.all_off());
  }
  {
    // No platform bus or no time source: the factory refuses.
    Board b;
    driver::DriverRegistry registry;
    register_qcom_display(registry);
    driver::DriverBindContext context;
    context.services = b.services();
    context.services.platform = nullptr;
    context.platform_device = b.bus.device(0);
    CHECK(!registry.at(0)->create(context));
    context.services = b.services();
    context.services.time = nullptr;
    CHECK(!registry.at(0)->create(context));
  }
  {
    // No platform resource driver: every resource is left as the firmware set it, and the DisplayPort link clocks cannot be: the
    // instance starts (the DPU runs), the monitor is not shown, and the status says why.
    Board b;
    driver::DriverRegistry registry;
    register_qcom_display(registry);
    driver::DriverBindContext context;
    context.services = b.services();
    context.services.resources = nullptr;
    context.platform_device = b.bus.device(0);
    UniquePointer<driver::IDriverInstance> instance = registry.at(0)->create(context);
    CHECK(instance);
    if (instance) {
      const bool started = instance->start();
      printf("  without resources: %s (%s)\n", instance->status(), started ? "started" : "not started");
      CHECK(!b.scanning());
      instance->stop();
    }
  }
}

// ---- an MSM8998 board with HDMI only

namespace {

constexpr uint64_t k98Mdss = 0xc900000, k98Mdp = 0xc901000, k98Vbif = 0xc9b0000, k98Hdmi = 0xc9a0000;
constexpr uint64_t k98PhyBase[6] = {0xc9a0600, 0xc9a0a00, 0xc9a0c00, 0xc9a0e00, 0xc9a1000, 0xc9a0500};   // pll, l0..l3, phy
constexpr uint32_t k98Irq = 115, k98PhyPhandle = 11;

Bytes hdmi_edid() {
  Bytes e = monitor_edid();
  e.resize(256, 0);
  e[126] = 1;
  uint8_t sum = 0;
  for (uint32_t i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
  e[127] = static_cast<uint8_t>(0x100 - sum);
  const uint8_t cta[] = {0x02, 0x03, 4 + 6, 0x00, (3 << 5) | 5, 0x03, 0x0c, 0x00, 0x10, 0x00};
  for (uint32_t i = 0; i < sizeof cta; ++i) e[128 + i] = cta[i];
  sum = 0;
  for (uint32_t i = 128; i < 255; ++i) sum = static_cast<uint8_t>(sum + e[i]);
  e[255] = static_cast<uint8_t>(0x100 - sum);
  return e;
}

struct HdmiBoard {
  const Catalog& catalog = *find_catalog_by_soc("msm8998");
  EventLog log;
  FakeDriverTime time;
  DmaArena arena;
  FakeResourceControl resources{log};
  FakeInterruptLines lines;
  FakePlatformBus bus;
  RegisterModel mdss{"mdss", 0x1000};
  FakeQcomDisplayDpuModel dpu{catalog, time};
  FakeQcomDisplayHdmiBlock hdmi;
  RegisterModel phy{"phy", 0x100}, com{"com", 0x200};
  RegisterModel tx[4] = {{"tx0", 0x120}, {"tx1", 0x120}, {"tx2", 0x120}, {"tx3", 0x120}};
  uint32_t refused = 0;

  class Source final : public driver::IRegisterSpaceSource {
   public:
    explicit Source(HdmiBoard& b) : b_(b) {}
    driver::IRegisterSpace* open(uint64_t physical, uint64_t) override {
      driver::IRegisterSpace* space = nullptr;
      if (physical == k98Mdss) space = &b_.mdss;
      else if (physical == k98Mdp) space = &b_.dpu.mdp;
      else if (physical == k98Vbif) space = &b_.dpu.vbif;
      else if (physical == k98Hdmi) space = &b_.hdmi.regs;
      else if (physical == k98PhyBase[0]) space = &b_.com;
      else if (physical == k98PhyBase[5]) space = &b_.phy;
      for (uint32_t l = 0; l < 4; ++l)
        if (physical == k98PhyBase[1 + l]) space = &b_.tx[l];
      b_.refused += space == nullptr;
      return space;
    }

   private:
    HdmiBoard& b_;
  } source{*this};

  bool hdmi_pending() const {
    namespace hr = hdmi_reg::hdmi;
    return hdmi.pending || (hdmi.ddc.int_ctrl & hr::kDdcIntCtrlSwDoneInt) != 0;
  }

  explicit HdmiBoard(bool interrupts, const char* phy_compatible = "qcom,hdmi-phy-8998") {
    mdss.define(mdss_reg::kHwVersion).reset_value(0x30000000).read_only();
    mdss.define(mdss_reg::kHwIntrStatus).on_read([this](uint64_t) -> uint64_t {
      return (dpu.any_pending() ? 1u : 0u) | (hdmi_pending() ? 1u << 8 : 0u);
    });
    dpu.mdp.define(top_reg::kHwRevision).reset_value(0x30000000).read_only();
    // The 8998 PLL and PHY ready at once.
    com.define(hdmi_reg::hdmi_8998_phy_qserdes_com::kCReadyStatus).reset_value(1).read_only();
    phy.define(hdmi_reg::hdmi_8998_phy::kStatus).reset_value(1).read_only();
    hdmi.ddc.edid = hdmi_edid();
    hdmi.cable = true;
    lines.refuse_attach = !interrupts;
    if (interrupts) level_line();

    PlatformDevice m = FakePlatformBus::make("display-subsystem@c900000", "qcom,msm8998-mdss");
    FakePlatformBus::add_range(m, "mdss", k98Mdss, 0x1000);
    FakePlatformBus::add_interrupt(m, "", k98Irq);
    FakePlatformBus::add_reference(m, PlatformReferenceKind::PowerDomain, "", 1);
    for (const char* c : {"iface", "bus", "core"}) FakePlatformBus::add_reference(m, PlatformReferenceKind::Clock, c, 2);
    (void)bus.add(m);
    PlatformDevice d = FakePlatformBus::make("display-controller@c901000", "qcom,msm8998-dpu");
    FakePlatformBus::add_range(d, "mdp", k98Mdp, 0x8f000);
    FakePlatformBus::add_range(d, "vbif", k98Vbif, 0x1000);
    for (const char* c : {"bus", "iface", "core", "vsync"}) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, c, 2);
    (void)bus.add(d);
    PlatformDevice h = FakePlatformBus::make("hdmi-tx@c9a0000", "qcom,hdmi-tx-8998");
    FakePlatformBus::add_range(h, "core_physical", k98Hdmi, 0x5c4);
    FakePlatformBus::add_interrupt(h, "", 8);   // the MDSS child bit
    FakePlatformBus::add_reference(h, PlatformReferenceKind::Supply, "core-vdda", 3);
    for (const char* c : {"mdp_core", "iface", "core", "alt_iface", "extp"}) FakePlatformBus::add_reference(h, PlatformReferenceKind::Clock, c, 2);
    FakePlatformBus::add_reference(h, PlatformReferenceKind::Phy, "", k98PhyPhandle);
    (void)bus.add(h);
    PlatformDevice p = FakePlatformBus::make("hdmi-phy@c9a0500", phy_compatible);
    p.phandle = k98PhyPhandle;
    // In the binding's order but listed out of address order, so the names decide.
    static const char* const kNames[6] = {"hdmi_pll", "hdmi_tx_l0", "hdmi_tx_l1", "hdmi_tx_l2", "hdmi_tx_l3", "hdmi_phy"};
    for (uint32_t r = 0; r < 6; ++r) FakePlatformBus::add_range(p, kNames[r], k98PhyBase[r], r == 0 ? 0x200 : r == 5 ? 0x100 : 0x120);
    for (const char* sname : {"vddio", "vcca"}) FakePlatformBus::add_reference(p, PlatformReferenceKind::Supply, sname, 3);
    for (const char* c : {"iface", "ref", "xo"}) FakePlatformBus::add_reference(p, PlatformReferenceKind::Clock, c, 2);
    (void)bus.add(p);
  }

  static constexpr uint64_t kLineUs = 50;
  void level_line() {
    time.at(kLineUs, [this] {
      if (dpu.any_pending() || hdmi_pending()) (void)lines.raise(k98Irq);
      level_line();
    });
  }
  driver::DriverServices services() {
    driver::DriverServices s;
    s.allocator = &arena;
    s.register_spaces = &source;
    s.time = &time;
    s.interrupts = &lines;
    s.resources = &resources;
    s.platform = &bus;
    return s;
  }
  bool scanning() const { return dpu.timing_engine_on(catalog.find_intf_for(IntfType::Hdmi, 0)->id); }
};

}  // namespace

static void test_hdmi_board(bool interrupts) {
  HdmiBoard b(interrupts);
  driver::DriverRegistry registry;
  register_qcom_display(registry);
  {
    driver::DriverHost host(registry, b.services());
    const driver::DriverHost::Started started = host.start_platform_devices(b.bus);
    CHECK(started.matched == 1 && started.started == 1 && host.count() == 1);
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance != nullptr);
    if (!instance) return;
    printf("  HDMI status: %s\n", instance->status());
    CHECK(std::string(instance->status()) == "running" && b.refused == 0);
    IGraphicsProcessingUnit* gpu = instance->display();
    CHECK(gpu && gpu->width() == 1920 && gpu->height() == 1080 && b.scanning());
    CHECK(b.lines.attached(k98Irq) == (interrupts ? 1u : 0u));
    if (interrupts) CHECK(b.lines.raised(k98Irq) != 0 && b.lines.unhandled(k98Irq) == 0);
    // HDMI mode (the CTA HDMI block), the PHY locked at the TMDS rate, `extp` at it.
    namespace hr = hdmi_reg::hdmi;
    CHECK(b.hdmi.regs.peek(hr::kCtrl) == (hr::kCtrlEnable | hr::kCtrlHdmi));
    CHECK(b.phy.peek(hdmi_reg::hdmi_8998_phy::kPdCtl) == 1);
    const PlatformDevice* hdmi_node = b.bus.device(2);
    CHECK(hdmi_node && b.resources.rate(*hdmi_node, "extp") == 148'500'000);
    IMonitorSource* monitor = gpu ? gpu->monitor_source() : nullptr;
    ConnectorInfo info{};
    CHECK(monitor && monitor->connector_info(0, &info) && info.type == ConnectorType::Hdmi && std::string(info.name) == "HDMI-1");
    CHECK(instance->suspend() && !b.scanning());
    CHECK(instance->resume() && b.scanning() && gpu->width() == 1920);
    // Unplug through the hot-plug pin, seen on the next present after the service interval.
    b.hdmi.plug(false);
    if (interrupts) (void)b.lines.raise(k98Irq);
    b.time.advance(QcomDisplayDevice::kServiceIntervalUs + 1);
    gpu->present();
    CHECK(!b.scanning() && (b.hdmi.regs.peek(hr::kCtrl) & hr::kCtrlEnable) == 0);
    instance->stop();
    CHECK(instance->display() == nullptr && b.lines.attached(k98Irq) == 0);
  }
  CHECK(!b.scanning() && b.resources.unbalanced == 0);
  {
    // An HDMI PHY this unit does not know: refused, nothing left on.
    HdmiBoard u(interrupts, "qcom,hdmi-phy-9999");
    driver::DriverRegistry r2;
    register_qcom_display(r2);
    driver::DriverBindContext context;
    context.services = u.services();
    context.platform_device = u.bus.device(0);
    UniquePointer<driver::IDriverInstance> instance = r2.at(0)->create(context);
    CHECK(instance && !instance->start());
    if (instance) CHECK(std::string(instance->status()) == "HDMI PHY not known to this unit");
    CHECK(u.resources.all_off() && u.lines.attached(k98Irq) == 0);
  }
}

int main() {
  test_registry_entry();
  test_board(false);
  test_board(true);
  test_refusals();
  test_hdmi_board(false);
  test_hdmi_board(true);
  if (g_failed) {
    printf("QcomDisplayRegistrationTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("QcomDisplayRegistrationTest: all tests passed\n");
  return 0;
}
