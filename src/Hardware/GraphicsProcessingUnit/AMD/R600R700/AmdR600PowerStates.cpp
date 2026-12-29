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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600PowerStates.hpp"

namespace hardware::amd_r600 {

using amd_atom::AtomError;

namespace {

// Section 2: the UVD clocks a video state gets when the BIOS gives none (10 kHz).
inline constexpr uint32_t kRv6xxDefaultVclk = 40000, kRv6xxDefaultDclk = 30000;
inline constexpr uint32_t kDefaultVclk = 53300, kDefaultDclk = 40000;   // RS780 and R7xx
// Section 2: the placeholder for "the board's maximum VDDC", and the RV610/RV630 gen 2 voltage floor.
inline constexpr uint16_t kMaxVddcPlaceholder = 0xFF01;
inline constexpr uint16_t kGen2MinVddc = 1100;

AmdR600Rs780Voltage rs780_low(uint16_t code) {
  // Codes 1 low, 2 high, 3 variable (low to high); 0 and the rest unknown.
  switch (code) {
    case 1: return AmdR600Rs780Voltage::Low;
    case 2: return AmdR600Rs780Voltage::High;
    case 3: return AmdR600Rs780Voltage::Low;
    default: return AmdR600Rs780Voltage::Unknown;
  }
}
AmdR600Rs780Voltage rs780_high(uint16_t code) {
  switch (code) {
    case 1: return AmdR600Rs780Voltage::Low;
    case 2: return AmdR600Rs780Voltage::High;
    case 3: return AmdR600Rs780Voltage::High;
    default: return AmdR600Rs780Voltage::Unknown;
  }
}

}  // namespace

AmdR600DpmEngine dpm_engine(const AmdR600Chip& chip) {
  if (chip.is(Family::R600)) return AmdR600DpmEngine::None;
  if (chip.is(Family::RS780) || chip.is(Family::RS880)) return AmdR600DpmEngine::Rs780;
  return chip.r7xx() ? AmdR600DpmEngine::Rv770 : AmdR600DpmEngine::Rv6xx;
}

void AmdR600PowerTable::clear() {
  states_.clear();
  engine_ = AmdR600DpmEngine::None;
  boot_index_ = uvd_index_ = 0;
  has_uvd_ = has_acpi_ = acpi_pcie_gen2_ = false;
  acpi_vddc_ = min_vddc_ = max_vddc_ = 0;
  platform_caps_ = voltage_response_us_ = backbias_response_us_ = 0;
}

void AmdR600PowerTable::apply_level(const AmdR600Chip& chip, const amd_atom::AtomPplibClockInfo& info, const AmdR600PowerInputs& inputs,
                                    AmdR600PowerState& s, uint32_t level) {
  AmdR600PowerLevel& pl = s.levels[level];
  pl.sclk = info.sclk_10khz;
  pl.mclk = info.mclk_10khz;
  pl.vddc = info.vddc;
  pl.flags = info.flags;
  // The fix-ups of section 2, in the document's order.
  if (pl.vddc == kMaxVddcPlaceholder && inputs.max_vddc != 0) pl.vddc = inputs.max_vddc;
  if ((chip.is(Family::RV610) || chip.is(Family::RV630)) && (pl.flags & dpm_flags::kPcieGen2) != 0 && pl.vddc < kGen2MinVddc) {
    pl.flags &= ~dpm_flags::kPcieGen2;
  }
  const bool r7xx = engine_ == AmdR600DpmEngine::Rv770;
  if (s.boot()) {
    pl.sclk = inputs.default_sclk;
    pl.mclk = inputs.default_mclk;
    if (r7xx) pl.vddc = inputs.default_vddc;
  }
  if (!r7xx) return;
  if (s.acpi()) {
    has_acpi_ = true;
    acpi_vddc_ = pl.vddc;
    acpi_pcie_gen2_ = (pl.flags & dpm_flags::kPcieGen2) != 0;
  }
  const bool first = states_.empty() && level == 0;
  min_vddc_ = first || pl.vddc < min_vddc_ ? pl.vddc : min_vddc_;
  max_vddc_ = first || pl.vddc > max_vddc_ ? pl.vddc : max_vddc_;
}

void AmdR600PowerTable::apply_rs780(const amd_atom::AtomPplibClockInfo& info, const AmdR600PowerInputs& inputs, AmdR600PowerState& s) {
  s.sclk_low = info.sclk_10khz;
  s.sclk_high = info.sclk_high_10khz;
  s.rs780_flags = info.flags;
  s.min_voltage = rs780_low(info.vddc);
  s.max_voltage = rs780_high(info.vddc);
  if (s.boot()) {
    s.sclk_low = s.sclk_high = inputs.default_sclk;
    s.min_voltage = s.max_voltage = AmdR600Rs780Voltage::High;
  }
}

AmdR600PowerStatus AmdR600PowerTable::parse(const AmdR600Chip& chip, const amd_atom::AmdAtomPowerPlay& powerplay, const AmdR600PowerInputs& inputs) {
  clear();
  atom_error_ = AtomError::None;
  const AmdR600DpmEngine engine = dpm_engine(chip);
  if (engine == AmdR600DpmEngine::None) [[unlikely]] return AmdR600PowerStatus::NoDpm;
  engine_ = engine;
  const amd_atom::AtomPplibClockKind kind =
      engine == AmdR600DpmEngine::Rs780 ? amd_atom::AtomPplibClockKind::Rs780 : amd_atom::AtomPplibClockKind::R600;

  const uint32_t total = powerplay.state_count();
  const auto fail = [this](AmdR600PowerStatus status, AtomError error = AtomError::None) {
    clear();
    atom_error_ = error;
    return status;
  };
  if (total == 0) [[unlikely]] return fail(AmdR600PowerStatus::NoStates);
  if (!states_.reserve(total)) [[unlikely]] return fail(AmdR600PowerStatus::OutOfMemory);

  bool have_boot = false;
  for (uint32_t i = 0; i < total; ++i) {
    amd_atom::AtomPplibState entry;
    if (const AtomError e = powerplay.state(i, &entry); e != AtomError::None) [[unlikely]] return fail(AmdR600PowerStatus::TableError, e);
    amd_atom::AtomPplibNonClockInfo nc;
    if (const AtomError e = powerplay.non_clock_info(entry.non_clock_index, &nc); e != AtomError::None) [[unlikely]] {
      return fail(AmdR600PowerStatus::TableError, e);
    }
    if (entry.level_count == 0) [[unlikely]] return fail(AmdR600PowerStatus::EmptyState);

    AmdR600PowerState s;
    s.caps = nc.caps;
    s.classification = nc.classification;
    s.classification2 = nc.classification2;
    s.vclk = nc.vclk;
    s.dclk = nc.dclk;
    if (s.uses_uvd() && (s.vclk == 0 || s.dclk == 0)) {
      const bool rv6xx = engine == AmdR600DpmEngine::Rv6xx;
      s.vclk = rv6xx ? kRv6xxDefaultVclk : kDefaultVclk;
      s.dclk = rv6xx ? kRv6xxDefaultDclk : kDefaultDclk;
    }

    // RS780 reads one clock entry, the other engines up to three.
    const uint32_t wanted = engine == AmdR600DpmEngine::Rs780 ? 1 : kDpmLevels;
    const uint32_t levels = entry.level_count < wanted ? entry.level_count : wanted;
    for (uint32_t l = 0; l < levels; ++l) {
      amd_atom::AtomPplibClockInfo info;
      if (const AtomError e = powerplay.clock_info(entry.clock_indices[l], kind, &info); e != AtomError::None) [[unlikely]] {
        return fail(AmdR600PowerStatus::TableError, e);
      }
      if (engine == AmdR600DpmEngine::Rs780) {
        apply_rs780(info, inputs, s);
      } else {
        apply_level(chip, info, inputs, s, l);
      }
    }
    s.level_count = static_cast<uint8_t>(levels);

    const uint32_t index = count();
    if (s.boot()) {
      boot_index_ = index;
      have_boot = true;
    }
    if (s.uvd_state()) {
      uvd_index_ = index;
      has_uvd_ = true;
    }
    if (!states_.push_back(s)) [[unlikely]] return fail(AmdR600PowerStatus::OutOfMemory);
  }
  if (!have_boot) [[unlikely]] return fail(AmdR600PowerStatus::NoBootState);

  const amd_atom::AtomPplibHeader& h = powerplay.header();
  platform_caps_ = h.platform_caps;
  backbias_response_us_ = h.backbias_time != 0 ? h.backbias_time : kDpmDefaultResponseUs;
  voltage_response_us_ = h.voltage_time != 0 ? h.voltage_time : kDpmDefaultResponseUs;
  return AmdR600PowerStatus::Ok;
}

}  // namespace hardware::amd_r600
