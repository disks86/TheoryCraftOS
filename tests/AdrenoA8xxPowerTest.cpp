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

// The register-level power steps (AdrenoA8xx.md sections 6, 7 and 15) against the banked GPU model and the GMU register model: hardware clock
// gating on and off for every chip with the exact write order and the P2S timeout, the bus halt with and without GX and with every
// acknowledgement missing, the perf-counter flush, the idle test, the GX status of both chip groups, the split 64-bit counters, the fenced writes
// with the aperture held on the global view, and the LLCC values of section 7.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <utility>
#include <vector>
#include "FakeAdrenoA8xxRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuLlc.hpp"

using namespace hardware::adreno_a8xx;
using drivertest::a8xx_chip;
using drivertest::FakeAdrenoA8xxRig;
namespace g = reg::gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Writes = std::vector<std::pair<uint32_t, uint32_t>>;

void test_hwcg_enable() {
  for (const ChipInfo& chip : chip_catalog()) {
    FakeAdrenoA8xxRig rig(chip);
    CHECK(rig.bound);
    rig.gpu.on_write = [&](uint32_t reg, uint32_t, uint32_t, uint32_t) {
      if (reg == g::kRbbmCgcP2sTrigCmd) rig.gpu.poke(g::kRbbmCgcP2sStatus, kP2sTxDone);
    };
    HwcgResult result;
    {
      AdrenoA8xxAperture::Scope scope(rig.aperture);
      scope.select(Pipe::Bv);   // a pipe left selected by an earlier step must not catch the writes
      result = set_hwcg(scope, rig.map, chip, rig.time, true);
    }
    CHECK(result == HwcgResult::Done);
    Writes expected;
    if (chip.chip == Chip::A830 || chip.chip == Chip::X285 || chip.chip == Chip::X2) expected.push_back({g::kRbbmCgc0Pc, 0x702});
    expected.push_back({g::kRbbmClockCntlGlobal, 1});
    expected.push_back({g::kRbbmCgcGlobalLoadCmd, 1});
    expected.push_back({g::kRbbmCgcP2sTrigCmd, 1});
    expected.push_back({g::kRbbmClockCntlGlobal, 0});
    CHECK(rig.gpu_writes() == expected);
    CHECK(rig.all_writes_global());
    // The GMU AO triple of Linux (no A8xx entry sets a mode).
    CHECK(rig.gmu_writes(g::kGpuGmuAoGmuCgcModeCntl) == std::vector<uint64_t>{0});
    CHECK(rig.gmu_writes(g::kGpuGmuAoGmuCgcDelayCntl) == std::vector<uint64_t>{0x00110111});
    CHECK(rig.gmu_writes(g::kGpuGmuAoGmuCgcHystCntl) == std::vector<uint64_t>{0x00055555});
    CHECK(rig.gpu.violations().empty() && rig.gmu.violations().empty() && rig.map.bad_accesses() == 0);
  }
}

void test_hwcg_timeout() {
  FakeAdrenoA8xxRig rig(a8xx_chip(Chip::A840));
  HwcgResult result;
  {
    AdrenoA8xxAperture::Scope scope(rig.aperture);
    result = set_hwcg(scope, rig.map, rig.chip, rig.time, true);
  }
  CHECK(result == HwcgResult::P2sTimeout);
  CHECK(rig.time.total_delay_us() >= kP2sTimeoutUs);
  // Linux returns at the failed poll: RBBM_CLOCK_CNTL_GLOBAL stays 1.
  const std::vector<std::pair<uint32_t, uint32_t>> global = rig.gpu.writes_to(g::kRbbmClockCntlGlobal);
  CHECK(global.size() == 1 && global[0].first == 1);
  CHECK(rig.gpu.peek(g::kRbbmClockCntlGlobal) == 1);
}

void test_hwcg_disable() {
  for (const Chip which : {Chip::A830, Chip::A840, Chip::X2}) {
    FakeAdrenoA8xxRig rig(a8xx_chip(which));
    rig.gpu.poke(g::kGbifCxConfig, 0x20023001);
    HwcgResult result;
    {
      AdrenoA8xxAperture::Scope scope(rig.aperture);
      result = set_hwcg(scope, rig.map, rig.chip, rig.time, false);
    }
    CHECK(result == HwcgResult::Done);
    // No RBBM_CGC_0_PC when disabling, no P2S handshake; GBIF_CX_CONFIG loses bit 0 only (bits 18:16 are KGSL's, kept).
    const Writes expected = {{g::kRbbmClockCntlGlobal, 1}, {g::kRbbmCgcGlobalLoadCmd, 0}, {g::kGbifCxConfig, 0x20023000}};
    CHECK(rig.gpu_writes() == expected);
    CHECK(rig.gmu_writes(g::kGpuGmuAoGmuCgcModeCntl) == std::vector<uint64_t>{0});
    CHECK(rig.gmu_writes(g::kGpuGmuAoGmuCgcDelayCntl) == std::vector<uint64_t>{0});
    CHECK(rig.gmu_writes(g::kGpuGmuAoGmuCgcHystCntl) == std::vector<uint64_t>{0});
    CHECK(rig.all_writes_global());
  }
}

void test_bus_halt() {
  {   // Acknowledged at once, with the GX side.
    FakeAdrenoA8xxRig rig(a8xx_chip(Chip::A830));
    rig.gpu.on_write = [&](uint32_t reg, uint32_t, uint32_t, uint32_t value) {
      if (reg == g::kRbbmGbifHalt) rig.gpu.poke(g::kRbbmGbifHaltAck, value);
      if (reg == g::kGbifHalt) rig.gpu.poke(g::kGbifHaltAck, value == 0 ? 0 : (rig.gpu.peek(g::kGbifHaltAck) | value));
    };
    BusHaltReport report;
    {
      AdrenoA8xxAperture::Scope scope(rig.aperture);
      report = halt_bus(scope, rig.time, true);
    }
    CHECK(!report.any_timeout());
    const Writes expected = {{g::kRbbmGbifHalt, 1}, {g::kGbifHalt, 1}, {g::kGbifHalt, 2}, {g::kGbifHalt, 0}};
    CHECK(rig.gpu_writes() == expected);
    CHECK(rig.time.total_delay_us() == 0);
    CHECK(rig.all_writes_global());
  }
  {   // Without the GX side: RBBM_GBIF_HALT untouched.
    FakeAdrenoA8xxRig rig(a8xx_chip(Chip::A830));
    rig.gpu.poke(g::kGbifHaltAck, 3);
    BusHaltReport report;
    {
      AdrenoA8xxAperture::Scope scope(rig.aperture);
      report = halt_bus(scope, rig.time, false);
    }
    CHECK(!report.any_timeout());
    const Writes expected = {{g::kGbifHalt, 1}, {g::kGbifHalt, 2}, {g::kGbifHalt, 0}};
    CHECK(rig.gpu_writes() == expected);
  }
  {   // No acknowledgement ever: each poll spins its second and the sequence still ends with GBIF_HALT = 0.
    FakeAdrenoA8xxRig rig(a8xx_chip(Chip::A850));
    BusHaltReport report;
    {
      AdrenoA8xxAperture::Scope scope(rig.aperture);
      report = halt_bus(scope, rig.time, true);
    }
    CHECK(report.gx_timeout && report.client_timeout && report.arbiter_timeout);
    const Writes expected = {{g::kRbbmGbifHalt, 1}, {g::kGbifHalt, 1}, {g::kGbifHalt, 2}, {g::kGbifHalt, 0}};
    CHECK(rig.gpu_writes() == expected);
    CHECK(rig.time.total_delay_us() >= 3 * kHaltSpinUs);
  }
}

void test_perf_flush() {
  {
    FakeAdrenoA8xxRig rig(a8xx_chip(Chip::A840));
    rig.gpu.on_write = [&](uint32_t reg, uint32_t, uint32_t, uint32_t) {
      if (reg == g::kRbbmSlicePerfctrFlushHostCmd) rig.gpu.poke(g::kRbbmPerfctrFlushHostStatus, 1);
    };
    bool ok;
    {
      AdrenoA8xxAperture::Scope scope(rig.aperture);
      ok = flush_perfcounters(scope, rig.time);
    }
    CHECK(ok);
    const Writes expected = {{g::kRbbmPerfctrFlushHostCmd, 1}, {g::kRbbmSlicePerfctrFlushHostCmd, 1}};
    CHECK(rig.gpu_writes() == expected);
  }
  {
    FakeAdrenoA8xxRig rig(a8xx_chip(Chip::A840));
    bool ok;
    {
      AdrenoA8xxAperture::Scope scope(rig.aperture);
      ok = flush_perfcounters(scope, rig.time);
    }
    CHECK(!ok);
    CHECK(rig.time.total_delay_us() >= kPerfFlushTimeoutUs);
  }
}

void test_idle() {
  FakeAdrenoA8xxRig rig(a8xx_chip(Chip::A830));
  AdrenoA8xxIdleTest test(rig.aperture, rig.map);
  CHECK(test.idle());
  // CP_AHB_BUSY_CX_MASTER alone is ignored.
  rig.gpu.poke(g::kRbbmStatus, kRbbmStatusCpAhbBusyCxMaster);
  CHECK(test.idle());
  rig.gpu.poke(g::kRbbmStatus, kRbbmStatusCpAhbBusyCxMaster | (1u << 2));
  CHECK(!test.idle() && test.last_rbbm_status() == 0x5);
  rig.gpu.poke(g::kRbbmStatus, 0);
  rig.gpu.poke(g::kRbbmInt0Status, kRbbmIntHangDetect);
  CHECK(!test.idle() && test.last_interrupt_status() == kRbbmIntHangDetect);
  rig.gpu.poke(g::kRbbmInt0Status, 1u << 20);   // another pending interrupt does not make it busy
  CHECK(test.idle());
  rig.gmu_poke(g::kGpuGmuAoGpuCxBusyStatus, 1u << 23);
  CHECK(!test.idle() && test.last_gmu_busy());
  rig.gmu_poke(g::kGpuGmuAoGpuCxBusyStatus, 1u << 30);   // the slumber bit is not the idle test's
  CHECK(test.idle());
  // The reads use the global view even when the GPU model holds a busy value in a pipe copy.
  rig.gpu.poke(g::kRbbmStatus, 0xff, static_cast<uint32_t>(Pipe::Br));
  CHECK(test.idle());
}

void test_gx_status() {
  {
    FakeAdrenoA8xxRig rig(a8xx_chip(Chip::A830));
    CHECK(gx_is_on(rig.map, rig.chip));
    rig.gmu_poke(g::kGmuPwrClkStatus, 1);
    CHECK(!gx_is_on(rig.map, rig.chip));
    rig.gmu_poke(g::kGmuPwrClkStatus, 2);
    CHECK(!gx_is_on(rig.map, rig.chip));
    rig.gmu_poke(g::kGmuPwrClkStatus, 4);   // other bits do not matter
    CHECK(gx_is_on(rig.map, rig.chip));
    rig.cx_misc.poke(uint64_t{reg::cx_misc::kCxMiscGfxPwrClkStatus} * 4, 0x18);   // CX_MISC is not the A830's source
    CHECK(gx_is_on(rig.map, rig.chip));
  }
  for (const Chip which : {Chip::A845, Chip::A850}) {
    FakeAdrenoA8xxRig rig(a8xx_chip(which));
    rig.gmu_poke(g::kGmuPwrClkStatus, 3);   // not the A850 family's source
    CHECK(gx_is_on(rig.map, rig.chip));
    rig.cx_misc.poke(uint64_t{reg::cx_misc::kCxMiscGfxPwrClkStatus} * 4, 1u << 3);
    CHECK(!gx_is_on(rig.map, rig.chip));
    rig.cx_misc.poke(uint64_t{reg::cx_misc::kCxMiscGfxPwrClkStatus} * 4, 1u << 4);
    CHECK(!gx_is_on(rig.map, rig.chip));
    rig.cx_misc.poke(uint64_t{reg::cx_misc::kCxMiscGfxPwrClkStatus} * 4, 0x7);
    CHECK(gx_is_on(rig.map, rig.chip));
    FakeAdrenoA8xxRig without(a8xx_chip(which), false);
    CHECK(!gx_is_on(without.map, without.chip));   // cannot be read: never taken as on
  }
}

void test_counters() {
  FakeAdrenoA8xxRig rig(a8xx_chip(Chip::A840));
  // The high word moves between the reads: read again.
  rig.gmu_define(g::kGmuAlwaysOnCounterH).script({5, 6, 6});
  rig.gmu_define(g::kGmuAlwaysOnCounterL).script({0xffffffff, 0x10});
  CHECK(read_always_on(rig.map) == ((uint64_t{6} << 32) | 0x10));
  rig.gmu_poke(g::kGmuCxGmuPowerCounterXoclk0L, 0x1234);
  rig.gmu_poke(g::kGmuCxGmuPowerCounterXoclk0H, 2);
  CHECK(read_busy_cycles(rig.map) == ((uint64_t{2} << 32) | 0x1234));
  rig.gmu_poke(g::kGmuCxGmuPowerCounterXoclk1L, 77);
  CHECK(read_ifpc_count(rig.map) == 77);
  // A counter whose high word never settles is read a bounded number of times.
  rig.gmu_define(g::kGmuAlwaysOnCounterH).on_read([n = uint64_t{0}](uint64_t) mutable { return ++n; });
  (void)read_always_on(rig.map);
  CHECK(rig.gmu.read_count(FakeAdrenoA8xxRig::gmu_byte(g::kGmuAlwaysOnCounterH)) < 20);
  // The CP counter through the global view.
  rig.gpu.poke(g::kCpAlwaysOnCounter, 0xabc);
  rig.gpu.poke(g::kCpAlwaysOnCounter + 1, 9);
  rig.gpu.poke(g::kCpAlwaysOnCounter, 0x999, static_cast<uint32_t>(Pipe::Br));
  uint64_t cp;
  {
    AdrenoA8xxAperture::Scope scope(rig.aperture);
    scope.select(Pipe::Br);
    cp = read_cp_always_on(scope);
  }
  CHECK(cp == ((uint64_t{9} << 32) | 0xabc));
}

void test_fenced_writes() {
  {   // Landed at once.
    FakeAdrenoA8xxRig rig(a8xx_chip(Chip::A830));
    CHECK(fenced_write(rig.aperture, rig.map, rig.time, g::kCpRbWptr, 0x40, kFenceMaskWptr) == hardware::adreno_gmu::FencedWrite::Ok);
    CHECK(rig.gpu.writes_to(g::kCpRbWptr) == (std::vector<std::pair<uint32_t, uint32_t>>{{0x40, 0}}));
  }
  {   // Dropped once (mask bit 1, the preemption range): rewritten after 10 us; a 64-bit register low word first.
    FakeAdrenoA8xxRig rig(a8xx_chip(Chip::A830));
    rig.gmu_define(g::kGmuAhbFenceStatus).script({2, 0});
    CHECK(fenced_write64(rig.aperture, rig.map, rig.time, g::kCpContextSwitchSmmuInfo, 0x1'0000'2000ull, kFenceMaskPreemption) ==
          hardware::adreno_gmu::FencedWrite::Ok);
    const std::vector<drivertest::FakeAdrenoA8xxGpu::Access> writes = rig.gpu.register_writes();
    CHECK(writes.size() == 3 && writes[0].reg == g::kCpContextSwitchSmmuInfo && writes[1].reg == g::kCpContextSwitchSmmuInfo &&
          writes[2].reg == g::kCpContextSwitchSmmuInfo + 1 && writes[2].value == 1);
    CHECK(rig.all_writes_global());
  }
  {   // A drop bit that is not the caller's is ignored; a drop that never clears loses the write after two windows.
    FakeAdrenoA8xxRig rig(a8xx_chip(Chip::A830));
    rig.gmu_poke(g::kGmuAhbFenceStatus, 2);
    CHECK(fenced_write(rig.aperture, rig.map, rig.time, g::kCpRbWptr, 1, kFenceMaskWptr) == hardware::adreno_gmu::FencedWrite::Ok);
    rig.gmu_poke(g::kGmuAhbFenceStatus, 1);
    CHECK(fenced_write(rig.aperture, rig.map, rig.time, g::kCpRbWptr, 2, kFenceMaskWptr) == hardware::adreno_gmu::FencedWrite::Lost);
    CHECK(rig.time.total_delay_us() >= 2000);
  }
  {   // Another thread holding a pipe selection cannot redirect a fenced write: it waits for the aperture lock.
    FakeAdrenoA8xxRig rig(a8xx_chip(Chip::A830));
    for (int round = 0; round < 200; ++round) {
      std::thread other([&] {
        AdrenoA8xxAperture::Scope scope(rig.aperture);
        scope.select(Pipe::Bv);
        scope.write(g::kCpProtectCntlPipe, 1);
      });
      CHECK(fenced_write(rig.aperture, rig.map, rig.time, g::kCpRbWptr, static_cast<uint32_t>(round), kFenceMaskWptr) ==
            hardware::adreno_gmu::FencedWrite::Ok);
      other.join();
    }
    for (const auto& [value, pipe] : rig.gpu.writes_to(g::kCpRbWptr)) CHECK(pipe == 0);
    CHECK(rig.gpu.peek(g::kCpRbWptr) == 199);
  }
  CHECK(kAhbFenceRange == (0x80000000u | 0x32u << 18 | 0x8c0u));
}

struct FakeLlcc final : hardware::adreno_gmu::IAdrenoGmuLlcc {
  bool activate(hardware::adreno_gmu::LlcSlice slice, uint32_t* scid) override {
    *scid = slice == hardware::adreno_gmu::LlcSlice::Gpu ? 0x2b : 0x11;
    return slice != hardware::adreno_gmu::LlcSlice::GpuMv;
  }
  void deactivate(hardware::adreno_gmu::LlcSlice) override {}
};

void test_llcc() {
  // Section 7 "LLCC": CNTL1 = scid in bits 29:24, 23:18, 17:12, 11:6 and 5:0; CNTL0 = scid in 27:22, 21:16 and 15:10, plus bit 8.
  const uint32_t s = 0x2b;
  hardware::adreno_gmu::LlcScids scids;
  scids.gpu = static_cast<int32_t>(s);
  CHECK(hardware::adreno_gmu::llc_gbif_scache_cntl1(hardware::adreno_gmu::Generation::A8xx, scids) == (s << 24 | s << 18 | s << 12 | s << 6 | s));
  CHECK(hardware::adreno_gmu::llc_gbif_scache_cntl0(hardware::adreno_gmu::Generation::A8xx, s) == (s << 22 | s << 16 | s << 10 | 1u << 8));
  // Through the GMU unit's activation on an A8xx chip: the two registers in the global copy.
  FakeAdrenoA8xxRig rig(a8xx_chip(Chip::A830));
  FakeLlcc llcc;
  hardware::adreno_gmu::AdrenoGmuLlc llc;
  llc.bind(&llcc, *gmu_chip(rig.chip), hardware::adreno_gmu::PowerControl::Gmu, true);
  {
    AdrenoA8xxAperture::Scope scope(rig.aperture);   // the device holds the aperture while the GMU unit writes GPU registers
    (void)llc.activate(rig.map);
  }
  CHECK(rig.gpu.peek(g::kGbifScacheCntl1) == (s << 24 | s << 18 | s << 12 | s << 6 | s));
  CHECK(rig.gpu.peek(g::kGbifScacheCntl0) == (s << 22 | s << 16 | s << 10 | 1u << 8));
}

}  // namespace

int main() {
  test_hwcg_enable();
  test_hwcg_timeout();
  test_hwcg_disable();
  test_bus_halt();
  test_perf_flush();
  test_idle();
  test_gx_status();
  test_counters();
  test_fenced_writes();
  test_llcc();
  if (g_failed) {
    printf("AdrenoA8xxPowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxPowerTest: all passed\n");
  return 0;
}
