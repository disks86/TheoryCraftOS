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

// The display registers of docs/Hardware/AMD/EvergreenNorthernIslands.md 12.2, 12.3 and 12.5 (first part) against the register model:
// hot-plug pins, FMT dithering and truncation, the line-buffer split with the DMIF allocation on every DCE generation, and the page flip
// of 12.2 with its read-back (6.2) through RadeonKmsCore's scan-out on an Evergreen chip.
#include <stdint.h>
#include <stdio.h>
#include "FakeAmdEvergreenGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScanout.hpp"

using namespace hardware::amd_evergreen;
using drivertest::FakeAmdEvergreenGpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kCypress = 0x6898, kCedar = 0x68E8, kBarts = 0x6738, kSumo = 0x9640, kAruba = 0x9900;

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

void hot_plug() {
  FakeAmdEvergreenGpu gpu(chip(kCypress));
  const uint32_t control_value = 0x9C4 | (0xFAu << 16) | (1u << 28);
  for (uint32_t pin = 0; pin < 6; ++pin) {
    const uint32_t status = 0x601C + 0xC * pin, int_control = 0x6020 + 0xC * pin, control = 0x6024 + 0xC * pin;
    gpu.mmio.poke(status, 2);               // connected
    gpu.mmio.poke(int_control, (1u << 8) | (1u << 16));
    CHECK(hpd_init(gpu.hw, pin, false));
    CHECK(gpu.mmio.peek(control) == control_value && gpu.mmio.peek(int_control) == (1u << 16));   // interrupt on disconnect
    bool connected = false;
    CHECK(hpd_sense(gpu.hw, pin, &connected) && connected);
    gpu.mmio.poke(status, 0x101);           // unplugged (interrupt and RX bits are not the sense)
    CHECK(hpd_sense(gpu.hw, pin, &connected) && !connected);
    CHECK(hpd_set_polarity(gpu.hw, pin) && gpu.mmio.peek(int_control) == ((1u << 8) | (1u << 16)));
    CHECK(hpd_fini(gpu.hw, pin) && gpu.mmio.peek(control) == 0);
  }
  // eDP and LVDS: the pin stays off, the polarity is still armed.
  gpu.mmio.clear_log();
  gpu.mmio.poke(0x6024, 0);
  CHECK(hpd_init(gpu.hw, 0, true) && gpu.mmio.writes_to(0x6024).empty() && gpu.mmio.writes_to(0x6020).size() == 1);
  // Bad pins.
  gpu.mmio.clear_log();
  bool connected = true;
  CHECK(!hpd_init(gpu.hw, 6, false) && !hpd_fini(gpu.hw, 6) && !hpd_set_polarity(gpu.hw, 7) && !hpd_sense(gpu.hw, 6, &connected) &&
        !connected && gpu.mmio.write_count() == 0);
}

void fmt() {
  FakeAmdEvergreenGpu gpu(chip(kCypress));
  struct Row { uint32_t bpc; bool dither; uint32_t value; };
  const Row rows[] = {
      {6, true, (1u << 13) | (1u << 15) | (1u << 8)},
      {6, false, 1u},
      {8, true, (1u << 13) | (1u << 15) | (1u << 14) | (1u << 8) | (1u << 12)},
      {8, false, 1u | (1u << 4)},
      {10, true, 0},
      {10, false, 0},
      {12, false, 0},
  };
  for (const Row& row : rows) {
    gpu.mmio.poke(0x6FC8 + 0xB000, 0xDEAD);
    FmtOutput o;
    o.bpc = row.bpc;
    o.dither = row.dither;
    CHECK(program_fmt(gpu.hw, 4, o) && gpu.mmio.peek(0x6FC8 + 0xB000) == row.value);
  }
  gpu.mmio.clear_log();
  FmtOutput skip;
  skip.skip = true;
  FmtOutput unknown;
  unknown.bpc = 0;
  CHECK(!program_fmt(gpu.hw, 0, skip) && !program_fmt(gpu.hw, 0, unknown) && !program_fmt(gpu.hw, 6, FmtOutput{}) &&
        gpu.mmio.write_count() == 0);
  FakeAmdEvergreenGpu cedar(chip(kCedar));   // 4 CRTCs
  CHECK(!program_fmt(cedar.hw, 4, FmtOutput{}) && program_fmt(cedar.hw, 3, FmtOutput{}));
}

void line_buffer() {
  {
    // DCE4: no DMIF; odd CRTCs add 4.
    FakeAmdEvergreenGpu gpu(chip(kCypress));
    CHECK(line_buffer_adjust(gpu.hw, 1, true, false) == 15360 && gpu.mmio.peek(0x6B0C + 0xC00) == 6);
    CHECK(line_buffer_adjust(gpu.hw, 1, true, true) == 7680 && gpu.mmio.peek(0x6B0C + 0xC00) == 4);
    CHECK(line_buffer_adjust(gpu.hw, 2, false, true) == 0 && gpu.mmio.peek(0x6B0C + 0x9800) == 0);
    CHECK(gpu.mmio.writes_to(0xCA0 + 0x20).empty());
    CHECK(line_buffer_adjust(gpu.hw, 6, true, false) == 0);
  }
  {
    // DCE5: DMIF buffers 2 / 1 / 0 with the completion poll; DCE5 widths.
    FakeAmdEvergreenGpu gpu(chip(kBarts));
    for (uint32_t pipe = 0; pipe < 6; ++pipe) {
      const uint32_t reg = 0xCA0 + 0x20 * pipe;
      gpu.mmio.define(reg).on_write([&gpu, reg](uint64_t v) { gpu.mmio.poke(reg, v | 0x10); });
    }
    bool done = false;
    CHECK(line_buffer_adjust(gpu.hw, 0, true, false, &done) == 16384 && done && gpu.mmio.writes_to(0xCA0) == (std::vector<uint64_t>{2}));
    CHECK(line_buffer_adjust(gpu.hw, 3, true, true, &done) == 8192 && done && gpu.mmio.writes_to(0xCA0 + 0x60) == (std::vector<uint64_t>{1}));
    CHECK(gpu.mmio.peek(0x6B0C + 0xA400) == 4);
    CHECK(line_buffer_adjust(gpu.hw, 5, false, false, &done) == 0 && gpu.mmio.writes_to(0xCA0 + 0xA0) == (std::vector<uint64_t>{0}));
  }
  {
    // A DMIF allocation that never completes: reported after usec_timeout.
    FakeAmdEvergreenGpu gpu(chip(kBarts));
    bool done = true;
    CHECK(line_buffer_adjust(gpu.hw, 0, true, false, &done) == 16384 && !done && gpu.time.total_delay_us() >= 100000);
  }
  {
    // DCE4.1 (Sumo): DMIF, DCE4 widths, 2 CRTCs.
    FakeAmdEvergreenGpu gpu(chip(kSumo));
    gpu.mmio.define(0xCA0).on_write([&gpu](uint64_t v) { gpu.mmio.poke(0xCA0, v | 0x10); });
    bool done = false;
    CHECK(line_buffer_adjust(gpu.hw, 0, true, false, &done) == 15360 && done);
    CHECK(line_buffer_adjust(gpu.hw, 2, true, false, &done) == 0);
  }
  {
    // DCE6.1 (Aruba): the split in bits 21:20, no odd offset.
    FakeAmdEvergreenGpu gpu(chip(kAruba));
    gpu.mmio.define(0xCA0 + 0x20).on_write([&gpu](uint64_t v) { gpu.mmio.poke(0xCA0 + 0x20, v | 0x10); });
    bool done = false;
    CHECK(line_buffer_adjust(gpu.hw, 1, true, false, &done) == 16384 && done && gpu.mmio.peek(0x6B0C + 0xC00) == (2u << 20));
    gpu.mmio.define(0xCA0).on_write([&gpu](uint64_t v) { gpu.mmio.poke(0xCA0, v | 0x10); });
    CHECK(line_buffer_adjust(gpu.hw, 0, true, true, &done) == 8192 && gpu.mmio.peek(0x6B0C) == 0);
  }
}

// 12.2: the flip through RadeonKmsCore's scan-out on an Evergreen chip: flip control, pitch in pixels, high then low address, the low
// address read back.
void flip() {
  FakeAmdEvergreenGpu gpu(chip(kCypress));
  hardware::amd_radeon::AmdRadeonScanoutShared shared;
  hardware::amd_radeon::AmdRadeonScanout scanout(gpu.windows, shared, 2);
  const uint32_t o = 0x9800;
  CHECK(scanout.flip(0x12'3456'7800ull, 7680, 4, true));
  CHECK(gpu.mmio.wrote_exactly({{0x6848 + o, 1}, {0x6818 + o, 1920}, {0x681C + o, 0x12}, {0x6810 + o, 0x34567800}}));
  CHECK(gpu.mmio.read_count(0x6810 + o) == 1);
  const auto accesses = gpu.mmio.accesses();
  CHECK(!accesses.empty() && !accesses.back().write && accesses.back().offset == 0x6810 + o);
  gpu.mmio.poke(0x6844 + o, 4);
  CHECK(scanout.flip_pending());
  CHECK(!scanout.flip(0x1001, 7680, 4, false));   // not 256-byte aligned
}

}  // namespace

int main() {
  hot_plug();
  fmt();
  line_buffer();
  flip();
  if (g_failed) {
    printf("AmdEvergreenDisplayTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenDisplayTest: all passed\n");
  return 0;
}
