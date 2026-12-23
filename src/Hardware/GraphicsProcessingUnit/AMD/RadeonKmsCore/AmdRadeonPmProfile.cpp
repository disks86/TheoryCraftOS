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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPmProfile.hpp"

namespace hardware::amd_radeon {

namespace {

PmProfileEntry pair(uint32_t on_state, uint32_t off_state, uint32_t on_mode = 0, uint32_t off_mode = 0) {
  PmProfileEntry e;
  e.on_state = on_state, e.off_state = off_state, e.on_mode = on_mode, e.off_mode = off_mode;
  return e;
}

void fill(PmProfiles* p, const PmProfileEntry (&rows)[kPmProfileCount]) {
  for (uint32_t i = 0; i < kPmProfileCount; ++i) p->entries[i] = rows[i];
}

}  // namespace

PmProfileTable pm_profile_table(const AmdRadeonChip& chip) {
  if (chip.is(Family::RS400) || chip.is(Family::RS480) || chip.before(Family::R420)) return PmProfileTable::R100;
  if (chip.before(Family::R600)) return PmProfileTable::R420;
  if (chip.is(Family::RS780) || chip.is(Family::RS880)) return PmProfileTable::Rs780;
  if (chip.is(Family::Palm) || chip.is(Family::Sumo) || chip.is(Family::Sumo2) || chip.at_least(Family::Aruba)) {
    return PmProfileTable::Sumo;
  }
  if (chip.at_least(Family::Barts)) return PmProfileTable::Btc;   // Barts, Turks, Caicos, Cayman
  return PmProfileTable::R600;                                     // R600, RV6xx, RV770 class, Evergreen
}

uint32_t pm_state_of_type(ArrayView<const PmPowerState> states, PmStateType type, uint32_t instance, uint32_t default_state) {
  uint32_t seen = 0;
  for (uint32_t i = 0; i < states.size(); ++i) {
    if (states[i].type != type) continue;
    if (seen == instance) return i;
    ++seen;
  }
  return default_state;
}

bool pm_init_profiles(const AmdRadeonChip& chip, ArrayView<const PmPowerState> states, uint32_t default_state, PmProfiles* out) {
  const uint32_t count = static_cast<uint32_t>(states.size());
  if (count == 0 || default_state >= count) [[unlikely]] return false;
  const uint32_t d = default_state;
  const bool mobility = chip.mobility();
  const PmStateType kind = mobility ? PmStateType::Battery : PmStateType::Performance;
  const uint32_t idx = pm_state_of_type(states, kind, 0, d), idx1 = pm_state_of_type(states, kind, 1, d);
  const uint32_t p0 = pm_state_of_type(states, PmStateType::Performance, 0, d);
  const uint32_t p1 = pm_state_of_type(states, PmStateType::Performance, 1, d);
  PmProfiles p;
  switch (pm_profile_table(chip)) {
    case PmProfileTable::R100: {
      const PmProfileEntry rows[kPmProfileCount] = {pair(d, d), pair(0, 0), pair(0, 0), pair(d, 0), pair(d, 0), pair(d, 0), pair(d, 0)};
      fill(&p, rows);
      break;
    }
    case PmProfileTable::R420: {
      const PmProfileEntry rows[kPmProfileCount] = {pair(d, d), pair(0, 0), pair(1, 0), pair(d, 0), pair(d, 0), pair(d, 0), pair(d, 0)};
      fill(&p, rows);
      break;
    }
    case PmProfileTable::Rs780: {
      if (count == 2) {
        const PmProfileEntry rows[kPmProfileCount] = {pair(d, d), pair(0, 0), pair(0, 0), pair(1, 0), pair(0, 0), pair(0, 0), pair(1, 0)};
        fill(&p, rows);
      } else if (count == 3) {
        const PmProfileEntry rows[kPmProfileCount] = {pair(d, d), pair(1, 1), pair(1, 1), pair(2, 1), pair(1, 1), pair(1, 1), pair(2, 1)};
        fill(&p, rows);
      } else {
        const PmProfileEntry rows[kPmProfileCount] = {pair(d, d), pair(2, 2), pair(2, 2), pair(3, 2), pair(0, 2), pair(0, 2), pair(3, 2)};
        fill(&p, rows);
      }
      break;
    }
    case PmProfileTable::R600: {
      if (chip.is(Family::R600)) {
        const PmProfileEntry rows[kPmProfileCount] = {pair(d, d), pair(d, d), pair(d, d), pair(d, d), pair(d, d), pair(d, d), pair(d, d)};
        fill(&p, rows);
      } else if (count < 4) {
        const PmProfileEntry rows[kPmProfileCount] = {pair(d, d, 2), pair(1, 1, 0), pair(1, 1, 1), pair(1, 1, 2),
                                                      pair(2, 2, 0), pair(2, 2, 1), pair(2, 2, 2)};
        fill(&p, rows);
      } else {
        const PmProfileEntry rows[kPmProfileCount] = {pair(d, d, 2), pair(idx, idx, 0), pair(idx, idx, 1), pair(p0, p0, 2),
                                                      pair(idx1, idx1, 0), pair(idx1, idx1, 1), pair(p1, p1, 2)};
        fill(&p, rows);
      }
      break;
    }
    case PmProfileTable::Btc: {
      const PmProfileEntry rows[kPmProfileCount] = {pair(d, d, 2), pair(idx, idx, 0), pair(idx, idx, 1), pair(idx, idx, 2),
                                                    pair(idx, idx, 0), pair(idx, idx, 1), pair(idx, idx, 2)};
      fill(&p, rows);
      break;
    }
    case PmProfileTable::Sumo: {
      const uint32_t modes = p0 < count ? states[p0].clock_modes : 0;
      const uint32_t last = modes == 0 ? 0 : modes - 1;
      const PmProfileEntry rows[kPmProfileCount] = {pair(d, d), pair(idx, idx), pair(idx, idx), pair(p0, p0, last),
                                                    pair(idx, idx), pair(idx, idx), pair(p0, p0, last)};
      fill(&p, rows);
      break;
    }
  }
  // A table may name a state or clock mode this BIOS does not have (an RV6xx table with fewer than three states, a state with one
  // clock mode): the state falls back to the default one and the mode to the state's last, so nothing outside the BIOS table is used.
  for (PmProfileEntry& e : p.entries) {
    e.on_state = e.on_state < count ? e.on_state : d;
    e.off_state = e.off_state < count ? e.off_state : d;
    const uint32_t on_modes = states[e.on_state].clock_modes, off_modes = states[e.off_state].clock_modes;
    const uint32_t on_last = on_modes == 0 ? 0 : on_modes - 1, off_last = off_modes == 0 ? 0 : off_modes - 1;
    e.on_mode = e.on_mode < on_last ? e.on_mode : on_last;
    e.off_mode = e.off_mode < off_last ? e.off_mode : off_last;
  }
  *out = p;
  return true;
}

PmProfileIndex pm_profile_index(PmProfileChoice choice, bool on_ac, uint32_t active_crtcs) {
  const bool single = active_crtcs <= 1;
  switch (choice) {
    case PmProfileChoice::Default: return PmProfileIndex::Default;
    case PmProfileChoice::Low: return single ? PmProfileIndex::LowSh : PmProfileIndex::LowMh;
    case PmProfileChoice::Mid: return single ? PmProfileIndex::MidSh : PmProfileIndex::MidMh;
    case PmProfileChoice::High: return single ? PmProfileIndex::HighSh : PmProfileIndex::HighMh;
    case PmProfileChoice::Auto:
      if (on_ac) return single ? PmProfileIndex::HighSh : PmProfileIndex::HighMh;
      return single ? PmProfileIndex::MidSh : PmProfileIndex::MidMh;
  }
  return PmProfileIndex::Default;
}

void pm_profile_target(const PmProfiles& profiles, PmProfileIndex index, uint32_t active_crtcs, uint32_t* state, uint32_t* mode) {
  const PmProfileEntry& e = profiles[index];
  const bool on = active_crtcs > 0;
  *state = on ? e.on_state : e.off_state;
  *mode = on ? e.on_mode : e.off_mode;
}

uint32_t fan_pwm_from_percent(uint32_t percent) {
  const uint32_t clamped = percent < 100 ? percent : 100;
  return clamped * 255 / 100;
}

bool fan_percent_from_pwm(uint32_t pwm, uint32_t* percent) {
  if (pwm > 255) [[unlikely]] return false;
  *percent = pwm * 100 / 255;
  return true;
}

}  // namespace hardware::amd_radeon
