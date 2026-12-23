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

// Programming a pixel PLL through ATOM (RadeonKmsCore/AmdRadeonAtomPll) against docs/Hardware/AMD/RadeonKmsCore.md 12.6 to 12.8 and
// AtomBios.md 12.11: the search flags per generation, the deep-colour clock, AdjustDisplayPll v1.2 and v1.3 (DP and DFP
// configuration, returned dividers), SetPixelClock v1.1 to v1.6 byte by byte, the DCE4 spread-spectrum amount and step, the five
// EnableSpreadSpectrumOnPPLL forms and the AVIVO register clear (register model and table runs in one order), the whole set-up
// sequence (a shared PLL, a TV output, a failing step, "no PLL", HDMI deep colour on DCE5), the display-engine clock, turning a
// PLL off, and the spread-spectrum source of each output.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeAmdRadeonAtom.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomPll.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;
namespace cmd = hardware::amd_radeon::atom::cmd;
namespace def = hardware::amd_radeon::atom::def;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using F = FakeAmdRadeonAtom;

struct Card {
  EventLog log;
  FakeDriverTime time;
  RegisterModel mmio;
  AmdRadeonChip chip;
  AmdRadeonRegisterAccess access;
  FakeAmdRadeonAtom atom;
  Card(Family family, uint32_t flags = flag::kPcie) : mmio("mmio", 0x40000, &log), chip(family, flags, 0x1234), access(mmio, chip, time) {
    atom.log = &log;
    atom.table(cmd::kEnableSpreadSpectrumOnPPLL, 1, 1);
  }
  std::vector<uint32_t> order() const {
    std::vector<uint32_t> v;
    for (const F::Run& r : atom.runs) v.push_back(r.index);
    return v;
  }
};

PllLimits avivo_limits() {
  PllLimits l;
  apply_divider_ranges(PllKind::Avivo, &l);
  l.reference_freq = 2700;
  l.pll_out_min = l.lcd_pll_out_min = 40000;
  l.pll_out_max = l.lcd_pll_out_max = 110000;
  return l;
}

AtomPllRequest request(uint32_t clock_khz, uint8_t mode) {
  AtomPllRequest r;
  r.mode_clock_khz = clock_khz;
  r.encoder_mode = mode;
  r.encoder_object_id = 0x1e;   // UNIPHY
  return r;
}

void flags() {
  PllLimits l;
  AtomPllRequest r = request(148500, def::kAtomEncoderModeHdmi);
  // RS690: closest lower, low ref div, minm over maxp.
  atom_pll_flags(AmdRadeonChip(Family::RS690, flag::kIgp, 0), r, &l);
  CHECK(l.flags == (pll_flag::kPreferClosestLower | pll_flag::kPreferLowRefDiv | pll_flag::kPreferMinmOverMaxp));
  // RV730 above 200 MHz: high feedback divider and the fractional divider (DCE3.2 above 165 MHz).
  r.mode_clock_khz = 297000;
  atom_pll_flags(AmdRadeonChip(Family::RV730, flag::kPcie, 0), r, &l);
  CHECK(l.flags == (pll_flag::kPreferHighFbDiv | pll_flag::kUseFracFbDiv));
  r.mode_clock_khz = 148500;
  atom_pll_flags(AmdRadeonChip(Family::RV730, flag::kPcie, 0), r, &l);
  CHECK(l.flags == pll_flag::kPreferLowRefDiv);
  // The iMac11,1 quirk on an RV670-class chip above 165 MHz.
  r.mode_clock_khz = 170000;
  r.imac11_1 = true;
  atom_pll_flags(AmdRadeonChip(Family::RV670, flag::kPcie, 0), r, &l);
  CHECK(l.flags == (pll_flag::kPreferLowRefDiv | pll_flag::kPreferMinmOverMaxp | pll_flag::kUseFracFbDiv));
  r.imac11_1 = false;
  // RS880 without spread spectrum uses the fractional divider; with it, not.
  atom_pll_flags(AmdRadeonChip(Family::RS880, flag::kIgp, 0), r, &l);
  CHECK((l.flags & pll_flag::kUseFracFbDiv) != 0);
  r.ss_enabled = true;
  atom_pll_flags(AmdRadeonChip(Family::RS880, flag::kIgp, 0), r, &l);
  CHECK((l.flags & pll_flag::kUseFracFbDiv) == 0);
  // DCE4.1 (Palm IGP), DCE6.1, DCE8: always fractional.
  r.ss_enabled = false;
  atom_pll_flags(AmdRadeonChip(Family::Palm, flag::kIgp, 0), r, &l);
  CHECK((l.flags & pll_flag::kUseFracFbDiv) != 0);
  r.mode_clock_khz = 148500;   // (above 165 MHz every DCE3.2 and later chip takes it)
  atom_pll_flags(AmdRadeonChip(Family::Juniper, flag::kPcie, 0), r, &l);
  CHECK((l.flags & pll_flag::kUseFracFbDiv) == 0);
  // An LCD whose SS entry fixes the reference divider.
  AtomPllRequest lcd = request(70000, def::kAtomEncoderModeLvds);
  lcd.lcd = true, lcd.ss_enabled = true, lcd.ss.refdiv = 7;
  l.reference_div = 0;
  atom_pll_flags(AmdRadeonChip(Family::Juniper, flag::kPcie, 0), lcd, &l);
  CHECK(l.reference_div == 7 && (l.flags & (pll_flag::kUseRefDiv | pll_flag::kUseFracFbDiv | pll_flag::kIsLcd)) ==
                                    (pll_flag::kUseRefDiv | pll_flag::kUseFracFbDiv | pll_flag::kIsLcd));
  atom_pll_flags(AmdRadeonChip(Family::RS780, flag::kIgp, 0), lcd, &l);
  CHECK((l.flags & pll_flag::kUseRefDiv) != 0 && (l.flags & pll_flag::kUseFracFbDiv) == 0);
  // TV on AVIVO: closest lower.
  AtomPllRequest tv = request(65000, def::kAtomEncoderModeTv);
  tv.tv = true;
  atom_pll_flags(AmdRadeonChip(Family::RV515, flag::kPcie, 0), tv, &l);
  CHECK((l.flags & pll_flag::kPreferClosestLower) != 0);
  // Before AVIVO: legacy; every encoder but a DAC refuses odd post dividers; LVDS uses the BIOS reference divider.
  AtomPllRequest old = request(65000, def::kAtomEncoderModeLvds);
  old.lvds_encoder = true;
  atom_pll_flags(AmdRadeonChip(Family::R420, flag::kPcie, 0), old, &l);
  CHECK(l.flags == (pll_flag::kLegacy | pll_flag::kPreferLowRefDiv | pll_flag::kNoOddPostDiv | pll_flag::kUseRefDiv));
  old.lvds_encoder = false, old.dac_encoder = true, old.mode_clock_khz = 230000;
  atom_pll_flags(AmdRadeonChip(Family::R420, flag::kPcie, 0), old, &l);
  CHECK(l.flags == (pll_flag::kLegacy | pll_flag::kPreferHighFbDiv));
}

void deep_colour() {
  CHECK(atom_deep_colour_clock(def::kAtomEncoderModeHdmi, 8, 148500) == 148500);
  CHECK(atom_deep_colour_clock(def::kAtomEncoderModeHdmi, 10, 148500) == 185625);
  CHECK(atom_deep_colour_clock(def::kAtomEncoderModeHdmi, 12, 148500) == 222750);
  CHECK(atom_deep_colour_clock(def::kAtomEncoderModeHdmi, 16, 148500) == 297000);
  CHECK(atom_deep_colour_clock(def::kAtomEncoderModeDvi, 12, 148500) == 148500);
}

void adjust() {
  uint32_t clock = 0;
  PllLimits l = avivo_limits();
  // Before DCE3: no table; the mode clock (doubled for the AVIVO DVO1 encoder).
  FakeAmdRadeonAtom none;
  AtomPllRequest r = request(65000, def::kAtomEncoderModeDvi);
  CHECK(atom_adjust_pll(none, AmdRadeonChip(Family::RV610, flag::kPcie, 0), r, &l, &clock) == AtomCall::NotApplicable && clock == 65000);
  r.encoder_object_id = def::kEncoderObjectIdInternalKldscpDvo1;
  CHECK(atom_adjust_pll(none, AmdRadeonChip(Family::RV515, flag::kPcie, 0), r, &l, &clock) == AtomCall::NotApplicable && clock == 130000);
  CHECK(atom_adjust_pll(none, AmdRadeonChip(Family::RV620, flag::kPcie, 0), r, &l, &clock) == AtomCall::NoTable && clock == 130000);
  // v1.2: clock / 10 of the deep-colour clock, transmitter, mode, SS enable; the answer * 10.
  FakeAmdRadeonAtom v12;
  v12.table(cmd::kAdjustDisplayPll, 1, 2);
  v12.answer = [](uint32_t, AtomArgs& a, std::vector<uint8_t>&) { a.put16(0, 14900); };
  r = request(148500, def::kAtomEncoderModeHdmi);
  r.bpc = 10, r.ss_enabled = true, r.ss.percentage = 25;
  CHECK(atom_adjust_pll(v12, AmdRadeonChip(Family::RV770, flag::kPcie, 0), r, &l, &clock) == AtomCall::Ok && clock == 149000);
  F::Run run = v12.runs.back();
  CHECK(run.args.size() == 8 && F::u16(run, 0) == 18562 && F::u8(run, 2) == 0x1e && F::u8(run, 3) == def::kAtomEncoderModeHdmi &&
        F::u8(run, 4) == def::kAdjustDisplayConfigSsEnable);
  r.ss.percentage = 0;   // spread spectrum "on" with no amount: no flag
  CHECK(atom_adjust_pll(v12, AmdRadeonChip(Family::RV770, flag::kPcie, 0), r, &l, &clock) == AtomCall::Ok && F::u8(v12.runs.back(), 4) == 0);
  // v1.3 DP: coherent, the link clock in place of the pixel clock, the bridge id; returned dividers set the flags.
  FakeAmdRadeonAtom v13;
  v13.table(cmd::kAdjustDisplayPll, 1, 3);
  v13.answer = [](uint32_t, AtomArgs& a, std::vector<uint8_t>&) {
    a.put32(0, 27000);
    a.put8(4, 3);
    a.put8(5, 0);
  };
  r = request(148500, def::kAtomEncoderModeDp);
  r.dp_link_khz = 270000, r.bridge_object_id = 0x23;
  l = avivo_limits();
  CHECK(atom_adjust_pll(v13, AmdRadeonChip(Family::Juniper, flag::kPcie, 0), r, &l, &clock) == AtomCall::Ok && clock == 270000);
  run = v13.runs.back();
  CHECK(F::u16(run, 0) == 27000 && F::u8(run, 4) == def::kDisppllConfigCoherentMode && F::u8(run, 5) == 0x23);
  CHECK(l.reference_div == 3 && (l.flags & (pll_flag::kUseRefDiv | pll_flag::kUseFracFbDiv)) == (pll_flag::kUseRefDiv | pll_flag::kUseFracFbDiv) &&
        (l.flags & pll_flag::kUsePostDiv) == 0);
  // v1.3 DFP: coherent when the transmitter is, dual link, SS; a post divider back.
  v13.answer = [](uint32_t, AtomArgs& a, std::vector<uint8_t>&) {
    a.put32(0, 33000);
    a.put8(4, 0);
    a.put8(5, 4);
  };
  r = request(330000, def::kAtomEncoderModeDvi);
  r.dfp = true, r.coherent = true, r.dual_link = true, r.ss_enabled = true, r.ss.percentage = 10;
  l = avivo_limits();
  CHECK(atom_adjust_pll(v13, AmdRadeonChip(Family::Juniper, flag::kPcie, 0), r, &l, &clock) == AtomCall::Ok && clock == 330000);
  run = v13.runs.back();
  CHECK(F::u16(run, 0) == 33000 && F::u8(run, 4) == (def::kDisppllConfigSsEnable | def::kDisppllConfigCoherentMode | def::kDisppllConfigDualLink));
  CHECK(l.post_div == 4 && (l.flags & pll_flag::kUsePostDiv) != 0 && (l.flags & pll_flag::kUseRefDiv) == 0);
  // An answer that overflows the clock in kHz; an unknown revision; a failing run.
  v13.answer = [](uint32_t, AtomArgs& a, std::vector<uint8_t>&) { a.put32(0, 0xfffffff0u); };
  CHECK(atom_adjust_pll(v13, AmdRadeonChip(Family::Juniper, flag::kPcie, 0), r, &l, &clock) == AtomCall::BadArgument);
  v13.table(cmd::kAdjustDisplayPll, 1, 4);
  CHECK(atom_adjust_pll(v13, AmdRadeonChip(Family::Juniper, flag::kPcie, 0), r, &l, &clock) == AtomCall::UnknownRevision);
  v13.table(cmd::kAdjustDisplayPll, 2, 1);
  CHECK(atom_adjust_pll(v13, AmdRadeonChip(Family::Juniper, flag::kPcie, 0), r, &l, &clock) == AtomCall::UnknownRevision);
  v13.table(cmd::kAdjustDisplayPll, 1, 3);
  v13.fail_run = static_cast<int>(v13.runs.size());
  CHECK(atom_adjust_pll(v13, AmdRadeonChip(Family::Juniper, flag::kPcie, 0), r, &l, &clock) == AtomCall::Failed);
}

AtomPixelClock pixel(uint32_t crtc, uint32_t clock_khz) {
  AtomPixelClock c;
  c.crtc = crtc;
  c.pll_id = 1;
  c.clock_khz = clock_khz;
  c.dividers.fb_div = 66, c.dividers.frac_fb_div = 5, c.dividers.ref_div = 2, c.dividers.post_div = 6;
  c.encoder_mode = def::kAtomEncoderModeHdmi;
  c.encoder_id = 0x1e;
  return c;
}

void set_pixel_clock() {
  FakeAmdRadeonAtom a;
  // v1.1: clock / 10, dividers, PLL, CRTC, reference-divider source 1; a zero clock cannot be sent.
  a.table(cmd::kSetPixelClock, 1, 1);
  CHECK(atom_set_pixel_clock(a, pixel(1, 148500)) == AtomCall::Ok);
  F::Run r = a.runs.back();
  CHECK(r.args.size() == 12 && F::u16(r, 0) == 14850 && F::u16(r, 2) == 2 && F::u16(r, 4) == 66 && F::u8(r, 6) == 6 && F::u8(r, 7) == 5);
  CHECK(F::u8(r, 8) == 1 && F::u8(r, 9) == 1 && F::u8(r, 10) == 1 && F::u8(r, 11) == 0);
  CHECK(atom_set_pixel_clock(a, pixel(1, 0)) == AtomCall::NotApplicable && a.runs.size() == 1);
  a.table(cmd::kSetPixelClock, 1, 2);
  CHECK(atom_set_pixel_clock(a, pixel(0, 0)) == AtomCall::Ok && F::u16(a.runs.back(), 0) == 0 && F::u8(a.runs.back(), 9) == 1);
  // v1.3: CRTC 2 select in misc, REF_DIV_SRC with external SS, transmitter and mode.
  a.table(cmd::kSetPixelClock, 1, 3);
  AtomPixelClock c = pixel(1, 148500);
  c.external_ss = true;
  CHECK(atom_set_pixel_clock(a, c) == AtomCall::Ok);
  r = a.runs.back();
  CHECK(F::u8(r, 9) == 0x1e && F::u8(r, 10) == def::kAtomEncoderModeHdmi &&
        F::u8(r, 11) == (def::kPixelClockMiscCrtcSelCrtc2 | def::kPixelClockMiscRefDivSrc));
  CHECK(atom_set_pixel_clock(a, pixel(0, 148500)) == AtomCall::Ok && F::u8(a.runs.back(), 11) == 0);
  // v1.5: CRTC first, frac * 100000, the HDMI depth codes (10 bpc 0x08, 12 bpc 0x04).
  a.table(cmd::kSetPixelClock, 1, 5);
  c = pixel(2, 148500);
  c.bpc = 10;
  CHECK(atom_set_pixel_clock(a, c) == AtomCall::Ok);
  r = a.runs.back();
  CHECK(r.args.size() == 16 && F::u8(r, 0) == 2 && F::u16(r, 2) == 14850 && F::u16(r, 4) == 66 && F::u8(r, 6) == 6 && F::u8(r, 7) == 2);
  CHECK(F::u8(r, 8) == 1 && F::u8(r, 9) == 0x1e && F::u8(r, 10) == 3 && F::u8(r, 11) == 0x08 && F::u32(r, 12) == 500000);
  c.bpc = 12, c.external_ss = true;
  CHECK(atom_set_pixel_clock(a, c) == AtomCall::Ok && F::u8(a.runs.back(), 11) == (0x04 | def::kPixelClockV5MiscRefDivSrc));
  c.encoder_mode = def::kAtomEncoderModeDvi, c.external_ss = false;
  CHECK(atom_set_pixel_clock(a, c) == AtomCall::Ok && F::u8(a.runs.back(), 11) == 0);
  // v1.6: CRTC << 24 | clock / 10; 10 bpc 0x04, 12 bpc 0x08, 16 bpc 0x0c.
  a.table(cmd::kSetPixelClock, 1, 6);
  c = pixel(3, 594000);
  c.bpc = 16;
  CHECK(atom_set_pixel_clock(a, c) == AtomCall::Ok);
  r = a.runs.back();
  CHECK(F::u32(r, 0) == (3u << 24 | 59400) && F::u8(r, 7) == 2 && F::u8(r, 11) == 0x0c && F::u32(r, 12) == 500000);
  c.bpc = 10;
  CHECK(atom_set_pixel_clock(a, c) == AtomCall::Ok && F::u8(a.runs.back(), 11) == 0x04);
  c.bpc = 12;
  CHECK(atom_set_pixel_clock(a, c) == AtomCall::Ok && F::u8(a.runs.back(), 11) == 0x08);
  // A clock beyond 24 bits of 10 kHz; a reference divider beyond the v1.6 byte; unknown revisions; no table.
  const size_t runs = a.runs.size();
  c.clock_khz = 0x1000000u * 10;
  CHECK(atom_set_pixel_clock(a, c) == AtomCall::BadArgument);
  c = pixel(0, 148500);
  c.dividers.ref_div = 0x100;
  CHECK(atom_set_pixel_clock(a, c) == AtomCall::BadArgument && a.runs.size() == runs);
  a.table(cmd::kSetPixelClock, 1, 4);
  CHECK(atom_set_pixel_clock(a, pixel(0, 148500)) == AtomCall::UnknownRevision);
  a.table(cmd::kSetPixelClock, 2, 1);
  CHECK(atom_set_pixel_clock(a, pixel(0, 148500)) == AtomCall::UnknownRevision && a.runs.size() == runs);
  a.tables.clear();
  CHECK(atom_set_pixel_clock(a, pixel(0, 148500)) == AtomCall::NoTable);
}

void ss_amount() {
  PllResult d;
  d.fb_div = 100, d.frac_fb_div = 5, d.ref_div = 2;
  RadeonSpreadSpectrum ss;
  ss.percentage = 50, ss.percentage_divider = 100, ss.rate = 3000;
  // amount = 1005 * 50 / 10000 = 5; field = (5 / 10) | ((5 - 0) << 8) = 0x500; step = 2 * 5 * 2 * 3000 * 2048 / 84375 = 1456.
  CHECK(atom_ss_amount_step(d, 2700, &ss) && ss.amount == 0x500 && ss.step16 == 1456);
  // Centre spread doubles the step; a percentage divider of 1000.
  ss.type = def::kAtomPpllSsTypeV2CentreSpread;
  CHECK(atom_ss_amount_step(d, 2700, &ss) && ss.step16 == 2912);
  ss.type = 0;
  d.fb_div = 200, ss.percentage = 2500, ss.percentage_divider = 1000;
  // amount = 2005 * 2500 / 100000 = 50; field = 5 | ((50 - 5) << 8 & 0xf00) = 5 | 0xd00.
  CHECK(atom_ss_amount_step(d, 2700, &ss) && ss.amount == (5u | 0xd00u));
  // A zero reference or divider; a step too large for its field.
  CHECK(!atom_ss_amount_step(d, 0, &ss));
  ss.percentage_divider = 0;
  CHECK(!atom_ss_amount_step(d, 2700, &ss));
  ss.percentage_divider = 100, ss.rate = 0xffffffu, d.ref_div = 1000;
  CHECK(!atom_ss_amount_step(d, 2700, &ss));
}

RadeonSpreadSpectrum ss_entry() {
  RadeonSpreadSpectrum ss;
  ss.percentage = 25, ss.type = 1, ss.step = 3, ss.delay = 5, ss.range = 7, ss.amount = 0x234, ss.step16 = 0x456;
  return ss;
}

void program_ss() {
  const PllUser nobody[1] = {{0, false, false, 0, RadeonPll::None}};
  // DCE5 (v3): amount frac 0, type | PLL select, amount, step, enable.
  Card barts(Family::Barts);
  CHECK(atom_program_ss(barts.atom, barts.access, barts.chip, true, RadeonPll::Ppll2, 0, ss_entry(), ArrayView<const PllUser>(nobody, 1)) == AtomCall::Ok);
  F::Run r = barts.atom.runs.back();
  CHECK(F::u16(r, 0) == 0 && F::u8(r, 2) == (1 | def::kAtomPpllSsTypeV3P2pll) && F::u8(r, 3) == 1 && F::u16(r, 4) == 0x234 && F::u16(r, 6) == 0x456);
  CHECK(atom_program_ss(barts.atom, barts.access, barts.chip, true, RadeonPll::None, 0, ss_entry(), ArrayView<const PllUser>()) ==
        AtomCall::NotApplicable);
  // DCE4 (v2): percentage, type | select, enable, amount, step; DCPLL select 0x08.
  Card juniper(Family::Juniper);
  CHECK(atom_program_ss(juniper.atom, juniper.access, juniper.chip, false, RadeonPll::Dcpll, 0, ss_entry(), ArrayView<const PllUser>()) == AtomCall::Ok);
  r = juniper.atom.runs.back();
  CHECK(F::u16(r, 0) == 25 && F::u8(r, 2) == (1 | 0x08) && F::u8(r, 3) == 0 && F::u16(r, 4) == 0x234 && F::u16(r, 6) == 0x456);
  // DCE3 (v1): percentage, type, step, enable, delay, range, PPLL id.
  Card rv770(Family::RV770);
  CHECK(atom_program_ss(rv770.atom, rv770.access, rv770.chip, true, RadeonPll::Ppll2, 0, ss_entry(), ArrayView<const PllUser>()) == AtomCall::Ok);
  r = rv770.atom.runs.back();
  CHECK(F::u16(r, 0) == 25 && F::u8(r, 2) == 1 && F::u8(r, 3) == 3 && F::u8(r, 4) == 1 && F::u8(r, 5) == 5 && F::u8(r, 6) == 7 && F::u8(r, 7) == 1);
  // AVIVO before DCE3: the LVDS v2 form on; the PLL's SS bit cleared for off (no table run).
  Card rv515(Family::RV515);
  CHECK(atom_program_ss(rv515.atom, rv515.access, rv515.chip, true, RadeonPll::Ppll1, 0, ss_entry(), ArrayView<const PllUser>()) == AtomCall::Ok);
  r = rv515.atom.runs.back();
  CHECK(F::u16(r, 0) == 25 && F::u8(r, 2) == 1 && F::u8(r, 3) == 3 && F::u8(r, 4) == 1 && F::u8(r, 5) == 5 && F::u8(r, 6) == 7);
  rv515.mmio.define(0x45c).reset_value(0x31);
  rv515.atom.runs.clear();
  CHECK(atom_program_ss(rv515.atom, rv515.access, rv515.chip, false, RadeonPll::Ppll2, 0, ss_entry(), ArrayView<const PllUser>()) == AtomCall::Ok);
  CHECK(rv515.mmio.peek(0x45c) == 0x30 && rv515.atom.runs.empty());
  // r4xx: the first LVDS form with step and delay packed; nothing for off.
  Card r420(Family::R420);
  CHECK(atom_program_ss(r420.atom, r420.access, r420.chip, true, RadeonPll::Ppll1, 0, ss_entry(), ArrayView<const PllUser>()) == AtomCall::Ok);
  r = r420.atom.runs.back();
  CHECK(F::u16(r, 0) == 25 && F::u8(r, 2) == 1 && F::u8(r, 3) == ((3 << 2) | (5 << 4)) && F::u8(r, 4) == 1);
  CHECK(atom_program_ss(r420.atom, r420.access, r420.chip, false, RadeonPll::Ppll1, 0, ss_entry(), ArrayView<const PllUser>()) ==
            AtomCall::NotApplicable && r420.atom.runs.size() == 1 && r420.mmio.accesses().empty());
  // Skips: off while another enabled CRTC shares the PLL (a disabled one or the same CRTC does not count); on with no amount or an
  // external entry.
  const PllUser sharing[2] = {{1, true, false, 148500, RadeonPll::Ppll2}, {2, false, false, 0, RadeonPll::Ppll1}};
  barts.atom.runs.clear();
  CHECK(atom_program_ss(barts.atom, barts.access, barts.chip, false, RadeonPll::Ppll2, 0, ss_entry(), ArrayView<const PllUser>(sharing, 2)) ==
        AtomCall::NotApplicable);
  CHECK(atom_program_ss(barts.atom, barts.access, barts.chip, false, RadeonPll::Ppll2, 1, ss_entry(), ArrayView<const PllUser>(sharing, 2)) == AtomCall::Ok);
  CHECK(atom_program_ss(barts.atom, barts.access, barts.chip, false, RadeonPll::Ppll1, 0, ss_entry(), ArrayView<const PllUser>(sharing, 2)) == AtomCall::Ok);
  RadeonSpreadSpectrum zero = ss_entry();
  zero.percentage = 0;
  RadeonSpreadSpectrum external = ss_entry();
  external.type |= def::kAtomExternalSsMask;
  CHECK(atom_program_ss(barts.atom, barts.access, barts.chip, true, RadeonPll::Ppll1, 0, zero, ArrayView<const PllUser>()) == AtomCall::NotApplicable);
  CHECK(atom_program_ss(barts.atom, barts.access, barts.chip, true, RadeonPll::Ppll1, 0, external, ArrayView<const PllUser>()) == AtomCall::NotApplicable);
  CHECK(barts.atom.runs.size() == 2);
  // A value too wide for its field.
  RadeonSpreadSpectrum wide = ss_entry();
  wide.amount = 0x10000;
  CHECK(atom_program_ss(barts.atom, barts.access, barts.chip, true, RadeonPll::Ppll1, 0, wide, ArrayView<const PllUser>()) == AtomCall::BadArgument);
  // The DCE4 register clear.
  Card cypress(Family::Cypress);
  cypress.mmio.define(0x414).reset_value(0x1003);
  atom_disable_ss_registers(cypress.access, cypress.chip, RadeonPll::Ppll1);
  CHECK(cypress.mmio.peek(0x414) == 0x3);
  atom_disable_ss_registers(cypress.access, cypress.chip, RadeonPll::Dcpll);
  CHECK(cypress.mmio.accesses().size() == 2);
}

void set_pll() {
  // Juniper, HDMI on PPLL1 with internal SS: AdjustDisplayPll, SS off, SetPixelClock, SS on with the computed amount.
  Card c(Family::Juniper);
  c.atom.table(cmd::kAdjustDisplayPll, 1, 3);
  c.atom.table(cmd::kSetPixelClock, 1, 5);
  c.atom.answer = [](uint32_t index, AtomArgs& a, std::vector<uint8_t>&) {
    if (index == cmd::kAdjustDisplayPll) {
      a.put32(0, 14850);
      a.put8(4, 0);
      a.put8(5, 0);
    }
  };
  AtomPllRequest r = request(148500, def::kAtomEncoderModeHdmi);
  r.crtc = 1, r.pll = RadeonPll::Ppll1, r.dfp = true, r.ss_enabled = true;
  r.ss.percentage = 50, r.ss.rate = 3000;
  AtomPllOutcome out;
  CHECK(atom_set_pll(c.atom, c.access, c.chip, r, avivo_limits(), ArrayView<const PllUser>(), &out) == AtomCall::Ok);
  CHECK(c.order() == (std::vector<uint32_t>{cmd::kAdjustDisplayPll, cmd::kEnableSpreadSpectrumOnPPLL, cmd::kSetPixelClock, cmd::kEnableSpreadSpectrumOnPPLL}));
  PllResult expect;
  PllLimits l = avivo_limits();
  atom_pll_flags(c.chip, r, &l);
  CHECK(compute_pll_avivo(l, 148500, &expect));
  CHECK(out.adjusted_khz == 148500 && out.ss_programmed && out.dividers.fb_div == expect.fb_div && out.dividers.ref_div == expect.ref_div);
  const F::Run& set = c.atom.runs[2];
  CHECK(F::u8(set, 0) == 1 && F::u16(set, 2) == 14850 && F::u16(set, 4) == expect.fb_div && F::u8(set, 7) == expect.ref_div && F::u8(set, 8) == 0);
  RadeonSpreadSpectrum ss = r.ss;
  CHECK(atom_ss_amount_step(expect, 2700, &ss));
  CHECK(F::u8(c.atom.runs[1], 3) == 0 && F::u8(c.atom.runs[3], 3) == 1 && F::u16(c.atom.runs[3], 4) == ss.amount && F::u16(c.atom.runs[3], 6) == ss.step16);
  // Another CRTC on the PLL: no SS off. Without SS: no SS on.
  c.atom.runs.clear();
  const PllUser sharing[1] = {{0, true, false, 148500, RadeonPll::Ppll1}};
  CHECK(atom_set_pll(c.atom, c.access, c.chip, r, avivo_limits(), ArrayView<const PllUser>(sharing, 1), &out) == AtomCall::Ok);
  CHECK(c.order() == (std::vector<uint32_t>{cmd::kAdjustDisplayPll, cmd::kSetPixelClock, cmd::kEnableSpreadSpectrumOnPPLL}));
  c.atom.runs.clear();
  r.ss_enabled = false;
  CHECK(atom_set_pll(c.atom, c.access, c.chip, r, avivo_limits(), ArrayView<const PllUser>(), &out) == AtomCall::Ok && !out.ss_programmed);
  CHECK(c.order() == (std::vector<uint32_t>{cmd::kAdjustDisplayPll, cmd::kEnableSpreadSpectrumOnPPLL, cmd::kSetPixelClock}));
  // A failing SetPixelClock: the failure, and no SS on.
  c.atom.runs.clear();
  r.ss_enabled = true;
  c.atom.fail_run = 2;
  CHECK(atom_set_pll(c.atom, c.access, c.chip, r, avivo_limits(), ArrayView<const PllUser>(), &out) == AtomCall::Failed && c.atom.runs.size() == 3);
  c.atom.fail_run = -1;
  // No PLL, a zero clock, limits with no solution: nothing runs.
  c.atom.runs.clear();
  AtomPllRequest none = r;
  none.pll = RadeonPll::None;
  CHECK(atom_set_pll(c.atom, c.access, c.chip, none, avivo_limits(), ArrayView<const PllUser>(), &out) == AtomCall::NotApplicable);
  none = r;
  none.mode_clock_khz = 0;
  CHECK(atom_set_pll(c.atom, c.access, c.chip, none, avivo_limits(), ArrayView<const PllUser>(), &out) == AtomCall::BadArgument);
  CHECK(c.atom.runs.empty());
  PllLimits empty;
  CHECK(atom_set_pll(c.atom, c.access, c.chip, r, empty, ArrayView<const PllUser>(), &out) == AtomCall::BadArgument);
  CHECK(c.order() == std::vector<uint32_t>{cmd::kAdjustDisplayPll});

  // TV on AVIVO: the legacy search; RV515 has no AdjustDisplayPll.
  Card tv(Family::RV515);
  tv.atom.table(cmd::kSetPixelClock, 1, 2);
  AtomPllRequest t = request(65000, def::kAtomEncoderModeTv);
  t.tv = true;
  PllLimits legacy = avivo_limits();
  legacy.pll_in_min = 40, legacy.pll_in_max = 500;   // the legacy search keeps the comparison frequency in range
  CHECK(atom_set_pll(tv.atom, tv.access, tv.chip, t, legacy, ArrayView<const PllUser>(), &out) == AtomCall::Ok);
  atom_pll_flags(tv.chip, t, &legacy);
  CHECK(compute_pll_legacy(legacy, 65000, &expect) && out.dividers.fb_div == expect.fb_div && out.dividers.post_div == expect.post_div);
  CHECK(tv.order() == std::vector<uint32_t>{cmd::kSetPixelClock});

  // DCE5 HDMI at 12 bpc: SetPixelClock gets the deep-colour clock (without AdjustDisplayPll, the mode clock is the search clock).
  Card barts(Family::Barts);
  barts.atom.table(cmd::kSetPixelClock, 1, 5);
  AtomPllRequest h = request(148500, def::kAtomEncoderModeHdmi);
  h.bpc = 12, h.pll = RadeonPll::Ppll2;
  barts.atom.table(cmd::kAdjustDisplayPll, 1, 3);
  barts.atom.answer = [](uint32_t index, AtomArgs& a, std::vector<uint8_t>&) {
    if (index == cmd::kAdjustDisplayPll) a.put32(0, 22275);
  };
  CHECK(atom_set_pll(barts.atom, barts.access, barts.chip, h, avivo_limits(), ArrayView<const PllUser>(), &out) == AtomCall::Ok);
  CHECK(F::u16(barts.atom.of(cmd::kAdjustDisplayPll)[0], 0) == 22275 && F::u16(barts.atom.of(cmd::kSetPixelClock)[0], 2) == 22275);
  CHECK(F::u8(barts.atom.of(cmd::kSetPixelClock)[0], 11) == 0x04);
  // Juniper (DCE4) at 12 bpc: the mode clock.
  c.atom.runs.clear();
  h.pll = RadeonPll::Ppll1;
  CHECK(atom_set_pll(c.atom, c.access, c.chip, h, avivo_limits(), ArrayView<const PllUser>(), &out) == AtomCall::Ok);
  CHECK(F::u16(c.atom.of(cmd::kSetPixelClock)[0], 2) == 14850);
}

void disp_eng() {
  RadeonSpreadSpectrum dcpll = ss_entry();
  Card j(Family::Juniper);
  j.atom.table(cmd::kSetPixelClock, 1, 5);
  CHECK(atom_disp_eng_pll_init(j.atom, j.access, j.chip, 60000, &dcpll) == AtomCall::Ok);
  CHECK(j.order() == (std::vector<uint32_t>{cmd::kEnableSpreadSpectrumOnPPLL, cmd::kSetPixelClock, cmd::kEnableSpreadSpectrumOnPPLL}));
  const F::Run set = j.atom.runs[1];
  CHECK(F::u8(set, 0) == def::kAtomCrtcInvalid && F::u16(set, 2) == 60000 && F::u8(set, 8) == def::kAtomDcpll);
  CHECK(F::u8(j.atom.runs[0], 2) == (1 | 0x08) && F::u8(j.atom.runs[0], 3) == 0 && F::u8(j.atom.runs[2], 3) == 1);
  j.atom.runs.clear();
  CHECK(atom_disp_eng_pll_init(j.atom, j.access, j.chip, 60000, nullptr) == AtomCall::Ok && j.order() == std::vector<uint32_t>{cmd::kSetPixelClock});
  // v1.6 on DCE5 (DCPLL), DCE6 (PPLL0), DCE6.1 and DCE8 (EXT_PLL1); DCE6 never touches SS.
  struct Case {
    Family family;
    uint32_t flags;
    uint8_t pll;
  } cases[] = {{Family::Barts, flag::kPcie, def::kAtomDcpll}, {Family::Tahiti, flag::kPcie, def::kAtomPpll0},
               {Family::Aruba, flag::kIgp, def::kAtomExtPll1}, {Family::Bonaire, flag::kPcie, def::kAtomExtPll1}};
  for (const Case& k : cases) {
    Card x(k.family, k.flags);
    x.atom.table(cmd::kSetPixelClock, 1, 6);
    CHECK(atom_disp_eng_pll_init(x.atom, x.access, x.chip, 80000, &dcpll) == AtomCall::Ok);
    const F::Run s = x.atom.of(cmd::kSetPixelClock)[0];
    CHECK(F::u32(s, 0) == 80000 && F::u8(s, 8) == k.pll);
    CHECK(x.atom.of(cmd::kEnableSpreadSpectrumOnPPLL).size() == (x.chip.dce6() ? 0u : 2u));
  }
  Card old(Family::RV770);
  CHECK(atom_disp_eng_pll_init(old.atom, old.access, old.chip, 60000, &dcpll) == AtomCall::NotApplicable && old.atom.runs.empty());
  j.atom.table(cmd::kSetPixelClock, 1, 3);
  j.atom.runs.clear();
  CHECK(atom_disp_eng_pll_init(j.atom, j.access, j.chip, 60000, nullptr) == AtomCall::UnknownRevision && j.atom.runs.empty());
  j.atom.table(cmd::kSetPixelClock, 1, 5);
  j.atom.fail_run = 1;
  CHECK(atom_disp_eng_pll_init(j.atom, j.access, j.chip, 60000, &dcpll) == AtomCall::Failed && j.atom.runs.size() == 2);
}

void pll_off() {
  Card bonaire(Family::Bonaire);
  bonaire.atom.table(cmd::kSetPixelClock, 1, 6);
  const PllUser users[2] = {{0, true, false, 148500, RadeonPll::Ppll0}, {1, true, false, 148500, RadeonPll::Ppll2}};
  // CRTC 0 is being disabled: its own entry does not keep PPLL0 on; PPLL2 is CRTC 1's.
  CHECK(atom_pll_off(bonaire.atom, bonaire.chip, 0, RadeonPll::Ppll0, ArrayView<const PllUser>(users, 2)) == AtomCall::Ok);
  const F::Run r = bonaire.atom.runs.back();
  CHECK(F::u32(r, 0) == 0 && F::u16(r, 4) == 0 && F::u8(r, 8) == 2 && F::u8(r, 11) == 0);
  CHECK(atom_pll_off(bonaire.atom, bonaire.chip, 0, RadeonPll::Ppll2, ArrayView<const PllUser>(users, 2)) == AtomCall::NotApplicable);
  CHECK(atom_pll_off(bonaire.atom, bonaire.chip, 0, RadeonPll::Dcpll, ArrayView<const PllUser>()) == AtomCall::NotApplicable);
  CHECK(atom_pll_off(bonaire.atom, bonaire.chip, 0, RadeonPll::None, ArrayView<const PllUser>()) == AtomCall::NotApplicable);
  // PPLL0 stays on on Tahiti; PPLL1 goes off on Juniper with v1.5 (CRTC and PLL, zero clock).
  Card tahiti(Family::Tahiti);
  tahiti.atom.table(cmd::kSetPixelClock, 1, 6);
  CHECK(atom_pll_off(tahiti.atom, tahiti.chip, 0, RadeonPll::Ppll0, ArrayView<const PllUser>()) == AtomCall::NotApplicable && tahiti.atom.runs.empty());
  Card j(Family::Juniper);
  j.atom.table(cmd::kSetPixelClock, 1, 5);
  CHECK(atom_pll_off(j.atom, j.chip, 3, RadeonPll::Ppll1, ArrayView<const PllUser>()) == AtomCall::Ok);
  CHECK(F::u8(j.atom.runs.back(), 0) == 3 && F::u16(j.atom.runs.back(), 2) == 0 && F::u8(j.atom.runs.back(), 8) == 0);
  // v1.1 cannot: NotApplicable.
  Card rv515(Family::RV515);
  rv515.atom.table(cmd::kSetPixelClock, 1, 1);
  CHECK(atom_pll_off(rv515.atom, rv515.chip, 0, RadeonPll::Ppll1, ArrayView<const PllUser>()) == AtomCall::NotApplicable && rv515.atom.runs.empty());
}

void ss_source() {
  const AmdRadeonChip dce4(Family::Juniper, flag::kPcie, 0), dce3(Family::RV770, flag::kPcie, 0);
  SsLookup l = atom_ss_lookup(dce4, def::kAtomEncoderModeDp, 148500, 270000, 0);
  CHECK(l.table == SsTable::AsicInternal && l.id == def::kAsicInternalSsOnDp && l.clock_10khz == 27000);
  CHECK(atom_ss_lookup(dce3, def::kAtomEncoderModeDp, 148500, 270000, 0).table == SsTable::None);
  l = atom_ss_lookup(dce4, def::kAtomEncoderModeLvds, 70000, 0, 3);
  CHECK(l.table == SsTable::AsicInternal && l.id == 3 && l.clock_10khz == 7000);
  l = atom_ss_lookup(dce3, def::kAtomEncoderModeLvds, 70000, 0, 3);
  CHECK(l.table == SsTable::Ppll && l.id == 3);
  CHECK(atom_ss_lookup(dce4, def::kAtomEncoderModeDvi, 148500, 0, 0).id == def::kAsicInternalSsOnTmds);
  CHECK(atom_ss_lookup(dce4, def::kAtomEncoderModeHdmi, 148500, 0, 0).id == def::kAsicInternalSsOnHdmi);
  CHECK(atom_ss_lookup(dce3, def::kAtomEncoderModeHdmi, 148500, 0, 0).table == SsTable::None);
  CHECK(atom_ss_lookup(dce4, def::kAtomEncoderModeCrt, 148500, 0, 0).table == SsTable::None);
}

}  // namespace

int main() {
  flags();
  deep_colour();
  adjust();
  set_pixel_clock();
  ss_amount();
  program_ss();
  set_pll();
  disp_eng();
  pll_off();
  ss_source();
  if (g_failed) {
    printf("AmdRadeonAtomPllTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonAtomPllTest: all passed\n");
  return 0;
}
