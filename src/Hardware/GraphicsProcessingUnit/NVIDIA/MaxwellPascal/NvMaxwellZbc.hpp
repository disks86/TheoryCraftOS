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

// Zero-bandwidth clear tables of Maxwell and Pascal (docs/Hardware/Nvidia/MaxwellPascal.md section 11.5, with the entry values and formats
// of docs/Hardware/Nvidia/NVC0Fermi.md 11.8): the PGRAPH half of each scheme (the GM107..GM206 / GM20B write port, the Pascal direct
// tables, the GP102+ stencil table) and a table manager that keeps the PGRAPH and LTC halves equal, reuses equal entries, fills the
// defaults and loads every entry again after a resume (7.5 step 4, 15).
//
// An entry has a format, the data-stream words PGRAPH takes (`ds`) and the words the L2 takes (`l2`); for depth and stencil one word each.
// Index 0 is reserved (no ZBC), entries 1..15 are usable.
//
// NvMaxwellZbc is not synchronized: the device calls it under its lock (user ZBC requests, bring-up, resume).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"

namespace hardware::nv_maxwell {

inline constexpr uint32_t kZbcEntries = 16;          // index 0 reserved
inline constexpr uint32_t kZbcFormatMax = 0x7f;      // the 7-bit format fields of the Pascal tables

// Formats (NVC0Fermi.md 11.8). Depth has one format, FP32.
inline constexpr uint32_t kZbcColorZero = 0x01, kZbcColorUnormOne = 0x02, kZbcColorRf32Gf32Bf32Af32 = 0x04;
inline constexpr uint32_t kZbcDepthFp32 = 0x01;
bool nvmaxwell_zbc_color_format_valid(uint32_t format);

// --- The PGRAPH half (11.5). `index` is 1..15; a format of 0 writes the format alone (the entry is disabled, its data left as it was). ---
// BadArgument for an index outside 1..15 or a format above 0x7f; Unsupported for stencil before GP102 (and GP100).
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_zbc_color(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, uint32_t index, uint32_t format,
                                                     const uint32_t (&ds)[4]);
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_zbc_depth(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, uint32_t index, uint32_t format,
                                                     uint32_t ds);
[[nodiscard]] NvMaxwellStatus nvmaxwell_gr_zbc_stencil(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, uint32_t index, uint32_t format,
                                                       uint32_t ds);

// --- The table manager. ---
struct NvMaxwellZbcColor {
  uint32_t format = 0;
  uint32_t ds[4] = {};
  uint32_t l2[4] = {};
};
struct NvMaxwellZbcValue {
  uint32_t format = 0;
  uint32_t ds = 0;
  uint32_t l2 = 0;
};
enum class NvMaxwellZbcKind : uint8_t { Color, Depth, Stencil };

class NvMaxwellZbc {
 public:
  explicit NvMaxwellZbc(const NvMaxwellChip& chip) : chip_(chip) {}

  // Adds an entry (or finds an equal one: same format and words) and writes both halves at once. `index` receives 1..15. BadArgument for
  // an invalid format (colour: the list of NVC0Fermi.md 11.8; depth: FP32; stencil: 1..0x7f), OutOfMemory when all 15 are taken by other
  // values, Unsupported for stencil without a stencil table; a register failure leaves the slot free.
  [[nodiscard]] NvMaxwellStatus add_color(driver::IRegisterSpace& bar0, const NvMaxwellZbcColor& color, uint32_t* index);
  [[nodiscard]] NvMaxwellStatus add_depth(driver::IRegisterSpace& bar0, const NvMaxwellZbcValue& depth, uint32_t* index);
  [[nodiscard]] NvMaxwellStatus add_stencil(driver::IRegisterSpace& bar0, const NvMaxwellZbcValue& stencil, uint32_t* index);

  // The defaults of NVC0Fermi.md 11.8: colours ZERO 0, UNORM_ONE (ds 1.0f, l2 all-ones), RF32 0.0, RF32 1.0; depths FP32 0.0 and 1.0.
  [[nodiscard]] NvMaxwellStatus add_defaults(driver::IRegisterSpace& bar0);
  // Writes every used entry of every table to PGRAPH and the LTC again (after a resume or a GR reset), and disables the unused ones.
  [[nodiscard]] NvMaxwellStatus reload(driver::IRegisterSpace& bar0);

  // The stored entry of `index` (format 0: free).
  const NvMaxwellZbcColor& color(uint32_t index) const { return colors_[index < kZbcEntries ? index : 0]; }
  const NvMaxwellZbcValue& depth(uint32_t index) const { return depths_[index < kZbcEntries ? index : 0]; }
  const NvMaxwellZbcValue& stencil(uint32_t index) const { return stencils_[index < kZbcEntries ? index : 0]; }
  uint32_t used(NvMaxwellZbcKind kind) const;

 private:
  NvMaxwellStatus write_color(driver::IRegisterSpace& bar0, uint32_t index, const NvMaxwellZbcColor& color);
  NvMaxwellStatus write_value(driver::IRegisterSpace& bar0, NvMaxwellZbcKind kind, uint32_t index, const NvMaxwellZbcValue& value);
  NvMaxwellStatus add_value(driver::IRegisterSpace& bar0, NvMaxwellZbcKind kind, const NvMaxwellZbcValue& value, uint32_t* index);
  NvMaxwellZbcValue* values(NvMaxwellZbcKind kind) { return kind == NvMaxwellZbcKind::Depth ? depths_ : stencils_; }

  NvMaxwellChip chip_;
  NvMaxwellZbcColor colors_[kZbcEntries];
  NvMaxwellZbcValue depths_[kZbcEntries];
  NvMaxwellZbcValue stencils_[kZbcEntries];
};

}  // namespace hardware::nv_maxwell
