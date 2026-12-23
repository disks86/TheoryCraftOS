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

// The ZBC tables of the Maxwell/Pascal unit against section 11.5 of docs/Hardware/Nvidia/MaxwellPascal.md (entry values and formats from
// NVC0Fermi.md 11.8): the Maxwell write port, the Pascal direct tables with their 7-bit format fields, the GP102+ stencil table, the
// manager (both halves written with the same entry, equal entries reused, the defaults, a full table, the reload after resume), and the
// failure paths.
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellLtc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellZbc.hpp"

using namespace hardware::nv_maxwell;
using nvmaxtest::chip;

namespace {

constexpr uint32_t kDs[4] = {0x11, 0x22, 0x33, 0x44};

void test_maxwell_port() {
  for (uint16_t chipset : {0x117, 0x120, 0x12b}) {
    nvmaxtest::Bar0 bar0;
    CHECK(nvmaxwell_gr_zbc_color(chip(chipset), bar0, 3, 0x28, kDs) == NvMaxwellStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x405804, 0x11}, {0x405808, 0x22}, {0x40580c, 0x33}, {0x405810, 0x44},
                              {0x405814, 0x28}, {0x405820, 3}, {0x405824, 4}}));
    bar0.clear_log();
    CHECK(nvmaxwell_gr_zbc_color(chip(chipset), bar0, 3, 0, kDs) == NvMaxwellStatus::Ok);   // disable: no data words
    CHECK(bar0.wrote_exactly({{0x405814, 0}, {0x405820, 3}, {0x405824, 4}}));
    bar0.clear_log();
    CHECK(nvmaxwell_gr_zbc_depth(chip(chipset), bar0, 15, 1, 0x3f800000) == NvMaxwellStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x405818, 0x3f800000}, {0x40581c, 1}, {0x405820, 15}, {0x405824, 5}}));
    bar0.clear_log();
    CHECK(nvmaxwell_gr_zbc_stencil(chip(chipset), bar0, 1, 1, 0) == NvMaxwellStatus::Unsupported);
    CHECK(bar0.writes().empty());
  }
}

void test_pascal_tables() {
  nvmaxtest::Bar0 bar0;
  const NvMaxwellChip c = chip(0x134);
  bar0.poke(0x418104, 0xffffffff);
  CHECK(nvmaxwell_gr_zbc_color(c, bar0, 6, 0x28, kDs) == NvMaxwellStatus::Ok);   // z = 5: word 1, field 1 (bits 13:7)
  CHECK(bar0.wrote_exactly({{0x418010 + 20, 0x11}, {0x41804c + 20, 0x22}, {0x418088 + 20, 0x33}, {0x4180c4 + 20, 0x44},
                            {0x418104, (0xffffffffu & ~(0x7fu << 7)) | (0x28u << 7)}}));
  bar0.clear_log();
  CHECK(nvmaxwell_gr_zbc_depth(c, bar0, 15, 1, 0x3f800000) == NvMaxwellStatus::Ok);   // z = 14: word 3, field 2 (bits 20:14)
  CHECK(bar0.wrote_exactly({{0x418110 + 56, 0x3f800000}, {0x41814c + 12, 1u << 14}}));
  bar0.clear_log();
  CHECK(nvmaxwell_gr_zbc_stencil(c, bar0, 1, 2, 0xff) == NvMaxwellStatus::Ok);          // z = 0
  CHECK(bar0.wrote_exactly({{0x41815c, 0xff}, {0x418198, 2}}));
  bar0.clear_log();
  CHECK(nvmaxwell_gr_zbc_color(c, bar0, 6, 0, kDs) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x418104, 0xffffffffu & ~(0x7fu << 7)}}));
  CHECK(nvmaxwell_gr_zbc_stencil(chip(0x130), bar0, 1, 2, 0) == NvMaxwellStatus::Unsupported);   // GP100: no stencil table
  CHECK(nvmaxwell_gr_zbc_stencil(chip(0x13b), bar0, 1, 2, 0) == NvMaxwellStatus::Ok);
}

void test_bad_arguments() {
  nvmaxtest::Bar0 bar0;
  for (uint16_t chipset : {0x117, 0x134}) {
    CHECK(nvmaxwell_gr_zbc_color(chip(chipset), bar0, 0, 1, kDs) == NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_gr_zbc_color(chip(chipset), bar0, 16, 1, kDs) == NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_gr_zbc_color(chip(chipset), bar0, 1, 0x80, kDs) == NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_gr_zbc_depth(chip(chipset), bar0, 0, 1, 0) == NvMaxwellStatus::BadArgument);
  }
  CHECK(nvmaxwell_gr_zbc_stencil(chip(0x134), bar0, 16, 1, 0) == NvMaxwellStatus::BadArgument);
  CHECK(bar0.writes().empty());
  CHECK(nvmaxwell_zbc_color_format_valid(0x40));
  CHECK(!nvmaxwell_zbc_color_format_valid(0x03));
  CHECK(!nvmaxwell_zbc_color_format_valid(0));
}

void test_manager_defaults_and_reuse() {
  nvmaxtest::Bar0 bar0;
  NvMaxwellZbc zbc(chip(0x124));
  CHECK(zbc.add_defaults(bar0) == NvMaxwellStatus::Ok);
  CHECK_EQ(zbc.used(NvMaxwellZbcKind::Color), 4u);
  CHECK_EQ(zbc.used(NvMaxwellZbcKind::Depth), 2u);
  CHECK_EQ(zbc.used(NvMaxwellZbcKind::Stencil), 0u);
  CHECK_EQ(zbc.color(2).format, kZbcColorUnormOne);
  CHECK_EQ(zbc.color(2).ds[0], 0x3f800000u);
  CHECK_EQ(zbc.color(2).l2[3], 0xffffffffu);
  CHECK_EQ(zbc.depth(2).ds, 0x3f800000u);
  // Entry 2 went to both halves: GR port then LTC with the l2 words.
  CHECK(bar0.wrote_in_order({{0x405814, 2}, {0x405820, 2}, {0x405824, 4}, {reg::kLtcZbcIndex, 2}, {reg::kLtcZbcColor, 0xffffffff},
                             {reg::kLtcZbcColor + 12, 0xffffffff}}));
  CHECK_EQ(bar0.writes_to(0x405824).size(), 6u);

  // An equal entry is found, not added; a new one takes the next slot.
  const uint64_t writes = bar0.write_count();
  uint32_t index = 0;
  CHECK(zbc.add_color(bar0, {kZbcColorUnormOne, {0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000}, {~0u, ~0u, ~0u, ~0u}}, &index) ==
        NvMaxwellStatus::Ok);
  CHECK_EQ(index, 2u);
  CHECK_EQ(bar0.write_count(), writes);
  CHECK(zbc.add_color(bar0, {0x28, {1, 2, 3, 4}, {5, 6, 7, 8}}, &index) == NvMaxwellStatus::Ok);
  CHECK_EQ(index, 5u);
  CHECK(zbc.add_depth(bar0, {kZbcDepthFp32, 0x3f000000, 0x3f000000}, &index) == NvMaxwellStatus::Ok);
  CHECK_EQ(index, 3u);
  CHECK(zbc.add_stencil(bar0, {1, 0, 0}, &index) == NvMaxwellStatus::Unsupported);   // GM204 has no stencil table
}

void test_manager_full_and_invalid() {
  nvmaxtest::Bar0 bar0;
  NvMaxwellZbc zbc(chip(0x136));
  uint32_t index = 0;
  for (uint32_t i = 1; i <= 15; ++i) {
    CHECK(zbc.add_stencil(bar0, {1, i, i}, &index) == NvMaxwellStatus::Ok);
    CHECK_EQ(index, i);
  }
  CHECK(bar0.wrote_in_order({{0x41815c + 4 * 14, 15}, {reg::kLtcZbcIndex, 15}, {reg::kLtcZbcStencil, 15}}));
  CHECK(zbc.add_stencil(bar0, {1, 99, 99}, &index) == NvMaxwellStatus::OutOfMemory);
  CHECK(zbc.add_stencil(bar0, {1, 7, 7}, &index) == NvMaxwellStatus::Ok);   // still found
  CHECK_EQ(index, 7u);
  CHECK(zbc.add_color(bar0, {0x03, {}, {}}, &index) == NvMaxwellStatus::BadArgument);
  CHECK(zbc.add_color(bar0, {0x01, {}, {}}, nullptr) == NvMaxwellStatus::BadArgument);
  CHECK(zbc.add_depth(bar0, {0x02, 0, 0}, &index) == NvMaxwellStatus::BadArgument);
  CHECK(zbc.add_stencil(bar0, {0, 0, 0}, &index) == NvMaxwellStatus::BadArgument);
  CHECK(zbc.add_stencil(bar0, {0x80, 0, 0}, &index) == NvMaxwellStatus::BadArgument);

  // A register failure leaves the slot free.
  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  NvMaxwellZbc broken(chip(0x134));
  CHECK(broken.add_color(dead, {0x01, {}, {}}, &index) == NvMaxwellStatus::DeviceLost);
  CHECK_EQ(broken.used(NvMaxwellZbcKind::Color), 0u);
}

void test_reload() {
  nvmaxtest::Bar0 bar0;
  NvMaxwellZbc zbc(chip(0x134));
  CHECK(zbc.add_defaults(bar0) == NvMaxwellStatus::Ok);
  uint32_t index = 0;
  CHECK(zbc.add_stencil(bar0, {1, 0xff, 0xff}, &index) == NvMaxwellStatus::Ok);
  nvmaxtest::Bar0 resumed;   // the registers lost everything
  CHECK(zbc.reload(resumed) == NvMaxwellStatus::Ok);
  // Every entry written again with its values; the unused ones disabled.
  CHECK_EQ(resumed.peek(0x41804c + 4 * 1), 0x3f800000u);                       // colour 2, word 1
  CHECK_EQ((resumed.peek(0x418100) >> 7) & 0x7f, uint64_t{kZbcColorUnormOne});  // colour 2 format (z = 1)
  CHECK_EQ((resumed.peek(0x418100) >> 21) & 0x7f, uint64_t{kZbcColorRf32Gf32Bf32Af32});   // colour 4 (z = 3)
  CHECK_EQ(resumed.peek(0x418104), 0u);                                          // colours 5..8 disabled
  CHECK_EQ(resumed.peek(0x418110 + 4), 0x3f800000u);                             // depth 2
  CHECK_EQ(resumed.peek(0x41815c), 0xffu);                                       // stencil 1
  CHECK_EQ(resumed.peek(0x418198) & 0x7f, 1u);
  CHECK(resumed.wrote_in_order({{reg::kLtcZbcIndex, 2}, {reg::kLtcZbcColor, 0xffffffff}}));
  CHECK(resumed.wrote_in_order({{reg::kLtcZbcIndex, 15}, {reg::kLtcZbcStencil, 0}}));
  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  CHECK(zbc.reload(dead) == NvMaxwellStatus::DeviceLost);
}

}  // namespace

int main() {
  test_maxwell_port();
  test_pascal_tables();
  test_bad_arguments();
  test_manager_defaults_and_reuse();
  test_manager_full_and_invalid();
  test_reload();
  return nvmaxtest::report("NvMaxwellZbcTest");
}
