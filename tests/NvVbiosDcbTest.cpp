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

// NvVbiosDcb and NvVbiosDcbTables: the DCB header of every version, the output entries of DCB 1.5 to 4.1 with every word-1 field, the
// merge below DCB 2.1, the IED/DP keys, the board quirks, the connector table and the made-up connectors, the GPIO (with the DCB 2.2
// pointer, the fixed TV-DAC GPIO and the iMac G4 quirk), XPIO, CCB, external device, spread spectrum, HDTV and switched-outputs tables
// (docs/Hardware/Nvidia/VideoBios.md section 6 and section 16), with every truncation and every single-bit flip of the tables.
#include <stdio.h>
#include <vector>
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcbTables.hpp"

using namespace hardware::nv_vbios;
using nvvbiostest::VbiosBuilder;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr size_t kDcb = 0x400;
constexpr uint16_t kChip = 0xa3;

VbiosBuilder base_rom() {
  VbiosBuilder b(0x2000);
  b.image(0, 16, kImageTypePcAt, true);
  b.u16(0x36, kDcb);
  return b;
}

NvVbiosRom open_rom(const VbiosBuilder& b) {
  NvVbiosRom rom;
  CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok);
  return rom;
}

// A DCB 4.0 with every table.
VbiosBuilder dcb40_rom() {
  VbiosBuilder b = base_rom();
  b.bytes(kDcb, {0x40, 0x1b, 6, 8});
  b.u16(kDcb + 0x04, 0x500);
  b.u32(kDcb + 0x06, kDcbSignature);
  b.u16(kDcb + 0x0a, 0x600);
  b.u16(kDcb + 0x10, 0x680);
  b.u16(kDcb + 0x12, 0x700);
  b.u16(kDcb + 0x14, 0x780);
  b.u8(kDcb + 0x16, 0x51);
  b.u16(kDcb + 0x17, 0x7c0);
  b.u16(kDcb + 0x19, 0x7e0);
  const size_t e = kDcb + 0x1b;
  b.u32(e + 0x00, 0x01000300);   // CRT, I2C 0, heads 3, OR 1
  b.u32(e + 0x04, 0x00000028);
  b.u32(e + 0x08, 0x02111312);   // TMDS, I2C 1, heads 3, connector 1, bus 1, off-chip, OR 2
  b.u32(e + 0x0c, 0x00020d35);
  b.u32(e + 0x10, 0x04002f26);   // DP, I2C 2, heads 0xf, connector 2, OR 4
  b.u32(e + 0x14, 0x0f400010);
  b.u32(e + 0x18, 0x0000000f);   // unused: skipped
  b.u32(e + 0x1c, 0x00000000);
  b.u32(e + 0x20, 0x00000151);   // TV on chip with a bogus I2C index 5
  b.u32(e + 0x24, 0x00010083);
  b.u32(e + 0x28, 0x0000000e);   // end of list
  // CCB 4.0.
  b.bytes(0x500, {0x40, 5, 5, 4, 0x31});
  b.u32(0x505, 0x05000932);
  b.u32(0x509, 0x06000001);
  b.u32(0x50d, 0xff000000);
  b.u32(0x511, 0x00003e3f);
  b.u32(0x515, 0x04005100);
  // GPIO 4.1 with an XPIO master.
  b.bytes(0x600, {0x41, 6, 3, 5});
  b.u16(0x604, 0x640);
  b.u32(0x606, 0x83400785);
  b.u8(0x60a, 0x4f);
  b.u32(0x60b, 0x00000809);
  b.u8(0x60f, 0x40);
  b.u32(0x610, 0x0000ff00);
  b.bytes(0x640, {0x40, 4, 2, 2});
  b.u16(0x644, 0x660);
  b.u16(0x646, 0x0000);
  b.bytes(0x660, {0x40, 7, 2, 4, 5, 0x40, 0x11});
  b.u32(0x667, 0x00000102);
  b.u32(0x66b, 0x00000003);
  // Spread spectrum.
  b.bytes(0x680, {0x41, 5, 2, 2, 0});
  b.u16(0x685, 0x0a17);
  b.u16(0x687, 0x4421);
  // External devices.
  b.bytes(0x700, {0x40, 5, 3, 4, 1});
  b.u32(0x705, 0x4c | 0x80 << 8 | 0x10u << 16 | 2u << 21 | 3u << 24);
  b.u32(0x709, 0x02 | 0x98 << 8);
  b.u32(0x70d, 0xff);
  // Connectors.
  b.bytes(0x780, {0x40, 5, 3, 4, 7});
  b.u32(0x785, 0x00000000);
  b.u32(0x789, 0x30u | 1u << 8 | 1u << 13 | 1u << 14 | 1u << 17 | 0xfu << 20 | 1u << 27 | 5u << 28);
  b.u32(0x78d, 0x000000ff);
  // HDTV translation and switched outputs.
  b.bytes(0x7c0, {0x00, 4, 4, 1, 1, 2, 5, 7});
  b.bytes(0x7e0, {0x10, 4, 1, 5, 0x03, 0x4a, 0x3e, 0x07, 0x41});
  return b;
}

void test_dcb40() {
  VbiosBuilder b = dcb40_rom();
  NvVbiosRom rom = open_rom(b);
  NvVbiosDcb dcb;
  CHECK(dcb.open(rom, kChip, true, nullptr, NvVbiosPciIds{}) == NvVbiosTableStatus::Ok);
  const NvVbiosDcbHeader& h = dcb.header();
  CHECK(h.version == 0x40 && h.header_length == 0x1b && h.entry_count == 6 && h.entry_length == 8);
  CHECK(h.i2c_table == 0x500 && h.gpio_table == 0x600 && h.spread_spectrum_table == 0x680 && h.extdev_table == 0x700);
  CHECK(h.connector_table == 0x780 && h.hdtv_table == 0x7c0 && h.switched_outputs_table == 0x7e0);
  CHECK(h.has_flags && h.two_boot_displays() && h.vip_pin_set() == 1 && h.distributed_rendering_a() && !h.distributed_rendering_b());
  CHECK(dcb.output_count() == 4);

  const NvVbiosDcbOutput& crt = *dcb.output(0);
  CHECK(crt.type == kDcbOutputAnalog && crt.heads == 3 && crt.or_mask == 1 && crt.crt_max_khz == 400000 && crt.index == 0);

  const NvVbiosDcbOutput& tmds = *dcb.output(1);
  CHECK(tmds.type == kDcbOutputTmds && tmds.i2c_index == 1 && tmds.heads == 3 && tmds.connector == 1 && tmds.bus == 1);
  CHECK(tmds.location == 1 && tmds.or_mask == 2 && tmds.link == 3 && tmds.dual_link && tmds.extdev == 0x0d);
  CHECK(tmds.dfp && tmds.dfp_edid_source == 1 && tmds.dfp_power_control == 1 && tmds.dfp_hdmi_allowed && !tmds.pad_macros);
  CHECK(tmds.hasht() == 0x0d12 && tmds.hashm(0x40) == 0x3c2 && tmds.hashm(0x30) == 0x302);

  const NvVbiosDcbOutput& dp = *dcb.output(2);
  CHECK(dp.type == kDcbOutputDp && dp.dp_link_bw == 0x14 && dp.dp_lanes == 4 && dp.link == 1 && !dp.dual_link && dp.extdev == 0);
  CHECK(dp.hasht() == 0x0006 && dp.hashm(0x40) == 0xf44 && dcb_hashm_for_head(dp, 1) == 0x244 && dp.index == 2);

  const NvVbiosDcbOutput& tv = *dcb.output(3);
  CHECK(tv.type == kDcbOutputTv && tv.i2c_index == kDcbI2cNone && tv.index == 4);   // on-chip TV: I2C index ignored
  CHECK(tv.tv_component && tv.tv_sdtv_format == 3 && tv.tv_dac == 0x18 && tv.tv_encoder == 0 && tv.i2c_upper_default == false);
  CHECK(dcb.output(4) == nullptr);

  // DP rate and lane codes.
  NvVbiosDcbOutput o;
  CHECK(decode_dcb_output(0x40, 0x00000006, 0x07000000, 0, &o) && o.dp_link_bw == 0x06 && o.dp_lanes == 1);
  CHECK(decode_dcb_output(0x40, 0x00000006, 0x02200000, 0, &o) && o.dp_link_bw == 0x0a && o.dp_lanes == 2);
  CHECK(decode_dcb_output(0x40, 0x00000006, 0x03e00000, 0, &o) && o.dp_link_bw == 0x1e && o.dp_lanes == 2);
  CHECK(decode_dcb_output(0x41, 0x01000006, 0x04600030, 0, &o) && o.dp_link_bw == 0x1e && o.dp_lanes == 4 && o.pad_macros);
  // Word-0 flags, the I2C upper default, LVDS on 4.x.
  CHECK(decode_dcb_output(0x40, 0x10c00003, 0x00100007, 0, &o) && o.not_boot_display && o.bbdr && o.virtual_device);
  CHECK(o.i2c_upper_default && o.lvds_use_straps && o.lvds_edid_acpi && o.lvds_power_scripts);
  // TV on DCB 4.x, off chip: the I2C index stays; every field.
  CHECK(decode_dcb_output(0x40, 0x00100121, 0x07b4c235, 0, &o) && o.i2c_index == 2 && o.tv_hdtv_format == 0xf);
  CHECK(o.tv_connectors == 1 && o.tv_e && o.tv_encoder == 0xc2 && o.tv_dac == 0x43 && o.tv_sdtv_format == 5);

  // The connector table.
  NvVbiosConnectorTable ct;
  CHECK(parse_connector_table(rom, h, &ct) == NvVbiosTableStatus::Ok && ct.entry_count == 3 && ct.has_platform && ct.platform == 7);
  NvVbiosConnector c;
  CHECK(read_connector(rom, ct, 0, &c) == NvVbiosTableStatus::Ok && c.type == kConnectorVga && c.hotplug_function == 0);
  CHECK(read_connector(rom, ct, 1, &c) == NvVbiosTableStatus::Ok && c.type == kConnectorDviI && c.location == 1);
  CHECK(c.hotplug == 0x0a && c.hotplug_function == 0x08 && c.dp2dvi == 0x1 && c.aux_select == 0xf && c.psr_frame_lock && c.lcd_id == 5);
  CHECK(read_connector(rom, ct, 2, &c) == NvVbiosTableStatus::Absent && c.skip());
  CHECK(read_connector(rom, ct, 3, &c) == NvVbiosTableStatus::Absent);
  CHECK(hotplug_gpio_function(0x40) == 0x60 && hotplug_gpio_function(0x10) == 0x5e && hotplug_gpio_function(0x04) == 0x51);
  CHECK(hotplug_gpio_function(0x80) == 0);

  // GPIO 4.1.
  NvVbiosGpioTable gt;
  CHECK(parse_gpio_table(rom, h, &gt) == NvVbiosTableStatus::Ok && gt.version == 0x41 && gt.entry_count == 3 && gt.xpio_master == 0x640);
  NvVbiosGpioEntry g;
  CHECK(read_gpio_entry(rom, gt, 0, &g) == NvVbiosTableStatus::Ok);
  CHECK(g.line == 5 && g.function == 0x07 && g.default_state && g.unk0 == 0x40 && g.unk1 == 3 && g.param && !g.gsync && !g.lock_pin_io);
  CHECK(g.lock_pin == 0xf && g.log[0] == 0 && g.log[1] == 1);
  CHECK(read_gpio_entry(rom, gt, 2, &g) == NvVbiosTableStatus::Ok && g.unused());
  CHECK(read_gpio_entry(rom, gt, 3, &g) == NvVbiosTableStatus::Absent);
  NvVbiosPciIds ids;
  CHECK(find_gpio(rom, h, gt, ids, 0x08, 0xff, &g) == NvVbiosTableStatus::Ok && g.line == 9 && g.index == 1);
  CHECK(find_gpio(rom, h, gt, ids, 0x08, 9, &g) == NvVbiosTableStatus::Ok);
  CHECK(find_gpio(rom, h, gt, ids, 0x08, 8, &g) == NvVbiosTableStatus::Absent);
  CHECK(find_gpio(rom, h, gt, ids, kGpioUnused, 0xff, &g) == NvVbiosTableStatus::Absent);
  CHECK(find_gpio(rom, h, gt, ids, kGpioTvDac0, 0xff, &g) == NvVbiosTableStatus::Absent);   // DCB 4.0: no fixed TV-DAC GPIO
  // GPIO 4.1 bit fields.
  decode_gpio_entry(0x41, 0xa0000040u | 0x1fu << 24, 0x5a, &g);
  CHECK(g.lock_pin_io && g.gsync && g.param && g.unk1 == 0x1f && g.lock_pin == 0xa && g.log[0] == 1 && g.log[1] == 1);
  decode_gpio_entry(0x40, 0x7f00011f | 0x80000000u, 0, &g);
  CHECK(g.line == 0x1f && g.function == 0x01 && g.default_state && g.unk0 == 1 && g.unk1 == 1 && g.log[0] == 3 && g.log[1] == 3 && g.param);

  // XPIO.
  NvVbiosXpioMaster xm;
  CHECK(parse_xpio_master(rom, gt, &xm) == NvVbiosTableStatus::Ok && xm.entry_count == 2);
  NvVbiosXpioTable xt;
  CHECK(read_xpio_table(rom, xm, 0, &xt) == NvVbiosTableStatus::Ok && xt.type == 5 && xt.address8 == 0x40 && xt.interrupt == 1);
  CHECK(xt.secondary_bus && xt.entry_count == 2);
  CHECK(read_xpio_table(rom, xm, 1, &xt) == NvVbiosTableStatus::Absent);
  CHECK(read_xpio_table(rom, xm, 2, &xt) == NvVbiosTableStatus::Absent);
  CHECK(read_xpio_table(rom, xm, 0, &xt) == NvVbiosTableStatus::Ok);
  CHECK(read_xpio_entry(rom, xt, 0, &g) == NvVbiosTableStatus::Ok && g.function == 1 && g.line == 2);
  CHECK(read_xpio_entry(rom, xt, 1, &g) == NvVbiosTableStatus::Absent);

  // CCB 4.0.
  NvVbiosCcbTable cc;
  CHECK(parse_ccb_table(rom, h, &cc) == NvVbiosTableStatus::Ok && cc.version == 0x40 && cc.primary == 1 && cc.secondary == 3);
  NvVbiosCcbEntry ce;
  CHECK(read_ccb_entry(rom, cc, nullptr, 0, &ce) == NvVbiosTableStatus::Ok && ce.type == NvVbiosCcbType::NvioBitBang);
  CHECK(ce.port == 2 && ce.shared && ce.shared_port == 4 && ce.access_method == 5 && ce.speed == 3 && ccb_speed_khz(ce.speed) == 400);
  CHECK(read_ccb_entry(rom, cc, nullptr, 1, &ce) == NvVbiosTableStatus::Ok && ce.type == NvVbiosCcbType::NvioAux && ce.port == 1);
  CHECK(!ce.shared);
  CHECK(read_ccb_entry(rom, cc, nullptr, 2, &ce) == NvVbiosTableStatus::Absent);
  CHECK(read_ccb_entry(rom, cc, nullptr, 3, &ce) == NvVbiosTableStatus::Ok && ce.type == NvVbiosCcbType::Nv04BitBang);
  CHECK(ce.drive == 0x3f && ce.sense == 0x3e);
  CHECK(read_ccb_entry(rom, cc, nullptr, 4, &ce) == NvVbiosTableStatus::Ok && ce.type == NvVbiosCcbType::Nv4eBitBang);
  CHECK(ce.nv4e_offset == 0x51 && ce.nv4e_register() == 0x600851);
  CHECK(read_ccb_entry(rom, cc, nullptr, 5, &ce) == NvVbiosTableStatus::Absent);
  CHECK(ccb_speed_khz(0) == 0 && ccb_speed_khz(7) == 60 && ccb_speed_khz(8) == 300 && ccb_speed_khz(9) == 0);

  // External devices.
  NvVbiosExtdevTable xd;
  CHECK(parse_extdev_table(rom, h, &xd) == NvVbiosTableStatus::Ok && xd.no_probe && xd.entry_count == 3);
  NvVbiosExtdevEntry de;
  CHECK(read_extdev_entry(rom, xd, 0, &de) == NvVbiosTableStatus::Ok && de.type == kExtdevIna219 && de.address8 == 0x80);
  CHECK(de.secondary_bus && de.write_privilege == 2 && de.read_privilege == 3);
  CHECK(read_extdev_entry(rom, xd, 2, &de) == NvVbiosTableStatus::Absent);
  CHECK(find_extdev(rom, xd, kExtdevLm89, &de) == NvVbiosTableStatus::Ok && de.index == 1 && de.address8 == 0x98 && !de.secondary_bus);
  CHECK(find_extdev(rom, xd, kExtdevAdt7473, &de) == NvVbiosTableStatus::Absent);

  // Spread spectrum.
  NvVbiosSimpleTable ss;
  CHECK(parse_spread_spectrum_table(rom, h, &ss) == NvVbiosTableStatus::Ok);
  NvVbiosSpreadSpectrum se;
  CHECK(read_spread_spectrum(rom, ss, 0, &se) == NvVbiosTableStatus::Ok && se.source == 3 && se.dcb_index == 1 && se.deviation == 10);
  CHECK(!se.down_spread && se.span_hundredths_percent() == 100);
  CHECK(read_spread_spectrum(rom, ss, 1, &se) == NvVbiosTableStatus::Ok && se.down_spread && se.source == 0);
  CHECK(se.span_hundredths_percent() == 0);
  se.source = 3;
  CHECK(se.span_hundredths_percent() == 20);
  CHECK(find_spread_spectrum(rom, ss, 2, &se) == NvVbiosTableStatus::Ok && se.index == 1);
  CHECK(find_spread_spectrum(rom, ss, 3, &se) == NvVbiosTableStatus::Absent);

  // HDTV translation.
  NvVbiosSimpleTable ht;
  uint8_t standard = 0;
  CHECK(parse_hdtv_table(rom, h, &ht) == NvVbiosTableStatus::Ok);
  CHECK(hdtv_standard(rom, ht, 2, &standard) == NvVbiosTableStatus::Ok && standard == 5);
  CHECK(hdtv_standard(rom, ht, 4, &standard) == NvVbiosTableStatus::Absent);

  // Switched outputs.
  NvVbiosSimpleTable sw;
  NvVbiosSwitchedOutput so;
  CHECK(parse_switched_outputs_table(rom, h, &sw) == NvVbiosTableStatus::Ok);
  CHECK(read_switched_output(rom, sw, 0, &so) == NvVbiosTableStatus::Ok && so.dcb_index == 3);
  CHECK(so.select.used && !so.select.external && so.select.gpio == 5 && so.select.state);
  CHECK(!so.detect_switch.used);
  CHECK(so.detect_load.used && so.detect_load.external && so.detect_load.gpio == 3 && !so.detect_load.state);
  CHECK(so.ddc_switch.used && so.ddc_switch.external && so.ddc_switch.gpio == 0 && so.ddc_switch.state);
  CHECK(read_switched_output(rom, sw, 1, &so) == NvVbiosTableStatus::Absent);

  // Make-up connectors: the outputs carry connector fields, so they are trusted.
  CHECK(!dcb.make_up_connectors(ids) && dcb.connector_table_trusted());
}

void test_dcb40_versions_and_errors() {
  VbiosBuilder b = dcb40_rom();
  NvVbiosDcbHeader h;
  // Version rules.
  for (uint8_t v : {uint8_t{0x42}, uint8_t{0x50}, uint8_t{0x14}, uint8_t{0x01}}) {
    b.u8(kDcb, v);
    NvVbiosRom rom = open_rom(b);
    CHECK(parse_dcb_header(rom, kChip, true, nullptr, &h) == NvVbiosTableStatus::UnknownVersion);
  }
  b.u8(kDcb, 0x00);
  {
    NvVbiosRom rom = open_rom(b);
    CHECK(parse_dcb_header(rom, kChip, true, nullptr, &h) == NvVbiosTableStatus::Absent);   // built-in table requested
  }
  b.u8(kDcb, 0x41);
  {
    NvVbiosRom rom = open_rom(b);
    CHECK(parse_dcb_header(rom, kChip, true, nullptr, &h) == NvVbiosTableStatus::Ok && h.version == 0x41);
    CHECK(parse_dcb_header(rom, 0x04, true, nullptr, &h) == NvVbiosTableStatus::Absent);   // NV04: no DCB pointer
    CHECK(parse_dcb_header(rom, kChip, false, nullptr, &h) == NvVbiosTableStatus::Absent);
    NvVbiosDcb dcb;
    CHECK(dcb.open(rom, kChip, true, nullptr, NvVbiosPciIds{}) == NvVbiosTableStatus::Ok);
    CHECK(dcb.output(1)->pad_macros && dcb.output(1)->dual_link);
  }
  b.u8(kDcb, 0x40);
  b.u32(kDcb + 6, 0x12345678);
  {
    NvVbiosRom rom = open_rom(b);
    CHECK(parse_dcb_header(rom, kChip, true, nullptr, &h) == NvVbiosTableStatus::Invalid);
  }
  b.u32(kDcb + 6, kDcbSignature);
  b.u8(kDcb + 3, 4);
  {
    NvVbiosRom rom = open_rom(b);
    CHECK(parse_dcb_header(rom, kChip, true, nullptr, &h) == NvVbiosTableStatus::Invalid);
  }
  b.u8(kDcb + 3, 8);
  // A short header: the pointers beyond it are absent.
  b.u8(kDcb + 1, 0x0c);
  {
    NvVbiosRom rom = open_rom(b);
    CHECK(parse_dcb_header(rom, kChip, true, nullptr, &h) == NvVbiosTableStatus::Ok);
    CHECK(h.gpio_table == 0x600 && h.connector_table == 0 && h.extdev_table == 0 && !h.has_flags && h.hdtv_table == 0);
    NvVbiosConnectorTable ct;
    CHECK(parse_connector_table(rom, h, &ct) == NvVbiosTableStatus::Absent);
  }
  b.u8(kDcb + 1, 0x1b);
  // Unknown versions of the tables.
  b.u8(0x780, 0x20);
  b.u8(0x600, 0x42);
  b.u8(0x680, 0x40);
  b.u8(0x7c0, 0x01);
  b.u8(0x7e0, 0x11);
  b.u8(0x640, 0x41);
  {
    NvVbiosRom rom = open_rom(b);
    CHECK(parse_dcb_header(rom, kChip, true, nullptr, &h) == NvVbiosTableStatus::Ok);
    NvVbiosConnectorTable ct;
    NvVbiosGpioTable gt;
    NvVbiosSimpleTable t;
    CHECK(parse_connector_table(rom, h, &ct) == NvVbiosTableStatus::UnknownVersion);
    CHECK(parse_gpio_table(rom, h, &gt) == NvVbiosTableStatus::UnknownVersion);
    CHECK(parse_spread_spectrum_table(rom, h, &t) == NvVbiosTableStatus::UnknownVersion);
    CHECK(parse_hdtv_table(rom, h, &t) == NvVbiosTableStatus::UnknownVersion);
    CHECK(parse_switched_outputs_table(rom, h, &t) == NvVbiosTableStatus::UnknownVersion);
    b.u8(0x600, 0x41);
    NvVbiosRom rom2 = open_rom(b);
    CHECK(parse_gpio_table(rom2, h, &gt) == NvVbiosTableStatus::Ok);
    NvVbiosXpioMaster xm;
    CHECK(parse_xpio_master(rom2, gt, &xm) == NvVbiosTableStatus::UnknownVersion);
  }
  // The HDTV entry with a standard beyond 1080p24.
  b.u8(0x7c0, 0);
  b.u8(0x7c4, 9);
  {
    NvVbiosRom rom = open_rom(b);
    CHECK(parse_dcb_header(rom, kChip, true, nullptr, &h) == NvVbiosTableStatus::Ok);
    NvVbiosSimpleTable t;
    uint8_t s = 0;
    CHECK(parse_hdtv_table(rom, h, &t) == NvVbiosTableStatus::Ok && hdtv_standard(rom, t, 0, &s) == NvVbiosTableStatus::Invalid);
  }
  // The external device table exists only on DCB 0x30, 0x40 and 0x41.
  b.u8(kDcb, 0x31);
  {
    NvVbiosRom rom = open_rom(b);
    CHECK(parse_dcb_header(rom, kChip, true, nullptr, &h) == NvVbiosTableStatus::Ok);
    NvVbiosExtdevTable xd;
    CHECK(parse_extdev_table(rom, h, &xd) == NvVbiosTableStatus::Absent);
  }
}

// DCB 3.0: CRT clock in 10 MHz units, TMDS slave address in bits 10:8, TV component flag; CCB 3.0 type byte; the BMP is irrelevant.
void test_dcb30() {
  VbiosBuilder b = base_rom();
  b.bytes(kDcb, {0x30, 0x16, 4, 8});
  b.u16(kDcb + 4, 0x500);
  b.u32(kDcb + 6, kDcbSignature);
  b.u16(kDcb + 0x0a, 0);
  b.u16(kDcb + 0x14, 0x780);
  const size_t e = kDcb + 0x16;
  b.u32(e + 0x00, 0x01000300);
  b.u32(e + 0x04, 0x0000000f);
  b.u32(e + 0x08, 0x02000312);
  b.u32(e + 0x0c, 0x00000530);
  b.u32(e + 0x10, 0x01000301);
  b.u32(e + 0x14, 0x00000080);
  b.u32(e + 0x18, 0x03000312);   // TMDS on ORs 1 and 2: dual link below DCB 4.0
  b.u32(e + 0x1c, 0x00000000);
  b.bytes(0x780, {0x30, 4, 2, 2});
  b.u16(0x784, 0x2146);
  b.u16(0x786, 0x0031);
  b.bytes(0x500, {0x30, 5, 1, 4, 0x20});
  b.u32(0x505, 0x00004433);
  NvVbiosRom rom = open_rom(b);
  NvVbiosDcb dcb;
  CHECK(dcb.open(rom, 0x40, true, nullptr, NvVbiosPciIds{}) == NvVbiosTableStatus::Ok && dcb.output_count() == 4);
  CHECK(dcb.output(0)->crt_max_khz == 150000);
  CHECK(dcb.output(1)->tmds_slave == 5 && dcb.output(1)->link == 0 && !dcb.output(1)->dual_link && !dcb.output(1)->dfp);
  CHECK(dcb.output(2)->tv_component && dcb.output(2)->tv_sdtv_format == 0);
  CHECK(dcb.output(3)->dual_link && dcb.output(3)->hashm(0x30) == 0x303);
  NvVbiosConnectorTable ct;
  NvVbiosConnector c;
  CHECK(parse_connector_table(rom, dcb.header(), &ct) == NvVbiosTableStatus::Ok && !ct.has_platform);
  CHECK(read_connector(rom, ct, 0, &c) == NvVbiosTableStatus::Ok && c.type == kConnectorDp && c.location == 1 && c.hotplug == 0x2);
  CHECK(c.hotplug_function == 0x08 && c.aux_select == 0);
  CHECK(read_connector(rom, ct, 1, &c) == NvVbiosTableStatus::Ok && c.type == kConnectorDviD && c.hotplug == 0);
  NvVbiosCcbTable cc;
  NvVbiosCcbEntry ce;
  CHECK(parse_ccb_table(rom, dcb.header(), &cc) == NvVbiosTableStatus::Ok && cc.primary == 0 && cc.secondary == 2);
  CHECK(read_ccb_entry(rom, cc, nullptr, 0, &ce) == NvVbiosTableStatus::Ok && ce.type == NvVbiosCcbType::Nv04BitBang && ce.drive == 0x33);
  NvVbiosGpioTable gt;
  CHECK(parse_gpio_table(rom, dcb.header(), &gt) == NvVbiosTableStatus::Absent);
}

// DCB 2.2: count from the I2C pointer, the GPIO pointer at DCB - 0x0f, the fixed TV-DAC GPIO, LVDS and TMDS fields; old CCB; BMP fall-back.
void test_dcb22() {
  VbiosBuilder b = base_rom();
  b.bmp(0x100, 5, 0x10);
  b.u8(0x100 + 58, 0x51);
  b.u8(0x100 + 59, 0x50);
  b.u8(0x100 + 60, 0x47);
  b.u8(0x100 + 61, 0x46);
  b.bytes(kDcb - 0x0f, {0x00, 0x06});   // GPIO table at 0x600
  b.u8(kDcb - 5, 0x03);                  // TV-DAC GPIO present, active low
  b.u8(kDcb - 4, 0x70);                  // line 7
  b.u8(kDcb - 1, 0x13);
  b.u8(kDcb, 0x22);
  b.u16(kDcb + 2, kDcb + 0x20);
  b.u32(kDcb + 4, kDcbSignature);
  b.u32(kDcb + 0x08, 0x03000303);   // LVDS on ORs 1+2 (dual by the OR rule)
  b.u32(kDcb + 0x0c, 0x00000025);
  b.u32(kDcb + 0x10, 0x02000312);
  b.u32(kDcb + 0x14, 0x00000030);
  b.u32(kDcb + 0x18, 0xffffffff);
  // CCB below DCB 3.0: 16 entries of 4 bytes at the I2C pointer, type = byte 3 & 7.
  b.u32(kDcb + 0x20, 0x0c005100);
  b.u32(kDcb + 0x24, 0x07000000);
  b.u32(kDcb + 0x28, 0x07000000);
  b.u32(kDcb + 0x2c, 0x00003637);
  // GPIO table below 0x30: header 3 bytes, entry length +1, count +2.
  b.bytes(0x600, {0x22, 2, 1});
  b.u16(0x603, 0xc923);
  NvVbiosRom rom = open_rom(b);
  NvVbiosBmp bmp;
  CHECK(bmp.open(rom) == NvVbiosBmpStatus::Ok);
  NvVbiosDcb dcb;
  CHECK(dcb.open(rom, 0x28, false, &bmp, NvVbiosPciIds{}) == NvVbiosTableStatus::Ok);
  const NvVbiosDcbHeader& h = dcb.header();
  CHECK(h.entry_count == 4 && h.header_length == 8 && h.gpio_table == 0x600 && h.i2c_table == kDcb + 0x20);
  CHECK(h.tv_dac_gpio_present && h.tv_dac_gpio_active_low && h.tv_dac_gpio_line == 7);
  CHECK(dcb.output_count() == 2);
  const NvVbiosDcbOutput& lvds = *dcb.output(0);
  CHECK(lvds.type == kDcbOutputLvds && lvds.link == 2 && lvds.lvds_use_straps && lvds.lvds_power_scripts && lvds.dual_link);
  CHECK(lvds.hashm(0x22) == 0x303);   // no link below DCB 4.0
  CHECK(dcb.output(1)->tmds_slave == 3 && !dcb.output(1)->dual_link);

  NvVbiosGpioTable gt;
  CHECK(parse_gpio_table(rom, h, &gt) == NvVbiosTableStatus::Ok && gt.header_length == 3 && gt.entry_length == 2 && gt.entry_count == 1);
  NvVbiosGpioEntry g;
  CHECK(read_gpio_entry(rom, gt, 0, &g) == NvVbiosTableStatus::Ok && g.line == 3 && g.function == 9 && g.log[0] == 1 && g.log[1] == 2);
  CHECK(g.param);
  NvVbiosPciIds ids;
  CHECK(find_gpio(rom, h, gt, ids, kGpioTvDac0, 0xff, &g) == NvVbiosTableStatus::Ok && g.line == 7 && g.log[0] == 1 && g.log[1] == 0);
  CHECK(find_gpio(rom, h, gt, ids, kGpioTvDac0, 6, &g) == NvVbiosTableStatus::Absent);

  NvVbiosCcbTable cc;
  NvVbiosCcbEntry ce;
  CHECK(parse_ccb_table(rom, h, &cc) == NvVbiosTableStatus::Ok && cc.entry_count == 16 && cc.version == 0 && cc.primary == 2);
  CHECK(read_ccb_entry(rom, cc, &bmp, 0, &ce) == NvVbiosTableStatus::Ok && ce.type == NvVbiosCcbType::Nv4eBitBang && ce.nv4e_offset == 0x51);
  CHECK(read_ccb_entry(rom, cc, &bmp, 1, &ce) == NvVbiosTableStatus::Ok && ce.from_bmp && ce.type == NvVbiosCcbType::Nv04BitBang);
  CHECK(ce.drive == 0x47 && ce.sense == 0x46);   // BMP +60/+61
  CHECK(read_ccb_entry(rom, cc, nullptr, 1, &ce) == NvVbiosTableStatus::Absent);
  CHECK(read_ccb_entry(rom, cc, &bmp, 2, &ce) == NvVbiosTableStatus::Absent);   // the fall-back is for indexes 0 and 1 only
  CHECK(read_ccb_entry(rom, cc, &bmp, 3, &ce) == NvVbiosTableStatus::Ok && ce.drive == 0x37 && !ce.from_bmp);
  // With no CCB at all, index 0 comes from the BMP's +58/+59.
  NvVbiosCcbTable none;
  CHECK(read_ccb_entry(rom, none, &bmp, 0, &ce) == NvVbiosTableStatus::Ok && ce.from_bmp && ce.drive == 0x51 && ce.sense == 0x50);

  // A BMP below 5: ROM 0x36 is not a DCB pointer.
  VbiosBuilder old = b;
  old.bmp(0x100, 4, 1);
  NvVbiosRom r2 = open_rom(old);
  NvVbiosBmp bmp4;
  CHECK(bmp4.open(r2) == NvVbiosBmpStatus::Ok);
  NvVbiosDcbHeader hh;
  CHECK(parse_dcb_header(r2, 0x28, false, &bmp4, &hh) == NvVbiosTableStatus::Absent);
  // The iMac G4 quirk: TV-DAC 0 on line 4, active high, when nothing else names it.
  b.u8(kDcb - 5, 0x00);
  NvVbiosRom r3 = open_rom(b);
  NvVbiosDcb d3;
  CHECK(d3.open(r3, 0x18, false, &bmp, NvVbiosPciIds{}) == NvVbiosTableStatus::Ok);
  CHECK(find_gpio(r3, d3.header(), gt, ids, kGpioTvDac0, 0xff, &g) == NvVbiosTableStatus::Absent);
  NvVbiosPciIds imac{0x10de, 0x0189, 0x10de, 0x0010};
  CHECK(find_gpio(r3, d3.header(), gt, imac, kGpioTvDac0, 0xff, &g) == NvVbiosTableStatus::Ok && g.line == 4 && g.log[1] == 1);
  // Invalid: the I2C pointer in front of the DCB; missing signature.
  b.u16(kDcb + 2, kDcb - 0x10);
  NvVbiosRom r4 = open_rom(b);
  CHECK(parse_dcb_header(r4, 0x28, true, nullptr, &hh) == NvVbiosTableStatus::Invalid);
  b.u16(kDcb + 2, kDcb + 0x20);
  b.u32(kDcb + 4, 0);
  NvVbiosRom r5 = open_rom(b);
  CHECK(parse_dcb_header(r5, 0x28, true, nullptr, &hh) == NvVbiosTableStatus::Invalid);
}

// DCB 2.0 merges outputs below 2.1; the list ends at 0xffffffff.
void test_dcb20_merge() {
  VbiosBuilder b = base_rom();
  b.u8(kDcb, 0x20);
  b.u16(kDcb + 2, kDcb + 0x30);
  b.u32(kDcb + 4, kDcbSignature);
  b.u32(kDcb + 0x08, 0x01000100);   // CRT head mask 1
  b.u32(kDcb + 0x0c, 0x00002710);   // 100 MHz in 10 kHz units
  b.u32(kDcb + 0x10, 0x01000200);   // same CRT, head mask 2: merged
  b.u32(kDcb + 0x18, 0x02000112);   // TMDS
  b.u32(kDcb + 0x20, 0x02000212);   // same TMDS: merged
  b.u32(kDcb + 0x28, 0xffffffff);
  NvVbiosRom rom = open_rom(b);
  NvVbiosDcb dcb;
  CHECK(dcb.open(rom, 0x20, true, nullptr, NvVbiosPciIds{}) == NvVbiosTableStatus::Ok && dcb.output_count() == 2);
  CHECK(dcb.output(0)->heads == 3 && dcb.output(0)->crt_max_khz == 100000);
  CHECK(dcb.output(1)->heads == 3 && dcb.output(1)->type == kDcbOutputTmds && dcb.output(1)->index == 2);
  // 2.1 does not merge.
  b.u8(kDcb, 0x21);
  NvVbiosRom r2 = open_rom(b);
  CHECK(dcb.open(r2, 0x20, true, nullptr, NvVbiosPciIds{}) == NvVbiosTableStatus::Ok && dcb.output_count() == 4);
}

// DCB 1.5: DEV_REC, 10-byte entries (conf at +6), the type rules, merge, and the stop on a reserved type.
void test_dcb15() {
  VbiosBuilder b = base_rom();
  b.text(kDcb - 7, "DEV_REC");
  b.u8(kDcb, 0x15);
  b.u16(kDcb + 2, kDcb + 4 + 4 * 10);
  const size_t e = kDcb + 4;
  b.u32(e + 0, 0x00008000);   // CRT, I2C 2, heads value 0
  b.u32(e + 6, 0x00002710);
  b.u32(e + 10, 0x00008000);  // the same CRT again: merged
  b.u32(e + 16, 0x00001388);
  b.u32(e + 20, 0x00085012);  // flat panel with bit 4: LVDS; bits 13:8 = 0x10: not from straps; I2C 1; heads value 2
  b.u32(e + 26, 0);
  b.u32(e + 30, 0x00000005);  // reserved type: stop
  NvVbiosRom rom = open_rom(b);
  NvVbiosDcb dcb;
  CHECK(dcb.open(rom, 0x11, true, nullptr, NvVbiosPciIds{}) == NvVbiosTableStatus::Ok && dcb.output_count() == 2);
  const NvVbiosDcbOutput& crt = *dcb.output(0);
  CHECK(crt.type == kDcbOutputAnalog && crt.i2c_index == 2 && crt.heads == 1 && crt.or_mask == 1 && crt.crt_max_khz == 100000);
  const NvVbiosDcbOutput& lvds = *dcb.output(1);
  CHECK(lvds.type == kDcbOutputLvds && lvds.lvds_power_scripts && !lvds.lvds_use_straps && lvds.i2c_index == 1);
  CHECK(lvds.heads == 3 && lvds.or_mask == 3 && !lvds.dual_link);
  NvVbiosDcbOutput o;
  CHECK(decode_dcb_output(0x15, 0x00000002, 0, 0, &o) && o.type == kDcbOutputTmds);
  CHECK(decode_dcb_output(0x15, 0x00000004, 0, 0, &o) && o.type == kDcbOutputTmds);
  CHECK(decode_dcb_output(0x15, 0x00000003, 0, 0, &o) && o.type == kDcbOutputLvds && o.lvds_use_straps);
  CHECK(decode_dcb_output(0x15, 0x00000001, 0, 0, &o) && o.i2c_index == kDcbI2cNone);
  CHECK(decode_dcb_output(0x15, 0x01e00001 | 3u << 25, 0, 0, &o) && o.location == 0xf && o.bus == 3);
  CHECK(!decode_dcb_output(0x15, 0x00000007, 0, 0, &o));
  // No DEV_REC: invalid.
  b.u8(kDcb - 7, 'X');
  NvVbiosRom r2 = open_rom(b);
  CHECK(dcb.open(r2, 0x11, true, nullptr, NvVbiosPciIds{}) == NvVbiosTableStatus::Invalid);
}

VbiosBuilder quirk_rom(std::initializer_list<uint32_t> words) {
  VbiosBuilder b = base_rom();
  b.bytes(kDcb, {0x40, 0x10, static_cast<uint8_t>(words.size() / 2 + 1), 8});
  b.u32(kDcb + 6, kDcbSignature);
  size_t at = kDcb + 0x10;
  for (uint32_t w : words) {
    b.u32(at, w);
    at += 4;
  }
  b.u32(at, 0x0000000e);
  return b;
}

void test_quirks() {
  {
    VbiosBuilder b = quirk_rom({0x02026312, 0x00000020, 0x01000300, 0x00000028});
    NvVbiosRom rom = open_rom(b);
    NvVbiosDcb dcb;
    CHECK(dcb.open(rom, 0x44, true, nullptr, NvVbiosPciIds{0x10de, 0x040d, 0x1028, 0x019b}) == NvVbiosTableStatus::Ok);
    CHECK(dcb.output_count() == 1 && dcb.output(0)->type == kDcbOutputAnalog && dcb.output(0)->index == 1);
    CHECK(dcb.open(rom, 0x44, true, nullptr, NvVbiosPciIds{0x10de, 0x040d, 0x1028, 0x019c}) == NvVbiosTableStatus::Ok);
    CHECK(dcb.output_count() == 2);
  }
  {
    VbiosBuilder b = quirk_rom({0xf2005014, 0xffffffff});
    NvVbiosRom rom = open_rom(b);
    NvVbiosDcb dcb;
    CHECK(dcb.open(rom, 0x20, true, nullptr, NvVbiosPciIds{0x10de, 0x0201, 0x1462, 0x8851}) == NvVbiosTableStatus::Ok);
    const NvVbiosDcbOutput& o = *dcb.output(0);
    CHECK(dcb.output_count() == 1 && o.type == kDcbOutputTmds && o.i2c_index == 1 && o.heads == 1 && o.or_mask == 2 && o.location == 1);
  }
  {
    VbiosBuilder b = quirk_rom({0x01000300, 0x00000028});
    NvVbiosRom rom = open_rom(b);
    NvVbiosDcb dcb;
    CHECK(dcb.open(rom, 0xa3, true, nullptr, NvVbiosPciIds{0x10de, 0x0ca3, 0x1682, 0x3003}) == NvVbiosTableStatus::Ok);
    CHECK(dcb.output_count() == 4 && dcb.output(0)->conn == 0x02001300 && dcb.output(3)->conn == 0x02022362);
    CHECK(dcb.output(1)->conf == 0x00020030 && dcb.output(1)->type == kDcbOutputTmds);
    CHECK(dcb.open(rom, 0x92, true, nullptr, NvVbiosPciIds{0x10de, 0x0615, 0x1682, 0x2605}) == NvVbiosTableStatus::Ok);
    CHECK(dcb.output_count() == 4 && dcb.output(2)->conn == 0x04020310);
  }
  {
    VbiosBuilder b = quirk_rom({0x02000300, 0, 0x02011300, 0, 0x04011310, 0, 0x02011312, 0});
    NvVbiosRom rom = open_rom(b);
    NvVbiosDcb dcb;
    CHECK(dcb.open(rom, 0x86, true, nullptr, NvVbiosPciIds{0x10de, 0x0421, 0x3842, 0xc793}) == NvVbiosTableStatus::Ok);
    CHECK(dcb.output_count() == 4 && dcb.output(0)->conn == 0x02011300 && dcb.output(1)->conn == 0x02000300);
    CHECK(dcb.output(2)->conn == 0x04000310 && dcb.output(3)->conn == 0x02000312);
  }
  {
    // Made-up connectors: no output names a connector, so they are assigned by I2C index and the table is not trusted.
    VbiosBuilder b = quirk_rom({0x01000300, 0, 0x02000312, 0, 0x01000f00, 0, 0x020001f2, 0});
    NvVbiosRom rom = open_rom(b);
    NvVbiosDcb dcb;
    CHECK(dcb.open(rom, 0x40, true, nullptr, NvVbiosPciIds{}) == NvVbiosTableStatus::Ok && dcb.output_count() == 4);
    CHECK(dcb.make_up_connectors(NvVbiosPciIds{}) && !dcb.connector_table_trusted());
    CHECK(dcb.output(0)->connector == 0 && dcb.output(1)->connector == 1 && dcb.output(2)->connector == 0);
    CHECK(dcb.output(3)->connector == 2);   // I2C 0xf: a connector of its own
    // The 10de:0392 board: assigned even when the fields are set.
    VbiosBuilder b2 = quirk_rom({0x01003300, 0, 0x02005312, 0});
    NvVbiosRom r2 = open_rom(b2);
    CHECK(dcb.open(r2, 0x40, true, nullptr, NvVbiosPciIds{}) == NvVbiosTableStatus::Ok);
    CHECK(!dcb.make_up_connectors(NvVbiosPciIds{}) && dcb.output(0)->connector == 3);
    CHECK(dcb.make_up_connectors(NvVbiosPciIds{0x10de, 0x0392, 0x107d, 0x20a2}) && dcb.output(0)->connector == 0);
    CHECK(dcb.output(1)->connector == 1);
    // A single output keeps the table trusted.
    VbiosBuilder b3 = quirk_rom({0x01000300, 0});
    NvVbiosRom r3 = open_rom(b3);
    CHECK(dcb.open(r3, 0x40, true, nullptr, NvVbiosPciIds{}) == NvVbiosTableStatus::Ok);
    CHECK(dcb.make_up_connectors(NvVbiosPciIds{}) && dcb.connector_table_trusted());
  }
  {
    // More outputs than kMaxOutputs.
    VbiosBuilder b = base_rom();
    b.bytes(kDcb, {0x40, 0x10, 40, 8});
    b.u32(kDcb + 6, kDcbSignature);
    for (size_t i = 0; i < 40; ++i) b.u32(kDcb + 0x10 + 8 * i, 0x01000300);
    NvVbiosRom rom = open_rom(b);
    NvVbiosDcb dcb;
    CHECK(dcb.open(rom, 0x50, true, nullptr, NvVbiosPciIds{}) == NvVbiosTableStatus::Ok);
    CHECK(dcb.output_count() == NvVbiosDcb::kMaxOutputs && dcb.outputs_overflowed());
    CHECK(dcb.set_output_words(0, 0x02000312, 0x30) && dcb.output(0)->type == kDcbOutputTmds && dcb.output(0)->dual_link);
    CHECK(!dcb.set_output_words(40, 0, 0));
    dcb.disable_output(1);
    CHECK(dcb.output(1)->type == kDcbOutputUnused);
  }
}

// CCB 4.1: the PMGR entries and the 6-byte header.
void test_ccb41() {
  VbiosBuilder b = base_rom();
  b.bytes(kDcb, {0x41, 0x10, 0, 8});
  b.u16(kDcb + 4, 0x500);
  b.u32(kDcb + 6, kDcbSignature);
  b.bytes(0x500, {0x41, 6, 3, 4, 2, 5});
  b.u32(0x506, 0x800003e3);
  b.u32(0x50a, 0x000003ff);
  b.u32(0x50e, 0x00000041);
  NvVbiosRom rom = open_rom(b);
  NvVbiosDcbHeader h;
  CHECK(parse_dcb_header(rom, 0x120, true, nullptr, &h) == NvVbiosTableStatus::Ok);
  NvVbiosCcbTable cc;
  NvVbiosCcbEntry ce;
  CHECK(parse_ccb_table(rom, h, &cc) == NvVbiosTableStatus::Ok && cc.primary == 2 && cc.secondary == 5);
  CHECK(read_ccb_entry(rom, cc, nullptr, 0, &ce) == NvVbiosTableStatus::Ok && ce.type == NvVbiosCcbType::Pmgr);
  CHECK(ce.port == 3 && ce.aux_port == 0x1f && !ce.shared && ce.speed == 8 && ccb_speed_khz(ce.speed) == 300);
  CHECK(read_ccb_entry(rom, cc, nullptr, 1, &ce) == NvVbiosTableStatus::Absent);
  CHECK(read_ccb_entry(rom, cc, nullptr, 2, &ce) == NvVbiosTableStatus::Ok && ce.port == 1 && ce.aux_port == 2 && ce.shared);
  b.u8(0x503, 2);
  NvVbiosRom r2 = open_rom(b);
  CHECK(parse_ccb_table(r2, h, &cc) == NvVbiosTableStatus::Invalid);
}

void parse_all(const NvVbiosRom& rom, uint8_t chip) {
  NvVbiosDcb dcb;
  NvVbiosPciIds ids;
  if (dcb.open(rom, chip, true, nullptr, ids) != NvVbiosTableStatus::Ok) return;
  dcb.make_up_connectors(ids);
  const NvVbiosDcbHeader& h = dcb.header();
  NvVbiosConnectorTable ct;
  if (parse_connector_table(rom, h, &ct) == NvVbiosTableStatus::Ok) {
    for (uint32_t i = 0; i < ct.entry_count; ++i) {
      NvVbiosConnector c;
      (void)read_connector(rom, ct, static_cast<uint8_t>(i), &c);
    }
  }
  NvVbiosGpioTable gt;
  if (parse_gpio_table(rom, h, &gt) == NvVbiosTableStatus::Ok) {
    NvVbiosGpioEntry g;
    (void)find_gpio(rom, h, gt, ids, 0x0c, 0xff, &g);
    (void)find_gpio(rom, h, gt, ids, 0x07, 0xff, &g);
    NvVbiosXpioMaster xm;
    if (parse_xpio_master(rom, gt, &xm) == NvVbiosTableStatus::Ok) {
      for (uint32_t i = 0; i < xm.entry_count; ++i) {
        NvVbiosXpioTable xt;
        if (read_xpio_table(rom, xm, static_cast<uint8_t>(i), &xt) != NvVbiosTableStatus::Ok) continue;
        for (uint32_t j = 0; j < xt.entry_count; ++j) (void)read_xpio_entry(rom, xt, static_cast<uint8_t>(j), &g);
      }
    }
  }
  NvVbiosCcbTable cc;
  if (parse_ccb_table(rom, h, &cc) == NvVbiosTableStatus::Ok) {
    for (uint32_t i = 0; i < cc.entry_count; ++i) {
      NvVbiosCcbEntry ce;
      (void)read_ccb_entry(rom, cc, nullptr, static_cast<uint8_t>(i), &ce);
    }
  }
  NvVbiosExtdevTable xd;
  NvVbiosExtdevEntry de;
  if (parse_extdev_table(rom, h, &xd) == NvVbiosTableStatus::Ok) (void)find_extdev(rom, xd, 0x99, &de);
  NvVbiosSimpleTable t;
  NvVbiosSpreadSpectrum se;
  if (parse_spread_spectrum_table(rom, h, &t) == NvVbiosTableStatus::Ok) (void)find_spread_spectrum(rom, t, 0x0f, &se);
  uint8_t standard = 0;
  if (parse_hdtv_table(rom, h, &t) == NvVbiosTableStatus::Ok) {
    for (uint8_t i = 0; i < 4; ++i) (void)hdtv_standard(rom, t, i, &standard);
  }
  NvVbiosSwitchedOutput so;
  if (parse_switched_outputs_table(rom, h, &t) == NvVbiosTableStatus::Ok) {
    for (uint32_t i = 0; i < t.entry_count; ++i) (void)read_switched_output(rom, t, static_cast<uint8_t>(i), &so);
  }
}

void test_truncation_and_flips() {
  const VbiosBuilder b = dcb40_rom();
  const std::vector<uint8_t> good = b.rom;
  for (size_t length = 0x40; length <= 0x800; ++length) {
    NvVbiosRom rom;
    if (rom.open(ConstByteView(good.data(), length)) != NvVbiosRomStatus::Ok) continue;
    parse_all(rom, kChip);
    if (length < kDcb + 0x1b) {
      NvVbiosDcbHeader h;
      CHECK(parse_dcb_header(rom, kChip, true, nullptr, &h) != NvVbiosTableStatus::Ok);
    } else if (length < kDcb + 0x1b + 0x2c) {
      NvVbiosDcb dcb;
      CHECK(dcb.open(rom, kChip, true, nullptr, NvVbiosPciIds{}) == NvVbiosTableStatus::Truncated);
    }
  }
  std::vector<uint8_t> copy = good;
  const size_t regions[][2] = {{0x36, 0x38}, {kDcb, kDcb + 0x50}, {0x500, 0x520}, {0x600, 0x620}, {0x640, 0x670},
                               {0x680, 0x690}, {0x700, 0x712}, {0x780, 0x792}, {0x7c0, 0x7c8}, {0x7e0, 0x7ea}};
  for (const auto& region : regions) {
    for (size_t at = region[0]; at < region[1]; ++at) {
      for (int bitno = 0; bitno < 8; ++bitno) {
        copy[at] = static_cast<uint8_t>(good[at] ^ (1u << bitno));
        NvVbiosRom rom;
        if (rom.open(ConstByteView(copy.data(), copy.size())) == NvVbiosRomStatus::Ok) parse_all(rom, kChip);
        copy[at] = good[at];
      }
    }
  }
  // A flipped signature byte is refused.
  copy[kDcb + 7] ^= 0x01;
  NvVbiosRom rom;
  NvVbiosDcbHeader h;
  CHECK(rom.open(ConstByteView(copy.data(), copy.size())) == NvVbiosRomStatus::Ok);
  CHECK(parse_dcb_header(rom, kChip, true, nullptr, &h) == NvVbiosTableStatus::Invalid);
}

}  // namespace

int main() {
  test_dcb40();
  test_dcb40_versions_and_errors();
  test_dcb30();
  test_dcb22();
  test_dcb20_merge();
  test_dcb15();
  test_quirks();
  test_ccb41();
  test_truncation_and_flips();
  if (g_failed) {
    printf("NvVbiosDcbTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("NvVbiosDcbTest: all passed\n");
  return 0;
}
