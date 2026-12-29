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

// AmdPolarisDisplay (docs/Hardware/AMD/VolcanicIslandsPolaris.md 12; KernelRegisters companion 13; AtomBios.md 12.9 to 12.11, 12.17):
// - the display interrupt decoder against the companion's source table, every listed entry and the unlisted source data around them;
// - AmdPolarisDisplayVbios against a synthetic legacy video BIOS whose display command tables copy their parameter space into registers
//   of the GPU model, so that every parameter structure is checked byte by byte at the offsets of AtomBios.CommandParams.md (written
//   here from the document, not from the AtomBios unit's layout header); the SetDCEClock table also writes a frequency back;
// - every refusal (not prepared, a missing or other-revision table, out-of-range controllers and transmitters, asymmetric borders,
//   DPREFCLK, a dual-link flag that contradicts the 165 MHz rule) and a table that fails in the interpreter;
// - four threads running tables at once (the interpreter's context lock and the object's PLL record).
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdPolarisGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisRegisters.hpp"

using namespace hardware;
using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisGpu;
namespace atomcmd = amd_atom::command;
namespace atomdata = amd_atom::data;
namespace disp = amd_display;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// --- display interrupts

void test_decode() {
  DisplayInterrupt out;
  // Sources 7 to 18: V-update (odd) and page flip (even) of D1..D6, source data 0.
  for (uint32_t controller = 0; controller < 6; ++controller) {
    IhEntry e;
    e.source = 7 + 2 * controller;
    CHECK(decode_display_interrupt(e, &out));
    CHECK(out.kind == DisplayInterruptKind::VUpdate);
    CHECK_EQ(out.index, controller);
    e.source = 8 + 2 * controller;
    CHECK(decode_display_interrupt(e, &out));
    CHECK(out.kind == DisplayInterruptKind::PageFlip);
    CHECK_EQ(out.index, controller);
    e.data = 1;   // not listed
    CHECK(!decode_display_interrupt(e, &out));
  }
  // Sources 19 to 23: data 7..12; source 24: data 7..9 only.
  const DisplayInterruptKind kinds[] = {DisplayInterruptKind::Vertical0,         DisplayInterruptKind::Vertical1,
                                        DisplayInterruptKind::Vertical2,         DisplayInterruptKind::ExtTimingSyncLoss,
                                        DisplayInterruptKind::ExtTimingSync,     DisplayInterruptKind::ExtTimingSignal};
  for (uint32_t controller = 0; controller < 6; ++controller) {
    IhEntry e;
    e.source = 19 + controller;
    for (uint32_t data = 0; data < 16; ++data) {
      e.data = data;
      const bool listed = data >= 7 && data <= (controller == 5 ? 9u : 12u);
      const bool decoded = decode_display_interrupt(e, &out);
      CHECK(decoded == listed);
      if (decoded && listed) {
        CHECK(out.kind == kinds[data - 7]);
        CHECK_EQ(out.index, controller);
      }
    }
  }
  // Source 42: hot-plug A..F (data 0..5), HPD RX A..F (6..11).
  for (uint32_t data = 0; data < 14; ++data) {
    IhEntry e;
    e.source = 42;
    e.data = data;
    const bool decoded = decode_display_interrupt(e, &out);
    CHECK(decoded == (data < 12));
    if (decoded) {
      CHECK(out.kind == (data < 6 ? DisplayInterruptKind::Hotplug : DisplayInterruptKind::HpdRx));
      CHECK_EQ(out.index, data % 6);
    }
  }
  // Neighbouring and other sources are not display sources.
  for (const uint32_t source : {0u, 6u, 25u, 41u, 43u, 124u, 162u, 255u}) {
    IhEntry e;
    e.source = source;
    CHECK(!decode_display_interrupt(e, &out));
  }
  // The routed source list is exactly the decodable sources.
  uint32_t count = 0;
  for (uint32_t source = 0; source < 256; ++source) {
    bool any = false;
    for (uint32_t data = 0; data < 16 && !any; ++data) {
      IhEntry e;
      e.source = source;
      e.data = data;
      any = decode_display_interrupt(e, &out);
    }
    bool listed = false;
    for (const uint32_t s : kDisplayIhSources) listed |= s == source;
    CHECK(any == listed);
    count += any;
  }
  CHECK_EQ(count, kDisplayIhSourceCount);
  // Names are distinct.
  const DisplayInterruptKind all[] = {DisplayInterruptKind::VUpdate,  DisplayInterruptKind::PageFlip,          DisplayInterruptKind::Vertical0,
                                      DisplayInterruptKind::Vertical1, DisplayInterruptKind::Vertical2,         DisplayInterruptKind::ExtTimingSyncLoss,
                                      DisplayInterruptKind::ExtTimingSync, DisplayInterruptKind::ExtTimingSignal, DisplayInterruptKind::Hotplug,
                                      DisplayInterruptKind::HpdRx};
  for (const auto a : all) {
    for (const auto b : all) CHECK((a == b) == (strcmp(display_interrupt_kind_name(a), display_interrupt_kind_name(b)) == 0));
  }
  // 12: every chip but Topaz has display controllers.
  for (const Chip chip : {Chip::Tonga, Chip::Fiji, Chip::Carrizo, Chip::Stoney, Chip::Polaris10, Chip::Polaris11, Chip::Polaris12, Chip::VegaM}) {
    CHECK(chip_has_display(chip_info(chip).display));
  }
  CHECK(!chip_has_display(chip_info(Chip::Topaz).display));
}

void test_encoder_objects() {
  // ObjectID.h: INTERNAL_UNIPHY 0x1E (A, B), UNIPHY1 0x20 (C, D), UNIPHY2 0x21 (E, F), UNIPHY3 0x25 (G).
  const uint8_t expected[] = {0x1E, 0x1E, 0x20, 0x20, 0x21, 0x21, 0x25};
  for (uint32_t t = 0; t < 7; ++t) {
    uint8_t id = 0;
    CHECK(uniphy_encoder_object(t, &id));
    CHECK_EQ(id, expected[t]);
  }
  uint8_t id = 0;
  CHECK(!uniphy_encoder_object(7, &id));
}

// --- the video BIOS

constexpr uint32_t kRecord = 0x3B0;   // the registers the tables copy their parameter space to
constexpr uint32_t kScratch0 = 0x5C9;

// A command table that copies `dwords` parameter dwords to kRecord.. and, with `answer`, then writes `answer` to parameter dword 0.
std::vector<uint8_t> recorder(uint32_t dwords, bool write_back = false, uint32_t answer = 0) {
  using namespace amdatomtest;
  std::vector<uint8_t> code;
  for (uint32_t i = 0; i < dwords; ++i) {
    const uint32_t r = kRecord + i;
    code.insert(code.end(), {static_cast<uint8_t>(kMove + kDReg), attr(kSPs), lo(r), hi(r), static_cast<uint8_t>(i)});
  }
  if (write_back) {
    code.insert(code.end(), {static_cast<uint8_t>(kMove + kDPs), attr(kSImm), 0, lo(answer), hi(answer), static_cast<uint8_t>(answer >> 16),
                             static_cast<uint8_t>(answer >> 24)});
  }
  code.push_back(kEot);
  return code;
}

struct ImageOptions {
  uint8_t transmitter_crev = 6;
  uint8_t pixel_clock_crev = 7;
  bool pixel_clock = true;
  bool failing_crtc = false;   // EnableCRTC is opcode 0 (the interpreter's InvalidOpcode)
  uint16_t dp_external_10khz = 0;
  bool firmware_info = true;
};

std::vector<uint8_t> display_bios(const ImageOptions& o = {}) {
  using namespace amdatomtest;
  ImageBuilder b;
  if (o.firmware_info) {
    // FirmwareInfo 2.2: usUniphyDPModeExtClkFreq at table offset 0x56 (AtomBios.DataTables.md), the body starting after the header.
    std::vector<uint8_t> firmware(0x60 - 4, 0);
    firmware[0x56 - 4] = static_cast<uint8_t>(o.dp_external_10khz);
    firmware[0x57 - 4] = static_cast<uint8_t>(o.dp_external_10khz >> 8);
    b.data(atomdata::kFirmwareInfo, firmware, 2, 2);
  }
  b.command(atomcmd::kEnableDispPowerGating, recorder(1), 0, 4, 2, 1);
  b.command(atomcmd::kUNIPHYTransmitterControl, recorder(4), 0, 16, 1, o.transmitter_crev);
  if (o.pixel_clock) b.command(atomcmd::kSetPixelClock, recorder(4), 0, 16, 1, o.pixel_clock_crev);
  b.command(atomcmd::kSetDCEClock, recorder(2, true, 11000), 0, 16, 2, 1);
  b.command(atomcmd::kSetCRTC_UsingDTDTiming, recorder(6), 0, 24, 1, 3);
  if (o.failing_crtc) {
    b.command(atomcmd::kEnableCRTC, {0}, 0, 4, 1, 1);
  } else {
    b.command(atomcmd::kEnableCRTC, recorder(1), 0, 4, 1, 1);
  }
  return b.build();
}

struct Rig {
  explicit Rig(const ImageOptions& o = {}) : gpu(false), access(gpu, time, chip_info(Chip::Polaris10)),
                                             bios(arena, access, time, nullptr, PciAddress{0, 0, 0}), vbios(bios, access) {
    image = display_bios(o);
  }
  bool open() { return bios.use_image(ConstByteView(image.data(), image.size())) == BiosStatus::Done && vbios.prepare(); }
  void clear() {
    for (uint32_t i = 0; i < 8; ++i) gpu.poke(kRecord + i, 0xA5A5A5A5u);
  }
  uint8_t byte(uint32_t offset) { return static_cast<uint8_t>(gpu.peek(kRecord + offset / 4) >> (8 * (offset % 4))); }
  uint32_t u16(uint32_t offset) { return byte(offset) | uint32_t{byte(offset + 1)} << 8; }
  uint32_t u32(uint32_t offset) { return u16(offset) | u16(offset + 2) << 16; }

  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access;
  AmdPolarisBios bios;
  AmdPolarisDisplayVbios vbios;
  std::vector<uint8_t> image;
};

disp::AmdVbiosTransmitter dp_transmitter() {
  disp::AmdVbiosTransmitter t;
  t.transmitter = 3;   // UNIPHY D: UNIPHY1 link B
  t.dig = 2;
  t.hpd = 1;
  t.lanes = 4;
  t.connector_object_id = 0x3113;
  t.mode = disp::AmdVbiosEncoderMode::DisplayPort;
  t.symbol_clock_khz = 270000;
  return t;
}

void test_not_prepared() {
  Rig rig;
  uint32_t actual = 1;
  // Nothing opened: every call fails with NotOpen and writes nothing.
  CHECK(!rig.vbios.prepare());
  CHECK(rig.vbios.last_error() == amd_atom::AtomError::NotOpen);
  rig.clear();
  CHECK(!rig.vbios.accelerated_mode());
  CHECK(!rig.vbios.enable_disp_power_gating(1, disp::AmdVbiosPipeGating::Init));
  CHECK(!rig.vbios.transmitter_control(dp_transmitter(), disp::AmdVbiosTransmitterAction::Enable));
  CHECK(!rig.vbios.set_pixel_clock(disp::AmdVbiosPixelClock{}));
  CHECK(!rig.vbios.set_dce_clock(disp::AmdVbiosDceClock::Dispclk, 600000, &actual));
  CHECK_EQ(actual, 0);
  CHECK(!rig.vbios.set_crtc_using_dtd_timing(disp::AmdVbiosDtdTiming{}));
  CHECK(!rig.vbios.enable_crtc(0, true));
  CHECK(rig.vbios.last_error() == amd_atom::AtomError::NotOpen);
  CHECK_EQ(rig.gpu.peek(kRecord), 0xA5A5A5A5u);
  // An image without FirmwareInfo cannot be prepared.
  ImageOptions o;
  o.firmware_info = false;
  Rig bare(o);
  CHECK(bare.bios.use_image(ConstByteView(bare.image.data(), bare.image.size())) == BiosStatus::Done);
  CHECK(!bare.vbios.prepare());
  CHECK(!bare.vbios.prepared());
  CHECK(!bare.vbios.enable_crtc(0, true));
}

void test_accelerated_mode() {
  Rig rig;
  CHECK(rig.open());
  rig.gpu.poke(kScratch0 + 6, 0);
  CHECK(!rig.vbios.accelerated_mode());
  rig.gpu.poke(kScratch0 + 6, 0x10);   // ATOM_S6_ACC_MODE
  CHECK(rig.vbios.accelerated_mode());
  rig.gpu.poke(kScratch0 + 6, ~0x10u);
  CHECK(!rig.vbios.accelerated_mode());
}

void test_power_gating() {
  Rig rig;
  CHECK(rig.open());
  // ENABLE_DISP_POWER_GATING_PARAMETERS_V2_1: ucDispPipeId (0), ucEnable (1). ATOM_INIT 7, ATOM_ENABLE 1, ATOM_DISABLE 0.
  rig.clear();
  CHECK(rig.vbios.enable_disp_power_gating(1, disp::AmdVbiosPipeGating::Init));
  CHECK_EQ(rig.byte(0), 0);
  CHECK_EQ(rig.byte(1), 7);
  rig.clear();
  CHECK(rig.vbios.enable_disp_power_gating(6, disp::AmdVbiosPipeGating::Disable));
  CHECK_EQ(rig.byte(0), 5);
  CHECK_EQ(rig.byte(1), 0);
  rig.clear();
  CHECK(rig.vbios.enable_disp_power_gating(3, disp::AmdVbiosPipeGating::Enable));
  CHECK_EQ(rig.byte(0), 2);
  CHECK_EQ(rig.byte(1), 1);
  rig.clear();
  CHECK(!rig.vbios.enable_disp_power_gating(0, disp::AmdVbiosPipeGating::Init));
  CHECK(!rig.vbios.enable_disp_power_gating(7, disp::AmdVbiosPipeGating::Init));
  CHECK(rig.vbios.last_error() == amd_atom::AtomError::BadArgument);
  CHECK_EQ(rig.gpu.peek(kRecord), 0xA5A5A5A5u);
}

void test_transmitter_v6() {
  Rig rig;
  CHECK(rig.open());
  // DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_6: ucPhyId 0, ucAction 1, ucDigMode / ucDPLaneSet 2, ucLaneNum 3, ulSymClock 4 (10 kHz),
  // ucHPDSel 8 (pin + 1), ucDigEncoderSel 9, ucConnObjId 10.
  rig.clear();
  CHECK(rig.vbios.transmitter_control(dp_transmitter(), disp::AmdVbiosTransmitterAction::Enable));
  CHECK_EQ(rig.byte(0), 3);    // ATOM_PHY_ID_UNIPHYD
  CHECK_EQ(rig.byte(1), 1);    // ATOM_TRANSMITTER_ACTION_ENABLE
  CHECK_EQ(rig.byte(2), 0);    // ATOM_ENCODER_MODE_DP
  CHECK_EQ(rig.byte(3), 4);
  CHECK_EQ(rig.u32(4), 27000);
  CHECK_EQ(rig.byte(8), 2);
  CHECK_EQ(rig.byte(9), 0);    // DC: digfe_sel 0 (12.17)
  CHECK_EQ(rig.byte(10), 0x13);
  // INIT and DISABLE, POWER_ON/OFF action codes 7, 0, 12, 13.
  const struct {
    disp::AmdVbiosTransmitterAction action;
    uint8_t code;
  } actions[] = {{disp::AmdVbiosTransmitterAction::Init, 7},
                 {disp::AmdVbiosTransmitterAction::Disable, 0},
                 {disp::AmdVbiosTransmitterAction::PanelPowerOn, 12},
                 {disp::AmdVbiosTransmitterAction::PanelPowerOff, 13}};
  for (const auto& a : actions) {
    rig.clear();
    CHECK(rig.vbios.transmitter_control(dp_transmitter(), a.action));
    CHECK_EQ(rig.byte(1), a.code);
    CHECK_EQ(rig.byte(10), 0x13);
  }
  // HDMI on UNIPHY A at 148.5 MHz: mode 3, 4 lanes, the character clock.
  disp::AmdVbiosTransmitter hdmi;
  hdmi.transmitter = 0;
  hdmi.dig = 0;
  hdmi.hpd = 0;
  hdmi.lanes = 4;
  hdmi.mode = disp::AmdVbiosEncoderMode::Hdmi;
  hdmi.symbol_clock_khz = 148500;
  hdmi.connector_object_id = 0x310C;
  rig.clear();
  CHECK(rig.vbios.transmitter_control(hdmi, disp::AmdVbiosTransmitterAction::Enable));
  CHECK_EQ(rig.byte(0), 0);
  CHECK_EQ(rig.byte(2), 3);
  CHECK_EQ(rig.byte(3), 4);
  CHECK_EQ(rig.u32(4), 14850);
  CHECK_EQ(rig.byte(8), 1);
  CHECK_EQ(rig.byte(10), 0x0C);
  // Dual-link DVI (8 lanes) on UNIPHY G at 297 MHz: the clock per link is half.
  disp::AmdVbiosTransmitter dvi = hdmi;
  dvi.transmitter = 6;
  dvi.mode = disp::AmdVbiosEncoderMode::Dvi;
  dvi.lanes = 8;
  dvi.symbol_clock_khz = 297000;
  rig.clear();
  CHECK(rig.vbios.transmitter_control(dvi, disp::AmdVbiosTransmitterAction::Enable));
  CHECK_EQ(rig.byte(0), 6);    // ATOM_PHY_ID_UNIPHYG
  CHECK_EQ(rig.byte(2), 2);    // DVI
  CHECK_EQ(rig.byte(3), 8);
  CHECK_EQ(rig.u32(4), 14850);
  // LVDS has no crev 6 DIG mode; a transmitter above G does not exist.
  disp::AmdVbiosTransmitter lvds = hdmi;
  lvds.mode = disp::AmdVbiosEncoderMode::Lvds;
  rig.clear();
  CHECK(!rig.vbios.transmitter_control(lvds, disp::AmdVbiosTransmitterAction::Enable));
  disp::AmdVbiosTransmitter beyond = hdmi;
  beyond.transmitter = 7;
  CHECK(!rig.vbios.transmitter_control(beyond, disp::AmdVbiosTransmitterAction::Enable));
  CHECK(rig.vbios.last_error() == amd_atom::AtomError::BadArgument);
  CHECK_EQ(rig.gpu.peek(kRecord), 0xA5A5A5A5u);
}

void test_transmitter_v5() {
  ImageOptions o;
  o.transmitter_crev = 5;
  Rig rig(o);
  CHECK(rig.open());
  // DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_5: usSymClock 0, ucPhyId 2, ucAction 3, ucLaneNum 4, ucConnObjId 5, ucDigMode 6, ucConfig 7
  // (bit 1 coherent, bits 3:2 PHY clock source, bits 6:4 HPD pin + 1), ucDigEncoderSel 8 (1 << DIG), ucDPLaneSet 9.
  disp::AmdVbiosTransmitter hdmi;
  hdmi.transmitter = 1;   // UNIPHY B
  hdmi.dig = 1;
  hdmi.hpd = 2;
  hdmi.lanes = 4;
  hdmi.mode = disp::AmdVbiosEncoderMode::Hdmi;
  hdmi.symbol_clock_khz = 74250;
  hdmi.connector_object_id = 0x310C;
  rig.clear();
  CHECK(rig.vbios.transmitter_control(hdmi, disp::AmdVbiosTransmitterAction::Enable));
  CHECK_EQ(rig.u16(0), 7425);
  CHECK_EQ(rig.byte(2), 1);
  CHECK_EQ(rig.byte(3), 1);
  CHECK_EQ(rig.byte(4), 4);
  CHECK_EQ(rig.byte(5), 0x0C);
  CHECK_EQ(rig.byte(6), 3);
  CHECK_EQ(rig.byte(7) & 0x2, 0x2);          // coherent
  CHECK_EQ((rig.byte(7) >> 2) & 3, 0);       // PPLL1: no pixel clock set yet
  CHECK_EQ((rig.byte(7) >> 4) & 7, 3);       // HPD3
  CHECK_EQ(rig.byte(8), 1u << 1);
  // After SetPixelClock named PPLL2 for this transmitter, the PHY clock source follows it.
  disp::AmdVbiosPixelClock clock;
  clock.otg = 1;
  clock.pll = 1;
  clock.transmitter = 1;
  clock.clock_100hz = 742500;
  clock.mode = disp::AmdVbiosEncoderMode::Hdmi;
  CHECK(rig.vbios.set_pixel_clock(clock));
  rig.clear();
  CHECK(rig.vbios.transmitter_control(hdmi, disp::AmdVbiosTransmitterAction::Enable));
  CHECK_EQ((rig.byte(7) >> 2) & 3, 1);
  // Another transmitter keeps PPLL1.
  disp::AmdVbiosTransmitter other = hdmi;
  other.transmitter = 4;
  rig.clear();
  CHECK(rig.vbios.transmitter_control(other, disp::AmdVbiosTransmitterAction::Enable));
  CHECK_EQ(rig.byte(2), 4);                  // UNIPHY E
  CHECK_EQ((rig.byte(7) >> 2) & 3, 0);
  // DP with the board's external clock: source 3 (EXTCLK).
  ImageOptions ext = o;
  ext.dp_external_10khz = 27000;
  Rig with_clock(ext);
  CHECK(with_clock.open());
  CHECK_EQ(with_clock.vbios.dp_external_clock_khz(), 270000);
  with_clock.clear();
  CHECK(with_clock.vbios.transmitter_control(dp_transmitter(), disp::AmdVbiosTransmitterAction::Enable));
  CHECK_EQ(with_clock.u16(0), 27000);
  CHECK_EQ((with_clock.byte(7) >> 2) & 3, 3);
  CHECK_EQ(with_clock.byte(7) & 0x2, 0x2);   // DP is always coherent
  CHECK_EQ(rig.vbios.dp_external_clock_khz(), 0);
}

void test_pixel_clock() {
  Rig rig;
  CHECK(rig.open());
  // PIXEL_CLOCK_PARAMETERS_V7: ulPixelClock 0 (100 Hz), ucPpll 4, ucTransmitterID 5, ucEncoderMode 6, ucMiscInfo 7 (DVI dual link 8),
  // ucCRTC 8, ucDeepColorRatio 9 (0 off, 1 5:4, 2 3:2, 3 2:1).
  disp::AmdVbiosPixelClock clock;
  clock.otg = 2;
  clock.pll = 0;
  clock.transmitter = 2;   // UNIPHY C: UNIPHY1
  clock.clock_100hz = 1485000;
  clock.bpc = 10;
  clock.mode = disp::AmdVbiosEncoderMode::Hdmi;
  rig.clear();
  CHECK(rig.vbios.set_pixel_clock(clock));
  CHECK_EQ(rig.u32(0), 1485000);
  CHECK_EQ(rig.byte(4), 0);
  CHECK_EQ(rig.byte(5), 0x20);
  CHECK_EQ(rig.byte(6), 3);
  CHECK_EQ(rig.byte(7), 0);
  CHECK_EQ(rig.byte(8), 2);
  CHECK_EQ(rig.byte(9), 1);
  for (const auto& depth : {std::pair<uint8_t, uint8_t>{8, 0}, {12, 2}, {16, 3}}) {
    clock.bpc = depth.first;
    rig.clear();
    CHECK(rig.vbios.set_pixel_clock(clock));
    CHECK_EQ(rig.byte(9), depth.second);
  }
  // A clock that is not a whole kHz goes to the nearest kHz (the AtomBios unit takes kHz).
  clock.bpc = 8;
  clock.clock_100hz = 1483516;
  rig.clear();
  CHECK(rig.vbios.set_pixel_clock(clock));
  CHECK_EQ(rig.u32(0), 1483520);
  // Dual-link DVI above 165 MHz, with DisplayCore's flag agreeing; a contradicting flag is refused.
  clock.mode = disp::AmdVbiosEncoderMode::Dvi;
  clock.clock_100hz = 2680000;
  clock.dvi_dual_link = true;
  rig.clear();
  CHECK(rig.vbios.set_pixel_clock(clock));
  CHECK_EQ(rig.byte(6), 2);
  CHECK_EQ(rig.byte(7), 8);
  CHECK_EQ(rig.byte(9), 0);
  clock.dvi_dual_link = false;
  rig.clear();
  CHECK(!rig.vbios.set_pixel_clock(clock));
  CHECK_EQ(rig.gpu.peek(kRecord), 0xA5A5A5A5u);
  // DP on UNIPHY G through PPLL0 (2).
  clock.mode = disp::AmdVbiosEncoderMode::DisplayPort;
  clock.dvi_dual_link = false;
  clock.transmitter = 6;
  clock.pll = 2;
  clock.clock_100hz = 5940000;
  rig.clear();
  CHECK(rig.vbios.set_pixel_clock(clock));
  CHECK_EQ(rig.byte(4), 2);
  CHECK_EQ(rig.byte(5), 0x25);
  CHECK_EQ(rig.byte(6), 0);
  // Refusals: OTG 6, PLL above PPLL3, transmitter above G.
  disp::AmdVbiosPixelClock bad = clock;
  bad.otg = 6;
  CHECK(!rig.vbios.set_pixel_clock(bad));
  bad = clock;
  bad.pll = 4;
  CHECK(!rig.vbios.set_pixel_clock(bad));
  bad = clock;
  bad.transmitter = 7;
  CHECK(!rig.vbios.set_pixel_clock(bad));
  // crev 5 and 6 need a divider search: refused; no table at all: TableMissing.
  for (const uint8_t crev : {uint8_t{5}, uint8_t{6}}) {
    ImageOptions o;
    o.pixel_clock_crev = crev;
    Rig other(o);
    CHECK(other.open());
    other.clear();
    CHECK(!other.vbios.set_pixel_clock(clock));
    CHECK(other.vbios.last_error() == amd_atom::AtomError::BadRevision);
    CHECK_EQ(other.gpu.peek(kRecord), 0xA5A5A5A5u);
  }
  ImageOptions none;
  none.pixel_clock = false;
  Rig missing(none);
  CHECK(missing.open());
  CHECK(!missing.vbios.set_pixel_clock(clock));
  CHECK(missing.vbios.last_error() == amd_atom::AtomError::TableMissing);
}

void test_dce_clock() {
  Rig rig;
  CHECK(rig.open());
  // SET_DCE_CLOCK_PARAMETERS_V2_1: ulDCEClkFreq 0 (10 kHz), ucDCEClkType 4 (DISPCLK 0), ucDCEClkSrc 5 (ATOM_GCK_DFS 8), ucDCEClkFlag 6,
  // ucCRTC 7. The table answers 11000 (110 MHz) in the same field.
  uint32_t actual = 0;
  rig.clear();
  CHECK(rig.vbios.set_dce_clock(disp::AmdVbiosDceClock::Dispclk, 600000, &actual));
  CHECK_EQ(rig.u32(0), 60000);
  CHECK_EQ(rig.byte(4), 0);
  CHECK_EQ(rig.byte(5), 8);
  CHECK_EQ(rig.byte(6), 0);
  CHECK_EQ(actual, 110000);
  rig.clear();
  CHECK(!rig.vbios.set_dce_clock(disp::AmdVbiosDceClock::Dprefclk, 600000, &actual));
  CHECK_EQ(actual, 0);
  CHECK_EQ(rig.gpu.peek(kRecord), 0xA5A5A5A5u);
}

void test_crtc() {
  Rig rig;
  CHECK(rig.open());
  // SET_CRTC_USING_DTD_TIMING_PARAMETERS: usH_Size 0, usH_Blanking_Time 2, usV_Size 4, usV_Blanking_Time 6, usH_SyncOffset 8,
  // usH_SyncWidth 0xA, usV_SyncOffset 0xC, usV_SyncWidth 0xE, susModeMiscInfo 0x10 (H sync negative 2, V 4, interlace 0x80, double
  // clock 0x100), ucH_Border 0x12, ucV_Border 0x13, ucCRTC 0x14.
  disp::AmdVbiosDtdTiming t;   // 1920 x 1080 at 60 Hz (CEA 16)
  t.crtc = 1;
  t.h_total = 2200;
  t.h_addressable = 1920;
  t.h_sync_start = 1920 + 88;
  t.h_sync_width = 44;
  t.v_total = 1125;
  t.v_addressable = 1080;
  t.v_sync_start = 1080 + 4;
  t.v_sync_width = 5;
  rig.clear();
  CHECK(rig.vbios.set_crtc_using_dtd_timing(t));
  CHECK_EQ(rig.u16(0), 1920);
  CHECK_EQ(rig.u16(2), 280);
  CHECK_EQ(rig.u16(4), 1080);
  CHECK_EQ(rig.u16(6), 45);
  CHECK_EQ(rig.u16(8), 88);
  CHECK_EQ(rig.u16(0xA), 44);
  CHECK_EQ(rig.u16(0xC), 4);
  CHECK_EQ(rig.u16(0xE), 5);
  CHECK_EQ(rig.u16(0x10), 0);
  CHECK_EQ(rig.byte(0x12), 0);
  CHECK_EQ(rig.byte(0x13), 0);
  CHECK_EQ(rig.byte(0x14), 1);
  // With 8-pixel and 4-line borders (h_sync_start = active + right border + front porch), negative syncs, interlace, count by two.
  t.h_border_left = t.h_border_right = 8;
  t.v_border_top = t.v_border_bottom = 4;
  t.h_sync_start = 1920 + 8 + 80;
  t.v_sync_start = 1080 + 4 + 2;
  t.h_sync_negative = t.v_sync_negative = t.interlaced = t.h_count_by_two = true;
  t.crtc = 5;
  rig.clear();
  CHECK(rig.vbios.set_crtc_using_dtd_timing(t));
  CHECK_EQ(rig.u16(0), 1920);
  CHECK_EQ(rig.u16(2), 280);
  CHECK_EQ(rig.u16(4), 1080);
  CHECK_EQ(rig.u16(6), 45);
  CHECK_EQ(rig.u16(8), 88);
  CHECK_EQ(rig.u16(0xC), 6);
  CHECK_EQ(rig.u16(0x10), 0x2 | 0x4 | 0x80 | 0x100);
  CHECK_EQ(rig.byte(0x12), 8);
  CHECK_EQ(rig.byte(0x13), 4);
  CHECK_EQ(rig.byte(0x14), 5);
  // Refusals: asymmetric borders, controller 6, a sync start before the active area, values beyond the u16 fields.
  disp::AmdVbiosDtdTiming bad = t;
  bad.h_border_right = 7;
  rig.clear();
  CHECK(!rig.vbios.set_crtc_using_dtd_timing(bad));
  bad = t;
  bad.v_border_bottom = 3;
  CHECK(!rig.vbios.set_crtc_using_dtd_timing(bad));
  bad = t;
  bad.crtc = 6;
  CHECK(!rig.vbios.set_crtc_using_dtd_timing(bad));
  bad = t;
  bad.h_sync_start = 1000;
  CHECK(!rig.vbios.set_crtc_using_dtd_timing(bad));
  bad = t;
  bad.h_total = 0x10000;
  CHECK(!rig.vbios.set_crtc_using_dtd_timing(bad));
  bad = t;
  bad.h_border_left = bad.h_border_right = 256;
  CHECK(!rig.vbios.set_crtc_using_dtd_timing(bad));
  bad = t;
  bad.v_sync_width = 0xFFFF;
  CHECK(!rig.vbios.set_crtc_using_dtd_timing(bad));
  CHECK_EQ(rig.gpu.peek(kRecord), 0xA5A5A5A5u);
  // ENABLE_CRTC_PARAMETERS: ucCRTC 0, ucEnable 1.
  rig.clear();
  CHECK(rig.vbios.enable_crtc(3, true));
  CHECK_EQ(rig.byte(0), 3);
  CHECK_EQ(rig.byte(1), 1);
  rig.clear();
  CHECK(rig.vbios.enable_crtc(0, false));
  CHECK_EQ(rig.byte(0), 0);
  CHECK_EQ(rig.byte(1), 0);
  CHECK(!rig.vbios.enable_crtc(6, true));
  // A table the interpreter cannot run reports failure with its error.
  ImageOptions o;
  o.failing_crtc = true;
  Rig failing(o);
  CHECK(failing.open());
  CHECK(!failing.vbios.enable_crtc(0, true));
  CHECK(failing.vbios.last_error() != amd_atom::AtomError::None);
  CHECK(failing.vbios.set_crtc_using_dtd_timing(t));   // the other tables still run
  CHECK(failing.vbios.last_error() == amd_atom::AtomError::None);
}

void test_threads() {
  Rig rig;
  CHECK(rig.open());
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (uint32_t n = 0; n < 4; ++n) {
    threads.emplace_back([&rig, &failures, n] {
      for (uint32_t i = 0; i < 200; ++i) {
        disp::AmdVbiosPixelClock clock;
        clock.otg = static_cast<uint8_t>(n);
        clock.pll = static_cast<uint8_t>(i % 3);
        clock.transmitter = static_cast<uint8_t>(n);
        clock.clock_100hz = 1485000;
        clock.mode = disp::AmdVbiosEncoderMode::Hdmi;
        disp::AmdVbiosTransmitter t = dp_transmitter();
        t.transmitter = static_cast<uint8_t>(n);
        uint32_t actual = 0;
        failures += !rig.vbios.set_pixel_clock(clock);
        failures += !rig.vbios.transmitter_control(t, disp::AmdVbiosTransmitterAction::Enable);
        failures += !rig.vbios.set_dce_clock(disp::AmdVbiosDceClock::Dispclk, 600000, &actual);
        failures += actual != 110000;
        failures += !rig.vbios.enable_crtc(n, (i & 1) != 0);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(failures.load(), 0);
}

}  // namespace

int main() {
  test_decode();
  test_encoder_objects();
  test_not_prepared();
  test_accelerated_mode();
  test_power_gating();
  test_transmitter_v6();
  test_transmitter_v5();
  test_pixel_clock();
  test_dce_clock();
  test_crtc();
  test_threads();
  if (g_failed != 0) {
    printf("AmdPolarisDisplayTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisDisplayTest: all passed\n");
  return 0;
}
