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

// The doorbell BAR (docs/Hardware/AMD/AmdgpuCore.md 4.4): the fixed slot assignments of each generation, the conversion of a 64-bit doorbell
// value to its 32-bit slot and byte offset, and the size of the kernel's part of the BAR. Pure functions and constant tables.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"

namespace hardware::amd_core {

enum class DoorbellLayout : uint8_t {
  kNone,      // SI: no doorbell BAR
  kLegacy,    // CIK, VI: values count 32-bit slots
  kVega10,    // Vega 10/12, Raven, Renoir (GC 9.0.1, 9.1.0, 9.2.1, 9.2.2, 9.3.0)
  kVega20,    // Vega 20, Arcturus, Aldebaran (GC 9.4.0, 9.4.1, 9.4.2)
  kNavi10,    // GC 10, 11 and 12.0
  kLayout1,   // GC 9.4.3 class (9.4.3, 9.4.4, 9.5.0)
  kSocV1,     // GC 12.1
};
// Chooses the layout from the family and the GC version (GC version ignored for the legacy families).
DoorbellLayout doorbell_layout_for(Family family, IpVersion gc);

inline constexpr uint16_t kNoDoorbell = 0xFFFF;

// The assigned values of one layout, in the layout's own units (64-bit doorbells from Vega 10 on, 32-bit slots in the legacy layout).
// kNoDoorbell where the layout has no such doorbell.
struct DoorbellAssignment {
  bool is_64bit = true;
  uint16_t kiq = kNoDoorbell, hiq = kNoDoorbell, diq = kNoDoorbell;
  uint16_t compute_first = kNoDoorbell;               // compute rings 0 to 7 are compute_first + n
  uint16_t mes_ring0 = kNoDoorbell, mes_ring1 = kNoDoorbell;
  uint16_t user_first = kNoDoorbell, user_last = kNoDoorbell;   // user (compute) queues
  uint16_t xcc_range = kNoDoorbell;                   // size of the per-XCC range (layout 1, SOC v1.0)
  uint16_t gfx_ring0 = kNoDoorbell, gfx_ring1 = kNoDoorbell;
  uint16_t gfx_user_first = kNoDoorbell, gfx_user_last = kNoDoorbell;
  uint16_t sdma_first = kNoDoorbell, sdma_last = kNoDoorbell;    // the SDMA range
  uint16_t sdma_step = 0;                             // distance between engines (0: the document gives only the range)
  uint8_t sdma_engines = 0;                           // engines the per-engine formula covers
  uint16_t sdma_high_priority_offset = 0;             // Vega 10: the high-priority doorbell of engine n is its doorbell + 1 (0: none)
  uint16_t ih_ring0 = kNoDoorbell;                    // ring 1 and 2 (where they exist) follow: + 1, + 2
  uint8_t ih_rings = 0;
  uint16_t vcn_first = kNoDoorbell, vcn_last = kNoDoorbell;
  uint16_t vce_first = kNoDoorbell, vce_last = kNoDoorbell;
  uint16_t vpe = kNoDoorbell;
  uint16_t second_xcc_kiq = kNoDoorbell, second_xcc_compute = kNoDoorbell, second_aid_sdma = kNoDoorbell;
  uint16_t highest = 0;
};
const DoorbellAssignment& doorbell_assignment(DoorbellLayout layout);

// The value of SDMA engine `engine` (and false where the layout has no per-engine formula or no such engine).
[[nodiscard]] bool sdma_doorbell(DoorbellLayout layout, uint32_t engine, uint16_t* value);
// The 32-bit slot index of a value: twice the value in a 64-bit layout, the value itself in the legacy layout.
uint32_t doorbell_slot(DoorbellLayout layout, uint32_t value);
inline uint64_t doorbell_byte_offset(DoorbellLayout layout, uint32_t value) { return uint64_t{doorbell_slot(layout, value)} * 4; }

// The kernel's part of the BAR (4.4).
struct DoorbellArea {
  uint32_t kernel_slots = 0;       // 32-bit slots the kernel's fixed assignments take, rounded up to a CPU page
  uint32_t mes_first_slot = 0;     // the page after them, for the MES's own kernel use (ring tests)
  uint32_t user_first_slot = 0;    // the first slot handed to user queues (page granular)
  uint32_t total_slots = 0;        // the BAR's size in 32-bit slots
};
// False when the layout has no doorbells, the page size is not a multiple of 4 or the kernel area does not fit in the BAR.
[[nodiscard]] bool doorbell_area(DoorbellLayout layout, uint64_t bar_bytes, uint32_t cpu_page_bytes, DoorbellArea* area);

// The IH doorbells of 14.3 as 32-bit slots: ring 0 `ih << 1`, ring 1 `(ih + 1) << 1`, the retry CAM `(ih + 2) << 1`.
struct IhDoorbells {
  uint32_t ring0 = 0, ring1 = 0, retry_cam = 0;
};
IhDoorbells ih_doorbells(DoorbellLayout layout);

}  // namespace hardware::amd_core
