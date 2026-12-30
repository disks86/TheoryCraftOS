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
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2RenderQueue.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiXe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Commands.hpp"

namespace hardware::intel_xe2 {

namespace {

namespace im = intel_mem;
namespace ux = intel_mem::uapi_xe;
using FenceRef = SharedPointer<intel_mem::IntelMemDmaFence>;

constexpr uint64_t kPage = 4096;

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

}  // namespace

const char* xe2_render_status_name(Xe2RenderStatus status) {
  switch (status) {
    case Xe2RenderStatus::Ok: return "ok";
    case Xe2RenderStatus::NotReady: return "not ready";
    case Xe2RenderStatus::Invalid: return "invalid";
    case Xe2RenderStatus::OutOfMemory: return "out of memory";
    case Xe2RenderStatus::Failed: return "failed";
    case Xe2RenderStatus::TimedOut: return "timed out";
  }
  return "?";
}

// --- Xe2GpuMemory

bool Xe2GpuMemory::view(uint64_t offset, uint64_t count, ByteView* out) const {
  if (count == 0 || offset >= bytes || count > bytes - offset) [[unlikely]] return false;
  const uint64_t index = offset / kXeSystemChunkBytes, inside = offset % kXeSystemChunkBytes;
  const ByteView* chunk = chunks.get(index);
  if (!chunk) [[unlikely]] return false;
  return chunk->try_subview(inside, count, out);
}

bool Xe2GpuMemory::dwords(uint64_t offset, uint64_t count, ArrayView<uint32_t>* out) const {
  ByteView bytes_view;
  if (count > UINT64_MAX / 4 || !view(offset, count * 4, &bytes_view)) [[unlikely]] return false;
  return bytes_view.try_cast<uint32_t>(out);
}

void Xe2GpuMemory::clean() const {
  for (const ByteView& c : chunks) driver::dma_clean(c);
}

void Xe2GpuMemory::invalidate() const {
  for (const ByteView& c : chunks) driver::dma_invalidate(c);
}

// --- the queue

IntelXe2RenderQueue::IntelXe2RenderQueue(allocators::IAllocator& allocator, IntelXe2XeBackend& backend, driver::ITimeSource& time,
                                         const Xe2RenderQueueConfig& config)
    : allocator_(allocator), backend_(backend), time_(time), config_(config), batch_(allocator) {}

IntelXe2RenderQueue::~IntelXe2RenderQueue() {
  release(batch_);
  drop_queue();
  if (vm_) backend_.destroy_vm(vm_);
  vm_ = 0;
}

Xe2RenderStatus IntelXe2RenderQueue::initialize() {
  if (ready_) return Xe2RenderStatus::Ok;
  if (config_.batch_dwords == 0 || config_.batch_dwords > (uint32_t{1} << 24)) [[unlikely]] return Xe2RenderStatus::Invalid;
  if (backend_.create_vm(ux::kDrmXeVmCreateFlagScratchPage, &vm_) != 0) [[unlikely]] {
    vm_ = 0;
    return Xe2RenderStatus::OutOfMemory;
  }
  Xe2RenderStatus status = make_queue();
  if (status == Xe2RenderStatus::Ok) {
    // The batch, its end and the prefetch padding (11.6).
    const uint64_t bytes = align_up(uint64_t{config_.batch_dwords + 1} * 4, kPage) + kXe2RenderPrefetchPad;
    ready_ = true;   // allocate() needs it
    status = allocate(bytes, kPage, batch_);
    ready_ = false;
  }
  if (status != Xe2RenderStatus::Ok) [[unlikely]] {
    drop_queue();
    backend_.destroy_vm(vm_);
    vm_ = 0;
    return status;
  }
  ready_ = true;
  return Xe2RenderStatus::Ok;
}

Xe2RenderStatus IntelXe2RenderQueue::make_queue() {
  im::XeQueueDesc d;
  d.vm_token = vm_;
  d.engine_class = static_cast<uint16_t>(ux::kDrmXeEngineClassRender);
  d.gt_id = 0;
  const int32_t r = backend_.create_queue(d, &queue_);
  if (r != 0) [[unlikely]] {
    queue_ = 0;
    return r == -intel_mem::err::kNoMem ? Xe2RenderStatus::OutOfMemory : Xe2RenderStatus::Failed;
  }
  return Xe2RenderStatus::Ok;
}

void IntelXe2RenderQueue::drop_queue() {
  if (queue_) backend_.kill_queue(queue_);
  queue_ = 0;
}

Xe2RenderStatus IntelXe2RenderQueue::wait(const FenceRef& fence) {
  if (!fence) [[unlikely]] return Xe2RenderStatus::Failed;
  const uint64_t start = time_.now_us();
  while (!fence->signaled()) {
    if (config_.poll_backend) backend_.poll();
    if (fence->signaled()) break;
    if (time_.now_us() - start >= config_.job_timeout_us) [[unlikely]] return Xe2RenderStatus::TimedOut;
    time_.delay_us(kXe2RenderPollUs);
  }
  return fence->failed() ? Xe2RenderStatus::Failed : Xe2RenderStatus::Ok;
}

Xe2RenderStatus IntelXe2RenderQueue::bind(uint64_t object, uint64_t start, uint64_t bytes, bool map) {
  im::XeBindJob job(allocator_);
  job.vm_token = vm_;
  im::XeBindStep step;
  step.op = map ? im::XeStepOp::Map : im::XeStepOp::Unmap;
  step.kind = im::XeVmaKind::Object;
  step.start = start;
  step.end = start + bytes;
  step.object_token = map ? object : 0;
  step.pat_index = config_.pat_index;
  if (!job.steps.push_back(step)) [[unlikely]] return Xe2RenderStatus::OutOfMemory;
  FenceRef fence;
  const int32_t r = backend_.bind(job, &fence);
  if (r != 0) [[unlikely]] return r == -intel_mem::err::kNoMem ? Xe2RenderStatus::OutOfMemory : Xe2RenderStatus::Failed;
  return wait(fence);
}

Xe2RenderStatus IntelXe2RenderQueue::allocate(uint64_t bytes, uint64_t alignment, Xe2GpuMemory& out) {
  if (!ready_) [[unlikely]] return Xe2RenderStatus::NotReady;
  if (out.valid() || bytes == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0 || bytes > kXe2RenderVaEnd) [[unlikely]]
    return Xe2RenderStatus::Invalid;
  const uint64_t size = align_up(bytes, kPage);
  // 64 KiB alignment at least (the backend maps 64 KiB groups), 2 MiB for an object of 2 MiB or more.
  uint64_t va_align = size >= kXeSystemChunkBytes ? kXeSystemChunkBytes : kPage64K;
  va_align = alignment > va_align ? alignment : va_align;
  if (va_align > kXe2RenderVaEnd) [[unlikely]] return Xe2RenderStatus::Invalid;
  const uint64_t va = align_up(next_va_, va_align);
  if (va >= kXe2RenderVaEnd || size > kXe2RenderVaEnd - va) [[unlikely]] return Xe2RenderStatus::OutOfMemory;
  im::XeObjectDesc d;
  d.size = size;
  d.placement = 1u;   // system memory only (region instance 0)
  d.cpu_caching = ux::kDrmXeGemCpuCachingWb;
  d.vm_token = vm_;
  uint64_t token = 0;
  if (backend_.create_object(d, &token) != 0) [[unlikely]] return Xe2RenderStatus::OutOfMemory;
  if (!backend_.kernel_chunks(token, out.chunks)) [[unlikely]] {
    backend_.destroy_object(token);
    return Xe2RenderStatus::OutOfMemory;
  }
  const Xe2RenderStatus status = bind(token, va, size, true);
  if (status != Xe2RenderStatus::Ok) [[unlikely]] {
    // A failed map leaves nothing mapped (the backend undoes it); the object goes.
    out.chunks.clear();
    backend_.destroy_object(token);
    return status;
  }
  out.object = token;
  out.gpu = va;
  out.bytes = size;
  next_va_ = va + size;
  return Xe2RenderStatus::Ok;
}

void IntelXe2RenderQueue::release(Xe2GpuMemory& memory) {
  if (!memory.valid()) return;
  // The unmap waits for the TLB invalidation (the backend gives the memory back only after it); a failure leaves the mapping in place
  // and the object is kept by the mapping record, so nothing the GPU might still reach is freed.
  (void)bind(0, memory.gpu, memory.bytes, false);
  backend_.destroy_object(memory.object);
  memory.chunks.clear();
  memory.object = memory.gpu = memory.bytes = 0;
}

Xe2RenderStatus IntelXe2RenderQueue::run(ArrayView<const uint32_t> commands) {
  if (!ready_) [[unlikely]] return Xe2RenderStatus::NotReady;
  if (commands.size() > config_.batch_dwords) [[unlikely]] return Xe2RenderStatus::Invalid;
  if (queue_ == 0 || backend_.queue_status(queue_).banned) {
    // After a hang or reset the backend banned the queue: a new one, as user space does (ECANCELED).
    drop_queue();
    ++replaced_;
    const Xe2RenderStatus status = make_queue();
    if (status != Xe2RenderStatus::Ok) [[unlikely]] return status;
  }
  ArrayView<uint32_t> out;
  if (!batch_.dwords(0, commands.size() + 1, &out)) [[unlikely]] return Xe2RenderStatus::Invalid;
  for (uint64_t i = 0; i < commands.size(); ++i) out[i] = commands[i];
  out[commands.size()] = kMiBatchBufferEnd;
  batch_.clean();
  im::XeExecJob job(allocator_);
  job.queue_token = queue_;
  job.vm_token = vm_;
  if (!job.batches.push_back(batch_.gpu)) [[unlikely]] return Xe2RenderStatus::OutOfMemory;
  FenceRef fence;
  const int32_t r = backend_.submit(job, &fence);
  ++batches_;
  if (r != 0) [[unlikely]] return r == -intel_mem::err::kNoMem ? Xe2RenderStatus::OutOfMemory : Xe2RenderStatus::Failed;
  const Xe2RenderStatus status = wait(fence);
  if (status == Xe2RenderStatus::TimedOut) [[unlikely]] {
    // The job may still be running: the queue is killed (its work is stopped by the GuC) and replaced before the next batch, so the
    // batch object is not rewritten under a running batch.
    drop_queue();
  }
  return status;
}

}  // namespace hardware::intel_xe2
