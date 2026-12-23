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

// Host test of the A3xx firmware loading and hardware initialisation (AdrenoA3xxFirmware, AdrenoA3xxInit) against docs/Hardware/Qualcomm/AdrenoA3xx.md
// 7 steps 3-13, 5.4 and 8, on the GPU model: the exact register writes in the document's order for A305, A320, A330 v1/v2 (with GMEM in OCMEM) and
// A306, the microcode reaching the ports, the CP_ME_INIT payload the model's CP executed, the fence clamp, a CP that never idles (the ME halted again),
// a dead GPU, bad parameters (nothing written), the firmware lookup order and missing / short / ragged images, and an allocation failure at every index.
#include <stdio.h>
#include <string>
#include <tuple>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA3xxFirmware.hpp"
#include "FakeAdrenoA3xxGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a3xx;
using drivertest::DmaArena;
using drivertest::FakeAdrenoA3xxFirmware;
using drivertest::FakeAdrenoA3xxGpu;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t b(uint32_t dword) { return uint64_t{dword} * 4; }

// Ring + memptrs + firmware for one initialisation.
struct Setup {
  DmaArena& arena;
  driver::DmaBuffer ring_memory, memptrs_memory;
  adreno_cs::Ring ring;
  adreno_cs::Memptrs memptrs;
  FakeAdrenoA3xxFirmware source;
  AdrenoA3xxFirmware firmware;
  InitParams params;

  Setup(DmaArena& a, uint32_t chip_id) : arena(a), firmware(a) {
    CHECK(ring_memory.allocate(arena, kRingBytes, 4096, driver::DmaZone::Below4G));
    CHECK(memptrs_memory.allocate(arena, adreno_cs::kMemptrsBytes, 4096, driver::DmaZone::Below4G));
    CHECK(ring.attach(ring_memory.view(), ring_memory.bus()));
    CHECK(memptrs.attach(memptrs_memory.view().first(adreno_cs::kMemptrsBytes), memptrs_memory.bus()));
    params.chip = chip_config(chip_id);
    const ChipInfo& info = *params.chip.info;
    source.add_family(info.pm4_firmware, info.pfp_firmware);
    CHECK(firmware.load(&source, info) == FirmwareStatus::Ok);
    params.ring = &ring;
    params.memptrs = &memptrs;
    params.pm4 = &firmware.pm4();
    params.pfp = &firmware.pfp();
  }
};

std::vector<W> expected_sequence(const ChipConfig& chip, Optional<uint32_t> ocmem, uint64_t ring_address) {
  std::vector<W> w;
  for (const RegisterValue& v : vbif_sequence(chip)) w.push_back({b(v.reg), v.value});
  w.push_back({b(reg::kRbbmGpuBusyMasked), 0xffffffff});
  w.push_back({b(reg::kRbbmSpHystCnt), 0x10});
  w.push_back({b(reg::kRbbmWaitIdleClocksCtl), 0x10});
  w.push_back({b(reg::kRbbmAhbCtl0), 1});
  w.push_back({b(reg::kRbbmAhbCtl1), 0xa6ffffff});
  w.push_back({b(reg::kRbbmRbbmCtl), 0x00030000});
  w.push_back({b(reg::kRbbmInterfaceHangIntCtl), 0x00010fff});
  w.push_back({b(reg::kUcheCacheModeControlReg), 1});
  if (rbbm_clock_ctl(chip).has_value()) w.push_back({b(reg::kRbbmClockCtl), rbbm_clock_ctl(chip).value()});
  if (rbbm_gpr0_ctl(chip).has_value()) w.push_back({b(reg::kRbbmGpr0Ctl), rbbm_gpr0_ctl(chip).value()});
  if (ocmem.has_value()) w.push_back({b(reg::kRbGmemBaseAddr), ocmem.value() >> 14});
  w.push_back({b(reg::kRbbmPerfctrCtl), 1});
  w.push_back({b(reg::kRbbmInt0Mask), 0x0231ef22});
  w.push_back({b(reg::kCpRbCntl), 0x0800020c});
  w.push_back({b(reg::kCpRbBase), static_cast<uint32_t>(ring_address)});
  w.push_back({b(reg::kCpProtectCtrl), 7});
  for (uint32_t i = 0; i < kProtectEntries; ++i) w.push_back({b(0x0460 + i), kProtectTable[i]});
  w.push_back({b(reg::kCpDebug), 0x0a000000});
  w.push_back({b(reg::kCpMeRamWaddr), 0});
  for (uint32_t i = 1; i < 9; ++i) w.push_back({b(reg::kCpMeRamData), 0x1000 + i});
  w.push_back({b(reg::kCpPfpUcodeAddr), 0});
  for (uint32_t i = 1; i < 9; ++i) w.push_back({b(reg::kCpPfpUcodeData), 0x2000 + i});
  w.push_back({b(reg::kCpQueueThresholds), queue_thresholds(chip)});
  w.push_back({b(reg::kCpMeCntl), 0});
  return w;
}

void check_chip(DmaArena& arena, uint32_t chip_id, Optional<uint32_t> ocmem) {
  FakeAdrenoA3xxGpu gpu;
  FakeDriverTime time;
  Setup s(arena, chip_id);
  s.params.gmem_ocmem_offset = ocmem;
  CHECK(initialize_hardware(gpu.regs, arena, s.params, time) == InitError::None);
  std::vector<W> want = expected_sequence(s.params.chip, ocmem, s.ring.gpu_address());
  // Then CP_ME_INIT reaches the ring: one WPTR write of 18 dwords.
  want.push_back({b(reg::kCpRbWptr), 18});
  CHECK(gpu.regs.wrote_exactly(want));
  if (!gpu.regs.wrote_exactly(want)) gpu.regs.dump_writes();
  CHECK(gpu.me_inits.size() == 1);
  if (gpu.me_inits.size() == 1) {
    const std::vector<uint32_t> payload = {0x3f7, 0, 0, 0, 0x80, 0x100, 0x180, 0x6600, 0x150, 0x14e, 0x154, 1, 0, 0, 0, 0, 0};
    CHECK(gpu.me_inits[0] == payload);
  }
  CHECK(gpu.rptr() == 18 && gpu.me_running());
  CHECK(gpu.regs.violations().empty());
}

void test_sequences(DmaArena& arena) {
  check_chip(arena, 0x03000520, Optional<uint32_t>());   // A305: no RBBM_CLOCK_CTL
  check_chip(arena, 0x03020002, Optional<uint32_t>());   // A320
  check_chip(arena, 0x03030000, Optional<uint32_t>(0x40000u));   // A330 v1 with GMEM at 256 KB in OCMEM
  check_chip(arena, 0x03030002, Optional<uint32_t>(0u));
  check_chip(arena, 0x03000600, Optional<uint32_t>());   // A306
  check_chip(arena, 0x03000620, Optional<uint32_t>());
  check_chip(arena, 0x03000512, Optional<uint32_t>(0x20000u));   // A305B
}

void test_fence_clamp(DmaArena& arena) {
  for (const auto& [before, issued, after] : std::vector<std::tuple<uint32_t, uint32_t, uint32_t>>{{100, 5, 5}, {3, 5, 3}, {5, 5, 5}, {0, 0, 0}}) {
    FakeAdrenoA3xxGpu gpu;
    FakeDriverTime time;
    Setup s(arena, 0x03020002);
    s.memptrs.set_fence(before);
    s.memptrs.set_rptr(77);
    s.params.last_fence_issued = issued;
    CHECK(initialize_hardware(gpu.regs, arena, s.params, time) == InitError::None);
    CHECK(s.memptrs.fence() == after && s.memptrs.rptr() == 0);
  }
}

void test_failures(DmaArena& arena) {
  // The CP never consumes CP_ME_INIT: not idle, and the ME is halted again last.
  {
    FakeAdrenoA3xxGpu gpu;
    FakeDriverTime time;
    Setup s(arena, 0x03020002);
    gpu.hang = true;
    CHECK(initialize_hardware(gpu.regs, arena, s.params, time) == InitError::NotIdle);
    const std::vector<W> all = gpu.regs.writes();
    CHECK(!all.empty() && all.back().offset == b(reg::kCpMeCntl) && all.back().value == (1u << 28));
    CHECK(time.total_delay_us() >= 1'000'000 && time.total_delay_us() < 3'000'000);
  }
  // The ring drains but RBBM_STATUS stays busy.
  {
    FakeAdrenoA3xxGpu gpu;
    FakeDriverTime time;
    Setup s(arena, 0x03020002);
    gpu.regs.define(b(reg::kRbbmStatus)).on_read([](uint64_t) -> uint64_t { return kRbbmStatusGpuBusy; });
    CHECK(initialize_hardware(gpu.regs, arena, s.params, time) == InitError::NotIdle);
    CHECK(gpu.me_inits.size() == 1);
  }
  // A dead GPU (every read all-ones).
  {
    FakeAdrenoA3xxGpu gpu;
    FakeDriverTime time;
    Setup s(arena, 0x03020002);
    gpu.regs.set_dead(true);
    const InitError e = initialize_hardware(gpu.regs, arena, s.params, time);
    CHECK(e == InitError::NotIdle || e == InitError::Stream);
  }
  // Bad parameters: nothing written.
  {
    FakeAdrenoA3xxGpu gpu;
    FakeDriverTime time;
    Setup s(arena, 0x03020002);
    InitParams p = s.params;
    p.chip = chip_config(0x04000500);
    CHECK(initialize_hardware(gpu.regs, arena, p, time) == InitError::Chip);
    p = s.params;
    p.ring = nullptr;
    CHECK(initialize_hardware(gpu.regs, arena, p, time) == InitError::Ring);
    p = s.params;
    p.pm4 = nullptr;
    CHECK(initialize_hardware(gpu.regs, arena, p, time) == InitError::Firmware);
    adreno_cs::FirmwareImage empty;
    p = s.params;
    p.pfp = &empty;
    CHECK(initialize_hardware(gpu.regs, arena, p, time) == InitError::Firmware);
    // A ring of another size.
    driver::DmaBuffer small;
    CHECK(small.allocate(arena, 4096, 4096, driver::DmaZone::Below4G));
    adreno_cs::Ring small_ring;
    CHECK(small_ring.attach(small.view(), small.bus()));
    p = s.params;
    p.ring = &small_ring;
    CHECK(initialize_hardware(gpu.regs, arena, p, time) == InitError::Ring);
    CHECK(gpu.regs.writes().empty());
  }
  // Allocation failure at every index (the CP_ME_INIT stream): an error, never a crash, nothing leaked, the ME halted.
  for (uint32_t n = 0; n < 8; ++n) {
    FakeAdrenoA3xxGpu gpu;
    FakeDriverTime time;
    Setup s(arena, 0x03020002);
    const uint64_t live = arena.live_heap_allocations();
    arena.fail_after(n);
    const InitError e = initialize_hardware(gpu.regs, arena, s.params, time);
    arena.clear_failures();
    CHECK(e == InitError::None || e == InitError::OutOfMemory);
    if (e == InitError::OutOfMemory) CHECK(gpu.regs.writes().back().value == (1u << 28));
    CHECK(arena.live_heap_allocations() == live);
  }
}

void test_firmware(DmaArena& arena) {
  const ChipInfo& a320 = chip_info(Chip::A320);
  {
    FakeAdrenoA3xxFirmware source;
    source.add_family("a300_pm4.fw", "a300_pfp.fw");
    AdrenoA3xxFirmware fw(arena);
    CHECK(fw.load(&source, a320) == FirmwareStatus::Ok && fw.loaded());
    CHECK(fw.pm4_version() == 0x1001 && fw.pfp_version() == 0x2005);
    CHECK(fw.pm4().loaded_dwords() == 8 && fw.pfp().loaded_dwords() == 8);
    CHECK(source.asked == std::vector<std::string>({"qcom/a300_pm4.fw", "qcom/a300_pfp.fw"}));
  }
  // Without the qcom/ prefix.
  {
    FakeAdrenoA3xxFirmware source;
    source.files.push_back({"a330_pm4.fw", FakeAdrenoA3xxFirmware::image(1, 4)});
    source.files.push_back({"a330_pfp.fw", FakeAdrenoA3xxFirmware::image(2, 4)});
    AdrenoA3xxFirmware fw(arena);
    CHECK(fw.load(&source, chip_info(Chip::A330)) == FirmwareStatus::Ok);
    CHECK(source.asked == std::vector<std::string>({"qcom/a330_pm4.fw", "a330_pm4.fw", "qcom/a330_pfp.fw", "a330_pfp.fw"}));
  }
  // Missing, then each truncation of the PM4 file.
  {
    AdrenoA3xxFirmware fw(arena);
    CHECK(fw.load(nullptr, a320) == FirmwareStatus::NoSource && !fw.loaded());
    FakeAdrenoA3xxFirmware none;
    CHECK(fw.load(&none, a320) == FirmwareStatus::Missing && std::string(fw.failed_name()) == "a300_pm4.fw");
    FakeAdrenoA3xxFirmware pm4_only;
    pm4_only.files.push_back({"qcom/a300_pm4.fw", FakeAdrenoA3xxFirmware::image(1, 4)});
    CHECK(fw.load(&pm4_only, a320) == FirmwareStatus::Missing && std::string(fw.failed_name()) == "a300_pfp.fw" && !fw.loaded());
    const std::vector<uint8_t> full = FakeAdrenoA3xxFirmware::image(1, 4);
    for (size_t n = 0; n < full.size(); ++n) {
      FakeAdrenoA3xxFirmware cut;
      cut.files.push_back({"qcom/a300_pm4.fw", std::vector<uint8_t>(full.begin(), full.begin() + n)});
      cut.files.push_back({"qcom/a300_pfp.fw", full});
      const FirmwareStatus status = fw.load(&cut, a320);
      CHECK(status == ((n >= 8 && n % 4 == 0) ? FirmwareStatus::Ok : FirmwareStatus::BadImage));
      if (status == FirmwareStatus::Ok) CHECK(fw.pm4().loaded_dwords() == n / 4 - 1);
    }
  }
}

}  // namespace

int main() {
  DmaArena arena;
  test_sequences(arena);
  test_fence_clamp(arena);
  test_failures(arena);
  test_firmware(arena);
  if (g_failed) {
    printf("AdrenoA3xxInitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA3xxInitTest: all passed\n");
  return 0;
}
