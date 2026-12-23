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

// The PGRAPH ports the golden-context build pushes its lists through, and the GR idle wait (docs/Hardware/Nvidia/MaxwellPascal.md sections
// 11.1 and 11.4): the bundle port (0x400200..0x40020c, with the GO_IDLE wait and the per-bundle busy poll) and the method-default port
// (0x404488 / 0x40448c). The lists come from the generated GM107 tables (NvMaxwellGrLists.hpp) or, on GM200 and later, from the firmware
// files sw_bundle_init / sw_method_init (8.1), parsed into the same entry type.
//
// Not synchronized: only the PGRAPH bring-up (golden context, 7.10) uses them, under the device's lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrLists.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_maxwell {

inline constexpr uint32_t kMaxGrEngineId = 15;   // PTOP's engine ID field is 4 bits (5.3)

// 11.4: GR is idle when PMC_ENABLE bit 12 is clear (GR disabled), or when 0x40060c bit 0 is clear and the GR engine's PFIFO status
// (0x002640 + 8 * engine) has no context switch in progress (bit 15). 0x400700 is read first on every try to refresh the engine status.
// Timeout after 2 s; DeviceLost / PrivError for dead reads; BadArgument for an engine ID above 15.
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_wait_idle(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t gr_engine);

// 11.1 bundle port: 0x400208 = 0x80000000; for every write of every entry (address A + i * stride for i < count) the data to 0x400204 when it
// differs from the last one written (or is the first), A to 0x400200, the GR idle wait after a GO_IDLE bundle (A & 0xffff == 0xe100), then
// 0x400700 bit 2 polled clear for 2 s; finally 0x400208 = 0, also when a wait failed. The lists of these chips carry 32-bit data, so the
// high data word 0x40020c is never written. BadArgument (before anything is written) for an entry with a count of 0 or whose last address
// does not fit 32 bits.
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_send_bundles(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t gr_engine,
                                                        ArrayView<const NvMaxwellGrListEntry> bundles);

// 11.1 method-default port: for every write (method byte offset M = address + i * stride, class C = klass) the data to 0x40448c when it
// differs from the last one (or is the first), then 0x404488 = 0x80000000 | C | (M << 14). BadArgument (nothing written) for an entry with
// a count of 0, a class of 0, a method offset that is not a multiple of 4 or reaches 0x4000 (the 12-bit method index of bits 27:16).
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_send_method_defaults(driver::IRegisterSpace& bar0, ArrayView<const NvMaxwellGrListEntry> methods);

}  // namespace hardware::nv_maxwell
