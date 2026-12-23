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

// The GART of docs/Hardware/AMD/EvergreenNorthernIslands.md 9.3 and 15.8: both paths' enable values, the L1 TLB register sets per
// chip, the Evergreen flush handshake (success, failure, time-out), the Cayman contexts 1-7 and their saved bases, refused
// configurations and the entry format.
#include <stdint.h>
#include <stdio.h>
#include "FakeAmdEvergreenGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenGart.hpp"

using namespace hardware::amd_evergreen;
using drivertest::FakeAmdEvergreenGpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

GartConfig config() {
  GartConfig c;
  c.gtt_start = 0x40000000;
  c.gtt_end = 0x5FFFFFFF;
  c.table_address = 0x3F000000;
  c.dummy_page = 0x12345000;
  c.max_pfn = 1u << 20;
  c.vm_block_size = 9;
  return c;
}

void respond(FakeAmdEvergreenGpu& gpu, uint32_t type) {
  gpu.mmio.define(0x1470).on_write([&gpu, type](uint64_t v) { gpu.mmio.poke(0x1470, (v & 0xF) | (type << 4)); });
}

void evergreen() {
  FakeAmdEvergreenGpu gpu(chip(0x6898));
  respond(gpu, 1);
  AmdEvergreenGart gart(gpu.hw);
  CHECK(gart.enable(config()) && gart.enabled());
  CHECK(gpu.mmio.peek(0x1400) == 0x0001C203 && gpu.mmio.peek(0x1404) == 0 && gpu.mmio.peek(0x1408) == 0x80);
  for (const uint32_t r : {0x2654u, 0x2658u, 0x265Cu, 0x2698u, 0x2234u, 0x2238u, 0x223Cu, 0x2240u}) CHECK(gpu.mmio.peek(r) == 0x0016801B);
  CHECK(gpu.mmio.peek(0x155C) == 0x40000 && gpu.mmio.peek(0x157C) == 0x5FFFF && gpu.mmio.peek(0x153C) == 0x3F000);
  CHECK(gpu.mmio.peek(0x1410) == 0x11 && gpu.mmio.peek(0x1518) == 0x12345 && gpu.mmio.writes_to(0x1414) == std::vector<uint64_t>{0});
  CHECK(gpu.mmio.writes_to(0x5480) == std::vector<uint64_t>{1});
  CHECK(gpu.mmio.writes_to(0x1470) == std::vector<uint64_t>{1});
  CHECK(gpu.mmio.writes_to(0x2064).empty() && gpu.mmio.writes_to(0x1478).empty());
  // Disable (15.8 values).
  gart.disable();
  CHECK(!gart.enabled());
  CHECK(gpu.mmio.peek(0x1410) == 0 && gpu.mmio.peek(0x1414) == 0);
  CHECK(gpu.mmio.peek(0x1400) == 0x0001C002 && gpu.mmio.peek(0x1404) == 0 && gpu.mmio.peek(0x1408) == 0x80);
  for (const uint32_t r : {0x2654u, 0x2698u, 0x2240u}) CHECK(gpu.mmio.peek(r) == ((5u << 15) | (5u << 18)));
}

void flush_results() {
  {
    FakeAmdEvergreenGpu gpu(chip(0x6898));
    respond(gpu, 2);
    AmdEvergreenGart gart(gpu.hw);
    CHECK(!gart.enable(config()));
    CHECK(gart.flush() == TlbFlush::Failed);
  }
  {
    FakeAmdEvergreenGpu gpu(chip(0x6898));
    AmdEvergreenGart gart(gpu.hw);   // no response at all
    CHECK(gart.flush() == TlbFlush::TimedOut);
    CHECK(gpu.time.total_delay_us() >= 100000);
  }
}

void l1_sets() {
  {  // Palm: the FUS copies of TLB0-2, no MD TLB0/1, no TLB3.
    FakeAmdEvergreenGpu gpu(chip(0x9802));
    respond(gpu, 1);
    AmdEvergreenGart gart(gpu.hw);
    CHECK(gart.enable(config()));
    CHECK(gpu.mmio.peek(0x265C) == 0x0016801B && gpu.mmio.peek(0x2660) == 0x0016801B && gpu.mmio.peek(0x2664) == 0x0016801B);
    CHECK(gpu.mmio.writes_to(0x2654).empty() && gpu.mmio.writes_to(0x2658).empty() && gpu.mmio.writes_to(0x2698).empty());
    CHECK(gpu.mmio.peek(0x2240) == 0x0016801B);
  }
  for (const uint16_t d : {0x68E8, 0x68C8, 0x6758, 0x6779}) {   // Cedar, Redwood, Turks, Caicos: no TLB3
    FakeAmdEvergreenGpu gpu(chip(d));
    respond(gpu, 1);
    AmdEvergreenGart gart(gpu.hw);
    CHECK(gart.enable(config()));
    CHECK(gpu.mmio.writes_to(0x2698).empty() && gpu.mmio.peek(0x2654) == 0x0016801B);
  }
  for (const uint16_t d : {0x68B8, 0x689C, 0x6738}) {   // Juniper, Hemlock, Barts: TLB3
    FakeAmdEvergreenGpu gpu(chip(d));
    respond(gpu, 1);
    AmdEvergreenGart gart(gpu.hw);
    CHECK(gart.enable(config()));
    CHECK(gpu.mmio.peek(0x2698) == 0x0016801B);
  }
}

void cayman() {
  FakeAmdEvergreenGpu gpu(chip(0x6718));
  AmdEvergreenGart gart(gpu.hw);
  CHECK(gart.enable(config()));
  CHECK(gpu.mmio.peek(0x2064) == 0x0000055B && gpu.mmio.peek(0x1400) == 0x0005C603 && gpu.mmio.peek(0x1404) == 3 &&
        gpu.mmio.peek(0x1408) == 0x00130006);
  CHECK(gpu.mmio.peek(0x1410) == 0x11 && gpu.mmio.writes_to(0x1430) == std::vector<uint64_t>{0});
  for (const uint32_t r : {0x15D4u, 0x15D8u, 0x15DCu}) CHECK(gpu.mmio.writes_to(r) == std::vector<uint64_t>{0});
  for (uint32_t i = 1; i < 8; ++i) {
    CHECK(gpu.mmio.peek(0x155C + 4 * i) == 0 && gpu.mmio.peek(0x157C + 4 * i) == (1u << 20) - 1);
    CHECK(gpu.mmio.peek(0x153C + 4 * i) == 0x3F000);   // the GART table until a disable saved something else
  }
  CHECK(gpu.mmio.peek(0x151C) == 0x12345 && gpu.mmio.peek(0x1434) == 4);
  const uint32_t faults = (3u << 3) | (3u << 6) | (3u << 9) | (3u << 12) | (3u << 15) | (3u << 18);
  CHECK(gpu.mmio.peek(0x1414) == (1u | (1u << 1) | faults));
  CHECK(gpu.mmio.writes_to(0x1478) == std::vector<uint64_t>{1} && gpu.mmio.writes_to(0x5480) == std::vector<uint64_t>{1});
  CHECK(gpu.mmio.writes_to(0x1470).empty() && gpu.mmio.writes_to(0x2654).empty());
  CHECK(gart.flush(0x82) == TlbFlush::Ok && gpu.mmio.writes_to(0x1478).back() == 0x82);
  // The VM layer points contexts at its page directories; a disable saves them, the next enable restores them.
  for (uint32_t i = 1; i < 8; ++i) gpu.mmio.poke(0x153C + 4 * i, 0x1000 + i);
  gart.disable();
  for (uint32_t i = 1; i < 8; ++i) CHECK(gart.saved_base(i) == 0x1000 + i);
  CHECK(gart.saved_base(0) == 0 && gart.saved_base(8) == 0);
  CHECK(gpu.mmio.peek(0x2064) == 0x1A && gpu.mmio.peek(0x1400) == 0x0005C600 && gpu.mmio.peek(0x1404) == 0 &&
        gpu.mmio.peek(0x1408) == 0x00130000 && gpu.mmio.peek(0x1410) == 0 && gpu.mmio.peek(0x1414) == 0);
  for (uint32_t i = 1; i < 8; ++i) gpu.mmio.poke(0x153C + 4 * i, 0);
  GartConfig big = config();
  big.vm_block_size = 12;
  CHECK(gart.enable(big));
  for (uint32_t i = 1; i < 8; ++i) CHECK(gpu.mmio.peek(0x153C + 4 * i) == 0x1000 + i);
  CHECK(((gpu.mmio.peek(0x1414) >> 24) & 0xF) == 3);
}

void refusals() {
  for (const uint16_t d : {0x6898, 0x9900}) {
    FakeAmdEvergreenGpu gpu(chip(d));
    AmdEvergreenGart gart(gpu.hw);
    GartConfig c = config();
    c.table_address = 0;
    CHECK(!gart.enable(c));
    c = config();
    c.gtt_end = c.gtt_start;
    CHECK(!gart.enable(c));
    CHECK(gpu.mmio.write_count() == 0 && !gart.enabled());
  }
  FakeAmdEvergreenGpu gpu(chip(0x9900));
  AmdEvergreenGart gart(gpu.hw);
  GartConfig c = config();
  c.max_pfn = 0;
  CHECK(!gart.enable(c));
  c = config();
  c.vm_block_size = 8;
  CHECK(!gart.enable(c));
  c.vm_block_size = 25;
  CHECK(!gart.enable(c));
  c = config();
  c.max_pfn = (1ull << 32) + 1;
  CHECK(!gart.enable(c));
  CHECK(gpu.mmio.write_count() == 0);
  // The Evergreen path does not need the VM fields.
  FakeAmdEvergreenGpu eg(chip(0x6898));
  respond(eg, 1);
  AmdEvergreenGart eg_gart(eg.hw);
  c = config();
  c.max_pfn = 0;
  CHECK(eg_gart.enable(c));
}

void entries() {
  CHECK(make_gart_entry(0x12345678000ull, true, true, true) == (0x12345678000ull & 0xFFFFFFF000ull) + 0x67);
  CHECK(make_gart_entry(0x1000, false, true, false) == (0x1000 | 0x1 | 0x2 | 0x20));
  CHECK(make_gart_entry(0xFFFFFFFFFFFFFFFFull, false, false, false) == (0x000000FFFFFFF000ull | 3));
}

}  // namespace

int main() {
  evergreen();
  flush_results();
  l1_sets();
  cayman();
  refusals();
  entries();
  if (g_failed) {
    printf("AmdEvergreenGartTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenGartTest: all passed\n");
  return 0;
}
