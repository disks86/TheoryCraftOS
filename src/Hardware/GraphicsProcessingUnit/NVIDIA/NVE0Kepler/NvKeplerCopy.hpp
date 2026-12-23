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

// The copy engines of a Kepler GPU outside their channels (docs/Hardware/Nvidia/NVE0Kepler.md 5.6, 7.9, 13.1, 14.6): the per-instance
// interrupt with the launch-error decode. Copy engines need no init beyond their PMC_ENABLE bit (7.9); their methods (class 0xa0b5) go
// through a channel.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"

namespace hardware::nv_kepler {

inline constexpr uint32_t kNvKeplerCopyEngines = 3;
inline constexpr uint32_t kNvKeplerCeBlockpipe = 0x1, kNvKeplerCeNonblockpipe = 0x2, kNvKeplerCeLaunchError = 0x4;

// The launch error codes of 13.1 (0x104f14 + inst * 0x1000 bits 3:0); null for a code the table does not list.
const char* nvk_ce_launch_error_name(uint32_t code);

struct NvKeplerCeIntr {
  uint32_t status = 0;          // +0x908 & +0x904
  bool blockpipe = false;
  bool nonblockpipe = false;
  bool launch_error = false;
  uint32_t launch_code = 0;     // +0xf14 bits 3:0 when LAUNCHERR was pending
  uint32_t other = 0;           // bits 14.6 does not name (acknowledged)
};

// 14.6 for copy engine `instance` (0-2): status & enable; BLOCKPIPE and NONBLOCKPIPE reported; LAUNCHERR's code read and +0xf14 cleared
// (written 0); every pending bit acknowledged by writing it to +0x908. BadArgument for an instance past 2, DeviceLost for an all-ones
// status (nothing written).
[[nodiscard]] NvKeplerStatus nvk_ce_intr(driver::IRegisterSpace& bar0, uint32_t instance, NvKeplerCeIntr* out);

}  // namespace hardware::nv_kepler
