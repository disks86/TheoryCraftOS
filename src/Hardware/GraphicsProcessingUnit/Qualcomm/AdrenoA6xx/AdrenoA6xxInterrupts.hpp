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

// The Adreno A6xx interrupt handler and its decoders (docs/Hardware/Qualcomm/AdrenoA6xx.md 14.1, 14.2, 14.3 and 10.3 "hang detect").
//
// The handler is split in two, as the contract asks (DriverArchitecture.md 3.11):
//   fast_interrupt()     the interrupt routine, 14.2 steps 1 and 2: on GMU parts the keep-alive on and the AHB fence check, then RBBM_INT_0_STATUS
//                        read and written to RBBM_INT_CLEAR_CMD, so that the level-triggered line drops. Registers only: the fence is re-read up to
//                        kFenceSpinReads times instead of the 1 us x 100 poll (a routine may not wait on the time source); when it stays closed the
//                        interrupt is left pending, not cleared, and comes again (as Linux skips it).
//   process_interrupt()  the deferred half, steps 3-5 and 8 on the status the routine latched: the hang-detect rule (RBBM_INT_0_MASK = 0 unless
//                        the SMMU stalled), the error report, the CP_HW_ERROR decoding, then the keep-alive off. It says what the caller has to do
//                        next (retire, preemption, recovery).
// decode_page_fault() is 14.3 for an SMMU context fault the GPU's context bank reported (adreno_cs::AdrenoCsContextBank::capture_fault).
//
// This header does not include AdrenoCsFault.hpp, so that the device file can include it with AdrenoCsCp.hpp (they clash on adreno_cs::CpPipe:
// integration request R3).
//
// Wrapper and RGMU parts (A610, A612, A702, the A619 "holi") skip the keep-alive and the fence wait: Linux drives them through the wrapper
// callbacks, which have no AHB fence (15.2).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSmmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"

namespace hardware::adreno_a6xx {

// RBBM_INT_0 bits (section 14.1).
enum RbbmInterrupt : uint32_t {
  kIntGpuIdle = 1u << 0,
  kIntCpAhbError = 1u << 1,
  kIntAtbAsyncFifoOverflow = 1u << 6,
  kIntGpcError = 1u << 7,
  kIntCpSw = 1u << 8,
  kIntCpHwError = 1u << 9,
  kIntCpCcuFlushDepthTs = 1u << 10,
  kIntCpCcuFlushColorTs = 1u << 11,
  kIntCpCcuResolveTs = 1u << 12,
  kIntCpIb2 = 1u << 13,
  kIntCpIb1 = 1u << 14,
  kIntCpRb = 1u << 15,
  kIntCpRbDoneTs = 1u << 17,
  kIntCpWtDoneTs = 1u << 18,
  kIntCpCacheFlushTs = 1u << 20,
  kIntAtbBusOverflow = 1u << 22,
  kIntHangDetect = 1u << 23,
  kIntUcheOobAccess = 1u << 24,
  kIntUcheTrap = 1u << 25,
  kIntDebbus0 = 1u << 26,
  kIntDebbus1 = 1u << 27,
  kIntIsdbCpuIrq = 1u << 30,
  kIntIsdbUnderDebug = 1u << 31,
};
// AdrenoA6xx.md 7.2 step 28: what hw_init enables.
inline constexpr uint32_t kInterruptMask = kIntCpAhbError | kIntAtbAsyncFifoOverflow | kIntCpHwError | kIntCpIb2 | kIntCpIb1 | kIntCpRb |
                                           kIntCpCacheFlushTs | kIntAtbBusOverflow | kIntHangDetect | kIntUcheOobAccess | kIntUcheTrap;
static_assert(kInterruptMask == 0x03d0e242, "AdrenoA6xx.md 7.2 step 28");

// CP_INTERRUPT_STATUS bits (14.2 step 5).
enum CpInterruptBit : uint32_t {
  kCpOpcodeError = 1u << 0,
  kCpUcodeError = 1u << 1,
  kCpHwFaultError = 1u << 2,
  kCpRegisterProtectionError = 1u << 4,
  kCpAhbError = 1u << 5,
  kCpVsdParityError = 1u << 6,
  kCpIllegalInstrError = 1u << 7,
};

// The RBBM_INT_0 bits step 4 reports: CP_AHB_ERROR, RBBM_ATB_ASYNCFIFO_OVERFLOW, RBBM_ATB_BUS_OVERFLOW, UCHE_OOB_ACCESS.
inline constexpr uint32_t kReportedErrors = kIntCpAhbError | kIntAtbAsyncFifoOverflow | kIntAtbBusOverflow | kIntUcheOobAccess;

struct CpHwErrorReport {
  uint32_t status = 0;                   // CP_INTERRUPT_STATUS
  uint32_t errors = 0;                   // decoded: adreno_cs::CpErrorSet (bit n = adreno_cs::CpError n)
  uint32_t unknown_bits = 0;             // bits the A6xx layout does not define
  bool have_opcode = false;              // OPCODE_ERROR: CP_SQE_STAT_ADDR = 1, CP_SQE_STAT_DATA
  uint32_t opcode = 0;
  bool have_hw_fault = false;            // HW_FAULT_ERROR: CP_HW_FAULT
  uint32_t hw_fault = 0;
  bool have_protect = false;             // REGISTER_PROTECTION_ERROR: CP_PROTECT_STATUS
  uint32_t protect_status = 0;
  uint32_t protect_register = 0;         // decoded: bits 17:0, the dword offset
  bool protect_write = false;            // bit 20 clear
  bool protect_halted = false;           // bit 21: the CP halted
};
// 14.2 step 5: reads CP_INTERRUPT_STATUS and, per bit set, the register that details it.
CpHwErrorReport read_cp_hw_error(adreno_gmu::AdrenoGmuRegisterMap& map);

// Re-reads of GMU_AO_AHB_FENCE_CTRL in the interrupt routine before the interrupt is left for later (the routine's stand-in for 100 x 1 us).
inline constexpr uint32_t kFenceSpinReads = 100;

// The interrupt routine's half (steps 1-2). Returns whether the device claimed the interrupt; `status` gets the bits read and cleared (0 when the
// fence stayed closed: the interrupt is claimed but left pending). False (nothing written but the keep-alive, which is dropped again) when no source
// is pending: the line may be shared. `gmu_part`: a part with a GMU (keep-alive and AHB fence).
[[nodiscard]] bool fast_interrupt(adreno_gmu::AdrenoGmuRegisterMap& map, bool gmu_part, uint32_t* status);

struct InterruptReport {
  uint32_t status = 0;            // the RBBM_INT_0 bits handled
  bool retire = false;            // CP_CACHE_FLUSH_TS: retire completed submits (10.3)
  bool preemption = false;        // CP_SW: a preemption completed (10.7)
  bool hang = false;              // RBBM_HANG_DETECT without an SMMU stall: RBBM_INT_0_MASK was written 0; start recovery (15.6)
  bool hang_ignored = false;      // RBBM_HANG_DETECT while RBBM_STATUS3.SMMU_STALLED_ON_FAULT: ignored (the fault is handled apart)
  uint32_t reported = 0;          // the kReportedErrors bits that were set
  bool cp_error = false;          // CP_HW_ERROR: see `cp`
  CpHwErrorReport cp{};
};
// Steps 3-5 and 8 for the bits `status` the routine latched. `keepalive_off`: drop the GMU keep-alive at the end (step 8; the caller passes false
// when the routine latched more in the meantime, so that the next run still finds GX held).
[[nodiscard]] InterruptReport process_interrupt(adreno_gmu::AdrenoGmuRegisterMap& map, bool gmu_part, uint32_t status, bool keepalive_off = true);

// --- 14.3 GPU page faults ---
// The UCHE client names of 14.3 (A660 family: 0-7; other A6xx: 0-6), indexed by the client bits.
const char* uche_client_name(uint8_t client);

struct PageFaultReport {
  adreno_cs::SmmuFault fault{};
  adreno_cs::FaultSyndrome syndrome{};   // FSYNR0: read or write, privilege, page-table walk
  adreno_cs::FaultBlock block{};         // FSYNR1 bits 7:0 refined with UCHE_CLIENT_PF
  uint32_t client_pf = 0;                // UCHE_CLIENT_PF as read
  uint32_t scratch[4] = {};              // CP_SCRATCH[4..7] (diagnostics, 14.3)
  // The client the fault is put on, or nullptr when the block names none. With `excluded` (A660 family, block 1) the access came from any UCHE
  // client but this one.
  const char* client = nullptr;
  bool excluded = false;
  bool stalled() const { return fault.stalled(); }
};
// 14.3. Reads UCHE_CLIENT_PF and CP_SCRATCH[4..7]: GX must be powered (the caller holds the device lock and knows the power state).
PageFaultReport decode_page_fault(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipEntry& chip, const adreno_cs::SmmuFault& fault);

}  // namespace hardware::adreno_a6xx
