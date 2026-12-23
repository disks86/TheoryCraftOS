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

// Host test of Navi 4x register access (docs/Hardware/AMD/Navi4x.md sections 4, 6): segment bases from a discovery table, direct and
// RSMU access, polls and their time-outs, a dead device, the GRBM_GFX_CNTL and GRBM_GFX_INDEX selections under contention from several
// threads, RLC safe mode (nesting and time-out), the GPU clock counter and ROM reads.
#include <stdio.h>
#include <memory>
#include <thread>
#include <vector>
#include "FakeAmdNavi4xGpu.hpp"

using namespace hardware::amd_navi4x;
using drivertest::FakeNavi4xGpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

void add_entry(hardware::amd_core::DiscoveryTable& t, hardware::amd_core::Ip ip, std::initializer_list<uint32_t> bases, uint8_t instance = 0) {
  hardware::amd_core::IpEntry& e = t.entries[t.entry_count++];
  e.hw_id = hardware::amd_core::kIpHardwareId[static_cast<uint32_t>(ip)];
  e.instance = instance;
  for (uint32_t base : bases) e.base[e.base_count++] = base;
  e.bases_listed = e.base_count;
}

void test_bases() {
  using hardware::amd_core::Ip;
  auto table = std::make_unique<hardware::amd_core::DiscoveryTable>();
  table->valid = true;
  add_entry(*table, Ip::kGc, {0x1260, 0xA000, 0x1C000});
  add_entry(*table, Ip::kGc, {0x9999}, 1);   // a second instance is not used
  add_entry(*table, Ip::kMmhub, {0x1A000});
  add_entry(*table, Ip::kAthub, {0x0C00});
  add_entry(*table, Ip::kOsssys, {0x4260});
  add_entry(*table, Ip::kNbio, {0x0, 0x14, 0xD20});
  add_entry(*table, Ip::kHdp, {0x0F20});
  add_entry(*table, Ip::kSmuio, {0x16800, 0x16A00});
  add_entry(*table, Ip::kMp0, {0x16000});
  add_entry(*table, Ip::kMp1, {0x16200, 0x16400});
  SegmentBases bases;
  reg::Block missing = reg::Block::kGc;
  CHECK(bases_from_discovery(*table, &bases, &missing));
  CHECK(bases.count[static_cast<uint32_t>(reg::Block::kGc)] == 3 && bases.base[0][1] == 0xA000);
  CHECK(bases.count[static_cast<uint32_t>(reg::Block::kLsdma)] == 0 && bases.count[static_cast<uint32_t>(reg::Block::kPcie)] == 0);
  CHECK(bases.has(reg::Block::kNbio, 2) && !bases.has(reg::Block::kNbio, 3));
  CHECK(!block_required(reg::Block::kLsdma) && !block_required(reg::Block::kPcie) && block_required(reg::Block::kMp1));
  CHECK(discovery_slot(reg::Block::kNbio) == Ip::kNbio && discovery_slot(reg::Block::kPcie) == Ip::kPcie);

  // Without MP1 the table is refused and names the block; `out` is untouched.
  auto partial = std::make_unique<hardware::amd_core::DiscoveryTable>();
  add_entry(*partial, Ip::kGc, {0x1260, 0xA000});
  add_entry(*partial, Ip::kMmhub, {0x1A000});
  add_entry(*partial, Ip::kAthub, {0x0C00});
  add_entry(*partial, Ip::kOsssys, {0x4260});
  add_entry(*partial, Ip::kNbio, {0x0, 0x14, 0xD20});
  add_entry(*partial, Ip::kHdp, {0x0F20});
  add_entry(*partial, Ip::kSmuio, {0x16800, 0x16A00});
  add_entry(*partial, Ip::kMp0, {0x16000});
  SegmentBases kept;
  kept.count[0] = 7;
  CHECK(!bases_from_discovery(*partial, &kept, &missing) && missing == reg::Block::kMp1 && kept.count[0] == 7);
  // An entry that lists no bases counts as absent.
  add_entry(*partial, Ip::kMp1, {});
  CHECK(!bases_from_discovery(*partial, &kept, &missing) && missing == reg::Block::kMp1);
}

void test_access() {
  FakeNavi4xGpu gpu;
  // Section 4: GB_ADDR_CONFIG at byte 0x98F8 and GRBM_GFX_INDEX at 0x30800 with the GC bases 0x1260 / 0xA000.
  CHECK(gpu.at(reg::kGbAddrConfig) == 0x98F8 && gpu.at(reg::kGrbmGfxIndex) == 0x30800);
  CHECK(gpu.mmio.word(reg::kLsdmaMemPowerCtrl) != kNoWord);
  gpu.regs.poke(gpu.at(reg::kGbAddrConfig), 0x08200545);
  CHECK(gpu.mmio.read(reg::kGbAddrConfig) == 0x08200545);
  gpu.mmio.write(reg::kScratchReg0, 0xCAFE);
  CHECK(gpu.regs.peek(gpu.at(reg::kScratchReg0)) == 0xCAFE);
  CHECK(gpu.mmio.update(reg::kScratchReg0, 0xFF00, 0x1200) == 0xCAFE && gpu.regs.peek(gpu.at(reg::kScratchReg0)) == 0x12FE);
  CHECK(gpu.mmio.write_field(reg::kGrbmGfxCntl, reg::kGrbmGfxCntl_Meid, 3) == 0 && gpu.regs.peek(gpu.at(reg::kGrbmGfxCntl)) == 0xC);
  CHECK(gpu.mmio.read_field(reg::kGrbmGfxCntl, reg::kGrbmGfxCntl_Meid) == 3);

  // update_if_changed skips the write when nothing changes.
  const uint64_t before = gpu.regs.writes_to(gpu.at(reg::kScratchReg0)).size();
  gpu.mmio.update_if_changed(reg::kScratchReg0, 0xFF00, 0x1200);
  CHECK(gpu.regs.writes_to(gpu.at(reg::kScratchReg0)).size() == before);
  gpu.mmio.update_if_changed(reg::kScratchReg0, 0xFF00, 0x3400);
  CHECK(gpu.regs.writes_to(gpu.at(reg::kScratchReg0)).back() == 0x34FE);

  // Beyond the window: through the RSMU pair, index (byte address) first, then data.
  const uint32_t far = gpu.word(reg::kRccDev0Epf2Strap2);
  CHECK(far != kNoWord && far >= FakeNavi4xGpu::kBarBytes / 4);
  gpu.regs.clear_log();
  gpu.mmio.write(reg::kRccDev0Epf2Strap2, 0x1234);
  const uint64_t index = gpu.at(reg::kBifBxPf0RsmuIndex), data = gpu.at(reg::kBifBxPf0RsmuData);
  CHECK(gpu.regs.wrote_exactly({{index, uint64_t{far} * 4}, {data, 0x1234}}));
  CHECK(gpu.far_peek(reg::kRccDev0Epf2Strap2) == 0x1234);
  gpu.far_poke(reg::kPcieLcCntl, 0xABCD);
  CHECK(gpu.mmio.read(reg::kPcieLcCntl) == 0xABCD);
  // A byte address that does not fit the 32-bit index is not reached.
  CHECK(gpu.mmio.read_word(0x40000000u) == 0xFFFFFFFFu);
  CHECK(gpu.regs.violations().empty());
}

void test_missing() {
  // Without NBIO segment 1 there is no RSMU pair; without HDP its registers are unreachable.
  SegmentBases bases = drivertest::fake_navi4x_bases();
  bases.count[static_cast<uint32_t>(reg::Block::kNbio)] = 1;
  bases.count[static_cast<uint32_t>(reg::Block::kHdp)] = 0;
  FakeNavi4xGpu gpu(bases);
  CHECK(!gpu.mmio.has(reg::kHdpMemPowerCtrl) && gpu.mmio.word(reg::kHdpMemPowerCtrl) == kNoWord);
  CHECK(gpu.mmio.read(reg::kHdpMemPowerCtrl) == 0xFFFFFFFFu);
  gpu.regs.clear_log();
  gpu.mmio.write(reg::kHdpMemPowerCtrl, 1);
  gpu.mmio.write_word(0x30000, 5);   // beyond the window, no pair
  CHECK(gpu.regs.write_count() == 0);
  CHECK(gpu.mmio.read_word(0x30000) == 0xFFFFFFFFu);
  // A segment past what the table lists.
  CHECK(gpu.mmio.word(reg::Reg{reg::Block::kGc, 7, 0}) == kNoWord);
}

void test_poll() {
  FakeNavi4xGpu gpu;
  // Succeeds when the value arrives; 1 us steps.
  gpu.regs.define(gpu.at(reg::kCpStat)).script({1, 1, 1, 0});
  uint32_t last = 7;
  CHECK(gpu.mmio.poll(reg::kCpStat, 0xFFFFFFFF, 0, kDeviceTimeoutUs, &last) && last == 0);
  CHECK(gpu.time.total_delay_us() == 3);
  // Times out after exactly the device time-out of 100 ms.
  FakeNavi4xGpu slow;
  slow.regs.poke(slow.at(reg::kCpStat), 0x80000000u);
  const uint64_t start = slow.time.now_us();
  CHECK(!slow.mmio.poll(reg::kCpStat, 0xFFFFFFFF, 0, kDeviceTimeoutUs, &last) && last == 0x80000000u);
  CHECK(slow.time.now_us() - start == kDeviceTimeoutUs);
  // A dead device reads all ones: the poll for 0 fails, a poll for set bits "succeeds" on the all-ones value as the hardware would.
  FakeNavi4xGpu dead;
  dead.regs.set_dead(true);
  CHECK(!dead.mmio.poll(reg::kCpStat, 0xFFFFFFFF, 0, 1000));
  CHECK(dead.mmio.read(reg::kGbAddrConfig) == 0xFFFFFFFFu);
  // A time-out of 0 reads once.
  FakeNavi4xGpu once;
  once.regs.poke(once.at(reg::kCpStat), 1);
  CHECK(!once.mmio.poll(reg::kCpStat, 1, 0, 0) && once.regs.read_count(once.at(reg::kCpStat)) == 1);
}

void test_grbm_banks() {
  FakeNavi4xGpu gpu;
  GrbmBanks banks(gpu.mmio);
  CHECK(GrbmBanks::value(3, 1, 0, 0) == ((3u << 2) | 1u));
  CHECK(GrbmBanks::value(1, 3, 7, 15) == (3u | (1u << 2) | (15u << 4) | (7u << 8)));
  const uint64_t cntl = gpu.at(reg::kGrbmGfxCntl), hqd = gpu.at(reg::kCpHqdActive);
  gpu.regs.clear_log();
  {
    GrbmBanks::Selection selection(banks, 1, 2, 3, 4);
    gpu.mmio.write(reg::kCpHqdActive, 1);
    selection.reselect(3, 0, 0, 0);
    gpu.mmio.write(reg::kCpHqdActive, 0);
  }
  CHECK(gpu.regs.wrote_exactly({{cntl, GrbmBanks::value(1, 2, 3, 4)}, {hqd, 1}, {cntl, GrbmBanks::value(3, 0, 0, 0)}, {hqd, 0}, {cntl, 0}}));
  {
    GrbmBanks::CoreSelect core(banks);
    kernel::ScopedMutex guard(banks.lock());
    core.select(3, 1, 0, 0);
    CHECK(gpu.regs.peek(cntl) == GrbmBanks::value(3, 1, 0, 0));
  }

  // Four threads select their own bank and write a register under it. Each selection must be followed by its own write and then 0,
  // never interleaved with another thread's.
  gpu.regs.clear_log();
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 200; ++i) {
        GrbmBanks::Selection selection(banks, 1, t & 3, 0, 0);
        gpu.mmio.write(reg::kCpHqdVmid, t);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  const auto writes = gpu.regs.writes();
  CHECK(writes.size() == 4 * 200 * 3);
  bool ordered = writes.size() % 3 == 0;
  for (size_t i = 0; ordered && i + 2 < writes.size(); i += 3) {
    const uint32_t t = static_cast<uint32_t>(writes[i + 1].value);
    ordered = writes[i].offset == cntl && writes[i].value == GrbmBanks::value(1, t, 0, 0) && writes[i + 1].offset == gpu.at(reg::kCpHqdVmid) &&
              writes[i + 2].offset == cntl && writes[i + 2].value == 0;
  }
  CHECK(ordered);
}

void test_gfx_index() {
  FakeNavi4xGpu gpu;
  GfxIndex index(gpu.mmio);
  CHECK(GfxIndex::value(GfxIndex::kBroadcast, GfxIndex::kBroadcast, GfxIndex::kBroadcast) == kGfxIndexBroadcast);
  CHECK(GfxIndex::value(2, 1, GfxIndex::kBroadcast) == ((2u << 16) | (1u << 8) | (1u << 30)));
  CHECK(GfxIndex::value(0, 0, 5) == 5u);
  const uint64_t at = gpu.at(reg::kGrbmGfxIndex);
  gpu.regs.clear_log();
  {
    GfxIndex::Selection selection(index, 3, 1, GfxIndex::kBroadcast);
    selection.reselect(GfxIndex::kBroadcast, 0, 2);
  }
  CHECK(gpu.regs.wrote_exactly({{at, GfxIndex::value(3, 1, GfxIndex::kBroadcast)}, {at, (1u << 31) | 2u}, {at, kGfxIndexBroadcast}}));

  gpu.regs.clear_log();
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 3; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 100; ++i) {
        GfxIndex::Selection selection(index, t, 0, 0);
        gpu.mmio.write(reg::kCcGcShaderArrayConfig, t);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  const auto writes = gpu.regs.writes();
  bool ordered = writes.size() == 3 * 100 * 3;
  for (size_t i = 0; ordered && i + 2 < writes.size(); i += 3) {
    const uint32_t t = static_cast<uint32_t>(writes[i + 1].value);
    ordered = writes[i].value == GfxIndex::value(t, 0, 0) && writes[i + 2].value == kGfxIndexBroadcast;
  }
  CHECK(ordered);
}

void test_safe_mode() {
  FakeNavi4xGpu gpu;
  const uint64_t at = gpu.at(reg::kRlcSafeMode);
  gpu.regs.define(at).on_write([&](uint64_t value) {
    if (value == 3) gpu.time.at(5, [&] { gpu.regs.poke_bits(at, 0, 1); });   // the RLC acknowledges after 5 us
  });
  RlcSafeMode safe(gpu.mmio);
  CHECK(safe.enter() && safe.depth() == 1);
  CHECK(gpu.time.total_delay_us() == 5);
  CHECK(safe.enter() && safe.depth() == 2);     // nested: no second request
  CHECK(gpu.regs.writes_to(at).size() == 1 && gpu.regs.writes_to(at)[0] == 3);
  safe.leave();
  CHECK(gpu.regs.writes_to(at).size() == 1);
  safe.leave();
  CHECK(gpu.regs.writes_to(at).size() == 2 && gpu.regs.writes_to(at)[1] == 1 && safe.depth() == 0);
  safe.leave();                                 // unbalanced: nothing happens
  CHECK(gpu.regs.writes_to(at).size() == 2 && safe.depth() == 0);

  // The RLC never answers: false after the device time-out, and the count is not taken.
  FakeNavi4xGpu stuck;
  RlcSafeMode never(stuck.mmio);
  CHECK(!never.enter() && never.depth() == 0);
  CHECK(stuck.time.now_us() >= kDeviceTimeoutUs);

  // Threads entering and leaving: the hardware sees exactly one enter and one leave per outermost pair.
  FakeNavi4xGpu shared;
  const uint64_t sat = shared.at(reg::kRlcSafeMode);
  shared.regs.define(sat).on_write([&](uint64_t value) {
    if (value == 3) shared.regs.poke_bits(sat, 0, 1);
  });
  RlcSafeMode counted(shared.mmio);
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 100; ++i) {
        if (counted.enter()) counted.leave();
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  const auto writes = shared.regs.writes_to(sat);
  bool paired = !writes.empty() && writes.size() % 2 == 0;
  for (size_t i = 0; paired && i < writes.size(); ++i) paired = writes[i] == (i % 2 == 0 ? 3u : 1u);
  CHECK(paired && counted.depth() == 0);
}

void test_smuio() {
  FakeNavi4xGpu gpu;
  gpu.regs.define(gpu.at(reg::kGoldenTscCountUpper)).script({0x12, 0x12});
  gpu.regs.define(gpu.at(reg::kGoldenTscCountLower)).script({0xFFFFFFF0});
  CHECK(read_gpu_clock(gpu.mmio) == 0x12FFFFFFF0ull);
  // The upper half moved between the reads: the lower half is read again.
  FakeNavi4xGpu wrap;
  wrap.regs.define(wrap.at(reg::kGoldenTscCountUpper)).script({0x12, 0x13});
  wrap.regs.define(wrap.at(reg::kGoldenTscCountLower)).script({0xFFFFFFFF, 0x00000004});
  CHECK(read_gpu_clock(wrap.mmio) == 0x1300000004ull);
  CHECK(wrap.regs.read_count(wrap.at(reg::kGoldenTscCountLower)) == 2);
  // Reserved upper bits are masked (the field is 24 bits).
  FakeNavi4xGpu high;
  high.regs.poke(high.at(reg::kGoldenTscCountUpper), 0xFF000001);
  CHECK(read_gpu_clock(high.mmio) >> 32 == 1);

  FakeNavi4xGpu rom;
  rom.regs.define(rom.at(reg::kRomData)).script({0xAA55, 2, 3});
  uint32_t words[3] = {};
  read_rom(rom.mmio, 0x40, ArrayView<uint32_t>(words, 3));
  CHECK(words[0] == 0xAA55 && words[1] == 2 && words[2] == 3);
  CHECK(rom.regs.writes_to(rom.at(reg::kRomIndex)).size() == 1 && rom.regs.writes_to(rom.at(reg::kRomIndex))[0] == 0x40);
  CHECK(rom.regs.read_count(rom.at(reg::kRomData)) == 3);
}

}  // namespace

int main() {
  test_bases();
  test_access();
  test_missing();
  test_poll();
  test_grbm_banks();
  test_gfx_index();
  test_safe_mode();
  test_smuio();
  if (g_failed) {
    printf("AmdNavi4xMmioTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xMmioTest: all passed\n");
  return 0;
}
