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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringRecovery.hpp"

namespace hardware::nv_turing {

using S = NvTuringFifoStatus;

namespace {

constexpr uint64_t kInstanceAlign = 0xfff;     // instance blocks are 4 KiB aligned (10.2)
constexpr uint32_t kGenerationMask = 0x7f;     // tag bits 7:1
constexpr uint32_t kRecoverBatch = 64;         // nv_turing_recover's channel limit
constexpr uint8_t kApertureMask = 0x3;         // 9.7 word 0 bits 9:8

uint64_t load(const uint64_t& word) { return __atomic_load_n(&word, __ATOMIC_ACQUIRE); }
void store(uint64_t& word, uint64_t value) { __atomic_store_n(&word, value, __ATOMIC_RELEASE); }
void bump(uint64_t& counter) { __atomic_fetch_add(&counter, 1, __ATOMIC_RELAXED); }

constexpr uint32_t kIdentValid = 1u << 31;
uint32_t ident_of(uint32_t runlist, uint32_t tsg, uint32_t channel) {
  return kIdentValid | ((runlist & 0xf) << 24) | ((tsg & 0xfff) << 12) | (channel & 0xfff);
}

}  // namespace

uint64_t NvTuringRecovery::tag_of(uint64_t instance, uint8_t aperture, uint32_t generation) {
  return (instance & ~kInstanceAlign) | (static_cast<uint64_t>(aperture & kApertureMask) << 8) |
         (static_cast<uint64_t>(generation & kGenerationMask) << 1) | 1u;
}

NvTuringFifoStatus NvTuringRecovery::init(ArrayView<NvTuringRunlist* const> runlists, ArrayView<NvTuringChannelSlot> slots,
                                          driver::IRegisterSpace& bar0, driver::ITimeSource& time, INvTuringRecoveryEvents& events) {
  if (slots.size() == 0 || runlists.size() == 0 || runlists.size() > kNvTuringMaxRunlists) [[unlikely]] return S::BadArgument;
  for (NvTuringRunlist* runlist : runlists) {
    if (runlist != nullptr && !runlist->ready()) [[unlikely]] return S::BadArgument;
  }
  for (NvTuringChannelSlot& slot : slots) {
    store(slot.tag, 0);
    store(slot.pending, 0);
    __atomic_store_n(&slot.ident, 0u, __ATOMIC_RELEASE);
    slot.channel = nullptr;
    slot.runlist = 0;
    slot.causes = 0;
    slot.generation = 0;
  }
  runlist_count_ = static_cast<uint32_t>(runlists.size());
  for (uint32_t i = 0; i < kNvTuringMaxRunlists; ++i) runlists_[i] = i < runlist_count_ ? runlists[i] : nullptr;
  slots_ = slots;
  bar0_ = &bar0;
  time_ = &time;
  events_ = &events;
  used_ = 0;
  return S::Ok;
}

NvTuringFifoStatus NvTuringRecovery::add(NvTuringChannel& channel) {
  if (events_ == nullptr || !channel.live() || channel.killed()) [[unlikely]] return S::BadArgument;
  if ((channel.instance_address() & kInstanceAlign) != 0) [[unlikely]] return S::BadArgument;
  uint32_t index = kNvTuringMaxRunlists;
  for (uint32_t i = 0; i < runlist_count_; ++i) index = runlists_[i] == channel.runlist() && channel.runlist() != nullptr ? i : index;
  if (index == kNvTuringMaxRunlists) [[unlikely]] return S::BadArgument;
  NvTuringChannelSlot* free_slot = nullptr;
  for (NvTuringChannelSlot& slot : slots_) {
    if (slot.channel == nullptr) {
      if (free_slot == nullptr) free_slot = &slot;
      continue;
    }
    // Channel instance blocks are VRAM (NvTuringChannelConfig), aperture 0.
    if (slot.channel == &channel || (load(slot.tag) & ~uint64_t{kInstanceAlign}) == channel.instance_address()) [[unlikely]] {
      return S::BadArgument;
    }
  }
  if (free_slot == nullptr) [[unlikely]] return S::NoRoom;
  free_slot->generation = (free_slot->generation + 1) & kGenerationMask;
  free_slot->channel = &channel;
  free_slot->runlist = index;
  free_slot->causes = 0;
  // A pending mark left from the slot's last channel stays: run_pending sees its tag differ and drops it (counted as stale).
  store(free_slot->tag, tag_of(channel.instance_address(), 0, free_slot->generation));
  __atomic_store_n(&free_slot->ident, ident_of(index, channel.tsg(), channel.id()), __ATOMIC_RELEASE);
  ++used_;
  return S::Ok;
}

bool NvTuringRecovery::remove(NvTuringChannel& channel) {
  for (NvTuringChannelSlot& slot : slots_) {
    if (slot.channel != &channel) continue;
    // The tag first: a sink that reads it from now on finds nothing; one that matched before stores a tag that no longer matches.
    store(slot.tag, 0);
    __atomic_store_n(&slot.ident, 0u, __ATOMIC_RELEASE);
    slot.channel = nullptr;
    slot.causes = 0;
    --used_;
    return true;
  }
  return false;
}

NvTuringChannel* NvTuringRecovery::find_instance(uint64_t instance, uint8_t aperture) const {
  if ((instance & kInstanceAlign) != 0) return nullptr;
  for (const NvTuringChannelSlot& slot : slots_) {
    const uint64_t tag = load(slot.tag);
    if (slot.channel != nullptr && (tag & ~uint64_t{kInstanceAlign}) == instance && ((tag >> 8) & kApertureMask) == aperture) {
      return slot.channel;
    }
  }
  return nullptr;
}

NvTuringChannel* NvTuringRecovery::find_channel(uint32_t runlist, uint32_t channel_id) const {
  for (const NvTuringChannelSlot& slot : slots_) {
    if (slot.channel != nullptr && slot.runlist == runlist && slot.channel->id() == channel_id) return slot.channel;
  }
  return nullptr;
}

void NvTuringRecovery::fault(const NvTuringFault& fault) {
  if (fault.action != NvTuringFaultAction::RecoverChannel) return;
  bump(faults_);
  const uint64_t instance = fault.entry.instance & ~kInstanceAlign;
  const uint64_t aperture = fault.entry.instance_aperture & kApertureMask;
  for (NvTuringChannelSlot& slot : slots_) {
    const uint64_t tag = load(slot.tag);
    if (tag == 0 || (tag & ~uint64_t{kInstanceAlign}) != instance || ((tag >> 8) & kApertureMask) != aperture) continue;
    store(slot.pending, tag);
    __atomic_store_n(&pending_hint_, 1u, __ATOMIC_RELEASE);
    return;
  }
  bump(unmatched_);
}

uint32_t NvTuringRecovery::mark_tsg(uint32_t index, uint32_t tsg, uint32_t causes, const NvTuringChannel* cause) {
  uint32_t marked = 0;
  for (NvTuringChannelSlot& slot : slots_) {
    NvTuringChannel* channel = slot.channel;
    if (channel == nullptr || slot.runlist != index || channel->killed() || !channel->live() || channel->tsg() != tsg) continue;
    slot.causes |= cause == nullptr || cause == channel ? causes : kNvTuringKillTsg;
    ++marked;
  }
  return marked;
}

NvTuringFifoStatus NvTuringRecovery::recover_marked(uint32_t index) {
  NvTuringRunlist* runlist = runlists_[index];
  S first = S::Ok;
  bool more = true;
  while (more) {
    more = false;
    NvTuringChannel* batch[kRecoverBatch];
    NvTuringChannelSlot* owners[kRecoverBatch];
    uint32_t n = 0;
    for (NvTuringChannelSlot& slot : slots_) {
      if (slot.causes == 0 || slot.runlist != index || slot.channel == nullptr) continue;
      if (slot.channel->killed() || !slot.channel->live()) {
        slot.causes = 0;   // killed meanwhile (an earlier batch): nothing left to do
        continue;
      }
      if (n == kRecoverBatch) {
        more = true;
        break;
      }
      owners[n] = &slot;
      batch[n++] = slot.channel;
    }
    if (n == 0) break;
    NvTuringRecoveryReport report;
    const S result = runlist == nullptr ? S::BadArgument
                                        : nv_turing_recover(*runlist, *bar0_, *time_, ArrayView<NvTuringChannel* const>(batch, n), &report);
    bump(recoveries_);
    if (result != S::Ok) [[unlikely]] {
      bump(failures_);
      if (first == S::Ok) first = result;
    }
    for (uint32_t i = 0; i < n; ++i) {
      const uint32_t causes = owners[i]->causes;
      owners[i]->causes = 0;
      if (batch[i]->killed()) {
        bump(channels_killed_);
        events_->channel_killed(*batch[i], causes);
      }
    }
    if (runlist != nullptr) events_->runlist_recovered(runlist->info(), report.steps.engines_reset, result);
    // A refused recovery (BadArgument, Unsupported) killed nothing: do not loop on the same channels.
    if (result == S::BadArgument || result == S::Unsupported) [[unlikely]] break;
  }
  // Whatever stayed marked (a refused batch) is not retried by a later, unrelated recovery.
  for (NvTuringChannelSlot& slot : slots_) {
    if (slot.runlist == index) slot.causes = 0;
  }
  return first;
}

NvTuringFifoStatus NvTuringRecovery::run_pending() {
  if (events_ == nullptr) [[unlikely]] return S::BadArgument;
  kernel::ScopedMutex hold(lock_);
  // The hint is cleared before the slots are read: a fault marked after this is seen by this pass or leaves the hint set for the next.
  __atomic_store_n(&pending_hint_, 0u, __ATOMIC_SEQ_CST);
  bool marked[kNvTuringMaxRunlists] = {};
  for (NvTuringChannelSlot& slot : slots_) {
    const uint64_t pending = __atomic_exchange_n(&slot.pending, uint64_t{0}, __ATOMIC_ACQ_REL);
    if (pending == 0) continue;
    if (slot.channel == nullptr || pending != load(slot.tag)) {
      bump(stale_);
      continue;
    }
    if (slot.channel->killed() || !slot.channel->live()) continue;
    if (mark_tsg(slot.runlist, slot.channel->tsg(), kNvTuringKillMmuFault, slot.channel) != 0) marked[slot.runlist] = true;
  }
  S first = S::Ok;
  for (uint32_t i = 0; i < runlist_count_; ++i) {
    if (!marked[i]) continue;
    const S result = recover_marked(i);
    if (result != S::Ok && first == S::Ok) [[unlikely]] first = result;
  }
  return first;
}

void NvTuringRecovery::runlist_fault(const NvTuringRunlistInfo& runlist, const NvTuringRunlistFault& fault) {
  if (events_ == nullptr || !fault.needs_recovery()) return;
  kernel::ScopedMutex hold(lock_);
  const uint32_t index = fault.runlist;
  if (index >= runlist_count_ || runlists_[index] == nullptr) [[unlikely]] return;
  const NvTuringRunlistInfo& ours = runlists_[index]->info();
  if (ours.id != runlist.id || ours.block != runlist.block) [[unlikely]] return;
  bool records = false;
  bool marked = false;
  if ((fault.reasons & kNvTuringRlCtxswTimeout) != 0) {
    for (const uint32_t tsg : fault.ctxsw_tsg) {
      if (tsg == kNvTuringRlNone) continue;
      records = true;
      marked |= mark_tsg(index, tsg, kNvTuringKillCtxswTimeout, nullptr) != 0;
    }
  }
  if ((fault.reasons & kNvTuringRlFatalPbdma) != 0) {
    for (const uint32_t id : fault.fatal_channel) {
      if (id == kNvTuringRlNone) continue;
      records = true;
      NvTuringChannel* channel = find_channel(index, id);
      if (channel != nullptr && channel->live() && !channel->killed()) {
        marked |= mark_tsg(index, channel->tsg(), kNvTuringKillFatalPbdma, channel) != 0;
      }
    }
  }
  // BAD_TSG names no TSG, and a reason may arrive without its record (NvTuringRunlistIrq's mailbox): the whole runlist.
  const bool whole = (fault.reasons & kNvTuringRlBadTsg) != 0 || !records;
  if (whole) {
    for (NvTuringChannelSlot& slot : slots_) {
      if (slot.channel == nullptr || slot.runlist != index || slot.channel->killed() || !slot.channel->live()) continue;
      slot.causes |= kNvTuringKillRunlist;
      marked = true;
    }
  }
  if (marked) (void)recover_marked(index);
}

Optional<uint32_t> NvTuringRecovery::tsg_of(uint32_t runlist, uint32_t channel) const {
  for (const NvTuringChannelSlot& slot : slots_) {
    const uint32_t ident = __atomic_load_n(&slot.ident, __ATOMIC_ACQUIRE);
    if ((ident & kIdentValid) == 0 || (ident & 0xfff) != channel) continue;
    if (runlist != kNvTuringFifoNone && ((ident >> 24) & 0xf) != runlist) continue;
    return (ident >> 12) & 0xfff;
  }
  return {};
}

uint32_t NvTuringRecovery::mark_runlist(uint32_t index, uint32_t causes) {
  uint32_t marked = 0;
  for (NvTuringChannelSlot& slot : slots_) {
    if (slot.channel == nullptr || slot.runlist != index || slot.channel->killed() || !slot.channel->live()) continue;
    slot.causes |= causes;
    ++marked;
  }
  return marked;
}

uint32_t NvTuringRecovery::runlist_of_engine(uint32_t engine) const {
  for (uint32_t i = 0; i < runlist_count_; ++i) {
    if (runlists_[i] == nullptr) continue;
    const NvTuringRunlistInfo& info = runlists_[i]->info();
    for (uint32_t k = 0; k < info.engine_count && k < kNvTuringMaxRunlistEngines; ++k) {
      if (info.engines[k] == engine) return i;
    }
  }
  return kNvTuringMaxRunlists;
}

void NvTuringRecovery::fifo_fault(const NvTuringFifoFault& fault) {
  if (events_ == nullptr || !fault.needs_recovery()) return;
  kernel::ScopedMutex hold(lock_);
  bool marked[kNvTuringMaxRunlists] = {};
  // CTXSW timeouts: the TSG on the runlist of the engine that timed out (14.2).
  for (uint32_t e = 0; e < kNvTuringFifoEngines; ++e) {
    const uint32_t tsg = fault.ctxsw_tsg[e];
    const bool lost = ((fault.ctxsw_lost >> e) & 1u) != 0;
    if (tsg == kNvTuringFifoNone && !lost) continue;
    const uint32_t index = runlist_of_engine(e);
    for (uint32_t i = 0; i < runlist_count_; ++i) {
      // An engine no runlist of the table serves: its TSG is looked for on every runlist (TSG IDs are global on Turing).
      if (index != kNvTuringMaxRunlists && i != index) continue;
      if (tsg != kNvTuringFifoNone) marked[i] |= mark_tsg(i, tsg, kNvTuringKillCtxswTimeout, nullptr) != 0;
      if (lost) marked[i] |= mark_runlist(i, kNvTuringKillRunlist) != 0;
    }
  }
  // Killing PBDMA errors: the TSG of the channel (channel IDs are global on Turing: any runlist of the table).
  for (uint32_t p = 0; p < kNvTuringFifoPbdmas; ++p) {
    const uint32_t id = fault.kill_channel[p];
    if (id != kNvTuringFifoNone) {
      const uint32_t cause = ((fault.ctxnotvalid >> p) & 1u) != 0 ? kNvTuringKillCtxNotValid : kNvTuringKillFatalPbdma;
      for (NvTuringChannelSlot& slot : slots_) {
        NvTuringChannel* channel = slot.channel;
        if (channel == nullptr || channel->id() != id || !channel->live() || channel->killed()) continue;
        marked[slot.runlist] |= mark_tsg(slot.runlist, channel->tsg(), cause, channel) != 0;
        break;
      }
    }
    if (((fault.kill_lost >> p) & 1u) == 0) continue;
    // A lost record: every runlist that PBDMA serves.
    for (uint32_t i = 0; i < runlist_count_; ++i) {
      if (runlists_[i] != nullptr && ((runlists_[i]->info().pbdma_mask >> p) & 1u) != 0) {
        marked[i] |= mark_runlist(i, kNvTuringKillRunlist) != 0;
      }
    }
  }
  for (uint32_t i = 0; i < runlist_count_; ++i) {
    if (marked[i]) (void)recover_marked(i);
  }
}

NvTuringRecoveryCounts NvTuringRecovery::counts() const {
  NvTuringRecoveryCounts c;
  c.faults = __atomic_load_n(&faults_, __ATOMIC_RELAXED);
  c.unmatched = __atomic_load_n(&unmatched_, __ATOMIC_RELAXED);
  c.stale = __atomic_load_n(&stale_, __ATOMIC_RELAXED);
  c.recoveries = __atomic_load_n(&recoveries_, __ATOMIC_RELAXED);
  c.channels_killed = __atomic_load_n(&channels_killed_, __ATOMIC_RELAXED);
  c.failures = __atomic_load_n(&failures_, __ATOMIC_RELAXED);
  return c;
}

}  // namespace hardware::nv_turing
