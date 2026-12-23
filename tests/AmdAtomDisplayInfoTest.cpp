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

// Host test of AmdAtomDisplayInfo (docs/Hardware/AMD/AtomBios.md 12.5 and the path records of 12.16): displayobjectinfo 1.4 and 1.5, the
// path searches (paths without an encoder do not count), every record type with too-short records ignored and the first of each type kept,
// revision-specific records, the 256-record limit, bracket layouts, connector speed and encoder caps decoding, the gpio_pin_lut I2C lookup,
// and every single-bit flip and truncation of the table.
#include <stdio.h>
#include <memory>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDisplayInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"

using namespace hardware::amd_atom;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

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

void path_v2(TableBytes& h, uint32_t at, uint16_t display, uint16_t disp_rec, uint16_t encoder, uint16_t ext, uint16_t enc_rec, uint16_t ext_rec,
             uint16_t tag, uint8_t priority) {
  h.u16(at, display);
  h.u16(at + 2, disp_rec);
  h.u16(at + 4, encoder);
  h.u16(at + 6, ext);
  h.u16(at + 8, enc_rec);
  h.u16(at + 10, ext_rec);
  h.u16(at + 12, tag);
  h.u8(at + 14, priority);
}

TableBytes table_v14() {
  TableBytes h(0xE0);
  h.u16(0x04, 0x0008 | 0x0080);
  h.u8(0x06, 3);
  path_v2(h, 0x08, 0x3113, 0x60, 0x2101, 0, 0xA0, 0, 0x0008, 1);
  path_v2(h, 0x18, 0x310C, 0xB0, 0x2102, 0x2122, 0, 0xC0, 0x0080, 2);
  path_v2(h, 0x28, 0x3114, 0, 0, 0, 0, 0, 0x0002, 3);   // no encoder: does not count
  // Display records of path 0.
  h.bytes(0x60, {1, 2});                                  // an I2C record too short for its structure: ignored
  h.bytes(0x62, {1, 4, 0x92, 0xA0});                      // I2C: line 0x92, slave 0xA0
  h.bytes(0x66, {2, 4, 3, 1});                            // HPD: pin 3, plugged state 1
  h.bytes(0x6A, {2, 4, 5, 0});                            // a second HPD record: the first one is kept
  h.bytes(0x6E, {0x17, 6, 0x02, 0, 0, 0});                // DISP_CONNECTOR_CAPS (1.4): internal display with backlight
  h.bytes(0x74, {3, 4, 0x10, 0});                         // CONNECTOR_CAP is a 1.5 record: ignored here
  h.bytes(0x78, {0x10, 10, 1, 2, 3, 4, 5, 6, 7, 8});      // HPD pin LUT
  h.bytes(0x82, {0x11, 10, 9, 10, 11, 12, 13, 14, 15, 16});   // AUX/DDC LUT
  h.bytes(0x8C, {0x16, 4, 0xF0, 0});                      // forced TMDS cap
  h.bytes(0x90, {0xFF, 2});
  // Encoder records of path 0.
  h.bytes(0xA0, {0x14, 6, 0x0B, 0x02, 0, 0});             // HBR2, HBR2 enabled, HBR3; FRL bit 0x200
  h.bytes(0xA6, {0xFF, 0});
  // Display records of path 1: a speed record is 1.5 only.
  h.bytes(0xB0, {4, 8, 0xA4, 0x1F, 0, 0, 0, 0});
  h.bytes(0xB8, {0, 0});                                  // size 0 ends the list
  // External encoder records of path 1: a bracket layout with room for 2 of its 3 slots.
  h.bytes(0xC0, {0x15, 14, 0x30, 0x10, 3, 0, 0x13, 0x31, 0x13, 1, 0x0C, 0x31, 0x0C, 2});
  h.bytes(0xCE, {0xFF, 2});
  return h;
}

TableBytes table_v15() {
  TableBytes h(0x280);
  h.u16(0x04, 0x0008);
  h.u8(0x06, 2);
  h.u16(0x08, 0x3113); h.u16(0x0A, 0x40); h.u16(0x0C, 0x2101); h.u16(0x14, 0x0008);
  h.u16(0x18, 0x3114); h.u16(0x1A, 0x60); h.u16(0x1C, 0x2102); h.u16(0x24, 0x0002);
  h.bytes(0x40, {3, 4, 0x11, 0});                         // CONNECTOR_CAP: internal display, DP++ type 2 only
  h.bytes(0x44, {4, 8, 0xA4, 0x1F, 0, 0, 0, 0});          // speed: 8100 Mbps
  h.bytes(0x4C, {0x17, 6, 0x02, 0, 0, 0});                // DISP_CONNECTOR_CAPS is 1.4 only: ignored
  h.bytes(0x52, {0x19, 8, 0x20, 0x08, 1, 5, 0, 0});       // bracket layout v2
  h.bytes(0x5A, {0xFF, 2});
  // 256 records with no end record.
  for (uint32_t i = 0; i < 260; ++i) h.bytes(0x60 + i * 2, {9, 2});
  return h;
}

std::vector<uint8_t> pin_lut_body() {
  std::vector<uint8_t> b;
  auto entry = [&](uint32_t reg, uint8_t shift, uint8_t mask_shift, uint8_t id) {
    b.insert(b.end(), {lo(reg), hi(reg), static_cast<uint8_t>(reg >> 16), static_cast<uint8_t>(reg >> 24), shift, mask_shift, id, 0});
  };
  entry(0x1F90, 0, 1, 0x90);
  entry(0x1F98, 8, 9, 0x92);
  entry(0x4E10, 16, 17, 0x13);
  return b;
}

struct Rig {
  ImageBuilder builder;
  std::vector<uint8_t> bytes;
  AmdAtomImage image;
  uint32_t table_at = 0;
  bool open() {
    bytes = builder.build();
    return image.open(ConstByteView(bytes.data(), bytes.size())) == AtomError::None;
  }
};

void test_v14() {
  Rig rig;
  rig.table_at = rig.builder.data(data::kdisplayobjectinfo, table_v14().body(), 1, 4);
  CHECK(rig.open());
  auto info = std::make_unique<AtomFwDisplayInfo>();
  CHECK(read_display_object_info(rig.image, info.get()) == AtomError::None);
  CHECK(info->crev == 4 && info->declared == 3 && info->count == 3 && info->connector_count() == 2);
  CHECK(info->device_supported(0x0008) && info->device_supported(0x0080) && !info->device_supported(0x0002));
  const AtomFwDisplayPath* dp = info->find_by_connector(0x3113);
  CHECK(dp && dp == info->find_by_encoder(0x2101));
  CHECK(!info->find_by_connector(0x3114) && !info->find_by_encoder(0));   // the path without an encoder does not count
  if (!dp) return;
  CHECK(dp->device_tag == 0x0008 && dp->priority == 1 && dp->ext_encoder_object == 0);
  CHECK(dp->has_i2c && dp->i2c_id == 0x92 && dp->i2c_slave_address == 0xA0);
  CHECK(dp->has_hpd && dp->hpd_pin_id == 3 && dp->hpd_plugged_state == 1);
  CHECK(dp->has_connector_caps && dp->connector_caps == kConnectorCapInternalDisplayBacklight);
  CHECK(dp->has_hpd_lut && dp->hpd_pin_map[0] == 1 && dp->hpd_pin_map[7] == 8);
  CHECK(dp->has_aux_ddc_lut && dp->aux_ddc_map[0] == 9 && dp->aux_ddc_map[7] == 16);
  CHECK(dp->has_forced_tmds && dp->max_tmds_clock_2_5mhz == 0xF0);
  CHECK(dp->has_encoder_caps && dp->encoder_caps.hbr2() && dp->encoder_caps.hbr2_enabled() && dp->encoder_caps.hbr3() &&
        !dp->encoder_caps.hdmi_6g() && dp->encoder_caps.frl_bits() == 0x200);
  CHECK(!dp->has_speed && !dp->bracket.present && !dp->record_limit_hit);
  const AtomFwDisplayPath* hdmi = info->find_by_encoder(0x2102);
  CHECK(hdmi && hdmi->display_object == 0x310C && hdmi->ext_encoder_object == 0x2122 && hdmi->priority == 2);
  if (!hdmi) return;
  CHECK(!hdmi->has_speed && !hdmi->has_i2c && !hdmi->has_encoder_caps);
  CHECK(hdmi->bracket.present && !hdmi->bracket.v2 && hdmi->bracket.length == 0x30 && hdmi->bracket.width == 0x10 && hdmi->bracket.connectors == 3);
  CHECK(hdmi->bracket.slot_count == 2 && hdmi->bracket.slots[0].connector_object == 0x3113 && hdmi->bracket.slots[0].connector_type == 0x13 &&
        hdmi->bracket.slots[0].position == 1 && hdmi->bracket.slots[1].connector_object == 0x310C && hdmi->bracket.slots[1].position == 2);
}

void test_v15() {
  Rig rig;
  rig.builder.data(data::kdisplayobjectinfo, table_v15().body(), 1, 5);
  CHECK(rig.open());
  auto info = std::make_unique<AtomFwDisplayInfo>();
  CHECK(read_display_object_info(rig.image, info.get()) == AtomError::None);
  CHECK(info->crev == 5 && info->count == 2 && info->connector_count() == 2);
  const AtomFwDisplayPath* dp = info->find_by_connector(0x3113);
  CHECK(dp != nullptr);
  if (!dp) return;
  CHECK(dp->ext_encoder_object == 0 && dp->encoder_records == 0 && dp->priority == 0);   // v3 paths have none
  CHECK(dp->has_connector_caps && dp->connector_caps == (kConnectorCapInternalDisplay | kConnectorCapDpPlusPlusType2Only));
  CHECK(dp->has_speed && dp->speed.max_mbps == 8100 && dp->speed.hbr2 && dp->speed.hdmi_6g && dp->speed.hbr3 && !dp->speed.uhbr10);
  CHECK(dp->bracket.present && dp->bracket.v2 && dp->bracket.length == 0x20 && dp->bracket.connectors == 1 && dp->bracket.mini_type == 5 &&
        dp->bracket.slot_count == 0);
  const AtomFwDisplayPath* lcd = info->find_by_connector(0x3114);
  CHECK(lcd && lcd->record_limit_hit && !lcd->has_hpd);
}

void test_speed_and_caps() {
  struct Case {
    uint32_t mbps;
    bool hbr2, hdmi6, hbr3, u10, u13, u20;
  };
  const Case cases[] = {{0, 0, 0, 0, 0, 0, 0},        {5399, 0, 0, 0, 0, 0, 0},      {5400, 1, 0, 0, 0, 0, 0},
                        {5940, 1, 1, 0, 0, 0, 0},     {8100, 1, 1, 1, 0, 0, 0},      {10000, 1, 1, 1, 1, 0, 0},
                        {13499, 1, 1, 1, 1, 0, 0},    {13500, 1, 1, 1, 1, 1, 0},     {20000, 1, 1, 1, 1, 1, 1}};
  for (const Case& c : cases) {
    const AtomConnectorSpeed s = decode_connector_speed(c.mbps);
    CHECK(s.max_mbps == c.mbps && s.hbr2 == c.hbr2 && s.hdmi_6g == c.hdmi6 && s.hbr3 == c.hbr3 && s.uhbr10 == c.u10 && s.uhbr13_5 == c.u13 &&
          s.uhbr20 == c.u20);
  }
  AtomEncoderCaps caps;
  caps.raw = 0x1FFF;
  CHECK(caps.hbr2() && caps.hbr2_enabled() && caps.hdmi_6g() && caps.hbr3() && caps.dp2() && caps.uhbr10() && caps.uhbr13_5() && caps.uhbr20() &&
        caps.usb_c() && caps.frl_bits() == 0x1E00);
}

void test_errors() {
  {
    Rig rig;
    rig.builder.data(data::kGPIO_I2C_Info, {0});
    CHECK(rig.open());
    auto info = std::make_unique<AtomFwDisplayInfo>();
    CHECK(read_display_object_info(rig.image, info.get()) == AtomError::TableMissing && info->count == 0);
  }
  for (std::pair<uint8_t, uint8_t> rev : {std::pair<uint8_t, uint8_t>{1, 3}, {1, 6}, {2, 4}, {1, 2}}) {
    Rig rig;
    rig.builder.data(data::kdisplayobjectinfo, table_v14().body(), rev.first, rev.second);
    CHECK(rig.open());
    auto info = std::make_unique<AtomFwDisplayInfo>();
    CHECK(read_display_object_info(rig.image, info.get()) == AtomError::BadRevision);
  }
  {
    // More paths than the reader holds.
    TableBytes h = table_v14();
    h.u8(0x06, kMaxFwDisplayPaths + 1);
    Rig rig;
    rig.builder.data(data::kdisplayobjectinfo, h.body(), 1, 4);
    CHECK(rig.open());
    auto info = std::make_unique<AtomFwDisplayInfo>();
    CHECK(read_display_object_info(rig.image, info.get()) == AtomError::TableMalformed && info->count == 0);
  }
  {
    // A record list beyond the end of the image.
    TableBytes h = table_v14();
    h.u16(0x08 + 2, 0xFFF0);
    Rig rig;
    rig.builder.data(data::kdisplayobjectinfo, h.body(), 1, 4);
    CHECK(rig.open());
    auto info = std::make_unique<AtomFwDisplayInfo>();
    CHECK(read_display_object_info(rig.image, info.get()) == AtomError::TableMalformed && info->count == 0);
  }
}

void test_pin_lut() {
  Rig rig;
  rig.builder.data(data::kgpio_pin_lut, pin_lut_body(), 2, 1);
  CHECK(rig.open());
  AtomFwGpioPin p;
  CHECK(fw_i2c_pin(rig.image, 0x92, &p) == AtomError::None && p.register_index == 0x1F98 && p.bit_shift == 8 && p.mask_bit_shift == 9 &&
        p.gpio_id == 0x92);
  CHECK(fw_i2c_pin(rig.image, 0x13, &p) == AtomError::None && p.register_index == 0x4E10);
  // 0x12 differs only in the hardware-capable bit from 0x92: no match is a bad table.
  CHECK(fw_i2c_pin(rig.image, 0x12, &p) == AtomError::TableMalformed && p.register_index == 0);
  CHECK(fw_i2c_pin(rig.image, 0xA2, &p) == AtomError::TableMalformed);
  Rig bad;
  bad.builder.data(data::kgpio_pin_lut, pin_lut_body(), 2, 2);
  CHECK(bad.open());
  CHECK(fw_i2c_pin(bad.image, 0x92, &p) == AtomError::BadRevision);
  Rig none;
  none.builder.data(data::kGPIO_I2C_Info, {0});
  CHECK(none.open());
  CHECK(fw_i2c_pin(none.image, 0x92, &p) == AtomError::TableMissing);
  // A partial last entry is not read.
  std::vector<uint8_t> body = pin_lut_body();
  body.resize(body.size() - 1);
  Rig cut;
  cut.builder.data(data::kgpio_pin_lut, body, 2, 1);
  CHECK(cut.open());
  CHECK(fw_i2c_pin(cut.image, 0x13, &p) == AtomError::TableMalformed && fw_i2c_pin(cut.image, 0x92, &p) == AtomError::None);
}

void test_fuzz() {
  for (uint8_t crev : {4, 5}) {
    Rig base;
    const TableBytes h = crev == 4 ? table_v14() : table_v15();
    const uint32_t at = base.builder.data(data::kdisplayobjectinfo, h.body(), 1, crev);
    CHECK(base.open());
    const std::vector<uint8_t> good = base.bytes;
    auto info = std::make_unique<AtomFwDisplayInfo>();
    uint32_t ok = 0;
    // Every bit of the header and path array, and of the first records.
    const uint32_t limit = crev == 4 ? static_cast<uint32_t>(h.t.size()) : 0x80;
    for (uint32_t byte = 0; byte < limit; ++byte) {
      for (uint32_t b = 0; b < 8; ++b) {
        std::vector<uint8_t> image = good;
        image[at + byte] ^= static_cast<uint8_t>(1u << b);
        AmdAtomImage img;
        if (img.open(ConstByteView(image.data(), image.size())) != AtomError::None) continue;
        const AtomError e = read_display_object_info(img, info.get());
        CHECK(e == AtomError::None || e == AtomError::TableMalformed || e == AtomError::BadRevision || e == AtomError::TableMissing);
        CHECK(info->count <= kMaxFwDisplayPaths && (e == AtomError::None || info->count == 0));
        for (uint32_t i = 0; i < info->count; ++i) CHECK(info->paths[i].bracket.slot_count <= kMaxBracketConnectors);
        ok += e == AtomError::None;
      }
    }
    CHECK(ok > 0);
    for (size_t len = 0x49; len < good.size(); len += 3) {
      AmdAtomImage img;
      if (img.open(ConstByteView(good.data(), len)) != AtomError::None) continue;
      const AtomError e = read_display_object_info(img, info.get());
      CHECK(e == AtomError::None || e == AtomError::TableMalformed || e == AtomError::TableMissing);
    }
  }
}

}  // namespace

int main() {
  test_v14();
  test_v15();
  test_speed_and_caps();
  test_errors();
  test_pin_lut();
  test_fuzz();
  if (g_failed) {
    printf("AmdAtomDisplayInfoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdAtomDisplayInfoTest: all passed\n");
  return 0;
}
