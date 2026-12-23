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

// What the display pipeline blocks of this unit share (docs/Hardware/AMD/DisplayCore.md sections 6, 11, 12): the status they return,
// the DCN generation groups the document's rules are written for, and small helpers over AmdDisplayRegisterMap.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVersion.hpp"

namespace hardware::amd_display {

enum class AmdDisplayStatus : uint8_t {
  Ok,
  NotSupported,     // the version has no such block or the document gives no programming for it there
  MissingRegister,  // a register or field the step needs is not in this version's table (or its segment base is unknown)
  BadArgument,      // a value outside the range the hardware fields or the document's rules allow
  Timeout,          // a status bit did not reach its value within the document's limit
  Failed,           // the hardware reported an error (AUX: the sink is gone, an invalid reply, NACK after the retries)
};

// The DCN groups the document's per-version rules name. DCN 3.1 means 3.1.2/3.1.3, 3.1.4, 3.1.5 and 3.1.6 (the dcn31 code family).
enum class AmdDcnGroup : uint8_t { None, Dcn1, Dcn2, Dcn30, Dcn31, Dcn32, Dcn35, Dcn401, Dcn42, Dcn60 };
[[nodiscard]] constexpr AmdDcnGroup amd_dcn_group(AmdDisplayVersion v) {
  using V = AmdDisplayVersion;
  switch (v) {
    case V::Dcn10: case V::Dcn101: return AmdDcnGroup::Dcn1;
    case V::Dcn20: case V::Dcn201: case V::Dcn21: return AmdDcnGroup::Dcn2;
    case V::Dcn30: case V::Dcn301: case V::Dcn302: case V::Dcn303: return AmdDcnGroup::Dcn30;
    case V::Dcn31: case V::Dcn314: case V::Dcn315: case V::Dcn316: return AmdDcnGroup::Dcn31;
    case V::Dcn32: case V::Dcn321: return AmdDcnGroup::Dcn32;
    case V::Dcn35: case V::Dcn351: case V::Dcn36: return AmdDcnGroup::Dcn35;
    case V::Dcn401: return AmdDcnGroup::Dcn401;
    case V::Dcn42: case V::Dcn421: return AmdDcnGroup::Dcn42;
    case V::Dcn60: return AmdDcnGroup::Dcn60;
    default: return AmdDcnGroup::None;
  }
}
// DCN 3.1 and later (the "DCN 3.1+" rules of the document).
[[nodiscard]] constexpr bool amd_dcn_at_least_31(AmdDcnGroup g) { return uint8_t(g) >= uint8_t(AmdDcnGroup::Dcn31); }
[[nodiscard]] constexpr bool amd_dcn_at_least_30(AmdDcnGroup g) { return uint8_t(g) >= uint8_t(AmdDcnGroup::Dcn30); }

using AmdFieldValue = AmdDisplayRegisterMap::FieldValue;

// Read-modify-write of the listed fields of one register; MissingRegister when the register or one of the fields is absent.
template <uint32_t N>
[[nodiscard]] inline AmdDisplayStatus amd_update(AmdDisplayRegisterMap& map, AmdDisplayReg reg, uint32_t instance, const AmdFieldValue (&fields)[N]) {
  return map.update(reg, instance, fields, N) ? AmdDisplayStatus::Ok : AmdDisplayStatus::MissingRegister;
}
[[nodiscard]] inline AmdDisplayStatus amd_update_field(AmdDisplayRegisterMap& map, AmdDisplayField field, uint32_t instance, uint32_t value) {
  return map.update_field(field, instance, value) ? AmdDisplayStatus::Ok : AmdDisplayStatus::MissingRegister;
}
// Whether `value` fits the field in this version (false also when the version lacks the field).
[[nodiscard]] inline bool amd_fits(const AmdDisplayRegisterMap& map, AmdDisplayField field, uint32_t value) {
  const driver::RegisterField place = map.field(field);
  if (place.bits == 0) [[unlikely]] return false;
  return place.bits >= 32 || value < (1u << place.bits);
}
// Poll a field; MissingRegister when the field is absent, Timeout when it did not reach `expected`.
[[nodiscard]] inline AmdDisplayStatus amd_poll(AmdDisplayRegisterMap& map, AmdDisplayField field, uint32_t instance, uint32_t expected,
                                               driver::ITimeSource& time, uint64_t timeout_us, uint64_t interval_us) {
  if (!map.has_field(field) || !map.has(kAmdDisplayFieldRegister[uint32_t(field)], instance)) [[unlikely]] return AmdDisplayStatus::MissingRegister;
  return map.poll_field(field, instance, expected, time, timeout_us, interval_us) ? AmdDisplayStatus::Ok : AmdDisplayStatus::Timeout;
}

}  // namespace hardware::amd_display
