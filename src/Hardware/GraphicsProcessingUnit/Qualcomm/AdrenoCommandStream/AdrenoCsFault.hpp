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

// CP errors, hang detection and recovery (docs/Hardware/Qualcomm/AdrenoCommandStream.md 5.4, 14, 15.2, 15.3). The CP interrupt status
// layouts: AXXX CP_INT_STATUS (5.4), A5xx CP_INTERRUPT_STATUS (AdrenoA5xx.md section 14), A6xx/A7xx CP_INTERRUPT_STATUS with its LPAC and BV
// copies (5.4), A8xx CP_INTERRUPT_STATUS_GLOBAL / _PIPE and CP_HW_FAULT_STATUS_PIPE (AdrenoA8xx.md); CP_PROTECT_STATUS; the faulting opcode
// through CP_SQE_STAT. The hang check compares fences and, where the generation allows it, a snapshot of the IB fetch state. Recovery runs the
// steps of 15.3 against the ring schedule, with the GPU-specific parts (power cycle, crash dump, VM bookkeeping) in the caller's IRecoveryHost.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsRing.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSubmit.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_cs {

// --- 5.4 AXXX CP_INT_STATUS (A2xx) ---
namespace cp_int {
inline constexpr uint32_t kSwInt = 1u << 19;
inline constexpr uint32_t kT0PacketInIb = 1u << 23;
inline constexpr uint32_t kOpcodeError = 1u << 24;
inline constexpr uint32_t kProtectedModeError = 1u << 25;
inline constexpr uint32_t kReservedBitError = 1u << 26;
inline constexpr uint32_t kIbError = 1u << 27;
inline constexpr uint32_t kIb2Int = 1u << 29;
inline constexpr uint32_t kIb1Int = 1u << 30;
inline constexpr uint32_t kRbInt = 1u << 31;
// What Linux enables on A2xx: bits 23 to 27, 30, 31.
inline constexpr uint32_t kLinuxEnable = kT0PacketInIb | kOpcodeError | kProtectedModeError | kReservedBitError | kIbError | kIb1Int | kRbInt;
inline constexpr uint32_t kErrors = kT0PacketInIb | kOpcodeError | kProtectedModeError | kReservedBitError | kIbError;
}  // namespace cp_int

// The CP errors of every generation, as one bit set (CpErrorSet).
enum class CpError : uint8_t {
  OpcodeError,            // unknown opcode: read the opcode (read_faulting_opcode)
  UcodeError,             // A6xx+: microcode error
  HwFault,                // read CP_HW_FAULT (or CP_HW_FAULT_STATUS_PIPE on A8xx)
  ReservedBitError,       // AXXX, A5xx
  DmaError,               // A5xx
  RegisterProtection,     // read CP_PROTECT_STATUS; the CP halts
  AhbError,
  VsdParityError,
  IllegalInstruction,
  T0PacketInIb,           // AXXX
  IbError,                // AXXX
  SmmuFault,              // A8xx pipe status
  CsfWrapError,           // A8xx pipe status bits 0-6
  VbifResponse,           // A8xx pipe status bits 13, 19, 21, 22
  RenderTargetOverflow,   // A8xx pipe status bits 23-26 (RTWROVF and the LRZ ray-tracing overflows)
  Count,
};
using CpErrorSet = uint32_t;
constexpr CpErrorSet cp_error_bit(CpError e) { return 1u << static_cast<uint8_t>(e); }
const char* cp_error_name(CpError error);

// The pipes of A7xx and A8xx (A8xx CP_INTERRUPT_STATUS_GLOBAL order).
enum class CpPipe : uint8_t { Br, Bv, Lpac, Aqe0, Aqe1, DdeBr, DdeBv, Count };
const char* cp_pipe_name(CpPipe pipe);

struct AxxxCpInterrupt {
  bool fence = false;          // RB_INT: retire (14)
  bool software = false;       // SW_INT: CP_INTERRUPT from the stream
  bool ib1 = false, ib2 = false;
  CpErrorSet errors = 0;
};
AxxxCpInterrupt decode_axxx_cp_interrupt(uint32_t status);

// A5xx, A6xx and A7xx CP_INTERRUPT_STATUS: the errors per pipe (A5xx and A6xx have only Br; A7xx adds LPAC bits 8-12 and BV bits 13-17).
struct CpErrorsByPipe {
  CpErrorSet errors[static_cast<uint8_t>(CpPipe::Count)] = {};
  CpErrorSet of(CpPipe pipe) const { return errors[static_cast<uint8_t>(pipe)]; }
  bool any() const;
};
// Bits that the generation does not define are returned in `unknown_bits` (logged, not acted on).
CpErrorsByPipe decode_cp_interrupt_status(Generation generation, uint32_t status, uint32_t* unknown_bits = nullptr);

// A8xx CP_INTERRUPT_STATUS_GLOBAL: per pipe a hardware-fault bit (6:0) and a software-fault bit (22:16).
struct A8xxGlobalStatus {
  uint8_t hw_fault_pipes = 0;   // bit n = CpPipe n
  uint8_t sw_fault_pipes = 0;
};
A8xxGlobalStatus decode_a8xx_global_status(uint32_t status);
// A8xx CP_INTERRUPT_STATUS_PIPE of one pipe (the SWFAULT detail).
CpErrorSet decode_a8xx_pipe_status(uint32_t status);
// A8xx CP_HW_FAULT_STATUS_PIPE: CSF faults (bits 6:0), SQE read-burst overflow (8), event-engine overflow (9), microcode error (10).
struct A8xxHwFault {
  uint8_t csf_faults = 0;   // bit 0 RB, 1 IB1, 2 IB2, 3 IB3, 4 SDS, 5 MRB, 6 VSD
  bool sqe_read_burst_overflow = false, event_engine_overflow = false, ucode_error = false;
};
A8xxHwFault decode_a8xx_hw_fault(uint32_t status);

// CP_PROTECT_STATUS. A6xx and later: register in bits 17:0, bit 20 read, bit 21 CP halted, bit 22 access violation. A5xx: register = bits 19:0
// >> 2, bit 24 write. A3xx/A4xx: the layout is in no source this unit uses (raw value only, `decoded` false).
struct ProtectFault {
  bool decoded = false;
  uint32_t register_offset = 0;   // dword offset
  bool write = false;
  bool halted = false, violation = false;
};
ProtectFault decode_protect_status(Generation generation, uint32_t value);

// The opcode the CP stopped at. A6xx/A7xx: write 1 to CP_SQE_STAT_ADDR, read CP_SQE_STAT_DATA. A5xx: write 0 to CP_PFP_STAT_ADDR and read
// CP_PFP_STAT_DATA twice (the second value), with the offsets passed in (A5xx document). A8xx goes through the pipe aperture (family unit):
// pass the pipe's CP_SQE_STAT_ADDR_PIPE / _DATA_PIPE. Nothing when the generation has no such register and none was passed.
[[nodiscard]] Optional<uint32_t> read_faulting_opcode(driver::IRegisterSpace& registers, Generation generation, uint32_t stat_addr = kNoRegister,
                                                      uint32_t stat_data = kNoRegister);

// --- 15.2 Hang detection ---
inline constexpr uint32_t kHangCheckMs = 500;
inline constexpr uint32_t kHangCheckProgressMs = 250;
inline constexpr uint32_t kHangExtraPeriods = 3;

constexpr bool has_progress_detection(Generation g) { return g != Generation::A4xx; }

struct CpProgress {
  uint64_t ib1_base = 0, ib2_base = 0;
  uint32_t ib1_remaining = 0, ib2_remaining = 0;   // A6xx+: with the dwords already fetched into the ROQ added
  bool operator==(const CpProgress&) const = default;
};
// Reads the IB fetch state. A6xx and later add bits 31:16 of CP_ROQ_AVAIL_IB1 / _IB2 to the remaining sizes.
CpProgress read_cp_progress(driver::IRegisterSpace& registers, Generation generation);

class AdrenoCsHangCheck {
 public:
  AdrenoCsHangCheck(Generation generation, bool has_ifpc) : progress_(has_progress_detection(generation)), ifpc_(has_ifpc) {}
  uint32_t period_ms() const { return progress_ ? kHangCheckProgressMs : kHangCheckMs; }

  enum class Verdict : uint8_t { Idle, Progress, Extended, Hung };
  // One check. `completed` is the ring's memptrs fence, `issued` the last sequence number written. `snapshot` is read_cp_progress() (ignored
  // without progress detection; with IFPC the snapshot is not trusted and counts as progress, so only the extra periods bound the wait).
  Verdict check(uint32_t completed, uint32_t issued, const CpProgress& snapshot);
  void reset() { have_last_ = false, extra_ = 0; }

 private:
  bool progress_, ifpc_;
  bool have_last_ = false;
  uint32_t last_fence_ = 0;
  CpProgress last_snapshot_;
  uint32_t extra_ = 0;
};

// --- 15.3 Recovery ---
// The parts of recovery that belong to the GPU driver.
class IRecoveryHost {
 public:
  // Step 1: count a fault against the submit's queue and VM (`found`), or against the global count.
  virtual void count_fault(bool found, uint64_t cookie) = 0;
  // Step 2: true when the submit's VM is managed by user space (VM_BIND); it is then marked unusable.
  virtual bool vm_is_user_managed(uint64_t cookie) = 0;
  virtual void mark_vm_unusable(uint64_t cookie) = 0;
  // Step 3.
  virtual void capture_crash_dump(uint32_t ring, bool found, uint64_t cookie) = 0;
  // Step 5: power-cycle the GPU and run the whole hardware init again, CP_ME_INIT included.
  [[nodiscard]] virtual bool reinitialize() = 0;
  // Step 6: a submit completed (or was given up: the hung one).
  virtual void retired(uint64_t cookie, uint32_t seqno) = 0;
  // Step 7: run the submit again; `without_commands` when its VM is unusable (the fence still signals).
  virtual void resubmit(uint32_t ring, uint64_t cookie, uint32_t seqno, bool without_commands) = 0;
  virtual bool vm_unusable(uint64_t cookie) = 0;

 protected:
  ~IRecoveryHost() = default;
};

struct RecoveryResult {
  bool reinitialized = false;
  bool blamed_found = false;
  uint64_t blamed_cookie = 0;
  uint32_t retired = 0, resubmitted = 0;
};
// Runs 15.3 for a hang on `hung_ring`. `memptrs[i]` is ring i's memptrs (one per ring of the schedule). Without a successful reinitialisation
// nothing is retired or resubmitted (the caller retries or gives up the device).
[[nodiscard]] RecoveryResult recover(AdrenoCsRingSchedule& schedule, ArrayView<Memptrs* const> memptrs, uint32_t hung_ring, IRecoveryHost& host);

// MSM_PARAM_FAULTS: the global count plus the VM's own (15.3 step 1).
constexpr uint64_t param_faults(uint64_t global, uint64_t vm) { return global + vm; }

}  // namespace hardware::adreno_cs
