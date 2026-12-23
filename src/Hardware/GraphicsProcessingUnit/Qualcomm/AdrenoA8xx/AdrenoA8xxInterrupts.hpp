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

// The GPU interrupt (SPI 300) of docs/Hardware/Qualcomm/AdrenoA8xx.md section 14, split as the driver contract asks:
//
// - on_interrupt(), the fast routine (interrupt context, any core): reads RBBM_INT_0_STATUS, writes the same value to RBBM_INT_CLEAR_CMD (handler
//   step 1), and for RBBM_HANG_DETECT reads RBBM_MISC_STATUS.SMMU_STALLED_ON_FAULT and, when the SMMU is not stalled, sets GMU_PWR_COL_KEEPALIVE = 1
//   (step 2) so that GX stays up for the thread half. Everything it saw is ORed into atomics. It touches only RBBM registers and one GMU register:
//   none of them is reached through the pipe aperture, so it never takes the aperture lock (which a thread may hold at that moment).
// - service(), the thread half: steps 2 to 8 in the document's order, the per-pipe reads of step 4 through the aperture (first enabled slice).
//
// What service() found comes back as an InterruptReport; the device acts on it (recovery, retiring, the preemption state machine).
//
// Assumption (status file): RBBM_SW_FUSE_INT_STATUS has the bit layout of CX_MISC_SW_FUSE_VALUE (bit 0 FASTBLEND, 1 LPAC, 2 RAYTRACING); the
// Registers companion gives the register no fields, and section 14 step 6 names those three violations.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxAperture.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxDebug.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"

namespace hardware::adreno_a8xx {

// RBBM_INT_0 bits (section 5, "RBBM").
namespace rbbm_int {
inline constexpr uint32_t kGpuIdle = 1u << 0, kCpAhbError = 1u << 1, kAtbAsyncFifoOverflow = 1u << 6, kGpcError = 1u << 7, kCpSw = 1u << 8,
                          kCpHwError = 1u << 9, kPm4CpInterrupt = 1u << 15, kCpRbDoneTs = 1u << 17, kCpCacheFlushTs = 1u << 20,
                          kAtbBusOverflow = 1u << 22, kHangDetect = 1u << 23, kUcheOobAccess = 1u << 24, kUcheTrap = 1u << 25,
                          kTsbWriteError = 1u << 28, kSwFuseViolation = 1u << 29;
// Section 14: the enable mask.
inline constexpr uint32_t kEnabled = kCpAhbError | kAtbAsyncFifoOverflow | kGpcError | kCpSw | kCpHwError | kPm4CpInterrupt | kCpRbDoneTs |
                                     kCpCacheFlushTs | kAtbBusOverflow | kHangDetect | kUcheOobAccess | kUcheTrap | kTsbWriteError |
                                     kSwFuseViolation;
static_assert(kEnabled == 0x33d283c2);
// Step 5: reported only.
inline constexpr uint32_t kReportOnly = kUcheOobAccess | kUcheTrap | kAtbAsyncFifoOverflow | kAtbBusOverflow | kGpcError | kTsbWriteError;
}  // namespace rbbm_int

// RBBM_SW_FUSE_INT_STATUS (assumed layout, header comment).
inline constexpr uint32_t kSwFuseFastblend = 1u << 0, kSwFuseLpac = 1u << 1, kSwFuseRaytracing = 1u << 2;

// CP_INTERRUPT_STATUS_PIPE bits named by step 4.
inline constexpr uint32_t kPipeOpcodeError = 1u << 8, kPipeRegisterProtectionError = 1u << 10;

// CP_HW_FAULT_STATUS_PIPE (section 5): CSF faults in bits 6:0 (RB, IB1, IB2, IB3, SDS, MRB, VSD), 8 SQEREADBURSTOVF, 9 EVENTENGINEOVF, 10 UCODEERROR.
struct HwFault {
  uint8_t csf_faults = 0;
  bool sqe_read_burst_overflow = false, event_engine_overflow = false, ucode_error = false;
};
constexpr HwFault decode_hw_fault(uint32_t status) {
  return {static_cast<uint8_t>(status & 0x7f), ((status >> 8) & 1u) != 0, ((status >> 9) & 1u) != 0, ((status >> 10) & 1u) != 0};
}
// CP_PROTECT_STATUS_PIPE (Registers companion): ADDR 17:0, READ 20, CP_HALTED 21, ACCESS_VIOLATION 22.
struct ProtectFault {
  uint32_t register_offset = 0;
  bool read = false, halted = false, violation = false;
};
constexpr ProtectFault decode_protect_fault(uint32_t status) {
  return {status & 0x3ffffu, ((status >> 20) & 1u) != 0, ((status >> 21) & 1u) != 0, ((status >> 22) & 1u) != 0};
}

struct PipeFault {
  bool hw_fault = false, sw_fault = false;
  uint32_t hw_status = 0;          // CP_HW_FAULT_STATUS_PIPE
  uint32_t sw_status = 0;          // CP_INTERRUPT_STATUS_PIPE
  HwFault hw{};
  bool has_opcode = false;
  uint32_t sqe_pc = 0;             // OPCODEERROR: CP_SQE_STAT_DATA_PIPE after writing 1 to the address register
  bool has_protect = false;
  uint32_t protect_status = 0;     // REGISTERPROTECTIONERROR: CP_PROTECT_STATUS_PIPE
  ProtectFault protect{};
};

struct InterruptReport {
  uint32_t status = 0;             // every RBBM_INT_0_STATUS bit seen since the last service()
  // Step 2.
  bool hang = false;               // RBBM_HANG_DETECT that is not a stalled SMMU fault: recovery
  bool smmu_stalled_hang = false;  // RBBM_HANG_DETECT with SMMU_STALLED_ON_FAULT: left to the SMMU fault handler
  HangState hang_state{};
  // Step 3.
  bool ahb_error = false;
  uint32_t ahb_error_details[2] = {};
  // Step 4.
  bool cp_hw_error = false;
  uint32_t cp_global_status = 0;
  PipeFault pipes[kPipeCount] = {};   // by pipe id (NONE unused)
  // Step 5.
  uint32_t reported = 0;           // the report-only bits that were set
  // Step 6.
  bool sw_fuse = false;
  uint32_t sw_fuse_status = 0;
  // Steps 7 and 8.
  bool retire = false;             // CP_CACHE_FLUSH_TS: read the memstore fences, retire, check for a preemption
  bool preemption_done = false;    // CP_SW
  // The sum: the device must run recovery (hang, CP_HW_ERROR, a RAYTRACING or LPAC fuse violation).
  bool recovery = false;
};

class AdrenoA8xxInterrupts {
 public:
  AdrenoA8xxInterrupts(AdrenoA8xxAperture& aperture, adreno_gmu::AdrenoGmuRegisterMap& gmu) : aperture_(aperture), gmu_(gmu) {}
  AdrenoA8xxInterrupts(const AdrenoA8xxInterrupts&) = delete;
  AdrenoA8xxInterrupts& operator=(const AdrenoA8xxInterrupts&) = delete;

  // The fast routine. False when RBBM_INT_0_STATUS reads 0 (not this device's: the line may be shared) or all-ones (the GPU block does not answer).
  bool on_interrupt();
  // The thread half: takes what the fast routine collected and handles it in the order of section 14. Nothing pending: an empty report.
  InterruptReport service();
  // Whether the fast routine collected something service() has not taken yet.
  bool pending() const { return __atomic_load_n(&pending_, __ATOMIC_ACQUIRE) != 0; }
  uint32_t interrupt_count() const { return __atomic_load_n(&count_, __ATOMIC_RELAXED); }

 private:
  void cp_hw_error(AdrenoA8xxAperture::Scope& scope, InterruptReport& report);
  AdrenoA8xxAperture& aperture_;
  adreno_gmu::AdrenoGmuRegisterMap& gmu_;
  uint32_t pending_ = 0;     // RBBM_INT_0_STATUS bits (atomic)
  uint32_t stalled_ = 0;     // 1: a hang detect came with the SMMU stalled on a fault (atomic)
  uint32_t hangs_ = 0;       // 1: a hang detect without a stall (atomic)
  uint32_t count_ = 0;
};

}  // namespace hardware::adreno_a8xx
