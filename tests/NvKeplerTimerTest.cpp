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

// PTIMER (docs/Hardware/Nvidia/NVE0Kepler.md 5.2, 7.4 step 1, 14.2): the coefficients for each crystal of 1.2 give exactly 31.25 MHz,
// the programming order, the torn-read retry of the 64-bit time, and the alarm interrupt.
#include "FakeNvKeplerCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerTimer.hpp"

using namespace hardware::nv_kepler;
using drivertest::RegisterModel;

namespace {

void coefficients() {
  struct Row {
    uint32_t khz, m, n, d;
  };
  static constexpr Row rows[] = {{27000, 3, 324, 125}, {13500, 5, 54, 25}, {14318, 5, 7159, 3125}, {25000, 3, 12, 5}};
  for (const Row& row : rows) {
    const Optional<NvKeplerTimerSetup> s = nvk_timer_setup(row.khz);
    CHECK(s.has_value());
    if (!s.has_value()) continue;
    CHECK(s.value().multiplier == row.m && s.value().numerator == row.n && s.value().denominator == row.d);
    CHECK(nvk_timer_tick_hz(row.khz, s.value()) == 31'250'000);
  }
  CHECK(!nvk_timer_setup(0).has_value());
  // A crystal far below 31.25 MHz needs a multiplier that INTERNAL_MUL (8 bits) cannot hold.
  CHECK(!nvk_timer_setup(1).has_value());
  // Every crystal from 1 MHz to 100 MHz gives 16-bit coefficients with d <= n.
  uint32_t bad = 0;
  for (uint32_t khz = 1000; khz <= 100000; khz += 7) {
    const Optional<NvKeplerTimerSetup> s = nvk_timer_setup(khz);
    bad += !s.has_value() || s.value().numerator > 0xffff || s.value().denominator > 0xffff || s.value().denominator > s.value().numerator;
  }
  CHECK(bad == 0);
}

void init_order() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  CHECK(nvk_timer_init(bar0, 27000, 0x0000000123456789ull) == NvKeplerStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x009220, 2}, {0x009200, 324}, {0x009210, 125}, {0x009410, 0x00000001}, {0x009400, 0x23456789}}));
  RegisterModel other("bar0", nvktest::kBar0Bytes);
  CHECK(nvk_timer_init(other, 0, 0) == NvKeplerStatus::BadArgument);
  CHECK(other.writes().empty());
}

void reading() {
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x009410, 0xe0000012);   // bits 31:29 are not time
    bar0.poke(0x009400, 0x8000001f);   // bits 4:0 read as 0
    CHECK(nvk_timer_read(bar0).value() == ((0x12ull << 32) | 0x80000000ull));
  }
  {
    // The low word wrapped between the two reads of the high word: read again.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.define(0x009410).script({0x5, 0x6, 0x6, 0x6});
    bar0.define(0x009400).script({0xffffffe0, 0x00000020});
    CHECK(nvk_timer_read(bar0).value() == ((0x6ull << 32) | 0x20));
    CHECK(bar0.read_count(0x009410) == 4 && bar0.read_count(0x009400) == 2);
  }
  {
    // Never settles: empty after 8 tries.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    uint64_t high = 0;
    bar0.define(0x009410).on_read([&](uint64_t) { return ++high; });
    CHECK(!nvk_timer_read(bar0).has_value());
    CHECK(bar0.read_count(0x009410) == 16);
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.set_dead(true);
    CHECK(!nvk_timer_read(bar0).has_value());
  }
}

void alarm() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  bar0.define(0x009100).write_one_to_clear(1);
  nvk_timer_alarm_arm(bar0, 0x00000007deadbee0ull);
  CHECK(bar0.wrote_exactly({{0x009420, 0xdeadbee0}, {0x009140, 1}}));
  uint64_t at = bar0.write_count();
  CHECK(!nvk_timer_intr(bar0));   // not pending
  CHECK(bar0.write_count() == at);
  bar0.poke(0x009100, 1);
  CHECK(nvk_timer_intr(bar0));
  CHECK(bar0.wrote_exactly({{0x009140, 0}, {0x009100, 1}}, at));
  CHECK(bar0.peek(0x009100) == 0);
  // Pending but disabled: not this source.
  bar0.poke(0x009100, 1);
  at = bar0.write_count();
  CHECK(!nvk_timer_intr(bar0));
  CHECK(bar0.write_count() == at);
  nvk_timer_alarm_disarm(bar0);
  CHECK(bar0.wrote_exactly({{0x009140, 0}}, at));
  bar0.set_dead(true);
  CHECK(!nvk_timer_intr(bar0));
}

}  // namespace

int main() {
  coefficients();
  init_order();
  reading();
  alarm();
  return nvktest::report("NvKeplerTimerTest");
}
