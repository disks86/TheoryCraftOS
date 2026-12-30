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

// The Sumo DPM as the device runs it (AmdEvergreenSumoPm, docs/Hardware/AMD/EvergreenNorthernIslands.md 15.7.3): IntegratedSystemInfo
// crev 6 into the engine's configuration (every field, the defaults for 0, the refusals), a PowerPlay state into a request, the state
// choice, and the life cycle on a made-up Sumo BIOS (IntegratedSystemInfo and a Sumo-layout PowerPlay table) against the register
// model: init, late enable with the thermal range, the state choice and change with the watermarks, the user state, the power source,
// UVD, the display count, disable and resume; every failure (no image, no table, another revision, not a Sumo chip, every allocation,
// busy rings, no divider), truncation and bit flips of the BIOS, and several threads.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdEvergreenGpu.hpp"
#include "FakeAmdEvergreenPowerPlay.hpp"
#include "FakeAmdEvergreenSumoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSumoPm.hpp"

using namespace hardware::amd_evergreen;
using drivertest::FakeAmdEvergreenGpu;
namespace pp = drivertest::evergreen_powerplay;
using drivertest::evergreen_sumo::InfoOptions;
using drivertest::evergreen_sumo::sumo_bios;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kSumo = 0x9640, kPalm = 0x9802, kCypress = 0x6898;
constexpr uint32_t kCgSclkStatus = 0x604, kProfileIndex = 0x66C;
constexpr uint32_t kDpmCtrl = 0x684, kDpmCtrl3 = 0x6E0, kThermalInt = 0x734, kPwrGating = 0x7AC, kHwRev = 0x5564;
constexpr uint32_t kXclk = 10000;
constexpr uint32_t kDefaultSclk = 20000, kDefaultMclk = 53300;
// The states read_power_states keeps of pp::kStates on an IGP (state 3 has no engine clock in any mode).
constexpr uint32_t kBoot = 0, kBatterySingle = 1, kPerformance = 2, kNone3d = 3;

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

uint32_t div_of(uint32_t clock) { return clock >= 160000 ? 1 : 160000 / clock; }

class FakePll final : public IAmdEvergreenEnginePll {
 public:
  bool engine_post_divider(uint32_t clock, uint32_t* divider) override {
    if (clock == fail_clock || clock == 0) return false;   // ComputeMemoryEnginePLL has no divider for 0
    *divider = div_of(clock);
    return true;
  }
  std::atomic<uint32_t> fail_clock{~0u};
};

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
  std::mutex mutex;
  bool idle = true;
  uint32_t crtcs = 1;
  uint32_t vblank_us = 0xFFFFFFFFu;
  uint32_t idle_waits = 0;
  std::vector<std::pair<WatermarkClocks, WatermarkClocks>> updates;
};

struct Board {
  explicit Board(uint16_t device = kSumo, const std::vector<uint8_t>& image = sumo_bios()) : c(chip(device)), gpu(c), bios(image) {
    drivertest::evergreen_sumo::answer_smu(gpu.mmio, &requests);
    gpu.mmio.poke(kCgSclkStatus, 0x4);
    gpu.mmio.poke(kHwRev, 3u << 28);
    read_states();
  }
  void read_states() {
    hardware::amd_atom::AmdAtomImage image;
    table = PowerStateTable();
    PowerDefaults defaults{kDefaultSclk, kDefaultMclk};
    if (image.open(ConstByteView(bios.data(), bios.size())) != hardware::amd_atom::AtomError::None) return;
    (void)read_power_states(image, c, defaults, &table);
  }
  SumoPmStatus init(AmdEvergreenSumoPm& pm) { return pm.init(ConstByteView(bios.data(), bios.size()), table, kXclk); }

  AmdEvergreenChip c;
  FakeAmdEvergreenGpu gpu;
  drivertest::DmaArena arena{8ull << 20};
  FakePll pll;
  Env env;
  std::vector<uint8_t> bios;
  PowerStateTable table;
  std::vector<uint32_t> requests;
};

// ---------------------------------------------------------------------------------------------------------------------------------

void config_from_info() {
  hardware::amd_atom::AtomLegacyIntegratedInfo info;
  info.crev = 6;
  info.boot_engine_clock_10khz = 30000;
  info.boot_nb_voltage = 2;
  info.fusion.min_engine_clock_10khz = 9000;
  info.fusion.available_sclk_count = 5;
  const uint32_t avail[5] = {8000, 12000, 12000, 40000, 0};
  for (uint32_t i = 0; i < 5; ++i) info.fusion.available_sclk[i].sclk_10khz = avail[i];
  SumoDpmConfig c;
  CHECK(sumo_config_from_info(info, Family::Sumo, 0, kXclk, &c) == SumoPmStatus::Ok);
  CHECK(c.xclk_10khz == kXclk && c.boot.sclk_10khz == 30000 && c.boot.vddc_index == 2 && c.min_sclk_10khz == 9000);
  CHECK(c.htc_celsius == 203 && c.gfx_power_gating && !c.boost.enabled);
  CHECK(c.valid_sclk_count == 3 && c.valid_sclk_10khz[0] == 8000 && c.valid_sclk_10khz[1] == 12000 && c.valid_sclk_10khz[2] == 40000);
  info.fusion.htc_tmp_limit = 90;
  info.fusion.htc_hyst_limit = 4;
  CHECK(sumo_config_from_info(info, Family::Palm, 2, kXclk, &c) == SumoPmStatus::Ok);
  CHECK(c.htc_celsius == 90 && !c.gfx_power_gating && c.no_gfx_power_gating_in_uvd);
  // Boost.
  info.fusion.enable_boost = 1;
  info.fusion.boost_engine_clock_10khz = 70000;
  info.fusion.boost_vid_2bit = 3;
  info.fusion.sclk_dpm_tdp_limit_boost = 0x123;
  info.fusion.sclk_dpm_tdp_limit_pg = 0x456;
  info.fusion.gnb_tdp_limit = 0x789;
  info.fusion.sclk_dpm_boost_margin = 11;
  info.fusion.sclk_dpm_throttle_margin = 22;
  CHECK(sumo_config_from_info(info, Family::Sumo2, 3, kXclk, &c) == SumoPmStatus::Ok);
  CHECK(c.boost.enabled && c.boost.sclk_10khz == 70000 && c.boost.vid_2bit == 3 && c.boost.tdp_limit_boost == 0x123);
  CHECK(c.boost.tdp_limit_pg == 0x456 && c.boost.gnb_tdp_limit == 0x789 && c.boost.boost_margin == 11 && c.boost.throttle_margin == 22);
  // Refusals.
  hardware::amd_atom::AtomLegacyIntegratedInfo bad = info;
  bad.fusion.boost_vid_2bit = 4;
  CHECK(sumo_config_from_info(bad, Family::Sumo, 3, kXclk, &c) == SumoPmStatus::BadSystemInfo);
  bad = info;
  bad.fusion.boost_engine_clock_10khz = 0;
  CHECK(sumo_config_from_info(bad, Family::Sumo, 3, kXclk, &c) == SumoPmStatus::BadSystemInfo);
  bad = info;
  bad.fusion.htc_tmp_limit = 4;   // not above the hysteresis
  CHECK(sumo_config_from_info(bad, Family::Sumo, 3, kXclk, &c) == SumoPmStatus::BadSystemInfo);
  bad = info;
  bad.fusion.htc_tmp_limit = 0, bad.fusion.htc_hyst_limit = 203;   // 203 (the default) not above 203
  CHECK(sumo_config_from_info(bad, Family::Sumo, 3, kXclk, &c) == SumoPmStatus::BadSystemInfo);
  bad = info;
  bad.fusion.htc_tmp_limit = 207;   // 207 + 49 does not fit GNB_TT's 8 bits
  CHECK(sumo_config_from_info(bad, Family::Sumo, 3, kXclk, &c) == SumoPmStatus::BadSystemInfo);
  bad.fusion.htc_tmp_limit = 206;   // 255: the largest that fits
  CHECK(sumo_config_from_info(bad, Family::Sumo, 3, kXclk, &c) == SumoPmStatus::Ok && c.htc_celsius == 206);
  bad = info;
  bad.crev = 7;
  CHECK(sumo_config_from_info(bad, Family::Sumo, 3, kXclk, &c) == SumoPmStatus::BadSystemInfo);
  bad = info;
  bad.boot_engine_clock_10khz = 0;
  CHECK(sumo_config_from_info(bad, Family::Sumo, 3, kXclk, &c) == SumoPmStatus::BadSystemInfo);
  bad = info;
  bad.boot_nb_voltage = 4;
  CHECK(sumo_config_from_info(bad, Family::Sumo, 3, kXclk, &c) == SumoPmStatus::BadSystemInfo);
  CHECK(sumo_config_from_info(info, Family::Sumo, 3, 0, &c) == SumoPmStatus::BadSystemInfo);
  CHECK(sumo_config_from_info(info, Family::Cypress, 3, kXclk, &c) == SumoPmStatus::NotSumo);
  CHECK(std::string(sumo_pm_status_name(SumoPmStatus::BadSystemInfo)) == "unusable IntegratedSystemInfo");
}

void requests_and_pick() {
  Board b;
  const PowerStateTable& t = b.table;
  CHECK(t.source == PowerTableSource::PowerPlay && t.count == 4 && t.default_state == kBoot);
  CHECK(t.states[kPerformance].modes[1].vddc_index == 2 && t.states[kPerformance].modes[1].tdp_limit == 25);
  SumoRequest r;
  CHECK(sumo_request_from_power_state(t.states[kPerformance], &r));
  CHECK(r.count == 3 && r.levels[0].sclk_10khz == 15700 && r.levels[1].sclk_10khz == 40000 && r.levels[2].sclk_10khz == 72500);
  CHECK(r.levels[2].vddc_index == 2 && r.levels[2].tdp_limit == 25 && r.classification == 0x0005);
  CHECK(r.levels[0].ds_divider == 5 && r.levels[0].ss_divider == 4);
  {
    PowerState s = t.states[kPerformance];
    s.modes[1].vddc_index = 4;
    CHECK(!sumo_request_from_power_state(s, &r));
    s = t.states[kPerformance];
    s.mode_count = 6;
    CHECK(!sumo_request_from_power_state(s, &r));
    s.mode_count = 0;
    CHECK(!sumo_request_from_power_state(s, &r));
  }
  CyPickInput in;
  uint32_t index = 99;
  CHECK(sumo_pick_state(t, in, &index) && index == kPerformance);   // balanced: none; performance next
  in.user = CyUserState::Battery;
  CHECK(sumo_pick_state(t, in, &index) && index == kBatterySingle);
  in.active_crtcs = 3;   // the battery state is single-display only
  CHECK(sumo_pick_state(t, in, &index) && index == kPerformance);
  in.active_crtcs = 1;
  in.user = CyUserState::Performance;
  CHECK(sumo_pick_state(t, in, &index) && index == kPerformance);
  // A table with only the boot state.
  PowerStateTable one = t;
  one.count = 1;
  CHECK(sumo_pick_state(one, in, &index) && index == kBoot);
  one.states[0].mode_count = 0;
  CHECK(!sumo_pick_state(one, in, &index));
  (void)kNone3d;
}

void life_cycle() {
  Board b;
  AmdEvergreenSumoPm pm(b.arena, b.gpu.hw, b.pll, b.env);
  CHECK(pm.apply() == SumoPmStatus::NotEnabled);
  CHECK(b.init(pm) == SumoPmStatus::Ok);
  CHECK(pm.enabled());
  CHECK(pm.config().boot.sclk_10khz == 20000 && pm.config().boot.vddc_index == 1 && pm.config().valid_sclk_count == 4);
  CHECK((b.gpu.mmio.peek(kDpmCtrl3) & (1u << 18)) != 0);
  CHECK((b.gpu.mmio.peek(kDpmCtrl) & 0x7F) == div_of(20000));
  CHECK(pm.current_sclk() == 20000);
  CHECK(pm.late_enable() == SumoPmStatus::Ok);
  CHECK(b.requests == (std::vector<uint32_t>{1, 1, 1}));
  CHECK(b.gpu.mmio.peek(kThermalInt) == ((((255u + 49u) & 0xFF) << 8) | (49u << 16)));
  // The state choice: performance (no balanced state). Its levels after the adjust rules: 15700 >= the minimum 10000 stays.
  CHECK(pm.apply() == SumoPmStatus::Ok);
  CHECK(pm.current_state() == kPerformance);
  const SumoState s = pm.current_levels();
  CHECK(s.count == 3 && s.levels[0].sclk_10khz == 15700 && s.levels[2].sclk_10khz == 72500 && !s.levels[2].allow_gnb_slow);
  CHECK((b.gpu.mmio.peek(kDpmCtrl) & 0x7F7F7F) == (div_of(15700) | (div_of(40000) << 8) | (div_of(72500) << 16)));
  CHECK(b.env.updates.size() == 1 && b.env.updates[0].first.sclk_khz == 725000 && b.env.updates[0].second.sclk_khz == 157000);
  CHECK(b.env.updates[0].first.mclk_khz == kDefaultMclk * 10);
  WatermarkClocks high, low;
  pm.watermark_clocks(&high, &low);
  CHECK(high.sclk_khz == 725000 && low.sclk_khz == 157000);
  b.gpu.mmio.poke(kProfileIndex, 2u << 15);
  CHECK(pm.current_sclk() == 72500);
  b.gpu.mmio.poke(kProfileIndex, 0);
  CHECK(pm.apply() == SumoPmStatus::Unchanged);
  // Battery: the single-display battery state, with NB P-state 1.
  CHECK(pm.set_user_state(CyUserState::Battery) == SumoPmStatus::Ok && pm.current_state() == kBatterySingle);
  CHECK(pm.current_levels().force_nbps1 && (b.gpu.mmio.peek(kDpmCtrl3) & 0x80000000u) != 0);
  // Two displays: that state is single-display only.
  {
    std::lock_guard<std::mutex> g(b.env.mutex);
    b.env.crtcs = 3;
  }
  CHECK(pm.apply() == SumoPmStatus::Ok && pm.current_state() == kPerformance);
  // Busy rings: the change waits.
  {
    std::lock_guard<std::mutex> g(b.env.mutex);
    b.env.crtcs = 1;
    b.env.idle = false;
  }
  CHECK(pm.apply() == SumoPmStatus::RingsBusy && pm.current_state() == kPerformance);
  {
    std::lock_guard<std::mutex> g(b.env.mutex);
    b.env.idle = true;
  }
  CHECK(pm.set_power_source(false) == SumoPmStatus::Ok && pm.current_state() == kBatterySingle);
  // UVD: no UVD-class state in this table, the UI choice stays.
  CHECK(pm.set_uvd_active(true) == SumoPmStatus::Unchanged);
  // A divider missing for the state: refused, the running state kept.
  b.pll.fail_clock = 72500;
  CHECK(pm.set_user_state(CyUserState::Performance) == SumoPmStatus::StateFailed && pm.dpm_status() == SumoDpmStatus::NoDivider);
  b.pll.fail_clock = ~0u;
  // Disable and resume: the boot level again, the next apply picks the state again.
  pm.disable();
  CHECK(!pm.enabled() && (b.gpu.mmio.peek(kDpmCtrl3) & (1u << 18)) == 0 && pm.current_sclk() == 20000);
  CHECK(pm.apply() == SumoPmStatus::NotEnabled);
  CHECK(pm.resume() == SumoPmStatus::Ok && pm.enabled());
  CHECK(pm.apply() == SumoPmStatus::Ok && pm.current_state() == kPerformance);
  // resume while enabled (no suspend in between) disables first.
  CHECK(pm.resume() == SumoPmStatus::Ok && pm.current_levels().count == 1);
}

void failures() {
  {
    Board b(kCypress);
    AmdEvergreenSumoPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(b.init(pm) == SumoPmStatus::NotSumo && !pm.enabled());
  }
  {
    Board b;
    AmdEvergreenSumoPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(pm.init(ConstByteView(), b.table, kXclk) == SumoPmStatus::NoImage);
    CHECK(pm.resume() == SumoPmStatus::NotEnabled && pm.late_enable() == SumoPmStatus::NotEnabled);
  }
  {
    Board b(kSumo, sumo_bios(InfoOptions(), false));
    AmdEvergreenSumoPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(b.init(pm) == SumoPmStatus::NoSystemInfo);
  }
  {
    Board b(kSumo, sumo_bios(InfoOptions(), true, 7));
    AmdEvergreenSumoPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(b.init(pm) == SumoPmStatus::BadSystemInfo);
  }
  {
    InfoOptions o;
    o.boot_sclk = 0;
    Board b(kSumo, sumo_bios(o));
    AmdEvergreenSumoPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(b.init(pm) == SumoPmStatus::BadSystemInfo);
  }
  {
    // The boot clock without a divider: set-up refused.
    Board b;
    b.pll.fail_clock = 20000;
    AmdEvergreenSumoPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(b.init(pm) == SumoPmStatus::SetupFailed && pm.dpm_status() == SumoDpmStatus::NoDivider && !pm.enabled());
  }
  {
    // DPM already on (the firmware left it running): enable refused.
    Board b;
    b.gpu.mmio.poke(kDpmCtrl3, 1u << 18);
    AmdEvergreenSumoPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(b.init(pm) == SumoPmStatus::EnableFailed && pm.dpm_status() == SumoDpmStatus::AlreadyEnabled);
  }
  {
    // Level 0 never reached: DPM stopped again, EnableFailed.
    Board b;
    b.gpu.mmio.poke(kProfileIndex, 1u << 15);
    AmdEvergreenSumoPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(b.init(pm) == SumoPmStatus::EnableFailed && pm.dpm_status() == SumoDpmStatus::NotEntered);
    CHECK((b.gpu.mmio.peek(kDpmCtrl3) & (1u << 18)) == 0);
  }
  {
    // Boost on the board: the boost timer at enable; a failing service request stops DPM.
    InfoOptions o;
    o.boost = true;
    Board b(kSumo, sumo_bios(o));
    AmdEvergreenSumoPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(b.init(pm) == SumoPmStatus::Ok && pm.config().boost.enabled);
    CHECK(b.requests == std::vector<uint32_t>{20});
    // Performance with boost: level 7 at the boost clock.
    CHECK(pm.apply() == SumoPmStatus::Ok && pm.current_levels().boost);
    CHECK(((b.gpu.mmio.peek(0x688) >> 24) & 0x7F) == div_of(70000));
  }
  // Every allocation.
  for (uint32_t n = 0; n < 6; ++n) {
    Board b;
    b.arena.fail_after(n);
    AmdEvergreenSumoPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    const SumoPmStatus status = b.init(pm);
    CHECK(status == SumoPmStatus::NoMemory || status == SumoPmStatus::Ok);
    if (status == SumoPmStatus::NoMemory) CHECK(!pm.enabled() && (b.gpu.mmio.peek(kDpmCtrl3) & (1u << 18)) == 0);
  }
  // Palm: no power gating, no PG requests at late enable.
  {
    Board b(kPalm);
    AmdEvergreenSumoPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    CHECK(b.init(pm) == SumoPmStatus::Ok && pm.late_enable() == SumoPmStatus::Ok);
    CHECK(b.requests.empty() && (b.gpu.mmio.peek(kPwrGating) & 1) == 0);
  }
}

void damaged_bios() {
  const std::vector<uint8_t> good = sumo_bios();
  for (size_t length = 0; length < good.size(); length += 7) {
    Board b(kSumo, std::vector<uint8_t>(good.begin(), good.begin() + static_cast<long>(length)));
    AmdEvergreenSumoPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    if (b.init(pm) == SumoPmStatus::Ok) {
      (void)pm.apply();
      CHECK(pm.current_levels().count >= 1 && pm.current_levels().count <= 5);
    }
  }
  for (size_t at = 0; at < good.size(); at += 3) {
    std::vector<uint8_t> flipped = good;
    flipped[at] ^= static_cast<uint8_t>(1u << (at % 8));
    Board b(kSumo, flipped);
    AmdEvergreenSumoPm pm(b.arena, b.gpu.hw, b.pll, b.env);
    const SumoPmStatus status = b.init(pm);
    if (status == SumoPmStatus::Ok) {
      // Whatever the table says, the engine only ever runs levels it accepts.
      (void)pm.apply();
      const SumoState s = pm.current_levels();
      CHECK(s.count >= 1 && s.count <= 5);
    }
  }
}

void threads() {
  Board b;
  AmdEvergreenSumoPm pm(b.arena, b.gpu.hw, b.pll, b.env);
  CHECK(b.init(pm) == SumoPmStatus::Ok);
  std::atomic<bool> stop{false};
  std::atomic<int> bad{0};
  std::thread reader([&] {
    while (!stop.load()) {
      WatermarkClocks high, low;
      pm.watermark_clocks(&high, &low);
      if (high.sclk_khz < low.sclk_khz) bad.fetch_add(1);
      (void)pm.current_sclk();
    }
  });
  std::thread writer([&] {
    for (int i = 0; i < 100; ++i) {
      const SumoPmStatus s = pm.set_user_state(i % 2 ? CyUserState::Battery : CyUserState::Performance);
      if (s != SumoPmStatus::Ok && s != SumoPmStatus::Unchanged) bad.fetch_add(1);
    }
  });
  writer.join();
  stop = true;
  reader.join();
  CHECK(bad.load() == 0);
}

}  // namespace

int main() {
  config_from_info();
  requests_and_pick();
  life_cycle();
  failures();
  damaged_bios();
  threads();
  if (g_failed) {
    printf("AmdEvergreenSumoPmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenSumoPmTest: all passed\n");
  return 0;
}
