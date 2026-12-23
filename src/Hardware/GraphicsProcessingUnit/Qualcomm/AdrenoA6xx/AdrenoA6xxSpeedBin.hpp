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

// The `speed_bin` nvmem cell of an Adreno A6xx GPU node (docs/Hardware/Qualcomm/AdrenoA6xx.md 4.2 and 7.1 step 2): found through the node's
// `nvmem-cell-names` / `nvmem-cells`, located in its provider (the QFPROM node whose child it is: the cell's `reg` is an offset and size in
// the provider's window, `bits` an optional <bit offset, bit count>), and read byte by byte as the little-endian value the speed-bin table
// maps.
//
// The platform bus describes nodes with a compatible only, and the cell node has none, so the cell is read from the device-tree blob the bus
// was built from (driver::uefi_device_tree). The blob is untrusted input: every property goes through FdtReader's bounds-checked accessors and
// every size and offset is checked here before it is used.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/Fdt.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_a6xx {

inline constexpr StringView kSpeedBinCellName = "speed_bin";
inline constexpr uint32_t kSpeedBinMaxBytes = 4;   // read_speed_bin takes a little-endian u32 at most

struct SpeedBinCell {
  uint64_t physical = 0;     // the first byte of the cell (provider window + reg offset)
  uint32_t bytes = 0;        // 1..4
  uint8_t bit_offset = 0;    // `bits`: the value starts this many bits into the first byte (0..7)
  uint8_t bits = 0;          // and is this many bits wide (bytes x 8 - bit_offset at most); 0: no `bits`, the whole cell
};

enum class SpeedBinCellStatus : uint8_t {
  Found,
  Absent,      // the node names no `speed_bin` cell: every OPP is usable (7.1 step 2)
  Malformed,   // names and cells disagree, the phandle leads nowhere, the cell or its provider has no usable `reg`, `bits` impossible
};

// Finds the cell of the GPU node at `gpu_node` (driver::PlatformDevice::node) in `tree`.
[[nodiscard]] SpeedBinCellStatus locate_speed_bin_cell(const driver::FdtReader& tree, driver::FdtNode gpu_node, SpeedBinCell* out);

// Reads the cell from a window that maps exactly `cell.bytes` bytes at `cell.physical` (one read8 per byte, low byte first, as nvmem cells are
// stored), applies `bits`, and writes the value as `cell.bytes` little-endian bytes to `out`. False when the window is shorter than the cell.
[[nodiscard]] bool read_speed_bin_cell(driver::IRegisterSpace& window, const SpeedBinCell& cell, uint8_t (&out)[kSpeedBinMaxBytes]);

}  // namespace hardware::adreno_a6xx
