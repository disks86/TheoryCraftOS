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

// Host test of AmdAtomBoardConnectors (docs/Hardware/AMD/AtomBios.md 12.2.1 SupportedDevicesInfo, 12.15 board quirks and GPIO_I2C_Info
// fix-ups): the three layouts and their entry counts, steps 1-9 of radeon's walk (CV skipped, unknown types, TV pseudo lines, HPD from the
// interrupt bitmaps or by device, CRT typed VGA, the encoder table for every chip class, LCD line sharing, DFP + CRT merged into DVI-I, the
// XTMDS dual-link rule), every connector quirk row, the quirks on object-table paths, and every bit flip and truncation of the table.
#include <stdio.h>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomBoardConnectors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"

using namespace hardware::amd_atom;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t enc(uint32_t id) { return static_cast<uint16_t>(0x2100 | id); }
constexpr uint16_t con(uint32_t id) { return static_cast<uint16_t>(0x3100 | id); }

// GPIO_I2C_Info with one entry per (clock mask register, line id); every entry valid unless its mask register is 0.
std::vector<uint8_t> gpio_body(const std::vector<std::pair<uint16_t, uint8_t>>& lines) {
  std::vector<uint8_t> b(lines.size() * 27, 0);
  for (size_t i = 0; i < lines.size(); ++i) {
    uint8_t* e = b.data() + i * 27;
    for (uint32_t r = 0; r < 8; ++r) {
      const uint16_t reg = static_cast<uint16_t>(r == 0 ? lines[i].first : 0x1F90 + r);
      e[r * 2] = lo(reg);
      e[r * 2 + 1] = hi(reg);
    }
    e[0x10] = lines[i].second;
    for (uint32_t s = 0; s < 8; ++s) e[0x11 + s] = static_cast<uint8_t>(s);
  }
  return b;
}

// A SupportedDevicesInfo body: usDeviceSupport, `entries` connector entries (info byte, line id), then `bitmaps` interrupt bytes.
struct Sdi {
  uint16_t support = 0;
  std::vector<std::pair<uint8_t, uint8_t>> conn;
  std::vector<uint8_t> bitmaps;
  explicit Sdi(uint32_t entries, uint32_t bitmap_count = 0) : conn(entries, {0, 0}), bitmaps(bitmap_count, 0xFF) {}
  void set(uint32_t index, uint8_t type, uint8_t dac, uint8_t line, uint8_t bitmap = 0xFF) {
    support = static_cast<uint16_t>(support | (1u << index));
    conn.at(index) = {static_cast<uint8_t>((type << 4) | dac), line};
    if (index < bitmaps.size()) bitmaps[index] = bitmap;
  }
  std::vector<uint8_t> body() const {
    std::vector<uint8_t> b = {lo(support), hi(support)};
    for (const auto& c : conn) b.insert(b.end(), {c.first, c.second});
    b.insert(b.end(), bitmaps.begin(), bitmaps.end());
    return b;
  }
};

struct Rig {
  ImageBuilder builder;
  std::vector<uint8_t> bytes;
  AmdAtomImage image;
  bool open() {
    bytes = builder.build();
    return image.open(ConstByteView(bytes.data(), bytes.size())) == AtomError::None;
  }
};

const AtomBoardConnector* find(const AtomBoardConnectors& c, uint16_t device) {
  for (uint32_t i = 0; i < c.count; ++i)
    if (c.connectors[i].devices & device) return &c.connectors[i];
  return nullptr;
}

// ---------------------------------------------------------------------------------------------------------------------------------------

void test_nibbles_and_encoders() {
  const AtomConnectorType expect[16] = {
      AtomConnectorType::Unknown, AtomConnectorType::Vga,     AtomConnectorType::DviI,    AtomConnectorType::DviD,
      AtomConnectorType::DviA,    AtomConnectorType::Svideo,  AtomConnectorType::Composite, AtomConnectorType::Lvds,
      AtomConnectorType::Unknown, AtomConnectorType::Unknown, AtomConnectorType::HdmiA,   AtomConnectorType::HdmiB,
      AtomConnectorType::Unknown, AtomConnectorType::Unknown, AtomConnectorType::Din9,    AtomConnectorType::DisplayPort};
  for (uint8_t n = 0; n < 16; ++n) CHECK(supported_devices_connector_type(n) == expect[n]);

  using namespace legacy;
  AtomLegacyChip pre, avivo, rs300, rs600;
  avivo.avivo = true;
  rs300.rs300_class = true;
  rs600.avivo = true;
  rs600.rs600_class = true;
  for (uint8_t dev : {0, 4, 2, 6, 8}) {
    CHECK(legacy_device_encoder(dev, 1, pre) == enc(ENCODER_OBJECT_ID_INTERNAL_DAC1));
    CHECK(legacy_device_encoder(dev, 1, avivo) == enc(ENCODER_OBJECT_ID_INTERNAL_KLDSCP_DAC1));
    CHECK(legacy_device_encoder(dev, 1, rs300) == enc(ENCODER_OBJECT_ID_INTERNAL_DAC2));
    CHECK(legacy_device_encoder(dev, 2, pre) == enc(ENCODER_OBJECT_ID_INTERNAL_DAC2));
    CHECK(legacy_device_encoder(dev, 2, avivo) == enc(ENCODER_OBJECT_ID_INTERNAL_KLDSCP_DAC2));
    CHECK(legacy_device_encoder(dev, 3, pre) == enc(ENCODER_OBJECT_ID_INTERNAL_DVO1));
    CHECK(legacy_device_encoder(dev, 3, avivo) == enc(ENCODER_OBJECT_ID_INTERNAL_KLDSCP_DVO1));
    CHECK(legacy_device_encoder(dev, 0, avivo) == 0 && legacy_device_encoder(dev, 4, avivo) == 0);
  }
  CHECK(legacy_device_encoder(1, 0, pre) == enc(ENCODER_OBJECT_ID_INTERNAL_LVDS));
  CHECK(legacy_device_encoder(1, 0, avivo) == enc(ENCODER_OBJECT_ID_INTERNAL_LVTM1));
  CHECK(legacy_device_encoder(3, 0, pre) == enc(ENCODER_OBJECT_ID_INTERNAL_TMDS1));
  CHECK(legacy_device_encoder(3, 0, avivo) == enc(ENCODER_OBJECT_ID_INTERNAL_KLDSCP_TMDS1));
  CHECK(legacy_device_encoder(3, 0, rs300) == enc(ENCODER_OBJECT_ID_INTERNAL_DVO1));
  for (uint8_t dev : {5, 7}) {
    CHECK(legacy_device_encoder(dev, 0, pre) == enc(ENCODER_OBJECT_ID_INTERNAL_DVO1));
    CHECK(legacy_device_encoder(dev, 0, avivo) == enc(ENCODER_OBJECT_ID_INTERNAL_KLDSCP_DVO1));
    CHECK(legacy_device_encoder(dev, 0, rs600) == enc(ENCODER_OBJECT_ID_INTERNAL_DDI));
  }
  CHECK(legacy_device_encoder(9, 0, pre) == enc(ENCODER_OBJECT_ID_INTERNAL_LVTM1) && legacy_device_encoder(9, 0, avivo) == enc(ENCODER_OBJECT_ID_INTERNAL_LVTM1));
  for (uint8_t dev : {10, 11, 12, 15}) CHECK(legacy_device_encoder(dev, 1, avivo) == 0);
}

void test_frev1_walk() {
  Rig rig;
  Sdi s(10);
  s.set(0, 2, 1, 0x90);     // CRT1, typed DVI-I: step 5 makes it VGA; DAC A
  s.set(3, 3, 0, 0x90);     // DFP1 DVI-D on the same line: merged into a DVI-I
  s.set(1, 7, 0, 0x91);     // LCD1 sharing its line with CRT2: the LCD gets line 53 and no DDC
  s.set(4, 1, 2, 0x91);     // CRT2 VGA on DAC B
  s.set(2, 5, 2, 0x00);     // TV1 S-video: line 50, no DDC
  s.set(9, 10, 0, 0x92);    // DFP3 HDMI-A
  s.set(5, 0, 0, 0x93);     // LCD2 with connector type 0: skipped
  s.support |= 0x0100;      // CV: beyond a 10-entry table anyway
  rig.builder.data(data::kSupportedDevicesInfo, s.body(), 1, 1);
  rig.builder.data(data::kGPIO_I2C_Info, gpio_body({{0x1F90, 0x90}, {0x1F94, 0x91}, {0x1F98, 0x92}}));
  CHECK(rig.open());
  AtomLegacyChip chip;
  chip.avivo = true;
  AtomBoardConnectors c;
  CHECK(read_supported_devices(rig.image, chip, &c) == AtomError::None);
  CHECK(c.frev == 1 && c.entries == 10 && c.count == 5 && c.dropped_by_quirk == 0 && !c.xtmds_present);
  using namespace legacy;
  const AtomBoardConnector& dvi = c.connectors[0];
  CHECK(dvi.devices == (ATOM_DEVICE_CRT1_SUPPORT | ATOM_DEVICE_DFP1_SUPPORT) && dvi.type == AtomConnectorType::DviI && dvi.line_mux == 0x90);
  CHECK(dvi.has_ddc && dvi.ddc_line == 0x90 && dvi.hpd_pin == 1 && dvi.connector_object == con(CONNECTOR_OBJECT_ID_SINGLE_LINK_DVI_I));
  CHECK(dvi.encoder_count == 2 && dvi.encoders[0] == enc(ENCODER_OBJECT_ID_INTERNAL_KLDSCP_DAC1) &&
        dvi.encoders[1] == enc(ENCODER_OBJECT_ID_INTERNAL_KLDSCP_TMDS1));
  const AtomBoardConnector& lcd = c.connectors[1];
  CHECK(lcd.devices == ATOM_DEVICE_LCD1_SUPPORT && lcd.type == AtomConnectorType::Lvds && lcd.line_mux == kLineLcdShared && !lcd.has_ddc);
  CHECK(lcd.connector_object == con(CONNECTOR_OBJECT_ID_LVDS) && lcd.encoder_count == 1 && lcd.encoders[0] == enc(ENCODER_OBJECT_ID_INTERNAL_LVTM1));
  const AtomBoardConnector& tv = c.connectors[2];
  CHECK(tv.devices == ATOM_DEVICE_TV1_SUPPORT && tv.type == AtomConnectorType::Svideo && tv.line_mux == kLineTv1 && !tv.has_ddc && tv.hpd_pin == 0);
  CHECK(tv.connector_object == con(CONNECTOR_OBJECT_ID_SVIDEO) && tv.encoders[0] == enc(ENCODER_OBJECT_ID_INTERNAL_KLDSCP_DAC2));
  const AtomBoardConnector& crt2 = c.connectors[3];
  CHECK(crt2.devices == ATOM_DEVICE_CRT2_SUPPORT && crt2.type == AtomConnectorType::Vga && crt2.line_mux == 0x91 && crt2.has_ddc);
  CHECK(crt2.connector_object == con(CONNECTOR_OBJECT_ID_VGA));
  const AtomBoardConnector& hdmi = c.connectors[4];
  CHECK(hdmi.devices == ATOM_DEVICE_DFP3_SUPPORT && hdmi.type == AtomConnectorType::HdmiA && hdmi.has_ddc && hdmi.hpd_pin == 0);
  CHECK(hdmi.connector_object == con(CONNECTOR_OBJECT_ID_HDMI_TYPE_A) && hdmi.encoders[0] == enc(ENCODER_OBJECT_ID_INTERNAL_LVTM1));
}

void test_frev2_bitmaps_and_xtmds() {
  using namespace legacy;
  for (bool igp : {false, true}) {
    Rig rig;
    Sdi s(16, 16);
    s.set(3, 3, 0, 0x90, 0x04);     // DFP1 DVI-D: HPD1 from the bitmap
    s.set(7, 3, 0, 0x14, 0x0A);     // DFP2 DVI-D on line 0x14 (the DCE3 fix-up's id): HPD2
    s.set(0, 1, 1, 0x91, 0xFF);     // CRT1: no HPD
    s.set(6, 10, 1, 0x92, 0x04);    // bit 6 typed HDMI-A: handled as TV2 (pseudo line 51, a DAC encoder), and counted
    s.set(10, 15, 0, 0x93, 0x07);   // DFP4 DisplayPort: no encoder; bitmap 7 is no pin
    s.set(12, 0, 0, 0x94);          // reserved index with type 0: skipped
    rig.builder.data(data::kSupportedDevicesInfo, s.body(), 2, 2);
    std::vector<uint8_t> gpio = gpio_body({{0x1F90, 0x90}, {0x1F94, 0x91}, {0x1F98, 0x92}, {0x1F9C, 0x93}, {0x1FDA, 0x94}});
    rig.builder.data(data::kGPIO_I2C_Info, gpio);
    std::vector<uint8_t> xtmds(8, 0);
    xtmds[4] = 1;   // ucSupportedLink: dual link
    rig.builder.data(data::kXTMDS_Info, xtmds);
    CHECK(rig.open());
    AtomLegacyChip chip;
    chip.avivo = true;
    chip.igp = igp;
    chip.i2c_fixup = AtomI2cFixup::Dce3;
    AtomBoardConnectors c;
    CHECK(read_supported_devices(rig.image, chip, &c) == AtomError::None);
    CHECK(c.frev == 2 && c.crev == 2 && c.entries == 16 && c.count == 5 && c.digital_tv2 == 1 && c.xtmds_present && c.xtmds_dual_link);
    const AtomBoardConnector* dfp1 = find(c, ATOM_DEVICE_DFP1_SUPPORT);
    const AtomBoardConnector* dfp2 = find(c, ATOM_DEVICE_DFP2_SUPPORT);
    const AtomBoardConnector* crt1 = find(c, ATOM_DEVICE_CRT1_SUPPORT);
    const AtomBoardConnector* tv2 = find(c, ATOM_DEVICE_TV2_SUPPORT);
    const AtomBoardConnector* dfp4 = find(c, ATOM_DEVICE_DFP4_SUPPORT);
    CHECK(dfp1 && dfp2 && crt1 && tv2 && dfp4);
    if (!dfp1 || !dfp2 || !crt1 || !tv2 || !dfp4) return;
    CHECK(dfp1->hpd_pin == 1 && dfp2->hpd_pin == 2 && crt1->hpd_pin == 0 && dfp4->hpd_pin == 0 && tv2->hpd_pin == 1);
    // The DCE3 fix-up turned entry 4's id 0x94 into 0x14: DFP2's line exists, the reserved index's 0x94 would not.
    CHECK(dfp2->has_ddc && dfp2->ddc_line == 0x14);
    // XTMDS dual link for DFP2 on a discrete board only; DFP1 keeps the table's single-link id.
    CHECK(dfp2->connector_object == con(igp ? CONNECTOR_OBJECT_ID_SINGLE_LINK_DVI_D : CONNECTOR_OBJECT_ID_DUAL_LINK_DVI_D));
    CHECK(dfp1->connector_object == con(CONNECTOR_OBJECT_ID_SINGLE_LINK_DVI_D));
    CHECK(tv2->line_mux == kLineTv2 && !tv2->has_ddc && tv2->encoders[0] == enc(ENCODER_OBJECT_ID_INTERNAL_KLDSCP_DAC1));
    CHECK(dfp4->type == AtomConnectorType::DisplayPort && dfp4->encoder_count == 0 && dfp4->connector_object == con(CONNECTOR_OBJECT_ID_DISPLAYPORT));
  }
  // Without the fix-up, line 0x14 does not exist.
  Rig rig;
  Sdi s(16, 16);
  s.set(7, 3, 0, 0x14, 0x0A);
  rig.builder.data(data::kSupportedDevicesInfo, s.body(), 2, 2);
  rig.builder.data(data::kGPIO_I2C_Info, gpio_body({{0x1F90, 0x90}, {0x1F94, 0x91}, {0x1F98, 0x92}, {0x1F9C, 0x93}, {0x1FDA, 0x94}}));
  CHECK(rig.open());
  AtomBoardConnectors c;
  CHECK(read_supported_devices(rig.image, AtomLegacyChip(), &c) == AtomError::None && c.count == 1 && !c.connectors[0].has_ddc);
  CHECK(c.connectors[0].line_mux == 0x14 && c.connectors[0].hpd_pin == 2 && c.connectors[0].connector_object == con(legacy::CONNECTOR_OBJECT_ID_SINGLE_LINK_DVI_D));
}

void test_frev2_crev1_and_sizes() {
  using namespace legacy;
  {
    // The 36-byte _2 layout (crev 1): 10 entries, interrupt bytes ignored: DFP1 HPD1 and DFP2 HPD2 by device.
    Rig rig;
    Sdi s(10, 10);
    s.set(3, 3, 0, 0x90, 0x0A);
    s.set(7, 3, 0, 0x91, 0x04);
    rig.builder.data(data::kSupportedDevicesInfo, s.body(), 2, 1);
    CHECK(rig.open());
    AtomBoardConnectors c;
    CHECK(read_supported_devices(rig.image, AtomLegacyChip(), &c) == AtomError::None);
    CHECK(c.entries == 10 && c.count == 2 && c.connectors[0].hpd_pin == 1 && c.connectors[1].hpd_pin == 2);
    CHECK(!c.connectors[0].has_ddc);   // no GPIO_I2C_Info: no line is valid
  }
  {
    // A short frev 2 table: (18 - 6) / 3 = 4 entries; device 7's bit is beyond them.
    Rig rig;
    Sdi s(4, 4);
    s.set(3, 3, 0, 0x90, 0x04);
    s.support |= ATOM_DEVICE_DFP2_SUPPORT;
    rig.builder.data(data::kSupportedDevicesInfo, s.body(), 2, 2);
    CHECK(rig.open());
    AtomBoardConnectors c;
    CHECK(read_supported_devices(rig.image, AtomLegacyChip(), &c) == AtomError::None && c.entries == 4 && c.count == 1);
    CHECK(c.connectors[0].hpd_pin == 1);   // the bitmap right after the four entries
  }
  {
    // A 16-entry frev 1 table: radeon's limit of 10 entries.
    Rig rig;
    Sdi s(16);
    s.set(11, 3, 0, 0x90);
    rig.builder.data(data::kSupportedDevicesInfo, s.body(), 1, 1);
    CHECK(rig.open());
    AtomBoardConnectors c;
    CHECK(read_supported_devices(rig.image, AtomLegacyChip(), &c) == AtomError::None && c.entries == 10 && c.count == 0);
  }
  {
    Rig rig;
    rig.builder.data(data::kSupportedDevicesInfo, {1}, 1, 1);   // shorter than usDeviceSupport
    rig.builder.data(data::kGPIO_I2C_Info, gpio_body({{0x1F90, 0x90}}));
    CHECK(rig.open());
    AtomBoardConnectors c;
    CHECK(read_supported_devices(rig.image, AtomLegacyChip(), &c) == AtomError::TableMalformed && c.count == 0);
  }
  {
    Rig rig;
    rig.builder.data(data::kSupportedDevicesInfo, Sdi(10).body(), 3, 1);
    CHECK(rig.open());
    AtomBoardConnectors c;
    CHECK(read_supported_devices(rig.image, AtomLegacyChip(), &c) == AtomError::BadRevision);
  }
  {
    Rig rig;
    rig.builder.data(data::kGPIO_I2C_Info, gpio_body({{0x1F90, 0x90}}));
    CHECK(rig.open());
    AtomBoardConnectors c;
    CHECK(read_supported_devices(rig.image, AtomLegacyChip(), &c) == AtomError::TableMissing);
  }
}

void test_quirk_rows() {
  using namespace legacy;
  auto run = [](AtomBoardId b, uint16_t devices, AtomConnectorType type, AtomQuirkTarget* t, uint16_t line = 0x90, bool ddc = true) {
    *t = AtomQuirkTarget();
    t->devices = devices;
    t->type = type;
    t->line_mux = line;
    t->has_ddc = ddc;
    t->ddc_line = static_cast<uint8_t>(line);
    return apply_connector_quirks(b, t);
  };
  AtomQuirkTarget t;
  // HDMI-A on DFP3 -> DVI-D (two boards); not on another device or board.
  CHECK(run({0x791E, 0x1043, 0x826D}, ATOM_DEVICE_DFP3_SUPPORT, AtomConnectorType::HdmiA, &t) && t.type == AtomConnectorType::DviD);
  CHECK(run({0x7941, 0x1849, 0x7941}, ATOM_DEVICE_DFP3_SUPPORT, AtomConnectorType::HdmiA, &t) && t.type == AtomConnectorType::DviD);
  CHECK(run({0x7941, 0x1849, 0x7941}, ATOM_DEVICE_DFP1_SUPPORT, AtomConnectorType::HdmiA, &t) && t.type == AtomConnectorType::HdmiA);
  CHECK(run({0x791E, 0x1043, 0x826E}, ATOM_DEVICE_DFP3_SUPPORT, AtomConnectorType::HdmiA, &t) && t.type == AtomConnectorType::HdmiA);
  // 0x796E 1462:7302: DFP2 and DFP3 dropped.
  CHECK(!run({0x796E, 0x1462, 0x7302}, ATOM_DEVICE_DFP2_SUPPORT, AtomConnectorType::DviD, &t));
  CHECK(!run({0x796E, 0x1462, 0x7302}, ATOM_DEVICE_DFP3_SUPPORT, AtomConnectorType::HdmiA, &t));
  CHECK(run({0x796E, 0x1462, 0x7302}, ATOM_DEVICE_DFP1_SUPPORT, AtomConnectorType::DviD, &t));
  // 0x7941 147B:2412: DVI-I dropped.
  CHECK(!run({0x7941, 0x147B, 0x2412}, ATOM_DEVICE_DFP1_SUPPORT, AtomConnectorType::DviI, &t));
  CHECK(run({0x7941, 0x147B, 0x2412}, ATOM_DEVICE_CRT1_SUPPORT, AtomConnectorType::Vga, &t));
  // 0x5653 1462:0291: LVDS without DDC on line 53.
  CHECK(run({0x5653, 0x1462, 0x0291}, ATOM_DEVICE_LCD1_SUPPORT, AtomConnectorType::Lvds, &t) && !t.has_ddc && t.line_mux == 53);
  // 0x7146 17AF:2058 and 0x7142 1458:2134: DFP1 dropped.
  CHECK(!run({0x7146, 0x17AF, 0x2058}, ATOM_DEVICE_DFP1_SUPPORT, AtomConnectorType::DviI, &t));
  CHECK(!run({0x7142, 0x1458, 0x2134}, ATOM_DEVICE_DFP1_SUPPORT, AtomConnectorType::DviD, &t));
  // Apple 0x71C5: CRT1 and DFP2 dropped, CRT2 on line 0x90.
  CHECK(!run({0x71C5, 0x106B, 0x0080}, ATOM_DEVICE_CRT1_SUPPORT, AtomConnectorType::Vga, &t));
  CHECK(!run({0x71C5, 0x106B, 0x0080}, ATOM_DEVICE_DFP2_SUPPORT, AtomConnectorType::DviD, &t));
  CHECK(run({0x71C5, 0x106B, 0x0080}, ATOM_DEVICE_CRT2_SUPPORT, AtomConnectorType::Vga, &t, 0x95) && t.line_mux == 0x90);
  // Any board: TV1 typed DVI-I -> 9-pin DIN with the 7-pin DIN connector id.
  CHECK(run({}, ATOM_DEVICE_TV1_SUPPORT, AtomConnectorType::DviI, &t) && t.type == AtomConnectorType::Din9 && t.line_mux == 0x310F);
  CHECK(run({}, ATOM_DEVICE_TV1_SUPPORT, AtomConnectorType::Svideo, &t) && t.type == AtomConnectorType::Svideo && t.line_mux == 0x90);
  // ASUS HDMI-A -> DVI-I (three boards).
  CHECK(run({0x9598, 0x1043, 0x01DA}, ATOM_DEVICE_DFP1_SUPPORT, AtomConnectorType::HdmiA, &t) && t.type == AtomConnectorType::DviI);
  CHECK(run({0x9598, 0x1043, 0x01E4}, ATOM_DEVICE_DFP1_SUPPORT, AtomConnectorType::HdmiA, &t) && t.type == AtomConnectorType::DviI);
  CHECK(run({0x95C5, 0x1043, 0x01E2}, ATOM_DEVICE_DFP2_SUPPORT, AtomConnectorType::HdmiA, &t) && t.type == AtomConnectorType::DviI);
  // Any board: HDMI-A with a CRT -> VGA on line 0.
  CHECK(run({}, ATOM_DEVICE_CRT1_SUPPORT, AtomConnectorType::HdmiA, &t) && t.type == AtomConnectorType::Vga && t.line_mux == 0);
  CHECK(run({}, ATOM_DEVICE_DFP1_SUPPORT, AtomConnectorType::HdmiA, &t) && t.type == AtomConnectorType::HdmiA);
  // Acer docking-station DVI-I on DFP1 dropped (two devices).
  CHECK(!run({0x95C4, 0x1025, 0x013C}, ATOM_DEVICE_DFP1_SUPPORT, AtomConnectorType::DviI, &t));
  CHECK(!run({0x9591, 0x1025, 0x013C}, ATOM_DEVICE_DFP1_SUPPORT, AtomConnectorType::DviI, &t));
  CHECK(run({0x9591, 0x1025, 0x013C}, ATOM_DEVICE_DFP2_SUPPORT, AtomConnectorType::DviI, &t));
  // 0x9498 1682:2452: no DDC and not TV/CV -> line 0x93.
  CHECK(run({0x9498, 0x1682, 0x2452}, ATOM_DEVICE_CRT1_SUPPORT, AtomConnectorType::Vga, &t, 0x90, false) && t.has_ddc && t.ddc_line == 0x93);
  CHECK(run({0x9498, 0x1682, 0x2452}, ATOM_DEVICE_TV1_SUPPORT, AtomConnectorType::Svideo, &t, 50, false) && !t.has_ddc);
  CHECK(run({0x9498, 0x1682, 0x2452}, ATOM_DEVICE_CRT1_SUPPORT, AtomConnectorType::Vga, &t, 0x91, true) && t.ddc_line == 0x91);
  // Fujitsu 0x9802/0x9805/0x9806 1734:11BD: VGA -> DVI-I on 0x3103, DVI-D -> DVI-I.
  for (uint16_t dev : {0x9802, 0x9805, 0x9806}) {
    CHECK(run({dev, 0x1734, 0x11BD}, ATOM_DEVICE_CRT1_SUPPORT, AtomConnectorType::Vga, &t) && t.type == AtomConnectorType::DviI && t.line_mux == 0x3103);
    CHECK(run({dev, 0x1734, 0x11BD}, ATOM_DEVICE_DFP1_SUPPORT, AtomConnectorType::DviD, &t) && t.type == AtomConnectorType::DviI && t.line_mux == 0x90);
  }
}

void test_quirks_in_walks() {
  using namespace legacy;
  {
    // Apple 0x71C5 through SupportedDevicesInfo: CRT1 and DFP2 dropped, CRT2 moved to line 0x90 where it then merges with DFP1.
    Rig rig;
    Sdi s(16, 16);
    s.set(0, 1, 1, 0x91);
    s.set(7, 3, 0, 0x92);
    s.set(4, 1, 2, 0x93);
    s.set(3, 3, 0, 0x90, 0x04);
    rig.builder.data(data::kSupportedDevicesInfo, s.body(), 2, 2);
    rig.builder.data(data::kGPIO_I2C_Info, gpio_body({{0x1F90, 0x90}, {0x1F94, 0x91}, {0x1F98, 0x92}, {0x1F9C, 0x93}}));
    CHECK(rig.open());
    AtomLegacyChip chip;
    chip.board = {0x71C5, 0x106B, 0x0080};
    chip.avivo = true;
    AtomBoardConnectors c;
    CHECK(read_supported_devices(rig.image, chip, &c) == AtomError::None);
    CHECK(c.dropped_by_quirk == 2 && c.count == 1);
    CHECK(c.connectors[0].devices == (ATOM_DEVICE_DFP1_SUPPORT | ATOM_DEVICE_CRT2_SUPPORT) && c.connectors[0].type == AtomConnectorType::DviI);
    CHECK(c.connectors[0].line_mux == 0x90 && c.connectors[0].hpd_pin == 1);
  }
  {
    // 0x9498: a device whose line is missing from GPIO_I2C_Info gets line 0x93 (which exists).
    Rig rig;
    Sdi s(10);
    s.set(0, 1, 1, 0x97);
    rig.builder.data(data::kSupportedDevicesInfo, s.body(), 1, 1);
    rig.builder.data(data::kGPIO_I2C_Info, gpio_body({{0x1F90, 0x93}}));
    CHECK(rig.open());
    AtomLegacyChip chip;
    chip.board = {0x9498, 0x1682, 0x2452};
    AtomBoardConnectors c;
    CHECK(read_supported_devices(rig.image, chip, &c) == AtomError::None && c.count == 1);
    CHECK(c.connectors[0].has_ddc && c.connectors[0].ddc_line == 0x93 && c.connectors[0].line_mux == 0x97);
  }
  {
    // Object-table paths: one dropped, one retyped with the connector object id written through the line_mux slot.
    AtomDisplayPaths paths;
    paths.count = 3;
    paths.paths[0].device_tag = ATOM_DEVICE_DFP1_SUPPORT;
    paths.paths[0].connector_type = AtomConnectorType::DviI;
    paths.paths[0].connector_object = 0x3102;
    paths.paths[1].device_tag = ATOM_DEVICE_CRT1_SUPPORT;
    paths.paths[1].connector_type = AtomConnectorType::Vga;
    paths.paths[1].connector_object = 0x3105;
    paths.paths[1].has_ddc = true;
    paths.paths[1].ddc_line = 0x90;
    paths.paths[2].device_tag = ATOM_DEVICE_DFP2_SUPPORT;
    paths.paths[2].connector_type = AtomConnectorType::DviD;
    paths.paths[2].connector_object = 0x3104;
    apply_connector_quirks(AtomBoardId{0x9805, 0x1734, 0x11BD}, &paths);
    CHECK(paths.count == 3 && paths.paths[1].connector_type == AtomConnectorType::DviI && paths.paths[1].connector_object == 0x3103);
    CHECK(paths.paths[2].connector_type == AtomConnectorType::DviI && paths.paths[2].connector_object == 0x3104 && paths.paths[1].has_ddc);
    apply_connector_quirks(AtomBoardId{0x95C4, 0x1025, 0x013C}, &paths);
    // Only the DVI-I on DFP1 is the docking-station port.
    CHECK(paths.count == 2 && paths.skipped == 1 && paths.paths[0].device_tag == ATOM_DEVICE_CRT1_SUPPORT &&
          paths.paths[1].device_tag == ATOM_DEVICE_DFP2_SUPPORT);
  }
}

void test_gpio_fixups() {
  // Eight entries: 0-2 on the R4xx mask registers, 4 the DCE3 line, 7 the DCE4 line.
  Rig rig;
  rig.builder.data(data::kGPIO_I2C_Info, gpio_body({{0x18, 0x90}, {0x19, 0x91}, {0x1A, 0x92}, {0x1B, 0x93}, {0x1FDA, 0x94}, {0x1F90, 0x95},
                                                    {0x1F94, 0x96}, {0x1936, 0x00}}));
  CHECK(rig.open());
  AtomI2cLine l;
  bool valid = false;
  for (uint32_t i = 0; i < 3; ++i) {
    CHECK(i2c_line_at(rig.image, i, AtomI2cFixup::R4xx, &l, &valid) == AtomError::None && valid && l.clk_mask_shift == 0x19 && l.data_mask_shift == 0x18);
    CHECK(l.clk_en_shift == 1 && l.data_en_shift == 5);   // the other shifts untouched
    CHECK(i2c_line_at(rig.image, i, AtomI2cFixup::None, &l, &valid) == AtomError::None && l.clk_mask_shift == 0 && l.data_mask_shift == 4);
  }
  CHECK(i2c_line_at(rig.image, 3, AtomI2cFixup::R4xx, &l, &valid) == AtomError::None && l.clk_mask_shift == 0);
  // DCE3: entry 4 id 0x94 -> 0x14, no longer hardware capable.
  CHECK(i2c_line_at(rig.image, 4, AtomI2cFixup::Dce3, &l, &valid) == AtomError::None && l.id == 0x14 && !l.hw_capable && l.line_mux == 4 &&
        l.engine_id == 1);
  CHECK(i2c_line_at(rig.image, 4, AtomI2cFixup::Dce4, &l, &valid) == AtomError::None && l.id == 0x94 && l.hw_capable);
  // DCE4: entry 7 id 0 -> 0x97 with the data shifts 8.
  CHECK(i2c_line_at(rig.image, 7, AtomI2cFixup::Dce4, &l, &valid) == AtomError::None && l.id == 0x97 && l.hw_capable && l.engine_id == 1 &&
        l.line_mux == 7);
  CHECK(l.data_mask_shift == 8 && l.data_en_shift == 8 && l.data_y_shift == 8 && l.data_a_shift == 8 && l.clk_mask_shift == 0);
  CHECK(i2c_line_at(rig.image, 7, AtomI2cFixup::Dce3, &l, &valid) == AtomError::None && l.id == 0);
  CHECK(find_i2c_line(rig.image, 0x97, AtomI2cFixup::Dce4, &l) == AtomError::None && l.clk_mask_reg == 0x1936);
  CHECK(find_i2c_line(rig.image, 0x97, AtomI2cFixup::None, &l) == AtomError::BadArgument);
}

void test_fuzz() {
  using namespace legacy;
  Sdi s(16, 16);
  s.set(0, 1, 1, 0x90);
  s.set(3, 3, 0, 0x90, 0x04);
  s.set(1, 7, 0, 0x91);
  s.set(7, 3, 0, 0x91, 0x0A);
  s.set(2, 2, 2, 0);
  Rig base;
  const uint32_t at = base.builder.data(data::kSupportedDevicesInfo, s.body(), 2, 2);
  base.builder.data(data::kGPIO_I2C_Info, gpio_body({{0x1F90, 0x90}, {0x1F94, 0x91}}));
  CHECK(base.open());
  const std::vector<uint8_t> good = base.bytes;
  const uint32_t table_bytes = 4 + static_cast<uint32_t>(s.body().size());
  uint32_t ok = 0;
  for (uint32_t byte = 0; byte < table_bytes; ++byte) {
    for (uint32_t b = 0; b < 8; ++b) {
      std::vector<uint8_t> image = good;
      image[at + byte] ^= static_cast<uint8_t>(1u << b);
      AmdAtomImage img;
      if (img.open(ConstByteView(image.data(), image.size())) != AtomError::None) continue;
      AtomBoardConnectors c;
      const AtomError e = read_supported_devices(img, AtomLegacyChip(), &c);
      CHECK(e == AtomError::None || e == AtomError::TableMalformed || e == AtomError::BadRevision || e == AtomError::TableMissing);
      CHECK(c.count <= kMaxBoardDevices);
      for (uint32_t i = 0; i < c.count; ++i) CHECK(c.connectors[i].encoder_count <= kMaxBoardDevices && c.connectors[i].hpd_pin <= 2);
      ok += e == AtomError::None;
    }
  }
  CHECK(ok > 0);
  for (size_t len = 0x49; len < good.size(); ++len) {
    AmdAtomImage img;
    if (img.open(ConstByteView(good.data(), len)) != AtomError::None) continue;
    AtomBoardConnectors c;
    const AtomError e = read_supported_devices(img, AtomLegacyChip(), &c);
    CHECK(e != AtomError::None || c.count <= kMaxBoardDevices);
  }
}

}  // namespace

int main() {
  test_nibbles_and_encoders();
  test_frev1_walk();
  test_frev2_bitmaps_and_xtmds();
  test_frev2_crev1_and_sizes();
  test_quirk_rows();
  test_quirks_in_walks();
  test_gpio_fixups();
  test_fuzz();
  if (g_failed) {
    printf("AmdAtomBoardConnectorsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdAtomBoardConnectorsTest: all passed\n");
  return 0;
}
