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

// The master control block of the Maxwell/Pascal unit against sections 4, 5.1, 6, 7.1 and 16 of docs/Hardware/Nvidia/MaxwellPascal.md:
// the exact write orders of both interrupt schemes, the service frame, the MSI re-arm, PMC_ENABLE resets with their read-back, the
// GP107/GP108 GR quirk, the decode of PMC_INTR, dead devices, and allow()/block() racing the service frame on several threads.
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

using namespace hardware::nv_maxwell;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nvmaxtest::chip;

namespace {

void test_init_maxwell() {
  nvmaxtest::Bar0 bar0;
  bar0.poke(reg::kPmcBoot0, nvmaxtest::boot0(0x117));
  CHECK(nvmaxwell_mc_init(chip(0x117), bar0) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x000200, 0xffffffff}, {0x000640, 0}, {0x000644, 0}}));
  CHECK_EQ(bar0.read_count(reg::kPmcEnable), 1u);   // the read-back of section 6
  CHECK(bar0.violations().empty());
}

void test_init_pascal() {
  nvmaxtest::Bar0 bar0;
  bar0.poke(reg::kPmcBoot0, nvmaxtest::boot0(0x134));
  CHECK(nvmaxwell_mc_init(chip(0x134), bar0) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x000200, 0xffffffff}, {0x000180, 0xffffffff}, {0x000184, 0xffffffff}}));

  nvmaxtest::Bar0 tegra;
  tegra.poke(reg::kPmcBoot0, nvmaxtest::boot0(0x13b));
  CHECK(nvmaxwell_mc_init(chip(0x13b), tegra) == NvMaxwellStatus::Ok);
  CHECK(tegra.wrote_exactly({{0x000200, 0xffffffff}, {0x00020c, 0xffffffff}, {0x000180, 0xffffffff}, {0x000184, 0xffffffff}}));
}

void test_init_dead() {
  nvmaxtest::Bar0 bar0;
  bar0.set_dead(true);
  CHECK(nvmaxwell_mc_init(chip(0x117), bar0) == NvMaxwellStatus::DeviceLost);
  CHECK_EQ(bar0.write_count(), 0u);   // nothing written to a GPU that is gone
}

void test_maxwell_interrupts() {
  nvmaxtest::Bar0 bar0;
  NvMaxwellInterrupts irq(chip(0x117), bar0);
  irq.allow(0, reg::kIntrPfifo);
  irq.allow(0, reg::kIntrLtc);
  irq.allow(1, reg::kIntrGr);
  irq.arm();
  CHECK(bar0.wrote_exactly({{0x640, 0x100}, {0x640, 0x02000100}, {0x644, 0x1000}, {0x140, 1}, {0x144, 1}}));
  CHECK_EQ(bar0.read_count(0x140), 1u);
  CHECK_EQ(irq.allowed(0), 0x02000100u);
  CHECK_EQ(irq.allowed(1), 0x1000u);
  CHECK_EQ(irq.allowed(2), 0u);

  irq.block(0, reg::kIntrPfifo);
  CHECK_EQ(bar0.peek(0x640), 0x02000000u);

  // The service frame: hold off (with the read-back), read both leaves, then re-arm and the MSI re-arm byte.
  bar0.clear_log();
  bar0.define(reg::kMsiRearmByte).width(1);
  bar0.poke(0x100, 0x02000000);
  bar0.poke(0x104, 0x1000);
  const NvMaxwellPending pending = irq.begin_service();
  CHECK(!pending.dead);
  CHECK_EQ(pending.leaf[0], 0x02000000u);
  CHECK_EQ(pending.leaf[1], 0x1000u);
  irq.end_service();
  CHECK(bar0.wrote_exactly({{0x140, 0}, {0x144, 0}, {0x140, 1}, {0x144, 1}, {0x088068, 0xff}}));
  CHECK_EQ(bar0.read_count(0x140), 2u);
  CHECK(bar0.violations().empty());

  // Bad arguments change nothing.
  bar0.clear_log();
  irq.allow(2, 1);
  irq.allow(0, 0);
  irq.block(5, 1);
  CHECK_EQ(bar0.write_count(), 0u);
}

void test_pascal_interrupts() {
  nvmaxtest::Bar0 bar0;
  NvMaxwellInterrupts irq(chip(0x132), bar0);
  irq.allow(0, reg::kIntrPfifo | reg::kIntrGr);
  irq.allow(0, reg::kIntrPrivring);
  irq.block(0, reg::kIntrGr);
  CHECK(bar0.wrote_exactly({{0x160, 0x1100}, {0x160, 0x40000000}, {0x180, 0x1000}}));
  CHECK_EQ(irq.allowed(0), 0x40000100u);

  bar0.clear_log();
  bar0.poke(0x100, 0x100);
  const NvMaxwellPending pending = irq.begin_service();
  CHECK_EQ(pending.leaf[0], 0x100u);
  irq.end_service();
  CHECK(bar0.wrote_exactly({{0x180, 0xffffffff}, {0x184, 0xffffffff}, {0x160, 0x40000100}, {0x164, 0}, {0x088704, 0}}));
}

void test_tegra_no_msi() {
  nvmaxtest::Bar0 bar0;
  NvMaxwellInterrupts irq(chip(0x12b), bar0);
  (void)irq.begin_service();
  irq.end_service();
  CHECK(bar0.wrote_exactly({{0x140, 0}, {0x144, 0}, {0x140, 1}, {0x144, 1}}));

  nvmaxtest::Bar0 p;
  NvMaxwellInterrupts pirq(chip(0x13b), p);
  (void)pirq.begin_service();
  pirq.end_service();
  CHECK(p.wrote_exactly({{0x180, 0xffffffff}, {0x184, 0xffffffff}, {0x160, 0}, {0x164, 0}}));
}

void test_service_dead() {
  nvmaxtest::Bar0 bar0;
  NvMaxwellInterrupts irq(chip(0x124), bar0);
  bar0.set_dead(true);
  const NvMaxwellPending pending = irq.begin_service();
  CHECK(pending.dead);
  CHECK_EQ(pending.leaf[0] | pending.leaf[1], 0u);

  // One leaf alone reading all-ones is a dead device too.
  nvmaxtest::Bar0 half;
  NvMaxwellInterrupts hirq(chip(0x124), half);
  half.poke(0x104, 0xffffffff);
  CHECK(hirq.begin_service().dead);
}

void test_pmc_enable() {
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  bar0.poke(reg::kPmcEnable, 0xffffffff);
  CHECK(nvmaxwell_pmc_reset(bar0, time, reg::kEnablePmu, 10) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x200, 0xffffdfff}, {0x200, 0xffffffff}}));
  CHECK_EQ(bar0.read_count(0x200), 4u);   // read-modify-write and read-back, twice
  CHECK_EQ(time.total_delay_us(), 10u);

  CHECK(nvmaxwell_pmc_enable(bar0, 0) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_pmc_disable(bar0, 0) == NvMaxwellStatus::BadArgument);

  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  CHECK(nvmaxwell_pmc_disable(dead, reg::kEnableGr) == NvMaxwellStatus::DeviceLost);
  CHECK(nvmaxwell_pmc_reset(dead, time, reg::kEnableGr, 10) == NvMaxwellStatus::DeviceLost);

  // The device falls off the bus between the write and the read-back.
  nvmaxtest::Bar0 falls;
  falls.poke(reg::kPmcEnable, 0xffffefff);
  falls.define(reg::kPmcEnable).on_write([&](uint64_t) { falls.set_dead(true); });
  CHECK(nvmaxwell_pmc_enable(falls, reg::kEnableGr) == NvMaxwellStatus::DeviceLost);
  // PMC_ENABLE reading all-ones on a live chip (every unit enabled) is not a lost device: PMC_BOOT_0 decides.
  nvmaxtest::Bar0 all;
  all.poke(reg::kPmcBoot0, nvmaxtest::boot0(0x134));
  all.poke(reg::kPmcEnable, 0xffffffff);
  CHECK(nvmaxwell_pmc_enable(all, reg::kEnableGr) == NvMaxwellStatus::Ok);
  CHECK_EQ(all.read_count(reg::kPmcBoot0), 2u);
}

void test_gr_reset_quirk() {
  for (uint16_t chipset : {0x137, 0x138}) {
    nvmaxtest::Bar0 bar0;
    FakeDriverTime time;
    bar0.poke(reg::kPmcEnable, 0xffffffff);
    CHECK(nvmaxwell_gr_reset_quirk(chip(chipset), bar0, time) == NvMaxwellStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x200, 0xffffefff}, {0x200, 0xffffffff}}));
    CHECK_EQ(time.total_delay_us(), 50000u);
  }
  for (uint16_t chipset : {0x117, 0x120, 0x12b, 0x130, 0x132, 0x134, 0x136, 0x13b}) {
    nvmaxtest::Bar0 bar0;
    FakeDriverTime time;
    CHECK(nvmaxwell_gr_reset_quirk(chip(chipset), bar0, time) == NvMaxwellStatus::Ok);
    CHECK_EQ(bar0.accesses().size(), 0u);
    CHECK_EQ(time.total_delay_us(), 0u);
  }
}

void test_decode() {
  const uint8_t gr_ce[] = {12, 5, 6};   // PTOP: GR at bit 12, CE0 at 5, CE1 at 6
  const NvMaxwellChip maxwell = chip(0x124);
  NvMaxwellUnitsPending u = nvmaxwell_decode_pending(maxwell, 0x1000 | 0x40 | 0x100 | 0x40000000 | 0x200 | 0x80000000, ArrayView<const uint8_t>(gr_ce));
  CHECK_EQ(u.engines, 0x5u);   // GR and CE1
  CHECK(u.has(NvMaxwellUnit::Pfifo) && u.has(NvMaxwellUnit::Privring));
  CHECK(!u.has(NvMaxwellUnit::ReplayableFault) && !u.has(NvMaxwellUnit::Software));
  CHECK_EQ(u.unclaimed, 0x80000200u);   // bits 9 and 31 are no unit before Pascal

  const NvMaxwellChip pascal = chip(0x134);
  const uint8_t ptop[] = {12, 15, 5, 16, 17};
  u = nvmaxwell_decode_pending(pascal, 0x8000 | 0x200 | 0x80000000 | 0x2000 | 0x08000000 | 0x10, ArrayView<const uint8_t>(ptop));
  CHECK_EQ(u.engines, 0x2u);   // SEC2 at bit 15
  CHECK(u.has(NvMaxwellUnit::ReplayableFault) && u.has(NvMaxwellUnit::Software) && u.has(NvMaxwellUnit::Pfb));
  CHECK_EQ(u.unclaimed, 0x10u);

  // An engine bit from PTOP that collides with a fixed bit belongs to the engine; out-of-range bits and more than 64 engines are ignored.
  const uint8_t odd[] = {8, 40};
  u = nvmaxwell_decode_pending(pascal, 0x100, ArrayView<const uint8_t>(odd));
  CHECK_EQ(u.engines, 0x1u);
  CHECK(!u.has(NvMaxwellUnit::Pfifo));
  uint8_t many[80];
  for (uint8_t& bit : many) bit = 1;
  u = nvmaxwell_decode_pending(pascal, 0x2, ArrayView<const uint8_t>(many));
  CHECK_EQ(u.engines, ~uint64_t{0});
  CHECK_EQ(nvmaxwell_decode_pending(pascal, 0, ArrayView<const uint8_t>()).units, 0u);
}

// allow()/block() from several threads while the interrupt routine runs the service frame: the hardware must end at the published mask.
void test_concurrent_masks(uint16_t chipset) {
  RegisterModel bar0("bar0", nvmaxtest::kBar0Size);
  NvMaxwellInterrupts irq(chip(chipset), bar0);
  const bool pascal = chip(chipset).is_pascal();
  // Pascal's EN_SET / EN_CLEAR are modelled as set/clear ports of one enable register.
  uint32_t enabled = 0;
  std::mutex enabled_mutex;
  if (pascal) {
    bar0.define(0x160).on_write([&](uint64_t v) { std::lock_guard<std::mutex> g(enabled_mutex); enabled |= static_cast<uint32_t>(v); });
    bar0.define(0x180).on_write([&](uint64_t v) { std::lock_guard<std::mutex> g(enabled_mutex); enabled &= ~static_cast<uint32_t>(v); });
  }
  std::atomic<bool> stop{false};
  std::thread routine([&] {
    while (!stop.load()) {
      (void)irq.begin_service();
      irq.end_service();
    }
  });
  std::vector<std::thread> workers;
  for (uint32_t t = 0; t < 4; ++t) {
    workers.emplace_back([&, t] {
      for (uint32_t i = 0; i < 2000; ++i) {
        const uint32_t bit = 1u << (t * 8 + i % 8);   // each worker owns eight bits
        if (i & 1) irq.block(0, bit);
        else irq.allow(0, bit);
      }
      irq.allow(0, 1u << (t * 8));   // and ends with its first bit allowed
    });
  }
  for (std::thread& w : workers) w.join();
  stop.store(true);
  routine.join();
  irq.arm();   // one quiet arm, as the next interrupt would do
  const uint32_t published = irq.allowed(0);
  for (uint32_t t = 0; t < 4; ++t) CHECK(published & (1u << (t * 8)));
  if (pascal) {
    std::lock_guard<std::mutex> g(enabled_mutex);
    CHECK_EQ(enabled, published);
  } else {
    CHECK_EQ(static_cast<uint32_t>(bar0.peek(0x640)), published);
  }
}

}  // namespace

int main() {
  test_init_maxwell();
  test_init_pascal();
  test_init_dead();
  test_maxwell_interrupts();
  test_pascal_interrupts();
  test_tegra_no_msi();
  test_service_dead();
  test_pmc_enable();
  test_gr_reset_quirk();
  test_decode();
  test_concurrent_masks(0x124);
  test_concurrent_masks(0x134);
  return nvmaxtest::report("NvMaxwellMcTest");
}
