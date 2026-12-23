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
// The GFX8 chips of docs/Hardware/AMD/VolcanicIslandsPolaris.md section 1.1, in the order of that table. A separate header so that the
// generated tables (AmdPolarisTables.hpp) can name them without the rest of the chip facts.
#pragma once
#include <stdint.h>

namespace hardware::amd_polaris {

enum class Chip : uint8_t { Topaz, Tonga, Fiji, Carrizo, Stoney, Polaris10, Polaris11, Polaris12, VegaM, Count };
inline constexpr uint32_t kChipCount = static_cast<uint32_t>(Chip::Count);

inline constexpr uint16_t kAmdVendorId = 0x1002;

}  // namespace hardware::amd_polaris
