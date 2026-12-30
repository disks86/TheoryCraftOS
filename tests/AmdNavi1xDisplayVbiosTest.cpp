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

// Host test of AmdNavi1xDisplayVbios (Navi1x.md 12 over AtomBios.md 12.5, 12.16, 12.17): the encoder-to-PHY map (both object-id forms),
// the connector modes, the HPD pin of a gpio_pin_lut entry, the board's links from displayobjectinfo 1.4 (skipped paths, the HPD lookup),
// the display clocks by revision (dce_info VCO, getsmuclockinfo on firmware_info 3.3, the default), and each command table run through the
// interpreter on a fake atomfirmware image whose tables echo their parameter space to registers (the bytes checked against the 12.17
// layouts), with the argument checks, the revision gates, a failing table and a closed object. Every single-bit flip and truncation of
// the display object table is read without a sanitizer report.
#include <stdio.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDisplayVbios.hpp"

using namespace hardware::amd_navi1x;
using namespace hardware;
using namespace amdatomtest;
using amd_atom::AtomError;
namespace command = amd_atom::command;
namespace data = amd_atom::data;
namespace fw = amd_atom::fw;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kEcho = 0x100;     // PS dword i lands in register kEcho + i
constexpr uint32_t kScratch = 0x5C9;  // firmware_info's bios_scratch_reg_startaddr
constexpr uint32_t kHpdA = 0x34C0 + kDcGpioHpdADword;

struct TableBytes {
  std::vector<uint8_t> t;
  explicit TableBytes(uint32_t size) : t(size, 0) {}
  void u8(uint32_t at, uint8_t v) { t.at(at) = v; }
  void u16(uint32_t at, uint16_t v) { u8(at, lo(v)); u8(at + 1, hi(v)); }
  void u32(uint32_t at, uint32_t v) { u16(at, static_cast<uint16_t>(v)); u16(at + 2, static_cast<uint16_t>(v >> 16)); }
  void bytes(uint32_t at, std::initializer_list<uint8_t> b) {
    for (uint8_t v : b) u8(at++, v);
  }
  std::vector<uint8_t> body() const { return std::vector<uint8_t>(t.begin() + 4, t.end()); }
};

// Copies PS[0..4) to REG[kEcho + i], then writes `result` (if non-zero) to PS[0].
std::vector<uint8_t> echo_code(uint32_t result = 0) {
  std::vector<uint8_t> code;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t reg = kEcho + i;
    code.insert(code.end(), {kMove + kDReg, attr(kSPs), lo(reg), hi(reg), static_cast<uint8_t>(i)});
  }
  if (result != 0) {
    code.insert(code.end(), {kMove + kDPs, attr(kSImm), 0, lo(result), hi(result), static_cast<uint8_t>(result >> 16),
                             static_cast<uint8_t>(result >> 24)});
  }
  code.push_back(kEot);
  return code;
}
const std::vector<uint8_t> kFailing = {0xFF};

TableBytes firmware_info() {
  TableBytes f(0x60);
  f.u32(0x18, kScratch);
  return f;
}

// dce_info: 27 MHz crystal, 600 MHz boot DISPCLK, 270 MHz DP PHY reference; 4.4+ room for the VCO at 0x30.
TableBytes dce_info(uint32_t size, uint32_t vco_10khz) {
  TableBytes d(size);
  d.u32(0x08, 60000);
  d.u16(0x0C, 2700);
  d.u16(0x24, 27000);
  if (size >= 0x48) d.u32(0x30, vco_10khz);
  return d;
}

void path_v2(TableBytes& h, uint32_t at, uint16_t display, uint16_t disp_rec, uint16_t encoder, uint16_t tag) {
  h.u16(at, display);
  h.u16(at + 2, disp_rec);
  h.u16(at + 4, encoder);
  h.u16(at + 12, tag);
}

// Five paths: DP on UNIPHY A with HPD 1 (pin id 0x11), HDMI on UNIPHY1 link B (PHY D, displayobject.h id) with HPD 4 (pin 0x14) and DDC,
// eDP on UNIPHY2 A with an HPD pin not in the LUT, a VGA connector (skipped), a second DP on PHY A (skipped).
TableBytes object_table() {
  TableBytes h(0xC0);
  h.u16(0x04, 0x00FF);
  h.u8(0x06, 5);
  path_v2(h, 0x08, 0x3113, 0x60, 0x211E, 0x0001);   // connector DisplayPort (19), UNIPHY enum 1
  path_v2(h, 0x18, 0x310C, 0x70, 0x2202, 0x0002);   // HDMI-A (12), UNIPHY1 (displayobject.h id 2) enum 2
  path_v2(h, 0x28, 0x3114, 0x80, 0x2121, 0x0004);   // eDP (20), UNIPHY2 enum 1
  path_v2(h, 0x38, 0x3105, 0, 0x2120, 0x0008);      // VGA (5) on UNIPHY1: not a DCN connector
  path_v2(h, 0x48, 0x3113, 0, 0x211E, 0x0010);      // DisplayPort again on PHY A
  h.bytes(0x60, {2, 4, 0x11, 1});                   // HPD pin 0x11
  h.bytes(0x64, {0xFF, 2});
  h.bytes(0x70, {1, 4, 0x92, 0xA0});                // I2C line 0x92
  h.bytes(0x74, {2, 4, 0x14, 1});                   // HPD pin 0x14
  h.bytes(0x78, {0xFF, 2});
  h.bytes(0x80, {2, 4, 0x33, 1});                   // HPD pin 0x33: no LUT entry
  h.bytes(0x84, {0x17, 6, 0x01, 0, 0, 0});          // internal display
  h.bytes(0x8A, {0xFF, 2});
  return h;
}

std::vector<uint8_t> pin_lut() {
  std::vector<uint8_t> b;
  auto entry = [&](uint32_t reg, uint8_t shift, uint8_t id) {
    b.insert(b.end(), {lo(reg), hi(reg), static_cast<uint8_t>(reg >> 16), static_cast<uint8_t>(reg >> 24), shift, static_cast<uint8_t>(shift + 1), id, 0});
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
  std::unique_ptr<AmdNavi1xDisplayVbios> vbios;

  explicit Rig(uint8_t fw_crev = 3, uint8_t dce_crev = 4, uint32_t vco = 360000) {
    builder.bytes()[ImageBuilder::kRomHeader + 2] = 2;   // atomfirmware
    builder.data(data::kfirmwareinfo, firmware_info().body(), 3, fw_crev);
    builder.data(data::kdce_info, dce_info(dce_crev >= 4 ? 212 : 56, vco).body(), 4, dce_crev);
  }
  void command(uint8_t index, const std::vector<uint8_t>& code, uint8_t frev, uint8_t crev) { (void)builder.command(index, code, 0, 48, frev, crev); }
  void standard_tables() {
    command(command::kEnableDispPowerGating, echo_code(), 2, 1);
    command(command::kDIG1TransmitterControl, echo_code(), 1, 6);
    command(command::kSetPixelClock, echo_code(), 1, 7);
    command(command::kSetDCEClock, echo_code(), 2, 1);
  }
  AtomError open(uint32_t controllers = 6, uint32_t transmitters = 6) {
    bytes = builder.build();
    if (image.open(ConstByteView(bytes.data(), bytes.size())) != AtomError::None) return AtomError::TableMalformed;
    vbios = std::make_unique<AmdNavi1xDisplayVbios>(image, host, time, arena, controllers, transmitters);
    return vbios->open();
  }
  uint8_t byte(uint32_t at) {
    const uint32_t reg = kEcho + at / 4;
    const uint32_t v = host.regs.count(reg) ? host.regs[reg] : 0;
    return static_cast<uint8_t>(v >> (8 * (at % 4)));
  }
  uint32_t dword(uint32_t at) { return byte(at) | uint32_t{byte(at + 1)} << 8 | uint32_t{byte(at + 2)} << 16 | uint32_t{byte(at + 3)} << 24; }
};

amd_display::AmdVbiosTransmitter dp_link(uint8_t phy) {
  amd_display::AmdVbiosTransmitter t;
  t.transmitter = phy;
  t.dig = phy;
  t.hpd = 2;
  t.lanes = 4;
  t.connector_object_id = 0x3113;
  t.mode = amd_display::AmdVbiosEncoderMode::DisplayPort;
  t.symbol_clock_khz = 270000;
  return t;
}

// ------------------------------------------------------------------------------------------------------------------------ pure parts

void test_mapping() {
  uint8_t phy = 0xEE;
  CHECK(display_transmitter_of_encoder(0x211E, &phy) && phy == 0);
  CHECK(display_transmitter_of_encoder(0x221E, &phy) && phy == 1);
  CHECK(display_transmitter_of_encoder(0x2120, &phy) && phy == 2);
  CHECK(display_transmitter_of_encoder(0x2220, &phy) && phy == 3);
  CHECK(display_transmitter_of_encoder(0x2121, &phy) && phy == 4);
  CHECK(display_transmitter_of_encoder(0x2221, &phy) && phy == 5);
  CHECK(display_transmitter_of_encoder(0x2101, &phy) && phy == 0);   // displayobject.h ids
  CHECK(display_transmitter_of_encoder(0x2202, &phy) && phy == 3);
  CHECK(display_transmitter_of_encoder(0x2203, &phy) && phy == 5);
  phy = 0xEE;
  CHECK(!display_transmitter_of_encoder(0x2125, &phy) && phy == 0xEE);   // UNIPHY3 (G)
  CHECK(!display_transmitter_of_encoder(0x231E, &phy));                  // enum 3
  CHECK(!display_transmitter_of_encoder(0x201E, &phy));                  // enum 0
  CHECK(!display_transmitter_of_encoder(0x311E, &phy));                  // a connector
  CHECK(!display_transmitter_of_encoder(0x2115, &phy));                  // a DAC
  CHECK(!display_transmitter_of_encoder(0xA11E, &phy));                  // reserved bit 15

  using C = amd_atom::AtomConnectorType;
  using M = amd_display::AmdVbiosEncoderMode;
  M mode = M::Lvds;
  CHECK(display_encoder_mode(C::DisplayPort, &mode) && mode == M::DisplayPort);
  CHECK(display_encoder_mode(C::Edp, &mode) && mode == M::DisplayPort);
  CHECK(display_encoder_mode(C::HdmiA, &mode) && mode == M::Hdmi);
  CHECK(display_encoder_mode(C::HdmiB, &mode) && mode == M::Hdmi);
  CHECK(display_encoder_mode(C::DviD, &mode) && mode == M::Dvi);
  CHECK(display_encoder_mode(C::DviI, &mode) && mode == M::Dvi);
  CHECK(display_encoder_mode(C::Lvds, &mode) && mode == M::Lvds);
  CHECK(!display_encoder_mode(C::Vga, &mode) && !display_encoder_mode(C::Unknown, &mode) && !display_encoder_mode(C::Svideo, &mode));

  amd_atom::AtomFwGpioPin pin;
  pin.register_index = kHpdA;
  uint8_t hpd = 0xEE;
  const uint8_t shifts[] = {0, 8, 16, 24, 26, 28};
  for (uint8_t i = 0; i < 6; ++i) {
    pin.bit_shift = shifts[i];
    CHECK(display_hpd_pin_of_gpio(pin, kHpdA, &hpd) && hpd == i);
  }
  pin.bit_shift = 4;
  CHECK(!display_hpd_pin_of_gpio(pin, kHpdA, &hpd));
  pin.bit_shift = 0;
  pin.register_index = kHpdA + 1;
  CHECK(!display_hpd_pin_of_gpio(pin, kHpdA, &hpd));
}

void test_links() {
  Rig rig;
  rig.builder.data(data::kdisplayobjectinfo, object_table().body(), 1, 4);
  rig.builder.data(data::kgpio_pin_lut, pin_lut(), 2, 1);
  CHECK(rig.open() == AtomError::None);
  auto info = std::make_unique<amd_atom::AtomFwDisplayInfo>();
  DisplayLinks links;
  CHECK(display_links(rig.image, 6, kHpdA, *info, &links) == AtomError::None);
  CHECK(links.count == 3 && links.skipped == 2);
  const DisplayLink& dp = links.links[0];
  CHECK(dp.transmitter.transmitter == 0 && dp.transmitter.dig == 0 && dp.has_hpd && dp.transmitter.hpd == 0 && !dp.has_ddc);
  CHECK(dp.transmitter.mode == amd_display::AmdVbiosEncoderMode::DisplayPort && dp.transmitter.connector_object_id == 0x3113 &&
        dp.connector == amd_atom::AtomConnectorType::DisplayPort && dp.transmitter.lanes == 4);
  const DisplayLink& hdmi = links.links[1];
  CHECK(hdmi.transmitter.transmitter == 3 && hdmi.transmitter.dig == 3 && hdmi.has_hpd && hdmi.transmitter.hpd == 3);
  CHECK(hdmi.has_ddc && hdmi.ddc_id == 0x92 && hdmi.transmitter.mode == amd_display::AmdVbiosEncoderMode::Hdmi);
  const DisplayLink& edp = links.links[2];
  CHECK(edp.transmitter.transmitter == 4 && !edp.has_hpd && edp.internal && edp.connector == amd_atom::AtomConnectorType::Edp);
  CHECK(links.hpd_pins() == ((1u << 0) | (1u << 3)));
  amd_display::AmdVbiosTransmitter storage[kMaxDisplayLinks];
  const ArrayView<const amd_display::AmdVbiosTransmitter> view = links.transmitters(storage);
  CHECK(view.size() == 3 && view[1].transmitter == 3);

  // A chip with five PHYs (Navi 14): PHY E is out of range only for four; with four the eDP path is skipped too.
  CHECK(display_links(rig.image, 5, kHpdA, *info, &links) == AtomError::None && links.count == 3);
  CHECK(display_links(rig.image, 4, kHpdA, *info, &links) == AtomError::None && links.count == 2 && links.skipped == 3);
  // The HPD register elsewhere: no pins.
  CHECK(display_links(rig.image, 6, kHpdA + 4, *info, &links) == AtomError::None && links.hpd_pins() == 0);
  CHECK(display_links(rig.image, 7, kHpdA, *info, &links) == AtomError::BadArgument && links.count == 0);

  // Without the table, or with another revision: passed up.
  Rig none;
  CHECK(none.open() == AtomError::None);
  CHECK(display_links(none.image, 6, kHpdA, *info, &links) == AtomError::TableMissing);
  Rig old;
  old.builder.data(data::kdisplayobjectinfo, object_table().body(), 1, 3);
  CHECK(old.open() == AtomError::None);
  CHECK(display_links(old.image, 6, kHpdA, *info, &links) == AtomError::BadRevision);
}

void test_links_fuzz() {
  Rig base;
  base.builder.data(data::kdisplayobjectinfo, object_table().body(), 1, 4);
  base.builder.data(data::kgpio_pin_lut, pin_lut(), 2, 1);
  const std::vector<uint8_t> good = base.builder.build();
  auto info = std::make_unique<amd_atom::AtomFwDisplayInfo>();
  uint32_t opened = 0;
  for (size_t bit = 0; bit < good.size() * 8; ++bit) {
    std::vector<uint8_t> bytes = good;
    bytes[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    amd_atom::AmdAtomImage image;
    if (image.open(ConstByteView(bytes.data(), bytes.size())) != AtomError::None) continue;
    ++opened;
    DisplayLinks links;
    (void)display_links(image, 6, kHpdA, *info, &links);
    CHECK(links.count <= kMaxDisplayLinks);
    for (uint32_t i = 0; i < links.count; ++i) CHECK(links.links[i].transmitter.transmitter < 6 && links.links[i].transmitter.hpd < 6);
  }
  CHECK(opened > 0);
  for (size_t length = 0; length < good.size(); length += 7) {
    amd_atom::AmdAtomImage image;
    if (image.open(ConstByteView(good.data(), length)) != AtomError::None) continue;
    DisplayLinks links;
    (void)display_links(image, 6, kHpdA, *info, &links);
    CHECK(links.count <= kMaxDisplayLinks);
  }
}

// ------------------------------------------------------------------------------------------------------------------------ clocks

void test_clocks() {
  {
    // dce_info 4.4 with the VCO.
    Rig rig(4, 4, 360000);
    CHECK(rig.open() == AtomError::None && rig.vbios->opened());
    const DisplayVbiosClocks& c = rig.vbios->clocks();
    CHECK(c.crystal_khz == 27000 && c.dentist_vco_khz == 3600000 && c.vco_source == VcoSource::kDceInfo);
    CHECK(c.dpphy_refclk_khz == 270000 && c.bootup_dispclk_khz == 600000 && rig.vbios->scratch_base() == kScratch);
  }
  {
    // firmware_info 3.3 with dce_info 4.1: getsmuclockinfo's PLL VCO of SYSPLL0 (10 kHz units).
    Rig rig(3, 1, 0);
    rig.command(command::kgetsmuclockinfo, echo_code(385000), 3, 1);
    CHECK(rig.open() == AtomError::None);
    const DisplayVbiosClocks& c = rig.vbios->clocks();
    CHECK(c.dentist_vco_khz == 3850000 && c.vco_source == VcoSource::kSmuClockInfo);
    namespace in = fw::atom_get_smu_clock_info_parameters_v3_1;
    CHECK(rig.byte(in::syspll_id.offset) == fw::SMU11_SYSPLL0_ID && rig.byte(in::command.offset) == 1);
  }
  {
    // No table to ask, a failing one, or a VCO of 0: DisplayCore's 3.6 GHz.
    Rig none(3, 1, 0);
    CHECK(none.open() == AtomError::None && none.vbios->clocks().dentist_vco_khz == kDefaultDentistVcoKhz &&
          none.vbios->clocks().vco_source == VcoSource::kDefault);
    Rig failing(3, 1, 0);
    failing.command(command::kgetsmuclockinfo, kFailing, 3, 1);
    CHECK(failing.open() == AtomError::None && failing.vbios->clocks().vco_source == VcoSource::kDefault);
    Rig zero(4, 4, 0);
    CHECK(zero.open() == AtomError::None && zero.vbios->clocks().vco_source == VcoSource::kDefault);
  }
  {
    // dce_info 4.1 with firmware_info 3.4 is not a pair 12.16 allows; no dce_info at all.
    Rig bad(4, 1, 0);
    CHECK(bad.open() == AtomError::BadRevision && !bad.vbios->opened() && bad.vbios->last_error() == AtomError::BadRevision);
    Rig missing;
    missing.builder = ImageBuilder();
    missing.builder.bytes()[ImageBuilder::kRomHeader + 2] = 2;
    missing.builder.data(data::kfirmwareinfo, firmware_info().body(), 3, 3);
    CHECK(missing.open() == AtomError::TableMissing && !missing.vbios->opened());
  }
  {
    Rig rig;
    CHECK(rig.open(0, 6) == AtomError::BadArgument && rig.open(7, 6) == AtomError::BadArgument && rig.open(6, 0) == AtomError::BadArgument &&
          rig.open(6, 7) == AtomError::BadArgument);
  }
}

// ------------------------------------------------------------------------------------------------------------------------ tables

void test_power_gating_and_accelerated() {
  Rig rig;
  rig.standard_tables();
  CHECK(rig.open() == AtomError::None);
  CHECK(!rig.vbios->accelerated_mode());
  rig.host.regs[kScratch + 6] = amd_atom::legacy::ATOM_S6_ACC_MODE;
  CHECK(rig.vbios->accelerated_mode());
  namespace p = fw::enable_disp_power_gating_parameters_v2_1;
  using G = amd_display::AmdVbiosPipeGating;
  CHECK(rig.vbios->enable_disp_power_gating(1, G::Init));
  CHECK(rig.byte(p::disp_pipe_id.offset) == 0 && rig.byte(p::enable.offset) == 7);
  CHECK(rig.vbios->enable_disp_power_gating(4, G::Disable));
  CHECK(rig.byte(p::disp_pipe_id.offset) == 3 && rig.byte(p::enable.offset) == 0);
  CHECK(rig.vbios->enable_disp_power_gating(6, G::Enable));
  CHECK(rig.byte(p::disp_pipe_id.offset) == 5 && rig.byte(p::enable.offset) == 1 && rig.vbios->last_error() == AtomError::None);
  CHECK(!rig.vbios->enable_disp_power_gating(0, G::Enable) && rig.vbios->last_error() == AtomError::BadArgument);
  CHECK(!rig.vbios->enable_disp_power_gating(7, G::Enable));
  // Navi 14: five controllers.
  Rig n14;
  n14.standard_tables();
  CHECK(n14.open(5, 5) == AtomError::None && !n14.vbios->enable_disp_power_gating(6, G::Disable) && n14.vbios->enable_disp_power_gating(5, G::Disable));
}

void test_transmitter() {
  Rig rig;
  rig.standard_tables();
  CHECK(rig.open() == AtomError::None);
  namespace p = fw::dig_transmitter_control_parameters_v1_6;
  using A = amd_display::AmdVbiosTransmitterAction;
  amd_display::AmdVbiosTransmitter t = dp_link(3);
  CHECK(rig.vbios->transmitter_control(t, A::Enable));
  CHECK(rig.byte(p::phyid.offset) == 3 && rig.byte(p::action.offset) == fw::ATOM_TRANSMITTER_ACTION_ENABLE);
  CHECK(rig.byte(p::lanenum.offset) == 4 && rig.dword(p::symclk_10khz.offset) == 27000);
  CHECK(rig.byte(p::hpdsel.offset) == 3 && rig.byte(p::digfe_sel.offset) == 0 && rig.byte(p::connobj_id.offset) == 0x13);
  CHECK(rig.vbios->transmitter_control(t, A::Init) && rig.byte(p::action.offset) == fw::ATOM_TRANSMITTER_ACTION_INIT);
  CHECK(rig.vbios->transmitter_control(t, A::Disable) && rig.byte(p::action.offset) == fw::ATOM_TRANSMITTER_ACTION_DISABLE);
  CHECK(rig.vbios->transmitter_control(t, A::PanelPowerOn) && rig.byte(p::action.offset) == fw::ATOM_TRANSMITTER_ACTION_POWER_ON);
  CHECK(rig.vbios->transmitter_control(t, A::PanelPowerOff) && rig.byte(p::action.offset) == fw::ATOM_TRANSMITTER_ACTION_POWER_OFF);
  // The arguments built: PHY D is UNIPHY1 link B; an HDMI link's character clock.
  amd_atom::AtomTransmitterArgs a;
  CHECK(rig.vbios->transmitter_args(t, A::Enable, &a) && a.phy.phy == amd_atom::AtomPhy::Uniphy1 && a.phy.link_b && a.dig == 3 &&
        a.dp_link_rate_khz == 270000 && a.dp_lanes == 4 && a.pixel_clock_khz == 0 && a.coherent && a.dc_convention &&
        a.pll == fw::ATOM_COMBOPHY_PLL0 + 3);
  t.mode = amd_display::AmdVbiosEncoderMode::Hdmi;
  t.symbol_clock_khz = 297000;
  t.transmitter = t.dig = 4;
  CHECK(rig.vbios->transmitter_args(t, A::Enable, &a) && a.phy.phy == amd_atom::AtomPhy::Uniphy2 && !a.phy.link_b && a.pixel_clock_khz == 297000 &&
        a.dp_link_rate_khz == 0 && a.encoder_mode == fw::ATOM_ENCODER_MODE_HDMI && !a.dual_link);
  t.mode = amd_display::AmdVbiosEncoderMode::Dvi;
  t.lanes = 8;
  CHECK(rig.vbios->transmitter_args(t, A::Enable, &a) && a.dual_link);
  // No HPD pin: kNoHpd passes.
  t = dp_link(0);
  t.hpd = amd_atom::kNoHpd;
  CHECK(rig.vbios->transmitter_control(t, A::Enable) && rig.byte(p::hpdsel.offset) == 0);
  // Bad arguments: PHY or DIG beyond the chip, an HPD pin beyond 6, a DP lane count of 3.
  t = dp_link(6);
  CHECK(!rig.vbios->transmitter_control(t, A::Enable) && rig.vbios->last_error() == AtomError::BadArgument);
  t = dp_link(0);
  t.dig = 6;
  CHECK(!rig.vbios->transmitter_control(t, A::Enable));
  t = dp_link(0);
  t.hpd = 6;
  CHECK(!rig.vbios->transmitter_control(t, A::Enable));
  t = dp_link(0);
  t.lanes = 3;
  CHECK(!rig.vbios->transmitter_control(t, A::Enable));
  // Revision 7 (12.17's newer one) is not described: BadRevision; a failing table is passed up.
  Rig v7;
  v7.command(command::kDIG1TransmitterControl, echo_code(), 1, 7);
  CHECK(v7.open() == AtomError::None && !v7.vbios->transmitter_control(dp_link(0), A::Enable) && v7.vbios->last_error() == AtomError::BadRevision);
  Rig failing;
  failing.command(command::kDIG1TransmitterControl, kFailing, 1, 6);
  CHECK(failing.open() == AtomError::None && !failing.vbios->transmitter_control(dp_link(0), A::Enable) &&
        failing.vbios->last_error() == AtomError::InvalidOpcode);
}

void test_pixel_and_dce_clock() {
  Rig rig;
  rig.standard_tables();
  CHECK(rig.open() == AtomError::None);
  namespace p = fw::set_pixel_clock_parameter_v1_7;
  amd_display::AmdVbiosPixelClock c;
  c.otg = 2;
  c.pll = fw::ATOM_COMBOPHY_PLL0 + 1;
  c.transmitter = 3;
  c.clock_100hz = 1485004;   // 148.5004 MHz: the nearest kHz is 148500
  c.bpc = 10;
  c.mode = amd_display::AmdVbiosEncoderMode::Hdmi;
  CHECK(rig.vbios->set_pixel_clock(c));
  CHECK(rig.dword(p::pixclk_100hz.offset) == 1485000 && rig.byte(p::pll_id.offset) == fw::ATOM_COMBOPHY_PLL0 + 1 &&
        rig.byte(p::crtc_id.offset) == 2 && rig.byte(p::encoderobjid.offset) == amd_atom::legacy::ENCODER_OBJECT_ID_INTERNAL_UNIPHY1);
  CHECK(rig.byte(p::encoder_mode.offset) == fw::ATOM_ENCODER_MODE_HDMI && rig.byte(p::deep_color_ratio.offset) != 0);
  // Every PLL 12.17 names; others refused.
  for (uint8_t pll : {uint8_t{fw::ATOM_PPLL0}, uint8_t{fw::ATOM_GCK_DFS}, uint8_t{fw::ATOM_DP_DTO}, uint8_t{fw::ATOM_COMBOPHY_PLL5}}) {
    c.pll = pll;
    CHECK(rig.vbios->set_pixel_clock(c));
  }
  c.pll = 0x1A;
  CHECK(!rig.vbios->set_pixel_clock(c) && rig.vbios->last_error() == AtomError::BadArgument);
  c.pll = fw::ATOM_PPLL0;
  c.bpc = 7;
  CHECK(!rig.vbios->set_pixel_clock(c));
  c.bpc = 8;
  c.otg = 6;
  CHECK(!rig.vbios->set_pixel_clock(c));
  c.otg = 0;
  c.transmitter = 6;
  CHECK(!rig.vbios->set_pixel_clock(c));
  // DVI dual link must agree with the table's own 165 MHz rule.
  c.transmitter = 0;
  c.mode = amd_display::AmdVbiosEncoderMode::Dvi;
  c.clock_100hz = 2000000;
  c.dvi_dual_link = false;
  CHECK(!rig.vbios->set_pixel_clock(c));
  c.dvi_dual_link = true;
  CHECK(rig.vbios->set_pixel_clock(c));
  c.clock_100hz = 1650000;
  CHECK(!rig.vbios->set_pixel_clock(c));
  c.dvi_dual_link = false;
  CHECK(rig.vbios->set_pixel_clock(c));
  // Revision 6 is not the DCN one.
  Rig v6;
  v6.command(command::kSetPixelClock, echo_code(), 1, 6);
  CHECK(v6.open() == AtomError::None && !v6.vbios->set_pixel_clock(c) && v6.vbios->last_error() == AtomError::BadRevision);

  // SetDCEClock 2.1: DISPCLK from GCK_DFS; the table's answer is the clock set.
  namespace d = fw::set_dce_clock_parameters_v2_1;
  Rig dce;
  dce.command(command::kSetDCEClock, echo_code(61000), 2, 1);
  CHECK(dce.open() == AtomError::None);
  uint32_t actual = 0;
  CHECK(dce.vbios->set_dce_clock(amd_display::AmdVbiosDceClock::Dispclk, 600000, &actual) && actual == 610000);
  CHECK(dce.dword(d::dceclk_10khz.offset) == 60000 && dce.byte(d::dceclktype.offset) == fw::DCE_CLOCK_TYPE_DISPCLK &&
        dce.byte(d::dceclksrc.offset) == fw::ATOM_GCK_DFS);
  CHECK(!dce.vbios->set_dce_clock(amd_display::AmdVbiosDceClock::Dprefclk, 600000, &actual) && actual == 0 &&
        dce.vbios->last_error() == AtomError::BadArgument);
  CHECK(!dce.vbios->set_dce_clock(amd_display::AmdVbiosDceClock::Dispclk, 0, &actual));
}

void test_closed() {
  Rig rig(4, 1, 0);   // open() fails
  rig.standard_tables();
  CHECK(rig.open() != AtomError::None);
  uint32_t actual = 5;
  CHECK(!rig.vbios->accelerated_mode());
  CHECK(!rig.vbios->enable_disp_power_gating(1, amd_display::AmdVbiosPipeGating::Init) && rig.vbios->last_error() == AtomError::NotOpen);
  CHECK(!rig.vbios->transmitter_control(dp_link(0), amd_display::AmdVbiosTransmitterAction::Init));
  CHECK(!rig.vbios->set_pixel_clock(amd_display::AmdVbiosPixelClock{}));
  CHECK(!rig.vbios->set_dce_clock(amd_display::AmdVbiosDceClock::Dispclk, 600000, &actual) && actual == 0);
}

}  // namespace

int main() {
  test_mapping();
  test_links();
  test_links_fuzz();
  test_clocks();
  test_power_gating_and_accelerated();
  test_transmitter();
  test_pixel_and_dce_clock();
  test_closed();
  if (g_failed != 0) {
    printf("AmdNavi1xDisplayVbiosTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xDisplayVbiosTest: all passed\n");
  return 0;
}
