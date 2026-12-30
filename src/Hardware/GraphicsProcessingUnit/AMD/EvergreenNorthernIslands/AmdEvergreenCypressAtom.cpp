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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCypressAtom.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenBtcDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomSpreadSpectrum.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomVoltage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomParams.hpp"

namespace hardware::amd_evergreen {

using amd_radeon::AtomCall;

// ---------------------------------------------------------------------------------------------------------------------------------
// ATOM command tables.

bool AmdEvergreenCypressAtom::dividers(uint32_t type, uint32_t clock, bool strobe_mode, CyDividers* out) {
  *out = CyDividers();
  // A clock of 0 is passed on: the Cayman SPLL table (15.7.2) starts at sclk 0 x 512 and asks the table for its dividers.
  if (clock > cy_atom::kClockMask) [[unlikely]] {
    last_ = AtomCall::BadArgument;
    return false;
  }
  uint8_t frev = 0, crev = 0;
  if (!runner_.table_revision(amd_radeon::atom::cmd::kComputeMemoryEnginePLL, &frev, &crev)) [[unlikely]] {
    last_ = AtomCall::NoTable;
    return false;
  }
  // The Evergreen and BTC BIOSes carry crev 2, 3 or 5 here; all three take the V3 (engine) / V5 (memory) argument form.
  if (crev != 2 && crev != 3 && crev != 5) [[unlikely]] {
    last_ = AtomCall::UnknownRevision;
    return false;
  }
  amd_radeon::AtomArgs args(cy_atom::kPllArgsBytes);
  args.put32(0, (type << 24) | clock);
  if (type == cy_atom::kMemoryPllParam && strobe_mode) args.put8(cy_atom::kPllFlags, cy_atom::kInputStrobeModeEn);
  last_ = runner_.run(amd_radeon::atom::cmd::kComputeMemoryEnginePLL, args);
  if (last_ != AtomCall::Ok) [[unlikely]] return false;
  const uint32_t flags = args.get8(cy_atom::kPllFlags);
  out->frac_fb_div = args.get16(0);
  out->whole_fb_div = args.get16(2);
  out->ref_div = args.get8(cy_atom::kPllRefDiv);
  out->post_div = args.get8(cy_atom::kPllPostDiv);
  out->enable_post_div = (flags & cy_atom::kFlagPostDivEn) != 0;
  out->enable_dithen = (flags & cy_atom::kFlagFractionDisable) == 0;
  out->vco_mode = (flags & cy_atom::kFlagMpllVcoMode) != 0;
  return true;
}

bool AmdEvergreenCypressAtom::engine_dividers(uint32_t sclk_10khz, CyDividers* out) {
  return dividers(cy_atom::kEnginePllParam, sclk_10khz, false, out);
}

bool AmdEvergreenCypressAtom::memory_dividers(uint32_t mclk_10khz, bool strobe_mode, CyDividers* out) {
  return dividers(cy_atom::kMemoryPllParam, mclk_10khz, strobe_mode, out);
}

bool AmdEvergreenCypressAtom::spread(amd_atom::AtomSsClock id, uint32_t vco, CySpread* out) {
  bool found = false;
  amd_atom::AtomSpreadSpectrum ss;
  if (amd_atom::find_internal_ss(image_, id, vco, capability_, &found, &ss) != amd_atom::AtomError::None || !found) return false;
  if (ss.percentage == 0 || ss.percentage_divider == 0 || ss.rate == 0) return false;   // an entry that spreads nothing
  out->percentage = uint32_t{ss.percentage} * 100 / ss.percentage_divider;   // 0.01 %
  out->rate = ss.rate;
  return true;
}

bool AmdEvergreenCypressAtom::engine_spread(uint32_t vco_10khz, CySpread* out) {
  return spread(amd_atom::AtomSsClock::Engine, vco_10khz, out);
}

bool AmdEvergreenCypressAtom::memory_spread(uint32_t vco_10khz, CySpread* out) {
  return spread(amd_atom::AtomSsClock::Memory, vco_10khz, out);
}

bool AmdEvergreenCypressAtom::set_engine_dram_timings(uint32_t sclk_10khz, uint32_t mclk_10khz) {
  amd_radeon::AtomArgs args(cy_atom::kDynamicMemoryArgsBytes);
  args.put32(0, (sclk_10khz & cy_atom::kClockMask) | (cy_atom::kEnginePllParam << 24));
  if (mclk_10khz != 0) args.put32(4, mclk_10khz & cy_atom::kClockMask);
  last_ = runner_.run(amd_radeon::atom::cmd::kDynamicMemorySettings, args);
  return last_ == AtomCall::Ok;
}

bool AmdEvergreenCypressAtom::set_ac_timing(uint32_t mclk_10khz) {
  amd_radeon::AtomArgs args(cy_atom::kDynamicMemoryArgsBytes);
  args.put32(0, (mclk_10khz & cy_atom::kClockMask) | (cy_atom::kMemoryPllParam << 24));
  last_ = runner_.run(amd_radeon::atom::cmd::kDynamicMemorySettings, args);
  return last_ == AtomCall::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// VRAM_Info 1.4.

const char* cy_vram_status_name(CyVramStatus status) {
  switch (status) {
    case CyVramStatus::Ok: return "ok";
    case CyVramStatus::NoTable: return "no VRAM_Info";
    case CyVramStatus::BadRevision: return "VRAM_Info is not 1.4";
    case CyVramStatus::BadModule: return "no such memory module";
    case CyVramStatus::Malformed: return "VRAM_Info malformed";
  }
  return "?";
}

CyVramStatus cy_read_vram_module(const amd_atom::AmdAtomImage& image, uint32_t module_index, bool gddr5, CyVramModule* out) {
  *out = CyVramModule();
  const amd_atom::AtomTable table = image.data_table(amd_atom::data::kVRAM_Info);
  if (!table.present()) [[unlikely]] return table.error == amd_atom::AtomError::TableMissing ? CyVramStatus::NoTable : CyVramStatus::Malformed;
  if (table.frev != 1 || table.crev != 4) [[unlikely]] return CyVramStatus::BadRevision;
  const uint32_t end = table.offset + table.size;   // present(): the declared size lies inside the image
  uint8_t count = 0;
  if (cy_atom::kVramModuleCount >= table.size || !image.u8(table.offset + cy_atom::kVramModuleCount, &count)) [[unlikely]] {
    return CyVramStatus::Malformed;
  }
  if (module_index >= count) [[unlikely]] return CyVramStatus::BadModule;
  uint32_t module = table.offset + cy_atom::kVramModules;
  uint16_t size = 0;
  for (uint32_t i = 0;; ++i) {
    if (module > end || end - module < cy_atom::kModuleSize + 2 || !image.u16(module + cy_atom::kModuleSize, &size)) [[unlikely]] {
      return CyVramStatus::Malformed;
    }
    if (size < cy_atom::kModuleTimings || size > end - module) [[unlikely]] return CyVramStatus::Malformed;
    if (i == module_index) break;
    module += size;
  }
  uint8_t type = 0;
  if (!image.u8(module + cy_atom::kModuleMemoryType, &type)) [[unlikely]] return CyVramStatus::Malformed;
  out->memory_type = type & cy_atom::kMemoryTypeMask;
  const uint32_t entry = gddr5 ? cy_atom::kTimingBytesGddr5 : cy_atom::kTimingBytes;
  const uint32_t entries = (size - cy_atom::kModuleTimings) / entry;
  if (entries > cy_dpm::kMaxMcRanges) [[unlikely]] return CyVramStatus::Malformed;
  for (uint32_t i = 0; i < entries; ++i) {
    uint32_t range = 0;
    if (!image.u32(module + cy_atom::kModuleTimings + i * entry, &range)) [[unlikely]] return CyVramStatus::Malformed;
    if (range == 0) break;   // the unused entries at the end
    out->ranges[out->range_count++] = range;
  }
  return CyVramStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The board and the states.

const char* cy_board_status_name(CyBoardStatus status) {
  switch (status) {
    case CyBoardStatus::Ok: return "ok";
    case CyBoardStatus::NoReference: return "no PLL reference clock";
    case CyBoardStatus::BadVoltage: return "voltage table unreadable";
    case CyBoardStatus::BadPowerTable: return "no PowerPlay states";
  }
  return "?";
}

namespace {

// A GPIO LUT voltage object: *control false when the board has none (that voltage is not GPIO-controlled).
bool gpio_voltage_table(const amd_atom::AmdAtomImage& image, uint8_t type, bool* control, CyVoltageTable* table) {
  *control = false;
  *table = CyVoltageTable();
  bool found = false;
  amd_atom::AtomVoltageObject object;
  const amd_atom::AtomError error = amd_atom::find_voltage_object(image, type, amd_atom::kVoltageObjGpioLut, &found, &object);
  if (error == amd_atom::AtomError::TableMissing) return true;   // no VoltageObjectInfo: nothing is GPIO-controlled
  if (error != amd_atom::AtomError::None) [[unlikely]] return false;
  if (!found) return true;
  amd_atom::AtomGpioVoltageLut lut;
  if (amd_atom::read_gpio_voltage_lut(image, object, &lut) != amd_atom::AtomError::None) [[unlikely]] return false;
  *control = true;
  table->mask_low = lut.gpio_mask;
  // The LUT holds at most 32 entries (read_gpio_voltage_lut refuses more), the size of the SMC table: nothing to trim.
  const uint32_t count = lut.count < cy_dpm::kMaxVoltageSteps ? lut.count : cy_dpm::kMaxVoltageSteps;
  for (uint32_t i = 0; i < count; ++i) {
    table->entries[i].mv = lut.entries[i].mv;
    table->entries[i].smio_low = lut.entries[i].gpio_pattern;
  }
  cy_trim_voltage_table(table, count);
  return true;
}

bool level_voltage(uint16_t raw, uint16_t max_vddc, uint16_t* mv) {
  if (!voltage_is_flag(raw)) {
    *mv = raw;
    return true;
  }
  if (raw != cy_atom::kMaxVddcFlag || max_vddc == 0) [[unlikely]] return false;
  *mv = max_vddc;
  return true;
}

}  // namespace

CyBoardStatus cy_board_from_bios(const amd_atom::AmdAtomImage& image, const CyBiosInputs& inputs, const PowerStateTable& table, CyBoard* board) {
  *board = CyBoard();
  if (inputs.spll_reference_10khz == 0 || inputs.mpll_reference_10khz == 0) [[unlikely]] return CyBoardStatus::NoReference;
  if (table.source != PowerTableSource::PowerPlay) [[unlikely]] return CyBoardStatus::BadPowerTable;
  board->spll_reference_10khz = inputs.spll_reference_10khz;
  board->mpll_reference_10khz = inputs.mpll_reference_10khz;
  if (!gpio_voltage_table(image, amd_atom::kVoltageTypeVddc, &board->vddc_control, &board->vddc)) [[unlikely]] {
    return CyBoardStatus::BadVoltage;
  }
  if (!gpio_voltage_table(image, amd_atom::kVoltageTypeVddci, &board->vddci_control, &board->vddci)) [[unlikely]] {
    return CyBoardStatus::BadVoltage;
  }
  CyVoltageTable mvdd;
  if (!gpio_voltage_table(image, amd_atom::kVoltageTypeMvddc, &board->mvdd_control, &mvdd)) [[unlikely]] return CyBoardStatus::BadVoltage;
  // Internal spread spectrum: any engine / memory entry (the lookup with clock 0 takes the first one).
  bool found = false;
  amd_atom::AtomSpreadSpectrum ss;
  board->engine_ss = amd_atom::find_internal_ss(image, amd_atom::AtomSsClock::Engine, 0, inputs.firmware_capability, &found, &ss) ==
                         amd_atom::AtomError::None &&
                     found;
  found = false;
  board->memory_ss = amd_atom::find_internal_ss(image, amd_atom::AtomSsClock::Memory, 0, inputs.firmware_capability, &found, &ss) ==
                         amd_atom::AtomError::None &&
                     found;
  // The memory module: type for the MVDD split, the ranges for dynamic AC timing. A table that does not read leaves both unset.
  CyVramModule module;
  if (cy_read_vram_module(image, cy_memory_module_index(inputs.bios_scratch4), inputs.gddr5, &module) == CyVramStatus::Ok) {
    board->memory_info = true;
    board->memory_type = module.memory_type;
    board->mclk_range_count = module.range_count;
    for (uint32_t i = 0; i < module.range_count; ++i) board->mclk_ranges[i] = module.ranges[i];
  }
  board->platform_caps = table.platform_caps;
  board->voltage_response_us = table.voltage_time_us;
  board->backbias_response_us = table.backbias_time_us;
  board->thermal_controller = table.thermal_controller;
  // The ACPI state and the VDDC range of every level.
  uint16_t min_vddc = 0xFFFF, max_vddc = 0;
  const uint32_t states = table.count < power_state::kMaxStates ? table.count : power_state::kMaxStates;
  for (uint32_t s = 0; s < states; ++s) {
    const PowerState& state = table.states[s];
    const uint32_t modes = state.mode_count < power_state::kMaxModes ? state.mode_count : power_state::kMaxModes;
    for (uint32_t m = 0; m < modes; ++m) {
      uint16_t vddc = 0;
      if (!level_voltage(state.modes[m].vddc, inputs.max_vddc_mv, &vddc) || vddc == 0) continue;
      min_vddc = vddc < min_vddc ? vddc : min_vddc;
      max_vddc = vddc > max_vddc ? vddc : max_vddc;
    }
    if ((state.classification & power_state::kClassAcpi) != 0 && modes > 0) {
      uint16_t vddc = 0, vddci = 0;
      if (level_voltage(state.modes[0].vddc, inputs.max_vddc_mv, &vddc)) board->acpi_vddc = vddc;
      if (level_voltage(state.modes[0].vddci, inputs.max_vddc_mv, &vddci)) board->acpi_vddci = vddci;
      board->acpi_pcie_gen2 = (state.modes[0].flags & power_state::kFlagPcieGen2) != 0;
    }
  }
  board->min_vddc = max_vddc == 0 ? 0 : min_vddc;
  board->max_vddc = max_vddc;
  return CyBoardStatus::Ok;
}

bool cy_state_from_power_state(const PowerState& state, uint16_t max_vddc_mv, CyState* out) {
  *out = CyState();
  const uint32_t modes = state.mode_count < power_state::kMaxModes ? state.mode_count : power_state::kMaxModes;
  if (modes == 0) [[unlikely]] return false;
  for (uint32_t i = 0; i < cy_dpm::kLevels; ++i) {
    const PowerClockMode& mode = state.modes[i < modes ? i : modes - 1];
    CyLevel& level = out->levels[i];
    level.sclk_10khz = mode.sclk_10khz;
    level.mclk_10khz = mode.mclk_10khz;
    level.flags = mode.flags;
    if (!level_voltage(mode.vddc, max_vddc_mv, &level.vddc) || !level_voltage(mode.vddci, max_vddc_mv, &level.vddci)) [[unlikely]] {
      return false;
    }
  }
  out->disallow_on_dc = (state.caps & power_state::kCapsDisallowOnDc) != 0;
  out->vclk_10khz = state.vclk_10khz;
  out->dclk_10khz = state.dclk_10khz;
  out->uvd = btc_is_uvd_state(state.classification, state.classification2);
  return true;
}

}  // namespace hardware::amd_evergreen
