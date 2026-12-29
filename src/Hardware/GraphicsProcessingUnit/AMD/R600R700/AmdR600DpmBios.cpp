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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600DpmBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomParams.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomSpreadSpectrum.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomVoltage.hpp"

namespace hardware::amd_r600 {

namespace {

using amd_atom::AtomError;

// SetVoltage modes (SET_ASIC_VOLTAGE_MODE_*).
inline constexpr uint8_t kModeSetVoltage = 0, kModeGetGpioValue = 1, kModeGetGpioMask = 2;

// Layout of ATOM_VOLTAGE_OBJECT / _V2 (AtomBios.DataTables.md): type, size, the 16-byte ATOM_VOLTAGE_CONTROL, then the formula.
inline constexpr uint32_t kObjectControl = 0x02, kObjectFormula = 0x12;
inline constexpr uint32_t kFormulaAdjustEntries = 0x08;   // ATOM_VOLTAGE_FORMULA.ucVIDAdjustEntries
inline constexpr uint32_t kFormulaV2Entries = 0x04;       // ATOM_VOLTAGE_FORMULA_V2.asVIDAdjustEntries
inline constexpr uint32_t kTableHeader = 4;

uint16_t le16(ConstByteView b, uint32_t at) { return static_cast<uint16_t>(b[at] | (b[at + 1] << 8)); }

}  // namespace

bool AmdR600VoltageObject::step(uint16_t* mv) const {
  *mv = 0;
  if (lut) [[unlikely]] return false;   // the lookup-table form gives no step
  *mv = (flag & 1) ? static_cast<uint16_t>((step_mv + 1) / 2) : step_mv;
  return *mv != 0;
}

bool AmdR600VoltageObject::range(uint16_t* min_mv, uint16_t* max_mv) const {
  *min_mv = *max_mv = 0;
  if (lut) {
    if (entry_count == 0) [[unlikely]] return false;
    *min_mv = entries[0].mv;
    *max_mv = entries[entry_count - 1].mv;
    return true;
  }
  const uint32_t steps = (flag & 1) ? entry_count / 2u : (entry_count == 0 ? 0u : entry_count - 1u);
  const uint32_t top = uint32_t{base_mv} + steps * step_mv;
  if (top > 0xFFFF) [[unlikely]] return false;
  *min_mv = base_mv;
  *max_mv = static_cast<uint16_t>(top);
  return true;
}

AmdR600VoltageTableStatus find_voltage_object(ConstByteView image, uint32_t table, uint8_t type, AmdR600VoltageObject* out) {
  *out = AmdR600VoltageObject();
  if (table > image.size() || image.size() - table < kTableHeader) [[unlikely]] return AmdR600VoltageTableStatus::Malformed;
  const uint32_t size = le16(image, table);
  const uint8_t frev = image[table + 2], crev = image[table + 3];
  if ((frev != 1 && frev != 2) || (crev != 1 && crev != 2)) [[unlikely]] return AmdR600VoltageTableStatus::BadRevision;
  if (size < kTableHeader || size > image.size() - table) [[unlikely]] return AmdR600VoltageTableStatus::Malformed;
  const ConstByteView t = image.subview(table, size);
  const bool v2 = crev == 2;
  // The fixed part of one object before its variable entries.
  const uint32_t fixed = kObjectFormula + (v2 ? kFormulaV2Entries : kFormulaAdjustEntries);
  uint32_t offset = kTableHeader;
  while (offset < size) {
    if (size - offset < fixed) [[unlikely]] return AmdR600VoltageTableStatus::Malformed;
    const uint8_t object_type = t[offset];
    const uint32_t formula = offset + kObjectFormula;
    const uint8_t count = v2 ? t[formula] : t[formula + 4];
    if (v2 && count > kMaxVoltageLutEntries) [[unlikely]] return AmdR600VoltageTableStatus::Malformed;
    const uint32_t length = fixed + (v2 ? 4u * count : count);
    if (size - offset < length) [[unlikely]] return AmdR600VoltageTableStatus::Malformed;
    if (object_type == type) {
      AmdR600VoltageObject o;
      o.type = object_type;
      o.control_id = t[offset + kObjectControl];
      o.lut = v2;
      o.entry_count = count;
      if (v2) {
        for (uint32_t i = 0; i < count; ++i) {
          const uint32_t e = formula + kFormulaV2Entries + 4 * i;
          o.entries[i].code = le16(t, e);
          o.entries[i].mv = le16(t, e + 2);
        }
      } else {
        o.base_mv = le16(t, formula);
        o.step_mv = le16(t, formula + 2);
        o.flag = t[formula + 5];
      }
      *out = o;
      return AmdR600VoltageTableStatus::Ok;
    }
    offset += length;
  }
  return AmdR600VoltageTableStatus::NotFound;
}

// ---------------------------------------------------------------------------------------------------------------------------------------

AmdR600MemoryType memory_type_from_code(uint8_t uc_memory_type) {
  // MC_MISC0__MEMORY_TYPE__* (AtomBios.Constants.md): the high nibble; a nibble without a listed type is Unknown.
  constexpr AmdR600MemoryType kTypes[16] = {
      AmdR600MemoryType::Unknown, AmdR600MemoryType::Gddr1,   AmdR600MemoryType::Ddr2,    AmdR600MemoryType::Gddr3,
      AmdR600MemoryType::Gddr4,   AmdR600MemoryType::Gddr5,   AmdR600MemoryType::Hbm,     AmdR600MemoryType::Unknown,
      AmdR600MemoryType::Unknown, AmdR600MemoryType::Unknown, AmdR600MemoryType::Unknown, AmdR600MemoryType::Ddr3,
      AmdR600MemoryType::Unknown, AmdR600MemoryType::Unknown, AmdR600MemoryType::Unknown, AmdR600MemoryType::Unknown,
  };
  return kTypes[uc_memory_type >> 4];
}

AmdR600VramInfoStatus find_memory_type(ConstByteView image, uint32_t table, uint8_t module_index, AmdR600MemoryType* out) {
  *out = AmdR600MemoryType::Unknown;
  constexpr uint32_t kModuleCount = 0x13, kModules = 0x14, kModuleSize = 0x04;
  constexpr uint32_t kTypeV3 = 0x18, kTypeV4 = 0x0B;   // asMemory (0x10) + ucMemoryType (0x08); ucMemoryType
  if (table > image.size() || image.size() - table < kModules) [[unlikely]] return AmdR600VramInfoStatus::Malformed;
  const uint32_t size = le16(image, table);
  const uint8_t frev = image[table + 2], crev = image[table + 3];
  if (frev != 1 || (crev != 3 && crev != 4)) [[unlikely]] return AmdR600VramInfoStatus::BadRevision;
  if (size < kModules || size > image.size() - table) [[unlikely]] return AmdR600VramInfoStatus::Malformed;
  const ConstByteView t = image.subview(table, size);
  if (module_index >= t[kModuleCount]) [[unlikely]] return AmdR600VramInfoStatus::NoModule;
  const uint32_t type_at = crev == 3 ? kTypeV3 : kTypeV4;
  uint32_t offset = kModules;
  for (uint32_t i = 0;; ++i) {
    // Every module walked must hold its size word and its type byte inside the table; a size that does not reach past the type byte
    // would make the walk stand still or read outside the module.
    if (size - offset < type_at + 1) [[unlikely]] return AmdR600VramInfoStatus::Malformed;
    const uint32_t module_size = le16(t, offset + kModuleSize);
    if (module_size < type_at + 1 || module_size > size - offset) [[unlikely]] return AmdR600VramInfoStatus::Malformed;
    if (i == module_index) {
      *out = memory_type_from_code(t[offset + type_at]);
      return AmdR600VramInfoStatus::Ok;
    }
    offset += module_size;
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------

bool AmdR600AtomDpmBios::engine_dividers(uint32_t sclk_10khz, AmdR600EngineDividers* out) {
  *out = AmdR600EngineDividers();
  amd_atom::AtomPllRequest request;
  request.clock = amd_atom::AtomPllClock::Engine;
  request.clock_10khz = sclk_10khz;
  amd_atom::AtomPllResult r;
  if (amd_atom::compute_pll(interpreter_, image_, request, &r) != AtomError::None) [[unlikely]] return false;
  out->ref_div = r.ref_div;
  out->fb_div = r.fb_div;
  out->post_div_high = r.post_div >> 4;
  out->post_div_low = r.post_div & 0xF;
  out->post_div_enabled = r.post_div_enabled();
  return true;
}

bool AmdR600AtomDpmBios::memory_dividers(uint32_t mclk_10khz, AmdR600MemoryDividers* out) {
  *out = AmdR600MemoryDividers();
  amd_atom::AtomPllRequest request;
  request.clock = amd_atom::AtomPllClock::Memory;
  request.clock_10khz = mclk_10khz;
  amd_atom::AtomPllResult r;
  if (amd_atom::compute_pll(interpreter_, image_, request, &r) != AtomError::None) [[unlikely]] return false;
  out->ref_div = r.ref_div;
  out->fb_div = r.fb_div;
  out->post_div = r.post_div;
  out->fb_div_frac = r.fb_div_frac;
  out->post_div_enabled = r.post_div_enabled();
  out->vco_mode = r.mpll_vco_mode();
  out->dithering = r.dithering();
  return true;
}

bool AmdR600AtomDpmBios::engine_dram_timings(uint32_t sclk_10khz, uint32_t mclk_10khz) {
  return amd_atom::dynamic_memory_settings_engine(interpreter_, image_, sclk_10khz, mclk_10khz) == AtomError::None;
}

bool AmdR600AtomDpmBios::set_engine_clock(uint32_t sclk_10khz) {
  return amd_atom::set_engine_clock(interpreter_, image_, sclk_10khz, 0) == AtomError::None;
}

bool AmdR600AtomDpmBios::set_memory_clock(uint32_t mclk_10khz) {
  return amd_atom::set_memory_clock(interpreter_, image_, mclk_10khz, 0) == AtomError::None;
}

AmdR600VoltageTableStatus AmdR600AtomDpmBios::legacy_object(AmdR600VoltageType type, AmdR600VoltageObject* out) const {
  *out = AmdR600VoltageObject();
  if (!image_.is_open()) [[unlikely]] return AmdR600VoltageTableStatus::NotFound;
  const amd_atom::AtomTable table = image_.data_table(amd_atom::data::kVoltageObjectInfo);
  if (!table.present()) return AmdR600VoltageTableStatus::NotFound;
  return find_voltage_object(image_.bytes(), table.offset, static_cast<uint8_t>(type), out);
}

bool AmdR600AtomDpmBios::voltage_is_gpio(AmdR600VoltageType type) {
  if (!image_.is_open()) [[unlikely]] return false;
  const amd_atom::AtomTable table = image_.data_table(amd_atom::data::kVoltageObjectInfo);
  if (!table.present()) return false;
  if (table.frev == 3) {
    // 3.1: a GPIO lookup-table object of the type.
    bool found = false;
    amd_atom::AtomVoltageObject object;
    return amd_atom::find_voltage_object(image_, static_cast<uint8_t>(type), amd_atom::kVoltageObjGpioLut, &found, &object) == AtomError::None &&
           found;
  }
  AmdR600VoltageObject object;
  return legacy_object(type, &object) == AmdR600VoltageTableStatus::Ok && object.gpio();
}

bool AmdR600AtomDpmBios::voltage_query(AmdR600VoltageType type, uint8_t mode, uint16_t mv, uint32_t* out) {
  namespace sv2 = amd_atom::legacy::SET_VOLTAGE_PARAMETERS_V2;
  amd_atom::AtomParams<48> ps;
  ps.set(sv2::ucVoltageType, static_cast<uint8_t>(type));
  ps.set(sv2::ucVoltageMode, mode);
  ps.set(sv2::usVoltageLevel, mv);
  if (!ps.ok()) [[unlikely]] return false;
  const amd_atom::AtomRun run = interpreter_.execute(amd_atom::command::kSetVoltage, ps.view());
  if (!run.ok()) [[unlikely]] return false;
  // The answer is the whole first dword of the parameter space.
  *out = ps.word(0);
  return true;
}

bool AmdR600AtomDpmBios::voltage_gpio(AmdR600VoltageType type, uint16_t mv, AmdR600VoltageGpio* out) {
  *out = AmdR600VoltageGpio();
  if (!image_.is_open()) [[unlikely]] return false;
  const amd_atom::AtomTable table = image_.command_table(amd_atom::command::kSetVoltage);
  // Only crev 2 answers the GPIO queries (crev 1 has no query modes; 3 and later answer voltage levels instead).
  if (!table.present() || table.frev != 1 || table.crev != 2) [[unlikely]] return false;
  uint32_t mask = 0, value = 0;
  if (!voltage_query(type, kModeGetGpioMask, mv, &mask)) [[unlikely]] return false;
  if (!voltage_query(type, kModeGetGpioValue, mv, &value)) [[unlikely]] return false;
  out->mask = mask;
  out->value = value;
  return true;
}

bool AmdR600AtomDpmBios::voltage_step(AmdR600VoltageType type, uint16_t* mv) {
  *mv = 0;
  AmdR600VoltageObject object;
  if (legacy_object(type, &object) != AmdR600VoltageTableStatus::Ok) [[unlikely]] return false;
  return object.step(mv);
}

bool AmdR600AtomDpmBios::voltage_range(AmdR600VoltageType type, uint16_t* min_mv, uint16_t* max_mv) {
  *min_mv = *max_mv = 0;
  AmdR600VoltageObject object;
  if (legacy_object(type, &object) != AmdR600VoltageTableStatus::Ok) [[unlikely]] return false;
  return object.range(min_mv, max_mv);
}

bool AmdR600AtomDpmBios::set_voltage(AmdR600VoltageType type, uint16_t mv) {
  return amd_atom::set_voltage(interpreter_, image_, static_cast<uint8_t>(type), kModeSetVoltage, mv) == AtomError::None;
}

bool AmdR600AtomDpmBios::internal_ss(AmdR600SsClock clock, uint32_t clock_10khz, AmdR600SpreadSpectrum* out) {
  *out = AmdR600SpreadSpectrum();
  bool found = false;
  amd_atom::AtomSpreadSpectrum ss;
  const amd_atom::AtomSsClock id = clock == AmdR600SsClock::Engine ? amd_atom::AtomSsClock::Engine : amd_atom::AtomSsClock::Memory;
  if (amd_atom::find_internal_ss(image_, id, clock_10khz, firmware_capability_, &found, &ss) != AtomError::None || !found) return false;
  out->percentage = ss.percentage;
  out->rate = ss.rate;
  return true;
}

bool AmdR600AtomDpmBios::memory_module_type(uint8_t module_index, AmdR600MemoryType* out) {
  *out = AmdR600MemoryType::Unknown;
  if (!image_.is_open()) [[unlikely]] return false;
  const amd_atom::AtomTable table = image_.data_table(amd_atom::data::kVRAM_Info);
  if (!table.present()) return false;
  return find_memory_type(image_.bytes(), table.offset, module_index, out) == AmdR600VramInfoStatus::Ok;
}

}  // namespace hardware::amd_r600
