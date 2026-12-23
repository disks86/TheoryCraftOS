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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuAccess.hpp"

namespace hardware::adreno_a7xx {
namespace {

// Section 14.3: UCHE_CLIENT_PF & 0x7f for ID 3 (BR clients 0-7, BV clients 8-15) and for ID 8 (LPAC: 1 SP, 4 HLSQ, 7 TP).
constexpr const char* kUcheClients[16] = {"BR_VFD", "BR_SP", "BR_VSC", "BR_VPC", "BR_HLSQ", "BR_PC", "BR_LRZ", "BR_TP",
                                          "BV_VFD", "BV_SP", "BV_VSC", "BV_VPC", "BV_HLSQ", "BV_PC", "BV_LRZ", "BV_TP"};

const char* lpac_client(uint32_t index) {
  switch (index) {
    case 1: return "LPAC_SP";
    case 4: return "LPAC_HLSQ";
    case 7: return "LPAC_TP";
    default: return nullptr;
  }
}

}  // namespace

uint32_t interrupt_mask(const ChipConfig& chip) { return has_bv_pipe(chip) ? kA7xxInterruptMask : kA6xxInterruptMask; }

CpError decode_cp_error(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip) {
  using namespace reg::gpu;
  CpError e;
  e.status = map.gpu_read(kCpInterruptStatus);
  e.opcode = (e.status & kCpErrOpcode) != 0;
  e.ucode = (e.status & kCpErrUcode) != 0;
  e.hw_fault = (e.status & kCpErrHwFault) != 0;
  e.protection = (e.status & kCpErrRegisterProtection) != 0;
  e.vsd_parity = (e.status & kCpErrVsdParity) != 0;
  e.illegal_instruction = (e.status & kCpErrIllegalInstruction) != 0;
  e.ahb = !has_bv_pipe(chip) && (e.status & kCpErrAhb) != 0;
  if (e.opcode) {
    map.gpu_write(kCpSqeStatAddr, 1);
    e.opcode_value = map.gpu_read(kCpSqeStatData);
  }
  if (e.hw_fault) e.hw_fault_value = map.gpu_read(kCpHwFault);
  if (e.protection) {
    const uint32_t status = map.gpu_read(kCpProtectStatus);
    e.protected_register = kCpProtectStatus_Addr.take(status);
    e.protected_read = kCpProtectStatus_Read.take(status) != 0;
  }
  return e;
}

FaultClient fault_client(uint32_t fsynr1, uint32_t uche_client_pf) {
  FaultClient c;
  const uint32_t id = fsynr1 & 0xff;
  const uint32_t index = uche_client_pf & 0x7f;
  switch (id) {
    case 0: c.block = FaultBlock::Cp; c.block_name = "CP"; break;
    case 1:
    case 2: c.block = FaultBlock::Uche; c.block_name = "UCHE"; break;
    case 3:
      c.block = FaultBlock::Uche;
      c.block_name = "UCHE";
      c.client = index < 16 ? kUcheClients[index] : nullptr;
      break;
    case 4: c.block = FaultBlock::Ccu; c.block_name = "CCU"; break;
    case 5: c.block = FaultBlock::FlagCache; c.block_name = "Flag cache"; break;
    case 6: c.block = FaultBlock::CdpPrefetch; c.block_name = "CDP prefetch"; break;
    case 7: c.block = FaultBlock::Gmu; c.block_name = "GMU"; break;
    case 8:
      c.block = FaultBlock::UcheLpac;
      c.block_name = "UCHE LPAC";
      c.client = lpac_client(index);
      break;
    default: break;
  }
  return c;
}

InterruptOutcome service_gpu_interrupt(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, driver::ITimeSource& time,
                                       IA7xxInterruptSink& sink) {
  using namespace reg::gpu;
  InterruptOutcome out;
  const bool gmu = has_gmu(chip);
  // Steps 1-2: keep the GMU from collapsing the GPU, and wait until the AHB fence lets host accesses through.
  if (gmu) {
    adreno_gmu::set_keepalive(map, true);
    if (!adreno_gmu::wait_fence_allow(map, time)) [[unlikely]] {
      out.fence_timeout = true;
      out.unmasked_status = map.gmu_read(reg::gmu::kGmuRbbmIntUnmaskedStatus);
      adreno_gmu::set_keepalive(map, false);
      return out;
    }
  }
  // Step 3.
  const uint32_t status = map.gpu_read(kRbbmInt0Status);
  out.status = status;
  map.gpu_write(kRbbmIntClearCmd, status);
  // Step 4, in the document's order.
  for (const uint32_t bit : kHandlerOrder) {
    if ((status & bit) == 0) continue;
    switch (bit) {
      case kIrqHangDetect:
        if (kRbbmStatus3_SmmuStalledOnFault.take(map.gpu_read(kRbbmStatus3)) != 0) {
          out.smmu_stall = true;
          break;
        }
        map.gpu_write(kRbbmInt0Mask, 0);
        out.masked_all = true;
        sink.hang_detected();
        break;
      case kIrqCpHwError:
        sink.cp_error(decode_cp_error(map, chip));
        break;
      case kIrqCpAhbError:
      case kIrqAtbAsyncFifoOverflow:
      case kIrqAtbBusOverflow:
      case kIrqUcheOobAccess:
        sink.bus_error(bit);
        break;
      case kIrqSwFuseViolation: {
        const uint32_t fuse = map.gpu_read(kRbbmSwFuseIntStatus);
        map.gpu_write(kRbbmSwFuseIntMask, 0);
        sink.fuse_violation(fuse, (fuse & (kFuseLpac | kFuseRaytracing)) != 0);
        break;
      }
      case kIrqCpCacheFlushTs:
        sink.retire();
        break;
      case kIrqCpSw:
        sink.preemption_done();
        break;
      default:
        break;
    }
  }
  // Step 5.
  if (gmu) adreno_gmu::set_keepalive(map, false);
  return out;
}

}  // namespace hardware::adreno_a7xx
