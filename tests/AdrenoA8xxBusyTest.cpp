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

// Busy time and frequency choice of AdrenoA8xx.md section 15: the 19.2 MHz conversions, the tracker over the GMU busy and always-on counters (the
// baseline, a GMU restart that resets the busy counter, a busy count beyond the elapsed time, a high half that changes between reads), the
// timestamp parameter, and the ondemand choice worked by hand for every band.
#include <stdint.h>
#include <stdio.h>
#include "FakeAdrenoA8xxRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxBusy.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSmmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a8xx;
using drivertest::a8xx_chip;
using drivertest::FakeAdrenoA8xxRig;
namespace g = reg::gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Rig : FakeAdrenoA8xxRig {
  Rig() : FakeAdrenoA8xxRig(a8xx_chip(Chip::A840)) {}
  void set(uint64_t busy, uint64_t always_on) {
    gmu_poke(g::kGmuCxGmuPowerCounterXoclk0L, static_cast<uint32_t>(busy));
    gmu_poke(g::kGmuCxGmuPowerCounterXoclk0L + 1, static_cast<uint32_t>(busy >> 32));
    gmu_poke(g::kGmuAlwaysOnCounterL, static_cast<uint32_t>(always_on));
    gmu_poke(g::kGmuAlwaysOnCounterH, static_cast<uint32_t>(always_on >> 32));
  }
};

void test_conversions() {
  CHECK(ticks_to_us(19'200'000) == 1'000'000 && ticks_to_us(96) == 5 && ticks_to_us(95) == 4 && ticks_to_us(0) == 0);
  CHECK(ticks_to_ns(192) == 10'000 && ticks_to_ns(19'200'000) == 1'000'000'000ull);
  CHECK(ticks_to_ns(uint64_t{1} << 50) == (((uint64_t{1} << 50) / 192) * 10000 + ((uint64_t{1} << 50) % 192) * 10000 / 192));
  CHECK(ticks_to_ns(0) == adreno_cs::always_on_to_ns(0) && ticks_to_ns(123456789) == adreno_cs::always_on_to_ns(123456789));
}

void test_tracker() {
  Rig rig;
  AdrenoA8xxBusyTracker tracker(rig.map);
  rig.set(1000, 5000);
  BusySample s = tracker.sample();   // no baseline yet
  CHECK(s.rebased && s.total_us == 0 && s.busy_permille() == 0);
  rig.set(1000 + 9'600'000, 5000 + 19'200'000);   // half a second busy in one second
  s = tracker.sample();
  CHECK(!s.rebased && s.busy_us == 500'000 && s.total_us == 1'000'000 && s.busy_permille() == 500);
  // Across the 32-bit boundary of both counters.
  rig.set(0x1'0000'0000ull + 10, 0x2'0000'0000ull);
  tracker.reset();
  CHECK(tracker.last_busy_ticks() == 0x1'0000'0000ull + 10 && tracker.last_always_on_ticks() == 0x2'0000'0000ull);
  rig.set(0x1'0000'0000ull + 10 + 1'920'000, 0x2'0000'0000ull + 19'200'000);
  s = tracker.sample();
  CHECK(!s.rebased && s.busy_us == 100'000 && s.total_us == 1'000'000 && s.busy_permille() == 100);
  // The GMU restarted: the busy counter is back near 0. The interval is discarded, the next one counts.
  rig.set(500, 0x2'0000'0000ull + 38'400'000);
  s = tracker.sample();
  CHECK(s.rebased && s.busy_us == 0 && s.total_us == 0);
  rig.set(500 + 19'200'000, 0x2'0000'0000ull + 57'600'000);
  s = tracker.sample();
  CHECK(!s.rebased && s.busy_us == 1'000'000 && s.total_us == 1'000'000 && s.busy_permille() == 1000);
  // More busy than elapsed (the counters disagree): discarded.
  rig.set(500 + 19'200'000 * 3, 0x2'0000'0000ull + 57'600'000 + 19'200'000);
  CHECK(tracker.sample().rebased);
  // The high half changes between the reads: the read is retried and the value is consistent.
  rig.gmu_poke(g::kGmuAlwaysOnCounterL, 0x10);
  uint32_t reads = 0;
  rig.gmu_define(g::kGmuAlwaysOnCounterH).on_read([&](uint64_t) -> uint64_t { return ++reads == 1 ? 3 : 4; });
  const uint64_t seen = read_always_on(rig.map);
  CHECK(seen == 0x4'0000'0010ull);
  CHECK(gpu_timestamp_ns(rig.map) == ticks_to_ns(0x4'0000'0010ull));
}

void test_governor() {
  adreno_gmu::FrequencyTable table;
  table.count = 4;
  table.entry[1].hz = 300'000'000;
  table.entry[2].hz = 500'000'000;
  table.entry[3].hz = 800'000'000;
  auto busy = [](uint64_t permille) {
    BusySample s;
    s.total_us = 1'000'000;
    s.busy_us = permille * 1000;
    return s;
  };
  CHECK(choose_frequency(table, 300'000'000, busy(950)) == 800'000'000);   // over 90 %: the highest point
  CHECK(choose_frequency(table, 300'000'000, busy(901)) == 800'000'000);
  CHECK(choose_frequency(table, 500'000'000, busy(900)) == 500'000'000);   // inside (85 %, 90 %]: kept
  CHECK(choose_frequency(table, 500'000'000, busy(851)) == 500'000'000);
  // 800 MHz at 40 %: 800 * 0.4 / 0.88 = 363.6 MHz -> 500 MHz. At 10 %: 90.9 MHz -> 300 MHz. At 85 % exactly (not inside the band): 772.7 -> 800.
  CHECK(choose_frequency(table, 800'000'000, busy(400)) == 500'000'000);
  CHECK(choose_frequency(table, 800'000'000, busy(100)) == 300'000'000);
  CHECK(choose_frequency(table, 800'000'000, busy(850)) == 800'000'000);
  CHECK(choose_frequency(table, 500'000'000, busy(500)) == 300'000'000);   // 284 MHz
  CHECK(choose_frequency(table, 500'000'000, busy(600)) == 500'000'000);   // 340.9 MHz
  CHECK(choose_frequency(table, 800'000'000, busy(0)) == 300'000'000);
  // No elapsed time: the current point (snapped to the table); no current frequency: the highest.
  BusySample none;
  CHECK(choose_frequency(table, 500'000'000, none) == 500'000'000 && choose_frequency(table, 450'000'000, none) == 500'000'000);
  CHECK(choose_frequency(table, 0, none) == 800'000'000 && choose_frequency(table, 0, busy(400)) == 500'000'000);
  // Busy beyond total is clamped.
  BusySample over;
  over.total_us = 10;
  over.busy_us = 20;
  CHECK(choose_frequency(table, 300'000'000, over) == 800'000'000);
  // A custom band, and a nonsensical one taken as the defaults.
  CHECK(choose_frequency(table, 300'000'000, busy(700), {60, 10}) == 800'000'000);
  CHECK(choose_frequency(table, 500'000'000, busy(550), {60, 10}) == 500'000'000);
  CHECK(choose_frequency(table, 800'000'000, busy(400), {50, 60}) == choose_frequency(table, 800'000'000, busy(400)));
  CHECK(choose_frequency(table, 800'000'000, busy(400), {101, 5}) == choose_frequency(table, 800'000'000, busy(400)));
  // An empty table, or one with only the off level.
  adreno_gmu::FrequencyTable empty;
  CHECK(choose_frequency(empty, 300'000'000, busy(500)) == 0);
  empty.count = 1;
  CHECK(choose_frequency(empty, 300'000'000, busy(500)) == 0);
  // Every answer is a table point, whatever the input.
  for (uint64_t current : {uint64_t{0}, uint64_t{1}, uint64_t{300'000'000}, uint64_t{799'999'999}, uint64_t{800'000'000}, ~uint64_t{0}}) {
    for (uint64_t p = 0; p <= 1000; p += 7) {
      const uint64_t f = choose_frequency(table, current, busy(p));
      CHECK(f == 300'000'000 || f == 500'000'000 || f == 800'000'000);
    }
  }
}

}  // namespace

int main() {
  test_conversions();
  test_tracker();
  test_governor();
  if (g_failed != 0) {
    printf("AdrenoA8xxBusyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxBusyTest: all passed\n");
  return 0;
}
