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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxHwInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxTables.hpp"

namespace hardware::adreno_a7xx {
namespace {

using adreno_gmu::AdrenoGmuRegisterMap;

// The A702 values of step 12 (the A610 family's, AdrenoA6xx.md 7.2 steps 13 to 17).
constexpr uint32_t kA702UcheFilterCntl = 0x804, kA702UcheCacheWays = 0x4, kA702RoqThresholds2 = 0x00800060, kA702RoqThresholds1 = 0x40201b16,
                   kA702MemPoolSize = 64, kA702MemPoolDbgAddr = 63, kA702PcDbgEcoCntl = 0xc000;
constexpr uint32_t kA702ChickenDbg = 1u << 24;
constexpr uint32_t kA7xxCacheWays = 1u << 23;
constexpr uint32_t kUcheGbifGxConfigValue = 0x010240e0;
constexpr uint32_t kUcheClientPfValue = (1u << 7) | 1;
constexpr uint32_t kCxBusyMask = 0xff000000;
constexpr uint32_t kPowerCounterSelect1Ifpc = 4;
constexpr uint32_t kPowerCounterSelect0Busy = 0x20;
constexpr uint32_t kUcheCmdqConfigValue = 0x0006690e;
constexpr uint32_t kRbCmpDbgEcoA750 = 1u << 19, kRbCmpDbgEcoA7xx = 1u << 11;
constexpr uint32_t kTpl1DbgEcoCntl1A750 = 0x000c0700;
static_assert(reg::gpu::kTpl1BicubicWeightsTableCount == sizeof(kBicubicWeights) / sizeof(kBicubicWeights[0]));

// The A6xx 64-bit addressing selects, in the order AdrenoA6xx.md 7.2 step 5 lists them.
constexpr uint32_t kA6xxAddrModeRegisters[] = {
    reg::a6xx::kCpAddrModeCntl,  reg::a6xx::kVscAddrModeCntl, reg::a6xx::kGrasAddrModeCntl, reg::a6xx::kRbAddrModeCntl,
    reg::a6xx::kPcAddrModeCntl,  reg::a6xx::kHlsqAddrModeCntl, reg::a6xx::kVfdAddrModeCntl, reg::a6xx::kVpcAddrModeCntl,
    reg::a6xx::kUcheAddrModeCntl, reg::a6xx::kSpAddrModeCntl, reg::a6xx::kTpl1AddrModeCntl, reg::a6xx::kRbbmSecvidTsbAddrModeCntl};

ArrayView<const tables::ProtectSlot> protect_table(const ChipConfig& chip) {
  if (!has_bv_pipe(chip)) return ArrayView<const tables::ProtectSlot>(tables::kA702Protect, tables::kA702ProtectCount);
  return ArrayView<const tables::ProtectSlot>(tables::kA7xxProtect, tables::kA7xxProtectCount);
}

void gpu_rmw(AdrenoGmuRegisterMap& map, uint32_t reg, uint32_t set_bits) { map.gpu_write(reg, map.gpu_read(reg) | set_bits); }

}  // namespace

const char* hw_init_status_name(HwInitStatus status) {
  switch (status) {
    case HwInitStatus::Ok: return "ok";
    case HwInitStatus::BadInput: return "bad input";
  }
  return "unknown";
}

bool uche_gmem_range(const ChipConfig& chip, uint64_t* min, uint64_t* max) {
  if (chip.uche_gmem_base == 0 || chip.gmem_bytes == 0) return false;
  if (min) *min = chip.uche_gmem_base;
  if (max) *max = chip.uche_gmem_base + chip.gmem_bytes - 1;
  return true;
}

uint32_t program_protect(AdrenoGmuRegisterMap& map, const ChipConfig& chip) {
  using namespace reg::gpu;
  map.gpu_write(kCpProtectCntl, kCpProtectCntlValue);
  uint32_t written = 0;
  for (const tables::ProtectSlot& slot : protect_table(chip)) {
    if (slot.slot >= kCpProtectSlots) [[unlikely]] continue;   // generated tables never hold one (generate_tables.py asserts it)
    map.gpu_write(kCpProtect + slot.slot, slot.value);
    ++written;
  }
  return written;
}

HwInitReport run_hw_init(AdrenoGmuRegisterMap& map, const HwInitInput& input, driver::ITimeSource& time) {
  using namespace reg::gpu;
  HwInitReport report;
  if (!input.chip || !input.gmu_chip) [[unlikely]] return report;
  const ChipConfig& chip = *input.chip;
  const bool a702 = !has_bv_pipe(chip);

  // Steps 1-5: release the bus halts (each read back so the write has landed), clear the secure TSB.
  map.gpu_write(kGbifHalt, 0);
  (void)map.gpu_read(kGbifHalt);
  map.gpu_write(kRbbmGbifHalt, 0);
  (void)map.gpu_read(kRbbmGbifHalt);
  map.gpu_write(kRbbmSecvidTsbCntl, 0);
  map.gpu_write64(kRbbmSecvidTsbTrustedBase, 0);
  map.gpu_write(kRbbmSecvidTsbTrustedSize, 0);
  // A702: 64-bit addressing in every block.
  if (a702)
    for (const uint32_t r : kA6xxAddrModeRegisters) map.gpu_write(r, 1);

  // Step 6.
  report.clock_gating = adreno_gmu::set_clock_gating(map, *input.gmu_chip, time, true);

  // Step 7 (A702: the GBIF QSB values here, then QoS 3), step 8 (not on the A702).
  if (a702) {
    map.gpu_write(kGbifQsbSide0, kGbifQsbSide);
    map.gpu_write(kGbifQsbSide1, kGbifQsbSide);
    map.gpu_write(kGbifQsbSide2, kGbifQsbSide);
    map.gpu_write(kGbifQsbSide3, kGbifQsbSide);
    map.gpu_write(kRbbmGbifClientQosCntl, kGbifQosA702);
  } else {
    map.gpu_write(kRbbmGbifClientQosCntl, kGbifQosA7xx);
    map.gpu_write(kUcheGbifGxConfig, kUcheGbifGxConfigValue);
  }

  // Step 9.
  map.gpu_write(kRbbmPerfctrGpuBusyMasked, 0xffffffff);

  // Step 10 (A702: UCHE_WRITE_RANGE_MAX first, as the A6xx sequence writes it).
  if (a702) map.gpu_write64(reg::a6xx::kUcheWriteRangeMax, kA6xxUcheWriteRangeMax);
  map.gpu_write64(reg::gpu::kUcheTrapBase, kUcheTrapAddress);
  map.gpu_write64(kUcheWriteThruBase, kUcheTrapAddress);

  // Step 11.
  uint64_t gmem_min = 0, gmem_max = 0;
  if (uche_gmem_range(chip, &gmem_min, &gmem_max)) {
    map.gpu_write64(kUcheGmemRangeMin, gmem_min);
    map.gpu_write64(kUcheGmemRangeMax, gmem_max);
  }

  // Step 12.
  if (a702) {
    map.gpu_write(kUcheFilterCntl, kA702UcheFilterCntl);
    map.gpu_write(kUcheCacheWays, kA702UcheCacheWays);
    map.gpu_write(reg::a6xx::kCpRoqThresholds2, kA702RoqThresholds2);
    map.gpu_write(reg::a6xx::kCpRoqThresholds1, kA702RoqThresholds1);
    map.gpu_write(reg::a6xx::kCpMemPoolSize, kA702MemPoolSize);
    map.gpu_write(kCpMemPoolDbgAddr, kA702MemPoolDbgAddr);
    map.gpu_write(kPcDbgEcoCntl, kA702PcDbgEcoCntl);
  } else {
    map.gpu_write(kUcheCacheWays, kA7xxCacheWays);
  }

  // Steps 13-16 (15 not on the A702).
  map.gpu_write(kCpAhbCntl, 1);
  map.gpu_write(kRbbmPerfctrCntl, 1);
  if (!a702) map.gmu_write(reg::gmu::kGmuCxGmuPowerCounterSelect1, kPowerCounterSelect1Ifpc);
  map.gpu_write(kCpPerfctrCpSel, 0);   // PERF_CP_ALWAYS_COUNT on counter 0

  // Step 17.
  program_ubwc(map, chip, input.ubwc);

  // Steps 18-20.
  map.gpu_write(kRbbmInterfaceHangIntCntl, a702 ? kHangIntA702 : kHangIntA7xx);
  map.gpu_write(kUcheClientPf, kUcheClientPfValue);
  if (chip.chip == Chip::X185)
    for (uint32_t i = 0; i < kTpl1BicubicWeightsTableCount; ++i) map.gpu_write(kTpl1BicubicWeightsTable + i * kTpl1BicubicWeightsTableStride, kBicubicWeights[i]);

  // Steps 21-23 (the A702 through its GMU-wrapper window).
  map.gmu_write(reg::gmu::kGpuGmuAoGpuCxBusyMask, kCxBusyMask);
  (void)map.gmu_update(reg::gmu::kGmuCxGmuPowerCounterSelect0, 0xff, kPowerCounterSelect0Busy);
  map.gmu_write(reg::gmu::kGmuCxGmuPowerCounterEnable, 1);

  // Step 24.
  report.protect_slots = program_protect(map, chip);

  // Steps 25-29.
  if (a702) {
    map.gpu_write(kCpChickenDbg, kA702ChickenDbg);
    map.gpu_write(kCpAprivCntl, kCpAprivA6xx);
  } else {
    map.gpu_write(kUcheCmdqConfig, kUcheCmdqConfigValue);
    map.gpu_write(kCpAprivCntl, kCpAprivA7xx);
    map.gpu_write(kCpBvAprivCntl, kCpAprivBvLpac);
    map.gpu_write(kCpLpacAprivCntl, kCpAprivBvLpac);
    if (is_a750(chip)) {
      gpu_rmw(map, kRbCmpDbgEcoCntl, kRbCmpDbgEcoA750);
      map.gpu_write(kTpl1DbgEcoCntl1, kTpl1DbgEcoCntl1A750);
    } else {
      gpu_rmw(map, kRbCmpDbgEcoCntl, kRbCmpDbgEcoA7xx);
    }
  }

  // Step 30.
  map.gpu_write(kRbbmInt0Mask, interrupt_mask(chip));

  // Step 31: a failure is only reported.
  if (input.secure && input.secure->present()) {
    report.aperture_requested = true;
    report.aperture = input.secure->set_gpu_aperture(0);
  }
  report.status = HwInitStatus::Ok;
  return report;
}

}  // namespace hardware::adreno_a7xx
