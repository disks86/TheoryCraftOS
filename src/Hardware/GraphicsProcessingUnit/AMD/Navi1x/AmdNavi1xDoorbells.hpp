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

// The doorbell layout of Navi 1x (docs/Hardware/AMD/Navi1x.md 4.1). A doorbell is a 32-bit slot of BAR 2; the assignments are 64-bit
// doorbell numbers, each spanning two slots. The slot (dword) index that hardware registers take is the number times 2, the byte offset in
// BAR 2 the number times 8. The table is short and fixed, so it is written here rather than generated.
#pragma once
#include <stdint.h>

namespace hardware::amd_navi1x::doorbell {

// 64-bit doorbell numbers of 4.1.
inline constexpr uint32_t kKiq = 0x000;
inline constexpr uint32_t kHiq = 0x001;
inline constexpr uint32_t kDiq = 0x002;
inline constexpr uint32_t kComputeRingFirst = 0x003;        // compute rings 0-7: 0x003-0x00A
inline constexpr uint32_t kComputeRings = 8;
inline constexpr uint32_t kMesRingFirst = 0x00B;            // not used on GC 10.1
inline constexpr uint32_t kUserComputeFirst = 0x00D;        // user-mode compute queues 0x00D-0x08A
inline constexpr uint32_t kUserComputeLast = 0x08A;
inline constexpr uint32_t kGfxRingFirst = 0x08B;            // graphics rings 0 and 1
inline constexpr uint32_t kGfxRings = 2;
inline constexpr uint32_t kUserGfxFirst = 0x08D;            // user-mode graphics queues 0x08D-0x0FF
inline constexpr uint32_t kUserGfxLast = 0x0FF;
inline constexpr uint32_t kSdmaFirst = 0x100;               // SDMA engine n at 0x100 + 10 n (Navi1x has engines 0 and 1)
inline constexpr uint32_t kSdmaStride = 10;
inline constexpr uint32_t kSdmaEngines = 2;
inline constexpr uint32_t kIh = 0x178;                      // IH ring read pointer
inline constexpr uint32_t kVcnFirst = 0x188;                // VCN: 0x188-0x18B on Navi1x, two 32-bit ring doorbells per number
inline constexpr uint32_t kVcnLast = 0x18B;
inline constexpr uint32_t kFirstNonCp = 0x100;              // the first doorbell that does not belong to the command processor
inline constexpr uint32_t kLastAssigned = 0x190;            // VPE (absent on Navi1x)

// Slot index and BAR 2 byte offset of a 64-bit doorbell number.
constexpr uint32_t slot(uint32_t number) { return number * 2; }
constexpr uint64_t byte_offset(uint32_t number) { return uint64_t{number} * 8; }

// The doorbell of compute ring `ring` (0-7), graphics ring `ring` (0-1) and SDMA engine `engine` (0-1); false for an index the layout has
// no doorbell for.
[[nodiscard]] constexpr bool compute_ring(uint32_t ring, uint32_t* number) {
  if (ring >= kComputeRings) [[unlikely]] return false;
  *number = kComputeRingFirst + ring;
  return true;
}
[[nodiscard]] constexpr bool gfx_ring(uint32_t ring, uint32_t* number) {
  if (ring >= kGfxRings) [[unlikely]] return false;
  *number = kGfxRingFirst + ring;
  return true;
}
[[nodiscard]] constexpr bool sdma_engine(uint32_t engine, uint32_t* number) {
  if (engine >= kSdmaEngines) [[unlikely]] return false;
  *number = kSdmaFirst + kSdmaStride * engine;
  return true;
}

// The BAR 2 bytes the layout needs: up to and including the last assigned doorbell.
inline constexpr uint64_t kApertureBytes = byte_offset(kLastAssigned + 1);

static_assert(slot(kIh) == 0x2F0, "the IH read-pointer slot of 14.2 step 7");
static_assert(kComputeRingFirst + kComputeRings - 1 == 0x00A && kGfxRingFirst + kGfxRings == kUserGfxFirst, "4.1 ranges");

}  // namespace hardware::amd_navi1x::doorbell
