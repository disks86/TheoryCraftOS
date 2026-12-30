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

// The BTC DPM rules of docs/Hardware/AMD/EvergreenNorthernIslands.md 15.7.1 and the PowerTables companion (sections 1 and 3), written
// again here from the documents: each adjust rule on its own (DC clamp, memory-clock switching off for several CRTCs or a short vertical
// blank, the blacklist and the engine-clock grid with its 11500 entry, monotonic levels, the ratio and delta limits, the dependency tables
// with the display-clock table, the VDDC-VDDCI delta, DC compatibility, the PCIe gen 2 voltage), the activity values of a UVD state, the
// stutter rules (Lombok IDs, MC_PMG_AUTO_CFG), the MC register table from a VBIOS table (the _LP shadows, the derived EMRS/MRS/MRS1
// entries, the valid mask, no ranges, too many ranges, too many changing registers), and the clock-gating sequences as read-modify-write
// against a register model. Several threads run the pure rules at once.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenBtcDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPowerStates.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_evergreen;
namespace btc = reg::btc;
namespace pt = power_tables;
namespace amd_atom = hardware::amd_atom;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kBarts = 0x6738, kTurks = 0x6758, kLombok = 0x6840, kCaicos = 0x6760, kCayman = 0x6718, kCypress = 0x6898;

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

CyState state(CyLevel low, CyLevel medium, CyLevel high) {
  CyState s;
  s.levels[0] = low, s.levels[1] = medium, s.levels[2] = high;
  return s;
}

BtcAdjustInput ac_input() {
  BtcAdjustInput in;
  in.ac = {100000, 120000, 1200, 1150};
  in.active_crtcs = 1;
  in.vblank_us = 1000;
  in.gddr5 = true;
  return in;
}

void constants_and_grid() {
  CHECK(btc_delta_limit(chip(kTurks)) == 15000 && btc_delta_limit(chip(kBarts)) == 10000 && btc_delta_limit(chip(kCaicos)) == 10000);
  // The grid: 40 entries, 5000 .. 200000, the 23rd written 11500.
  CHECK(sizeof(pt::kBtcValidSclk) / sizeof(pt::kBtcValidSclk[0]) == 40 && pt::kBtcValidSclk[0] == 5000 && pt::kBtcValidSclk[22] == 11500);
  CHECK(pt::kBtcValidSclk[39] == 200000);
  CHECK(btc_valid_sclk(100000, 0) == 5000 && btc_valid_sclk(100000, 5001) == 10000 && btc_valid_sclk(100000, 45000) == 45000);
  CHECK(btc_valid_sclk(100000, 95001) == 100000 && btc_valid_sclk(100000, 100001) == 100000);   // above the maximum: the maximum
  CHECK(btc_valid_sclk(300000, 110001) == 120000);   // in table order the 11500 entry is below the request: skipped
  CHECK(btc_valid_sclk(300000, 200001) == 300000);   // past the grid: the maximum
  CHECK(btc_valid_sclk(7000, 6000) == 7000);
  // The blacklist: (10000 .. 25000, 30000).
  CHECK(pt::kBtcBlacklistClocks[0].sclk_10khz == 10000 && pt::kBtcBlacklistClocks[3].sclk_10khz == 25000);
  uint32_t sclk = 10000;
  btc_skip_blacklist(100000, 30000, &sclk);
  CHECK(sclk == 30000);   // 10000 -> 15000 -> 20000 -> 25000 -> 30000, each blacklisted with 30000 up to 25000
  sclk = 10000;
  btc_skip_blacklist(100000, 40000, &sclk);
  CHECK(sclk == 10000);
  sclk = 15000;
  btc_skip_blacklist(15000, 30000, &sclk);   // at the maximum: left
  CHECK(sclk == 15000);
  sclk = 15000;
  btc_skip_blacklist(18000, 30000, &sclk);   // the next grid value is capped at the maximum
  CHECK(sclk == 18000);
  // The activity values.
  const CyActivity plain = btc_activity(false, true), hs = btc_activity(true, true), ls = btc_activity(true, false);
  CHECK(plain.rlp == cy_dpm::kRlp && plain.rmp == cy_dpm::kRmp && plain.lhp == cy_dpm::kLhp && plain.lmp == cy_dpm::kLmp);
  CHECK(hs.rlp == 20 && hs.rmp == 50 && hs.lhp == 50 && hs.lmp == 20);
  CHECK(ls.rlp == 10 && ls.rmp == 100 && ls.lhp == 100 && ls.lmp == 10);
  CHECK(btc_is_uvd_state(power_state::kClassUvd, 0) && btc_is_uvd_state(power_state::kClassHd, 0) && btc_is_uvd_state(power_state::kClassSd, 0));
  CHECK(btc_is_uvd_state(power_state::kClassHd2, 0) && btc_is_uvd_state(0, btc_dpm::kClass2Mvc) && !btc_is_uvd_state(0, btc_dpm::kClass2Ulv));
  // The UVD thresholds differ from the defaults.
  CyState s = state({15000, 30000, 900, 1000, 0}, {45000, 90000, 1000, 1000, 0}, {85000, 120000, 1100, 1100, 0});
  uint32_t a[3], b[3];
  CHECK(cy_thresholds(s, 100, 400, a) && cy_thresholds(s, 100, 400, b, hs));
  CHECK(a[1] != b[1]);
  CyActivity bad;
  bad.rmp = 101;
  CHECK(!cy_thresholds(s, 100, 400, b, bad));
  // The display-clock table.
  const BtcDependencyTable d = btc_dispclk_dependency();
  CHECK(d.count == 4 && d.entries[0].clock_10khz == 0 && d.entries[0].mv == 0 && d.entries[1].clock_10khz == 36000 && d.entries[1].mv == 800);
  CHECK(d.entries[2].clock_10khz == 54000 && d.entries[3].clock_10khz == 72000 && d.entries[3].mv == 800);
  // ULV values and stutter.
  CHECK(btc::kCgUlvControl == 0x8C8 && btc::kCgUlvParameter == 0x8CC && btc_dpm::kUlvControl == 0x1450 && btc_dpm::kUlvParameter == 0x00040035);
  const uint16_t lombok[] = {0x6840, 0x6841, 0x6842, 0x6843, 0x6849, 0x6850, 0x6858, 0x6859};
  for (const uint16_t id : lombok) CHECK(btc_is_lombok(id) && btc_stutter_threshold(id) == 30000);
  CHECK(!btc_is_lombok(0x6844) && !btc_is_lombok(kTurks) && btc_stutter_threshold(kTurks) == 0);
  uint32_t cfg = 0;
  CHECK(btc::kMcPmgAutoCfg == 0x28D4);
  CHECK(btc_pmg_auto_cfg(0xFFFFFDFF, true, 30000, &cfg) && cfg == ((0xFFFFFDFFu & 0xFFFFFC0B) | 0x204));
  CHECK(btc_pmg_auto_cfg(0x0, true, 30000, &cfg) && cfg == 0x204);
  CHECK(!btc_pmg_auto_cfg(0x200, true, 30000, &cfg));   // bit 9 already set
  CHECK(!btc_pmg_auto_cfg(0x0, false, 30000, &cfg));    // not GDDR5
  CHECK(!btc_pmg_auto_cfg(0x0, true, 0, &cfg));         // no stutter on this board
}

void dependency() {
  BtcDependencyTable t;
  t.count = 3;
  t.entries[0] = {30000, 900};
  t.entries[1] = {60000, 1000};
  t.entries[2] = {90000, 1100};
  uint16_t mv = 850;
  btc_apply_dependency(&t, 30000, 1200, &mv);
  CHECK(mv == 900);
  mv = 950;
  btc_apply_dependency(&t, 30000, 1200, &mv);   // never lowers
  CHECK(mv == 950);
  mv = 0;
  btc_apply_dependency(&t, 60001, 1200, &mv);
  CHECK(mv == 1100);
  mv = 0;
  btc_apply_dependency(&t, 60001, 1050, &mv);   // capped at the maximum
  CHECK(mv == 1050);
  mv = 900;
  btc_apply_dependency(&t, 90001, 1150, &mv);   // above every entry: the maximum
  CHECK(mv == 1150);
  mv = 900;
  btc_apply_dependency(&t, 90001, 0, &mv);      // no maximum known: unchanged
  CHECK(mv == 900);
  mv = 900;
  btc_apply_dependency(nullptr, 50000, 1200, &mv);
  CHECK(mv == 900);
  t.count = 1000;   // a count past the table is clamped
  mv = 0;
  btc_apply_dependency(&t, 10, 1200, &mv);
  CHECK(mv == 900);
}

void adjust_rules() {
  {  // Rule 1: the DC clamp (only with DC limits); rule 8: DC compatibility.
    BtcAdjustInput in = ac_input();
    in.on_dc = true;
    in.dc_limits = true;
    in.dc = {50000, 80000, 1000, 1100};
    CyState s = state({30000, 40000, 900, 1000, 0}, {60000, 90000, 1050, 1100, 0}, {90000, 120000, 1150, 1100, 0});
    const BtcAdjustResult r = btc_adjust_state(in, &s);
    CHECK(s.levels[2].sclk_10khz == 50000 && s.levels[2].mclk_10khz == 80000 && s.levels[2].vddc == 1000 && s.levels[2].vddci == 1100);
    CHECK(s.levels[1].sclk_10khz == 50000 && s.levels[0].sclk_10khz == 30000);
    CHECK(r.dc_compatible && r.mclk_switching);
    // On AC the DC table only decides compatibility.
    in.on_dc = false;
    s = state({30000, 40000, 900, 1000, 0}, {60000, 90000, 1050, 1100, 0}, {90000, 120000, 1150, 1100, 0});
    const BtcAdjustResult r2 = btc_adjust_state(in, &s);
    CHECK(s.levels[2].sclk_10khz == 90000 && !r2.dc_compatible);
    // On DC without a DC table: no clamp, compatible.
    in.on_dc = true;
    in.dc_limits = false;
    s = state({30000, 40000, 900, 1000, 0}, {60000, 90000, 1050, 1100, 0}, {90000, 120000, 1150, 1100, 0});
    CHECK(btc_adjust_state(in, &s).dc_compatible && s.levels[2].sclk_10khz == 90000);
  }
  {  // Rule 2: memory-clock switching off with two CRTCs: every level gets the high memory clock and VDDCI.
    BtcAdjustInput in = ac_input();
    in.active_crtcs = 2;
    CyState s = state({30000, 40000, 900, 1000, 0}, {60000, 90000, 1050, 1050, 0}, {90000, 120000, 1150, 1100, 0});
    const BtcAdjustResult r = btc_adjust_state(in, &s);
    CHECK(!r.mclk_switching);
    for (const CyLevel& l : s.levels) CHECK(l.mclk_10khz == 120000 && l.vddci == 1100);
    // Ratio rule on the low level: 120000 / 30000 = 4, not above the limit: unchanged.
    CHECK(s.levels[0].sclk_10khz == 30000);
  }
  {  // Rule 2: the vertical blank: GDDR5 needs 450 us, other memory 100 us.
    BtcAdjustInput in = ac_input();
    in.vblank_us = 449;
    CyState s = state({30000, 40000, 900, 1000, 0}, {60000, 90000, 1050, 1050, 0}, {90000, 120000, 1150, 1100, 0});
    CHECK(!btc_adjust_state(in, &s).mclk_switching);
    in.vblank_us = 450;
    s = state({30000, 40000, 900, 1000, 0}, {60000, 90000, 1050, 1050, 0}, {90000, 120000, 1150, 1100, 0});
    CHECK(btc_adjust_state(in, &s).mclk_switching && s.levels[0].mclk_10khz == 40000);
    in.gddr5 = false;
    in.vblank_us = 100;
    s = state({30000, 40000, 900, 1000, 0}, {60000, 90000, 1050, 1050, 0}, {90000, 120000, 1150, 1100, 0});
    CHECK(btc_adjust_state(in, &s).mclk_switching);
    in.vblank_us = 99;
    s = state({30000, 40000, 900, 1000, 0}, {60000, 90000, 1050, 1050, 0}, {90000, 120000, 1150, 1100, 0});
    CHECK(!btc_adjust_state(in, &s).mclk_switching);
    in.active_crtcs = 0;
    in.vblank_us = 0xFFFFFFFF;   // no display: switching allowed
    s = state({30000, 40000, 900, 1000, 0}, {60000, 90000, 1050, 1050, 0}, {90000, 120000, 1150, 1100, 0});
    CHECK(btc_adjust_state(in, &s).mclk_switching);
  }
  {  // Rule 3: the blacklist on the low level.
    BtcAdjustInput in = ac_input();
    CyState s = state({15000, 30000, 900, 1000, 0}, {60000, 90000, 1050, 1050, 0}, {90000, 120000, 1150, 1100, 0});
    btc_adjust_state(in, &s);
    CHECK(s.levels[0].sclk_10khz == 30000);
  }
  {  // Rule 4: monotonic levels.
    BtcAdjustInput in = ac_input();
    CyState s = state({50000, 90000, 1100, 1100, 0}, {40000, 80000, 1000, 1000, 0}, {30000, 70000, 950, 1050, 0});
    btc_adjust_state(in, &s);
    CHECK(s.levels[1].sclk_10khz == 50000 && s.levels[2].sclk_10khz == 50000);
    CHECK(s.levels[1].mclk_10khz == 90000 && s.levels[2].mclk_10khz == 90000);
    CHECK(s.levels[1].vddc == 1100 && s.levels[2].vddc == 1100 && s.levels[1].vddci == 1100 && s.levels[2].vddci == 1100);
  }
  {  // Rule 5: the ratio limit 4 and the engine-minus-memory delta.
    BtcAdjustInput in = ac_input();
    CyState s = state({20000, 100000, 900, 1000, 0}, {60000, 100000, 1050, 1050, 0}, {90000, 120000, 1150, 1100, 0});
    btc_adjust_state(in, &s);
    CHECK(s.levels[0].sclk_10khz == 25000);   // ceil(100000 / 20000) = 5 > 4: the grid value >= 25000
    in.delta_limit = 15000;   // Turks
    s = state({30000, 40000, 900, 1000, 0}, {60000, 40000, 1050, 1050, 0}, {90000, 120000, 1150, 1100, 0});
    btc_adjust_state(in, &s);
    CHECK(s.levels[1].mclk_10khz == 45000 && s.levels[0].mclk_10khz == 40000);   // 60000 - 40000 > 15000: 60000 - 15000
    in.delta_limit = 10000;   // Barts and Caicos
    s = state({30000, 40000, 900, 1000, 0}, {60000, 40000, 1050, 1050, 0}, {90000, 120000, 1150, 1100, 0});
    btc_adjust_state(in, &s);
    CHECK(s.levels[1].mclk_10khz == 50000);
    in.ac.mclk_10khz = 45000;   // capped at the maximum memory clock
    s = state({30000, 40000, 900, 1000, 0}, {60000, 40000, 1050, 1050, 0}, {90000, 40000, 1150, 1100, 0});
    btc_adjust_state(in, &s);
    CHECK(s.levels[1].mclk_10khz == 45000 && s.levels[2].mclk_10khz == 45000);
  }
  {  // Rule 6: the dependency tables, the display clock.
    BtcAdjustInput in = ac_input();
    BtcDependencyTable sclk, mclk, ci, disp = btc_dispclk_dependency();
    sclk.count = 2, sclk.entries[0] = {50000, 950}, sclk.entries[1] = {100000, 1100};
    mclk.count = 1, mclk.entries[0] = {120000, 1000};
    ci.count = 2, ci.entries[0] = {50000, 950}, ci.entries[1] = {120000, 1100};
    in.vddc_on_sclk = &sclk, in.vddc_on_mclk = &mclk, in.vddci_on_mclk = &ci, in.vddc_on_dispclk = &disp;
    in.dispclk_10khz = 60000;   // above 54000: 72000/800
    CyState s = state({30000, 40000, 700, 900, 0}, {60000, 90000, 800, 900, 0}, {90000, 120000, 900, 900, 0});
    btc_adjust_state(in, &s);
    CHECK(s.levels[0].vddc == 1000 && s.levels[0].vddci == 950);   // the memory-clock table: 1000
    CHECK(s.levels[1].vddc == 1100 && s.levels[1].vddci == 1100);
    CHECK(s.levels[2].vddc == 1100 && s.levels[2].vddci == 1100);
    // The display clock alone.
    BtcAdjustInput only = ac_input();
    only.vddc_on_dispclk = &disp;
    only.dispclk_10khz = 36000;
    s = state({30000, 40000, 700, 900, 0}, {60000, 90000, 800, 900, 0}, {90000, 120000, 900, 900, 0});
    btc_adjust_state(only, &s);
    CHECK(s.levels[0].vddc == 800 && s.levels[1].vddc == 800 && s.levels[2].vddc == 900);
    only.dispclk_10khz = 80000;   // above the table: the maximum VDDC
    s = state({30000, 40000, 700, 900, 0}, {60000, 90000, 800, 900, 0}, {90000, 120000, 900, 900, 0});
    btc_adjust_state(only, &s);
    CHECK(s.levels[0].vddc == 1200);
  }
  {  // Rule 7: VDDC and VDDCI within 200 mV (the lower raised to the table step at or above the higher - 200).
    BtcAdjustInput in = ac_input();
    CyVoltageTable vddci;
    vddci.count = 3;
    vddci.entries[0].mv = 850, vddci.entries[1].mv = 950, vddci.entries[2].mv = 1050;
    in.vddci_table = &vddci;
    CyState s = state({30000, 40000, 1150, 850, 0}, {60000, 90000, 1150, 950, 0}, {90000, 120000, 1150, 1050, 0});
    btc_adjust_state(in, &s);
    CHECK(s.levels[0].vddci == 950 && s.levels[1].vddci == 950 && s.levels[2].vddci == 1050);
    // VDDCI above VDDC: VDDC raised, no table: the target itself.
    s = state({30000, 40000, 800, 1100, 0}, {60000, 90000, 900, 1100, 0}, {90000, 120000, 1000, 1100, 0});
    btc_adjust_state(in, &s);
    CHECK(s.levels[0].vddc == 900 && s.levels[1].vddc == 900 && s.levels[2].vddc == 1000);
    // One rail not controlled (VDDCI 0): nothing.
    s = state({30000, 40000, 1150, 0, 0}, {60000, 90000, 1150, 0, 0}, {90000, 120000, 1150, 0, 0});
    btc_adjust_state(in, &s);
    CHECK(s.levels[0].vddci == 0);
  }
  {  // Rule 8: PCIe gen 2 cleared below 900 mV.
    BtcAdjustInput in = ac_input();
    const uint32_t g2 = power_state::kFlagPcieGen2;
    CyState s = state({30000, 40000, 850, 1000, g2}, {60000, 90000, 900, 1000, g2}, {90000, 120000, 1150, 1100, g2});
    btc_adjust_state(in, &s);
    CHECK(!(s.levels[0].flags & g2) && (s.levels[1].flags & g2) && (s.levels[2].flags & g2));
  }
}

// A VBIOS table: RAS (varies), MISC1 (varies in the high half and low half), RESERVE_M (varies), CAS (constant).
amd_atom::AtomMcRegisterTable vbios_table() {
  amd_atom::AtomMcRegisterTable t;
  t.register_count = 4;
  t.registers[0].index = static_cast<uint16_t>(btc::kMcSeqRasTiming >> 2);
  t.registers[1].index = static_cast<uint16_t>(btc::kMcSeqMisc1 >> 2);
  t.registers[2].index = static_cast<uint16_t>(btc::kMcSeqReserveM >> 2);
  t.registers[3].index = static_cast<uint16_t>(btc::kMcSeqCasTiming >> 2);
  t.range_count = 3;
  const uint32_t mclk[3] = {40000, 80000, 125000};
  for (uint32_t e = 0; e < 3; ++e) {
    t.ranges[e].max_mclk_10khz = mclk[e];
    t.ranges[e].values[0] = 0x1000 + e;
    t.ranges[e].values[1] = ((0x10u + e) << 16) | (0x20u + e);
    t.ranges[e].values[2] = 0x5550000u | (0x30 + e);
    t.ranges[e].values[3] = 0x7777;
  }
  return t;
}

void mc_table() {
  CHECK(btc_lp_shadow(static_cast<uint16_t>(btc::kMcSeqRasTiming >> 2)) == (btc::kMcSeqRasTimingLp >> 2));
  CHECK(btc_lp_shadow(static_cast<uint16_t>(btc::kMcPmgCmdMrs >> 2)) == (btc::kMcSeqPmgCmdMrsLp >> 2));
  CHECK(btc_lp_shadow(static_cast<uint16_t>(btc::kMcPmgCmdMrs1 >> 2)) == (btc::kMcSeqPmgCmdMrs1Lp >> 2));
  CHECK(btc_lp_shadow(static_cast<uint16_t>(btc::kMcSeqMisc1 >> 2)) == (btc::kMcSeqMisc1 >> 2));   // no shadow: itself
  const amd_atom::AtomMcRegisterTable t = vbios_table();
  BtcMcInputs in;
  in.pmg_cmd_emrs = 0xAAAA1234, in.pmg_cmd_mrs = 0xBBBB5678, in.pmg_cmd_mrs1 = 0xCCCC9ABC, in.gddr5 = true;
  CyMcRegisterTable out;
  CHECK(btc_mc_table(t, in, &out) == BtcMcStatus::Ok);
  // Kept in order: RAS, MISC1, RESERVE_M (CAS is constant), then EMRS, MRS (after MISC1), MRS1 (after RESERVE_M).
  CHECK(out.last == 6 && out.entry_count == 3 && out.valid == 0x3F);
  CHECK(out.addresses[0].s1 == (btc::kMcSeqRasTiming >> 2) && out.addresses[0].s0 == (btc::kMcSeqRasTimingLp >> 2));
  CHECK(out.addresses[1].s1 == (btc::kMcSeqMisc1 >> 2) && out.addresses[1].s0 == (btc::kMcSeqMisc1 >> 2));
  CHECK(out.addresses[2].s1 == (btc::kMcSeqReserveM >> 2));
  CHECK(out.addresses[3].s1 == (btc::kMcPmgCmdEmrs >> 2) && out.addresses[3].s0 == (btc::kMcSeqPmgCmdEmrsLp >> 2));
  CHECK(out.addresses[4].s1 == (btc::kMcPmgCmdMrs >> 2) && out.addresses[4].s0 == (btc::kMcSeqPmgCmdMrsLp >> 2));
  CHECK(out.addresses[5].s1 == (btc::kMcPmgCmdMrs1 >> 2) && out.addresses[5].s0 == (btc::kMcSeqPmgCmdMrs1Lp >> 2));
  for (uint32_t e = 0; e < 3; ++e) {
    CHECK(out.entries[e].mclk_max == t.ranges[e].max_mclk_10khz);
    CHECK(out.entries[e].data[0] == 0x1000 + e);
    CHECK(out.entries[e].data[3] == (0xAAAA0000u | (0x10 + e)));             // EMRS: MISC1's high half
    CHECK(out.entries[e].data[4] == (0xBBBB0000u | (0x20 + e)));             // MRS: MISC1's low half (GDDR5)
    CHECK(out.entries[e].data[5] == (0xCCCC0000u | (0x30 + e)));             // MRS1: RESERVE_M's low half
  }
  // Not GDDR5: MRS carries 0x100.
  in.gddr5 = false;
  CHECK(btc_mc_table(t, in, &out) == BtcMcStatus::Ok && out.entries[1].data[4] == (0xBBBB0000u | 0x100 | 0x21));
  // No ranges.
  amd_atom::AtomMcRegisterTable none = t;
  none.range_count = 0;
  CHECK(btc_mc_table(none, in, &out) == BtcMcStatus::NoRanges && out.entry_count == 0);
  // Too many ranges: 21 (the VBIOS reader's limit is 20, so this is the guard on a hand-made table).
  amd_atom::AtomMcRegisterTable many = t;
  many.range_count = cy_dpm::kMaxMcEntries + 1;
  CHECK(btc_mc_table(many, in, &out) == BtcMcStatus::TooManyRanges);
  // 20 ranges fit and are all indexable.
  many.range_count = cy_dpm::kMaxMcEntries;
  for (uint32_t e = 0; e < many.range_count; ++e) {
    many.ranges[e].max_mclk_10khz = 10000 * (e + 1);
    many.ranges[e].values[0] = e;
  }
  CHECK(btc_mc_table(many, in, &out) == BtcMcStatus::Ok && out.entry_count == 20 && cy_mc_entry_for(out, 200000) == 19);
  std::vector<uint8_t> set(64);
  CHECK(cy_serialize_mc_set(out, 19, ByteView(set.data(), set.size())) && set[3] == 19);
  CHECK(!cy_serialize_mc_set(out, 20, ByteView(set.data(), set.size())));
  // Seventeen changing registers: refused, the output cleared.
  amd_atom::AtomMcRegisterTable wide;
  wide.register_count = 17;
  wide.range_count = 2;
  for (uint32_t r = 0; r < 17; ++r) {
    wide.registers[r].index = static_cast<uint16_t>(0x2800 / 4 + r);
    wide.ranges[0].values[r] = r;
    wide.ranges[1].values[r] = r + 100;
  }
  CHECK(btc_mc_table(wide, in, &out) == BtcMcStatus::TooManyRegisters && out.last == 0 && out.entry_count == 0);
  wide.register_count = 16;
  CHECK(btc_mc_table(wide, in, &out) == BtcMcStatus::Ok && out.last == 16);
  // A register count past the structure is clamped to 32 (the derived entries still fit the item list).
  amd_atom::AtomMcRegisterTable huge = t;
  huge.register_count = 200;
  CHECK(btc_mc_table(huge, in, &out) == BtcMcStatus::Ok);
  // Bit flips of the VBIOS values: never a crash, always a status.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    amd_atom::AtomMcRegisterTable f = t;
    f.ranges[bit % 3].values[bit % 4] ^= 1u << bit;
    f.registers[bit % 4].index ^= static_cast<uint16_t>(1u << (bit % 16));
    const BtcMcStatus st = btc_mc_table(f, in, &out);
    CHECK(btc_mc_status_name(st) != nullptr);
  }
}

void clock_gating() {
  // Every BTC chip and Cayman has all nine sequences; a Cypress has none.
  for (const uint16_t id : {kBarts, kTurks, kCaicos, kCayman}) {
    const BtcCgSequences s = btc_cg_sequences(chip(id));
    CHECK(!s.cgcg_default.empty() && !s.cgcg_enable.empty() && !s.cgcg_disable.empty());
    CHECK(!s.mgcg_default.empty() && !s.mgcg_enable.empty() && !s.mgcg_disable.empty());
    CHECK(!s.sysls_default.empty() && !s.sysls_enable.empty() && !s.sysls_disable.empty());
  }
  const BtcCgSequences none = btc_cg_sequences(chip(kCypress));
  CHECK(none.cgcg_enable.empty() && none.mgcg_default.empty() && none.sysls_disable.empty());
  CHECK(btc_cg_sequences(chip(kBarts)).mgcg_enable.size() == 10 && btc_cg_sequences(chip(kTurks)).cgcg_enable.size() == 49);
  // Read-modify-write: a partial mask keeps the other bits, a full mask writes without reading.
  drivertest::RegisterModel m("mmio", 0x10000);
  m.poke(0x644, 0xFFFFFFFF);
  m.poke(0x8F8, 0x12345678);
  const pt::CgEntry seq[] = {{0x644, 0x000F7892, 0x001F4080}, {0x8F8, 0x10, 0xFFFFFFFF}};
  btc_apply_sequence(m, ArrayView<const pt::CgEntry>(seq, 2));
  CHECK(m.peek(0x644) == ((0xFFFFFFFFu & ~0x001F4080u) | (0x000F7892u & 0x001F4080u)) && m.peek(0x8F8) == 0x10);
  const auto writes = m.writes();
  CHECK(writes.size() == 2 && writes[0].offset == 0x644 && writes[1].offset == 0x8F8);
  // The whole Turks enable sequence against the model: the last write of each register is its entry's result.
  drivertest::RegisterModel t("mmio", 0x10000);
  const BtcCgSequences turks = btc_cg_sequences(chip(kTurks));
  btc_apply_sequence(t, turks.cgcg_enable);
  CHECK(t.writes().size() == turks.cgcg_enable.size());
  const pt::CgEntry& last = turks.cgcg_enable[turks.cgcg_enable.size() - 1];
  CHECK((t.peek(last.offset) & last.mask) == (last.value & last.mask));
}

void threads() {
  std::vector<std::thread> pool;
  std::atomic<int> bad{0};
  for (int k = 0; k < 4; ++k) {
    pool.emplace_back([&bad, k] {
      for (int i = 0; i < 500; ++i) {
        BtcAdjustInput in = ac_input();
        in.active_crtcs = static_cast<uint32_t>((i + k) % 3);
        // VDDCI stays within 200 mV of the low VDDC whatever rule 2 copies, so rule 7 leaves the low level below 900 mV.
        CyState s = state({15000, 30000, 850, 1000, 1}, {60000, 90000, 1050, 1000, 1}, {90000, 120000, 1150, 1000, 1});
        btc_adjust_state(in, &s);
        const bool order = s.levels[0].sclk_10khz > s.levels[1].sclk_10khz || s.levels[1].sclk_10khz > s.levels[2].sclk_10khz;
        const bool gen2 = (s.levels[0].flags & power_state::kFlagPcieGen2) != 0;
        CyMcRegisterTable out;
        const bool mc = btc_mc_table(vbios_table(), BtcMcInputs(), &out) != BtcMcStatus::Ok;
        if (order || gen2 || mc) printf("thread %d i %d: %d %d %d (%u %u %u)\n", k, i, order, gen2, mc, s.levels[0].sclk_10khz, s.levels[1].sclk_10khz, s.levels[2].sclk_10khz);
        bad += order + gen2 + mc;
      }
    });
  }
  for (std::thread& t : pool) t.join();
  CHECK(bad.load() == 0);
}

}  // namespace

int main() {
  constants_and_grid();
  dependency();
  adjust_rules();
  mc_table();
  clock_gating();
  threads();
  if (g_failed) {
    printf("AmdEvergreenBtcDpmTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenBtcDpmTest: all passed\n");
  return 0;
}
