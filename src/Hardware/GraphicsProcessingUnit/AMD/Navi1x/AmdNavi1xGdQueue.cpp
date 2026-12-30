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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGdQueue.hpp"

namespace hardware::amd_navi1x {

namespace {
inline constexpr uint64_t kMaxGdAlignment = 65536;
inline constexpr uint32_t kMaxIbWords = (1u << 20) - 1;   // INDIRECT_BUFFER's size field (10.4)
}  // namespace

const char* gd_queue_status_name(GdQueueStatus status) {
  switch (status) {
    case GdQueueStatus::kOk: return "ok";
    case GdQueueStatus::kNoFences: return "no fence slot";
    case GdQueueStatus::kSubmit: return "submit refused";
    case GdQueueStatus::kTimedOut: return "fence timed out";
    case GdQueueStatus::kFailed: return "fence abandoned";
    case GdQueueStatus::kBadRequest: return "bad request";
    case GdQueueStatus::kLost: return "queue lost after a job that did not finish";
  }
  return "?";
}

AmdNavi1xGdRingQueue::~AmdNavi1xGdRingQueue() {
  // Whatever the device did not give back (it releases everything before it goes): back to the memory layer.
  ObjectCursor cursor;
  while (blocks_.first(&cursor)) {
    amd_fw::GpuBuffer* block = blocks_.element(cursor);
    memory_.release(*block);
    (void)blocks_.erase(&cursor);
  }
}

bool AmdNavi1xGdRingQueue::init() {
  if (fences_.has_value()) return true;
  amd_core::AmdCoreFences& fences =
      fences_.emplace(writeback_, ring_.fence_slot(), amd_core::ring_defaults(amd_core::RingType::kGfx).hw_submissions, time_);
  if (!fences.valid() || ring_.type() != amd_core::RingType::kGfx) [[unlikely]] {
    fences_.reset();
    status_ = GdQueueStatus::kNoFences;
    return false;
  }
  submitter_.emplace(ring_, fences);
  status_ = GdQueueStatus::kOk;
  return true;
}

bool AmdNavi1xGdRingQueue::allocate(uint64_t bytes, uint64_t alignment, GdMemory* out) {
  if (out == nullptr || bytes == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0 || alignment > kMaxGdAlignment) [[unlikely]] {
    return false;
  }
  if (lost_) [[unlikely]] {
    status_ = GdQueueStatus::kLost;
    return false;
  }
  amd_fw::GpuBuffer buffer;
  if (!memory_.allocate(bytes, alignment, amd_fw::Placement::Gtt, &buffer)) [[unlikely]] return false;
  if (buffer.cpu.size() < bytes || (buffer.gpu_address & (alignment - 1)) != 0) [[unlikely]] {
    memory_.release(buffer);
    return false;
  }
  amd_fw::GpuBuffer* kept = blocks_.insert(buffer);
  if (kept == nullptr) [[unlikely]] {
    memory_.release(buffer);
    return false;
  }
  (void)buffer.cpu.first(bytes).fill(0);
  out->cpu = buffer.cpu.first(bytes);
  out->gpu = buffer.gpu_address;
  return true;
}

void AmdNavi1xGdRingQueue::release(GdMemory& memory) {
  if (!memory.valid()) return;
  if (lost_) [[unlikely]] {
    // The ring may still use the block: it stays allocated (and in blocks_) until the destructor.
    memory = GdMemory();
    return;
  }
  ObjectCursor cursor;
  for (bool more = blocks_.first(&cursor); more; more = blocks_.next(&cursor)) {
    amd_fw::GpuBuffer* block = blocks_.element(cursor);
    if (block->gpu_address != memory.gpu) continue;
    memory_.release(*block);
    (void)blocks_.erase(&cursor);
    break;
  }
  memory = GdMemory();
}

bool AmdNavi1xGdRingQueue::run(uint64_t address, uint32_t dwords) {
  if (!submitter_.has_value() || dwords == 0 || dwords > kMaxIbWords || (address & 3) != 0) [[unlikely]] {
    status_ = GdQueueStatus::kBadRequest;
    return false;
  }
  if (lost_) [[unlikely]] {
    status_ = GdQueueStatus::kLost;
    return false;
  }
  // 10.4: the job's own state preamble (the IB starts with the 11.6 preamble), a context switch on the first job of this queue.
  const IbRequest ib{address, dwords, 0, false, false, false};
  Navi1xJob job;
  job.kind = RingKind::kGfx;
  job.pipeline_sync = true;
  job.context_control = true;
  job.context.context_switch = first_job_;
  job.context.preamble = true;
  job.context.first_preamble = first_job_;
  job.ibs = ArrayView<const IbRequest>(&ib, 1);
  job.interrupt = false;   // the queue polls the fence
  uint64_t sequence = 0;
  submit_status_ = submitter_.value().submit(job, &sequence);
  if (submit_status_ != SubmitStatus::kOk) [[unlikely]] {
    status_ = GdQueueStatus::kSubmit;
    return false;
  }
  first_job_ = false;
  ++runs_;
  const driver::FenceStatus fence = submitter_.value().wait(sequence, timeout_us_);
  if (fence != driver::FenceStatus::Done) [[unlikely]] {
    status_ = fence == driver::FenceStatus::TimedOut ? GdQueueStatus::kTimedOut : GdQueueStatus::kFailed;
    lost_ = true;
    return false;
  }
  status_ = GdQueueStatus::kOk;
  return true;
}

}  // namespace hardware::amd_navi1x
