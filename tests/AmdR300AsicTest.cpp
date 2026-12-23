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

// Start-up register steps of R300-R500 chips (AMD/R300/AmdR300Asic) against register models: docs/Hardware/AMD/R300.md 7.1 steps 2-4,
// 7.3, 7.4 and every GPU init variant of 7.5, with their waits expiring.
#include <stdint.h>
#include <initializer_list>
#include <stdio.h>
#include <vector>
#include "FakeAmdR300Chip.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Asic.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

AmdR300Chip make(uint16_t id) {
  BusFacts bus;
  bus.pcie_capability = true;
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
  explicit Rig(uint16_t id)
      : chip(make(id)), model("mmio", 0x10000), spaces(model, fake_mc(chip), chip.pcie_index_mask()), access(model, chip, time), asic(access) {
    model.poke(0x00E0, 1u << 16);
    model.poke(0x0E40, 64);        // RBBM_STATUS: FIFO empty, idle
    model.poke(0x0150, 0x14);      // MC_STATUS idle (bit 4 R300 group, bit 2 RS400)
  }
  AmdR300Chip chip;
  RegisterModel model;
  FakeAmdR300Spaces spaces;
  FakeDriverTime time;
  AmdR300Access access;
  AmdR300Asic asic;
};

void test_scratch() {
  Rig rig(0x4E44);
  uint32_t regs[8] = {};
  for (uint32_t i = 0; i < 7; ++i) CHECK(rig.asic.allocate_scratch(&regs[i]) && regs[i] == 0x15E0 + 4 * i);
  CHECK(!rig.asic.allocate_scratch(&regs[7]));
  rig.asic.free_scratch(0x15E8);
  rig.asic.free_scratch(0x1234);   // not a scratch register: ignored
  rig.asic.free_scratch(0x15E9);   // misaligned: ignored
  CHECK(rig.asic.allocate_scratch(&regs[7]) && regs[7] == 0x15E8);
  rig.asic.reset_scratch();
  CHECK(rig.asic.scratch_in_use() == 0);
}

void test_cold_start() {
  {
    Rig rig(0x7140);   // AVIVO: VSTATUS_CNTL cleared, other bits kept
    rig.model.poke(0x0300, 0x00030125);
    rig.model.poke(0x0740, 0x40000000);
    rig.model.poke(0x0770, 0);
    rig.model.poke(0x0B0C, 0x1234);
    rig.asic.cold_start();
    CHECK(rig.model.peek(0x0300) == 0x00000125);
    CHECK(rig.model.peek(0x0B00) == 0 && rig.model.peek(0x0B0C) == 0);
    for (uint32_t i = 0; i < 8; ++i) {
      CHECK(rig.model.writes_to(0x0B0C + 16 * i).size() == 1 && rig.model.writes_to(0x0B04 + 16 * i).size() == 1 &&
            rig.model.writes_to(0x0B08 + 16 * i).size() == 1);
    }
    CHECK(rig.model.peek(0x0740) == 0 && rig.model.writes_to(0x0740).size() == 1);
    CHECK(rig.model.writes_to(0x0770).empty() && rig.model.writes_to(0x0704).empty());   // already 0: not written
  }
  {
    Rig rig(0x4E44);   // legacy: VGA_RENDER_CONTROL untouched
    rig.model.poke(0x0704, 0x1234);
    rig.asic.cold_start();
    CHECK(rig.model.writes_to(0x0300).empty() && rig.model.peek(0x0704) == 0);
  }
}

void test_common_clear_and_clocks() {
  {
    Rig rig(0x4E44);
    for (uint32_t reg : {0x0420u, 0x0540u, 0x0C40u, 0x0094u, 0x02E4u, 0x0950u, 0x09C0u}) rig.model.poke(reg, 0xFFFF);
    rig.spaces.set_pll(0x15, 0xFFFFFFFF);
    rig.asic.common_register_clear();
    for (uint32_t reg : {0x0420u, 0x0540u, 0x0C40u, 0x0094u, 0x02E4u, 0x0950u, 0x09C0u}) CHECK(rig.model.peek(reg) == 0);
    CHECK(rig.spaces.pll(0x15) == ~(1u << 13));
  }
  {
    Rig rig(0x7140);   // not on AVIVO parts
    rig.asic.common_register_clear();
    CHECK(rig.model.write_count() == 0);
  }
  {
    Rig rig(0x4A48);   // R420: FORCE_CP, FORCE_VIP, FORCE_PX, FORCE_TX
    rig.spaces.set_pll(0x0D, 0x1);
    rig.asic.clock_start();
    CHECK(rig.spaces.pll(0x0D) == (0x1u | (1u << 16) | (1u << 23) | (1u << 26) | (1u << 27)));
  }
  {
    Rig rig(0x4E50);   // RV350: + FORCE_VAP
    rig.asic.clock_start();
    CHECK(rig.spaces.pll(0x0D) == ((1u << 16) | (1u << 23) | (1u << 21)));
  }
  {
    Rig rig(0x791E);   // RS690: the three DYN_CNTL force-on bits, SCLK_CNTL untouched
    rig.spaces.set_pll(0x0F, 0x10);
    rig.asic.clock_start();
    CHECK(rig.spaces.pll(0x0F) == 0x11 && rig.spaces.pll(0x11) == 1 && rig.spaces.pll(0x13) == 1);
    for (const auto& write : rig.spaces.pll_writes()) CHECK(write.reg != 0x0D);
  }
}

void test_gpu_init_r300() {
  Rig rig(0x4E44);   // two pipes
  const GpuInitResult result = rig.asic.gpu_init();
  CHECK(result.pipes == 2 && result.z_pipes == 1 && result.timeouts == 0);
  CHECK(result.tile_config == (1u | (1u << 4) | (3u << 1)));
  CHECK(rig.model.peek(0x4018) == result.tile_config);
  CHECK((rig.model.peek(0x170C) & (1u << 31)) != 0);
  CHECK(rig.model.peek(0x3428) == ((1u << 8) | (1u << 17)));
  CHECK(rig.model.wrote_in_order({{0x4018, result.tile_config}, {0x3428, (1u << 8) | (1u << 17)}}));

  Rig one(0x4144);   // the one-pipe R300 variant
  CHECK(one.asic.gpu_init().tile_config == (1u | (1u << 4)));

  Rig rs400(0x5A61);   // RC410 uses the R300 variant (reading pipes the R420 way misdetects it)
  rs400.model.poke(0x402C, 0x3000);
  const GpuInitResult igp = rs400.asic.gpu_init();
  CHECK(igp.pipes == 1 && igp.timeouts == 0 && rs400.model.read_count(0x402C) == 0);
}

void test_gpu_init_r420() {
  Rig rig(0x4A48);
  rig.model.poke(0x402C, 0x3000);   // four pipes
  const GpuInitResult result = rig.asic.gpu_init();
  CHECK(result.pipes == 4 && result.timeouts == 0);
  CHECK(rig.model.peek(0x4274) == 0xF && rig.model.peek(0x42C8) == 0xF);
  CHECK(rig.model.peek(0x4018) == (1u | (1u << 4) | (7u << 1)));
  CHECK(rig.model.wrote_in_order({{0x4274, 0xF}, {0x42C8, 0xF}, {0x4018, 1u | (1u << 4) | (7u << 1)}}));

  Rig se(0x5E4C);   // forced to one pipe
  se.model.poke(0x402C, 0x3000);
  CHECK(se.asic.gpu_init().pipes == 1 && se.model.peek(0x42C8) == 1);
}

void test_gpu_init_r500() {
  {
    Rig rig(0x7140);   // RV515 form
    rig.model.poke(0x0300, 0x30000);
    rig.model.poke(0x170C, 0x4);
    rig.model.poke(0x402C, 0x0300);
    rig.spaces.set_mc(0x08, 1u << 4);
    const GpuInitResult result = rig.asic.gpu_init();
    CHECK(result.timeouts == 0 && result.pipes == 1);
    CHECK(rig.model.peek(0x0300) == 0);
    CHECK(rig.spaces.pll(0x0D) == ((1u << 1) | (3u << 4)));
    CHECK(rig.model.writes_to(0x4128).empty());
  }
  {
    Rig rig(0x71C0);   // RV530, R520 form: GB_FIFO_SIZE2 first, Z pipes from 0x4124
    rig.model.poke(0x4124, 3);
    rig.model.poke(0x402C, 0x1000);
    rig.spaces.set_mc(0x00, 1u << 1);
    const GpuInitResult result = rig.asic.gpu_init();
    CHECK(result.timeouts == 0 && result.pipes == 2 && result.z_pipes == 2);
    CHECK(rig.model.peek(0x4128) == 0xFF);
    CHECK(rig.model.wrote_in_order({{0x4128, 0xFF}, {0x4274, 0xF}}));
    CHECK(rig.spaces.pll(0x0D) != 0);
  }
  {
    Rig rig(0x7100);   // R520: no GB_FIFO_SIZE2, Z pipes 1
    rig.model.poke(0x4124, 3);
    rig.spaces.set_mc(0x00, 1u << 1);
    const GpuInitResult result = rig.asic.gpu_init();
    CHECK(result.z_pipes == 1 && rig.model.writes_to(0x4128).empty() && result.timeouts == 0);
  }
  {
    Rig rig(0x791E);   // RS690: pipes variant then MC idle (MC 0x90 bit 0); no PLL 0x0D write
    rig.spaces.set_mc(0x90, 1);
    const GpuInitResult result = rig.asic.gpu_init();
    CHECK(result.timeouts == 0);
    for (const auto& write : rig.spaces.pll_writes()) CHECK(write.reg != 0x0D);
  }
}

void test_gpu_init_timeouts() {
  {
    Rig rig(0x4E44);
    rig.model.poke(0x0E40, 64 | (1u << 31));   // GUI never idle
    rig.model.poke(0x0150, 0);                 // MC never idle
    const GpuInitResult result = rig.asic.gpu_init();
    CHECK(result.timeouts == 3);
    CHECK(rig.model.peek(0x3428) == ((1u << 8) | (1u << 17)));   // the sources report and go on
  }
  {
    Rig rig(0x7100);   // R520 MC never idle
    const GpuInitResult result = rig.asic.gpu_init();
    CHECK(result.timeouts == 1);
  }
}

}  // namespace

int main() {
  test_scratch();
  test_cold_start();
  test_common_clear_and_clocks();
  test_gpu_init_r300();
  test_gpu_init_r420();
  test_gpu_init_r500();
  test_gpu_init_timeouts();
  if (g_failed) {
    printf("AmdR300AsicTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300AsicTest: all passed\n");
  return 0;
}
