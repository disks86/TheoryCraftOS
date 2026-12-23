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

// Host test of the `speed_bin` nvmem cell (docs/Hardware/Qualcomm/AdrenoA6xx.md 4.2, 7.1 step 2): the cell found by name among several,
// with and without `bits` and #nvmem-cell-cells arguments, its QFPROM address, the byte-by-byte little-endian read with the bit field, every
// malformed tree (truncation of the properties, bad phandles, impossible sizes and bit fields), bit flips of the cell list, and a short window.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FdtBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxSpeedBin.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using driver::FdtNode;
using driver::FdtReader;
using drivertest::FdtBuilder;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

ConstByteView view_of(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

class Bytes final : public driver::IRegisterSpace {
 public:
  explicit Bytes(std::vector<uint8_t> b) : bytes(std::move(b)) {}
  uint64_t read(uint64_t offset, uint8_t width) override {
    uint64_t v = 0;
    for (uint8_t i = 0; i < width; ++i) v |= offset + i < bytes.size() ? uint64_t{bytes[offset + i]} << (8 * i) : 0;
    reads += 1;
    return v;
  }
  void write(uint64_t, uint8_t, uint64_t) override { ++writes; }
  uint64_t length() const override { return bytes.size(); }
  std::vector<uint8_t> bytes;
  uint32_t reads = 0, writes = 0;
};

struct TreeShape {
  std::vector<uint32_t> nvmem_cells = {0x51, 0x50};
  std::vector<std::string> names = {"other", "speed_bin"};
  std::vector<uint32_t> speed_reg = {0x2015, 0x1};
  std::vector<uint32_t> speed_bits = {};      // empty: no `bits`
  bool other_has_args = false;                // the "other" cell takes one argument (#nvmem-cell-cells = 1)
  bool with_names = true, with_cells = true;
  std::vector<uint32_t> qfprom_reg = {0, 0x784000, 0, 0x3000};
};

std::vector<uint8_t> build(const TreeShape& t, uint32_t* gpu_offset) {
  FdtBuilder b;
  b.begin_node("");
  b.prop_u32("#address-cells", 2).prop_u32("#size-cells", 2);
  b.prop_strings("compatible", {"qcom,sm8150"});
  b.begin_node("qfprom@784000");
  b.prop_strings("compatible", {"qcom,sm8150-qfprom", "qcom,qfprom"});
  b.prop_cells("reg", t.qfprom_reg);
  b.prop_u32("#address-cells", 1).prop_u32("#size-cells", 1);
  b.begin_node("other@100");
  b.prop_cells("reg", {0x100, 0x2});
  b.prop_u32("phandle", 0x51);
  if (t.other_has_args) b.prop_u32("#nvmem-cell-cells", 1);
  b.end_node();
  b.begin_node("gpu_speed_bin@2015");
  b.prop_cells("reg", t.speed_reg);
  if (!t.speed_bits.empty()) b.prop_cells("bits", t.speed_bits);
  b.prop_u32("phandle", 0x50);
  b.end_node();
  b.end_node();
  b.begin_node("gpu@2c00000");
  b.prop_strings("compatible", {"qcom,adreno-640.1", "qcom,adreno"});
  if (t.with_cells) b.prop_cells("nvmem-cells", t.nvmem_cells);
  if (t.with_names) b.prop_strings("nvmem-cell-names", t.names);
  b.end_node();
  b.end_node();
  std::vector<uint8_t> blob = b.finish();
  FdtReader tree;
  *gpu_offset = 0;
  if (tree.open(view_of(blob))) *gpu_offset = tree.find_compatible("qcom,adreno").offset;
  return blob;
}

SpeedBinCellStatus locate(const TreeShape& t, SpeedBinCell* cell) {
  uint32_t gpu = 0;
  const std::vector<uint8_t> blob = build(t, &gpu);
  FdtReader tree;
  if (!tree.open(view_of(blob)) || gpu == 0) {
    printf("FAILED: tree did not open\n");
    ++g_failed;
    return SpeedBinCellStatus::Malformed;
  }
  return locate_speed_bin_cell(tree, FdtNode{gpu}, cell);
}

void test_locate() {
  SpeedBinCell c;
  TreeShape t;
  CHECK(locate(t, &c) == SpeedBinCellStatus::Found);
  CHECK_EQ(c.physical, 0x784000u + 0x2015);
  CHECK_EQ(c.bytes, 1u);
  CHECK_EQ(c.bits, 0u);
  // With `bits`, a two-byte cell.
  t.speed_reg = {0x2014, 0x2};
  t.speed_bits = {5, 8};
  CHECK(locate(t, &c) == SpeedBinCellStatus::Found);
  CHECK_EQ(c.physical, 0x786014u);
  CHECK_EQ(c.bytes, 2u);
  CHECK_EQ(c.bit_offset, 5u);
  CHECK_EQ(c.bits, 8u);
  // The other cell takes an argument: the list walk skips it.
  t = TreeShape{};
  t.other_has_args = true;
  t.nvmem_cells = {0x51, 7, 0x50};
  CHECK(locate(t, &c) == SpeedBinCellStatus::Found);
  CHECK_EQ(c.physical, 0x786015u);
  // ... and without the argument the list runs short: malformed.
  t.nvmem_cells = {0x51, 0x50};
  CHECK(locate(t, &c) == SpeedBinCellStatus::Malformed);
  // speed_bin first in the list.
  t = TreeShape{};
  t.names = {"speed_bin", "other"};
  t.nvmem_cells = {0x50, 0x51};
  CHECK(locate(t, &c) == SpeedBinCellStatus::Found);
  CHECK_EQ(c.physical, 0x786015u);

  // Absent: no names, or names without speed_bin (every OPP usable).
  t = TreeShape{};
  t.with_names = false;
  CHECK(locate(t, &c) == SpeedBinCellStatus::Absent);
  t = TreeShape{};
  t.names = {"a", "b"};
  CHECK(locate(t, &c) == SpeedBinCellStatus::Absent);

  // Malformed trees.
  t = TreeShape{};
  t.with_cells = false;
  CHECK(locate(t, &c) == SpeedBinCellStatus::Malformed);
  t = TreeShape{};
  t.nvmem_cells = {0x51};   // one reference for two names
  CHECK(locate(t, &c) == SpeedBinCellStatus::Malformed);
  t = TreeShape{};
  t.nvmem_cells = {0x51, 0x99};   // no such phandle
  CHECK(locate(t, &c) == SpeedBinCellStatus::Malformed);
  t = TreeShape{};
  t.nvmem_cells = {0x51, 0};
  CHECK(locate(t, &c) == SpeedBinCellStatus::Malformed);
  t = TreeShape{};
  t.speed_reg = {0x2015, 0};   // empty cell
  CHECK(locate(t, &c) == SpeedBinCellStatus::Malformed);
  t.speed_reg = {0x2015, 5};   // more than 4 bytes
  CHECK(locate(t, &c) == SpeedBinCellStatus::Malformed);
  t.speed_reg = {0x2fff, 2};   // runs past the QFPROM window
  CHECK(locate(t, &c) == SpeedBinCellStatus::Malformed);
  t.speed_reg = {0x3000, 1};   // starts past it
  CHECK(locate(t, &c) == SpeedBinCellStatus::Malformed);
  t.speed_reg = {0x2015};      // truncated reg
  CHECK(locate(t, &c) == SpeedBinCellStatus::Malformed);
  t = TreeShape{};
  t.speed_bits = {8, 1};       // bit offset beyond the first byte
  CHECK(locate(t, &c) == SpeedBinCellStatus::Malformed);
  t.speed_bits = {0, 0};
  CHECK(locate(t, &c) == SpeedBinCellStatus::Malformed);
  t.speed_bits = {1, 8};       // 9 bits in one byte
  CHECK(locate(t, &c) == SpeedBinCellStatus::Malformed);
  t.speed_bits = {1};          // truncated bits
  CHECK(locate(t, &c) == SpeedBinCellStatus::Malformed);
  t = TreeShape{};
  t.qfprom_reg = {0, 0x784000};   // provider reg truncated
  CHECK(locate(t, &c) == SpeedBinCellStatus::Malformed);

  // Bit flips of the reference list never crash and never yield a cell outside the window.
  t = TreeShape{};
  for (uint32_t word = 0; word < 2; ++word) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      TreeShape f = t;
      f.nvmem_cells[word] ^= 1u << bit;
      const SpeedBinCellStatus s = locate(f, &c);
      if (s == SpeedBinCellStatus::Found) CHECK(c.physical >= 0x784000u && c.physical + c.bytes <= 0x787000u);
    }
  }
}

void test_read() {
  // One byte, no bits.
  SpeedBinCell c;
  c.physical = 0x786015;
  c.bytes = 1;
  Bytes one({0x03});
  uint8_t out[kSpeedBinMaxBytes] = {0xff, 0xff, 0xff, 0xff};
  CHECK(read_speed_bin_cell(one, c, out));
  CHECK(out[0] == 3 && out[1] == 0 && out[2] == 0 && out[3] == 0);
  CHECK_EQ(one.reads, 1u);
  CHECK_EQ(one.writes, 0u);
  // Two bytes, bits <5 8>: (0xa5c3 >> 5) & 0xff = 0x2e.
  c.bytes = 2;
  c.bit_offset = 5;
  c.bits = 8;
  Bytes two({0xc3, 0xa5});
  CHECK(read_speed_bin_cell(two, c, out));
  CHECK_EQ(out[0], 0x2eu);
  CHECK_EQ(out[1], 0u);
  CHECK_EQ(two.reads, 2u);   // byte by byte
  // Four bytes, the whole cell: little-endian.
  c.bytes = 4;
  c.bit_offset = 0;
  c.bits = 0;
  Bytes four({1, 2, 3, 4});
  CHECK(read_speed_bin_cell(four, c, out));
  CHECK(out[0] == 1 && out[1] == 2 && out[2] == 3 && out[3] == 4);
  // A window shorter than the cell, an impossible cell.
  Bytes short_window({1, 2});
  CHECK(!read_speed_bin_cell(short_window, c, out));
  c.bytes = 0;
  CHECK(!read_speed_bin_cell(four, c, out));
  c.bytes = 5;
  CHECK(!read_speed_bin_cell(four, c, out));
}

}  // namespace

int main() {
  test_locate();
  test_read();
  if (g_failed != 0) {
    printf("AdrenoA6xxSpeedBinTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxSpeedBinTest: all passed\n");
  return 0;
}
