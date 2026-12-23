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

// The copy-engine interrupts of Maxwell and Pascal (docs/Hardware/Nvidia/MaxwellPascal.md section 13.1): the status of one CE instance in
// the scheme of its chip (GM107..GM206 and GM20B at 0x104904 + 0x1000 * i, Pascal at 0x10440c + 0x80 * i), the launch error, and the
// clear. The copy engines themselves are PFIFO engines found through PTOP (MemoryAndFifo); their methods are the class headers'.
//
// Called from the deferred work of the PMC interrupt with the CE's PTOP bit set; not synchronized (one CE is serviced by one thread).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"

namespace hardware::nv_maxwell {

inline constexpr uint32_t kMaxCeInstances = 8;   // the CE masks of 1.3 fit 6 bits; the Pascal stride of 0x80 leaves room for 8

// Status bits (13.1).
inline constexpr uint32_t kCeBlockpipe = 1u << 0, kCeNonblockpipe = 1u << 1, kCeLaunchErr = 1u << 2;
inline constexpr uint32_t kCeKnownBits = kCeBlockpipe | kCeNonblockpipe | kCeLaunchErr;

// The Pascal launch error codes (13.1); nullptr for a code the document does not name.
const char* nvmaxwell_ce_launch_error_name(uint32_t code);

struct NvMaxwellCeEvent {
  uint8_t instance = 0;
  uint32_t status = 0;          // the status word as read, written back to clear it
  uint32_t mask = 0;            // the instance's interrupt mask register (reported only)
  bool launch_error = false;    // LAUNCHERR was set: launch_error_value is valid
  uint32_t launch_error_value = 0;   // GM107..GM206 / GM20B: the whole register (the document gives no fields; cleared by writing 0)
  uint32_t launch_error_code = 0;    // Pascal: bits 3:0 of the register; Maxwell: equal to launch_error_value & 0xf for logging only
  uint32_t unknown_bits() const { return status & ~kCeKnownBits; }
};

// Reads instance `instance`'s status; when non-zero, records it, reads (and on Maxwell clears) the launch error, and writes the status back
// to clear it. Ok with status 0 when the instance had nothing pending. BadArgument for an instance the chip's copy-engine mask (1.3, after
// the fuses: `ce_mask`) does not have; DeviceLost / PrivError for a dead read (nothing written).
[[nodiscard]] NvMaxwellStatus nvmaxwell_ce_intr(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, uint32_t ce_mask, uint32_t instance,
                                                NvMaxwellCeEvent* event);

}  // namespace hardware::nv_maxwell
