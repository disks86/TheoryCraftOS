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

// The CD clock (document 12.8) against a register model with a CD PLL, DPLL0 and a pcode that follow what is written: the operating
// point tables, limits, voltage levels and pipe minimums; Skylake DPLL0 programming and its start-up (kept, decimal fixed, reprogrammed);
// Broxton's PLL and pcode; a version 11 PLL change and a divider-only change synchronised to a pipe; ADL-P crawl; Meteor Lake crawl and
// squash through the mid point with the audio divider; Lunar Lake's MDCLK ratio; Nova Lake's Wa_13012396614; DG2's pcode word; the raw
// clock per PCH; and the failures: a PLL that does not lock, a pcode that never gets ready, a dead device, a point outside the table.
#include <stdint.h>
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCdclk.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using Pc = IntelDisplaySklPcode;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_for(uint16_t id, uint8_t version, uint8_t release = 0, uint32_t ref = 0) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, release, Stepping{}, &info);
  CHECK(ok);
  if (ref) info.reference_khz = ref;
  return info;
}

// True when the first write to `first` comes before the first write to `second`.
bool first_write_before(const RegisterModel& r, uint64_t first, uint64_t second) {
  const auto all = r.writes();
  size_t a = all.size(), b = all.size();
  for (size_t i = all.size(); i-- > 0;) {
    if (all[i].offset == first) a = i;
    if (all[i].offset == second) b = i;
  }
  return a < b;
}

constexpr uint32_t kLock = 1u << 30, kEnable = 1u << 31, kFreqReq = 1u << 23, kFreqAck = 1u << 22;

// The display with its CD PLL, DPLL0 and pcode.
struct Machine : ICdclkHooks {
  RegisterModel r{"display", 0x200000};
  FakeDriverTime time;
  bool pll_stuck = false, pcode_never_ready = false;
  uint32_t pcode_commands = 0, last_pcode_mbox = 0, last_pcode_data = 0;
  uint32_t vblank_waits = 0;
  uint8_t vblank_pipe = 0xFF;
  uint32_t max_cdclk_seen = 0;
  uint32_t squash_writes = 0;
  Machine() {
    r.define(reg::kLcpll1Ctl).on_write([this](uint64_t v) {
      if (pll_stuck) return;
      r.poke(reg::kLcpll1Ctl, (v & kEnable) ? (v | kLock) : (v & ~uint64_t(kLock)));
    });
    r.define(reg::kBxtDePllEnable).on_write([this](uint64_t v) {
      if (pll_stuck) return;
      uint64_t s = (v & kEnable) ? (v | kLock) : (v & ~uint64_t(kLock));
      s = (v & kFreqReq) ? (s | kFreqAck) : (s & ~uint64_t(kFreqAck));
      r.poke(reg::kBxtDePllEnable, s);
    });
    r.define(Pc::kMailbox).on_write([this](uint64_t v) {
      const uint32_t mbox = uint32_t(v);
      if (!(mbox & Pc::kReady)) return;
      ++pcode_commands;
      last_pcode_mbox = mbox & ~Pc::kReady;
      last_pcode_data = uint32_t(r.peek(Pc::kData0));
      if (last_pcode_mbox == pcode::kCdclkControl) r.poke(Pc::kData0, pcode_never_ready ? 0u : 1u);
      r.poke(Pc::kMailbox, mbox & ~(Pc::kReady | 0xFFu));
    });
  }
  void wait_vblank(uint8_t pipe) override {
    ++vblank_waits;
    vblank_pipe = pipe;
  }
};

void test_tables() {
  const DisplayInfo skl = info_for(0x1916, 9), bxt = info_for(0x5A84, 9), glk = info_for(0x3184, 10);
  const DisplayInfo icl = info_for(0x8A52, 11, 0, 24000), jsl = info_for(0x4E71, 11, 0, 24000), tgl = info_for(0x9A49, 12, 0, 19200);
  const DisplayInfo rkl = info_for(0x4C8A, 12, 0, 38400), adlp = info_for(0x46A6, 13, 0, 38400), rplu = info_for(0xA7A1, 13, 0, 24000);
  const DisplayInfo dg2 = info_for(0x56A0, 13), mtl = info_for(0x7D41, 14), bmg = info_for(0xE20B, 14, 1), lnl = info_for(0x64A0, 20);
  const DisplayInfo ptl = info_for(0xB080, 30), wcl = info_for(0xFD80, 30, 2), nvl = info_for(0xD750, 35);
  CHECK(cdclk_reference_khz(skl) == 24000 && cdclk_reference_khz(bxt) == 19200 && cdclk_reference_khz(tgl) == 19200);
  CHECK(cdclk_reference_khz(dg2) == 38400 && cdclk_reference_khz(lnl) == 38400);
  CHECK(cdclk_points(bxt, 19200).size() == 5 && cdclk_points(glk, 19200).size() == 3);
  CHECK(cdclk_points(icl, 24000).size() == 6 && cdclk_points(icl, 24000)[5].ratio == 54);
  CHECK(cdclk_points(rkl, 38400)[5].ratio == 68 && cdclk_points(tgl, 25000).size() == 0);
  CHECK(cdclk_points(adlp, 38400)[0].cdclk_khz == 179200 && cdclk_points(rplu, 24000)[3].cdclk_khz == 480000);
  CHECK(cdclk_points(dg2, 38400).size() == 13 && cdclk_points(dg2, 38400)[0].waveform == 0x8888);
  CHECK(cdclk_points(mtl, 38400).size() == 6 && cdclk_points(bmg, 38400).size() == 1 && cdclk_points(lnl, 38400).size() == 21);
  CHECK(cdclk_points(ptl, 38400).size() == 29 && cdclk_points(ptl, 38400)[9].cdclk_khz == 326400);
  CHECK(cdclk_points(nvl, 38400).size() == 31 && cdclk_points(nvl, 38400)[1].waveform == 0xAA54);
  // Every point is consistent with the formula (a divider exists).
  for (const DisplayInfo* info : {&icl, &tgl, &rkl, &adlp, &dg2, &mtl, &bmg, &lnl, &ptl, &nvl}) {
    const uint32_t ref = cdclk_reference_khz(*info);
    for (const CdclkPoint& p : cdclk_points(*info, ref)) CHECK(cdclk_divider(p.ratio * ref, p.cdclk_khz, p.waveform) != 0);
  }
  // ADL-P A step with 24 MHz: the 648000 point never matches.
  DisplayInfo adlp_a = adlp;
  adlp_a.stepping = step('A', 0);
  CHECK(cdclk_points(adlp_a, 24000).size() == 2 && cdclk_points(adlp_a, 38400).size() == 3);
  // Maxima.
  DisplayInfo skl_limited = skl;
  skl_limited.cdclk_limit_code = 1;
  CHECK(cdclk_max_khz(skl, 24000) == 675000 && cdclk_max_khz(skl_limited, 24000) == 540000);
  skl_limited.cdclk_limit_code = 3;
  CHECK(cdclk_max_khz(skl_limited, 24000, 8640000) == 308571);
  CHECK(cdclk_max_khz(bxt, 19200) == 624000 && cdclk_max_khz(glk, 19200) == 316800);
  CHECK(cdclk_max_khz(jsl, 24000) == 552000 && cdclk_max_khz(jsl, 19200) == 556800);
  CHECK(cdclk_max_khz(tgl, 24000) == 648000 && cdclk_max_khz(tgl, 38400) == 652800);
  CHECK(cdclk_max_khz(ptl, 38400) == 691200 && cdclk_max_khz(wcl, 38400) == 480000 && cdclk_max_khz(nvl, 38400) == 787200);
  // Voltage levels.
  CHECK(cdclk_voltage_level(skl, 337500) == 0 && cdclk_voltage_level(skl, 432000) == 1 && cdclk_voltage_level(skl, 675000) == 3);
  CHECK(cdclk_voltage_level(bxt, 624000) == 25 && cdclk_voltage_level(glk, 79200) == 4);
  CHECK(cdclk_voltage_level(icl, 312000) == 0 && cdclk_voltage_level(icl, 324000) == 1 && cdclk_voltage_level(icl, 648000) == 2);
  CHECK(cdclk_voltage_level(jsl, 180000) == 0 && cdclk_voltage_level(jsl, 324000) == 2 && cdclk_voltage_level(jsl, 552000) == 3);
  CHECK(cdclk_voltage_level(tgl, 326400) == 1 && cdclk_voltage_level(tgl, 480000) == 2 && cdclk_voltage_level(tgl, 652800) == 3);
  CHECK(cdclk_voltage_level(rplu, 480000) == 1 && cdclk_voltage_level(mtl, 480000) == 1 && cdclk_voltage_level(lnl, 556800) == 2);
  CHECK(cdclk_voltage_level(ptl, 691200) == 0 && cdclk_voltage_level(nvl, 787200) == 0);
  // Decimal and divider.
  CHECK(cdclk_decimal(337500) == 673 && cdclk_decimal(308571) == 615 && cdclk_decimal(24000) == 46 && cdclk_decimal(617143) == 1232);
  CHECK(cdclk_divider(1305600, 652800, 0) == 2 && cdclk_divider(1305600, 326400, 0) == 4 && cdclk_divider(1152000, 144000, 0) == 8);
  CHECK(cdclk_divider(1248000, 624000, 0) == 2 && cdclk_divider(1305600, 163200, 0x8888) == 2 && cdclk_divider(1305600, 300000, 0) == 0);
  CHECK(cdclk_divider(1036800, 345600, 0) == 3);
  // Skylake VCO frequencies.
  CHECK(cdclk_skl_frequency(8100000, 3) == 675000 && cdclk_skl_frequency(8640000, 2) == 308571 && cdclk_skl_frequency(1, 0) == 0);
}

void test_minimum_and_choice() {
  const DisplayInfo skl = info_for(0x1916, 9), glk = info_for(0x3184, 10), tgl = info_for(0x9A49, 12, 0, 38400);
  CdclkPipeLoad load;
  load.pixel_rate_khz = 533250;
  CHECK(cdclk_pipe_minimum(skl, load) == 533250 && cdclk_pipe_minimum(tgl, load) == 266625);
  CdclkPlaneLoad wide;
  wide.bytes_per_pixel = 8;
  load.planes = ArrayView<const CdclkPlaneLoad>(&wide, 1);
  CHECK(cdclk_pipe_minimum(skl, load) == 599907);   // x 9/8
  CHECK(cdclk_pipe_minimum(glk, load) == 333282);   // x 10/8 / 2
  // A 1.5 horizontal downscale: h' = 1 + min(2 x 0.5, 1) = 2 -> plane rate 2 x pixel rate, halved on 11+.
  CdclkPlaneLoad scaled;
  scaled.h_scale_16 = 0x18000;
  load.planes = ArrayView<const CdclkPlaneLoad>(&scaled, 1);
  load.pixel_rate_khz = 300000;
  CHECK(cdclk_pipe_minimum(tgl, load) == 300000);
  // Version 12 memory bandwidth: 300000 x 4 x 10 / 512 = 23438 (not the largest here); audio 2 x 96 MHz.
  load.planes = ArrayView<const CdclkPlaneLoad>();
  load.pixel_rate_khz = 100000;
  load.audio = true;
  CHECK(cdclk_pipe_minimum(tgl, load) == 192000);
  load.dp_hbr2_4_lanes = true;
  CHECK(cdclk_pipe_minimum(skl, load) == 432000 && cdclk_pipe_minimum(glk, load) == 316800 && cdclk_pipe_minimum(tgl, load) == 192000);
  CdclkPipeLoad empty;
  CHECK(cdclk_pipe_minimum(tgl, empty) == 0);
  // Choice.
  CdclkConfig c;
  CHECK(cdclk_choose(tgl, 38400, 200000, 1, 0, &c) && c.cdclk_khz == 307200 && c.vco_khz == 16 * 38400 && c.voltage == 0);
  CHECK(cdclk_choose(tgl, 38400, 600000, 1, 0, &c) && c.cdclk_khz == 652800 && c.voltage == 3);
  CHECK(!cdclk_choose(tgl, 38400, 700000, 1, 0, &c));
  CHECK(cdclk_choose(skl, 24000, 400000, 1, 8640000, &c) && c.cdclk_khz == 432000 && c.vco_khz == 8640000);
  CHECK(cdclk_choose(glk, 19200, 0, 2, 0, &c) && c.cdclk_khz == 316800);   // 2 x 96 MHz with two pipes
  CHECK(cdclk_choose(glk, 19200, 0, 1, 0, &c) && c.cdclk_khz == 79200);
  CHECK(cdclk_lowest(skl, 24000).cdclk_khz == 337500 && cdclk_bypass(skl, 24000).cdclk_khz == 24000);
  CHECK(cdclk_bypass(tgl, 38400).cdclk_khz == 38400 && cdclk_bypass(tgl, 38400).vco_khz == 0);
}

void test_change_classes() {
  const DisplayInfo icl = info_for(0x8A52, 11, 0, 38400), adlp = info_for(0x46A6, 13, 0, 38400), mtl = info_for(0x7D41, 14);
  const DisplayInfo skl = info_for(0x1916, 9);
  CdclkConfig a{652800, 1305600, 38400, 0, 3}, b{326400, 1305600, 38400, 0, 1}, c{556800, 1113600, 38400, 0, 2};
  CHECK(cdclk_change_without_modeset(icl, a, b));     // divider only
  CHECK(!cdclk_change_without_modeset(icl, a, c));    // PLL change: pipes off
  CHECK(cdclk_change_without_modeset(adlp, a, c));    // crawl
  CHECK(cdclk_change_without_modeset(mtl, a, c) && cdclk_change_without_modeset(mtl, a, b));
  CdclkConfig off{38400, 0, 38400, 0, 0};
  CHECK(!cdclk_change_without_modeset(mtl, a, off));
  CHECK(!cdclk_change_without_modeset(skl, CdclkConfig{337500, 8100000, 24000, 0, 0}, CdclkConfig{450000, 8100000, 24000, 0, 1}));
  CHECK(cdclk_has_crawl(adlp) && !cdclk_has_squash(adlp) && cdclk_has_squash(info_for(0x56A0, 13)) && !cdclk_has_crawl(icl));
}

void test_skylake() {
  Machine m;
  const DisplayInfo skl = info_for(0x1916, 9);
  Pc pcode(m.r, m.time);
  IntelDisplaySklCdclk cd(m.r, m.time, skl, pcode, nullptr, m);
  // Start-up with nothing programmed: the lowest point with VCO 8100.
  bool kept = true;
  CHECK(cd.init(&kept) == CdclkStatus::Ok && !kept);
  CHECK(cd.current().cdclk_khz == 337500 && cd.current().vco_khz == 8100000);
  CHECK((m.r.peek(reg::kLcpll1Ctl) & kLock) != 0);
  const uint32_t dpll = uint32_t(m.r.peek(reg::kDpllCtrl1));
  CHECK((dpll & 0x3Fu) == (reg::DpllCtrl1Override(0) | (reg::kDpllCtrl1LinkRate810 << 1)));
  CHECK(m.r.peek(reg::kCdclkCtl) == (reg::kCdclkFreq337308 | 673u));   // override cleared at the end
  CHECK(m.pcode_commands == 2 && m.last_pcode_mbox == pcode::kCdclkControl && m.last_pcode_data == 0);   // prepare, then level 0
  // 540000 on the same VCO: no PLL touch.
  m.r.clear_log();
  CdclkConfig c;
  CHECK(cdclk_choose(skl, 24000, 500000, 1, 8100000, &c));
  CHECK(cd.set(c) == CdclkStatus::Ok);
  CHECK(m.r.writes_to(reg::kLcpll1Ctl).empty() && m.r.writes_to(reg::kDpllCtrl1).empty());
  CHECK(m.r.peek(reg::kCdclkCtl) == (reg::kCdclkFreq540 | 1078u) && m.last_pcode_data == 2);
  // Override set, then select cleared, then the new values, then override cleared.
  const auto ctl = m.r.writes_to(reg::kCdclkCtl);
  CHECK(ctl.size() == 4 && (ctl[0] & (1u << 19)) && (ctl[1] & 0x0C0007FFu) == 0 && (ctl[3] & (1u << 19)) == 0);
  // To VCO 8640: DPLL0 off, link rate 1080, back on.
  CHECK(cdclk_choose(skl, 24000, 600000, 1, 8640000, &c) && c.cdclk_khz == 617143);
  CHECK(cd.set(c) == CdclkStatus::Ok);
  CHECK(((m.r.peek(reg::kDpllCtrl1) >> 1) & 7u) == reg::kDpllCtrl1LinkRate1080 && m.r.peek(reg::kCdclkCtl) == (reg::kCdclkFreq675617 | 1232u));
  // Start-up keeps that, and fixes a wrong decimal in place.
  IntelDisplaySklCdclk again(m.r, m.time, skl, pcode, nullptr, m);
  m.r.poke(reg::kCdclkCtl, reg::kCdclkFreq675617 | 1000u);
  m.r.clear_log();
  CHECK(again.init(&kept) == CdclkStatus::Ok && kept && again.current().cdclk_khz == 617143);
  CHECK(m.r.wrote_exactly({{reg::kCdclkCtl, reg::kCdclkFreq675617 | 1232u}}));
  // Another field set: reprogrammed.
  m.r.poke(reg::kCdclkCtl, reg::kCdclkFreq675617 | 1232u | (1u << 19));
  CHECK(again.init(&kept) == CdclkStatus::Ok && !kept);
  // Uninit: the bypass with DPLL0 off.
  CHECK(again.uninit() == CdclkStatus::Ok);
  CHECK((m.r.peek(reg::kLcpll1Ctl) & (kLock | kEnable)) == 0 && again.current().cdclk_khz == 24000);
  // A DPLL0 that does not lock.
  m.pll_stuck = true;
  CHECK(again.set(cdclk_lowest(skl, 24000)) == CdclkStatus::PllTimeout);
  m.pll_stuck = false;
  // Pcode never ready: nothing changes.
  m.pcode_never_ready = true;
  m.r.clear_log();
  CHECK(again.set(cdclk_lowest(skl, 24000)) == CdclkStatus::PcodeFailed && m.r.writes_to(reg::kCdclkCtl).empty());
  m.pcode_never_ready = false;
  // Not in the table.
  CHECK(again.set(CdclkConfig{400000, 8100000, 24000, 0, 1}) == CdclkStatus::NotInTable);
  // Dead.
  m.r.set_dead(true);
  CHECK(again.init() == CdclkStatus::DeviceNotAnswering);
}

void test_broxton() {
  Machine m;
  const DisplayInfo bxt = info_for(0x5A84, 9);
  Pc pcode(m.r, m.time);
  IntelDisplaySklCdclk cd(m.r, m.time, bxt, pcode, nullptr, m);
  CdclkConfig c;
  CHECK(cdclk_choose(bxt, 19200, 600000, 1, 0, &c) && c.cdclk_khz == 624000 && c.vco_khz == 65 * 19200);
  CHECK(cd.set(c) == CdclkStatus::Ok);
  CHECK(m.r.peek(reg::kBxtDePllCtl) == 65 && (m.r.peek(reg::kBxtDePllEnable) & kLock));
  CHECK(m.r.peek(reg::kCdclkCtl) == (reg::kBxtCdclkCd2xPipeNone | (1u << 16) | 1246u));   // divider 2 (field 0), precharge
  CHECK(m.last_pcode_mbox == pcode::kDeWriteFreqReq && m.last_pcode_data == 25);
  // 144000 on 1152000: a PLL change (ratio 60), divider 8.
  CHECK(cdclk_choose(bxt, 19200, 100000, 1, 0, &c) && c.cdclk_khz == 144000);
  CHECK(cd.set(c) == CdclkStatus::Ok);
  CHECK(m.r.peek(reg::kBxtDePllCtl) == 60 && m.r.peek(reg::kCdclkCtl) == (reg::kBxtCdclkCd2xDivSel4 | reg::kBxtCdclkCd2xPipeNone | 286u));
  // Read-out matches.
  CdclkConfig hw;
  CHECK(cd.read_out(&hw) == CdclkStatus::Ok && hw.cdclk_khz == 144000 && hw.vco_khz == 1152000);
  // 288000 on the same PLL synchronised to pipe B: the pipe select and a vblank wait.
  CHECK(cdclk_choose(bxt, 19200, 200000, 1, 0, &c) && c.cdclk_khz == 288000);
  CHECK(cd.set(c, kPipeB, 1) == CdclkStatus::Ok);
  CHECK(m.vblank_waits == 1 && m.vblank_pipe == kPipeB && (m.r.peek(reg::kCdclkCtl) & reg::kBxtCdclkCd2xPipeMask.mask()) == reg::BxtCdclkCd2xPipe(kPipeB));
}

void test_icl_and_adlp() {
  Machine m;
  const DisplayInfo icl = info_for(0x8A52, 11, 0, 38400);
  Pc pcode(m.r, m.time);
  IntelDisplaySklCdclk cd(m.r, m.time, icl, pcode, nullptr, m);
  CHECK(cd.init() == CdclkStatus::Ok && cd.current().cdclk_khz == 172800);
  CHECK(m.r.peek(reg::kBxtDePllEnable) == (9u | kEnable | kLock));
  CdclkConfig c;
  CHECK(cdclk_choose(icl, 38400, 600000, 1, 0, &c) && cd.set(c) == CdclkStatus::Ok);
  // The PLL was turned off (ratio 9) and on again at ratio 34.
  const auto pll = m.r.writes_to(reg::kBxtDePllEnable);
  CHECK(pll.size() >= 3 && pll[pll.size() - 2] == 34 && pll.back() == (34u | kEnable));
  CHECK(m.r.peek(reg::kCdclkCtl) == (reg::kIclCdclkCd2xPipeNone | 1304u));
  // Divider-only change to 326400 synchronised to pipe C: CD2X /2 (field 2), pipe select 2 x pipe.
  CHECK(cdclk_choose(icl, 38400, 310000, 1, 0, &c) && c.cdclk_khz == 326400);
  m.r.clear_log();
  CHECK(cd.set(c, kPipeC, 1) == CdclkStatus::Ok);
  CHECK(m.r.writes_to(reg::kBxtDePllEnable).empty());
  CHECK(m.r.peek(reg::kCdclkCtl) == (reg::kBxtCdclkCd2xDivSel2 | reg::kIclCdclkCd2xPipeMask.place(4) | 651u) && m.vblank_pipe == kPipeC);
  // Start-up keeps this (the pipe select is ignored).
  IntelDisplaySklCdclk again(m.r, m.time, icl, pcode, nullptr, m);
  bool kept = false;
  CHECK(again.init(&kept) == CdclkStatus::Ok && kept && again.current().cdclk_khz == 326400);

  // ADL-P crawl: 652800 -> 556800 with FREQ_REQ.
  Machine a;
  const DisplayInfo adlp = info_for(0x46A6, 13, 0, 38400);
  Pc apcode(a.r, a.time);
  IntelDisplaySklCdclk acd(a.r, a.time, adlp, apcode, nullptr, a);
  CHECK(cdclk_choose(adlp, 38400, 600000, 1, 0, &c) && acd.set(c) == CdclkStatus::Ok);
  a.r.clear_log();
  CHECK(cdclk_choose(adlp, 38400, 500000, 1, 0, &c) && c.cdclk_khz == 556800);
  CHECK(acd.set(c, kPipeA, 1) == CdclkStatus::Ok);
  CHECK(a.r.writes_to(reg::kBxtDePllEnable).size() == 3);
  CHECK(a.r.writes_to(reg::kBxtDePllEnable)[1] == (29u | kEnable | kFreqReq) && a.r.peek(reg::kBxtDePllEnable) == (29u | kEnable | kLock));
  CHECK((a.r.peek(reg::kCdclkCtl) & reg::kIclCdclkCd2xPipeMask.mask()) == reg::kIclCdclkCd2xPipeNone);   // PLL changed: no sync
  // Audio time stamps (13+): disabled during the change, then N and M with enable.
  CHECK(a.r.peek(reg::kAudTsCdclkN) == 556800u * 60u / 24000u && a.r.peek(reg::kAudTsCdclkM) == (60u | (1u << 31)));
  // Crawl that never acknowledges.
  a.pll_stuck = true;
  CHECK(cdclk_choose(adlp, 38400, 300000, 1, 0, &c) && acd.set(c) == CdclkStatus::PllTimeout);
}

void test_meteor_lake_mid_point() {
  Machine m;
  const DisplayInfo mtl = info_for(0x7D41, 14);
  Pc pcode(m.r, m.time);
  IntelDisplaySklCdclk cd(m.r, m.time, mtl, pcode, nullptr, m);
  CdclkConfig c;
  CHECK(cdclk_choose(mtl, 38400, 400000, 1, 0, &c) && c.cdclk_khz == 480000 && cd.set(c) == CdclkStatus::Ok);
  CHECK(m.pcode_commands == 0);   // version 14: PM demand, not pcode
  // 480000 (ratio 25, no squash) -> 192000 (ratio 16, 0xB6B6): fewer pulses, so the mid point is (new VCO, old waveform) = 307200.
  m.r.clear_log();
  CHECK(cdclk_choose(mtl, 38400, 190000, 1, 0, &c) && c.cdclk_khz == 192000);
  CHECK(cd.set(c) == CdclkStatus::Ok);
  const auto pll = m.r.writes_to(reg::kBxtDePllEnable);
  CHECK(pll.size() == 3 && pll[1] == (16u | kEnable | kFreqReq));   // one crawl, in the mid step
  const auto squash = m.r.writes_to(reg::kCdclkSquashCtl);
  CHECK(squash.size() == 3 && squash[0] == 0 && squash[1] == 0);   // mid: unsquashed; final: squash off first (14.00), then the waveform
  CHECK(squash[2] == ((1u << 31) | (15u << 24) | 0xB6B6u));
  CdclkConfig hw;
  CHECK(cd.read_out(&hw) == CdclkStatus::Ok && hw.cdclk_khz == 192000 && hw.waveform == 0xB6B6 && hw.vco_khz == 614400);
  // Back up: more pulses, so the mid point is (old VCO, new waveform).
  m.r.clear_log();
  CHECK(cdclk_choose(mtl, 38400, 400000, 1, 0, &c) && cd.set(c) == CdclkStatus::Ok);
  CHECK(m.r.writes_to(reg::kCdclkSquashCtl).front() == 0 && m.r.peek(reg::kBxtDePllEnable) == (25u | kEnable | kLock));
}

void test_lunar_lake_and_nova_lake() {
  Machine m;
  const DisplayInfo lnl = info_for(0x64A0, 20);
  Pc pcode(m.r, m.time);
  IntelDisplaySklDbuf dbuf(m.r, m.time, lnl);
  IntelDisplaySklCdclk cd(m.r, m.time, lnl, pcode, &dbuf, m);
  CdclkConfig c;
  CHECK(cdclk_choose(lnl, 38400, 600000, 1, 0, &c) && c.cdclk_khz == 612000 && cd.set(c) == CdclkStatus::Ok);
  CHECK(m.r.peek(reg::kCdclkCtl) == (reg::kMdclkSourceSelCdclkPll | reg::kIclCdclkCd2xPipeNone));   // no decimal on 20+
  CHECK(m.r.peek(reg::kMbusCtl) == (2u << 13));                      // ceil(1305600 / 612000) = 3, field ratio - 1, after the rise
  // Down to 153600 (ratio 16): MDCLK/CDCLK = 614400 / 153600 = 4, programmed before the change.
  CHECK(cdclk_choose(lnl, 38400, 100000, 1, 0, &c) && c.cdclk_khz == 153600);
  m.r.clear_log();
  CHECK(cd.set(c) == CdclkStatus::Ok);
  CHECK(m.r.peek(reg::kMbusCtl) == (3u << 13));
  CHECK(first_write_before(m.r, reg::kMbusCtl, reg::kBxtDePllEnable));

  // Nova Lake 35.00: turning the PLL off first moves MDCLK to CD2X (Wa_13012396614), and the bypass keeps CD2X.
  Machine n;
  const DisplayInfo nvl = info_for(0xD750, 35);
  Pc npcode(n.r, n.time);
  IntelDisplaySklDbuf ndbuf(n.r, n.time, nvl);
  IntelDisplaySklCdclk ncd(n.r, n.time, nvl, npcode, &ndbuf, n);
  CHECK(cdclk_choose(nvl, 38400, 780000, 1, 0, &c) && c.cdclk_khz == 787200 && ncd.set(c) == CdclkStatus::Ok);
  CHECK(n.r.peek(reg::kCdclkCtl) == reg::kMdclkSourceSelCdclkPll && n.r.peek(reg::kCdclkSquashCtl) == ((1u << 31) | (15u << 24) | 0xFFFFu));
  n.r.clear_log();
  CHECK(ncd.uninit() == CdclkStatus::Ok);
  const auto ctl = n.r.writes_to(reg::kCdclkCtl);
  CHECK(ctl.size() == 2 && ctl[0] == reg::kMdclkSourceSelCd2xclk && ctl[1] == reg::kMdclkSourceSelCd2xclk);
  CHECK(first_write_before(n.r, reg::kCdclkCtl, reg::kBxtDePllEnable) && (n.r.peek(reg::kBxtDePllEnable) & kLock) == 0);
}

void test_dg2_pcode() {
  Machine m;
  const DisplayInfo dg2 = info_for(0x56A0, 13);
  Pc pcode(m.r, m.time);
  IntelDisplaySklCdclk cd(m.r, m.time, dg2, pcode, nullptr, m);
  CdclkConfig c;
  CHECK(cdclk_choose(dg2, 38400, 300000, 2, 0, &c) && c.cdclk_khz == 326400 && c.waveform == 0xAAAA);
  CHECK(cd.set(c, IntelDisplaySklCdclk::kNoPipe, 2) == CdclkStatus::Ok);
  // After: voltage 1, 327 MHz valid, the pipe count did not fall (not valid).
  CHECK(m.last_pcode_data == pcode::display_to_pcode(327, true, 2, false, 1));
  CHECK(m.r.peek(reg::kCdclkSquashCtl) == ((1u << 31) | (15u << 24) | 0xAAAAu));
  // One pipe fewer, same clock: before (voltage 3, no clock), after (the real voltage, pipe count valid).
  CHECK(cd.set(c, IntelDisplaySklCdclk::kNoPipe, 1) == CdclkStatus::Ok);
  CHECK(m.last_pcode_data == pcode::display_to_pcode(327, false, 1, true, 1));
}

void test_rawclk() {
  Machine m;
  Pc pcode(m.r, m.time);
  const DisplayInfo tgl = info_for(0x9A49, 12, 0, 38400);
  IntelDisplaySklCdclk cd(m.r, m.time, tgl, pcode, nullptr, m);
  uint32_t khz = 0;
  m.r.poke(reg::kSfuseStrap, 1u << 8);
  CHECK(cd.program_rawclk(PchType::Tgp, &khz) == CdclkStatus::Ok && khz == 24000 && m.r.peek(reg::kPchRawclkFreq) == (24u << 16));
  m.r.poke(reg::kSfuseStrap, 0);
  CHECK(cd.program_rawclk(PchType::Icp, &khz) == CdclkStatus::Ok && khz == 19200);
  CHECK(m.r.peek(reg::kPchRawclkFreq) == ((19u << 16) | (4u << 26) | (1u << 11)));
  CHECK(cd.program_rawclk(PchType::Cnp, &khz) == CdclkStatus::Ok && m.r.peek(reg::kPchRawclkFreq) == ((19u << 16) | (4u << 26)));
  CHECK(cd.program_rawclk(PchType::Dg1, &khz) == CdclkStatus::Ok && khz == 38400);
  CHECK(m.r.peek(reg::kPchRawclkFreq) == ((37u << 16) | (4u << 26) | (2u << 11)));
  m.r.clear_log();
  CHECK(cd.program_rawclk(PchType::Mtl, &khz) == CdclkStatus::Ok && khz == 38400 && m.r.write_count() == 0);
  m.r.poke(reg::kPchRawclkFreq, 24);
  CHECK(cd.program_rawclk(PchType::Spt, &khz) == CdclkStatus::Ok && khz == 24000);
  CHECK(cd.program_rawclk(PchType::None, &khz) == CdclkStatus::NotInTable);
  m.r.set_dead(true);
  CHECK(cd.program_rawclk(PchType::Spt, &khz) == CdclkStatus::DeviceNotAnswering);
  CHECK(cd.program_rawclk(PchType::Tgp, &khz) == CdclkStatus::DeviceNotAnswering);
}

}  // namespace

int main() {
  test_tables();
  test_minimum_and_choice();
  test_change_classes();
  test_skylake();
  test_broxton();
  test_icl_and_adlp();
  test_meteor_lake_mid_point();
  test_lunar_lake_and_nova_lake();
  test_dg2_pcode();
  test_rawclk();
  if (g_failed) {
    printf("IntelDisplaySklCdclkTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklCdclkTest: all passed\n");
  return 0;
}
