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

// The subchannels nouveau and Mesa use on Fermi (docs/Hardware/Nvidia/NVC0Fermi.md 10.6 and 11.5 step 1), shared by the channel code
// (NvFermiFifo) and the method streams (NvFermiScreen, NvFermiShaders, the graphics device).
#pragma once
#include <stdint.h>

namespace hardware::nv_fermi {

inline constexpr uint8_t kNvfSubc3d = 0;
inline constexpr uint8_t kNvfSubcCompute = 1;
inline constexpr uint8_t kNvfSubcM2mf = 2;
inline constexpr uint8_t kNvfSubc2d = 3;
inline constexpr uint8_t kNvfSubcCopy = 4;
inline constexpr uint8_t kNvfSubcSoftware = 7;

}  // namespace hardware::nv_fermi
