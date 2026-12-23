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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardJobManager.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardJobs.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRegisters.hpp"

namespace hardware::mali_midgard {

namespace {
namespace jt = desc::enums::JobType;
constexpr uint32_t kFragmentPayloadWord = jobs::kHeaderWords;   // the fragment payload follows the 32-byte header
constexpr uint32_t kTileMask = jobs::kMaxTile;

// The job type a slot must accept for a chain of this kind (JSn_FEATURES bit t, 10.1).
uint32_t job_type_of(const ChainRequest& request) {
  switch (request.kind) {
    case ChainKind::kFragment: return jt::kFragment;
    case ChainKind::kCompute: return jt::kCompute;
    case ChainKind::kVertexTiler: return request.uses_tiler ? jt::kTiler : jt::kVertex;
  }
  return jt::kNull;
}

constexpr uint32_t clamp_tile(uint32_t value, uint32_t low, uint32_t high) {
  const uint32_t raised = value < low ? low : value;
  return raised > high ? high : raised;
}
}  // namespace

const char* job_status_name(JobStatus status) {
  switch (status) {
    case JobStatus::kOk: return "ok";
    case JobStatus::kBadRequest: return "bad chain request";
    case JobStatus::kQueueFull: return "the slot's queue is full";
    case JobStatus::kNotConfigured: return "not configured";
    case JobStatus::kNoCores: return "no shader cores for the chain";
    case JobStatus::kStopped: return "the GPU is stopped";
  }
  return "unknown";
}

const char* chain_outcome_name(ChainOutcome outcome) {
  switch (outcome) {
    case ChainOutcome::kDone: return "done";
    case ChainOutcome::kFault: return "fault";
    case ChainOutcome::kCancelled: return "cancelled";
    case ChainOutcome::kTimedOut: return "timed out";
    case ChainOutcome::kRefused: return "refused";
  }
  return "unknown";
}

uint32_t MaliMidgardJobManager::slot_base(uint32_t slot) const { return reg::slot_base(slot); }

void MaliMidgardJobManager::configure(const Identity& identity, const Features& features, uint64_t available_cores) {
  kernel::ScopedMutex guard(lock_);
  identity_ = identity;
  features_ = features;
  available_cores_ = available_cores & features.shader_present;
  v5_ = identity.job_chain_disambiguation();
  xaffinity_ = identity.has(Feature::kXaffinity);
  erratum_10649_ = identity.has(Issue::kI10649);
  erratum_8987_ = identity.has(Issue::kI8987);
  erratum_8394_ = identity.has(Issue::kI8394);
  erratum_8408_ = identity.has(Issue::kI8408);
  erratum_8401_ = identity.has(Issue::kI8401) || identity.has(Issue::kI9510);
  erratum_6787_ = identity.has(Issue::kI6787);
  erratum_10676_ = identity.has(Issue::kI10676);
  erratum_10817_ = identity.has(Issue::kI10817) || identity.has(Issue::kI10959);
  erratum_10969_ = identity.has(Issue::kI10969);
  erratum_10883_ = identity.has(Issue::kI10883);
  erratum_3542_ = identity.has(Issue::kT76x3542);
  erratum_8316_ = identity.has(Issue::kI8316);
  // 15.1: with two core groups in use, slot 1 gets group 0's cores and slot 2 group 1's, so the two never overlap. A part whose second
  // group is not powered (MaliMidgardControl powers only the first) uses one group.
  group_cores_[0] = available_cores_;
  group_cores_[1] = 0;
  if (features.core_groups >= 2) {
    const uint64_t group0 = core_group_mask(features.shader_present, features.l2_present, 0) & available_cores_;
    const uint64_t group1 = core_group_mask(features.shader_present, features.l2_present, 1) & available_cores_;
    if (group0 != 0 && group1 != 0) {
      group_cores_[0] = group0;
      group_cores_[1] = group1;
    }
  }
  configured_ = true;
}

void MaliMidgardJobManager::set_running(bool running) {
  kernel::ScopedMutex guard(lock_);
  __atomic_store_n(&running_, running, __ATOMIC_RELEASE);
  if (running && configured_) {
    feed_all_locked();
    finish_locked();
  }
}

// --- Slot and affinity (10.1, 15.1).

uint32_t MaliMidgardJobManager::choose_slot_locked(const ChainRequest& request) {
  const uint32_t type = job_type_of(request);
  uint32_t slot = kSlots;
  switch (request.kind) {
    case ChainKind::kFragment: slot = 0; break;
    case ChainKind::kVertexTiler: slot = 1; break;
    case ChainKind::kCompute:
      if (erratum_8987_) {
        slot = 2;   // 8987: compute only on slot 2
      } else if (group_cores_[1] != 0 && features_.slot_accepts(2, type)) {
        // Two core groups: the less loaded of slots 1 and 2 (slot 1 on a tie).
        slot = slots_[2].count < slots_[1].count ? 2 : 1;
      } else {
        slot = 1;
      }
      break;
  }
  if (slot >= kSlots || !features_.slot_accepts(slot, type)) [[unlikely]] return kSlots;
  return slot;
}

uint64_t MaliMidgardJobManager::affinity_locked(const ChainRequest& request, uint32_t slot) const {
  // Point 3: a tiler-only chain needs no shader core with XAFFINITY, core 0 alone without it.
  if (request.tiler_only) return xaffinity_ ? 0 : (available_cores_ & 1);
  const bool two_groups = group_cores_[1] != 0 && !erratum_8987_;
  uint64_t mask = available_cores_;
  if (slot != 0 && two_groups) mask = group_cores_[slot - 1];
  if (request.kind == ChainKind::kCompute && request.coherent_group) {
    // Point 2: the cores of one coherent group: group 0 on slot 1 (and on one-group parts), group 1 on slot 2.
    const uint32_t group = (slot == 2 && two_groups) ? 1 : 0;
    mask = coherent_group_mask(features_, group) & available_cores_;
  }
  // Point 5: without XAFFINITY a chain that uses the tiler must include core 0.
  if (request.uses_tiler && !xaffinity_) mask |= available_cores_ & 1;
  return mask;
}

uint32_t MaliMidgardJobManager::choose_slot(const ChainRequest& request) {
  kernel::ScopedMutex guard(lock_);
  return configured_ ? choose_slot_locked(request) : kSlots;
}

uint64_t MaliMidgardJobManager::affinity_for(const ChainRequest& request, uint32_t slot) {
  kernel::ScopedMutex guard(lock_);
  return slot < kSlots ? affinity_locked(request, slot) : 0;
}

// --- Submission (10.2).

JobStatus MaliMidgardJobManager::submit(const ChainRequest& request, Submission* out) {
  if (!out || !request.space || request.head == 0 || (request.head & (jobs::kJobAlignment - 1)) != 0 || (request.head >> 48) != 0) [[unlikely]]
    return JobStatus::kBadRequest;
  if (request.tiler_only && !request.uses_tiler) [[unlikely]] return JobStatus::kBadRequest;
  kernel::ScopedMutex guard(lock_);
  if (!configured_) [[unlikely]] return JobStatus::kNotConfigured;
  const uint32_t slot = choose_slot_locked(request);
  if (slot >= kSlots) [[unlikely]] return JobStatus::kBadRequest;
  const uint64_t affinity = affinity_locked(request, slot);
  if (affinity == 0 && !(request.tiler_only && xaffinity_)) [[unlikely]] return JobStatus::kNoCores;
  Slot& s = slots_[slot];
  if (s.count >= kSlotQueueDepth) [[unlikely]] return JobStatus::kQueueFull;
  Entry& e = s.at(s.count);
  e = Entry{};
  e.space = request.space;
  e.head = e.original_head = request.head;
  e.affinity = affinity;
  e.fragment_descriptor = request.fragment_descriptor;
  e.context = request.context;
  e.kind = request.kind;
  e.uses_tiler = request.uses_tiler;
  e.writes_afbc = request.writes_afbc;
  e.group1_only = group_cores_[1] != 0 && affinity != 0 && (affinity & ~group_cores_[1]) == 0;
  e.fence = timelines_[slot].create();   // under the job lock: fences are created in ring order
  ++s.count;
  out->slot = slot;
  out->fence = e.fence;
  last_activity_us_ = time_.now_us();
  feed_all_locked();   // (all slots: 8987 may hold one back for another)
  finish_locked();
  return JobStatus::kOk;
}

driver::FenceStatus MaliMidgardJobManager::wait(const Submission& submission, uint64_t timeout_us) {
  if (submission.slot >= kSlots) [[unlikely]] return driver::FenceStatus::Failed;
  return timelines_[submission.slot].wait(submission.fence, timeout_us);
}

bool MaliMidgardJobManager::finished(const Submission& submission) const {
  return submission.slot < kSlots && timelines_[submission.slot].finished(submission.fence);
}

bool MaliMidgardJobManager::may_feed_locked(uint32_t slot) const {
  if (!running() || in_reset_) return false;
  if (!erratum_8987_) return true;
  // 8987: slot 2 never runs at the same time as slots 0 and 1. They take turns: slot 2 runs once 0 and 1 are empty, and after slot 2 ran,
  // waiting chains of slots 0 and 1 go first.
  const bool waiting01 = slots_[0].count > slots_[0].hardware || slots_[1].count > slots_[1].hardware;
  if (slot == 2) return slots_[0].hardware == 0 && slots_[1].hardware == 0 && !(favor_slots01_ && waiting01);
  return slots_[2].hardware == 0 && !(slots_[2].count > 0 && !favor_slots01_);
}

void MaliMidgardJobManager::feed_all_locked() {
  for (uint32_t slot = 0; slot < kSlots; ++slot) feed_locked(slot);
  update_busy_locked(time_.now_us());
}

void MaliMidgardJobManager::feed_locked(uint32_t slot) {
  Slot& s = slots_[slot];
  const uint32_t limit = v5_ ? 2 : 1;   // 10.2 step 1: one chain per slot without job-chain disambiguation
  while (s.hardware < s.count) {
    Entry& e = s.at(s.hardware);
    const bool refused = e.killed || e.space->faulted();
    if (refused) {
      // Completes only from the front, to keep the slot's fences in order.
      if (s.hardware != 0) break;
      if (e.killed) complete_front_locked(slot, ChainOutcome::kCancelled, reg::kExceptionTerminated, 0);
      else complete_front_locked(slot, ChainOutcome::kRefused, 0, 0);
      continue;
    }
    if (!may_feed_locked(slot) || s.hardware >= limit) break;
    if (registers_.read32(slot_base(slot) + reg::kJsCommandNext) != 0) break;   // the NEXT registers are taken
    if (!start_locked(slot, e)) {
      if (e.killed) continue;   // it can never run: completed from the front above
      break;
    }
    ++s.hardware;
    if (slot != 2) favor_slots01_ = false;
  }
}

bool MaliMidgardJobManager::start_locked(uint32_t slot, Entry& entry) {
  if (!entry.bound) {
    uint32_t as = 0;
    const BindStatus bind = binder_.acquire(*entry.space, &as);
    if (bind != BindStatus::kOk) [[unlikely]] {
      if (bind == BindStatus::kTimeout) request_reset(kResetAddressSpace);
      if (bind == BindStatus::kNotReady) entry.killed = true;   // the space has no page table: it can never run
      return false;   // kBusy, kPoweredOff: it waits for an AS (another chain's completion feeds again)
    }
    entry.as = as;
    entry.bound = true;
  }
  write_next_locked(slot, entry);
  return true;
}

void MaliMidgardJobManager::write_next_locked(uint32_t slot, Entry& entry) {
  Slot& s = slots_[slot];
  const uint32_t base = slot_base(slot);
  entry.flag = v5_ && (s.sequence & 1) != 0;
  ++s.sequence;
  uint32_t config = (entry.as & 0xF) | kConfigFlushes | kConfigPriority;
  if (erratum_10649_) config |= 1u << reg::kJsConfig_StartMmu.shift;
  if (entry.flag) config |= 1u << reg::kJsConfig_JobChainFlag.shift;
  // Steps 2 to 5: HEAD, AFFINITY and CONFIG of the NEXT registers, then START.
  registers_.write64_split(base + reg::kJsHeadNextLo, entry.head);
  registers_.write64_split(base + reg::kJsAffinityNextLo, entry.affinity);
  registers_.write32(base + reg::kJsConfigNext, config);
  registers_.write32(base + reg::kJsCommandNext, reg::kJsCommandStart);
  entry.cancelled_next = false;
  entry.started_us = time_.now_us();
  entry.clocked = entry.ran = true;
}

void MaliMidgardJobManager::leave_hardware_locked(Entry& entry) {
  if (!entry.bound) return;
  if (entry.soft_stopped && erratum_8316_) binder_.end_unlock_ticks(entry.as);
  binder_.release(entry.as);
  entry.bound = false;
}

void MaliMidgardJobManager::complete_front_locked(uint32_t slot, ChainOutcome outcome, uint8_t code, uint64_t fault_head) {
  Slot& s = slots_[slot];
  if (s.count == 0) [[unlikely]] return;
  Entry& e = s.at(0);
  if (e.killed && (outcome == ChainOutcome::kDone || outcome == ChainOutcome::kFault)) {
    // A chain of a killed context that ran to its end anyway (8394 forbade the hard stop, or it finished first).
    outcome = ChainOutcome::kCancelled;
  }
  leave_hardware_locked(e);
  if (s.hardware > 0) --s.hardware;
  // (Every completion pops a ring entry, and the rings hold no more than the record: it cannot fill within one operation. Should it, the
  // records so far are finished first.)
  if (pending_.count >= kSlots * kSlotQueueDepth) [[unlikely]] finish_locked();
  ChainCompletion& c = pending_.completions[pending_.count++];
  c.fence = e.fence;
  c.slot = slot;
  c.context = e.context;
  c.outcome = outcome;
  c.code = code;
  c.fault_head = fault_head;
  const bool ran = outcome != ChainOutcome::kRefused && !(outcome == ChainOutcome::kCancelled && !e.ran);
  // 6787: a chain that did not end with DONE did not flush its caches. 10676: one that ran only on core group 1 did not either.
  if (ran && erratum_6787_ && outcome != ChainOutcome::kDone) pending_.clean_6787 = true;
  if (ran && erratum_10676_ && e.group1_only) pending_.clean_10676 = true;
  if (slot == 2) favor_slots01_ = true;
  e = Entry{};
  s.first = (s.first + 1) % kSlotQueueDepth;
  --s.count;
  if (s.hardware > 0) s.at(0).started_us = time_.now_us();   // the NEXT chain is the current one now: its watchdog starts
  last_activity_us_ = time_.now_us();
}

bool MaliMidgardJobManager::rerun_10969_locked(Entry& entry) {
  // 10.4: copy the faulting tile (header word 2: x [11:0], y [27:16]) to the restart index (word 1), clamped into the job's bounding box
  // (fragment payload words 0 and 1), clear word 2, set the status word to STOPPED, and run the job once more.
  if (entry.reruns_10969 != 0 || entry.fragment_descriptor.size() < jobs::kFragmentJobWordsV4) return false;
  Words d = entry.fragment_descriptor;
  const ConstWords payload = d.subview(kFragmentPayloadWord, 2);
  uint64_t min_x = 0, min_y = 0, max_x = 0, max_y = 0;
  if (!unpack(payload, desc::v4::FragmentJobPayload::kBoundMinX, &min_x) || !unpack(payload, desc::v4::FragmentJobPayload::kBoundMinY, &min_y) ||
      !unpack(payload, desc::v4::FragmentJobPayload::kBoundMaxX, &max_x) || !unpack(payload, desc::v4::FragmentJobPayload::kBoundMaxY, &max_y))
      [[unlikely]]
    return false;
  const uint32_t faulting = d[2];
  const uint32_t x = clamp_tile(faulting & kTileMask, static_cast<uint32_t>(min_x), static_cast<uint32_t>(max_x));
  const uint32_t y = clamp_tile((faulting >> 16) & kTileMask, static_cast<uint32_t>(min_y), static_cast<uint32_t>(max_y));
  d[1] = (y << 16) | x;
  d[2] = 0;
  d[0] = reg::kExceptionStopped;
  entry.head = entry.original_head;
  ++entry.reruns_10969;
  return true;
}

void MaliMidgardJobManager::handle_failure_locked(uint32_t slot) {
  Slot& s = slots_[slot];
  const uint32_t base = slot_base(slot);
  // 14.2 step 2.1: cancel the chain queued behind the failed one.
  registers_.write32(base + reg::kJsCommandNext, reg::kJsCommandNop);
  if (s.hardware == 0) [[unlikely]] return;   // nothing recorded: a stale bit
  if (s.hardware == 2) {
    // HEAD_NEXT still holds the queued chain when the slot did not take it (it is then the failed chain's successor, cancelled by the NOP
    // and still in place for a restart). Read 0: the slot took it, so the first chain finished and the second is the one that failed.
    if (registers_.read64_split(base + reg::kJsHeadNextLo) != 0) {
      s.at(1).cancelled_next = true;
    } else {
      complete_front_locked(slot, ChainOutcome::kDone, reg::kExceptionDone, 0);
    }
  }
  Entry& e = s.at(0);
  uint8_t code = static_cast<uint8_t>(registers_.read32(base + reg::kJsStatus) & 0xFF);
  const uint64_t head = registers_.read64_split(base + reg::kJsHeadLo);
  const uint64_t tail = registers_.read64_split(base + reg::kJsTailLo);
  // 10673: NOT_STARTED with a FAILED interrupt was a termination. TMIX_8438: STOPPED after a hard stop is a termination too.
  if (code == reg::kExceptionNotStartedOk) code = reg::kExceptionTerminated;
  if (code == reg::kExceptionStopped && (e.hard_stopped || e.killed)) code = reg::kExceptionTerminated;
  bool resume = code == reg::kExceptionStopped;
  if (code == reg::kExceptionTileRangeFault && e.kind == ChainKind::kFragment && e.soft_stopped) {
    if (erratum_10817_) {
      // 10817/10959: the soft-stopped fragment chain had finished.
      complete_front_locked(slot, ChainOutcome::kDone, reg::kExceptionDone, 0);
      return;
    }
    if (erratum_10969_ && rerun_10969_locked(e)) resume = true;
  } else if (resume) {
    e.head = tail;   // a soft stop took effect: resume at JS_TAIL
  }
  if (resume) {
    // Back to waiting at the front of the slot (with the cancelled successor behind it): feed() starts them again in order.
    leave_hardware_locked(e);
    e.soft_stopped = false;
    e.clocked = false;
    if (s.hardware == 2) {
      leave_hardware_locked(s.at(1));
      s.at(1).cancelled_next = false;
      s.at(1).clocked = false;
    }
    s.hardware = 0;
    return;
  }
  ChainOutcome outcome = ChainOutcome::kFault;
  if (code == reg::kExceptionTerminated) outcome = ChainOutcome::kCancelled;
  else if (code == reg::kExceptionDone) outcome = ChainOutcome::kDone;
  if (e.hard_stopped) {
    if (erratum_8401_) request_reset(kResetAfterHardStop);                                              // 8401, 9510
    if (erratum_3542_ && e.kind == ChainKind::kFragment && e.writes_afbc) request_reset(kResetAfbcHardStop);   // T76X_3542
  }
  complete_front_locked(slot, outcome, code, outcome == ChainOutcome::kDone ? 0 : head);
}

void MaliMidgardJobManager::handle_done_locked(uint32_t slot, uint32_t js_state, bool forced) {
  Slot& s = slots_[slot];
  if (s.hardware == 0) return;
  // 14.2: chains finished = chains in the registers minus the active current chain minus the queued NEXT chain.
  const uint32_t active = (js_state >> slot) & 1, queued = (js_state >> (16 + slot)) & 1;
  uint32_t finished = s.hardware > active + queued ? s.hardware - active - queued : 0;
  if (!forced && finished == 0) finished = 1;   // the DONE bit stands for at least one
  if (finished > s.hardware) finished = s.hardware;
  // Only the last of several finished chains can be a failed one: if RAWSTAT has meanwhile raised FAILED, the last is left for the next pass.
  if (finished >= 2 && finished == s.hardware && ((registers_.read32(reg::kJobIrqRawstat) >> (16 + slot)) & 1) != 0) --finished;
  for (uint32_t n = 0; n < finished; ++n) complete_front_locked(slot, ChainOutcome::kDone, reg::kExceptionDone, 0);
}

uint32_t MaliMidgardJobManager::process_locked(uint32_t status) {
  const uint32_t before = pending_.count;
  for (uint32_t pass = 0; status != 0 && pass < kMaxBottomHalfPasses; ++pass) {
    const uint32_t failed = (status >> 16) & 0x7, done = status & 0x7;
    for (uint32_t slot = 0; slot < kSlots; ++slot) {
      if ((failed >> slot) & 1) handle_failure_locked(slot);
    }
    // Step 2.3: CLEAR samples JS_STATE for the cleared bits.
    registers_.write32(reg::kJobIrqClear, status);
    const uint32_t js_state = registers_.read32(reg::kJobIrqJsState);
    for (uint32_t slot = 0; slot < kSlots; ++slot) {
      if (((done >> slot) & 1) != 0 && ((failed >> slot) & 1) == 0) handle_done_locked(slot, js_state, false);
    }
    status = registers_.read32(reg::kJobIrqRawstat) & kJobIrqAll;
  }
  // 10883: a slot whose current chain JS_STATE shows as active while JS_STATUS reads 0 may have lost its completion interrupt: count again.
  if (erratum_10883_) {
    const uint32_t js_state = registers_.read32(reg::kJobIrqJsState);
    for (uint32_t slot = 0; slot < kSlots; ++slot) {
      if (slots_[slot].hardware == 0 || ((js_state >> slot) & 1) == 0) continue;
      if (registers_.read32(slot_base(slot) + reg::kJsStatus) == 0) handle_done_locked(slot, js_state, true);
    }
  }
  // Step 5: restart what a failure cancelled (its NEXT registers are still in place), unless its context was killed.
  if (!in_reset_) {
    for (uint32_t slot = 0; slot < kSlots; ++slot) {
      Slot& s = slots_[slot];
      if (s.hardware == 0 || !s.at(0).cancelled_next) continue;
      Entry& e = s.at(0);
      if (e.killed) {
        complete_front_locked(slot, ChainOutcome::kCancelled, reg::kExceptionTerminated, 0);
        continue;
      }
      e.cancelled_next = false;
      e.started_us = time_.now_us();
      registers_.write32(slot_base(slot) + reg::kJsCommandNext, reg::kJsCommandStart);
    }
    feed_all_locked();
  }
  update_busy_locked(time_.now_us());
  return pending_.count - before;
}

void MaliMidgardJobManager::finish_locked() {
  if (pending_.count == 0) return;
  bool cleaned = true;
  if ((pending_.clean_6787 || pending_.clean_10676) && cache_) {
    cleaned = cache_->clean_invalidate_caches();
    if (!cleaned) [[unlikely]] request_reset(kResetCacheClean);
  }
  for (uint32_t n = 0; n < pending_.count; ++n) {
    ChainCompletion& c = pending_.completions[n];
    // Without the clean the errata ask for, the chain's results may still sit in the caches: it is reported as failed.
    if (!cleaned && c.outcome == ChainOutcome::kDone) c.outcome = ChainOutcome::kFault;
    timelines_[c.slot].signal(c.fence, c.outcome != ChainOutcome::kDone);
    if (listener_) listener_->chain_completed(c);
  }
  pending_.count = 0;
  pending_.clean_6787 = pending_.clean_10676 = false;
}

// --- The job interrupt (14.2).

bool MaliMidgardJobManager::top_half() {
  if (!running()) return false;
  if (registers_.read32(reg::kJobIrqStatus) == 0) return false;
  registers_.write32(reg::kJobIrqMask, 0);
  return true;
}

uint32_t MaliMidgardJobManager::bottom_half() {
  kernel::ScopedMutex guard(lock_);
  if (!configured_ || !running()) return 0;
  const uint32_t completed = process_locked(registers_.read32(reg::kJobIrqRawstat) & kJobIrqAll);
  finish_locked();
  // Step 6, unless a reset is pending (end_reset() writes the mask then; until it runs, tick() polls).
  if (!in_reset_ && reset_reasons() == 0) registers_.write32(reg::kJobIrqMask, kJobIrqAll);
  return completed;
}

// --- Stopping (10.4).

void MaliMidgardJobManager::kill_context(uint32_t context) {
  kernel::ScopedMutex guard(lock_);
  if (!configured_) [[unlikely]] return;
  for (uint32_t slot = 0; slot < kSlots; ++slot) {
    Slot& s = slots_[slot];
    const uint32_t base = slot_base(slot);
    for (uint32_t n = s.hardware; n < s.count; ++n) {
      if (s.at(n).context == context) s.at(n).killed = true;
    }
    // Step 1: the queued (NEXT) chain.
    if (s.hardware == 2 && s.at(1).context == context) {
      Entry& next = s.at(1);
      next.killed = true;
      if (!next.cancelled_next) {
        registers_.write32(base + reg::kJsCommandNext, reg::kJsCommandNop);
        if (registers_.read64_split(base + reg::kJsHeadNextLo) != 0) {
          // Not taken: it leaves the registers and completes as cancelled when it reaches the front.
          leave_hardware_locked(next);
          next.clocked = false;
          s.hardware = 1;
        } else if (!(erratum_8394_ && next.uses_tiler)) {
          // Promoted between the bookkeeping and the NOP: it is the current chain now.
          registers_.write32(base + reg::kJsCommand, next.flag ? reg::kJsCommandHardStop1 : reg::kJsCommandHardStop0);
          next.hard_stopped = true;
        }
      }
    }
    // Step 2: the current chain.
    if (s.hardware >= 1 && s.at(0).context == context && !s.at(0).hard_stopped) {
      Entry& current = s.at(0);
      current.killed = true;
      if (!(erratum_8394_ && current.uses_tiler)) {   // 8394: never hard-stop a tiler chain; it completes as cancelled
        const uint32_t command = !v5_ ? reg::kJsCommandHardStop : current.flag ? reg::kJsCommandHardStop1 : reg::kJsCommandHardStop0;
        registers_.write32(base + reg::kJsCommand, command);
        current.hard_stopped = true;
      }
    }
  }
  feed_all_locked();
  finish_locked();
}

bool MaliMidgardJobManager::soft_stop(uint32_t slot) {
  kernel::ScopedMutex guard(lock_);
  if (slot >= kSlots || slots_[slot].hardware == 0) return false;
  Entry& e = slots_[slot].at(0);
  if (erratum_8408_ && e.uses_tiler) return false;   // 8408: never soft-stop a chain with tiler jobs
  const uint32_t command = !v5_ ? reg::kJsCommandSoftStop : e.flag ? reg::kJsCommandSoftStop1 : reg::kJsCommandSoftStop0;
  registers_.write32(slot_base(slot) + reg::kJsCommand, command);
  e.soft_stopped = true;
  if (erratum_8316_ && e.bound) (void)binder_.unlock_tick(e.as);
  return true;
}

// --- Watchdog and timers.

TickResult MaliMidgardJobManager::tick() {
  kernel::ScopedMutex guard(lock_);
  if (!configured_) return TickResult::kIdle;
  const uint64_t now = time_.now_us();
  bool any = false;
  if (running() && !in_reset_) {
    // A lost completion interrupt (10883) or one the line did not deliver: look at the job interrupt state once.
    (void)process_locked(registers_.read32(reg::kJobIrqRawstat) & kJobIrqAll);
  }
  for (uint32_t slot = 0; slot < kSlots; ++slot) {
    Slot& s = slots_[slot];
    if (s.hardware == 0) continue;
    any = true;
    Entry& e = s.at(0);
    if (erratum_8316_ && e.soft_stopped && e.bound) (void)binder_.unlock_tick(e.as);
    if (e.clocked && now - e.started_us >= kWatchdogUs) {
      e.timed_out = true;
      request_reset(kResetWatchdog);
    }
  }
  finish_locked();
  if (reset_reasons() != 0) return TickResult::kResetNeeded;
  return any ? TickResult::kRunning : TickResult::kIdle;
}

// --- The full reset (15.5).

void MaliMidgardJobManager::begin_reset(uint32_t guilty_slots) {
  kernel::ScopedMutex guard(lock_);
  in_reset_ = true;   // step 1
  registers_.write32(reg::kJobIrqMask, 0);
  if (!configured_) return;
  // Step 2: NOP the queued chain, soft-stop the current one.
  for (uint32_t slot = 0; slot < kSlots; ++slot) {
    Slot& s = slots_[slot];
    const uint32_t base = slot_base(slot);
    registers_.write32(base + reg::kJsCommandNext, reg::kJsCommandNop);
    if (s.hardware == 2 && registers_.read64_split(base + reg::kJsHeadNextLo) != 0) {
      leave_hardware_locked(s.at(1));
      s.at(1).cancelled_next = false;
      s.at(1).clocked = false;
      s.hardware = 1;
    }
    if (s.hardware >= 1 && !(erratum_8408_ && s.at(0).uses_tiler)) {
      registers_.write32(base + reg::kJsCommand, reg::kJsCommandSoftStop);
      s.at(0).soft_stopped = true;
    }
  }
  // Step 3: wait until no slot is active, ignoring slots that already raised their interrupt.
  const uint64_t start = time_.now_us();
  for (;;) {
    const uint32_t raw = registers_.read32(reg::kJobIrqRawstat);
    uint32_t ignore = 0;
    for (uint32_t slot = 0; slot < kSlots; ++slot) {
      if (((raw >> slot) | (raw >> (16 + slot))) & 1) ignore |= (1u << slot) | (1u << (16 + slot));
    }
    if ((registers_.read32(reg::kJobIrqJsState) & ~ignore & kJobIrqAll) == 0) break;
    if (time_.now_us() - start >= kDrainLimitUs) break;   // the reset goes ahead anyway
    time_.delay_us(kDrainStepUs);
  }
  // Step 4: collect what completed (a soft-stopped chain goes back to wait, at JS_TAIL).
  (void)process_locked(registers_.read32(reg::kJobIrqRawstat) & kJobIrqAll);
  // Steps 5 and 6: the guilty chains fail; the innocent ones wait for resubmission; nothing stays recorded in the registers.
  for (uint32_t slot = 0; slot < kSlots; ++slot) {
    Slot& s = slots_[slot];
    if (s.hardware == 0) continue;
    if (s.at(0).timed_out || ((guilty_slots >> slot) & 1) != 0) {
      complete_front_locked(slot, ChainOutcome::kTimedOut, 0, registers_.read64_split(slot_base(slot) + reg::kJsHeadLo));
    }
    for (uint32_t n = 0; n < s.hardware; ++n) {
      Entry& e = s.at(n);
      leave_hardware_locked(e);
      e.clocked = false;
      e.cancelled_next = false;
      e.soft_stopped = false;
    }
    s.hardware = 0;
  }
  update_busy_locked(time_.now_us());
  finish_locked();
}

void MaliMidgardJobManager::end_reset() {
  kernel::ScopedMutex guard(lock_);
  in_reset_ = false;
  __atomic_store_n(&reset_reasons_, 0u, __ATOMIC_RELEASE);
  registers_.write32(reg::kJobIrqClear, kJobIrqAll);
  if (configured_) {
    feed_all_locked();   // step 8: the innocent chains
    finish_locked();
  }
  if (running()) registers_.write32(reg::kJobIrqMask, kJobIrqAll);
}

void MaliMidgardJobManager::abandon_all() {
  kernel::ScopedMutex guard(lock_);
  for (uint32_t slot = 0; slot < kSlots; ++slot) {
    // Nothing may run on afterwards: the queued chain is cancelled and the current one hard-stopped (its interrupt finds nothing recorded).
    if (configured_ && slots_[slot].hardware != 0) {
      registers_.write32(slot_base(slot) + reg::kJsCommandNext, reg::kJsCommandNop);
      registers_.write32(slot_base(slot) + reg::kJsCommand, reg::kJsCommandHardStop);
    }
    while (slots_[slot].count != 0) complete_front_locked(slot, ChainOutcome::kCancelled, reg::kExceptionTerminated, 0);
  }
  update_busy_locked(time_.now_us());
  finish_locked();
}

// --- State.

bool MaliMidgardJobManager::idle() {
  kernel::ScopedMutex guard(lock_);
  return slots_[0].count == 0 && slots_[1].count == 0 && slots_[2].count == 0;
}

bool MaliMidgardJobManager::has_chains(uint32_t context) {
  kernel::ScopedMutex guard(lock_);
  for (Slot& s : slots_) {
    for (uint32_t n = 0; n < s.count; ++n) {
      if (s.at(n).context == context) return true;
    }
  }
  return false;
}

void MaliMidgardJobManager::update_busy_locked(uint64_t now) {
  const bool busy = (slots_[0].hardware | slots_[1].hardware | slots_[2].hardware) != 0;
  if (busy && !busy_) busy_since_us_ = now;
  if (!busy && busy_) busy_total_us_ += now - busy_since_us_;
  busy_ = busy;
}

uint64_t MaliMidgardJobManager::take_busy_us() {
  kernel::ScopedMutex guard(lock_);
  const uint64_t now = time_.now_us();
  update_busy_locked(now);
  if (busy_) {
    busy_total_us_ += now - busy_since_us_;
    busy_since_us_ = now;
  }
  const uint64_t total = busy_total_us_;
  busy_total_us_ = 0;
  return total;
}

uint64_t MaliMidgardJobManager::last_activity_us() {
  kernel::ScopedMutex guard(lock_);
  return last_activity_us_;
}

uint32_t MaliMidgardJobManager::queued(uint32_t slot) {
  kernel::ScopedMutex guard(lock_);
  return slot < kSlots ? slots_[slot].count : 0;
}

uint32_t MaliMidgardJobManager::in_hardware(uint32_t slot) {
  kernel::ScopedMutex guard(lock_);
  return slot < kSlots ? slots_[slot].hardware : 0;
}

}  // namespace hardware::mali_midgard
