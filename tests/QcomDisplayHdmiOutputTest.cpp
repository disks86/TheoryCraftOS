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

// The HDMI output of a DPU SoC (DisplayMdpDpu.md 7.8, 12.5, 13.3; QcomDisplayHdmiOutput) against a register model of the HDMI block with
// a hot-plug pin and the DDC bus model (tests/FakeQcomDisplayHdmiDdcBus.hpp), and a PHY double: start (HPD supplies and clocks, the DDC
// engine), detect (cable, EDID, the CTA HDMI block deciding HDMI or DVI), the mode limits, enable in the order of 7.8 step 4 (`extp` at
// the TMDS rate, PHY, timing, AVI infoframe, HDMI_CTRL; the DVI sequence), disable (HDMI bit, 20 ms, `extp` off, PHY off), every failure
// undone, hot plug polled and delivered. Then the display device end to end on MSM8998 (QcomDisplayDevice over the DPU model of
// tests/FakeQcomDisplayBoard.hpp): the preferred mode shown on the HDMI INTF, IMonitorSource naming the connector HDMI-1, unplug and
// replug, a PHY that does not lock (the previous mode stays), suspend and resume.
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeQcomDisplayBoard.hpp"
#include "FakeQcomDisplayHdmiDdcBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiEdpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiOutput.hpp"

using namespace hardware::qcom_display;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeDriverTime;
using drivertest::FakePlatformBus;
using drivertest::FakeQcomDisplayDpuModel;
using drivertest::FakeQcomDisplayHdmiDdcBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;
using hardware::ConnectorInfo;
using hardware::ConnectorType;
using hardware::driver::PlatformDevice;
using hardware::driver::PlatformReferenceKind;
using Status = hardware::driver::ResourceStatus;
using Bytes = std::vector<uint8_t>;
namespace r = hdmi_reg::hdmi;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

class FakeHdmiPhy final : public HdmiPhy {
 public:
  FakeHdmiPhy(FakeDriverTime& time, FakeResourceControl& resources, const PlatformDevice& device, EventLog& log)
      : HdmiPhy(time, resources, device), log_(log) {}
  HdmiPhyError refuse = HdmiPhyError::None;   // the next power_on answers this, once
  uint64_t last_tmds_hz = 0;
  uint32_t ons = 0, offs = 0;
  HdmiPhyError power_on(uint64_t tmds_hz) override {
    log_.add("phy on " + std::to_string(tmds_hz));
    if (refuse != HdmiPhyError::None) {
      const HdmiPhyError e = refuse;
      refuse = HdmiPhyError::None;
      return e;
    }
    last_tmds_hz = tmds_hz;
    ++ons;
    powered_ = true;
    return HdmiPhyError::None;
  }
  void power_off() override {
    log_.add("phy off");
    ++offs;
    powered_ = false;
  }

 private:
  EventLog& log_;
};

void put_dtd(Bytes& e, uint32_t at, uint32_t pixel_khz, uint32_t ha, uint32_t hb, uint32_t ho, uint32_t hw, uint32_t va, uint32_t vb,
             uint32_t vo, uint32_t vw) {
  const uint32_t clock = pixel_khz / 10;
  e[at + 0] = clock & 0xff, e[at + 1] = clock >> 8;
  e[at + 2] = ha & 0xff, e[at + 3] = hb & 0xff, e[at + 4] = ((ha >> 8) << 4) | (hb >> 8);
  e[at + 5] = va & 0xff, e[at + 6] = vb & 0xff, e[at + 7] = ((va >> 8) << 4) | (vb >> 8);
  e[at + 8] = ho & 0xff, e[at + 9] = hw & 0xff, e[at + 10] = ((vo & 0xf) << 4) | (vw & 0xf);
  e[at + 11] = ((ho >> 8) << 6) | ((hw >> 8) << 4) | ((vo >> 4) << 2) | (vw >> 4);
  e[at + 17] = 0x1e;
}
void finish_block(Bytes& e, uint32_t block) {
  uint8_t sum = 0;
  for (uint32_t i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[block * 128 + i]);
  e[block * 128 + 127] = static_cast<uint8_t>(0x100 - sum);
}

// 1080p60 preferred, 720p60 and 1440p60 (241.5 MHz) in the base block; with `hdmi` a CTA block holding the HDMI vendor block and a
// 4K60 timing (594 MHz: beyond 340 MHz, never offered).
Bytes monitor_edid(bool hdmi) {
  Bytes e(hdmi ? 256 : 128, 0);
  const uint8_t header[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
  for (uint32_t i = 0; i < 8; ++i) e[i] = header[i];
  e[18] = 1, e[19] = 3, e[20] = 0x80;
  put_dtd(e, 54, 148'500, 1920, 280, 88, 44, 1080, 45, 4, 5);
  put_dtd(e, 72, 74'250, 1280, 370, 110, 40, 720, 30, 5, 5);
  put_dtd(e, 90, 241'500, 2560, 160, 48, 32, 1440, 41, 3, 5);
  e[108 + 3] = 0xfc;
  e[126] = hdmi ? 1 : 0;
  finish_block(e, 0);
  if (hdmi) {
    const uint8_t cta[] = {0x02, 0x03, 4 + 6, 0x00, (3 << 5) | 5, 0x03, 0x0c, 0x00, 0x10, 0x00};
    for (uint32_t i = 0; i < sizeof cta; ++i) e[128 + i] = cta[i];
    put_dtd(e, 128 + 10, 594'000, 3840, 560, 176, 88, 2160, 90, 8, 10);
    finish_block(e, 1);
  }
  return e;
}

PlatformDevice make_hdmi_node() {
  PlatformDevice d = FakePlatformBus::make("hdmi-tx@c9a0000", "qcom,hdmi-tx-8998");
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Supply, "core-vdda", 3);
  for (const char* c : {"mdp_core", "iface", "core", "alt_iface", "extp"}) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, c, 2);
  return d;
}
PlatformDevice make_phy_node() { return FakePlatformBus::make("hdmi-phy@c9a0500", "qcom,hdmi-phy-8998"); }

using HdmiBlock = drivertest::FakeQcomDisplayHdmiBlock;

struct Rig {
  EventLog log;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  PlatformDevice node = make_hdmi_node(), phy_node = make_phy_node();
  HdmiBlock hdmi{&log};
  FakeHdmiPhy phy{time, resources, phy_node, log};
  HdmiOutput output;
  explicit Rig(bool delivered = false) : output(hdmi.regs, phy, time, resources, node, HdmiFamily::Msm8x74, delivered) {}
};

OutputMode mode_of(uint32_t pixel_khz, uint32_t ha, uint32_t hb, uint32_t ho, uint32_t hw, uint32_t va, uint32_t vb, uint32_t vo, uint32_t vw) {
  Bytes e(18, 0);
  put_dtd(e, 0, pixel_khz, ha, hb, ho, hw, va, vb, vo, vw);
  OutputMode m{};
  (void)decode_detailed_timing(ConstByteView(e.data(), 18), &m);
  return m;
}

}  // namespace

static void test_start_detect() {
  Rig rig;
  CHECK(!rig.output.detect() && rig.output.enable(mode_of(148'500, 1920, 280, 88, 44, 1080, 45, 4, 5)) == DpOutputError::NotStarted);
  CHECK(rig.output.start() == DpOutputError::None && rig.output.started());
  // 7.8 steps 1 to 3: the HPD supply and clocks (not `extp`), USEC_REFTIMER, the hot-plug interrupt armed, HPD_CTRL, the DDC engine.
  CHECK(rig.resources.supply_count(rig.node, "core-vdda") == 1 && rig.resources.enable_count(rig.node, "iface") == 1);
  CHECK(rig.resources.enable_count(rig.node, "extp") == 0);
  CHECK(rig.hdmi.regs.writes_to(r::kUsecReftimer) == std::vector<uint64_t>({HdmiHpd::kUsecReftimer}));
  CHECK(!rig.hdmi.regs.writes_to(r::kDdcSpeed).empty());
  // No cable.
  CHECK(!rig.output.detect() && !rig.output.connected() && rig.output.edid().size() == 0);
  // An HDMI monitor: two EDID blocks, the HDMI vendor block found.
  rig.hdmi.ddc.edid = monitor_edid(true);
  rig.hdmi.cable = true;
  CHECK(rig.output.detect() && rig.output.connected() && rig.output.edid().size() == 256 && rig.output.hdmi_sink());
  CHECK(!rig.output.detect());   // nothing changed
  // A DVI monitor in its place (same cable state, other EDID): a change, and DVI.
  rig.hdmi.ddc.edid = monitor_edid(false);
  CHECK(rig.output.detect() && rig.output.edid().size() == 128 && !rig.output.hdmi_sink());
  // An EDID that cannot be read: connected, no EDID, driven as DVI.
  rig.hdmi.ddc.nack_addresses = {0x50};
  CHECK(rig.output.detect() && rig.output.connected() && rig.output.edid().size() == 0 && !rig.output.hdmi_sink());
  rig.hdmi.ddc.nack_addresses.clear();
  rig.output.stop();
  CHECK(!rig.output.started() && rig.resources.all_off() && !rig.output.connected());
  // A failing HPD clock: Clock, nothing left on.
  Rig bad;
  bad.resources.fail("clock_enable", "core", Status::Failed);
  CHECK(bad.output.start() == DpOutputError::Clock && !bad.output.started() && bad.resources.all_off());
  CHECK(std::string(bad.output.error_text(DpOutputError::Clock)) == "HDMI supply or clock failed");
}

static void test_mode_limits() {
  Rig rig;
  CHECK(rig.output.mode_fits(mode_of(148'500, 1920, 280, 88, 44, 1080, 45, 4, 5)));
  CHECK(rig.output.mode_fits(mode_of(25'175, 640, 160, 16, 96, 480, 45, 10, 2)));
  CHECK(rig.output.mode_fits(mode_of(241'500, 2560, 160, 48, 32, 1440, 41, 3, 5)));
  // 4K30 is within 340 MHz, but its ACTIVE_H end (htotal - hsync_start + hdisplay = 4224) does not fit the 12-bit field (12.5).
  CHECK(!rig.output.mode_fits(mode_of(297'000, 3840, 560, 176, 88, 2160, 90, 8, 10)));
  CHECK(!rig.output.mode_fits(mode_of(594'000, 3840, 560, 176, 88, 2160, 90, 8, 10)));   // above 340 MHz: needs scrambling
  CHECK(!rig.output.mode_fits(mode_of(13'500, 720, 138, 19, 62, 240, 22, 4, 3)));       // below the 25 MHz TMDS minimum
  OutputMode bad = mode_of(148'500, 1920, 280, 88, 44, 1080, 45, 4, 5);
  bad.timing.hsync_start = bad.timing.htotal + 1;   // the sync outside the line
  CHECK(!rig.output.mode_fits(bad));
  HdmiOutput capped(rig.hdmi.regs, rig.phy, rig.time, rig.resources, rig.node, HdmiFamily::Msm8x74, false, 165'000);
  CHECK(!capped.mode_fits(mode_of(241'500, 2560, 160, 48, 32, 1440, 41, 3, 5)) && capped.mode_fits(mode_of(148'500, 1920, 280, 88, 44, 1080, 45, 4, 5)));
}

static void test_enable_disable() {
  const OutputMode m1080 = mode_of(148'500, 1920, 280, 88, 44, 1080, 45, 4, 5);
  {
    // An HDMI sink: extp at the TMDS rate, the PHY, the timing, the AVI infoframe, HDMI_CTRL = ENABLE | HDMI.
    Rig rig;
    rig.hdmi.ddc.edid = monitor_edid(true);
    rig.hdmi.cable = true;
    CHECK(rig.output.start() == DpOutputError::None && rig.output.detect());
    rig.hdmi.regs.clear_log();
    CHECK(rig.output.enable(m1080) == DpOutputError::None && rig.output.streaming());
    CHECK(rig.resources.rate(rig.node, "extp") == 148'500'000 && rig.resources.enable_count(rig.node, "extp") == 1);
    CHECK(rig.phy.last_tmds_hz == 148'500'000 && rig.phy.powered());
    CHECK(rig.hdmi.regs.peek(r::kTotal) == ((1125u - 1) << 16 | (2200u - 1)));
    CHECK(rig.hdmi.regs.peek(r::kAviInfo) != 0 && (rig.hdmi.regs.peek(r::kInfoframeCtrl0) & r::kInfoframeCtrl0AviSend) != 0);
    CHECK(rig.hdmi.regs.writes_to(r::kCtrl) == std::vector<uint64_t>({r::kCtrlEnable | r::kCtrlHdmi}));
    // The order of 7.8 step 4: PHY before timing before HDMI_CTRL.
    CHECK(rig.log.in_order({"phy on 148500000", "hdmi w 0x2c0 0x4640897", "hdmi w 0x0 0x3"}));
    // Disable: nothing while the INTF runs, then the HDMI bit alone, 20 ms, extp off, PHY off.
    rig.output.begin_disable();
    CHECK(rig.output.streaming() && rig.phy.powered());
    rig.output.end_disable();
    CHECK(!rig.output.streaming() && !rig.phy.powered() && rig.resources.enable_count(rig.node, "extp") == 0);
    CHECK(rig.hdmi.regs.writes_to(r::kCtrl).back() == r::kCtrlHdmi && rig.log.in_order({"hdmi w 0x0 0x2", "delay 20000", "phy off"}));
    rig.output.end_disable();   // twice is harmless
    CHECK(rig.phy.offs == 1);
  }
  {
    // A DVI sink: no AVI infoframe, ENABLE | HDMI then ENABLE alone.
    Rig rig;
    rig.hdmi.ddc.edid = monitor_edid(false);
    rig.hdmi.cable = true;
    CHECK(rig.output.start() == DpOutputError::None && rig.output.detect() && !rig.output.hdmi_sink());
    rig.hdmi.regs.clear_log();
    CHECK(rig.output.enable(m1080) == DpOutputError::None);
    CHECK((rig.hdmi.regs.peek(r::kInfoframeCtrl0) & r::kInfoframeCtrl0AviSend) == 0);
    CHECK(rig.hdmi.regs.writes_to(r::kCtrl) == std::vector<uint64_t>({r::kCtrlEnable | r::kCtrlHdmi, r::kCtrlEnable}));
    // A second enable turns the first off before it starts.
    CHECK(rig.output.enable(mode_of(74'250, 1280, 370, 110, 40, 720, 30, 5, 5)) == DpOutputError::None && rig.phy.offs == 1 && rig.phy.ons == 2);
    rig.output.stop();
    CHECK(!rig.phy.powered() && rig.resources.all_off());
  }
  {
    // Failures: each undone.
    Rig rig;
    rig.hdmi.ddc.edid = monitor_edid(true);
    CHECK(rig.output.start() == DpOutputError::None);
    CHECK(rig.output.enable(m1080) == DpOutputError::NotConnected);
    rig.hdmi.cable = true;
    CHECK(rig.output.detect());
    CHECK(rig.output.enable(mode_of(594'000, 3840, 560, 176, 88, 2160, 90, 8, 10)) == DpOutputError::NoMode && rig.phy.ons == 0);
    rig.resources.fail("clock_enable", "extp", Status::Failed);
    CHECK(rig.output.enable(m1080) == DpOutputError::Clock && rig.phy.ons == 0 && rig.resources.enable_count(rig.node, "extp") == 0);
    rig.phy.refuse = HdmiPhyError::Timeout;
    CHECK(rig.output.enable(m1080) == DpOutputError::Phy && rig.output.phy_error() == HdmiPhyError::Timeout);
    CHECK(rig.resources.enable_count(rig.node, "extp") == 0 && !rig.output.streaming() && rig.hdmi.regs.writes_to(r::kCtrl).back() == r::kCtrlHdmi);
    rig.phy.refuse = HdmiPhyError::None;
    CHECK(rig.output.enable(m1080) == DpOutputError::None && rig.output.streaming());
    rig.output.stop();
    CHECK(rig.resources.all_off());
  }
}

static void test_hot_plug() {
  for (const bool delivered : {false, true}) {
    Rig rig(delivered);
    rig.hdmi.ddc.edid = monitor_edid(true);
    CHECK(rig.output.start() == DpOutputError::None);
    CHECK(!rig.output.service().connector_changed);   // no event
    rig.hdmi.plug(true);
    if (delivered) CHECK(rig.output.handle_interrupt());
    DpServiceResult s = rig.output.service();
    CHECK(s.connector_changed && rig.output.connected() && !rig.hdmi.pending);
    rig.hdmi.plug(false);
    if (delivered) CHECK(rig.output.handle_interrupt() && !rig.output.handle_interrupt());   // acknowledged once
    s = rig.output.service();
    CHECK(s.connector_changed && !rig.output.connected());
    rig.hdmi.plug(true);
    if (delivered) (void)rig.output.handle_interrupt();
    CHECK(rig.output.service().connector_changed && rig.output.connected());
    // Unplugged and plugged back between two looks of the thread: the interrupt saw the unplug, so it is a replug, reported though
    // the EDID is the same. (Polled, a bounce shorter than the service interval is not seen at all.)
    if (delivered) {
      rig.hdmi.plug(false);
      CHECK(rig.output.handle_interrupt());
      rig.hdmi.plug(true);
      CHECK(rig.output.handle_interrupt());
      s = rig.output.service();
      CHECK(s.connector_changed && rig.output.connected());
    }
  }
}

// ---- the display device on MSM8998

namespace {

struct Board {
  const Catalog& catalog = *find_catalog_by_soc("msm8998");
  EventLog log;
  FakeDriverTime time{&log};
  DmaArena arena;
  FakeResourceControl resources{log};
  PlatformDevice node = make_hdmi_node(), phy_node = make_phy_node(), mdss_node = FakePlatformBus::make("mdss@c900000", "qcom,msm8998-mdss");
  HdmiBlock hdmi;
  FakeHdmiPhy phy{time, resources, phy_node, log};
  HdmiOutput output{hdmi.regs, phy, time, resources, node, HdmiFamily::Msm8x74, false};
  FakeQcomDisplayDpuModel dpu{catalog, time};
  DpuInterrupts irqs{dpu.mdp, catalog};
  IrqEvents events;
  Top top{dpu.mdp, catalog};
  Vbif vbif{dpu.vbif, *catalog.vbif, time};
  ResourceManager rm{catalog};
  DpuScanout scanout{dpu.mdp, catalog, top, vbif, irqs, events, rm, time, false, 0, ScanoutBus{nullptr, &mdss_node, 412'500'000}};
  QcomDisplayDevice device{arena, output, scanout, time, 0, "Qualcomm HDMI"};

  explicit Board(bool monitor = true) {
    hdmi.ddc.edid = monitor_edid(true);
    hdmi.cable = monitor;
    irqs.reset();
  }
  bool scanning() const { return dpu.timing_engine_on(catalog.find_intf_for(IntfType::Hdmi, 0)->id); }
  void after_service_interval() { time.advance(QcomDisplayDevice::kServiceIntervalUs + 1); }
};

}  // namespace

static void test_device() {
  {
    Board b;
    CHECK(b.device.initialize() && b.device.showing());
    // Modes: 1080p60, 720p60, 2160p30 (the 594 MHz one is beyond 340 MHz) and the 640x480 fail-safe.
    CHECK(b.device.mode_count() == 4 && b.device.mode(0)->timing.hdisplay == 1920 && b.device.mode(3)->timing.hdisplay == 640);
    CHECK(b.device.width() == 1920 && b.device.height() == 1080 && b.scanning() && b.output.streaming());
    CHECK(b.scanout.intf_id() == b.catalog.find_intf_for(IntfType::Hdmi, 0)->id && b.phy.last_tmds_hz == 148'500'000);
    ConnectorInfo info{};
    CHECK(b.device.connector_info(0, &info) && info.connected && info.type == ConnectorType::Hdmi && std::string(info.name) == "HDMI-1");
    // A mode change.
    CHECK(b.device.set_display_mode(0, 1280, 720) && b.device.width() == 1280 && b.scanning() && b.phy.last_tmds_hz == 74'250'000);
    // A PHY that does not lock: the previous mode comes back.
    b.phy.refuse = HdmiPhyError::Timeout;
    CHECK(!b.device.set_display_mode(0, 1920, 1080) && b.device.last_error() == DeviceError::Output);
    CHECK(b.device.output_error() == DpOutputError::Phy && std::string(b.device.output_error_text()) == "HDMI PHY or PLL failed");
    b.phy.refuse = HdmiPhyError::None;
    CHECK(b.device.width() == 1280 && b.scanning());
    // Unplug through HPD, seen on the next present after the service interval.
    b.hdmi.plug(false);
    b.after_service_interval();
    b.device.present();
    CHECK(!b.scanning() && !b.device.showing() && !b.output.streaming() && b.device.mode_count() == 0);
    // Plugged again: the size shown before (the same monitor's list still has it).
    b.hdmi.plug(true);
    b.after_service_interval();
    b.device.present();
    CHECK(b.device.showing() && b.scanning() && b.device.width() == 1280);
    // Suspend and resume.
    CHECK(b.device.suspend() && !b.scanning() && !b.phy.powered());
    CHECK(b.device.resume() && b.scanning() && b.device.width() == 1280);
    b.device.shutdown();
    CHECK(!b.scanning() && !b.phy.powered());
  }
  {
    // Nothing connected at start: running, shown when it comes.
    Board b(false);
    CHECK(b.device.initialize() && !b.device.showing() && b.device.mode_count() == 0);
    b.hdmi.plug(true);
    b.after_service_interval();
    b.device.present();
    CHECK(b.device.showing() && b.scanning());
  }
}

int main() {
  test_start_detect();
  test_mode_limits();
  test_enable_disable();
  test_hot_plug();
  test_device();
  if (g_failed) { printf("QcomDisplayHdmiOutputTest: %d failed\n", g_failed); return 1; }
  printf("QcomDisplayHdmiOutputTest: all passed\n");
  return 0;
}
