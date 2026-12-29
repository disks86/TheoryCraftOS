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

// The connector list and detection of the R300 unit (AMD/R300/AmdR300Connectors, AmdR300Detect) against R300.Combios.md 9,
// AtomBios.md 12.2, 12.2.1, 12.3, 12.4 and 12.15, and RadeonKmsCore.Platform.md 5: a COMBIOS table on the legacy encoders (a DVI-I's
// two halves, the TV DAC shared with S-video, the MM-engine line without a bus, the panel size, shared DDC lines, an AVIVO chip refused),
// the ATOM object table (paths merged by connector object, the DDC line from GPIO_I2C_Info, the HPD pin from GPIO_Pin_LUT on the AVIVO
// register, a router, DisplayPort skipped) and SupportedDevicesInfo (encoders classified by half, legacy and AVIVO chips), and
// detection through the hardware steps (an EDID over DDC, HPD on a DVI port, load detection only on a forced probe, the BIOS scratch
// connected bits, the DVI re-probe), with every connector added through the detection wrapper.
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "FakeAmdR300Chip.hpp"
#include "FakeAmdR300Display.hpp"
#include "FakeDriverTime.hpp"
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Connectors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomParams.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonBios.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;
namespace ar = hardware::amd_radeon;
namespace aa = hardware::amd_atom;
namespace d = hardware::amd_radeon::atom::def;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

AmdR300Chip make(uint16_t id) {
  AmdR300Chip chip;
  if (!AmdR300Chip::identify(id, BusFacts{}, &chip)) CHECK(false);
  return chip;
}
constexpr uint16_t kR300 = 0x4144, kR420 = 0x4A48, kRs690 = 0x791E, kRv515 = 0x7140;
constexpr uint8_t kNone = DetectConnector::kNone;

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

ar::CombiosConnector combios(ar::ConnectorKind kind, uint32_t devices, ar::CombiosI2cBus ddc, ar::HpdPin hpd = ar::HpdPin::None) {
  ar::CombiosConnector c;
  c.kind = kind, c.devices = devices, c.ddc = ddc, c.hpd = hpd;
  return c;
}

void test_combios() {
  const AmdR300Chip chip = make(kR300);
  const ar::AmdRadeonChip& rc = chip.radeon();
  ar::CombiosConnectors table;
  CHECK(table.add(combios(ar::ConnectorKind::DviI, ar::device::kCrt2 | ar::device::kDfp1,
                          ar::AmdRadeonCombios::ddc_bus_of(rc, ar::DdcLine::Dvi), ar::HpdPin::Hpd1)));
  CHECK(table.add(combios(ar::ConnectorKind::Vga, ar::device::kCrt1, ar::AmdRadeonCombios::ddc_bus_of(rc, ar::DdcLine::Vga))));
  CHECK(table.add(combios(ar::ConnectorKind::SVideo, ar::device::kTv1, ar::CombiosI2cBus{})));
  CHECK(table.add(combios(ar::ConnectorKind::None, ar::device::kCrt1, ar::CombiosI2cBus{})));
  CHECK(table.add(combios(ar::ConnectorKind::Lvds, ar::device::kLcd1, ar::AmdRadeonCombios::mm_engine_bus())));
  ScreenConnectors out;
  CHECK(build_combios_connectors(chip, table, 1024, 768, &out));
  CHECK(out.count == 4 && out.skipped == 1);
  const ScreenConnector& dvi = out.items[0];
  CHECK(dvi.detect.kind == DetectKind::DviI && dvi.analog_devices == ar::device::kCrt2 && dvi.digital_devices == ar::device::kDfp1);
  CHECK(dvi.legacy_analog_valid && dvi.legacy_analog == LegacyOutput::TvDacCrt);
  CHECK(dvi.legacy_digital_valid && dvi.legacy_digital == LegacyOutput::InternalTmds && dvi.detect.tmds_encoder);
  CHECK(dvi.detect.hpd == 0 && dvi.detect.ddc != kNone && dvi.ddc.valid && dvi.detect.analog_encoder == 1);
  const ScreenConnector& vga = out.items[1];
  CHECK(vga.detect.kind == DetectKind::Vga && vga.legacy_analog == LegacyOutput::PrimaryDac && !vga.legacy_digital_valid);
  CHECK(vga.detect.analog_encoder == 0 && vga.detect.hpd == kNone && vga.detect.ddc != kNone && vga.detect.ddc != dvi.detect.ddc);
  const ScreenConnector& tv = out.items[2];
  CHECK(tv.detect.kind == DetectKind::Svideo && tv.analog_devices == ar::device::kTv1 && tv.legacy_analog == LegacyOutput::TvDacTv);
  CHECK(tv.detect.analog_encoder == dvi.detect.analog_encoder);   // the TV DAC: the analogue conflict rule applies
  CHECK(tv.detect.ddc == kNone);
  // The LVDS panel: its size; the MM engine's line has no bus with hardware I2C off.
  const ScreenConnector& lcd = out.items[3];
  CHECK(lcd.detect.kind == DetectKind::Lvds && lcd.legacy_digital == LegacyOutput::Lvds && lcd.detect.ddc == kNone);
  CHECK(lcd.detect.native_width == 1024 && lcd.detect.native_height == 768 && !lcd.detect.tmds_encoder);
  CHECK(!dvi.detect.shared_ddc && !vga.detect.shared_ddc);
  // Two connectors on one line are marked shared.
  ar::CombiosConnectors shared;
  CHECK(shared.add(combios(ar::ConnectorKind::Vga, ar::device::kCrt1, ar::AmdRadeonCombios::ddc_bus_of(rc, ar::DdcLine::Vga))));
  CHECK(shared.add(combios(ar::ConnectorKind::DviD, ar::device::kDfp1, ar::AmdRadeonCombios::ddc_bus_of(rc, ar::DdcLine::Vga))));
  CHECK(build_combios_connectors(chip, shared, 0, 0, &out) && out.count == 2);
  CHECK(out.items[0].detect.shared_ddc && out.items[1].detect.shared_ddc);
  // Nothing drivable, and an AVIVO chip: refused.
  ar::CombiosConnectors empty;
  CHECK(!build_combios_connectors(chip, empty, 0, 0, &out) && out.count == 0);
  CHECK(!build_combios_connectors(make(kRs690), table, 0, 0, &out));
  // A DVI-D with only a TV device has no encoder: skipped.
  ar::CombiosConnectors odd;
  CHECK(odd.add(combios(ar::ConnectorKind::DviD, ar::device::kCv, ar::CombiosI2cBus{})));
  CHECK(!build_combios_connectors(chip, odd, 0, 0, &out) && out.skipped == 1);
}

// A GPIO_I2C_Info entry: eight registers from `reg` (clock mask first), the id, the bit shifts.
void put_line(std::vector<uint8_t>& b, uint16_t reg, uint8_t id, uint8_t shift) {
  const size_t at = b.size();
  b.resize(at + 27, 0);
  for (uint32_t r = 0; r < 8; ++r) {
    const uint16_t v = static_cast<uint16_t>(reg + r);
    b[at + r * 2] = static_cast<uint8_t>(v), b[at + r * 2 + 1] = static_cast<uint8_t>(v >> 8);
  }
  b[at + 0x10] = id;
  for (uint32_t s = 0; s < 8; ++s) b[at + 0x11 + s] = shift;
}

struct AtomRig {
  AtomRig() {
    amdatomtest::ImageBuilder ib;
    std::vector<uint8_t> lines;
    put_line(lines, 0x1F90, 0x11, 0);   // DDC line 0x11 (software only)
    put_line(lines, 0x1FA0, 0x12, 8);   // line 0x12: the router's line
    put_line(lines, 0x1FB0, 0xA0, 0);   // the MM engine's line
    (void)ib.data(aa::data::kGPIO_I2C_Info, lines);
    // GPIO_Pin_LUT: id 7 is bit 0 of AVIVO_DC_GPIO_HPD_A (HPD1), id 8 bit 8 (HPD2), id 9 bit 16 (HPD3: not on these chips).
    std::vector<uint8_t> pins;
    auto pin = [&](uint16_t reg, uint8_t shift, uint8_t id) { pins.insert(pins.end(), {uint8_t(reg), uint8_t(reg >> 8), shift, id}); };
    pin(kAvivoGpioHpdDword, 0, 7), pin(kAvivoGpioHpdDword, 8, 8), pin(kAvivoGpioHpdDword, 16, 9);
    (void)ib.data(aa::data::kGPIO_Pin_LUT, pins);
    bytes = ib.build();
    CHECK(image.open(ConstByteView(bytes.data(), bytes.size())) == aa::AtomError::None);
  }
  std::vector<uint8_t> bytes;
  aa::AmdAtomImage image;
};

constexpr uint16_t encoder_object(uint32_t id) { return static_cast<uint16_t>(0x2100 | id); }
constexpr uint16_t connector_object(uint32_t id) { return static_cast<uint16_t>(0x3100 | id); }

aa::AtomDisplayPath path(uint16_t tag, uint16_t conn, aa::AtomConnectorType type, std::vector<uint16_t> encoders) {
  aa::AtomDisplayPath p;
  p.device_tag = tag, p.connector_object = conn, p.connector_type = type;
  for (uint16_t e : encoders) p.encoders[p.encoder_count++].object = e;
  return p;
}

void test_atom_paths() {
  AtomRig rig;
  const AmdR300Chip chip = make(kRs690);
  auto paths = std::make_unique<aa::AtomDisplayPaths>();
  aa::AtomDisplayPath vga = path(ar::device::kCrt1, connector_object(d::kConnectorObjectIdVga), aa::AtomConnectorType::Vga,
                                 {encoder_object(d::kEncoderObjectIdInternalKldscpDac1)});
  vga.has_ddc = true, vga.ddc_line = 0xA0;   // the MM engine: no bus
  aa::AtomDisplayPath dvi_crt = path(ar::device::kCrt2, connector_object(d::kConnectorObjectIdSingleLinkDviI), aa::AtomConnectorType::DviI,
                                     {encoder_object(d::kEncoderObjectIdInternalKldscpDac2)});
  aa::AtomDisplayPath dvi_dfp = path(ar::device::kDfp1, connector_object(d::kConnectorObjectIdSingleLinkDviI), aa::AtomConnectorType::DviI,
                                     {encoder_object(d::kEncoderObjectIdInternalKldscpTmds1)});
  dvi_dfp.has_ddc = true, dvi_dfp.ddc_line = 0x11, dvi_dfp.has_hpd = true, dvi_dfp.hpd_gpio_id = 7;
  aa::AtomDisplayPath hdmi = path(ar::device::kDfp3, connector_object(12), aa::AtomConnectorType::HdmiA,
                                  {encoder_object(d::kEncoderObjectIdInternalKldscpLvtma), 0x4101});
  hdmi.has_ddc = true, hdmi.ddc_line = 0x11, hdmi.has_hpd = true, hdmi.hpd_gpio_id = 9;   // HPD3: none on these chips
  hdmi.router_count = 1;
  hdmi.routers[0].object = 0x4101, hdmi.routers[0].found = true, hdmi.routers[0].position = 1, hdmi.routers[0].has_i2c = true;
  hdmi.routers[0].i2c_line = 0x12, hdmi.routers[0].i2c_address = 0x70;
  hdmi.routers[0].has_ddc_mux = true, hdmi.routers[0].ddc_mux_pin = 0x3, hdmi.routers[0].ddc_mux_state = 0x1;
  hdmi.routers[0].has_cd_mux = true, hdmi.routers[0].cd_mux_pin = 0xC, hdmi.routers[0].cd_mux_state = 0x4;
  aa::AtomDisplayPath dp = path(ar::device::kDfp2, connector_object(19), aa::AtomConnectorType::DisplayPort,
                                {encoder_object(d::kEncoderObjectIdInternalKldscpTmds1)});
  paths->paths[0] = vga, paths->paths[1] = dvi_crt, paths->paths[2] = dvi_dfp, paths->paths[3] = hdmi, paths->paths[4] = dp;
  paths->count = 5;
  ScreenConnectors out;
  CHECK(build_atom_path_connectors(chip, rig.image, *paths, 1280, 800, &out));
  CHECK(out.count == 3 && out.skipped == 1);
  const ScreenConnector& v = out.items[0];
  CHECK(v.detect.kind == DetectKind::Vga && v.analog_encoder == d::kEncoderObjectIdInternalKldscpDac1 && v.digital_encoder == 0);
  CHECK(v.detect.ddc == kNone && v.detect.hpd == kNone && v.detect.analog_encoder == d::kEncoderObjectIdInternalKldscpDac1);
  CHECK(v.connector_object_id == d::kConnectorObjectIdVga && v.atom_connector == ar::AtomConnector::Vga);
  const ScreenConnector& i = out.items[1];
  CHECK(i.detect.kind == DetectKind::DviI && i.analog_devices == ar::device::kCrt2 && i.digital_devices == ar::device::kDfp1);
  CHECK(i.analog_encoder == d::kEncoderObjectIdInternalKldscpDac2 && i.digital_encoder == d::kEncoderObjectIdInternalKldscpTmds1);
  CHECK(i.detect.ddc == 0x11 && i.ddc.mask_clk_reg == 0x1F90u * 4 && i.ddc.mask_clk == 1u && i.detect.hpd == 0 && i.detect.tmds_encoder);
  const ScreenConnector& h = out.items[2];
  CHECK(h.detect.kind == DetectKind::HdmiA && h.digital_encoder == d::kEncoderObjectIdInternalKldscpLvtma && h.detect.hpd == kNone);
  CHECK(h.router.valid && h.router.address == 0x70 && h.router.ddc_valid && h.router.ddc_mux_pins == 0x3 && h.router.ddc_mux_state == 0x1);
  CHECK(h.router.cd_valid && h.router.cd_mux_pins == 0xC && h.router.cd_mux_state == 0x4 && h.router_lines.id == 0x12);
  CHECK(h.router_lines.mask_clk == (1u << 8));
  CHECK(i.detect.shared_ddc && h.detect.shared_ddc && !v.detect.shared_ddc);
  // No table entries: no lines, no pins, but the connectors stay.
  aa::AmdAtomImage none;
  std::vector<uint8_t> bare = amdatomtest::ImageBuilder().build();
  CHECK(none.open(ConstByteView(bare.data(), bare.size())) == aa::AtomError::None);
  CHECK(build_atom_path_connectors(chip, none, *paths, 0, 0, &out) && out.count == 3 && out.items[1].detect.ddc == kNone);
  // A path whose only encoder is not one of the chip's AVIVO encoders still lists it (the mode set refuses it); a path with none is not.
  paths->paths[0] = path(ar::device::kCrt1, connector_object(5), aa::AtomConnectorType::Vga, {});
  paths->count = 1;
  CHECK(!build_atom_path_connectors(chip, rig.image, *paths, 0, 0, &out) && out.skipped == 1);
}

void test_atom_devices() {
  AtomRig rig;
  aa::AtomBoardConnectors board;
  board.count = 4;
  aa::AtomBoardConnector& v = board.connectors[0];
  v.type = aa::AtomConnectorType::Vga, v.devices = ar::device::kCrt1, v.has_ddc = true, v.ddc_line = 0x11;
  v.encoders[v.encoder_count++] = encoder_object(d::kEncoderObjectIdInternalKldscpDac1);
  aa::AtomBoardConnector& i = board.connectors[1];
  i.type = aa::AtomConnectorType::DviI, i.devices = ar::device::kCrt2 | ar::device::kDfp1, i.hpd_pin = 1;
  i.encoders[i.encoder_count++] = encoder_object(d::kEncoderObjectIdInternalKldscpDac2);
  i.encoders[i.encoder_count++] = encoder_object(d::kEncoderObjectIdInternalKldscpTmds1);
  aa::AtomBoardConnector& l = board.connectors[2];
  l.type = aa::AtomConnectorType::Lvds, l.devices = ar::device::kLcd1;
  l.encoders[l.encoder_count++] = encoder_object(d::kEncoderObjectIdInternalLvtm1);
  aa::AtomBoardConnector& e = board.connectors[3];
  e.type = aa::AtomConnectorType::Edp, e.devices = ar::device::kLcd2;
  ScreenConnectors out;
  CHECK(build_atom_device_connectors(make(kRv515), rig.image, board, 1280, 800, &out));
  CHECK(out.count == 3 && out.skipped == 1);
  CHECK(out.items[0].analog_encoder == d::kEncoderObjectIdInternalKldscpDac1 && out.items[0].detect.ddc == 0x11);
  CHECK(out.items[1].analog_encoder == d::kEncoderObjectIdInternalKldscpDac2 &&
        out.items[1].digital_encoder == d::kEncoderObjectIdInternalKldscpTmds1 && out.items[1].detect.hpd == 0);
  CHECK(out.items[2].digital_encoder == d::kEncoderObjectIdInternalLvtm1 && out.items[2].detect.native_width == 1280 &&
        out.items[2].detect.native_height == 800 && !out.items[2].detect.tmds_encoder);
  // A legacy chip with an AtomBIOS (the R420 group): the legacy encoders, the legacy HPD pins of the DFPs.
  CHECK(build_atom_device_connectors(make(kR420), rig.image, board, 0, 0, &out) && out.count == 3);
  CHECK(out.items[0].legacy_analog_valid && out.items[0].legacy_analog == LegacyOutput::PrimaryDac);
  CHECK(out.items[1].legacy_analog == LegacyOutput::TvDacCrt && out.items[1].legacy_digital == LegacyOutput::InternalTmds);
  CHECK(out.items[1].detect.hpd == 0 && out.items[2].legacy_digital == LegacyOutput::Lvds);
  CHECK(atom_i2c_fixup(make(kR420)) == aa::AtomI2cFixup::R4xx && atom_i2c_fixup(make(kRs690)) == aa::AtomI2cFixup::None);
}

void test_helpers() {
  aa::AtomI2cLine line;
  CHECK(!i2c_lines_of_atom(line).valid);   // no clock mask register: not a line
  line.clk_mask_reg = 0x10, line.data_y_reg = 0x20, line.clk_mask_shift = 3, line.data_y_shift = 40, line.id = 0x91, line.hw_capable = true;
  const ar::RadeonI2cLines l = i2c_lines_of_atom(line);
  CHECK(l.valid && l.mask_clk_reg == 0x40 && l.y_data_reg == 0x80 && l.mask_clk == 8 && l.y_data == 0 && l.id == 0x91 && l.hw_capable);
  CHECK(monitor_connector_type(DetectKind::HdmiA) == ConnectorType::Hdmi && monitor_connector_type(DetectKind::Lvds) == ConnectorType::Internal);
  CHECK(monitor_connector_type(DetectKind::DviA) == ConnectorType::Vga && monitor_connector_type(DetectKind::Component) == ConnectorType::Component);
  CHECK(detect_kind_is_tv(DetectKind::Svideo) && !detect_kind_is_tv(DetectKind::Vga));
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Detection through the hardware steps.

struct DetectRig {
  explicit DetectRig(uint16_t id, bool atom)
      : chip(make(id)), model("mmio", 0x10000), spaces(model, fake_mc(chip), chip.pcie_index_mask()), access(model, chip, time),
        irq(access) {
    (void)atom;
  }
  AmdR300Chip chip;
  RegisterModel model;
  FakeAmdR300Spaces spaces;
  FakeDriverTime time;
  AmdR300Access access;
  AmdR300Irq irq;
  DmaArena allocator{16ull << 20};
  FakeDdcBuses buses;
  FakeLoadDetect load;
};

void test_detection_legacy() {
  DetectRig rig(kR300, false);
  ScreenConnectors list;
  ar::CombiosConnectors table;
  const ar::AmdRadeonChip& rc = rig.chip.radeon();
  CHECK(table.add(combios(ar::ConnectorKind::Vga, ar::device::kCrt1, ar::AmdRadeonCombios::ddc_bus_of(rc, ar::DdcLine::Vga))));
  CHECK(table.add(combios(ar::ConnectorKind::DviI, ar::device::kCrt2 | ar::device::kDfp1, ar::AmdRadeonCombios::ddc_bus_of(rc, ar::DdcLine::Dvi),
                          ar::HpdPin::Hpd1)));
  CHECK(table.add(combios(ar::ConnectorKind::SVideo, ar::device::kTv1, ar::CombiosI2cBus{})));
  CHECK(build_combios_connectors(rig.chip, table, 0, 0, &list) && list.count == 3);
  AmdR300DetectHardware hw(rig.irq, rig.access.radeon(), false, list, rig.buses, rig.load, rig.allocator, rig.time);
  AmdR300Detection detection(rig.allocator, rig.chip, false, ConstByteView(), hw);
  CHECK(detection.valid());
  for (uint32_t i = 0; i < list.count; ++i) CHECK(detection.add(list.items[i].detect));
  CHECK(detection.count() == 3 && detection.load_detect_enabled(0) && detection.load_detect_enabled(2));
  // VGA: an analogue EDID on the VGA line.
  rig.buses.present[0] = true;
  rig.buses.bus[0].edid = make_edid(false, edid_1024x768());
  CHECK(detection.detect(0, false) == DetectStatus::Connected && !detection.use_digital(0) && detection.sink(0).present);
  CHECK(!detection.sink(0).digital && rig.load.calls == 0);
  // The BIOS scratch: COMBIOS BIOS_4 records the CRT.
  CHECK(rig.model.peek(ar::AmdRadeonBios::scratch_register(rc, 4)) != 0);
  // DVI-I: HPD (FP_GEN_CNTL bit 8) with a digital EDID.
  rig.model.poke(0x0284, 1u << 8);
  rig.buses.present[1] = true;
  rig.buses.bus[1].edid = make_edid(true, edid_1280x1024());
  CHECK(detection.detect(1, false) == DetectStatus::Connected && detection.use_digital(1) && detection.sink(1).digital);
  uint8_t edid[512];
  CHECK(hw.read_edid(1, ByteView(edid, sizeof(edid))) == 128 && edid[54] == static_cast<uint8_t>(10800));
  CHECK(hw.read_edid(1, ByteView(edid, 16)) == 16);   // cut to the room given
  CHECK(hw.read_edid(2, ByteView(edid, sizeof(edid))) == 0);   // no line
  // The monitor unplugged: nothing answers; a non-forced probe does no load detection.
  rig.buses.bus[0].edid.clear();
  CHECK(detection.detect(0, false) == DetectStatus::Disconnected && rig.load.calls == 0);
  // A forced probe load-detects the DAC.
  rig.load.devices[0] = ar::device::kCrt1, rig.load.status[0] = DetectStatus::Connected;
  CHECK(detection.detect(0, true) == DetectStatus::Connected && detection.detected_by_load(0) && rig.load.calls == 1);
  // TV: load detection only (forced).
  rig.load.devices[1] = ar::device::kTv1, rig.load.status[1] = DetectStatus::Connected;
  CHECK(detection.detect(2, true) == DetectStatus::Connected);
  CHECK(detection.status(5) == DetectStatus::Unknown && detection.detect(9, true) == DetectStatus::Unknown);
  CHECK(!detection.use_digital(9) && !detection.sink(9).present && detection.monitor_bpc(9, 65000) == 8);
}

void test_detection_avivo() {
  DetectRig rig(kRs690, true);
  ScreenConnectors list;
  list.count = 1;
  ScreenConnector& c = list.items[0];
  c.detect.kind = DetectKind::DviD, c.detect.hpd = 0, c.detect.ddc = 0x11, c.digital_devices = ar::device::kDfp1;
  c.digital_encoder = d::kEncoderObjectIdInternalKldscpTmds1, c.detect.tmds_encoder = true;
  AmdR300DetectHardware hw(rig.irq, rig.access.radeon(), true, list, rig.buses, rig.load, rig.allocator, rig.time);
  AmdR300Detection detection(rig.allocator, rig.chip, true, ConstByteView(), hw);
  CHECK(detection.add(c.detect));
  // HPD1 sensed (DC_HOT_PLUG_DETECT1_INT_STATUS bit 1) but the DDC pins have no contact yet: a re-probe 1 s later.
  rig.model.poke(0x7D04, 1u << 1);
  rig.buses.present[0] = true;   // the bus is there, the monitor's EEPROM does not answer
  CHECK(detection.detect(0, false) == DetectStatus::Disconnected);
  CHECK(!hw.take_reprobe());
  rig.time.advance(1'000'000);
  CHECK(hw.take_reprobe() && !hw.take_reprobe());
  // The EEPROM answers: connected, digital; the ATOM scratch S3 has DFP1 active.
  rig.buses.bus[0].edid = make_edid(true, edid_1280x1024());
  CHECK(detection.detect(0, true) == DetectStatus::Connected && detection.use_digital(0));
  CHECK((rig.model.peek(ar::AmdRadeonBios::scratch_register(rig.chip.radeon(), 3)) & ar::device::kDfp1) != 0);
  // An all-zero EDID on an RS690: the floating bus; the line is then ignored.
  rig.buses.bus[0].edid.assign(128, 0);
  (void)detection.detect(0, true);
  CHECK(detection.ddc_ignored(0));
  // A connector the wrapper refuses: the table is full after 16.
  AmdR300Detection full(rig.allocator, rig.chip, true, ConstByteView(), hw);
  uint32_t added = 0;
  for (uint32_t i = 0; i < 20; ++i) added += full.add(c.detect) ? 1 : 0;
  CHECK(added == AmdR300Detection::kMaxConnectors);
  // Out of range for the hardware steps.
  CHECK(hw.load_detect(7, 0) == DetectStatus::Unknown);
  hw.report_status(7, DetectStatus::Connected, true);   // ignored
}

}  // namespace

int main() {
  test_combios();
  test_atom_paths();
  test_atom_devices();
  test_helpers();
  test_detection_legacy();
  test_detection_avivo();
  if (g_failed != 0) {
    printf("AmdR300ConnectorsTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdR300ConnectorsTest: all passed\n");
  return 0;
}
