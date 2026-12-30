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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPowerStates.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerPlay.hpp"

namespace hardware::amd_evergreen {
namespace {

using amd_atom::AtomError;
using amd_radeon::PmStateType;

// The PPLib classification as a profile-table type: the UI class (battery, performance; balanced and none are "other", none with the
// 3D-performance class bit is performance) and the boot flag, which makes the state the default one.
PmStateType state_type(uint16_t classification) {
  if ((classification & power_state::kClassBoot) != 0) return PmStateType::Default;
  switch (classification & power_state::kClassUiMask) {
    case power_state::kClassUiBattery: return PmStateType::Battery;
    case power_state::kClassUiPerformance: return PmStateType::Performance;
    case 0: return (classification & power_state::kClass3dPerformance) != 0 ? PmStateType::Performance : PmStateType::Other;
    default: return PmStateType::Other;
  }
}

// The fallback of AtomBios.md 15.4: one default state with the FirmwareInfo clocks, no voltage control.
void fallback(PowerStateTable* out, const PowerDefaults& defaults) {
  out->count = 1;
  out->default_state = 0;
  PowerState& s = out->states[0];
  s = PowerState();
  s.type = PmStateType::Default;
  s.boot = true;
  s.mode_count = 1;
  s.modes[0].sclk_10khz = defaults.sclk_10khz;
  s.modes[0].mclk_10khz = defaults.mclk_10khz;
}

// One clock mode of a PPLib state; false for a mode the profile method cannot use (AtomBios.md 15.4 rule 1: a zero engine clock, or on a
// discrete chip a zero memory clock).
bool read_mode(const amd_atom::AmdAtomPowerPlay& table, const AmdEvergreenChip& chip, uint8_t index, const PowerDefaults& defaults,
               PowerClockMode* mode) {
  amd_atom::AtomPplibClockInfo info;
  const amd_atom::AtomPplibClockKind kind = chip.igp() ? amd_atom::AtomPplibClockKind::Sumo : amd_atom::AtomPplibClockKind::Evergreen;
  if (table.clock_info(index, kind, &info) != AtomError::None) [[unlikely]] return false;
  mode->sclk_10khz = info.sclk_10khz;
  mode->flags = info.flags;
  if (chip.igp()) {
    // The Sumo layout has no memory clock and a voltage index rather than millivolts: the IGP's memory clock is not the GPU's to change,
    // and its voltage follows the engine clock in the SMU, so the profile method programs neither.
    mode->mclk_10khz = defaults.mclk_10khz;
    mode->vddc_index = info.vddc_index;   // the Sumo DPM programs these (15.7.3)
    mode->tdp_limit = info.tdp_limit;
    return mode->sclk_10khz != 0;
  }
  mode->mclk_10khz = info.mclk_10khz;
  mode->vddc = info.vddc;
  mode->vddci = info.vddci;
  return mode->sclk_10khz != 0 && mode->mclk_10khz != 0;
}

}  // namespace

const char* power_table_source_name(PowerTableSource source) {
  switch (source) {
    case PowerTableSource::PowerPlay: return "PowerPlay table";
    case PowerTableSource::FirmwareDefault: return "FirmwareInfo default clocks";
    case PowerTableSource::Legacy: return "pre-PPLib table (FirmwareInfo default clocks used)";
    case PowerTableSource::Malformed: return "unreadable PowerPlay table (FirmwareInfo default clocks used)";
  }
  return "?";
}

uint32_t PowerStateTable::profile_states(ArrayView<amd_radeon::PmPowerState> out) const {
  uint32_t n = 0;
  for (uint32_t i = 0; i < count && n < out.size(); ++i, ++n) {
    out[n].type = states[i].type;
    out[n].clock_modes = states[i].mode_count;
  }
  return n;
}

PowerTableSource read_power_states(const amd_atom::AmdAtomImage& image, const AmdEvergreenChip& chip, const PowerDefaults& defaults,
                                   PowerStateTable* out) {
  *out = PowerStateTable();
  out->default_sclk_10khz = defaults.sclk_10khz;
  out->default_mclk_10khz = defaults.mclk_10khz;
  amd_atom::AmdAtomPowerPlay table;
  const AtomError opened = table.open(image);
  PowerTableSource source = PowerTableSource::PowerPlay;
  if (opened == AtomError::TableMissing) {
    source = PowerTableSource::FirmwareDefault;
  } else if (opened == AtomError::BadRevision) {
    const amd_atom::AtomTable raw = image.data_table(amd_atom::data::kPowerPlayInfo);
    source = raw.frev >= 1 && raw.frev <= 3 ? PowerTableSource::Legacy : PowerTableSource::Malformed;
  } else if (opened != AtomError::None) [[unlikely]] {
    source = PowerTableSource::Malformed;
  }
  bool boot_found = false;
  if (source == PowerTableSource::PowerPlay) {
    const amd_atom::AtomPplibHeader& header = table.header();
    out->platform_caps = header.platform_caps;
    out->voltage_time_us = header.voltage_time;
    out->backbias_time_us = header.backbias_time;
    out->thermal_controller = header.thermal.type;
    const uint32_t states = table.state_count();
    for (uint32_t i = 0; i < states; ++i) {
      amd_atom::AtomPplibState state;
      amd_atom::AtomPplibNonClockInfo info;
      if (table.state(i, &state) != AtomError::None || table.non_clock_info(state.non_clock_index, &info) != AtomError::None) [[unlikely]] {
        continue;   // an entry past the table: the others still count (AtomBios.md 15.4, every read checked)
      }
      if (out->count == power_state::kMaxStates) [[unlikely]] {
        ++out->dropped_states;
        continue;
      }
      PowerState& s = out->states[out->count];
      s = PowerState();
      for (uint32_t level = 0; level < state.level_count; ++level) {
        PowerClockMode mode;
        if (!read_mode(table, chip, state.clock_indices[level], defaults, &mode)) continue;
        if (s.mode_count == power_state::kMaxModes) [[unlikely]] {
          ++out->dropped_modes;
          continue;
        }
        s.modes[s.mode_count++] = mode;
      }
      if (s.mode_count == 0) continue;   // a state without a usable mode is not kept
      s.classification = info.classification;
      s.classification2 = info.classification2;
      s.type = state_type(info.classification);
      s.single_display_only = (info.caps & power_state::kCapsSingleDisplayOnly) != 0;
      s.caps = info.caps;
      s.vclk_10khz = info.vclk;
      s.dclk_10khz = info.dclk;
      s.boot = (info.classification & power_state::kClassBoot) != 0;
      if (s.boot && !boot_found) {
        boot_found = true;
        out->default_state = out->count;
        if (chip.has_mc_firmware()) {
          // Barts .. Cayman post without MC firmware: the boot state's first mode holds the defaults.
          out->default_sclk_10khz = s.modes[0].sclk_10khz;
          out->default_mclk_10khz = s.modes[0].mclk_10khz;
          out->default_vddc = s.modes[0].vddc;
          out->default_vddci = s.modes[0].vddci;
        } else {
          // Elsewhere the boot state runs at the FirmwareInfo default clocks.
          for (uint32_t m = 0; m < s.mode_count; ++m) {
            s.modes[m].sclk_10khz = defaults.sclk_10khz;
            s.modes[m].mclk_10khz = defaults.mclk_10khz;
          }
        }
      }
      ++out->count;
    }
    if (out->count == 0) source = PowerTableSource::FirmwareDefault;
  }
  if (source != PowerTableSource::PowerPlay) {
    fallback(out, defaults);
  } else if (!boot_found) {
    // No state is flagged as the boot state: the first one is the default (AtomBios.md 15.4: "the first state is usually the default").
    out->default_state = 0;
  }
  out->source = source;
  return source;
}

}  // namespace hardware::amd_evergreen
