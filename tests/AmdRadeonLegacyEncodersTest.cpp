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

// The legacy encoders (RadeonKmsCore/AmdRadeonLegacyEncoders) against docs/Hardware/AMD/RadeonKmsCore.md 12.4 and the LegacyDisplay
// companion sections 5 to 8: the LVDS power sequences with their delays and the Mac boards' BL_MOD_EN, the LVDS mode set on R300-class
// and older chips with the RV410 index park, the backlight polarity rule, the primary DAC on/off/mode set and its load detection with
// everything restored, the TV DAC (normal and R420-group bits, the R200 external DAC) routing for CRT and TV, the CRT, TV and R200
// probes, the internal TMDS PLL table walk with the R300 merge and the RV280 inversion, the external TMDS with the PAD_FLOP quirk and the
// SiI 164 set-up, and the output lock.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAmdRadeonCombios.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonLegacyEncoders.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using PllWrite = FakeAmdRadeonPll::Write;
using W = RegisterModel::Write;

struct Board {
  explicit Board(Family family, uint32_t flags = flag::kPci, uint16_t device = 0x5144, uint16_t sub_vendor = 0, uint16_t sub_device = 0)
      : mmio("mmio", 0x10000), pll(mmio), access(mmio, AmdRadeonChip(family, flags, device, sub_vendor, sub_device), time),
        scratch(access, false), enc(access, &scratch) {}
  FakeDriverTime time;
  RegisterModel mmio;
  FakeAmdRadeonPll pll;
  AmdRadeonRegisterAccess access;
  AmdRadeonBiosScratch scratch;
  AmdRadeonLegacyEncoders enc;
  // The MMIO writes other than the PLL pair.
  std::vector<W> writes() const {
    std::vector<W> out;
    for (const W& w : mmio.writes())
      if (w.offset != 0x0008 && w.offset != 0x000c) out.push_back(w);
    return out;
  }
};

bool same(const std::vector<W>& a, const std::vector<W>& b) {
  bool ok = a.size() == b.size();
  for (size_t i = 0; ok && i < a.size(); ++i) ok = a[i].offset == b[i].offset && a[i].value == b[i].value;
  if (!ok) {
    for (const W& w : a) printf("  w 0x%04llx 0x%08llx\n", (unsigned long long)w.offset, (unsigned long long)w.value);
  }
  return ok;
}

bool same_pll(const std::vector<PllWrite>& a, const std::vector<PllWrite>& b) {
  bool ok = a.size() == b.size();
  for (size_t i = 0; ok && i < a.size(); ++i) ok = a[i] == b[i];
  if (!ok) {
    for (const PllWrite& w : a) printf("  pll 0x%02x 0x%08x\n", w.reg, w.value);
  }
  return ok;
}

void output_lock() {
  Board b(Family::R300);
  b.mmio.poke(0x0028, 0x40000004);
  b.enc.prepare();
  CHECK(b.mmio.peek(0x0028) == 0x48000004);
  b.enc.commit();
  CHECK(b.mmio.peek(0x0028) == 0x40000004);
  // No scratch object (a board without a BIOS): nothing written.
  FakeDriverTime time;
  RegisterModel mmio("mmio", 0x10000);
  AmdRadeonRegisterAccess access(mmio, AmdRadeonChip(Family::R300, flag::kPci, 0x4e44), time);
  AmdRadeonLegacyEncoders bare(access, nullptr);
  bare.prepare();
  bare.commit();
  CHECK(mmio.writes().empty());
}

void lvds_power() {
  // On: DISP_PWR_MAN, PLL enable, 1 ms, reset cleared, the panel delay, then LVDS_GEN_CNTL with the firmware's level kept.
  Board b(Family::RV280, flag::kMobility);
  b.mmio.poke(0x02d0, 0x00004002 | 0x7700);   // DISPLAY_DIS and a level of 0x77 (with junk in bit 14)
  b.mmio.poke(0x02d4, 0x00020000);             // LVDS_PLL_RESET
  LvdsPanel panel;
  panel.power_delay_ms = 50;
  b.enc.lvds_on(panel);
  CHECK(same(b.writes(), {{0x0d08, 0x04000000}, {0x02d4, 0x00030000}, {0x02d4, 0x00010000},
                          {0x02d0, (0x00004002 & ~0x2u) | 0x7700 | 0x1 | 0x80 | 0x40000 | 0x80000}}));
  CHECK(b.time.total_delay_us() == 1000 + 50000);

  // A level set through the backlight device replaces the register's; a Mac laptop also gets BL_MOD_EN.
  Board m(Family::RV280, flag::kMobility);
  m.mmio.poke(0x02d0, 0x00000002);
  m.enc.lvds_backlight_init(MacModel::None);   // level 0: negative
  CHECK(m.enc.backlight_is_negative());
  m.enc.set_backlight_level(0x30);             // LVDS off: stored only
  CHECK(m.enc.stored_backlight_field() == 0xcf && m.writes().empty());
  LvdsPanel mac;
  mac.mac_laptop = true;
  mac.power_delay_ms = 200;
  m.enc.lvds_on(mac);
  CHECK(m.mmio.peek(0x02d0) == (0x1u | 0x80 | 0x40000 | 0x80000 | 0x10000 | 0xcf00));
  m.enc.set_backlight_level(0x10);             // on: written now
  CHECK(m.mmio.peek(0x02d0) == (0x1u | 0x80 | 0x40000 | 0x80000 | 0x10000 | 0xef00));

  // Off: PIXCLK_LVDS_ALWAYS_ONb cleared, DISPLAY_DIS written, the delay, ON/BLON/EN/DIGON cleared, PIXCLKS restored, the delay again.
  Board o(Family::R300, flag::kMobility);
  o.pll.regs[0x2d] = 0x0000c0ff;
  o.mmio.poke(0x02d0, 0x000cff81);
  LvdsPanel p;
  p.power_delay_ms = 10;
  o.enc.lvds_off(p);
  CHECK(same(o.writes(), {{0x02d0, 0x000cff83}, {0x02d0, 0x0000ff02}}));
  CHECK(same_pll(o.pll.writes, {{0x2d, 0x000080ff}, {0x2d, 0x0000c0ff}}));
  CHECK(o.time.total_delay_us() == 20000);
  // Mac: BL_MOD_EN cleared in the first write, then only ON and EN.
  Board om(Family::R300, flag::kMobility);
  om.mmio.poke(0x02d0, 0x000dff81);
  LvdsPanel pm;
  pm.mac_laptop = true;
  pm.power_delay_ms = 0;
  om.enc.lvds_off(pm);
  CHECK(same(om.writes(), {{0x02d0, 0x000cff83}, {0x02d0, 0x000cff02}}));
}

void lvds_mode_set() {
  // R300 class: the source in LVDS_PLL_CNTL (RMX on CRTC 1), delays, the BIOS value with DISPLAY_DIS and without ON/BLON/EN/RST_FM.
  Board r300(Family::RV350, flag::kMobility);
  r300.mmio.poke(0x02d4, 0x00070000);   // PLL enable, reset, source CRTC 2
  r300.mmio.poke(0x02ec, 0xff0fffff);
  LvdsPanel panel;
  panel.gen_cntl = 0x000800cd;   // ON, PANEL_FORMAT, EN, RST_FM, BLON ...
  panel.digon_delay = 0x3, panel.blon_delay = 0xa;
  CHECK(r300.enc.lvds_mode_set(panel, 0, true));
  CHECK(same(r300.writes(), {{0x02d0, (0x000800cdu | 0x2) & ~(0x1u | 0x80000 | 0x80 | 0x40)}, {0x02d4, 0x000a0000}, {0x02ec, 0xffa3ffff}}));
  // Older chip: SEL_CRTC2 in LVDS_GEN_CNTL; the ATOM form reads the register instead of the BIOS value.
  Board r200(Family::RV250, flag::kMobility);
  r200.mmio.poke(0x02d0, 0x00000008);
  LvdsPanel atom;
  atom.gen_from_register = true;
  CHECK(r200.enc.lvds_mode_set(atom, 1, false));
  CHECK(r200.mmio.peek(0x02d0) == (0x8u | 0x2 | 0x800000));
  CHECK(r200.enc.lvds_mode_set(atom, 0, false) && r200.mmio.peek(0x02d0) == (0x8u | 0x2));
  // RV410: CLOCK_CNTL_INDEX = 0 afterwards.
  Board rv410(Family::RV410, flag::kMobility);
  CHECK(rv410.enc.lvds_mode_set(panel, 1, false));
  CHECK(rv410.mmio.writes_to(0x0008) == std::vector<uint64_t>{0});
  CHECK((rv410.mmio.peek(0x02d4) & 0xc0000) == 0x40000);
  // A bad CRTC writes nothing.
  Board bad(Family::R300);
  CHECK(!bad.enc.lvds_mode_set(panel, 2, false) && bad.mmio.writes().empty());

  // The panel of a COMBIOS record, and the defaults without one.
  CombiosPanel bios;
  bios.lvds_gen_cntl = 0x1234, bios.digon_delay = 1, bios.blon_delay = 2, bios.power_delay_ms = 300;
  const LvdsPanel from = lvds_panel_of(&bios, true);
  CHECK(from.gen_cntl == 0x1234 && from.digon_delay == 1 && from.blon_delay == 2 && from.power_delay_ms == 300 && from.mac_laptop);
  CHECK(lvds_panel_of(nullptr, false).power_delay_ms == 2000);
}

void backlight_polarity() {
  const AmdRadeonChip rv250(Family::RV250, flag::kMobility, 0x4c66), r300(Family::R300, flag::kMobility, 0x4e50);
  CHECK(AmdRadeonLegacyEncoders::backlight_negative(rv250, 0, MacModel::None));
  CHECK(!AmdRadeonLegacyEncoders::backlight_negative(r300, 255, MacModel::PowerBook6_3));
  CHECK(!AmdRadeonLegacyEncoders::backlight_negative(rv250, 100, MacModel::None));
  CHECK(AmdRadeonLegacyEncoders::backlight_negative(rv250, 100, MacModel::PowerBook4_3));
  CHECK(AmdRadeonLegacyEncoders::backlight_negative(r300, 100, MacModel::None));
  for (Family f : {Family::RV200, Family::RV280, Family::RV350}) {
    CHECK(!AmdRadeonLegacyEncoders::backlight_negative(AmdRadeonChip(f, flag::kMobility, 0x1), 7, MacModel::None));
  }
}

void primary_dac() {
  Board b(Family::R300);
  b.mmio.poke(0x0058, 0x0000800f);
  b.mmio.poke(0x0d04, 0x00070505);
  b.enc.dac_on();
  CHECK(b.mmio.peek(0x0054) == 0x8000 && b.mmio.peek(0x0058) == 0xf && b.mmio.peek(0x0d04) == 0x0505);
  b.enc.dac_off();
  CHECK(b.mmio.peek(0x0054) == 0 && b.mmio.peek(0x0058) == 0x800f && b.mmio.peek(0x0d04) == 0x70505);
  // Single-CRTC chip: CRTC_EXT_CNTL left alone.
  Board single(Family::RV100, flag::kPci | flag::kSingleCrtc, 0x515e);
  single.enc.dac_on();
  single.enc.dac_off();
  CHECK(single.mmio.writes_to(0x0054).empty());

  // Mode set, R300 class: DISP_OUTPUT_CNTL source, DAC_CNTL keeps bits 2:0, DAC_MACRO_CNTL = BIOS value with the DAC powered down.
  Board r300(Family::R350);
  r300.mmio.poke(0x0058, 0x00ff00ff);
  r300.mmio.poke(0x0d64, 0x3);
  CHECK(r300.enc.dac_mode_set(1, 0x0607, true));
  CHECK(same(r300.writes(), {{0x0d64, 0x1}, {0x0058, 0xff002107}, {0x0d04, 0x00070607}}));
  // Older: DAC_CNTL2 bit 0; no BIOS value: the register's own value kept.
  Board r100(Family::R100);
  r100.mmio.poke(0x007c, 0x1);
  r100.mmio.poke(0x0d04, 0x0203);
  CHECK(r100.enc.dac_mode_set(0, 0, false));
  CHECK(r100.mmio.peek(0x007c) == 0 && r100.mmio.peek(0x0d04) == 0x70203);
  CHECK(!r100.enc.dac_mode_set(2, 0, false));

  CHECK(AmdRadeonLegacyEncoders::dac_detect_data(AmdRadeonChip(Family::RV380, flag::kPcie, 1)) == 0x1b6);
  CHECK(AmdRadeonLegacyEncoders::dac_detect_data(AmdRadeonChip(Family::RS300, flag::kIgp, 1)) == 0x1ac);
  CHECK(AmdRadeonLegacyEncoders::dac_detect_data(AmdRadeonChip(Family::R200, flag::kAgp, 1)) == 0x180);
}

void dac_detect() {
  for (const bool monitor : {true, false}) {
    Board b(Family::RV280);
    b.pll.regs[0x08] = 0x000000c3;
    b.mmio.poke(0x0054, 0x1);
    b.mmio.poke(0x0280, 0x5);
    b.mmio.poke(0x0058, 0x00008003);
    b.mmio.poke(0x0d04, 0x00070000);
    // The comparator answers while it is enabled.
    b.mmio.define(0x0058).on_read([monitor](uint64_t v) { return (v & 0x8) != 0 && monitor ? v | 0x80 : v & ~uint64_t{0x80}; });
    CHECK(b.enc.dac_detect() == (monitor ? LoadDetect::Present : LoadDetect::Absent));
    CHECK(same(b.writes(), {{0x0054, 0x8001}, {0x0280, 0x10 | 0x20 | 0xc0 | 0x1acu << 8}, {0x0058, 0x0000000a},
                            {0x0d04, 0}, {0x0d04, 0x00070000}, {0x0058, 0x00008003}, {0x0280, 0x5}, {0x0054, 0x1}}));
    CHECK(same_pll(b.pll.writes, {{0x08, 0x03}, {0x08, 0xc3}}));
    CHECK(b.time.total_delay_us() == 2000);
  }
  Board rn50(Family::RV100, flag::kPci | flag::kSingleCrtc, 0x515e);
  CHECK(rn50.enc.dac_detect() == LoadDetect::Present && rn50.mmio.writes().empty());
}

void tv_dac_power() {
  Board b(Family::R300);
  b.mmio.poke(0x088c, 0x07000043);
  b.enc.tv_dac_on(TvDacOutput::Crt);
  CHECK(b.mmio.peek(0x03f8) == 0x80 && b.mmio.peek(0x088c) == 0x3);
  b.enc.tv_dac_off(TvDacOutput::Crt);
  CHECK(b.mmio.peek(0x03f8) == 0 && b.mmio.peek(0x088c) == 0x07000043);
  b.enc.tv_dac_on(TvDacOutput::Tv);
  CHECK(b.mmio.peek(0x0800) == 0x80000000 && b.mmio.peek(0x03f8) == 0);
  b.enc.tv_dac_off(TvDacOutput::Tv);
  CHECK(b.mmio.peek(0x0800) == 0);
  // R420 group: other power-down bits.
  Board r420(Family::R420, flag::kAgp);
  r420.mmio.poke(0x088c, 0x0f000040);
  r420.enc.tv_dac_on(TvDacOutput::Crt);
  CHECK(r420.mmio.peek(0x088c) == 0x01000000);   // bit 24 is DAC adjust there: untouched
  r420.enc.tv_dac_off(TvDacOutput::Crt);
  CHECK(r420.mmio.peek(0x088c) == 0x0f000040);
  // R200: the external DAC on FP2.
  Board r200(Family::R200, flag::kAgp);
  r200.enc.tv_dac_on(TvDacOutput::Crt);
  CHECK(r200.mmio.peek(0x0288) == 0x02000004 && r200.mmio.peek(0x088c) == 0);
  r200.enc.tv_dac_off(TvDacOutput::Crt);
  CHECK(r200.mmio.peek(0x0288) == 0);
  // Single CRTC: CRTC2_GEN_CNTL not touched for a CRT.
  Board single(Family::RV100, flag::kPci | flag::kSingleCrtc, 0x515e);
  single.enc.tv_dac_on(TvDacOutput::Crt);
  CHECK(single.mmio.writes_to(0x03f8).empty());
}

void tv_dac_mode_set() {
  TvDacAdjust adjust;
  adjust.ps2 = 0x00760000, adjust.pal = 0x00540000, adjust.ntsc = 0x00320000;
  // R300 class, CRT on CRTC 2: PS2 standard and value, DAC2_CLK_SEL, TV DAC source CRTC 2, GPIOPAD_A bit 0.
  Board r300(Family::RV350);
  r300.mmio.poke(0x088c, 0x07ff03f0);
  r300.mmio.poke(0x0d64, 0x0000000c);
  CHECK(r300.enc.tv_dac_mode_set(1, TvDacOutput::Crt, TvStandard::Ntsc, adjust));
  CHECK(same(r300.writes(), {{0x088c, 0xf0u | 0x3 | 0x200 | 0x00760000}, {0x007c, 0x2}, {0x0d64, 0x4}, {0x019c, 0x1}}));
  // R300 class, TV (PAL-M: the NTSC adjust, PAL standard bits) on CRTC 1.
  Board tv(Family::RV350);
  tv.mmio.poke(0x0058, 0x400);
  tv.mmio.poke(0x019c, 0x1);
  tv.mmio.poke(0x007c, 0x2);
  tv.mmio.poke(0x0d64, 0x4);
  tv.mmio.poke(0x0d6c, 0x10000);
  CHECK(tv.enc.tv_dac_mode_set(0, TvDacOutput::Tv, TvStandard::PalM, adjust));
  CHECK(tv.mmio.peek(0x088c) == (0x3u | 0x00320000) && tv.mmio.peek(0x0058) == 0 && tv.mmio.peek(0x019c) == 0 &&
        tv.mmio.peek(0x007c) == 0 && tv.mmio.peek(0x0d64) == 0x10000 && tv.mmio.peek(0x0d6c) == 0);
  // NTSC-J: NTSC standard bits; PAL: the PAL value.
  Board ntscj(Family::RV350);
  CHECK(ntscj.enc.tv_dac_mode_set(1, TvDacOutput::Tv, TvStandard::NtscJ, adjust));
  CHECK(ntscj.mmio.peek(0x088c) == (0x3u | 0x100 | 0x00320000) && ntscj.mmio.peek(0x0d6c) == 0x10000);
  Board pal(Family::RV350);
  CHECK(pal.enc.tv_dac_mode_set(1, TvDacOutput::Tv, TvStandard::Pal, adjust));
  CHECK(pal.mmio.peek(0x088c) == (0x3u | 0x00540000));
  // Older: DISP_HW_DEBUG CRT2_DISP1_SEL (set for CRTC 1).
  Board old(Family::RV200);
  CHECK(old.enc.tv_dac_mode_set(0, TvDacOutput::Tv, TvStandard::Ntsc, adjust) && old.mmio.peek(0x0d14) == 0x20);
  CHECK(old.enc.tv_dac_mode_set(1, TvDacOutput::Crt, TvStandard::Ntsc, adjust) && old.mmio.peek(0x0d14) == 0);
  // R420 group: the 5-bit DAC adjust and the TV enable bit are cleared too.
  Board r420(Family::RV410, flag::kPcie);
  r420.mmio.poke(0x088c, 0x1ff00000);
  CHECK(r420.enc.tv_dac_mode_set(0, TvDacOutput::Crt, TvStandard::Ntsc, adjust));
  CHECK(r420.mmio.peek(0x088c) == (0x3u | 0x200 | 0x00760000));
  // R200: CRT through FP2 (CRTC 1 clears source and the SDR bit; CRTC 2 selects 0x400); no TV.
  Board r200(Family::R200, flag::kAgp);
  r200.mmio.poke(0x0288, 0x08000c00);
  CHECK(r200.enc.tv_dac_mode_set(0, TvDacOutput::Crt, TvStandard::Ntsc, adjust) && r200.mmio.peek(0x0288) == 0);
  CHECK(r200.enc.tv_dac_mode_set(1, TvDacOutput::Crt, TvStandard::Ntsc, adjust) && r200.mmio.peek(0x0288) == 0x400);
  CHECK(r200.mmio.writes_to(0x088c).empty());
  const size_t before = r200.mmio.writes().size();
  CHECK(!r200.enc.tv_dac_mode_set(0, TvDacOutput::Tv, TvStandard::Ntsc, adjust) && r200.mmio.writes().size() == before);
  CHECK(!r200.enc.tv_dac_mode_set(3, TvDacOutput::Crt, TvStandard::Ntsc, adjust));
}

void tv_dac_detect_crt() {
  for (const bool monitor : {true, false}) {
    Board b(Family::RV380, flag::kPcie);
    b.pll.regs[0x2d] = 0xc3;
    b.mmio.poke(0x03f8, 0x00000600);
    b.mmio.poke(0x019c, 0x10);
    b.mmio.poke(0x0d64, 0x8);
    b.mmio.poke(0x088c, 0x07000000);
    b.mmio.poke(0x0280, 0x1);
    b.mmio.poke(0x007c, 0x1);
    b.mmio.define(0x007c).on_read([monitor](uint64_t v) { return (v & 0x80) != 0 && monitor ? v | 0x400 : v & ~uint64_t{0x400}; });
    CHECK(b.enc.tv_dac_detect_crt(true) == (monitor ? LoadDetect::Present : LoadDetect::Absent));
    CHECK(same(b.writes(), {{0x03f8, 0x00000280}, {0x019c, 0x11}, {0x0d64, 0x4}, {0x088c, 0x213}, {0x0280, 0x1 | 0x2 | 0xc0 | 0x1b6u << 8},
                            {0x007c, 0x83}, {0x007c, 0x1}, {0x0280, 0x1}, {0x088c, 0x07000000}, {0x0d64, 0x8}, {0x019c, 0x10},
                            {0x03f8, 0x00000600}}));
    CHECK(same_pll(b.pll.writes, {{0x2d, 0x03}, {0x2d, 0xc3}}));
    CHECK(b.time.total_delay_us() == 10000);
  }
  // Older chip: bit 11, DISP_HW_DEBUG; monochrome drives green only.
  Board old(Family::RV200);
  old.mmio.poke(0x0d14, 0x20);
  old.mmio.define(0x007c).on_read([](uint64_t v) { return (v & 0x80) != 0 ? v | 0x800 : v; });
  CHECK(old.enc.tv_dac_detect_crt(true, true) == LoadDetect::Present);
  CHECK(old.mmio.writes_to(0x0d14) == (std::vector<uint64_t>{0, 0x20}));
  CHECK(old.mmio.writes_to(0x0280)[0] == (0x1u | 0x2 | 0x40 | 0x180u << 8));
  // Single CRTC: CRTC_EXT_CNTL CRT_ON instead.
  Board single(Family::RV100, flag::kPci | flag::kSingleCrtc, 0x5159);
  CHECK(single.enc.tv_dac_detect_crt(true) == LoadDetect::Absent);
  CHECK(single.mmio.writes_to(0x0054) == (std::vector<uint64_t>{0x8000, 0}) && single.mmio.writes_to(0x03f8).empty());
  // CRTC 2 busy: not probed.
  Board busy(Family::R300);
  CHECK(busy.enc.tv_dac_detect_crt(false) == LoadDetect::Skipped && busy.mmio.writes().empty());
}

void r200_detect() {
  // A monitor answers on GPIO_MONID Y_0 after 5 ms: 6 reads, 5 waits; everything restored.
  Board b(Family::R200, flag::kAgp);
  b.mmio.poke(0x0068, 0x3);
  for (uint32_t i = 0; i < 6; ++i) b.mmio.poke(0x0d80 + i * 4, 0x100 + i);
  for (uint32_t i = 0; i < 4; ++i) b.mmio.poke(0x0300 + i * 4, 0x200 + i);
  b.mmio.poke(0x03f8, 0x77);
  b.time.at(5000, [&]() { b.mmio.poke_bits(0x0068, 0x100); });
  CHECK(b.enc.tv_dac_detect_crt(true) == LoadDetect::Present);
  CHECK(b.time.total_delay_us() == 5000);
  CHECK(b.mmio.wrote_in_order({{0x0068, 0x2}, {0x0288, 0x0a000c0c}, {0x0d64, 0x12}, {0x03f8, 0x06000000}, {0x0d80, 0}, {0x0d84, 0x3f0},
                               {0x0d94, 0x3f0}, {0x0300, 0x01000008}, {0x030c, 0x80}, {0x0068, 0x3}, {0x03f8, 0x77}, {0x0d80, 0x100},
                               {0x0d94, 0x105}, {0x0300, 0x200}, {0x030c, 0x203}}));
  // None: 200 polls, 200 ms.
  Board none(Family::R200, flag::kAgp);
  CHECK(none.enc.tv_dac_detect_crt(true) == LoadDetect::Absent);
  CHECK(none.time.total_delay_us() == 200000 && none.mmio.read_count(0x0068) == 201);
  CHECK(none.enc.tv_dac_detect_tv(true) == LoadDetect::Skipped);
}

void tv_detect() {
  // R300 class: two TV_DAC_CNTL writes with read-backs and 4 + 6 ms; the B detect bit means a TV.
  Board b(Family::R350, flag::kAgp);
  b.mmio.poke(0x019c, 0x1);
  b.mmio.poke(0x007c, 0x5);
  b.mmio.poke(0x03f8, 0x123);
  b.mmio.poke(0x0280, 0x7);
  b.mmio.poke(0x088c, 0x8);
  b.mmio.poke(0x0d64, 0x10001);
  b.mmio.define(0x088c).on_read([](uint64_t v) { return (v & 0x10) != 0 ? v | 0x80000000 : v; });
  CHECK(b.enc.tv_dac_detect_tv(true) == LoadDetect::Present);
  CHECK(same(b.writes(), {{0x019c, 0x0}, {0x007c, 0x2}, {0x03f8, 0xc0}, {0x0d64, 0x10005}, {0x0280, 0x1 | 0x2 | 0xc0 | 0xecu << 8},
                          {0x088c, 0x00680100}, {0x088c, 0x00680113}, {0x0d64, 0x10001}, {0x088c, 0x8}, {0x0280, 0x7},
                          {0x03f8, 0x123}, {0x007c, 0x5}, {0x019c, 0x1}}));
  CHECK(b.time.total_delay_us() == 10000);
  // Older: revision field picks the DAC adjust (4 when non-zero, 8 when zero); the pre-DAC mux probe value.
  for (const uint32_t revision : {0u, 1u}) {
    Board o(Family::RV100);
    o.mmio.poke(0x00e0, revision << 16);
    o.mmio.poke(0x0800, 0x0000c219);
    o.mmio.poke(0x007c, 0x2);
    CHECK(o.enc.tv_dac_detect_tv(true) == LoadDetect::Absent);
    CHECK(o.mmio.writes_to(0x007c) == (std::vector<uint64_t>{0, 0x2}));
    CHECK(o.mmio.writes_to(0x0800) == (std::vector<uint64_t>{0x80000012, 0x0000c219}));
    CHECK(o.mmio.writes_to(0x088c)[0] == (0x13u | 0x100 | 0x80000 | (revision != 0 ? 4u : 8u) << 20));
    CHECK(o.mmio.writes_to(0x0888)[0] == (0x6666u | 0x1090000));
    CHECK(o.time.total_delay_us() == 3000 && o.mmio.writes_to(0x00e0).empty());
  }
  Board rs480(Family::RS480, flag::kIgp);
  CHECK(rs480.enc.tv_dac_detect_tv(true) == LoadDetect::Skipped && rs480.mmio.writes().empty());
  Board busy(Family::R300);
  CHECK(busy.enc.tv_dac_detect_tv(false) == LoadDetect::Skipped);
}

void internal_tmds() {
  TmdsPllTable table;
  table.entries[0] = {15000, 0xb0155};
  table.entries[1] = {0xffffffff, 0xb01cb};
  // R300 class: a value with bits 31:20 empty merges into the low 20 bits.
  const AmdRadeonChip rv350(Family::RV350, flag::kAgp, 0x4150);
  CHECK(AmdRadeonLegacyEncoders::tmds_pll_value(rv350, 0xabc00000, 108000, table) == 0xabcb0155);
  CHECK(AmdRadeonLegacyEncoders::tmds_pll_value(rv350, 0xabc00000, 165000, table) == 0xabcb01cb);
  TmdsPllTable wide;
  wide.entries[0] = {0xffffffff, 0x40111};
  wide.entries[1] = {0, 0};
  wide.entries[0].value = 0x10040111;
  CHECK(AmdRadeonLegacyEncoders::tmds_pll_value(rv350, 0xabc00000, 165000, wide) == 0x10040111);
  // RV280: bit 22 inverted in the read value and in what is kept.
  const AmdRadeonChip rv280(Family::RV280, flag::kAgp, 0x5960);
  const TmdsPllTable rv280_table = AmdRadeonCombios::default_tmds_pll_table(rv280);
  CHECK(AmdRadeonLegacyEncoders::tmds_pll_value(rv280, 0x00500000, 140000, rv280_table) == 0x001400f7);
  // An all-zero table: the register's low 20 bits stay (RS480 is R300 class, so its upper bits stay too).
  const AmdRadeonChip rs480(Family::RS480, flag::kIgp, 0x5954), rs100(Family::RS100, flag::kIgp, 0x4136);
  CHECK(AmdRadeonLegacyEncoders::tmds_pll_value(rs480, 0xfff12345, 50000, AmdRadeonCombios::default_tmds_pll_table(rs480)) == 0xfff12345);
  CHECK(AmdRadeonLegacyEncoders::tmds_pll_value(rs100, 0xfff12345, 50000, AmdRadeonCombios::default_tmds_pll_table(rs100)) == 0x12345);
  // Others: the value replaces the register.
  const AmdRadeonChip r200(Family::R200, flag::kAgp, 0x514c);
  CHECK(AmdRadeonLegacyEncoders::tmds_pll_value(r200, 0xfff00000, 100000, AmdRadeonCombios::default_tmds_pll_table(r200)) == 0xa1b);

  // Mode set on R300 class, CRTC 1 with RMX: PLLEN and PLLRST cleared, the FP_GEN_CNTL bits, source RMX.
  Board b(Family::R300, flag::kAgp);
  b.mmio.poke(0x02a8, 0);
  b.mmio.poke(0x02a4, 0x3);
  b.mmio.poke(0x0284, 0x05f40c05);
  CHECK(b.enc.tmds_mode_set(0, 100000, table, true));
  CHECK(same(b.writes(), {{0x02a8, 0xb0155}, {0x02a4, 0x0}, {0x0284, 0x00030808}}));
  // RV100: PLLEN set; FP_SEL_CRTC2 for CRTC 2.
  Board rv100(Family::RV100);
  rv100.mmio.poke(0x02a4, 0x2);
  CHECK(rv100.enc.tmds_mode_set(1, 100000, AmdRadeonCombios::default_tmds_pll_table(rv100.access.chip()), false));
  CHECK(rv100.mmio.peek(0x02a4) == 0x1 && rv100.mmio.peek(0x0284) == (0x2000u | 0x30000 | 0x8) && rv100.mmio.peek(0x02a8) == 0xa1b);
  CHECK(!rv100.enc.tmds_mode_set(2, 100000, table, false));
  rv100.enc.tmds_on();
  CHECK((rv100.mmio.peek(0x0284) & 0x5) == 0x5);
  rv100.enc.tmds_off();
  CHECK((rv100.mmio.peek(0x0284) & 0x5) == 0);
}

// Records the transmitter writes of the external TMDS set-up.
class RecordingI2c final : public IAmdRadeonCombiosI2c {
 public:
  bool write_register(const CombiosI2cBus&, uint8_t slave, uint8_t reg, uint8_t value) override {
    writes.push_back({slave, reg, value});
    return true;
  }
  struct Write {
    uint8_t slave, reg, value;
  };
  std::vector<Write> writes;
};

void external_tmds() {
  // R300 class: PAD_FLOP_EN and the single clock mode, source CRTC 2, then the built-in SiI 164 sequence.
  Board b(Family::R300, flag::kAgp);
  b.mmio.poke(0x0288, 0x02000006 | 0x04000000);
  std::vector<uint8_t> image(512, 0);   // a ROM with no tables: the built-in SiI 164 sequence
  image[0] = 0x55, image[1] = 0xaa;
  AmdRadeonCombios rom(ConstByteView(image.data(), image.size()), 0x100, b.access.chip());
  RecordingI2c i2c;
  AmdRadeonCombiosScripts scripts(rom, b.access, &i2c);
  ExternalTmds tmds;
  tmds.present = true;
  tmds.slave = 0x38;
  tmds.bus = AmdRadeonCombios::ddc_bus_of(b.access.chip(), DdcLine::Dvi);
  CHECK(b.enc.ext_tmds_mode_set(1, false, &scripts, tmds) == ScriptStatus::Ok);
  CHECK(b.mmio.peek(0x0288) == (0x2u | 0x8 | 0x10000000 | 0x400000 | 0x400));
  CHECK(i2c.writes.size() == 5 && i2c.writes[0].reg == 0x08 && i2c.writes[0].value == 0x30 && i2c.writes[4].value == 0x3b &&
        i2c.writes[2].slave == 0x38);
  b.enc.ext_tmds_on();
  CHECK(b.mmio.peek(0x0288) == (0x4u | 0x8 | 0x10000000 | 0x400000 | 0x400 | 0x02000000));
  b.enc.ext_tmds_off();
  CHECK(b.mmio.peek(0x0288) == (0x2u | 0x8 | 0x10000000 | 0x400000 | 0x400));
  // The Dell board without PAD_FLOP_EN; RMX source on CRTC 1; no scripts object.
  Board dell(Family::R350, flag::kAgp, 0x4850, 0x1028, 0x2001);
  CHECK(dell.enc.ext_tmds_mode_set(0, true, nullptr, tmds) == ScriptStatus::Ok);
  CHECK(dell.mmio.peek(0x0288) == (0x8u | 0x10000000 | 0x800));
  CHECK(AmdRadeonLegacyEncoders::pad_flop_quirk(dell.access.chip()) && !AmdRadeonLegacyEncoders::pad_flop_quirk(b.access.chip()));
  // R200: its own SDR bit; before R200: SRC_SEL bits 14:13 and no DVO_EN on.
  Board r200(Family::R200, flag::kAgp);
  r200.mmio.poke(0x0288, 0x0c000000);
  CHECK(r200.enc.ext_tmds_mode_set(0, false, nullptr, tmds) == ScriptStatus::Ok && r200.mmio.peek(0x0288) == (0x04000000u | 0x8));
  Board r100(Family::R100);
  CHECK(r100.enc.ext_tmds_mode_set(1, false, nullptr, tmds) == ScriptStatus::Ok && r100.mmio.peek(0x0288) == (0x8u | 0x2000));
  r100.enc.ext_tmds_on();
  CHECK(r100.mmio.peek(0x0288) == (0x8u | 0x2000 | 0x4));
  CHECK(r100.enc.ext_tmds_mode_set(2, false, nullptr, tmds) == ScriptStatus::Absent);
}

}  // namespace

int main() {
  output_lock();
  lvds_power();
  lvds_mode_set();
  backlight_polarity();
  primary_dac();
  dac_detect();
  tv_dac_power();
  tv_dac_mode_set();
  tv_dac_detect_crt();
  r200_detect();
  tv_detect();
  internal_tmds();
  external_tmds();
  if (g_failed != 0) {
    printf("AmdRadeonLegacyEncodersTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonLegacyEncodersTest: all passed\n");
  return 0;
}
