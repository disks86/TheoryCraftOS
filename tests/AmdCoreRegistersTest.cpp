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

// Host test of the amdgpu core's register access (AmdgpuCore.md 6.1 to 6.5) and of locating the IP discovery binary (7.2) against a
// register model: the direct path and its PCIE fallback, the PCIE pair's write order and read-back, the extended form, the SMN die offset,
// the legacy pairs, MM_INDEX VRAM access, the wait that restarts on a changing value, the failure paths (dead device, missing index-high
// register, misaligned VRAM offsets), and several threads using the indirect pairs at once.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdCoreDevice.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"

using namespace hardware::amd_core;
using amdcoretest::FakeAmdCoreDevice;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarWords = 0x20000;   // a 512 KiB register BAR

void test_direct_and_fallback() {
  FakeAmdCoreDevice dev(kBarWords);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(dev.bar, time);
  mmio.write(0x1234, 0xCAFEF00D);
  CHECK(dev.bar.peek(0x1234 * 4) == 0xCAFEF00D);
  CHECK(mmio.read(0x1234) == 0xCAFEF00D);
  CHECK(mmio.update(0x1234, 0x0000FF00, 0x00001200) == 0xCAFEF00D);
  CHECK(dev.bar.peek(0x1234 * 4) == 0xCAFE120D);
  // Beyond the BAR: the PCIE pair at byte address 4 * reg.
  dev.bar.clear_log();
  mmio.write(0x30000, 0x55AA);
  CHECK(dev.smn[0xC0000] == 0x55AA);
  CHECK(dev.bar.wrote_in_order({{fixed_reg::kPcieIndex * 4, 0xC0000}, {fixed_reg::kPcieData * 4, 0x55AA}}));
  CHECK(dev.bar.read_count(fixed_reg::kPcieIndex * 4) == 1);   // index read back once
  CHECK(mmio.read(0x30000) == 0x55AA);
}

void test_pcie_indirect() {
  FakeAmdCoreDevice dev(kBarWords);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(dev.bar, time);
  uint32_t v = 0;
  CHECK(mmio.pcie_write(0x3B10, 7));
  CHECK(mmio.pcie_read(0x3B10, &v) && v == 7);
  // 64-bit: low half at the address, high half at address + 4.
  CHECK(mmio.pcie_write64(0x100, 0x1122334455667788ull));
  CHECK(dev.smn[0x100] == 0x55667788 && dev.smn[0x104] == 0x11223344);
  uint64_t v64 = 0;
  CHECK(mmio.pcie_read64(0x100, &v64) && v64 == 0x1122334455667788ull);
  // Extended: index-high gets bits 39:32, and is set back to 0 afterwards.
  dev.bar.clear_log();
  CHECK(mmio.pcie_write(0x5'0000'1000ull, 0xABCD));
  CHECK(dev.smn[0x5'0000'1000ull] == 0xABCD);
  CHECK(dev.bar.writes_to(fixed_reg::kPcieIndexHi * 4) == std::vector<uint64_t>({5, 0}));
  CHECK(dev.bar.peek(fixed_reg::kPcieIndexHi * 4) == 0);
  CHECK(mmio.pcie_read(0x5'0000'1000ull, &v) && v == 0xABCD);
  // Above 40 bits: refused.
  CHECK(!mmio.pcie_write(uint64_t{1} << 40, 1));
  CHECK(!mmio.pcie_read(uint64_t{1} << 40, &v) && v == 0xFFFFFFFFu);
  // No index-high register: an extended address is refused, a 32-bit one still works.
  mmio.set_pcie_pair(fixed_reg::kPcieIndex, fixed_reg::kPcieData, 0);
  CHECK(!mmio.pcie_write(0x1'0000'0000ull, 1));
  CHECK(mmio.pcie_write(0x200, 9) && dev.smn[0x200] == 9);
  // A pair outside the BAR is refused rather than recursing.
  mmio.set_pcie_pair(0x40000, 0x40001, 0);
  CHECK(!mmio.pcie_write(0x200, 1));
  CHECK(mmio.read(0x40000) == 0xFFFFFFFFu);
  // The port pair: unset → refused; set → index 4 * reg.
  CHECK(!mmio.pcie_port_read(0x10, &v));
  mmio.set_pcie_port_pair(0x30, 0x31);
  CHECK(mmio.pcie_port_write(0x10, 3));
  CHECK(dev.bar.writes_to(0x30 * 4).back() == 0x40 && dev.bar.peek(0x31 * 4) == 3);
}

void test_smn_die_offset() {
  CHECK(smn_die_offset(0x74A1, 0, SmnIp::kMp0) == 0);
  CHECK(smn_die_offset(0x74A1, 1, SmnIp::kMp0) == ((uint64_t{1} << 32) | (uint64_t{1} << 34)));
  CHECK(smn_die_offset(0x75B0, 3, SmnIp::kUmc) == ((uint64_t{3} << 32) | (uint64_t{1} << 34)));
  CHECK(smn_die_offset(0x74B5, 2, SmnIp::kDf) == ((uint64_t{2} << 32) | (uint64_t{1} << 34)));
  CHECK(smn_die_offset(0x74A1, 1, SmnIp::kOther) == 0);
  CHECK(smn_die_offset(0x744C, 1, SmnIp::kMp0) == 0);
  CHECK(smn_die_offset(0x74A1, 5, SmnIp::kNbio) == ((uint64_t{1} << 32) | (uint64_t{1} << 34)));   // die & 3
}

void test_legacy_pairs() {
  FakeAmdCoreDevice dev(kBarWords);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(dev.bar, time);
  dev.bar.clear_log();
  mmio.indexed_write(legacy_pair::kUvdContext, 0x3FF, 0x77);
  CHECK(dev.bar.wrote_in_order({{legacy_pair::kUvdContext.index_word * 4, 0x1FF}, {legacy_pair::kUvdContext.data_word * 4, 0x77}}));
  CHECK(dev.bar.read_count(legacy_pair::kUvdContext.index_word * 4) == 0);   // no read-back on this pair
  dev.bar.poke(legacy_pair::kSmc.data_word * 4, 0x99);
  CHECK(mmio.indexed_read(legacy_pair::kSmc, 0xC0200000) == 0x99);
  CHECK(dev.bar.peek(legacy_pair::kSmc.index_word * 4) == 0xC0200000);
  IndexDataPair outside{0x40000, 0x40001, 0xFFFFFFFFu, false};
  CHECK(mmio.indexed_read(outside, 1) == 0xFFFFFFFFu);
}

void test_vram() {
  FakeAmdCoreDevice dev(kBarWords);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(dev.bar, time);
  // Offset above 2 GiB: MM_INDEX gets bits 30:0 with bit 31 set, MM_INDEX_HI bits 62:31.
  const uint64_t offset = 0x3'8000'0010ull;
  dev.bar.clear_log();
  CHECK(mmio.vram_write32(offset, 0x12345678));
  CHECK(dev.bar.wrote_in_order({{fixed_reg::kMmIndex * 4, 0x80000010u}, {fixed_reg::kMmIndexHi * 4, offset >> 31}, {fixed_reg::kMmData * 4, 0x12345678}}));
  CHECK(dev.vram[offset] == 0x12345678);
  uint32_t v = 0;
  CHECK(mmio.vram_read32(offset, &v) && v == 0x12345678);
  CHECK(!mmio.vram_read32(offset + 2, &v));
  CHECK(!mmio.vram_write32(uint64_t{1} << 63, 0));
  // vram_read: aperture first, MM_INDEX for the rest.
  std::vector<uint8_t> pattern(512);
  for (size_t i = 0; i < pattern.size(); ++i) pattern[i] = static_cast<uint8_t>(i * 7 + 1);
  dev.put_vram(0, pattern);
  std::vector<uint8_t> out(512, 0);
  dev.bar.clear_log();
  CHECK(mmio.vram_read(0, ByteView(out.data(), out.size()), &dev.aperture));
  CHECK(out == pattern);
  CHECK(dev.bar.read_count(fixed_reg::kMmData * 4) == (512 - FakeAmdCoreDevice::kApertureBytes) / 4);
  std::fill(out.begin(), out.end(), 0);
  CHECK(mmio.vram_read(0, ByteView(out.data(), out.size()), nullptr) && out == pattern);
  CHECK(!mmio.vram_read(2, ByteView(out.data(), 4), nullptr));
  CHECK(!mmio.vram_read(0, ByteView(out.data(), 3), nullptr));
}

void test_wait() {
  FakeAmdCoreDevice dev(kBarWords);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(dev.bar, time);
  // Ready after 5 µs.
  time.at(5, [&] { dev.bar.poke(0x500 * 4, 0x80000000u); });
  uint32_t last = 0;
  CHECK(mmio.wait(0x500, 0x80000000u, 0x80000000u, 100, &last) && last == 0x80000000u);
  CHECK(time.total_delay_us() <= 6);
  // A stuck value times out after `iterations` reads.
  drivertest::FakeDriverTime time2;
  AmdCoreMmio mmio2(dev.bar, time2);
  CHECK(!mmio2.wait(0x501, 1, 1, 50, &last) && last == 0);
  CHECK(time2.total_delay_us() == 49 || time2.total_delay_us() == 50);
  // A changing value restarts the count: 40 changes every 40 µs, then ready, within an iteration budget of 50 per value.
  drivertest::FakeDriverTime time3;
  AmdCoreMmio mmio3(dev.bar, time3);
  for (uint32_t i = 1; i <= 4; ++i) time3.at(40 * i, [&dev, i] { dev.bar.poke(0x502 * 4, i); });
  time3.at(200, [&dev] { dev.bar.poke(0x502 * 4, 0x100); });
  CHECK(mmio3.wait(0x502, 0x100, 0x100, 50, &last) && last == 0x100);
  // A dead device: all ones, no match for an expected 0, time-out.
  dev.bar.set_dead(true);
  drivertest::FakeDriverTime time4;
  AmdCoreMmio mmio4(dev.bar, time4);
  CHECK(!mmio4.wait(0x503, 1, 0, 10, &last) && last == 0xFFFFFFFFu);
  CHECK(mmio4.read(0x30000) == 0xFFFFFFFFu);   // the PCIE path on a dead device
}

void test_locate() {
  // Bare metal: PSP not ready, then ready after 3 ms.
  {
    FakeAmdCoreDevice dev(kBarWords);
    drivertest::FakeDriverTime time;
    AmdCoreMmio mmio(dev.bar, time);
    DiscoveryLocation loc;
    LocateOptions options;
    CHECK(locate_discovery(mmio, options, &loc) == LocateError::kPspNotReady);
    CHECK(time.total_delay_us() == 2000 * 1000);
  }
  {
    FakeAmdCoreDevice dev(kBarWords);
    drivertest::FakeDriverTime time;
    AmdCoreMmio mmio(dev.bar, time);
    time.at(3000, [&dev] { dev.bar.poke(fixed_reg::kMp0SmnC2pmsg33 * 4, kPspBootDone); });
    dev.bar.poke(fixed_reg::kRccConfigMemsize * 4, 8192);   // 8 GiB
    const uint64_t tail = (uint64_t{8192} << 20) - kDiscoveryTailBytes;
    dev.put_vram(tail, {0x07, 0x14, 0x21, 0x28});
    DiscoveryLocation loc;
    LocateOptions options;
    CHECK(locate_discovery(mmio, options, &loc) == LocateError::kNone);
    CHECK(loc.source == DiscoveryLocation::Source::kVram && loc.offset == tail && loc.bytes == kDiscoveryDefaultBytes && loc.vram_mib == 8192);
    // No signature: the scratch registers.
    dev.vram.clear();
    dev.bar.poke(fixed_reg::kDriverScratch0 * 4, 0x00100000);
    dev.bar.poke(fixed_reg::kDriverScratch1 * 4, 0x1);
    dev.bar.poke(fixed_reg::kDriverScratch2 * 4, 0x3000);
    CHECK(locate_discovery(mmio, options, &loc) == LocateError::kNone);
    CHECK(loc.offset == 0x1'0010'0000ull && loc.bytes == 0x3000);
    dev.bar.poke(fixed_reg::kDriverScratch2 * 4, 0x20000);   // larger than any binary
    CHECK(locate_discovery(mmio, options, &loc) == LocateError::kNotFound);
    dev.bar.poke(fixed_reg::kDriverScratch2 * 4, 0);
    CHECK(locate_discovery(mmio, options, &loc) == LocateError::kNotFound);
    // Memory size not ready.
    dev.bar.poke(fixed_reg::kRccConfigMemsize * 4, 0xFFFFFFFFu);
    CHECK(locate_discovery(mmio, options, &loc) == LocateError::kNotReady);
    // An APU without carve-out: the end of the TMR.
    dev.bar.poke(fixed_reg::kRccConfigMemsize * 4, 0);
    options.tmr_offset = 0x8000'0000ull;
    options.tmr_bytes = 0x100'0000ull;
    CHECK(locate_discovery(mmio, options, &loc) == LocateError::kNone);
    CHECK(loc.source == DiscoveryLocation::Source::kSystemMemory && loc.offset == 0x8000'0000ull + 0x100'0000ull - 0x10000);
  }
  // VF: no PSP poll; memsize 0 → RCC_HW_DEBUG; critical region entry.
  {
    FakeAmdCoreDevice dev(kBarWords);
    drivertest::FakeDriverTime time;
    AmdCoreMmio mmio(dev.bar, time);
    dev.bar.poke(fixed_reg::kRccHwDebug * 4, 4096);
    LocateOptions options;
    options.bare_metal = false;
    options.virtual_function = true;
    DiscoveryLocation loc;
    CHECK(locate_discovery(mmio, options, &loc) == LocateError::kNone);
    CHECK(loc.vram_mib == 4096 && loc.offset == (uint64_t{4096} << 20) - 0x10000 && time.total_delay_us() == 0);
    options.vf_critical_region = true;
    options.vf_region_offset = 0x1000;
    options.vf_region_bytes = 0x4000;
    CHECK(locate_discovery(mmio, options, &loc) == LocateError::kNone && loc.offset == 0x1000 && loc.bytes == 0x4000);
    options.vf_region_bytes = 0x4001;
    CHECK(locate_discovery(mmio, options, &loc) == LocateError::kBadCriticalRegion);
    options.vf_region_bytes = 0;
    CHECK(locate_discovery(mmio, options, &loc) == LocateError::kBadCriticalRegion);
    dev.bar.poke(fixed_reg::kIpDiscoveryVersion * 4, 4);
    CHECK(discovery_failure_has_ras_status(mmio));
  }
}

// Several threads use the PCIE pair, the MM_INDEX pair and a legacy pair at once: each index/data sequence must stay whole.
void test_threads() {
  FakeAmdCoreDevice dev(kBarWords);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(dev.bar, time);
  constexpr int kThreads = 6, kRounds = 300;
  std::vector<std::thread> threads;
  std::vector<int> bad(kThreads, 0);
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kRounds; ++i) {
        const uint64_t a = 0x10000 + 0x1000 * t + 4 * i;
        const uint32_t value = static_cast<uint32_t>(t << 16 | i);
        uint32_t back = 0;
        if (!mmio.pcie_write(a, value) || !mmio.pcie_read(a, &back) || back != value) ++bad[t];
        const uint64_t ext = (static_cast<uint64_t>(1 + t % 3) << 32) | a;
        if (!mmio.pcie_write(ext, ~value) || !mmio.pcie_read(ext, &back) || back != ~value) ++bad[t];
        if (!mmio.vram_write32(a * 8, value + 1) || !mmio.vram_read32(a * 8, &back) || back != value + 1) ++bad[t];
      }
    });
  }
  for (auto& th : threads) th.join();
  int total = 0;
  for (int b : bad) total += b;
  CHECK(total == 0);
}

}  // namespace

int main() {
  test_direct_and_fallback();
  test_pcie_indirect();
  test_smn_die_offset();
  test_legacy_pairs();
  test_vram();
  test_wait();
  test_locate();
  test_threads();
  if (g_failed) {
    printf("AmdCoreRegistersTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreRegistersTest: all passed\n");
  return 0;
}
