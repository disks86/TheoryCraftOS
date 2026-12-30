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

// The video BIOS side of the GC 10.3 display (AmdNavi2xDisplayVbios): the display clocks of AtomBios.md 12.16, the board's links from
// displayobjectinfo 1.4 with the HPD pins through gpio_pin_lut, and the four command tables DisplayCore's DCN sequences call, run by the
// AtomBios interpreter on a fake atomfirmware image whose tables copy their parameter space into registers (the bytes checked against
// the 12.17 layouts), with the refusals and the failing-table cases.
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDisplayVbios.hpp"

using namespace hardware;
using namespace hardware::amd_navi2x;
using namespace amdatomtest;
using amd_atom::AtomConnectorType;
using amd_atom::AtomError;
namespace command = amd_atom::command;
namespace data = amd_atom::data;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kEcho = 0x200;          // PS dword i lands in register kEcho + i
constexpr uint32_t kScratch = 0x5C9;       // BIOS_SCRATCH_0
constexpr uint32_t kDcnSeg2 = 0x34C0;      // the display IP's segment 2 (DisplayCore.md 4: DCN 3.0)
constexpr uint32_t kHpdA = kDcnSeg2 + kDcGpioHpdADword;

struct Bytes {
  std::vector<uint8_t> t;
  explicit Bytes(uint32_t size) : t(size, 0) {}
  void u8(uint32_t at, uint8_t v) { t.at(at) = v; }
  void u16(uint32_t at, uint16_t v) { u8(at, lo(v)); u8(at + 1, hi(v)); }
  void u32(uint32_t at, uint32_t v) { u16(at, uint16_t(v)); u16(at + 2, uint16_t(v >> 16)); }
  void bytes(uint32_t at, std::initializer_list<uint8_t> b) {
    for (uint8_t v : b) u8(at++, v);
  }
  std::vector<uint8_t> body() const { return std::vector<uint8_t>(t.begin() + 4, t.end()); }
};

// Copies PS[0..4) to REG[kEcho + i], then writes `result` (if non-zero) into PS[0].
std::vector<uint8_t> echo_code(uint32_t result = 0) {
  std::vector<uint8_t> code;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t reg = kEcho + i;
    code.insert(code.end(), {kMove + kDReg, attr(kSPs), lo(reg), hi(reg), uint8_t(i)});
  }
  if (result != 0) {
    code.insert(code.end(), {kMove + kDPs, attr(kSImm), 0, lo(result), hi(result), uint8_t(result >> 16), uint8_t(result >> 24)});
  }
  code.push_back(kEot);
  return code;
}
const std::vector<uint8_t> kFailing = {0xFF};   // an invalid opcode: the table fails

Bytes firmware_info() {
  Bytes f(0x60);
  f.u32(0x18, kScratch);
  return f;
}

// dce_info 4.x: crystal 27 MHz (in 10 kHz), DP PHY reference 270 MHz; 4.4 has the DENTIST VCO at 0x30.
Bytes dce_info(uint32_t size, uint16_t crystal_10khz, uint32_t vco_10khz) {
  Bytes d(size);
  d.u32(0x08, 60000);
  d.u16(0x0C, crystal_10khz);
  d.u16(0x24, 27000);
  if (size >= 0x48) d.u32(0x30, vco_10khz);
  return d;
}

void path_v2(Bytes& h, uint32_t at, uint16_t display, uint16_t disp_rec, uint16_t encoder, uint16_t tag) {
  h.u16(at, display);
  h.u16(at + 2, disp_rec);
  h.u16(at + 4, encoder);
  h.u16(at + 12, tag);
}

// Six paths: DP on UNIPHY A with HPD 1 (pin id 0x11); HDMI on UNIPHY1 link B (PHY D, displayobject.h id 2) with HPD 4 (pin 0x14); DVI-D
// on UNIPHY2 link A (PHY E) with an HPD pin not in the LUT; a VGA connector (skipped); a second DP on PHY A (skipped); a DP path whose
// encoder is not a UNIPHY (skipped).
Bytes object_table() {
  Bytes h(0xC0);
  h.u16(0x04, 0x00FF);
  h.u8(0x06, 6);
  path_v2(h, 0x08, 0x3113, 0x70, 0x211E, 0x0001);   // DisplayPort (19), UNIPHY enum 1
  path_v2(h, 0x18, 0x310C, 0x80, 0x2202, 0x0002);   // HDMI-A (12), UNIPHY1 (displayobject.h id 2) enum 2
  path_v2(h, 0x28, 0x3103, 0x90, 0x2121, 0x0004);   // DVI-D (3), UNIPHY2 enum 1
  path_v2(h, 0x38, 0x3105, 0, 0x2120, 0x0008);      // VGA (5) on UNIPHY1: not a DCN connector
  path_v2(h, 0x48, 0x3113, 0, 0x211E, 0x0010);      // DisplayPort again on PHY A
  path_v2(h, 0x58, 0x3113, 0, 0x2115, 0x0020);      // DisplayPort on a non-UNIPHY encoder (id 0x15)
  h.bytes(0x70, {2, 4, 0x11, 1});                   // HPD pin 0x11
  h.bytes(0x74, {0xFF, 2});
  h.bytes(0x80, {2, 4, 0x14, 1});                   // HPD pin 0x14
  h.bytes(0x84, {0xFF, 2});
  h.bytes(0x90, {2, 4, 0x33, 1});                   // HPD pin 0x33: no LUT entry
  h.bytes(0x94, {0xFF, 2});
  return h;
}

std::vector<uint8_t> pin_lut() {
  std::vector<uint8_t> b;
  auto entry = [&](uint32_t reg, uint8_t shift, uint8_t id) {
    b.insert(b.end(), {lo(reg), hi(reg), uint8_t(reg >> 16), uint8_t(reg >> 24), shift, uint8_t(shift + 1), id, 0});
  };
  entry(kHpdA, 0, 0x11);    // HPD1
  entry(kHpdA, 24, 0x14);   // HPD4
  entry(0x1F98, 8, 0x92);   // a DDC line
  return b;
}

struct Rig {
  ImageBuilder builder;
  std::vector<uint8_t> bytes;
  amd_atom::AmdAtomImage image;
  FakeAtomHost host;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena{4u << 20};
  std::unique_ptr<amd_atom::AmdAtomInterpreter> interpreter;
  std::unique_ptr<AmdNavi2xDisplayVbios> vbios;

  explicit Rig(uint8_t dce_crev = 4, uint16_t crystal_10khz = 2700, uint32_t vco_10khz = 360000) {
    builder.bytes()[ImageBuilder::kRomHeader + 2] = 2;   // atomfirmware
    builder.data(data::kfirmwareinfo, firmware_info().body(), 3, 3);
    builder.data(data::kdce_info, dce_info(dce_crev >= 4 ? 212 : 56, crystal_10khz, vco_10khz).body(), 4, dce_crev);
  }
  void command(uint8_t index, const std::vector<uint8_t>& code, uint8_t frev, uint8_t crev) { (void)builder.command(index, code, 0, 48, frev, crev); }
  void standard_tables() {
    command(command::kEnableDispPowerGating, echo_code(), 2, 1);
    command(command::kDIG1TransmitterControl, echo_code(), 1, 6);
    command(command::kSetPixelClock, echo_code(), 1, 7);
    command(command::kSetDCEClock, echo_code(599 * 100), 2, 1);
  }
  bool open(uint32_t scratch = kScratch) {
    bytes = builder.build();
    if (image.open(ConstByteView(bytes.data(), bytes.size())) != AtomError::None) return false;
    interpreter = std::make_unique<amd_atom::AmdAtomInterpreter>(image, host, time, arena);
    if (interpreter->initialize(amd_atom::AmdAtomInterpreter::Config{}) != AtomError::None) return false;
    vbios = std::make_unique<AmdNavi2xDisplayVbios>(*interpreter, host, image, scratch);
    return true;
  }
  uint8_t byte(uint32_t at) {
    const uint32_t reg = kEcho + at / 4;
    const uint32_t v = host.regs.count(reg) ? host.regs[reg] : 0;
    return uint8_t(v >> (8 * (at % 4)));
  }
  uint32_t dword(uint32_t at) { return byte(at) | uint32_t{byte(at + 1)} << 8 | uint32_t{byte(at + 2)} << 16 | uint32_t{byte(at + 3)} << 24; }
  void clear_echo() {
    for (uint32_t i = 0; i < 4; ++i) host.regs.erase(kEcho + i);
  }
};

void test_helpers() {
  uint8_t phy = 0xFF;
  CHECK(display_phy_of_encoder(0x211E, &phy) && phy == 0);    // UNIPHY link A
  CHECK(display_phy_of_encoder(0x221E, &phy) && phy == 1);    // UNIPHY link B
  CHECK(display_phy_of_encoder(0x2120, &phy) && phy == 2);    // UNIPHY1 A = C
  CHECK(display_phy_of_encoder(0x2202, &phy) && phy == 3);    // displayobject.h UNIPHY1 B = D
  CHECK(display_phy_of_encoder(0x2121, &phy) && phy == 4);    // UNIPHY2 A = E
  CHECK(display_phy_of_encoder(0x2203, &phy) && phy == 5);    // displayobject.h UNIPHY2 B = F
  CHECK(!display_phy_of_encoder(0x2125, &phy));               // UNIPHY3: not on DCN 3.0
  CHECK(!display_phy_of_encoder(0x231E, &phy));               // enum 3
  CHECK(!display_phy_of_encoder(0x311E, &phy));               // a connector object, not an encoder
  CHECK(!display_phy_of_encoder(0x2115, &phy));
  amd_display::AmdVbiosEncoderMode mode;
  CHECK(display_encoder_mode(AtomConnectorType::Edp, &mode) && mode == amd_display::AmdVbiosEncoderMode::DisplayPort);
  CHECK(display_encoder_mode(AtomConnectorType::HdmiB, &mode) && mode == amd_display::AmdVbiosEncoderMode::Hdmi);
  CHECK(display_encoder_mode(AtomConnectorType::DviI, &mode) && mode == amd_display::AmdVbiosEncoderMode::Dvi);
  CHECK(display_encoder_mode(AtomConnectorType::Lvds, &mode) && mode == amd_display::AmdVbiosEncoderMode::Lvds);
  CHECK(!display_encoder_mode(AtomConnectorType::Vga, &mode) && !display_encoder_mode(AtomConnectorType::Unknown, &mode));
  using H = amd_display::AmdDisplayHpdConnector;
  CHECK(display_hpd_connector(AtomConnectorType::HdmiA) == H::Hdmi && display_hpd_connector(AtomConnectorType::DviD) == H::Dvi &&
        display_hpd_connector(AtomConnectorType::Edp) == H::Edp && display_hpd_connector(AtomConnectorType::DisplayPort) == H::DisplayPort);
  amd_atom::AtomFwGpioPin pin;
  pin.register_index = kHpdA;
  uint8_t hpd = 0xFF;
  for (uint32_t i = 0; i < kDisplayHpdPins; ++i) {
    pin.bit_shift = kDcGpioHpdShift[i];
    CHECK(display_hpd_pin_of_gpio(pin, kHpdA, &hpd) && hpd == i);
  }
  pin.bit_shift = 4;
  CHECK(!display_hpd_pin_of_gpio(pin, kHpdA, &hpd));
  pin.bit_shift = 0;
  pin.register_index = kHpdA + 1;
  CHECK(!display_hpd_pin_of_gpio(pin, kHpdA, &hpd));
}

void test_clocks() {
  {
    Rig rig(4, 2700, 360000);
    CHECK(rig.open());
    DisplayVbiosClocks c;
    CHECK(display_vbios_clocks(rig.image, &c) == AtomError::None);
    CHECK(c.crystal_khz == 27'000 && c.dpphy_refclk_khz == 270'000);
    CHECK(c.dentist_vco_khz == 3'600'000 && c.vco_source == VcoSource::kDceInfo);
  }
  {
    // No crystal and no VCO in the table: 27 MHz and 3.6 GHz.
    Rig rig(4, 0, 0);
    CHECK(rig.open());
    DisplayVbiosClocks c;
    CHECK(display_vbios_clocks(rig.image, &c) == AtomError::None);
    CHECK(c.crystal_khz == kDefaultCrystalKhz && c.dentist_vco_khz == kDefaultDentistVcoKhz && c.vco_source == VcoSource::kDefault);
  }
  {
    // A VCO that overflows kHz in 32 bits is not taken.
    Rig rig(4, 2700, 0xFFFFFFF0u);
    CHECK(rig.open());
    DisplayVbiosClocks c;
    CHECK(display_vbios_clocks(rig.image, &c) == AtomError::None && c.vco_source == VcoSource::kDefault);
  }
  {
    // Without dce_info the reader's error comes back and nothing is reported.
    Rig rig;
    rig.builder = ImageBuilder();
    rig.builder.bytes()[ImageBuilder::kRomHeader + 2] = 2;
    rig.builder.data(data::kfirmwareinfo, firmware_info().body(), 3, 3);
    CHECK(rig.open());
    DisplayVbiosClocks c;
    c.crystal_khz = 1;
    CHECK(display_vbios_clocks(rig.image, &c) != AtomError::None && c.crystal_khz == 0);
  }
}

void test_links() {
  Rig rig;
  rig.builder.data(data::kdisplayobjectinfo, object_table().body(), 1, 4);
  rig.builder.data(data::kgpio_pin_lut, pin_lut(), 2, 1);
  CHECK(rig.open());
  auto info = std::make_unique<amd_atom::AtomFwDisplayInfo>();
  DisplayLinks links;
  CHECK(display_links(rig.image, 6, kHpdA, *info, &links) == AtomError::None);
  CHECK(links.count == 3 && links.skipped == 3);
  if (links.count == 3) {
    CHECK(links.links[0].transmitter.transmitter == 0 && links.links[0].transmitter.dig == 0 && links.links[0].has_hpd &&
          links.links[0].transmitter.hpd == 0 && links.links[0].connector == AtomConnectorType::DisplayPort &&
          links.links[0].transmitter.mode == amd_display::AmdVbiosEncoderMode::DisplayPort && links.links[0].transmitter.connector_object_id == 0x3113);
    CHECK(links.links[1].transmitter.transmitter == 3 && links.links[1].transmitter.dig == 3 && links.links[1].has_hpd &&
          links.links[1].transmitter.hpd == 3 && links.links[1].transmitter.mode == amd_display::AmdVbiosEncoderMode::Hdmi);
    CHECK(links.links[2].transmitter.transmitter == 4 && !links.links[2].has_hpd &&
          links.links[2].transmitter.mode == amd_display::AmdVbiosEncoderMode::Dvi && !links.links[2].internal);
  }
  CHECK(links.hpd_pins() == 0x9);
  amd_display::AmdVbiosTransmitter storage[kMaxDisplayLinks];
  const ArrayView<const amd_display::AmdVbiosTransmitter> t = links.transmitters(storage);
  CHECK(t.size() == 3 && t[1].transmitter == 3);
  // A chip with four link encoders (Navi 24 class): PHY E is not there.
  CHECK(display_links(rig.image, 4, kHpdA, *info, &links) == AtomError::None && links.count == 2 && links.skipped == 4);
  // The HPD register at another place: no pin is found, the links stay.
  CHECK(display_links(rig.image, 6, kHpdA + 4, *info, &links) == AtomError::None && links.count == 3 && links.hpd_pins() == 0);
  // No table, a wrong revision, a truncated table.
  Rig none;
  CHECK(none.open());
  links.count = 7;
  CHECK(display_links(none.image, 6, kHpdA, *info, &links) == AtomError::TableMissing && links.count == 0);
  Rig wrong;
  wrong.builder.data(data::kdisplayobjectinfo, object_table().body(), 1, 3);
  CHECK(wrong.open());
  CHECK(display_links(wrong.image, 6, kHpdA, *info, &links) == AtomError::BadRevision);
  Rig cut;
  std::vector<uint8_t> body = object_table().body();
  body.resize(0x10);
  cut.builder.data(data::kdisplayobjectinfo, body, 1, 4);
  CHECK(cut.open());
  CHECK(display_links(cut.image, 6, kHpdA, *info, &links) != AtomError::None && links.count == 0);
}

amd_display::AmdVbiosTransmitter link(uint8_t phy, amd_display::AmdVbiosEncoderMode mode, uint8_t hpd) {
  amd_display::AmdVbiosTransmitter t;
  t.transmitter = phy;
  t.dig = phy;
  t.hpd = hpd;
  t.lanes = 4;
  t.connector_object_id = 0x3113;
  t.mode = mode;
  return t;
}

void test_tables() {
  namespace tc = amd_atom::fw::dig_transmitter_control_parameters_v1_6;
  Rig rig;
  rig.standard_tables();
  CHECK(rig.open());
  using G = amd_display::AmdVbiosPipeGating;
  using A = amd_display::AmdVbiosTransmitterAction;
  // enabledisppowergating 2.1: pipe = controller - 1, action ATOM_INIT 7 / ENABLE 1 / DISABLE 0.
  CHECK(rig.vbios->enable_disp_power_gating(1, G::Init) && rig.byte(0) == 0 && rig.byte(1) == 7);
  CHECK(rig.vbios->enable_disp_power_gating(4, G::Disable) && rig.byte(0) == 3 && rig.byte(1) == 0);
  CHECK(rig.vbios->enable_disp_power_gating(6, G::Enable) && rig.byte(0) == 5 && rig.byte(1) == 1);
  CHECK(!rig.vbios->enable_disp_power_gating(0, G::Init) && rig.vbios->last_error() == AtomError::BadArgument);
  CHECK(!rig.vbios->enable_disp_power_gating(7, G::Init));
  // dig1transmittercontrol 1.6: INIT of PHY D (UNIPHY1 B) with HPD 3, ENABLE of a DP link at HBR2, an HDMI enable.
  amd_display::AmdVbiosTransmitter t = link(3, amd_display::AmdVbiosEncoderMode::Hdmi, 3);
  CHECK(rig.vbios->transmitter_control(t, A::Init));
  CHECK(rig.byte(tc::phyid.offset) == 3 && rig.byte(tc::action.offset) == amd_atom::legacy::ATOM_TRANSMITTER_ACTION_INIT);
  CHECK(rig.byte(tc::hpdsel.offset) == 4 && rig.byte(tc::digfe_sel.offset) == 0 && rig.byte(tc::connobj_id.offset) == 0x13);
  t = link(0, amd_display::AmdVbiosEncoderMode::DisplayPort, 0);
  t.symbol_clock_khz = 540'000;
  rig.clear_echo();
  CHECK(rig.vbios->transmitter_control(t, A::Enable));
  CHECK(rig.byte(tc::phyid.offset) == 0 && rig.byte(tc::action.offset) == amd_atom::legacy::ATOM_TRANSMITTER_ACTION_ENABLE);
  CHECK(rig.byte(tc::lanenum.offset) == 4 && rig.dword(tc::symclk_10khz.offset) == 54'000 && rig.byte(tc::hpdsel.offset) == 1);
  CHECK(rig.byte(tc::mode_laneset.offset) == amd_atom::legacy::ATOM_ENCODER_MODE_DP);
  t = link(1, amd_display::AmdVbiosEncoderMode::Hdmi, 1);
  t.symbol_clock_khz = 297'000;
  rig.clear_echo();
  CHECK(rig.vbios->transmitter_control(t, A::Enable));
  CHECK(rig.byte(tc::phyid.offset) == 1 && rig.dword(tc::symclk_10khz.offset) == 29'700 &&
        rig.byte(tc::mode_laneset.offset) == amd_atom::legacy::ATOM_ENCODER_MODE_HDMI);
  rig.clear_echo();
  CHECK(rig.vbios->transmitter_control(t, A::Disable) && rig.byte(tc::action.offset) == amd_atom::legacy::ATOM_TRANSMITTER_ACTION_DISABLE);
  t.transmitter = 6;
  CHECK(!rig.vbios->transmitter_control(t, A::Init) && rig.vbios->last_error() == AtomError::BadArgument);
  t = link(0, amd_display::AmdVbiosEncoderMode::DisplayPort, 6);
  CHECK(!rig.vbios->transmitter_control(t, A::Init));
  // setpixelclock 1.7: 148.5 MHz HDMI on OTG 1 through COMBOPHY_PLL1 at 10 bpc.
  namespace pc = amd_atom::fw::set_pixel_clock_parameter_v1_7;
  amd_display::AmdVbiosPixelClock clock;
  clock.otg = 1;
  clock.pll = uint8_t(amd_atom::legacy::ATOM_COMBOPHY_PLL1);
  clock.transmitter = 1;
  clock.clock_100hz = 1'485'000;
  clock.bpc = 10;
  clock.mode = amd_display::AmdVbiosEncoderMode::Hdmi;
  rig.clear_echo();
  CHECK(rig.vbios->set_pixel_clock(clock));
  CHECK(rig.dword(pc::pixclk_100hz.offset) == 1'485'000 && rig.byte(pc::pll_id.offset) == amd_atom::legacy::ATOM_COMBOPHY_PLL1);
  CHECK(rig.byte(pc::encoderobjid.offset) == amd_atom::legacy::ENCODER_OBJECT_ID_INTERNAL_UNIPHY && rig.byte(pc::crtc_id.offset) == 1);
  CHECK(rig.byte(pc::encoder_mode.offset) == amd_atom::legacy::ATOM_ENCODER_MODE_HDMI && rig.byte(pc::deep_color_ratio.offset) != 0);
  clock.transmitter = 5;
  clock.bpc = 8;
  rig.clear_echo();
  CHECK(rig.vbios->set_pixel_clock(clock) && rig.byte(pc::encoderobjid.offset) == amd_atom::legacy::ENCODER_OBJECT_ID_INTERNAL_UNIPHY2);
  clock.clock_100hz = 1'485'001;   // finer than the kHz the AtomBios unit carries
  CHECK(!rig.vbios->set_pixel_clock(clock) && rig.vbios->last_error() == AtomError::BadArgument);
  clock.clock_100hz = 1'485'000;
  clock.otg = 6;
  CHECK(!rig.vbios->set_pixel_clock(clock));
  // setdceclock 2.1: DISPCLK from GCK_DFS; the clock the table returns. DPREFCLK and 0 kHz are refused.
  namespace dc = amd_atom::fw::set_dce_clock_parameters_v2_1;
  uint32_t actual = 0;
  rig.clear_echo();
  CHECK(rig.vbios->set_dce_clock(amd_display::AmdVbiosDceClock::Dispclk, 600'000, &actual) && actual == 599'000);
  CHECK(rig.dword(dc::dceclk_10khz.offset) == 60'000 && rig.byte(dc::dceclktype.offset) == amd_atom::legacy::DCE_CLOCK_TYPE_DISPCLK &&
        rig.byte(dc::dceclksrc.offset) == amd_atom::legacy::ATOM_GCK_DFS);
  CHECK(!rig.vbios->set_dce_clock(amd_display::AmdVbiosDceClock::Dprefclk, 600'000, &actual));
  CHECK(!rig.vbios->set_dce_clock(amd_display::AmdVbiosDceClock::Dispclk, 0, &actual));
  // Accelerated mode: ATOM_S6_ACC_MODE in BIOS_SCRATCH_6; without a scratch base it reads false.
  CHECK(!rig.vbios->accelerated_mode());
  rig.host.regs[kScratch + 6] = kScratch6AcceleratedMode;
  CHECK(rig.vbios->accelerated_mode());
  rig.host.regs[kScratch + 6] = ~kScratch6AcceleratedMode;
  CHECK(!rig.vbios->accelerated_mode());
  AmdNavi2xDisplayVbios no_scratch(*rig.interpreter, rig.host, rig.image, 0);
  rig.host.regs[kScratch + 6] = kScratch6AcceleratedMode;
  CHECK(!no_scratch.accelerated_mode());
}

void test_failing_tables() {
  using A = amd_display::AmdVbiosTransmitterAction;
  {
    // Missing tables: every call fails with the interpreter's error; the error clears after a success.
    Rig rig;
    CHECK(rig.open());
    CHECK(!rig.vbios->enable_disp_power_gating(1, amd_display::AmdVbiosPipeGating::Init) && rig.vbios->last_error() != AtomError::None);
    CHECK(!rig.vbios->transmitter_control(link(0, amd_display::AmdVbiosEncoderMode::DisplayPort, 0), A::Init));
    amd_display::AmdVbiosPixelClock clock;
    clock.clock_100hz = 1'485'000;
    CHECK(!rig.vbios->set_pixel_clock(clock));
    uint32_t actual = 7;
    CHECK(!rig.vbios->set_dce_clock(amd_display::AmdVbiosDceClock::Dispclk, 600'000, &actual) && actual == 7);
  }
  {
    // Tables that fail as they run.
    Rig rig;
    rig.command(command::kEnableDispPowerGating, kFailing, 2, 1);
    rig.command(command::kDIG1TransmitterControl, kFailing, 1, 6);
    rig.command(command::kSetPixelClock, echo_code(), 1, 7);
    CHECK(rig.open());
    CHECK(!rig.vbios->enable_disp_power_gating(1, amd_display::AmdVbiosPipeGating::Init) && rig.vbios->last_error() != AtomError::None);
    CHECK(!rig.vbios->transmitter_control(link(0, amd_display::AmdVbiosEncoderMode::DisplayPort, 0), A::Init));
    amd_display::AmdVbiosPixelClock clock;
    clock.clock_100hz = 1'485'000;
    CHECK(rig.vbios->set_pixel_clock(clock) && rig.vbios->last_error() == AtomError::None);
  }
  {
    // A transmitter table revision the AtomBios unit does not build (1.7, whose layout no companion gives).
    Rig rig;
    rig.command(command::kDIG1TransmitterControl, echo_code(), 1, 7);
    CHECK(rig.open());
    CHECK(!rig.vbios->transmitter_control(link(0, amd_display::AmdVbiosEncoderMode::DisplayPort, 0), A::Init) &&
          rig.vbios->last_error() == AtomError::BadRevision);
  }
}

}  // namespace

int main() {
  test_helpers();
  test_clocks();
  test_links();
  test_tables();
  test_failing_tables();
  if (g_failed != 0) {
    printf("AmdNavi2xDisplayVbiosTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xDisplayVbiosTest: all passed\n");
  return 0;
}
