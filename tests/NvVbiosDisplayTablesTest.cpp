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

// NvVbiosDisplayTables: the IED output table (keys under both match rules, configurations, the strict clock-compare rule, the SOR
// protocol registers), the DisplayPort table of every version (outputs, link-compare lists, script order, TPS gating, clamping, drive
// levels with the selector) and the DAC load-detection values (docs/Hardware/Nvidia/VideoBios.md section 12). Truncation and bit flips.
#include <stdio.h>
#include <vector>
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDisplayTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_vbios;
using drivertest::RegisterModel;
using nvvbiostest::VbiosBuilder;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

VbiosBuilder base_rom() {
  VbiosBuilder b(0x2000);
  b.image(0, 16, kImageTypePcAt, true);
  return b;
}

bool open_rom(const VbiosBuilder& b, NvVbiosRom* rom) { return rom->open(b.view()) == NvVbiosRomStatus::Ok; }

// A TMDS output on OR A, heads 0 and 1, link A, DCB 4.0.
NvVbiosDcbOutput tmds_output() {
  NvVbiosDcbOutput o;
  o.type = kDcbOutputTmds;
  o.or_mask = 1;
  o.heads = 3;
  o.link = 1;
  return o;
}

constexpr uint32_t kIed = 0x400;

void build_ied(VbiosBuilder& b, uint8_t version, uint8_t output_header) {
  b.bytes(kIed, {version, 5, 2, 3, output_header});
  b.u16(kIed + 5, 0x500);
  b.u16(kIed + 7, 0);        // a null entry
  b.u16(kIed + 9, 0x540);
  // Output A: OR B only.
  b.u16(0x500, 0x0002);
  b.u16(0x502, 0x0342);
  b.bytes(0x504, {0x00, 1});
  // Output B: head 0, link A, OR A.
  b.u16(0x540, 0x0002);
  b.u16(0x542, 0x0141);
  b.bytes(0x544, {0x06, 2});
  b.u16(0x546, 0x600);
  b.u16(0x548, 0x610);
  b.u16(0x54a, 0x620);
  const uint32_t c = 0x540 + output_header;
  b.bytes(c, {1, 0});
  b.u16(c + 2, 0x700);
  b.u16(c + 4, 0x720);
  b.bytes(c + 6, {0xff, 1});
  b.u16(c + 8, 0x740);
  b.u16(c + 10, 0);
  // Clock-compare list: 165 MHz, 100 MHz, terminator.
  b.u16(0x700, 16500);
  b.u16(0x702, 0x800);
  b.u16(0x704, 10000);
  b.u16(0x706, 0x810);
  b.u16(0x708, 0);
  b.u16(0x70a, 0x820);
  b.u16(0x720, 0);
  b.u16(0x722, 0);
}

void test_keys() {
  const NvVbiosDcbOutput o = tmds_output();
  CHECK(o.hasht() == 0x0002 && o.hashm(0x40) == 0x0341);
  CHECK(display_key_matches(0x0002, 0x0141, 0x0002, o.hashm(0x40), NvVbiosKeyMatch::Post));
  CHECK(!display_key_matches(0x0002, 0x0141, 0x0002, o.hashm(0x40), NvVbiosKeyMatch::ModeSet));   // nouveau's rule wants both heads
  CHECK(display_key_matches(0x0002, 0x0141, 0x0002, dcb_hashm_for_head(o, 0), NvVbiosKeyMatch::ModeSet));
  CHECK(!display_key_matches(0x0002, 0x0141, 0x0002, dcb_hashm_for_head(o, 1), NvVbiosKeyMatch::ModeSet));
  CHECK(!display_key_matches(0x0002, 0x0342, 0x0002, o.hashm(0x40), NvVbiosKeyMatch::Post));      // no shared OR
  CHECK(!display_key_matches(0x0003, 0x0141, 0x0002, o.hashm(0x40), NvVbiosKeyMatch::Post));
  // Below DCB 4.0 the link field is 0 and does not constrain the match.
  CHECK(display_key_matches(0x0002, 0x0101, 0x0002, o.hashm(0x30), NvVbiosKeyMatch::Post));
}

void test_ied() {
  VbiosBuilder b = base_rom();
  build_ied(b, 0x21, 0x0c);
  NvVbiosRom rom;
  CHECK(open_rom(b, &rom));
  NvVbiosIedTable t;
  CHECK(parse_ied_table(rom, kIed, &t) == NvVbiosTableStatus::Ok && t.entry_count == 3 && t.output_header_length == 0x0c);
  NvVbiosIedOutput o;
  CHECK(read_ied_output(rom, t, 1, &o) == NvVbiosTableStatus::Absent);
  CHECK(read_ied_output(rom, t, 3, &o) == NvVbiosTableStatus::Absent);
  const NvVbiosDcbOutput dcb = tmds_output();
  CHECK(find_ied_output(rom, t, dcb.hasht(), dcb.hashm(0x40), NvVbiosKeyMatch::Post, &o) == NvVbiosTableStatus::Ok);
  CHECK(o.index == 2 && o.address == 0x540 && o.driver_skip() && o.manual_power_control() && o.config_count == 2);
  CHECK(o.script[0] == 0x600 && o.script[1] == 0x610 && o.script[2] == 0x620);
  CHECK(find_ied_output(rom, t, dcb.hasht(), dcb_hashm_for_head(dcb, 1), NvVbiosKeyMatch::ModeSet, &o) == NvVbiosTableStatus::Absent);

  CHECK(find_ied_output(rom, t, 0x0002, 0x0141, NvVbiosKeyMatch::ModeSet, &o) == NvVbiosTableStatus::Ok);
  NvVbiosIedConfig c;
  CHECK(find_ied_config(rom, t, o, kOrProtocolTmdsA, 0, &c) == NvVbiosTableStatus::Ok && c.index == 0 && c.clock_list[0] == 0x700);
  CHECK(find_ied_config(rom, t, o, kOrProtocolTmdsDual, ied_wanted_flags(3, false), &c) == NvVbiosTableStatus::Ok && c.index == 1);
  CHECK(find_ied_config(rom, t, o, kOrProtocolTmdsB, 0, &c) == NvVbiosTableStatus::Absent);
  CHECK(find_ied_config(rom, t, o, kOrProtocolLvds, ied_wanted_flags(1, true), &c) == NvVbiosTableStatus::Absent);
  CHECK(ied_wanted_flags(3, true) == 3 && ied_wanted_flags(1, false) == 0);

  uint16_t script = 0;
  CHECK(ied_clock_script(rom, 0x700, 200000, &script) == NvVbiosTableStatus::Ok && script == 0x800);
  CHECK(ied_clock_script(rom, 0x700, 165000, &script) == NvVbiosTableStatus::Ok && script == 0x810);   // strictly below
  CHECK(ied_clock_script(rom, 0x700, 165001, &script) == NvVbiosTableStatus::Ok && script == 0x800);
  CHECK(ied_clock_script(rom, 0x700, 50000, &script) == NvVbiosTableStatus::Ok && script == 0x820);
  CHECK(ied_clock_script(rom, 0x700, 0, &script) == NvVbiosTableStatus::Absent);
  CHECK(ied_clock_script(rom, 0x720, 50000, &script) == NvVbiosTableStatus::Absent);   // null script
  CHECK(ied_clock_script(rom, 0, 50000, &script) == NvVbiosTableStatus::Absent);

  // Version 0x20: every mask gets 0x00c0; a short output header has no script 2.
  VbiosBuilder b20 = base_rom();
  build_ied(b20, 0x20, 0x0a);
  NvVbiosRom rom20;
  CHECK(open_rom(b20, &rom20));
  CHECK(parse_ied_table(rom20, kIed, &t) == NvVbiosTableStatus::Ok);
  CHECK(read_ied_output(rom20, t, 2, &o) == NvVbiosTableStatus::Ok && o.mask == 0x01c1 && o.script[2] == 0);
  NvVbiosDcbOutput link_b = tmds_output();
  link_b.link = 2;
  CHECK(find_ied_output(rom20, t, link_b.hasht(), dcb_hashm_for_head(link_b, 0), NvVbiosKeyMatch::ModeSet, &o) ==
        NvVbiosTableStatus::Ok);

  // Bad headers.
  VbiosBuilder bad = base_rom();
  bad.bytes(kIed, {0x23, 5, 2, 1, 0x0c});
  NvVbiosRom bad_rom;
  CHECK(open_rom(bad, &bad_rom));
  CHECK(parse_ied_table(bad_rom, kIed, &t) == NvVbiosTableStatus::UnknownVersion);
  bad.bytes(kIed, {0x21, 5, 2, 1, 0x09});
  CHECK(open_rom(bad, &bad_rom) && parse_ied_table(bad_rom, kIed, &t) == NvVbiosTableStatus::Invalid);
  CHECK(parse_ied_table(bad_rom, 0, &t) == NvVbiosTableStatus::Absent);
}

void test_sor_and_steps() {
  uint32_t a = 0;
  CHECK(!sor_control_register(0x40, 0, false, &a));
  CHECK(sor_control_register(0x50, 1, false, &a) && a == 0x610b78);
  CHECK(sor_control_register(0x50, 1, true, &a) && a == 0x610b7c);
  CHECK(sor_control_register(0x94, 2, false, &a) && a == 0x6107a4);
  CHECK(sor_control_register(0xa3, 0, true, &a) && a == 0x610798);
  CHECK(sor_control_register(0xd9, 1, false, &a) && a == 0x660220);
  CHECK(sor_control_register(0x134, 3, true, &a) && a == 0x640260);
  CHECK(sor_control_register(0x162, 1, false, &a) && a == 0x680320);
  CHECK(sor_control_register(0x192, 1, true, &a) && a == 0x688320);
  CHECK(!sor_control_register(0x192, 8, true, &a));
  RegisterModel bar0("bar0", 0x1000000);
  bar0.poke(0x680320, 0x00000801);
  uint8_t protocol = 0;
  CHECK(read_or_protocol(bar0, 0x162, 1, false, &protocol) && protocol == kOrProtocolDpA);

  CHECK(ied_step(NvVbiosIedMoment::AfterPost).kind == NvVbiosIedStep::Kind::Script && ied_step(NvVbiosIedMoment::AfterPost).which == 0);
  CHECK(ied_step(NvVbiosIedMoment::Supervisor1).which == 1 && ied_step(NvVbiosIedMoment::Supervisor2_0).which == 2);
  CHECK(ied_step(NvVbiosIedMoment::Supervisor2_1).kind == NvVbiosIedStep::Kind::None);
  CHECK(ied_step(NvVbiosIedMoment::Supervisor2_2).kind == NvVbiosIedStep::Kind::ClockList &&
        ied_step(NvVbiosIedMoment::Supervisor2_2).which == 0);
  CHECK(ied_step(NvVbiosIedMoment::Supervisor3).kind == NvVbiosIedStep::Kind::ClockList && ied_step(NvVbiosIedMoment::Supervisor3).which == 1);

  NvVbiosDcbOutput o = tmds_output();
  o.or_mask = 0x4;
  o.link = 2;
  uint8_t or_index = 0, link = 0;
  CHECK(ied_post_arguments(o, &or_index, &link) && or_index == 2 && link == 2);   // the link mask, not nouveau's 0/1
  o.or_mask = 0;
  CHECK(!ied_post_arguments(o, &or_index, &link));
}

constexpr uint32_t kDp = 0x900;

// Version 0x40/0x41: one output at 0xa00, two level tables of 40 entries {pc, dc, pe, tx}.
VbiosBuilder dp40(uint8_t version, uint8_t output_length) {
  VbiosBuilder b = base_rom();
  b.bytes(kDp, {version, 9, 2, 1, output_length, 2, 4, 40, 0x04});
  b.u16(kDp + 9, 0xa00);
  const uint32_t levels = kDp + 9 + 2;
  for (uint32_t i = 0; i < 80; ++i) {
    b.bytes(levels + 4 * i, {static_cast<uint8_t>(i), static_cast<uint8_t>(0x10 + i), static_cast<uint8_t>(0x20 + i),
                             static_cast<uint8_t>(i & 3)});
  }
  b.u32(0xa00, 0x0141u << 16 | 0x0006);
  b.u8(0xa04, 0x13);
  b.u16(0xa05, 0xc80);
  b.u16(0xa07, 0xc90);
  b.u16(0xa09, 0xb00);
  b.u16(0xa0b, 0xca0);
  b.u16(0xa0d, 0xcb0);
  b.u16(0xa0f, 0xcc0);
  b.u8(0xa11, 1);
  // Link-compare list in the 0x30 form, highest first.
  b.bytes(0xb00, {0x14});
  b.u16(0xb01, 0xc00);
  b.bytes(0xb03, {0x0a});
  b.u16(0xb04, 0xc10);
  b.bytes(0xb06, {0x06});
  b.u16(0xb07, 0xc20);
  b.bytes(0xb09, {0x05});
  b.u16(0xb0a, 0xc30);
  return b;
}

void test_dp40() {
  VbiosBuilder b = dp40(0x41, 0x13);
  NvVbiosRom rom;
  CHECK(open_rom(b, &rom));
  NvVbiosDpTable t;
  CHECK(parse_dp_table(rom, kDp, &t) == NvVbiosTableStatus::Ok);
  CHECK(t.version == 0x41 && t.level_tables == 2 && t.level_length == 4 && t.levels_per_table == 40 && t.has_flags && t.mst_supported());
  CHECK(!t.has_regular_swing);
  NvVbiosDpOutput o;
  NvVbiosDcbOutput dcb = tmds_output();
  dcb.type = kDcbOutputDp;
  CHECK(find_dp_output(rom, t, dcb.hasht(), dcb_hashm_for_head(dcb, 0), NvVbiosKeyMatch::ModeSet, &o) == NvVbiosTableStatus::Ok);
  CHECK(o.type == 0x0006 && o.mask == 0x0141 && o.sppll0() && o.sppll1() && (o.flags & 0x10) != 0);
  CHECK(o.script[0] == 0xc80 && o.script[1] == 0xc90 && o.script[2] == 0xca0 && o.script[3] == 0xcb0 && o.script[4] == 0xcc0);
  CHECK(o.link_list == 0xb00 && o.has_selector && o.selector == 1);

  uint16_t script = 0;
  CHECK(dp_link_script(rom, 0xb00, true, 0x1e, &script) == NvVbiosTableStatus::Ok && script == 0xc00);
  CHECK(dp_link_script(rom, 0xb00, true, 0x14, &script) == NvVbiosTableStatus::Ok && script == 0xc00);
  CHECK(dp_link_script(rom, 0xb00, true, 0x0a, &script) == NvVbiosTableStatus::Ok && script == 0xc10);
  CHECK(dp_link_script(rom, 0xb00, true, 0x06, &script) == NvVbiosTableStatus::Ok && script == 0xc20);
  CHECK(dp_link_script(rom, 0xb00, true, 0x05, &script) == NvVbiosTableStatus::Ok && script == 0xc30);
  CHECK(dp_link_script(rom, 0xb00, true, 0x04, &script) == NvVbiosTableStatus::Absent);   // only 4 entries are looked at, none fits
  CHECK(dp_link_script(rom, 0, true, 0x14, &script) == NvVbiosTableStatus::Absent);

  // Script order.
  NvVbiosDpScripts s = dp_scripts_before_training(o, 0x134, true);
  CHECK(s.count == 2 && s.scripts[0] == 0xca0 && s.scripts[1] == 0xc80);
  s = dp_scripts_before_training(o, 0x134, false);
  CHECK(s.count == 2 && s.scripts[0] == 0xcb0);
  s = dp_scripts_before_training(o, 0x172, false);
  CHECK(s.count == 1 && s.scripts[0] == 0xcb0);
  CHECK(dp_scripts_for_link(rom, t, o, 0x134, 0x0a, &s) == NvVbiosTableStatus::Ok && s.count == 1 && s.scripts[0] == 0xc10);
  // GA100+: script 0 is a link-compare list of its own.
  b.u16(0xa05, 0xb20);
  b.bytes(0xb20, {0x0a});
  b.u16(0xb21, 0xd00);
  b.bytes(0xb23, {0x06});
  b.u16(0xb24, 0xd10);
  CHECK(open_rom(b, &rom) && read_dp_output(rom, t, 0, &o) == NvVbiosTableStatus::Ok);
  CHECK(dp_scripts_for_link(rom, t, o, 0x172, 0x14, &s) == NvVbiosTableStatus::Ok && s.count == 2 && s.scripts[0] == 0xd00 &&
        s.scripts[1] == 0xc00);

  // Drive levels: index pc x 10 + vsoff[vs] + pe + selector x 40.
  NvVbiosDpLevel level;
  CHECK(dp_drive_level(rom, t, o, dp_clamp_request(1, 1, 0), &level) == NvVbiosTableStatus::Ok && level.index == 45 &&
        level.drive_current == 0x10 + 45 && level.pre_emphasis == 0x20 + 45 && level.post_cursor == 45 && level.tx_power_up == 1);
  CHECK(dp_drive_level(rom, t, o, dp_clamp_request(0, 3, 3), &level) == NvVbiosTableStatus::Ok && level.index == 40 + 30 + 3);
  CHECK(dp_drive_level(rom, t, o, dp_clamp_request(2, 1, 1), &level) == NvVbiosTableStatus::Ok && level.index == 40 + 10 + 7 + 1);
  NvVbiosDpLaneRequest raw{3, 3, 0};
  CHECK(dp_drive_level(rom, t, o, raw, &level) == NvVbiosTableStatus::Invalid);
  // A header of less than 0x12 for the output: no selector.
  VbiosBuilder short_header = dp40(0x40, 0x11);
  NvVbiosRom rom2;
  CHECK(open_rom(short_header, &rom2) && parse_dp_table(rom2, kDp, &t) == NvVbiosTableStatus::Ok &&
        read_dp_output(rom2, t, 0, &o) == NvVbiosTableStatus::Ok && !o.has_selector);
  CHECK(dp_drive_level(rom2, t, o, dp_clamp_request(1, 1, 0), &level) == NvVbiosTableStatus::Ok && level.index == 5);
}

void test_dp42_30_20() {
  {
    VbiosBuilder b = base_rom();
    b.bytes(kDp, {0x42, 13, 2, 1, 0x13, 3, 3, 10, 0x00});
    b.u16(kDp + 9, 0x1234);
    b.u16(kDp + 11, 0x0567);
    b.u16(kDp + 13, 0xa00);
    for (uint32_t i = 0; i < 30; ++i) {
      b.bytes(kDp + 15 + 3 * i, {static_cast<uint8_t>(0x40 + i), static_cast<uint8_t>(0x60 + i), static_cast<uint8_t>(i % 5)});
    }
    b.u32(0xa00, 0x0141u << 16 | 0x0006);
    b.u8(0xa11, 2);
    NvVbiosRom rom;
    NvVbiosDpTable t;
    NvVbiosDpOutput o;
    CHECK(open_rom(b, &rom) && parse_dp_table(rom, kDp, &t) == NvVbiosTableStatus::Ok);
    CHECK(t.has_regular_swing && t.regular_swing == 0x1234 && t.has_low_swing && t.low_swing == 0x0567 && !t.mst_supported());
    CHECK(read_dp_output(rom, t, 0, &o) == NvVbiosTableStatus::Ok && o.selector == 2);
    NvVbiosDpLevel level;
    CHECK(dp_drive_level(rom, t, o, dp_clamp_request(2, 0, 0), &level) == NvVbiosTableStatus::Ok && level.index == 27 &&
          level.drive_current == 0x40 + 27 && level.pre_emphasis == 0x60 + 27 && level.tx_power_up == 27 % 5);
    CHECK(dp_drive_level(rom, t, o, dp_clamp_request(2, 0, 1), &level) == NvVbiosTableStatus::Invalid);   // beyond 30 entries
  }
  {
    // Version 0x30: the level entries follow the output entry; 3-byte link-compare entries.
    VbiosBuilder b = base_rom();
    b.bytes(kDp, {0x30, 6, 2, 1, 0x12, 4});
    b.u16(kDp + 6, 0xa00);
    b.u16(0xa00, 0x0006);
    b.u16(0xa02, 0x0141);
    b.bytes(0xa04, {10, 0x01});
    b.u16(0xa06, 0xc80);
    b.u16(0xa08, 0xc90);
    b.u16(0xa0a, 0xb00);
    b.u16(0xa0c, 0xca0);
    b.u16(0xa0e, 0xcb0);
    b.u16(0xa10, 0xcc0);
    for (uint32_t i = 0; i < 10; ++i) b.bytes(0xa12 + 4 * i, {0, static_cast<uint8_t>(0x30 + i), static_cast<uint8_t>(i), 2});
    b.bytes(0xb00, {0x0a});
    b.u16(0xb01, 0xc10);
    NvVbiosRom rom;
    NvVbiosDpTable t;
    NvVbiosDpOutput o;
    CHECK(open_rom(b, &rom) && parse_dp_table(rom, kDp, &t) == NvVbiosTableStatus::Ok && t.level_length == 4);
    CHECK(read_dp_output(rom, t, 0, &o) == NvVbiosTableStatus::Ok && o.level_count == 10 && o.script[4] == 0xcc0 && o.sppll0());
    NvVbiosDpLevel level;
    CHECK(dp_drive_level(rom, t, o, dp_clamp_request(3, 0, 0), &level) == NvVbiosTableStatus::Ok && level.index == 9 &&
          level.drive_current == 0x39);
    CHECK(dp_drive_level(rom, t, o, dp_clamp_request(0, 0, 1), &level) == NvVbiosTableStatus::Invalid);
    NvVbiosDpScripts s;
    CHECK(dp_scripts_for_link(rom, t, o, 0xe4, 0x14, &s) == NvVbiosTableStatus::Ok && s.scripts[0] == 0xc10);
  }
  {
    // Version 0x20: mask | 0x00c0, 4-byte link entries in 10 kHz, level entries searched by (vs, pe).
    VbiosBuilder b = base_rom();
    b.bytes(kDp, {0x20, 6, 2, 1, 0x0c, 5});
    b.u16(kDp + 6, 0xa00);
    b.u16(0xa00, 0x0006);
    b.u16(0xa02, 0x0101);
    b.bytes(0xa04, {3, 0x02});
    b.u16(0xa06, 0xc80);
    b.u16(0xa08, 0xc90);
    b.u16(0xa0a, 0xb00);
    b.bytes(0xa0c, {0, 0, 0x11, 0x00, 2});
    b.bytes(0xa11, {1, 1, 0x20, 0x06, 4});
    b.bytes(0xa16, {0, 3, 0x22, 0x11, 4});
    b.u16(0xb00, 27000);   // HBR (bw 0x0a x 2700)
    b.u16(0xb02, 0xc10);
    b.u16(0xb04, 16200);
    b.u16(0xb06, 0xc20);
    NvVbiosRom rom;
    NvVbiosDpTable t;
    NvVbiosDpOutput o;
    CHECK(open_rom(b, &rom) && parse_dp_table(rom, kDp, &t) == NvVbiosTableStatus::Ok);
    CHECK(read_dp_output(rom, t, 0, &o) == NvVbiosTableStatus::Ok && o.mask == 0x01c1 && o.link_list == 0xb00 && o.script[2] == 0);
    uint16_t script = 0;
    CHECK(dp_link_script(rom, 0xb00, false, 0x0a, &script) == NvVbiosTableStatus::Ok && script == 0xc10);
    CHECK(dp_link_script(rom, 0xb00, false, 0x06, &script) == NvVbiosTableStatus::Ok && script == 0xc20);
    NvVbiosDpLevel level;
    CHECK(dp_drive_level(rom, t, o, dp_clamp_request(1, 1, 0), &level) == NvVbiosTableStatus::Ok && level.index == 1 &&
          level.drive_current == 0x20 && level.pre_emphasis == 0x06 && level.tx_power_up == 4);
    CHECK(dp_drive_level(rom, t, o, dp_clamp_request(2, 0, 0), &level) == NvVbiosTableStatus::Absent);
    b.u8(kDp, 0x43);
    CHECK(open_rom(b, &rom) && parse_dp_table(rom, kDp, &t) == NvVbiosTableStatus::UnknownVersion);
  }
}

void test_training_rules() {
  CHECK(!dp_source_supports_tps3(0xc8) && dp_source_supports_tps3(0xd0) && !dp_source_supports_tps4(0x10b) &&
        dp_source_supports_tps4(0x110));
  uint8_t lanes = 0xc4, spread = 0x81;
  dp_gate_training_patterns(0xa3, &lanes, &spread);
  CHECK(lanes == 0x84 && spread == 0x01);
  lanes = 0xc4, spread = 0x81;
  dp_gate_training_patterns(0xe4, &lanes, &spread);
  CHECK(lanes == 0xc4 && spread == 0x01);
  lanes = 0xc4, spread = 0x81;
  dp_gate_training_patterns(0x134, &lanes, &spread);
  CHECK(lanes == 0xc4 && spread == 0x81);

  NvVbiosDpLaneRequest r = dp_clamp_request(1, 1, 5);
  CHECK(r.post_cursor2 == 3 && r.max_post_cursor2 && r.voltage_swing == 1 && r.pre_emphasis == 1 && !r.max_swing);
  r = dp_clamp_request(2, 3, 0);
  CHECK(r.pre_emphasis == 3 && r.voltage_swing == 0 && r.max_pre_emphasis && r.max_swing);
  r = dp_clamp_request(3, 1, 0);
  CHECK(r.voltage_swing == 2 && r.pre_emphasis == 1 && r.max_swing && !r.max_pre_emphasis);
  r = dp_clamp_request(0, 0, 2);
  CHECK(!r.max_swing && !r.max_post_cursor2 && r.post_cursor2 == 2);
}

void test_dac_load() {
  VbiosBuilder b = base_rom();
  b.bytes(0xe00, {0x10, 2});
  b.u32(0xe02, 0x000001aa);
  b.u32(0xe06, 0x000002bb);
  b.bytes(0xe20, {0x10, 4, 4, 2});
  b.u32(0xe24, 0x12345);
  NvVbiosRom rom;
  CHECK(open_rom(b, &rom));
  NvVbiosDacLoad d;
  CHECK(read_dac_load(rom, 0xe00, 0xe20, 0x60, &d) == NvVbiosTableStatus::Ok && d.dac_value == 0x345 && d.from_a_table &&
        d.tv_dac_value == 0x2bb);
  CHECK(read_dac_load(rom, 0xe00, 0xe20, 0x5f, &d) == NvVbiosTableStatus::Ok && d.dac_value == 0x1aa && !d.from_a_table);
  b.u8(0xe23, 3);   // not exactly 2 entries: the 'A' table is ignored
  CHECK(open_rom(b, &rom) && read_dac_load(rom, 0xe00, 0xe20, 0x70, &d) == NvVbiosTableStatus::Ok && !d.from_a_table);
  CHECK(read_dac_load(rom, 0, 0xe20, 0x70, &d) == NvVbiosTableStatus::Absent);
  b.u8(0xe00, 0x20);
  CHECK(open_rom(b, &rom) && read_dac_load(rom, 0xe00, 0, 0x70, &d) == NvVbiosTableStatus::UnknownVersion);
  b.u8(0xe00, 0x00);
  CHECK(open_rom(b, &rom) && read_dac_load(rom, 0xe00, 0, 0x70, &d) == NvVbiosTableStatus::Ok && d.dac_value == 0x1aa);
}

// Every parser on every prefix and every single-bit flip of the IED and DP areas: never a crash, and a status for each.
void exercise(const NvVbiosRom& rom) {
  NvVbiosIedTable it;
  if (parse_ied_table(rom, kIed, &it) == NvVbiosTableStatus::Ok) {
    for (uint32_t i = 0; i < it.entry_count; ++i) {
      NvVbiosIedOutput o;
      if (read_ied_output(rom, it, static_cast<uint8_t>(i), &o) != NvVbiosTableStatus::Ok) continue;
      for (uint32_t c = 0; c < o.config_count && c < 8; ++c) {
        NvVbiosIedConfig cfg;
        if (read_ied_config(rom, it, o, static_cast<uint8_t>(c), &cfg) == NvVbiosTableStatus::Ok) {
          uint16_t s = 0;
          (void)ied_clock_script(rom, cfg.clock_list[0], 120000, &s);
        }
      }
    }
  }
  NvVbiosDpTable dt;
  if (parse_dp_table(rom, kDp, &dt) == NvVbiosTableStatus::Ok) {
    for (uint32_t i = 0; i < dt.entry_count; ++i) {
      NvVbiosDpOutput o;
      if (read_dp_output(rom, dt, static_cast<uint8_t>(i), &o) != NvVbiosTableStatus::Ok) continue;
      NvVbiosDpScripts s;
      (void)dp_scripts_for_link(rom, dt, o, 0x172, 0x14, &s);
      NvVbiosDpLevel level;
      const NvVbiosTableStatus status = dp_drive_level(rom, dt, o, dp_clamp_request(1, 1, 1), &level);
      CHECK(status != NvVbiosTableStatus::Ok || level.index < 256u * 256u);
    }
  }
}

void test_truncation_and_flips() {
  VbiosBuilder b = dp40(0x41, 0x13);
  build_ied(b, 0x21, 0x0c);
  for (size_t n = 0; n <= 0xc00; n += 3) {
    std::vector<uint8_t> cut(b.rom.begin(), b.rom.begin() + static_cast<long>(n < b.rom.size() ? n : b.rom.size()));
    NvVbiosRom rom;
    if (rom.open(ConstByteView(cut.data(), cut.size())) == NvVbiosRomStatus::Ok) exercise(rom);
  }
  const uint32_t areas[][2] = {{kIed, 12}, {0x500, 0x20}, {0x540, 0x30}, {0x700, 12}, {kDp, 16}, {0xa00, 0x14}, {0xb00, 12}};
  for (const auto& area : areas) {
    for (uint32_t byte = area[0]; byte < area[0] + area[1]; ++byte) {
      for (int bit = 0; bit < 8; ++bit) {
        std::vector<uint8_t> f = b.rom;
        f[byte] ^= static_cast<uint8_t>(1u << bit);
        NvVbiosRom rom;
        if (rom.open(ConstByteView(f.data(), f.size())) == NvVbiosRomStatus::Ok) exercise(rom);
      }
    }
  }
}

}  // namespace

int main() {
  test_keys();
  test_ied();
  test_sor_and_steps();
  test_dp40();
  test_dp42_30_20();
  test_training_rules();
  test_dac_load();
  test_truncation_and_flips();
  if (g_failed != 0) {
    printf("NvVbiosDisplayTablesTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("NvVbiosDisplayTablesTest: all passed\n");
  return 0;
}
