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

// The memory object control state tables of docs/Hardware/Intel/Gen9Skylake.md 9.4: a 64-entry control table per engine (LLC/eLLC
// behaviour) and one L3 table of 64 16-bit entries in 32 registers. Plain registers, not context saved: every engine's control table and
// the L3 table are written by MMIO at start and after every reset (the L3 table together with the render engine, as the reference does).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_skl {

inline constexpr uint32_t kMocsEntries = 64;
inline constexpr uint32_t kL3MocsBase = 0xB020;      // + 4j: entries 2j (bits 15:0) and 2j + 1 (bits 31:16)
inline constexpr uint32_t kL3MocsRegisters = kMocsEntries / 2;
// The indexes user mode puts in MOCS fields (bits 6:1 of the field; the field values are index << 1).
inline constexpr uint32_t kMocsIndexUncached = 0, kMocsIndexPageTable = 1, kMocsIndexCached = 2;
constexpr uint32_t mocs_field(uint32_t index) { return index << 1; }

// The control value of entry `index` (0 to 63) for the device's family; entries the reference leaves undefined copy entry 1.
uint32_t mocs_control(const IntelSklIdentity& identity, uint32_t index);
// The L3 value of entry `index`.
uint16_t mocs_l3(const IntelSklIdentity& identity, uint32_t index);

// Writes the control table of every engine in `engines` and, when the render engine is among them, the L3 table; then reads every
// register back. Invalid when a value did not stick, Dead for all-ones, NoWake when a well could not be woken.
[[nodiscard]] intel_mem::MemStatus program_mocs(intel_mem::IntelMemUncore& uncore, const IntelSklIdentity& identity, EngineMask engines);

}  // namespace hardware::intel_skl
