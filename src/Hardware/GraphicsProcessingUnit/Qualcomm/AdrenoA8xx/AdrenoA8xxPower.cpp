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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPower.hpp"

namespace hardware::adreno_a8xx {
namespace {

using namespace reg::gpu;

constexpr uint32_t kCxBusyIgnoringAhb = 1u << 23;   // GPU_GMU_AO_GPU_CX_BUSY_STATUS.GPUBUSYIGNAHB

bool poll_gpu(AdrenoA8xxAperture::Scope& scope, uint32_t reg, uint32_t mask, uint32_t expected, driver::ITimeSource& time, uint64_t timeout_us,
              uint64_t interval_us) {
  return scope.space().poll32(uint64_t{reg} * 4, mask, expected, time, timeout_us, interval_us);
}

// High, low, high until the two high reads agree. Bounded: a counter that keeps changing its high word (a dead GPU reading garbage) is read at most
// a few times, then the last pair is used.
template <typename Read>
uint64_t read_split(Read&& read, uint32_t low, uint32_t high) {
  uint32_t hi = read(high), lo = 0;
  for (uint32_t tries = 0; tries < 4; ++tries) {
    lo = read(low);
    const uint32_t again = read(high);
    if (again == hi) break;
    hi = again;
  }
  return (uint64_t{hi} << 32) | lo;
}

}  // namespace

HwcgResult set_hwcg(AdrenoA8xxAperture::Scope& scope, adreno_gmu::AdrenoGmuRegisterMap& gmu, const ChipInfo& chip, driver::ITimeSource& time,
                    bool on) {
  scope.clear();
  // 1. The keep-on hysteresis of the A830 and the x285 family (5 to 8 cycles), only when enabling.
  if (on && writes_cgc_0_pc(chip)) scope.write(kRbbmCgc0Pc, kCgc0PcValue);
  // 2. The GMU always-on block's clock gating.
  gmu.gmu_write(kGpuGmuAoGmuCgcModeCntl, on ? kGmuCgcModeA8xx : 0);
  gmu.gmu_write(kGpuGmuAoGmuCgcDelayCntl, on ? kGmuCgcDelayOn : 0);
  gmu.gmu_write(kGpuGmuAoGmuCgcHystCntl, on ? kGmuCgcHystOn : 0);
  // 3. The global load: the hardware loads its own per-block values.
  scope.write(kRbbmClockCntlGlobal, 1);
  scope.write(kRbbmCgcGlobalLoadCmd, on ? 1u : 0u);
  if (on) {
    // 4. The P2S handshake.
    scope.write(kRbbmCgcP2sTrigCmd, 1);
    if (!poll_gpu(scope, kRbbmCgcP2sStatus, kP2sTxDone, kP2sTxDone, time, kP2sTimeoutUs, kP2sIntervalUs)) [[unlikely]] return HwcgResult::P2sTimeout;
    scope.write(kRbbmClockCntlGlobal, 0);
    return HwcgResult::Done;
  }
  // 5. Disabling: GBIF_CX_CONFIG bit 0 (mainline).
  const uint32_t config = scope.read(kGbifCxConfig);
  scope.write(kGbifCxConfig, config & ~kGbifCxConfigHwcgBit);
  return HwcgResult::Done;
}

BusHaltReport halt_bus(AdrenoA8xxAperture::Scope& scope, driver::ITimeSource& time, bool include_gx) {
  BusHaltReport report;
  scope.clear();
  if (include_gx) {
    scope.write(kRbbmGbifHalt, 1);
    report.gx_timeout = !poll_gpu(scope, kRbbmGbifHaltAck, 1, 1, time, kHaltSpinUs, kHaltIntervalUs);
  }
  scope.write(kGbifHalt, 1);
  report.client_timeout = !poll_gpu(scope, kGbifHaltAck, 1, 1, time, kHaltSpinUs, kHaltIntervalUs);
  scope.write(kGbifHalt, 2);
  report.arbiter_timeout = !poll_gpu(scope, kGbifHaltAck, 2, 2, time, kHaltSpinUs, kHaltIntervalUs);
  scope.write(kGbifHalt, 0);
  return report;
}

bool flush_perfcounters(AdrenoA8xxAperture::Scope& scope, driver::ITimeSource& time) {
  scope.clear();
  scope.write(kRbbmPerfctrFlushHostCmd, 1);
  scope.write(kRbbmSlicePerfctrFlushHostCmd, 1);
  return poll_gpu(scope, kRbbmPerfctrFlushHostStatus, 1, 1, time, kPerfFlushTimeoutUs, kPerfFlushIntervalUs);
}

bool AdrenoA8xxIdleTest::idle() {
  gmu_busy_ = (gmu_.gmu_read(kGpuGmuAoGpuCxBusyStatus) & kCxBusyIgnoringAhb) != 0;
  {
    AdrenoA8xxAperture::Scope scope(aperture_);
    scope.clear();
    status_ = scope.read(kRbbmStatus);
    interrupts_ = scope.read(kRbbmInt0Status);
  }
  const bool rbbm_idle = (status_ & ~kRbbmStatusCpAhbBusyCxMaster) == 0;
  const bool no_hang = (interrupts_ & kRbbmIntHangDetect) == 0;
  return !gmu_busy_ & rbbm_idle & no_hang;
}

bool gx_is_on(adreno_gmu::AdrenoGmuRegisterMap& gmu, const ChipInfo& chip) {
  if (is_a850_family(chip)) {
    // Reports correctly even with the GMU MX domain off. Without `cx_mem` the GX state cannot be read: taken as off, so that no GX register is
    // touched on its strength.
    if (!gmu.has_cx_misc()) [[unlikely]] return false;
    const uint32_t off = reg::cx_misc::kCxMiscGfxPwrClkStatus_GxGdscPowerOff.mask() | reg::cx_misc::kCxMiscGfxPwrClkStatus_GxClkOff.mask();
    return (gmu.cx_misc_read(reg::cx_misc::kCxMiscGfxPwrClkStatus) & off) == 0;
  }
  const uint32_t off = kGmuPwrClkStatus_GxHmGdscPowerOff.mask() | kGmuPwrClkStatus_GxHmClkOff.mask();
  return (gmu.gmu_read(kGmuPwrClkStatus) & off) == 0;
}

uint64_t read_always_on(adreno_gmu::AdrenoGmuRegisterMap& gmu) {
  return read_split([&](uint32_t reg) { return gmu.gmu_read(reg); }, kGmuAlwaysOnCounterL, kGmuAlwaysOnCounterH);
}

uint64_t read_cp_always_on(AdrenoA8xxAperture::Scope& scope) {
  scope.clear();
  return read_split([&](uint32_t reg) { return scope.read(reg); }, kCpAlwaysOnCounter, kCpAlwaysOnCounter + 1);
}

uint64_t read_busy_cycles(adreno_gmu::AdrenoGmuRegisterMap& gmu) {
  return read_split([&](uint32_t reg) { return gmu.gmu_read(reg); }, kGmuCxGmuPowerCounterXoclk0L, kGmuCxGmuPowerCounterXoclk0H);
}

uint64_t read_ifpc_count(adreno_gmu::AdrenoGmuRegisterMap& gmu) {
  return read_split([&](uint32_t reg) { return gmu.gmu_read(reg); }, kGmuCxGmuPowerCounterXoclk1L, kGmuCxGmuPowerCounterXoclk1H);
}

adreno_gmu::FencedWrite fenced_write(AdrenoA8xxAperture& aperture, adreno_gmu::AdrenoGmuRegisterMap& gmu, driver::ITimeSource& time, uint32_t reg,
                                     uint32_t value, uint32_t mask) {
  AdrenoA8xxAperture::Scope scope(aperture);
  scope.clear();
  return adreno_gmu::fenced_write(gmu, adreno_gmu::PowerControl::Gmu, time, reg, value, mask);
}

adreno_gmu::FencedWrite fenced_write64(AdrenoA8xxAperture& aperture, adreno_gmu::AdrenoGmuRegisterMap& gmu, driver::ITimeSource& time, uint32_t reg,
                                       uint64_t value, uint32_t mask) {
  AdrenoA8xxAperture::Scope scope(aperture);
  scope.clear();
  return adreno_gmu::fenced_write64(gmu, adreno_gmu::PowerControl::Gmu, time, reg, value, mask);
}

}  // namespace hardware::adreno_a8xx
