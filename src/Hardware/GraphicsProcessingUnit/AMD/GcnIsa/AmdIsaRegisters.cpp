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

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaRegisters.hpp"

namespace hardware::amd_isa {

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaRegisterTables.inc"

static_assert(sizeof(kRegVariants) / sizeof(kRegVariants[0]) == kRegVariantCount);
static_assert(sizeof(kRegFields) / sizeof(kRegFields[0]) == kRegFieldDefCount);
static_assert(kRegLevelCount <= 16, "RegVariant::levels is 16 bits");

namespace {

constexpr uint32_t field_mask(uint8_t width) { return width >= 32 ? 0xFFFFFFFFu : (1u << width) - 1u; }

bool names_equal(const char* a, const char* b) {
  if (a == nullptr || b == nullptr) [[unlikely]] return false;
  while (*a != '\0' && *a == *b) {
    ++a;
    ++b;
  }
  return *a == *b;
}

}  // namespace

const char* shader_reg_name(ShaderReg reg) {
  const uint32_t i = static_cast<uint32_t>(reg);
  return i < kShaderRegCount ? kShaderRegNames[i] : "?";
}

const char* reg_field_name(RegField field) {
  const uint32_t i = static_cast<uint32_t>(field);
  return i < kRegFieldCount ? kRegFieldNames[i] : "?";
}

Optional<RegLevel> register_level(const IsaTarget& target) {
  switch (target.level) {
    case GfxLevel::Gfx6: return RegLevel::Gfx6;
    case GfxLevel::Gfx7: return RegLevel::Gfx7;
    case GfxLevel::Gfx8: return RegLevel::Gfx8;
    case GfxLevel::Gfx9: return RegLevel::Gfx9;   // the CDNA cores too
    case GfxLevel::Gfx10: return RegLevel::Gfx10;
    case GfxLevel::Gfx10_3: return RegLevel::Gfx10_3;
    case GfxLevel::Gfx11: return RegLevel::Gfx11;
    case GfxLevel::Gfx11_5: return RegLevel::Gfx11_5;
    case GfxLevel::Gfx12: return RegLevel::Gfx12;
    case GfxLevel::Gfx11_7:
    case GfxLevel::Gfx12_5:
    case GfxLevel::Gfx13: return {};
  }
  return {};
}

const RegVariant* find_register(ShaderReg reg, RegLevel level) {
  const uint16_t bit = static_cast<uint16_t>(1u << static_cast<uint32_t>(level));
  for (const RegVariant& v : kRegVariants)
    if (v.reg == reg && (v.levels & bit) != 0) return &v;
  return nullptr;
}

ArrayView<const RegFieldDef> register_fields(const RegVariant& variant) {
  return ArrayView<const RegFieldDef>(kRegFields).subview(variant.first_field, variant.field_count);
}

const RegFieldDef* find_field(const RegVariant& variant, RegField field) {
  for (const RegFieldDef& f : register_fields(variant))
    if (f.field == field) return &f;
  return nullptr;
}

ArrayView<const RegValueDef> field_values(const RegFieldDef& field) {
  return ArrayView<const RegValueDef>(kRegValues).subview(field.first_value, field.value_count);
}

Optional<uint32_t> field_value_by_name(const RegFieldDef& field, const char* name) {
  for (const RegValueDef& v : field_values(field))
    if (names_equal(v.name, name)) return v.value;
  return {};
}

ArrayView<const RegVariant> all_register_variants() { return ArrayView<const RegVariant>(kRegVariants); }

const char* reg_status_name(RegStatus status) {
  switch (status) {
    case RegStatus::Ok: return "ok";
    case RegStatus::NoRegister: return "no such register on this level";
    case RegStatus::NoField: return "no such field on this level";
    case RegStatus::ValueTooLarge: return "value does not fit the field";
  }
  return "?";
}

RegisterBuilder::RegisterBuilder(ShaderReg reg, RegLevel level) : variant_(find_register(reg, level)) {
  if (variant_ == nullptr) [[unlikely]] status_ = RegStatus::NoRegister;
}

void RegisterBuilder::fail(RegStatus status, RegField field) {
  if (status_ != RegStatus::Ok) return;
  status_ = status;
  failed_field_ = field;
}

RegisterBuilder& RegisterBuilder::set(RegField field, uint32_t value) {
  if (status_ != RegStatus::Ok) [[unlikely]] return *this;
  const RegFieldDef* f = find_field(*variant_, field);
  if (f == nullptr) [[unlikely]] {
    fail(RegStatus::NoField, field);
    return *this;
  }
  const uint32_t mask = field_mask(f->width);
  if (value > mask) [[unlikely]] {
    fail(RegStatus::ValueTooLarge, field);
    return *this;
  }
  value_ = (value_ & ~(mask << f->lo)) | (value << f->lo);
  return *this;
}

RegisterBuilder& RegisterBuilder::set_if_nonzero(RegField field, uint32_t value) {
  if (status_ != RegStatus::Ok) [[unlikely]] return *this;
  if (value == 0 && find_field(*variant_, field) == nullptr) return *this;
  return set(field, value);
}

RegisterBuilder& RegisterBuilder::set_raw(uint32_t value) {
  if (status_ != RegStatus::Ok) [[unlikely]] return *this;
  value_ = value;
  return *this;
}

bool RegisterBuilder::has(RegField field) const { return variant_ != nullptr && find_field(*variant_, field) != nullptr; }

uint8_t RegisterBuilder::width(RegField field) const {
  if (variant_ == nullptr) [[unlikely]] return 0;
  const RegFieldDef* f = find_field(*variant_, field);
  return f ? f->width : 0;
}

Optional<uint32_t> RegisterBuilder::value() const {
  if (status_ != RegStatus::Ok) [[unlikely]] return {};
  return value_;
}

Optional<uint32_t> get_field(ShaderReg reg, RegLevel level, uint32_t value, RegField field) {
  const RegVariant* v = find_register(reg, level);
  if (v == nullptr) [[unlikely]] return {};
  const RegFieldDef* f = find_field(*v, field);
  if (f == nullptr) [[unlikely]] return {};
  return (value >> f->lo) & field_mask(f->width);
}

}  // namespace hardware::amd_isa
