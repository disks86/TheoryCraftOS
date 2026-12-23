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

// Host test of docs/Hardware/Intel/XeHPG.md 4.1, 4.3 and 4.4 (IntelXeHpgPci.cpp) against tests/FakeIntelXeHpgPci.hpp: D0 entry with the
// 10 ms recovery, BAR sizing with decoding off (and the BARs put back), memory decoding and bus mastering on, the GGTT and register
// windows, the DMA limit, and every refusal (dead function, stuck in D3, 32-bit or non-prefetchable BAR 2, small BAR 0, unassigned BAR).
#include <stdio.h>
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "FakeIntelXeHpgPci.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPci.hpp"

using namespace hardware::intel_xehpg;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr hardware::PciAddress kAddress{3, 0, 0};

XeHpgIdentity dg2() {
  XeHpgIdentity id;
  if (identify(0x56A0, 8, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

XeHpgIdentity mtl() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_mtl();
  XeHpgIdentity id;
  if (identify(0x7D55, 0, &bar0.regs, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

void test_dg2() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgPci pci(0x56A0, 0x6000000000ull, 16ull << 20, 0x4000000000ull, 256ull << 20);
  XeHpgBars bars;
  CHECK(enable_pci(dg2(), pci, kAddress, time, &bars) == XeHpgStatus::Ok);
  CHECK(bars.was_d3 && pci.power_state() == 0);
  CHECK(time.total_delay_us() >= 10'000);
  CHECK(bars.bar0 == 0x6000000000ull && bars.bar0_bytes == (16ull << 20));
  CHECK(bars.bar2 == 0x4000000000ull && bars.bar2_bytes == (256ull << 20));   // a small BAR: 256 MiB
  CHECK(bars.ggtt() == 0x6000800000ull && bars.ggtt_bytes() == (8ull << 20) && bars.registers() == bars.bar0);
  CHECK(bars.dma_address_bits == 46 && bars.dma_limit() == (1ull << 46));
  CHECK(pci.command() == (kPciCommandMemory | kPciCommandBusMaster));
  CHECK(pci.violations == 0);
  CHECK(pci.memory_bar(kAddress, 0) == 0x6000000000ull && pci.memory_bar(kAddress, 2) == 0x4000000000ull);   // put back after sizing
  // Already in D0: no delay the second time.
  const uint64_t before = time.total_delay_us();
  CHECK(enable_pci(dg2(), pci, kAddress, time, &bars) == XeHpgStatus::Ok && !bars.was_d3);
  CHECK(time.total_delay_us() == before);
  disable_bus_master(pci, kAddress);
  CHECK(pci.command() == kPciCommandMemory);
}

void test_mtl() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgPci pci(0x7D55, 0x4000000000ull, 16ull << 20, 0x5000000000ull, 256ull << 20);
  XeHpgBars bars;
  CHECK(enable_pci(mtl(), pci, kAddress, time, &bars) == XeHpgStatus::Ok);
  CHECK(bars.bar2_bytes == (256ull << 20));
  // A stolen window no larger than its unused first 8 MiB is refused.
  xehpgtest::FakeXeHpgPci tiny(0x7D55, 0x4000000000ull, 16ull << 20, 0x5000000000ull, 8ull << 20);
  CHECK(enable_pci(mtl(), tiny, kAddress, time, &bars) == XeHpgStatus::Invalid);
}

void test_refusals() {
  drivertest::FakeDriverTime time;
  XeHpgBars bars;
  {
    xehpgtest::FakeXeHpgPci pci(0x56A0, 0x6000000000ull, 16ull << 20, 0x4000000000ull, 1ull << 30);
    pci.dead = true;
    CHECK(enable_pci(dg2(), pci, kAddress, time, &bars) == XeHpgStatus::Dead);
  }
  {
    xehpgtest::FakeXeHpgPci pci(0x56A0, 0x6000000000ull, 16ull << 20, 0x4000000000ull, 1ull << 30);
    pci.stuck_in_d3 = true;
    CHECK(enable_pci(dg2(), pci, kAddress, time, &bars) == XeHpgStatus::Timeout);
    CHECK(pci.command() == 0);
  }
  {
    xehpgtest::FakeXeHpgPci pci(0x56A0, 0x6000000000ull, 8ull << 20, 0x4000000000ull, 1ull << 30);
    pci.write32(kAddress, 0x04, kPciCommandMemory);
    CHECK(enable_pci(dg2(), pci, kAddress, time, &bars) == XeHpgStatus::Invalid);   // BAR 0 smaller than 16 MiB
    CHECK(pci.command() == kPciCommandMemory);                                       // the command register put back
  }
  {
    xehpgtest::FakeXeHpgPci pci(0x56A0, 0x6000000000ull, 16ull << 20, 0x4000000000ull, 1ull << 30);
    pci.bar2_32bit = true;
    CHECK(enable_pci(dg2(), pci, kAddress, time, &bars) == XeHpgStatus::Invalid);
  }
  {
    xehpgtest::FakeXeHpgPci pci(0x56A0, 0x6000000000ull, 16ull << 20, 0x4000000000ull, 1ull << 30);
    pci.bar2_not_prefetchable = true;
    CHECK(enable_pci(dg2(), pci, kAddress, time, &bars) == XeHpgStatus::Invalid);
  }
  {
    xehpgtest::FakeXeHpgPci pci(0x56A0, 0, 16ull << 20, 0x4000000000ull, 1ull << 30);
    CHECK(enable_pci(dg2(), pci, kAddress, time, &bars) == XeHpgStatus::Invalid);    // BAR 0 unassigned
    CHECK(pci.command() == 0);
  }
  {
    xehpgtest::FakeXeHpgPci pci(0x56A0, 0x6000000000ull, 16ull << 20, 0x4000000000ull, 1ull << 30);
    CHECK(enable_pci(XeHpgIdentity{}, pci, kAddress, time, &bars) == XeHpgStatus::BadArgument);
    CHECK(pci.writes.empty());
  }
}

}  // namespace

int main() {
  test_dg2();
  test_mtl();
  test_refusals();
  if (g_failed != 0) {
    printf("IntelXeHpgPciTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgPciTest: all passed\n");
  return 0;
}
