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

// Host test of the Navi 21 ECC query through the SMU (docs/Hardware/AMD/Navi2x.md 9.7; FirmwarePspSmu.md 6.8): the ECC information table
// (EccInfoTable_t of Sienna Cichlid, 16 entries of 24 bytes) moved with TransferTableSmu2Dram ECCINFO into the driver table and decoded
// with the SMU rules; the register fallback when the firmware answers NotSupported, when no SMU runs, when the SMU was not started; a
// failed transfer reported without touching the registers; a back end without the table (Van Gogh); and every single-bit flip of the
// table's status words decoded without a fault.
#include <stdio.h>
#include <string.h>
#include "FakeAmdNavi2xSmu.hpp"
#include "FakeAmdNavi2xUmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xEcc.hpp"

using namespace hardware::amd_navi2x;
using navi2xtest::FakeUmc;
using navi2xtest::v;
namespace fw = hardware::amd_fw;
namespace sw = hardware::amd_fw::swsmu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kEntryBytes = 24, kEntries = 16, kTableBytes = kEntryBytes * kEntries;   // EccInfo_t, EccInfoTable_t

void put64(uint8_t* p, uint64_t value) {
  for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(value >> (8 * i));
}

// A started Sienna Cichlid SMU whose firmware writes `table` into the driver table when asked for ECCINFO.
struct SmuSide {
  SmuSide() : rig(v(10, 3, 0), v(11, 0, 7), false), primed(rig) {
    memset(table, 0, sizeof(table));
    rig.output(sw::Message::TransferTableSmu2Dram, [this](uint32_t argument) {
      ++transfers;
      last_argument = argument;
      const fw::GpuBuffer& t = rig.smu->driver_table();
      ByteView memory = rig.gpu.buffer_at(t.gpu_address, kTableBytes);
      if (!memory.empty()) memcpy(memory.data(), table, kTableBytes);
      return 0u;
    });
    fw::SwsmuStartReport report;
    started = rig.smu->read_versions() == fw::SmuStatus::Ok && rig.smu->setup_driver_table(primed.pp_bytes) == fw::SmuStatus::Ok &&
              rig.smu->start(primed.inputs, &report) == fw::SmuStatus::Ok;
  }
  void set_entry(uint32_t index, uint64_t status, uint64_t address) {
    put64(table + index * kEntryBytes, status);
    put64(table + index * kEntryBytes + 8, address);
  }
  navi2xtest::Rig rig;
  navi2xtest::SmuPrimed primed;
  uint8_t table[kTableBytes];
  uint32_t transfers = 0, last_argument = 0;
  bool started = false;
};

struct UmcSide {
  UmcSide() : mmio(fake.bar, time), umc(mmio) {}
  FakeUmc fake;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio;
  AmdNavi2xUmc umc;
};

void test_table_layout() {
  fw::SmuTableInfo info;
  CHECK(fw::swsmu_table(sw::Backend::SiennaCichlid, sw::Table::Eccinfo, &info));
  CHECK_EQ(info.bytes, kTableBytes);
  fw::SmuField f;
  CHECK(fw::swsmu_table_field(sw::Backend::SiennaCichlid, sw::Table::Eccinfo, "EccInfo[15].mca_umc_addr", &f));
  CHECK_EQ(f.offset, 15 * kEntryBytes + 8);
}

void test_smu_path() {
  SmuSide smu;
  CHECK(smu.started);
  UmcSide umc;
  // Entry 7 = instance 3 channel 1 (channel index 14): correctable and uncorrectable, with an address whose LSB field is not applied.
  smu.set_entry(7, umc87::kVal | umc87::kUecc | umc87::kCecc, (2ull << 56) | 0x123457);
  // Entry 0: deferred (uncorrectable, no page). Entry 10: CECC without Val (not counted).
  smu.set_entry(0, umc87::kVal | umc87::kDeferred, 0);
  smu.set_entry(10, umc87::kCecc, 0x55);
  UmcSmuChannel channels[umc87::kChannels];
  uint32_t count = 0;
  CHECK(smu.rig.smu->read_ecc_info(ArrayView<UmcSmuChannel>(channels, umc87::kChannels), &count) == fw::SmuStatus::Ok);
  CHECK_EQ(count, umc87::kChannels);
  CHECK_EQ(channels[7].mca_status, umc87::kVal | umc87::kUecc | umc87::kCecc);
  CHECK_EQ(channels[7].mca_address, (2ull << 56) | 0x123457);
  CHECK_EQ(smu.transfers, 1);
  // The transfer argument names the ECCINFO table of the back end's map.
  const uint16_t number = sw::kBackends[static_cast<uint32_t>(sw::Backend::SiennaCichlid)].tables[static_cast<uint32_t>(sw::Table::Eccinfo)].number;
  CHECK_EQ(smu.last_argument & 0xFFFF, number);
  // A short output view stores only what fits.
  UmcSmuChannel few[3];
  CHECK(smu.rig.smu->read_ecc_info(ArrayView<UmcSmuChannel>(few, 3), &count) == fw::SmuStatus::Ok);
  CHECK_EQ(count, 3);
  CHECK_EQ(few[0].mca_status, umc87::kVal | umc87::kDeferred);

  UmcEccReport report;
  const EccQueryResult r = query_ecc(umc.umc, smu.rig.smu.get(), &report);
  CHECK(r.status == EccQueryStatus::kOk);
  CHECK(r.source == EccSource::kSmuTable);
  CHECK_EQ(report.correctable, 1);
  CHECK_EQ(report.uncorrectable, 2);
  CHECK_EQ(report.page_count, 1);
  CHECK_EQ(report.pages[0], umc87::system_address(0x123457, 14));
  CHECK(umc.fake.log.empty());   // the SMU owns the registers: nothing written
}

void test_fallbacks() {
  {
    // The firmware does not offer the table: the registers are read.
    SmuSide smu;
    CHECK(smu.started);
    smu.rig.respond(sw::Message::TransferTableSmu2Dram, 0xFE);
    UmcSide umc;
    umc.fake.channel(3, 1).status = umc87::kVal | umc87::kUecc;
    UmcEccReport report;
    const EccQueryResult r = query_ecc(umc.umc, smu.rig.smu.get(), &report);
    CHECK(r.status == EccQueryStatus::kOk);
    CHECK(r.source == EccSource::kRegisters);
    CHECK(r.smu_status == fw::SmuStatus::NotSupported);
    CHECK_EQ(report.uncorrectable, 1);
    CHECK_EQ(umc.fake.channel(3, 1).status, 0);   // the register path clears the status
  }
  {
    // A failed transfer is reported; the registers are not touched.
    SmuSide smu;
    smu.rig.respond(sw::Message::TransferTableSmu2Dram, 0xFF);
    UmcSide umc;
    UmcEccReport report;
    const EccQueryResult r = query_ecc(umc.umc, smu.rig.smu.get(), &report);
    CHECK(r.status == EccQueryStatus::kSmuFailed);
    CHECK(r.smu_status == fw::SmuStatus::Failed);
    CHECK(r.source == EccSource::kNone);
    CHECK(umc.fake.log.empty());
  }
  {
    // No SMU, and an SMU that was never started: the registers.
    UmcSide umc;
    UmcEccReport report;
    EccQueryResult r = query_ecc(umc.umc, nullptr, &report);
    CHECK(r.status == EccQueryStatus::kOk && r.source == EccSource::kRegisters);
    navi2xtest::Rig idle(v(10, 3, 0), v(11, 0, 7), false);
    UmcSmuChannel channels[umc87::kChannels];
    uint32_t count = 7;
    CHECK(idle.smu->read_ecc_info(ArrayView<UmcSmuChannel>(channels, umc87::kChannels), &count) == fw::SmuStatus::InvalidArgument);
    CHECK_EQ(count, 0);
    r = query_ecc(umc.umc, idle.smu.get(), &report);
    CHECK(r.source == EccSource::kRegisters);
    CHECK_EQ(idle.count(sw::Message::TransferTableSmu2Dram), 0);
  }
  {
    // A dead UMC on the register path.
    UmcSide umc;
    umc.fake.bar.set_dead(true);
    UmcEccReport report;
    const EccQueryResult r = query_ecc(umc.umc, nullptr, &report);
    CHECK(r.status == EccQueryStatus::kRegistersFailed);
    CHECK(r.umc_status == UmcStatus::kDeviceLost);
  }
  {
    // Van Gogh's back end lists no ECC table: NotSupported without a message.
    navi2xtest::Rig apu(v(10, 3, 1), v(11, 5, 0), true);
    CHECK(apu.status == SmuSetupStatus::kOk);
    UmcSmuChannel channels[umc87::kChannels];
    uint32_t count = 0;
    CHECK(apu.smu->read_ecc_info(ArrayView<UmcSmuChannel>(channels, umc87::kChannels), &count) == fw::SmuStatus::NotSupported);
    CHECK_EQ(apu.count(sw::Message::TransferTableSmu2Dram), 0);
  }
}

// Every single-bit flip of every entry's status word decodes without a fault, and the counts never exceed the entry count.
void test_bit_flips() {
  SmuSide smu;
  CHECK(smu.started);
  UmcSide umc;
  for (uint32_t entry = 0; entry < kEntries; ++entry) {
    for (uint32_t bit = 0; bit < 64; ++bit) {
      memset(smu.table, 0, sizeof(smu.table));
      smu.set_entry(entry, (umc87::kVal | umc87::kUecc) ^ (1ull << bit), 0xABCDEF);
      UmcEccReport report;
      const EccQueryResult r = query_ecc(umc.umc, smu.rig.smu.get(), &report);
      CHECK(r.status == EccQueryStatus::kOk && r.source == EccSource::kSmuTable);
      CHECK(report.correctable <= 1 && report.uncorrectable <= 1 && report.page_count <= 1);
    }
  }
}

}  // namespace

int main() {
  test_table_layout();
  test_smu_path();
  test_fallbacks();
  test_bit_flips();
  if (g_failed) {
    printf("AmdNavi2xEccTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xEccTest: all passed\n");
  return 0;
}
