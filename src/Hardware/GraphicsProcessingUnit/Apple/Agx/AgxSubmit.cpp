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

#include "AgxSubmit.hpp"
#include "AgxCompute.hpp"
#include "AgxRender.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::agx {

namespace {

bool is_hardware(uint16_t type) { return type == submit::kRender || type == submit::kCompute; }
bool is_attachments(uint16_t type) { return uint16_t(type - submit::kSetVertexAttachments) < 3; }
uint32_t subqueue_of(uint16_t type) { return type == submit::kCompute ? submit::kSubqueueCompute : submit::kSubqueueRender; }

// A barrier index is acceptable when it waits for nothing or names the subqueue's previous work (0) or one of its first `seen` commands.
bool barrier_known(uint16_t index, uint32_t seen) { return index == submit::kNoBarrier || index <= seen; }

}  // namespace

// The parser proper, the one place that fills a plan.
struct AgxSubmitPlanAccess {
  static Status parse(ConstByteView cmdbuf, const AgxSubmitLimits& limits, AgxSubmitPlan* plan);
};

Status agx_parse_submit(ConstByteView cmdbuf, const AgxSubmitLimits& limits, AgxSubmitPlan* plan) {
  *plan = AgxSubmitPlan();
  const Status status = AgxSubmitPlanAccess::parse(cmdbuf, limits, plan);
  if (status != Status::Ok) [[unlikely]] *plan = AgxSubmitPlan();   // nothing of a refused submit is used
  return status;
}

Status AgxSubmitPlanAccess::parse(ConstByteView cmdbuf, const AgxSubmitLimits& limits, AgxSubmitPlan* plan) {
  ConstByteView attachments[3];   // vertex, fragment, compute
  uint32_t seen[submit::kSubqueues] = {};
  ByteReader r(cmdbuf);
  uint64_t at = 0;
  while (at < cmdbuf.size()) {
    if (cmdbuf.size() - at < submit::kHeaderBytes) [[unlikely]] return Status::Invalid;   // truncated header
    AgxCommandHeader h;
    h.type = r.le16();
    h.size = r.le16();
    h.vdm_barrier = r.le16();
    h.cdm_barrier = r.le16();
    at += submit::kHeaderBytes;
    ConstByteView payload;
    if (!r.ok() || !cmdbuf.try_subview(at, h.size, &payload)) [[unlikely]] return Status::Invalid;   // truncated payload
    (void)r.skip(h.size);
    at += h.size;
    if (is_attachments(h.type)) {
      // Attachment commands wait for nothing (10.2); their payload is checked here so a bad one fails the submit before anything runs.
      if (h.vdm_barrier != submit::kNoBarrier || h.cdm_barrier != submit::kNoBarrier) [[unlikely]] return Status::Invalid;
      AgxAttachments decoded;
      if (agx_decode_attachments(payload, &decoded) != Status::Ok) [[unlikely]] return Status::Invalid;
      attachments[h.type - submit::kSetVertexAttachments] = payload;
      continue;
    }
    if (!is_hardware(h.type)) [[unlikely]] return Status::Invalid;
    if (plan->count_ == submit::kMaxCommands) [[unlikely]] return Status::Invalid;
    if (!barrier_known(h.vdm_barrier, seen[submit::kSubqueueRender]) || !barrier_known(h.cdm_barrier, seen[submit::kSubqueueCompute])) [[unlikely]] {
      return Status::Invalid;
    }
    if (h.type == submit::kRender) {
      AgxTileInfo info;
      if (agx_validate_render_command(agx_decode_render_command(payload), limits.chip_clusters, limits.g14x, &info) != Status::Ok) [[unlikely]] {
        return Status::Invalid;
      }
    } else if (agx_validate_compute_command(agx_decode_compute_command(payload)) != Status::Ok) [[unlikely]] {
      return Status::Invalid;
    }
    const uint32_t subqueue = subqueue_of(h.type);
    AgxSubmitEntry& e = plan->entries_[plan->count_++];
    e.header = h;
    e.payload = payload;
    e.subqueue = subqueue;
    e.index = ++seen[subqueue];
    if (h.type == submit::kRender) {
      e.vertex_attachments = attachments[0];
      e.fragment_attachments = attachments[1];
      ++plan->renders_;
    } else {
      e.compute_attachments = attachments[2];
      ++plan->computes_;
    }
  }
  if (plan->count_ == 0) [[unlikely]] return Status::Invalid;
  // flush_stamps on the last command of each kind (10.12).
  bool render_marked = false, compute_marked = false;
  for (uint32_t i = plan->count_; i-- > 0;) {
    AgxSubmitEntry& e = plan->entries_[i];
    bool& marked = e.subqueue == submit::kSubqueueRender ? render_marked : compute_marked;
    e.last_of_kind = !marked;
    marked = true;
  }
  return Status::Ok;
}

// --- Barriers

AgxSubmitEvents::AgxSubmitEvents(const AgxBarrierWait* previous_render, const AgxBarrierWait* previous_compute) {
  const AgxBarrierWait* previous[submit::kSubqueues] = {previous_render, previous_compute};
  for (uint32_t s = 0; s < submit::kSubqueues; ++s) {
    has_previous_[s] = previous[s] != nullptr;
    if (has_previous_[s]) events_[s][0] = *previous[s];
  }
}

Status AgxSubmitEvents::push(uint32_t subqueue, const AgxBarrierWait& completion) {
  if (subqueue >= submit::kSubqueues || count_[subqueue] >= submit::kMaxCommands) [[unlikely]] return Status::Invalid;
  events_[subqueue][++count_[subqueue]] = completion;
  return Status::Ok;
}

Status AgxSubmitEvents::resolve(uint32_t subqueue, uint16_t index, bool* wait, AgxBarrierWait* out) const {
  *wait = false;
  if (subqueue >= submit::kSubqueues) [[unlikely]] return Status::Invalid;
  if (index == submit::kNoBarrier) return Status::Ok;
  if (index > count_[subqueue]) [[unlikely]] return Status::Invalid;
  if (index == 0 && !has_previous_[subqueue]) return Status::Ok;   // nothing earlier on this subqueue
  *wait = true;
  *out = events_[subqueue][index];
  return Status::Ok;
}

Status agx_write_user_barrier(AgxFwView& barrier, const AgxBarrierWait& wait, uint32_t stamp_self) {
  if (wait.slot >= event::kSlots || wait.fw_stamp_gpu == 0) [[unlikely]] return Status::Invalid;
  return agx_write_barrier(barrier, wait.fw_stamp_gpu, wait.value, wait.slot, stamp_self, submit::kUserBarrierUuid, submit::kUserBarrierType);
}

// --- Splitting

Status agx_split_submit(ArrayView<const AgxCommandHeader> headers, uint32_t chunk_size, ArrayView<AgxCommandHeader> rewritten,
                        ArrayView<AgxSubmitChunk> chunks, uint32_t* chunk_count) {
  *chunk_count = 0;
  if (chunk_size == 0 || rewritten.size() < headers.size()) [[unlikely]] return Status::Invalid;
  // Pass 1: the chunk boundaries. A chunk closes after its chunk_size-th hardware command; attachment commands go with the next one, and
  // those after the last hardware command stay in the last chunk.
  uint32_t total_hardware = 0;
  for (const AgxCommandHeader& h : headers) {
    if (!is_hardware(h.type) && !is_attachments(h.type)) [[unlikely]] return Status::Invalid;
    total_hardware += is_hardware(h.type);
  }
  if (total_hardware == 0) [[unlikely]] return Status::Invalid;
  const uint32_t needed = (total_hardware - 1) / chunk_size + 1;
  if (chunks.size() < needed) [[unlikely]] return Status::Invalid;
  uint32_t count = 0, hardware_in_chunk = 0, start = 0, hardware_seen = 0;
  for (uint32_t i = 0; i < headers.size(); ++i) {
    if (!is_hardware(headers[i].type)) continue;
    ++hardware_in_chunk;
    ++hardware_seen;
    if (hardware_in_chunk == chunk_size && hardware_seen != total_hardware) {
      chunks[count++] = AgxSubmitChunk{start, i + 1 - start, false, false};
      start = i + 1;
      hardware_in_chunk = 0;
    }
  }
  chunks[count++] = AgxSubmitChunk{start, static_cast<uint32_t>(headers.size()) - start, false, false};
  chunks[0].in_syncs = true;
  chunks[count - 1].out_syncs = true;

  // Pass 2: renumber the barriers.
  uint32_t done[submit::kSubqueues] = {};
  for (uint32_t c = 0; c < count; ++c) {
    uint32_t in_chunk[submit::kSubqueues] = {};
    bool first_hardware = true;
    const bool last_not_first = c == count - 1 && c != 0;
    for (uint32_t i = chunks[c].first; i < chunks[c].first + chunks[c].count; ++i) {
      AgxCommandHeader h = headers[i];
      if (is_hardware(h.type)) {
        uint16_t* barriers[submit::kSubqueues] = {&h.vdm_barrier, &h.cdm_barrier};
        for (uint32_t s = 0; s < submit::kSubqueues; ++s) {
          uint16_t& b = *barriers[s];
          if (b == submit::kNoBarrier) {
            if (last_not_first && first_hardware) b = 0;   // the out-syncs must not signal before the earlier chunks finish
            continue;
          }
          if (b < done[s] || b - done[s] > in_chunk[s]) [[unlikely]] return Status::Invalid;
          b = static_cast<uint16_t>(b - done[s]);
        }
        first_hardware = false;
        ++in_chunk[subqueue_of(h.type)];
      }
      rewritten[i] = h;
    }
    for (uint32_t s = 0; s < submit::kSubqueues; ++s) done[s] += in_chunk[s];
  }
  *chunk_count = count;
  return Status::Ok;
}

// --- The submit's fence

Status AgxSubmitTracker::open(uint64_t submit_id, uint32_t completions, uint64_t* cookie) {
  *cookie = 0;
  if (completions == 0) [[unlikely]] return Status::Invalid;
  kernel::ScopedMutex guard(lock_);
  if (in_flight_ == kSubmits) [[unlikely]] return Status::Busy;
  for (uint32_t probe = 0; probe < kSubmits; ++probe) {
    const uint32_t index = (next_ + probe) % kSubmits;
    Entry& e = entries_[index];
    if (e.remaining != 0) continue;
    ++e.generation;
    e.submit_id = submit_id;
    e.remaining = completions;
    e.error = Status::Ok;
    ++in_flight_;
    next_ = (index + 1) % kSubmits;
    *cookie = uint64_t{e.generation} << 32 | index;
    return Status::Ok;
  }
  return Status::Busy;   // not reached: in_flight_ < kSubmits means an entry is free
}

void AgxSubmitTracker::finish_locked(uint32_t index, uint32_t completions, Status error, bool* done, uint64_t* id, Status* result) {
  Entry& e = entries_[index];
  if (e.error == Status::Ok) e.error = error;   // the first error is the submit's (14.4)
  e.remaining -= completions < e.remaining ? completions : e.remaining;
  *done = e.remaining == 0;
  if (*done) {
    --in_flight_;
    *id = e.submit_id;
    *result = e.error;
  }
}

void AgxSubmitTracker::abandon(uint64_t cookie, uint32_t completions, Status error) {
  const uint32_t index = static_cast<uint32_t>(cookie), generation = static_cast<uint32_t>(cookie >> 32);
  bool done = false;
  uint64_t id = 0;
  Status result = Status::Ok;
  {
    kernel::ScopedMutex guard(lock_);
    if (index >= kSubmits || entries_[index].remaining == 0 || entries_[index].generation != generation || completions == 0) [[unlikely]] {
      __atomic_add_fetch(&stale_, 1, __ATOMIC_RELAXED);
      return;
    }
    finish_locked(index, completions, error, &done, &id, &result);
  }
  if (done) listener_.finished(id, result);
}

void AgxSubmitTracker::completed(uint64_t cookie, Status error) { abandon(cookie, 1, error); }

uint32_t AgxSubmitTracker::in_flight() const {
  kernel::ScopedMutex guard(lock_);
  return in_flight_;
}

}  // namespace hardware::agx
