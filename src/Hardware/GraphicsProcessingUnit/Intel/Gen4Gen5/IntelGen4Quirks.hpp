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

// The quirks and workarounds of docs/Hardware/Intel/Gen4Gen5.md section 16 as predicates over the generated table
// (IntelGen4QuirkTable.hpp). Each quirk is carried out in the path it affects (the status file maps every number to its code and test);
// this header answers "does quirk n apply to this device", for those paths and for diagnosis.
//
// Rows limited to steppings ("965G B/C") apply to every stepping of the group: the PCI revision does not tell steppings apart (section 1
// says no reference driver selects behaviour by it), and each such workaround is harmless on the other steppings.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4DeviceTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4QuirkTable.hpp"

namespace hardware::intel_gen4 {

// The numbers the unit's code asks for by name.
inline constexpr uint32_t kQuirkStoreDwordIndexOnly = 13;      // 965G: MI_STORE_DWORD_IMM to GGTT addresses is unreliable
inline constexpr uint32_t kQuirkNoMsi = 21;                    // 965GM, G4X: MSI loses interrupts
inline constexpr uint32_t kQuirkGttNotWriteCombining = 22;     // ILK with VT-d
inline constexpr uint32_t kQuirkIdleBeforeGttRemoval = 23;     // ILK mobile with VT-d
inline constexpr uint32_t kQuirkMediaSwitchVertexCache = 48;   // 965G (B/C), 965GM: 3D to media switch
inline constexpr uint32_t kQuirkNoVld = 49;                    // 965G: no MPEG-2 VLD mode

constexpr uint8_t quirk_group_bit(Group group) { return static_cast<uint8_t>(1u << static_cast<uint8_t>(group)); }

// The row of quirk `number` (1 to kQuirkCount), or null.
constexpr const QuirkRow* find_quirk(uint32_t number) {
  return number >= 1 && number <= kQuirkCount ? &kQuirkRows[number - 1] : nullptr;
}

constexpr bool quirk_applies(uint32_t number, Group group, bool mobile, bool vtd_active) {
  const QuirkRow* row = find_quirk(number);
  if (row == nullptr) return false;
  return (row->groups & quirk_group_bit(group)) != 0 && (!row->needs_vtd || vtd_active) && (!row->mobile_only || mobile);
}

// Bit n - 1 set for every quirk n that applies.
constexpr uint64_t quirk_mask(Group group, bool mobile, bool vtd_active) {
  uint64_t mask = 0;
  for (uint32_t n = 1; n <= kQuirkCount; ++n) mask |= uint64_t{quirk_applies(n, group, mobile, vtd_active)} << (n - 1);
  return mask;
}

// Quirk 22: whether the GTT may be mapped write-combining. The unit never does (its GTT window is the uncached BAR 0 register mapping on
// every chip); the predicate tells a caller that would map it for bulk updates.
constexpr bool gtt_write_combining_allowed(Group group, bool mobile, bool vtd_active) {
  return !quirk_applies(kQuirkGttNotWriteCombining, group, mobile, vtd_active);
}

static_assert(kQuirkCount == 49, "section 16 has 49 rows");
static_assert(kQuirkRows[kQuirkIdleBeforeGttRemoval - 1].needs_vtd && kQuirkRows[kQuirkIdleBeforeGttRemoval - 1].mobile_only,
              "quirk 23 is the Ironlake mobile VT-d row");

}  // namespace hardware::intel_gen4
