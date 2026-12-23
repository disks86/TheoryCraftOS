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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuNmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace hardware::adreno_gmu {

using namespace reg::gmu;

NmiResult send_gmu_nmi(AdrenoGmuRegisterMap& map, driver::ITimeSource& time, bool cm3_fault_seen, bool force) {
  if (!force) {
    if (cm3_fault_seen) return NmiResult::SkippedFault;
    if (map.gmu_read(kGmuCm3FwInitResult) & kFwInitResetActive) return NmiResult::SkippedActive;
  }
  map.gmu_write(kGmuGmu2hostIntrMask, 0xffffffffu);
  device_write_barrier();
  (void)map.gmu_update(kGmuCm3Cfg, kCm3CfgNmi, kCm3CfgNmi);
  device_write_barrier();
  time.delay_us(kNmiWaitUs);
  return NmiResult::Sent;
}

CooperativeResetReport cooperative_reset(AdrenoGmuRegisterMap& map, const ChipInfo& chip, PowerControl power, driver::ITimeSource& time) {
  CooperativeResetReport report;
  if (generation(chip) != Generation::A6xx || (power != PowerControl::Gmu && power != PowerControl::LegacyGmu)) [[unlikely]] {
    report.supported = false;
    return report;
  }
  map.gmu_write(kGmuCxGmuWdogCtrl, 0);
  map.gmu_write(kGmuHost2gmuIntrSet, kHost2GmuCooperativeReset);
  report.snapshot_ready = map.gmu_poll(kGmuCm3FwInitResult, kFwInitSnapshotReady, kFwInitSnapshotReady, time, kCooperativeResetTimeoutUs,
                                       kCooperativeResetPollUs, &report.init_result);
  if (!report.snapshot_ready) {
    report.nmi_sent = send_gmu_nmi(map, time, false, true) == NmiResult::Sent;
    report.init_result = map.gmu_read(kGmuCm3FwInitResult);
    report.snapshot_ready = (report.init_result & kFwInitSnapshotReady) != 0;
  }
  return report;
}

}  // namespace hardware::adreno_gmu
