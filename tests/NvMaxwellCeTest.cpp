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

// The copy-engine interrupts of the Maxwell/Pascal unit against section 13.1 of docs/Hardware/Nvidia/MaxwellPascal.md: both register
// schemes with their strides, the launch error read (and the Maxwell clear), the write-back of the status, the error code names, and the
// failure paths (instances outside the mask, dead reads).
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellCe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"
#include <string.h>

using namespace hardware::nv_maxwell;
using nvmaxtest::chip;

namespace {

void test_maxwell_scheme() {
  for (uint16_t chipset : {0x117, 0x124, 0x12b}) {
    const NvMaxwellChip c = chip(chipset);
    nvmaxtest::Bar0 bar0;
    const uint32_t i = chipset == 0x12b ? 2 : 0;   // GM20B has CE2 only (mask 0x4)
    const uint32_t base = 0x1000 * i;
    bar0.define(0x104908 + base).write_one_to_clear();
    bar0.poke(0x104908 + base, kCeLaunchErr | kCeBlockpipe);
    bar0.poke(0x104904 + base, 0x7);
    bar0.poke(0x104f14 + base, 0x00000123);
    NvMaxwellCeEvent event;
    CHECK(nvmaxwell_ce_intr(c, bar0, c.ce_mask, i, &event) == NvMaxwellStatus::Ok);
    CHECK_EQ(event.instance, i);
    CHECK_EQ(event.status, kCeLaunchErr | kCeBlockpipe);
    CHECK_EQ(event.mask, 0x7u);
    CHECK(event.launch_error);
    CHECK_EQ(event.launch_error_value, 0x123u);
    CHECK_EQ(event.launch_error_code, 0x3u);
    CHECK_EQ(event.unknown_bits(), 0u);
    CHECK(bar0.wrote_exactly({{0x104f14 + base, 0}, {0x104908 + base, kCeLaunchErr | kCeBlockpipe}}));
    CHECK_EQ(bar0.peek(0x104908 + base), 0u);

    // Nothing pending: nothing written.
    const uint64_t writes = bar0.write_count();
    CHECK(nvmaxwell_ce_intr(c, bar0, c.ce_mask, i, &event) == NvMaxwellStatus::Ok);
    CHECK_EQ(event.status, 0u);
    CHECK_EQ(bar0.write_count(), writes);
  }
  // A non-blocking-pipe interrupt and an unknown bit: no launch error read.
  nvmaxtest::Bar0 bar0;
  bar0.poke(0x104908 + 0x2000, kCeNonblockpipe | 0x100);
  NvMaxwellCeEvent event;
  CHECK(nvmaxwell_ce_intr(chip(0x117), bar0, 0x5, 2, &event) == NvMaxwellStatus::Ok);
  CHECK(!event.launch_error);
  CHECK_EQ(event.unknown_bits(), 0x100u);
  CHECK_EQ(bar0.read_count(0x104f14 + 0x2000), 0u);
  CHECK(bar0.wrote_exactly({{0x104908 + 0x2000, kCeNonblockpipe | 0x100}}));
}

void test_pascal_scheme() {
  for (uint16_t chipset : {0x130, 0x134, 0x138, 0x13b}) {
    const NvMaxwellChip c = chip(chipset);
    const uint32_t i = chipset == 0x130 ? 5 : chipset == 0x13b ? 0 : 3;
    const uint32_t base = 0x80 * i;
    nvmaxtest::Bar0 bar0;
    bar0.poke(0x104410 + base, kCeLaunchErr);
    bar0.poke(0x10440c + base, 0x5);
    bar0.poke(0x104418 + base, 0xfffffff2);
    NvMaxwellCeEvent event;
    CHECK(nvmaxwell_ce_intr(c, bar0, c.ce_mask, i, &event) == NvMaxwellStatus::Ok);
    CHECK(event.launch_error);
    CHECK_EQ(event.launch_error_code, 2u);
    CHECK(strcmp(nvmaxwell_ce_launch_error_name(event.launch_error_code), "INVALID_ALIGNMENT") == 0);
    CHECK(bar0.wrote_exactly({{0x104410 + base, kCeLaunchErr}}));   // the launch error is only read on Pascal
    CHECK_EQ(bar0.read_count(0x104908), 0u);
  }
}

void test_names() {
  CHECK(strcmp(nvmaxwell_ce_launch_error_name(0), "NO_ERR") == 0);
  CHECK(strcmp(nvmaxwell_ce_launch_error_name(0xd), "INVALID_CONFIG") == 0);
  CHECK(nvmaxwell_ce_launch_error_name(0xe) == nullptr);
  CHECK(nvmaxwell_ce_launch_error_name(0xf) == nullptr);
}

void test_failures() {
  nvmaxtest::Bar0 bar0;
  NvMaxwellCeEvent event;
  CHECK(nvmaxwell_ce_intr(chip(0x117), bar0, 0x5, 1, &event) == NvMaxwellStatus::BadArgument);   // CE1 not in GM107's mask
  CHECK(nvmaxwell_ce_intr(chip(0x130), bar0, 0x3f, 8, &event) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_ce_intr(chip(0x130), bar0, 0x3f, 0, nullptr) == NvMaxwellStatus::BadArgument);
  CHECK(bar0.accesses().empty());

  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  CHECK(nvmaxwell_ce_intr(chip(0x124), dead, 0x7, 0, &event) == NvMaxwellStatus::DeviceLost);
  CHECK(dead.writes().empty());

  nvmaxtest::Bar0 pri;
  pri.poke(0x104410, 0xbadf1200);
  CHECK(nvmaxwell_ce_intr(chip(0x134), pri, 0xf, 0, &event) == NvMaxwellStatus::PrivError);
  CHECK(pri.writes().empty());
  pri.poke(0x104410, kCeLaunchErr);
  pri.poke(0x104418, 0xffffffff);
  CHECK(nvmaxwell_ce_intr(chip(0x134), pri, 0xf, 0, &event) == NvMaxwellStatus::DeviceLost);
  CHECK(pri.writes().empty());
}

}  // namespace

int main() {
  test_maxwell_scheme();
  test_pascal_scheme();
  test_names();
  test_failures();
  return nvmaxtest::report("NvMaxwellCeTest");
}
