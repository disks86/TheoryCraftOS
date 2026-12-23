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

// Display core init and uninit (document 7.1), clock gating and chicken bits (15.5), the workaround conditions (16.2) and device
// quirks (16.1), and the combo PHY initialisation (12.6.1) against register models: every version's sequence (Skylake, Kaby Lake,
// Broxton, Ice Lake, Tiger Lake, DG2, Meteor Lake, Battlemage, Lunar Lake, Nova Lake), the order of the steps, the process-monitor
// table and its fallback, master/slave order, the verify-and-skip of initialised PHYs, the DG2 calibration time-out, the DMC reload on
// resume, and each step's failure: DC_STATE_EN that does not take 0, a PW1 whose fuses never distribute, a CD PLL that never locks, a
// DBUF slice that does not follow, a punit that never answers PM demand, a device that reads all-ones.
#include <stdint.h>
#include <stdio.h>
#include <optional>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklCore.hpp"
#include "FakeIntelDisplaySklDmcImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklWorkarounds.hpp"

using namespace hardware::intel_display_skl;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelDisplaySklCore;
using drivertest::RegisterModel;
using W = Workaround;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_for(uint16_t id, uint8_t version, uint8_t release = 0, Stepping stepping = Stepping{}, uint32_t ref = 0) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, release, stepping, &info);
  CHECK(ok);
  if (ref) info.reference_khz = ref;
  return info;
}

struct Hooks final : IPowerWellHooks, IDcStateHooks, ICdclkHooks {
  void pipe_interrupts_restore(uint8_t) override {}
  void pipe_interrupts_reset(uint8_t) override {}
  void vga_disable() override {}
  bool dpio_common_power(uint8_t, bool) override { return true; }
  bool dpio_common_enabled(uint8_t) override { return false; }
  bool aux_drives_edp(uint8_t) override { return false; }
  bool tc_port_legacy(uint8_t) override { return false; }
  bool verify_after_dc_exit() override { return true; }
  void psr_dc_possible(bool) override {}
  void pps_reset_all() override {}
  void pps_unlock() override {}
  void wait_vblank(uint8_t) override {}
};

// Everything the core orders, wired as the unit's display object will wire it.
struct Rig {
  FakeIntelDisplaySklCore hw;
  RegisterModel& r = hw.r;
  FakeDriverTime time;
  DisplayInfo info;
  PchType pch;
  Hooks hooks;
  IntelDisplaySklPcode pcode{r, time};
  IntelDisplaySklDekel dekel{r};
  IntelDisplaySklWakelock wakelock{r, time, false};
  IntelDisplaySklDcStates dc{r, time, info, wakelock, hooks, dc_caps(info).default_level};
  IntelDisplaySklPowerWells wells{r, time, info, pcode, dekel, dc, hooks};
  IntelDisplaySklDbuf dbuf{r, time, info};
  IntelDisplaySklPmDemand pm{r, time, info};
  IntelDisplaySklCdclk cdclk{r, time, info, pcode, &dbuf, hooks};
  IntelDisplaySklComboPhy combo{r, info};
  IntelDisplaySklClockGating gating{r, info, pch};
  std::optional<IntelDisplaySklDmc> dmc;   // only with an allocator
  IntelDisplaySklCore core;
  Rig(const DisplayInfo& display, PchType south, allocators::IAllocator* allocator = nullptr)
      : info(display),
        pch(south),
        core(r, time, info, pch,
             CoreParts{dc, wells, cdclk, dbuf, pm, combo, gating, allocator ? &dmc.emplace(*allocator, r, info) : nullptr}) {}
  int idx(power::WellId id) const { return wells.find(id); }
  bool requested(power::WellId id) const {
    const int i = idx(id);
    return i >= 0 && ((hw.power.request(0, 1) >> (2 * wells.wells()[uint32_t(i)].index + 1)) & 1u);
  }
};

uint32_t peek(Rig& rig, uint32_t offset) { return uint32_t(rig.r.peek(offset)); }

// Index of the first write to `offset` (writes().size() when none).
size_t first_write(const RegisterModel& r, uint64_t offset) {
  const auto all = r.writes();
  for (size_t i = 0; i < all.size(); ++i) {
    if (all[i].offset == offset) return i;
  }
  return all.size();
}
size_t last_write(const RegisterModel& r, uint64_t offset) {
  const auto all = r.writes();
  for (size_t i = all.size(); i-- > 0;) {
    if (all[i].offset == offset) return i;
  }
  return all.size();
}

// Group registers of the combo PHY are broadcasts: copy a group write to the four lanes (and read lane 0 back).
void broadcast_groups(Rig& rig, uint8_t phy_index) {
  const uint32_t pairs[2][2] = {{phy::IclPortTxDw8Grp(phy_index), phy::IclPortTxDw8Ln(0, phy_index)},
                                {phy::IclPortPcsDw1Grp(phy_index), phy::IclPortPcsDw1Ln(0, phy_index)}};
  for (const auto& pair : pairs) {
    const uint32_t lane0 = pair[1];
    rig.r.define(pair[0]).on_write([&rig, lane0](uint64_t v) {
      for (uint32_t ln = 0; ln < 4; ++ln) rig.r.poke(lane0 + 0x100 * ln, v);
    });
  }
}

// ---------------------------------------------------------------- 16.2 conditions and 16.1 quirks

void test_workaround_conditions() {
  const DisplayInfo skl = info_for(0x1916, 9), kbl = info_for(0x5916, 9), bxt = info_for(0x5A84, 9), glk = info_for(0x3184, 10);
  const DisplayInfo icl = info_for(0x8A52, 11), ehl_a = info_for(0x4571, 11, 0, step('A', 0), 38400);
  const DisplayInfo ehl_b = info_for(0x4571, 11, 0, step('B', 0), 38400), tgl = info_for(0x9A49, 12, 0, Stepping{}, 38400);
  const DisplayInfo tgl24 = info_for(0x9A49, 12, 0, Stepping{}, 24000), adlp = info_for(0x46A6, 13), dg2 = info_for(0x56A0, 13);
  const DisplayInfo mtl_a = info_for(0x7D41, 14, 0, step('A', 0)), mtl_c = info_for(0x7D41, 14, 0, step('C', 0));
  const DisplayInfo bmg = info_for(0xE20B, 14, 1), lnl_a = info_for(0x64A0, 20, 0, step('A', 0)), lnl_b = info_for(0x64A0, 20, 0, step('B', 0));
  const DisplayInfo ptl_a = info_for(0xB080, 30, 0, step('A', 0)), ptl_b = info_for(0xB080, 30, 0, step('B', 0));
  const DisplayInfo wcl = info_for(0xFD80, 30, 2), nvl = info_for(0xD750, 35);
  const PchType none = PchType::None;
  CHECK(workaround_applies(skl, PchType::Spt, W::Wa0390) && workaround_applies(kbl, PchType::Spt, W::Wa0390));
  CHECK(!workaround_applies(bxt, none, W::Wa0390) && workaround_applies(bxt, none, W::Wa0562) && !workaround_applies(glk, none, W::Wa0562));
  CHECK(workaround_applies(skl, none, W::Wa0731) && !workaround_applies(kbl, none, W::Wa0731) && workaround_applies(glk, none, W::Wa1159));
  CHECK(workaround_applies(glk, none, W::Wa0828) && !workaround_applies(icl, none, W::Wa0828));
  CHECK(workaround_applies(kbl, none, W::Wa1142) && !workaround_applies(skl, none, W::Wa1142));
  CHECK(workaround_applies(adlp, none, W::Wa0884) && !workaround_applies(mtl_a, none, W::Wa0884));
  CHECK(workaround_applies(bxt, none, W::Wa1125) && !workaround_applies(glk, none, W::Wa1125));
  CHECK(workaround_applies(icl, none, W::Wa1153) && !workaround_applies(glk, none, W::Wa1153));
  CHECK(workaround_applies(skl, PchType::Cnp, W::Wa1179) && !workaround_applies(skl, PchType::Spt, W::Wa1181));
  CHECK(workaround_applies(skl, none, W::Wa1183) && !workaround_applies(bxt, none, W::Wa1183));
  CHECK(workaround_applies(icl, none, W::Wa1184) && !workaround_applies(tgl, none, W::Wa1184));
  CHECK(workaround_applies(glk, none, W::Wa14010480278) && workaround_applies(tgl, none, W::Wa14010480278) &&
        !workaround_applies(adlp, none, W::Wa14010480278));
  CHECK(workaround_applies(dg2, none, W::Wa14010547955) && !workaround_applies(adlp, none, W::Wa14010547955));
  CHECK(workaround_applies(icl, PchType::Cnp, W::Wa14010685332) && workaround_applies(icl, PchType::Tgp, W::Wa14010685332) &&
        !workaround_applies(icl, PchType::Adp, W::Wa14010685332) && !workaround_applies(icl, PchType::Spt, W::Wa14010685332));
  CHECK(workaround_applies(mtl_a, none, W::Wa14014971492) && !workaround_applies(mtl_c, none, W::Wa14014971492) &&
        workaround_applies(tgl, none, W::Wa14014971492));
  CHECK(workaround_applies(mtl_a, none, W::Wa14016740474) && !workaround_applies(mtl_c, none, W::Wa14016740474));
  CHECK(!workaround_applies(info_for(0x7D41, 14), none, W::Wa14016740474));   // unknown stepping: no range matches
  CHECK(workaround_applies(bmg, none, W::Wa15015413771) && !workaround_applies(mtl_a, none, W::Wa15015413771));
  CHECK(workaround_applies(lnl_a, none, W::Wa16018781658) && !workaround_applies(lnl_b, none, W::Wa16018781658));
  CHECK(workaround_applies(lnl_a, none, W::Wa16023981245) && workaround_applies(wcl, none, W::Wa16023981245) &&
        !workaround_applies(bmg, none, W::Wa16023981245) && !workaround_applies(nvl, none, W::Wa16023981245));
  CHECK(workaround_applies(nvl, none, W::Wa16024710867) && !workaround_applies(ptl_a, none, W::Wa16024710867));
  CHECK(workaround_applies(lnl_b, none, W::Wa18034343758) && workaround_applies(ptl_a, none, W::Wa18034343758) &&
        !workaround_applies(ptl_b, none, W::Wa18034343758));
  CHECK(!workaround_applies(ehl_a, none, W::Wa22010492432) && workaround_applies(ehl_b, none, W::Wa22010492432) &&
        workaround_applies(tgl, none, W::Wa22010492432) && !workaround_applies(tgl24, none, W::Wa22010492432));
  CHECK(workaround_applies(ptl_a, none, W::Wa22020432604) && !workaround_applies(nvl, none, W::Wa22020432604) &&
        workaround_applies(nvl, none, W::Wa22020299601));
  CHECK(workaround_applies(mtl_a, none, W::Wa22021048059) && workaround_applies(nvl, none, W::Wa22021048059) &&
        !workaround_applies(dg2, none, W::Wa22021048059));
  CHECK(workaround_applies(ptl_b, none, W::Wa14022081154) && !workaround_applies(lnl_b, none, W::Wa14022081154));
  CHECK(workaround_applies(tgl, PchType::Tgp, W::Wa14011294188) && workaround_applies(adlp, PchType::Adp, W::Wa14011294188) &&
        !workaround_applies(tgl, PchType::Mcc, W::Wa14011294188) && !workaround_applies(dg2, PchType::Dg2, W::Wa14011294188));
  CHECK(workaround_applies(dg2, none, W::Wa14011508470) && !workaround_applies(icl, none, W::Wa14011508470));
  CHECK(workaround_applies(adlp, none, W::Wa14011503030) && !workaround_applies(tgl, none, W::Wa14011503030));
  CHECK(workaround_applies(lnl_a, none, W::Wa15013987218) && !workaround_applies(ptl_a, none, W::Wa15013987218));
  CHECK(workaround_applies(adlp, none, W::Wa16013190616) && workaround_applies(adlp, none, W::Wa22011091694));
  // Every workaround has a name; an out-of-range value is "?".
  for (uint32_t i = 0; i < uint32_t(W::Count); ++i) CHECK(workaround_name(W(i))[0] != '?');
  CHECK(workaround_name(W::Count)[0] == '?' && !workaround_applies(nvl, none, W::Count));
}

void test_quirks() {
  CHECK(device_quirks(0x191B, 0x1179, 0xF840) == kQuirkPanelPowerCycle1300Ms);
  CHECK(device_quirks(0x191B, 0x1179, 0xF841) == 0 && device_quirks(0x191C, 0x1179, 0xF840) == 0);
  CHECK(device_quirks(0x3184, 0x1849, 0x2212) == kQuirkHdmiDdiDisableDelay && device_quirks(0x3185, 0x1019, 0xA94D) == kQuirkHdmiDdiDisableDelay);
  CHECK(device_quirks(0x0F31, 0x103C, 0x220F) == kQuirkInvertBrightness);
  CHECK(device_quirks(0x8A52, 0x1028, 0x08B0) == kQuirkEdpLimitHbr2 && device_quirks(0x7D55, 0x103C, 0x8C31) == kQuirkEdpLimitHbr2);
  CHECK(device_quirks(0xB080, 0x1D72, 0x2424) == kQuirkNoPsr2 && device_quirks(0x7D67, 0x1043, 0x3B29) == kQuirkAllowEdpJoiner);
  DmiStrings ncr;
  ncr.sys_vendor = "NCR Corporation";
  CHECK(dmi_quirks(ncr) == kQuirkInvertBrightness);
  DmiStrings tst;
  tst.board_vendor = "AMI Corporation";
  tst.board_name = "Aptio CRB";
  tst.product_name = "To be filled by O.E.M.";
  tst.bios_date = "04/15/2014";
  CHECK(dmi_quirks(tst) == kQuirkInvertBrightness);
  tst.bios_date = "04/16/2014";   // the same generic strings on another board
  CHECK(dmi_quirks(tst) == 0);
  DmiStrings lindar;
  lindar.board_vendor = "Google";
  lindar.board_name = "Lindar";
  lindar.product_sku = "sku524295";
  CHECK(dmi_quirks(lindar) == kQuirkNoPpsBacklightHook);
  lindar.product_sku = "sku524296";
  CHECK(dmi_quirks(lindar) == 0 && dmi_quirks(DmiStrings{}) == 0);
  const uint8_t parade[3] = {0x38, 0xEC, 0x11}, other[3] = {0x00, 0x22, 0xB9};
  CHECK(sink_quirks(0x7D55, 0x1028, 0x0CC7, parade) == kQuirkFastWakePrechargePlus2);
  CHECK(sink_quirks(0x7D55, 0x1028, 0x0CC7, other) == 0);
  CHECK(sink_quirks(0x1234, 0x1028, 0x0DBA, other) == kQuirkNoEdpPanelReplay);   // any device
  CHECK(sink_quirks(0x591B, 0x1558, 0x9501, parade) == kQuirkDpcdBacklight && sink_quirks(0x3E9B, 0x1558, 0x8500, parade) == kQuirkDpcdBacklight);
  CHECK(sink_quirks(0x3E9B, 0x1558, 0x8501, parade) == 0);
}

// ---------------------------------------------------------------- 15.5 clock gating

void test_clock_gating() {
  {
    Rig rig(info_for(0x1916, 9), PchType::Spt);
    rig.gating.init();
    CHECK(peek(rig, reg::kChickenPar11) == ((1u << 3) | (1u << 15)));
    CHECK(peek(rig, reg::kGen8ChickenDcpr1) == (1u << 13) && peek(rig, reg::kDispArbCtl) == ((1u << 31) | (1u << 15)));
    CHECK(peek(rig, reg::kChickenMisc2) == 0 && peek(rig, reg::kSouthDspclkGateD) == 0);
    // #0868 on a Sunrise Point PCH: bit 31 for the length of a transfer.
    CHECK(rig.gating.gmbus_gating_workaround());
    rig.gating.gmbus_transfer(true);
    CHECK(peek(rig, reg::kSouthDspclkGateD) == (1u << 31));
    rig.gating.gmbus_transfer(false);
    CHECK(peek(rig, reg::kSouthDspclkGateD) == 0);
    // No PIPE_CHICKEN below version 11.
    rig.gating.pipe_chicken(kPipeA);
    CHECK(rig.r.writes_to(reg::PipeChicken(kPipeA)).empty());
  }
  {
    Rig rig(info_for(0x5916, 9), PchType::Cnp);
    rig.r.poke(reg::kChickenMisc2, 1u << 13);
    rig.gating.init();
    CHECK(peek(rig, reg::kChickenPar11) == ((1u << 3) | (1u << 15) | (1u << 22)));
    CHECK(peek(rig, reg::kChickenMisc2) == (1u << 14));                      // #1142: 14 set, 13 cleared
    CHECK(peek(rig, reg::kSouthDspclkGateD) == (1u << 13));                  // #1181 on Cannon Point
  }
  {
    Rig rig(info_for(0x5A84, 9), PchType::None);
    rig.gating.init();
    CHECK(peek(rig, reg::kGen9ClkgateDis0) == ((1u << 13) | (1u << 14)) && peek(rig, reg::kRmTimeout) == 950);
    CHECK(peek(rig, reg::kDispArbCtl) == ((1u << 31) | (1u << 15)) && peek(rig, reg::kChickenPar11) == (1u << 3));
    rig.gating.gmbus_transfer(true);
    CHECK(peek(rig, reg::kGen9ClkgateDis4) == (1u << 14) && peek(rig, reg::kSouthDspclkGateD) == 0);
    rig.gating.gmbus_transfer(false);
    CHECK(peek(rig, reg::kGen9ClkgateDis4) == 0);
  }
  {
    Rig rig(info_for(0x3184, 10), PchType::None);
    rig.gating.init();
    CHECK(peek(rig, reg::kGen9ClkgateDis0) == ((1u << 13) | (1u << 14) | (1u << 27)) && peek(rig, reg::kRmTimeout) == 0);
    CHECK(peek(rig, reg::kDispArbCtl) == (1u << 31));   // #0562 is not for Gemini Lake
  }
  {
    Rig rig(info_for(0x8A52, 11), PchType::Icp);
    rig.gating.init();
    CHECK(peek(rig, reg::kGen9ClkgateDis0) == (1u << 27) && peek(rig, reg::kGen8ChickenDcpr1) == (1u << 22));
    CHECK(!rig.gating.gmbus_gating_workaround());
    rig.gating.gmbus_transfer(true);
    CHECK(rig.r.writes_to(reg::kSouthDspclkGateD).empty());
    rig.gating.pipe_chicken(kPipeB);
    CHECK(peek(rig, reg::PipeChicken(kPipeB)) == ((1u << 7) | (1u << 15)));
    // Dynamic gating: set before the update that needs it, cleared after the one that no longer does, no write when unchanged.
    rig.gating.pre_plane_update(kPipeA, true, false);
    CHECK(peek(rig, reg::ClkgateDisPsl(kPipeA)) == (1u << 8));
    rig.gating.pre_plane_update(kPipeA, true, true);
    CHECK(peek(rig, reg::ClkgateDisPsl(kPipeA)) == ((1u << 8) | (1u << 28)));
    rig.gating.post_plane_update(kPipeA, true, true);
    CHECK(rig.r.writes_to(reg::ClkgateDisPsl(kPipeA)).size() == 2);
    rig.gating.post_plane_update(kPipeA, false, true);
    CHECK(peek(rig, reg::ClkgateDisPsl(kPipeA)) == (1u << 28) && rig.gating.dynamic_bits(kPipeA) == (1u << 28));
    rig.gating.post_plane_update(kPipeA, false, false);
    CHECK(peek(rig, reg::ClkgateDisPsl(kPipeA)) == 0);
    rig.gating.pre_plane_update(7, true, true);   // no such pipe
    CHECK(rig.gating.dynamic_bits(7) == 0);
  }
  {
    Rig rig(info_for(0x9A49, 12), PchType::Tgp);
    rig.r.poke(reg::kClkreqPolicy, 0x3);
    rig.gating.init();
    CHECK(peek(rig, reg::kClkreqPolicy) == 0x1 && peek(rig, reg::kGen9ClkgateDis0) == (1u << 27));
    rig.gating.pre_plane_update(kPipeA, true, false);   // version 11 only
    CHECK(rig.r.writes_to(reg::ClkgateDisPsl(kPipeA)).empty());
  }
  {
    Rig rig(info_for(0x46A6, 13), PchType::Adp);
    rig.r.poke(reg::kGen8ChickenDcpr1, 1u << 7);
    rig.gating.init();
    CHECK(peek(rig, reg::kGen9ClkgateDis5) == (1u << 17) && peek(rig, reg::kGen8ChickenDcpr1) == 0);
    rig.gating.pipe_chicken(kPipeC);
    CHECK(peek(rig, reg::PipeChicken(kPipeC)) == ((1u << 7) | (1u << 15) | (1u << 30)));
  }
  {
    Rig rig(info_for(0x56A0, 13), PchType::Dg2);
    rig.r.poke(reg::PipeChicken(kPipeA), 1u << 30);
    rig.gating.pipe_chicken(kPipeA);
    CHECK(peek(rig, reg::PipeChicken(kPipeA)) == ((1u << 7) | (1u << 15) | (1u << 12)));   // DG2: bit 30 cleared, 12 set
  }
  {
    Rig lnl(info_for(0x64A0, 20), PchType::Lnl);
    lnl.gating.pipe_chicken(kPipeA);
    CHECK(peek(lnl, reg::PipeChicken(kPipeA)) == ((1u << 7) | (1u << 15) | (1u << 30)));
    Rig nvl(info_for(0xD750, 35), PchType::Lnl);
    nvl.gating.init();
    nvl.gating.pipe_chicken(kPipeA);
    CHECK(peek(nvl, reg::kGen9ClkgateDis0) == (1u << 21));
    CHECK(peek(nvl, reg::PipeChicken(kPipeA)) == ((1u << 7) | (1u << 15)));   // recovery is left alone after version 29
  }
}

// ---------------------------------------------------------------- 12.6.1 combo PHYs

void test_combo_tables() {
  bool fallback = true;
  ProcmonValues v = combo_procmon_values(phy::kVoltageInfo105v | phy::kProcessInfoDot1, &fallback);
  CHECK(!fallback && v.dw1 == 0x00440000 && v.dw9 == 0x9A00AB25 && v.dw10 == 0x8AE38FF1);
  v = combo_procmon_values(phy::kVoltageInfo095v | phy::kProcessInfoDot0 | 0x3, &fallback);   // other bits are ignored
  CHECK(!fallback && v.dw9 == 0x86E172C7 && v.dw10 == 0x77CA5EAB);
  v = combo_procmon_values(phy::kVoltageInfo085v | phy::kProcessInfoDot1, &fallback);          // "N/A" in the PRMs
  CHECK(fallback && v.dw9 == 0x62AB67BB && v.dw10 == 0x51914F96);
  v = combo_procmon_values(phy::kVoltageInfo105v | phy::kProcessInfoDot4, &fallback);
  CHECK(fallback && v.dw1 == 0);
  const DisplayInfo icl = info_for(0x8A52, 11), ehl = info_for(0x4571, 11), rkl = info_for(0x4C8A, 12), adls = info_for(0x4680, 12);
  const DisplayInfo tgl = info_for(0x9A49, 12), dg2 = info_for(0x56A0, 13);
  CHECK(combo_phy_has_misc(icl, kPhyA) && combo_phy_has_misc(icl, kPhyB) && !combo_phy_has_misc(icl, kPhyC));
  CHECK(combo_phy_has_misc(ehl, kPhyB) && !combo_phy_has_misc(ehl, kPhyC) && phy_is_combo(ehl, kPhyC));
  CHECK(combo_phy_has_misc(adls, kPhyA) && !combo_phy_has_misc(adls, kPhyB) && !combo_phy_has_misc(dg2, kPhyA));
  CHECK(combo_phy_is_master(adls, kPhyD) && !combo_phy_is_master(adls, kPhyC) && combo_phy_is_master(rkl, kPhyC));
  CHECK(combo_phy_is_master(tgl, kPhyA) && !combo_phy_is_master(tgl, kPhyB) && !combo_phy_is_master(dg2, kPhyA));
  uint32_t field = 0xFF;
  CHECK(combo_lane_power_down(1, false, false, &field) && field == 0xE);
  CHECK(combo_lane_power_down(2, true, false, &field) && field == 0x3);
  CHECK(combo_lane_power_down(3, false, true, &field) && field == 0x8);
  CHECK(combo_lane_power_down(4, true, true, &field) && field == 0x0);
  field = 0x55;
  CHECK(!combo_lane_power_down(3, false, false, &field) && !combo_lane_power_down(0, false, false, &field) &&
        !combo_lane_power_down(5, false, true, &field) && field == 0x55);
}

void test_combo_init() {
  Rig rig(info_for(0x9A49, 12, 0, Stepping{}, 38400), PchType::Tgp);
  broadcast_groups(rig, kPhyA);
  broadcast_groups(rig, kPhyB);
  rig.r.poke(phy::IclPortCompDw3(kPhyA), phy::kVoltageInfo105v | phy::kProcessInfoDot1);
  rig.r.poke(phy::IclPortCompDw3(kPhyB), phy::kVoltageInfo085v | phy::kProcessInfoDot1);
  rig.r.poke(phy::IclPortCompDw1(kPhyA), 0xFFFFFFFF);
  rig.r.poke(reg::IclPhyMisc(kPhyA), 1u << 23);
  rig.r.poke(reg::IclPhyMisc(kPhyB), 1u << 23);
  rig.r.poke(phy::IclPortPcsDw1Ln(0, kPhyA), 3u << 20);
  CHECK(!rig.combo.hardware_initialised(kPhyA) && !rig.combo.verify(kPhyA));
  CHECK(rig.combo.init_all() == ((1u << kPhyA) | (1u << kPhyB)));
  CHECK(rig.combo.procmon_fallbacks() == 1);
  CHECK(peek(rig, phy::IclPortCompDw1(kPhyA)) == 0xFF44FF00 && peek(rig, phy::IclPortCompDw9(kPhyA)) == 0x9A00AB25);
  CHECK(peek(rig, phy::IclPortCompDw10(kPhyB)) == 0x51914F96);
  CHECK(peek(rig, phy::IclPortCompDw8(kPhyA)) == (1u << 24) && peek(rig, phy::IclPortCompDw8(kPhyB)) == 0);   // IREFGEN on the master
  CHECK(peek(rig, reg::IclPhyMisc(kPhyA)) == 0 && peek(rig, reg::IclPhyMisc(kPhyB)) == 0);
  CHECK(peek(rig, phy::IclPortTxDw8Ln(2, kPhyA)) == ((1u << 31) | (1u << 29)));
  CHECK((peek(rig, phy::IclPortPcsDw1Ln(0, kPhyA)) & (3u << 20)) == 0);
  CHECK(peek(rig, phy::IclPortClDw5(kPhyB)) == (1u << 4) && peek(rig, phy::IclPortCompDw0(kPhyB)) == (1u << 31));
  // The master is initialised first.
  CHECK(first_write(rig.r, phy::IclPortCompDw0(kPhyA)) < first_write(rig.r, phy::IclPortCompDw0(kPhyB)));
  CHECK(rig.combo.verify(kPhyA) && rig.combo.verify(kPhyB));
  // Initialised and verified: left alone. A value that drifted: initialised again.
  CHECK(rig.combo.init_all() == 0);
  rig.r.poke(phy::IclPortCompDw9(kPhyB), 0);
  CHECK(rig.combo.hardware_initialised(kPhyB) && !rig.combo.verify(kPhyB));
  CHECK(rig.combo.init_all() == (1u << kPhyB));
  rig.r.poke(phy::IclPortCompDw9(kPhyB), 0);
  CHECK(rig.combo.init_all(1u << kPhyB) == 0);   // skipped
  // Uninit: the master last.
  const size_t before = rig.r.writes().size();
  rig.combo.uninit_all();
  CHECK(peek(rig, reg::IclPhyMisc(kPhyA)) == (1u << 23) && peek(rig, phy::IclPortCompDw0(kPhyA)) == 0);
  CHECK(last_write(rig.r, phy::IclPortCompDw0(kPhyB)) < last_write(rig.r, phy::IclPortCompDw0(kPhyA)));
  CHECK(last_write(rig.r, phy::IclPortCompDw0(kPhyB)) >= before);
  // Lane power-down.
  rig.r.poke(phy::IclPortClDw10(kPhyA), 0xFFFFFFFF);
  CHECK(rig.combo.power_down_lanes(kPhyA, 2, false, false) && peek(rig, phy::IclPortClDw10(kPhyA)) == 0xFFFFFFCF);
  CHECK(!rig.combo.power_down_lanes(kPhyA, 3, false, false) && !rig.combo.power_down_lanes(kPhyC, 1, false, false));
}

void test_combo_ehl_mux() {
  Rig rig(info_for(0x4571, 11), PchType::Icp);
  rig.combo.set_ddi_d_external(true);
  rig.combo.init_phy(kPhyA);
  CHECK(peek(rig, reg::IclPhyMisc(kPhyA)) == (1u << 28));
  CHECK(rig.combo.verify(kPhyA));
  rig.combo.set_ddi_d_external(false);
  CHECK(!rig.combo.verify(kPhyA));   // the routing changed: initialise again
  rig.combo.init_phy(kPhyA);
  CHECK(peek(rig, reg::IclPhyMisc(kPhyA)) == 0);
  rig.combo.set_ddi_d_external(true);
  rig.combo.init_phy(kPhyA);
  rig.combo.uninit_phy(kPhyA);
  CHECK(peek(rig, reg::IclPhyMisc(kPhyA)) == (1u << 23));   // MUX_DDID cleared, power-down set
  // PHY C has no PHY_MISC: only COMP_INIT.
  rig.combo.init_phy(kPhyC);
  CHECK(rig.combo.hardware_initialised(kPhyC) && rig.r.writes_to(reg::IclPhyMisc(kPhyC)).empty());
  CHECK(!rig.combo.hardware_initialised(kPhyD));
}

// ---------------------------------------------------------------- 7.1 core init and uninit

void test_core_skylake() {
  Rig rig(info_for(0x1916, 9), PchType::Spt);
  CoreInitResult result;
  CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Ok && result.failed_step == 0 && rig.core.initialised());
  CHECK(peek(rig, reg::kHswNdeRstwrnOpt) == (1u << 4));
  CHECK(rig.requested(power::WellId::Pw1) && rig.requested(power::WellId::MiscIo));
  CHECK(rig.cdclk.current().cdclk_khz != 0 && !result.cdclk_kept);
  CHECK(result.dbuf_slices == kDbufS1 && (peek(rig, 0x45008) >> 30) == 3);
  CHECK(peek(rig, reg::kChickenPar11) == ((1u << 3) | (1u << 15)));   // 15.5 at the end
  CHECK(result.combo_phys_programmed == 0 && rig.r.writes_to(reg::kSouthDspclkGateD).empty());
  CHECK(rig.hw.power.dc_value() == 0);
  // Order: handshake, PW1, CD clock, DBUF, gating.
  CHECK(first_write(rig.r, reg::kHswNdeRstwrnOpt) < first_write(rig.r, 0x45404));
  CHECK(first_write(rig.r, 0x45404) < first_write(rig.r, reg::kLcpll1Ctl));
  CHECK(first_write(rig.r, reg::kLcpll1Ctl) < first_write(rig.r, 0x45008));
  CHECK(first_write(rig.r, 0x45008) < first_write(rig.r, reg::kChickenPar11));
  // Uninit: slices off, the CD clock in bypass (DPLL0 off), PW1 off and 10 µs.
  const uint64_t t = rig.time.total_delay_us();
  CHECK(rig.core.uninit() == CoreStatus::Ok && !rig.core.initialised());
  CHECK((peek(rig, 0x45008) >> 30) == 0 && (peek(rig, reg::kLcpll1Ctl) >> 31) == 0);
  CHECK(!rig.requested(power::WellId::Pw1) && rig.requested(power::WellId::MiscIo));
  CHECK(rig.time.total_delay_us() - t >= 10);
}

void test_core_broxton() {
  Rig rig(info_for(0x5A84, 9), PchType::None);
  rig.r.poke(reg::kHswNdeRstwrnOpt, (1u << 4) | 1u);
  CoreInitResult result;
  CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Ok);
  CHECK(peek(rig, reg::kHswNdeRstwrnOpt) == 1u);   // the handshake must be 0 without a PCH
  CHECK(rig.requested(power::WellId::Pw1) && peek(rig, reg::kRmTimeout) == 950);
  CHECK((peek(rig, reg::kBxtDePllEnable) >> 31) == 1);
}

void test_core_ice_lake() {
  Rig rig(info_for(0x8A52, 11, 0, Stepping{}, 38400), PchType::Icp);
  rig.r.poke(reg::IclPhyMisc(kPhyA), 1u << 23);
  CoreInitResult result;
  CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Ok);
  CHECK(result.combo_phys_programmed == ((1u << kPhyA) | (1u << kPhyB)));
  CHECK(rig.requested(power::WellId::Pw1) && rig.idx(power::WellId::MiscIo) < 0);
  // Combo PHYs before PW1; ABOX0 credits; no trackers (version 11).
  CHECK(first_write(rig.r, phy::IclPortCompDw0(kPhyA)) < first_write(rig.r, 0x45404));
  CHECK(peek(rig, reg::MbusAboxCtl(0)) == (reg::MbusAboxBtCreditPool1(16) | reg::MbusAboxBtCreditPool2(16) | reg::MbusAboxBCredit(1) |
                                            reg::MbusAboxBwCredit(1)));
  CHECK((peek(rig, 0x45008) & reg::kDbufTrackerStateServiceMask.mask()) == 0);
  CHECK(rig.r.writes_to(reg::kGen11ChickenDcpr2).empty() && peek(rig, reg::kGen8ChickenDcpr1) == (1u << 22));
  // Uninit: PHY A (master) after PHY B, PHY_MISC power-down set.
  CHECK(rig.core.uninit() == CoreStatus::Ok);
  CHECK(last_write(rig.r, phy::IclPortCompDw0(kPhyB)) < last_write(rig.r, phy::IclPortCompDw0(kPhyA)));
  CHECK(peek(rig, reg::IclPhyMisc(kPhyA)) == (1u << 23) && (peek(rig, reg::kBxtDePllEnable) >> 31) == 0);
  CHECK(last_write(rig.r, 0x45404) < last_write(rig.r, phy::IclPortCompDw0(kPhyB)));   // PW1 off before the PHYs
}

void test_core_tiger_lake() {
  Rig rig(info_for(0x9A49, 12, 0, Stepping{}, 38400), PchType::Tgp);
  CoreInitOptions options;
  options.dram = DramType::Lpddr4;
  options.dram_channels = 4;
  CoreInitResult result;
  CHECK(rig.core.init(options, &result) == CoreStatus::Ok);
  CHECK(peek(rig, reg::kSouthDspclkGateD) == (1u << 15));                     // Wa_14011294188
  CHECK(reg::kDbufTrackerStateServiceMask.take(peek(rig, 0x45008)) == 8 && reg::kDbufTrackerStateServiceMask.take(peek(rig, 0x44FE8)) == 8);
  CHECK(peek(rig, reg::kGen11ChickenDcpr2) == (0xFu << 24));                  // Wa_14011508470
  CHECK(!rig.r.writes_to(reg::BwBuddyPageMask(1)).empty() || !rig.r.writes_to(reg::BwBuddyCtl(1)).empty());
  CHECK(rig.r.writes_to(reg::kXelpdDisplayErrFatalMask).empty());
  // The order of 7.1 for the steps that write: 2 before 3 before 4 before 5, 7 before 8.
  CHECK(first_write(rig.r, reg::kSouthDspclkGateD) < first_write(rig.r, reg::kHswNdeRstwrnOpt));
  CHECK(first_write(rig.r, reg::kHswNdeRstwrnOpt) < first_write(rig.r, phy::IclPortCompDw0(kPhyA)));
  // Step 7 (tracker state service) before step 8 (the power request) in DBUF_CTL_S1.
  const auto s1 = rig.r.writes_to(0x45008);
  CHECK(s1.size() >= 2 && s1[0] == reg::DbufTrackerStateService(8) && (s1[1] >> 31) == 1);
}

void test_core_dg2() {
  Rig rig(info_for(0x56A0, 13), PchType::Dg2);
  rig.hw.snps_model = true;
  rig.hw.snps_uncalibrated = 1u << kPhyB;
  const uint64_t t = rig.time.now_us();
  CoreInitResult result;
  CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Ok);
  CHECK(result.snps_uncalibrated == (1u << kPhyB) && rig.time.now_us() - t >= IntelDisplaySklCore::kSnpsCalibrationUs);
  CHECK(peek(rig, reg::kXelpdDisplayErrFatalMask) == 0xFFFFFFFF && peek(rig, reg::kGen11ChickenDcpr2) == (0xFu << 24));
  CHECK(rig.r.writes_to(reg::BwBuddyPageMask(0)).empty() && rig.r.writes_to(reg::BwBuddyCtl(0)).empty());   // discrete: no BW buddy
  CHECK(result.combo_phys_programmed == 0);
  rig.hw.snps_uncalibrated = 0;
  CHECK(rig.core.wait_snps_calibration() == 0);
}

void test_core_meteor_lake() {
  Rig rig(info_for(0x7D41, 14), PchType::Mtl);
  rig.hw.power.set_dc_value((1u << 20) | (1u << 21) | 2u);   // the firmware left DC6 and the PG1 latches
  CoreInitResult result;
  CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Ok);
  CHECK(peek(rig, reg::kHswNdeRstwrnOpt) == ((1u << 4) | (1u << 6)));
  CHECK(rig.hw.power.dc_value() == 0);
  CHECK(reg::kXelpdpPmdemandDbufsMask.take(peek(rig, IntelDisplaySklPmDemand::kRequest0)) == 1);
  CHECK(!rig.r.writes_to(IntelDisplaySklPmDemand::kRequest1).empty());
  // PM demand after the slices.
  CHECK(first_write(rig.r, 0x45008) < first_write(rig.r, IntelDisplaySklPmDemand::kRequest1));
}

void test_core_battlemage_lunar_nova() {
  {
    Rig rig(info_for(0xE20B, 14, 1), PchType::Mtl);
    CoreInitResult result;
    CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Ok);
    CHECK(peek(rig, reg::kChickenMisc2) == (1u << 27));
  }
  {
    Rig rig(info_for(0x64A0, 20), PchType::Lnl);
    CoreInitOptions options;
    options.pica = true;
    CoreInitResult result;
    CHECK(rig.core.init(options, &result) == CoreStatus::Ok);
    CHECK((peek(rig, 0x16FE04) >> 30) == 3);   // PICA requested and on
    const auto gate = rig.r.writes_to(reg::kSouthDspclkGateD);
    CHECK(gate.size() == 2 && gate[0] == (1u << 31) && gate[1] == 0);   // Wa_15013987218: set then clear
    CHECK(peek(rig, reg::kHswNdeRstwrnOpt) == ((1u << 4) | (1u << 6)));
    Rig without(info_for(0x64A0, 20), PchType::Lnl);
    CHECK(without.core.init(CoreInitOptions{}, &result) == CoreStatus::Ok && without.r.writes_to(0x16FE04).empty());
  }
  {
    Rig rig(info_for(0xD750, 35), PchType::Lnl);
    CoreInitResult result;
    CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Ok);
    CHECK(rig.r.writes_to(reg::kHswNdeRstwrnOpt).empty() && peek(rig, reg::kGen9ClkgateDis0) == (1u << 21));
  }
}

void test_core_resume_dmc() {
  DmaArena arena;
  const DisplayInfo tgl = info_for(0x9A60, 12, 0, step('D', 0), 38400);
  drivertest::FakeDmcPackage pkg;
  drivertest::FakeDmcProgram program;
  program.mmio_address = {0x8F074};
  program.mmio_data = {1};
  pkg.programs.push_back(program);
  pkg.entries = {{0, '*', '*', 0}};
  const std::vector<uint8_t> file = pkg.build();
  {
    Rig rig(tgl, PchType::Tgp, &arena);
    IntelDisplaySklDmc& real = *rig.dmc;
    CoreInitOptions options;
    options.resume = true;
    CoreInitResult result;
    // Not taken yet: nothing to reload.
    CHECK(rig.core.init(options, &result) == CoreStatus::Ok && !result.dmc_loaded && !rig.dc.dmc_loaded());
    CHECK(real.take_image(ConstByteView(file.data(), file.size())) == DmcError::None);
    CHECK(rig.core.init(options, &result) == CoreStatus::Ok && result.dmc_loaded && rig.dc.dmc_loaded());
    CHECK(peek(rig, 0x8F074) == 1 && !rig.r.writes_to(0x80000).empty());
    // A cold load (not a resume) leaves the DMC to the caller.
    CoreInitResult cold;
    const size_t writes = rig.r.writes_to(0x80000).size();
    CHECK(rig.core.init(CoreInitOptions{}, &cold) == CoreStatus::Ok && !cold.dmc_loaded && rig.r.writes_to(0x80000).size() == writes);
  }
}

void test_core_failures() {
  {
    Rig rig(info_for(0x1916, 9), PchType::Spt);
    rig.r.set_dead(true);
    CoreInitResult result;
    CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::DeviceNotAnswering && result.failed_step == 1 && !rig.core.initialised());
  }
  {
    Rig rig(info_for(0x8A52, 11, 0, Stepping{}, 38400), PchType::Icp);
    rig.hw.power.set_dc_value(2);
    rig.hw.power.dc_stuck = true;
    CoreInitResult result;
    CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::DcState && result.failed_step == 1);
    CHECK(rig.r.writes_to(0x45404).empty());   // nothing after step 1
  }
  {
    Rig rig(info_for(0x8A52, 11, 0, Stepping{}, 38400), PchType::Icp);
    rig.hw.power.fuses_missing = 1u << 0;   // PG0 never distributes: PW1 is not enabled
    CoreInitResult result;
    CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::PowerWell && result.failed_step == 5);
    CHECK(rig.r.writes_to(reg::kBxtDePllEnable).empty());
  }
  {
    Rig rig(info_for(0x8A52, 11, 0, Stepping{}, 38400), PchType::Icp);
    rig.hw.pll_stuck = true;
    CoreInitResult result;
    CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Cdclk && result.failed_step == 6);
    CHECK(rig.r.writes_to(0x45008).empty());
  }
  {
    Rig rig(info_for(0x9A49, 12, 0, Stepping{}, 38400), PchType::Tgp);
    rig.hw.dbuf_stuck = 1;
    CoreInitResult result;
    CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Dbuf && result.failed_step == 8);
    CHECK(rig.r.writes_to(reg::kGen11ChickenDcpr2).empty());
  }
  {
    // A slice that stays on at uninit is reported, and the rest is still switched off.
    Rig rig(info_for(0x9A49, 12, 0, Stepping{}, 38400), PchType::Tgp);
    CoreInitResult result;
    CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Ok);
    rig.hw.dbuf_stuck = 1;
    CHECK(rig.core.uninit() == CoreStatus::Dbuf && !rig.requested(power::WellId::Pw1));
    CHECK((peek(rig, reg::kBxtDePllEnable) >> 31) == 0);
  }
  {
    Rig rig(info_for(0x7D41, 14), PchType::Mtl);
    rig.hw.pm_demand_stuck = true;
    CoreInitResult result;
    CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::PmDemand && result.failed_step == 8);
  }
  {
    // A CD PLL that does not unlock at uninit.
    Rig rig(info_for(0x8A52, 11, 0, Stepping{}, 38400), PchType::Icp);
    CoreInitResult result;
    CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Ok);
    rig.hw.pll_stuck = true;
    CHECK(rig.core.uninit() == CoreStatus::Cdclk);
    CHECK(!rig.requested(power::WellId::Pw1));
  }
  for (uint8_t s = 0; s < uint8_t(CoreStatus::DeviceNotAnswering) + 1; ++s) CHECK(core_status_name(CoreStatus(s))[0] != '?');
}

}  // namespace

int main() {
  test_workaround_conditions();
  test_quirks();
  test_clock_gating();
  test_combo_tables();
  test_combo_init();
  test_combo_ehl_mux();
  test_core_skylake();
  test_core_broxton();
  test_core_ice_lake();
  test_core_tiger_lake();
  test_core_dg2();
  test_core_meteor_lake();
  test_core_battlemage_lunar_nova();
  test_core_resume_dmc();
  test_core_failures();
  if (g_failed) {
    printf("IntelDisplaySklCoreTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklCoreTest: all passed\n");
  return 0;
}
