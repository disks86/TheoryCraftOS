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

// The Ampere runlist interrupts of the non-GSP path (docs/Hardware/Nvidia/TuringAndLater.md 14.3) on GA102 to GA107: every runlist block
// the FIFO found (NvTuringFifo) raises its own vector, `rd32(base + 0x160) & 0xfff`, in the vector tree of 14.1. NvTuringRunlistIrq
// registers each of those vectors with NvTuringIrq:
//
//   - the fast routine (interrupt context) runs MemoryAndFifo's nvmf_ga100_runlist_intr on interrupt tree 0 for every runlist on the
//     vector (tree 0 enable 0x000f1307 is set by the FIFO set-up; tree 1 is unused, as in nouveau): the CTXSW timeout records of bits
//     0-2, TSG / runlist preempt complete, BAD_TSG with its +0x174 code, both PBDMAs of the block (bits 16-19) with the GA100+ fatal mask,
//     write-1-to-clear of what it handled, bits it does not know disabled through +0x140, and INTR_RETRIGGER (+0x180). What it found is
//     left in the runlist's mailbox;
//   - the deferred work (a thread, or the poll loop) empties each mailbox and hands it to the receiver (INvTuringRunlistEvents), which
//     owns the runlists and channels and recovers them (10.9, nv_turing_recover) outside interrupt context.
//
// The mailbox is a set of independent atomic words, written only by the fast routine (the vector tree walk runs one at a time) and
// emptied by the work with exchanges: the reason bits are taken first, then the records, so a record written after the reasons were
// taken arrives with a reason bit of its own in the next batch. A batch may therefore carry a reason without its record (the receiver
// then recovers the whole runlist, which 10.9 allows), never a record that is lost.
//
// Turing (TU10x, TU11x) has no runlist blocks: its FIFO interrupt is the PMC FIFO bit (14.2), not this path.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFifoInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringFifoIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringIrq.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::nv_turing {

// Reason bits of NvTuringRunlistFault::reasons.
inline constexpr uint32_t kNvTuringRlCtxswTimeout = 1u << 0;            // bits 0-2: a context switch timed out (recover the TSG)
inline constexpr uint32_t kNvTuringRlBadTsg = 1u << 1;                  // bit 12: a malformed TSG entry (recover the runlist)
inline constexpr uint32_t kNvTuringRlFatalPbdma = 1u << 2;              // a PBDMA hit a bit of the fatal mask or CTXNOTVALID (recover its channel)
inline constexpr uint32_t kNvTuringRlPbdmaError = 1u << 3;              // a PBDMA error outside the fatal mask (reported, acknowledged)
inline constexpr uint32_t kNvTuringRlTsgPreemptComplete = 1u << 4;      // bit 8 (informational: preempts are polled at +0x098)
inline constexpr uint32_t kNvTuringRlRunlistPreemptComplete = 1u << 5;  // bit 9 (informational)
inline constexpr uint32_t kNvTuringRlMasked = 1u << 6;                  // bits this driver does not know, disabled on tree 0
inline constexpr uint32_t kNvTuringRlDeviceGone = 1u << 7;              // INTR_0 read all-ones
// The reasons that require recovery (10.9).
inline constexpr uint32_t kNvTuringRlRecover = kNvTuringRlCtxswTimeout | kNvTuringRlBadTsg | kNvTuringRlFatalPbdma;

inline constexpr uint32_t kNvTuringRlNone = 0xffffffffu;   // an empty TSG or channel slot of NvTuringRunlistFault

// One batch of a runlist's interrupts, as the deferred work hands it over.
struct NvTuringRunlistFault {
  uint32_t runlist = 0;                     // index in NvTuringFifo::runlists()
  uint32_t reasons = 0;                     // kNvTuringRl* bits
  // Per runlist engine 0-2 (GR and GRCE0/1 on the graphics runlist): the TSG a CTXSW timeout record asks to recover, or kNvTuringRlNone.
  uint32_t ctxsw_tsg[3] = {kNvTuringRlNone, kNvTuringRlNone, kNvTuringRlNone};
  // Per PBDMA 0/1 of the block: the channel of its last fatal error, or kNvTuringRlNone.
  uint32_t fatal_channel[2] = {kNvTuringRlNone, kNvTuringRlNone};
  uint32_t pbdma_intr0[2] = {};             // INTR_0 of the last error of each PBDMA (fatal or not)
  uint32_t pbdma_intr1[2] = {};
  uint32_t bad_tsg_code = 0;                // +0x174 [3:0] of the last BAD_TSG (nvmf_ga100_bad_tsg_name)
  uint32_t pbdma_errors = 0;                // PBDMA errors outside the fatal mask in this batch
  uint32_t masked = 0;                      // INTR_0 bits disabled for want of a handler (ORed over the batch)
  bool needs_recovery() const { return (reasons & kNvTuringRlRecover) != 0; }
};

// The receiver of the runlist interrupts. Runs in the deferred thread (or the poll loop), never in interrupt context, one call at a time.
class INvTuringRunlistEvents {
 public:
  virtual void runlist_fault(const NvTuringRunlistInfo& runlist, const NvTuringRunlistFault& fault) = 0;

 protected:
  constexpr INvTuringRunlistEvents() = default;
  ~INvTuringRunlistEvents() = default;
};

class NvTuringRunlistIrq final {
 public:
  NvTuringRunlistIrq() = default;
  ~NvTuringRunlistIrq() { detach(); }
  NvTuringRunlistIrq(const NvTuringRunlistIrq&) = delete;
  NvTuringRunlistIrq& operator=(const NvTuringRunlistIrq&) = delete;

  // Registers the vector of every runlist of `fifo` with `irq` (runlists sharing a vector share one registration). Unsupported on a chip
  // without runlist blocks (Turing) or a GSP-owned one; BadArgument for a FIFO that is not ready, one already attached, or a runlist whose
  // vector is above the 256 of the tree; Failed when `irq` refuses a vector (stopped, or the vector is someone else's). All or nothing:
  // on failure every vector registered so far is removed again. `lookup` (may be null) gives the TSG of a CTXNOTVALID channel so its
  // preempt starts before the interrupt is cleared (14.2 step 2). `irq`, `bar0`, `events` and `lookup` must outlive the attachment.
  [[nodiscard]] NvTuringFifoStatus attach(const NvTuringFifo& fifo, NvTuringIrq& irq, driver::IRegisterSpace& bar0,
                                          INvTuringRunlistEvents& events, const INvTuringChannelLookup* lookup = nullptr);
  // Removes every vector (and waits until no routine of them runs). The mailboxes are dropped.
  void detach();
  bool attached() const { return irq_ != nullptr; }

  // Teardown of 14.3: clears bit 31 of +0x300 (the runlist's doorbells) on every attached runlist. Dead when BAR0 reads all-ones.
  [[nodiscard]] NvTuringFifoStatus doorbells_off();

  uint32_t runlists() const { return count_; }
  uint64_t interrupts(uint32_t runlist) const;   // fast-routine passes that found something on that runlist

  // The routines given to NvTuringIrq.
  static bool fast_entry(void* self, uint32_t vector) { return static_cast<NvTuringRunlistIrq*>(self)->fast(vector); }
  static void work_entry(void* self, uint32_t vector) { static_cast<NvTuringRunlistIrq*>(self)->work(vector); }

 private:
  // One runlist. The configuration (first part) is written by attach only; the mailbox (own lines) by the fast routine and the work.
  struct alignas(kCacheLineBytes) Runlist {
    NvTuringRunlistInfo info{};
    nv_memfifo::NvMemFifoRunlistBlock block{};
    uint32_t index = 0;
    uint32_t vector = 0;
    alignas(kCacheLineBytes) uint32_t reasons = 0;
    uint32_t ctxsw_tsg[3] = {};       // TSG + 1, 0 for none
    uint32_t fatal_channel[2] = {};   // channel + 1, 0 for none
    uint32_t pbdma_intr0[2] = {};
    uint32_t pbdma_intr1[2] = {};
    uint32_t bad_tsg_code = 0;
    uint32_t pbdma_errors = 0;
    uint32_t masked = 0;
    uint64_t interrupts = 0;
  };
  bool fast(uint32_t vector);
  void work(uint32_t vector);
  void service(Runlist& runlist);
  void remove_vectors();

  nv_memfifo::NvMemFifoChip chip_{};
  NvTuringIrq* irq_ = nullptr;
  driver::IRegisterSpace* bar0_ = nullptr;
  INvTuringRunlistEvents* events_ = nullptr;
  const INvTuringChannelLookup* lookup_ = nullptr;
  uint32_t count_ = 0;
  uint32_t vectors_[kNvTuringMaxRunlists] = {};   // the distinct vectors registered
  uint32_t vector_count_ = 0;
  Runlist runlists_[kNvTuringMaxRunlists];
};

}  // namespace hardware::nv_turing
