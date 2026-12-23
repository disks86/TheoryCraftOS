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

// PTIMER against docs/Hardware/Nvidia/NV50Tesla.md 6 and 7.7: the ratio of every crystal worked out by hand from the steps of 7.7 (the
// 27 MHz case is the document's own example), the exact init writes, the high-low-high time read with a carry between the reads, a
// device that never settles or reads all-ones, loading the time, and the alarm interrupt.
#include "FakeNv50Check.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Timer.hpp"

using namespace hardware::nv_nv50;
using drivertest::RegisterModel;

namespace {

void ratios() {
  // 27 MHz: m = 3, n = 81000 after step 2, 324/125 after step 3 (the document's example).
  Optional<Nv50TimerRatio> r = nv50_timer_ratio(27000);
  CHECK(r.has_value() && r.value().numerator == 324 && r.value().denominator == 125 && r.value().input_mult == 2);
  // 13.5 MHz: n 13500 -> 27000 (m 2) -> 40500 (3) -> 54000 (4) -> 67500 (5); 67500/31250 -> /5 four times 108/50 -> /2 54/25.
  r = nv50_timer_ratio(13500);
  CHECK(r.has_value() && r.value().numerator == 54 && r.value().denominator == 25 && r.value().input_mult == 4);
  // 25 MHz: 25000 -> 50000 (2) -> 75000 (3); 75000/31250 -> /5 five times 24/10 -> /2 12/5.
  r = nv50_timer_ratio(25000);
  CHECK(r.has_value() && r.value().numerator == 12 && r.value().denominator == 5 && r.value().input_mult == 2);
  // 14.318 MHz: 14318 -> 28636 (2) -> 42954 (3) -> 57272 (4) -> 71590 (5); /5 once 14318/6250 -> /2 7159/3125.
  r = nv50_timer_ratio(14318);
  CHECK(r.has_value() && r.value().numerator == 7159 && r.value().denominator == 3125 && r.value().input_mult == 4);
  CHECK(!nv50_timer_ratio(0).has_value());
  // A crystal that needs the final shift: 100003 kHz stays above 0xffff after the reductions.
  r = nv50_timer_ratio(100003);
  CHECK(r.has_value() && r.value().numerator <= 0xffff && r.value().denominator <= 0xffff && r.value().input_mult == 0);
}

void init() {
  RegisterModel bar0("bar0", 0x1000000);
  bar0.define(kTimerIntr).write_one_to_clear().reset_value(1);
  CHECK(nv50_timer_init(bar0, 27000));
  CHECK(bar0.wrote_exactly({{kTimerInputMult, 2}, {kTimerNumerator, 324}, {kTimerDenominator, 125}, {kTimerIntrEn, 0}, {kTimerIntr, 1}}));
  CHECK(bar0.peek(kTimerIntr) == 0);
  bar0.clear_log();
  CHECK(!nv50_timer_init(bar0, 0) && bar0.write_count() == 0);
  CHECK(bar0.violations().empty());
}

void read_time() {
  RegisterModel bar0("bar0", 0x1000000);
  bar0.define(kTimerTime1).script({0x12, 0x12});
  bar0.define(kTimerTime0).script({0xabcdef00});
  Optional<uint64_t> t = nv50_timer_read(bar0);
  CHECK(t.has_value() && t.value() == 0x12abcdef00ull);
  // The low word wraps between the reads: the high word changed, so the read is repeated.
  bar0.define(kTimerTime1).script({0x12, 0x13, 0x13, 0x13});
  bar0.define(kTimerTime0).script({0xfffffff0, 0x00000010});
  t = nv50_timer_read(bar0);
  CHECK(t.has_value() && t.value() == 0x1300000010ull);
  // Never settles.
  uint32_t counter = 0;   // outside the hook: the model copies the hook on every read
  bar0.define(kTimerTime1).on_read([&counter](uint64_t) { return uint64_t{counter++}; });
  CHECK(!nv50_timer_read(bar0).has_value());
  // Dead device.
  RegisterModel dead("dead", 0x1000000);
  dead.set_dead(true);
  CHECK(!nv50_timer_read(dead).has_value());
}

void load_and_alarm() {
  RegisterModel bar0("bar0", 0x1000000);
  nv50_timer_load(bar0, 0x123456789abcdef0ull);
  CHECK(bar0.wrote_exactly({{kTimerTime1, 0x12345678}, {kTimerTime0, 0x9abcdef0}}));
  bar0.clear_log();
  nv50_timer_alarm(bar0, 0x1000);
  CHECK(bar0.wrote_exactly({{kTimerAlarm0, 0x1000}, {kTimerIntrEn, 1}}));
  bar0.define(kTimerIntr).write_one_to_clear().reset_value(1);
  bar0.clear_log();
  CHECK(nv50_timer_intr(bar0) && bar0.wrote_exactly({{kTimerIntr, 1}}) && bar0.peek(kTimerIntr) == 0);
  CHECK(!nv50_timer_intr(bar0));
  // Pending but not enabled: not ours.
  bar0.poke(kTimerIntr, 1);
  bar0.poke(kTimerIntrEn, 0);
  CHECK(!nv50_timer_intr(bar0));
}

}  // namespace

int main() {
  ratios();
  init();
  read_time();
  load_and_alarm();
  return nv50test::report("Nv50TimerTest");
}
