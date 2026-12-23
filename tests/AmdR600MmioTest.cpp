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

// R600/R700 register access (R600R700/AmdR600Mmio) against register models: MM_INDEX beyond the mapping, the PCIe port pair with
// its read-backs (6.2), the RCU and UVD context pairs (6.3), the RS780/RS880 MC pair (6.4), golden tables (7.3) in the per-chip
// order with the unmasked OR, the idle waits and their timeouts (6.5), a dead device, and the pair locks under threads.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using A = RegisterModel::Access;
constexpr uint64_t kBar2 = 0x10000;   // the smallest register aperture: 0x10000 and above go through MM_INDEX

bool accesses_are(const RegisterModel& model, const std::vector<A>& wanted) {
  const std::vector<A> all = model.accesses();
  bool same = all.size() == wanted.size();
  for (size_t i = 0; same && i < all.size(); ++i) {
    same = all[i].offset == wanted[i].offset && all[i].write == wanted[i].write && (!wanted[i].write || all[i].value == wanted[i].value);
  }
  if (!same) {
    for (const A& a : all) printf("  %s 0x%llx 0x%llx\n", a.write ? "w" : "r", (unsigned long long)a.offset, (unsigned long long)a.value);
  }
  return same;
}
A w(uint64_t offset, uint64_t value) { return {offset, value, 4, true}; }
A r(uint64_t offset) { return {offset, 0, 4, false}; }

void test_direct_and_indexed() {
  RegisterModel bar("bar2", kBar2);
  FakeDriverTime time;
  const AmdR600Chip chip = AmdR600Chip::for_tests(Family::RV670, 0x9501);
  AmdR600Mmio mmio(bar, chip, time);
  CHECK(mmio.valid());
  bar.poke(0x8010, 0x12345678);
  CHECK(mmio.read(0x8010) == 0x12345678);
  mmio.write(0x8040, 0xAB);
  CHECK(bar.peek(0x8040) == 0xAB);
  bar.clear_log();
  // 0x1F000 is beyond the 64 KiB mapping: MM_INDEX (0) and MM_DATA (4).
  mmio.write(0x1F000, 0x55);
  CHECK(bar.writes_to(0x0).size() == 1 && bar.writes_to(0x0)[0] == 0x1F000);
  CHECK(bar.writes_to(0x4).size() == 1 && bar.writes_to(0x4)[0] == 0x55);
  // update returns the old value and changes only the masked bits; set/clear bits.
  bar.poke(0x9000, 0xF0F0);
  CHECK(mmio.update(0x9000, 0xFF, 0x0A) == 0xF0F0);
  CHECK(bar.peek(0x9000) == 0xF00A);
  mmio.set_bits(0x9000, 0x100);
  mmio.clear_bits(0x9000, 0xF000);
  CHECK(bar.peek(0x9000) == 0x010A);
  // RCU (index masked with 0x1FFF) and UVD context (0x1FF).
  bar.clear_log();
  mmio.rcu_write(0x2123, 7);
  CHECK(bar.writes_to(0x100).size() == 1 && bar.writes_to(0x100)[0] == 0x0123);
  CHECK(bar.writes_to(0x104).size() == 1 && bar.writes_to(0x104)[0] == 7);
  bar.clear_log();
  mmio.uvd_context_write(0x3C5, 9);
  CHECK(bar.writes_to(0xF4A0).size() == 1 && bar.writes_to(0xF4A0)[0] == 0x1C5);
  CHECK(bar.writes_to(0xF4A4).size() == 1 && bar.writes_to(0xF4A4)[0] == 9);
}

void test_pcie_port() {
  RegisterModel bar("bar2", kBar2);
  FakeDriverTime time;
  const AmdR600Chip chip = AmdR600Chip::for_tests(Family::RV770, 0x9440);
  AmdR600Mmio mmio(bar, chip, time);
  bar.poke(0x3C, 0xCAFE);
  CHECK(mmio.pcie_port_read(0x1A2) == 0xCAFE);
  CHECK(accesses_are(bar, {w(0x38, 0xA2), r(0x38), r(0x3C)}));
  bar.clear_log();
  mmio.pcie_port_write(0xA4, 0x1234);
  CHECK(accesses_are(bar, {w(0x38, 0xA4), r(0x38), w(0x3C, 0x1234), r(0x3C)}));
  bar.clear_log();
  bar.poke(0x3C, 0xFF00);
  CHECK(mmio.pcie_port_update(0xA1, 0x0F0F, 0x0505) == 0xFF00);
  CHECK(accesses_are(bar, {w(0x38, 0xA1), r(0x38), r(0x3C), w(0x3C, 0xF505), r(0x3C)}));
}

void test_rs780_mc() {
  RegisterModel bar("bar2", kBar2);
  FakeDriverTime time;
  const AmdR600Chip igp = AmdR600Chip::for_tests(Family::RS780, 0x9610, true);
  AmdR600Mmio mmio(bar, igp, time);
  bar.poke(0x28FC, 0x77);
  CHECK(mmio.mc_read(0x211) == 0x77);   // the address field is bits 8:0
  CHECK(accesses_are(bar, {w(0x28F8, 0x011), r(0x28FC), w(0x28F8, 0)}));
  bar.clear_log();
  mmio.mc_write(0x12, 0x88);
  CHECK(accesses_are(bar, {w(0x28F8, 0x212), w(0x28FC, 0x88), w(0x28F8, 0x7F)}));
  CHECK(mmio.mc_misses() == 0);
  // RS880 too.
  RegisterModel bar880("bar2", kBar2);
  AmdR600Mmio rs880(bar880, AmdR600Chip::for_tests(Family::RS880, 0x9710, true), time);
  rs880.mc_write(0x11, 1);
  CHECK(bar880.writes_to(0x28F8).size() == 2 && rs880.mc_misses() == 0);
  // A discrete chip has no such pair: nothing is touched, the read answers all-ones and the miss is counted.
  RegisterModel bar2("bar2", kBar2);
  AmdR600Mmio discrete(bar2, AmdR600Chip::for_tests(Family::RV670, 0x9501), time);
  CHECK(discrete.mc_read(0x11) == 0xFFFFFFFFu);
  discrete.mc_write(0x11, 5);
  CHECK(bar2.accesses().empty() && discrete.mc_misses() == 2);
}

// The golden tables: R6xx none; RV770 four tables in order (12, 9, 6, 154 entries), 994E with the rv770ce table; RV740 two.
void test_golden() {
  CHECK(golden_plan(AmdR600Chip::for_tests(Family::RV670, 0x9501)).count == 0);
  CHECK(golden_plan(AmdR600Chip::for_tests(Family::RS880, 0x9710, true)).count == 0);
  const AmdR600GoldenPlan rv770 = golden_plan(AmdR600Chip::for_tests(Family::RV770, 0x9440));
  CHECK(rv770.count == 4);
  CHECK(rv770.tables[0].size() == 12 && rv770.tables[1].size() == 9 && rv770.tables[2].size() == 6 && rv770.tables[3].size() == 154);
  const AmdR600GoldenPlan ce = golden_plan(AmdR600Chip::for_tests(Family::RV770, 0x994E));
  CHECK(ce.count == 4 && ce.tables[2].size() == 8);
  const AmdR600GoldenPlan rv730 = golden_plan(AmdR600Chip::for_tests(Family::RV730, 0x9490));
  CHECK(rv730.count == 4 && rv730.tables[2].size() == 7 && rv730.tables[3].size() == 118);
  const AmdR600GoldenPlan rv710 = golden_plan(AmdR600Chip::for_tests(Family::RV710, 0x9540));
  CHECK(rv710.count == 4 && rv710.tables[2].size() == 6 && rv710.tables[3].size() == 55);
  const AmdR600GoldenPlan rv740 = golden_plan(AmdR600Chip::for_tests(Family::RV740, 0x94B3));
  CHECK(rv740.count == 2 && rv740.tables[0].size() == 33 && rv740.tables[1].size() == 132);

  // apply_golden: a full mask is a plain write (no read); otherwise read, clear the mask, OR the value unmasked.
  RegisterModel bar("bar2", kBar2);
  FakeDriverTime time;
  AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV770, 0x9440), time);
  const AmdR600GoldenEntry table[] = {{0x9000, 0xFFFFFFFF, 0x11}, {0x9004, 0x0000FF00, 0x00012300}, {0x9008, 0xF, 0xF0}};
  bar.poke(0x9004, 0xFFFFFFFF);
  bar.poke(0x9008, 0x0000000F);
  mmio.apply_golden(table);
  CHECK(accesses_are(bar, {w(0x9000, 0x11), r(0x9004), w(0x9004, 0xFFFF23FF | 0x00012300), r(0x9008), w(0x9008, 0xF0)}));
  // The whole plan writes every entry of every table once, in the plan's order.
  RegisterModel bar7("bar2", kBar2);
  AmdR600Mmio rv(bar7, AmdR600Chip::for_tests(Family::RV770, 0x9440), time);
  rv.apply_golden_registers();
  // Registers at 0x10000 and above (0x28350) go through MM_INDEX/MM_DATA: one index write more each.
  CHECK(bar7.write_count() - bar7.writes_to(0x0).size() == 12 + 9 + 6 + 154);
  CHECK(!bar7.writes_to(0x0).empty() && bar7.writes_to(0x0)[0] == 0x28350);
  const std::vector<RegisterModel::Write> writes = bar7.writes();
  CHECK(!writes.empty() && writes.front().offset == rv770.tables[0][0].reg);
  CHECK(!writes.empty() && writes.back().offset == rv770.tables[3][153].reg);
}

void test_idle_waits() {
  RegisterModel bar("bar2", kBar2);
  FakeDriverTime time;
  AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV670, 0x9501), time);
  // MC: busy for three reads (bits of 0x3F00), then idle. Bits outside the mask do not count.
  bar.define(r6::kSrbmStatus).script({0x0100, 0x2000, 0x0800}).reset_value(0x00FF);
  CHECK(mmio.wait_mc_idle());
  CHECK(bar.read_count(r6::kSrbmStatus) == 4);
  // GUI: never idle -> false after the timeout.
  bar.poke(r6::kGrbmStatus, 0x80000000u);
  const uint64_t before = time.now_us();
  CHECK(!mmio.wait_gui_idle(500));
  CHECK(time.now_us() - before >= 500);
  bar.poke(r6::kGrbmStatus, 0x7FFFFFFFu);
  CHECK(mmio.wait_gui_idle(500));
  // A dead device reads all-ones: busy, so the waits time out instead of reporting idle.
  bar.set_dead(true);
  CHECK(!mmio.wait_mc_idle(100));
  CHECK(!mmio.wait_gui_idle(100));
  CHECK(mmio.read(0x8010) == 0xFFFFFFFFu);
}

// The PCIe port and MC pairs keep their index/data pairs together under threads: a model whose data register answers the
// index last written would return a mismatched value if two accesses interleaved.
void test_threads() {
  RegisterModel bar("bar2", kBar2);
  FakeDriverTime time;
  AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RS780, 0x9610, true), time);
  bar.define(0x3C).on_read([&bar](uint64_t) { return bar.peek(0x38) * 3; });
  bar.define(0x28FC).on_read([&bar](uint64_t) { return (bar.peek(0x28F8) & 0x1FF) + 1000; });
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&mmio, t] {
      for (uint32_t i = 0; i < 300; ++i) {
        const uint32_t index = (t * 37 + i) & 0xFF;
        if (mmio.pcie_port_read(index) != index * 3) CHECK(false);
        if (mmio.mc_read(index) != index + 1000) CHECK(false);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
}

}  // namespace

int main() {
  test_direct_and_indexed();
  test_pcie_port();
  test_rs780_mc();
  test_golden();
  test_idle_waits();
  test_threads();
  if (g_failed) {
    printf("AmdR600MmioTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600MmioTest: all passed\n");
  return 0;
}
