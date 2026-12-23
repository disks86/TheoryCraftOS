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

// PLL programming sequences (DisplayLegacy.md sections 12.5, 12.9, 12.10) against register and mailbox models: the exact register writes
// and waits of the GMCH, PCH, Valleyview and Cherryview PLLs, the PCH PLL sharing rules, the Haswell/Broadwell SPLL, WRPLL and LCPLL
// sequences, and iCLKIP over SBI; every timeout and mailbox failure with what is left behind.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPllProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRefClock.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySidebandRegisters.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using intel_display_legacy_test::Rig;
using intel_display_legacy_test::display_writes;
using intel_display_legacy_test::same_writes;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

// IOSF writes to one port, as (address, value) pairs in order.
static std::vector<W> iosf_writes(const intel_display_legacy_test::FakeMailboxes& boxes, uint8_t port) {
  std::vector<W> out;
  for (const auto& r : boxes.iosf_requests()) {
    if (r.port == port && (r.opcode == 0x01 || r.opcode == 0x07)) out.push_back({r.address, r.data});
  }
  return out;
}

static void test_sideband_tables() {
  // Spot checks of the generated sideband header against DisplayLegacy.Sideband.md.
  CHECK(sb::address(sb::kVlvPllDw3, 1) == 0x802C && sb::address(sb::kVlvPllDw5, 0) == 0x8014);
  CHECK(sb::address(sb::kVlvTxDw2, 1, 3) == 0x88 + 0x2400 + 3 * 0x200);
  CHECK(sb::address(sb::kChvPllDw0, 1) == 0x8180 && sb::address(sb::kChvPllDw9, 0) == 0x8024);
  CHECK(sb::address(sb::kChvCmnDw13, 0) == 0x8134 && sb::address(sb::kChvCmnDw13, 1) == 0x8080);
  CHECK(sb::address(sb::kChvCmnDw14, 0) == 0x8138 && sb::address(sb::kChvCmnDw14, 1) == 0x8084);
  CHECK(sb::address(sb::kChvCmnDw19, 1) == 0x8098);
  CHECK(sb::address(sb::kPunitRegPwrgtCtrl) == 0x60 && sb::address(sb::kCckDisplayRefClockControl) == 0x6C);
  CHECK(sb::kPunitPwgtIdxDisp2d == 3 && sb::kPunitPwgtIdxDpioCmnD == 0xC);
  CHECK(sb::kDpioChvTdcTargetCntMask.place(9) == 9 && sb::kDpioChvGainCtrlMask.place(3) == 3u << 16);
  CHECK(sb::kRegisterCount == 117 && dsi::kRegisterCount == 51);
  const Chip vlv = intel_display_legacy_test::make_chip(Platform::Valleyview);
  const RegisterMap map(vlv);
  CHECK(map.address(dsi::kMipiDeviceReady, 0) == 0x18B000 && map.address(dsi::kMipiDeviceReady, 1) == 0x18B800);
  CHECK(map.address(dsi::kVlvMipiPortCtrl, 1) == 0x1E1700);
}

static void test_gmch() {
  DpllRegisters values;
  values.fp0 = 0x00021007;
  values.fp1 = 0x00031008;
  values.dpll = 0x94020000;
  values.dpll_md = 0x300;
  values.has_dpll_md = true;
  {  // i965G pipe A: FP, DPLL via VGA mode, 150 us, DPLL_MD, three more writes.
    Rig rig(Platform::I965G);
    CHECK(gmch_pll_enable(rig.io, 0, values) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x6040, 0x00021007}, {0x6044, 0x00031008}, {0x6014, 0x84020000}, {0x6014, 0x94020000},
                                                 {0x601C, 0x300}, {0x6014, 0x94020000}, {0x6014, 0x94020000}, {0x6014, 0x94020000}}));
    CHECK(rig.time.total_delay_us() == 600);
    rig.mmio.clear_log();
    CHECK(gmch_pll_disable(rig.io, 0) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x6014, 0x10000000}}));
    CHECK(rig.mmio.read_count(0x6014) >= 1);
  }
  {  // i915GM pipe B: the PPS is unlocked first; Gen3 writes DPLL again in place of DPLL_MD.
    Rig rig(Platform::I915GM, Pch::None, true);
    rig.mmio.poke(0x61204, 0x00000005);
    DpllRegisters gen3 = values;
    gen3.has_dpll_md = false;
    CHECK(gmch_pll_enable(rig.io, 1, gen3) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x61204, 0xABCD0005}, {0x6048, 0x00021007}, {0x604C, 0x00031008}, {0x6018, 0x84020000},
                                                 {0x6018, 0x94020000}, {0x6018, 0x94020000}, {0x6018, 0x94020000}, {0x6018, 0x94020000},
                                                 {0x6018, 0x94020000}}));
  }
  {  // A running transcoder: nothing written.
    Rig rig(Platform::G45);
    rig.mmio.poke(0x71008, 0x80000000);
    CHECK(gmch_pll_enable(rig.io, 1, values) == DisplayStatus::WrongState);
    CHECK(display_writes(rig.mmio).empty());
  }
  {  // i830: the transcoder is not checked (its pipes run always), and the PLL is never disabled.
    Rig rig(Platform::I830, Pch::None, true);
    rig.mmio.poke(0x70008, 0x80000000);
    DpllRegisters gen2 = values;
    gen2.has_dpll_md = false;
    CHECK(gmch_pll_enable(rig.io, 0, gen2) == DisplayStatus::Ok);
    CHECK(rig.mmio.writes_to(0x61204).empty());   // i830 has no PPS lock to open
    rig.mmio.clear_log();
    CHECK(gmch_pll_disable(rig.io, 0) == DisplayStatus::Refused);
    CHECK(display_writes(rig.mmio).empty());
  }
  {  // Wrong platform or pipe.
    Rig ilk(Platform::Ironlake, Pch::IbexPeak);
    CHECK(gmch_pll_enable(ilk.io, 0, values) == DisplayStatus::WrongPlatform);
    Rig vlv(Platform::Valleyview);
    CHECK(gmch_pll_disable(vlv.io, 0) == DisplayStatus::WrongPlatform);
    Rig i845(Platform::I845G);
    CHECK(gmch_pll_enable(i845.io, 1, values) == DisplayStatus::InvalidArgument);
    CHECK(display_writes(i845.mmio).empty());
  }
}

static void test_pch_pool() {
  DpllRegisters a, b, c;
  a.fp0 = a.fp1 = 1, a.dpll = 0x80000000;
  b.fp0 = b.fp1 = 2, b.dpll = 0x80000000;
  c.fp0 = c.fp1 = 3, c.dpll = 0x80000000;
  {  // Cougar Point: sharing identical values, a free PLL otherwise, none for a third configuration.
    PchPllPool pool;
    bool first = false;
    CHECK(pool.reserve(Pch::CougarPoint, 0, a, &first).value_or(9) == 0 && first);
    CHECK(pool.reserve(Pch::CougarPoint, 1, a, &first).value_or(9) == 0 && !first);
    CHECK(pool.users(0) == 2);
    CHECK(pool.reserve(Pch::CougarPoint, 2, b, &first).value_or(9) == 1 && first);
    CHECK(!pool.reserve(Pch::CougarPoint, 2, c).has_value());   // transcoder 2 holds PLL 1 with other values
    CHECK(pool.reserve(Pch::CougarPoint, 2, b, &first).value_or(9) == 1 && !first);   // the same values again: kept
    CHECK(!pool.release(0) && pool.release(1));
    CHECK(!pool.pll_of(1).has_value() && pool.pll_of(0).has_value() == false && pool.pll_of(2).value_or(9) == 1);
    CHECK(pool.reserve(Pch::CougarPoint, 0, c, &first).value_or(9) == 0 && first);
    CHECK(!pool.reserve(Pch::CougarPoint, 1, a).has_value());   // both PLLs busy with other values
    CHECK(pool.values(0).fp0 == 3 && pool.users(1) == 1 && pool.users(7) == 0);
    CHECK(!pool.release(5) && !pool.release(1));
  }
  {  // Ibex Peak: PLL n for transcoder n only.
    PchPllPool pool;
    CHECK(pool.reserve(Pch::IbexPeak, 1, a).value_or(9) == 1);
    CHECK(!pool.reserve(Pch::IbexPeak, 2, a).has_value());
    CHECK(pool.reserve(Pch::IbexPeak, 0, b).value_or(9) == 0);
    CHECK(!pool.reserve(Pch::LynxPointH, 0, a).has_value() && !pool.reserve(Pch::None, 0, a).has_value());
  }
}

static void test_pch_sequences() {
  DpllRegisters values;
  values.fp0 = 0x00030D07;
  values.fp1 = 0x00030D08;
  values.dpll = 0xC4020000;
  {
    Rig rig(Platform::SandyBridge, Pch::CougarPoint);
    CHECK(pch_pll_enable(rig.io, 1, values) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0xC6048, 0x00030D07}, {0xC604C, 0x00030D08}, {0xC6018, 0xC4020000}, {0xC6018, 0xC4020000}}));
    CHECK(rig.time.total_delay_us() == 350);
    rig.mmio.clear_log();
    rig.mmio.poke(0xC7000, 0x00000008);   // transcoder A on PLL A
    CHECK(pch_pll_select(rig.io, 1, 1) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0xC7000) == 0x00000098);
    CHECK(pch_pll_select(rig.io, 1, 0) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0xC7000) == 0x00000088);
    CHECK(pch_pll_deselect(rig.io, 1) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0xC7000) == 0x00000008);
    CHECK(pch_pll_select(rig.io, 2, 0) == DisplayStatus::InvalidArgument);   // Sandy Bridge has two pipes
    rig.mmio.clear_log();
    CHECK(pch_pll_disable(rig.io, 0) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0xC6014, 0}}));
    CHECK(pch_pll_enable(rig.io, 2, values) == DisplayStatus::InvalidArgument);
  }
  {  // Ivy Bridge pipe C on PLL B.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    CHECK(pch_pll_select(rig.io, 2, 1) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0xC7000) == 0x00000900);
  }
  {  // Ibex Peak: no selector register.
    Rig rig(Platform::Ironlake, Pch::IbexPeak);
    CHECK(pch_pll_select(rig.io, 0, 0) == DisplayStatus::Ok && pch_pll_select(rig.io, 0, 1) == DisplayStatus::InvalidArgument);
    CHECK(pch_pll_deselect(rig.io, 1) == DisplayStatus::Ok);
    CHECK(display_writes(rig.mmio).empty());
  }
  {
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    CHECK(pch_pll_enable(rig.io, 0, values) == DisplayStatus::WrongPlatform);
    CHECK(pch_pll_select(rig.io, 0, 0) == DisplayStatus::WrongPlatform);
  }
}

static void lock_on_vco(Rig& rig, uint32_t dpll) {
  rig.mmio.define(dpll).on_write([&rig, dpll](uint64_t v) {
    rig.mmio.poke(dpll, (v & reg::kDpllVcoEnable) ? (v | reg::kDpllLockVlv) : (v & ~uint64_t{reg::kDpllLockVlv}));
  });
}

static void test_vlv() {
  const Optional<PllDividers> dp = dp_fixed_pll(Platform::Valleyview, 270000, 100000);
  CHECK(dp.has_value());
  {  // Pipe B, DP at 2.7 GHz: recalibration, analog settings, lock, DPLL_MD.
    Rig rig(Platform::Valleyview);
    lock_on_vco(rig, 0x186018);
    rig.boxes.set_iosf(0x12, 0x803C, 0xFFFFFFFF);   // VLV_PLL_DW7(1)
    rig.boxes.set_iosf(0x12, 0x8064, 0x123456FF);   // VLV_PLL_DW17(1)
    rig.boxes.set_iosf(0x12, 0x80AC, 0x00ABCDEF);   // VLV_REF_DW11
    rig.boxes.set_iosf(0x12, 0x8060, 0xFF00AAAA);   // VLV_PLL_DW16(1)
    CHECK(vlv_pll_enable(rig.io, 1, dp.value(), PllOutput::DisplayPort, 270000, 0x0) == DisplayStatus::Ok);
    // VLV_PLL_DW7: the DP term 0x01000000 is ORed in (it is already part of 0x01C00000; see the status file's open gaps).
    const uint32_t dividers = 2u << 8 | 27u | 2u << 21 | 2u << 16 | 1u << 12 | 1u << 24 | 1u << 28;
    CHECK(same_writes(iosf_writes(rig.boxes, 0x12),
                      {{0x8064, 0x12345630}, {0x80AC, 0x8CABCDEF}, {0x8064, 0x12345600}, {0x80AC, 0xB0ABCDEF}, {0xC044, 0x0100000F},
                       {0x8060, 0x0000AAAA}, {0x8100, 0x610}, {0x802C, dividers}, {0x802C, dividers | 0x800}, {0x8068, 0x00D0000F},
                       {0x8034, 0x0DF70000}, {0x803C, 0x01C0FF00}, {0x806C, 0x87871000}}));
    CHECK(same_writes(display_writes(rig.mmio), {{0x186018, 0x30006000}, {0x186018, 0xF0006000}, {0x186020, 0x0}}));
  }
  {  // Pipe A, HDMI: no recalibration, the HDMI analog values.
    Rig rig(Platform::Valleyview);
    lock_on_vco(rig, 0x186014);
    PllDividers hdmi = dp.value();
    CHECK(vlv_pll_enable(rig.io, 0, hdmi, PllOutput::Hdmi, 148500, 0x100) == DisplayStatus::Ok);
    const auto writes = iosf_writes(rig.boxes, 0x12);
    CHECK(writes.size() == 9 && writes[0].offset == 0xC044);
    CHECK(writes[5].offset == 0x8048 && writes[5].value == 0x009F0003);
    CHECK(writes[6].offset == 0x8014 && writes[6].value == 0x0DF70000);
    CHECK(writes[7].offset == 0x801C && writes[7].value == 0x01C00000);
    CHECK(rig.mmio.writes_to(0x18601C).back() == 0x100);
  }
  {  // No lock within 1 ms: the PLL is stopped again.
    Rig rig(Platform::Valleyview);
    const uint64_t start = rig.time.now_us();
    CHECK(vlv_pll_enable(rig.io, 0, dp.value(), PllOutput::DisplayPort, 162000, 0) == DisplayStatus::Timeout);
    CHECK(rig.time.now_us() - start >= 1150);
    CHECK(rig.mmio.writes_to(0x186014).back() == 0x30002000);
    CHECK(rig.mmio.writes_to(0x18601C).empty());
  }
  {  // A sideband failure stops the sequence before the PLL runs.
    Rig rig(Platform::Valleyview);
    rig.boxes.iosf_never_completes(true);
    CHECK(vlv_pll_enable(rig.io, 0, dp.value(), PllOutput::DisplayPort, 162000, 0) == DisplayStatus::SidebandFailed);
    CHECK(same_writes(display_writes(rig.mmio), {{0x186014, 0x30002000}}));
  }
  {  // Disable, bad arguments, no sideband.
    Rig rig(Platform::Valleyview, Pch::None, false, false, false);
    CHECK(vlv_pll_enable(rig.io, 0, dp.value(), PllOutput::DisplayPort, 162000, 0) == DisplayStatus::NoSideband);
    CHECK(vlv_pll_enable(rig.io, 2, dp.value(), PllOutput::DisplayPort, 162000, 0) == DisplayStatus::InvalidArgument);
    CHECK(vlv_pll_enable(rig.io, 0, dp.value(), PllOutput::Dsi, 162000, 0) == DisplayStatus::InvalidArgument);
    PllDividers bad = dp.value();
    bad.m2 = 0x100;
    CHECK(vlv_pll_enable(rig.io, 0, bad, PllOutput::Hdmi, 162000, 0) == DisplayStatus::InvalidArgument);
    rig.mmio.clear_log();
    CHECK(vlv_pll_disable(rig.io, 1) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x186018, 0x30006000}}));
    Rig chv(Platform::Cherryview);
    CHECK(vlv_pll_enable(chv.io, 0, dp.value(), PllOutput::Hdmi, 162000, 0) == DisplayStatus::WrongPlatform);
  }
}

static void test_chv() {
  CHECK(chv_loop_filter(5400000).prop_coeff == 3 && chv_loop_filter(5400000).tdc_target == 9 && chv_loop_filter(5400000).gain_ctrl == 1);
  CHECK(chv_loop_filter(5399999).prop_coeff == 5 && chv_loop_filter(6200000).int_coeff == 0xB);
  CHECK(chv_loop_filter(6200001).prop_coeff == 4 && chv_loop_filter(6480000).tdc_target == 8 && chv_loop_filter(6480001).tdc_target == 0);
  CHECK(chv_phy_channel(2).value().unit.port == 0x1A && chv_phy_channel(1).value().channel == 1 && !chv_phy_channel(3).has_value());

  const Optional<PllDividers> dp = dp_fixed_pll(Platform::Cherryview, 270000, 100000);
  CHECK(dp.has_value() && dp->vco == 5400000);
  {  // Pipe C (PHY1 channel 0), integer m2: DPLL_MD through CBR4_VLV.
    Rig rig(Platform::Cherryview);
    lock_on_vco(rig, 0x186030);
    rig.boxes.set_iosf(0x1A, 0x800C, 0x0001000F);   // CHV_PLL_DW3: old gain 0xF, fraction enable set
    rig.boxes.set_iosf(0x1A, 0x8024, 0x00000000);
    rig.boxes.set_iosf(0x1A, 0x8018, 0xFFFFFFFF);
    rig.boxes.set_iosf(0x1A, 0x8020, 0xFFFFFC00);
    ChvDpllMdShadow shadow;
    CHECK(chv_pll_enable(rig.io, 2, dp.value(), 0x500, shadow) == DisplayStatus::Ok);
    const auto writes = iosf_writes(rig.boxes, 0x1A);
    CHECK(same_writes(writes, {{0x8134, 5u << 21 | 4u << 13 | 1u << 8 | 1u << 4}, {0x8000, 27}, {0x8004, 1u << 8}, {0x8008, 0},
                               {0x800C, 0x00000002}, {0x8024, 5u << 1 | 1u}, {0x8018, (0xFFFFFFFFu & ~0x00071F0Fu) | 3u | 8u << 8 | 1u << 16},
                               {0x8020, 0xFFFFFC09}, {0x8138, 0x4000}, {0x8138, 0x6000}}));
    CHECK(iosf_writes(rig.boxes, 0x12).empty());
    CHECK(same_writes(display_writes(rig.mmio), {{0x186030, 0x30006000 & ~0u}, {0x186030, 0xB0006000}, {0x1F0450, 1u << 29}, {0x186020, 0x500},
                                                 {0x1F0450, 0}}));
    CHECK(shadow.value(2) == 0x500 && shadow.value(1) == 0 && shadow.value(5) == 0);
    rig.mmio.clear_log();
    CHECK(chv_pll_disable(rig.io, 2) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x186030, 0x30006000}}));
    CHECK(rig.boxes.iosf(0x1A, 0x8138) == 0x4000);
  }
  {  // Pipe A, fractional m2 (1.62 GHz): fraction enable, fine lock threshold, DPLL_MD direct.
    const Optional<PllDividers> slow = dp_fixed_pll(Platform::Cherryview, 162000, 100000);
    Rig rig(Platform::Cherryview);
    lock_on_vco(rig, 0x186014);
    ChvDpllMdShadow shadow;
    CHECK(chv_pll_enable(rig.io, 0, slow.value(), 0x0, shadow) == DisplayStatus::Ok);
    CHECK(rig.boxes.iosf(0x12, 0x8008) == 0x19999A && rig.boxes.iosf(0x12, 0x8000) == 32);
    CHECK(rig.boxes.iosf(0x12, 0x800C) == (0x10000u | 2u) && rig.boxes.iosf(0x12, 0x8024) == 10u);
    CHECK(rig.mmio.writes_to(0x1F0450).empty() && rig.mmio.writes_to(0x18601C).size() == 1);
  }
  {  // No lock: disabled again, DCLKP cleared, no DPLL_MD.
    Rig rig(Platform::Cherryview);
    ChvDpllMdShadow shadow;
    CHECK(chv_pll_enable(rig.io, 1, dp.value(), 0x700, shadow) == DisplayStatus::Timeout);
    CHECK(rig.mmio.writes_to(0x186018).back() == 0x30006000);
    CHECK(rig.boxes.iosf(0x12, 0x8084) == 0x4000);
    CHECK(rig.mmio.writes_to(0x186020).empty() && shadow.value(1) == 0);
  }
  {
    Rig rig(Platform::Cherryview, Pch::None, false, false, false);
    ChvDpllMdShadow shadow;
    CHECK(chv_pll_enable(rig.io, 0, dp.value(), 0, shadow) == DisplayStatus::NoSideband);
    CHECK(chv_pll_enable(rig.io, 3, dp.value(), 0, shadow) == DisplayStatus::InvalidArgument);
    CHECK(chv_pll_disable(rig.io, 0) == DisplayStatus::NoSideband);   // DPLL written, PHY not reachable
  }
}

static void test_hsw_plls() {
  {
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    CHECK(spll_enable(rig.io) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x46020, 0x94000000}}));
    CHECK(rig.time.total_delay_us() == 20);
    CHECK(spll_disable(rig.io) == DisplayStatus::Ok && rig.mmio.peek(0x46020) == 0x14000000);
    const WrpllDividers d{.r2 = 2, .n2 = 2, .p = 1};
    rig.mmio.clear_log();
    CHECK(wrpll_enable(rig.io, 1, d) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x46060, encode_wrpll(d)}}));
    bool pch_ssc = true;
    CHECK(wrpll_disable(rig.io, 1, &pch_ssc) == DisplayStatus::Ok && !pch_ssc && rig.mmio.peek(0x46060) == (encode_wrpll(d) & 0x7FFFFFFF));
    rig.mmio.poke(0x46040, 0x90000000);
    CHECK(wrpll_disable(rig.io, 0, &pch_ssc) == DisplayStatus::Ok && pch_ssc);
    CHECK(wrpll_enable(rig.io, 2, d) == DisplayStatus::InvalidArgument);
    CHECK(wrpll_enable(rig.io, 0, WrpllDividers{.r2 = 0, .n2 = 2, .p = 1}) == DisplayStatus::InvalidArgument);
    CHECK(wrpll_enable(rig.io, 0, WrpllDividers{.r2 = 2, .n2 = 2, .p = 64}) == DisplayStatus::InvalidArgument);
  }
  {
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    CHECK(spll_enable(rig.io) == DisplayStatus::WrongPlatform && lcpll_disable(rig.io) == DisplayStatus::WrongPlatform);
  }
}

// LCPLL_CTL model: FCLK_DONE follows CD_SOURCE_FCLK, LOCK follows !PLL_DISABLE (unless frozen).
static void model_lcpll(Rig& rig, bool* freeze_lock, bool* freeze_fclk) {
  rig.mmio.poke(0x130040, reg::kLcpllPllLock);
  rig.mmio.define(0x130040).on_write([&rig, freeze_lock, freeze_fclk](uint64_t v) {
    uint64_t next = v;
    const uint64_t old = rig.mmio.peek(0x130040);
    if (!*freeze_fclk) next = (v & reg::kLcpllCdSourceFclk) ? next | reg::kLcpllCdSourceFclkDone : next & ~uint64_t{reg::kLcpllCdSourceFclkDone};
    else next = (next & ~uint64_t{reg::kLcpllCdSourceFclkDone}) | (old & reg::kLcpllCdSourceFclkDone);
    if (!*freeze_lock) next = (v & reg::kLcpllPllDisable) ? next & ~uint64_t{reg::kLcpllPllLock} : next | reg::kLcpllPllLock;
    else next = (next & ~uint64_t{reg::kLcpllPllLock}) | (old & reg::kLcpllPllLock);
    rig.mmio.poke(0x130040, next);
  });
}

static void test_lcpll() {
  {  // Broadwell: D_COMP by MMIO.
    Rig rig(Platform::Broadwell, Pch::LynxPointLp, true, true);
    bool freeze_lock = false, freeze_fclk = false;
    model_lcpll(rig, &freeze_lock, &freeze_fclk);
    rig.mmio.poke(0x138144, 0x100);
    CHECK(lcpll_disable(rig.io) == DisplayStatus::Ok);
    const uint32_t off = reg::kLcpllCdSourceFclk | reg::kLcpllCdSourceFclkDone | reg::kLcpllPllDisable | reg::kLcpllPowerDownAllow;
    CHECK(rig.mmio.peek(0x130040) == off);
    CHECK(rig.mmio.writes_to(0x138144).size() == 1 && rig.mmio.peek(0x138144) == 0x101);
    bool restored = false;
    CHECK(lcpll_restore(rig.io, &restored) == DisplayStatus::Ok && restored);
    CHECK(rig.mmio.peek(0x130040) == reg::kLcpllPllLock);
    CHECK(rig.mmio.peek(0x138144) == 0x100);   // COMP_FORCE set, COMP_DISABLE clear
    CHECK(lcpll_restore(rig.io, &restored) == DisplayStatus::Ok && !restored);   // already running
  }
  {  // Haswell: D_COMP through pcode, read at the MCHBAR mirror.
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    bool freeze_lock = false, freeze_fclk = false;
    model_lcpll(rig, &freeze_lock, &freeze_fclk);
    rig.mmio.poke(0x145F0C, 0x00000040);
    CHECK(lcpll_disable(rig.io) == DisplayStatus::Ok);
    auto requests = rig.boxes.pcode_requests();
    CHECK(requests.size() == 1 && requests[0].command == 0x11 && requests[0].data0 == 0x41);
    CHECK(rig.mmio.writes_to(0x138144).empty());
    CHECK(lcpll_restore(rig.io) == DisplayStatus::Ok);
    requests = rig.boxes.pcode_requests();
    CHECK(requests.size() == 2 && requests[1].data0 == 0x140);
  }
  {  // D_COMP compensation never ends; pcode error; FCLK never done; lock never lost or regained.
    Rig rig(Platform::Broadwell, Pch::LynxPointLp, true, true);
    bool freeze_lock = false, freeze_fclk = false;
    model_lcpll(rig, &freeze_lock, &freeze_fclk);
    rig.mmio.poke(0x138144, reg::kDCompRcompInProgress);
    CHECK(lcpll_disable(rig.io) == DisplayStatus::Timeout);
    CHECK((rig.mmio.peek(0x130040) & reg::kLcpllPowerDownAllow) == 0);
  }
  {
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    bool freeze_lock = false, freeze_fclk = false;
    model_lcpll(rig, &freeze_lock, &freeze_fclk);
    rig.boxes.set_pcode_error(0x2);
    CHECK(lcpll_disable(rig.io) == DisplayStatus::SidebandFailed);
  }
  {
    Rig rig(Platform::Haswell, Pch::LynxPointH, false, false, false);
    bool freeze_lock = false, freeze_fclk = false;
    model_lcpll(rig, &freeze_lock, &freeze_fclk);
    CHECK(lcpll_disable(rig.io) == DisplayStatus::NoSideband);
  }
  {
    Rig rig(Platform::Broadwell, Pch::LynxPointH);
    bool freeze_lock = false, freeze_fclk = true;
    model_lcpll(rig, &freeze_lock, &freeze_fclk);
    CHECK(lcpll_disable(rig.io) == DisplayStatus::Timeout);
    CHECK((rig.mmio.peek(0x130040) & (reg::kLcpllCdSourceFclk | reg::kLcpllPllDisable)) == 0);   // CDCLK source put back, PLL untouched
  }
  {
    Rig rig(Platform::Broadwell, Pch::LynxPointH);
    bool freeze_lock = true, freeze_fclk = false;
    model_lcpll(rig, &freeze_lock, &freeze_fclk);
    CHECK(lcpll_disable(rig.io) == DisplayStatus::Timeout);
    // Restore from a disabled PLL that does not lock in 5 ms.
    rig.mmio.poke(0x130040, reg::kLcpllPllDisable | reg::kLcpllPowerDownAllow);
    const uint64_t start = rig.time.now_us();
    CHECK(lcpll_restore(rig.io) == DisplayStatus::Timeout);
    CHECK(rig.time.now_us() - start >= 5000);
  }
}

static void test_iclkip() {
  {
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    rig.boxes.set_sbi(false, 0x060C, 0x00000008);
    rig.boxes.set_sbi(false, 0x0600, 0xFFFF0000);
    rig.boxes.set_sbi(false, 0x0610, 0x00000010);
    IclkipDividers programmed;
    CHECK(iclkip_program(rig.io, 108000, &programmed) == DisplayStatus::Ok);
    CHECK(programmed.divsel == 23 && programmed.phaseinc == 0 && programmed.auxdiv == 0);
    CHECK(same_writes(display_writes(rig.mmio), {{0xC6020, 0}, {0xC6020, 1}}));
    CHECK(rig.boxes.sbi(false, 0x060C) == 0x00000008);
    CHECK(rig.boxes.sbi(false, 0x0600) == (0xFFFF0000u | 23u << 1 | 1u));
    CHECK(rig.boxes.sbi(false, 0x0610) == 0);
    const auto requests = rig.boxes.sbi_requests();
    CHECK(requests.size() == 8);
    CHECK(requests[1].offset == 0x060C && requests[1].data == 0x9 && requests[7].offset == 0x060C && requests[7].data == 0x8);
    CHECK(rig.time.total_delay_us() >= 24);
  }
  {  // A slow clock needs the auxiliary divider.
    Rig rig(Platform::Broadwell, Pch::LynxPointH);
    CHECK(iclkip_program(rig.io, 20000) == DisplayStatus::Ok);
    CHECK(rig.boxes.sbi(false, 0x0610) == 0x10);
  }
  {  // SBI failure: the clock stays gated.
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    rig.boxes.sbi_fails(true);
    CHECK(iclkip_program(rig.io, 108000) == DisplayStatus::SidebandFailed);
    CHECK(rig.mmio.writes_to(0xC6020).back() == 0);
  }
  {
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    CHECK(iclkip_program(rig.io, 5000) == DisplayStatus::InvalidArgument);
    CHECK(display_writes(rig.mmio).empty());
    Rig cpt(Platform::IvyBridge, Pch::CougarPoint);
    CHECK(iclkip_program(cpt.io, 108000) == DisplayStatus::WrongPlatform);
    Rig none(Platform::Haswell, Pch::LynxPointH, false, false, false);
    CHECK(iclkip_program(none.io, 108000) == DisplayStatus::NoSideband);
    CHECK(iclkip_disable(none.io) == DisplayStatus::NoSideband);
  }
}

int main() {
  test_sideband_tables();
  test_gmch();
  test_pch_pool();
  test_pch_sequences();
  test_vlv();
  test_chv();
  test_hsw_plls();
  test_lcpll();
  test_iclkip();
  if (g_failed) {
    printf("IntelDisplayLegacyPllProgramTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyPllProgramTest: all passed\n");
  return 0;
}
