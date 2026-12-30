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

// The FIFO interrupt of Turing without GSP-RM (docs/Hardware/Nvidia/TuringAndLater.md 14.2, 5.3, 5.4) on TU10x and TU11x: PFIFO reports
// through bit 8 (0x100) of the PMC stall tree (5.1, 14.1). NvTuringFifoIrq registers that bit with NvTuringIrq (use_pmc / add_pmc):
//
//   - the fast routine (interrupt context) runs MemoryAndFifo's nvmf_gf100_pfifo_intr over INTR_0 & INTR_EN_0 (BIND_ERROR with its
//     0x00252c code, SCHED_ERROR with 0x00254c, CHSW_ERROR written back, every PBDMA of 0x0025a0 with its INTR_0 and INTR_1, the METHOD0
//     NOP and the acknowledgement, RUNLIST written back, NON_STALL, unknown bits masked off), then, for CTXSW_TIMEOUT (bit 1), reads the
//     engine mask 0x002a30 and each engine's CTXSW_TIMEOUT_INFO 0x003200 + 4e and writes the mask back (nvmf_tu102_ctxsw_timeouts:
//     the bit clears at that source). Records whose bits 31:30 are set are not real timeouts and are skipped (14.2);
//   - a PBDMA error with a bit of the Turing kill mask 0xc67fe000 in INTR_0, or CTXNOTVALID (INTR_1 bit 31), kills its channel (10.9;
//     14.2: nouveau treats a CTXNOTVALID channel as killed). For CTXNOTVALID the routine also does step 2 of NVIDIA's sequence before the
//     interrupt is cleared (MemoryAndFifo clears it after reporting it): the channel is disabled (PCCSR_CHANNEL ENABLE_CLR, 5.3) and, when
//     the channel lookup knows its TSG, a preempt of that TSG is started (PREEMPT 0x002634 = 0x01000000 | TSG). The engine and copy
//     context valid bits of TARGET are set by MemoryAndFifo (step 3);
//   - what was found goes into a mailbox; the deferred work (a thread, or the poll loop) empties it and hands one batch to the receiver
//     (INvTuringFifoEvents), which owns the channels and recovers them with nv_turing_recover outside interrupt context, and wakes fence
//     waiters for NON_STALL through INvTuringNonStall.
//
// The mailbox is written only by the fast routine (the PMC walk runs one at a time) and emptied by the work with exchanges, reasons
// first, then the records, as NvTuringRunlistIrq's: a record written after the reasons were taken arrives with a reason of its own in the
// next batch. A record slot that already held a different value when the routine wrote it is reported as lost (the receiver then
// recovers more: the runlists of that engine or PBDMA), so a kill is never dropped.
//
// GA100 and later have runlist blocks instead (14.3, NvTuringRunlistIrq). Under GSP-RM the FIFO is the firmware's.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringIrq.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_turing {

inline constexpr uint32_t kNvTuringPmcFifoBit = 8;                // 5.1: PMC stall bit 8 (0x00000100)
inline constexpr uint32_t kNvTuringFifoEngines = 16;              // 0x002a30 bits: ENGINE_STATUS has 13 entries (5.3)
inline constexpr uint32_t kNvTuringFifoPbdmas = 32;               // 0x0025a0 bits
inline constexpr uint32_t kNvTuringPbdmaKillMask = 0xc67fe000u;   // 5.4, 14.2: Turing PBDMA INTR_0 bits that kill the channel
inline constexpr uint32_t kNvTuringPbdmaCtxNotValid = 1u << 31;   // 5.4: PBDMA INTR_1 CTXNOTVALID
inline constexpr uint32_t kNvTuringPfifoPreempt = 0x002634;       // 5.3: 0x01000000 | TSG ID
inline constexpr uint32_t kNvTuringPreemptTsg = 0x01000000u;
inline constexpr uint32_t kNvTuringPccsrChannel = 0x800004;       // 5.3: + 8 * chid
inline constexpr uint32_t kNvTuringPccsrEnableClr = 1u << 11;

// Reason bits of NvTuringFifoFault::reasons.
inline constexpr uint32_t kNvTuringFifoCtxswTimeout = 1u << 0;   // INTR_0 bit 1 with at least one real record (recover the TSG)
inline constexpr uint32_t kNvTuringFifoFatalPbdma = 1u << 1;     // a PBDMA hit the kill mask (recover its channel's TSG)
inline constexpr uint32_t kNvTuringFifoCtxNotValid = 1u << 2;    // INTR_1 CTXNOTVALID (recover its channel's TSG)
inline constexpr uint32_t kNvTuringFifoPbdmaError = 1u << 3;     // a PBDMA error outside the kill mask (reported, acknowledged)
inline constexpr uint32_t kNvTuringFifoBindError = 1u << 4;      // INTR_0 bit 0 (code in bind_code)
inline constexpr uint32_t kNvTuringFifoSchedError = 1u << 5;     // INTR_0 bit 8 (code in sched_code)
inline constexpr uint32_t kNvTuringFifoChswError = 1u << 6;      // INTR_0 bit 16 (0x00256c in chsw_status)
inline constexpr uint32_t kNvTuringFifoRunlistEvent = 1u << 7;   // INTR_0 bit 30 (0x002a00 in runlist_events): runlist updates done
inline constexpr uint32_t kNvTuringFifoNonStall = 1u << 8;       // INTR_0 bit 31: wake fence waiters
inline constexpr uint32_t kNvTuringFifoMasked = 1u << 9;         // bits this driver does not know, masked off in 0x002140
inline constexpr uint32_t kNvTuringFifoDeviceGone = 1u << 10;    // INTR_0 read all-ones
inline constexpr uint32_t kNvTuringFifoLost = 1u << 11;          // a record was overwritten before the work took it (see *_lost)
inline constexpr uint32_t kNvTuringFifoRecover =
    kNvTuringFifoCtxswTimeout | kNvTuringFifoFatalPbdma | kNvTuringFifoCtxNotValid | kNvTuringFifoLost;

inline constexpr uint32_t kNvTuringFifoNone = 0xffffffffu;   // an empty record slot

// One batch of FIFO interrupts, as the deferred work hands it over.
struct NvTuringFifoFault {
  uint32_t reasons = 0;
  // Per PFIFO engine (the device information engine ID, 5.3 ENGINE_STATUS index): the TSG its CTXSW timeout record asks to recover.
  uint32_t ctxsw_tsg[kNvTuringFifoEngines];
  uint32_t ctxsw_lost = 0;              // engines whose record was overwritten by a different TSG
  // Per PBDMA: the channel of its last killing error (kill mask or CTXNOTVALID).
  uint32_t kill_channel[kNvTuringFifoPbdmas];
  uint32_t kill_lost = 0;               // PBDMAs whose record was overwritten by a different channel
  uint32_t ctxnotvalid = 0;             // PBDMAs whose kill was CTXNOTVALID
  uint32_t last_intr0 = 0, last_intr1 = 0;   // of the last PBDMA error (any PBDMA)
  uint32_t pbdma_errors = 0;            // PBDMA errors outside the kill mask
  uint32_t bind_code = 0;               // 0x00252c [7:0] of the last BIND_ERROR (HostRegisters companion names the codes)
  uint32_t sched_code = 0;              // 0x00254c [7:0]
  uint32_t chsw_status = 0;             // 0x00256c
  uint32_t runlist_events = 0;          // 0x002a00 bits (ORed)
  uint32_t masked = 0;                  // INTR_0 bits masked off (ORed)
  NvTuringFifoFault() {
    for (uint32_t& t : ctxsw_tsg) t = kNvTuringFifoNone;
    for (uint32_t& c : kill_channel) c = kNvTuringFifoNone;
  }
  bool needs_recovery() const { return (reasons & kNvTuringFifoRecover) != 0; }
};

// The receiver of the FIFO interrupts. Runs in the deferred thread (or the poll loop), never in interrupt context, one call at a time.
class INvTuringFifoEvents {
 public:
  virtual void fifo_fault(const NvTuringFifoFault& fault) = 0;

 protected:
  constexpr INvTuringFifoEvents() = default;
  ~INvTuringFifoEvents() = default;
};

// Wakes the waiters of the kernel's fences (10.10) on NON_STALL. Deferred work.
class INvTuringNonStall {
 public:
  virtual void non_stall() = 0;

 protected:
  constexpr INvTuringNonStall() = default;
  ~INvTuringNonStall() = default;
};

// Interrupt context: the TSG of a live channel, for the preempt of 14.2 step 2. No lock, no allocation. `runlist` is the index in
// NvTuringFifo::runlists() on Ampere and later (channel IDs are per runlist) and kNvTuringFifoNone on Turing (channel IDs are global).
class INvTuringChannelLookup {
 public:
  [[nodiscard]] virtual Optional<uint32_t> tsg_of(uint32_t runlist, uint32_t channel) const = 0;

 protected:
  constexpr INvTuringChannelLookup() = default;
  ~INvTuringChannelLookup() = default;
};

class NvTuringFifoIrq final {
 public:
  NvTuringFifoIrq() = default;
  ~NvTuringFifoIrq() { detach(); }
  NvTuringFifoIrq(const NvTuringFifoIrq&) = delete;
  NvTuringFifoIrq& operator=(const NvTuringFifoIrq&) = delete;

  // Switches `irq` to walk the PMC tree too and registers PMC bit 8. Unsupported on a chip other than TU10x/TU11x (or a GSP-owned one);
  // BadArgument for a FIFO that is not ready or an object already attached; Failed when `irq` refuses the PMC tree or the bit. `lookup`
  // and `non_stall` may be null (no preempt before the clear: recovery preempts the runlist itself; no fence wake-up). Everything given
  // must outlive the attachment.
  [[nodiscard]] NvTuringFifoStatus attach(const NvTuringFifo& fifo, NvTuringIrq& irq, driver::IRegisterSpace& bar0, INvTuringFifoEvents& events,
                                          const INvTuringChannelLookup* lookup = nullptr, INvTuringNonStall* non_stall = nullptr);
  // Removes the PMC bit (and waits until no routine of it runs). The mailbox is dropped.
  void detach();
  bool attached() const { return irq_ != nullptr; }

  uint64_t interrupts() const { return __atomic_load_n(&interrupts_, __ATOMIC_RELAXED); }   // fast-routine passes that found something
  uint64_t non_stall_count() const { return __atomic_load_n(&non_stall_, __ATOMIC_RELAXED); }

  static bool fast_entry(void* self, uint32_t bit) { return static_cast<NvTuringFifoIrq*>(self)->fast(bit); }
  static void work_entry(void* self, uint32_t bit) { static_cast<NvTuringFifoIrq*>(self)->work(bit); }

  // The fast routine's PBDMA event (used by its MemoryAndFifo adapter): records an error, and for CTXNOTVALID disables the channel and
  // starts its TSG's preempt before the interrupt is cleared.
  void pbdma_error(uint32_t pbdma, uint32_t channel, uint32_t intr0, uint32_t intr1, bool fatal);

 private:
  bool fast(uint32_t bit);
  void work(uint32_t bit);
  // Stores `value + 1` into a record slot; true when it replaced a different, not yet taken record.
  static bool put_record(uint32_t* slot, uint32_t value);

  nv_memfifo::NvMemFifoChip chip_{};
  NvTuringIrq* irq_ = nullptr;
  driver::IRegisterSpace* bar0_ = nullptr;
  INvTuringFifoEvents* events_ = nullptr;
  const INvTuringChannelLookup* lookup_ = nullptr;
  INvTuringNonStall* non_stall_sink_ = nullptr;
  uint32_t channels_ = 0;   // CFG1: channel IDs of the PCCSR
  // The mailbox (fast routine and work, any core): its own lines.
  alignas(kCacheLineBytes) uint32_t reasons_ = 0;
  uint32_t ctxsw_lost_ = 0, kill_lost_ = 0, ctxnotvalid_ = 0;
  uint32_t last_intr0_ = 0, last_intr1_ = 0, pbdma_errors_ = 0;
  uint32_t bind_code_ = 0, sched_code_ = 0, chsw_status_ = 0, runlist_events_ = 0, masked_ = 0;
  uint32_t non_stall_pending_ = 0;
  uint64_t interrupts_ = 0, non_stall_ = 0;
  uint32_t ctxsw_tsg_[kNvTuringFifoEngines] = {};      // TSG + 1, 0 for none
  uint32_t kill_channel_[kNvTuringFifoPbdmas] = {};    // channel + 1, 0 for none
};

}  // namespace hardware::nv_turing
