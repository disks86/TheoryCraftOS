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

// PCH reference clocks (DisplayLegacy.md section 7.4) against register and SBI models: the PCH_DREF_CONTROL value for every input
// combination and its write steps, the Lynx Point CLKOUT_DP enable/disable/bend sequences, the FDI mPHY programming with its sideband
// reset, the decision whether CLKOUT_DP may be touched, and the failures (mPHY reset timeout, SBI failure, wrong platform).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRefClock.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using intel_display_legacy_test::Rig;
using intel_display_legacy_test::display_writes;
using intel_display_legacy_test::same_writes;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

static DrefInputs dref(bool panel, bool ssc, bool edp, bool ck505, bool pll_ssc) {
  DrefInputs in;
  in.has_panel = panel;
  in.panel_uses_ssc = ssc;
  in.has_cpu_edp = edp;
  in.ck505 = ck505;
  in.pll_uses_ssc = pll_ssc;
  return in;
}

static void test_dref_compute() {
  CHECK(compute_dref_control(Pch::CougarPoint, dref(true, true, true, false, false), 0) == 0x5402);
  CHECK(compute_dref_control(Pch::CougarPoint, dref(true, false, true, false, false), 0) == 0x7400);
  CHECK(compute_dref_control(Pch::CougarPoint, dref(true, true, false, false, false), 0) == 0x1402);
  CHECK(compute_dref_control(Pch::IbexPeak, dref(true, true, true, false, false), 0) == 0x7400);   // IBX spreads only with a CK505
  CHECK(compute_dref_control(Pch::IbexPeak, dref(true, true, true, true, false), 0) == 0x5202);
  CHECK(compute_dref_control(Pch::CougarPoint, dref(false, false, false, true, false), 0) == 0x0400);   // CK505 matters on IBX only
  CHECK(compute_dref_control(Pch::CougarPoint, dref(false, false, false, false, true), 0) == 0x1402);
  CHECK(compute_dref_control(Pch::CougarPoint, dref(false, false, false, false, false), 0x7FC3) == (0x0400u | 0x01C1u));
  // A panel beats a PLL on SSC, and the bits the document does not decide stay.
  CHECK(compute_dref_control(Pch::CougarPoint, dref(true, false, false, false, true), 0x0181) == (0x1400u | 0x0181u));
}

static void test_dref_program() {
  {  // Panel with SSC and CPU eDP: sources first, then the CPU output.
    Rig rig(Platform::SandyBridge, Pch::CougarPoint, true);
    CHECK(program_dref_control(rig.io, dref(true, true, true, false, false)) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0xC6200, 0x1402}, {0xC6200, 0x5402}}));
    CHECK(rig.time.total_delay_us() == 400 && rig.mmio.read_count(0xC6200) >= 3);
  }
  {  // The panel went away: CPU output off (with the non-spread source), then SSC off.
    Rig rig(Platform::SandyBridge, Pch::CougarPoint);
    rig.mmio.poke(0xC6200, 0x7402);
    CHECK(program_dref_control(rig.io, dref(false, false, false, false, false)) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0xC6200, 0x1402}, {0xC6200, 0x0400}}));
  }
  {  // No panel, PCH PLL B running from the SSC input (read from PCH_DPLL): SSC stays on.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    rig.mmio.poke(0xC6018, 0x80000000u | 3u << 13);
    CHECK(pch_plls_use_ssc(rig.io));
    CHECK(program_dref_control(rig.io, dref(false, false, false, false, false)) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0xC6200, 0x0400}, {0xC6200, 0x1402}}));
    rig.mmio.poke(0xC6018, 3u << 13);   // the same reference, PLL stopped
    CHECK(!pch_plls_use_ssc(rig.io));
  }
  {  // Already right: nothing written, no wait.
    Rig rig(Platform::Ironlake, Pch::IbexPeak);
    rig.mmio.poke(0xC6200, 0x0400);
    CHECK(program_dref_control(rig.io, dref(false, false, false, false, false)) == DisplayStatus::Ok);
    CHECK(display_writes(rig.mmio).empty() && rig.time.total_delay_us() == 0);
  }
  {
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    CHECK(program_dref_control(rig.io, dref(true, true, true, false, false)) == DisplayStatus::WrongPlatform);
    CHECK(display_writes(rig.mmio).empty());
  }
}

// SOUTH_CHICKEN2: FDI_MPHY_IOSFSB_RESET_STATUS (bit 13) follows FDI_MPHY_IOSFSB_RESET_CTL (bit 12) unless frozen.
static void model_mphy_reset(Rig& rig, bool* frozen) {
  rig.mmio.define(0xC2004).on_write([&rig, frozen](uint64_t v) {
    if (*frozen) return;
    rig.mmio.poke(0xC2004, (v & (1u << 12)) ? (v | (1u << 13)) : (v & ~uint64_t{1u << 13}));
  });
}

static void test_lpt_enable_disable() {
  {  // LPT-H with spread and FDI.
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    bool frozen = false;
    model_mphy_reset(rig, &frozen);
    rig.boxes.set_sbi(false, 0x020C, 0x00000001);
    rig.boxes.set_sbi(true, 0x8008, 0xAB345678);
    rig.boxes.set_sbi(true, 0x2080, 0xFFFFFFFF);
    rig.boxes.set_sbi(true, 0x21EC, 0x0FFFFFFF);
    CHECK(lpt_clkout_dp_enable(rig.io, true, true) == DisplayStatus::Ok);
    CHECK(rig.boxes.sbi(false, 0x020C) == 0 && rig.boxes.sbi(false, 0x2A00) == 1 && rig.boxes.sbi(false, 0x1F00) == 0);
    CHECK(rig.boxes.sbi(true, 0x8008) == 0x12345678 && rig.boxes.sbi(true, 0x2080) == ((0xFFFFFFFFu & ~(7u << 13)) | 5u << 13));
    CHECK(rig.boxes.sbi(true, 0x2008) == 1u << 11 && rig.boxes.sbi(true, 0x2108) == 1u << 11);
    CHECK(rig.boxes.sbi(true, 0x206C) == ((1u << 24) | (1u << 21) | (1u << 18)) && rig.boxes.sbi(true, 0x216C) == rig.boxes.sbi(true, 0x206C));
    CHECK(rig.boxes.sbi(true, 0x208C) == 0x1C && rig.boxes.sbi(true, 0x2198) == 0x1Cu << 16 && rig.boxes.sbi(true, 0x20C4) == 1u << 27);
    CHECK(rig.boxes.sbi(true, 0x21EC) == 0x4FFFFFFF && rig.boxes.sbi(true, 0x20EC) == 4u << 28);
    const auto requests = rig.boxes.sbi_requests();
    CHECK(requests.size() == 2 + 2 + 30 + 2);
    CHECK(requests[1].offset == 0x020C && requests[1].data == 0x8);   // enabled with PATHALT
    CHECK(requests[3].offset == 0x020C && requests[3].data == 0x0);   // then spread
    CHECK(rig.mmio.peek(0xC2004) == 0 && rig.mmio.writes_to(0xC2004).size() == 2);
    // Disable: buffer off, PATHALT (32 us), then DISABLE.
    const uint64_t delays = rig.time.total_delay_us();
    CHECK(lpt_clkout_dp_disable(rig.io) == DisplayStatus::Ok);
    CHECK(rig.boxes.sbi(false, 0x2A00) == 0 && rig.boxes.sbi(false, 0x020C) == 0x9);
    CHECK(rig.time.total_delay_us() - delays >= 32);
    const auto after = rig.boxes.sbi_requests();
    CHECK(after[after.size() - 2].data == 0x8 && after.back().data == 0x9);   // PATHALT, then DISABLE
    const size_t count = rig.boxes.sbi_requests().size();
    CHECK(lpt_clkout_dp_disable(rig.io) == DisplayStatus::Ok);   // already disabled: buffer and a read only
    CHECK(rig.boxes.sbi_requests().size() == count + 3);
  }
  {  // LPT-LP without spread: PATHALT stays, SBI_GEN0, no mPHY.
    Rig rig(Platform::Broadwell, Pch::LynxPointLp, true, true);
    rig.boxes.set_sbi(false, 0x020C, 0x00000001);
    CHECK(lpt_clkout_dp_enable(rig.io, false, false) == DisplayStatus::Ok);
    CHECK(rig.boxes.sbi(false, 0x020C) == 0x8 && rig.boxes.sbi(false, 0x1F00) == 1 && rig.boxes.sbi(false, 0x2A00) == 0);
    CHECK(rig.mmio.writes_to(0xC2004).empty());
    CHECK(lpt_clkout_dp_enable(rig.io, true, true) == DisplayStatus::InvalidArgument);   // LPT-LP has no FDI
    CHECK(lpt_program_fdi_mphy(rig.io) == DisplayStatus::WrongPlatform);
    // PATHALT already set: disable writes SSCCTL once (no PATHALT step, no wait).
    const size_t before = rig.boxes.sbi_requests().size();
    CHECK(lpt_clkout_dp_disable(rig.io) == DisplayStatus::Ok && rig.boxes.sbi(false, 0x020C) == 0x9);
    CHECK(rig.boxes.sbi_requests().size() == before + 4);
  }
  {  // FDI needs spread; wrong platform; no sideband.
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    CHECK(lpt_clkout_dp_enable(rig.io, false, true) == DisplayStatus::InvalidArgument);
    CHECK(rig.boxes.sbi_requests().empty());
    Rig cpt(Platform::IvyBridge, Pch::CougarPoint);
    CHECK(lpt_clkout_dp_enable(cpt.io, true, false) == DisplayStatus::WrongPlatform && lpt_clkout_dp_disable(cpt.io) == DisplayStatus::WrongPlatform);
    Rig none(Platform::Haswell, Pch::LynxPointH, false, false, false);
    CHECK(lpt_clkout_dp_enable(none.io, true, false) == DisplayStatus::NoSideband && lpt_bend_clkout_dp(none.io, 0) == DisplayStatus::NoSideband);
  }
  {  // The mPHY sideband reset never reports: Timeout, the reset request withdrawn, no mPHY access.
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    bool frozen = true;
    model_mphy_reset(rig, &frozen);
    CHECK(lpt_program_fdi_mphy(rig.io) == DisplayStatus::Timeout);
    CHECK((rig.mmio.peek(0xC2004) & (1u << 12)) == 0);
    for (const auto& r : rig.boxes.sbi_requests()) CHECK(!r.mphy);
  }
  {  // An SBI failure in the middle.
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    rig.boxes.sbi_fails(true);
    CHECK(lpt_clkout_dp_enable(rig.io, true, true) == DisplayStatus::SidebandFailed);
    CHECK(lpt_clkout_dp_disable(rig.io) == DisplayStatus::SidebandFailed);
  }
}

static void test_bend() {
  CHECK(lpt_bend_divintphase(50).value_or(0) == 0x3B23 && lpt_bend_divintphase(45).value_or(0) == 0x3B23);
  CHECK(lpt_bend_divintphase(40).value_or(0) == 0x3C23 && lpt_bend_divintphase(5).value_or(0) == 0x3F23);
  CHECK(lpt_bend_divintphase(0).value_or(1) == 0x0025 && lpt_bend_divintphase(-5).value_or(1) == 0x0025);
  CHECK(lpt_bend_divintphase(-10).value_or(1) == 0x0125 && lpt_bend_divintphase(-45).value_or(1) == 0x0425);
  CHECK(lpt_bend_divintphase(-50).value_or(1) == 0x0525);
  CHECK(!lpt_bend_divintphase(3).has_value() && !lpt_bend_divintphase(55).has_value() && !lpt_bend_divintphase(-55).has_value());
  Rig rig(Platform::Haswell, Pch::LynxPointH);
  rig.boxes.set_sbi(false, 0x0200, 0x12340000);
  rig.boxes.set_sbi(false, 0x0204, 0x55555555);
  CHECK(lpt_bend_clkout_dp(rig.io, -15) == DisplayStatus::Ok);
  CHECK(rig.boxes.sbi(false, 0x0204) == 0xAAAAAAAB && rig.boxes.sbi(false, 0x0200) == 0x12340125);
  CHECK(lpt_bend_clkout_dp(rig.io, 0) == DisplayStatus::Ok);
  CHECK(rig.boxes.sbi(false, 0x0204) == 0 && rig.boxes.sbi(false, 0x0200) == 0x12340025);
  const size_t count = rig.boxes.sbi_requests().size();
  CHECK(lpt_bend_clkout_dp(rig.io, 7) == DisplayStatus::InvalidArgument && rig.boxes.sbi_requests().size() == count);
}

static void test_decision() {
  {  // SPLL on the muxed SSC reference without CPU SSC: the PCH's clock is in use.
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    rig.mmio.poke(0x46020, 0x80000000u | 1u << 28);
    CHECK(lpt_cpu_plls_use_pch_ssc(rig.io));
    CHECK(lpt_update_pch_refclk(rig.io, true) == DisplayStatus::Ok && rig.boxes.sbi_requests().empty());
    rig.mmio.poke(0x42014, 1u << 21);   // HSW_CPU_SSC_ENABLE: the muxed reference is the CPU's
    CHECK(!lpt_cpu_plls_use_pch_ssc(rig.io));
    rig.mmio.poke(0x46020, 0x80000000u | 2u << 28);   // Haswell: 2 is the non-SSC reference
    CHECK(!lpt_cpu_plls_use_pch_ssc(rig.io));
    rig.mmio.poke(0x46020, 0);
    rig.mmio.poke(0x46060, 0x80000000u | 1u << 28);   // WRPLL2 on the PCH SSC
    CHECK(lpt_cpu_plls_use_pch_ssc(rig.io));
    rig.mmio.poke(0x46060, 1u << 28);                 // ... but stopped
    CHECK(!lpt_cpu_plls_use_pch_ssc(rig.io));
    rig.mmio.poke(0x42014, 0);
    rig.mmio.poke(0x46040, 0x80000000u | 2u << 28);   // WRPLL1 on reference 2: "special" on Haswell (not ULT)
    CHECK(!lpt_cpu_plls_use_pch_ssc(rig.io));
  }
  {
    Rig ult(Platform::Haswell, Pch::LynxPointLp, true, true);
    ult.mmio.poke(0x46040, 0x80000000u | 2u << 28);   // muxed SSC on Haswell ULT
    CHECK(lpt_cpu_plls_use_pch_ssc(ult.io));
    Rig bdw(Platform::Broadwell, Pch::LynxPointH);
    bdw.mmio.poke(0x46020, 0x80000000u | 2u << 28);   // SPLL_REF_PCH_SSC_BDW
    CHECK(lpt_cpu_plls_use_pch_ssc(bdw.io));
    bdw.mmio.poke(0x42014, 1u << 21);
    CHECK(lpt_cpu_plls_use_pch_ssc(bdw.io));          // the PCH SSC reference does not depend on the fuse
  }
  {  // VGA present: bend to 0, then enable with spread and FDI.
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    bool frozen = false;
    model_mphy_reset(rig, &frozen);
    rig.boxes.set_sbi(false, 0x020C, 1);
    CHECK(lpt_update_pch_refclk(rig.io, true) == DisplayStatus::Ok);
    const auto requests = rig.boxes.sbi_requests();
    CHECK(requests[0].offset == 0x0204 && requests[2].offset == 0x0200);
    CHECK(rig.boxes.sbi(false, 0x2A00) == 1 && rig.boxes.sbi(false, 0x020C) == 0 && rig.boxes.sbi(true, 0x8008) == 0x12000000);
  }
  {  // No VGA: disabled. LCPLL preparation on LPT-LP clears the partition bit first.
    Rig rig(Platform::Broadwell, Pch::LynxPointLp, true, true);
    rig.boxes.set_sbi(false, 0x1F00, 1);
    CHECK(lpt_update_pch_refclk(rig.io, false) == DisplayStatus::Ok);
    CHECK(rig.boxes.sbi(false, 0x1F00) == 0 && rig.boxes.sbi(false, 0x020C) == 0x9);
    rig.mmio.poke(0xC2020, 0x1000);
    CHECK(lpt_lcpll_prepare(rig.io) == DisplayStatus::Ok && rig.mmio.peek(0xC2020) == 0);
    Rig h(Platform::Haswell, Pch::LynxPointH);
    h.mmio.poke(0xC2020, 0x1000);
    CHECK(lpt_lcpll_prepare(h.io) == DisplayStatus::Ok && h.mmio.peek(0xC2020) == 0x1000);
    Rig snb(Platform::SandyBridge, Pch::CougarPoint);
    CHECK(lpt_lcpll_prepare(snb.io) == DisplayStatus::WrongPlatform && lpt_update_pch_refclk(snb.io, true) == DisplayStatus::WrongPlatform);
  }
}

int main() {
  test_dref_compute();
  test_dref_program();
  test_lpt_enable_disable();
  test_bend();
  test_decision();
  if (g_failed) {
    printf("IntelDisplayLegacyRefClockTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyRefClockTest: all passed\n");
  return 0;
}
