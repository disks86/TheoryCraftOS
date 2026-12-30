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

// AmdEvergreenCaymanPm (docs/Hardware/AMD/EvergreenNorthernIslands.md 7.1 step 8, 15.7.1, 15.7.2, 15.8) on a register model of a Cayman
// XT board with a made-up BIOS (tests/FakeAmdEvergreenCypressBoard.hpp, `cayman`): the N-level adjust rules with the Cayman constants
// (ratio 3, delta 12500, the Cayman display-clock table, the 450 us vertical blank, the 200 mV delta, the 900 mV PCIe gen 2 rule) written
// again from the document; what init gathers (PowerPlay header 5: TDP, near TDP, SQ ramping threshold, leakage current, overdrive limit;
// the CAC leakage table; the VBIOS MC table; the dependency and limit tables; the boot state); the engine enabled with the six firmware
// tables; the state choice and the change in its order; the clocks from CURRENT_STATE_INDEX; disable and resume; the failures (chip,
// image, FirmwareInfo, references, voltage objects, the leakage table, the boot state, the enable, every allocation, a refused switch);
// truncation and bit flips of the BIOS; several threads.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdEvergreenCypressBoard.hpp"
#include "FakeAmdEvergreenFirmware.hpp"
#include "FakeAmdEvergreenGpu.hpp"
#include "FakeAmdRadeonAtom.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCaymanPm.hpp"

using namespace hardware::amd_evergreen;
using drivertest::FakeAmdEvergreenFirmwareFiles;
using drivertest::FakeAmdEvergreenGpu;
namespace cyb = drivertest::evergreen_cypress;
namespace cmd = hardware::amd_radeon::atom::cmd;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kCayman = 0x6718, kCaymanPro = 0x6719, kBarts = 0x6738, kTurks = 0x6758;
constexpr uint8_t kMsgEnableUlv = 0x62;
// The state indices of cyb::btc_states as read_power_states keeps them.
constexpr uint32_t kBoot = 0, kBalancedSingle = 1, kBalanced = 2, kBattery = 3, kPerformance = 4, kUvd = 5;

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

cyb::BiosOptions cayman_options() {
  cyb::BiosOptions o;
  o.cayman = true;
  return o;
}

class Env final : public IAmdEvergreenCypressPmEnvironment {
 public:
  bool wait_rings_idle() override {
    std::lock_guard<std::mutex> g(mutex);
    ++idle_waits;
    return idle;
  }
  uint32_t active_crtc_mask() override {
    std::lock_guard<std::mutex> g(mutex);
    return crtcs;
  }
  void dpm_bandwidth_update(const WatermarkClocks& high, const WatermarkClocks& low) override {
    std::lock_guard<std::mutex> g(mutex);
    updates.push_back({high, low});
  }
  uint32_t vblank_time_us() override {
    std::lock_guard<std::mutex> g(mutex);
    return vblank_us;
  }
  void set_crtcs(uint32_t mask) {
    std::lock_guard<std::mutex> g(mutex);
    crtcs = mask;
  }
  void set_vblank(uint32_t us) {
    std::lock_guard<std::mutex> g(mutex);
    vblank_us = us;
  }
  std::mutex mutex;
  bool idle = true;
  uint32_t crtcs = 1;
  uint32_t vblank_us = 0xFFFFFFFFu;
  uint32_t idle_waits = 0;
  std::vector<std::pair<WatermarkClocks, WatermarkClocks>> updates;
};

struct Board {
  explicit Board(uint16_t device = kCayman, const cyb::BiosOptions& options = cayman_options())
      : c(chip(device)), gpu(c), model(gpu.mmio, c.smc_sram_bytes()), files(c), firmware(arena), bios(cyb::cypress_bios(options)) {
    cyb::ni_smc_table_locations(files, c);
    auto source = files.source();
    CHECK(firmware.load(source, c) == FirmwareError::None);
    cyb::answer_cypress_atom(atom, gpu.mmio);
    read_states();
  }
  void read_states() {
    hardware::amd_atom::AmdAtomImage image;
    table = PowerStateTable();
    if (image.open(ConstByteView(bios.data(), bios.size())) != hardware::amd_atom::AtomError::None) return;
    PowerDefaults defaults;
    defaults.sclk_10khz = cyb::kDefaultSclk;
    defaults.mclk_10khz = cyb::kDefaultMclk;
    (void)read_power_states(image, c, defaults, &table);
  }
  NiPmStatus init(AmdEvergreenCaymanPm& pm) { return pm.init(ConstByteView(bios.data(), bios.size()), table, firmware); }

  AmdEvergreenChip c;
  FakeAmdEvergreenGpu gpu;
  cyb::CypressDpmModel model;
  FakeAmdEvergreenFirmwareFiles files;
  drivertest::DmaArena arena{32ull << 20};
  AmdEvergreenFirmware firmware;
  drivertest::FakeAmdRadeonAtom atom;
  Env env;
  std::vector<uint8_t> bios;
  PowerStateTable table;
};

// ---------------------------------------------------------------------------------------------------------------------------------
// The adjust rules on N levels with the Cayman constants.

void adjust_rules() {
  CHECK(btc_ratio_limit(chip(kCayman)) == 3 && btc_delta_limit(chip(kCayman)) == 12500);
  CHECK(btc_ratio_limit(chip(kBarts)) == 4 && btc_delta_limit(chip(kTurks)) == 15000 && btc_delta_limit(chip(kBarts)) == 10000);
  const BtcDependencyTable d = ni_dispclk_dependency();
  CHECK(d.count == 4 && d.entries[0].clock_10khz == 0 && d.entries[0].mv == 0 && d.entries[1].clock_10khz == 36000 && d.entries[1].mv == 720);
  CHECK(d.entries[2].clock_10khz == 54000 && d.entries[2].mv == 810 && d.entries[3].clock_10khz == 72000 && d.entries[3].mv == 900);

  BtcAdjustInput in;
  in.delta_limit = btc_dpm::kDeltaCayman;
  in.ratio_limit = btc_dpm::kRatioLimitCayman;
  in.ac = {100000, 125000, 1150, 1100};
  in.gddr5 = true;
  in.active_crtcs = 1;
  {
    // Five levels out of order: rule 4 makes each level at least the one before; rule 5 with ratio 3 and delta 12500; rule 8.
    NiState s;
    s.count = 5;
    s.levels[0] = {20000, 40000, 950, 1000, power_state::kFlagPcieGen2};   // ratio 2: kept
    s.levels[1] = {15000, 60000, 900, 1000, 0};       // below level 0: 20000; ratio ceil(60000/20000) = 3: kept
    s.levels[2] = {25000, 90000, 1000, 1000, 0};      // ratio 4 > 3: sclk = grid >= 30000 = 30000
    s.levels[3] = {85000, 60000, 1000, 1000, 0};      // mclk below level 2 (90000): 90000; no delta
    s.levels[4] = {100000, 70000, 1100, 1000, power_state::kFlagPcieGen2};   // mclk 90000; 100000 - 90000 < 12500
    const BtcAdjustResult r = ni_adjust_state(in, &s);
    CHECK(r.mclk_switching && r.dc_compatible && s.count == 5);
    CHECK(s.levels[0].sclk_10khz == 20000 && s.levels[1].sclk_10khz == 20000 && s.levels[2].sclk_10khz == 30000);
    CHECK(s.levels[3].sclk_10khz == 85000 && s.levels[4].sclk_10khz == 100000);
    CHECK(s.levels[1].mclk_10khz == 60000 && s.levels[2].mclk_10khz == 90000 && s.levels[3].mclk_10khz == 90000 && s.levels[4].mclk_10khz == 90000);
    CHECK(s.levels[1].vddc == 950 && s.levels[2].vddc == 1000 && s.levels[4].vddc == 1100);
    // Rule 8: level 0 (950 mV) keeps PCIe gen 2; the top level too.
    CHECK((s.levels[0].flags & power_state::kFlagPcieGen2) != 0 && (s.levels[4].flags & power_state::kFlagPcieGen2) != 0);
    // The same state with BTC's ratio 4: level 2 keeps 25000 (ceil(90000 / 25000) = 4).
    NiState b;
    b.count = 3;
    b.levels[0] = {25000, 90000, 1000, 1000, 0};
    b.levels[1] = {25000, 90000, 1000, 1000, 0};
    b.levels[2] = {25000, 90000, 1000, 1000, 0};
    BtcAdjustInput btc = in;
    btc.ratio_limit = btc_dpm::kRatioLimit;
    (void)ni_adjust_state(btc, &b);
    CHECK(b.levels[2].sclk_10khz == 25000);
  }
  {
    // The delta 12500: sclk 90000 over mclk 60000 by 30000: mclk 77500; with BTC's 10000, 80000.
    NiState s;
    s.count = 1;
    s.levels[0] = {90000, 60000, 1100, 1000, 0};
    (void)ni_adjust_state(in, &s);
    CHECK(s.levels[0].mclk_10khz == 77500);
    BtcAdjustInput btc = in;
    btc.delta_limit = btc_dpm::kDeltaBartsCaicos;
    s.levels[0] = {90000, 60000, 1100, 1000, 0};
    (void)ni_adjust_state(btc, &s);
    CHECK(s.levels[0].mclk_10khz == 80000);
  }
  {
    // GDDR5 with a 449 us vertical blank: memory-clock switching off, every level at the high level's memory clock and VDDCI; 450 us
    // allows it. Non-GDDR5 memory needs only 100 us.
    NiState base;
    base.count = 4;
    base.levels[0] = {30000, 30000, 950, 1000, 0};
    base.levels[1] = {40000, 60000, 1000, 1000, 0};
    base.levels[2] = {50000, 90000, 1000, 1050, 0};
    base.levels[3] = {60000, 120000, 1050, 1100, 0};
    NiState s = base;
    in.vblank_us = 449;
    BtcAdjustResult r = ni_adjust_state(in, &s);
    CHECK(!r.mclk_switching);
    for (uint32_t i = 0; i < 4; ++i) CHECK(s.levels[i].mclk_10khz == 120000 && s.levels[i].vddci == 1100);
    CHECK(s.levels[0].sclk_10khz == 40000);   // ratio: ceil(120000 / 3) = 40000 on the grid
    s = base;
    in.vblank_us = 450;
    r = ni_adjust_state(in, &s);
    CHECK(r.mclk_switching && s.levels[0].mclk_10khz == 30000);
    s = base;
    in.vblank_us = 100;
    in.gddr5 = false;
    r = ni_adjust_state(in, &s);
    CHECK(r.mclk_switching);
    in.gddr5 = true;
    in.vblank_us = 0xFFFFFFFF;
    // Two CRTCs: off as well.
    s = base;
    in.active_crtcs = 2;
    CHECK(!ni_adjust_state(in, &s).mclk_switching);
    in.active_crtcs = 1;
  }
  {
    // The Cayman display-clock dependency at 54000 raises VDDC to 810, at 60000 to 900; the 200 mV delta raises VDDCI; levels below 900
    // lose PCIe gen 2.
    const BtcDependencyTable disp = ni_dispclk_dependency();
    in.vddc_on_dispclk = &disp;
    NiState s;
    s.count = 2;
    s.levels[0] = {20000, 30000, 750, 1000, power_state::kFlagPcieGen2};
    s.levels[1] = {30000, 30000, 1300, 1000, power_state::kFlagPcieGen2};
    in.ac.vddc = 1350;
    in.dispclk_10khz = 54000;
    (void)ni_adjust_state(in, &s);
    CHECK(s.levels[0].vddc == 810 && (s.levels[0].flags & power_state::kFlagPcieGen2) == 0);
    CHECK(s.levels[1].vddci == 1100);   // 1300 - 200 = 1100, capped at the AC maximum 1100
    in.dispclk_10khz = 60000;
    s.levels[0] = {20000, 30000, 750, 1000, power_state::kFlagPcieGen2};
    (void)ni_adjust_state(in, &s);
    CHECK(s.levels[0].vddc == 900 && (s.levels[0].flags & power_state::kFlagPcieGen2) != 0);
    in.vddc_on_dispclk = nullptr;
    in.ac.vddc = 1150;
  }
  {
    // On DC every level is clamped to the DC limits; a level above the DC VDDC is not DC compatible.
    NiState s;
    s.count = 3;
    s.levels[0] = {30000, 60000, 1000, 1000, 0};
    s.levels[1] = {60000, 90000, 1100, 1000, 0};
    s.levels[2] = {90000, 120000, 1150, 1100, 0};
    in.dc_limits = true;
    in.dc = {50000, 80000, 1050, 1000};
    in.on_dc = true;
    BtcAdjustResult r = ni_adjust_state(in, &s);
    CHECK(r.dc_compatible && !s.disallow_on_dc);
    for (uint32_t i = 0; i < 3; ++i) CHECK(s.levels[i].sclk_10khz <= 50000 && s.levels[i].mclk_10khz <= 80000 && s.levels[i].vddc <= 1050);
    in.on_dc = false;
    s.levels[2] = {90000, 120000, 1150, 1100, 0};
    r = ni_adjust_state(in, &s);
    CHECK(!r.dc_compatible && s.disallow_on_dc);
    in.dc_limits = false;
  }
  {
    // No levels: nothing changes.
    NiState s;
    CHECK(ni_adjust_state(in, &s).mclk_switching && s.count == 0);
  }
}

void state_conversion() {
  PowerState p;
  p.mode_count = 5;
  for (uint32_t i = 0; i < 5; ++i) p.modes[i] = {10000 * (i + 1), 20000 * (i + 1), static_cast<uint16_t>(900 + 50 * i), 1000, i};
  p.modes[4].vddc = 0xFF01;
  p.caps = power_state::kCapsDisallowOnDc;
  p.classification = power_state::kClassUvd;
  p.vclk_10khz = 53300, p.dclk_10khz = 40000;
  NiState s;
  CHECK(ni_state_from_power_state(p, 1150, &s) && s.count == 5 && s.levels[4].vddc == 1150 && s.levels[3].sclk_10khz == 40000);
  CHECK(s.levels[2].flags == 2 && s.disallow_on_dc && s.uvd && s.vclk_10khz == 53300 && s.dclk_10khz == 40000);
  CHECK(!ni_state_from_power_state(p, 0, &s) && s.count == 0);   // 0xFF01 without a maximum
  CHECK(!ni_state_converts(p, 0) && ni_state_converts(p, 1150));
  p.modes[1].vddci = 0xFF02;   // another flag
  CHECK(!ni_state_from_power_state(p, 1150, &s));
  p.mode_count = 0;
  CHECK(!ni_state_from_power_state(p, 1150, &s));
  for (uint32_t st = 0; st <= static_cast<uint32_t>(NiPmStatus::Unchanged); ++st) CHECK(ni_pm_status_name(static_cast<NiPmStatus>(st)) != nullptr);
}

// ---------------------------------------------------------------------------------------------------------------------------------

void bring_up_and_states() {
  Board b;
  AmdEvergreenCaymanPm pm(b.arena, b.gpu.hw, b.atom, b.env);
  CHECK(!pm.enabled() && pm.table() == nullptr && pm.engine() == nullptr);
  CHECK(pm.apply() == NiPmStatus::NotEnabled && pm.late_enable() == NiPmStatus::NotEnabled && !pm.set_tdp_adjustment(0));
  const NiPmStatus status = b.init(pm);
  CHECK(status == NiPmStatus::Ok && pm.enabled() && pm.dpm_status() == NiDpmStatus::Ok);
  if (status != NiPmStatus::Ok) {
    printf("init: %s, engine: %s\n", ni_pm_status_name(status), ni_dpm_status_name(pm.dpm_status()));
    return;
  }
  // PowerPlay header 5 and the CAC leakage table.
  const NiBoard board = pm.board();
  CHECK(board.tdp_limit == 100 && board.near_tdp_limit == 90 && board.sq_ramping_threshold == 40000 && board.cac_leakage == 2000);
  CHECK(board.tdp_od_limit == 20 && board.tdp_adjustment == 0 && board.stutter_threshold_10khz == 0);
  CHECK(board.leakage.count == 4 && board.leakage.entries[0].vddc == 905 && board.leakage.entries[0].leakage == 10);
  CHECK(board.leakage.entries[3].vddc == 1155 && board.leakage.entries[3].leakage == 40);
  CHECK(board.vbios_mc != nullptr && board.vbios_mc->range_count == 3 && pm.engine()->dynamic_ac_timing());
  // With the leakage table the CAC table is built: CAC and power containment as the XT weight set says.
  CHECK(pm.engine()->cac() == hardware::amd_evergreen::power_tables::kCaymanCacWeightsXt.enable_power_containment_by_default);
  CHECK(board.base.spll_reference_10khz == cyb::kReference && board.base.vddc_control && board.base.vddc.count == 4);
  CHECK(pm.max_vddc() == cyb::kMaxVddc);
  // The adjust-rule tables: the PowerPlay dependency tables, the DC limits, the AC maxima and the Cayman display-clock table.
  const BtcPmTables t = pm.adjust_tables();
  CHECK(t.vddc_on_sclk.count == 3 && t.vddci_on_mclk.count == 2 && t.vddc_on_mclk.count == 1);
  CHECK(t.vddc_on_dispclk.count == 4 && t.vddc_on_dispclk.entries[1].mv == 720 && t.vddc_on_dispclk.entries[3].mv == 900);
  CHECK(t.dc_limits && t.dc.sclk_10khz == 50000 && t.ac.sclk_10khz == 90000 && t.ac.mclk_10khz == 125000 && t.ac.vddc == cyb::kMaxVddc);
  // The boot state: one level per mode of the default state (three in this table; a Cayman posts without MC firmware, so the boot
  // state keeps its own clocks, not FirmwareInfo's) with FirmwareInfo's boot VDDC.
  NiState boot = pm.current_levels();
  CHECK(boot.count == 3 && pm.current_state() == kBoot);
  for (uint32_t i = 0; i < boot.count; ++i) {
    CHECK(boot.levels[i].sclk_10khz == 15700 && boot.levels[i].mclk_10khz == 30000 && boot.levels[i].vddc == cyb::kBootVddc);
  }
  CHECK(b.model.count(cyb::kMsgNoDisplay) == 1 && b.model.count(cyb::kMsgSwitch) == 0);
  // The arbiter table index byte is F1 (15.7.2).
  CHECK((b.model.sram.word(cyb::kNiArbTable) >> 24) == cy_dpm::kArbF1);

  CHECK(pm.late_enable() == NiPmStatus::Ok);
  b.env.set_vblank(1000);
  b.model.clear_messages();
  CHECK(pm.apply() == NiPmStatus::Ok && pm.current_state() == kBalancedSingle && pm.last_adjust().mclk_switching);
  {
    std::lock_guard<std::mutex> g(b.env.mutex);
    CHECK(b.env.idle_waits == 1 && b.env.updates.size() == 1);
    // The watermarks of the new state: its top and bottom levels.
    CHECK(b.env.updates[0].first.sclk_khz == 450000 && b.env.updates[0].first.mclk_khz == 900000);
    CHECK(b.env.updates[0].second.sclk_khz == 157000 && b.env.updates[0].second.mclk_khz == 300000);
  }
  std::vector<uint8_t> m = b.model.messages();
  size_t has_display = m.size(), halt = m.size(), resume = m.size(), sw = m.size();
  for (size_t i = 0; i < m.size(); ++i) {
    if (m[i] == cyb::kMsgHasDisplay && has_display == m.size()) has_display = i;
    if (m[i] == cyb::kMsgHalt && halt == m.size()) halt = i;
    if (m[i] == cyb::kMsgResume) resume = i;
    if (m[i] == cyb::kMsgSwitch) sw = i;
  }
  CHECK(has_display < halt && halt < resume && resume < sw && sw < m.size());
  CHECK(b.model.count(kMsgEnableUlv) == 0);   // Cayman never runs ULV
  // The adjust rules ran: level 0 (15700/30000 at 950) gets 1000 mV from the memory-clock table, level 2 VDDCI 1100 from its table.
  NiState now = pm.current_levels();
  CHECK(now.count == 3 && now.levels[0].vddc == 1000 && now.levels[1].vddc == 1000 && now.levels[2].vddc == 1050 && now.levels[2].vddci == 1100);
  CHECK(pm.engine()->current().count == 3 && pm.engine()->current().levels[2].sclk_10khz == 45000);
  // CURRENT_STATE_INDEX names the level; an index past the state reads as its top level.
  uint32_t sclk = 0, mclk = 0;
  b.model.set_level(1);
  pm.current_clocks(&sclk, &mclk);
  CHECK(sclk == 30000 && mclk == 60000);
  b.model.set_level(9);
  pm.current_clocks(&sclk, &mclk);
  CHECK(sclk == 45000 && mclk == 90000);
  WatermarkClocks high, low;
  pm.watermark_clocks(&high, &low);
  CHECK(high.sclk_khz == 450000 && low.sclk_khz == 157000);

  // Unchanged: nothing sent.
  b.model.clear_messages();
  CHECK(pm.apply() == NiPmStatus::Unchanged && b.model.messages().empty());
  // A vertical blank of 300 us (GDDR5): memory-clock switching off, every level at 90000; level 0's engine clock rises to 30000 (ratio 3).
  b.env.set_vblank(300);
  CHECK(pm.apply() == NiPmStatus::Ok && !pm.last_adjust().mclk_switching && pm.current_state() == kBalancedSingle);
  now = pm.current_levels();
  for (uint32_t i = 0; i < now.count; ++i) CHECK(now.levels[i].mclk_10khz == 90000);
  CHECK(now.levels[0].sclk_10khz == 30000);
  b.env.set_vblank(1000);
  // Two CRTCs: the other balanced state, HasDisplay.
  b.env.set_crtcs(0x3);
  CHECK(pm.apply() == NiPmStatus::Ok && pm.current_state() == kBalanced && !pm.last_adjust().mclk_switching);
  b.env.set_crtcs(0x1);
  // The user's class, the power source (performance is disallowed on DC: balanced, clamped), UVD.
  CHECK(pm.set_user_state(CyUserState::Performance) == NiPmStatus::Ok && pm.current_state() == kPerformance);
  CHECK(pm.current_levels().levels[2].vddc == cyb::kMaxVddc && pm.current_levels().levels[2].sclk_10khz == 85000);
  CHECK(pm.set_power_source(false) == NiPmStatus::Ok && pm.current_state() == kBalancedSingle);
  now = pm.current_levels();
  for (uint32_t i = 0; i < now.count; ++i) CHECK(now.levels[i].sclk_10khz <= 50000 && now.levels[i].mclk_10khz <= 80000 && now.levels[i].vddc <= 1050);
  CHECK(pm.set_power_source(true) == NiPmStatus::Ok && pm.current_state() == kPerformance);
  CHECK(pm.set_uvd_active(true) == NiPmStatus::Ok && pm.current_state() == kUvd && pm.engine()->current().uvd);
  CHECK(pm.engine()->current().vclk_10khz == 53300);
  CHECK(pm.set_uvd_active(false) == NiPmStatus::Ok && pm.current_state() == kPerformance && !pm.engine()->current().uvd);
  CHECK(pm.set_user_state(CyUserState::Battery) == NiPmStatus::Ok && pm.current_state() == kBattery);
  // Rings busy: the change waits, nothing is sent.
  {
    std::lock_guard<std::mutex> g(b.env.mutex);
    b.env.idle = false;
  }
  b.model.clear_messages();
  CHECK(pm.set_user_state(CyUserState::Performance) == NiPmStatus::RingsBusy && pm.current_state() == kBattery && b.model.messages().empty());
  {
    std::lock_guard<std::mutex> g(b.env.mutex);
    b.env.idle = true;
  }
  CHECK(pm.apply() == NiPmStatus::Ok && pm.current_state() == kPerformance);
  // The TDP percentage: up to the overdrive limit, used at the next enable.
  CHECK(pm.set_tdp_adjustment(20) && !pm.set_tdp_adjustment(21) && pm.board().tdp_adjustment == 20);

  // Disable, resume.
  pm.disable();
  CHECK(!pm.enabled() && pm.current_state() == kBoot && pm.apply() == NiPmStatus::NotEnabled);
  pm.current_clocks(&sclk, &mclk);
  CHECK(sclk == 15700 && mclk == 30000);
  CHECK((b.gpu.mmio.peek(defs::kSmcIo) & defs::kSmcIoRstN) == 0);   // the SMC held in reset
  pm.disable();
  b.model.clear_messages();
  CHECK(pm.resume(b.firmware) == NiPmStatus::Ok && pm.enabled() && pm.current_state() == kBoot);
  CHECK(pm.late_enable() == NiPmStatus::Ok && pm.apply() == NiPmStatus::Ok && pm.current_state() == kPerformance);
  CHECK(b.model.count(cyb::kMsgHasDisplay) == 1);
  CHECK(pm.resume(b.firmware) == NiPmStatus::Ok && pm.enabled() && pm.current_state() == kBoot);
  CHECK(b.model.sram.bad_accesses() == 0);
}

void init_failures() {
  {
    Board b(kBarts);   // BTC runs on the Cypress DPM
    AmdEvergreenCaymanPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == NiPmStatus::NotCayman && !pm.enabled());
    CHECK(pm.resume(b.firmware) == NiPmStatus::NotEnabled);
  }
  {
    Board b;
    b.bios.assign(256, 0x5A);
    AmdEvergreenCaymanPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == NiPmStatus::NoImage);
  }
  {
    cyb::BiosOptions o = cayman_options();
    o.firmware_info = false;
    Board b(kCayman, o);
    AmdEvergreenCaymanPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == NiPmStatus::NoFirmwareInfo);
  }
  {
    cyb::BiosOptions o = cayman_options();
    o.memory_reference = 0;
    Board b(kCayman, o);
    AmdEvergreenCaymanPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == NiPmStatus::NoReference);
  }
  {
    cyb::BiosOptions o = cayman_options();
    o.broken_voltage_object = true;
    Board b(kCayman, o);
    AmdEvergreenCaymanPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == NiPmStatus::BadBoard);
  }
  {
    // A dependency table longer than the rules keep.
    cyb::BiosOptions o = cayman_options();
    o.btc_vddc_on_sclk_entries = 33;
    Board b(kCayman, o);
    AmdEvergreenCaymanPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == NiPmStatus::BadBoard && !pm.enabled());
  }
  {
    // No CAC leakage table: the board has none (CAC and power containment stay off), the DPM still runs.
    cyb::BiosOptions o = cayman_options();
    o.cayman_leakage_entries = 0;
    Board b(kCayman, o);
    AmdEvergreenCaymanPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == NiPmStatus::Ok && pm.board().leakage.count == 0 && pm.board().tdp_limit == 100);
    CHECK(!pm.engine()->cac() && !pm.engine()->power_containment());
    CHECK(pm.late_enable() == NiPmStatus::Ok && pm.apply() == NiPmStatus::Ok);
  }
  {
    // A PowerPlay version 4 table (the BTC BIOS): no power-tune values, the DPM runs without them.
    cyb::BiosOptions o;
    o.btc = true;
    Board b(kCayman, o);
    AmdEvergreenCaymanPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == NiPmStatus::Ok && pm.board().tdp_limit == 0 && pm.board().leakage.count == 0);
  }
  {
    // No VRAM_Info 2.1: no dynamic AC timing.
    cyb::BiosOptions o = cayman_options();
    o.btc_mc_table = false;
    Board b(kCayman, o);
    AmdEvergreenCaymanPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == NiPmStatus::Ok && pm.board().vbios_mc == nullptr && !pm.engine()->dynamic_ac_timing());
  }
  {
    Board b;
    b.table.states[kBoot].modes[0].vddc = 0xFF02;
    AmdEvergreenCaymanPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == NiPmStatus::NoBootState);
  }
  {
    // The SMC refuses NoDisplay: the enable fails; at resume too.
    Board b;
    b.model.set_refuse(cyb::kMsgNoDisplay, true);
    AmdEvergreenCaymanPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == NiPmStatus::EnableFailed && !pm.enabled() && pm.dpm_status() == NiDpmStatus::SmcFailed);
    b.model.set_refuse(cyb::kMsgNoDisplay, false);
    CHECK(pm.resume(b.firmware) == NiPmStatus::Ok && pm.enabled());
    pm.disable();
    b.model.set_refuse(cyb::kMsgNoDisplay, true);
    CHECK(pm.resume(b.firmware) == NiPmStatus::EnableFailed && !pm.enabled());
  }
  {
    // A firmware without the Cayman tables: the enable fails with NoTables.
    Board b;
    FakeAmdEvergreenFirmwareFiles files(b.c);
    cyb::smc_table_locations(files, b.c);   // only three tables: the arbiter and SPLL locations are 0
    std::vector<uint8_t>* smc = files.file(b.c.firmware_name(FirmwareImage::Smc));
    CHECK(smc != nullptr);
    if (smc != nullptr) for (uint32_t at = 0x10; at < 0x34; ++at) if (at < 0x20 || at >= 0x24) (*smc)[at] = 0;
    AmdEvergreenFirmware fw(b.arena);
    auto source = files.source();
    CHECK(fw.load(source, b.c) == FirmwareError::None);
    AmdEvergreenCaymanPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(pm.init(ConstByteView(b.bios.data(), b.bios.size()), b.table, fw) == NiPmStatus::EnableFailed);
    CHECK(pm.dpm_status() == NiDpmStatus::NoTables && !pm.enabled());
  }
  {
    // The SMC refuses the switch: the state change fails.
    Board b;
    AmdEvergreenCaymanPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    CHECK(b.init(pm) == NiPmStatus::Ok);
    b.model.set_refuse(cyb::kMsgSwitch, true);
    CHECK(pm.apply() == NiPmStatus::StateFailed && pm.current_state() == kBoot);
    b.model.set_refuse(cyb::kMsgSwitch, false);
    CHECK(pm.apply() == NiPmStatus::Ok && pm.current_state() == kBalancedSingle);
    b.model.set_refuse(cyb::kMsgHasDisplay, true);
    b.env.set_crtcs(0x3);
    CHECK(pm.apply() == NiPmStatus::StateFailed && pm.current_state() == kBalancedSingle);
  }
  {
    // Every allocation failure.
    bool reached = false;
    for (uint32_t n = 0; n < 64 && !reached; ++n) {
      Board b;
      const uint64_t heap = b.arena.live_heap_allocations();
      {
        AmdEvergreenCaymanPm pm(b.arena, b.gpu.hw, b.atom, b.env);
        b.arena.fail_after(n);
        const NiPmStatus s = b.init(pm);
        b.arena.fail_after(~0u);
        CHECK(s == NiPmStatus::Ok || s == NiPmStatus::NoMemory);
        CHECK((s == NiPmStatus::Ok) == pm.enabled());
        reached = s == NiPmStatus::Ok;
      }
      CHECK(b.arena.live_heap_allocations() == heap);
    }
    CHECK(reached);
  }
}

// Cayman PRO (the other CAC weight set) comes up too.
void other_chip() {
  Board b(kCaymanPro);
  AmdEvergreenCaymanPm pm(b.arena, b.gpu.hw, b.atom, b.env);
  CHECK(b.init(pm) == NiPmStatus::Ok && pm.late_enable() == NiPmStatus::Ok && pm.apply() == NiPmStatus::Ok);
}

void untrusted_bios() {
  const std::vector<uint8_t> good = cyb::cypress_bios(cayman_options());
  for (size_t cut = 0; cut < good.size(); cut += 61) {
    Board b;
    b.bios.assign(good.begin(), good.begin() + static_cast<long>(cut));
    b.read_states();
    AmdEvergreenCaymanPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    const NiPmStatus s = b.init(pm);
    CHECK(s != NiPmStatus::Ok || pm.enabled());
    if (s == NiPmStatus::Ok) CHECK(pm.apply() != NiPmStatus::NoBootState);
  }
  for (size_t at = 0; at < good.size(); at += 23) {
    Board b;
    b.bios = good;
    b.bios[at] ^= static_cast<uint8_t>(1u << (at % 8));
    b.read_states();
    AmdEvergreenCaymanPm pm(b.arena, b.gpu.hw, b.atom, b.env);
    if (b.init(pm) == NiPmStatus::Ok) {
      const NiPmStatus a = pm.apply();
      CHECK(a == NiPmStatus::Ok || a == NiPmStatus::Unchanged || a == NiPmStatus::StateFailed);
    }
    CHECK(b.model.sram.bad_accesses() == 0);
  }
}

void threads() {
  Board b;
  AmdEvergreenCaymanPm pm(b.arena, b.gpu.hw, b.atom, b.env);
  CHECK(b.init(pm) == NiPmStatus::Ok);
  std::atomic<int> bad{0};
  std::vector<std::thread> workers;
  for (int t = 0; t < 4; ++t) {
    workers.emplace_back([&, t] {
      for (int i = 0; i < 8; ++i) {
        NiPmStatus s = NiPmStatus::Ok;
        switch ((t + i) % 5) {
          case 0: s = pm.apply(); break;
          case 1: s = pm.set_user_state(static_cast<CyUserState>(i % 3)); break;
          case 2: s = pm.set_power_source((i & 1) != 0); break;
          case 3: b.env.set_crtcs(1u << (i % 3)); s = pm.apply(); break;
          default: {
            uint32_t sclk = 0, mclk = 0;
            pm.current_clocks(&sclk, &mclk);
            if (sclk == 0 || mclk == 0) bad.fetch_add(1);
          }
        }
        if (s != NiPmStatus::Ok && s != NiPmStatus::Unchanged) bad.fetch_add(1);
      }
    });
  }
  for (std::thread& w : workers) w.join();
  CHECK(bad.load() == 0 && pm.enabled() && b.model.sram.bad_accesses() == 0);
}

}  // namespace

int main() {
  adjust_rules();
  state_conversion();
  bring_up_and_states();
  init_failures();
  other_chip();
  untrusted_bios();
  threads();
  if (g_failed == 0) printf("AmdEvergreenCaymanPmTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
