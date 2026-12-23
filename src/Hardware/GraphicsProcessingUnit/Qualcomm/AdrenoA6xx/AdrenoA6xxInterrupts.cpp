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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsFault.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace hardware::adreno_a6xx {

namespace {

constexpr const char* kUcheClients[8] = {"VFD", "SP", "VSC", "VPC", "HLSQ", "PC", "LRZ", "TP"};

}  // namespace

CpHwErrorReport read_cp_hw_error(adreno_gmu::AdrenoGmuRegisterMap& map) {
  using namespace reg::gpu;
  CpHwErrorReport report;
  report.status = map.gpu_read(kCpInterruptStatus);
  const adreno_cs::CpErrorsByPipe decoded = adreno_cs::decode_cp_interrupt_status(adreno_cs::Generation::A6xx, report.status, &report.unknown_bits);
  report.errors = decoded.of(adreno_cs::CpPipe::Br);
  if ((report.status & kCpOpcodeError) != 0) {
    map.gpu_write(kCpSqeStatAddr, 1);
    report.opcode = map.gpu_read(kCpSqeStatData);
    report.have_opcode = true;
  }
  if ((report.status & kCpHwFaultError) != 0) {
    report.hw_fault = map.gpu_read(kCpHwFault);
    report.have_hw_fault = true;
  }
  if ((report.status & kCpRegisterProtectionError) != 0) {
    report.protect_status = map.gpu_read(kCpProtectStatus);
    const adreno_cs::ProtectFault protect = adreno_cs::decode_protect_status(adreno_cs::Generation::A6xx, report.protect_status);
    report.protect_register = protect.register_offset;
    report.protect_write = protect.write;
    report.protect_halted = protect.halted;
    report.have_protect = true;
  }
  return report;
}

bool fast_interrupt(adreno_gmu::AdrenoGmuRegisterMap& map, bool gmu_part, uint32_t* status) {
  using namespace reg::gpu;
  *status = 0;
  // 1.
  if (gmu_part) {
    adreno_gmu::set_keepalive(map, true);
    bool open = false;
    for (uint32_t i = 0; i < kFenceSpinReads && !open; ++i) open = map.gmu_read(adreno_gmu::reg::gmu::kGmuAoAhbFenceCtrl) == 0;
    // Still closed: GX may not answer. Claimed and left pending (14.2 step 1: skip this interrupt); keep-alive stays on for the retry.
    if (!open) [[unlikely]] return true;
  }
  // 2.
  const uint32_t pending = map.gpu_read(kRbbmInt0Status);
  // Nothing (or all ones: the GPU block does not answer): not this device's interrupt.
  if (pending == 0 || pending == 0xffffffffu) {
    if (gmu_part) adreno_gmu::set_keepalive(map, false);
    return false;
  }
  map.gpu_write(kRbbmIntClearCmd, pending);
  *status = pending;
  return true;
}

InterruptReport process_interrupt(adreno_gmu::AdrenoGmuRegisterMap& map, bool gmu_part, uint32_t status, bool keepalive_off) {
  using namespace reg::gpu;
  InterruptReport report;
  report.status = status;
  // 3 (10.3).
  if ((status & kIntHangDetect) != 0) {
    if ((map.gpu_read(kRbbmStatus3) & kRbbmStatus3_SmmuStalledOnFault.mask()) != 0) {
      report.hang_ignored = true;
    } else {
      map.gpu_write(kRbbmInt0Mask, 0);
      report.hang = true;
    }
  }
  // 4, 5.
  report.reported = status & kReportedErrors;
  if ((status & kIntCpHwError) != 0) {
    report.cp_error = true;
    report.cp = read_cp_hw_error(map);
  }
  // 6, 7: the caller's.
  report.retire = (status & kIntCpCacheFlushTs) != 0;
  report.preemption = (status & kIntCpSw) != 0;
  // 8.
  if (gmu_part && keepalive_off) adreno_gmu::set_keepalive(map, false);
  return report;
}

const char* uche_client_name(uint8_t client) { return client < 8 ? kUcheClients[client] : nullptr; }

PageFaultReport decode_page_fault(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipEntry& chip, const adreno_cs::SmmuFault& fault) {
  using namespace reg::gpu;
  PageFaultReport report;
  report.fault = fault;
  report.syndrome = adreno_cs::decode_fsynr0(fault.fsynr0);
  report.client_pf = map.gpu_read(kUcheClientPf);
  for (uint32_t i = 0; i < 4; ++i) report.scratch[i] = map.gpu_read(kCpScratch + (4 + i) * kCpScratchStride);
  const bool a660 = is_a660_family(chip);
  report.block = adreno_cs::decode_fault_block(adreno_cs::Generation::A6xx, a660, fault.fsynr1, report.client_pf);
  const uint8_t client = report.block.client;
  switch (report.block.unit) {
    case adreno_cs::FaultUnit::UcheClient:
      report.client = uche_client_name(client);
      break;
    case adreno_cs::FaultUnit::Tp:
      report.client = "TP";
      break;
    case adreno_cs::FaultUnit::TpOrVfd:
      report.client = "TP or VFD";
      break;
    case adreno_cs::FaultUnit::Uche:
      // A660 family, block 1: UCHE_CLIENT_PF names the one client the access did not come from (14.3).
      if (a660 && client < 8) {
        report.client = uche_client_name(client);
        report.excluded = true;
      }
      break;
    default:
      break;
  }
  return report;
}

}  // namespace hardware::adreno_a6xx
