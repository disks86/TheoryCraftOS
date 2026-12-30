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

// The display of a GFX8 GPU as the desktop sees it: AmdPolarisModes (EDID detailed timings, CTA-861 extension timings, the DMT established
// timings; truncations and every single-bit flip) and AmdPolarisScreen (the IGraphicsProcessingUnit and IMonitorSource adapter over the
// display engine): the primary connector chosen and lit at the sink's preferred mode, the scan-out surface in VRAM (address, pitch),
// drawing copied to VRAM by present() (only what changed), mode changes and a failed one restored, connectors with their names, EDIDs and
// modes, hot plug through refresh_connectors(), moving the picture to another connector, the signal limits (DVI mode's 165 MHz, a DP
// sink's lanes), suspend / resume, a panel lit first with its EDID read under panel power, out of memory, and three threads. The board is
// tests/FakeAmdPolarisDisplayBoard.hpp, the monitors tests/FakeAmdPolarisSink.hpp, VRAM tests/FakeAmdPolarisVram.hpp.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdPolarisDisplayBoard.hpp"
#include "FakeAmdPolarisSink.hpp"
#include "FakeAmdPolarisVram.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisModes.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisScreen.hpp"

using namespace fakepolaris_display;
using fakepolaris::FakeAmdPolarisSink;
using fakepolaris::FakeAmdPolarisVram;
using ES = DisplayEngineStatus;
using amd_atom::AtomConnectorType;
namespace atomc = amd_atom::legacy;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// --- EDIDs, written from VESA E-EDID 1.4 and CTA-861 (not from the unit's code)

struct Dtd {
  uint32_t clock_khz;
  uint32_t h_active, h_blank, h_front, h_sync;
  uint32_t v_active, v_blank, v_front, v_sync;
  uint8_t flags = 0x1E;   // digital separate sync, both polarities positive
};

constexpr Dtd k1080p{148500, 1920, 280, 88, 44, 1080, 45, 4, 5};
constexpr Dtd k1280x1024{108000, 1280, 408, 48, 112, 1024, 42, 1, 3};
constexpr Dtd k720p{74250, 1280, 370, 110, 40, 720, 30, 5, 5};
constexpr Dtd k4k60{594000, 3840, 560, 176, 88, 2160, 90, 8, 10};
constexpr Dtd k1440p{241500, 2560, 160, 48, 32, 1440, 41, 3, 5, 0x1C};   // -h +v

void put_dtd(std::vector<uint8_t>& e, uint32_t at, const Dtd& d) {
  const uint32_t c = d.clock_khz / 10;
  e.at(at + 0) = static_cast<uint8_t>(c);
  e.at(at + 1) = static_cast<uint8_t>(c >> 8);
  e.at(at + 2) = static_cast<uint8_t>(d.h_active);
  e.at(at + 3) = static_cast<uint8_t>(d.h_blank);
  e.at(at + 4) = static_cast<uint8_t>(((d.h_active >> 8) << 4) | (d.h_blank >> 8));
  e.at(at + 5) = static_cast<uint8_t>(d.v_active);
  e.at(at + 6) = static_cast<uint8_t>(d.v_blank);
  e.at(at + 7) = static_cast<uint8_t>(((d.v_active >> 8) << 4) | (d.v_blank >> 8));
  e.at(at + 8) = static_cast<uint8_t>(d.h_front);
  e.at(at + 9) = static_cast<uint8_t>(d.h_sync);
  e.at(at + 10) = static_cast<uint8_t>(((d.v_front & 0xF) << 4) | (d.v_sync & 0xF));
  e.at(at + 11) = static_cast<uint8_t>(((d.h_front >> 8) << 6) | ((d.h_sync >> 8) << 4) | ((d.v_front >> 4) << 2) | (d.v_sync >> 4));
  e.at(at + 17) = d.flags;
}

void checksum(std::vector<uint8_t>& e) {
  for (size_t b = 0; b * 128 < e.size(); ++b) {
    uint8_t sum = 0;
    for (uint32_t i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[128 * b + i]);
    e[128 * b + 127] = static_cast<uint8_t>(0x100 - sum);
  }
}

// A base block with up to four descriptors (a display descriptor after them), the established-timing bytes, and optional CTA blocks
// each holding `cta` descriptors.
std::vector<uint8_t> edid_with(std::vector<Dtd> base, uint8_t est1 = 0, uint8_t est2 = 0, std::vector<std::vector<Dtd>> cta = {}) {
  std::vector<uint8_t> e(128 * (1 + cta.size()), 0);
  const uint8_t header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
  for (uint32_t i = 0; i < 8; ++i) e[i] = header[i];
  e[18] = 1;
  e[19] = 4;
  e[35] = est1;
  e[36] = est2;
  uint32_t slot = 0;
  for (const Dtd& d : base) put_dtd(e, 54 + 18 * slot++, d);
  if (slot < 4) {
    e[54 + 18 * slot + 3] = 0xFC;   // a monitor name descriptor
    e[54 + 18 * slot + 5] = 'P';
  }
  e[126] = static_cast<uint8_t>(cta.size());
  for (size_t b = 0; b < cta.size(); ++b) {
    const uint32_t at = static_cast<uint32_t>(128 * (b + 1));
    e[at] = 0x02;
    e[at + 1] = 3;
    e[at + 2] = 4;   // descriptors from byte 4
    for (size_t i = 0; i < cta[b].size(); ++i) put_dtd(e, at + 4 + 18 * static_cast<uint32_t>(i), cta[b][i]);
  }
  checksum(e);
  return e;
}

bool same(const DisplayOutputMode& m, const Dtd& d) {
  return m.pixel_clock_khz == d.clock_khz && m.timing.h_active == d.h_active && m.timing.h_total == d.h_active + d.h_blank &&
         m.timing.h_front_porch == d.h_front && m.timing.h_sync_width == d.h_sync && m.timing.v_active == d.v_active &&
         m.timing.v_total == d.v_active + d.v_blank && m.timing.v_front_porch == d.v_front && m.timing.v_sync_width == d.v_sync;
}

// --- modes

void test_descriptor() {
  std::vector<uint8_t> e(18, 0);
  put_dtd(e, 0, k1080p);
  DisplayOutputMode m;
  CHECK(edid_descriptor_mode(ConstByteView(e.data(), 18), &m));
  CHECK(same(m, k1080p));
  CHECK(!m.timing.h_sync_negative && !m.timing.v_sync_negative && !m.timing.interlaced);
  CHECK_EQ(mode_refresh_millihz(m), 60000);
  // Polarities: bit 1 horizontal, bit 2 vertical.
  put_dtd(e, 0, k1440p);
  CHECK(edid_descriptor_mode(ConstByteView(e.data(), 18), &m));
  CHECK(m.timing.h_sync_negative && !m.timing.v_sync_negative);
  CHECK(same(m, k1440p));
  // The high bits of every field (a 12-bit active, 10-bit porch / sync, 6-bit vertical porch / sync).
  const Dtd wide{300000, 0xABC, 0x3FF, 0x2F0, 0x10F, 0x9DE, 0x3F, 0x2A, 0x15};
  put_dtd(e, 0, wide);
  CHECK(edid_descriptor_mode(ConstByteView(e.data(), 18), &m));
  CHECK(same(m, wide));
  // Refusals: a display descriptor, interlaced, stereo, analog sync, a zero sync, porch + sync wider than the blank, no size, too short.
  const auto refused = [&](void (*edit)(std::vector<uint8_t>&)) {
    std::vector<uint8_t> d(18, 0);
    put_dtd(d, 0, k1080p);
    edit(d);
    DisplayOutputMode out;
    return !edid_descriptor_mode(ConstByteView(d.data(), 18), &out);
  };
  CHECK(refused([](std::vector<uint8_t>& d) { d[0] = 0; d[1] = 0; }));
  CHECK(refused([](std::vector<uint8_t>& d) { d[17] |= 0x80; }));
  CHECK(refused([](std::vector<uint8_t>& d) { d[17] |= 0x20; }));
  CHECK(refused([](std::vector<uint8_t>& d) { d[17] |= 0x01; d[17] |= 0x40; }));
  CHECK(refused([](std::vector<uint8_t>& d) { d[17] &= static_cast<uint8_t>(~0x08); }));   // digital composite
  CHECK(refused([](std::vector<uint8_t>& d) { d[17] &= static_cast<uint8_t>(~0x18); }));   // analog composite
  CHECK(refused([](std::vector<uint8_t>& d) { d[9] = 0; d[11] &= 0xCF; }));
  CHECK(refused([](std::vector<uint8_t>& d) { d[10] &= 0xF0; d[11] &= 0xFC; }));
  CHECK(refused([](std::vector<uint8_t>& d) { d[8] = 250; }));                             // 250 + 44 > 280
  CHECK(refused([](std::vector<uint8_t>& d) { d[10] = static_cast<uint8_t>((15 << 4) | 15); d[11] |= 0x0F; }));   // 63 + 63 > 45
  CHECK(refused([](std::vector<uint8_t>& d) { d[2] = 0; d[4] &= 0x0F; }));
  CHECK(refused([](std::vector<uint8_t>& d) { d[5] = 0; d[7] &= 0x0F; }));
  CHECK(!edid_descriptor_mode(ConstByteView(e.data(), 17), &m));
  CHECK(!edid_descriptor_mode(ConstByteView(e.data(), 18), nullptr));
  // The DMT modes.
  const DisplayOutputMode vga = dmt_mode(DmtMode::Vga640x480At60);
  CHECK(vga.pixel_clock_khz == 25175 && vga.timing.h_total == 800 && vga.timing.v_total == 525 && vga.timing.h_sync_negative);
  CHECK_EQ(mode_refresh_millihz(vga), 59940);
  const DisplayOutputMode svga = dmt_mode(DmtMode::Svga800x600At60);
  CHECK(svga.timing.h_active == 800 && svga.timing.v_total == 628 && !svga.timing.v_sync_negative);
  CHECK_EQ(mode_refresh_millihz(svga), 60317);
  const DisplayOutputMode xga = dmt_mode(DmtMode::Xga1024x768At60);
  CHECK(xga.pixel_clock_khz == 65000 && xga.timing.h_front_porch == 24 && xga.timing.v_sync_width == 6);
  CHECK_EQ(mode_refresh_millihz(xga), 60004);
  CHECK_EQ(mode_refresh_millihz(DisplayOutputMode()), 0);
}

void test_edid_modes() {
  // Base: 1080p (preferred), 1280x1024; established 640x480, 800x600, 1024x768; CTA: 720p and 1080p again.
  const std::vector<uint8_t> e = edid_with({k1080p, k1280x1024}, 0x21, 0x08, {{k720p, k1080p}});
  DisplayOutputMode modes[16];
  bool preferred = false;
  const uint32_t n = edid_modes(ConstByteView(e.data(), e.size()), ArrayView<DisplayOutputMode>(modes, 16), &preferred);
  CHECK_EQ(n, 6);
  CHECK(preferred);
  CHECK(same(modes[0], k1080p));
  CHECK(same(modes[1], k1280x1024));
  CHECK(same(modes[2], k720p));
  CHECK_EQ(modes[3].timing.h_active, 640);
  CHECK_EQ(modes[4].timing.h_active, 800);
  CHECK_EQ(modes[5].timing.h_active, 1024);
  // The capacity bounds the list.
  CHECK_EQ(edid_modes(ConstByteView(e.data(), e.size()), ArrayView<DisplayOutputMode>(modes, 2), nullptr), 2);
  CHECK_EQ(edid_modes(ConstByteView(e.data(), e.size()), ArrayView<DisplayOutputMode>(), &preferred), 0);
  CHECK(!preferred);
  // A first slot that is no timing: nothing is preferred.
  const std::vector<uint8_t> late = [] {
    std::vector<uint8_t> v = edid_with({}, 0, 0);
    put_dtd(v, 72, k720p);
    checksum(v);
    return v;
  }();
  CHECK_EQ(edid_modes(ConstByteView(late.data(), late.size()), ArrayView<DisplayOutputMode>(modes, 16), &preferred), 1);
  CHECK(!preferred);
  CHECK(same(modes[0], k720p));
  // No header: nothing.
  std::vector<uint8_t> bad = e;
  bad[3] = 0;
  CHECK_EQ(edid_modes(ConstByteView(bad.data(), bad.size()), ArrayView<DisplayOutputMode>(modes, 16), nullptr), 0);
  // A CTA block whose descriptor offset is 0 has none; one that is not CTA is skipped.
  std::vector<uint8_t> none = e;
  none[128 + 2] = 0;
  CHECK_EQ(edid_modes(ConstByteView(none.data(), none.size()), ArrayView<DisplayOutputMode>(modes, 16), nullptr), 5);
  none = e;
  none[128] = 0x70;   // DisplayID
  CHECK_EQ(edid_modes(ConstByteView(none.data(), none.size()), ArrayView<DisplayOutputMode>(modes, 16), nullptr), 5);
  // Truncations: below a block nothing, a cut extension is skipped, the whole of it gives everything.
  for (size_t len = 0; len <= e.size(); ++len) {
    const uint32_t got = edid_modes(ConstByteView(e.data(), len), ArrayView<DisplayOutputMode>(modes, 16), nullptr);
    CHECK_EQ(got, len < 128 ? 0u : len < 256 ? 5u : 6u);
  }
  // Every single-bit flip: every mode returned is a consistent timing, and no read leaves the bytes (ASan).
  for (size_t bit = 0; bit < e.size() * 8; ++bit) {
    std::vector<uint8_t> f = e;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const uint32_t got = edid_modes(ConstByteView(f.data(), f.size()), ArrayView<DisplayOutputMode>(modes, 16), nullptr);
    CHECK(got <= 16);
    for (uint32_t i = 0; i < got; ++i) {
      const disp::AmdDceTiming& t = modes[i].timing;
      CHECK(t.h_active != 0 && t.v_active != 0 && t.h_sync_width != 0 && t.v_sync_width != 0);
      CHECK(t.h_front_porch + t.h_sync_width <= t.h_total - t.h_active);
      CHECK(t.v_front_porch + t.v_sync_width <= t.v_total - t.v_active);
      for (uint32_t j = 0; j < i; ++j) CHECK(!(modes[j].timing.h_active == t.h_active && modes[j].timing.v_active == t.v_active));
    }
  }
}

void test_helpers() {
  CHECK_EQ(scanout_pitch(1920), 1920);
  CHECK_EQ(scanout_pitch(1366), 1408);
  CHECK_EQ(scanout_pitch(1), 64);
  CHECK_EQ(scanout_pitch(0xFFFFFFFFu), 0);
  amd_atom::AtomScratchPlan plan;
  CHECK_EQ(scanout_area_bytes(0xFF00000, nullptr), 0xFF00000);
  plan.reservation_count = 2;
  plan.reservations[0] = {0xFF80000, 0x10000};   // above the kernel block: no effect
  plan.reservations[1] = {0x8000000, 0x100000};  // below it: the area ends there
  CHECK_EQ(scanout_area_bytes(0xFF00000, &plan), 0x8000000);
  plan.reservations[1].bytes = 0;
  CHECK_EQ(scanout_area_bytes(0xFF00000, &plan), 0xFF00000);
  CHECK(screen_connector_type(AtomConnectorType::DisplayPort) == ConnectorType::DisplayPort);
  CHECK(screen_connector_type(AtomConnectorType::Edp) == ConnectorType::Internal);
  CHECK(screen_connector_type(AtomConnectorType::Lvds) == ConnectorType::Internal);
  CHECK(screen_connector_type(AtomConnectorType::HdmiB) == ConnectorType::Hdmi);
  CHECK(screen_connector_type(AtomConnectorType::DviI) == ConnectorType::Dvi);
  CHECK(screen_connector_type(AtomConnectorType::Vga) == ConnectorType::Vga);
  CHECK(screen_connector_type(AtomConnectorType::Svideo) == ConnectorType::Unknown);
}

// --- the screen

constexpr uint64_t kMc = 0xF400000000ull;
constexpr uint64_t kVramBytes = 64ull << 20;

ScreenMemory memory_of(uint64_t bytes = kVramBytes) {
  ScreenMemory m;
  m.bytes = bytes;
  m.mc_address = kMc;
  m.bus_address = 0xE0000000ull;
  m.vram_bytes = 8ull << 30;
  m.has_pci = true;
  m.pci = PciAddress{3, 0, 0};
  return m;
}

// A DP 1.2 receiver (HBR2, four lanes) that trains at once.
void dp_receiver(FakeAmdPolarisSink& sink) {
  sink.set_receiver(0x12, 0x14, 0x84);
  sink.training = true;
  sink.needed_swing = 0;
}

// The HPD sense of a pin (DC_HPD_INT_STATUS.DC_HPD_SENSE, debounced).
void plug(Rig& rig, uint32_t pin, bool on) { rig.set(R::DcHpdIntStatus, pin, on ? 1u << 4 : 0u); }

struct Screen {
  explicit Screen(const Board& board = standard_board(), Chip chip = Chip::Polaris10, uint64_t area = kVramBytes)
      : rig(board, chip), vram(kVramBytes), screen(rig.allocator, rig.engine, vram, memory_of(area), "AMD Polaris 10") {
    rig.engine.set_channel_tables(&sink);
  }
  bool start() { return rig.open() && rig.engine.start() == ES::Done; }
  uint32_t pixel(uint32_t x, uint32_t y, uint32_t pitch) { return static_cast<uint32_t>(vram.read((uint64_t{y} * pitch + x) * 4, 4)); }
  Rig rig;
  FakeAmdPolarisSink sink;
  FakeAmdPolarisVram vram;
  AmdPolarisScreen screen;
};

void test_nothing_connected() {
  Screen s;
  CHECK(!s.screen.initialize());   // the engine is not started
  CHECK(s.screen.last_status() == ES::NotStarted);
  CHECK(s.start());
  CHECK(!s.screen.initialize());
  CHECK(s.screen.last_status() == ES::NoDisplay);
  CHECK(!s.screen.lit());
  CHECK_EQ(s.screen.mode_count(), 0);
  CHECK_EQ(s.screen.width(), 0);
  CHECK_EQ(s.screen.primary_connector(), kMaxDisplayConnectors);
  DisplayMode m;
  CHECK(!s.screen.mode_info(0, &m));
  CHECK(!s.screen.set_mode(0));
  uint64_t base = 0, bytes = 0;
  CHECK(!s.screen.framebuffer_range(&base, &bytes));
  PciAddress pci;
  CHECK(s.screen.pci_location(&pci) && pci.bus == 3);
  uint64_t total = 0, used = 0;
  CHECK(s.screen.video_memory(&total, &used) && total == (8ull << 30) && used == 0);
  // Connectors are listed all the same: DP, HDMI, DVI (the DAC and bridge paths are not the unit's).
  CHECK_EQ(s.screen.connector_count(), 3);
  ConnectorInfo info;
  CHECK(s.screen.connector_info(0, &info) && !info.connected && info.type == ConnectorType::DisplayPort);
  CHECK(strcmp(info.name, "DP-1") == 0);
  CHECK(s.screen.connector_info(1, &info) && info.type == ConnectorType::Hdmi && strcmp(info.name, "HDMI-1") == 0);
  CHECK(s.screen.connector_info(2, &info) && info.type == ConnectorType::Dvi && strcmp(info.name, "DVI-1") == 0);
  CHECK(!s.screen.connector_info(3, &info));
  CHECK(!s.screen.connector_info(0, nullptr));
  uint8_t edid[256];
  CHECK_EQ(s.screen.read_edid(0, ByteView(edid, 256)), 0);
  CHECK_EQ(s.vram.writes(), 0);
  CHECK(s.screen.monitor_source() == &s.screen);
  CHECK(!s.screen.supports_multiple_displays());
}

void test_dp_light_and_draw() {
  Screen s;
  dp_receiver(s.sink);
  s.sink.edid = edid_with({k1080p, k1280x1024}, 0x21, 0x08, {{k720p}});
  CHECK(s.start());
  plug(s.rig, 0, true);
  CHECK(s.screen.initialize());
  CHECK(s.screen.initialize());   // lit already: nothing happens
  CHECK(s.screen.lit());
  CHECK_EQ(s.screen.primary_connector(), 0);
  CHECK_EQ(s.screen.width(), 1920);
  CHECK_EQ(s.screen.height(), 1080);
  CHECK_EQ(s.screen.current_mode(), 0);
  CHECK_EQ(s.screen.mode_count(), 6);
  DisplayMode m;
  CHECK(s.screen.mode_info(2, &m) && m.width == 1280 && m.height == 720);
  CHECK(!s.screen.mode_info(6, &m));
  // The output: CRTC 0, DP; the surface at the MC address of the area, 1920 pixels a row.
  DisplayOutputState state;
  CHECK(s.rig.engine.output_state(0, &state) == ES::Done && state.active && state.crtc == 0 && state.signal == OutputSignal::DisplayPort);
  CHECK_EQ(state.pixel_clock_khz, 148500);
  CHECK_EQ(s.rig.at(R::GrphPrimarySurfaceAddress, 0) & ~0xFFu, static_cast<uint32_t>(kMc));
  CHECK_EQ(s.rig.at(R::GrphPrimarySurfaceAddressHigh, 0), static_cast<uint32_t>(kMc >> 32));
  CHECK_EQ(s.rig.at(R::GrphPitch, 0), 1920);
  CHECK_EQ(s.rig.at(R::GrphXEnd, 0), 1920);
  CHECK_EQ(s.rig.at(R::GrphYEnd, 0), 1080);
  // The first frame (black) went to VRAM in full: 1920 x 1080 / 2 qword writes.
  CHECK_EQ(s.vram.writes(), 1920u * 1080 / 2);
  CHECK_EQ(s.vram.violations(), 0);
  uint64_t base = 0, bytes = 0;
  CHECK(s.screen.framebuffer_range(&base, &bytes) && base == 0xE0000000ull && bytes == kVramBytes);
  uint64_t total = 0, used = 0;
  CHECK(s.screen.video_memory(&total, &used) && used == 1920ull * 1080 * 4);

  // Drawing reaches VRAM on present(), only the rectangle drawn on, in B, G, R, x order.
  s.screen.fill_rect(10, 20, 3, 2, 0x00123456);
  const uint64_t before = s.vram.writes();
  CHECK_EQ(s.pixel(10, 20, 1920), 0);
  s.screen.present();
  CHECK_EQ(s.pixel(10, 20, 1920), 0x00123456);
  CHECK_EQ(s.pixel(12, 21, 1920), 0x00123456);
  CHECK_EQ(s.pixel(13, 21, 1920), 0);
  CHECK_EQ(s.pixel(10, 22, 1920), 0);
  CHECK_EQ(s.vram.read(uint64_t{20 * 1920 + 10} * 4, 1), 0x56);   // blue first
  // Row 20 from x = 10: a dword up to the 8-byte boundary (offset of x = 10 is 8-aligned: none), then a qword and a dword.
  CHECK_EQ(s.vram.writes() - before, 2u * 2);
  s.screen.present();   // nothing new
  CHECK_EQ(s.vram.writes() - before, 4);
  s.screen.put_pixel(1919, 1079, 0x00FFFFFF);   // an odd pixel: one dword
  s.screen.present();
  CHECK_EQ(s.pixel(1919, 1079, 1920), 0x00FFFFFF);
  CHECK_EQ(s.vram.writes() - before, 5);
  // read_screen reads the shadow copy.
  std::vector<uint32_t> screen(1920u * 1080);
  CHECK(s.screen.read_screen(ArrayView<uint32_t>(screen.data(), screen.size())));
  CHECK_EQ(screen[20 * 1920 + 11] & 0xFFFFFF, 0x123456);

  // Another mode: the 1280x720 timing, the screen black again.
  CHECK(s.screen.set_mode(2));
  CHECK_EQ(s.screen.width(), 1280);
  CHECK_EQ(s.screen.current_mode(), 2);
  CHECK(s.rig.engine.output_state(0, &state) == ES::Done && state.active && state.pixel_clock_khz == 74250);
  CHECK_EQ(s.rig.at(R::GrphPitch, 0), 1280);
  CHECK_EQ(s.pixel(10, 20, 1280), 0);
  CHECK(!s.screen.set_mode(6));
  CHECK_EQ(s.screen.width(), 1280);
  // 1280x1024 (pitch 1280) and back to the preferred mode.
  CHECK(s.screen.set_mode(1));
  CHECK_EQ(s.screen.height(), 1024);
  CHECK(s.screen.set_mode(0));
  CHECK_EQ(s.screen.width(), 1920);

  // Connector facts: connected, its EDID, its modes with refresh rates, the preferred size.
  ConnectorInfo info;
  CHECK(s.screen.connector_info(0, &info) && info.connected && info.preferred_width == 1920 && info.preferred_height == 1080);
  uint8_t edid[512] = {};
  CHECK_EQ(s.screen.read_edid(0, ByteView(edid, 512)), 256);
  CHECK_EQ(edid[54], s.sink.edid[54]);
  CHECK_EQ(s.screen.read_edid(0, ByteView(edid, 100)), 100);
  CHECK_EQ(s.screen.read_edid(1, ByteView(edid, 512)), 0);   // HDMI: nothing plugged in
  CHECK_EQ(s.screen.read_edid(7, ByteView(edid, 512)), 0);
  MonitorMode modes[8];
  CHECK_EQ(s.screen.device_modes(0, modes, 8), 6);
  CHECK(modes[0].preferred && modes[0].width == 1920 && modes[0].refresh_millihz == 60000);
  CHECK(!modes[1].preferred && modes[1].height == 1024 && modes[1].refresh_millihz == 60020);
  CHECK_EQ(s.screen.device_modes(0, modes, 2), 2);
  CHECK_EQ(s.screen.device_modes(0, nullptr, 2), 0);
  CHECK(s.screen.mode_available(0, 1280, 720));
  CHECK(!s.screen.mode_available(0, 1600, 900));
  CHECK(!s.screen.mode_available(9, 1280, 720));

  // Shut down: the output off.
  s.screen.shutdown();
  CHECK(!s.screen.lit());
  CHECK(s.rig.engine.output_state(0, &state) == ES::Done && !state.active);
}

void test_hotplug_and_move() {
  Screen s;
  dp_receiver(s.sink);
  s.sink.edid = edid_with({k1080p}, 0x21, 0x08);
  CHECK(s.start());
  plug(s.rig, 0, true);
  CHECK(s.screen.initialize());
  CHECK(!s.screen.refresh_connectors());   // nothing changed
  // HDMI plugged in: read over its DDC line, its modes limited to DVI mode (the 4K timing above 165 MHz is not offered).
  s.sink.edid = edid_with({k4k60, k1080p, k720p});
  s.sink.reset_logs();
  plug(s.rig, 2, true);
  CHECK(s.screen.refresh_connectors());
  CHECK(!s.sink.i2c_log().empty());
  CHECK(!s.screen.refresh_connectors());
  ConnectorInfo info;
  CHECK(s.screen.connector_info(1, &info) && info.connected);
  CHECK_EQ(info.preferred_width, 0);   // the preferred (4K) mode cannot be driven
  MonitorMode modes[8];
  CHECK_EQ(s.screen.device_modes(1, modes, 8), 2);
  CHECK(modes[0].width == 1920 && modes[1].width == 1280);
  CHECK(!s.screen.mode_available(1, 3840, 2160));
  // The picture moves to HDMI: DP goes dark, HDMI lights in DVI mode.
  CHECK(s.screen.set_display_mode(1, 1280, 720));
  DisplayOutputState state;
  CHECK(s.rig.engine.output_state(0, &state) == ES::Done && !state.active);
  CHECK(s.rig.engine.output_state(1, &state) == ES::Done && state.active && state.signal == OutputSignal::Dvi && state.crtc == 0);
  CHECK_EQ(s.screen.primary_connector(), 1);
  CHECK_EQ(s.screen.width(), 1280);
  CHECK_EQ(s.screen.mode_count(), 2);
  CHECK(s.screen.set_display_mode(1, 1280, 720));   // the same: nothing to do
  CHECK(!s.screen.set_display_mode(1, 3840, 2160));
  CHECK(!s.screen.set_display_mode(2, 1024, 768));   // DVI: nothing plugged in
  CHECK(!s.screen.set_display_mode(5, 1024, 768));
  // HDMI pulled out: reported, its list kept while it is the one lit; the picture goes back to DP by request.
  plug(s.rig, 2, false);
  CHECK(s.screen.refresh_connectors());
  CHECK(s.screen.connector_info(1, &info) && !info.connected);
  CHECK_EQ(s.screen.mode_count(), 2);
  CHECK(s.screen.set_display_mode(0, 1920, 1080));
  CHECK_EQ(s.screen.primary_connector(), 0);
  // Pulled out while not lit: its EDID and modes are forgotten.
  plug(s.rig, 2, true);
  CHECK(s.screen.refresh_connectors());
  plug(s.rig, 2, false);
  CHECK(s.screen.refresh_connectors());
  uint8_t edid[256];
  CHECK_EQ(s.screen.read_edid(1, ByteView(edid, 256)), 0);
  CHECK_EQ(s.screen.device_modes(1, modes, 8), 0);
  // The lit DP monitor replaced by one without 1080p: the current mode stays in the list.
  s.sink.edid = edid_with({k720p});
  plug(s.rig, 0, false);
  CHECK(s.screen.refresh_connectors());
  plug(s.rig, 0, true);
  CHECK(s.screen.refresh_connectors());
  CHECK_EQ(s.screen.mode_count(), 2);
  DisplayMode m;
  CHECK(s.screen.mode_info(s.screen.current_mode(), &m) && m.width == 1920);
  CHECK(s.screen.mode_info(0, &m) && m.width == 1280);
}

void test_limits() {
  {
    // A DVI monitor without an EDID: the DMT modes, largest first.
    Screen s;
    s.sink.edid = std::vector<uint8_t>(128, 0);   // no header: EDID reads fail their check
    CHECK(s.start());
    plug(s.rig, 4, true);
    CHECK(s.screen.initialize());
    CHECK_EQ(s.screen.primary_connector(), 2);
    CHECK_EQ(s.screen.mode_count(), 3);
    CHECK_EQ(s.screen.width(), 1024);
    ConnectorInfo info;
    CHECK(s.screen.connector_info(2, &info) && info.preferred_width == 0);
    uint8_t edid[256];
    CHECK_EQ(s.screen.read_edid(2, ByteView(edid, 256)), 0);
  }
  {
    // A one-lane RBR DP sink carries 54 MHz of 24-bit pixels (1 x 162000 x 8 / 24): not 1080p, not the 65 MHz of 1024x768; 800x600 then.
    Screen s;
    s.sink.set_receiver(0x12, 0x06, 0x81);
    s.sink.training = true;
    s.sink.edid = edid_with({k1080p}, 0, 0x08);
    CHECK(s.start());
    plug(s.rig, 0, true);
    CHECK(s.screen.initialize());
    CHECK_EQ(s.screen.mode_count(), 2);
    CHECK_EQ(s.screen.width(), 800);
    DisplayOutputState state;
    CHECK(s.rig.engine.output_state(0, &state) == ES::Done && state.lanes == 1 && state.link_rate_khz == 162000);
  }
  {
    // An area too small for 1080p (but enough for 1280x720).
    Screen s(standard_board(), Chip::Polaris10, 1280ull * 720 * 4);
    dp_receiver(s.sink);
    s.sink.edid = edid_with({k1080p, k720p});
    CHECK(s.start());
    plug(s.rig, 0, true);
    CHECK(s.screen.initialize());
    CHECK_EQ(s.screen.mode_count(), 1);
    CHECK_EQ(s.screen.width(), 1280);
    ConnectorInfo info;
    CHECK(s.screen.connector_info(0, &info) && info.preferred_width == 0);
  }
  {
    // A DP sink whose link never trains: no mode lights, initialize fails with every output dark.
    Screen s;
    dp_receiver(s.sink);
    s.sink.eq_fails = true;
    s.sink.edid = edid_with({k1080p});
    CHECK(s.start());
    plug(s.rig, 0, true);
    CHECK(!s.screen.initialize());
    CHECK(s.screen.last_status() == ES::Failed);
    CHECK(!s.screen.lit());
    CHECK_EQ(s.screen.width(), 0);
    CHECK_EQ(s.rig.engine.active_crtcs(), 0);
  }
  {
    // A mode change that fails for want of memory (the larger shadow copy): the old mode is lit again, its picture black.
    Screen s;
    dp_receiver(s.sink);
    s.sink.edid = edid_with({k720p, k1080p});
    CHECK(s.start());
    plug(s.rig, 0, true);
    CHECK(s.screen.initialize());
    CHECK_EQ(s.screen.width(), 1280);
    s.rig.allocator.count = 0;
    s.rig.allocator.fail_at = 0;
    CHECK(!s.screen.set_mode(1));
    CHECK(s.screen.last_status() == ES::OutOfMemory);
    CHECK(s.screen.lit());
    CHECK_EQ(s.screen.width(), 1280);
    CHECK_EQ(s.screen.current_mode(), 0);
    DisplayOutputState state;
    CHECK(s.rig.engine.output_state(0, &state) == ES::Done && state.active && state.pixel_clock_khz == 74250);
    s.rig.allocator.fail_at = -1;
    CHECK(s.screen.set_mode(1));
    CHECK_EQ(s.screen.width(), 1920);
    // A sink whose clock recovers on one lane of RBR only: neither the new mode nor the old one trains; nothing is lit.
    s.sink.max_lanes = 1;
    s.sink.max_rate_code = 0x06;
    CHECK(!s.screen.set_mode(0));
    CHECK(s.screen.last_status() == ES::Failed);
    CHECK(!s.screen.lit());
    CHECK_EQ(s.screen.width(), 0);
    CHECK(!s.screen.set_mode(0));   // nothing lit: no mode to change
    s.sink.max_lanes = 4;
    s.sink.max_rate_code = 0x14;
    CHECK(s.screen.set_display_mode(0, 1920, 1080));
    CHECK(s.screen.lit());
  }
  {
    // Out of memory for the shadow copy: nothing lit.
    Screen s;
    dp_receiver(s.sink);
    s.sink.edid = edid_with({k1080p});
    CHECK(s.start());
    plug(s.rig, 0, true);
    s.rig.allocator.count = 0;
    s.rig.allocator.fail_at = 1;   // the EDID buffer works, the shadow copy does not
    CHECK(!s.screen.initialize());
    CHECK(s.screen.last_status() == ES::OutOfMemory);
    s.rig.allocator.fail_at = -1;
    CHECK(s.screen.initialize());
  }
}

void test_suspend_resume() {
  Screen s;
  dp_receiver(s.sink);
  s.sink.edid = edid_with({k720p});
  CHECK(s.start());
  plug(s.rig, 0, true);
  CHECK(s.screen.initialize());
  s.screen.fill_rect(0, 0, 4, 1, 0x00ABCDEF);
  s.screen.present();
  // 15.7: the device suspends the screen, then stops the engine.
  s.screen.suspend();
  s.rig.engine.stop();
  const uint64_t before = s.vram.writes();
  s.screen.fill_rect(0, 1, 4, 1, 0x00111111);
  s.screen.present();
  CHECK_EQ(s.vram.writes(), before);   // nothing reaches VRAM while suspended
  CHECK(!s.screen.set_mode(0));
  CHECK(!s.screen.set_display_mode(0, 1280, 720));
  // VRAM lost its contents: resume lights the same mode and writes the whole shadow copy.
  for (uint64_t at = 0; at < 1280ull * 720 * 4; at += 8) s.vram.write(at, 8, 0);
  CHECK(s.start());
  CHECK(s.screen.resume());
  DisplayOutputState state;
  CHECK(s.rig.engine.output_state(0, &state) == ES::Done && state.active && state.pixel_clock_khz == 74250);
  CHECK_EQ(s.pixel(3, 0, 1280), 0x00ABCDEF);
  CHECK_EQ(s.pixel(3, 1, 1280), 0x00111111);
  // A resume whose monitor is gone: dark, and false.
  s.screen.suspend();
  s.rig.engine.stop();
  plug(s.rig, 0, false);
  s.sink.always(0x90, FakeAmdPolarisSink::Reply::Nack);
  CHECK(s.start());
  CHECK(!s.screen.resume());
  CHECK(!s.screen.lit());
  // Nothing lit: resume has nothing to do.
  s.screen.suspend();
  CHECK(s.screen.resume());
  // After a panic, present() works without the lock.
  s.screen.take_over_for_panic();
  s.screen.present();
}

void test_panel() {
  Board b;
  b.paths = {{kDfp1, kConnDp, kUniphyD, kHpdGpio[1], 0x91}, {kLcd1, kConnEdp, kUniphyA, kHpdGpio[0], 0x90}};
  Screen s(b, Chip::Carrizo);
  s.sink.set_receiver(0x12, 0x0A, 0x82, 0x01);
  s.sink.training = true;
  s.sink.edid = edid_with({k1080p});
  CHECK(s.start());
  plug(s.rig, 0, true);   // the panel's HPD (answers once powered: the model reads the sense at once)
  plug(s.rig, 1, true);   // and a DP monitor
  s.rig.gpu.clear_log();
  CHECK(s.screen.initialize());
  // The panel first, whatever the table order; its EDID was read under panel power (POWER_ON, then POWER_OFF), then lit.
  CHECK_EQ(s.screen.primary_connector(), 1);
  ConnectorInfo info;
  CHECK(s.screen.connector_info(1, &info) && info.connected && info.type == ConnectorType::Internal && strcmp(info.name, "eDP-1") == 0);
  CHECK(s.screen.connector_info(0, &info) && strcmp(info.name, "DP-1") == 0);
  std::vector<uint8_t> tx;
  for (const uint32_t v : s.rig.gpu.writes_to(kTransmitterRecord)) tx.push_back(static_cast<uint8_t>(v >> 8));
  CHECK(tx.size() >= 3);
  if (tx.size() >= 3) {
    CHECK_EQ(tx[0], atomc::ATOM_TRANSMITTER_ACTION_POWER_ON);
    CHECK_EQ(tx[1], atomc::ATOM_TRANSMITTER_ACTION_POWER_OFF);
    CHECK_EQ(tx[2], atomc::ATOM_TRANSMITTER_ACTION_POWER_ON);
  }
  DisplayOutputState state;
  CHECK(s.rig.engine.output_state(1, &state) == ES::Done && state.active && state.signal == OutputSignal::Edp);
  // While lit, its EDID is read without another power cycle.
  s.rig.gpu.clear_log();
  ByteBuffer edid(s.rig.allocator);
  CHECK(s.rig.engine.read_sink_edid(1, &edid) == ES::Done);
  CHECK(s.rig.gpu.writes_to(kTransmitterRecord).empty());
  CHECK(s.rig.engine.read_sink_edid(5, &edid) == ES::BadArgument);
  s.screen.shutdown();
  // A panel that never raises HPD: its EDID read times out (and the panel is powered off again).
  plug(s.rig, 0, false);
  s.rig.gpu.clear_log();
  CHECK(s.rig.engine.read_sink_edid(1, &edid) == ES::Timeout);
  const std::vector<uint32_t> after = s.rig.gpu.writes_to(kTransmitterRecord);
  CHECK(!after.empty() && static_cast<uint8_t>(after.back() >> 8) == atomc::ATOM_TRANSMITTER_ACTION_POWER_OFF);
}

void test_threads() {
  Screen s;
  dp_receiver(s.sink);
  s.sink.edid = edid_with({k720p}, 0x21);
  CHECK(s.start());
  plug(s.rig, 0, true);
  CHECK(s.screen.initialize());
  std::atomic<bool> stop{false};
  std::thread drawer([&] {
    for (uint32_t i = 0; i < 400; ++i) {
      s.screen.fill_rect(i % 1200, i % 700, 16, 16, i);
      s.screen.present();
    }
  });
  std::thread monitor([&] {
    while (!stop.load()) {
      (void)s.screen.refresh_connectors();
      ConnectorInfo info;
      (void)s.screen.connector_info(0, &info);
      MonitorMode modes[8];
      (void)s.screen.device_modes(0, modes, 8);
      uint8_t edid[256];
      (void)s.screen.read_edid(0, ByteView(edid, 256));
    }
  });
  std::thread plugger([&] {
    for (uint32_t i = 0; i < 50; ++i) plug(s.rig, 2, (i & 1) == 0);
  });
  drawer.join();
  plugger.join();
  stop.store(true);
  monitor.join();
  CHECK(s.screen.lit());
  CHECK_EQ(s.vram.violations(), 0);
  CHECK_EQ(s.pixel(399 % 1200, 399 % 700, 1280), 399);
}

}  // namespace

int main() {
  test_descriptor();
  test_edid_modes();
  test_helpers();
  test_nothing_connected();
  test_dp_light_and_draw();
  test_hotplug_and_move();
  test_limits();
  test_suspend_resume();
  test_panel();
  test_threads();
  if (g_failed != 0) {
    printf("AmdPolarisScreenTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisScreenTest: all passed\n");
  return 0;
}
