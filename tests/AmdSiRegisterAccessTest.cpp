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

// Host test of the GFX6 / GFX7 register access (docs/Hardware/AMD/SouthernSeaIslands.md section 6) against FakeAmdSiGpu: the direct window
// and MM_INDEX beyond it, every index/data space with its index width and read-backs, SMC auto-increment uploads, the ROM read, the
// GRBM/SRBM selections, the register wait, and several threads using the pairs at once (each pair's lock keeps index and data together).
#include <stdio.h>
#include <string.h>
#include <thread>
#include <vector>
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"

using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

void test_direct_and_far() {
  FakeAmdSiGpu gpu(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
  access.write(0x8010, 0x12345678);
  CHECK_EQ(gpu.bar.peek(0x8010), 0x12345678);
  CHECK_EQ(access.read(0x8010), 0x12345678);
  // The last dword of the window is still direct.
  access.write(0x3FFFC, 7);
  CHECK_EQ(gpu.bar.peek(0x3FFFC), 7);
  // Beyond the window: MM_INDEX then MM_DATA.
  gpu.bar.clear_log();
  access.write(0x40000, 0xCAFE);
  CHECK(gpu.bar.wrote_exactly({{0x0, 0x40000}, {0x4, 0xCAFE}}));
  CHECK_EQ(gpu.far.values[0x40000], 0xCAFE);
  CHECK_EQ(access.read(0x40000), 0xCAFE);
  CHECK_EQ(access.update(0x8010, 0xFF00, 0xAB00), 0x12345678);
  CHECK_EQ(gpu.bar.peek(0x8010), 0x1234AB78);
  // write_if_changed: no write when the value is already there.
  gpu.bar.clear_log();
  access.write_if_changed(0x8010, 0x1234AB78);
  CHECK_EQ(gpu.bar.write_count(), 0);
  access.write_if_changed(0x8010, 1);
  CHECK_EQ(gpu.bar.write_count(), 1);
  CHECK(gpu.bar.violations().empty());
}

void test_spaces_gfx6() {
  FakeAmdSiGpu gpu(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
  CHECK(access.available(IndirectSpace::PciePort));
  CHECK(access.available(IndirectSpace::ClockGen));
  CHECK(!access.available(IndirectSpace::Didt));
  CHECK(!access.available(IndirectSpace::Count));
  uint32_t value = 0;
  // A space that GFX6 does not have: refused, nothing touched.
  gpu.bar.clear_log();
  CHECK(!access.indirect_write(IndirectSpace::Didt, 1, 2));
  CHECK(!access.indirect_read(IndirectSpace::Didt, 1, &value));
  CHECK(!access.indirect_update(IndirectSpace::Didt, 1, 1, 1));
  CHECK_EQ(gpu.bar.accesses().size(), 0);
  // PCIE port: 8-bit index, index and data read back.
  gpu.bar.clear_log();
  CHECK(access.indirect_write(IndirectSpace::PciePort, 0x1A2, 0x55));
  CHECK_EQ(gpu.space_peek(gpu.pcie_port, 0xA2), 0x55);
  CHECK(gpu.bar.wrote_exactly({{0x38, 0xA2}, {0x3C, 0x55}}));
  CHECK_EQ(gpu.bar.read_count(0x38), 1);
  CHECK_EQ(gpu.bar.read_count(0x3C), 1);
  CHECK(access.indirect_read(IndirectSpace::PciePort, 0xA2, &value));
  CHECK_EQ(value, 0x55);
  // GFX6 PCIE: no read-back.
  gpu.bar.clear_log();
  CHECK(access.indirect_write(IndirectSpace::Pcie, 0x10, 0x99));
  CHECK_EQ(gpu.bar.read_count(0x30), 0);
  CHECK_EQ(gpu.bar.read_count(0x34), 0);
  CHECK_EQ(gpu.space_peek(gpu.pcie, 0x10), 0x99);
  // 16-bit index spaces.
  CHECK(access.indirect_write(IndirectSpace::PifPhy0, 0x12345, 1));
  CHECK_EQ(gpu.space_peek(gpu.pif0, 0x2345), 1);
  CHECK(access.indirect_write(IndirectSpace::PifPhy1, 0x0010, 2));
  CHECK_EQ(gpu.space_peek(gpu.pif1, 0x10), 2);
  CHECK(access.indirect_write(IndirectSpace::ClockGen, 0x00ABCDEF, 3));
  CHECK_EQ(gpu.space_peek(gpu.cg, 0xCDEF), 3);
  // UVD context: 9-bit index.
  CHECK(access.indirect_write(IndirectSpace::UvdContext, 0x3FF, 4));
  CHECK_EQ(gpu.space_peek(gpu.uvd_ctx, 0x1FF), 4);
  CHECK(access.indirect_write(IndirectSpace::McIoDebug, 0x9F, 0x1F0));
  CHECK_EQ(gpu.space_peek(gpu.mc_io, 0x9F), 0x1F0);
  CHECK(access.indirect_update(IndirectSpace::McIoDebug, 0x9F, 0xF, 0x5));
  CHECK_EQ(gpu.space_peek(gpu.mc_io, 0x9F), 0x1F5);
  // SMC.
  access.smc_write(0x80000004, 1);
  CHECK_EQ(gpu.smc_peek(0x80000004), 1);
  CHECK_EQ(access.smc_read(0x80000004), 1);
  CHECK_EQ(access.smc_update(0x80000004, 1, 0), 1);
  CHECK_EQ(gpu.smc_peek(0x80000004), 0);
  CHECK(strcmp(indirect_space_name(IndirectSpace::Smc), "SMC") == 0);
  CHECK(strcmp(indirect_space_name(IndirectSpace::Count), "unknown") == 0);
}

void test_spaces_gfx7() {
  FakeAmdSiGpu gpu(Gen::Gfx7);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
  CHECK(!access.available(IndirectSpace::PciePort));
  CHECK(!access.available(IndirectSpace::PifPhy0));
  CHECK(!access.available(IndirectSpace::ClockGen));
  CHECK(access.available(IndirectSpace::Didt));
  // GFX7 PCIE: 32-bit index at 0x38, read back both.
  gpu.bar.clear_log();
  CHECK(access.indirect_write(IndirectSpace::Pcie, 0x100100A0, 0x77));
  CHECK_EQ(gpu.space_peek(gpu.pcie, 0x100100A0), 0x77);
  CHECK_EQ(gpu.bar.read_count(0x38), 1);
  CHECK_EQ(gpu.bar.read_count(0x3C), 1);
  CHECK(access.indirect_write(IndirectSpace::Didt, 0x20, 0x3));
  CHECK_EQ(gpu.space_peek(gpu.didt, 0x20), 3);
  // ROM inside the SMC space (AtomBios.md 7.1.2): ixROM_INDEX = 0, then ixROM_DATA read once per dword through SMC_IND_DATA_0.
  gpu.rom.clear();
  for (uint32_t i = 0; i < 40; ++i) gpu.rom.push_back(static_cast<uint8_t>(0xA0 + i));
  uint8_t rom[16] = {};
  gpu.bar.clear_log();
  CHECK(access.read_rom(ByteView(rom, sizeof(rom))));
  for (uint32_t i = 0; i < 16; ++i) CHECK_EQ(rom[i], static_cast<uint8_t>(0xA0 + i));
  CHECK_EQ(gpu.smc_peek(0xC0600010), 0);
  CHECK_EQ(gpu.bar.peek(0x200), 0xC0600014);
  CHECK_EQ(gpu.bar.read_count(0x204), 4);
  // A second read starts at 0 again; past the end the ROM reads as 0xFF.
  uint8_t again[48] = {};
  CHECK(access.read_rom(ByteView(again, sizeof(again))));
  CHECK_EQ(again[0], 0xA0);
  CHECK_EQ(again[39], 0xA0 + 39);
  CHECK_EQ(again[40], 0xFF);
  CHECK(!access.read_rom(ByteView(rom, 6)));   // not whole dwords: refused
  {
    // RomLock holds the SMC pair's lock: the AtomBios unit drives the pair itself.
    AmdSiRegisterAccess::RomLock lock(access);
    CHECK(&lock.bar() == static_cast<hardware::driver::IRegisterSpace*>(&gpu.bar));
  }
  CHECK_EQ(access.grbm_gfx_index_offset(), 0x30800);
}

void test_smc_upload() {
  for (Gen gen : {Gen::Gfx6, Gen::Gfx7}) {
    FakeAmdSiGpu gpu(gen);
    drivertest::FakeDriverTime time;
    AmdSiRegisterAccess access(gpu.bar, gen == Gen::Gfx6 ? Generation::Gfx6 : Generation::Gfx7, time);
    const uint64_t cntl = gen == Gen::Gfx6 ? 0x228 : 0x240;
    const uint8_t bytes[] = {0x0E, 0x00, 0x40, 0x40, 0x11, 0x22, 0x33, 0x44, 0xDE, 0xAD, 0xBE, 0xEF};
    CHECK(access.smc_upload_big_endian(0x10000, ConstByteView(bytes, sizeof(bytes))));
    CHECK_EQ(gpu.smc_peek(0x10000), 0x0E004040);
    CHECK_EQ(gpu.smc_peek(0x10004), 0x11223344);
    CHECK_EQ(gpu.smc_peek(0x10008), 0xDEADBEEF);
    // Auto-increment was switched on before the data and off after it.
    const auto cntl_writes = gpu.bar.writes_to(cntl);
    CHECK_EQ(cntl_writes.size(), 2);
    if (cntl_writes.size() == 2) {
      CHECK_EQ(cntl_writes[0] & 1, 1);
      CHECK_EQ(cntl_writes[1] & 1, 0);
    }
    CHECK_EQ(gpu.bar.writes_to(0x200).size(), 1);   // the index once
    // Not a multiple of 4: refused before anything is written.
    gpu.bar.clear_log();
    CHECK(!access.smc_upload_big_endian(0x10000, ConstByteView(bytes, 5)));
    CHECK_EQ(gpu.bar.write_count(), 0);
    // Word form.
    const uint32_t words[] = {1, 2, 3};
    access.smc_write_auto_increment(0x200, ArrayView<const uint32_t>(words, 3));
    CHECK_EQ(gpu.smc_peek(0x200), 1);
    CHECK_EQ(gpu.smc_peek(0x208), 3);
    CHECK_EQ(gpu.bar.peek(cntl) & 1, 0);
  }
}

void test_rom() {
  FakeAmdSiGpu gpu(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
  for (uint32_t i = 0; i < 64; ++i) gpu.rom.push_back(static_cast<uint8_t>(i ^ 0x55));
  gpu.rom[0] = 0x55;
  gpu.rom[1] = 0xAA;
  uint8_t out[64] = {};
  CHECK(access.read_rom(ByteView(out, sizeof(out))));
  CHECK_EQ(out[0], 0x55);
  CHECK_EQ(out[1], 0xAA);
  for (uint32_t i = 2; i < 64; ++i) CHECK_EQ(out[i], static_cast<uint8_t>(i ^ 0x55));
  CHECK_EQ(gpu.bar.writes_to(0xA8).size(), 1);
  CHECK_EQ(gpu.bar.read_count(0xAC), 16);
  // A length that is not whole dwords: refused.
  CHECK(!access.read_rom(ByteView(out, 3)));
}

void test_selections() {
  FakeAmdSiGpu gpu(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
  CHECK_EQ(AmdSiRegisterAccess::grbm_index_value(AmdSiRegisterAccess::kAll, AmdSiRegisterAccess::kAll), 0xE0000000);
  CHECK_EQ(AmdSiRegisterAccess::grbm_index_value(1, 0), (1u << 30) | (1u << 16));
  CHECK_EQ(AmdSiRegisterAccess::grbm_index_value(AmdSiRegisterAccess::kAll, 1), (1u << 31) | (1u << 30) | (1u << 8));
  {
    AmdSiRegisterAccess::GrbmSelection select(access, 1, 1);
    CHECK_EQ(gpu.bar.peek(0x802C), (1u << 30) | (1u << 16) | (1u << 8));
    select.select(0, 1);
    CHECK_EQ(gpu.bar.peek(0x802C), (1u << 30) | (1u << 8));
  }
  CHECK_EQ(gpu.bar.peek(0x802C), 0xE0000000);
  // SRBM on GFX6: no register, nothing written.
  gpu.bar.clear_log();
  { AmdSiRegisterAccess::SrbmSelection select(access, 1, 2, 3, 4); }
  CHECK_EQ(gpu.bar.write_count(), 0);

  FakeAmdSiGpu gpu7(Gen::Gfx7);
  AmdSiRegisterAccess access7(gpu7.bar, Generation::Gfx7, time);
  CHECK_EQ(AmdSiRegisterAccess::srbm_value(1, 2, 3, 4), 2 | (1 << 2) | (4 << 4) | (3 << 8));
  {
    AmdSiRegisterAccess::SrbmSelection select(access7, 1, 2, 3, 4);
    CHECK_EQ(gpu7.bar.peek(0xE44), 2 | (1 << 2) | (4 << 4) | (3 << 8));
  }
  CHECK_EQ(gpu7.bar.peek(0xE44), 0);
  { AmdSiRegisterAccess::GrbmSelection select(access7, 0, 0); }
  CHECK_EQ(gpu7.bar.peek(0x30800), 0xE0000000);
}

void test_wait() {
  FakeAmdSiGpu gpu(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
  // Immediately true: no delay.
  gpu.bar.poke(0x8010, 1);
  CHECK(access.wait(0x8010, 1, 1));
  CHECK_EQ(time.delay_count(), 0);
  // True after three polls.
  gpu.bar.define(0x8014).script({0, 0, 0, 2});
  uint32_t last = 0;
  CHECK(access.wait(0x8014, 2, 2, &last));
  CHECK_EQ(last, 2);
  CHECK_EQ(time.delay_count(), 3);
  // Never: the full time-out of 100000 polls of 1 us.
  const uint64_t before = time.total_delay_us();
  CHECK(!access.wait(0x8018, 1, 1, &last));
  CHECK_EQ(time.total_delay_us() - before, kRegisterTimeoutPolls);
  // A dead device times out too (all ones never matches a 0 wanted).
  gpu.bar.set_dead(true);
  CHECK(!access.wait(0x8010, 1, 0));
  CHECK(!access.wait_smc(0x80000004, 1u << 24, 0));
}

// Several threads drive different pairs and the same pair at once; each access must land in its own space at its own index.
void test_threads() {
  FakeAmdSiGpu gpu(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
  constexpr uint32_t kThreads = 6, kRounds = 300;
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&access, t]() {
      for (uint32_t i = 0; i < kRounds; ++i) {
        const uint32_t index = (t << 8) | (i & 0xFF);
        access.smc_write(0x1000 + index * 4, index ^ 0xA5A5);
        (void)access.indirect_write(IndirectSpace::ClockGen, index, index + 1);
        (void)access.indirect_write(IndirectSpace::McIoDebug, index, index + 2);
        access.write(0x50000 + index * 4, index + 3);   // through MM_INDEX
      }
    });
  }
  for (auto& thread : threads) thread.join();
  bool all = true;
  for (uint32_t t = 0; t < kThreads; ++t) {
    for (uint32_t i = 0; i < kRounds; ++i) {
      const uint32_t index = (t << 8) | (i & 0xFF);
      all &= gpu.smc_peek(0x1000 + index * 4) == (index ^ 0xA5A5);
      all &= gpu.space_peek(gpu.cg, index) == index + 1;
      all &= gpu.space_peek(gpu.mc_io, index) == index + 2;
      all &= access.read(0x50000 + index * 4) == index + 3;
    }
  }
  CHECK(all);
  CHECK(gpu.bar.violations().empty());
}

}  // namespace

int main() {
  test_direct_and_far();
  test_spaces_gfx6();
  test_spaces_gfx7();
  test_smc_upload();
  test_rom();
  test_selections();
  test_wait();
  test_threads();
  if (g_failed) {
    printf("AmdSiRegisterAccessTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiRegisterAccessTest: all passed\n");
  return 0;
}
