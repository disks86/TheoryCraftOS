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

// The screen of the R300 unit (AMD/R300/AmdR300Screen) on register models: an R300 with a VGA monitor, a digital monitor on a DVI-I
// port (HPD and EDID) and an S-video port: the digital sink is lit first at the EDID's preferred 1280x1024 (the legacy CRTC on, its
// timing words and offset), the mode list (the detailed timing and the DMT modes of the established timings, every one accepted by the
// mode set's check), drawing into video memory, a mode change (the old buffer given back), IMonitorSource (names, EDID, modes, a
// display mode by size), the monitor pulled out (the screen moves to the VGA monitor), nothing connected, no memory, a TV found by load
// detection (800x600 on the TV DAC), and no EDID (the DMT modes); an RS690 with a DVI-D monitor through the AtomBIOS tables (the table
// order, the router's clock/data path switched, a refused switch leaving nothing allocated), the missing interpreter refused; the
// helpers (DMT modes, EDID modes, refresh, the legacy configuration).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdR300Atom.hpp"
#include "FakeAmdR300Chip.hpp"
#include "FakeAmdR300Display.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/DeviceProperties.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Screen.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomParams.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonBios.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;
namespace ar = hardware::amd_radeon;
namespace cmd = hardware::amd_radeon::atom::cmd;
namespace d = hardware::amd_radeon::atom::def;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

AmdR300Chip make(uint16_t id) {
  AmdR300Chip chip;
  if (!AmdR300Chip::identify(id, BusFacts{}, &chip)) CHECK(false);
  return chip;
}
constexpr uint16_t kR300 = 0x4144, kRs690 = 0x791E;
constexpr uint64_t kVram = 0xE0000000ull;
constexpr uint32_t kCrtcGenCntl = 0x0050, kCrtcHTotalDisp = 0x0200, kCrtcOffset = 0x0224, kFpGenCntl = 0x0284, kCrtcEn = 0x02000000;

FakeMc fake_mc(const AmdR300Chip& chip) {
  switch (chip.mc_space()) {
    case McSpace::R420: return FakeMc::R420;
    case McSpace::Rv515: return FakeMc::Rv515;
    case McSpace::Rs600: return FakeMc::Rs600;
    case McSpace::Rs400: return FakeMc::Rs400;
    case McSpace::Rs690: return FakeMc::Rs690;
    case McSpace::Mmio: return FakeMc::None;
  }
  return FakeMc::None;
}

class PropertyLines final : public IPropertySink {
 public:
  void add(StringView name, StringView value) override {
    lines.push_back(std::string(name.data(), name.size()) + "=" + std::string(value.data(), value.size()));
  }
  std::vector<std::string> lines;
};

ar::CombiosConnector combios(ar::ConnectorKind kind, uint32_t devices, ar::CombiosI2cBus ddc, ar::HpdPin hpd = ar::HpdPin::None) {
  ar::CombiosConnector c;
  c.kind = kind, c.devices = devices, c.ddc = ddc, c.hpd = hpd;
  return c;
}

struct LegacyRig {
  LegacyRig()
      : chip(make(kR300)), model("mmio", 0x10000), spaces(model, fake_mc(chip), chip.pcie_index_mask()), access(model, chip, time),
        irq(access), memory(kVram) {
    model.poke(0x0144, 0x00005A22);   // the watermark inputs (MEM_TIMING_CNTL, MEM_SDRAM_MODE_REG, MC_READ_CNTL_AB)
    model.poke(0x0158, 3u << 20);
    model.poke(0x017C, 1);
    const ar::AmdRadeonChip& rc = chip.radeon();
    ar::CombiosConnectors table;
    CHECK(table.add(combios(ar::ConnectorKind::Vga, ar::device::kCrt1, ar::AmdRadeonCombios::ddc_bus_of(rc, ar::DdcLine::Vga))));
    CHECK(table.add(combios(ar::ConnectorKind::DviI, ar::device::kCrt2 | ar::device::kDfp1, ar::AmdRadeonCombios::ddc_bus_of(rc, ar::DdcLine::Dvi),
                            ar::HpdPin::Hpd1)));
    CHECK(table.add(combios(ar::ConnectorKind::SVideo, ar::device::kTv1, ar::CombiosI2cBus{})));
    env.allocator = &arena;
    env.access = &access;
    env.irq = &irq;
    env.memory = &memory;
    env.atom = false;
    ar::apply_fallback_limits(rc, 12, &env.clocks.pixel);
    env.vram_start = kVram;
    env.bandwidth.priority = DisplayPriority::Normal;
    env.bandwidth.sclk_10khz = 32500, env.bandwidth.mclk_10khz = 27000, env.bandwidth.vram_width_bits = 128;
    env.legacy = screen_legacy_config(chip, nullptr, nullptr, false, ar::CombiosPanel{});
    CHECK(build_combios_connectors(chip, table, 0, 0, &env.connectors) && env.connectors.count == 3);
    env.buses = &buses;
    env.load = &load;
  }
  void plug_vga() {
    buses.present[0] = true;
    buses.bus[0].edid = make_edid(false, edid_1024x768(), kEst640x480);
  }
  void plug_dvi() {
    model.poke(kFpGenCntl, 1u << 8);
    buses.present[1] = true;
    buses.bus[1].edid = make_edid(true, edid_1280x1024(), kEst640x480, kEst1024x768);
  }
  void unplug_dvi() {
    model.poke(kFpGenCntl, 0);
    buses.bus[1].edid.clear();
  }
  AmdR300Chip chip;
  RegisterModel model;
  FakeAmdR300Spaces spaces;
  FakeDriverTime time;
  AmdR300Access access;
  AmdR300Irq irq;
  DmaArena arena{16ull << 20};
  FakeScanoutMemory memory;
  FakeDdcBuses buses;
  FakeLoadDetect load;
  ScreenEnvironment env;
};

int32_t find_mode(const AmdR300Screen& s, uint32_t w, uint32_t h) {
  for (uint32_t i = 0; i < s.mode_count(); ++i) {
    DisplayMode m;
    if (s.mode_info(i, &m) && m.width == w && m.height == h) return static_cast<int32_t>(i);
  }
  return -1;
}

void test_legacy_digital_first() {
  LegacyRig rig;
  rig.plug_vga();
  rig.plug_dvi();
  AmdR300Screen screen(rig.chip, rig.env);
  CHECK(screen.start() == ScreenStatus::Ok && screen.lit() && screen.lit_connector() == 1);
  CHECK(screen.connector_status(0) == DetectStatus::Connected && screen.connector_status(1) == DetectStatus::Connected);
  CHECK(screen.width() == 1280 && screen.height() == 1024);
  // The modes: the detailed timing (preferred) and the established 640x480 and 1024x768.
  CHECK(screen.mode_count() == 3 && find_mode(screen, 1280, 1024) == static_cast<int32_t>(screen.current_mode()));
  CHECK(find_mode(screen, 640, 480) >= 0 && find_mode(screen, 1024, 768) >= 0);
  const ScreenMode* m = screen.mode(screen.current_mode());
  CHECK(m != nullptr && m->preferred && m->timing.clock_khz == 108000 && m->refresh_millihz > 60000 && m->refresh_millihz < 60050);
  // The legacy CRTC is on, at the frame buffer (CRTC_OFFSET from DISPLAY_BASE_ADDR = VRAM start).
  CHECK((rig.model.peek(kCrtcGenCntl) & kCrtcEn) != 0);
  CHECK(rig.model.peek(kCrtcHTotalDisp) == ((1280u / 8 - 1) << 16 | (1688u / 8 - 1)));
  CHECK(screen.scanout_address() >= kVram && rig.model.peek(kCrtcOffset) == screen.scanout_address() - kVram);
  CHECK(rig.memory.live() == 1);
  // Drawing goes to the buffer: pixel (1, 0) of XRGB8888 in B, G, R order.
  screen.put_pixel(1, 0, 0x00112233);
  CHECK(rig.memory.byte(screen.scanout_address() + 4) == 0x33 && rig.memory.byte(screen.scanout_address() + 6) == 0x11);
  // The DVI-I took its digital half (TMDS), with the BIOS scratch CRTC bits; the analogue VGA is detected but dark.
  ConnectorInfo info;
  CHECK(screen.connector_info(1, &info) && info.connected && info.type == ConnectorType::Dvi && std::string(info.name) == "DVI-I-2");
  CHECK(screen.connector_info(0, &info) && std::string(info.name) == "VGA-1" && info.type == ConnectorType::Vga);
  CHECK(!screen.connector_info(3, &info));
  uint8_t edid[256];
  CHECK(screen.read_edid(1, ByteView(edid, sizeof(edid))) == 128 && edid[0x14] == 0x80);
  CHECK(screen.read_edid(2, ByteView(edid, sizeof(edid))) == 0);
  MonitorMode modes[8];
  CHECK(screen.device_modes(1, modes, 8) == 3 && screen.device_modes(0, modes, 8) == 0);
  CHECK(screen.mode_available(1, 1024, 768) && !screen.mode_available(1, 800, 600) && !screen.mode_available(0, 1024, 768));
  // A mode change: a new buffer lit, the old one given back.
  const uint64_t first = screen.scanout_address();
  CHECK(screen.set_display_mode(1, 1024, 768));
  CHECK(screen.width() == 1024 && screen.height() == 768 && rig.memory.live() == 1 && rig.memory.releases == 1);
  CHECK(screen.scanout_address() != first && rig.model.peek(kCrtcOffset) == screen.scanout_address() - kVram);
  CHECK(!screen.set_display_mode(1, 800, 600) && !screen.set_mode(9) && screen.width() == 1024);
  // Out of memory for the next mode: refused, the screen as it was.
  rig.memory.fail = true;
  CHECK(!screen.set_mode(static_cast<uint32_t>(find_mode(screen, 640, 480))) && screen.width() == 1024 && rig.memory.live() == 1);
  rig.memory.fail = false;
  PropertyLines props;
  screen.describe(props);
  CHECK(props.lines.size() == 4 && props.lines[0] == "Display=ok" && props.lines[1] == "Output=DVI-I-2");
  // Nothing changed: refresh reports no difference.
  CHECK(!screen.refresh_connectors());
  // The digital monitor pulled out: the screen moves to the VGA monitor (its EDID's 1024x768).
  rig.unplug_dvi();
  CHECK(screen.refresh_connectors());
  CHECK(screen.lit() && screen.lit_connector() == 0 && screen.width() == 1024 && screen.height() == 768);
  CHECK(screen.connector_status(1) == DetectStatus::Disconnected && rig.memory.live() == 1);
  screen.shutdown();
  CHECK(!screen.lit() && rig.memory.live() == 0 && rig.memory.bad_releases == 0);
  CHECK((rig.model.peek(kCrtcGenCntl) & kCrtcEn) == 0 || (rig.model.peek(0x03f8) & kCrtcEn) == 0);
}

void test_legacy_failures() {
  {
    LegacyRig rig;   // nothing connected
    AmdR300Screen screen(rig.chip, rig.env);
    CHECK(screen.start() == ScreenStatus::NoMonitor && !screen.lit() && screen.mode_count() == 0 && rig.memory.allocations == 0);
    // Plugged in later: a refresh lights it.
    rig.plug_vga();
    CHECK(screen.refresh_connectors() && screen.lit() && screen.lit_connector() == 0 && screen.status() == ScreenStatus::Ok);
  }
  {
    LegacyRig rig;
    rig.plug_vga();
    rig.memory.fail = true;
    AmdR300Screen screen(rig.chip, rig.env);
    CHECK(screen.start() == ScreenStatus::NoMemory && !screen.lit());
    CHECK(std::string(screen_status_name(screen.status())) == "no frame-buffer memory");
  }
  {
    LegacyRig rig;
    rig.env.memory = nullptr;
    AmdR300Screen screen(rig.chip, rig.env);
    CHECK(screen.start() == ScreenStatus::NoServices);
  }
  {
    LegacyRig rig;
    rig.env.connectors = ScreenConnectors();
    AmdR300Screen screen(rig.chip, rig.env);
    CHECK(screen.start() == ScreenStatus::NoConnectors);
  }
  {
    // A VGA monitor that answers on DDC without a readable EDID: the DMT modes up to 1024x768.
    LegacyRig rig;
    rig.buses.present[0] = true;
    rig.buses.bus[0].edid.assign(128, 0x55);
    AmdR300Screen screen(rig.chip, rig.env);
    CHECK(screen.start() == ScreenStatus::Ok && screen.lit_connector() == 0 && screen.mode_count() == 3);
    CHECK(screen.width() == 1024 && find_mode(screen, 640, 480) >= 0 && find_mode(screen, 800, 600) >= 0);
  }
  {
    // A TV found by load detection on the forced start-up probe: 800x600 on the TV DAC.
    LegacyRig rig;
    rig.load.devices[0] = ar::device::kTv1, rig.load.status[0] = DetectStatus::Connected;
    AmdR300Screen screen(rig.chip, rig.env);
    CHECK(screen.start() == ScreenStatus::Ok && screen.lit_connector() == 2 && screen.width() == 800 && screen.height() == 600);
    LegacyOutput out;
    CHECK(screen.legacy_mode_set() != nullptr && screen.legacy_mode_set()->output_of(screen.mode(0)->crtc, &out) && out == LegacyOutput::TvDacTv);
  }
}

// --- AVIVO

void add_tables(FakeAmdR300Atom& atom) {
  for (uint32_t t : {cmd::kEnableCRTC, cmd::kBlankCRTC, cmd::kUpdateCRTCDoubleBufferRegisters, cmd::kSetCRTCUsingDTDTiming,
                     cmd::kSetCRTCTiming, cmd::kSetCRTCOverScan, cmd::kEnableScaler, cmd::kSelectCRTCSource, cmd::kEnableYUV,
                     cmd::kDAC1EncoderControl, cmd::kDAC2EncoderControl, cmd::kTVEncoderControl, cmd::kTMDSAEncoderControl,
                     cmd::kLVTMAEncoderControl, cmd::kLVDSEncoderControl, cmd::kTMDSAOutputControl, cmd::kLVTMAOutputControl,
                     cmd::kDAC1OutputControl, cmd::kDAC2OutputControl, cmd::kTV1OutputControl, cmd::kCV1OutputControl,
                     cmd::kLCD1OutputControl, cmd::kEnableSpreadSpectrumOnPPLL})
    atom.add_table(t, 1, 1);
  atom.add_table(cmd::kSetPixelClock, 1, 2);
  atom.add_table(cmd::kDVOEncoderControl, 1, 2);
}

struct AvivoRig {
  AvivoRig()
      : chip(make(kRs690)), model("mmio", 0x10000), spaces(model, fake_mc(chip), chip.pcie_index_mask()), access(model, chip, time),
        irq(access), memory(0x10000000ull) {
    add_tables(atom);
    ScreenConnectors& list = env.connectors;
    list.count = 2;
    ScreenConnector& vga = list.items[0];
    vga.detect.kind = DetectKind::Vga, vga.detect.ddc = 0x11, vga.analog_devices = ar::device::kCrt1;
    vga.analog_encoder = d::kEncoderObjectIdInternalKldscpDac1, vga.detect.analog_encoder = vga.analog_encoder;
    vga.atom_connector = ar::AtomConnector::Vga, vga.connector_object_id = d::kConnectorObjectIdVga;
    ScreenConnector& dvi = list.items[1];
    dvi.detect.kind = DetectKind::DviD, dvi.detect.ddc = 0x12, dvi.detect.hpd = 0, dvi.digital_devices = ar::device::kDfp1;
    dvi.digital_encoder = d::kEncoderObjectIdInternalKldscpTmds1, dvi.detect.tmds_encoder = true;
    dvi.atom_connector = ar::AtomConnector::DviD, dvi.connector_object_id = d::kConnectorObjectIdSingleLinkDviD;
    env.allocator = &arena;
    env.access = &access;
    env.irq = &irq;
    env.memory = &memory;
    env.atom = true;
    env.runner = &atom;
    ar::apply_fallback_limits(chip.radeon(), 12, &env.clocks.pixel);
    env.vram_start = 0x10000000ull;
    env.bandwidth.priority = DisplayPriority::Normal;
    env.bandwidth.sclk_10khz = 40000, env.bandwidth.mclk_10khz = 40000;
    env.buses = &buses;
    env.load = &load;
  }
  bool called(uint32_t index) const {
    for (const auto& c : atom.calls()) if (c.index == index) return true;
    return false;
  }
  AmdR300Chip chip;
  RegisterModel model;
  FakeAmdR300Spaces spaces;
  FakeDriverTime time;
  AmdR300Access access;
  AmdR300Irq irq;
  DmaArena arena{16ull << 20};
  FakeScanoutMemory memory;
  FakeDdcBuses buses;
  FakeLoadDetect load;
  FakeAmdR300Atom atom;
  ScreenEnvironment env;
};

void test_avivo() {
  {
    AvivoRig rig;
    rig.model.poke(0x7D04, 1u << 1);   // HPD1 sense
    rig.buses.present[1] = true;
    rig.buses.bus[1].edid = make_edid(true, edid_1280x1024());
    AmdR300Screen screen(rig.chip, rig.env);
    CHECK(screen.start() == ScreenStatus::Ok && screen.lit_connector() == 1 && screen.width() == 1280 && screen.height() == 1024);
    CHECK(screen.avivo_mode_set() != nullptr && screen.avivo_mode_set()->active(screen.mode(screen.current_mode())->crtc));
    CHECK(rig.called(cmd::kSetPixelClock) && rig.called(cmd::kSetCRTCUsingDTDTiming) && rig.called(cmd::kTMDSAEncoderControl));
    CHECK(!rig.called(cmd::kDAC1EncoderControl));
    CHECK(rig.buses.clock_data_selects >= 1 && rig.buses.last_clock_data == 1);
    CHECK(rig.memory.live() == 1 && screen.connector_status(0) == DetectStatus::Disconnected);
    // The router refuses its clock/data path: a mode change is refused and nothing is left allocated by it.
    rig.buses.fail_clock_data = true;
    CHECK(!screen.set_mode(screen.current_mode()) && rig.memory.live() == 1 && screen.width() == 1280);
    rig.buses.fail_clock_data = false;
    screen.shutdown();
    CHECK(rig.memory.live() == 0);
  }
  {
    AvivoRig rig;
    rig.env.runner = nullptr;
    AmdR300Screen screen(rig.chip, rig.env);
    CHECK(screen.start() == ScreenStatus::NoServices);
  }
  {
    // A VGA monitor found only by load detection (DAC_LoadDetection through the fake): the DMT modes, the DAC's table.
    AvivoRig rig;
    rig.load.devices[0] = ar::device::kCrt1, rig.load.status[0] = DetectStatus::Connected;
    AmdR300Screen screen(rig.chip, rig.env);
    CHECK(screen.start() == ScreenStatus::Ok && screen.lit_connector() == 0 && screen.width() == 1024 && rig.called(cmd::kDAC1EncoderControl));
  }
}

void test_helpers() {
  LegacyDisplayMode m;
  CHECK(dmt_mode(800, 600, &m) && m.clock_khz == 40000 && m.htotal == 1056 && !m.hsync_negative);
  CHECK(dmt_mode(640, 480, &m) && m.hsync_negative && m.vtotal == 525 && !dmt_mode(1920, 1080, &m));
  CHECK(mode_refresh_millihz(m) == 59940);
  LegacyDisplayMode zero;
  CHECK(mode_refresh_millihz(zero) == 0);
  const std::vector<uint8_t> edid = make_edid(true, edid_1280x1024(), kEst640x480 | kEst800x600, kEst1024x768);
  ScreenMode modes[8];
  CHECK(edid_screen_modes(ConstByteView(edid.data(), edid.size()), ArrayView<ScreenMode>(modes, 8)) == 4);
  CHECK(modes[0].preferred && modes[0].timing.hdisplay == 1280 && modes[0].timing.hsync_start == 1328 && modes[0].timing.htotal == 1688);
  CHECK(!modes[0].timing.hsync_negative && modes[1].timing.clock_khz != 0 && !modes[1].preferred);
  CHECK(edid_screen_modes(ConstByteView(edid.data(), edid.size()), ArrayView<ScreenMode>(modes, 2)) == 2);
  // Truncated and bit-flipped EDIDs: no crash, never more modes than room.
  for (uint32_t n = 0; n < edid.size(); n += 7) {
    CHECK(edid_screen_modes(ConstByteView(edid.data(), n), ArrayView<ScreenMode>(modes, 8)) <= 8);
  }
  for (uint32_t bit = 0; bit < 128 * 8; bit += 13) {
    std::vector<uint8_t> flipped = edid;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CHECK(edid_screen_modes(ConstByteView(flipped.data(), flipped.size()), ArrayView<ScreenMode>(modes, 8)) <= 8);
  }
  const LegacyOutputConfig c = screen_legacy_config(make(kR300), nullptr, nullptr, false, ar::CombiosPanel{});
  CHECK(!c.pdac_from_bios && !c.has_panel && c.rmx == ar::RmxMode::None && c.tmds.entries[0].freq != 0);
  ar::CombiosPanel panel;
  panel.width = 1024, panel.height = 768;
  CHECK(screen_legacy_config(make(kR300), nullptr, nullptr, true, panel).rmx == ar::RmxMode::Full);
  for (uint32_t i = 0; i <= static_cast<uint32_t>(ScreenStatus::NotStarted); ++i) {
    CHECK(screen_status_name(static_cast<ScreenStatus>(i))[0] != '?');
  }
}

}  // namespace

int main() {
  test_helpers();
  test_legacy_digital_first();
  test_legacy_failures();
  test_avivo();
  if (g_failed != 0) {
    printf("AmdR300ScreenTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdR300ScreenTest: all passed\n");
  return 0;
}
