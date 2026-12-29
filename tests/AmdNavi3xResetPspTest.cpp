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

// Host test of the PSP path of the GC 11 mode-1 reset (AmdNavi3xReset with no SMU; Navi3x.md 15.4 "Mode 1 ... or the PSP if the SMU
// cannot", FirmwarePspSmu.md 8.12 and 15.9) against the FirmwarePspSmu unit's PSP model (tests/FakeAmdFwPsp.hpp, read only): MODE1_RST on
// C2PMSG_64 of an MP0 that offers it, the host steps around it, kNotSupported from an MP0 13 PSP (Navi 3x itself: the SMU carries mode 1
// there), and a PSP that never becomes ready.
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeAmdFwGpu.hpp"
#include "FakeAmdFwPsp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xReset.hpp"

using namespace hardware::amd_navi3x;
namespace amd_fw = hardware::amd_fw;
namespace amd_core = hardware::amd_core;
using amd_fw_test::FakeAmdFwGpu;
using amd_fw_test::FakeAmdFwPsp;
using drivertest::FakeDriverTime;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMemsizeWord = 0x0DE3;

struct Host final : IResetHost {
  std::vector<std::string> log;
  void set_engine_hung_flag(bool h) override { log.push_back(h ? "hung" : "unhung"); }
  bool save_pci_config() override {
    log.push_back("save");
    return true;
  }
  bool restore_pci_config() override {
    log.push_back("restore");
    return true;
  }
  void set_bus_master(bool enabled) override { log.push_back(enabled ? "bm on" : "bm off"); }
  bool wait_psp_bootloader() override {
    log.push_back("bootloader");
    return true;
  }
};

struct Gpu : FakeAmdFwGpu {
  Gpu() {
    set_segment(amd_fw::Ip::Mp0, 0, 0x16000);
    set_segment(amd_fw::Ip::Mp0, 1, 0x20000);
    set_segment(amd_fw::Ip::Mp0, 2, 0x30000);
    set_segment(amd_fw::Ip::Mp0, 3, 0x38000);
  }
};

void test_psp_mode1() {
  Gpu gpu;
  FakeDriverTime time;
  amd_fw::AmdFwPsp psp(gpu, time);
  CHECK(psp.init(amd_fw::ip(11, 0, 0), false) == amd_fw::PspStatus::Ok);
  FakeAmdFwPsp fake(gpu, psp.regs(), false);
  amd_core::AmdCoreMmio mmio(gpu.mmio, time);
  Host host;
  AmdNavi3xReset reset(mmio, host, nullptr, &psp, kMemsizeWord);
  ResetReport report;
  const uint64_t t = time.now_us();
  CHECK(reset.reset(amd_core::ResetMethod::kMode1, false, &report) == ResetStatus::kOk);
  CHECK(report.through_psp && report.psp == PspResetResult::kOk && fake.mode1_resets == 1);
  CHECK(time.now_us() - t >= 500'000);
  const std::vector<std::string> want = {"hung", "save", "bm off", "restore", "bootloader", "unhung"};
  CHECK(host.log == want);
  // A PSP that is not ready for the command: kPspFailed, the flag stays set.
  host.log.clear();
  gpu.mmio.poke(psp.regs()[amd_fw::PspReg::C2p64], 0);
  CHECK(reset.mode1(false, &report) == ResetStatus::kPspFailed && report.psp == PspResetResult::kFailed && fake.mode1_resets == 1);
  CHECK(host.log.back() == "restore");
}

void test_mp0_13() {
  Gpu gpu;
  FakeDriverTime time;
  amd_fw::AmdFwPsp psp(gpu, time);
  CHECK(psp.init(amd_fw::ip(13, 0, 0), false) == amd_fw::PspStatus::Ok);
  FakeAmdFwPsp fake(gpu, psp.regs(), false);
  CHECK(psp_mode1_reset(psp) == PspResetResult::kNotSupported);
  amd_core::AmdCoreMmio mmio(gpu.mmio, time);
  Host host;
  AmdNavi3xReset reset(mmio, host, nullptr, &psp, kMemsizeWord);
  CHECK(reset.mode1(false) == ResetStatus::kNotSupported && fake.mode1_resets == 0);
}

}  // namespace

int main() {
  test_psp_mode1();
  test_mp0_13();
  if (g_failed) {
    printf("AmdNavi3xResetPspTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xResetPspTest: all passed\n");
  return 0;
}
