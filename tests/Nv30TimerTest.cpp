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

// PTIMER of the Nv30 unit (docs/Hardware/Nvidia/NV30NV40.md sections 5, 6, 7 step 8 and 15): the NV41+ rate for each crystal of
// section 1 worked by hand from the procedure, the Rankine/NV40 read-back, the counter set order, the torn-read loop, the alarm.
#include "FakeNv30Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Timer.hpp"

using namespace hardware::nv_nv30;

namespace {

void reduce() {
  uint32_t n = 81000, d = 31250;
  nv30_timer_reduce(&n, &d);
  CHECK(n == 324 && d == 125);
  n = 0x30000;   // no common 5 or 2 with d: only the shift applies
  d = 0x10001;
  nv30_timer_reduce(&n, &d);
  CHECK(n == 0xc000 && d == 0x4000);   // two shifts: 0x30000 and 0x18000 are both above 16 bits
  CHECK(n <= 0xffff && d <= 0xffff);
  n = 0;
  d = 10;
  nv30_timer_reduce(&n, &d);   // no endless loop on zero
  CHECK(n == 0 && d == 10);
}

void nv41_rates() {
  struct Case {
    uint32_t crystal, clock_source, numerator, denominator;
  };
  // Worked from section 15 step 1: n = crystal * m once n >= 62500, then the reduction.
  const Case cases[] = {
      {27000, 2, 324, 125},     // 81000 / 31250
      {14318, 4, 7159, 3125},   // 71590 / 31250
      {13500, 4, 54, 25},       // 67500 / 31250
      {25000, 2, 12, 5},        // 75000 / 31250
  };
  for (const Case& c : cases) {
    const Nv30TimerRate r = nv30_timer_rate_nv41(c.crystal);
    CHECK(r.has_clock_source);
    CHECK(r.clock_source == c.clock_source);
    CHECK(r.numerator == c.numerator && r.denominator == c.denominator);
  }
  const Nv30TimerRate zero = nv30_timer_rate_nv41(0);   // bounded loop
  CHECK(zero.clock_source == 0xff);
}

void init_nv41() {
  nv30test::Bar0Model bar0;
  const Nv30TimerRate r = nv30_timer_init(nv30test::chip(0x43), bar0, 27000, 0x0000000123456789ull);
  CHECK(r.numerator == 324 && r.denominator == 125);
  CHECK(bar0.registers.wrote_exactly({{reg::kTimerClockSource, 2},
                                      {reg::kTimerNumerator, 324},
                                      {reg::kTimerDenominator, 125},
                                      {reg::kTimerTime1, 0x1},
                                      {reg::kTimerTime0, 0x23456789}}));
}

void init_rankine_nv40() {
  for (uint8_t chipset : {0x30, 0x36, 0x40, 0x45}) {
    nv30test::Bar0Model bar0;
    bar0.registers.define(reg::kTimerNumerator).reset_value(250);
    bar0.registers.define(reg::kTimerDenominator).reset_value(100);
    const Nv30TimerRate r = nv30_timer_init(nv30test::chip(chipset), bar0, 27000, 5);
    CHECK(!r.has_clock_source);
    CHECK(r.numerator == 5 && r.denominator == 2);
    CHECK(bar0.registers.writes_to(reg::kTimerClockSource).empty());
    CHECK(bar0.registers.wrote_exactly({{reg::kTimerNumerator, 5}, {reg::kTimerDenominator, 2}, {reg::kTimerTime1, 0}, {reg::kTimerTime0, 5}}));
  }
  {  // Either value 0: 1 and 1.
    nv30test::Bar0Model bar0;
    bar0.registers.define(reg::kTimerNumerator).reset_value(7);
    const Nv30TimerRate r = nv30_timer_init(nv30test::chip(0x35), bar0, 27000, 0);
    CHECK(r.numerator == 1 && r.denominator == 1);
  }
}

void read_loop() {
  {  // A carry between the reads: the second round matches.
    nv30test::Bar0Model bar0;
    bar0.registers.define(reg::kTimerTime1).script({1, 2, 2, 2});
    bar0.registers.define(reg::kTimerTime0).script({0xfffffff0, 0x00000010});
    const auto t = nv30_timer_read(bar0);
    CHECK(t.has_value() && t.value() == ((uint64_t{2} << 32) | 0x10));
    CHECK(bar0.registers.read_count(reg::kTimerTime1) == 4);
  }
  {  // Steady counter: one round.
    nv30test::Bar0Model bar0;
    bar0.registers.define(reg::kTimerTime1).reset_value(9);
    bar0.registers.define(reg::kTimerTime0).reset_value(77);
    const auto t = nv30_timer_read(bar0);
    CHECK(t.has_value() && t.value() == ((uint64_t{9} << 32) | 77));
    CHECK(bar0.registers.read_count(reg::kTimerTime1) == 2);
  }
  {  // A high word that never repeats: give up after the bound.
    nv30test::Bar0Model bar0;
    uint64_t next = 0;
    bar0.registers.define(reg::kTimerTime1).on_read([&next](uint64_t) { return ++next; });
    CHECK(!nv30_timer_read(bar0).has_value());
    CHECK(bar0.registers.read_count(reg::kTimerTime1) == 2 * kNv30TimerReadTries);
  }
}

void alarm() {
  nv30test::Bar0Model bar0;
  bar0.registers.define(reg::kTimerIntr).write_one_to_clear(1);
  nv30_timer_arm(bar0, 0x1234567890ull);
  CHECK(bar0.registers.wrote_exactly({{reg::kTimerAlarm0, 0x34567890}, {reg::kTimerIntrEn, 1}}));
  CHECK(!nv30_timer_interrupt(bar0));
  bar0.registers.poke(reg::kTimerIntr, 1);
  CHECK(nv30_timer_interrupt(bar0));
  CHECK(bar0.registers.peek(reg::kTimerIntr) == 0);
  CHECK(!nv30_timer_interrupt(bar0));
  nv30_timer_disarm(bar0);
  CHECK(bar0.registers.peek(reg::kTimerIntrEn) == 0);
  bar0.set_dead(true);
  CHECK(!nv30_timer_interrupt(bar0));   // all-ones is not an alarm
}

}  // namespace

int main() {
  reduce();
  nv41_rates();
  init_nv41();
  init_rankine_nv40();
  read_loop();
  alarm();
  return nv30test::report("Nv30TimerTest");
}
