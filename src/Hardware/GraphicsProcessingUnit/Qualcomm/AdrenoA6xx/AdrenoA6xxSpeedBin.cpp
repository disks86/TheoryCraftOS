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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxSpeedBin.hpp"

namespace hardware::adreno_a6xx {

using driver::FdtNode;
using driver::FdtReader;

namespace {

constexpr uint32_t kMaxCellArguments = 8;   // more #nvmem-cell-cells than this: not a cell reference any binding uses

}  // namespace

SpeedBinCellStatus locate_speed_bin_cell(const FdtReader& tree, FdtNode gpu_node, SpeedBinCell* out) {
  *out = SpeedBinCell{};
  ConstByteView names, cells;
  const bool has_names = tree.property(gpu_node, "nvmem-cell-names", &names);
  const bool has_cells = tree.property(gpu_node, "nvmem-cells", &cells);
  if (!has_names) return SpeedBinCellStatus::Absent;
  // Which entry of the name list is ours.
  const uint32_t name_count = FdtReader::string_count(names);
  uint32_t wanted = name_count;
  for (uint32_t i = 0; i < name_count; ++i) {
    StringView name;
    if (!FdtReader::string_at(names, i, &name)) [[unlikely]] return SpeedBinCellStatus::Malformed;
    if (name.equals(kSpeedBinCellName)) {
      wanted = i;
      break;
    }
  }
  if (wanted == name_count) return SpeedBinCellStatus::Absent;
  if (!has_cells || cells.size() % 4 != 0) [[unlikely]] return SpeedBinCellStatus::Malformed;

  // Walk the references: a phandle, then the provider's #nvmem-cell-cells arguments (none on the cells of a QFPROM).
  const uint64_t words = cells.size() / 4;
  uint64_t at = 0;
  FdtNode cell{};
  for (uint32_t i = 0; i <= wanted; ++i) {
    uint32_t phandle = 0;
    if (at >= words || !FdtReader::cell(cells, at, &phandle) || phandle == 0) [[unlikely]] return SpeedBinCellStatus::Malformed;
    const FdtNode node = tree.by_phandle(phandle);
    if (!node.valid()) [[unlikely]] return SpeedBinCellStatus::Malformed;
    uint32_t arguments = 0;
    if (tree.has_property(node, "#nvmem-cell-cells") && !tree.read_u32(node, "#nvmem-cell-cells", &arguments)) [[unlikely]] {
      return SpeedBinCellStatus::Malformed;
    }
    if (arguments > kMaxCellArguments || arguments > words - at - 1) [[unlikely]] return SpeedBinCellStatus::Malformed;
    at += 1 + arguments;
    cell = node;
  }

  // The cell: an offset and size in its provider's window.
  uint64_t offset = 0, bytes = 0;
  if (!tree.reg_raw(cell, 0, &offset, &bytes) || bytes == 0 || bytes > kSpeedBinMaxBytes) [[unlikely]] return SpeedBinCellStatus::Malformed;
  const FdtNode provider = tree.parent(cell);
  uint64_t base = 0, window = 0;
  if (!provider.valid() || !tree.reg(provider, 0, &base, &window) || offset >= window || bytes > window - offset || base > ~uint64_t{0} - offset)
      [[unlikely]] {
    return SpeedBinCellStatus::Malformed;
  }
  out->physical = base + offset;
  out->bytes = static_cast<uint32_t>(bytes);

  ConstByteView bits;
  if (tree.property(cell, "bits", &bits)) {
    uint32_t bit_offset = 0, bit_count = 0;
    if (bits.size() != 8 || !FdtReader::cell(bits, 0, &bit_offset) || !FdtReader::cell(bits, 1, &bit_count)) [[unlikely]] {
      return SpeedBinCellStatus::Malformed;
    }
    if (bit_offset > 7 || bit_count == 0 || bit_count > out->bytes * 8 - bit_offset) [[unlikely]] return SpeedBinCellStatus::Malformed;
    out->bit_offset = static_cast<uint8_t>(bit_offset);
    out->bits = static_cast<uint8_t>(bit_count);
  }
  return SpeedBinCellStatus::Found;
}

bool read_speed_bin_cell(driver::IRegisterSpace& window, const SpeedBinCell& cell, uint8_t (&out)[kSpeedBinMaxBytes]) {
  if (cell.bytes == 0 || cell.bytes > kSpeedBinMaxBytes || window.length() < cell.bytes) [[unlikely]] return false;
  uint64_t raw = 0;
  for (uint32_t i = 0; i < cell.bytes; ++i) raw |= uint64_t{window.read8(i)} << (8 * i);
  if (cell.bits != 0) {
    raw >>= cell.bit_offset;
    raw &= (uint64_t{1} << cell.bits) - 1;
  }
  for (uint32_t i = 0; i < kSpeedBinMaxBytes; ++i) out[i] = static_cast<uint8_t>(raw >> (8 * i));
  return true;
}

}  // namespace hardware::adreno_a6xx
