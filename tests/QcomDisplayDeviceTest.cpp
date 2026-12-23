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

// The display device end to end: a DisplayPort monitor behind the DP controller model (tests/FakeQcomDisplayDpSink.hpp, AUX and HPD),
// joined to the training sink (tests/FakeQcomDisplayDpLinkSink.hpp, DPCD and the LINK region), and the DPU model
// (tests/FakeQcomDisplayBoard.hpp) on SC7280. Covers start with and without a monitor, the modes from the EDID (base and CTA blocks)
// and the fail-safe mode, the sink woken with SET_POWER D0 and put in D3, the preferred mode shown on a framebuffer below 4 GiB,
// mode changes (one mixer and a MERGE_3D pair), refresh changes, present(), unplug and replug through HPD, IRQ_HPD with SINK_COUNT 0,
// training that fails (the previous mode stays), no EDID, suspend and resume, the panic path, and the IMonitorSource answers.
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeQcomDisplayBoard.hpp"
#include "FakeQcomDisplayDpLinkSink.hpp"
#include "FakeQcomDisplayDpSink.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpOutput.hpp"

using namespace hardware::qcom_display;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeDriverTime;
using drivertest::FakePlatformBus;
using drivertest::FakeQcomDisplayDpLinkSink;
using drivertest::FakeQcomDisplayDpSink;
using drivertest::FakeQcomDisplayDpuModel;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;
using hardware::ConnectorInfo;
using hardware::ConnectorType;
using hardware::MonitorMode;
using hardware::driver::PlatformDevice;
using hardware::driver::PlatformReferenceKind;
using Bytes = std::vector<uint8_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct FakePhy final : IDpPhy {
  bool on = false, refuse_init = false;
  uint32_t inits = 0, exits = 0;
  bool configure(const DpPhyLink&) override { return true; }
  bool power_on() override { return on = true; }
  void power_off() override { on = false; }
  bool set_levels(uint8_t, uint8_t) override { return true; }
};

struct FakeOutputPhy final : IDpOutputPhy {
  FakePhy phy;
  bool initialized = false;
  bool init() override {
    if (phy.refuse_init) return false;
    ++phy.inits;
    return initialized = true;
  }
  void exit() override {
    ++phy.exits;
    initialized = false;
  }
  IDpPhy& link_phy() override { return phy; }
  IDpAuxPhyCalibration* aux_calibration() override { return nullptr; }
};

struct Timing {
  uint32_t pixel_khz, hactive, hblank, hoffset, hwidth, vactive, vblank, voffset, vwidth;
};
void put_dtd(Bytes& edid, uint32_t at, const Timing& t) {
  const uint32_t clock = t.pixel_khz / 10;
  edid[at + 0] = clock & 0xff, edid[at + 1] = clock >> 8;
  edid[at + 2] = t.hactive & 0xff, edid[at + 3] = t.hblank & 0xff, edid[at + 4] = ((t.hactive >> 8) << 4) | (t.hblank >> 8);
  edid[at + 5] = t.vactive & 0xff, edid[at + 6] = t.vblank & 0xff, edid[at + 7] = ((t.vactive >> 8) << 4) | (t.vblank >> 8);
  edid[at + 8] = t.hoffset & 0xff, edid[at + 9] = t.hwidth & 0xff;
  edid[at + 10] = ((t.voffset & 0xf) << 4) | (t.vwidth & 0xf);
  edid[at + 11] = ((t.hoffset >> 8) << 6) | ((t.hwidth >> 8) << 4) | ((t.voffset >> 4) << 2) | (t.vwidth >> 4);
  edid[at + 17] = 0x1e;
}
void finish_block(Bytes& e, uint32_t block) {
  uint8_t sum = 0;
  for (uint32_t i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[block * 128 + i]);
  e[block * 128 + 127] = static_cast<uint8_t>(0x100 - sum);
}

constexpr Timing k1440p60{241'500, 2560, 160, 48, 32, 1440, 41, 3, 5};
constexpr Timing k1080p60{148'500, 1920, 280, 88, 44, 1080, 45, 4, 5};
constexpr Timing k1080p50{148'500, 1920, 720, 528, 44, 1080, 45, 4, 5};
constexpr Timing k2160p30{297'000, 3840, 560, 176, 88, 2160, 90, 8, 10};

Bytes monitor_edid() {
  Bytes e(256, 0);
  const uint8_t header[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
  for (uint32_t i = 0; i < 8; ++i) e[i] = header[i];
  e[18] = 1, e[19] = 4;   // EDID 1.4
  e[20] = 0xa5;           // digital, 8 bpc, DisplayPort
  put_dtd(e, 54, k1440p60);
  put_dtd(e, 72, k1080p60);
  e[90 + 3] = 0xfc;
  e[108 + 3] = 0xfd;
  e[126] = 1;
  finish_block(e, 0);
  e[128] = 0x02, e[129] = 0x03, e[130] = 4;
  put_dtd(e, 128 + 4, k2160p30);
  put_dtd(e, 128 + 22, k1080p50);
  finish_block(e, 1);
  return e;
}

PlatformDevice make_dp() {
  PlatformDevice d = FakePlatformBus::make("displayport-controller@ae90000", "qcom,sc7280-dp");
  for (const char* c : {"core_iface", "core_aux", "ctrl_link", "ctrl_link_iface", "stream_pixel"})
    FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, c, 2);
  return d;
}
PlatformDevice make_mdss() {
  PlatformDevice d = FakePlatformBus::make("display-subsystem@ae00000", "qcom,sc7280-mdss");
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Interconnect, "mdp0-mem", 3);
  return d;
}

struct Board {
  const Catalog& catalog = *find_catalog_by_soc("sc7280");
  EventLog log;
  FakeDriverTime time;
  DmaArena arena;
  FakeResourceControl resources{log};
  PlatformDevice dp_node = make_dp(), mdss_node = make_mdss();
  // The monitor and the controller.
  FakeQcomDisplayDpSink ctrl;
  FakeQcomDisplayDpLinkSink sink{time};
  RegisterModel p0{"p0", 0x400};
  FakeOutputPhy phy;
  DpController controller{ctrl.ahb, ctrl.aux, time, false};
  DpAux aux{controller, time, false};
  DpLink link{controller, aux, ctrl.ahb, sink.link, p0, time, phy.phy, resources, dp_node, false};
  DpOutput output;
  // The DPU.
  FakeQcomDisplayDpuModel dpu{catalog, time};
  DpuInterrupts irqs{dpu.mdp, catalog};
  IrqEvents events;
  Top top{dpu.mdp, catalog};
  Vbif vbif{dpu.vbif, *catalog.vbif, time};
  ResourceManager rm{catalog};
  DpuScanout scanout{dpu.mdp, catalog, top, vbif, irqs, events, rm, time, false, 0, ScanoutBus{&resources, &mdss_node, 506'666'667}};
  QcomDisplayDevice device;

  static DpLinkSettings settings() {
    DpLinkSettings s;
    s.source_lanes = 4;
    s.source_max_rate_khz = 810'000;
    return s;
  }
  explicit Board(bool monitor = true)
      : output(controller, aux, link, phy, resources, dp_node, time, false, settings(), true),
        device(arena, output, scanout, time, 0, "Qualcomm DisplayPort") {
    ctrl.native = &sink;
    sink.intr_status2 = &ctrl.status2;
    sink.set_caps(0x14, 0x1e, 4, true, true, true, true);
    sink.dpcd[0x200] = 1;   // SINK_COUNT
    ctrl.edid = monitor_edid();
    ctrl.hpd_state = monitor ? 2 : 0;
    irqs.reset();
  }
  uint8_t sink_power() const { return sink.dpcd[DpOutput::kSetPower] & DpOutput::kSetPowerMask; }
  bool scanning() const { return dpu.timing_engine_on(catalog.find_intf_for(IntfType::Dp, 0)->id); }
  void after_service_interval() { time.advance(QcomDisplayDevice::kServiceIntervalUs + 1); }
};

}  // namespace

static void test_monitor_at_start() {
  Board b;
  CHECK(b.device.initialize());
  CHECK(b.device.showing() && b.device.last_error() == DeviceError::None);
  // Modes: the EDID's four detailed timings (all fit HBR3 x4) and the fail-safe one; the preferred one (first) is shown.
  CHECK(b.device.mode_count() == 5);
  CHECK(b.device.mode(0)->preferred && b.device.mode(0)->timing.hdisplay == 2560 && b.device.current_mode() == 0);
  CHECK(b.device.mode(4)->timing.hdisplay == 640);
  CHECK(b.device.width() == 2560 && b.device.height() == 1440 && b.device.framebuffer_pitch() == 2560 * 4);
  CHECK(b.device.framebuffer_address() != 0 && b.device.framebuffer_address() + b.device.framebuffer().size() <= (1ull << 32));
  // The sink was woken (SET_POWER D0) and trained; the DPU runs the INTF of DP controller 0.
  CHECK(b.sink_power() == DpOutput::kSetPowerD0);
  CHECK(b.sink.lanes() != 0 && b.sink.rate_khz() != 0);
  CHECK(b.output.streaming() && b.scanning());

  // IMonitorSource.
  ConnectorInfo info{};
  CHECK(b.device.connector_info(0, &info) && info.connected && info.type == ConnectorType::DisplayPort);
  CHECK(std::string(info.name) == "DP-1" && info.preferred_width == 2560 && info.preferred_height == 1440);
  CHECK(!b.device.connector_info(1, &info));
  uint8_t edid[512] = {};
  CHECK(b.device.read_edid(0, ByteView(edid, sizeof(edid))) == 256 && edid[128] == 0x02);
  CHECK(b.device.read_edid(0, ByteView(edid, 100)) == 100);
  CHECK(b.device.read_edid(1, ByteView(edid, sizeof(edid))) == 0);
  MonitorMode modes[8];
  CHECK(b.device.device_modes(0, modes, 8) == 5 && modes[0].preferred && modes[0].refresh_millihz / 1000 == 59);
  CHECK(b.device.device_modes(0, modes, 2) == 2);
  CHECK(b.device.mode_available(0, 3840, 2160) && !b.device.mode_available(0, 1024, 768) && !b.device.mode_available(1, 2560, 1440));
  hardware::DisplayMode dm{};
  CHECK(b.device.mode_info(1, &dm) && dm.width == 1920 && dm.height == 1080 && !b.device.mode_info(9, &dm));

  // present(): the drawn rows are cleaned, nothing else happens within the service interval.
  b.device.fill_rect(10, 10, 20, 20, 0xffffff);
  const uint32_t flushes = b.dpu.flushes;
  b.device.present();
  CHECK(b.dpu.flushes == flushes);

  // A mode change to 1920x1080: a new framebuffer, the link retrained, the path set up again.
  CHECK(b.device.set_display_mode(0, 1920, 1080));
  CHECK(b.device.showing() && b.device.current_mode() == 1 && b.device.width() == 1920 && b.device.framebuffer_pitch() == 1920 * 4);
  CHECK(b.scanning() && b.output.streaming() && b.scanout.resources().mixers == 1);
  // The same size at 50 Hz: the framebuffer stays.
  const uint64_t fb = b.device.framebuffer_address();
  CHECK(b.device.set_refresh(0, 50'000) && b.device.current_mode() == 3 && b.device.framebuffer_address() == fb);
  CHECK(b.device.set_refresh(0, 60'000) && b.device.current_mode() == 1);
  // 3840x2160: two mixers.
  CHECK(b.device.set_display_mode(0, 3840, 2160) && b.scanout.resources().mixers == 2 && b.device.width() == 3840);
  CHECK(!b.device.set_display_mode(0, 1000, 1000) && b.device.last_error() == DeviceError::NoMode && b.device.width() == 3840);
  CHECK(!b.device.set_mode(17));
  CHECK(b.device.set_mode(4) && b.device.width() == 640);   // the fail-safe mode

  b.device.shutdown();
  CHECK(!b.scanning() && !b.output.streaming() && b.sink_power() == DpOutput::kSetPowerD3);
  CHECK(b.resources.enable_count(b.dp_node, "ctrl_link") == 0 && b.resources.enable_count(b.dp_node, "core_aux") == 0);
}

static void test_no_monitor_then_plug() {
  Board b(false);
  CHECK(b.device.initialize());   // nothing connected is not a failure
  CHECK(!b.device.showing() && b.device.mode_count() == 0 && !b.scanning());
  ConnectorInfo info{};
  CHECK(b.device.connector_info(0, &info) && !info.connected);
  CHECK(!b.device.set_mode(0));
  // Plug: HPD event, then the next present() after the service interval shows the preferred mode.
  b.ctrl.hpd_state = 2;
  b.ctrl.raise_hpd(dp_hpd_event::kPlug);
  b.device.present();   // the first service is due at once
  CHECK(b.device.showing() && b.device.width() == 2560 && b.scanning());
  // Unplug: the display goes down, no modes.
  b.ctrl.hpd_state = 0;
  b.ctrl.raise_hpd(dp_hpd_event::kUnplug);
  b.device.present();
  CHECK(b.device.showing());   // not yet: the interval has not passed
  b.after_service_interval();
  b.device.present();
  CHECK(!b.device.showing() && b.device.mode_count() == 0 && !b.scanning() && !b.output.streaming());
  // Replug.
  b.ctrl.hpd_state = 2;
  b.ctrl.raise_hpd(dp_hpd_event::kPlug);
  b.after_service_interval();
  b.device.present();
  CHECK(b.device.showing() && b.scanning());
  // IRQ_HPD with SINK_COUNT 0 (the monitor behind a dongle went away): down.
  b.sink.dpcd[0x200] = 0;
  b.ctrl.raise_hpd(dp_hpd_event::kIrqHpd);
  b.after_service_interval();
  b.device.service();
  CHECK(!b.device.showing() && !b.scanning());
}

static void test_failures() {
  {
    // Training never reaches channel equalisation: start fails honestly, nothing runs.
    Board b;
    for (auto& t : b.sink.targets) t.eq_never = true;
    CHECK(!b.device.initialize());
    CHECK(!b.device.showing() && b.device.last_error() == DeviceError::Output && !b.scanning());
    CHECK(b.device.output_error() == DpOutputError::Link);
    // A later mode change with a sink that trains works.
    for (auto& t : b.sink.targets) t.eq_never = false;
    CHECK(b.device.set_mode(1) && b.device.showing() && b.device.width() == 1920);
    // A refused mode keeps the previous one on screen.
    for (auto& t : b.sink.targets) t.eq_never = true;
    CHECK(!b.device.set_mode(0) && b.device.last_error() == DeviceError::Output);
    CHECK(b.device.width() == 1920 && b.device.current_mode() == 1);
  }
  {
    // The PHY does not initialise: the connector does not start.
    Board b;
    b.phy.phy.refuse_init = true;
    CHECK(!b.device.initialize() && b.device.last_error() == DeviceError::NotStarted && b.device.output_error() == DpOutputError::Phy);
    CHECK(!b.device.set_mode(0));
  }
  {
    // No EDID (I2C NACK): the fail-safe mode only.
    Board b;
    b.ctrl.edid.clear();
    CHECK(b.device.initialize() && b.device.showing() && b.device.mode_count() == 1 && b.device.width() == 640);
  }
  {
    // Out of DMA memory: the framebuffer allocation fails, nothing is shown.
    Board b;
    b.arena.fail_after(0);
    CHECK(!b.device.initialize() && b.device.last_error() == DeviceError::OutOfMemory && !b.scanning());
  }
  {
    // The DPU's first frame never completes: the link is taken down again.
    Board b;
    b.dpu.vsync_stopped = true;
    CHECK(!b.device.initialize() && b.device.last_error() == DeviceError::Scanout && b.device.scanout_error() == ScanoutError::Commit);
    CHECK(!b.scanning() && !b.output.streaming());
  }
  for (const DeviceError e : {DeviceError::None, DeviceError::NotStarted, DeviceError::NotConnected, DeviceError::NoMode,
                              DeviceError::OutOfMemory, DeviceError::Output, DeviceError::Scanout})
    CHECK(std::string(device_error_name(e)) != "unknown");
}

static void test_suspend_resume() {
  Board b;
  CHECK(b.device.initialize());
  CHECK(b.device.set_display_mode(0, 1920, 1080));
  CHECK(b.device.suspend());
  CHECK(!b.scanning() && !b.output.streaming() && b.sink_power() == DpOutput::kSetPowerD3);
  CHECK(!b.device.set_mode(0));   // nothing changes while suspended
  b.device.present();
  CHECK(!b.scanning());
  CHECK(b.device.resume());
  CHECK(b.device.showing() && b.scanning() && b.device.width() == 1920 && b.device.height() == 1080 && b.sink_power() == DpOutput::kSetPowerD0);
  // Resumed without the monitor: nothing shown, no failure; it comes back on the next plug.
  CHECK(b.device.suspend());
  b.ctrl.hpd_state = 0;
  CHECK(b.device.resume() && !b.device.showing());
}

static void test_panic() {
  Board b;
  CHECK(b.device.initialize());
  b.device.take_over_for_panic();
  b.ctrl.hpd_state = 0;
  b.ctrl.raise_hpd(dp_hpd_event::kUnplug);
  b.after_service_interval();
  b.device.fill_rect(0, 0, 8, 8, 0xff0000);
  b.device.present();   // the pixels are cleaned, no service runs
  CHECK(b.device.showing() && b.scanning());
}

int main() {
  test_monitor_at_start();
  test_no_monitor_then_plug();
  test_failures();
  test_suspend_resume();
  test_panic();
  if (g_failed) {
    printf("QcomDisplayDeviceTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("QcomDisplayDeviceTest: all tests passed\n");
  return 0;
}
