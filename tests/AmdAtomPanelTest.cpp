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

// Host test of AmdAtomPanel (docs/Hardware/AMD/AtomBios.md 12.12, 12.13, 12.14 and lcd_info 2.1 of 12.16): DTD conversion with every misc
// flag, LVDS_Info crev 1-3 with absolute and relative record tables and every record type (fake EDID lengths 128 and n x 128, the empty
// 3-byte record, unknown types ending the walk), lcd_info 2.1, the backlight scratch, AnalogTV_Info crev 1 (PAL totals) and 2, TVEncoderControl
// through the interpreter, CompassionateData packing, TMDS_Info entries and the R300 register merge, and truncation / bit flips of the tables.
#include <stdio.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPanel.hpp"

using namespace hardware::amd_atom;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Bytes {
  std::vector<uint8_t> b;
  explicit Bytes(uint32_t size = 0) : b(size, 0) {}
  void u8(uint32_t at, uint8_t v) {
    if (b.size() <= at) b.resize(at + 1);
    b[at] = v;
  }
  void u16(uint32_t at, uint16_t v) { u8(at, lo(v)); u8(at + 1, hi(v)); }
};

// A DTD of 1280x800: clock 7110 x 10 kHz, H blank 160, V blank 23, sync offsets 48/3, widths 32/6, 261 x 163 mm, borders 1/2.
void put_dtd(Bytes& t, uint32_t at, uint16_t misc) {
  t.u16(at + 0x00, 7110);
  t.u16(at + 0x02, 1280);
  t.u16(at + 0x04, 160);
  t.u16(at + 0x06, 800);
  t.u16(at + 0x08, 23);
  t.u16(at + 0x0A, 48);
  t.u16(at + 0x0C, 32);
  t.u16(at + 0x0E, 3);
  t.u16(at + 0x10, 6);
  t.u16(at + 0x12, 261);
  t.u16(at + 0x14, 163);
  t.u8(at + 0x16, 1);
  t.u8(at + 0x17, 2);
  t.u16(at + 0x18, misc);
}
bool is_1280x800(const AtomMode& m) {
  return m.clock_khz == 71100 && m.hdisplay == 1280 && m.htotal == 1440 && m.hsync_start == 1328 && m.hsync_end == 1360 && m.vdisplay == 800 &&
         m.vtotal == 823 && m.vsync_start == 803 && m.vsync_end == 809 && m.h_border == 1 && m.v_border == 2;
}
std::vector<uint8_t> body(const Bytes& t) { return std::vector<uint8_t>(t.b.begin() + 4, t.b.end()); }

struct Rig {
  ImageBuilder builder;
  std::vector<uint8_t> bytes;
  AmdAtomImage image;
  FakeAtomHost host;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena{1u << 20};
  std::unique_ptr<AmdAtomInterpreter> interp;
  bool open() {
    bytes = builder.build();
    if (image.open(ConstByteView(bytes.data(), bytes.size())) != AtomError::None) return false;
    interp = std::make_unique<AmdAtomInterpreter>(image, host, time, arena);
    return interp->initialize(AmdAtomInterpreter::Config()) == AtomError::None;
  }
};

// ---------------------------------------------------------------------------------------------------------------------------------------

void test_dtd_flags() {
  Rig rig;
  Bytes raw(28);
  put_dtd(raw, 0, 0x2 | 0x4 | 0x40 | 0x80 | 0x100 | 0x10 | 0x20);
  const uint32_t at = rig.builder.raw(raw.b);
  CHECK(rig.open());
  AtomMode m;
  CHECK(legacy_dtd_mode(rig.image, at, &m) == AtomError::None && is_1280x800(m) && m.width_mm == 261 && m.height_mm == 163);
  CHECK(m.nhsync && m.nvsync && m.csync && m.interlace && m.doublescan && m.h_replication2 && m.v_replication2);
  CHECK(fw_dtd_mode(rig.image, at, &m) == AtomError::None && is_1280x800(m) && !m.doublescan && m.interlace);
  // Positive syncs, no flags.
  rig.bytes[at + 0x18] = 0;
  rig.bytes[at + 0x19] = 0;
  AmdAtomImage img;
  CHECK(img.open(ConstByteView(rig.bytes.data(), rig.bytes.size())) == AtomError::None);
  CHECK(legacy_dtd_mode(img, at, &m) == AtomError::None && !m.nhsync && !m.nvsync && !m.csync && !m.interlace && !m.doublescan);
  // A DTD that leaves the image.
  CHECK(legacy_dtd_mode(img, static_cast<uint32_t>(rig.bytes.size()) - 10, &m) == AtomError::BadRead && m.clock_khz == 0);
}

Bytes lvds_table(uint8_t crev, uint16_t record_offset) {
  Bytes t(crev == 3 ? 76 : (crev == 2 ? 52 : 44));
  put_dtd(t, 4, 0x4);
  t.u16(0x20, record_offset);
  if (crev == 3) {
    t.u8(0x38, 50);   // ucOffDelay_in4Ms
  } else {
    t.u16(0x24, 300);
  }
  t.u8(0x28, 0x23);
  t.u8(0x2B, 7);
  return t;
}

void put_records(Bytes& t, uint32_t at, bool edid_128) {
  t.u8(at++, 1); t.u16(at, 1024); t.u16(at + 2, 768); at += 4;            // mode patch
  t.u8(at++, 2); t.u8(at++, 0x5A);                                       // RTS
  t.u8(at++, 3); t.u16(at, 0x0005); at += 2;                             // LCD cap: read EDID, eDP
  t.u8(at++, 4); t.u8(at++, 0); t.u8(at++, 0);                           // an empty fake EDID: 3 bytes
  t.u8(at++, 4); t.u8(at++, edid_128 ? 128 : 2); t.u8(at, 0x00); t.u8(at + 1, 0xFF);   // fake EDID of 128 or 2 x 128 bytes
  at += 1 + (edid_128 ? 128 : 256);
  t.u8(at++, 5); t.u16(at, 331); t.u16(at + 2, 207); at += 4;            // panel resolution
  t.u8(at++, 0xFF);
}

void test_legacy_lcd() {
  for (uint8_t crev : {1, 2, 3}) {
    for (bool edid_128 : {true, false}) {
      Rig rig;
      // crev 1: the record table is an absolute image offset; otherwise relative to the table.
      Bytes t = lvds_table(crev, 0);
      const uint32_t rel = static_cast<uint32_t>(t.b.size());
      put_records(t, rel, edid_128);
      const uint32_t table_at = ImageBuilder::kFirstTable;   // the first table the builder places
      t.u16(0x20, static_cast<uint16_t>(crev < 2 ? table_at + rel : rel));
      CHECK(rig.builder.data(data::kLCD_Info, body(t), 1, crev) == table_at);
      CHECK(rig.open());
      AtomLegacyLcd l;
      CHECK(read_legacy_lcd(rig.image, &l) == AtomError::None);
      CHECK(l.crev == crev && is_1280x800(l.native) && l.native.nvsync && !l.native.nhsync);
      CHECK(l.off_delay_ms == (crev == 3 ? 200 : 300) && l.misc == 0x23 && l.ss_id == 7 && l.record_offset == table_at + rel);
      const AtomLcdRecords& r = l.records;
      CHECK(r.ended && r.mode_patches == 1 && r.has_rts && r.rts == 0x5A && r.has_cap && r.lcd_cap == 5);
      CHECK(r.has_fake_edid && r.fake_edid_bytes == (edid_128 ? 128u : 256u) && r.fake_edid_offset == table_at + rel + 5 + 2 + 3 + 3 + 2);
      CHECK(rig.bytes[r.fake_edid_offset] == 0x00 && rig.bytes[r.fake_edid_offset + 1] == 0xFF);
      CHECK(r.has_panel_size && l.native.width_mm == 331 && l.native.height_mm == 207);
    }
  }
  {
    // No record table; an unknown record type ends the walk early.
    Rig rig;
    rig.builder.data(data::kLCD_Info, body(lvds_table(2, 0)), 1, 2);
    CHECK(rig.open());
    AtomLegacyLcd l;
    CHECK(read_legacy_lcd(rig.image, &l) == AtomError::None && l.record_table == 0 && !l.records.ended && l.native.width_mm == 261);
    Rig other;
    Bytes t = lvds_table(2, 52);
    t.u8(52, 2); t.u8(53, 1); t.u8(54, 9); t.u8(55, 5); t.u16(56, 1); t.u16(58, 1);
    other.builder.data(data::kLCD_Info, body(t), 1, 2);
    CHECK(other.open());
    CHECK(read_legacy_lcd(other.image, &l) == AtomError::None && l.records.has_rts && !l.records.ended && !l.records.has_panel_size);
  }
  {
    // A fake EDID longer than the image, a short table, revisions.
    Rig rig;
    Bytes t = lvds_table(2, 52);
    t.u8(52, 4); t.u8(53, 200);
    rig.builder.data(data::kLCD_Info, body(t), 1, 2);
    CHECK(rig.open());
    AtomLegacyLcd l;
    CHECK(read_legacy_lcd(rig.image, &l) == AtomError::TableMalformed && l.native.clock_khz == 0);
    Rig shortt;
    Bytes s = lvds_table(1, 0);
    s.b.resize(0x2B);
    shortt.builder.data(data::kLCD_Info, body(s), 1, 1);
    CHECK(shortt.open());
    CHECK(read_legacy_lcd(shortt.image, &l) == AtomError::TableMalformed);
    for (std::pair<uint8_t, uint8_t> rev : {std::pair<uint8_t, uint8_t>{2, 1}, {1, 4}, {1, 0}}) {
      Rig r;
      r.builder.data(data::kLCD_Info, body(lvds_table(1, 0)), rev.first, rev.second);
      CHECK(r.open());
      CHECK(read_legacy_lcd(r.image, &l) == AtomError::BadRevision);
    }
    Rig none;
    none.builder.data(data::kTMDS_Info, {0, 0});
    CHECK(none.open());
    CHECK(read_legacy_lcd(none.image, &l) == AtomError::TableMissing);
  }
}

void test_fw_lcd() {
  Rig rig;
  Bytes t(92);
  put_dtd(t, 4, 0x2 | 0x100);   // negative hsync; the double-clock bit is not read from lcd_info
  t.u16(0x20, 200); t.u16(0x22, 0x11); t.u16(0x24, 0x22); t.u16(0x26, 16500); t.u16(0x28, 50); t.u16(0x2A, 3000);
  for (uint32_t i = 0; i < 7; ++i) t.u8(0x2C + i, static_cast<uint8_t>(10 + i));
  t.u8(0x33, 8); t.u8(0x34, 1); t.u8(0x35, 0x14); t.u8(0x36, 4); t.u8(0x37, 1); t.u8(0x38, 12); t.u8(0x39, 255); t.u8(0x3A, 128); t.u8(0x3B, 2);
  rig.builder.data(data::kLCD_Info, body(t), 2, 1);
  CHECK(rig.open());
  AtomFwLcd l;
  CHECK(read_fw_lcd(rig.image, &l) == AtomError::None);
  CHECK(is_1280x800(l.native) && l.native.nhsync && !l.native.doublescan && l.native.width_mm == 0);
  CHECK(l.backlight_pwm_hz == 200 && l.special_handle_cap == 0x11 && l.panel_misc == 0x22 && l.lvds_max_slink_pclk == 16500 &&
        l.lvds_ss_percentage == 50 && l.lvds_ss_rate_10hz == 3000);
  CHECK(l.pwr_on_digon_to_de == 10 && l.pwr_on_de_to_vary_bl == 11 && l.pwr_down_vary_bloff_to_de == 12 && l.pwr_down_de_to_digoff == 13 &&
        l.pwr_off_delay == 14 && l.pwr_on_vary_bl_to_blon == 15 && l.pwr_down_bloff_to_vary_bloff == 16);
  CHECK(l.panel_bpc == 8 && l.dpcd_edp_config_cap == 1 && l.dpcd_max_link_rate == 0x14 && l.dpcd_max_lane_count == 4 && l.dpcd_max_downspread == 1);
  CHECK(l.min_bl_level == 12 && l.max_bl_level == 255 && l.boot_bl_level == 128 && l.realtek_edp_to_lvds());
  // A table cut after the timing: the later fields read 0.
  Rig cut;
  Bytes c = t;
  c.b.resize(0x22);
  cut.builder.data(data::kLCD_Info, body(c), 2, 1);
  CHECK(cut.open());
  CHECK(read_fw_lcd(cut.image, &l) == AtomError::None && l.backlight_pwm_hz == 200 && l.panel_bpc == 0 && !l.realtek_edp_to_lvds());
  c.b.resize(0x1F);
  Rig shorter;
  shorter.builder.data(data::kLCD_Info, body(c), 2, 1);
  CHECK(shorter.open());
  CHECK(read_fw_lcd(shorter.image, &l) == AtomError::TableMalformed);
  CHECK(read_fw_lcd(rig.image, &l) == AtomError::None);
  Rig legacy_rev;
  legacy_rev.builder.data(data::kLCD_Info, body(t), 1, 2);
  CHECK(legacy_rev.open());
  CHECK(read_fw_lcd(legacy_rev.image, &l) == AtomError::BadRevision);
}

void test_backlight() {
  FakeAtomHost host;
  constexpr uint32_t kBase = 0x5C9;
  host.regs[kBase + 2] = 0x12AB34;
  CHECK(backlight_level(host, kBase) == 0xAB);
  store_backlight_level(host, kBase, 0x40);
  CHECK(host.regs[kBase + 2] == 0x124034);
  const size_t writes = host.writes().size();
  store_backlight_level(host, kBase, 0x40);   // already there: no write
  CHECK(host.writes().size() == writes);
  CHECK(gpu_controls_backlight(0x20) && !gpu_controls_backlight(0x1F));
}

Bytes tv_table(uint8_t crev) {
  Bytes t(crev == 1 ? 8 + 2 * 32 : 8 + 3 * 28);
  t.u8(4, 0x0F); t.u8(5, 3); t.u8(6, 0x11); t.u8(7, 0x70);
  if (crev == 1) {
    for (uint32_t i = 0; i < 2; ++i) {
      const uint32_t at = 8 + i * 32;
      t.u16(at + 0x0, i ? 864 : 858); t.u16(at + 0x2, 720); t.u16(at + 0x4, 736); t.u16(at + 0x6, 64);
      t.u16(at + 0x8, i ? 625 : 525); t.u16(at + 0xA, i ? 576 : 480); t.u16(at + 0xC, 490); t.u16(at + 0xE, 6);
      t.u16(at + 0x10, 1350); t.u16(at + 0x12, 0x80 | 0x40);
    }
  } else {
    for (uint32_t i = 0; i < 3; ++i) put_dtd(t, 8 + i * 28, i == 1 ? 0x100 : 0);
  }
  return t;
}

void test_tv() {
  for (uint8_t crev : {1, 2}) {
    Rig rig;
    rig.builder.data(data::kAnalogTV_Info, body(tv_table(crev)), 1, crev);
    CHECK(rig.open());
    AtomTvInfo info;
    CHECK(read_tv_info(rig.image, &info) == AtomError::None && info.crev == crev && info.supported == 0x0F &&
          info.boot_default == AtomTvStandard::Pal && info.ext_asic_id == 0x11 && info.ext_asic_slave == 0x70);
    AtomMode ntsc, pal, palm;
    CHECK(tv_timing(rig.image, AtomTvStandard::Ntsc, &ntsc) == AtomError::None);
    CHECK(tv_timing(rig.image, AtomTvStandard::Pal, &pal) == AtomError::None);
    CHECK(tv_timing(rig.image, AtomTvStandard::PalM, &palm) == AtomError::None);
    if (crev == 1) {
      CHECK(ntsc.htotal == 858 && ntsc.vtotal == 525 && ntsc.hsync_start == 736 && ntsc.hsync_end == 800 && ntsc.vsync_end == 496 &&
            ntsc.clock_khz == 13500 && ntsc.interlace && ntsc.csync);
      CHECK(pal.htotal == 863 && pal.vtotal == 624 && pal.vdisplay == 576);   // one less than the table
      CHECK(palm.htotal == 858);
    } else {
      CHECK(is_1280x800(ntsc) && !ntsc.doublescan && is_1280x800(pal) && pal.doublescan && !palm.doublescan);
    }
  }
  // An unknown boot default is NTSC; the timing index of every standard.
  Rig rig;
  Bytes t = tv_table(1);
  t.u8(5, 9);
  rig.builder.data(data::kAnalogTV_Info, body(t), 1, 1);
  CHECK(rig.open());
  AtomTvInfo info;
  CHECK(read_tv_info(rig.image, &info) == AtomError::None && info.boot_default == AtomTvStandard::Ntsc);
  CHECK(tv_timing_index(AtomTvStandard::Ntsc) == 0 && tv_timing_index(AtomTvStandard::NtscJ) == 0 && tv_timing_index(AtomTvStandard::PalM) == 0);
  for (AtomTvStandard s : {AtomTvStandard::Pal, AtomTvStandard::PalCn, AtomTvStandard::PalN, AtomTvStandard::Pal60, AtomTvStandard::Secam})
    CHECK(tv_timing_index(s) == 1);
  // Truncated: only the NTSC timing fits.
  Rig cut;
  Bytes c = tv_table(1);
  c.b.resize(8 + 32 + 10);
  cut.builder.data(data::kAnalogTV_Info, body(c), 1, 1);
  CHECK(cut.open());
  AtomMode m;
  CHECK(tv_timing(cut.image, AtomTvStandard::Ntsc, &m) == AtomError::None && tv_timing(cut.image, AtomTvStandard::Pal, &m) == AtomError::TableMalformed);
  Rig bad;
  bad.builder.data(data::kAnalogTV_Info, body(tv_table(1)), 1, 3);
  CHECK(bad.open());
  CHECK(read_tv_info(bad.image, &info) == AtomError::BadRevision && tv_timing(bad.image, AtomTvStandard::Ntsc, &m) == AtomError::BadRevision);
}

void test_tv_encoder() {
  Rig rig;
  // REG[0x100] <- PS0.
  rig.builder.command(command::kTVEncoderControl, {kMove + kDReg, attr(kSPs), 0x00, 0x01, 0, kEot}, 0, 12);
  CHECK(rig.open());
  AtomRun run;
  CHECK(tv_encoder_control(*rig.interp, rig.image, true, AtomTvStandard::PalM, false, 13500, &run) == AtomError::None && run.ok());
  CHECK(rig.host.regs[0x100] == (1350u | (4u << 16) | (1u << 24)));
  CHECK(tv_encoder_control(*rig.interp, rig.image, false, AtomTvStandard::Ntsc, true, 13500) == AtomError::None);
  CHECK(rig.host.regs[0x100] == (1350u | (16u << 16)));
  CHECK(tv_encoder_control(*rig.interp, rig.image, true, AtomTvStandard::Ntsc, false, 655360) == AtomError::BadArgument);
  Rig none;
  none.builder.command(1, {kEot});
  CHECK(none.open());
  CHECK(tv_encoder_control(*none.interp, none.image, true, AtomTvStandard::Ntsc, false, 13500) == AtomError::TableMissing);
  Rig failing;
  failing.builder.command(command::kTVEncoderControl, {0xFF}, 0, 12);
  CHECK(failing.open());
  CHECK(tv_encoder_control(*failing.interp, failing.image, true, AtomTvStandard::Ntsc, false, 13500, &run) == AtomError::InvalidOpcode && !run.ok());
}

void test_dac_and_tmds() {
  {
    Rig rig;
    Bytes t(33);
    t.u8(0x4, 0x12); t.u8(0x5, 0x34); t.u8(0x8, 0x5); t.u8(0x9, 0x6); t.u8(0xF, 0x7); t.u8(0x10, 0x8); t.u8(0x1D, 0x9); t.u8(0x1E, 0xA);
    rig.builder.data(data::kCompassionateData, body(t));
    CHECK(rig.open());
    AtomDacAdjust a;
    CHECK(read_dac_adjust(rig.image, &a) == AtomError::None);
    CHECK(a.primary == 0x1234 && a.tv_dac_vga == ((5u << 16) | (6u << 20)) && a.tv_dac_ntsc == ((7u << 16) | (8u << 20)) &&
          a.tv_dac_pal == ((9u << 16) | (0xAu << 20)));
    CHECK(a.tv_dac_for(AtomTvStandard::Pal60) == a.tv_dac_ntsc && a.tv_dac_for(AtomTvStandard::NtscJ) == a.tv_dac_ntsc &&
          a.tv_dac_for(AtomTvStandard::Pal) == a.tv_dac_pal && a.tv_dac_for(AtomTvStandard::Secam) == a.tv_dac_pal);
    Rig cut;
    t.b.resize(0x1E);
    cut.builder.data(data::kCompassionateData, body(t));
    CHECK(cut.open());
    CHECK(read_dac_adjust(cut.image, &a) == AtomError::TableMalformed && a.primary == 0);
  }
  {
    Rig rig;
    Bytes t(30);
    t.u16(4, 16500);
    const uint16_t freq[4] = {8000, 12000, 16500, 20000};
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t at = 6 + i * 6;
      t.u16(at, freq[i]);
      t.u8(at + 2, static_cast<uint8_t>(0x41 + i));   // charge pump (bit 6 dropped by the 0x3F mask)
      t.u8(at + 3, static_cast<uint8_t>(0x12 + i));   // duty cycle (& 0xF)
      t.u8(at + 4, static_cast<uint8_t>(0x05 + i));   // VCO gain
      t.u8(at + 5, static_cast<uint8_t>(0x23 + i));   // voltage swing (& 0xF)
    }
    rig.builder.data(data::kTMDS_Info, body(t));
    CHECK(rig.open());
    AtomTmdsPll p;
    CHECK(read_tmds_pll(rig.image, &p) == AtomError::None);
    CHECK(p.max_frequency_10khz == 16500 && p.count == 3 && p.limit_10khz[0] == 8000 && p.limit_10khz[1] == 12000 && p.limit_10khz[2] == kTmdsNoLimit);
    CHECK(p.value[0] == (0x01u | (0x05u << 6) | (0x2u << 12) | (0x3u << 16)));
    uint32_t v = 0;
    CHECK(p.select(7999, &v) && v == p.value[0]);
    CHECK(p.select(8000, &v) && v == p.value[1]);
    CHECK(p.select(50000, &v) && v == p.value[2]);
    // Without an entry at the maximum, a clock above every limit has no value.
    Rig nomax;
    t.u16(4, 1);
    nomax.builder.data(data::kTMDS_Info, body(t));
    CHECK(nomax.open());
    CHECK(read_tmds_pll(nomax.image, &p) == AtomError::None && p.count == 4 && !p.select(20000, &v));
    Rig cut;
    t.b.resize(20);
    cut.builder.data(data::kTMDS_Info, body(t));
    CHECK(cut.open());
    CHECK(read_tmds_pll(cut.image, &p) == AtomError::TableMalformed && p.count == 0);
  }
  // The R300 register merge.
  CHECK(tmds_pll_register(0xABC00000, 0x000F1234, true) == ((0xABC00000u ^ (1u << 22)) & 0xFFF00000u) + 0x000F1234u);
  CHECK(tmds_pll_register(0xABC00000, 0x10012345, true) == 0x10012345);
  CHECK(tmds_pll_register(0xABC00000, 0x000F1234, false) == 0x000F1234);
}

void test_fuzz() {
  // Every bit flip of an LVDS_Info with records: the reader returns a defined result and never reads outside the image (ASan).
  Bytes t = lvds_table(2, 0);
  const uint32_t rel = static_cast<uint32_t>(t.b.size());
  put_records(t, rel, false);
  t.u16(0x20, static_cast<uint16_t>(rel));
  Rig base;
  const uint32_t at = base.builder.data(data::kLCD_Info, body(t), 1, 2);
  CHECK(base.open());
  const std::vector<uint8_t> good = base.bytes;
  uint32_t ok = 0;
  for (uint32_t byte = 0; byte < rel + 24; ++byte) {
    for (uint32_t b = 0; b < 8; ++b) {
      std::vector<uint8_t> image = good;
      image[at + byte] ^= static_cast<uint8_t>(1u << b);
      AmdAtomImage img;
      if (img.open(ConstByteView(image.data(), image.size())) != AtomError::None) continue;
      AtomLegacyLcd l;
      const AtomError e = read_legacy_lcd(img, &l);
      CHECK(e == AtomError::None || e == AtomError::TableMalformed || e == AtomError::BadRevision || e == AtomError::TableMissing);
      if (l.records.has_fake_edid) CHECK(uint64_t{l.records.fake_edid_offset} + l.records.fake_edid_bytes <= image.size());
      ok += e == AtomError::None;
    }
  }
  CHECK(ok > 0);
  for (size_t len = 0x49; len < good.size(); len += 2) {
    AmdAtomImage img;
    if (img.open(ConstByteView(good.data(), len)) != AtomError::None) continue;
    AtomLegacyLcd l;
    const AtomError e = read_legacy_lcd(img, &l);
    CHECK(e == AtomError::None || e == AtomError::TableMalformed || e == AtomError::TableMissing);
  }
}

}  // namespace

int main() {
  test_dtd_flags();
  test_legacy_lcd();
  test_fw_lcd();
  test_backlight();
  test_tv();
  test_tv_encoder();
  test_dac_and_tmds();
  test_fuzz();
  if (g_failed) {
    printf("AmdAtomPanelTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdAtomPanelTest: all passed\n");
  return 0;
}
