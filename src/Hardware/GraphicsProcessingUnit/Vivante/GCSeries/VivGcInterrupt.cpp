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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

namespace hardware::viv_gc {

namespace {
constexpr uint32_t kBltEventMask = 0x7FFFFFFFu;   // HI_BLT_INTR: bit 31 is ignored
}  // namespace

VivGcInterruptCause read_interrupt(driver::IRegisterSpace& registers, bool async_blt) {
  VivGcInterruptCause cause;
  const uint32_t acknowledge = registers.read32(reg::kHiIntrAcknowledge);
  if (acknowledge != 0xFFFFFFFFu) {
    cause.events = reg::kHiIntrAcknowledge_IntrVec.take(acknowledge);
    cause.mmu_exception = reg::kHiIntrAcknowledge_MmuException.take(acknowledge) != 0;
    cause.axi_error = reg::kHiIntrAcknowledge_AxiBusError.take(acknowledge) != 0;
  }
  if (async_blt) {
    const uint32_t blt = registers.read32(reg::kHiBltIntr);
    if (blt != 0xFFFFFFFFu) cause.blt_events = blt & kBltEventMask;
  }
  return cause;
}

const char* mmu_exception_name(uint32_t code) {
  switch (code) {
    case 0: return "none";
    case reg::kMmuExceptionSlaveNotPresent: return "slave (STLB) not present";
    case reg::kMmuExceptionPageNotPresent: return "page not present";
    case reg::kMmuExceptionWriteViolation: return "write violation";
    case reg::kMmuExceptionOutOfBound: return "out of bounds";
    case reg::kMmuExceptionReadSecurityViolation: return "read security violation";
    case reg::kMmuExceptionWriteSecurityViolation: return "write security violation";
    default: return "unknown exception";
  }
}

VivGcMmuFault decode_mmu_fault(driver::IRegisterSpace& registers, MmuVersion mmu, SecurityMode security) {
  VivGcMmuFault fault;
  if (mmu != MmuVersion::V2) return fault;
  const bool secure = security == SecurityMode::KernelSecure;
  fault.status = registers.read32(secure ? reg::kMmuv2SecStatus : reg::kMmuv2Status);
  if (fault.status == 0xFFFFFFFFu) {   // a dead device: nothing to decode
    fault.status = 0;
    return fault;
  }
  const uint32_t secure_address = (secure && fault.status != 0) ? registers.read32(reg::kMmuv2SecExceptionAddr) : 0;
  for (uint32_t client = 0; client < 4; ++client) {
    // Four 4-bit codes in both registers (section 14; the secure status is decoded with the same fields as MMUv2_STATUS).
    const uint8_t code = static_cast<uint8_t>((fault.status >> (4 * client)) & 0xFu);
    fault.codes[client] = code;
    if (code == 0) continue;
    fault.addresses[client] = secure ? secure_address : registers.read32(reg::kMmuv2ExceptionAddr.at(client));
  }
  return fault;
}

VivGcAxiError decode_axi_error(driver::IRegisterSpace& registers) {
  VivGcAxiError error;
  error.status = registers.read32(reg::kHiAxiStatus);
  error.write_id = static_cast<uint8_t>(reg::kHiAxiStatus_WrErrId.take(error.status));
  error.read_id = static_cast<uint8_t>(reg::kHiAxiStatus_RdErrId.take(error.status));
  error.write_error = reg::kHiAxiStatus_DetWrErr.take(error.status) != 0;
  error.read_error = reg::kHiAxiStatus_DetRdErr.take(error.status) != 0;
  return error;
}

}  // namespace hardware::viv_gc
