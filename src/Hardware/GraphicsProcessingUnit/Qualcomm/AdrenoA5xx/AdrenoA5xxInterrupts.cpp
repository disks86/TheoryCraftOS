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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsFault.hpp"

namespace hardware::adreno_a5xx {

using driver::IRegisterSpace;

AhbError decode_ahb_error(uint32_t value) {
  AhbError e;
  e.register_offset = (value & 0xFFFFF) >> 2;
  e.port = static_cast<uint8_t>((value >> 20) & 0x3);
  e.source = static_cast<uint8_t>((value >> 24) & 0xF);
  e.write = (value & (1u << 28)) != 0;
  return e;
}

CpAhbFault decode_cp_ahb_fault(uint32_t value) {
  CpAhbFault f;
  f.address = value & 0xFFFFF;
  f.access = static_cast<uint8_t>((value >> 24) & 0xF);
  f.valid = (value & (1u << 31)) != 0;
  return f;
}

const char* cp_ahb_access_name(uint8_t access) {
  switch (access) {
    case 2: return "timestamp low";
    case 3: return "timestamp high";
    case 4: return "PFP read";
    case 5: return "PFP write";
    case 8: return "ME read";
    case 9: return "ME write";
    case 12: return "crash-dump read";
    case 13: return "crash-dump write";
    default: return "unknown";
  }
}

ProtectStatus decode_protect_status(uint32_t value) {
  ProtectStatus p;
  p.register_offset = (value & 0xFFFFF) >> 2;
  p.write = (value & (1u << 24)) != 0;
  return p;
}

namespace {

uint32_t r(IRegisterSpace& gpu, uint32_t offset) { return gpu.read32(reg::byte(offset)); }
void w(IRegisterSpace& gpu, uint32_t offset, uint32_t value) { gpu.write32(reg::byte(offset), value); }

void read_cp_error(IRegisterSpace& gpu, CpErrorReport& cp) {
  cp.status = r(gpu, reg::kCpInterruptStatus);
  if (cp.status & cp_status::kOpcodeError)
    cp.bad_opcode = adreno_cs::read_faulting_opcode(gpu, adreno_cs::Generation::A5xx, reg::kCpPfpStatAddr, reg::kCpPfpStatData);
  if (cp.status & cp_status::kHwFaultError) cp.hw_fault = r(gpu, reg::kCpHwFault);
  if (cp.status & cp_status::kRegisterProtectionError) cp.protect = decode_protect_status(r(gpu, reg::kCpProtectStatus));
  if (cp.status & cp_status::kAhbError) cp.ahb = decode_cp_ahb_fault(r(gpu, reg::kCpAhbFault));
}

}  // namespace

InterruptReport handle_interrupt(IRegisterSpace& gpu, bool suppress_errors) {
  InterruptReport report;
  // Step 1: clear at once, but not the AHB error, which must be cleared at its source first (or it storms).
  const uint32_t status = r(gpu, reg::kRbbmInt0Status);
  report.status = status;
  if (status == 0) return report;
  w(gpu, reg::kRbbmIntClearCmd, status & ~irq::kRbbmAhbError);
  uint32_t handle = status;
  if (suppress_errors) {
    w(gpu, reg::kRbbmInt0Mask, irq::kSuppressedErrors);
    handle &= irq::kSuppressedErrors;
  }
  report.handled = handle;

  // Step 2: RBBM errors.
  if (handle & irq::kRbbmErrors) {
    report.rbbm_errors = handle & irq::kRbbmErrors;
    if (handle & irq::kRbbmAhbError) {
      report.ahb = decode_ahb_error(r(gpu, reg::kRbbmAhbErrorStatus));
      w(gpu, reg::kRbbmAhbCmd, kAhbCmdClearError);
      w(gpu, reg::kRbbmIntClearCmd, irq::kRbbmAhbError);
    }
    if (handle & irq::kRbbmMeMsTimeout) report.me_split = r(gpu, reg::kRbbmAhbMeSplitStatus);
    if (handle & irq::kRbbmPfpMsTimeout) report.pfp_split = r(gpu, reg::kRbbmAhbPfpSplitStatus);
    if (handle & irq::kRbbmEtsMsTimeout) report.ets_split = r(gpu, reg::kRbbmAhbEtsSplitStatus);
    if (handle & irq::kRbbmAtbBusOverflow) {
      report.atb_bus_overflow = true;
      report.rbbm_errors |= irq::kRbbmAtbBusOverflow;
    }
  }
  // Step 3: CP errors.
  if (handle & irq::kCpHwError) {
    report.cp_error = true;
    read_cp_error(gpu, report.cp);
  }
  // Step 4: hang detection, unless the GPU is only stalled on an SMMU fault (the IOMMU fault handler reports that).
  if (handle & irq::kMiscHangDetect) {
    if (r(gpu, reg::kRbbmStatus3) & kRbbmStatus3SmmuStall) {
      report.smmu_stalled = true;
    } else {
      report.hang = true;
      HangSnapshot& s = report.snapshot;
      s.rbbm_status = r(gpu, reg::kRbbmStatus);
      s.rptr = r(gpu, reg::kCpRbRptr);
      s.wptr = r(gpu, reg::kCpRbWptr);
      s.ib1_base = gpu.read64_split(reg::byte(reg::kCpIb1Base));
      s.ib1_size = r(gpu, reg::kCpIb1Bufsz);
      s.ib2_base = gpu.read64_split(reg::byte(reg::kCpIb2Base));
      s.ib2_size = r(gpu, reg::kCpIb2Bufsz);
    }
  }
  // Step 5.
  if (handle & irq::kUcheOobAccess) {
    report.uche_oob = true;
    report.uche_trap_address = gpu.read64_split(reg::byte(reg::kUcheTrapLog));
  }
  if (handle & irq::kGpmuVoltageDroop) report.voltage_droop = true;
  // Steps 6 and 7.
  report.fence = (handle & irq::kCpCacheFlushTs) != 0;
  report.preemption_done = (handle & irq::kCpSw) != 0;
  return report;
}

}  // namespace hardware::adreno_a5xx
