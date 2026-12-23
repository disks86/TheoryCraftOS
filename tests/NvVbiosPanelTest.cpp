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

// NvVbiosPanel: the flat-panel strap, the FP mode table of every version with its strap translation, the LVDS table (0x0a, 0x30,
// 0x40) by strap and by EDID, the LVDS operation sequence (init once, skip repeats, reset before panel on, panel off before reset,
// head select, SEL_CLK binding kept, the off delay), the TMDS clock scripts (BIT and BMP forms), and the outputs made up without a DCB
// (docs/Hardware/Nvidia/VideoBios.md sections 6, 11 and 14). Truncation and bit flips for every parser.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvVbiosBar0.hpp"
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPanel.hpp"

using namespace hardware::nv_vbios;
using drivertest::FakeDriverTime;
using nvvbiostest::FakeBar0;
using nvvbiostest::VbiosBuilder;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kBmpAt = 0x100;

// A PC-AT image with a BMP of the given version; fields are set by the test.
VbiosBuilder bmp_rom(uint8_t major, uint8_t minor) {
  VbiosBuilder b(0x2000);
  b.image(0, 16, kImageTypePcAt, true);
  b.bmp(kBmpAt, major, minor);
  return b;
}

struct Opened {
  NvVbiosRom rom;
  NvVbiosBmp bmp;
  bool ok = false;
};
void open(const VbiosBuilder& b, Opened* o) {
  o->ok = o->rom.open(b.view()) == NvVbiosRomStatus::Ok && o->bmp.open(o->rom) == NvVbiosBmpStatus::Ok;
}

class Runner final : public INvVbiosScriptRunner {
 public:
  explicit Runner(FakeBar0& bar0) : bar0_(bar0) {}
  struct Call {
    bool sub;
    uint16_t number;
    int head;
  };
  std::vector<Call> calls;
  bool fail = false;
  bool run_sub(uint8_t index, const NvVbiosDcbOutput&, int head) override {
    calls.push_back({true, index, head});
    bar0_.write32(kSelClk, 0);           // a script that clobbers the binding bits
    bar0_.write32(kPbusPowerCtrl2, 1);
    return !fail;
  }
  bool run_script(uint16_t script, const NvVbiosDcbOutput&, int head) override {
    calls.push_back({false, script, head});
    bar0_.write32(kSelClk, 0);
    return !fail;
  }

 private:
  FakeBar0& bar0_;
};

NvVbiosDcbOutput lvds_output(uint8_t or_mask) {
  NvVbiosDcbOutput o;
  o.type = kDcbOutputLvds;
  o.or_mask = or_mask;
  o.heads = 3;
  return o;
}

void test_strap() {
  {
    VbiosBuilder b = bmp_rom(4, 1);
    b.u8(0x48, 0x04);
    Opened o;
    open(b, &o);
    CHECK(o.ok);
    FakeBar0 bar0;
    NvVbiosVga vga(bar0, 0x17);
    bar0.set_crtc(0x58, 0x3a);
    CHECK(read_fp_strap(bar0, vga, 0x17, o.rom, &o.bmp) == 0x0a && bar0.crtc(0x57) == 0x0f);
    b.u8(0x48, 0x00);
    open(b, &o);
    bar0.poke(0x101000, 0x0b0c0000);
    CHECK(read_fp_strap(bar0, vga, 0x17, o.rom, &o.bmp) == 0x0c);
    CHECK(read_fp_strap(bar0, vga, 0x84, o.rom, nullptr) == 0x0b);
    bar0.poke(0x001800, 0x15);
    CHECK(read_fp_strap(bar0, vga, 0x117, o.rom, nullptr) == 0x05);
    bar0.set_crtc(0x4b, 0x40);
    CHECK(legacy_mobile_flag(vga, 4, 0) && !legacy_mobile_flag(vga, 5, 0) && legacy_mobile_flag(vga, 5, 0x10));
  }
}

// One 0x20 FP mode record at `start` (the record base after the -7 adjust).
void put_mode(VbiosBuilder& b, uint32_t start, uint16_t clock, uint16_t h, uint16_t v, uint8_t flags) {
  b.u16(start + 7, clock);
  b.u16(start + 11, static_cast<uint16_t>(h - 1));
  b.u16(start + 17, static_cast<uint16_t>(h + 47));
  b.u16(start + 19, static_cast<uint16_t>(h + 79));
  b.u16(start + 21, static_cast<uint16_t>(h + 159));
  b.u16(start + 25, static_cast<uint16_t>(v - 1));
  b.u16(start + 31, static_cast<uint16_t>(v + 2));
  b.u16(start + 33, static_cast<uint16_t>(v + 8));
  b.u16(start + 35, static_cast<uint16_t>(v + 22));
  b.u8(start + 37, flags);
}

constexpr uint32_t kFp = 0x600, kXlat = 0x5f0, kLvds = 0x800;

VbiosBuilder fp_rom() {
  VbiosBuilder b = bmp_rom(5, 0x27);
  b.u16(kBmpAt + 105, kFp);
  b.u16(kBmpAt + 107, kXlat);
  b.bytes(kFp, {0x20, 5, 40, 3, 0x30});
  for (uint32_t i = 0; i < 3; ++i) {
    put_mode(b, kFp + 5 + 40 * i - 7, static_cast<uint16_t>(6500 + 100 * i), static_cast<uint16_t>(1024 + 256 * i),
             static_cast<uint16_t>(768 + 256 * i), i == 1 ? 0x11 : 0x00);
  }
  for (uint32_t s = 0; s < 16; ++s) b.u8(kXlat + s, static_cast<uint8_t>(s % 3));
  b.u8(kXlat + 5, 0x0f);
  b.u8(kXlat + 6, 0x07);
  return b;
}

void test_fp_modes() {
  VbiosBuilder b = fp_rom();
  Opened o;
  open(b, &o);
  CHECK(o.ok);
  NvVbiosFpModeTable t;
  CHECK(parse_fp_mode_table(o.rom, o.bmp.info().fp_mode_table.value, &t) == NvVbiosTableStatus::Ok);
  CHECK(t.version == 0x20 && t.entry_count == 3 && t.record_length == 40 && t.min_front_porch == 0x30 && t.record_adjust == -7);
  NvVbiosFpXlat x;
  CHECK(fp_strap_translation(o.rom, &o.bmp, 0, &x) == NvVbiosTableStatus::Ok && x.address == kXlat && x.width == 1);
  uint8_t index = 0xff;
  bool no_ddc = false;
  CHECK(fp_record_index(o.rom, t, x, 4, &index, &no_ddc) == NvVbiosTableStatus::Ok && index == 1 && no_ddc);
  NvVbiosFpMode m;
  CHECK(read_fp_mode(o.rom, t, index, &m) == NvVbiosTableStatus::Ok);
  CHECK(m.pixel_khz == 66000 && m.hdisplay == 1280 && m.hsync_start == 1328 && m.hsync_end == 1360 && m.htotal == 1440);
  CHECK(m.vdisplay == 1024 && m.vsync_start == 1027 && m.vsync_end == 1033 && m.vtotal == 1047 && m.hsync_positive && m.vsync_positive);
  CHECK(read_fp_mode(o.rom, t, 0, &m) == NvVbiosTableStatus::Ok && m.hdisplay == 1024 && !m.hsync_positive);
  CHECK(read_fp_mode(o.rom, t, 3, &m) == NvVbiosTableStatus::Invalid);
  CHECK(fp_record_index(o.rom, t, x, 5, &index, &no_ddc) == NvVbiosTableStatus::Absent && no_ddc);    // translated 0xf: only the index
  CHECK(fp_record_index(o.rom, t, x, 0x0f, &index, &no_ddc) == NvVbiosTableStatus::Absent && no_ddc);  // strap 0xf, value 0
  b.u8(kXlat + 0x0f, 0x0f);
  open(b, &o);
  CHECK(fp_record_index(o.rom, t, x, 0x0f, &index, &no_ddc) == NvVbiosTableStatus::Absent && !no_ddc);  // both 0xf: DDC panel
  CHECK(fp_record_index(o.rom, t, x, 6, &index) == NvVbiosTableStatus::Invalid);                       // index past the count
  CHECK(fp_record_index(o.rom, t, x, 0x10, &index) == NvVbiosTableStatus::Invalid);

  // Versions 0x05 and 0x10: fixed records, adjust -1 / 0, no count (indexes up to 0x0e).
  b.u8(kFp, 0x10);
  open(b, &o);
  CHECK(parse_fp_mode_table(o.rom, kFp, &t) == NvVbiosTableStatus::Ok && t.record_length == 44 && t.header_length == 0 &&
        t.record_adjust == 0 && t.min_front_porch == 0x4b);
  put_mode(b, kFp + 44, 10800, 1280, 1024, 0x10);
  open(b, &o);
  CHECK(read_fp_mode(o.rom, t, 1, &m) == NvVbiosTableStatus::Ok && m.pixel_khz == 108000 && m.hsync_positive && !m.vsync_positive);
  b.u8(kFp, 0x05);
  put_mode(b, kFp + 42 - 1, 4000, 800, 600, 0);
  open(b, &o);
  CHECK(parse_fp_mode_table(o.rom, kFp, &t) == NvVbiosTableStatus::Ok && t.record_adjust == -1);
  CHECK(read_fp_mode(o.rom, t, 1, &m) == NvVbiosTableStatus::Ok && m.hdisplay == 800 && m.vdisplay == 600);
  CHECK(read_fp_mode(o.rom, t, 0x0f, &m) == NvVbiosTableStatus::Invalid);
  b.u8(kFp, 0x06);
  open(b, &o);
  CHECK(parse_fp_mode_table(o.rom, kFp, &t) == NvVbiosTableStatus::UnknownVersion);
  b.bytes(kFp, {0x20, 5, 0, 3, 0x30});
  open(b, &o);
  CHECK(parse_fp_mode_table(o.rom, kFp, &t) == NvVbiosTableStatus::Invalid);
  CHECK(parse_fp_mode_table(o.rom, 0, &t) == NvVbiosTableStatus::Absent);

  // An LVDS 0x40 table moves the translation into its records (byte 1 of each record).
  VbiosBuilder l = fp_rom();
  l.bytes(kLvds, {0x40, 7, 3, 0x0f, 0x05});
  l.u16(kLvds + 5, 11200);
  for (uint32_t s = 0; s < 16; ++s) l.bytes(kLvds + 7 + 3 * s, {0, static_cast<uint8_t>((s + 1) % 3), 0});
  open(l, &o);
  CHECK(fp_strap_translation(o.rom, &o.bmp, kLvds, &x) == NvVbiosTableStatus::Ok && x.address == kLvds + 8 && x.width == 3);
  CHECK(parse_fp_mode_table(o.rom, kFp, &t) == NvVbiosTableStatus::Ok);
  CHECK(fp_record_index(o.rom, t, x, 4, &index) == NvVbiosTableStatus::Ok && index == 2);
  // A 0x0a LVDS table keeps the BMP translation; no table anywhere: absent.
  l.bytes(kLvds, {0x0a, 7});
  open(l, &o);
  CHECK(fp_strap_translation(o.rom, &o.bmp, kLvds, &x) == NvVbiosTableStatus::Ok && x.address == kXlat);
  CHECK(fp_strap_translation(o.rom, nullptr, 0, &x) == NvVbiosTableStatus::Absent);
}

constexpr uint32_t kStrapXlat = 0x700;

VbiosBuilder lvds0a_rom(uint8_t record_length) {
  VbiosBuilder b = bmp_rom(5, 0x27);
  b.u16(kBmpAt + 119, kStrapXlat);
  b.u16(kBmpAt + 95, 0x0001);         // second pair of records for NV17 - NV28 EDID panels
  b.u16(kBmpAt + 156, 11200);         // dual link above 112 MHz
  for (uint32_t s = 0; s < 16; ++s) b.u8(kStrapXlat + s, static_cast<uint8_t>(s & 3));
  b.bytes(kLvds, {0x0a, record_length});
  for (uint32_t r = 0; r < 4; ++r) {
    const uint32_t at = kLvds + 2 + record_length * r;
    b.bytes(at, {static_cast<uint8_t>(r == 1 ? 0x1b : 0x04), static_cast<uint8_t>(10 + r), static_cast<uint8_t>(20 + r),
                 static_cast<uint8_t>(30 + r), static_cast<uint8_t>(40 + r), static_cast<uint8_t>(50 + r),
                 static_cast<uint8_t>(60 + r)});
    if (record_length >= 9) b.u16(at + 7, static_cast<uint16_t>(5 * r));
  }
  return b;
}

void test_lvds_tables() {
  VbiosBuilder b = lvds0a_rom(9);
  Opened o;
  open(b, &o);
  CHECK(o.ok);
  NvVbiosLvdsTable t;
  CHECK(parse_lvds_table(o.rom, kLvds, &o.bmp, &t) == NvVbiosTableStatus::Ok && t.version == 0x0a && t.header_length == 2 &&
        t.record_length == 9 && t.dual_link_khz == 112000 && !t.has_scripts && !t.has_strapless_mask);
  NvVbiosLvdsPanel p;
  CHECK(read_lvds_panel_strapped(o.rom, t, &o.bmp, 5, &p) == NvVbiosTableStatus::Ok && p.record_index == 1);
  CHECK(p.power_off_before_reset && p.reset_after_clock_change && !p.dual_link && p.link_c_increment && p.bpp24);
  CHECK(p.script_index[1] == 11 && p.script_index[6] == 61 && p.off_delay_ms == 5);
  CHECK(read_lvds_panel_strapped(o.rom, t, nullptr, 5, &p) == NvVbiosTableStatus::Invalid);
  CHECK(read_lvds_panel_strapped(o.rom, t, &o.bmp, 0x10, &p) == NvVbiosTableStatus::Invalid);
  // EDID panels: NV17 - NV24 pick the pair by +95 bit 0 and the record by the dual-link clock; NV31/NV34 by two clocks.
  CHECK(read_lvds_panel_edid(o.rom, t, &o.bmp, 0x17, 100000, 1, &p) == NvVbiosTableStatus::Ok && p.record_index == 2);
  CHECK(read_lvds_panel_edid(o.rom, t, &o.bmp, 0x18, 112000, 1, &p) == NvVbiosTableStatus::Ok && p.record_index == 3);
  CHECK(read_lvds_panel_edid(o.rom, t, nullptr, 0x18, 112000, 1, &p) == NvVbiosTableStatus::Ok && p.record_index == 1);
  CHECK(read_lvds_panel_edid(o.rom, t, &o.bmp, 0x25, 150000, 1, &p) == NvVbiosTableStatus::Ok && p.record_index == 0);
  CHECK(read_lvds_panel_edid(o.rom, t, &o.bmp, 0x31, 150000, 1, &p) == NvVbiosTableStatus::Ok && p.record_index == 3);
  CHECK(read_lvds_panel_edid(o.rom, t, &o.bmp, 0x34, 120000, 1, &p) == NvVbiosTableStatus::Ok && p.record_index == 2);
  CHECK(read_lvds_panel_edid(o.rom, t, &o.bmp, 0x34, 60000, 1, &p) == NvVbiosTableStatus::Ok && p.record_index == 0);
  CHECK(read_lvds_panel_edid(o.rom, t, &o.bmp, 0x36, 60000, 1, &p) == NvVbiosTableStatus::Invalid);
  // Records shorter than 9: no off delay. Shorter than 7: invalid table.
  VbiosBuilder s = lvds0a_rom(7);
  open(s, &o);
  CHECK(parse_lvds_table(o.rom, kLvds, &o.bmp, &t) == NvVbiosTableStatus::Ok);
  CHECK(read_lvds_panel_strapped(o.rom, t, &o.bmp, 1, &p) == NvVbiosTableStatus::Ok && p.off_delay_ms == 0);
  s.u8(kLvds + 1, 6);
  open(s, &o);
  CHECK(parse_lvds_table(o.rom, kLvds, &o.bmp, &t) == NvVbiosTableStatus::Invalid);
  CHECK(parse_lvds_table(o.rom, kLvds, nullptr, &t) == NvVbiosTableStatus::Invalid);
  s.u8(kLvds, 0x20);
  open(s, &o);
  CHECK(parse_lvds_table(o.rom, kLvds, &o.bmp, &t) == NvVbiosTableStatus::UnknownVersion);
  CHECK(parse_lvds_table(o.rom, 0, &o.bmp, &t) == NvVbiosTableStatus::Absent);

  // 0x30 needs a header of 0x1f; 0x40 of 7 (and has scripts only from 15, reset tables only from 31).
  VbiosBuilder v = bmp_rom(5, 0x27);
  v.bytes(kLvds, {0x30, 0x1e, 2, 0, 0x0a});
  open(v, &o);
  CHECK(parse_lvds_table(o.rom, kLvds, &o.bmp, &t) == NvVbiosTableStatus::Invalid);
  v.bytes(kLvds, {0x40, 0x0e, 2, 0, 0x0a});
  v.u16(kLvds + 5, 16500);
  v.bytes(kLvds + 0x0e, {0x03, 0x00});
  open(v, &o);
  CHECK(parse_lvds_table(o.rom, kLvds, &o.bmp, &t) == NvVbiosTableStatus::Ok && !t.has_scripts && !t.has_reset_tables &&
        t.dual_link_khz == 165000 && t.strapless_24bit == 0x0a);
  CHECK(read_lvds_panel_strapped(o.rom, t, &o.bmp, 0, &p) == NvVbiosTableStatus::Ok && p.dual_link && p.bpp24 &&
        p.power_off_before_reset && p.reset_after_clock_change && !p.link_c_increment);
  CHECK(read_lvds_panel_edid(o.rom, t, &o.bmp, 0x43, 170000, 1, &p) == NvVbiosTableStatus::Ok && p.dual_link && p.bpp24);
  CHECK(read_lvds_panel_edid(o.rom, t, &o.bmp, 0x43, 100000, 1, &p) == NvVbiosTableStatus::Ok && !p.dual_link && !p.bpp24);
  CHECK(read_lvds_panel_edid(o.rom, t, &o.bmp, 0x43, 100000, 4, &p) == NvVbiosTableStatus::Ok && !p.dual_link && !p.bpp24);
  CHECK(read_lvds_panel_edid(o.rom, t, &o.bmp, 0x43, 170000, 4, &p) == NvVbiosTableStatus::Ok && p.dual_link && p.bpp24);
  CHECK(read_lvds_panel_edid(o.rom, t, &o.bmp, 0x26, 170000, 1, &p) == NvVbiosTableStatus::Ok && !p.dual_link);
  v.u8(kLvds + 2, 0);
  open(v, &o);
  CHECK(parse_lvds_table(o.rom, kLvds, &o.bmp, &t) == NvVbiosTableStatus::Invalid);
}

void test_lvds_sequence_0a() {
  VbiosBuilder b = lvds0a_rom(9);
  Opened o;
  open(b, &o);
  NvVbiosLvdsTable t;
  NvVbiosLvdsPanel p;
  CHECK(parse_lvds_table(o.rom, kLvds, &o.bmp, &t) == NvVbiosTableStatus::Ok &&
        read_lvds_panel_strapped(o.rom, t, &o.bmp, 1, &p) == NvVbiosTableStatus::Ok);
  FakeBar0 bar0;
  NvVbiosVga vga(bar0, 0x34);
  FakeDriverTime time;
  Runner runner(bar0);
  bar0.poke(kSelClk, kSelClkHeadBinding | 0x3);
  NvVbiosLvds lvds(o.rom, t, p, bar0, vga, time, runner);
  const NvVbiosDcbOutput a = lvds_output(1), c = lvds_output(4);
  // Panel on from nothing: init, then panel off (before the reset), reset, panel on.
  CHECK(lvds.run(NvVbiosLvdsOp::PanelOn, a, 1, 70000) == NvVbiosPanelStatus::Ok);
  CHECK(runner.calls.size() == 4 && runner.calls[0].number == 11 && runner.calls[1].number == 61 && runner.calls[2].number == 21 &&
        runner.calls[3].number == 51 && runner.calls[0].sub && runner.calls[3].head == 1);
  CHECK(time.total_delay_us() == 5000);
  CHECK(bar0.crtc(0x44) == kVgaOwnerHeadB);
  CHECK((bar0.peek(kSelClk) & kSelClkHeadBinding) == kSelClkHeadBinding && bar0.peek(kPbusPowerCtrl2) == 0);
  // The same operation again does nothing; another one runs once.
  CHECK(lvds.run(NvVbiosLvdsOp::PanelOn, a, 1, 70000) == NvVbiosPanelStatus::Skipped && runner.calls.size() == 4);
  CHECK(lvds.run(NvVbiosLvdsOp::BacklightOff, a, 1, 70000) == NvVbiosPanelStatus::Ok && runner.calls.size() == 5 &&
        runner.calls[4].number == 41);
  // Head 0 has its own history; link C adds 1 to the INIT_SUB number.
  CHECK(lvds.run(NvVbiosLvdsOp::BacklightOn, c, 0, 70000) == NvVbiosPanelStatus::Ok && runner.calls.back().number == 32 &&
        runner.calls.back().head == 0 && bar0.crtc(0x44) == kVgaOwnerHeadA);
  // Init asked for runs once, not twice.
  lvds.reset_history();
  runner.calls.clear();
  CHECK(lvds.run(NvVbiosLvdsOp::Init, a, 0, 70000) == NvVbiosPanelStatus::Ok && runner.calls.size() == 1 && runner.calls[0].number == 11);
  // A failing script is reported; a bad head is refused.
  runner.fail = true;
  CHECK(lvds.run(NvVbiosLvdsOp::BacklightOn, a, 0, 70000) == NvVbiosPanelStatus::ScriptFailed);
  CHECK(lvds.run(NvVbiosLvdsOp::BacklightOn, a, 2, 70000) == NvVbiosPanelStatus::Invalid);
  CHECK(lvds.run(NvVbiosLvdsOp::BacklightOn, a, -1, 70000) == NvVbiosPanelStatus::Invalid);
}

void test_lvds_sequence_40() {
  VbiosBuilder b = bmp_rom(5, 0x27);
  b.bytes(kLvds, {0x40, 31, 2, 0, 0x00});
  b.u16(kLvds + 5, 16500);
  b.u16(kLvds + 7, 0xa00);    // panel on, set 0
  b.u16(kLvds + 9, 0xa10);    // panel on, set 1
  b.u16(kLvds + 11, 0xa20);   // panel off, set 0
  b.u16(kLvds + 13, 0xa30);
  b.u16(kLvds + 15, 0xb00);   // reset: set 0, single, 18 bpp
  b.u16(kLvds + 23, 0);       // set 1: no table
  b.u16(0xb00, 10000);
  b.u16(0xb02, 0xc00);
  b.u16(0xb04, 0);
  b.u16(0xb06, 0xc10);
  b.bytes(kLvds + 31, {0x00, 0x00});
  Opened o;
  open(b, &o);
  NvVbiosLvdsTable t;
  NvVbiosLvdsPanel p;
  CHECK(parse_lvds_table(o.rom, kLvds, &o.bmp, &t) == NvVbiosTableStatus::Ok && t.has_scripts && t.has_reset_tables);
  CHECK(read_lvds_panel_strapped(o.rom, t, &o.bmp, 0, &p) == NvVbiosTableStatus::Ok);
  FakeBar0 bar0;
  NvVbiosVga vga(bar0, 0x43);
  FakeDriverTime time;
  Runner runner(bar0);
  NvVbiosLvds lvds(o.rom, t, p, bar0, vga, time, runner);
  bool is_sub = true;
  uint8_t sub = 0;
  uint16_t script = 0;
  const NvVbiosDcbOutput a = lvds_output(1), c = lvds_output(4);
  CHECK(lvds.script_for(NvVbiosLvdsOp::Reset, a, 120000, &is_sub, &sub, &script) == NvVbiosPanelStatus::Ok && !is_sub && script == 0xc00);
  CHECK(lvds.script_for(NvVbiosLvdsOp::Reset, a, 90000, &is_sub, &sub, &script) == NvVbiosPanelStatus::Ok && script == 0xc10);
  CHECK(lvds.script_for(NvVbiosLvdsOp::Reset, c, 90000, &is_sub, &sub, &script) == NvVbiosPanelStatus::Ok && script == 0);
  CHECK(lvds.script_for(NvVbiosLvdsOp::Init, a, 90000, &is_sub, &sub, &script) == NvVbiosPanelStatus::Ok && script == 0);
  CHECK(lvds.script_for(static_cast<NvVbiosLvdsOp>(7), a, 90000, &is_sub, &sub, &script) == NvVbiosPanelStatus::Invalid);
  // No init for 0x40; panel on = off, reset, on.
  CHECK(lvds.run(NvVbiosLvdsOp::PanelOn, a, 0, 120000) == NvVbiosPanelStatus::Ok);
  CHECK(runner.calls.size() == 3 && runner.calls[0].number == 0xa20 && runner.calls[1].number == 0xc00 && runner.calls[2].number == 0xa00);
  CHECK(time.total_delay_us() == 0);
  // OR C: set 1 scripts, no reset table: the reset is skipped but the sequence still runs.
  runner.calls.clear();
  CHECK(lvds.run(NvVbiosLvdsOp::PanelOn, c, 1, 120000) == NvVbiosPanelStatus::Ok);
  CHECK(runner.calls.size() == 2 && runner.calls[0].number == 0xa30 && runner.calls[1].number == 0xa10);
  // A reset table without a terminator inside the image.
  b.u16(kLvds + 15, 0x1ffc);
  b.u16(0x1ffc, 0xffff);
  open(b, &o);
  NvVbiosLvds broken(o.rom, t, p, bar0, vga, time, runner);
  CHECK(broken.script_for(NvVbiosLvdsOp::Reset, a, 90000, &is_sub, &sub, &script) == NvVbiosPanelStatus::Truncated);
  CHECK(broken.run(NvVbiosLvdsOp::PanelOn, a, 0, 90000) == NvVbiosPanelStatus::Truncated);
}

constexpr uint32_t kTmds = 0x900;

void test_tmds() {
  VbiosBuilder b = bmp_rom(5, 0x27);
  b.bytes(kTmds, {0x11, 0, 0, 0, 0, 0, 0});
  b.u16(kTmds + 7, 0x980);
  b.u16(kTmds + 9, 0);
  b.u16(kTmds + 11, 0x9a0);
  b.u16(kTmds + 13, 0x9c0);
  b.u8(0x980, 0x71);
  b.u16(0x9a0, 16500);
  b.u16(0x9a2, 0xd00);
  b.u16(0x9a4, 0);
  b.u16(0x9a6, 0xd10);
  b.u16(0x9c0, 0);
  b.u16(0x9c2, 0);
  Opened o;
  open(b, &o);
  NvVbiosTmdsTable t;
  CHECK(parse_tmds_table(o.rom, kTmds, &t) == NvVbiosTableStatus::Ok && t.bit_records && t.clock_table[1] == 0x9c0);
  CHECK(tmds_scripts_empty(o.rom, t));
  NvVbiosTmdsScript s;
  CHECK(tmds_clock_script(o.rom, t, 1, 165000, &s) == NvVbiosTableStatus::Ok && !s.is_sub && s.script == 0xd00);
  CHECK(tmds_clock_script(o.rom, t, 1, 164990, &s) == NvVbiosTableStatus::Ok && s.script == 0xd10);
  CHECK(tmds_clock_script(o.rom, t, 2, 100000, &s) == NvVbiosTableStatus::Absent);   // a null script
  CHECK(tmds_clock_script(o.rom, t, 8, 100000, &s) == NvVbiosTableStatus::Invalid);
  CHECK(tmds_clock_script(o.rom, t, 0, 100000, &s) == NvVbiosTableStatus::Invalid);
  CHECK(tmds_scripts_apply(0x43, 0) && !tmds_scripts_apply(0x43, 1) && tmds_scripts_apply(0x11, 1) && tmds_scripts_apply(0x1a, 1) &&
        tmds_scripts_apply(0x20, 2) && !tmds_scripts_apply(0x17, 1));

  FakeBar0 bar0;
  NvVbiosVga vga(bar0, 0x43);
  Runner runner(bar0);
  NvVbiosDcbOutput out;
  out.type = kDcbOutputTmds;
  out.or_mask = 1;
  bar0.poke(kSelClk, 0x10000);
  NvVbiosTmdsResult r = run_tmds(o.rom, t, bar0, vga, runner, 0x43, out, 1, 170000);
  CHECK(r.status == NvVbiosPanelStatus::Ok && r.bind_dual_link && runner.calls.size() == 1 && runner.calls[0].number == 0xd00 &&
        bar0.crtc(0x44) == kVgaOwnerHeadB && bar0.peek(kSelClk) == 0x10000);
  r = run_tmds(o.rom, t, bar0, vga, runner, 0x43, out, 0, 100000);
  CHECK(r.status == NvVbiosPanelStatus::Ok && !r.bind_dual_link && runner.calls.back().number == 0xd10);
  out.location = 1;
  CHECK(run_tmds(o.rom, t, bar0, vga, runner, 0x43, out, 0, 100000).status == NvVbiosPanelStatus::Skipped);
  out.location = 0;
  out.or_mask = 2;
  CHECK(run_tmds(o.rom, t, bar0, vga, runner, 0x43, out, 0, 100000).status == NvVbiosPanelStatus::Skipped);
  out.or_mask = 1;
  runner.fail = true;
  CHECK(run_tmds(o.rom, t, bar0, vga, runner, 0x43, out, 0, 100000).status == NvVbiosPanelStatus::ScriptFailed);
  CHECK(run_tmds(o.rom, t, bar0, vga, runner, 0x43, out, 3, 100000).status == NvVbiosPanelStatus::Invalid);

  b.u8(0x980, 0x72);
  open(b, &o);
  CHECK(!tmds_scripts_empty(o.rom, t));
  b.u8(kTmds, 0x12);
  open(b, &o);
  CHECK(parse_tmds_table(o.rom, kTmds, &t) == NvVbiosTableStatus::UnknownVersion);
  CHECK(parse_tmds_table(o.rom, 0, &t) == NvVbiosTableStatus::Absent);

  // BMP form: 3-byte {clock, INIT_SUB} records.
  VbiosBuilder m = bmp_rom(5, 0x27);
  m.u16(kBmpAt + 89, 0x900);
  m.u16(kBmpAt + 91, 0);
  m.bytes(0x900, {0x98, 0x3a, 7, 0x00, 0x00, 9});
  open(m, &o);
  CHECK(tmds_table_from_bmp(o.bmp, &t) == NvVbiosTableStatus::Ok && !t.bit_records && t.clock_table[0] == 0x900);
  CHECK(tmds_clock_script(o.rom, t, 1, 160000, &s) == NvVbiosTableStatus::Ok && s.is_sub && s.sub == 7);
  CHECK(tmds_clock_script(o.rom, t, 1, 140000, &s) == NvVbiosTableStatus::Ok && s.is_sub && s.sub == 9);
  CHECK(tmds_clock_script(o.rom, t, 4, 140000, &s) == NvVbiosTableStatus::Absent);
  m.u16(kBmpAt + 89, 0);
  open(m, &o);
  CHECK(tmds_table_from_bmp(o.bmp, &t) == NvVbiosTableStatus::Absent);
  VbiosBuilder old = bmp_rom(4, 1);   // a BMP too short for the TMDS pointers
  open(old, &o);
  CHECK(tmds_table_from_bmp(o.bmp, &t) == NvVbiosTableStatus::Absent);
}

void test_made_up_outputs() {
  VbiosBuilder b = bmp_rom(5, 0x27);
  b.u8(kBmpAt + 54, 2);
  b.u8(kBmpAt + 55, 3);
  b.u8(kBmpAt + 56, 4);
  b.u16(kBmpAt + 89, 0x900);
  Opened o;
  open(b, &o);
  NvVbiosMadeUpOutputs m;
  CHECK(make_up_outputs(&o.bmp, false, true, false, false, &m) == NvVbiosTableStatus::Ok && m.count == 2);
  CHECK(m.outputs[0].type == kDcbOutputAnalog && m.outputs[0].or_mask == 2 && m.outputs[0].heads == 1 && m.outputs[0].i2c_index == 2);
  CHECK(m.outputs[1].type == kDcbOutputTmds && m.outputs[1].heads == 3 && m.outputs[1].i2c_index == 4 && m.outputs[1].location == 1);
  CHECK(make_up_outputs(&o.bmp, false, false, true, false, &m) == NvVbiosTableStatus::Ok && m.count == 2 &&
        m.outputs[1].type == kDcbOutputTv && m.outputs[1].heads == 1 && m.outputs[1].i2c_index == 3 && m.outputs[1].or_mask == 1);
  CHECK(make_up_outputs(&o.bmp, false, true, false, true, &m) == NvVbiosTableStatus::Ok && m.count == 2 &&
        m.outputs[0].type == kDcbOutputTmds && m.outputs[1].type == kDcbOutputAnalog && m.outputs[1].or_mask == 4);
  b.u16(kBmpAt + 89, 0);
  open(b, &o);
  CHECK(make_up_outputs(&o.bmp, false, true, false, false, &m) == NvVbiosTableStatus::Ok && m.count == 1);
  CHECK(make_up_outputs(&o.bmp, true, true, false, false, &m) == NvVbiosTableStatus::Invalid);
  CHECK(make_up_outputs(nullptr, false, true, false, false, &m) == NvVbiosTableStatus::Absent);
}

// Every parser over a prefix or a flipped image: a status, never a fault.
void exercise(const NvVbiosRom& rom, const NvVbiosBmp* bmp) {
  NvVbiosFpModeTable fp;
  NvVbiosFpXlat x;
  if (parse_fp_mode_table(rom, kFp, &fp) == NvVbiosTableStatus::Ok && fp_strap_translation(rom, bmp, kLvds, &x) == NvVbiosTableStatus::Ok) {
    for (uint8_t strap = 0; strap < 16; ++strap) {
      uint8_t index = 0;
      NvVbiosFpMode m;
      if (fp_record_index(rom, fp, x, strap, &index) == NvVbiosTableStatus::Ok) (void)read_fp_mode(rom, fp, index, &m);
    }
  }
  NvVbiosLvdsTable t;
  if (parse_lvds_table(rom, kLvds, bmp, &t) == NvVbiosTableStatus::Ok) {
    NvVbiosLvdsPanel p;
    for (uint8_t strap = 0; strap < 16; ++strap) (void)read_lvds_panel_strapped(rom, t, bmp, strap, &p);
    (void)read_lvds_panel_edid(rom, t, bmp, 0x34, 120000, 1, &p);
  }
  NvVbiosTmdsTable tm;
  if (parse_tmds_table(rom, kTmds, &tm) == NvVbiosTableStatus::Ok) {
    NvVbiosTmdsScript s;
    (void)tmds_scripts_empty(rom, tm);
    (void)tmds_clock_script(rom, tm, 1, 100000, &s);
    (void)tmds_clock_script(rom, tm, 2, 100000, &s);
  }
}

void test_truncation_and_flips() {
  VbiosBuilder b = fp_rom();
  b.bytes(kLvds, {0x40, 31, 3, 0, 0x05});
  b.u16(kLvds + 15, 0xb00);
  for (uint32_t s = 0; s < 16; ++s) b.bytes(kLvds + 31 + 3 * s, {0x01, static_cast<uint8_t>(s % 3), 0});
  b.bytes(kTmds, {0x11});
  b.u16(kTmds + 11, 0x9a0);
  b.u16(0x9a0, 0);
  b.u16(0x9a2, 0xd00);
  for (size_t n = 0; n <= 0xa00; n += 5) {
    std::vector<uint8_t> cut(b.rom.begin(), b.rom.begin() + static_cast<long>(n));
    NvVbiosRom rom;
    NvVbiosBmp bmp;
    if (rom.open(ConstByteView(cut.data(), cut.size())) != NvVbiosRomStatus::Ok) continue;
    exercise(rom, bmp.open(rom) == NvVbiosBmpStatus::Ok ? &bmp : nullptr);
  }
  const uint32_t areas[][2] = {{kBmpAt + 100, 24}, {kFp, 0x40}, {kXlat, 16}, {kLvds, 0x30}, {kTmds, 16}, {0x9a0, 4}};
  for (const auto& area : areas) {
    for (uint32_t byte = area[0]; byte < area[0] + area[1]; ++byte) {
      for (int bit = 0; bit < 8; ++bit) {
        std::vector<uint8_t> f = b.rom;
        f[byte] ^= static_cast<uint8_t>(1u << bit);
        NvVbiosRom rom;
        NvVbiosBmp bmp;
        if (rom.open(ConstByteView(f.data(), f.size())) != NvVbiosRomStatus::Ok) continue;
        exercise(rom, bmp.open(rom) == NvVbiosBmpStatus::Ok ? &bmp : nullptr);
      }
    }
  }
}

}  // namespace

int main() {
  test_strap();
  test_fp_modes();
  test_lvds_tables();
  test_lvds_sequence_0a();
  test_lvds_sequence_40();
  test_tmds();
  test_made_up_outputs();
  test_truncation_and_flips();
  if (g_failed != 0) {
    printf("NvVbiosPanelTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("NvVbiosPanelTest: all passed\n");
  return 0;
}
