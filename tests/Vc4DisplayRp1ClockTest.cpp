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

// The RP1 clock generator of Vc4Display (docs/Hardware/Broadcom/Vc4Display.Rp1.md section 7) against a register model, and spot values of the generated
// RP1 register header against the document's tables (sections 2, 3, 5, 6, 7). The PLL arithmetic is checked against floating point and brute-force
// searches written here; the write sequences against the document's order.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRp1Clock.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRp1Registers.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::vc4_display;
using namespace hardware::vc4_display::rp1reg;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void generated_header() {
  // Section 2.
  CHECK(kDmaControl == 0x00 && kDmaIrqEn == 0x04 && kDmaIrqFlags == 0x08 && kDmaQos == 0x0c && kDmaDmaAddrL == 0x10 && kDmaDmaStride == 0x14);
  CHECK(kDmaVisibleArea == 0x18 && kDmaSyncWidth == 0x1c && kDmaBackPorch == 0x20 && kDmaFrontPorch == 0x24 && kDmaShift == 0x28);
  CHECK(kDmaImask == 0x2c && kDmaOmask == 0x30 && kDmaRgbsz == 0x34 && kDmaPanics == 0x38 && kDmaStatus == 0x3c && kDmaDmaAddrH == 0x40);
  CHECK(kDmaControlHighWater.shift == 3 && kDmaControlHighWater.bits == 9 && kDmaControlForceEmpty.shift == 25 && kDmaControlVsyncEn.shift == 22);
  CHECK(kDmaIrqEnMatchLine.shift == 16 && kDmaIrqEnMatchLine.bits == 12 && kDmaQosLqos.shift == 16 && kDmaRgbszBpp.shift == 16 && kDmaRgbszB.shift == 8);
  CHECK(kDmaShiftOb.shift == 25 && kDmaImaskB.shift == 20 && kDmaImaskB.bits == 10);
  // Section 3.
  CHECK(kVideoOutSel == 0 && kVideoOutBlockId == 0x24 && kVideoOutRstseqDone == 0x3c && kVideoOutSelPclkInv.shift == 4);
  CHECK(kVideoOutMemPdVec.shift == 1 && kVideoOutIntrDpi.shift == 1 && kVideoOutIntrVec.shift == 0 && kVideoOutTestOverridePad.shift == 31);
  CHECK(kVideoOutVdacCfgEnctr.shift == 26 && kVideoOutVdacCfgEnctr.bits == 3);
  // Section 5.
  CHECK(kVecDmaAddrH == 0x40 && kVecApbTimeout == 0x48 && kVecDac80 == 0x80 && kVecDacEc == 0xec && kVecDacAc == 0xac && kVecDacE8 == 0xe8);
  CHECK(kVecQosUlev.shift == 12 && kVecQosLlev.shift == 4 && kVecModeHighWater.shift == 17 && kVecModeHighWater.bits == 8);
  CHECK(kVecDac80U14DeBgn.shift == 16 && kVecDac80U14DeBgn.bits == 14 && kVecDacB0U10Fld24FullLineBgn.shift == 16);
  CHECK(kVecDacEcInterpRateMinus1.shift == 6 && kVecDacEcInterpShiftMinus1.shift == 2 && kVecDacEcSeqEn.shift == 16);
  CHECK(kVecIrqEnablesMatchRow.shift == 16 && kVecIrqEnablesMatchRow.bits == 10 && kVecStatusVersion.shift == 24);
  // Section 6.
  CHECK(kMipiCfg == 0x04 && kMipiInte == 0x2c && kMipiDphyCtrl4 == 0x24 && kMipiRstseqDone == 0x50 && kMipiDftss == 0x54);
  CHECK(kDsiPwrUp == 0x04 && kDsiVidModeCfg == 0x38 && kDsiGenHdr == 0x6c && kDsiCmdPktStatus == 0x74 && kDsiBta == 0x8c && kDsiPhyrstz == 0xa0);
  CHECK(kDsiPhyStatus == 0xb0 && kDsiPhyTstCtrl1 == 0xb8 && kDsiAutoUlpsEntryDelay == 0xe4 && kDsiPhyTmrRdCfg == 0xf4);
  CHECK(kDsiPhyTstCtrl1Testen.shift == 16 && kDsiPhyrstzRstz.shift == 1 && kDsiVidModeCfgLpCmdEn.shift == 15 && kDsiPckhdlCfgBtaEn.shift == 2);
  // Section 7.
  CHECK(kPllVideoBase == 0x10000 && kPllSysBase == 0x8000 && kPllSec == 0x14 && kPllCsLock.shift == 31 && kPllPwr4phasepd.shift == 4);
  CHECK(kPllPrimDiv1.shift == 16 && kPllPrimDiv2.shift == 12 && kPllSecDiv.shift == 8 && kPllSecDiv.bits == 5 && kPllSecImpl.shift == 31);
  CHECK(kClkCtrlEnable.shift == 11 && kClkCtrlAuxsrc.shift == 5 && kClkCtrlAuxsrc.bits == 5 && kXoscHz == 50'000'000);
  CHECK(kClockGeneratorAddress == 0xc040018000ull && kClockGeneratorBytes == 0x10038);
  const ClockChannel& vec = kClocks[static_cast<uint32_t>(Clock::Vec)];
  CHECK(vec.ctrl == 0x4000 && vec.div_int == 0x4004 && vec.div_frac == 0 && vec.sel == 0x400c && vec.max_hz == 108'000'000);
  CHECK(vec.auxsrc[static_cast<uint32_t>(ClockSource::PllSysPriPh)] == 0 && vec.auxsrc[static_cast<uint32_t>(ClockSource::PllVideoSec)] == 1);
  CHECK(vec.auxsrc[static_cast<uint32_t>(ClockSource::PllSys)] == -1);
  const ClockChannel& mipi1 = kClocks[static_cast<uint32_t>(Clock::Mipi1Dpi)];
  CHECK(mipi1.div_frac == 0x4038 && mipi1.auxsrc[static_cast<uint32_t>(ClockSource::DsiByteClock)] == 3 && mipi1.auxsrc[static_cast<uint32_t>(ClockSource::PllSys)] == 0);
  const ClockChannel& cfg1 = kClocks[static_cast<uint32_t>(Clock::Mipi1Cfg)];
  CHECK(cfg1.ctrl == 0xd4 && cfg1.max_hz == 0 && cfg1.auxsrc[static_cast<uint32_t>(ClockSource::Xosc)] == 0);
}

void arithmetic() {
  // The 32.32 ratio rounded, plus 2^7, against floating point.
  for (uint64_t vco = kRp1MinVcoHz; vco <= 1'600'000'000; vco += 7'654'321) {
    const Rp1Feedback f = rp1_feedback(vco);
    const long double ratio = static_cast<long double>(vco) / kXoscHz;
    CHECK(f.integer == static_cast<uint32_t>(floorl(ratio + 1.0L / (1u << 25))));
    const long double fraction = (ratio - floorl(ratio)) * (1u << 24);
    CHECK(fabsl(static_cast<long double>(f.fraction) - fraction) <= 0.51L || (f.fraction == 0 && fraction > (1u << 24) - 1));
    // Back to a rate within one crystal step of 2^-24.
    const uint64_t back = rp1_vco_of(f.integer, f.fraction);
    CHECK((back > vco ? back - vco : vco - back) <= 3);
  }
  // 1188 MHz (the VEC): 23.76.
  CHECK(rp1_feedback(1'188'000'000).integer == 23 && rp1_feedback(1'188'000'000).fraction == 12750684);
  CHECK(rp1_feedback(1'000'000'000).integer == 20 && rp1_feedback(1'000'000'000).fraction == 0);
  CHECK(rp1_vco_of(20, 0) == 1'000'000'000);

  // Primary divider against a brute-force search with the same tie rule (first in DIV1-major order).
  for (uint64_t target = 50'000'000; target <= 1'200'000'000; target += 12'345'678) {
    const uint64_t vco = 1'188'000'000;
    const Rp1PrimaryDivider d = rp1_primary_divider(vco, target);
    uint64_t best = ~uint64_t{0};
    for (uint32_t a = 1; a <= 7; ++a)
      for (uint32_t b = 1; b <= a; ++b) {
        const uint64_t r = (vco + a * b / 2) / (a * b);
        const uint64_t e = r > target ? r - target : target - r;
        if (e < best) best = e;
      }
    const uint64_t got = d.rate > target ? d.rate - target : target - d.rate;
    CHECK(got == best && d.div2 <= d.div1 && d.div1 >= 1 && d.div1 <= 7 && d.rate == (vco + d.div1 * d.div2 / 2) / (d.div1 * d.div2));
  }
  const Rp1PrimaryDivider exact = rp1_primary_divider(1'056'000'000, 132'000'000);
  CHECK(exact.div1 == 4 && exact.div2 == 2 && exact.rate == 132'000'000);

  // Secondary divider: ceil, clamped to 8..19.
  CHECK(rp1_secondary_divider(1'188'000'000, 108'000'000) == 11);
  CHECK(rp1_secondary_divider(1'188'000'000, 107'000'000) == 12);
  CHECK(rp1_secondary_divider(1'188'000'000, 500'000'000) == 8);
  CHECK(rp1_secondary_divider(1'188'000'000, 1'000'000) == 19);
  CHECK(rp1_secondary_divider(1'188'000'000, 0) == 19);

  // Channel dividers.
  CHECK(rp1_channel_divider(132'000'000, 33'000'000, false) == 4u << 16);
  CHECK(rp1_channel_divider(200'000'000, 27'083'333, true) == static_cast<uint64_t>(llround(200e6 * 65536.0 / 27083333.0)));
  CHECK(rp1_channel_divider(200'000'000, 300'000'000, true) == kRp1MinDivider);   // clamped to 1.0
  CHECK(rp1_channel_divider(200'000'000, 1, false) == kRp1MaxDivider);            // clamped to 255.0
  CHECK(rp1_channel_divider(200'000'000, 0, true) == kRp1MaxDivider);
  CHECK(rp1_channel_rate(132'000'000, 4u << 16) == 33'000'000 && rp1_channel_rate(1, 0) == 0);
  for (uint32_t i = 0; i <= static_cast<uint32_t>(Rp1ClockStatus::NoSecondary); ++i) CHECK(rp1_clock_status_name(static_cast<Rp1ClockStatus>(i))[0] != '?');
}

struct Rig {
  RegisterModel regs{"rp1-clocks", kClockGeneratorBytes};
  FakeDriverTime time;
  Rp1ClockGenerator clocks{regs, time};
  // A PLL that locks once CS.REFDIV is written; the secondary output exists.
  void locking(uint32_t base) {
    regs.define(base + kPllCs).on_write([this, base](uint64_t v) {
      if (v & 1) regs.poke_bits(base + kPllCs, kPllCsLock.mask());
    });
    regs.poke(base + kPllSec, kPllSecImpl.mask() | kPllSecDiv.place(19));
  }
};

void pll_core() {
  {
    // From an unlocked PLL: the reset values first, then the rate, then the lock poll.
    Rig rig;
    rig.locking(kPllVideoBase);
    CHECK(rig.clocks.set_pll_core(Rp1Pll::Video, 1'188'000'000) == Rp1ClockStatus::Ok);
    const uint32_t b = kPllVideoBase;
    CHECK(rig.regs.wrote_exactly({{b + kPllPwr, 0x3f}, {b + kPllFbdivInt, 20}, {b + kPllFbdivFrac, 0}, {b + kPllCs, 1},
                                  {b + kPllFbdivInt, 0}, {b + kPllFbdivFrac, 0}, {b + kPllPwr, 0}, {b + kPllFbdivInt, 23}, {b + kPllFbdivFrac, 12750684},
                                  {b + kPllCs, kPllCsLock.mask() | 1}}));
    CHECK(rig.clocks.pll_core_rate(Rp1Pll::Video) == 1'188'000'000);
    // Locked already: no reset; an integer ratio sets DSMPD.
    rig.regs.clear_log();
    CHECK(rig.clocks.set_pll_core(Rp1Pll::Video, 1'000'000'000) == Rp1ClockStatus::Ok);
    CHECK(rig.regs.wrote_exactly({{b + kPllFbdivInt, 0}, {b + kPllFbdivFrac, 0}, {b + kPllPwr, kPllPwrDsmpd.mask()}, {b + kPllFbdivInt, 20},
                                  {b + kPllFbdivFrac, 0}, {b + kPllCs, kPllCsLock.mask() | 1}}));
    CHECK(rig.regs.violations().empty());
  }
  {
    // PLL_SYS has the same layout at its own base.
    Rig rig;
    rig.locking(kPllSysBase);
    CHECK(rig.clocks.set_pll_core(Rp1Pll::Sys, 1'000'000'000) == Rp1ClockStatus::Ok);
    CHECK(rig.regs.writes_to(kPllSysBase + kPllFbdivInt).back() == 20 && rig.regs.writes_to(kPllVideoBase + kPllFbdivInt).empty());
  }
  {
    // No lock within 100 ms.
    Rig rig;
    CHECK(rig.clocks.set_pll_core(Rp1Pll::Video, 1'188'000'000) == Rp1ClockStatus::NoLock);
    CHECK(rig.time.total_delay_us() >= kRp1LockTimeoutUs && rig.time.total_delay_us() < kRp1LockTimeoutUs + 1000);
  }
  {
    // Rates out of range: no write.
    Rig rig;
    CHECK(rig.clocks.set_pll_core(Rp1Pll::Video, kRp1MinVcoHz - 1) == Rp1ClockStatus::BadRate);
    CHECK(rig.clocks.set_pll_core(Rp1Pll::Video, kRp1MaxVcoHz + 1) == Rp1ClockStatus::BadRate);
    CHECK(rig.clocks.set_pll_core(Rp1Pll::Video, 0) == Rp1ClockStatus::BadRate);
    CHECK(rig.regs.write_count() == 0);
  }
}

void pll_outputs() {
  Rig rig;
  rig.locking(kPllVideoBase);
  const uint32_t b = kPllVideoBase;
  CHECK(rig.clocks.set_pll_core(Rp1Pll::Video, 1'056'000'000) == Rp1ClockStatus::Ok);
  // Primary: only DIV1 and DIV2 change (the phase bits survive).
  rig.regs.poke(b + kPllPrim, kPllPrimDiv1.place(7) | kPllPrimDiv2.place(7) | 0x13);
  uint64_t actual = 0;
  CHECK(rig.clocks.set_pll_primary(Rp1Pll::Video, 132'000'000, &actual) == Rp1ClockStatus::Ok && actual == 132'000'000);
  CHECK(rig.regs.peek(b + kPllPrim) == (kPllPrimDiv1.place(4) | kPllPrimDiv2.place(2) | 0x13));
  CHECK(rig.clocks.pll_primary_rate(Rp1Pll::Video) == 132'000'000);
  CHECK(rig.clocks.set_pll_primary(Rp1Pll::Video, 0) == Rp1ClockStatus::BadRate);
  rig.regs.poke(b + kPllPrim, 0);
  CHECK(rig.clocks.pll_primary_rate(Rp1Pll::Video) == 0);   // DIV1 0 is not a setting
  // Secondary: DIV with RST, a pause, RST cleared.
  CHECK(rig.clocks.set_pll_core(Rp1Pll::Video, 1'188'000'000) == Rp1ClockStatus::Ok);
  rig.regs.clear_log();
  const uint64_t delays = rig.time.delay_count();
  CHECK(rig.clocks.set_pll_secondary(Rp1Pll::Video, 108'000'000, &actual) == Rp1ClockStatus::Ok && actual == 108'000'000);
  CHECK(rig.regs.wrote_exactly({{b + kPllSec, kPllSecImpl.mask() | kPllSecDiv.place(11) | kPllSecRst.mask()},
                                {b + kPllSec, kPllSecImpl.mask() | kPllSecDiv.place(11)}}));
  CHECK(rig.time.delay_count() == delays + 1);
  CHECK(rig.clocks.pll_secondary_rate(Rp1Pll::Video) == 108'000'000);
  rig.regs.poke(b + kPllSec, kPllSecImpl.mask() | kPllSecDiv.place(3));   // codes outside 8..19 act as 19
  CHECK(rig.clocks.pll_secondary_rate(Rp1Pll::Video) == 1'188'000'000 / 19);
  // No secondary output.
  rig.regs.poke(b + kPllSec, 0);
  rig.regs.clear_log();
  CHECK(rig.clocks.set_pll_secondary(Rp1Pll::Video, 108'000'000) == Rp1ClockStatus::NoSecondary && rig.regs.write_count() == 0);
  CHECK(rig.clocks.set_pll_secondary(Rp1Pll::Video, 0) == Rp1ClockStatus::BadRate);
  // Sources.
  rig.regs.poke(b + kPllSec, kPllSecImpl.mask() | kPllSecDiv.place(11));
  rig.regs.poke(b + kPllPrim, kPllPrimDiv1.place(5) | kPllPrimDiv2.place(2));
  CHECK(rig.clocks.source_rate(ClockSource::PllVideoSec) == 108'000'000);
  CHECK(rig.clocks.source_rate(ClockSource::PllVideo) == 118'800'000);
  CHECK(rig.clocks.source_rate(ClockSource::PllSys) == 200'000'000 && rig.clocks.source_rate(ClockSource::PllSysPriPh) == 100'000'000);
  CHECK(rig.clocks.source_rate(ClockSource::Xosc) == 50'000'000 && rig.clocks.source_rate(ClockSource::DsiByteClock, 20'312'500) == 20'312'500);
  CHECK(rig.regs.violations().empty());
}

void channels() {
  Rig rig;
  // CLK_DPI from PLL_VIDEO: AUXSRC 2, then DIV_INT; no fraction register.
  rig.regs.poke(0x4010, kClkCtrlAuxsrc.place(7) | 0x3);
  uint64_t actual = 0;
  CHECK(rig.clocks.set_rate(Clock::Dpi, ClockSource::PllVideo, 132'000'000, 33'000'000, &actual) == Rp1ClockStatus::Ok && actual == 33'000'000);
  CHECK(rig.regs.wrote_exactly({{0x4010, kClkCtrlAuxsrc.place(2) | 0x3}, {0x4014, 4}}));
  // CLK_MIPI0_DPI from PLL_SYS with a fraction: DIV_FRAC holds it in its top half.
  rig.regs.clear_log();
  CHECK(rig.clocks.set_rate(Clock::Mipi0Dpi, ClockSource::PllSys, 200'000'000, 27'083'333, &actual) == Rp1ClockStatus::Ok);
  const uint64_t div = static_cast<uint64_t>(llround(200e6 * 65536.0 / 27083333.0));
  CHECK(rig.regs.wrote_exactly({{0x4020, kClkCtrlAuxsrc.place(0)}, {0x4024, static_cast<uint32_t>(div >> 16)},
                                {0x4028, static_cast<uint32_t>(div & 0xffff) << 16}}));
  CHECK(actual == (200'000'000ull << 16) / div && (actual > 27'083'333 ? actual - 27'083'333 : 27'083'333 - actual) < 500);
  // CLK_MIPI1_DPI from its own byte clock (AUXSRC 3).
  rig.regs.clear_log();
  CHECK(rig.clocks.set_rate(Clock::Mipi1Dpi, ClockSource::DsiByteClock, 20'000'000, 20'000'000) == Rp1ClockStatus::Ok);
  CHECK(rig.regs.wrote_exactly({{0x4030, kClkCtrlAuxsrc.place(3)}, {0x4034, 1}, {0x4038, 0}}));
  // CLK_VEC from PLL_VIDEO_SEC; CLK_MIPI0_CFG 25 MHz from the crystal.
  rig.regs.clear_log();
  CHECK(rig.clocks.set_rate(Clock::Vec, ClockSource::PllVideoSec, 108'000'000, 108'000'000) == Rp1ClockStatus::Ok);
  CHECK(rig.clocks.set_rate(Clock::Mipi0Cfg, ClockSource::Xosc, 50'000'000, 25'000'000) == Rp1ClockStatus::Ok);
  CHECK(rig.regs.wrote_exactly({{0x4000, kClkCtrlAuxsrc.place(1)}, {0x4004, 1}, {0xc4, 0}, {0xc8, 2}}));
  // Refusals, without a write.
  rig.regs.clear_log();
  CHECK(rig.clocks.set_rate(Clock::Vec, ClockSource::PllSys, 200'000'000, 100'000'000) == Rp1ClockStatus::NotASource);
  CHECK(rig.clocks.set_rate(Clock::Dpi, ClockSource::DsiByteClock, 20'000'000, 10'000'000) == Rp1ClockStatus::NotASource);
  CHECK(rig.clocks.set_rate(Clock::Mipi0Cfg, ClockSource::PllSys, 200'000'000, 25'000'000) == Rp1ClockStatus::NotASource);
  CHECK(rig.clocks.set_rate(Clock::Vec, ClockSource::PllVideoSec, 1'188'000'000, 108'000'001) == Rp1ClockStatus::BadRate);
  CHECK(rig.clocks.set_rate(Clock::Dpi, ClockSource::PllVideo, 400'000'000, 200'000'001) == Rp1ClockStatus::BadRate);
  CHECK(rig.clocks.set_rate(Clock::Dpi, ClockSource::PllVideo, 400'000'000, 0) == Rp1ClockStatus::BadRate);
  CHECK(rig.clocks.set_rate(Clock::Dpi, ClockSource::PllVideo, 0, 1'000'000) == Rp1ClockStatus::BadRate);
  CHECK(rig.regs.write_count() == 0);
  // MIPI1_CFG has no stated limit: any rate is taken.
  CHECK(rig.clocks.set_rate(Clock::Mipi1Cfg, ClockSource::Xosc, 50'000'000, 25'000'000) == Rp1ClockStatus::Ok);
  // Enable and disable touch only ENABLE.
  rig.regs.poke(0x4010, kClkCtrlAuxsrc.place(2));
  rig.clocks.enable(Clock::Dpi);
  CHECK(rig.regs.peek(0x4010) == (kClkCtrlAuxsrc.place(2) | kClkCtrlEnable.mask()) && rig.clocks.enabled(Clock::Dpi));
  rig.clocks.disable(Clock::Dpi);
  CHECK(rig.regs.peek(0x4010) == kClkCtrlAuxsrc.place(2) && !rig.clocks.enabled(Clock::Dpi));
  rig.regs.poke(0x401c, 1u << 2);
  CHECK(rig.clocks.selected(Clock::Dpi) == 4);
  CHECK(rig.regs.violations().empty());
}

}  // namespace

int main() {
  generated_header();
  arithmetic();
  pll_core();
  pll_outputs();
  channels();
  if (g_failed) {
    printf("Vc4DisplayRp1ClockTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayRp1ClockTest: all passed\n");
  return 0;
}
