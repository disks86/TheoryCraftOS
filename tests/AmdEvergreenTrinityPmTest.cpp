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

// The Trinity DPM as the device runs it (AmdEvergreenTrinityPm, docs/Hardware/AMD/EvergreenNorthernIslands.md 15.7.4):
// IntegratedSystemInfo crev 7 into the board facts (the VID mapping, the valid clocks, the UVD table, the NB policy, the boot level, the
// thermal limits and their defaults, BAPM by board vendor, the refusals), a PowerPlay state into a request, and the life cycle on a
// made-up Trinity BIOS against the register model: init (setup and enable), late enable (gating and the thermal range), the state
// choice and change with the watermarks and the DC CAC window, the user state, the power source with BAPM, forcing, the display count,
// disable and resume; every failure (no image, no table, another revision, not Aruba, every allocation, busy rings, no divider, the
// SMU refusing, DPM already on), truncation and bit flips of the BIOS, and several threads.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdEvergreenGpu.hpp"
#include "FakeAmdEvergreenPowerPlay.hpp"
#include "FakeAmdEvergreenTrinityBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTrinityPm.hpp"

using namespace hardware::amd_evergreen;
using drivertest::FakeAmdEvergreenGpu;
namespace tb = drivertest::evergreen_trinity;
using tb::InfoOptions;
using tb::trinity_bios;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kAruba = 0x9900, kSumo = 0x9640;
constexpr uint32_t kProfileIndex = 0x684, kThermalIntCtrl = 0x738, kSclkPwrmgtCntl = 0x678, kHwRev = 0x5564;
constexpr uint32_t kDpmCntl = 0x1F100, kDcCac = 0x1F908, kCacAvrg = 0x1F920;
constexpr uint32_t kMsgForceState = 0x104, kMsgNoForced = 0x41, kMsgDpmConfig = 0x102, kMsgLevels = 0x112;
constexpr uint32_t kMsgBapmOn = 0x120, kMsgBapmOff = 0x121;
constexpr uint32_t kXclk = 10000;
constexpr uint32_t kDefaultSclk = 20000, kDefaultMclk = 53300;
constexpr uint32_t kBoot = 0, kBatterySingle = 1, kPerformance = 2;
constexpr uint16_t kBapmVendor = 0x1462;

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

uint32_t div_of(uint32_t clock) { return clock >= 160000 ? 1 : 160000 / clock; }

class FakePll final : public IAmdEvergreenEnginePll {
 public:
  bool engine_post_divider(uint32_t clock, uint32_t* divider) override {
    if (clock == fail_clock || clock == 0) return false;
    *divider = div_of(clock);
    return true;
  }
  std::atomic<uint32_t> fail_clock{~0u};
};

class Env final : public IAmdEvergreenCypressPmEnvironment {
 public:
  bool wait_rings_idle() override {
    std::lock_guard<std::mutex> g(mutex);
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
  uint32_t vblank_time_us() override { return 0xFFFFFFFFu; }
  void set_crtcs(uint32_t mask) {
    std::lock_guard<std::mutex> g(mutex);
    crtcs = mask;
  }
  void set_idle(bool value) {
    std::lock_guard<std::mutex> g(mutex);
    idle = value;
  }
  std::mutex mutex;
  bool idle = true;
  uint32_t crtcs = 1;
  std::vector<std::pair<WatermarkClocks, WatermarkClocks>> updates;
};

struct Board {
  explicit Board(uint16_t device = kAruba, const std::vector<uint8_t>& image = trinity_bios()) : c(chip(device)), gpu(c), smu(gpu.mmio), bios(image) {
    gpu.mmio.poke(kHwRev, 1u << 28);
    hardware::amd_atom::AmdAtomImage atom;
    PowerDefaults defaults{kDefaultSclk, kDefaultMclk};
    if (atom.open(ConstByteView(bios.data(), bios.size())) == hardware::amd_atom::AtomError::None) {
      (void)read_power_states(atom, c, defaults, &table);
    }
  }
  TnPmStatus init(AmdEvergreenTrinityPm& pm, uint16_t vendor = 0x1002) {
    return pm.init(ConstByteView(bios.data(), bios.size()), table, kXclk, vendor);
  }
  AmdEvergreenChip c;
  FakeAmdEvergreenGpu gpu;
  tb::TrinitySmu smu;
  drivertest::DmaArena arena{8ull << 20};
  FakePll pll;
  Env env;
  std::vector<uint8_t> bios;
  PowerStateTable table;
};

hardware::amd_atom::AtomLegacyIntegratedInfo info_v7() {
  hardware::amd_atom::AtomLegacyIntegratedInfo info;
  info.crev = 7;
  info.boot_engine_clock_10khz = 30000;
  info.boot_nb_voltage = 2;
  info.dentist_vco_freq = tb::kDentistVco;
  info.uma_channel_number = 1;
  info.fusion.min_engine_clock_10khz = 9000;
  info.fusion.available_sclk_count = 5;
  for (uint32_t i = 0; i < 5; ++i) info.fusion.available_sclk[i] = {tb::kAvailSclk[i], tb::kAvailIndex[i], tb::kAvailVid[i]};
  for (uint32_t i = 0; i < 4; ++i) {
    info.fusion.dpm_vclk_fid[i] = tb::kVclkDid[i];
    info.fusion.dpm_dclk_fid[i] = tb::kDclkDid[i];
  }
  return info;
}

// ---------------------------------------------------------------------------------------------------------------------------------

void board_from_info() {
  hardware::amd_atom::AtomLegacyIntegratedInfo info = info_v7();
  TnBoardFacts b;
  CHECK(tn_board_from_info(info, Family::Aruba, 1, kXclk, 0x1002, &b) == TnPmStatus::Ok);
  // Valid clocks: the rising entries.
  CHECK(b.adjust.valid_sclk_count == 4 && b.adjust.valid_sclk_10khz[0] == 20000 && b.adjust.valid_sclk_10khz[1] == 30000 &&
        b.adjust.valid_sclk_10khz[2] == 50000 && b.adjust.valid_sclk_10khz[3] == 80000);
  // The VID mapping: voltage index -> 7-bit VID.
  uint8_t vid = 0;
  CHECK(tn_vid_7bit(b.adjust.vids, 0, &vid) && vid == 0x50);
  CHECK(tn_vid_7bit(b.adjust.vids, 2, &vid) && vid == 0x40);
  CHECK(tn_vid_7bit(b.adjust.vids, 3, &vid) && vid == 0x30);
  // The boot level: clock and the VID of its voltage index, no sleep dividers.
  CHECK(b.dpm.boot.sclk_10khz == 30000 && b.dpm.boot.vid == 0x40 && b.dpm.boot.ds_divider == 0 && b.dpm.boot.gnb_slow);
  CHECK(b.adjust.min_sclk_10khz == 9000 && b.adjust.deep_sleep && b.adjust.uvd_dpm && !b.adjust.nb_dpm_enable && b.adjust.uma_channels == 1);
  CHECK(b.adjust.uvd_table[0].vclk_did == 0x60 && b.adjust.uvd_table[3].dclk_did == 0x21);
  CHECK(b.adjust.uvd_table[1].vclk_10khz == tn_did_to_freq(tb::kDentistVco, 0x50));
  // The thermal defaults, the configuration defaults.
  CHECK(b.dpm.htc_celsius == 203 && b.dpm.htc_hysteresis == 5 && b.dpm.auto_thermal_throttle && b.dpm.xclk_10khz == kXclk);
  CHECK(!b.dpm.bapm && b.dpm.uvd_dpm && !b.dpm.nb_dpm_enable && b.dpm.hw_rev == 1);
  CHECK(b.dpm.gfx_clock_gating && !b.dpm.mg_clock_gating && b.dpm.gfx_power_gating && !b.dpm.gfx_dynamic_mgpg && !b.dpm.override_mgpg);
  // BAPM on the one board vendor; the NB policy; explicit HTC.
  info.fusion.nb_dpm_enable = 1;
  info.fusion.htc_tmp_limit = 95;
  info.fusion.htc_hyst_limit = 3;
  CHECK(tn_board_from_info(info, Family::Aruba, 0, kXclk, kBapmVendor, &b) == TnPmStatus::Ok);
  CHECK(b.dpm.bapm && b.adjust.nb_dpm_enable && b.dpm.nb_dpm_enable && b.dpm.htc_celsius == 95 && b.dpm.htc_hysteresis == 3);
  // Refusals.
  hardware::amd_atom::AtomLegacyIntegratedInfo bad = info;
  bad.crev = 6;
  CHECK(tn_board_from_info(bad, Family::Aruba, 0, kXclk, 0, &b) == TnPmStatus::BadSystemInfo);
  bad = info;
  bad.boot_engine_clock_10khz = 0;
  CHECK(tn_board_from_info(bad, Family::Aruba, 0, kXclk, 0, &b) == TnPmStatus::BadSystemInfo);
  bad = info;
  bad.boot_nb_voltage = 4;
  CHECK(tn_board_from_info(bad, Family::Aruba, 0, kXclk, 0, &b) == TnPmStatus::BadSystemInfo);
  bad = info;
  bad.fusion.available_sclk_count = 0;   // no VIDs: the boot level has no voltage
  CHECK(tn_board_from_info(bad, Family::Aruba, 0, kXclk, 0, &b) == TnPmStatus::BadSystemInfo);
  bad = info;
  bad.fusion.htc_tmp_limit = 3;   // not above the hysteresis
  CHECK(tn_board_from_info(bad, Family::Aruba, 0, kXclk, 0, &b) == TnPmStatus::BadSystemInfo);
  CHECK(tn_board_from_info(info, Family::Aruba, 0, 0, 0, &b) == TnPmStatus::BadSystemInfo);
  CHECK(tn_board_from_info(info, Family::Sumo, 0, kXclk, 0, &b) == TnPmStatus::NotTrinity);
  CHECK(std::string(tn_pm_status_name(TnPmStatus::BadSystemInfo)) == "unusable IntegratedSystemInfo");
}

void requests() {
  Board b;
  const PowerStateTable& t = b.table;
  CHECK(t.count == 4 && t.default_state == kBoot);
  TnRequest r;
  CHECK(tn_request_from_power_state(t.states[kPerformance], &r));
  CHECK(r.count == 3 && r.levels[0].sclk_10khz == 15700 && r.levels[2].sclk_10khz == 72500 && r.classification == 0x0005);
  CHECK(r.levels[2].vddc_index == t.states[kPerformance].modes[2].vddc_index);
  PowerState s = t.states[kPerformance];
  s.modes[1].vddc_index = 4;
  CHECK(!tn_request_from_power_state(s, &r) && !tn_state_converts(s, 0));
  s = t.states[kPerformance];
  s.mode_count = 6;
  CHECK(!tn_request_from_power_state(s, &r));
  s.mode_count = 0;
  CHECK(!tn_request_from_power_state(s, &r));
  s = t.states[kPerformance];
  s.modes[0].sclk_10khz = 0;
  CHECK(!tn_request_from_power_state(s, &r));
  CHECK(tn_state_converts(t.states[kPerformance], 0));
}

void life_cycle() {
  Board b;
  AmdEvergreenTrinityPm pm(b.arena, b.gpu.hw, b.pll, b.env);
  CHECK(pm.apply() == TnPmStatus::NotEnabled && pm.late_enable() == TnPmStatus::NotEnabled);
  CHECK(b.init(pm) == TnPmStatus::Ok);
  CHECK(pm.enabled() && pm.dpm_status() == TnDpmStatus::Ok);
  CHECK(pm.board().dpm.boot.sclk_10khz == 20000 && pm.board().dpm.boot.vid == 0x48 && pm.board().dpm.hw_rev == 1);
  CHECK((b.smu.get(kDpmCntl) & 1) == 1 && b.smu.count(kMsgDpmConfig) == 1);
  CHECK(((b.smu.get(0x1F000) >> 8) & 0xFF) == div_of(20000));
  CHECK(pm.current_levels().count == 1 && pm.current_sclk() == 20000 && pm.current_state() == kBoot);
  CHECK(pm.late_enable() == TnPmStatus::Ok);
  CHECK((b.gpu.mmio.peek(kThermalIntCtrl) & 0xFFFF) == (169u | (139u << 8)));
  CHECK((b.gpu.mmio.peek(kSclkPwrmgtCntl) & ((1u << 7) | (1u << 2))) == ((1u << 7) | (1u << 2)));   // graphics CG and PG
  // The state choice: performance; level 0 (15700) is above the minimum and stays.
  b.smu.set(kCacAvrg, 12);
  b.smu.clear();
  CHECK(pm.apply() == TnPmStatus::Ok && pm.current_state() == kPerformance);
  const TnState s = pm.current_levels();
  CHECK(s.count == 3 && s.levels[0].sclk_10khz == 15700 && s.levels[1].sclk_10khz == 40000 && s.levels[2].sclk_10khz == 72500);
  CHECK(((b.smu.get(0x1F040) >> 8) & 0xFF) == div_of(72500) && (b.smu.get(0x1F040) & 1) == 1);
  CHECK(b.smu.count(kMsgForceState) == 2 && b.smu.count(kMsgNoForced) == 1);
  // The DC CAC window for one display at the default display clock (60000: the fake BIOS has no FirmwareInfo).
  CHECK(b.smu.get(kDcCac) == tn_dc_cac(60000, 1, 12));
  CHECK(b.env.updates.size() == 1 && b.env.updates[0].first.sclk_khz == 725000 && b.env.updates[0].second.sclk_khz == 157000);
  CHECK(b.env.updates[0].first.mclk_khz == kDefaultMclk * 10);
  WatermarkClocks high, low;
  pm.watermark_clocks(&high, &low);
  CHECK(high.sclk_khz == 725000 && low.sclk_khz == 157000);
  b.gpu.mmio.poke(kProfileIndex, 2u << 4);
  CHECK(pm.current_sclk() == 72500);
  b.gpu.mmio.poke(kProfileIndex, 0);
  CHECK(pm.apply() == TnPmStatus::Unchanged);
  // Two displays: DC CAC again, the battery state is single-display only.
  b.env.set_crtcs(3);
  pm.display_changed();
  CHECK(b.smu.get(kDcCac) == tn_dc_cac(60000, 2, 12));
  CHECK(pm.set_user_state(CyUserState::Battery) == TnPmStatus::Unchanged && pm.current_state() == kPerformance);
  b.env.set_crtcs(1);
  CHECK(pm.apply() == TnPmStatus::Ok && pm.current_state() == kBatterySingle);
  CHECK(b.smu.get(kDcCac) == tn_dc_cac(60000, 1, 12));
  // Busy rings: the change waits.
  CHECK(pm.set_user_state(CyUserState::Performance) == TnPmStatus::Ok && pm.current_state() == kPerformance);
  b.env.set_idle(false);
  CHECK(pm.set_user_state(CyUserState::Battery) == TnPmStatus::RingsBusy && pm.current_state() == kPerformance);
  b.env.set_idle(true);
  CHECK(pm.set_user_state(CyUserState::Performance) == TnPmStatus::Unchanged);   // the battery choice did not run
  // The power source: not a BAPM board, no BAPM message; the state choice runs again (the same state: unchanged).
  b.smu.clear();
  CHECK(pm.set_power_source(false) == TnPmStatus::Unchanged && pm.current_state() == kPerformance);
  CHECK(pm.set_power_source(true) == TnPmStatus::Unchanged);
  CHECK(b.smu.count(kMsgBapmOn) == 0 && b.smu.count(kMsgBapmOff) == 0);
  // UVD: no UVD-class state in this table.
  CHECK(pm.set_uvd_active(true) == TnPmStatus::Unchanged);
  CHECK(pm.set_uvd_active(false) == TnPmStatus::Unchanged);
  // Forcing.
  b.smu.clear();
  CHECK(pm.force_level(TnForcedLevel::Low) == TnPmStatus::Ok && b.smu.count(kMsgLevels) == 1);
  CHECK(pm.force_level(TnForcedLevel::Auto) == TnPmStatus::Ok && b.smu.count(kMsgLevels) == 2);
  CHECK(pm.force_level(TnForcedLevel::High) == TnPmStatus::StateFailed && pm.dpm_status() == TnDpmStatus::NotSupported);
  // A divider missing for a level: refused, the running state kept.
  b.pll.fail_clock = 72500;
  CHECK(pm.set_user_state(CyUserState::Battery) == TnPmStatus::Ok);
  CHECK(pm.set_user_state(CyUserState::Performance) == TnPmStatus::StateFailed && pm.dpm_status() == TnDpmStatus::NoDivider);
  CHECK(pm.current_state() == kBatterySingle);
  b.pll.fail_clock = ~0u;
  // An SMU refusal after the levels were written: the new state counts as running.
  b.smu.respond(kMsgNoForced, 0xFF);
  CHECK(pm.apply() == TnPmStatus::StateFailed && pm.dpm_status() == TnDpmStatus::SmuFailed && pm.current_state() == kPerformance);
  b.smu.respond(kMsgNoForced, 1);
  // Disable and resume: the boot level again, the next apply picks the state again.
  pm.disable();
  CHECK(!pm.enabled() && (b.smu.get(kDpmCntl) & 1) == 0 && pm.current_sclk() == 20000);
  CHECK(pm.apply() == TnPmStatus::NotEnabled && pm.force_level(TnForcedLevel::Low) == TnPmStatus::NotEnabled);
  pm.disable();   // twice: nothing
  CHECK(pm.resume() == TnPmStatus::Ok && pm.enabled() && pm.current_state() == kBoot);
  CHECK(pm.apply() == TnPmStatus::Ok && pm.current_state() == kPerformance);
  // resume while enabled (no suspend in between) disables first.
  CHECK(pm.resume() == TnPmStatus::Ok && pm.current_levels().count == 1);
}

void bapm_board() {
  Board b;
  AmdEvergreenTrinityPm pm(b.arena, b.gpu.hw, b.pll, b.env);
  CHECK(b.init(pm, kBapmVendor) == TnPmStatus::Ok && pm.board().dpm.bapm);
  b.smu.clear();
  CHECK(pm.apply() == TnPmStatus::Ok);
  CHECK(b.smu.count(kMsgBapmOn) == 1 && b.smu.count(kMsgBapmOff) == 0);   // on AC
  b.smu.clear();
  CHECK(pm.set_power_source(false) == TnPmStatus::Unchanged);   // BAPM off at once; the state stays
  CHECK(b.smu.count(kMsgBapmOff) == 1 && b.smu.count(kMsgBapmOn) == 0);
  CHECK(pm.set_user_state(CyUserState::Battery) == TnPmStatus::Ok);   // a state change on battery: BAPM off again with it
  CHECK(b.smu.count(kMsgBapmOff) == 2 && b.smu.count(kMsgBapmOn) == 0);
  b.smu.set_grant(false);
  CHECK(pm.set_power_source(true) == TnPmStatus::StateFailed && pm.dpm_status() == TnDpmStatus::MutexTimeout);
}

void failures() {
  {
    Board b(kSumo);
    AmdEvergreenTrinityPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(b.init(pm) == TnPmStatus::NotTrinity && !pm.enabled());
  }
  {
    Board b;
    AmdEvergreenTrinityPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(pm.init(ConstByteView(), b.table, kXclk, 0) == TnPmStatus::NoImage);
    CHECK(pm.resume() == TnPmStatus::NotEnabled && pm.late_enable() == TnPmStatus::NotEnabled && pm.current_sclk() == 0);
    WatermarkClocks high, low;
    pm.watermark_clocks(&high, &low);
    CHECK(high.sclk_khz == 0 && low.sclk_khz == 0 && pm.current_levels().count == 0);
  }
  {
    Board b(kAruba, trinity_bios(InfoOptions(), false));
    AmdEvergreenTrinityPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(b.init(pm) == TnPmStatus::NoSystemInfo);
  }
  {
    Board b(kAruba, trinity_bios(InfoOptions(), true, 6));
    AmdEvergreenTrinityPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(b.init(pm) == TnPmStatus::BadSystemInfo);
  }
  {
    InfoOptions o;
    o.boot_sclk = 0;
    Board b(kAruba, trinity_bios(o));
    AmdEvergreenTrinityPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(b.init(pm) == TnPmStatus::BadSystemInfo);
  }
  {
    // A table where no state converts.
    Board b;
    for (uint32_t i = 0; i < b.table.count; ++i) b.table.states[i].mode_count = 0;
    AmdEvergreenTrinityPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(b.init(pm) == TnPmStatus::NoBootState && !pm.enabled());
  }
  {
    // The boot clock without a divider: enable refused, DPM not started.
    Board b;
    b.pll.fail_clock = 20000;
    AmdEvergreenTrinityPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(b.init(pm) == TnPmStatus::EnableFailed && pm.dpm_status() == TnDpmStatus::NoDivider && !pm.enabled());
    CHECK((b.smu.get(kDpmCntl) & 1) == 0);
  }
  {
    // DPM already on (the firmware left it running): enable refused.
    Board b;
    b.smu.set(kDpmCntl, 1);
    AmdEvergreenTrinityPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(b.init(pm) == TnPmStatus::EnableFailed && pm.dpm_status() == TnDpmStatus::AlreadyEnabled);
  }
  {
    // Level 0 never reached: DPM stopped again, EnableFailed.
    Board b;
    b.gpu.mmio.poke(kProfileIndex, 1u << 4);
    AmdEvergreenTrinityPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(b.init(pm) == TnPmStatus::EnableFailed && pm.dpm_status() == TnDpmStatus::NotEntered && !pm.enabled());
    CHECK((b.smu.get(kDpmCntl) & 1) == 0);
  }
  {
    // The SMU mutex never granted.
    Board b;
    b.smu.set_grant(false);
    AmdEvergreenTrinityPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(b.init(pm) == TnPmStatus::SetupFailed && pm.dpm_status() == TnDpmStatus::MutexTimeout);
  }
  {
    // The power-gating divider missing: late enable reports it, DPM keeps running.
    Board b;
    b.pll.fail_clock = 25000;
    AmdEvergreenTrinityPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(b.init(pm) == TnPmStatus::Ok);
    CHECK(pm.late_enable() == TnPmStatus::StateFailed && pm.dpm_status() == TnDpmStatus::NoDivider && pm.enabled());
    CHECK(pm.apply() == TnPmStatus::Ok);
  }
  // Every allocation.
  for (uint32_t n = 0; n < 6; ++n) {
    Board b;
    b.arena.fail_after(n);
    AmdEvergreenTrinityPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    const TnPmStatus status = b.init(pm);
    CHECK(status == TnPmStatus::NoMemory || status == TnPmStatus::Ok);
    if (status == TnPmStatus::NoMemory) CHECK(!pm.enabled() && (b.smu.get(kDpmCntl) & 1) == 0);
  }
}

void damaged_bios() {
  const std::vector<uint8_t> good = trinity_bios();
  for (size_t length = 0; length < good.size(); length += 7) {
    Board b(kAruba, std::vector<uint8_t>(good.begin(), good.begin() + static_cast<long>(length)));
    AmdEvergreenTrinityPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    if (b.init(pm) == TnPmStatus::Ok) {
      (void)pm.apply();
      CHECK(pm.current_levels().count >= 1 && pm.current_levels().count <= tn_dpm::kStateLevels);
    }
  }
  for (size_t at = 0; at < good.size(); at += 3) {
    std::vector<uint8_t> flipped = good;
    flipped[at] ^= static_cast<uint8_t>(1u << (at % 8));
    Board b(kAruba, flipped);
    AmdEvergreenTrinityPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    if (b.init(pm) == TnPmStatus::Ok) {
      // Whatever the tables say, the engine only ever runs levels it accepts.
      (void)pm.apply();
      (void)pm.late_enable();
      const TnState s = pm.current_levels();
      CHECK(s.count >= 1 && s.count <= tn_dpm::kStateLevels);
      for (uint32_t i = 0; i < s.count; ++i) CHECK(s.levels[i].vid < 0x80 && s.levels[i].display_wm <= 1 && s.levels[i].ds_divider <= 5);
    }
  }
}

class FakeVce final : public IAmdEvergreenVceClockControl {
 public:
  void vce_mgcg(bool enable) override {
    std::lock_guard<std::mutex> g(mutex);
    log.push_back(enable ? "mgcg on" : "mgcg off");
  }
  bool vce_clocks(uint32_t evclk, uint32_t ecclk) override {
    std::lock_guard<std::mutex> g(mutex);
    log.push_back("clocks " + std::to_string(evclk) + " " + std::to_string(ecclk));
    return !fail;
  }
  std::mutex mutex;
  std::vector<std::string> log;
  bool fail = false;
};

void vce_tables() {
  using hardware::amd_atom::AtomPplibVceTable;
  const std::unique_ptr<AtomPplibVceTable> holder = std::make_unique<AtomPplibVceTable>();
  AtomPplibVceTable& t = *holder;
  CHECK(tn_vce_voltage(t, 53300, 40000) == 0);   // no limits
  t.limit_count = 3;
  t.limits[0].voltage = 1, t.limits[0].evclk_10khz = 30000, t.limits[0].ecclk_10khz = 30000;
  t.limits[1].voltage = 2, t.limits[1].evclk_10khz = 60000, t.limits[1].ecclk_10khz = 30000;
  t.limits[2].voltage = 3, t.limits[2].evclk_10khz = 60000, t.limits[2].ecclk_10khz = 50000;
  CHECK(tn_vce_voltage(t, 0, 0) == 0 && tn_vce_voltage(t, 30000, 30000) == 1 && tn_vce_voltage(t, 53300, 30000) == 2);
  CHECK(tn_vce_voltage(t, 53300, 40000) == 3 && tn_vce_voltage(t, 90000, 90000) == 3);   // above every limit: the last
  CHECK(tn_vce_voltage(t, 0, 40000) == 3);
  // The level from a BIOS: state 0's clock info (bits 7:6 masked), its VCE clocks, the limits' voltage index.
  const std::vector<uint8_t> bios = tb::trinity_bios_powerplay(tb::trinity_vce_powerplay(), 4);
  hardware::amd_atom::AmdAtomImage image;
  CHECK(image.open(ConstByteView(bios.data(), bios.size())) == hardware::amd_atom::AtomError::None);
  hardware::amd_atom::AmdAtomPowerPlay powerplay;
  CHECK(powerplay.open(image) == hardware::amd_atom::AtomError::None);
  CHECK(powerplay.vce_table(&t) == hardware::amd_atom::AtomError::None && t.state_count == 1);
  TnVceLevel l;
  CHECK(tn_vce_level(t, powerplay, &l) && l.sclk_10khz == 60000 && l.evclk_10khz == 53300 && l.ecclk_10khz == 40000 &&
        l.vddc_index == 3);
  // Refused: no state, a clock info without an engine clock, a voltage index above 2 bits, a clock info past the array.
  const std::unique_ptr<AtomPplibVceTable> copy_holder = std::make_unique<AtomPplibVceTable>(t);
  AtomPplibVceTable& copy = *copy_holder;
  copy.state_count = 0;
  CHECK(!tn_vce_level(copy, powerplay, &l));
  copy = t;
  copy.states[0].clock_info_index = 3;
  CHECK(!tn_vce_level(copy, powerplay, &l));
  copy = t;
  copy.limits[1].voltage = 4;
  CHECK(!tn_vce_level(copy, powerplay, &l));
  copy = t;
  copy.states[0].clock_info_index = 0x3F;
  CHECK(!tn_vce_level(copy, powerplay, &l));
}

void vce_states() {
  Board b(kAruba, tb::trinity_bios_powerplay(tb::trinity_vce_powerplay(), 4));
  AmdEvergreenTrinityPm pm(b.arena, b.gpu.hw, b.pll, b.env);
  CHECK(b.init(pm) == TnPmStatus::Ok && pm.late_enable() == TnPmStatus::Ok);
  CHECK(pm.vce_available() && pm.vce_level().sclk_10khz == 60000 && pm.vce_level().vddc_index == 3);
  CHECK(pm.apply() == TnPmStatus::Ok && pm.current_state() == kPerformance);
  TnState s = pm.current_levels();
  CHECK(s.count == 3 && s.levels[0].sclk_10khz == 15700 && s.levels[0].vid == 0x40 && s.evclk_10khz == 0 && s.ecclk_10khz == 0);
  // Without the device's clock control VCE cannot be turned on.
  CHECK(pm.set_vce_active(true) == TnPmStatus::NoVce);
  FakeVce vce;
  pm.attach_vce(&vce);
  CHECK(pm.apply() == TnPmStatus::Unchanged && vce.log.empty());
  // Encoding: every level at least 60000 and voltage index 3 (VID 0x30), the VCE clocks set with gating off, after the engine change.
  b.smu.clear();
  CHECK(pm.set_vce_active(true) == TnPmStatus::Ok && pm.current_state() == kPerformance);
  s = pm.current_levels();
  CHECK(s.levels[0].sclk_10khz == 60000 && s.levels[1].sclk_10khz == 60000 && s.levels[2].sclk_10khz == 72500);
  CHECK(s.levels[0].vid == 0x30 && s.levels[1].vid == 0x30 && s.levels[2].vid == 0x30);
  CHECK(s.levels[0].vce_wm == 0 && s.evclk_10khz == 53300 && s.ecclk_10khz == 40000);
  CHECK(((b.smu.get(0x1F000) >> 8) & 0xFF) == div_of(60000));
  CHECK(vce.log.size() == 2 && vce.log[0] == "mgcg off" && vce.log[1] == "clocks 53300 40000");
  CHECK(pm.apply() == TnPmStatus::Unchanged && pm.set_vce_active(true) == TnPmStatus::Unchanged && vce.log.size() == 2);
  // Another state while encoding keeps the floors; the VCE clocks are already set.
  CHECK(pm.set_user_state(CyUserState::Battery) == TnPmStatus::Ok && pm.current_state() == kBatterySingle);
  s = pm.current_levels();
  for (uint32_t i = 0; i < s.count; ++i) CHECK(s.levels[i].sclk_10khz >= 60000 && s.levels[i].vid == 0x30);
  CHECK(vce.log.size() == 2);
  CHECK(pm.set_user_state(CyUserState::Performance) == TnPmStatus::Ok);
  // Idle again: the parsed levels, gating on and the clocks to 0.
  CHECK(pm.set_vce_active(false) == TnPmStatus::Ok);
  s = pm.current_levels();
  CHECK(s.levels[0].sclk_10khz == 15700 && s.levels[0].vid == 0x40 && s.evclk_10khz == 0);
  CHECK(vce.log.size() == 4 && vce.log[2] == "mgcg on" && vce.log[3] == "clocks 0 0");
  // The clocks cannot be set: the engine changed, the status says so, and the next apply tries again.
  vce.fail = true;
  CHECK(pm.set_vce_active(true) == TnPmStatus::VceClocksFailed && pm.current_levels().levels[0].sclk_10khz == 60000);
  CHECK(pm.apply() == TnPmStatus::VceClocksFailed && vce.log.size() == 8);
  vce.fail = false;
  CHECK(pm.apply() == TnPmStatus::Ok && vce.log.size() == 10 && pm.apply() == TnPmStatus::Unchanged);
  // A refused change (no divider for the VCE floor) leaves the running state and the VCE clocks.
  CHECK(pm.set_vce_active(false) == TnPmStatus::Ok && vce.log.size() == 12);
  b.pll.fail_clock = 60000;
  CHECK(pm.set_vce_active(true) == TnPmStatus::StateFailed && pm.dpm_status() == TnDpmStatus::NoDivider);
  CHECK(pm.current_levels().levels[0].sclk_10khz == 15700 && vce.log.size() == 12);
  b.pll.fail_clock = ~0u;
  CHECK(pm.apply() == TnPmStatus::Ok && vce.log.size() == 14);
  // The device's VCE rings stop: VCE counts as idle, nothing is driven any more.
  pm.attach_vce(nullptr);
  CHECK(pm.apply() == TnPmStatus::Ok && pm.current_levels().levels[0].sclk_10khz == 15700 && vce.log.size() == 14);
  CHECK(pm.set_vce_active(true) == TnPmStatus::NoVce);
  // Disable and resume: the boot level; VCE is applied again with the next state.
  pm.attach_vce(&vce);
  CHECK(pm.set_vce_active(true) == TnPmStatus::Ok && vce.log.size() == 16);
  pm.disable();
  CHECK(pm.resume() == TnPmStatus::Ok && pm.apply() == TnPmStatus::Ok && pm.current_levels().levels[0].sclk_10khz == 60000);
  CHECK(vce.log.size() == 16);   // the clocks this PM set are still the ones wanted
  // The BIOS without a VCE table: no VCE state.
  Board plain;
  AmdEvergreenTrinityPm other(plain.arena, plain.gpu.hw, plain.pll, plain.env);
  CHECK(plain.init(other) == TnPmStatus::Ok && !other.vce_available());
  other.attach_vce(&vce);
  CHECK(other.set_vce_active(true) == TnPmStatus::NoVce);
  const TnPmStatus idle = other.set_vce_active(false);
  CHECK(idle == TnPmStatus::Ok || idle == TnPmStatus::Unchanged);
  // A VCE table whose state names a clock info without an engine clock: no VCE state, DPM runs as before.
  tb::pp::V4Extras x = tb::trinity_vce_extras();
  x.vce_states = {{1, 3}};
  Board broken(kAruba, tb::trinity_bios_powerplay(tb::trinity_vce_powerplay(x), 4));
  AmdEvergreenTrinityPm third(broken.arena, broken.gpu.hw, broken.pll, broken.env);
  CHECK(broken.init(third) == TnPmStatus::Ok && !third.vce_available());
}

void vce_damaged_bios() {
  const std::vector<uint8_t> good = tb::trinity_bios_powerplay(tb::trinity_vce_powerplay(), 4);
  for (size_t at = 0; at < good.size(); ++at) {
    std::vector<uint8_t> flipped = good;
    flipped[at] ^= static_cast<uint8_t>(1u << (at % 8));
    Board b(kAruba, flipped);
    AmdEvergreenTrinityPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    if (b.init(pm) != TnPmStatus::Ok) continue;
    FakeVce vce;
    pm.attach_vce(&vce);
    const TnPmStatus status = pm.set_vce_active(true);
    if (pm.vce_available()) {
      CHECK(pm.vce_level().vddc_index <= 3 && pm.vce_level().sclk_10khz != 0 && pm.vce_level().sclk_10khz <= 0xFFFFFF);
    } else {
      CHECK(status == TnPmStatus::NoVce);
    }
    const TnState s = pm.current_levels();
    CHECK(s.count >= 1 && s.count <= tn_dpm::kStateLevels);
    for (uint32_t i = 0; i < s.count; ++i) CHECK(s.levels[i].vid < 0x80);
    pm.attach_vce(nullptr);
  }
}

void threads() {
  Board b;
  AmdEvergreenTrinityPm pm(b.arena, b.gpu.hw, b.pll, b.env);
  CHECK(b.init(pm, kBapmVendor) == TnPmStatus::Ok && pm.late_enable() == TnPmStatus::Ok);
  std::atomic<bool> stop{false};
  std::atomic<int> bad{0};
  std::thread reader([&] {
    while (!stop.load()) {
      WatermarkClocks high, low;
      pm.watermark_clocks(&high, &low);
      if (high.sclk_khz < low.sclk_khz) bad.fetch_add(1);
      (void)pm.current_sclk();
      pm.display_changed();
    }
  });
  std::thread writer([&] {
    for (int i = 0; i < 100; ++i) {
      const TnPmStatus s = pm.set_user_state(i % 2 ? CyUserState::Battery : CyUserState::Performance);
      if (s != TnPmStatus::Ok && s != TnPmStatus::Unchanged) bad.fetch_add(1);
    }
  });
  std::thread power([&] {
    for (int i = 0; i < 50; ++i) {
      const TnPmStatus s = pm.set_power_source(i % 2 == 0);
      if (s != TnPmStatus::Ok && s != TnPmStatus::Unchanged) bad.fetch_add(1);
    }
  });
  writer.join();
  power.join();
  stop = true;
  reader.join();
  CHECK(bad.load() == 0);
  pm.disable();
  CHECK(!pm.enabled());
}

}  // namespace

int main() {
  board_from_info();
  requests();
  life_cycle();
  bapm_board();
  failures();
  damaged_bios();
  vce_tables();
  vce_states();
  vce_damaged_bios();
  threads();
  if (g_failed) {
    printf("AmdEvergreenTrinityPmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenTrinityPmTest: all passed\n");
  return 0;
}
