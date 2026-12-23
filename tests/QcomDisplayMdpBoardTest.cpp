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

// The QcomDisplay unit's MDP5 and MDP4 bindings through the driver registry (QcomDisplayMdpInstance; DisplayMdpDpu.md 4.1 .. 4.3, 7.1,
// 7.3, 7.4, 14.1, 14.3):
//   - an MSM8974 board: the generic MDSS node (`qcom,mdss`) matched and nothing else, the MDP5 node and the HDMI transmitter found in
//     the wrapper's block, the 8x74 (28 nm) HDMI PHY through the transmitter's `phys` reference, MDP5 1.2 brought up (msm8x74), the
//     monitor shown on INTF3 at 1920x1080, the MDSS line attached with MDP (bit 0) and HDMI (bit 8) children, polling without the line,
//     suspend and resume, unplug, stop, start again, and nothing left on at the end;
//   - an APQ8064 board: the MDP4 node matched, its core clock set to the board limit of the SoC (266.667 MHz, found from another node's
//     compatible), the HDMI transmitter on its own line with the 8960 PHY, the picture on the DTV timing engine through RGB2 / OVLP1 /
//     DMA_E, interrupts and polling, suspend and resume, stop;
//   - refusals: an MDSS without an MDP5 node, an MDP5 board with only DSI panels, an MDP_HW_VERSION outside the catalog, an MDP4 board
//     without HDMI, an HDMI PHY this unit does not know; the board-clock lookup.
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeQcomDisplayHdmiDdcBus.hpp"
#include "FakeQcomDisplayMdp.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiEdpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdpInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdss.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayRegistration.hpp"

using namespace hardware;
using namespace hardware::qcom_display;
using namespace drivertest;
using hardware::driver::PlatformDevice;
using hardware::driver::PlatformReferenceKind;
using Bytes = std::vector<uint8_t>;
namespace hr = hardware::qcom_display::hdmi_reg::hdmi;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// A 1920x1080 monitor with the CTA HDMI block.
Bytes hdmi_edid() {
  Bytes e(256, 0);
  const uint8_t header[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
  for (uint32_t i = 0; i < 8; ++i) e[i] = header[i];
  e[18] = 1, e[19] = 4, e[20] = 0xa5;
  // 1080p60: 148.5 MHz, blanking 280 / 45, sync offset 88 / 4, width 44 / 5.
  const uint32_t at = 54, clock = 14850, ha = 1920, hb = 280, ho = 88, hw = 44, va = 1080, vb = 45, vo = 4, vw = 5;
  e[at + 0] = clock & 0xff, e[at + 1] = clock >> 8;
  e[at + 2] = ha & 0xff, e[at + 3] = hb & 0xff, e[at + 4] = ((ha >> 8) << 4) | (hb >> 8);
  e[at + 5] = va & 0xff, e[at + 6] = vb & 0xff, e[at + 7] = ((va >> 8) << 4) | (vb >> 8);
  e[at + 8] = ho & 0xff, e[at + 9] = hw & 0xff, e[at + 10] = ((vo & 0xf) << 4) | (vw & 0xf);
  e[at + 11] = ((ho >> 8) << 6) | ((hw >> 8) << 4) | ((vo >> 4) << 2) | (vw >> 4);
  e[at + 17] = 0x1e;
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

void add_hdmi_tx(FakePlatformBus& bus, const char* compatible, uint64_t base, uint32_t interrupt, uint32_t phy_phandle) {
  PlatformDevice h = FakePlatformBus::make("hdmi-tx", compatible);
  FakePlatformBus::add_range(h, "core_physical", base, 0x5c4);
  FakePlatformBus::add_interrupt(h, "", interrupt);
  FakePlatformBus::add_reference(h, PlatformReferenceKind::Supply, "core-vdda", 3);
  for (const char* c : {"mdp_core", "iface", "core", "alt_iface", "extp"}) FakePlatformBus::add_reference(h, PlatformReferenceKind::Clock, c, 2);
  FakePlatformBus::add_reference(h, PlatformReferenceKind::Phy, "", phy_phandle);
  (void)bus.add(h);
}

void add_hdmi_phy(FakePlatformBus& bus, const char* compatible, uint32_t phandle, uint64_t phy, uint64_t phy_bytes, uint64_t pll,
                  uint64_t pll_bytes) {
  PlatformDevice p = FakePlatformBus::make("hdmi-phy", compatible);
  p.phandle = phandle;
  FakePlatformBus::add_range(p, "hdmi_phy", phy, phy_bytes);
  FakePlatformBus::add_range(p, "hdmi_pll", pll, pll_bytes);
  for (const char* s : {"core-vdda", "vddio"}) FakePlatformBus::add_reference(p, PlatformReferenceKind::Supply, s, 3);
  for (const char* c : {"iface", "alt_iface", "slave_iface"}) FakePlatformBus::add_reference(p, PlatformReferenceKind::Clock, c, 2);
  (void)bus.add(p);
}

// ---- MSM8974: MDSS 1.x with MDP5 1.2 and the 28 nm HDMI PHY

constexpr uint64_t k74Mdss = 0xfd900000, k74Mdp = 0xfd900100, k74Hdmi = 0xfd922100, k74Phy = 0xfd922500, k74Pll = 0xfd922700;
constexpr uint32_t k74Irq = 104, k74PhyPhandle = 20;

struct Options74 {
  bool mdp5 = true, hdmi = true, interrupts = true;
  uint32_t mdp_version = 0x10020000;   // MDP5 1.2
  const char* phy = "qcom,hdmi-phy-8974";
};

struct Board74 {
  Options74 options;
  const Mdp5Config& config = *mdp5_config_for_minor(2);
  EventLog log;
  FakeDriverTime time;
  DmaArena arena;
  FakeResourceControl resources{log};
  FakeInterruptLines lines;
  FakePlatformBus bus;
  RegisterModel mdss{"mdss", 0x100};
  FakeQcomDisplayMdp5Model mdp{config, time};
  FakeQcomDisplayHdmiBlock hdmi;
  RegisterModel phy{"phy", 0x60}, pll{"pll", 0xc4};
  uint32_t refused = 0;

  class Source final : public driver::IRegisterSpaceSource {
   public:
    explicit Source(Board74& b) : b_(b) {}
    driver::IRegisterSpace* open(uint64_t physical, uint64_t) override {
      driver::IRegisterSpace* space = nullptr;
      if (physical == k74Mdss) space = &b_.mdss;
      else if (physical == k74Mdp) space = &b_.mdp.mdp;
      else if (physical == k74Hdmi) space = &b_.hdmi.regs;
      else if (physical == k74Phy) space = &b_.phy;
      else if (physical == k74Pll) space = &b_.pll;
      b_.refused += space == nullptr;
      return space;
    }

   private:
    Board74& b_;
  } source{*this};

  bool hdmi_pending() const { return hdmi.pending || (hdmi.ddc.int_ctrl & hr::kDdcIntCtrlSwDoneInt) != 0; }

  explicit Board74(const Options74& o) : options(o) {
    mdss.define(mdss_reg::kHwVersion).reset_value(0x10000000).read_only();
    mdss.define(mdss_reg::kHwIntrStatus).on_read([this](uint64_t) -> uint64_t {
      return (mdp.any_pending() ? 1u : 0u) | (hdmi_pending() ? 1u << 8 : 0u);
    });
    mdp.mdp.define(mdp_reg::mdp5::kHwVersion).reset_value(o.mdp_version).read_only();
    // The 28 nm PLL and PHY ready at once.
    pll.define(hdmi_reg::hdmi_28nm_phy_pll::kStatus).reset_value(1).read_only();
    phy.define(hdmi_reg::hdmi_8x74::kStatus).reset_value(1).read_only();
    hdmi.ddc.edid = hdmi_edid();
    hdmi.cable = true;
    lines.refuse_attach = !o.interrupts;
    if (o.interrupts) level_line();

    PlatformDevice m = FakePlatformBus::make("mdss@fd900000", "qcom,mdss");
    FakePlatformBus::add_range(m, "mdss_phys", k74Mdss, 0x100);
    FakePlatformBus::add_range(m, "vbif_phys", 0xfd924000, 0x1000);
    FakePlatformBus::add_interrupt(m, "", k74Irq);
    FakePlatformBus::add_reference(m, PlatformReferenceKind::PowerDomain, "", 1);
    for (const char* c : {"iface", "bus", "vsync"}) FakePlatformBus::add_reference(m, PlatformReferenceKind::Clock, c, 2);
    (void)bus.add(m);
    if (o.mdp5) {
      PlatformDevice d = FakePlatformBus::make("mdp@fd900100", "qcom,msm8974-mdp5");
      (void)d.compatible[d.compatible_count++].assign("qcom,mdp5");
      FakePlatformBus::add_range(d, "mdp_phys", k74Mdp, 0x22000);
      FakePlatformBus::add_interrupt(d, "", 0);   // the MDSS child bit
      for (const char* c : {"bus", "iface", "core", "vsync"}) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, c, 2);
      (void)bus.add(d);
    }
    // A DSI controller beside it (a panel this unit does not drive).
    PlatformDevice dsi = FakePlatformBus::make("dsi@fd922800", "qcom,mdss-dsi-ctrl");
    FakePlatformBus::add_range(dsi, "dsi_ctrl", 0xfd922800, 0x1f8);
    (void)bus.add(dsi);
    if (o.hdmi) {
      add_hdmi_tx(bus, "qcom,hdmi-tx-8974", k74Hdmi, 8, k74PhyPhandle);
      add_hdmi_phy(bus, o.phy, k74PhyPhandle, k74Phy, 0x60, k74Pll, 0xc4);
    }
  }

  static constexpr uint64_t kLineUs = 50;
  void level_line() {
    time.at(kLineUs, [this] {
      if (mdp.any_pending() || hdmi_pending()) (void)lines.raise(k74Irq);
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
  bool scanning() const { return mdp.timing_engine_on(3); }
};

// ---- APQ8064: MDP4 rev 2 with the 8960 HDMI PHY

constexpr uint64_t k64Mdp = 0x5100000, k64Hdmi = 0x4a00000, k64Phy = 0x4a00400, k64Pll = 0x4a00500;
constexpr uint32_t k64MdpIrq = 107, k64HdmiIrq = 111, k64PhyPhandle = 30;

struct Options64 {
  bool hdmi = true, interrupts = true, soc_node = true;
  const char* phy = "qcom,hdmi-phy-8960";
};

struct Board64 {
  Options64 options;
  EventLog log;
  FakeDriverTime time;
  DmaArena arena;
  FakeResourceControl resources{log};
  FakeInterruptLines lines;
  FakePlatformBus bus;
  FakeQcomDisplayMdp4Model mdp{time, 2};
  FakeQcomDisplayHdmiBlock hdmi;
  RegisterModel phy{"phy", 0x50}, pll{"pll", 0xa0};
  uint32_t refused = 0;

  class Source final : public driver::IRegisterSpaceSource {
   public:
    explicit Source(Board64& b) : b_(b) {}
    driver::IRegisterSpace* open(uint64_t physical, uint64_t) override {
      driver::IRegisterSpace* space = nullptr;
      if (physical == k64Mdp) space = &b_.mdp.mdp;
      else if (physical == k64Hdmi) space = &b_.hdmi.regs;
      else if (physical == k64Phy) space = &b_.phy;
      else if (physical == k64Pll) space = &b_.pll;
      b_.refused += space == nullptr;
      return space;
    }

   private:
    Board64& b_;
  } source{*this};

  bool hdmi_pending() const { return hdmi.pending || (hdmi.ddc.int_ctrl & hr::kDdcIntCtrlSwDoneInt) != 0; }

  explicit Board64(const Options64& o) : options(o) {
    pll.define(hdmi_reg::hdmi_8960_phy_pll::kStatus0).reset_value(hdmi_reg::hdmi_8960_phy_pll::kStatus0PllLock).read_only();
    hdmi.ddc.edid = hdmi_edid();
    hdmi.cable = true;
    lines.refuse_attach = !o.interrupts;
    if (o.interrupts) level_lines();

    if (o.soc_node) (void)bus.add(FakePlatformBus::make("pinctrl@800000", "qcom,apq8064-pinctrl"));
    PlatformDevice m = FakePlatformBus::make("mdp@5100000", "qcom,mdp4");
    FakePlatformBus::add_range(m, "", k64Mdp, 0xf0000);
    FakePlatformBus::add_interrupt(m, "", k64MdpIrq);
    for (const char* c : {"core_clk", "iface_clk", "bus_clk", "lut_clk"}) FakePlatformBus::add_reference(m, PlatformReferenceKind::Clock, c, 2);
    (void)bus.add(m);
    if (o.hdmi) {
      add_hdmi_tx(bus, "qcom,hdmi-tx-8960", k64Hdmi, k64HdmiIrq, k64PhyPhandle);
      add_hdmi_phy(bus, o.phy, k64PhyPhandle, k64Phy, 0x50, k64Pll, 0xa0);
    }
  }

  static constexpr uint64_t kLineUs = 50;
  void level_lines() {
    time.at(kLineUs, [this] {
      if (mdp.any_pending()) (void)lines.raise(k64MdpIrq);
      if (hdmi_pending()) (void)lines.raise(k64HdmiIrq);
      level_lines();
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
  const PlatformDevice& mdp_node() const { return *bus.device(options.soc_node ? 1 : 0); }
  bool scanning() const { return mdp.dtv_on(); }
};

// Creates the instance of the MDP description for `node` directly (a refusal is then visible as start() == false and its status).
template <class B>
UniquePointer<driver::IDriverInstance> create(B& b, uint32_t node) {
  driver::DriverRegistry registry;
  register_qcom_display(registry);
  driver::DriverBindContext context;
  context.services = b.services();
  context.platform_device = b.bus.device(node);
  return registry.at(1)->create(context);
}

}  // namespace

static void test_msm8974(bool interrupts) {
  Options74 o;
  o.interrupts = interrupts;
  Board74 b(o);
  driver::DriverRegistry registry;
  register_qcom_display(registry);
  {
    driver::DriverHost host(registry, b.services());
    const driver::DriverHost::Started started = host.start_platform_devices(b.bus);
    // Only the MDSS node is claimed: the MDP5 node, the DSI and HDMI controllers and the PHY are its children.
    CHECK(started.matched == 1 && started.started == 1 && host.count() == 1);
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance != nullptr);
    if (!instance) return;
    printf("  MSM8974 status: %s (%s)\n", instance->status(), instance->name());
    CHECK(std::string(instance->status()) == "running" && b.refused == 0);
    CHECK(std::string(instance->name()) == "Qualcomm MDP5 display");
    IGraphicsProcessingUnit* gpu = instance->display();
    CHECK(gpu && gpu->width() == 1920 && gpu->height() == 1080 && b.scanning());
    CHECK(b.lines.attached(k74Irq) == (interrupts ? 1u : 0u));
    if (interrupts) CHECK(b.lines.raised(k74Irq) != 0 && b.lines.unhandled(k74Irq) == 0);
    // MDP5 at its catalog clock; the HDMI transmitter in HDMI mode, `extp` at the TMDS rate.
    const PlatformDevice* mdp_node = b.bus.device(1);
    const PlatformDevice* hdmi_node = b.bus.device(3);
    CHECK(mdp_node && b.resources.rate(*mdp_node, "core") == 320'000'000);
    CHECK(b.hdmi.regs.peek(hr::kCtrl) == (hr::kCtrlEnable | hr::kCtrlHdmi));
    CHECK(hdmi_node && b.resources.rate(*hdmi_node, "extp") == 148'500'000);
    // The path: RGB0 on LM0 through CTL0 to INTF3 (HDMI).
    namespace r = mdp_reg::mdp5;
    CHECK(b.mdp.mdp.peek(b.config.mdp_base + r::kDispIntfSel) == mdp_reg::mdp5_intf_type::kIntfHdmi << 24);
    CHECK(b.mdp.mdp.peek(b.config.pipe_base(mdp_reg::mdp5_pipe::kSsppRgb0) + r::kPipeSrcImgSize) == 0x04380780);
    IMonitorSource* monitor = gpu ? gpu->monitor_source() : nullptr;
    ConnectorInfo info{};
    CHECK(monitor && monitor->connector_info(0, &info) && info.type == ConnectorType::Hdmi);
    CHECK(monitor && monitor->mode_available(0, 640, 480));
    if (gpu) {
      gpu->fill_rect(0, 0, 64, 64, 0x00ff00);
      gpu->present();
    }
    // Suspend: the display, MDP5 and the wrapper down; resume: the same mode again.
    CHECK(instance->suspend() && !b.scanning() && std::string(instance->status()) == "suspended");
    CHECK(instance->resume() && b.scanning() && gpu->width() == 1920);
    // Unplug through the hot-plug pin, seen on the next present after the service interval.
    b.hdmi.plug(false);
    if (interrupts) (void)b.lines.raise(k74Irq);
    b.time.advance(QcomDisplayDevice::kServiceIntervalUs + 1);
    gpu->present();
    CHECK(!b.scanning() && (b.hdmi.regs.peek(hr::kCtrl) & hr::kCtrlEnable) == 0);
    instance->stop();
    CHECK(instance->display() == nullptr && b.lines.attached(k74Irq) == 0 && std::string(instance->status()) == "stopped");
    // Started again with the monitor back.
    b.hdmi.plug(true);
    CHECK(instance->start() && instance->display() != nullptr && b.scanning());
  }
  CHECK(!b.scanning() && b.resources.unbalanced == 0 && b.resources.all_off());
}

static void test_apq8064(bool interrupts) {
  Options64 o;
  o.interrupts = interrupts;
  Board64 b(o);
  driver::DriverRegistry registry;
  register_qcom_display(registry);
  {
    driver::DriverHost host(registry, b.services());
    const driver::DriverHost::Started started = host.start_platform_devices(b.bus);
    CHECK(started.matched == 1 && started.started == 1 && host.count() == 1);
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance != nullptr);
    if (!instance) return;
    printf("  APQ8064 status: %s (%s)\n", instance->status(), instance->name());
    CHECK(std::string(instance->status()) == "running" && b.refused == 0);
    CHECK(std::string(instance->name()) == "Qualcomm MDP4 display");
    IGraphicsProcessingUnit* gpu = instance->display();
    CHECK(gpu && gpu->width() == 1920 && gpu->height() == 1080 && b.scanning());
    // The board limit of APQ8064 (4.3).
    CHECK(b.resources.rate(b.mdp_node(), "core_clk") == 266'666'667);
    CHECK(b.lines.attached(k64MdpIrq) == (interrupts ? 1u : 0u) && b.lines.attached(k64HdmiIrq) == (interrupts ? 1u : 0u));
    if (interrupts) CHECK(b.lines.raised(k64MdpIrq) != 0 && b.lines.unhandled(k64MdpIrq) == 0 && b.lines.unhandled(k64HdmiIrq) == 0);
    CHECK(b.hdmi.regs.peek(hr::kCtrl) == (hr::kCtrlEnable | hr::kCtrlHdmi));
    namespace r = mdp_reg::mdp4;
    CHECK(b.mdp.mdp.peek(r::kPipeSrcp0Base + 3 * r::kPipeStride) != 0);   // RGB2 fetches the frame buffer
    CHECK(b.mdp.mdp.peek(r::kIntrEnable) == mdp_reg::mdp4_irq::kExternalIntfUderrun);
    if (gpu) {
      gpu->fill_rect(0, 0, 64, 64, 0xff0000);
      gpu->present();
    }
    CHECK(instance->suspend() && !b.scanning() && std::string(instance->status()) == "suspended");
    CHECK(instance->resume() && b.scanning() && gpu->width() == 1920);
    b.hdmi.plug(false);
    if (interrupts) (void)b.lines.raise(k64HdmiIrq);
    b.time.advance(QcomDisplayDevice::kServiceIntervalUs + 1);
    gpu->present();
    CHECK(!b.scanning());
    instance->stop();
    CHECK(instance->display() == nullptr && b.lines.total_attached() == 0);
  }
  CHECK(!b.scanning() && b.resources.unbalanced == 0 && b.resources.all_off());
}

static void test_refusals() {
  {
    Options74 o;
    o.mdp5 = false;
    Board74 b(o);
    UniquePointer<driver::IDriverInstance> i = create(b, 0);
    CHECK(i && !i->start() && std::string(i->status()) == "no MDP5 node in the MDSS" && b.resources.all_off());
  }
  {
    Options74 o;
    o.hdmi = false;
    Board74 b(o);
    UniquePointer<driver::IDriverInstance> i = create(b, 0);
    CHECK(i && !i->start() && std::string(i->status()).rfind("no HDMI transmitter", 0) == 0 && b.resources.all_off());
  }
  {
    Options74 o;
    o.mdp_version = 0x10040000;   // MDP5 1.4: no configuration
    Board74 b(o);
    UniquePointer<driver::IDriverInstance> i = create(b, 0);
    CHECK(i && !i->start());
    if (i) printf("  refused: %s\n", i->status());
    CHECK(i && std::string(i->status()).rfind("MDP5 bring-up failed", 0) == 0 && b.resources.all_off() && b.lines.total_attached() == 0);
  }
  {
    Options74 o;
    o.phy = "qcom,hdmi-phy-9999";
    Board74 b(o);
    UniquePointer<driver::IDriverInstance> i = create(b, 0);
    CHECK(i && !i->start() && std::string(i->status()) == "HDMI PHY not known to this unit");
    CHECK(b.resources.all_off() && b.lines.total_attached() == 0 && b.resources.unbalanced == 0);
  }
  {
    Options64 o;
    o.hdmi = false;
    Board64 b(o);
    UniquePointer<driver::IDriverInstance> i = create(b, 1);
    CHECK(i && !i->start() && std::string(i->status()).rfind("no HDMI transmitter", 0) == 0 && b.resources.all_off());
  }
  {
    // A board whose SoC is not named anywhere: the core clock is left at its rate.
    Options64 o;
    o.soc_node = false;
    Board64 b(o);
    CHECK(mdp4_board_core_clock(b.bus) == 0);
    UniquePointer<driver::IDriverInstance> i = create(b, 0);
    CHECK(i && i->start() && b.resources.rate(b.mdp_node(), "core_clk") == 0);
    if (i) i->stop();
    CHECK(b.resources.all_off());
  }
  {
    FakePlatformBus bus;
    (void)bus.add(FakePlatformBus::make("soc", "qcom,msm8960"));
    CHECK(mdp4_board_core_clock(bus) == 200'000'000);
  }
}

int main() {
  test_msm8974(true);
  test_msm8974(false);
  test_apq8064(true);
  test_apq8064(false);
  test_refusals();
  if (g_failed) {
    printf("QcomDisplayMdpBoardTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("QcomDisplayMdpBoardTest: all tests passed\n");
  return 0;
}
