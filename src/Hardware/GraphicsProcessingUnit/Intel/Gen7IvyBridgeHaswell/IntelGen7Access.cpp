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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Access.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"

namespace hardware::intel_gen7 {

using intel_display_legacy::SidebandStatus;
using intel_mem::MemStatus;

static_assert(IntelGen7Unclaimed::kFpgaDbg == reg::kFpgaDbg && IntelGen7Unclaimed::kClaimEr == reg::kClaimEr);

MemStatus IntelGen7Unclaimed::read_and_clear(IIntelGen7Mmio& mmio, uint32_t* found) {
  *found = 0;
  if (scheme_ == Scheme::None) [[unlikely]] return MemStatus::Unsupported;
  const uint32_t offset = scheme_ == Scheme::FpgaDbg ? kFpgaDbg : kClaimEr;
  uint32_t value = 0;
  if (!mmio.read32(offset, &value)) [[unlikely]] return MemStatus::NoWake;
  if (value == 0xffffffffu) [[unlikely]] return MemStatus::Dead;
  if (scheme_ == Scheme::FpgaDbg) {
    if ((value & kFpgaDbgUnclaimed) == 0) return MemStatus::Ok;
    *found = 1;
    if (!mmio.write32(kFpgaDbg, kFpgaDbgUnclaimed)) [[unlikely]] return MemStatus::NoWake;
    return MemStatus::Ok;
  }
  *found = value & kClaimErCountMask;
  if (*found == 0) return MemStatus::Ok;
  if (!mmio.write32(kClaimEr, kClaimErClear)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

MemStatus IntelGen7Unclaimed::clear(IIntelGen7Mmio& mmio) {
  uint32_t found = 0;
  return read_and_clear(mmio, &found);   // what was there before the driver is not counted
}

MemStatus IntelGen7Unclaimed::check(IIntelGen7Mmio& mmio, uint32_t* unclaimed) {
  uint32_t found = 0;
  const MemStatus status = read_and_clear(mmio, &found);
  total_ += found;
  if (unclaimed != nullptr) *unclaimed = found;
  return status;
}

intel_display_legacy::IosfUnit IntelGen7Sideband::unit_of(Unit unit) {
  switch (unit) {
    case Unit::Punit: return intel_display_legacy::iosf::kPunit;
    case Unit::Nc: return intel_display_legacy::iosf::kNc;
    case Unit::Cck: return intel_display_legacy::iosf::kCck;
  }
  return intel_display_legacy::iosf::kPunit;
}

bool IntelGen7Sideband::note(SidebandStatus status) {
  if (status == SidebandStatus::Ok) return true;
  __atomic_store_n(&last_failure_, static_cast<uint8_t>(status), __ATOMIC_RELAXED);
  __atomic_fetch_add(&failures_, 1u, __ATOMIC_RELAXED);
  return false;
}

bool IntelGen7Sideband::read(Unit unit, uint32_t reg, uint32_t* value) { return note(transport_.iosf_read(unit_of(unit), reg, value)); }

bool IntelGen7Sideband::write(Unit unit, uint32_t reg, uint32_t value) { return note(transport_.iosf_write(unit_of(unit), reg, value)); }

}  // namespace hardware::intel_gen7
