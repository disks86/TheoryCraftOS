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

// The shader setup and wave-state registers of docs/Hardware/AMD/GcnShaderIsa.ShaderRegisters.md: every register, its address per
// generation group and its fields, generated from the companion by generate_registers.py (AmdIsaRegisterNames.inc,
// AmdIsaRegisterTables.inc). The rest of the unit builds register values only through this table, by field name, so a field that a
// generation does not have, or a value that does not fit, is refused instead of landing on a neighbouring bit.
//
// The database covers GFX6 to GFX12 (with GFX8.1, the Stoney/Polaris variant file, which never differs from GFX8 in these registers). It
// has no GFX11.7, GFX12.5 or GFX13 entries: register_level() returns nothing for those, and the callers either apply the document's
// stated differences (GFX12.5 compute, 5.9.9) or refuse the level.
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaGeneration.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_isa {

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaRegisterNames.inc"

enum class RegSpace : uint8_t {
  Mmio,      // a byte offset in the memory-mapped register space (SH registers 0xB000-0xBFFF, context registers 0x28000-0x28FFF)
  SqIndex,   // an index of the per-wave indirect register file (SQ_IND_INDEX / SQ_IND_DATA)
};

struct RegValueDef {
  uint32_t value;
  const char* name;
};
struct RegFieldDef {
  RegField field;
  uint8_t lo;
  uint8_t width;
  uint16_t first_value;   // into the enumerated values
  uint8_t value_count;
};
struct RegVariant {
  ShaderReg reg;
  uint16_t levels;        // bits by RegLevel
  RegSpace space;
  uint32_t address;
  uint16_t first_field;
  uint8_t field_count;
};

const char* shader_reg_name(ShaderReg reg);
const char* reg_field_name(RegField field);

// The generation group of the database for a target: GFX6 to GFX12 (CDNA: GFX9). GFX8 maps to the GFX8 group (GFX8.1 is identical in
// every register listed). Empty for GFX11.7, GFX12.5 and GFX13, which the database does not cover.
[[nodiscard]] Optional<RegLevel> register_level(const IsaTarget& target);

// The variant of `reg` that applies to `level`; nullptr when the register does not exist there.
const RegVariant* find_register(ShaderReg reg, RegLevel level);
// The fields of a variant, and one field by name (nullptr when the variant lacks it).
ArrayView<const RegFieldDef> register_fields(const RegVariant& variant);
const RegFieldDef* find_field(const RegVariant& variant, RegField field);
// The enumerated values the companion lists for a field (empty when it lists none), and the number of a value by its name.
ArrayView<const RegValueDef> field_values(const RegFieldDef& field);
[[nodiscard]] Optional<uint32_t> field_value_by_name(const RegFieldDef& field, const char* name);

// Every variant, for dumps and for the tests.
ArrayView<const RegVariant> all_register_variants();

enum class RegStatus : uint8_t {
  Ok,
  NoRegister,    // the register does not exist on this level
  NoField,       // the field does not exist in this level's layout
  ValueTooLarge, // the value does not fit the field
};
const char* reg_status_name(RegStatus status);

// Builds one register value field by field. Errors are sticky: the first failing set() is remembered (status() and failed_field()), the
// later ones are ignored, and value() is empty. A register that has no fields (a plain 32-bit value) is written with set_raw().
class RegisterBuilder {
 public:
  RegisterBuilder(ShaderReg reg, RegLevel level);

  // Places `value` in `field`. NoField if the layout lacks it, ValueTooLarge if it does not fit.
  RegisterBuilder& set(RegField field, uint32_t value);
  // As set(), but a field the layout lacks is skipped when value is 0 (a default "off" that needs no bit on this level).
  RegisterBuilder& set_if_nonzero(RegField field, uint32_t value);
  // The whole register (only for registers without fields).
  RegisterBuilder& set_raw(uint32_t value);

  [[nodiscard]] bool has(RegField field) const;
  uint8_t width(RegField field) const;   // 0 when absent
  RegStatus status() const { return status_; }
  RegField failed_field() const { return failed_field_; }
  const RegVariant* variant() const { return variant_; }
  [[nodiscard]] Optional<uint32_t> value() const;
  uint32_t address() const { return variant_ ? variant_->address : 0; }

 private:
  void fail(RegStatus status, RegField field);
  const RegVariant* variant_ = nullptr;
  uint32_t value_ = 0;
  RegStatus status_ = RegStatus::Ok;
  RegField failed_field_ = RegField{};
};

// Reads a field from a register value. Empty when the level's layout lacks the register or the field.
[[nodiscard]] Optional<uint32_t> get_field(ShaderReg reg, RegLevel level, uint32_t value, RegField field);

// One register write: the byte address in its space and the value.
struct RegWrite {
  uint32_t address = 0;
  uint32_t value = 0;
  ShaderReg reg = ShaderReg{};
};

}  // namespace hardware::amd_isa
