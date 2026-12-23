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

// PFIFO and PBDMA interrupts of Maxwell and Pascal, the MMU fault decode and the channel recovery (docs/Hardware/Nvidia/MaxwellPascal.md
// sections 5.8, 14.3 and 14.4, with the Kepler handling NVE0Kepler.md 14.3 and 15.7 that 14.3 builds on):
//
//   - the fault-unit read-out (0x00259c, 0x002800 + 0x10u) and the info word in its Maxwell and Pascal layouts, with the reason, hub and
//     GPC client, access and fault-unit names of 14.3 (fixed units per family, the others from PTOP);
//   - the PFIFO interrupt pass: BIND_ERROR with its code, PIO_ERROR, SCHED_ERROR (CTXSW_TIMEOUT starts the forced-fault recovery),
//     CHSW_ERROR written back, FB_FLUSH_TIMEOUT, LB_ERROR, DROPPED_MMU_FAULT, MMU_FAULT, PBDMA_INTR, RUNLIST_EVENT and the non-stall
//     bit; a bit that is not understood is acknowledged and masked off in 0x002140;
//   - each PBDMA as 14.4 says: the software methods of a DEVICE interrupt slot by slot (METHOD0..3 on subchannels 5-7 replaced by a NOP),
//     METHOD0 replaced by the NOP for every other INTR_0 cause (PBENTRY also resets PB_HEADER), INTR_1 with its information words, the
//     status written back, then 0x0025a0 = BIT(n);
//   - the recovery of 14.3 for a channel (its whole TSG): runlist blocked, channels disabled, preempted, taken off the runlist, PBDMAs
//     idle, every engine that still holds them reset, the runlist resubmitted, the runlist fault cleared, the runlist unblocked;
//   - the context-switch timeout of SCHED_ERROR 0x0a: an MMU fault forced on each engine stuck in a context switch, recognised when it
//     arrives (0x002a30 + 4e bit 8) and cleared after the recovery.
//
// nvmaxwell_fifo_intr runs in the interrupt routine (no allocation, no sleeping); the events it calls must not block either: they note
// what happened, and the device runs the recovery (which waits up to 2 s per step) from its deferred work.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"

namespace hardware::nv_maxwell {

// ---- 14.3: MMU faults ----

inline constexpr uint32_t kFaultUnits = 32;   // 0x00259c bits

struct NvMaxwellMmuFault {
  uint32_t unit = 0;            // the fault unit (0x00259c bit)
  uint64_t instance = 0;        // the faulting context's instance block (0x002800 + 0x10u << 12)
  uint64_t address = 0;         // the faulting virtual address
  uint32_t info = 0;            // 0x00280c + 0x10u as read
  uint8_t reason = 0;
  bool hub = false;             // a hub client; else a GPC client of GPC `gpc`
  uint8_t access = 0;           // Maxwell bit 7, Pascal bits 18:16: 0 read, 1 write
  uint8_t client = 0;
  uint8_t gpc = 0;
  int8_t engine = -1;           // the index in NvMaxwellFifoInfo::engines of the engine with this fault ID, -1 for a fixed unit
  bool forced = false;          // raised on purpose by the context-switch timeout recovery (0x002a30 + 4e bit 8)
  const char* unit_name = "UNKNOWN";
  const char* reason_name = "UNKNOWN";
  const char* client_name = "UNKNOWN";
  bool write() const { return access == 1; }
};

const char* nvmaxwell_fault_reason_name(uint32_t reason);
const char* nvmaxwell_fault_hub_client_name(uint32_t client);
const char* nvmaxwell_fault_gpc_client_name(uint32_t client);
// The fixed fault units of 14.3 (Maxwell and Pascal differ), then the engines PTOP gave a fault ID (`fifo` may be null); "UNKNOWN".
const char* nvmaxwell_fault_unit_name(const NvMaxwellChip& chip, const NvMaxwellFifoInfo* fifo, uint32_t unit);
// Decodes the four words of fault unit `unit` (pure). False for a unit past 31.
[[nodiscard]] bool nvmaxwell_decode_fault(const NvMaxwellChip& chip, const NvMaxwellFifoInfo* fifo, uint32_t unit, uint32_t instance_word,
                                          uint32_t address_lo, uint32_t address_hi, uint32_t info, NvMaxwellMmuFault* out);

// ---- Names of the other causes ----

const char* nvmaxwell_pfifo_intr_name(uint32_t bit);     // 5.8: bit number -> name, null for an unnamed bit
const char* nvmaxwell_bind_error_name(uint32_t code);    // 14.3: 1, 2, 3, 5, 6, 0xb
const char* nvmaxwell_pbdma_intr0_name(uint32_t bit);    // 14.4
const char* nvmaxwell_pbdma_intr1_name(uint32_t bit);

inline constexpr uint32_t kPfifoBindError = 1u << 0, kPfifoPioError = 1u << 4, kPfifoSchedError = 1u << 8, kPfifoChswError = 1u << 16;
inline constexpr uint32_t kPfifoFbFlushTimeout = 1u << 23, kPfifoLbError = 1u << 24, kPfifoDroppedMmuFault = 1u << 27;
inline constexpr uint32_t kPfifoMmuFault = 1u << 28, kPfifoPbdma = 1u << 29, kPfifoRunlistEvent = 1u << 30, kPfifoNonStall = 1u << 31;
inline constexpr uint32_t kSchedCtxswTimeout = 0x0a;
inline constexpr uint32_t kPbdmaIntrPbentry = 1u << 18, kPbdmaIntrMethod = 1u << 21, kPbdmaIntrDevice = 1u << 23;
inline constexpr uint32_t kPbdmaFatal = 0xc67fe000u;            // NVE0Kepler.md 14.3: the causes that break the channel
inline constexpr uint32_t kPbdmaMethodNop = 0x80400008u;        // 14.4: VALID | FIRST | the NOP method (nvgpu's named fields)
inline constexpr uint32_t kPbdmaPbHeaderReset = 0x60400000u;    // 14.4: PB_HEADER FIRST | non-incrementing, after PBENTRY

// ---- The interrupt pass ----

// What the handler hands to the device while it runs. No call may block or allocate.
class INvMaxwellFifoEvents {
 public:
  // An MMU fault (BAR faults included). The device looks up the channel (NvMaxwellScheduler::find_instance) and recovers it from its
  // deferred work (nvmaxwell_fifo_recover); a fault with `forced` set ends a context-switch timeout recovery (nvmaxwell_ctxsw_timeout_end).
  virtual void mmu_fault(const NvMaxwellMmuFault& fault) = 0;
  // Fault unit 4 (BAR1) or 5 (BAR2): fix the mapping, then nvmaxwell_bar_fault_recover (14.3).
  virtual void bar_fault(uint32_t bar) = 0;
  // A method for a software object (DEVICE, subchannel 5-7). `method` is the byte offset. True when handled.
  virtual bool software_method(uint32_t pbdma, uint32_t channel, uint32_t subchannel, uint32_t method, uint32_t data) = 0;
  // A PBDMA error other than handled software methods. `fatal`: a cause of kPbdmaFatal, the channel must be recovered.
  virtual void pbdma_error(uint32_t pbdma, uint32_t channel, uint32_t intr0, uint32_t intr1, bool fatal) = 0;
  // SCHED_ERROR code 0x0a: run nvmaxwell_ctxsw_timeout_begin from the deferred work.
  virtual void ctxsw_timeout() = 0;
  // Bit 31: wake fence waiters.
  virtual void non_stall() = 0;

 protected:
  constexpr INvMaxwellFifoEvents() = default;
  ~INvMaxwellFifoEvents() = default;
};

struct NvMaxwellFifoReport {
  NvMaxwellStatus read = NvMaxwellStatus::Ok;   // DeviceLost / PrivError: 0x002100 did not read as data; nothing was written
  uint32_t status = 0;               // 0x002100 & 0x002140
  uint32_t handled = 0;              // bits handled and acknowledged
  uint32_t masked = 0;               // bits not understood: acknowledged and masked off in 0x002140
  uint8_t bind_code = 0;             // 0x00252c bits 7:0
  uint8_t sched_code = 0;            // 0x00254c bits 7:0
  bool ctxsw_timeout = false;
  uint32_t chsw_status = 0;          // 0x00256c as read (and written back)
  uint32_t dropped_units = 0;        // DROPPED_MMU_FAULT: 0x00259c as read
  uint32_t fault_units = 0;          // the units read out and acknowledged
  uint32_t pbdmas = 0;               // the PBDMAs serviced (0x0025a0 bits)
  uint32_t fatal_pbdmas = 0;
  uint32_t software_methods = 0;     // handled
  uint32_t runlist_events = 0;       // 0x002a00 as read (and written back)
  bool non_stall = false;
};

// One pass over 0x002100 & 0x002140. Only the PBDMAs of `fifo.pbdma_mask` are serviced; a 0x0025a0 bit outside it is acknowledged.
void nvmaxwell_fifo_intr(const NvMaxwellChip& chip, const NvMaxwellFifoInfo& fifo, driver::IRegisterSpace& bar0, INvMaxwellFifoEvents& events,
                         NvMaxwellFifoReport* report);

// ---- Recovery (14.3; NVE0Kepler.md 15.7) ----

class INvMaxwellRecoveryHooks {
 public:
  // Reset engine `engine` (an entry of NvMaxwellFifoInfo::engines) through its PMC_ENABLE bit and bring it up again (GR: the PGRAPH init
  // of 7.9 and the context-switch firmware). True when done.
  virtual bool reset_engine(const NvMaxwellEngine& engine) = 0;

 protected:
  constexpr INvMaxwellRecoveryHooks() = default;
  ~INvMaxwellRecoveryHooks() = default;
};

struct NvMaxwellRecoveryReport {
  uint32_t channels = 0;             // channels of the group taken off (killed)
  bool tsg = false;
  uint32_t group = 0;                // the TSG (or the channel)
  uint8_t runlist = 0;
  bool preempt_timed_out = false;
  bool pbdmas_timed_out = false;
  uint32_t engines_reset = 0;        // bit e: fifo.engines[e] was reset
  uint32_t engines_reset_failed = 0;
  uint32_t faulted_engines = 0;      // bit e: its status showed the faulted bit (5.8, bit 30)
};

// Recovers channel `channel` and its whole TSG. The steps go on when a preempt or PBDMA wait runs out (the engine reset is what clears a
// hung engine) and are recorded in the report; the result is the first hard failure (DeviceLost, PrivError, a failed submit, or
// ResetFailed when a hook could not reset an engine).
// BadArgument when the scheduler does not know the channel.
[[nodiscard]] NvMaxwellStatus nvmaxwell_fifo_recover(const NvMaxwellChip& chip, const NvMaxwellFifoInfo& fifo, NvMaxwellScheduler& scheduler,
                                                     driver::IRegisterSpace& bar0, driver::ITimeSource& time, INvMaxwellRecoveryHooks& hooks,
                                                     uint32_t channel, NvMaxwellRecoveryReport* report);

// The context-switch timeout (NVE0Kepler.md 15.7): for every engine whose status shows it busy in a context switch (bits 31 and 15),
// block its runlist, mask SCHED_ERROR in 0x002140, acknowledge it (0x002100 = 0x100), force an MMU fault on the engine (0x002a30 + 4e =
// 0x100 | fault ID), and allow the runlist again. Returns the engines (bit e) the fault was forced on, through `forced`.
[[nodiscard]] NvMaxwellStatus nvmaxwell_ctxsw_timeout_begin(const NvMaxwellFifoInfo& fifo, driver::IRegisterSpace& bar0, uint32_t* forced);
// After the forced fault of engine `engine` was handled (the channel recovered): 0x002a30 + 4e = 0, SCHED_ERROR enabled again.
[[nodiscard]] NvMaxwellStatus nvmaxwell_ctxsw_timeout_end(const NvMaxwellFifoInfo& fifo, driver::IRegisterSpace& bar0, uint32_t engine);

}  // namespace hardware::nv_maxwell
