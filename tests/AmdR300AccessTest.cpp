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

// Register access of R300-R500 chips (AMD/R300/AmdR300Access) against the index/data models of docs/Hardware/AMD/R300.md 6.2-6.4: every
// family's MC space, the PCIE index mask, the R420 pair access by access, the idle waits of 6.5 with their timeouts, and the R420 lock
// under threads.
#include <stdint.h>
#include <initializer_list>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdR300Chip.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Access.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

AmdR300Chip make(uint16_t id, bool pcie = true) {
  BusFacts bus;
  bus.pcie_capability = pcie;
  AmdR300Chip chip;
  if (!AmdR300Chip::identify(id, bus, &chip)) CHECK(false);
  return chip;
}

FakeMc fake_mc(const AmdR300Chip& chip) {
  switch (chip.mc_space()) {
    case McSpace::R420: return FakeMc::R420;
    case McSpace::Rv515: return FakeMc::Rv515;
    case McSpace::Rs600: return FakeMc::Rs600;
    case McSpace::Rs400: return FakeMc::Rs400;
    case McSpace::Rs690: return FakeMc::Rs690;
    case McSpace::Mmio: return FakeMc::None;
  }
  return FakeMc::None;
}

struct Rig {
  explicit Rig(uint16_t id) : chip(make(id)), model("mmio", 0x10000), spaces(model, fake_mc(chip), chip.pcie_index_mask()), access(model, chip, time) {
    model.poke(0x00E0, 1u << 16);   // CONFIG_CNTL: revision 1, not the R300 A11 part
  }
  AmdR300Chip chip;
  RegisterModel model;
  FakeAmdR300Spaces spaces;
  FakeDriverTime time;
  AmdR300Access access;
};

void test_mc_spaces() {
  // Every MC protocol of 6.4, through the model's decode.
  for (uint16_t id : {uint16_t(0x4A48), uint16_t(0x7140), uint16_t(0x7100), uint16_t(0x7941), uint16_t(0x5A41), uint16_t(0x791E)}) {
    Rig rig(id);
    CHECK(rig.access.valid());
    rig.spaces.set_mc(0x24, 0x5555);
    CHECK(rig.access.mc_read(0x24) == 0x5555);
    rig.access.mc_write(0x2B, 0xA0000001u);
    CHECK(rig.spaces.mc(0x2B) == 0xA0000001u);
    CHECK(rig.access.mc_update(0x2B, 0xF, 0x6) == 0xA0000001u);
    CHECK(rig.spaces.mc(0x2B) == 0xA0000006u);
    CHECK(rig.spaces.protocol_errors() == 0);
  }
  // The R420 pair access by access: index & 0x7F, write enable bit 8.
  {
    Rig rig(0x4A48);
    rig.model.clear_log();
    rig.access.mc_write(0x1A4, 7);   // bit 7 and above of the register number are dropped
    CHECK(rig.model.wrote_exactly({{0x01F8, 0x124}, {0x01FC, 7}}));
    CHECK(rig.spaces.mc(0x24) == 7);
    rig.model.clear_log();
    CHECK(rig.access.mc_read(0x24) == 7);
    CHECK(rig.model.wrote_exactly({{0x01F8, 0x24}}));
  }
  // The R300 group has no indirect space: MC registers are MMIO.
  {
    Rig rig(0x4E44);
    rig.model.poke(0x0148, 0x1234);
    CHECK(rig.access.mc_read(0x0148) == 0x1234);
    rig.access.mc_write(0x014C, 0x0FFFFFFF);
    CHECK(rig.model.peek(0x014C) == 0x0FFFFFFF);
  }
}

void test_pcie_and_pll() {
  {
    Rig rig(0x5B60);   // RV380: mask 0xFF
    rig.access.pcie_write(0x1A2, 0x44);
    CHECK(rig.spaces.pcie(0xA2) == 0x44 && rig.spaces.protocol_errors() == 0);
    CHECK(rig.model.writes_to(0x0030).back() == 0xA2);
  }
  {
    Rig rig(0x7140);   // RV515: mask 0x7FF
    rig.access.pcie_write(0x1A2, 0x44);
    CHECK(rig.spaces.pcie(0x1A2) == 0x44 && rig.spaces.protocol_errors() == 0);
    rig.spaces.set_pcie(0x10, 0xC);
    CHECK(rig.access.pcie_read(0x10) == 0xC);
  }
  {
    Rig rig(0x4E44);
    rig.access.pll_write(0x0D, 0x123);
    CHECK(rig.spaces.pll(0x0D) == 0x123);
    CHECK(rig.access.pll_update(0x0D, 0xF00, 0x400) == 0x123);
    CHECK(rig.spaces.pll(0x0D) == 0x423 && rig.spaces.protocol_errors() == 0);
  }
}

void test_waits() {
  {
    Rig rig(0x4E44);
    rig.model.define(0x0E40).script({3, 10, 64});
    CHECK(rig.access.wait_fifo(10) == Wait::Ok);
    CHECK(rig.time.delay_count() == 1);
  }
  {
    Rig rig(0x4E44);
    rig.model.poke(0x0E40, 64 | (1u << 31));   // FIFO empty, GUI busy for ever
    const uint64_t before = rig.time.total_delay_us();
    CHECK(rig.access.wait_gui_idle() == Wait::Timeout);
    CHECK(rig.time.total_delay_us() - before == AmdR300Access::kStandardPolls);
    rig.model.poke(0x0E40, 64);
    CHECK(rig.access.wait_gui_idle() == Wait::Ok);
  }
  {
    Rig rig(0x4E44);
    rig.model.poke(0x0E40, 0);   // FIFO full: the GUI wait expires on the FIFO part
    CHECK(rig.access.wait_gui_idle() == Wait::Timeout);
    rig.model.poke(0x0E40, 1u << 16);
    CHECK(rig.access.wait_cp_idle() == Wait::Timeout);
    rig.model.poke(0x0E40, 0);
    CHECK(rig.access.wait_cp_idle() == Wait::Ok);
  }
  {
    Rig rig(0x4E44);   // MC_STATUS 0x0150 bit 4
    CHECK(rig.access.wait_mc_idle() == Wait::Timeout);
    rig.model.poke(0x0150, 1u << 4);
    CHECK(rig.access.wait_mc_idle() == Wait::Ok);
  }
  {
    Rig rig(0x5A41);   // RS400: MMIO 0x0150 bit 2
    rig.model.poke(0x0150, 1u << 4);
    CHECK(rig.access.wait_mc_idle() == Wait::Timeout);
    rig.model.poke(0x0150, 1u << 2);
    CHECK(rig.access.wait_mc_idle() == Wait::Ok);
  }
  {
    Rig rig(0x7140);   // RV515: MC 0x08 bit 4
    rig.spaces.set_mc(0x08, 1u << 4);
    CHECK(rig.access.wait_mc_idle() == Wait::Ok);
  }
  {
    Rig rig(0x7100);   // R520: MC 0x00 bit 1
    rig.spaces.set_mc(0x00, 1u << 4);
    CHECK(rig.access.wait_mc_idle() == Wait::Timeout);
    rig.spaces.set_mc(0x00, 1u << 1);
    CHECK(rig.access.wait_mc_idle() == Wait::Ok);
  }
  {
    Rig rig(0x791E);   // RS690: MC 0x90 bit 0
    rig.spaces.set_mc(0x90, 1);
    CHECK(rig.access.wait_mc_idle() == Wait::Ok);
    CHECK(rig.spaces.protocol_errors() == 0);
  }
  {
    // A dead chip: every read all ones. The FIFO and MC waits are satisfied by all ones, the GUI wait expires (bit 31 set).
    Rig rig(0x4E44);
    rig.model.set_dead(true);
    CHECK(rig.access.wait_gui_idle() == Wait::Timeout);
  }
}

void test_threads() {
  // The R420 pair is shared: two threads writing and reading their own registers must never see each other's index.
  Rig rig(0x4A48);
  constexpr int kRounds = 2000;
  int mismatches = 0;
  auto worker = [&](uint32_t reg) {
    for (int i = 0; i < kRounds; ++i) {
      rig.access.mc_write(reg, reg * 1000 + static_cast<uint32_t>(i));
      if (rig.access.mc_read(reg) != reg * 1000 + static_cast<uint32_t>(i)) __atomic_fetch_add(&mismatches, 1, __ATOMIC_RELAXED);
    }
  };
  std::thread a(worker, 0x10), b(worker, 0x20), c(worker, 0x30);
  a.join(), b.join(), c.join();
  CHECK(mismatches == 0);
  CHECK(rig.spaces.protocol_errors() == 0);
}

}  // namespace

int main() {
  test_mc_spaces();
  test_pcie_and_pll();
  test_waits();
  test_threads();
  if (g_failed) {
    printf("AmdR300AccessTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300AccessTest: all passed\n");
  return 0;
}
