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

// Test of the Navi 21 UMC 8.7 ECC path (docs/Hardware/AMD/Navi2x.md 9.7) against tests/FakeAmdNavi2xUmc.hpp: the counter init on every
// channel, the correctable / uncorrectable counts, the page address with the LSB rule and the channel-index table, the status clear,
// the counter reset, a dead device, and the SMU-table decoder (its rules, and every single-bit flip of a valid entry).
#include <stdio.h>
#include "FakeAmdNavi2xUmc.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xUmc.hpp"

using namespace hardware::amd_navi2x;
using navi2xtest::FakeUmc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct Rig {
  Rig() : mmio(fake.bar, time), umc(mmio) {}
  FakeUmc fake;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio;
  AmdNavi2xUmc umc;
};

void test_layout() {
  CHECK_EQ(umc87::register_index(0, 0, umc87::kGeccErrCntSel), 0x14328);
  CHECK_EQ(umc87::register_index(7, 1, umc87::kMcumcAddrT0), 0x14000 + 0x3C4 + 7 * 0x40000 + 0x400);
  const uint32_t expected[8][2] = {{2, 11}, {4, 13}, {1, 8}, {7, 14}, {10, 3}, {12, 5}, {9, 0}, {15, 6}};
  uint32_t seen = 0;
  for (uint32_t u = 0; u < 8; ++u) {
    for (uint32_t c = 0; c < 2; ++c) {
      CHECK_EQ(umc87::channel_index(u, c), expected[u][c]);
      seen |= 1u << umc87::channel_index(u, c);
    }
  }
  CHECK_EQ(seen, 0xFFFF);   // a permutation of the 16 channels
  CHECK_EQ(umc87::system_address(0x123454, 14), (0x123400ull << 4) | (14u << 8) | 0x54);
}

void test_init() {
  Rig rig;
  rig.fake.channel(2, 1).sel = 0x2003;   // GeccErrInt 2, CS 3: both replaced
  rig.fake.channel(2, 1).count[0] = 7;
  rig.fake.channel(2, 1).count[1] = 9;
  CHECK(rig.umc.init() == UmcStatus::kOk);
  for (uint32_t u = 0; u < 8; ++u) {
    for (uint32_t c = 0; c < 2; ++c) {
      CHECK_EQ(rig.fake.channel(u, c).sel, 0x1001);   // GeccErrInt 1 (APIC), chip select 1 last
      CHECK_EQ(rig.fake.channel(u, c).count[0], 0);
      CHECK_EQ(rig.fake.channel(u, c).count[1], 0);
    }
  }
  // Channel (0, 0): select CS 0 with the interrupt type, clear, select CS 1, clear.
  const uint32_t sel = FakeUmc::byte_address(0, 0, 0x328), cnt = FakeUmc::byte_address(0, 0, 0x329);
  CHECK(rig.fake.log.size() == 64);
  CHECK(rig.fake.log[0].address == sel && rig.fake.log[0].value == 0x1000);
  CHECK(rig.fake.log[1].address == cnt && rig.fake.log[1].value == 0);
  CHECK(rig.fake.log[2].address == sel && rig.fake.log[2].value == 0x1001);
  CHECK(rig.fake.log[3].address == cnt && rig.fake.log[3].value == 0);
}

void test_query() {
  Rig rig;
  CHECK(rig.umc.init() == UmcStatus::kOk);
  // Instance 3 channel 1 (channel index 14): 5 + 2 correctable, an SRAM correctable error and an uncorrectable one in the status.
  FakeUmc::Channel& ch = rig.fake.channel(3, 1);
  ch.count[0] = 5;
  ch.count[1] = 2;
  ch.status = umc87::kVal | umc87::kUecc | umc87::kCecc | (6ull << 16);
  ch.address = (2ull << 56) | 0x123457;
  // Instance 0 channel 0: a deferred error with Val (uncorrectable, no address: UECC clear).
  rig.fake.channel(0, 0).status = umc87::kVal | umc87::kDeferred;
  // Instance 5 channel 0: a status without Val (not counted, but cleared).
  rig.fake.channel(5, 0).status = umc87::kUecc;
  UmcEccReport report;
  CHECK(rig.umc.query(&report) == UmcStatus::kOk);
  CHECK_EQ(report.correctable, 8);
  CHECK_EQ(report.uncorrectable, 2);
  CHECK_EQ(report.page_count, 1);
  CHECK_EQ(report.pages[0], umc87::system_address(0x123454, 14));
  CHECK_EQ(ch.status, 0);
  CHECK_EQ(rig.fake.channel(0, 0).status, 0);
  CHECK_EQ(rig.fake.channel(5, 0).status, 0);
  // Counters reset, the interrupt type kept.
  CHECK_EQ(ch.count[0], 0);
  CHECK_EQ(ch.count[1], 0);
  CHECK_EQ(ch.sel, 0x1001);
  // A second query finds nothing.
  UmcEccReport again;
  CHECK(rig.umc.query(&again) == UmcStatus::kOk);
  CHECK_EQ(again.correctable + again.uncorrectable + again.page_count, 0);
  // Only the channels with a status were cleared (a zero status is not written).
  uint32_t status_writes = 0;
  for (const FakeUmc::Write& w : rig.fake.log) {
    for (uint32_t u = 0; u < 8; ++u)
      for (uint32_t c = 0; c < 2; ++c) status_writes += w.address == FakeUmc::byte_address(u, c, 0x3C2);
  }
  CHECK_EQ(status_writes, 3);
}

void test_correctable_rules() {
  Rig rig;
  // ErrorCodeExt 6 with CECC but no Val: not an SRAM error. ErrorCodeExt 5 with Val and CECC: not either.
  rig.fake.channel(1, 0).status = umc87::kCecc | (6ull << 16);
  rig.fake.channel(1, 1).status = umc87::kVal | umc87::kCecc | (5ull << 16);
  UmcEccReport report;
  CHECK(rig.umc.query(&report) == UmcStatus::kOk);
  CHECK_EQ(report.correctable, 0);
  CHECK_EQ(report.uncorrectable, 0);
  CHECK(umc87::status_uncorrectable(umc87::kVal | umc87::kTcc));
  CHECK(umc87::status_uncorrectable(umc87::kVal | umc87::kPcc));
  CHECK(umc87::status_uncorrectable(umc87::kVal | umc87::kUc));
  CHECK(!umc87::status_uncorrectable(umc87::kVal | umc87::kCecc));
  CHECK(!umc87::status_uncorrectable(umc87::kUc));
}

void test_dead() {
  Rig rig;
  rig.fake.bar.set_dead(true);
  CHECK(rig.umc.init() == UmcStatus::kDeviceLost);
  UmcEccReport report;
  CHECK(rig.umc.query(&report) == UmcStatus::kDeviceLost);
}

void test_smu_table() {
  UmcSmuChannel table[16] = {};
  table[0].mca_status = umc87::kVal | umc87::kCecc;                 // correctable (no ErrorCodeExt test)
  table[7].mca_status = umc87::kVal | umc87::kUecc;                 // instance 3 channel 1: channel index 14
  table[7].mca_address = (3ull << 56) | 0x123457;                    // LSB is not applied on this path
  table[9].mca_status = umc87::kCecc;                                // no Val: nothing
  UmcEccReport report;
  AmdNavi2xUmc::decode_smu_table(ArrayView<const UmcSmuChannel>(table, 16), &report);
  CHECK_EQ(report.correctable, 1);
  CHECK_EQ(report.uncorrectable, 1);
  CHECK_EQ(report.page_count, 1);
  CHECK_EQ(report.pages[0], umc87::system_address(0x123457, 14));
  // Every single-bit flip of every entry: counts stay bounded by the channel count, no page beyond the array.
  for (uint32_t entry = 0; entry < 16; ++entry) {
    for (uint32_t bit = 0; bit < 128; ++bit) {
      UmcSmuChannel copy[16];
      for (uint32_t i = 0; i < 16; ++i) copy[i] = table[i];
      if (bit < 64) copy[entry].mca_status ^= 1ull << bit;
      else copy[entry].mca_address ^= 1ull << (bit - 64);
      UmcEccReport r;
      AmdNavi2xUmc::decode_smu_table(ArrayView<const UmcSmuChannel>(copy, 16), &r);
      CHECK(r.correctable <= 16 && r.uncorrectable <= 16 && r.page_count <= 16);
    }
  }
  // Truncated tables: only the entries given are read.
  for (uint64_t n = 0; n <= 16; ++n) {
    UmcEccReport r;
    AmdNavi2xUmc::decode_smu_table(ArrayView<const UmcSmuChannel>(table, n), &r);
    CHECK_EQ(r.uncorrectable, n > 7 ? 1 : 0);
  }
  // A longer table than the chip has channels: the extra entries are ignored.
  UmcSmuChannel longer[20] = {};
  for (UmcSmuChannel& e : longer) e.mca_status = umc87::kVal | umc87::kUecc;
  UmcEccReport r;
  AmdNavi2xUmc::decode_smu_table(ArrayView<const UmcSmuChannel>(longer, 20), &r);
  CHECK_EQ(r.uncorrectable, 16);
  CHECK_EQ(r.page_count, 16);
}

}  // namespace

int main() {
  test_layout();
  test_init();
  test_query();
  test_correctable_rules();
  test_dead();
  test_smu_table();
  if (g_failed) {
    printf("AmdNavi2xUmcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xUmcTest: all passed\n");
  return 0;
}
