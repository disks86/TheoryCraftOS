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

// The GPU (RBBM) interrupt of the A7xx (docs/Hardware/Qualcomm/AdrenoA7xx.md section 14): the mask, the handler routine of section 14.1
// (keep-alive, fence-allow poll, read and clear, the bits in the document's order, keep-alive off), the CP hardware-error decoding of 14.2 and
// the SMMU fault-client names of 14.3. The routine runs in the interrupt context of the GPU line; what it finds goes to an
// IA7xxInterruptSink, which only records work for the deferred part (retirement, recovery, preemption completion).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"

namespace hardware::adreno_a7xx {

// RBBM_INT_0 bits (section 14.1).
enum RbbmIrq : uint32_t {
  kIrqCpAhbError = 1u << 1,
  kIrqAtbAsyncFifoOverflow = 1u << 6,
  kIrqGpcError = 1u << 7,
  kIrqCpSw = 1u << 8,
  kIrqCpHwError = 1u << 9,
  kIrqCpIb2 = 1u << 13,
  kIrqCpIb1 = 1u << 14,
  kIrqPm4CpInterrupt = 1u << 15,   // A6xx calls this bit CP_RB
  kIrqCpRbDoneTs = 1u << 17,
  kIrqCpCacheFlushTs = 1u << 20,
  kIrqAtbBusOverflow = 1u << 22,
  kIrqHangDetect = 1u << 23,
  kIrqUcheOobAccess = 1u << 24,
  kIrqUcheTrap = 1u << 25,
  kIrqTsbWriteError = 1u << 28,
  kIrqSwFuseViolation = 1u << 29,
};
// The mask of section 14.1 (bits 1, 6, 7, 8, 9, 15, 17, 20, 22, 23, 24, 25, 28, 29).
inline constexpr uint32_t kA7xxInterruptMask = kIrqCpAhbError | kIrqAtbAsyncFifoOverflow | kIrqGpcError | kIrqCpSw | kIrqCpHwError |
                                               kIrqPm4CpInterrupt | kIrqCpRbDoneTs | kIrqCpCacheFlushTs | kIrqAtbBusOverflow | kIrqHangDetect |
                                               kIrqUcheOobAccess | kIrqUcheTrap | kIrqTsbWriteError | kIrqSwFuseViolation;
static_assert(kA7xxInterruptMask == 0x33d283c2u);
// The A6xx mask the A702 writes (AdrenoA6xx.md section 7.2 step 28: bits 1, 6, 9, 13, 14, 15, 20, 22, 23, 24, 25).
inline constexpr uint32_t kA6xxInterruptMask = kIrqCpAhbError | kIrqAtbAsyncFifoOverflow | kIrqCpHwError | kIrqCpIb2 | kIrqCpIb1 |
                                               kIrqPm4CpInterrupt | kIrqCpCacheFlushTs | kIrqAtbBusOverflow | kIrqHangDetect | kIrqUcheOobAccess |
                                               kIrqUcheTrap;
static_assert(kA6xxInterruptMask == 0x03d0e242u);
uint32_t interrupt_mask(const ChipConfig& chip);

// Section 14.1 step 4: the bits with an action, in the order the handler takes them. The other enabled bits are only cleared.
inline constexpr uint32_t kHandlerOrder[] = {kIrqHangDetect,   kIrqCpAhbError,     kIrqCpHwError,       kIrqAtbAsyncFifoOverflow, kIrqAtbBusOverflow,
                                             kIrqUcheOobAccess, kIrqSwFuseViolation, kIrqCpCacheFlushTs, kIrqCpSw};

// ------------------------------------------------------------------------------------------------------------------- CP errors (14.2)

enum CpErrorBits : uint32_t {
  kCpErrOpcode = 1u << 0,
  kCpErrUcode = 1u << 1,
  kCpErrHwFault = 1u << 2,
  kCpErrRegisterProtection = 1u << 4,
  kCpErrAhb = 1u << 5,   // not reported on A7xx
  kCpErrVsdParity = 1u << 6,
  kCpErrIllegalInstruction = 1u << 7,
};
struct CpError {
  uint32_t status = 0;             // CP_INTERRUPT_STATUS as read
  bool opcode = false;
  uint32_t opcode_value = 0;       // CP_SQE_STAT_DATA after CP_SQE_STAT_ADDR = 1
  bool ucode = false;
  bool hw_fault = false;
  uint32_t hw_fault_value = 0;     // CP_HW_FAULT
  bool protection = false;
  uint32_t protected_register = 0; // CP_PROTECT_STATUS ADDR[17:0]
  bool protected_read = false;     // READ[20]
  bool vsd_parity = false;
  bool illegal_instruction = false;
  bool ahb = false;                // only on the A702 (A6xx reports it)
};
// Reads and decodes the CP error state (section 14.2). Every register named there is read only when its bit is set.
CpError decode_cp_error(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip);

// ------------------------------------------------------------------------------------------------------------------- SMMU faults (14.3)

enum class FaultBlock : uint8_t { Cp, Uche, Ccu, FlagCache, CdpPrefetch, Gmu, UcheLpac, Unknown };
struct FaultClient {
  FaultBlock block = FaultBlock::Unknown;
  const char* block_name = "unknown";
  const char* client = nullptr;   // the UCHE client (ID 3: BR_*/BV_*, ID 8: LPAC_*), null when there is none
};
// From FSYNR1 bits 7:0 and UCHE_CLIENT_PF (only consulted for IDs 3 and 8).
FaultClient fault_client(uint32_t fsynr1, uint32_t uche_client_pf);

// ------------------------------------------------------------------------------------------------------------------- the routine (14.1)

// Called from interrupt context, so it must only record (no blocking, no allocation).
class IA7xxInterruptSink {
 public:
  virtual void hang_detected() = 0;                          // HANG_DETECT not caused by an SMMU stall: recover (section 15.9)
  virtual void cp_error(const CpError& error) = 0;           // CP_HW_ERROR: logged, recovery (section 15.9)
  virtual void bus_error(uint32_t bit) = 0;                  // CP_AHB_ERROR, ATB overflows, UCHE_OOB_ACCESS: logged
  virtual void fuse_violation(uint32_t status, bool fatal) = 0;   // SWFUSEVIOLATION; fatal for LPAC or ray tracing: recover
  virtual void retire() = 0;                                 // CP_CACHE_FLUSH_TS: retire, then the preemption trigger check
  virtual void preemption_done() = 0;                        // CP_SW

 protected:
  IA7xxInterruptSink() = default;
  ~IA7xxInterruptSink() = default;
};

struct InterruptOutcome {
  bool fence_timeout = false;        // AO_AHB_FENCE_CTRL never allowed: status not read
  uint32_t unmasked_status = 0;      // GMU_RBBM_INT_UNMASKED_STATUS read on that timeout
  uint32_t status = 0;               // RBBM_INT_0_STATUS
  bool masked_all = false;           // HANG_DETECT wrote RBBM_INT_0_MASK = 0
  bool smmu_stall = false;           // HANG_DETECT with SMMU_STALLED_ON_FAULT: left to the SMMU fault handler
};
// The software-fuse status bits (the layout of CX_MISC_SW_FUSE_VALUE: FASTBLEND 0, LPAC 1, RAYTRACING 2).
inline constexpr uint32_t kFuseFastBlend = 1u << 0, kFuseLpac = 1u << 1, kFuseRaytracing = 1u << 2;

// Section 14.1 steps 1 to 5.
InterruptOutcome service_gpu_interrupt(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, driver::ITimeSource& time,
                                       IA7xxInterruptSink& sink);

}  // namespace hardware::adreno_a7xx
