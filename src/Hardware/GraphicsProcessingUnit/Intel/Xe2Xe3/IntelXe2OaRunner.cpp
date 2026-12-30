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
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2OaRunner.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Ggtt.hpp"

namespace hardware::intel_xe2 {

IntelXe2OaRunner::~IntelXe2OaRunner() { release(); }

void IntelXe2OaRunner::release() {
  kernel::ScopedMutex guard(mutex_);
  for (uint64_t& q : queues_) {
    if (q != 0 && parts_.submission != nullptr) parts_.submission->kill_queue(q);
    q = 0;
  }
  memory_.release();
  for (intel_uc::UcGgttAllocation& r : retired_) r.release();
  retired_count_ = 0;
  poisoned_ = false;
}

void IntelXe2OaRunner::retire_locked() {
  if (retired_count_ < kRetiredBlocks) {
    retired_[retired_count_++] = static_cast<intel_uc::UcGgttAllocation&&>(memory_);
  } else {
    poisoned_ = true;   // the current block stays where the streamer may read it, and no batch is written into it again
  }
}

Xe2OaRunnerCounters IntelXe2OaRunner::counters() {
  Xe2OaRunnerCounters out;
  out.batches = __atomic_load_n(&counters_.batches, __ATOMIC_RELAXED);
  out.failures = __atomic_load_n(&counters_.failures, __ATOMIC_RELAXED);
  out.queues_made = __atomic_load_n(&counters_.queues_made, __ATOMIC_RELAXED);
  out.queues_replaced = __atomic_load_n(&counters_.queues_replaced, __ATOMIC_RELAXED);
  out.refused_user_queue = __atomic_load_n(&counters_.refused_user_queue, __ATOMIC_RELAXED);
  return out;
}

bool IntelXe2OaRunner::logical_instance(EngineId id, uint32_t* out) const {
  if (static_cast<uint32_t>(id) >= kEngineCount || (parts_.engines & engine_bit(id)) == 0) [[unlikely]] return false;
  const Xe2Engine& wanted = engine(id);
  uint32_t n = 0;
  for (const Xe2Engine& e : engines()) {
    if (e.id == id) {
      *out = n;
      return true;
    }
    n += (parts_.engines & engine_bit(e.id)) != 0 && e.gt == wanted.gt && e.engine_class == wanted.engine_class;
  }
  return false;
}

bool IntelXe2OaRunner::queue_for_locked(EngineId id, uint64_t* token) {
  uint64_t& q = queues_[static_cast<uint32_t>(id)];
  if (q != 0) {
    Xe2QueueState state;
    if (parts_.submission->queue_state(q, &state) && !state.banned) {
      *token = q;
      return true;
    }
    // Banned, killed or gone (a hang, a GT reset that could not register it again): a new one.
    parts_.submission->kill_queue(q);
    q = 0;
    count(&Xe2OaRunnerCounters::queues_replaced);
  }
  uint32_t logical = 0;
  if (!logical_instance(id, &logical) || logical >= 32) [[unlikely]] return false;
  const Xe2Engine& e = engine(id);
  if (e.engine_class == EngineClass::Other) [[unlikely]] return false;   // gsccs0 runs only GSC packets (13)
  Xe2QueueDesc desc;
  desc.gt = e.gt;
  desc.engine_class = e.engine_class;
  desc.logical_mask = 1u << logical;
  desc.has_vm = false;
  if (parts_.submission->create_kernel_queue(desc, &q) != Xe2SubmitStatus::Ok) [[unlikely]] {
    q = 0;
    return false;
  }
  count(&Xe2OaRunnerCounters::queues_made);
  *token = q;
  return true;
}

bool IntelXe2OaRunner::run_batch(EngineId id, uint64_t queue, ArrayView<const uint32_t> batch) {
  if (queue != 0) [[unlikely]] {
    // 13.2.4: the batch must run on the user's own context, from that context's VM (see the header).
    count(&Xe2OaRunnerCounters::refused_user_queue);
    return false;
  }
  if (parts_.submission == nullptr || parts_.ggtt == nullptr || batch.empty() || batch.size() > (kGgttTop >> 2)) [[unlikely]] {
    count(&Xe2OaRunnerCounters::failures);
    return false;
  }
  kernel::ScopedMutex guard(mutex_);
  if (poisoned_) [[unlikely]] {
    count(&Xe2OaRunnerCounters::failures);
    return false;
  }
  const uint64_t bytes = batch.size() * 4u;
  if (!memory_.valid() || memory_.size() < bytes) {
    const uint64_t rounded = (bytes + intel_uc::kUcGgttAlignment - 1) & ~(intel_uc::kUcGgttAlignment - 1);
    if (!memory_.allocate(*parts_.ggtt, rounded, intel_uc::UcMemoryPlace::System, 0, kGgttTop)) [[unlikely]] {
      count(&Xe2OaRunnerCounters::failures);
      return false;
    }
  }
  uint64_t token = 0;
  if (!queue_for_locked(id, &token)) [[unlikely]] {
    count(&Xe2OaRunnerCounters::failures);
    return false;
  }
  const ConstByteView source = words_as_bytes(batch);
  if (!memory_.cpu().copy_from(source)) [[unlikely]] {
    count(&Xe2OaRunnerCounters::failures);
    return false;
  }
  memory_.cpu_wrote(memory_.cpu().first(bytes));
  Xe2SubmitJob job;
  job.batch_address = memory_.ggtt();
  job.batch_ppgtt = false;
  uint64_t fence = 0;
  if (parts_.submission->submit(token, job, &fence) != Xe2SubmitStatus::Ok) [[unlikely]] {
    count(&Xe2OaRunnerCounters::failures);
    return false;
  }
  if (parts_.submission->wait(token, fence, parts_.timeout_us) != driver::FenceStatus::Done) [[unlikely]] {
    // A batch that did not end (or failed) leaves the queue unusable: it goes, and the next batch makes a new one. The command
    // streamer may still be reading the block while the backend preempts the context, so it is retired (kept until release()) and
    // the next batch takes a new one; with every retired slot taken, nothing more runs.
    parts_.submission->kill_queue(token);
    queues_[static_cast<uint32_t>(id)] = 0;
    retire_locked();
    count(&Xe2OaRunnerCounters::failures);
    return false;
  }
  count(&Xe2OaRunnerCounters::batches);
  return true;
}

}  // namespace hardware::intel_xe2
