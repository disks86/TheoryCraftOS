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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklMocs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;

namespace {

// Section 9.4.
constexpr uint32_t kControlUncached = 0x00000009;    // uncached, LLC+eLLC
constexpr uint32_t kControlPageTable = 0x00000030;   // LRU 3, attributes from the page table
constexpr uint32_t kControlCachedBig = 0x0000003B;   // WB, LLC+eLLC, LRU 3
constexpr uint32_t kControlCachedLp = 0x00000039;    // no LLC: uncached in LLC terms, LRU 3
constexpr uint32_t kControlReservedBig = 0x00000037; // entry 63 on big core: WB, LLC only, LRU 3
constexpr uint16_t kL3Uncached = 0x0010;
constexpr uint16_t kL3WriteBack = 0x0030;

MemStatus write_checked(intel_mem::IntelMemUncore& uncore, uint32_t offset, uint32_t value) {
  if (!uncore.write32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

MemStatus check(intel_mem::IntelMemUncore& uncore, uint32_t offset, uint32_t wanted) {
  uint32_t value = 0;
  if (!uncore.read32(offset, &value)) [[unlikely]] return MemStatus::NoWake;
  if (value == 0xFFFFFFFFu && wanted != 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  if (value != wanted) [[unlikely]] return MemStatus::Invalid;
  return MemStatus::Ok;
}

}  // namespace

uint32_t mocs_control(const IntelSklIdentity& identity, uint32_t index) {
  switch (index) {
    case 0: return kControlUncached;
    case 2: return identity.lp() ? kControlCachedLp : kControlCachedBig;
    case 63: return identity.lp() ? kControlPageTable : kControlReservedBig;
    default: return kControlPageTable;   // entry 1, and the copies of entry 1
  }
}

uint16_t mocs_l3(const IntelSklIdentity& identity, uint32_t index) {
  if (index == 0) return kL3Uncached;
  if (index == 63) return identity.lp() ? kL3WriteBack : kL3Uncached;
  return kL3WriteBack;   // entries 1 and 2, and the copies of entry 1
}

MemStatus program_mocs(intel_mem::IntelMemUncore& uncore, const IntelSklIdentity& identity, EngineMask engines) {
  for (uint32_t e = 0; e < kEngineCount; ++e) {
    if ((engines & (1u << e)) == 0) continue;
    const uint32_t base = engine_info(static_cast<Engine>(e)).mocs_base;
    for (uint32_t i = 0; i < kMocsEntries; ++i) {
      const MemStatus status = write_checked(uncore, base + 4 * i, mocs_control(identity, i));
      if (status != MemStatus::Ok) [[unlikely]] return status;
    }
  }
  const bool l3 = (engines & engine_bit(Engine::Rcs0)) != 0;
  if (l3) {
    for (uint32_t j = 0; j < kL3MocsRegisters; ++j) {
      const uint32_t value = uint32_t{mocs_l3(identity, 2 * j)} | (uint32_t{mocs_l3(identity, 2 * j + 1)} << 16);
      const MemStatus status = write_checked(uncore, kL3MocsBase + 4 * j, value);
      if (status != MemStatus::Ok) [[unlikely]] return status;
    }
  }
  // Read everything back (6.2).
  for (uint32_t e = 0; e < kEngineCount; ++e) {
    if ((engines & (1u << e)) == 0) continue;
    const uint32_t base = engine_info(static_cast<Engine>(e)).mocs_base;
    for (uint32_t i = 0; i < kMocsEntries; ++i) {
      const MemStatus status = check(uncore, base + 4 * i, mocs_control(identity, i));
      if (status != MemStatus::Ok) [[unlikely]] return status;
    }
  }
  if (l3) {
    for (uint32_t j = 0; j < kL3MocsRegisters; ++j) {
      const uint32_t value = uint32_t{mocs_l3(identity, 2 * j)} | (uint32_t{mocs_l3(identity, 2 * j + 1)} << 16);
      const MemStatus status = check(uncore, kL3MocsBase + 4 * j, value);
      if (status != MemStatus::Ok) [[unlikely]] return status;
    }
  }
  return MemStatus::Ok;
}

}  // namespace hardware::intel_skl
