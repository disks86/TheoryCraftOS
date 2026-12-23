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

// The golden registers of Navi1x.md 7.4: which of the generated tables (AmdNavi1xGoldenTables.hpp) apply to which chip, in which order, and
// how a row is applied (a plain write when the mask is all-ones, else a read-modify-write; the four registers 7.4 names inside RLC safe
// mode, and through the RLC-guarded path on a virtual function), plus the SPM sample-delay tables with their GRBM_GFX_INDEX handling.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGoldenTables.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi1x {

// The tables of one chip, in the order 7.4 applies them.
struct GoldenPlan {
  golden::TableId graphics[2];
  uint8_t graphics_count = 0;
  bool has_spm = false;
  golden::TableId spm{};
  golden::TableId sdma[2];
  uint8_t sdma_count = 0;
};
GoldenPlan golden_plan(Chip chip, bool virtual_function);

// The rows of a table.
ArrayView<const golden::Entry> golden_rows(golden::TableId table);
ArrayView<const golden::SpmEntry> golden_spm_rows(golden::TableId table);

enum class GoldenStatus : uint8_t {
  kOk,
  kSafeModeTimeout,    // the RLC did not acknowledge safe mode for a safe-mode row (the row was written all the same)
  kGuardedWriteFailed, // a virtual function's RLC-guarded write was refused: the rest of the table was not applied
};

// One row (7.4).
[[nodiscard]] GoldenStatus apply_golden_entry(AmdNavi1xGc& gc, const golden::Entry& entry);
// A whole register table, in order. Stops at a refused guarded write; a safe-mode time-out is reported after the table is done.
[[nodiscard]] GoldenStatus apply_golden_table(AmdNavi1xGc& gc, golden::TableId table);
// An SPM table: GRBM_GFX_INDEX bits 31:29 cleared once, bits 23:0 set before each register write (twice for a pair), 0xE0000000 at the
// end, all under the instance lock.
void apply_spm_table(AmdNavi1xGc& gc, golden::TableId table);

// 7.3 step 1: the graphics tables of the chip, then (when `with_spm`; a driver that does not expose SPM may skip them) its SPM table.
[[nodiscard]] GoldenStatus apply_graphics_golden(AmdNavi1xGc& gc, Chip chip, bool with_spm);
// 10.8 / 18 step 9: the SDMA tables (sdma_5 or sdma_5_sriov on Navi 12, then the chip's own).
[[nodiscard]] GoldenStatus apply_sdma_golden(AmdNavi1xGc& gc, Chip chip);

}  // namespace hardware::amd_navi1x
