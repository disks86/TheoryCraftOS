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

// Host test of the GFX9 READ_MMR_REG register source (docs/Hardware/AMD/Vega.md 6.4, 17) through AmdgpuCore's read_mmr_run: every
// register of the allow list is readable, every other offset refused (and the walk stops there), GB_ADDR_CONFIG and DB_DEBUG2 come
// from the cache, an SE/SH request selects that copy and restores broadcast, SDMA1 is absent on a one-engine chip, and several threads
// read banked registers at once.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9ReadMmr.hpp"

using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;
using amdgfx9test::gc_byte;
namespace gcr = hardware::amd_gfx9::reg::gc;
namespace core = hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct Rig {
  explicit Rig(Chip chip = Chip::kVega10) : mmio(gpu.bar, time), gc(mmio, chip, bases(chip)) {}
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  core::AmdCoreMmio mmio;
  AmdGfx9Gc gc;
};

uint32_t word_of(hardware::amd_gfx9::reg::Reg r) { return static_cast<uint32_t>(gc_byte(r) / 4); }

void test_allow_list() {
  Rig rig;
  rig.gpu.bar.poke(gc_byte(gcr::kDbDebug2), 0x12345678);
  rig.gpu.bar.poke(gc_byte(gcr::kGrbmStatus), 0xA0000000);
  AmdGfx9ReadMmr mmr(rig.gc);
  const hardware::amd_gfx9::reg::Reg live[] = {gcr::kGrbmStatus,     gcr::kGrbmStatus2,     gcr::kGrbmStatusSe0, gcr::kGrbmStatusSe1,
                                               gcr::kGrbmStatusSe2,  gcr::kGrbmStatusSe3,   gcr::kCpStat,        gcr::kCpStalledStat1,
                                               gcr::kCpStalledStat2, gcr::kCpStalledStat3,  gcr::kCpCpfBusyStat, gcr::kCpCpfStalledStat1,
                                               gcr::kCpCpfStatus,    gcr::kCpCpcBusyStat,   gcr::kCpCpcStalledStat1, gcr::kCpCpcStatus};
  for (const auto& r : live) CHECK(mmr.allowed(word_of(r)));
  CHECK(mmr.allowed(0x1260 + 0x25));   // SDMA0_STATUS_REG
  CHECK(mmr.allowed(0x1460 + 0x25));   // SDMA1_STATUS_REG
  CHECK(mmr.allowed(word_of(gcr::kGbAddrConfig)));
  CHECK(mmr.allowed(word_of(gcr::kDbDebug2)));
  CHECK(!mmr.allowed(word_of(gcr::kGrbmGfxIndex)));
  CHECK(!mmr.allowed(word_of(gcr::kRlcSafeMode)));
  CHECK(!mmr.allowed(0));
  CHECK(!mmr.allowed(0x1260 + 0x26));

  // Through read_mmr_run: one live register.
  core::ReadMmrRequest request;
  request.dword_offset = word_of(gcr::kGrbmStatus);
  request.count = 1;
  uint8_t out[16] = {};
  uint32_t copy = 0;
  CHECK(core::read_mmr_run(request, mmr, 4, ByteView(out, 16), &copy) == 0);
  CHECK_EQ(copy, 4u);
  CHECK_EQ(out[3], 0xA0u);

  // GB_ADDR_CONFIG and DB_DEBUG2 from the cache: no register read, the cached value even after the register changed.
  rig.gpu.bar.poke(gc_byte(gcr::kDbDebug2), 0x1);
  const uint64_t reads = rig.gpu.bar.read_count(gc_byte(gcr::kDbDebug2));
  uint32_t value = 0;
  CHECK(mmr.read(core::kReadMmrBroadcast, core::kReadMmrBroadcast, word_of(gcr::kDbDebug2), &value));
  CHECK_EQ(value, 0x12345678u);
  CHECK_EQ(rig.gpu.bar.read_count(gc_byte(gcr::kDbDebug2)), reads);
  CHECK(mmr.read(core::kReadMmrBroadcast, core::kReadMmrBroadcast, word_of(gcr::kGbAddrConfig), &value));
  CHECK_EQ(value, 0x2A114042u);   // the fixed Vega 10 value of 5.3
  mmr.refresh_cache();
  CHECK_EQ(mmr.cached_db_debug2(), 1u);

  // A range that runs past the list stops with EFAULT.
  request.dword_offset = word_of(gcr::kGrbmStatusSe0);   // SE0, SE1, then 0x2007 which is not listed
  request.count = 3;
  CHECK(core::read_mmr_run(request, mmr, 12, ByteView(out, 16), &copy) == -14);   // EFAULT
  request.count = 2;
  CHECK(core::read_mmr_run(request, mmr, 8, ByteView(out, 16), &copy) == 0);
}

void test_selection() {
  Rig rig;
  AmdGfx9ReadMmr mmr(rig.gc);
  // The model records GRBM_GFX_INDEX writes; a banked read selects SE 2 / SH 1 and restores broadcast.
  rig.gpu.bar.clear_log();
  uint32_t value = 0;
  CHECK(mmr.read(2, 1, word_of(gcr::kGrbmStatusSe2), &value));
  CHECK(rig.gpu.bar.wrote_exactly({{gc_byte(gcr::kGrbmGfxIndex), grbm_gfx_index_value(2, 1, kBroadcast)},
                                   {gc_byte(gcr::kGrbmGfxIndex), kGrbmGfxIndexBroadcast}}));
  rig.gpu.bar.clear_log();
  CHECK(mmr.read(1, core::kReadMmrBroadcast, word_of(gcr::kGrbmStatus), &value));
  CHECK(rig.gpu.bar.wrote_exactly({{gc_byte(gcr::kGrbmGfxIndex), grbm_gfx_index_value(1, kBroadcast, kBroadcast)},
                                   {gc_byte(gcr::kGrbmGfxIndex), kGrbmGfxIndexBroadcast}}));
  rig.gpu.bar.clear_log();
  CHECK(mmr.read(core::kReadMmrBroadcast, core::kReadMmrBroadcast, word_of(gcr::kCpStat), &value));
  CHECK(rig.gpu.bar.writes().empty());   // broadcast: no selection
  // A refused offset selects nothing.
  CHECK(!mmr.read(1, 1, word_of(gcr::kGrbmGfxIndex), &value));
  CHECK(rig.gpu.bar.writes().empty());
  CHECK_EQ(rig.gpu.grbm_gfx_index(), kGrbmGfxIndexBroadcast);
}

void test_chips() {
  Rig raven(Chip::kRaven);   // one SDMA engine: no SDMA1_STATUS_REG
  AmdGfx9ReadMmr mmr(raven.gc);
  CHECK(mmr.allowed(0x1260 + 0x25));
  CHECK(!mmr.allowed(0x1460 + 0x25));
  Rig v20(Chip::kVega20);    // SDMA1 at 0x1860; GB_ADDR_CONFIG read from the register (5.3)
  v20.gpu.bar.poke(gc_byte(gcr::kGbAddrConfig), 0x00000003);
  AmdGfx9ReadMmr m20(v20.gc);
  CHECK(m20.allowed(0x1860 + 0x25));
  CHECK(!m20.allowed(0x1460 + 0x25));
  CHECK_EQ(m20.cached_gb_addr_config(), gb_addr_config(Chip::kVega20, 3));
  Rig arct(Chip::kArcturus);  // eight engines, still only SDMA0 and SDMA1 listed
  AmdGfx9ReadMmr ma(arct.gc);
  CHECK(!ma.allowed(0x1E000 + 0x25));
}

void test_threads() {
  Rig rig;
  rig.gpu.set_rb_disable(0, 0, 0x11);   // any banked register works as a marker of the selection
  AmdGfx9ReadMmr mmr(rig.gc);
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&mmr, t] {
      uint32_t value = 0;
      for (int i = 0; i < 300; ++i) (void)mmr.read(t, t & 1, word_of(gcr::kGrbmStatusSe0) + 0, &value);
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(rig.gpu.grbm_gfx_index(), kGrbmGfxIndexBroadcast);
  // Every selection write was followed by its restore before the next selection (the lock held for the whole read).
  const std::vector<uint64_t> writes = rig.gpu.bar.writes_to(gc_byte(gcr::kGrbmGfxIndex));
  CHECK(writes.size() == 2 * 4 * 300);
  bool paired = true;
  for (size_t i = 0; i + 1 < writes.size(); i += 2) paired &= writes[i] != kGrbmGfxIndexBroadcast && writes[i + 1] == kGrbmGfxIndexBroadcast;
  CHECK(paired);
}

}  // namespace

int main() {
  test_allow_list();
  test_selection();
  test_chips();
  test_threads();
  if (g_failed) {
    printf("AmdGfx9ReadMmrTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9ReadMmrTest: all passed\n");
  return 0;
}
