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

// The per-chip tables of docs/Hardware/AMD/SouthernSeaIslands.GoldenRegisters.md and how they are applied (main document section 7.2): the
// golden-register and clock-gating tables in the order of 7.2, the MC I/O pairs used with legacy MC firmware (8.1, 8.3), and the RLC
// save/restore lists (15.3).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiTables.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_si {

struct GoldenTable {
  const char* name;                     // the table's name in the companion
  ArrayView<const GoldenEntry> entries;
};
inline constexpr uint32_t kMaxGoldenTables = 4;
struct GoldenSet {
  GoldenTable tables[kMaxGoldenTables];
  uint32_t count = 0;
};
// 7.2: the tables of `chip`, in the order they are applied.
GoldenSet golden_set(Chip chip);

// One table with the companion's rule: mask 0xFFFFFFFF writes the value; any other mask reads the register, clears the mask bits, ORs in
// value & mask and writes the result back. In table order (the clock-gating tables select SEs through GRBM_GFX_INDEX between entries).
void apply_golden_table(AmdSiRegisterAccess& access, ArrayView<const GoldenEntry> entries);
// Every table of the chip (7.2). Called at start-up and after every reset and resume.
void apply_golden_registers(AmdSiRegisterAccess& access, Chip chip);

// 8.1: the MC I/O table the driver supplies for a legacy MC file (36 pairs; the companion gives Hawaii 22); empty for the APUs, which have no MC firmware.
ArrayView<const McIoEntry> mc_io_table(Chip chip);

// 15.3: the RLC save/restore list (Cape Verde on GFX6; Kaveri "spectre", Kabini and Mullins "kalindi" on GFX7); empty for the other chips.
ArrayView<const uint32_t> rlc_save_restore_list(Chip chip);

}  // namespace hardware::amd_si
