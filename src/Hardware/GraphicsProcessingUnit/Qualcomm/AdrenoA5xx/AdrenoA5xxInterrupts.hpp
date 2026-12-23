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

// The A5xx interrupt (docs/Hardware/Qualcomm/AdrenoA5xx.md 14): the RBBM_INT_0 bits, the decoders of the error registers, and one routine that
// runs the handling order of section 14 over the registers and returns what happened. What follows from it (recovery, retiring fences,
// preemption) is the device's: the routine only reads and writes registers, so it may run in the fast interrupt routine.
//
// This file does not include AdrenoCsInit.hpp (its CpPipe clashes with AdrenoCsFault.hpp's: status file, integration requests).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a5xx {

// --- RBBM_INT_0_STATUS / MASK / CLEAR_CMD bits ---
namespace irq {
inline constexpr uint32_t kRbbmGpuIdle = 1u << 0;
inline constexpr uint32_t kRbbmAhbError = 1u << 1;
inline constexpr uint32_t kRbbmTransferTimeout = 1u << 2;
inline constexpr uint32_t kRbbmMeMsTimeout = 1u << 3;
inline constexpr uint32_t kRbbmPfpMsTimeout = 1u << 4;
inline constexpr uint32_t kRbbmEtsMsTimeout = 1u << 5;
inline constexpr uint32_t kRbbmAtbAsyncOverflow = 1u << 6;
inline constexpr uint32_t kRbbmGpcError = 1u << 7;
inline constexpr uint32_t kCpSw = 1u << 8;
inline constexpr uint32_t kCpHwError = 1u << 9;
inline constexpr uint32_t kCpCcuFlushDepthTs = 1u << 10;
inline constexpr uint32_t kCpCcuFlushColorTs = 1u << 11;
inline constexpr uint32_t kCpCcuResolveTs = 1u << 12;
inline constexpr uint32_t kCpIb2 = 1u << 13;
inline constexpr uint32_t kCpIb1 = 1u << 14;
inline constexpr uint32_t kCpRb = 1u << 15;
inline constexpr uint32_t kCpRbDoneTs = 1u << 17;
inline constexpr uint32_t kCpWtDoneTs = 1u << 18;
inline constexpr uint32_t kCpCacheFlushTs = 1u << 20;
inline constexpr uint32_t kRbbmAtbBusOverflow = 1u << 22;
inline constexpr uint32_t kMiscHangDetect = 1u << 23;
inline constexpr uint32_t kUcheOobAccess = 1u << 24;
inline constexpr uint32_t kUcheTrapIntr = 1u << 25;
inline constexpr uint32_t kDebbusIntr0 = 1u << 26;
inline constexpr uint32_t kDebbusIntr1 = 1u << 27;
inline constexpr uint32_t kGpmuVoltageDroop = 1u << 28;
inline constexpr uint32_t kGpmuFirmware = 1u << 29;
inline constexpr uint32_t kIsdbCpuIrq = 1u << 30;
inline constexpr uint32_t kIsdbUnderDebug = 1u << 31;
// Bits 1-6: RBBM errors.
inline constexpr uint32_t kRbbmErrors = kRbbmAhbError | kRbbmTransferTimeout | kRbbmMeMsTimeout | kRbbmPfpMsTimeout | kRbbmEtsMsTimeout | kRbbmAtbAsyncOverflow;
// What Linux enables: 0x1190037E.
inline constexpr uint32_t kEnabled = kRbbmErrors | kCpSw | kCpHwError | kCpCacheFlushTs | kMiscHangDetect | kUcheOobAccess | kGpmuVoltageDroop;
static_assert(kEnabled == 0x1190037E);
// The debug mode that suppresses error interrupts.
inline constexpr uint32_t kSuppressedErrors = kCpCacheFlushTs | kCpSw;
}  // namespace irq

// --- Decoders ---
// RBBM_AHB_ERROR_STATUS: byte address [19:0] (register = >> 2), port [21:20], source [27:24], write [28].
struct AhbError {
  uint32_t register_offset = 0;
  uint8_t port = 0;
  uint8_t source = 0;
  bool write = false;
};
AhbError decode_ahb_error(uint32_t value);

// CP_AHB_FAULT: address [19:0], access type [27:24], valid [31].
enum class CpAhbAccess : uint8_t { TimestampLow = 2, TimestampHigh = 3, PfpRead = 4, PfpWrite = 5, MeRead = 8, MeWrite = 9, CrashDumpRead = 12, CrashDumpWrite = 13 };
struct CpAhbFault {
  uint32_t address = 0;
  uint8_t access = 0;
  bool valid = false;
};
CpAhbFault decode_cp_ahb_fault(uint32_t value);
// The access type's name ("PFP read"), "unknown" for a type the document does not list.
const char* cp_ahb_access_name(uint8_t access);

// CP_INTERRUPT_STATUS bits (14 step 3).
namespace cp_status {
inline constexpr uint32_t kOpcodeError = 1u << 0;
inline constexpr uint32_t kReservedBitError = 1u << 1;
inline constexpr uint32_t kHwFaultError = 1u << 2;
inline constexpr uint32_t kDmaError = 1u << 3;
inline constexpr uint32_t kRegisterProtectionError = 1u << 4;
inline constexpr uint32_t kAhbError = 1u << 5;
inline constexpr uint32_t kKnown = 0x3F;
}  // namespace cp_status

// CP_PROTECT_STATUS (A5xx): byte address [19:0], write [24].
struct ProtectStatus {
  uint32_t register_offset = 0;
  bool write = false;
};
ProtectStatus decode_protect_status(uint32_t value);

struct CpErrorReport {
  uint32_t status = 0;                 // CP_INTERRUPT_STATUS
  Optional<uint32_t> bad_opcode;       // with kOpcodeError: the second CP_PFP_STAT_DATA read
  uint32_t hw_fault = 0;               // with kHwFaultError: CP_HW_FAULT
  ProtectStatus protect;               // with kRegisterProtectionError
  CpAhbFault ahb;                      // with kAhbError
};

// The state the hang bit makes the handler record (14 step 4).
struct HangSnapshot {
  uint32_t rbbm_status = 0;
  uint32_t rptr = 0, wptr = 0;
  uint64_t ib1_base = 0, ib2_base = 0;
  uint32_t ib1_size = 0, ib2_size = 0;
};

// What one pass of the handler found, in the order the device must act on it: recover (hang), retire fences (fence; try a preemption first),
// complete a preemption (preemption_done).
struct InterruptReport {
  uint32_t status = 0;                 // RBBM_INT_0_STATUS as read
  uint32_t handled = 0;                // the bits acted on (all of `status` but those suppressed)
  // Step 2.
  uint32_t rbbm_errors = 0;            // bits 1-6 (and 22 when it came with them)
  AhbError ahb;                        // with kRbbmAhbError
  uint32_t me_split = 0, pfp_split = 0, ets_split = 0;   // with the ME/PFP/ETS timeouts
  bool atb_bus_overflow = false;
  // Step 3.
  bool cp_error = false;
  CpErrorReport cp;
  // Step 4.
  bool hang = false;                   // a hang to recover from
  bool smmu_stalled = false;           // the hang bit came with RBBM_STATUS3 bit 24: the SMMU fault handler reports it
  HangSnapshot snapshot;
  // Step 5.
  bool uche_oob = false;
  uint64_t uche_trap_address = 0;
  bool voltage_droop = false;
  // Steps 6, 7.
  bool fence = false;
  bool preemption_done = false;
};

inline constexpr uint32_t kRbbmStatus3SmmuStall = 1u << 24;
inline constexpr uint32_t kAhbCmdClearError = 1u << 4;

// Runs one pass of section 14 over the registers. With `suppress_errors` (the debug mode) the mask is set to CP_CACHE_FLUSH_TS | CP_SW after step
// 1 and only those two bits are handled. Returns a report with status 0 when nothing was pending (the line is shared: not this device's).
InterruptReport handle_interrupt(driver::IRegisterSpace& gpu, bool suppress_errors = false);

}  // namespace hardware::adreno_a5xx
