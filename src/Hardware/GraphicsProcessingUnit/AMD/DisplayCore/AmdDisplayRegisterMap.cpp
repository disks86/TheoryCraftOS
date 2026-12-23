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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisterMap.hpp"

namespace hardware::amd_display {

bool AmdDisplayRegisterMap::offset(AmdDisplayReg reg, uint32_t instance, uint64_t* out) const {
  const uint32_t t = uint32_t(table_);
  const uint32_t r = uint32_t(reg);
  if (t >= kAmdDisplayTableCount || r >= kAmdDisplayRegisterCount) [[unlikely]] return false;
  const AmdDisplayRegisterSpan span = kAmdDisplaySpans[t][r];
  if (span.count == 0) [[unlikely]] return false;
  if (uint32_t(span.first) + span.count > kAmdDisplayInstanceCount) [[unlikely]] return false;
  for (uint32_t i = 0; i < span.count; ++i) {
    const AmdDisplayRegisterInstance& entry = kAmdDisplayInstances[span.first + i];
    if (entry.instance != instance) continue;
    if (entry.segment == kAmdDisplayAbsolute) {
      *out = uint64_t(entry.dword) * 4;
      return true;
    }
    if (entry.segment >= kAmdDisplaySegments || !segments_.known[entry.segment]) [[unlikely]] return false;
    *out = (uint64_t(segments_.base[entry.segment]) + entry.dword) * 4;
    return true;
  }
  return false;
}

uint32_t AmdDisplayRegisterMap::instance_count(AmdDisplayReg reg) const {
  const uint32_t t = uint32_t(table_);
  const uint32_t r = uint32_t(reg);
  if (t >= kAmdDisplayTableCount || r >= kAmdDisplayRegisterCount) [[unlikely]] return 0;
  return kAmdDisplaySpans[t][r].count;
}

driver::RegisterField AmdDisplayRegisterMap::field(AmdDisplayField f) const {
  const uint32_t t = uint32_t(table_);
  const uint32_t i = uint32_t(f);
  if (t >= kAmdDisplayTableCount || i >= kAmdDisplayFieldCount) [[unlikely]] return {};
  return kAmdDisplayFields[t][i];
}

bool AmdDisplayRegisterMap::read(AmdDisplayReg reg, uint32_t instance, uint32_t* value) {
  uint64_t at = 0;
  if (!offset(reg, instance, &at)) [[unlikely]] return false;
  *value = mmio_.read32(at);
  return true;
}

bool AmdDisplayRegisterMap::write(AmdDisplayReg reg, uint32_t instance, uint32_t value) {
  uint64_t at = 0;
  if (!offset(reg, instance, &at)) [[unlikely]] return false;
  mmio_.write32(at, value);
  return true;
}

bool AmdDisplayRegisterMap::write_laid_out(AmdDisplayReg reg, uint32_t instance, uint32_t dwords, uint32_t value) {
  constexpr uint32_t kLargestGroup = 2 * kAmdPwlBank;   // both banks of the largest layout
  if (dwords >= kLargestGroup) [[unlikely]] return false;
  uint64_t at = 0;
  if (!offset(reg, instance, &at)) [[unlikely]] return false;
  mmio_.write32(at + uint64_t(dwords) * 4, value);
  return true;
}

bool AmdDisplayRegisterMap::read_laid_out(AmdDisplayReg reg, uint32_t instance, uint32_t dwords, uint32_t* value) {
  constexpr uint32_t kLargestGroup = 2 * kAmdPwlBank;
  if (dwords >= kLargestGroup) [[unlikely]] return false;
  uint64_t at = 0;
  if (!offset(reg, instance, &at)) [[unlikely]] return false;
  *value = uint32_t(mmio_.read32(at + uint64_t(dwords) * 4));
  return true;
}

bool AmdDisplayRegisterMap::read_field(AmdDisplayField f, uint32_t instance, uint32_t* value) {
  const driver::RegisterField place = field(f);
  if (place.bits == 0) [[unlikely]] return false;
  uint32_t raw = 0;
  if (!read(kAmdDisplayFieldRegister[uint32_t(f)], instance, &raw)) [[unlikely]] return false;
  *value = place.take(raw);
  return true;
}

bool AmdDisplayRegisterMap::compose(AmdDisplayReg reg, const FieldValue* fields, uint32_t count, uint32_t* out) const {
  uint32_t value = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t index = uint32_t(fields[i].field);
    if (index >= kAmdDisplayFieldCount || kAmdDisplayFieldRegister[index] != reg) [[unlikely]] return false;
    const driver::RegisterField place = field(fields[i].field);
    if (place.bits == 0) [[unlikely]] return false;
    value = (value & ~place.mask()) | place.place(fields[i].value);
  }
  *out = value;
  return true;
}

bool AmdDisplayRegisterMap::update(AmdDisplayReg reg, uint32_t instance, const FieldValue* fields, uint32_t count) {
  uint64_t at = 0;
  if (!offset(reg, instance, &at)) [[unlikely]] return false;
  uint32_t mask = 0;
  uint32_t value = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t index = uint32_t(fields[i].field);
    if (index >= kAmdDisplayFieldCount || kAmdDisplayFieldRegister[index] != reg) [[unlikely]] return false;
    const driver::RegisterField place = field(fields[i].field);
    if (place.bits == 0) [[unlikely]] return false;
    mask |= place.mask();
    value = (value & ~place.mask()) | place.place(fields[i].value);
  }
  mmio_.update32(at, mask, value);
  return true;
}

bool AmdDisplayRegisterMap::poll_field(AmdDisplayField f, uint32_t instance, uint32_t expected, driver::ITimeSource& time, uint64_t timeout_us,
                                       uint64_t interval_us, uint32_t* last) {
  const driver::RegisterField place = field(f);
  if (place.bits == 0) [[unlikely]] return false;
  uint64_t at = 0;
  if (!offset(kAmdDisplayFieldRegister[uint32_t(f)], instance, &at)) [[unlikely]] return false;
  uint32_t raw = 0;
  const bool ok = mmio_.poll32(at, place.mask(), place.place(expected), time, timeout_us, interval_us, &raw);
  if (last != nullptr) *last = place.take(raw);
  return ok;
}

void AmdDisplayRegisterMap::set_segment(uint32_t segment, uint32_t base) {
  if (segment >= kAmdDisplaySegments) [[unlikely]] return;
  segments_.base[segment] = base;
  segments_.known[segment] = true;
}

}  // namespace hardware::amd_display
