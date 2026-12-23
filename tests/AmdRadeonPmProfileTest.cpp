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

// The power profiles (RadeonKmsCore/AmdRadeonPmProfile) against every row of the table in docs/Hardware/AMD/RadeonKmsCore.md 15.2:
// the family → table mapping, B(n)/P(n) with the default fallback, each table entry by entry (on and off states and clock modes),
// mobility, "last mode", the fallbacks for states and modes the BIOS lacks, and the profile choice for auto, SH/MH and displays off.
#include <stdint.h>
#include <stdio.h>
#include <initializer_list>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPmProfile.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using T = PmStateType;
using I = PmProfileIndex;

AmdRadeonChip chip(Family f, uint32_t flags = flag::kPcie) { return AmdRadeonChip(f, flags, 0x1234); }

std::vector<PmPowerState> states(std::initializer_list<PmStateType> types, uint32_t modes = 3) {
  std::vector<PmPowerState> out;
  for (const PmStateType t : types) out.push_back(PmPowerState{t, modes});
  return out;
}

bool init(const AmdRadeonChip& c, const std::vector<PmPowerState>& s, uint32_t d, PmProfiles* p) {
  return pm_init_profiles(c, ArrayView<const PmPowerState>(s.data(), s.size()), d, p);
}

bool is(const PmProfileEntry& e, uint32_t on_state, uint32_t off_state, uint32_t on_mode = 0, uint32_t off_mode = 0) {
  return e.on_state == on_state && e.off_state == off_state && e.on_mode == on_mode && e.off_mode == off_mode;
}

void tables() {
  CHECK(pm_profile_table(chip(Family::R100)) == PmProfileTable::R100 && pm_profile_table(chip(Family::RV380)) == PmProfileTable::R100);
  CHECK(pm_profile_table(chip(Family::RS480, flag::kIgp)) == PmProfileTable::R100);
  CHECK(pm_profile_table(chip(Family::R420)) == PmProfileTable::R420 && pm_profile_table(chip(Family::RS690)) == PmProfileTable::R420 &&
        pm_profile_table(chip(Family::R580)) == PmProfileTable::R420);
  CHECK(pm_profile_table(chip(Family::RS780)) == PmProfileTable::Rs780 && pm_profile_table(chip(Family::RS880)) == PmProfileTable::Rs780);
  CHECK(pm_profile_table(chip(Family::R600)) == PmProfileTable::R600 && pm_profile_table(chip(Family::RV770)) == PmProfileTable::R600 &&
        pm_profile_table(chip(Family::Hemlock)) == PmProfileTable::R600);
  CHECK(pm_profile_table(chip(Family::Barts)) == PmProfileTable::Btc && pm_profile_table(chip(Family::Cayman)) == PmProfileTable::Btc);
  CHECK(pm_profile_table(chip(Family::Sumo)) == PmProfileTable::Sumo && pm_profile_table(chip(Family::Palm)) == PmProfileTable::Sumo &&
        pm_profile_table(chip(Family::Aruba)) == PmProfileTable::Sumo && pm_profile_table(chip(Family::Tahiti)) == PmProfileTable::Sumo &&
        pm_profile_table(chip(Family::Kaveri)) == PmProfileTable::Sumo);
  const std::vector<PmPowerState> s = states({T::Default, T::Battery, T::Performance, T::Battery, T::Performance});
  const ArrayView<const PmPowerState> v(s.data(), s.size());
  CHECK(pm_state_of_type(v, T::Battery, 0, 0) == 1 && pm_state_of_type(v, T::Battery, 1, 0) == 3 &&
        pm_state_of_type(v, T::Battery, 2, 0) == 0 && pm_state_of_type(v, T::Performance, 1, 0) == 4 &&
        pm_state_of_type(v, T::Other, 0, 4) == 4);
}

void legacy_rows() {
  PmProfiles p;
  const std::vector<PmPowerState> s = states({T::Default, T::Battery, T::Performance}, 1);
  CHECK(init(chip(Family::R300), s, 2, &p));
  CHECK(is(p[I::Default], 2, 2) && is(p[I::LowSh], 0, 0) && is(p[I::MidSh], 0, 0) && is(p[I::HighSh], 2, 0) &&
        is(p[I::LowMh], 2, 0) && is(p[I::MidMh], 2, 0) && is(p[I::HighMh], 2, 0));
  CHECK(init(chip(Family::RV515), s, 2, &p));
  CHECK(is(p[I::Default], 2, 2) && is(p[I::LowSh], 0, 0) && is(p[I::MidSh], 1, 0) && is(p[I::HighSh], 2, 0) && is(p[I::HighMh], 2, 0));
  // RS780: by number of states.
  CHECK(init(chip(Family::RS780, flag::kIgp), states({T::Default, T::Performance}), 0, &p));
  CHECK(is(p[I::LowSh], 0, 0) && is(p[I::HighSh], 1, 0) && is(p[I::LowMh], 0, 0) && is(p[I::HighMh], 1, 0));
  CHECK(init(chip(Family::RS780, flag::kIgp), states({T::Default, T::Battery, T::Performance}), 0, &p));
  CHECK(is(p[I::LowSh], 1, 1) && is(p[I::MidSh], 1, 1) && is(p[I::HighSh], 2, 1) && is(p[I::MidMh], 1, 1) && is(p[I::HighMh], 2, 1));
  CHECK(init(chip(Family::RS880, flag::kIgp), states({T::Default, T::Battery, T::Battery, T::Performance}), 0, &p));
  CHECK(is(p[I::LowSh], 2, 2) && is(p[I::HighSh], 3, 2) && is(p[I::LowMh], 0, 2) && is(p[I::MidMh], 0, 2) && is(p[I::HighMh], 3, 2));
}

void r600_rows() {
  PmProfiles p;
  CHECK(init(chip(Family::R600), states({T::Default, T::Performance, T::Battery}), 0, &p));
  for (const PmProfileEntry& e : p.entries) CHECK(is(e, 0, 0));
  // Fewer than 4 states.
  CHECK(init(chip(Family::RV670), states({T::Default, T::Battery, T::Performance}), 0, &p));
  CHECK(is(p[I::Default], 0, 0, 2) && is(p[I::LowSh], 1, 1, 0) && is(p[I::MidSh], 1, 1, 1) && is(p[I::HighSh], 1, 1, 2) &&
        is(p[I::LowMh], 2, 2, 0) && is(p[I::MidMh], 2, 2, 1) && is(p[I::HighMh], 2, 2, 2));
  // 4 or more: idx = P(0)/P(1) on desktop, B(0)/B(1) on mobility; high = P(0)/P(1).
  const std::vector<PmPowerState> s = states({T::Default, T::Battery, T::Performance, T::Battery, T::Performance});
  CHECK(init(chip(Family::RV770), s, 0, &p));
  CHECK(is(p[I::LowSh], 2, 2, 0) && is(p[I::MidSh], 2, 2, 1) && is(p[I::HighSh], 2, 2, 2) && is(p[I::LowMh], 4, 4, 0) &&
        is(p[I::MidMh], 4, 4, 1) && is(p[I::HighMh], 4, 4, 2));
  CHECK(init(chip(Family::RV770, flag::kPcie | flag::kMobility), s, 0, &p));
  CHECK(is(p[I::LowSh], 1, 1, 0) && is(p[I::MidSh], 1, 1, 1) && is(p[I::HighSh], 2, 2, 2) && is(p[I::LowMh], 3, 3, 0) &&
        is(p[I::HighMh], 4, 4, 2));
  // No battery state on a mobility chip: the default state.
  CHECK(init(chip(Family::Juniper, flag::kPcie | flag::kMobility), states({T::Performance, T::Default, T::Performance, T::Other}), 1, &p));
  CHECK(is(p[I::LowSh], 1, 1, 0) && is(p[I::HighSh], 0, 0, 2) && is(p[I::HighMh], 2, 2, 2));
}

void btc_sumo_rows() {
  PmProfiles p;
  CHECK(init(chip(Family::Turks, flag::kPcie | flag::kMobility), states({T::Default, T::Performance, T::Battery}), 0, &p));
  CHECK(is(p[I::Default], 0, 0, 2) && is(p[I::LowSh], 2, 2, 0) && is(p[I::MidSh], 2, 2, 1) && is(p[I::HighSh], 2, 2, 2) &&
        is(p[I::LowMh], 2, 2, 0) && is(p[I::MidMh], 2, 2, 1) && is(p[I::HighMh], 2, 2, 2));
  std::vector<PmPowerState> s = states({T::Default, T::Battery, T::Performance});
  s[2].clock_modes = 5;
  CHECK(init(chip(Family::Sumo, flag::kIgp), s, 0, &p));
  CHECK(is(p[I::Default], 0, 0) && is(p[I::LowSh], 2, 2) && is(p[I::MidSh], 2, 2) && is(p[I::HighSh], 2, 2, 4) &&
        is(p[I::LowMh], 2, 2) && is(p[I::HighMh], 2, 2, 4));
  CHECK(init(chip(Family::Kaveri, flag::kIgp | flag::kMobility), s, 0, &p));
  CHECK(is(p[I::LowSh], 1, 1) && is(p[I::HighSh], 2, 2, 4));
}

void fallbacks() {
  PmProfiles p;
  // RV6xx with two states: state 2 does not exist → the default; one clock mode → mode 0.
  CHECK(init(chip(Family::RV610), states({T::Default, T::Performance}, 1), 0, &p));
  CHECK(is(p[I::LowMh], 0, 0, 0) && is(p[I::HighSh], 1, 1, 0) && is(p[I::Default], 0, 0, 0));
  CHECK(init(chip(Family::RV610), states({T::Default, T::Performance}, 2), 0, &p) && is(p[I::HighSh], 1, 1, 1));
  // RS780 "other" with one state.
  CHECK(init(chip(Family::RS780, flag::kIgp), states({T::Default}), 0, &p) && is(p[I::HighSh], 0, 0));
  // No states, or the default outside them.
  CHECK(!init(chip(Family::RV610), {}, 0, &p) && !init(chip(Family::RV610), states({T::Default}), 1, &p));
}

void choice() {
  CHECK(pm_profile_index(PmProfileChoice::Auto, true, 1) == I::HighSh && pm_profile_index(PmProfileChoice::Auto, false, 1) == I::MidSh);
  CHECK(pm_profile_index(PmProfileChoice::Auto, true, 2) == I::HighMh && pm_profile_index(PmProfileChoice::Auto, false, 3) == I::MidMh);
  CHECK(pm_profile_index(PmProfileChoice::Low, true, 0) == I::LowSh && pm_profile_index(PmProfileChoice::Low, true, 2) == I::LowMh);
  CHECK(pm_profile_index(PmProfileChoice::Mid, false, 2) == I::MidMh && pm_profile_index(PmProfileChoice::High, false, 1) == I::HighSh);
  CHECK(pm_profile_index(PmProfileChoice::Default, false, 4) == I::Default);
  PmProfiles p;
  CHECK(init(chip(Family::RV515), states({T::Default, T::Battery, T::Performance}, 1), 2, &p));
  uint32_t state = 9, mode = 9;
  pm_profile_target(p, I::HighMh, 2, &state, &mode);
  CHECK(state == 2 && mode == 0);
  pm_profile_target(p, I::HighMh, 0, &state, &mode);   // displays off
  CHECK(state == 0 && mode == 0);
}

// 15.3: fan PWM in hwmon units.
void fan_pwm() {
  CHECK(fan_pwm_from_percent(0) == 0 && fan_pwm_from_percent(100) == 255 && fan_pwm_from_percent(50) == 127);
  CHECK(fan_pwm_from_percent(250) == 255);
  uint32_t percent = 77;
  CHECK(fan_percent_from_pwm(255, &percent) && percent == 100);
  CHECK(fan_percent_from_pwm(128, &percent) && percent == 50);
  CHECK(fan_percent_from_pwm(0, &percent) && percent == 0);
  percent = 77;
  CHECK(!fan_percent_from_pwm(256, &percent) && percent == 77);
  CHECK(!fan_percent_from_pwm(0xffffffffu, &percent) && percent == 77);
}

}  // namespace

int main() {
  tables();
  legacy_rows();
  r600_rows();
  btc_sumo_rows();
  fallbacks();
  choice();
  fan_pwm();
  if (g_failed != 0) {
    printf("AmdRadeonPmProfileTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonPmProfileTest: all passed\n");
  return 0;
}
