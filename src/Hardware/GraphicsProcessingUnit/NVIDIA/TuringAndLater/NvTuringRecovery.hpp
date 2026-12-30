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

// The channel table and the recovery dispatch of the non-GSP path (docs/Hardware/Nvidia/TuringAndLater.md 9.7, 10.9, 14.3):
//
//   - the table of the driver's live channels, found by their instance block (the fault-buffer entry of 9.7 names the faulting context
//     only by its instance block address and aperture) or by runlist and channel ID (the PBDMA records of 14.3);
//   - the fault sink (INvTuringFaultSink): runs in the MMU interrupt, finds the channel of a RecoverChannel fault by its instance block and
//     marks it pending; nothing else happens in interrupt context (10.9's sequence waits up to 2 s);
//   - the runlist receiver (INvTuringRunlistEvents, deferred work): a CTXSW timeout recovers the TSG it names, a fatal PBDMA error the TSG
//     of the channel it names, a BAD_TSG or a recovery reason without its record the whole runlist (10.9 allows recovering more);
//   - the Turing FIFO receiver (INvTuringFifoEvents, deferred work, 14.2): a CTXSW timeout record recovers the TSG it names on the runlist
//     of its engine, a killing PBDMA error (kill mask or CTXNOTVALID) the TSG of the channel it names (Turing channel IDs are global), a
//     lost record every runlist of that engine or PBDMA. A reason whose record is missing was already handled by an earlier batch (the
//     record is always written before its reason), so it recovers nothing more;
//   - the channel lookup (INvTuringChannelLookup, interrupt context): the TSG of a live channel, for the preempt the FIFO interrupt starts
//     before it clears CTXNOTVALID;
//   - run_pending (deferred work): recovers the TSGs of the pending channels, one nv_turing_recover per runlist with every live channel of
//     those TSGs (10.9 step 2: "all channels of the TSG"), and tells the owner (INvTuringRecoveryEvents) which channels were killed and why,
//     and which engines were reset so that it initialises them again (10.9 step 6). The owner writes the channel's error notifier (the
//     user buffer of 17's CHANNEL_ALLOC, which the document gives no layout for) from that call.
//
// Concurrency: the table's slots are written only under the channel lock (`channel_lock()`), which the owner also holds around every
// create, destroy and submit of a channel in the table (recovery changes the runlist and the channels). The fault sink reads the slots
// without the lock: each slot publishes a tag (instance address | aperture | generation | used bit) with release stores, and the sink
// marks a slot pending by storing the tag it matched. The work recovers a slot only if its pending tag is still the slot's tag, so a fault
// that raced with the removal of its channel (and the reuse of the slot) is dropped instead of killing the new channel. The sink never
// dereferences a channel.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringFault.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringFifoIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringRunlistIrq.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_turing {

// Why a channel was killed (bits; a channel can be caught by more than one in a batch).
inline constexpr uint32_t kNvTuringKillMmuFault = 1u << 0;       // a non-replayable MMU fault of its instance block (9.7)
inline constexpr uint32_t kNvTuringKillCtxswTimeout = 1u << 1;   // its TSG timed out on a context switch (14.3 bits 0-2)
inline constexpr uint32_t kNvTuringKillFatalPbdma = 1u << 2;     // a PBDMA hit a fatal error on it or a channel of its TSG (14.3)
inline constexpr uint32_t kNvTuringKillRunlist = 1u << 3;        // the whole runlist was recovered (BAD_TSG, or a reason without a record)
inline constexpr uint32_t kNvTuringKillTsg = 1u << 4;            // another channel of its TSG was the cause (10.9 step 2)
inline constexpr uint32_t kNvTuringKillCtxNotValid = 1u << 5;    // a PBDMA found no valid engine context for it (14.2 CTXNOTVALID)

// The owner of the channels. Called from run_pending / runlist_fault with the channel lock held; must not call back into the recovery.
class INvTuringRecoveryEvents {
 public:
  // `channel` is killed (off the runlist, disabled; every later use answers Killed). `causes` is kNvTuringKill* bits.
  virtual void channel_killed(NvTuringChannel& channel, uint32_t causes) = 0;
  // After one recovery of `runlist`: the engines (bits of the runlist's engine list) that were reset and need initialising again (GR's
  // 7.3 sequence), and the result of nv_turing_recover.
  virtual void runlist_recovered(const NvTuringRunlistInfo& runlist, uint32_t engines_reset, NvTuringFifoStatus result) = 0;

 protected:
  constexpr INvTuringRecoveryEvents() = default;
  ~INvTuringRecoveryEvents() = default;
};

// One slot of the table: the caller's storage, one per channel the driver may hold.
struct NvTuringChannelSlot {
  uint64_t tag = 0;            // atomic: 0 free, else instance address | aperture << 8 | generation << 1 | 1
  uint64_t pending = 0;        // atomic: the tag a fault matched, 0 for none
  uint32_t ident = 0;          // atomic: 0 free, else 1 << 31 | runlist << 24 | TSG << 12 | channel ID (the interrupt-context lookup)
  NvTuringChannel* channel = nullptr;   // channel lock
  uint32_t runlist = 0;        // index in the runlists given to init; channel lock
  uint32_t causes = 0;         // kNvTuringKill* gathered for the next recovery; channel lock
  uint32_t generation = 0;     // channel lock
};

struct NvTuringRecoveryCounts {
  uint64_t faults = 0;            // RecoverChannel faults the sink saw
  uint64_t unmatched = 0;         // faults whose instance block is no channel of the table (another context, a removed channel)
  uint64_t stale = 0;             // pending marks dropped because their slot changed meanwhile
  uint64_t recoveries = 0;        // nv_turing_recover calls
  uint64_t channels_killed = 0;
  uint64_t failures = 0;          // recoveries that did not return Ok (Timeout, Dead, ...)
};

class NvTuringRecovery final : public INvTuringFaultSink, public INvTuringRunlistEvents, public INvTuringFifoEvents,
                               public INvTuringChannelLookup {
 public:
  NvTuringRecovery() = default;
  NvTuringRecovery(const NvTuringRecovery&) = delete;
  NvTuringRecovery& operator=(const NvTuringRecovery&) = delete;

  // `runlists[i]` is the runlist of NvTuringFifo::runlists()[i] (null where the driver keeps none), `slots` the table's storage.
  // BadArgument for no slots, more runlists than kNvTuringMaxRunlists, or a runlist that is not ready. `bar0`, `time`, `events` and the
  // storage must outlive the object.
  [[nodiscard]] NvTuringFifoStatus init(ArrayView<NvTuringRunlist* const> runlists, ArrayView<NvTuringChannelSlot> slots,
                                        driver::IRegisterSpace& bar0, driver::ITimeSource& time, INvTuringRecoveryEvents& events);

  // The channel lock: held by the owner around add, remove and every use of a channel in the table.
  kernel::Mutex& channel_lock() { return lock_; }

  // With the channel lock held. add: a live channel (after create) on one of the runlists; BadArgument for a channel that is not live, on
  // no runlist of the table, already in it, or whose instance block another slot has; NoRoom when every slot is used. remove: before
  // destroy; false when it is not in the table.
  [[nodiscard]] NvTuringFifoStatus add(NvTuringChannel& channel);
  [[nodiscard]] bool remove(NvTuringChannel& channel);
  // With the channel lock held: the channel of an instance block (VRAM aperture 0, 2 coherent, 3 non-coherent), or of a channel ID on a
  // runlist; null when none.
  [[nodiscard]] NvTuringChannel* find_instance(uint64_t instance, uint8_t aperture) const;
  [[nodiscard]] NvTuringChannel* find_channel(uint32_t runlist, uint32_t channel_id) const;
  uint32_t size() const { return used_; }

  // INvTuringFaultSink, interrupt context: a RecoverChannel fault marks its channel pending (no lock, no allocation). Other actions
  // (BAR rebinds, IFB) are not channel faults and are left to the fault buffer's owner.
  void fault(const NvTuringFault& fault) override;
  // Deferred work: whether a fault is waiting for run_pending.
  bool has_pending() const { return __atomic_load_n(&pending_hint_, __ATOMIC_ACQUIRE) != 0; }
  // Deferred work, takes the channel lock: recovers the TSGs of every pending channel (one nv_turing_recover per runlist). Returns the
  // first failure, Ok when everything recovered (or nothing was pending).
  [[nodiscard]] NvTuringFifoStatus run_pending();

  // INvTuringRunlistEvents, deferred work, takes the channel lock.
  void runlist_fault(const NvTuringRunlistInfo& runlist, const NvTuringRunlistFault& fault) override;

  // INvTuringFifoEvents (Turing, 14.2), deferred work, takes the channel lock.
  void fifo_fault(const NvTuringFifoFault& fault) override;

  // INvTuringChannelLookup, interrupt context: the TSG of a live channel of the table (runlist kNvTuringFifoNone: any runlist).
  [[nodiscard]] Optional<uint32_t> tsg_of(uint32_t runlist, uint32_t channel) const override;

  NvTuringRecoveryCounts counts() const;

 private:
  // With the lock held: marks every live channel of `tsg` on runlist `index` with `causes` (kNvTuringKillTsg for those that were not the
  // cause itself); returns how many were marked.
  uint32_t mark_tsg(uint32_t index, uint32_t tsg, uint32_t causes, const NvTuringChannel* cause);
  // With the lock held: recovers the marked channels of runlist `index`.
  [[nodiscard]] NvTuringFifoStatus recover_marked(uint32_t index);
  // With the lock held: marks every live channel of runlist `index` with `causes`; returns how many.
  uint32_t mark_runlist(uint32_t index, uint32_t causes);
  // The index of the runlist serving PFIFO engine `engine` (Turing: the engine ID of the device information table), or
  // kNvTuringMaxRunlists.
  uint32_t runlist_of_engine(uint32_t engine) const;
  static uint64_t tag_of(uint64_t instance, uint8_t aperture, uint32_t generation);

  ArrayView<NvTuringChannelSlot> slots_;
  NvTuringRunlist* runlists_[kNvTuringMaxRunlists] = {};
  uint32_t runlist_count_ = 0;
  driver::IRegisterSpace* bar0_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  INvTuringRecoveryEvents* events_ = nullptr;
  kernel::Mutex lock_;
  uint32_t used_ = 0;
  // Written by the sink (interrupt context) and read by the work: atomics on their own line.
  alignas(kCacheLineBytes) uint32_t pending_hint_ = 0;
  uint64_t faults_ = 0;
  uint64_t unmatched_ = 0;
  // Written under the lock.
  alignas(kCacheLineBytes) uint64_t stale_ = 0;
  uint64_t recoveries_ = 0;
  uint64_t channels_killed_ = 0;
  uint64_t failures_ = 0;
};

}  // namespace hardware::nv_turing
