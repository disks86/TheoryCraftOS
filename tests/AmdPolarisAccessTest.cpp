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

// Host test of the GFX8 register access (docs/Hardware/AMD/VolcanicIslandsPolaris.md section 6, and the golden lists of 7.1, 7.2,
// 7.4.1, 7.8, 13.2) against tests/FakeAmdPolarisGpu.hpp, with threads for the locks of the indirect pairs and the selections.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdPolarisGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"

using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisGpu;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

void test_indirect_spaces() {
  FakeAmdPolarisGpu gpu;
  drivertest::FakeDriverTime time;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris10));
  // SMC through SMC_IND_INDEX_11 / _DATA_11.
  access.smc_write(0xC0500000, 0x1234);
  CHECK_EQ(gpu.smc(0xC0500000), 0x1234);
  CHECK_EQ(access.smc_read(0xC0500000), 0x1234);
  CHECK_EQ(gpu.peek(reg::kSmcIndIndex11), 0xC0500000);
  CHECK_EQ(access.smc_update(0xC0500000, 0xF0, 0x50), 0x1234);
  CHECK_EQ(gpu.smc(0xC0500000), 0x1254);
  // PCIE: index and data read back.
  gpu.clear_log();
  access.indirect_write(IndirectSpace::Pcie, 0x10, 0xAB);
  CHECK_EQ(gpu.space(reg::kPcieIndex, 0x10), 0xAB);
  CHECK_EQ(gpu.read_count(reg::kPcieIndex), 1);
  CHECK_EQ(gpu.read_count(reg::kPcieData), 1);
  CHECK_EQ(access.indirect_read(IndirectSpace::Pcie, 0x10), 0xAB);
  CHECK_EQ(gpu.read_count(reg::kPcieIndex), 2);
  // UVD context: 9-bit index.
  access.indirect_write(IndirectSpace::UvdContext, 0x3FF, 7);
  CHECK_EQ(gpu.writes_to(reg::kUvdCtxIndex).back(), 0x1FF);
  CHECK_EQ(gpu.space(reg::kUvdCtxIndex, 0x1FF), 7);
  access.indirect_write(IndirectSpace::Didt, 0x20, 1);
  access.indirect_write(IndirectSpace::GcCac, 0x21, 2);
  access.indirect_write(IndirectSpace::McIoDebug, reg::kMcIoDebugUp159, 0x05B4DC40);
  CHECK_EQ(gpu.space(reg::kDidtIndIndex, 0x20), 1);
  CHECK_EQ(gpu.space(reg::kGcCacIndIndex, 0x21), 2);
  CHECK_EQ(access.indirect_read(IndirectSpace::McIoDebug, reg::kMcIoDebugUp159), 0x05B4DC40);
  CHECK(indirect_space_name(IndirectSpace::Pcie)[0] == 'P');
  // Auto-increment SMC writes: bit 11 set for the burst, cleared after.
  const uint32_t words[] = {1, 2, 3};
  CHECK(access.smc_write_auto_increment(0x20000, words));
  CHECK_EQ(gpu.smc(0x20000), 1);
  CHECK_EQ(gpu.smc(0x20004), 2);
  CHECK_EQ(gpu.smc(0x20008), 3);
  CHECK_EQ(gpu.peek(reg::kSmcIndAccessCntl) & (1u << 11), 0);
  CHECK(gpu.writes_to(reg::kSmcIndAccessCntl).size() == 2);
  // wait_smc and its failure.
  gpu.set_smc(0x80000004, 0x100);
  uint32_t last = 0;
  CHECK(access.wait_smc(0x80000004, 0x100, 0x100, &last));
  CHECK(!access.wait_smc(0x80000004, 0x1, 0x1, &last));
  CHECK_EQ(last, 0x100);
  CHECK(!access.wait(reg::kGrbmStatus, 1, 1));
}

void test_apu_smc() {
  FakeAmdPolarisGpu gpu(true);
  drivertest::FakeDriverTime time;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Carrizo));
  access.smc_write(0xC0014044, 0x1E00);
  CHECK_EQ(gpu.peek(reg::kMp0pubIndIndex), 0xC0014044);
  CHECK_EQ(silicon_revision_apu(access.smc_read(0xC0014044)), 15);
  CHECK(gpu.writes_to(reg::kSmcIndIndex11).empty());
  // No auto-increment and no ROM pair on an APU: refused without an access.
  gpu.clear_log();
  const uint32_t words[] = {1};
  CHECK(!access.smc_write_auto_increment(0x20000, words));
  uint8_t rom[8];
  CHECK(!access.read_rom(ByteView(rom, sizeof(rom))));
  CHECK(gpu.writes().empty());
}

void test_rom() {
  FakeAmdPolarisGpu gpu;
  drivertest::FakeDriverTime time;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Tonga));
  gpu.set_rom({0x0000AA55, 0x11223344, 0xDEADBEEF});
  uint8_t rom[12] = {};
  CHECK(access.read_rom(ByteView(rom, sizeof(rom))));
  CHECK_EQ(rom[0], 0x55);
  CHECK_EQ(rom[1], 0xAA);
  CHECK_EQ(rom[4], 0x44);
  CHECK_EQ(rom[7], 0x11);
  CHECK_EQ(rom[11], 0xDE);
  CHECK_EQ(gpu.smc(reg::kRomIndex), 0);
  // A size that is not whole dwords is refused.
  CHECK(!access.read_rom(ByteView(rom, 6)));
}

void test_rlc_and_sq() {
  FakeAmdPolarisGpu gpu;
  drivertest::FakeDriverTime time;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Fiji));
  const uint32_t words[] = {10, 11, 12};
  access.rlc_scratch_write(0x40, words);
  CHECK_EQ(gpu.scratch(0x40), 10);
  CHECK_EQ(gpu.scratch(0x42), 12);
  access.rlc_srm_aram_write(0, words);
  CHECK_EQ(gpu.aram(1), 11);
  CHECK_EQ(AmdPolarisAccess::sq_index(0x12, 2, 5, 0, false, true), (0x12u << 16) | (2u << 4) | 5u | (1u << 13));
  CHECK_EQ(AmdPolarisAccess::sq_index(0x200, 3, 15, 63, true, false), (0x200u << 16) | (3u << 4) | 15u | (63u << 6) | (1u << 12));
  CHECK_EQ(access.sq_read(1, 0, 7, 2, 3, 0x12), fakepolaris::sq_value(1, 0, 7, 2, 3, 0x12));
  CHECK_EQ(gpu.peek(reg::kGrbmGfxIndex), kGrbmBroadcast);
  uint32_t sgprs[4] = {};
  access.sq_read_block(2, 0, 1, 0, 9, 0x200, ArrayView<uint32_t>(sgprs, 4));
  for (uint32_t i = 0; i < 4; ++i) CHECK_EQ(sgprs[i], fakepolaris::sq_value(2, 0, 1, 0, 9, 0x200 + i));
  CHECK_EQ(gpu.peek(reg::kGrbmGfxIndex), kGrbmBroadcast);
}

void test_selection() {
  CHECK_EQ(AmdPolarisAccess::grbm_index_value(AmdPolarisAccess::kAll, AmdPolarisAccess::kAll, AmdPolarisAccess::kAll), 0xE0000000);
  CHECK_EQ(AmdPolarisAccess::grbm_index_value(2, 1, AmdPolarisAccess::kAll), (2u << 16) | (1u << 8) | (1u << 30));
  CHECK_EQ(AmdPolarisAccess::grbm_index_value(AmdPolarisAccess::kAll, 0, 5), (1u << 31) | 5u);
  CHECK_EQ(AmdPolarisAccess::srbm_value(1, 2, 3, 4), 2u | (1u << 2) | (4u << 4) | (3u << 8));
  CHECK_EQ(AmdPolarisAccess::srbm_value(2, 3, 7, 15), 3u | (2u << 2) | (15u << 4) | (7u << 8));
  FakeAmdPolarisGpu gpu;
  drivertest::FakeDriverTime time;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Tonga));
  {
    AmdPolarisAccess::SrbmSelection selection(access, 1, 0, 2, 0);
    CHECK_EQ(gpu.peek(reg::kSrbmGfxCntl), (1u << 2) | (2u << 8));
    selection.select(2, 1, 0, 0);
    CHECK_EQ(gpu.peek(reg::kSrbmGfxCntl), 1u | (2u << 2));
  }
  CHECK_EQ(gpu.peek(reg::kSrbmGfxCntl), 0);
  // Threads: each holds a GRBM selection and checks no other thread changed it while it was held.
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 200; ++i) {
        AmdPolarisAccess::GrbmSelection selection(access, t, 0);
        std::this_thread::yield();
        CHECK_EQ(gpu.peek(reg::kGrbmGfxIndex), AmdPolarisAccess::grbm_index_value(t, 0, AmdPolarisAccess::kAll));
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK_EQ(gpu.peek(reg::kGrbmGfxIndex), kGrbmBroadcast);
}

void test_indirect_threads() {
  // Two threads on the same pair (SMC) and two on others: with the per-pair lock every read sees its own address's value.
  FakeAmdPolarisGpu gpu;
  drivertest::FakeDriverTime time;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris11));
  for (uint32_t a = 0; a < 16; ++a) {
    gpu.set_smc(0x1000 + a * 4, 0x5000 + a);
    gpu.set_space(reg::kPcieIndex, a, 0x7000 + a);
    gpu.set_space(reg::kDidtIndIndex, a, 0x9000 + a);
  }
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 400; ++i) {
        const uint32_t a = (i + t) & 15;
        switch (t) {
          case 0: case 1: CHECK_EQ(access.smc_read(0x1000 + a * 4), 0x5000 + a); break;
          case 2: CHECK_EQ(access.indirect_read(IndirectSpace::Pcie, a), 0x7000 + a); break;
          default: CHECK_EQ(access.indirect_read(IndirectSpace::Didt, a), 0x9000 + a); break;
        }
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
}

void test_safe_mode() {
  FakeAmdPolarisGpu gpu;
  drivertest::FakeDriverTime time;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris11));
  // RLC not running, or no feature: nothing written.
  CHECK(access.enter_safe_mode(true) == SafeModeResult::NotNeeded);
  gpu.poke(reg::kRlcCntl, 1);
  CHECK(access.enter_safe_mode(false) == SafeModeResult::NotNeeded);
  CHECK(gpu.writes_to(reg::kRlcSafeMode).empty());
  CHECK(access.exit_safe_mode());
  CHECK(gpu.writes_to(reg::kRlcSafeMode).empty());
  // Entered: RLC_CNTL content with CMD and MESSAGE 1.
  gpu.poke(reg::kRlcCntl, 0x80000001);
  CHECK(access.enter_safe_mode(true) == SafeModeResult::Entered);
  CHECK(access.in_safe_mode());
  CHECK_EQ(gpu.writes_to(reg::kRlcSafeMode).back(), 0x80000001u | 0x3u);
  CHECK(access.exit_safe_mode());
  CHECK(!access.in_safe_mode());
  CHECK_EQ(gpu.writes_to(reg::kRlcSafeMode).back(), 0x80000001u);
  CHECK_EQ(gpu.peek(reg::kRlcGpmStat) & 0x6, 0);
  // Failures: the clock/power status never comes; the acknowledge never comes. Exit still takes the request back.
  gpu.gpm_status_stuck = true;
  CHECK(access.enter_safe_mode(true) == SafeModeResult::ClockOrPowerTimeout);
  CHECK(access.in_safe_mode());
  gpu.gpm_status_stuck = false;
  CHECK(access.exit_safe_mode());
  gpu.safe_mode_stuck = true;
  CHECK(access.enter_safe_mode(true) == SafeModeResult::AckTimeout);
  CHECK(!access.exit_safe_mode());
  CHECK(time.now_us() >= 3 * kUsecTimeout);
}

void test_serdes() {
  FakeAmdPolarisGpu gpu;
  drivertest::FakeDriverTime time;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Fiji));
  gpu.cu_busy_reads = 2;
  CHECK(access.serdes_wait_idle(4, 1));
  for (uint32_t se = 0; se < 4; ++se) CHECK_EQ(gpu.cu_busy_polls_seen[se][0], 3);
  CHECK_EQ(gpu.cu_busy_polls_seen[4][0], 0);
  CHECK_EQ(gpu.peek(reg::kGrbmGfxIndex), kGrbmBroadcast);
  gpu.noncu_busy = 1u << 20;   // a spare bit: not waited for
  CHECK(access.serdes_wait_idle(4, 1));
  gpu.noncu_busy = 1u << 18;   // TC0
  CHECK(!access.serdes_wait_idle(4, 1));
  gpu.noncu_busy = 0;
  gpu.cu_busy_stuck = true;
  CHECK(!access.serdes_wait_idle(4, 1));
  CHECK_EQ(gpu.peek(reg::kGrbmGfxIndex), kGrbmBroadcast);
  // The command: with all clear bits set before, only RSVD_BPM_ADDR, BPM_DATA, REG_ADDR, BPM_ADDR and the untouched bits remain.
  gpu.poke(reg::kRlcSerdesWrCtrl, 0xFFFFFFFF);
  access.serdes_command(BpmRegister::MgcgOverride, 0);
  const uint32_t kept = 0xFFFFFFFFu & ~((1u << 12) | (1u << 13) | (1u << 10) | (1u << 11) | (1u << 14) | (1u << 8) | (1u << 9) | (1u << 15) |
                                        (1u << 26) | (0x3FFu << 16) | (0xFu << 28));
  CHECK_EQ(gpu.peek(reg::kRlcSerdesWrCtrl), kept | (1u << 27) | (3u << 28) | 0xFF);
  CHECK_EQ(gpu.peek(reg::kRlcSerdesWrCuMasterMask), 0xFFFFFFFF);
  CHECK_EQ(gpu.peek(reg::kRlcSerdesWrNoncuMasterMask), 0xFFFFFFFF);
  // Stoney: BPM_DATA and REG_ADDR are not cleared first.
  FakeAmdPolarisGpu stoney_gpu(true);
  AmdPolarisAccess stoney(stoney_gpu, time, chip_info(Chip::Stoney));
  stoney_gpu.poke(reg::kRlcSerdesWrCtrl, (0x3FFu << 16) | (0xFu << 28));
  stoney.serdes_command(BpmRegister::CglsEnable, 0);
  CHECK_EQ(stoney_gpu.peek(reg::kRlcSerdesWrCtrl), (0x3FFu << 16) | (0xFu << 28) | (1u << 27) | 0xFF);
}

void test_smc_messages() {
  FakeAmdPolarisGpu gpu;
  drivertest::FakeDriverTime time;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris10));
  CHECK(access.smc_message(0x250, 0x12, true) == hardware::amd_fw::SmuStatus::Ok);
  CHECK(gpu.messages().size() == 1);
  CHECK_EQ(gpu.messages()[0].first, 0x250);
  CHECK_EQ(gpu.messages()[0].second, 0x12);
  gpu.unsupported.insert(0x254);
  CHECK(access.smc_message(0x254, 0x47E, true) != hardware::amd_fw::SmuStatus::Ok);
  gpu.smc_mailbox_stuck = true;
  CHECK(access.smc_message(0x251, 0, true) != hardware::amd_fw::SmuStatus::Ok);
  // APU: the SMU 8 mailbox registers, not SMC_MESSAGE_0.
  FakeAmdPolarisGpu apu(true);
  AmdPolarisAccess carrizo(apu, time, chip_info(Chip::Carrizo));
  (void)carrizo.smc_message(0x10, 0, false);
  CHECK(apu.writes_to(reg::kSmcMessage0).empty());
  CHECK(!apu.writes_to(0x1C0).empty());
}

void test_golden() {
  FakeAmdPolarisGpu gpu;
  drivertest::FakeDriverTime time;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris10));
  const tables::GoldenEntry table[] = {{0x100, 0xFFFFFFFF, 0x12345678}, {0x101, 0x0000FF00, 0x00003400}};
  gpu.poke(0x101, 0xAAAAAAAA);
  access.apply_golden(table);
  CHECK_EQ(gpu.peek(0x100), 0x12345678);
  CHECK_EQ(gpu.peek(0x101), 0xAAAA34AA);
  CHECK_EQ(gpu.read_count(0x100), 0);   // a full-mask entry is written without a read
  // Lists per chip (counts of tables).
  CHECK_EQ(common_golden(Chip::Polaris10).count, 0);
  CHECK_EQ(common_golden(Chip::VegaM).count, 0);
  CHECK_EQ(common_golden(Chip::Topaz).count, 1);
  CHECK(common_golden(Chip::Stoney).tables[0].data() == tables::vi::kStoneyMgcgCgcgInit);
  CHECK_EQ(gmc_golden(Chip::Stoney).count, 2);
  CHECK(gmc_golden(Chip::VegaM).tables[0].data() == tables::gmc::kGoldenSettingsPolaris11A11);
  CHECK(gmc_golden(Chip::Topaz).tables[1].size() == 4);
  CHECK_EQ(gfx_golden(Chip::Tonga, false).count, 3);
  CHECK(gfx_golden(Chip::Tonga, true).tables[0].data() == tables::xgpu::kXgpuTongaMgcgCgcgInit);
  CHECK(gfx_golden(Chip::Fiji, true).tables[2].data() == tables::xgpu::kXgpuFijiGoldenCommonAll);
  CHECK(gfx_golden(Chip::Polaris10, true).tables[0].data() == tables::gfx::kGoldenSettingsPolaris10A11);   // no guest tables
  CHECK_EQ(gfx_golden(Chip::VegaM, false).count, 2);
  CHECK(sdma_golden(Chip::Topaz).tables[0].data() == tables::sdma24::kIcelandMgcgCgcgInit);
  CHECK(sdma_golden(Chip::Polaris12).tables[0].data() == tables::sdma::kGoldenSettingsPolaris11A11);
  CHECK_EQ(gfx_golden(Chip::Count, false).count, 0);
  // Polaris 10: the ACLK divider through the SMC, after the tables.
  gpu.set_smc(reg::kCgAclkCntl, 0xFFFFFF00);
  apply_gfx_golden(access, false);
  CHECK_EQ(gpu.smc(reg::kCgAclkCntl), 0xFFFFFF18);
  const tables::GoldenEntry& last = tables::gfx::kPolaris10GoldenCommonAll[sizeof(tables::gfx::kPolaris10GoldenCommonAll) / sizeof(tables::GoldenEntry) - 1];
  if (last.mask == 0xFFFFFFFF) CHECK_EQ(gpu.peek(last.reg), last.value);
}

void test_dead() {
  FakeAmdPolarisGpu gpu;
  drivertest::FakeDriverTime time;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris10));
  gpu.set_dead(true);
  CHECK_EQ(access.read(reg::kConfigMemsize), 0xFFFFFFFF);
  CHECK(!config_memsize_valid(access.read(reg::kConfigMemsize)));
  // A chip off the bus reads all ones: RLC "running", status bits "set", but CMD never reads 0.
  CHECK(access.enter_safe_mode(true) == SafeModeResult::AckTimeout);
  CHECK(!access.exit_safe_mode());
  CHECK_EQ(access.smc_read(0x80000004), 0xFFFFFFFF);
}

}  // namespace

int main() {
  test_indirect_spaces();
  test_apu_smc();
  test_rom();
  test_rlc_and_sq();
  test_selection();
  test_indirect_threads();
  test_safe_mode();
  test_serdes();
  test_smc_messages();
  test_golden();
  test_dead();
  if (g_failed) {
    printf("AmdPolarisAccessTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisAccessTest: all passed\n");
  return 0;
}
