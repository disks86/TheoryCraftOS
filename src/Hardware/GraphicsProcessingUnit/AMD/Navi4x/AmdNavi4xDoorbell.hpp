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

// The doorbell layout of docs/Hardware/AMD/Navi4x.md section 4. Indexes are in 64-bit doorbell units: the byte offset in BAR 2 is
// index * 8, and the dword index of a 32-bit slot is index * 2.
#pragma once
#include <stdint.h>

namespace hardware::amd_navi4x::doorbell {

inline constexpr uint32_t kKiq = 0x000;
inline constexpr uint32_t kHiq = 0x001, kDiq = 0x002;
inline constexpr uint32_t kComputeRing0 = 0x003, kComputeRingLast = 0x00A;
inline constexpr uint32_t kMesRing0 = 0x00B, kMesRing1 = 0x00C;
inline constexpr uint32_t kComputeUserQueueFirst = 0x00D, kComputeUserQueueLast = 0x08A;
inline constexpr uint32_t kGfxRing0 = 0x08B, kGfxRing1 = 0x08C;
inline constexpr uint32_t kGfxUserQueueFirst = 0x08D, kGfxUserQueueLast = 0x0FF;
inline constexpr uint32_t kSdmaEngine[4] = {0x100, 0x10A, 0x114, 0x11E};
inline constexpr uint32_t kSdmaSlotsPerEngine = 20;   // 32-bit slots reserved per engine
inline constexpr uint32_t kIhRing0 = 0x178, kIhRing1 = 0x179, kIhRetryCam = 0x17A;
inline constexpr uint32_t kVcnFirst = 0x188, kVcnLast = 0x18F;
inline constexpr uint32_t kVpe = 0x190;
inline constexpr uint32_t kLast = kVpe;

constexpr uint32_t dword_index(uint32_t index) { return index * 2; }
constexpr uint64_t byte_offset(uint32_t index) { return uint64_t{index} * 8; }
// The value of a CP doorbell range register (7.3.2 step 3): (index x 2) << 2.
constexpr uint32_t byte_range_value(uint32_t index) { return (index * 2) << 2; }
// The doorbell BAR must hold every index of the layout.
inline constexpr uint64_t kMinimumBarBytes = byte_offset(kLast + 1);

static_assert(byte_range_value(kGfxRing0) == 0x458 && byte_range_value(kGfxUserQueueLast) == 0x7F8, "7.3.2 step 3");
static_assert(byte_range_value(kKiq) == 0x0 && byte_range_value(kComputeUserQueueLast) == 0x450, "7.3.2 step 3");

}  // namespace hardware::amd_navi4x::doorbell
