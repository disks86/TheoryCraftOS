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

// Host test of the IMU and RLC loads of docs/Hardware/AMD/Navi4x.md (8.3, 8.4, 8.5) against the register model: the IMU register RAM
// with its patches and address masks, the IMU load, set-up and start (with its time-out), the RLC direct load of v2.0 and v2.2 images,
// the boot-loader location and the start without power management.
#include <stdio.h>
#include <vector>
#include "FakeAmdNavi4xGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xImu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xTables.hpp"

using namespace hardware::amd_navi4x;
using drivertest::FakeNavi4xGpu;
using Write = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

void test_table() {
  CHECK(kImuRamEntryCount == 77);
  CHECK(kImuRamEntries[0].reg.index == reg::kChPipeSteer.index && kImuRamEntries[0].value == 0x1E4);
  CHECK(kImuRamEntries[6].reg.index == reg::kGl2PipeSteer3.index && kImuRamEntries[6].value == 0x75317531);
  CHECK(kImuRamEntries[9].reg.index == reg::kSdma1ChickenBits.index && kImuRamEntries[9].value == 0x0507D1C0);
  CHECK(kImuRamEntries[38].reg.index == reg::kGrbmGfxIndex.index && kImuRamEntries[38].value == 0);
  CHECK(kImuRamEntries[45].reg.index == reg::kRmiGeneralCntl.index && kImuRamEntries[44].value == 0x101);
  CHECK(kImuRamEntries[47].reg.index == reg::kGbAddrConfig.index && kImuRamEntries[47].value == 0x08200545);
  CHECK(kImuRamEntries[57].patch == ImuPatch::kFbStart && kImuRamEntries[58].patch == ImuPatch::kFbEnd);
  CHECK(kImuRamEntries[61].address_mask == 0xE0000000u && kImuRamEntries[60].address_mask == 0x001C0000u);
  CHECK(kImuRamEntries[64].reg.index == reg::kGcmcVmAgpBase.index && kImuRamEntries[64].value == 0x00FFFFFF);
  CHECK(kImuRamEntries[76].reg.index == reg::kGcmcVmSystemApertureDefaultAddrMsb.index);
  uint32_t patched = 0;
  for (const ImuRamEntry& e : kImuRamEntries) patched += e.patch != ImuPatch::kNone;
  CHECK(patched == 2);
}

void test_rlc_ram() {
  FakeNavi4xGpu gpu;
  const uint64_t index = gpu.at(reg::kGfxImuRlcRamIndex), high = gpu.at(reg::kGfxImuRlcRamAddrHigh), low = gpu.at(reg::kGfxImuRlcRamAddrLow),
                 data = gpu.at(reg::kGfxImuRlcRamData);
  CHECK(program_imu_rlc_ram(gpu.mmio, 0x0000008000000000ull, 0x00000083FFFFFFFFull));
  std::vector<Write> want;
  want.push_back({index, 2});
  for (const ImuRamEntry& e : kImuRamEntries) {
    uint32_t value = e.value;
    if (e.patch == ImuPatch::kFbStart) value = 0x8000;
    if (e.patch == ImuPatch::kFbEnd) value = 0x83FF;
    want.push_back({high, 0});
    want.push_back({low, gpu.word(e.reg) | e.address_mask});
    want.push_back({data, value});
  }
  want.push_back({high, 0});
  want.push_back({low, 0});
  want.push_back({data, 0});
  want.push_back({index, 2u | (1u << 31)});
  CHECK(gpu.regs.wrote_exactly(want));

  // An entry whose register does not resolve (MMHUB absent here is not used; drop the GC bases): nothing written.
  SegmentBases bases = drivertest::fake_navi4x_bases();
  bases.count[static_cast<uint32_t>(reg::Block::kGc)] = 1;   // segment 1 missing
  FakeNavi4xGpu partial(bases);
  CHECK(!program_imu_rlc_ram(partial.mmio, 0, 0) && partial.regs.write_count() == 0);
}

void test_imu() {
  FakeNavi4xGpu gpu;
  const uint8_t iram[8] = {1, 0, 0, 0, 2, 0, 0, 0};
  const uint8_t dram[4] = {0x78, 0x56, 0x34, 0x12};
  ImuImage image;
  image.version = 0x77;
  image.iram = ConstByteView(iram, 8);
  image.dram = ConstByteView(dram, 4);
  imu_load(gpu.mmio, image);
  const uint64_t ia = gpu.at(reg::kGfxImuIRamAddr), id = gpu.at(reg::kGfxImuIRamData), da = gpu.at(reg::kGfxImuDRamAddr),
                 dd = gpu.at(reg::kGfxImuDRamData);
  CHECK(gpu.regs.wrote_exactly({{ia, 0}, {id, 1}, {id, 2}, {ia, 0x77}, {da, 0}, {dd, 0x12345678}, {da, 0x77}}));

  gpu.regs.clear_log();
  gpu.regs.poke(gpu.at(reg::kGfxImuScratch10), 0x100);
  imu_setup(gpu.mmio, true);
  CHECK(gpu.regs.wrote_exactly({{gpu.at(reg::kGfxImuC2pmsgAccessCtrl0), 0x00FFFFFF}, {gpu.at(reg::kGfxImuC2pmsgAccessCtrl1), 0x0000FFFF},
                                {gpu.at(reg::kGfxImuC2pmsg16), 1}, {gpu.at(reg::kGfxImuScratch10), 0x20010107}}));
  gpu.regs.clear_log();
  imu_setup(gpu.mmio, false);
  CHECK(gpu.regs.write_count() == 2);

  const uint64_t core = gpu.at(reg::kGfxImuCoreCtrl), reset = gpu.at(reg::kGfxImuGfxResetCtrl);
  gpu.regs.poke(core, 0x11);
  gpu.regs.define(reset).script({0x01, 0x0F, 0x3F});
  CHECK(imu_start(gpu.mmio) && gpu.regs.peek(core) == 0x10);
  FakeNavi4xGpu stuck;
  stuck.regs.poke(stuck.at(reg::kGfxImuGfxResetCtrl), 0x0F);
  CHECK(!imu_start(stuck.mmio) && stuck.time.now_us() >= kDeviceTimeoutUs);
}

void test_rlc_load() {
  const uint8_t code[8] = {0xA, 0, 0, 0, 0xB, 0, 0, 0};
  const uint8_t iram[4] = {0xC, 0, 0, 0};
  const uint8_t dram[4] = {0xD, 0, 0, 0};
  RlcImage image;
  image.header.ucode_version = 0x55;
  image.code = ConstByteView(code, 8);
  image.iram = ConstByteView(iram, 4);
  image.dram = ConstByteView(dram, 4);
  image.minor = 0;
  FakeNavi4xGpu v20;
  rlc_direct_load(v20.mmio, image);
  const uint64_t ua = v20.at(reg::kRlcGpmUcodeAddr), ud = v20.at(reg::kRlcGpmUcodeData);
  CHECK(v20.regs.wrote_exactly({{ua, 0x2000}, {ud, 0xA}, {ud, 0xB}, {ua, 0x55}}));

  image.minor = 2;
  FakeNavi4xGpu v22;
  v22.regs.poke(v22.at(reg::kRlcLx6Cntl), 0x1);   // BRESET set
  rlc_direct_load(v22.mmio, image);
  CHECK(v22.regs.wrote_exactly({{ua, 0x2000}, {ud, 0xA}, {ud, 0xB}, {ua, 0x55},
                                {v22.at(reg::kRlcLx6IramAddr), 0}, {v22.at(reg::kRlcLx6IramData), 0xC}, {v22.at(reg::kRlcLx6IramAddr), 0x55},
                                {v22.at(reg::kRlcLx6DramAddr), 0}, {v22.at(reg::kRlcLx6DramData), 0xD}, {v22.at(reg::kRlcLx6DramAddr), 0x55},
                                {v22.at(reg::kRlcLx6Cntl), 0x4}}));
}

void test_bootloader() {
  FakeNavi4xGpu gpu;
  CHECK(program_rlc_bootloader(gpu.mmio, 0x0000008100010000ull, 0x0000008000000000ull, 0x40000));
  CHECK(gpu.regs.wrote_exactly({{gpu.at(reg::kGfxImuRlcBootloaderAddrHi), 0x1}, {gpu.at(reg::kGfxImuRlcBootloaderAddrLo), 0x00010000},
                                {gpu.at(reg::kGfxImuRlcBootloaderSize), 0x40000}}));
  gpu.regs.clear_log();
  CHECK(!program_rlc_bootloader(gpu.mmio, 0x1000, 0x2000, 4) && !program_rlc_bootloader(gpu.mmio, 0x3000, 0x2000, 1u << 26));
  CHECK(gpu.regs.write_count() == 0);

  backdoor_start_without_dpm(gpu.mmio);
  CHECK(gpu.regs.peek(gpu.at(reg::kRlcGpmThreadEnable)) == 0x3 && gpu.regs.peek(gpu.at(reg::kRlcCntl)) == 0x1);
  CHECK(gpu.regs.violations().empty());
}

}  // namespace

int main() {
  test_table();
  test_rlc_ram();
  test_imu();
  test_rlc_load();
  test_bootloader();
  if (g_failed) {
    printf("AmdNavi4xImuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xImuTest: all passed\n");
  return 0;
}
