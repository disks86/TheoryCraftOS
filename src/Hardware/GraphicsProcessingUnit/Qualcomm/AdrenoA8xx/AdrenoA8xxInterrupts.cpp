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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"

namespace hardware::adreno_a8xx {

using namespace reg::gpu;

bool AdrenoA8xxInterrupts::on_interrupt() {
  driver::IRegisterSpace& gpu = aperture_.unbanked();
  const uint32_t status = gpu.read32(uint64_t{kRbbmInt0Status} * 4);
  if (status == 0 || status == 0xffffffffu) return false;
  // Step 1.
  gpu.write32(uint64_t{kRbbmIntClearCmd} * 4, status);
  // Step 2, the part that must not wait for the thread: a stalled SMMU fault is the fault handler's; otherwise keep GX up for the hang report.
  if (status & rbbm_int::kHangDetect) {
    const bool stalled = (gpu.read32(uint64_t{kRbbmMiscStatus} * 4) & kRbbmMiscStatus_SmmuStalledOnFault.mask()) != 0;
    if (stalled) {
      __atomic_store_n(&stalled_, 1u, __ATOMIC_RELEASE);
    } else {
      gmu_.gmu_write(kGmuGmuPwrColKeepalive, 1);
      __atomic_store_n(&hangs_, 1u, __ATOMIC_RELEASE);
    }
  }
  __atomic_fetch_or(&pending_, status, __ATOMIC_ACQ_REL);
  __atomic_add_fetch(&count_, 1, __ATOMIC_RELAXED);
  return true;
}

void AdrenoA8xxInterrupts::cp_hw_error(AdrenoA8xxAperture::Scope& scope, InterruptReport& report) {
  scope.clear();
  report.cp_global_status = scope.read(kCpInterruptStatusGlobal);
  // Bits 6:0 HWFAULT and 22:16 SWFAULT, BR first (section 5): bit n is pipe id n + 1.
  for (uint32_t index = 0; index < kPipeCount - 1; ++index) {
    const bool hw = ((report.cp_global_status >> index) & 1u) != 0;
    const bool sw = ((report.cp_global_status >> (16 + index)) & 1u) != 0;
    if (!hw && !sw) continue;
    const Pipe pipe = static_cast<Pipe>(index + 1);
    PipeFault& fault = report.pipes[index + 1];
    scope.select_for_read(pipe);
    if (hw) {
      fault.hw_fault = true;
      fault.hw_status = scope.read(kCpHwFaultStatusPipe);
      fault.hw = decode_hw_fault(fault.hw_status);
    }
    if (sw) {
      fault.sw_fault = true;
      fault.sw_status = scope.read(kCpInterruptStatusPipe);
      if (fault.sw_status & kPipeOpcodeError) {
        fault.has_opcode = true;
        fault.sqe_pc = read_sqe_pc(scope);
      }
      if (fault.sw_status & kPipeRegisterProtectionError) {
        fault.has_protect = true;
        fault.protect_status = scope.read(kCpProtectStatusPipe);
        fault.protect = decode_protect_fault(fault.protect_status);
      }
    }
  }
  // No further interrupt until hw_init restores both masks.
  scope.clear();
  scope.write(kCpInterruptStatusMaskGlobal, 0);
  scope.write(kRbbmInt0Mask, 0);
}

InterruptReport AdrenoA8xxInterrupts::service() {
  InterruptReport report;
  report.status = __atomic_exchange_n(&pending_, 0u, __ATOMIC_ACQ_REL);
  const bool hang = __atomic_exchange_n(&hangs_, 0u, __ATOMIC_ACQ_REL) != 0;
  const bool stalled = __atomic_exchange_n(&stalled_, 0u, __ATOMIC_ACQ_REL) != 0;
  // The fast routine sets the hang flags before it ORs in the status bit, so a flag may be taken one service() before its bit: the flags decide.
  if (report.status == 0 && !hang && !stalled) return report;

  AdrenoA8xxAperture::Scope scope(aperture_);
  // 2. A hang: the ring and IB state for the report, then recovery.
  report.smmu_stalled_hang = stalled;
  report.hang = hang;
  if (hang) read_hang_state(scope, &report.hang_state);
  // 3.
  if (report.status & rbbm_int::kCpAhbError) {
    scope.clear();
    report.ahb_error = true;
    report.ahb_error_details[0] = scope.read(kCpRlErrorDetails0);
    report.ahb_error_details[1] = scope.read(kCpRlErrorDetails1);
  }
  // 4.
  if (report.status & rbbm_int::kCpHwError) {
    report.cp_hw_error = true;
    cp_hw_error(scope, report);
  }
  // 5.
  report.reported = report.status & rbbm_int::kReportOnly;
  // 6.
  if (report.status & rbbm_int::kSwFuseViolation) {
    scope.clear();
    report.sw_fuse = true;
    report.sw_fuse_status = scope.read(kRbbmSwFuseIntStatus);
    scope.write(kRbbmSwFuseIntMask, 0);
  }
  // 7, 8.
  report.retire = (report.status & rbbm_int::kCpCacheFlushTs) != 0;
  report.preemption_done = (report.status & rbbm_int::kCpSw) != 0;
  const bool fuse_recovery = report.sw_fuse && (report.sw_fuse_status & (kSwFuseRaytracing | kSwFuseLpac)) != 0;
  report.recovery = report.hang | report.cp_hw_error | fuse_recovery;
  return report;
}

}  // namespace hardware::adreno_a8xx
