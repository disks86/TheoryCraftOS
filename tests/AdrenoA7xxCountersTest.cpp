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

// Counters, system cache and CCU carve-outs of the Adreno A7xx unit (docs/Hardware/Qualcomm/AdrenoA7xx.md sections 15.5, 9.5, 11.4): the
// counter registers per chip, the high/low/high read across a carry and on a dead device, the busy counter and its absence on the A702, the
// microsecond conversion, the GBIF_SCACHE values for an SCID, the missing-slice and A702 paths, and the CCU layouts and register values.
#include <stdint.h>
#include <stdio.h>
#include "FakeAdrenoA7xxCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCounters.hpp"

using namespace hardware;
using namespace hardware::adreno_a7xx;
using drivertest::FakeAdrenoA7xx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kA740 = 0x43050a01, kA750 = 0x43051401, kA702 = 0x07000200, kA730 = 0x07030001;
uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

void test_time() {
  using namespace reg::gmu;
  {
    FakeAdrenoA7xx w(kA740);
    CHECK(w.map.set().always_on_low == kGmuAlwaysOnCounterL && w.map.set().always_on_high == kGmuAlwaysOnCounterH);
    w.gmu.define(w.g(kGmuAlwaysOnCounterH)).reset_value(0x12);
    w.gmu.define(w.g(kGmuAlwaysOnCounterL)).reset_value(0x3456789a);
    uint64_t t = 0;
    CHECK(read_time_ticks(w.map, &t));
    CHECK(t == 0x12'3456789a);
  }
  {
    // The A750 family reads GMU_CX_AO_COUNTER; a carry between the reads makes it read again.
    FakeAdrenoA7xx w(kA750);
    CHECK(w.map.set().always_on_low == kGmuCxAoCounterL && w.map.set().always_on_high == kGmuCxAoCounterH);
    w.gmu.define(w.g(kGmuCxAoCounterH)).script({0x4, 0x5, 0x5, 0x5});
    w.gmu.define(w.g(kGmuCxAoCounterL)).script({0xfffffff0, 0x00000010});
    uint64_t t = 0;
    CHECK(read_time_ticks(w.map, &t));
    CHECK(t == 0x5'00000010);
  }
  {
    // A high half that never settles.
    FakeAdrenoA7xx w(kA740);
    uint32_t n = 0;
    w.gmu.define(w.g(kGmuAlwaysOnCounterH)).on_read([&n](uint64_t) { return uint64_t{n++}; });
    uint64_t t = 7;
    CHECK(!read_time_ticks(w.map, &t));
    CHECK(t == 7);
    CHECK(n == 2 * kSplitReadTries);
  }
  {
    // The A702's GMU wrapper has the always-on counter at the same offsets.
    FakeAdrenoA7xx w(kA702);
    w.gmu.define(w.g(w.map.set().always_on_low)).reset_value(99);
    uint64_t t = 0;
    CHECK(read_time_ticks(w.map, &t) && t == 99);
  }
  CHECK(ticks_to_us(192) == 10);
  CHECK(ticks_to_us(kCounterHz) == 1'000'000);
  CHECK(ticks_to_us(uint64_t{1} << 63) == (uint64_t{1} << 63) / 192 * 10 + (uint64_t{1} << 63) % 192 * 10 / 192);
}

void test_busy() {
  using namespace reg::gmu;
  FakeAdrenoA7xx w(kA740);
  CHECK(w.map.set().xoclk0_low == kGmuCxGmuPowerCounterXoclk0L);
  w.gmu.define(w.g(kGmuCxGmuPowerCounterXoclk0H)).reset_value(1);
  w.gmu.define(w.g(kGmuCxGmuPowerCounterXoclk0L)).reset_value(2);
  uint64_t t = 0;
  CHECK(read_busy_ticks(w.map, w.chip(), &t) && t == 0x1'00000002);
  FakeAdrenoA7xx a702(kA702);
  CHECK(!read_busy_ticks(a702.map, a702.chip(), &t));
}

void test_system_cache() {
  using namespace reg::gpu;
  {
    FakeAdrenoA7xx w(kA740);
    drivertest::FakeAdrenoGmuLlcc llcc;
    llcc.scids[adreno_gmu::LlcSlice::Gpu] = 3;
    llcc.scids[adreno_gmu::LlcSlice::GpuHtw] = 9;
    adreno_gmu::AdrenoGmuLlc llc;
    bind_system_cache(llc, &llcc, w.chip(), *w.identity.gmu);
    const adreno_gmu::LlcScids scids = llc.activate(w.map);
    CHECK(scids.gpu == 3 && scids.htw == 9);
    const uint32_t cntl1 = 3u << 25 | 3u << 20 | 3u << 15 | 3u << 10 | 3u << 5 | 3u;
    CHECK(w.gpu.wrote_exactly({{W(kGbifScacheCntl1), cntl1}, {W(kGbifScacheCntl0), 3u << 10 | 1u << 8}}));
    llc.deactivate();
  }
  {
    // No GPU slice on this SoC: nothing written.
    FakeAdrenoA7xx w(kA740);
    drivertest::FakeAdrenoGmuLlcc llcc;
    adreno_gmu::AdrenoGmuLlc llc;
    bind_system_cache(llc, &llcc, w.chip(), *w.identity.gmu);
    (void)llc.activate(w.map);
    CHECK(w.gpu.writes_to(W(kGbifScacheCntl1)).empty());
    CHECK(w.gpu.writes_to(W(kGbifScacheCntl0)).empty());
  }
  {
    // The A702 does not use the LLC even when the SoC has slices.
    FakeAdrenoA7xx w(kA702);
    drivertest::FakeAdrenoGmuLlcc llcc;
    llcc.scids[adreno_gmu::LlcSlice::Gpu] = 1;
    adreno_gmu::AdrenoGmuLlc llc;
    bind_system_cache(llc, &llcc, w.chip(), *w.identity.gmu);
    (void)llc.activate(w.map);
    CHECK(llcc.active.empty());
    CHECK(w.gpu.writes().empty());
  }
}

void test_ccu() {
  using namespace reg::gpu;
  for (const uint32_t id : {kA730, kA740, kA750}) {
    const Identity identity = identify_chip_id(id);
    const ChipConfig& chip = *identity.chip;
    const bool a750 = chip.chip == Chip::A750;
    const uint32_t depth = chip.ccus * 256u * 1024, color = chip.ccus * 64u * 1024;
    CcuLayout s;
    CHECK(ccu_layout(chip, false, &s));
    CHECK(s.depth_offset == 0 && s.depth_bytes == depth);
    CHECK(s.color_offset == depth && s.color_bytes == color);
    CHECK(s.attr_bytes == (a750 ? chip.ccus * 0x20000u : 0));
    CHECK(s.attr_offset == (a750 ? depth + color : 0));
    CHECK(s.depth_size == CcuCacheSize::Full && s.color_size == CcuCacheSize::Full);
    uint32_t v = 0;
    CHECK(rb_ccu_cache_cntl(s, &v));
    const uint32_t c = depth >> 12;
    CHECK(v == (((c >> 9) & 1) << 2 | (c & 0x1ff) << 23));

    CcuLayout g;
    CHECK(ccu_layout(chip, true, &g));
    const uint32_t attr = a750 ? chip.ccus * 0xc000u : 0;
    CHECK(g.attr_bytes == attr);
    CHECK(g.color_bytes == color / 8 && g.color_offset == chip.gmem_bytes - attr - color / 8);
    CHECK(g.color_size == CcuCacheSize::Eighth);
    if (a750) {
      CHECK(g.depth_bytes == depth / 8 && g.depth_offset == chip.gmem_bytes - attr - color / 8 - depth / 8);
      CHECK(g.depth_size == CcuCacheSize::Eighth);
      CHECK(g.free_bytes == g.depth_offset);
    } else {
      CHECK(g.depth_bytes == 0);
      CHECK(g.free_bytes == g.color_offset);
    }
    CHECK(rb_ccu_cache_cntl(g, &v));
    const uint32_t gc = g.color_offset >> 12, gd = g.depth_offset >> 12;
    CHECK(v == (((gd >> 9) & 1) | ((gc >> 9) & 1) << 2 | static_cast<uint32_t>(g.depth_size) << 10 | (gd & 0x1ff) << 12 | 3u << 21 |
                (gc & 0x1ff) << 23));
  }
  // A worked value: depth at 0, color at 2.5 MiB (offset bit 21 set: COLOR_OFFSET_HI), color an eighth.
  CcuLayout l;
  l.color_offset = 0x280000;
  l.color_size = CcuCacheSize::Eighth;
  uint32_t v = 0;
  CHECK(rb_ccu_cache_cntl(l, &v));
  CHECK(v == (1u << 2 | 3u << 21 | 0x80u << 23));
  l.color_offset = 0x280800;   // not 4 KiB aligned
  CHECK(!rb_ccu_cache_cntl(l, &v));
  l.color_offset = 0x400000;   // past 22 bits
  CHECK(!rb_ccu_cache_cntl(l, &v));
  // The A702 has the A6xx CCU.
  CcuLayout a702;
  CHECK(!ccu_layout(*identify_chip_id(kA702).chip, false, &a702));
}

}  // namespace

int main() {
  test_time();
  test_busy();
  test_system_cache();
  test_ccu();
  if (g_failed) {
    printf("AdrenoA7xxCountersTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AdrenoA7xxCountersTest: all passed\n");
  return 0;
}
