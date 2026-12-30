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

// AmdPolarisDisplayEngine (VolcanicIslandsPolaris.md 12 through DisplayCore.md 7.1, 12.2.6, 12.10, 12.15, 8.3): the identification of
// every GFX8 chip, the board read (FirmwareInfo, the display object table, GPIO_Pin_LUT on DC_GPIO_HPD_A), the 7.1 bring-up as the
// VBIOS tables and the DCE registers see it, the HPD set-up and interrupts, a panel with the DMCU and ABM, the scan-out, stop and
// restart, every failure, and four threads. The VBIOS is synthetic: each command table copies its parameter space to its own record
// registers, so every call is seen in order with its parameters. The DCE model is tests/FakeAmdPolarisDce.hpp.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdPolarisDce.hpp"
#include "FakeAmdPolarisDisplayBoard.hpp"
#include "FakeAmdPolarisGpu.hpp"
#include "FakeAmdPolarisSink.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDisplayEngine.hpp"

using namespace hardware;
using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisDce;
using fakepolaris::FakeAmdPolarisGpu;
namespace atomcmd = amd_atom::command;
namespace atomdata = amd_atom::data;
namespace disp = amd_display;
using R = disp::AmdDisplayReg;
using ES = DisplayEngineStatus;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

using namespace fakepolaris_display;

namespace {

void test_helpers() {
  // UNIPHY A..G: ids 0x1E (A, B), 0x20 (C, D), 0x21 (E, F), 0x25 (G, no link B); type 2; enum 1 link A, enum 2 link B.
  const struct {
    uint16_t object;
    bool ok;
    uint8_t transmitter;
  } cases[] = {{0x211E, true, 0}, {0x221E, true, 1}, {0x2120, true, 2}, {0x2220, true, 3}, {0x2121, true, 4}, {0x2221, true, 5},
               {0x2125, true, 6}, {0x2225, false, 0}, {0x231E, false, 0}, {0x201E, false, 0}, {0x2115, false, 0}, {0x2123, false, 0},
               {0x311E, false, 0}, {0x291E, false, 0}, {0xA11E, false, 0}};
  for (const auto& c : cases) {
    uint8_t t = 0xEE;
    CHECK(uniphy_transmitter_of(c.object, &t) == c.ok);
    if (c.ok) CHECK_EQ(t, c.transmitter);
  }
  // The inverse of AmdPolarisDisplay's object table.
  for (uint32_t t = 0; t < 7; ++t) {
    uint8_t id = 0, back = 0xEE;
    CHECK(uniphy_encoder_object(t, &id));
    CHECK(uniphy_transmitter_of(static_cast<uint16_t>(0x2000 | ((t & 1) ? 0x200 : 0x100) | id), &back));
    CHECK_EQ(back, t);
  }
  using CT = amd_atom::AtomConnectorType;
  const struct {
    CT type;
    bool ok;
    disp::AmdVbiosEncoderMode mode;
    disp::AmdDisplayHpdConnector hpd;
  } modes[] = {{CT::DisplayPort, true, disp::AmdVbiosEncoderMode::DisplayPort, disp::AmdDisplayHpdConnector::DisplayPort},
               {CT::Edp, true, disp::AmdVbiosEncoderMode::DisplayPort, disp::AmdDisplayHpdConnector::Edp},
               {CT::HdmiA, true, disp::AmdVbiosEncoderMode::Hdmi, disp::AmdDisplayHpdConnector::Hdmi},
               {CT::HdmiB, true, disp::AmdVbiosEncoderMode::Hdmi, disp::AmdDisplayHpdConnector::Hdmi},
               {CT::DviI, true, disp::AmdVbiosEncoderMode::Dvi, disp::AmdDisplayHpdConnector::Dvi},
               {CT::DviD, true, disp::AmdVbiosEncoderMode::Dvi, disp::AmdDisplayHpdConnector::Dvi},
               {CT::Lvds, true, disp::AmdVbiosEncoderMode::Lvds, disp::AmdDisplayHpdConnector::Lvds},
               {CT::Vga, false, {}, {}}, {CT::DviA, false, {}, {}}, {CT::Svideo, false, {}, {}}, {CT::Composite, false, {}, {}},
               {CT::Din9, false, {}, {}}, {CT::Unknown, false, {}, {}}};
  for (const auto& m : modes) {
    disp::AmdVbiosEncoderMode mode{};
    disp::AmdDisplayHpdConnector hpd{};
    CHECK(connector_modes(m.type, &mode, &hpd) == m.ok);
    if (m.ok) {
      CHECK(mode == m.mode);
      CHECK(hpd == m.hpd);
    }
  }
  CHECK(display_engine_status_name(ES::Done) != display_engine_status_name(ES::Failed));
  CHECK(from_display_status(disp::AmdDisplayStatus::Timeout) == ES::Timeout);
  CHECK(from_display_status(disp::AmdDisplayStatus::Ok) == ES::Done);
  // The literal places of DisplayCore.RegistersDce.md (DCE 11.2) agree with the map the model uses.
  Rig rig;
  CHECK_EQ(rig.dce.index(R::CrtcControl, 0), 0x1B9C);
  CHECK_EQ(rig.dce.index(R::CrtcControl, 3), 0x419C);
  CHECK_EQ(rig.dce.index(R::CrtcBlankControl, 1), 0x1D9D);
  CHECK_EQ(rig.dce.index(R::CrtcMasterUpdateMode, 5), 0x45BE);
  CHECK_EQ(rig.dce.index(R::DcHpdControl, 2), 0x189A + 2 * 8);
  CHECK_EQ(rig.dce.index(R::DcHpdIntControl, 0), 0x1899);
  CHECK_EQ(rig.dce.index(R::DcHpdIntStatus, 5), 0x1898 + 5 * 8);
  CHECK_EQ(rig.dce.index(R::DcHpdToggleFiltCntl, 4), 0x189C + 4 * 8);
  CHECK_EQ(rig.dce.index(R::GrphEnable, 4), 0x4200);
  CHECK_EQ(rig.dce.index(R::MasterCommCntlReg), 0x1620);
  CHECK_EQ(rig.dce.index(R::DcDmcuScratch), 0x1618);
}

// --- start on every chip

void test_no_display() {
  // Topaz has no DCE; a virtual function leaves the display to the host. Nothing is touched.
  Rig topaz(standard_board(), Chip::Topaz);
  CHECK(topaz.open());
  topaz.gpu.clear_log();
  CHECK(topaz.engine.start() == ES::NoDisplay);
  CHECK(!topaz.engine.started());
  CHECK(topaz.gpu.writes().empty());
  Rig vf;
  CHECK(vf.open());
  vf.gpu.clear_log();
  CHECK(vf.engine.start(true) == ES::NoDisplay);
  CHECK(vf.gpu.writes().empty());
  CHECK(vf.engine.program_scanout(0, {}, {}) == ES::NotStarted);
  bool b = true;
  CHECK(vf.engine.connected(0, &b) == ES::NotStarted && !b);
  CHECK(vf.engine.handle_hotplug(0, &b) == ES::NotStarted);
  CHECK(vf.engine.handle_hpd_rx(0) == ES::NotStarted);
  CHECK(vf.engine.flip(0, 0x100000, false) == ES::NotStarted);
  CHECK(vf.engine.flip_pending(0, &b) == ES::NotStarted);
  CHECK(vf.engine.disable_scanout(0) == ES::NotStarted);
  // A Polaris 10 whose external revision DisplayCore reads as DCE 10 (Tonga's 20) disagrees with section 1.
  Rig wrong(standard_board(), Chip::Polaris10, 20);
  CHECK(wrong.open());
  CHECK(wrong.engine.start() == ES::UnknownDisplay);
  Rig none(standard_board(), Chip::Polaris10, 5);
  CHECK(none.open());
  CHECK(none.engine.start() == ES::UnknownDisplay);
}

void test_start_chips() {
  const struct {
    Chip chip;
    disp::AmdDisplayVersion version;
  } chips[] = {{Chip::Tonga, disp::AmdDisplayVersion::Dce100},    {Chip::Fiji, disp::AmdDisplayVersion::Dce100},
               {Chip::Carrizo, disp::AmdDisplayVersion::Dce110},  {Chip::Stoney, disp::AmdDisplayVersion::Dce110},
               {Chip::Polaris10, disp::AmdDisplayVersion::Dce112}, {Chip::Polaris11, disp::AmdDisplayVersion::Dce112},
               {Chip::Polaris12, disp::AmdDisplayVersion::Dce112}, {Chip::VegaM, disp::AmdDisplayVersion::Dce1122}};
  for (const auto& c : chips) {
    Rig rig(standard_board(), c.chip);
    CHECK(rig.open());
    const ES status = rig.engine.start();
    if (status != ES::Done) printf("  chip %u: %s\n", static_cast<unsigned>(c.chip), display_engine_status_name(status));
    CHECK(status == ES::Done);
    const DisplayEngineReport r = rig.engine.report();
    CHECK(r.version == c.version);
    // The part's own pipe count (DisplayCore.md 1.2), not the table's instances (DCE 10 lists a seventh CRTC).
    disp::AmdDisplayResources resources;
    CHECK(disp::amd_display_resources(identity_of(c.chip), &resources));
    CHECK_EQ(r.pipes, resources.pipes);
    CHECK(r.pipes >= 2 && r.pipes <= kMaxDisplayCrtcs);
    CHECK(r.pipes <= rig.dce.instances(R::CrtcControl));
    // 7.1 step 2: INIT for controller 1 once, then DISABLE for every controller, in pipe order.
    const std::vector<uint32_t> gating = rig.gpu.writes_to(kGatingRecord);
    CHECK_EQ(gating.size(), r.pipes + 1);
    if (gating.size() == r.pipes + 1) {
      CHECK_EQ(gating[0] & 0xFFFF, 0x0700);   // ucDispPipeId 0, ATOM_INIT
      for (uint32_t p = 0; p < r.pipes; ++p) CHECK_EQ(gating[p + 1] & 0xFFFF, p);   // pipe p, ATOM_DISABLE
    }
    CHECK_EQ(r.connectors, 3);
    CHECK_EQ(r.skipped_paths, 2);
    CHECK_EQ(r.hpd_pins, 0x15);
  }
}

void test_start_polaris() {
  Rig rig;
  CHECK(rig.open());
  // The firmware left CRTC 2 running.
  rig.set(R::CrtcControl, 2, 1u << 16);
  rig.set(R::CrtcMasterUpdateMode, 0, 2);   // what EnableDispPowerGating leaves (7.1 step 2)
  CHECK(rig.engine.start() == ES::Done);
  CHECK(rig.engine.started());
  const DisplayEngineReport r = rig.engine.report();
  CHECK(r.version == disp::AmdDisplayVersion::Dce112);
  CHECK_EQ(r.crystal_khz, 27000);
  // 60000 (600 MHz) in the table becomes 625 MHz (AtomBios.md 12.11: 53900 to 60000 is raised for DP).
  CHECK_EQ(r.default_dispclk_khz, 625000);
  CHECK_EQ(r.dispclk_khz, 600000);   // what the synthetic table answers
  CHECK_EQ(r.pipes, 6);
  CHECK_EQ(r.blanked_crtcs, 1u << 2);
  CHECK_EQ(r.panels, 0);
  CHECK(!r.dmcu_running);
  // SetDCEClock: 600 MHz in 10 kHz, DISPCLK.
  CHECK_EQ(rig.gpu.writes_to(kDceClockRecord).size(), 1);
  CHECK_EQ(rig.gpu.writes_to(kDceClockRecord)[0], 62500);
  // The connectors in table order, with their transmitters, DIGs, HPD pins and DDC lines.
  DisplayConnector list[kMaxDisplayConnectors];
  CHECK_EQ(rig.engine.connectors(ArrayView<DisplayConnector>(list, kMaxDisplayConnectors)), 3);
  CHECK(list[0].type == amd_atom::AtomConnectorType::DisplayPort);
  CHECK_EQ(list[0].transmitter.transmitter, 0);
  CHECK_EQ(list[0].transmitter.dig, 0);
  CHECK(list[0].has_hpd);
  CHECK_EQ(list[0].hpd, 0);
  CHECK(list[0].has_ddc);
  CHECK_EQ(list[0].ddc_line, 0x90);
  CHECK(list[0].transmitter.mode == disp::AmdVbiosEncoderMode::DisplayPort);
  CHECK_EQ(list[0].encoder_object, kUniphyA);
  CHECK(list[1].type == amd_atom::AtomConnectorType::HdmiA);
  CHECK_EQ(list[1].transmitter.transmitter, 3);
  CHECK_EQ(list[1].transmitter.dig, 3);
  CHECK_EQ(list[1].hpd, 2);
  CHECK(list[1].transmitter.mode == disp::AmdVbiosEncoderMode::Hdmi);
  CHECK(list[2].type == amd_atom::AtomConnectorType::DviD);
  CHECK_EQ(list[2].transmitter.transmitter, 4);
  CHECK_EQ(list[2].hpd, 4);
  CHECK(!list[2].panel);
  // A short view gets only what fits; the count is still the whole.
  DisplayConnector one;
  CHECK_EQ(rig.engine.connectors(ArrayView<DisplayConnector>(&one, 1)), 3);
  CHECK_EQ(one.connector_object, kConnDp);
  // 7.1 step 4: INIT of each transmitter (crev 6: ucPhyId 0, ucAction 1 = 7, ucHPDSel 8 = pin + 1, ucConnObjId 10).
  const std::vector<uint32_t> tx = rig.gpu.writes_to(kTransmitterRecord);
  CHECK_EQ(tx.size(), 3);
  const std::vector<uint32_t> tx2 = rig.gpu.writes_to(kTransmitterRecord + 2);
  const std::vector<uint32_t> tx_hpd = tx2;
  if (tx.size() == 3 && tx2.size() == 3) {
    const uint8_t phy[3] = {0, 3, 4}, hpd[3] = {1, 3, 5}, conn[3] = {0x13, 0x0C, 0x03};
    for (uint32_t i = 0; i < 3; ++i) {
      CHECK_EQ(tx[i] & 0xFF, phy[i]);
      CHECK_EQ((tx[i] >> 8) & 0xFF, 7);
      CHECK_EQ(tx2[i] & 0xFF, hpd[i]);
      CHECK_EQ((tx2[i] >> 16) & 0xFF, conn[i]);
    }
  }
  // Step 2: CRTC_MASTER_UPDATE_MODE 0 on every CRTC; step 5: VGA off, blank double-buffered, then blank data on.
  for (uint32_t c = 0; c < 6; ++c) {
    CHECK_EQ(rig.at(R::CrtcMasterUpdateMode, c) & 7, 0);
    CHECK((rig.at(R::CrtcDoubleBufferControl, c) & (1u << 16)) != 0);
    CHECK((rig.at(R::CrtcBlankControl, c) & (1u << 8)) != 0);
    CHECK_EQ(rig.at(R::CrtcBlankControl, c) & 1, c == 2 ? 1u : 0u);
  }
  // 12.15: HPD1, 3, 5 enabled (DC_HPD_EN bit 28); debounce DP 8 / 0, HDMI and DVI 50 / 10 (connect bits 7:0, disconnect 27:20);
  // interrupts armed with the polarity opposite the sense (not connected: 1) on all three, RX only on the DP pin.
  for (uint32_t pin = 0; pin < 6; ++pin) {
    const bool used = pin == 0 || pin == 2 || pin == 4;
    CHECK(((rig.at(R::DcHpdControl, pin) >> 28) & 1) == used);
    const uint32_t control = rig.at(R::DcHpdIntControl, pin);
    CHECK(((control >> 16) & 1) == used);
    CHECK(((control >> 8) & 1) == used);
    CHECK(((control >> 24) & 1) == (pin == 0));
  }
  CHECK_EQ(rig.at(R::DcHpdToggleFiltCntl, 0), 8);
  CHECK_EQ(rig.at(R::DcHpdToggleFiltCntl, 2), 50 | (10u << 20));
  CHECK_EQ(rig.at(R::DcHpdToggleFiltCntl, 4), 50 | (10u << 20));
  // Nothing scans out yet.
  CHECK_EQ(rig.engine.active_crtcs(), 0);
}

// --- failures of the start

void test_start_failures() {
  {
    Rig rig;   // the BIOS never opened
    CHECK(rig.engine.start() == ES::BiosNotReady);
    CHECK(!rig.engine.started());
  }
  {
    Board b = standard_board();
    b.firmware_info = false;
    Rig rig(b);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::BiosNotReady);   // the display tables need FirmwareInfo first
  }
  {
    Board b = standard_board();
    b.refclk_10khz = 0;
    Rig rig(b);
    CHECK(rig.open());
    rig.gpu.clear_log();
    CHECK(rig.engine.start() == ES::NoFirmwareInfo);
    CHECK(rig.gpu.writes_to(kGatingRecord).empty());
  }
  {
    Board b = standard_board();
    b.object_header = false;
    Rig rig(b);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::NoDisplayPaths);
    CHECK(rig.gpu.writes_to(kGatingRecord).empty());
  }
  {
    Board b = standard_board();
    b.pin_lut = false;   // an HPD record with no GPIO_Pin_LUT
    Rig rig(b);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::NoDisplayPaths);
  }
  {
    // A pin id that is not on DC_GPIO_HPD_A: the connector has no HPD.
    Board b;
    b.paths = {{kDfp1, kConnDp, kUniphyA, 0x4F, 0}};
    Rig rig(b);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    DisplayConnector c;
    CHECK_EQ(rig.engine.connectors(ArrayView<DisplayConnector>(&c, 1)), 1);
    CHECK(!c.has_hpd);
    CHECK_EQ(rig.engine.report().hpd_pins, 0);
    bool connected = true;
    CHECK(rig.engine.connected(0, &connected) == ES::BadArgument);
  }
  {
    Board b;
    // 17 distinct DP, HDMI and DVI-D connector objects (enum ids 1 to 7 of each).
    const uint16_t ids[3] = {0x3013, 0x300C, 0x3003};
    for (uint32_t i = 0; i < 17; ++i) b.paths.push_back({kDfp1, static_cast<uint16_t>(ids[i / 7] + ((i % 7 + 1) << 8)), kUniphyA, 0, 0});
    Rig rig(b);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::TooManyConnectors);
    CHECK(!rig.engine.started());
  }
  {
    Board b = standard_board();
    b.failing_gating = true;
    Rig rig(b);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Failed);
    CHECK(rig.gpu.writes_to(kTransmitterRecord).empty());
  }
  {
    Board b = standard_board();
    b.failing_transmitter = true;
    Rig rig(b);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Failed);
    // HPD was not set up.
    CHECK_EQ((rig.at(R::DcHpdControl, 0) >> 28) & 1, 0);
  }
  {
    // A running CRTC that never reports blank.
    Rig rig;
    CHECK(rig.open());
    rig.set(R::CrtcControl, 1, 1u << 16);
    rig.dce.blank_stuck = true;
    CHECK(rig.engine.start() == ES::Timeout);
    CHECK(!rig.engine.started());
  }
  {
    // Out of memory for the path table.
    Rig rig;
    CHECK(rig.open());
    rig.allocator.fail_at = 0;
    CHECK(rig.engine.start() == ES::OutOfMemory);
    rig.allocator.fail_at = -1;
    CHECK(rig.engine.start() == ES::Done);
  }
}

// Every single-bit flip of the display object table (and of the pin table after it): start() returns a status, never reads outside the
// image (ASan), and whatever it accepts has transmitters A..G, pins 0..5 and at most kMaxDisplayConnectors connectors.
void test_bit_flips() {
  uint32_t at = 0, bytes = 0;
  const std::vector<uint8_t> base = board_bios(standard_board(), &at, &bytes);
  CHECK(at != 0 && bytes > 0x40);
  // The header and path area, the encoder and connector tables and the records (the rest of the 0x800 bytes is zero padding).
  const uint32_t ranges[][2] = {{0, 0x60}, {0x200, 0x220}, {0x300, 0x330}, {0x500, 0x520}};
  uint32_t accepted = 0, runs = 0;
  for (const auto& range : ranges) {
    for (uint32_t offset = range[0]; offset < range[1] && offset < bytes; ++offset) {
      for (uint32_t bit = 0; bit < 8; ++bit) {
        Rig rig;
        rig.image = base;
        rig.image[at + offset] ^= static_cast<uint8_t>(1u << bit);
        if (!rig.open()) continue;
        ++runs;
        const ES status = rig.engine.start();
        if (status != ES::Done) continue;
        ++accepted;
        DisplayConnector list[kMaxDisplayConnectors];
        const uint32_t count = rig.engine.connectors(ArrayView<DisplayConnector>(list, kMaxDisplayConnectors));
        CHECK(count <= kMaxDisplayConnectors);
        for (uint32_t i = 0; i < count && i < kMaxDisplayConnectors; ++i) {
          CHECK(list[i].uniphy);
          CHECK(list[i].transmitter.transmitter < 7);
          CHECK(!list[i].has_hpd || list[i].hpd < 6);
        }
      }
    }
  }
  CHECK(runs > 500);
  CHECK(accepted > 0);
  // Every truncation of the image inside the object table: the image is refused or start() fails cleanly.
  for (uint32_t n = at; n < at + 0x60; n += 3) {
    Rig rig;
    rig.image.assign(base.begin(), base.begin() + n);
    if (!rig.open()) continue;
    (void)rig.engine.start();
  }
}

// --- HPD

void test_hotplug() {
  Rig rig;
  CHECK(rig.open());
  CHECK(rig.engine.start() == ES::Done);
  bool connected = true;
  CHECK(rig.engine.connected(0, &connected) == ES::Done);
  CHECK(!connected);
  // A monitor on HDMI (HPD3): debounced sense (bit 4) set, the interrupt fires.
  rig.set(R::DcHpdIntStatus, 2, (1u << 4) | (1u << 1) | 1u);
  CHECK(rig.engine.connected(1, &connected) == ES::Done);
  CHECK(connected);
  rig.gpu.clear_log();
  CHECK(rig.engine.handle_hotplug(2, &connected) == ES::Done);
  CHECK(connected);
  // Acknowledged (bit 0), then re-armed on the opposite of the sense (polarity 0), still enabled.
  const std::vector<uint32_t> w = rig.writes(R::DcHpdIntControl, 2);
  bool acked = false;
  for (const uint32_t v : w) acked |= (v & 1u) != 0;
  CHECK(acked);
  CHECK_EQ((rig.at(R::DcHpdIntControl, 2) >> 8) & 1, 0);
  CHECK_EQ((rig.at(R::DcHpdIntControl, 2) >> 16) & 1, 1);
  // Unplugged again: polarity back to 1.
  rig.set(R::DcHpdIntStatus, 2, 0);
  CHECK(rig.engine.handle_hotplug(2, &connected) == ES::Done);
  CHECK(!connected);
  CHECK_EQ((rig.at(R::DcHpdIntControl, 2) >> 8) & 1, 1);
  // Through the decoded interrupt.
  rig.set(R::DcHpdIntStatus, 0, 1u << 4);
  DisplayInterrupt hotplug{DisplayInterruptKind::Hotplug, 0};
  CHECK(rig.engine.handle_interrupt(hotplug, &connected) == ES::Done);
  CHECK(connected);
  // DP short pulse on HPD1: the RX acknowledge (bit 20).
  rig.gpu.clear_log();
  CHECK(rig.engine.handle_interrupt(DisplayInterrupt{DisplayInterruptKind::HpdRx, 0}, &connected) == ES::Done);
  bool rx_acked = false;
  for (const uint32_t v : rig.writes(R::DcHpdIntControl, 0)) rx_acked |= (v & (1u << 20)) != 0;
  CHECK(rx_acked);
  // RX on the HDMI pin, a pin no connector uses, a pin beyond HPD6, a CRTC interrupt: refused, nothing written.
  rig.gpu.clear_log();
  CHECK(rig.engine.handle_hpd_rx(2) == ES::BadArgument);
  CHECK(rig.engine.handle_hotplug(1, &connected) == ES::BadArgument);
  CHECK(rig.engine.handle_hotplug(6, &connected) == ES::BadArgument);
  CHECK(rig.engine.handle_hpd_rx(9) == ES::BadArgument);
  CHECK(rig.engine.handle_interrupt(DisplayInterrupt{DisplayInterruptKind::VUpdate, 0}, &connected) == ES::BadArgument);
  CHECK(rig.engine.handle_interrupt(DisplayInterrupt{DisplayInterruptKind::PageFlip, 1}, &connected) == ES::BadArgument);
  CHECK(rig.engine.connected(3, &connected) == ES::BadArgument);
  CHECK(rig.gpu.writes().empty());
}

// --- a laptop panel with the DMCU

void test_panel() {
  Board b;
  b.paths = {{kLcd1, kConnEdp, kUniphyA, kHpdGpio[0], 0x90}, {kDfp1, kConnHdmi, kUniphyD, kHpdGpio[1], 0x91}};
  {
    // No DMCU firmware (state 0): the panel's backlight is set up, no ABM.
    Rig rig(b, Chip::Carrizo);
    CHECK(rig.open());
    rig.gpu.clear_log();
    CHECK(rig.engine.start() == ES::Done);
    const DisplayEngineReport r = rig.engine.report();
    CHECK_EQ(r.panels, 1);
    CHECK(!r.dmcu_running);
    CHECK(rig.writes(R::DcAbm1HgSampleRate).empty());
    // The VBIOS left the PWM unset: the defaults of 12.10.2.
    CHECK_EQ(rig.at(R::BlPwmCntl), 0x8000FA00u);
    DisplayConnector list[2];
    CHECK_EQ(rig.engine.connectors(ArrayView<DisplayConnector>(list, 2)), 2);
    CHECK(list[0].panel);
    // eDP: the pin enabled but its filter left alone and no connect interrupt; DP-mode RX armed. HDMI: armed.
    CHECK_EQ((rig.at(R::DcHpdControl, 0) >> 28) & 1, 1);
    CHECK(rig.writes(R::DcHpdToggleFiltCntl, 0).empty());
    CHECK_EQ((rig.at(R::DcHpdIntControl, 0) >> 16) & 1, 0);
    CHECK_EQ((rig.at(R::DcHpdIntControl, 0) >> 24) & 1, 1);
    CHECK_EQ((rig.at(R::DcHpdIntControl, 1) >> 16) & 1, 1);
    bool connected = false;
    CHECK(rig.engine.handle_hotplug(0, &connected) == ES::BadArgument);   // a panel's pin is not armed for plugs
  }
  {
    // The VBIOS's DMCU firmware is running (state 2): ABM initialised at the PWM's level.
    Rig rig(b, Chip::Carrizo);
    CHECK(rig.open());
    rig.set(R::DcDmcuScratch, 0, 2);
    rig.set(R::BlPwmCntl, 0, 0x80008000u);   // the VBIOS set the PWM (duty 0x8000)
    CHECK(rig.engine.start() == ES::Done);
    CHECK(rig.engine.report().dmcu_running);
    const std::vector<uint32_t> hg = rig.writes(R::DcAbm1HgSampleRate);
    CHECK_EQ(hg.size(), 2);
    if (hg.size() == 2) {
      CHECK_EQ(hg[0], 0x103);
      CHECK_EQ(hg[1], 0x101);
    }
  }
  {
    // Two panels share DCE's one power sequencer: refused.
    Board two;
    two.paths = {{kLcd1, kConnEdp, kUniphyA, kHpdGpio[0], 0}, {kDfp1, kConnLvds, kUniphyD, 0, 0}};
    Rig rig(two, Chip::Carrizo);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::NotSupported);
  }
}

// --- scan-out

disp::AmdDceTiming cea_1080p() {
  disp::AmdDceTiming t;
  t.h_total = 2200;
  t.h_active = 1920;
  t.h_front_porch = 88;
  t.h_sync_width = 44;
  t.v_total = 1125;
  t.v_active = 1080;
  t.v_front_porch = 4;
  t.v_sync_width = 5;
  return t;
}

disp::AmdDceSurface surface_1080p(uint64_t address) {
  disp::AmdDceSurface s;
  s.format = disp::AmdDceGrphFormat::Argb8888;
  s.width = 1920;
  s.height = 1080;
  s.pitch_pixels = 1920;
  s.address = address;
  return s;
}

void test_scanout() {
  Rig rig;
  CHECK(rig.open());
  CHECK(rig.engine.start() == ES::Done);
  rig.gpu.clear_log();
  CHECK(rig.engine.program_scanout(1, cea_1080p(), surface_1080p(0xF400100000ull)) == ES::Done);
  CHECK_EQ(rig.engine.active_crtcs(), 1u << 1);
  // SetCRTC_UsingDTDTiming: usH_Size 1920, blanking 280, usV_Size 1080, blanking 45, sync offsets 88 / 4, ucCRTC 1.
  CHECK_EQ(rig.gpu.peek(kDtdRecord) & 0xFFFF, 1920);
  CHECK_EQ(rig.gpu.peek(kDtdRecord) >> 16, 280);
  CHECK_EQ(rig.gpu.peek(kDtdRecord + 1) & 0xFFFF, 1080);
  CHECK_EQ(rig.gpu.peek(kDtdRecord + 2) & 0xFFFF, 88);
  CHECK_EQ(rig.byte(kDtdRecord, 0x14), 1);
  // EnableCRTC (crtc 1, enable) after the surface: GRPH_ENABLE set, the primary address written.
  CHECK_EQ(rig.gpu.writes_to(kCrtcRecord).size(), 1);
  CHECK_EQ(rig.gpu.peek(kCrtcRecord) & 0xFFFF, 0x0101);
  CHECK_EQ(rig.at(R::GrphEnable, 1) & 1, 1);
  CHECK_EQ(rig.at(R::GrphPrimarySurfaceAddress, 1) & ~0xFFu, 0x00100000u);
  // A flip to another buffer and its pending state.
  CHECK(rig.engine.flip(1, 0xF400900000ull, false) == ES::Done);
  CHECK_EQ(rig.at(R::GrphPrimarySurfaceAddress, 1) & ~0xFFu, 0x00900000u);
  bool pending = true;
  rig.set(R::GrphUpdate, 1, 1u << 2);
  CHECK(rig.engine.flip_pending(1, &pending) == ES::Done);
  CHECK(pending);
  rig.set(R::GrphUpdate, 1, 0);
  CHECK(rig.engine.flip_pending(1, &pending) == ES::Done);
  CHECK(!pending);
  // Refusals: a CRTC beyond the table, a flip on a CRTC that is not scanning out, an unaligned address, a bad timing.
  CHECK(rig.engine.program_scanout(6, cea_1080p(), surface_1080p(0)) == ES::BadArgument);
  CHECK(rig.engine.flip(0, 0x100000, false) == ES::BadArgument);
  CHECK(rig.engine.flip(1, 0xF400900010ull, false) == ES::BadArgument);
  CHECK(rig.engine.flip_pending(7, &pending) == ES::BadArgument);
  disp::AmdDceTiming bad = cea_1080p();
  bad.h_active = 2300;   // beyond the total
  rig.gpu.clear_log();
  CHECK(rig.engine.program_scanout(2, bad, surface_1080p(0x100000)) == ES::BadArgument);
  CHECK_EQ(rig.engine.active_crtcs(), 1u << 1);
  // Disabled: the surface off, then EnableCRTC (crtc 1, disable).
  rig.gpu.clear_log();
  CHECK(rig.engine.disable_scanout(1) == ES::Done);
  CHECK_EQ(rig.at(R::GrphEnable, 1) & 1, 0);
  CHECK_EQ(rig.gpu.peek(kCrtcRecord) & 0xFFFF, 0x0001);
  CHECK_EQ(rig.engine.active_crtcs(), 0);
  CHECK(rig.engine.disable_scanout(9) == ES::BadArgument);
}

void test_scanout_failure() {
  Board b = standard_board();
  b.failing_crtc = true;
  Rig rig(b);
  CHECK(rig.open());
  CHECK(rig.engine.start() == ES::Done);
  // EnableCRTC fails: the surface is turned off again and the CRTC is not counted.
  CHECK(rig.engine.program_scanout(0, cea_1080p(), surface_1080p(0x200000)) == ES::Failed);
  CHECK_EQ(rig.at(R::GrphEnable, 0) & 1, 0);
  CHECK_EQ(rig.engine.active_crtcs(), 0);
}

// --- stop, restart

void test_stop_restart() {
  Rig rig;
  CHECK(rig.open());
  CHECK(rig.engine.start() == ES::Done);
  CHECK(rig.engine.program_scanout(0, cea_1080p(), surface_1080p(0x200000)) == ES::Done);
  CHECK(rig.engine.program_scanout(3, cea_1080p(), surface_1080p(0x800000)) == ES::Done);
  rig.gpu.clear_log();
  rig.engine.stop();
  CHECK(!rig.engine.started());
  CHECK_EQ(rig.engine.active_crtcs(), 0);
  // Both CRTCs disabled through EnableCRTC (0 then 3), their surfaces off; every HPD interrupt and pin off.
  const std::vector<uint32_t> crtc = rig.gpu.writes_to(kCrtcRecord);
  CHECK_EQ(crtc.size(), 2);
  if (crtc.size() == 2) {
    CHECK_EQ(crtc[0] & 0xFFFF, 0x0000);
    CHECK_EQ(crtc[1] & 0xFFFF, 0x0003);
  }
  CHECK_EQ(rig.at(R::GrphEnable, 0) & 1, 0);
  CHECK_EQ(rig.at(R::GrphEnable, 3) & 1, 0);
  for (uint32_t pin = 0; pin < 6; ++pin) {
    CHECK_EQ((rig.at(R::DcHpdControl, pin) >> 28) & 1, 0);
    CHECK_EQ((rig.at(R::DcHpdIntControl, pin) >> 16) & 1, 0);
    CHECK_EQ((rig.at(R::DcHpdIntControl, pin) >> 24) & 1, 0);
  }
  rig.engine.stop();   // idempotent
  bool connected = false;
  CHECK(rig.engine.connected(0, &connected) == ES::NotStarted);
  // Resume: the whole sequence again.
  rig.gpu.clear_log();
  CHECK(rig.engine.start() == ES::Done);
  CHECK_EQ(rig.gpu.writes_to(kGatingRecord).size(), 7);
  CHECK_EQ(rig.engine.report().connectors, 3);
  CHECK_EQ((rig.at(R::DcHpdControl, 0) >> 28) & 1, 1);
  // A start while running restarts (the scan-out is turned off first).
  CHECK(rig.engine.program_scanout(0, cea_1080p(), surface_1080p(0x200000)) == ES::Done);
  CHECK(rig.engine.start() == ES::Done);
  CHECK_EQ(rig.engine.active_crtcs(), 0);
}

// --- threads

void test_threads() {
  Rig rig;
  CHECK(rig.open());
  CHECK(rig.engine.start() == ES::Done);
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (uint32_t n = 0; n < 4; ++n) {
    threads.emplace_back([&rig, &failures, n] {
      for (uint32_t i = 0; i < 100; ++i) {
        bool connected = false;
        if (n < 2) {
          failures += rig.engine.handle_hotplug(n == 0 ? 0 : 2, &connected) != ES::Done;
          failures += rig.engine.connected(n, &connected) != ES::Done;
          failures += rig.engine.handle_hpd_rx(0) != ES::Done;
        } else {
          const uint32_t crtc = n;   // CRTCs 2 and 3
          failures += rig.engine.program_scanout(crtc, cea_1080p(), surface_1080p(0x100000 * (i + 1))) != ES::Done;
          failures += rig.engine.flip(crtc, 0x100000 * (i + 2), (i & 1) != 0) != ES::Done;
          failures += rig.engine.disable_scanout(crtc) != ES::Done;
        }
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(failures.load(), 0);
  CHECK_EQ(rig.engine.active_crtcs(), 0);
}


// 12.15 on connect: the EDID and the DPCD of each connector, through the sink model and through the board's VBIOS tables.
void test_edid() {
  using Reply = fakepolaris::FakeAmdPolarisSink::Reply;
  {
    Rig rig;
    fakepolaris::FakeAmdPolarisSink sink;
    sink.edid = fakepolaris::make_edid(1, 4);
    rig.engine.set_channel_tables(&sink);
    ByteBuffer out(rig.allocator);
    CHECK(rig.engine.read_edid(0, &out) == ES::NotStarted);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    // DP (connector 0): I2C over AUX on line 0x90, HPD1.
    CHECK(rig.engine.read_edid(0, &out) == ES::Done);
    CHECK_EQ(out.size(), 256);
    for (uint32_t i = 0; i < 256; ++i) CHECK_EQ(out.view()[i], sink.edid[i]);
    for (const auto& t : sink.log()) {
      CHECK_EQ(t.channel, 0x90);
      CHECK_EQ(t.hpd, 0);
    }
    CHECK(sink.i2c_log().empty());
    // HDMI (1) and DVI (2): the hardware I2C table on their DDC lines.
    sink.reset_logs();
    CHECK(rig.engine.read_edid(1, &out) == ES::Done);
    CHECK_EQ(out.size(), 256);
    CHECK(rig.engine.read_edid(2, &out) == ES::Done);
    CHECK(sink.log().empty());
    const auto i2c = sink.i2c_log();
    CHECK(!i2c.empty());
    CHECK_EQ(i2c.front().line, 0x91);
    CHECK_EQ(i2c.back().line, 0x92);
    CHECK(rig.engine.aux_failure() == AuxFailure::None);
    // A connector that does not exist.
    CHECK(rig.engine.read_edid(3, &out) == ES::BadArgument);

    // DPCD: the receiver capabilities of the DP sink; none on HDMI.
    for (uint32_t i = 0; i < 16; ++i) sink.dpcd[i] = static_cast<uint8_t>(0x10 + i);
    uint8_t caps[16] = {};
    CHECK(rig.engine.read_dpcd(0, 0x000, ByteView(caps, 16)) == ES::Done);
    CHECK_EQ(caps[1], 0x11);
    CHECK(rig.engine.read_dpcd(1, 0x000, ByteView(caps, 16)) == ES::BadArgument);
    CHECK(rig.engine.read_dpcd(0, 0x000, ByteView()) == ES::BadArgument);
    const uint8_t d0 = 1;
    CHECK(rig.engine.write_dpcd(0, 0x600, ConstByteView(&d0, 1)) == ES::Done);
    CHECK_EQ(sink.dpcd[0x600], 1);
    CHECK(rig.engine.write_dpcd(0, 0x600, ConstByteView()) == ES::BadArgument);
    CHECK(rig.engine.read_dpcd(0, 0xFFFFF, ByteView(caps, 2)) == ES::BadArgument);
    // A sink that NACKs: Failed, and why.
    sink.always(0x90, Reply::Nack);
    CHECK(rig.engine.read_dpcd(0, 0x000, ByteView(caps, 1)) == ES::Failed);
    CHECK(rig.engine.aux_failure() == AuxFailure::Nack);
    CHECK(rig.engine.read_edid(0, &out) == ES::Failed);
    CHECK(rig.engine.aux_failure() == AuxFailure::Nack);
    sink.clear(0x90);
    // A dead DDC line.
    sink.i2c_error = amd_atom::AtomError::I2cFailed;
    CHECK(rig.engine.read_edid(1, &out) == ES::Failed);
    sink.i2c_error = amd_atom::AtomError::None;
    // After stop: not started.
    rig.engine.stop();
    CHECK(rig.engine.read_edid(0, &out) == ES::NotStarted);
  }
  {
    // No DDC record, and a line the hardware I2C engine cannot drive (bit 7 clear) on HDMI; a DP connector on such a line still works.
    Board b;
    b.paths = {{kDfp1, kConnHdmi, kUniphyA, kHpdGpio[0], 0}, {kDfp2, kConnHdmi, kUniphyD, kHpdGpio[2], 0x12},
               {kDfp3, kConnDp, kUniphyE, kHpdGpio[4], 0x13}};
    Rig rig(b);
    fakepolaris::FakeAmdPolarisSink sink;
    rig.engine.set_channel_tables(&sink);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    ByteBuffer out(rig.allocator);
    CHECK(rig.engine.read_edid(0, &out) == ES::NotSupported);
    CHECK(rig.engine.read_edid(1, &out) == ES::NotSupported);
    CHECK(rig.engine.read_edid(2, &out) == ES::Done);
    CHECK_EQ(sink.log().front().channel, 0x13);
    CHECK_EQ(sink.log().front().hpd, 4);
  }
  {
    // Through the board's own VBIOS tables: the parameters each table is called with (AtomBios.md 12.6, 12.7).
    Rig rig;
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    ByteBuffer out(rig.allocator);
    // HDMI: the last run is the 128-byte read of block 0 (scratch zeros never check, so all four tries run).
    CHECK(rig.engine.read_edid(1, &out) == ES::Failed);
    CHECK_EQ(rig.byte(kI2cRecord, 0), amd_atom::kHwI2cSpeedKhz);
    CHECK_EQ(rig.byte(kI2cRecord, 4), 0);      // ucFlag: HW_I2C_READ
    CHECK_EQ(rig.byte(kI2cRecord, 5), 128);    // ucTransBytes
    CHECK_EQ(rig.byte(kI2cRecord, 6), 0xA0);   // 0x50 << 1
    CHECK_EQ(rig.byte(kI2cRecord, 7), 0x91);   // ucLineNumber
    // DP: the table ACKs a read with no data: a short reply. The last run is the stop on line 0x90 with HPD1 (0).
    CHECK(rig.engine.read_edid(0, &out) == ES::Failed);
    CHECK(rig.engine.aux_failure() == AuxFailure::ShortReply);
    CHECK_EQ(rig.byte(kAuxRecord, 0), amd_atom::kAuxRequestOffset);   // lpAuxRequest
    CHECK_EQ(rig.byte(kAuxRecord, 2), amd_atom::kAuxReplyOffset);     // lpDataOut
    CHECK_EQ(rig.byte(kAuxRecord, 4), 0x90);                          // ucChannelID
    CHECK_EQ(rig.byte(kAuxRecord, 7), 0);                             // ucHPD_ID
    // A native write through the table: an ACK with no M byte takes everything.
    const uint8_t d0 = 1;
    CHECK(rig.engine.write_dpcd(0, 0x600, ConstByteView(&d0, 1)) == ES::Done);
  }
}

// EDID reads on two connectors while hot-plug interrupts are handled on others.
void test_edid_threads() {
  Rig rig;
  fakepolaris::FakeAmdPolarisSink sink;
  sink.edid = fakepolaris::make_edid(2, 6);
  rig.engine.set_channel_tables(&sink);
  CHECK(rig.open());
  CHECK(rig.engine.start() == ES::Done);
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (uint32_t n = 0; n < 4; ++n) {
    threads.emplace_back([&rig, &failures, &sink, n] {
      for (uint32_t i = 0; i < 25; ++i) {
        if (n < 3) {
          ByteBuffer out(rig.allocator);
          // Two threads on the DP connector (serialised by its channel lock), one on HDMI (blocks 0 and 1 only).
          const uint32_t connector = n == 2 ? 1 : 0;
          failures += rig.engine.read_edid(connector, &out) != ES::Done;
          failures += out.size() != (connector == 0 ? 384u : 256u);
          for (uint32_t b = 128; b < out.size(); ++b) failures += out.view()[b] != sink.edid[b];
        } else {
          bool connected = false;
          failures += rig.engine.handle_hotplug(4, &connected) != ES::Done;
        }
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(failures.load(), 0);
}

// --- the output path (AtomBios.md 12.8, 12.10, 12.11, 15.3; DisplayCore.md 12.7, 12.12)

namespace atomc = amd_atom::legacy;
using amd_atom::AtomConnectorType;
using fakepolaris::FakeAmdPolarisSink;

// The action byte (byte 1) of every call of a table whose record starts at `record` (DIGxEncoderControl crev 5, TransmitterControl
// crev 6: both carry the action in byte 1 of dword 0).
std::vector<uint8_t> actions(Rig& rig, uint32_t record) {
  std::vector<uint8_t> out;
  for (const uint32_t v : rig.gpu.writes_to(record)) out.push_back(static_cast<uint8_t>(v >> 8));
  return out;
}
bool has(const std::vector<uint8_t>& list, uint32_t value) {
  for (const uint8_t v : list) {
    if (v == value) return true;
  }
  return false;
}
uint32_t scratch(Rig& rig, uint32_t n) { return rig.gpu.peek(rig.bios.plan().scratch_base + n); }

DisplayOutputMode mode_1080p() {
  DisplayOutputMode m;
  m.timing = cea_1080p();
  m.pixel_clock_khz = 148500;
  return m;
}

DisplayConnector connector_of(AtomConnectorType type, bool dual_link = false) {
  DisplayConnector c;
  c.type = type;
  c.uniphy = true;
  c.dual_link = dual_link;
  return c;
}

void test_output_helpers() {
  using AT = AtomConnectorType;
  OutputSignal s = OutputSignal::Dvi;
  CHECK(output_signal(connector_of(AT::DisplayPort), 594000, &s) == ES::Done && s == OutputSignal::DisplayPort);
  CHECK(output_signal(connector_of(AT::Edp), 138500, &s) == ES::Done && s == OutputSignal::Edp);
  CHECK(output_signal(connector_of(AT::HdmiA), 148500, &s) == ES::Done && s == OutputSignal::Dvi);
  CHECK(output_signal(connector_of(AT::HdmiA), 165000, &s) == ES::Done && s == OutputSignal::Dvi);
  CHECK(output_signal(connector_of(AT::HdmiA), 165001, &s) == ES::NotSupported);   // HDMI mode (above 165 MHz) is not offered
  CHECK(output_signal(connector_of(AT::DviD), 268500, &s) == ES::NotSupported);    // a single-link connector
  CHECK(output_signal(connector_of(AT::DviD, true), 268500, &s) == ES::Done && s == OutputSignal::DviDualLink);
  CHECK(output_signal(connector_of(AT::DviI, true), 330000, &s) == ES::Done && s == OutputSignal::DviDualLink);
  CHECK(output_signal(connector_of(AT::DviI, true), 330001, &s) == ES::NotSupported);
  CHECK(output_signal(connector_of(AT::Lvds), 70000, &s) == ES::NotSupported);
  CHECK(output_signal(connector_of(AT::Vga), 70000, &s) == ES::NotSupported);
  CHECK(output_signal(connector_of(AT::DisplayPort), 0, &s) == ES::BadArgument);
  DisplayConnector bridge = connector_of(AT::DisplayPort);
  bridge.uniphy = false;
  CHECK(output_signal(bridge, 148500, &s) == ES::NotSupported);
  for (const OutputSignal v : {OutputSignal::DisplayPort, OutputSignal::Edp, OutputSignal::Dvi, OutputSignal::DviDualLink}) {
    CHECK(output_signal_name(v)[0] != 'u');
  }

  // PLLs: DCE 11.2 / 11.22 the DP DTO and the combo PHY PLLs; DCE 10 / 11.0 DCPLL and PPLL1, PPLL2.
  uint8_t pll = 0;
  CHECK(output_pll(disp::AmdDisplayVersion::Dce112, OutputSignal::DisplayPort, 4, 0, &pll) && pll == atomc::ATOM_DP_DTO);
  CHECK(output_pll(disp::AmdDisplayVersion::Dce1122, OutputSignal::Edp, 0, 0, &pll) && pll == atomc::ATOM_DP_DTO);
  CHECK(output_pll(disp::AmdDisplayVersion::Dce112, OutputSignal::Dvi, 0, 0, &pll) && pll == atomc::ATOM_COMBOPHY_PLL0);
  CHECK(output_pll(disp::AmdDisplayVersion::Dce112, OutputSignal::DviDualLink, 5, ~0u, &pll) && pll == atomc::ATOM_COMBOPHY_PLL5);
  CHECK(!output_pll(disp::AmdDisplayVersion::Dce112, OutputSignal::Dvi, 6, 0, &pll));   // UNIPHY G: no combo PHY PLL listed
  CHECK(output_pll(disp::AmdDisplayVersion::Dce100, OutputSignal::DisplayPort, 0, ~0u, &pll) && pll == atomc::ATOM_DCPLL);
  CHECK(output_pll(disp::AmdDisplayVersion::Dce110, OutputSignal::Dvi, 3, 0, &pll) && pll == atomc::ATOM_PPLL1);
  CHECK(output_pll(disp::AmdDisplayVersion::Dce100, OutputSignal::Dvi, 3, 1u << atomc::ATOM_PPLL1, &pll) && pll == atomc::ATOM_PPLL2);
  CHECK(!output_pll(disp::AmdDisplayVersion::Dce100, OutputSignal::Dvi, 3, (1u << atomc::ATOM_PPLL1) | (1u << atomc::ATOM_PPLL2), &pll));

  // DP link settings: 12.8's choice first, then 12.12's order.
  amd_atom::AtomDpLinkConfig links[kDpLinkSettings];
  const ArrayView<amd_atom::AtomDpLinkConfig> view(links, kDpLinkSettings);
  uint32_t n = dp_link_candidates(148500, 8, 540000, 4, view);
  CHECK_EQ(n, 3);
  CHECK(links[0].rate_khz == 162000 && links[0].lanes == 4);
  CHECK(links[1].rate_khz == 540000 && links[1].lanes == 1);
  CHECK(links[2].rate_khz == 270000 && links[2].lanes == 2);
  n = dp_link_candidates(148500, 8, 270000, 2, view);   // a two-lane HBR sink
  CHECK_EQ(n, 1);
  CHECK(links[0].rate_khz == 270000 && links[0].lanes == 2);
  n = dp_link_candidates(297000, 8, 810000, 4, view);   // HBR3 sinks are driven at HBR2 at most
  CHECK_EQ(n, 1);
  CHECK(links[0].rate_khz == 270000 && links[0].lanes == 4);
  n = dp_link_candidates(25175, 8, 540000, 4, view);   // every setting carries VGA
  CHECK_EQ(n, 1);   // 1xRBR first: the last entry of 12.12's order
  CHECK(links[0].rate_khz == 162000 && links[0].lanes == 1);
  CHECK_EQ(dp_link_candidates(594000, 8, 540000, 4, view), 1);   // 4K60: 4xHBR2 only (4 x 540000 x 8 / 24 = 720000)
  CHECK(links[0].rate_khz == 540000 && links[0].lanes == 4);
  CHECK_EQ(dp_link_candidates(800000, 8, 540000, 4, view), 0);
  CHECK_EQ(dp_link_candidates(148500, 8, 540000, 4, ArrayView<amd_atom::AtomDpLinkConfig>(links, 2)), 2);
  CHECK_EQ(dp_link_candidates(148500, 8, 540000, 4, ArrayView<amd_atom::AtomDpLinkConfig>()), 0);

  uint8_t index = 0;
  CHECK(device_index_of(kDfp1, &index) && index == atomc::ATOM_DEVICE_DFP1_INDEX);
  CHECK(device_index_of(kDfp3, &index) && index == atomc::ATOM_DEVICE_DFP3_INDEX);
  CHECK(device_index_of(kLcd1, &index) && index == atomc::ATOM_DEVICE_LCD1_INDEX);
  CHECK(!device_index_of(0, &index));
  CHECK(!device_index_of(kDfp1 | kDfp2, &index));
  CHECK(!device_index_of(0x1000, &index));   // beyond DFP5
}

// A DP 1.2 receiver: HBR2, four lanes, enhanced framing, no TPS3; the link trains once the swing reaches `swing`.
void dp_sink(FakeAmdPolarisSink& sink, uint8_t swing = 1) {
  sink.set_receiver(0x12, 0x14, 0x84);
  sink.training = true;
  sink.needed_swing = swing;
}

void test_output_dp() {
  Rig rig;
  FakeAmdPolarisSink sink;
  dp_sink(sink);
  rig.engine.set_channel_tables(&sink);
  CHECK(rig.open());
  DisplayOutputState state;
  CHECK(rig.engine.enable_output(0, 0, mode_1080p(), surface_1080p(0xF400000000ull)) == ES::NotStarted);
  CHECK(rig.engine.output_state(0, &state) == ES::NotStarted);
  CHECK(rig.engine.start() == ES::Done);
  rig.gpu.clear_log();
  CHECK(rig.engine.enable_output(0, 0, mode_1080p(), surface_1080p(0xF400000000ull)) == ES::Done);
  CHECK(rig.engine.output_state(0, &state) == ES::Done);
  CHECK(state.active);
  CHECK_EQ(state.crtc, 0);
  CHECK(state.signal == OutputSignal::DisplayPort);
  CHECK_EQ(state.pll, atomc::ATOM_DP_DTO);
  CHECK_EQ(state.lanes, 4);
  CHECK_EQ(state.link_rate_khz, 162000);
  CHECK_EQ(state.lane_set & 0x3, 1);
  CHECK_EQ(state.training_attempts, 1);
  CHECK_EQ(state.panel_mode, atomc::DP_PANEL_MODE_EXTERNAL_DP_MODE);
  CHECK_EQ(state.dpcd_revision, 0x12);
  CHECK_EQ(rig.engine.active_crtcs(), 1);
  // SetPixelClock crev 7: 1485000 x 100 Hz, the DP DTO, UNIPHY, DP mode, CRTC 0.
  CHECK_EQ(rig.gpu.peek(kPixelRecord), 1485000);
  CHECK_EQ(rig.byte(kPixelRecord, 4), atomc::ATOM_DP_DTO);
  CHECK_EQ(rig.byte(kPixelRecord, 5), atomc::ENCODER_OBJECT_ID_INTERNAL_UNIPHY);
  CHECK_EQ(rig.byte(kPixelRecord, 6), atomc::ATOM_ENCODER_MODE_DP);
  CHECK_EQ(rig.byte(kPixelRecord, 8), 0);
  // No spread-spectrum call on DCE 11.2.
  CHECK(rig.gpu.writes_to(kSsRecord).empty());
  // SelectCRTC_Source crev 3: CRTC 0 to DIG1 in DP mode, 8 bpc.
  uint8_t bpc = 0;
  CHECK(amd_atom::bpc_code(8, &bpc));
  CHECK_EQ(rig.byte(kSelectRecord, 0), 0);
  CHECK_EQ(rig.byte(kSelectRecord, 1), atomc::ASIC_INT_DIG1_ENCODER_ID);
  CHECK_EQ(rig.byte(kSelectRecord, 2), atomc::ATOM_ENCODER_MODE_DP);
  CHECK_EQ(rig.byte(kSelectRecord, 3), bpc);
  // DIGxEncoderControl crev 5 in the order of 12.10 and 12.8.
  const std::vector<uint8_t> dig = actions(rig, kDigRecord);
  const std::vector<uint8_t> expected = {
      atomc::ATOM_ENCODER_CMD_SETUP, atomc::ATOM_ENCODER_CMD_SETUP_PANEL_MODE, atomc::ATOM_ENCODER_CMD_DP_LINK_TRAINING_START,
      atomc::ATOM_ENCODER_CMD_DP_LINK_TRAINING_PATTERN1, atomc::ATOM_ENCODER_CMD_DP_LINK_TRAINING_PATTERN2,
      atomc::ATOM_ENCODER_CMD_DP_LINK_TRAINING_COMPLETE, atomc::ATOM_ENCODER_CMD_DP_VIDEO_ON};
  CHECK(dig == expected);
  // The stream setup (the first call): DIG 0, DP, 4 lanes, 148500 / 10, 8 bpc, 162000 / 27000.
  const std::vector<uint32_t> dig0 = rig.gpu.writes_to(kDigRecord), dig1 = rig.gpu.writes_to(kDigRecord + 1),
                              dig2 = rig.gpu.writes_to(kDigRecord + 2);
  CHECK(!dig0.empty() && !dig1.empty() && !dig2.empty());
  if (!dig0.empty() && !dig1.empty() && !dig2.empty()) {
    CHECK_EQ(dig0[0], 0x04000F00u);   // ucDigId 0, SETUP, DP, 4 lanes
    CHECK_EQ(dig1[0], 14850);
    CHECK_EQ(dig2[0] & 0xFFFF, (6u << 8) | bpc);
  }
  // The transmitter: ENABLE at 162000 / 10 on 4 lanes, then SETUP_VSEMPH (lane set 0, then the requested swing 1).
  const std::vector<uint8_t> tx = actions(rig, kTransmitterRecord);
  CHECK(!tx.empty() && tx[0] == atomc::ATOM_TRANSMITTER_ACTION_ENABLE);
  CHECK(has(tx, atomc::ATOM_TRANSMITTER_ACTION_SETUP_VSEMPH));
  const std::vector<uint32_t> tx0 = rig.gpu.writes_to(kTransmitterRecord), tx1 = rig.gpu.writes_to(kTransmitterRecord + 1);
  if (!tx0.empty() && !tx1.empty()) {
    CHECK_EQ(tx0[0] >> 24, 4);
    CHECK_EQ(tx1[0], 16200);
    CHECK_EQ((tx0.back() >> 16) & 0xFF, 1);   // the last lane set: swing 1
  }
  // The sink: RBR, four lanes with enhanced framing, the pattern off after training, D0.
  CHECK_EQ(sink.dpcd[0x100], 0x06);
  CHECK_EQ(sink.dpcd[0x101], 0x84);
  CHECK_EQ(sink.dpcd[0x102], 0);
  CHECK_EQ(sink.dpcd[0x600], 1);
  // The connection bits of DFP1.
  CHECK((scratch(rig, 0) & atomc::ATOM_S0_DFP1) != 0);
  CHECK((scratch(rig, 3) & atomc::ATOM_S3_DFP1_ACTIVE) != 0);

  // Refusals: lit already, a CRTC in use, a CRTC beyond the part, a connector that does not exist, a clock of 0.
  rig.gpu.clear_log();
  CHECK(rig.engine.enable_output(0, 1, mode_1080p(), surface_1080p(0x100000)) == ES::BadArgument);
  CHECK(rig.engine.enable_output(1, 0, mode_1080p(), surface_1080p(0x100000)) == ES::BadArgument);
  CHECK(rig.engine.enable_output(1, 6, mode_1080p(), surface_1080p(0x100000)) == ES::BadArgument);
  CHECK(rig.engine.enable_output(9, 1, mode_1080p(), surface_1080p(0x100000)) == ES::BadArgument);
  DisplayOutputMode zero = mode_1080p();
  zero.pixel_clock_khz = 0;
  CHECK(rig.engine.enable_output(1, 1, zero, surface_1080p(0x100000)) == ES::BadArgument);
  CHECK(rig.gpu.writes().empty());
  CHECK(rig.engine.output_state(9, &state) == ES::BadArgument);
  CHECK(rig.engine.disable_output(1) == ES::BadArgument);

  // Disabled: VIDEO_OFF, the sink to D3, transmitter DISABLE, the scan-out off, the device no longer active (still connected: HPD1
  // reads plugged).
  rig.set(R::DcHpdIntStatus, 0, 1u << 4);
  rig.gpu.clear_log();
  CHECK(rig.engine.disable_output(0) == ES::Done);
  CHECK(actions(rig, kDigRecord) == std::vector<uint8_t>{atomc::ATOM_ENCODER_CMD_DP_VIDEO_OFF});
  CHECK(actions(rig, kTransmitterRecord) == std::vector<uint8_t>{atomc::ATOM_TRANSMITTER_ACTION_DISABLE});
  CHECK_EQ(sink.dpcd[0x600], 2);
  CHECK_EQ(rig.engine.active_crtcs(), 0);
  CHECK((scratch(rig, 3) & atomc::ATOM_S3_DFP1_ACTIVE) == 0);
  CHECK((scratch(rig, 0) & atomc::ATOM_S0_DFP1) != 0);
  CHECK(rig.engine.output_state(0, &state) == ES::Done);
  CHECK(!state.active);
  CHECK(rig.engine.disable_output(0) == ES::BadArgument);

  // A CRTC another scan-out holds.
  CHECK(rig.engine.program_scanout(2, cea_1080p(), surface_1080p(0x100000)) == ES::Done);
  CHECK(rig.engine.enable_output(0, 2, mode_1080p(), surface_1080p(0x100000)) == ES::BadArgument);
  CHECK(rig.engine.disable_scanout(2) == ES::Done);

  // Lit again, then stop(): the disable sequence runs first.
  CHECK(rig.engine.enable_output(0, 3, mode_1080p(), surface_1080p(0x100000)) == ES::Done);
  rig.gpu.clear_log();
  rig.engine.stop();
  CHECK(has(actions(rig, kDigRecord), atomc::ATOM_ENCODER_CMD_DP_VIDEO_OFF));
  CHECK(has(actions(rig, kTransmitterRecord), atomc::ATOM_TRANSMITTER_ACTION_DISABLE));
  CHECK_EQ(rig.engine.active_crtcs(), 0);
  CHECK(rig.engine.start() == ES::Done);
  CHECK(rig.engine.output_state(0, &state) == ES::Done);
  CHECK(!state.active);
}

void test_output_dp_training() {
  {
    // The sink cannot recover the clock on four lanes: 12.12's fallback to one lane of HBR2 after a 50 ms wait.
    Rig rig;
    FakeAmdPolarisSink sink;
    dp_sink(sink, 0);
    sink.max_lanes = 1;
    rig.engine.set_channel_tables(&sink);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    const uint64_t before = rig.time.now_us();
    CHECK(rig.engine.enable_output(0, 0, mode_1080p(), surface_1080p(0x100000)) == ES::Done);
    CHECK(rig.time.now_us() - before >= kDpRetryDelayStepUs);
    DisplayOutputState state;
    CHECK(rig.engine.output_state(0, &state) == ES::Done);
    CHECK_EQ(state.training_attempts, 2);
    CHECK_EQ(state.lanes, 1);
    CHECK_EQ(state.link_rate_khz, 540000);
    CHECK_EQ(sink.dpcd[0x100], 0x14);
    CHECK_EQ(sink.dpcd[0x101] & 0x1F, 1);
  }
  {
    // A link that never trains: three settings carry the stream, so three attempts; then nothing stays lit.
    Rig rig;
    FakeAmdPolarisSink sink;
    dp_sink(sink, 0);
    sink.eq_fails = true;
    rig.engine.set_channel_tables(&sink);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    rig.gpu.clear_log();
    const uint64_t before = rig.time.now_us();
    CHECK(rig.engine.enable_output(0, 0, mode_1080p(), surface_1080p(0x100000)) == ES::Failed);
    CHECK(rig.time.now_us() - before >= 3 * kDpRetryDelayStepUs);   // 50 + 100 ms
    uint32_t starts = 0;
    for (const uint8_t a : actions(rig, kDigRecord)) starts += a == atomc::ATOM_ENCODER_CMD_DP_LINK_TRAINING_START;
    CHECK_EQ(starts, 3);
    CHECK(!has(actions(rig, kDigRecord), atomc::ATOM_ENCODER_CMD_DP_VIDEO_ON));
    const std::vector<uint8_t> tx = actions(rig, kTransmitterRecord);
    CHECK(!tx.empty() && tx.back() == atomc::ATOM_TRANSMITTER_ACTION_DISABLE);
    CHECK_EQ(rig.engine.active_crtcs(), 0);
    CHECK_EQ(rig.at(R::GrphEnable, 0) & 1, 0);
    CHECK((scratch(rig, 3) & atomc::ATOM_S3_DFP1_ACTIVE) == 0);
    DisplayOutputState state;
    CHECK(rig.engine.output_state(0, &state) == ES::Done);
    CHECK(!state.active);
  }
  {
    // A sink that does not answer: Failed before any clock or CRTC is touched.
    Rig rig;
    FakeAmdPolarisSink sink;
    dp_sink(sink);
    rig.engine.set_channel_tables(&sink);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    sink.always(0x90, FakeAmdPolarisSink::Reply::Nack);
    rig.gpu.clear_log();
    CHECK(rig.engine.enable_output(0, 0, mode_1080p(), surface_1080p(0x100000)) == ES::Failed);
    CHECK(rig.gpu.writes_to(kPixelRecord).empty());
    CHECK(rig.gpu.writes_to(kDtdRecord).empty());
    CHECK_EQ(rig.engine.active_crtcs(), 0);
    sink.clear(0x90);
    // A mode no link carries.
    DisplayOutputMode big = mode_1080p();
    big.pixel_clock_khz = 900000;
    CHECK(rig.engine.enable_output(0, 0, big, surface_1080p(0x100000)) == ES::NotSupported);
    CHECK(rig.gpu.writes_to(kPixelRecord).empty());
    // A DP 1.2 sink with TPS3 trains with pattern 3.
    sink.dpcd[0x002] = 0xC4;
    rig.gpu.clear_log();
    CHECK(rig.engine.enable_output(0, 0, mode_1080p(), surface_1080p(0x100000)) == ES::Done);
    CHECK(has(actions(rig, kDigRecord), atomc::ATOM_ENCODER_CMD_DP_LINK_TRAINING_PATTERN3));
    CHECK(!has(actions(rig, kDigRecord), atomc::ATOM_ENCODER_CMD_DP_LINK_TRAINING_PATTERN2));
  }
}

void test_output_tmds() {
  {
    // Tonga (DCE 10): HDMI in DVI mode on UNIPHY D with PPLL1, spread spectrum off first; DVI on UNIPHY E takes PPLL2.
    Rig rig(standard_board(), Chip::Tonga);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    rig.gpu.clear_log();
    CHECK(rig.engine.enable_output(1, 0, mode_1080p(), surface_1080p(0x100000)) == ES::Done);
    DisplayOutputState state;
    CHECK(rig.engine.output_state(1, &state) == ES::Done);
    CHECK(state.signal == OutputSignal::Dvi);
    CHECK_EQ(state.pll, atomc::ATOM_PPLL1);
    CHECK_EQ(state.lanes, 4);
    CHECK_EQ(state.training_attempts, 0);
    // EnableSpreadSpectrumOnPPLL crev 3 with the disable action (ucEnable, byte 3, 0) on P1PLL (type byte 2: the PLL select 0).
    CHECK_EQ(rig.gpu.writes_to(kSsRecord).size(), 1);
    CHECK_EQ(rig.byte(kSsRecord, 3), 0);
    CHECK_EQ(rig.byte(kSsRecord, 2) & 0x0C, 0);
    CHECK_EQ(rig.byte(kPixelRecord, 4), atomc::ATOM_PPLL1);
    CHECK_EQ(rig.byte(kPixelRecord, 5), atomc::ENCODER_OBJECT_ID_INTERNAL_UNIPHY1);
    CHECK_EQ(rig.byte(kPixelRecord, 6), atomc::ATOM_ENCODER_MODE_DVI);
    CHECK_EQ(rig.byte(kPixelRecord, 7) & atomc::PIXEL_CLOCK_V7_MISC_DVI_DUALLINK_EN, 0);   // single link
    // DIG 3 (D): SETUP only (no DP commands), DVI mode, 4 lanes.
    CHECK(actions(rig, kDigRecord) == std::vector<uint8_t>{atomc::ATOM_ENCODER_CMD_SETUP});
    CHECK_EQ(rig.gpu.peek(kDigRecord), 0x04020F03u);
    CHECK_EQ(rig.byte(kSelectRecord, 1), amd_atom::asic_dig_encoder_id(3));   // ASIC_INT_DIG4_ENCODER_ID
    CHECK(actions(rig, kTransmitterRecord) == std::vector<uint8_t>{atomc::ATOM_TRANSMITTER_ACTION_ENABLE});
    CHECK_EQ(rig.gpu.peek(kTransmitterRecord + 1), 14850);   // the TMDS clock / 10
    CHECK((scratch(rig, 3) & atomc::ATOM_S3_DFP2_ACTIVE) != 0);
    CHECK(rig.engine.enable_output(2, 1, mode_1080p(), surface_1080p(0x900000)) == ES::Done);
    CHECK(rig.engine.output_state(2, &state) == ES::Done);
    CHECK_EQ(state.pll, atomc::ATOM_PPLL2);
    // DP on Tonga: the DCPLL.
    FakeAmdPolarisSink sink;
    dp_sink(sink, 0);
    rig.engine.set_channel_tables(&sink);
    CHECK(rig.engine.enable_output(0, 2, mode_1080p(), surface_1080p(0x1100000)) == ES::Done);
    CHECK(rig.engine.output_state(0, &state) == ES::Done);
    CHECK_EQ(state.pll, atomc::ATOM_DCPLL);
    // Both PLLs held: a third TMDS stream has none (after the HDMI output goes, PPLL1 is free again).
    CHECK(rig.engine.disable_output(1) == ES::Done);
    CHECK(rig.engine.enable_output(1, 3, mode_1080p(), surface_1080p(0x100000)) == ES::Done);
    CHECK(rig.engine.output_state(1, &state) == ES::Done);
    CHECK_EQ(state.pll, atomc::ATOM_PPLL1);
    // DVI-D single link above 165 MHz: refused before anything is written.
    CHECK(rig.engine.disable_output(2) == ES::Done);
    DisplayOutputMode fast = mode_1080p();
    fast.pixel_clock_khz = 268500;
    rig.gpu.clear_log();
    CHECK(rig.engine.enable_output(2, 1, fast, surface_1080p(0x100000)) == ES::NotSupported);
    CHECK(rig.gpu.writes().empty());
  }
  {
    // Polaris: dual-link DVI-D on UNIPHY E at 268.5 MHz: the combo PHY PLL 4, eight lanes, the dual-link bit of SetPixelClock.
    Board b;
    b.paths = {{kDfp1, 0x3104, kUniphyE, kHpdGpio[0], 0x90}};
    Rig rig(b);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    DisplayOutputMode fast = mode_1080p();
    fast.pixel_clock_khz = 268500;
    CHECK(rig.engine.enable_output(0, 0, fast, surface_1080p(0x100000)) == ES::Done);
    DisplayOutputState state;
    CHECK(rig.engine.output_state(0, &state) == ES::Done);
    CHECK(state.signal == OutputSignal::DviDualLink);
    CHECK_EQ(state.pll, atomc::ATOM_COMBOPHY_PLL0 + 4);
    CHECK_EQ(state.lanes, 8);
    CHECK_EQ(rig.byte(kPixelRecord, 7) & atomc::PIXEL_CLOCK_V7_MISC_DVI_DUALLINK_EN, atomc::PIXEL_CLOCK_V7_MISC_DVI_DUALLINK_EN);
    CHECK_EQ(rig.gpu.peek(kDigRecord) >> 24, 8);
    CHECK(rig.gpu.writes_to(kSsRecord).empty());
  }
}

void test_output_failures() {
  const auto lit_nothing = [](Rig& rig) {
    CHECK_EQ(rig.engine.active_crtcs(), 0);
    CHECK_EQ(rig.at(R::GrphEnable, 0) & 1, 0);
    CHECK((scratch(rig, 3) & atomc::ATOM_S3_DFP2_ACTIVE) == 0);
    DisplayOutputState state;
    CHECK(rig.engine.output_state(1, &state) == ES::Done);
    CHECK(!state.active);
  };
  {
    Board b = standard_board();
    b.failing_pixel = true;
    Rig rig(b);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    CHECK(rig.engine.enable_output(1, 0, mode_1080p(), surface_1080p(0x100000)) == ES::Failed);
    CHECK(rig.gpu.writes_to(kSelectRecord).empty());
    lit_nothing(rig);
  }
  {
    Board b = standard_board();
    b.failing_select = true;
    Rig rig(b);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    CHECK(rig.engine.enable_output(1, 0, mode_1080p(), surface_1080p(0x100000)) == ES::Failed);
    CHECK(rig.gpu.writes_to(kDtdRecord).empty());
    lit_nothing(rig);
  }
  {
    // The encoder table fails: the scan-out that was lit is turned off again, the transmitter disabled.
    Board b = standard_board();
    b.failing_dig = true;
    Rig rig(b);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    rig.gpu.clear_log();
    CHECK(rig.engine.enable_output(1, 0, mode_1080p(), surface_1080p(0x100000)) == ES::Failed);
    CHECK(!rig.gpu.writes_to(kDtdRecord).empty());
    CHECK(has(actions(rig, kTransmitterRecord), atomc::ATOM_TRANSMITTER_ACTION_DISABLE));
    lit_nothing(rig);
  }
  {
    // A bad timing: refused by the scan-out after the clock was set; nothing left lit.
    Rig rig;
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    DisplayOutputMode bad = mode_1080p();
    bad.timing.h_active = 2300;
    CHECK(rig.engine.enable_output(1, 0, bad, surface_1080p(0x100000)) == ES::BadArgument);
    lit_nothing(rig);
    // An output on a connector of a stopped engine.
    rig.engine.stop();
    CHECK(rig.engine.enable_output(1, 0, mode_1080p(), surface_1080p(0x100000)) == ES::NotStarted);
    CHECK(rig.engine.disable_output(1) == ES::NotStarted);
  }
}

void test_output_edp() {
  Board b;
  b.paths = {{kLcd1, kConnEdp, kUniphyA, kHpdGpio[0], 0x90}, {kDfp1, kConnHdmi, kUniphyD, kHpdGpio[1], 0x91}};
  {
    // Carrizo: the panel powered (POWER_ON, HPD1 asserted), internal DP2 mode, the DCPLL, the backlight at full after VIDEO_ON.
    Rig rig(b, Chip::Carrizo);
    FakeAmdPolarisSink sink;
    sink.set_receiver(0x12, 0x0A, 0x82, 0x01);
    sink.training = true;
    rig.engine.set_channel_tables(&sink);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    rig.set(R::DcHpdIntStatus, 0, 1u << 4);
    rig.gpu.clear_log();
    DisplayOutputMode panel = mode_1080p();
    panel.pixel_clock_khz = 138500;
    CHECK(rig.engine.enable_output(0, 0, panel, surface_1080p(0x100000)) == ES::Done);
    DisplayOutputState state;
    CHECK(rig.engine.output_state(0, &state) == ES::Done);
    CHECK(state.signal == OutputSignal::Edp);
    CHECK_EQ(state.pll, atomc::ATOM_DCPLL);
    CHECK_EQ(state.panel_mode, atomc::DP_PANEL_MODE_INTERNAL_DP2_MODE);
    CHECK_EQ(state.backlight, disp::kAmdBacklightFull);
    CHECK_EQ(sink.dpcd[0x10A], 1);   // EDP_CONFIGURATION_SET
    const std::vector<uint8_t> tx = actions(rig, kTransmitterRecord);
    CHECK(!tx.empty() && tx[0] == atomc::ATOM_TRANSMITTER_ACTION_POWER_ON);
    uint32_t power_ons = 0;
    for (const uint8_t a : tx) power_ons += a == atomc::ATOM_TRANSMITTER_ACTION_POWER_ON;
    CHECK_EQ(power_ons, 1);
    CHECK(!rig.writes(R::BlPwmCntl).empty());
    CHECK((scratch(rig, 3) & atomc::ATOM_S3_LCD1_ACTIVE) != 0);
    // The user dims the panel to half; disabled: the level saved, the backlight off, the panel powered off last.
    uint32_t half = 0;
    {
      // The level the panel reports after the PWM's duty is set to half of its period.
      rig.set(R::BlPwmCntl, 0, (rig.at(R::BlPwmCntl) & ~0xFFFFu) | 0x8000u);
    }
    rig.gpu.clear_log();
    CHECK(rig.engine.disable_output(0) == ES::Done);
    const std::vector<uint8_t> off = actions(rig, kTransmitterRecord);
    CHECK(!off.empty() && off.back() == atomc::ATOM_TRANSMITTER_ACTION_POWER_OFF);
    CHECK(!rig.writes(R::BlPwmCntl).empty());
    CHECK((scratch(rig, 3) & atomc::ATOM_S3_LCD1_ACTIVE) == 0);
    // Lit again: the saved level comes back rather than full scale.
    CHECK(rig.engine.enable_output(0, 0, panel, surface_1080p(0x100000)) == ES::Done);
    CHECK(rig.engine.output_state(0, &state) == ES::Done);
    half = state.backlight;
    CHECK(half != 0 && half < disp::kAmdBacklightFull);
    CHECK(rig.engine.disable_output(0) == ES::Done);
  }
  {
    // The panel never asserts HPD: Timeout after 300 ms, the panel powered off again, nothing lit.
    Rig rig(b, Chip::Carrizo);
    FakeAmdPolarisSink sink;
    sink.set_receiver(0x12, 0x0A, 0x82);
    rig.engine.set_channel_tables(&sink);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    rig.gpu.clear_log();
    const uint64_t before = rig.time.now_us();
    CHECK(rig.engine.enable_output(0, 0, mode_1080p(), surface_1080p(0x100000)) == ES::Timeout);
    CHECK(rig.time.now_us() - before >= 300000);
    const std::vector<uint8_t> tx = actions(rig, kTransmitterRecord);
    CHECK(!tx.empty() && tx.back() == atomc::ATOM_TRANSMITTER_ACTION_POWER_OFF);
    CHECK(rig.gpu.writes_to(kPixelRecord).empty());
    CHECK(sink.log().empty());
    CHECK_EQ(rig.engine.active_crtcs(), 0);
  }
  {
    // An LVDS panel (on a crev 5 transmitter table: crev 6 has no LVDS DIG mode): no DIG power-up is documented for it.
    Board lvds;
    lvds.transmitter_crev = 5;
    lvds.paths = {{kLcd1, kConnLvds, kUniphyA, kHpdGpio[0], 0}};
    Rig rig(lvds, Chip::Carrizo);
    CHECK(rig.open());
    CHECK(rig.engine.start() == ES::Done);
    rig.gpu.clear_log();
    CHECK(rig.engine.enable_output(0, 0, mode_1080p(), surface_1080p(0x100000)) == ES::NotSupported);
    CHECK(rig.gpu.writes().empty());
  }
}

// The receiver capabilities come from the sink: every bit flip of the revision, rate and lane bytes either lights a link the bytes allow
// or is refused with nothing left lit.
void test_output_caps_flips() {
  Rig rig;
  FakeAmdPolarisSink sink;
  dp_sink(sink, 0);
  rig.engine.set_channel_tables(&sink);
  CHECK(rig.open());
  CHECK(rig.engine.start() == ES::Done);
  const uint8_t base[3] = {0x12, 0x14, 0x84};
  for (uint32_t byte = 0; byte < 3; ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      sink.set_receiver(base[0], base[1], base[2]);
      sink.dpcd[byte] = static_cast<uint8_t>(base[byte] ^ (1u << bit));
      const ES s = rig.engine.enable_output(0, 0, mode_1080p(), surface_1080p(0x100000));
      DisplayOutputState state;
      CHECK(rig.engine.output_state(0, &state) == ES::Done);
      if (s == ES::Done) {
        const uint32_t max_rate = amd_atom::dp_link_rate_khz(sink.dpcd[1]);
        CHECK(state.active);
        CHECK(state.link_rate_khz <= max_rate && state.link_rate_khz <= 540000);
        CHECK(state.lanes != 0 && state.lanes <= (sink.dpcd[2] & 0x1F));
        CHECK(rig.engine.disable_output(0) == ES::Done);
      } else {
        CHECK(s == ES::NotSupported || s == ES::Failed);
        CHECK(!state.active);
        CHECK_EQ(rig.engine.active_crtcs(), 0);
      }
    }
  }
  // A DPCD shorter than the capability block (the read runs off the sink's array): refused.
  sink.dpcd.assign(8, 0);
  CHECK(rig.engine.enable_output(0, 0, mode_1080p(), surface_1080p(0x100000)) == ES::Failed);
  CHECK_EQ(rig.engine.active_crtcs(), 0);
}

// Two outputs lit and turned off over and over on their own threads while a third handles hot plugs and reads the states.
void test_output_threads() {
  Rig rig;
  FakeAmdPolarisSink sink;
  dp_sink(sink);
  rig.engine.set_channel_tables(&sink);
  CHECK(rig.open());
  CHECK(rig.engine.start() == ES::Done);
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (uint32_t n = 0; n < 3; ++n) {
    threads.emplace_back([&rig, &failures, n] {
      for (uint32_t i = 0; i < 20; ++i) {
        if (n < 2) {
          const uint32_t connector = n == 0 ? 0 : 1;
          failures += rig.engine.enable_output(connector, n, mode_1080p(), surface_1080p(0x100000 + 0x800000 * n)) != ES::Done;
          DisplayOutputState state;
          failures += rig.engine.output_state(connector, &state) != ES::Done || !state.active || state.crtc != n;
          failures += rig.engine.disable_output(connector) != ES::Done;
        } else {
          bool connected = false;
          failures += rig.engine.handle_hotplug(4, &connected) != ES::Done;
          DisplayOutputState state;
          failures += rig.engine.output_state(0, &state) != ES::Done;
        }
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(failures.load(), 0);
  CHECK_EQ(rig.engine.active_crtcs(), 0);
}

}  // namespace

int main() {
  test_helpers();
  test_no_display();
  test_start_chips();
  test_start_polaris();
  test_start_failures();
  test_bit_flips();
  test_hotplug();
  test_panel();
  test_scanout();
  test_scanout_failure();
  test_stop_restart();
  test_threads();
  test_edid();
  test_edid_threads();
  test_output_helpers();
  test_output_dp();
  test_output_dp_training();
  test_output_tmds();
  test_output_failures();
  test_output_edp();
  test_output_caps_flips();
  test_output_threads();
  if (g_failed != 0) {
    printf("AmdPolarisDisplayEngineTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisDisplayEngineTest: all passed\n");
  return 0;
}
