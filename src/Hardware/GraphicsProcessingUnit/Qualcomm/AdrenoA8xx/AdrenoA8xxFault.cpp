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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxFault.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"

namespace hardware::adreno_a8xx {

namespace {

constexpr const char* kBlockNames[kFaultBlockCount] = {"CP", "UCHE", "UCHE_LPAC", "BR/BV client", "CCU", "Flag cache", "PREFETCH", "GMU",
                                                       "LPAC client", "UCHE_HPAC"};
constexpr const char* kBrBvClients[kBrBvClientCount] = {"BR_VFD", "BR_SP",  "BR_VSC", "BR_VPC", "BR_HLSQ", "BR_PC", "BR_LRZ", "BR_TP", "BV_VFD",
                                                        "BV_SP",  "BV_VSC", "BV_VPC", "BV_HLSQ", "BV_PC", "BV_LRZ", "BV_TP", "STCHE"};
// Block 8: clients 1, 4 and 7 only (section 9); the other slots are empty.
constexpr const char* kLpacClients[8] = {nullptr, "SP_LPAC", nullptr, nullptr, "HLSQ_LPAC", nullptr, nullptr, "TP_LPAC"};

}  // namespace

const char* fault_block_name(FaultBlock block) {
  const uint32_t index = static_cast<uint32_t>(block);
  return index < kFaultBlockCount ? kBlockNames[index] : "unknown";
}

const char* br_bv_client_name(uint8_t client) { return client < kBrBvClientCount ? kBrBvClients[client] : nullptr; }

const char* lpac_client_name(uint8_t client) { return client < 8 ? kLpacClients[client] : nullptr; }

FaultSource decode_fault_source(uint32_t fsynr1, uint32_t client_pf) {
  FaultSource source;
  source.block_id = static_cast<uint8_t>(fsynr1 & 0xffu);
  source.client = static_cast<uint8_t>(client_pf & 0x7fu);
  source.block = source.block_id < kFaultBlockCount ? static_cast<FaultBlock>(source.block_id) : FaultBlock::Unknown;
  if (source.block == FaultBlock::BrBvClient) source.client_name = br_bv_client_name(source.client);
  else if (source.block == FaultBlock::LpacClient) source.client_name = lpac_client_name(source.client);
  return source;
}

bool AdrenoA8xxFaultHandler::fault_pending() const {
  const uint32_t fsr_value = bank_registers_.read32(adreno_cs::cb::kFsr);
  if (fsr_value == 0xffffffffu) [[unlikely]] return false;   // the bank does not answer
  return (fsr_value & (adreno_cs::fsr::kFaultBits | adreno_cs::fsr::kSs)) != 0;
}

bool AdrenoA8xxFaultHandler::handle(bool gx_on, uint64_t now_us, FaultReport* out) {
  FaultReport report;
  report.smmu = bank_.capture_fault();
  if (report.smmu.fsr == 0xffffffffu || (!report.smmu.faulted() && !report.smmu.stalled())) return false;
  __atomic_add_fetch(&faults_, 1, __ATOMIC_RELAXED);
  report.syndrome = adreno_cs::decode_fsynr0(report.smmu.fsynr0);
  report.stalled = report.smmu.stalled();
  if (gx_on) {
    AdrenoA8xxAperture::Scope scope(aperture_);
    scope.clear();
    report.client_pf = scope.read(reg::gpu::kUcheClientPf);
    for (uint32_t i = 0; i < 4; ++i) report.scratch[i] = scope.read(reg::gpu::kCpScratchGlobal.at(i));
    report.gpu_readable = true;
  }
  report.source = decode_fault_source(report.smmu.fsynr1, report.client_pf);

  // Linux's policy: stall goes off for 500 ms after any fault; a dump only for a stalled fault while none waits.
  report.dump_wanted = policy_.on_fault(report.smmu.fsr, now_us);
  bank_.set_stall(false);
  if (report.stalled) {
    if (report.dump_wanted) {
      // Keep the transaction stalled for the dump; the interrupt must not repeat meanwhile (KGSL clears CFIE, FSR stays).
      bank_.mask_fault_interrupt();
      held_ = true;
    } else {
      bank_.clear_fault(report.smmu.fsr);
      bank_.resume(true);   // KGSL and Linux terminate the faulting GPU transaction, never retry it
      report.terminated = true;
    }
  } else {
    bank_.clear_fault(report.smmu.fsr);
  }
  *out = report;
  return true;
}

void AdrenoA8xxFaultHandler::dump_taken() {
  if (held_) {
    bank_.clear_fault(0xffffffffu);
    bank_.resume(true);
    bank_.rearm();
    bank_.set_stall(policy_.stall_enabled());
    held_ = false;
  }
  policy_.dump_consumed();
}

void AdrenoA8xxFaultHandler::on_submit(uint64_t now_us) {
  if (policy_.on_submit(now_us)) bank_.set_stall(true);
}

}  // namespace hardware::adreno_a8xx
