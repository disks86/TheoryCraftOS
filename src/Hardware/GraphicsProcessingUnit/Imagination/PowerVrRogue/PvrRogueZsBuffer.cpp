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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueZsBuffer.hpp"

namespace hardware::pvr_rogue {

using fwif::RogueFwifPrbuffer;

namespace {
constexpr uint64_t kPage = 4096;
}  // namespace

PvrRogueZsBuffer::~PvrRogueZsBuffer() { release(nullptr); }

GpuStatus PvrRogueZsBuffer::create(PvrRogueFirmwareHeap& heap, const SharedPointer<PvrRogueVmContext>& vm, const ZsBufferArgs& args) {
  if (object_.valid() || !vm || !vm->ready()) [[unlikely]] return GpuStatus::Invalid;
  if (args.bytes == 0 || args.gpu_address > UINT64_MAX - args.bytes) [[unlikely]] return GpuStatus::Invalid;
  if (args.on_demand) {
    // The host maps its own pages there: page-aligned, flags a buffer object takes, not user-mappable, and nothing mapped at the range yet.
    if (((args.gpu_address | args.bytes) & (kPage - 1)) != 0 || (args.bo_flags & ~kBoFlagsMask) != 0 ||
        (args.bo_flags & kBoAllowCpuUserspaceAccess) != 0) [[unlikely]] {
      return GpuStatus::Invalid;
    }
    for (uint64_t at = args.gpu_address; at < args.gpu_address + args.bytes; at += kPage) {
      SharedPointer<PvrRogueBuffer> found;
      uint64_t offset = 0;
      if (vm->find(at, kPage, &found, &offset)) [[unlikely]] return GpuStatus::Invalid;
    }
  } else {
    // Always backed by the user's own memory: one mapping holds the whole range.
    SharedPointer<PvrRogueBuffer> found;
    uint64_t offset = 0;
    if (args.bo_flags != 0 || !vm->find(args.gpu_address, args.bytes, &found, &offset)) [[unlikely]] return GpuStatus::Invalid;
  }
  kernel::ScopedMutex hold(mutex_);
  const FwMemoryError error = heap.allocate(RogueFwifPrbuffer::kSize, false, object_);
  if (error != FwMemoryError::None) [[unlikely]] return error == FwMemoryError::NotReady ? GpuStatus::Invalid : GpuStatus::NoMemory;
  vm_ = vm;
  address_ = args.gpu_address;
  bytes_ = args.bytes;
  bo_flags_ = args.bo_flags;
  id_ = args.id;
  on_demand_ = args.on_demand;
  below_4g_ = heap.phys_bus_width() <= 32;
  cleaned_ = false;
  write_object_locked();
  return GpuStatus::Ok;
}

void PvrRogueZsBuffer::write_object_locked() {
  object_.zero();
  object_.write(RogueFwifPrbuffer::buffer_id, id_);
  object_.write(RogueFwifPrbuffer::on_demand, on_demand_ ? 1 : 0);
  const bool resident = !on_demand_ || backing_;
  object_.write(RogueFwifPrbuffer::state, static_cast<uint32_t>(resident ? PrBufferState::Backed : PrBufferState::Unbacked));
  object_.write(RogueFwifPrbuffer::prbuffer_flags, 0);
}

void PvrRogueZsBuffer::write_object() {
  kernel::ScopedMutex hold(mutex_);
  if (object_.valid()) write_object_locked();
}

bool PvrRogueZsBuffer::backed() {
  kernel::ScopedMutex hold(mutex_);
  return !on_demand_ || backing_;
}

uint32_t PvrRogueZsBuffer::cleanup_fw_address() const {
  return object_.valid() ? object_.fw_address_at(RogueFwifPrbuffer::cleanup_sate.offset) : 0;
}

// The mapping and unmapping run outside the buffer's mutex: their MMU flush may end in a hard reset, which writes this buffer's object again (and takes
// the mutex). `changing_` keeps a second request off the buffer meanwhile.
GpuStatus PvrRogueZsBuffer::back(const PvrRogueDeviceInfo& info, IMmuFlusher& flusher) {
  SharedPointer<PvrRogueVmContext> vm;
  {
    kernel::ScopedMutex hold(mutex_);
    if (!object_.valid() || !on_demand_) [[unlikely]] return GpuStatus::Invalid;
    if (backing_) return GpuStatus::Ok;
    if (changing_) [[unlikely]] return GpuStatus::Busy;
    changing_ = true;
    vm = vm_;
  }
  SharedPointer<PvrRogueBuffer> pages = SharedPointer<PvrRogueBuffer>::make(allocator_, allocator_);
  GpuStatus status = pages ? pages->create(bytes_, bo_flags_, below_4g_) : GpuStatus::NoMemory;
  if (status == GpuStatus::Ok) status = vm->map(pages, 0, address_, bytes_, 0, info, flusher);
  kernel::ScopedMutex hold(mutex_);
  changing_ = false;
  if (status != GpuStatus::Ok) [[unlikely]] return status;
  backing_ = static_cast<SharedPointer<PvrRogueBuffer>&&>(pages);
  return GpuStatus::Ok;
}

GpuStatus PvrRogueZsBuffer::unback(IMmuFlusher& flusher) {
  SharedPointer<PvrRogueVmContext> vm;
  {
    kernel::ScopedMutex hold(mutex_);
    if (!object_.valid() || !on_demand_) [[unlikely]] return GpuStatus::Invalid;
    if (!backing_) return GpuStatus::Ok;
    if (changing_) [[unlikely]] return GpuStatus::Busy;
    changing_ = true;
    vm = vm_;
  }
  const GpuStatus status = vm->unmap(address_, bytes_, flusher);
  kernel::ScopedMutex hold(mutex_);
  changing_ = false;
  if (status != GpuStatus::Ok) [[unlikely]] return status;
  backing_.reset();   // the VM context let go of its reference with the mapping
  return GpuStatus::Ok;
}

GpuStatus PvrRogueZsBuffer::cleanup(PvrRogueFwRuntime& runtime) {
  if (!object_.valid()) [[unlikely]] return GpuStatus::Invalid;
  if (cleaned_) return GpuStatus::Ok;
  uint32_t word = 0;
  switch (runtime.send_and_wait(make_cleanup_command(CleanupType::ZsBuffer, object_.fw_address()), kCommandTimeoutUs, &word)) {
    case FwStatus::Ok: break;
    case FwStatus::Busy:
    case FwStatus::NotRunning: return GpuStatus::Busy;
    case FwStatus::TimedOut: return GpuStatus::TimedOut;
    case FwStatus::BadSlot:
    case FwStatus::NotCreated: return GpuStatus::Invalid;
  }
  if ((word & kccb::kRtnCleanupBusy) != 0) return GpuStatus::Busy;
  cleaned_ = true;
  return GpuStatus::Ok;
}

void PvrRogueZsBuffer::release(IMmuFlusher* flusher) {
  SharedPointer<PvrRogueVmContext> vm;
  bool unmap = false;
  {
    kernel::ScopedMutex hold(mutex_);
    unmap = backing_ && flusher && vm_ && !changing_;
    if (unmap) {
      vm = vm_;
      changing_ = true;
    }
  }
  // A failure leaves the mapping to the VM context's own destruction (it holds the pages until then).
  if (unmap) (void)vm->unmap(address_, bytes_, *flusher);
  kernel::ScopedMutex hold(mutex_);
  changing_ = false;
  backing_.reset();
  object_.release();
  vm_.reset();
}

// --- Registry.

uint32_t PvrRogueZsBufferRegistry::allocate_id() {
  kernel::ScopedMutex hold(mutex_);
  for (uint32_t tries = 0; tries <= buffers_.count(); ++tries) {
    const uint32_t id = next_id_;
    next_id_ = next_id_ == UINT32_MAX ? 1 : next_id_ + 1;
    bool taken = false;
    for (const SharedPointer<PvrRogueZsBuffer>& buffer : buffers_) taken |= buffer->id() == id;
    if (!taken) return id;
  }
  return 0;   // (cannot happen: more IDs than buffers)
}

bool PvrRogueZsBufferRegistry::add(const SharedPointer<PvrRogueZsBuffer>& buffer) {
  if (!buffer || !buffer->ready() || buffer->id() == 0) [[unlikely]] return false;
  kernel::ScopedMutex hold(mutex_);
  for (const SharedPointer<PvrRogueZsBuffer>& known : buffers_) {
    if (known->id() == buffer->id()) [[unlikely]] return false;
  }
  return buffers_.push_back(buffer);
}

void PvrRogueZsBufferRegistry::remove(const PvrRogueZsBuffer* buffer) {
  kernel::ScopedMutex hold(mutex_);
  for (uint64_t i = 0; i < buffers_.count(); ++i) {
    if (buffers_[i].get() == buffer) {
      (void)buffers_.remove_at(i);
      return;
    }
  }
}

SharedPointer<PvrRogueZsBuffer> PvrRogueZsBufferRegistry::find(uint32_t id) {
  kernel::ScopedMutex hold(mutex_);
  for (const SharedPointer<PvrRogueZsBuffer>& buffer : buffers_) {
    if (buffer->id() == id) return buffer;
  }
  return SharedPointer<PvrRogueZsBuffer>();
}

uint32_t PvrRogueZsBufferRegistry::count() {
  kernel::ScopedMutex hold(mutex_);
  return static_cast<uint32_t>(buffers_.count());
}

void PvrRogueZsBufferRegistry::clear() {
  kernel::ScopedMutex hold(mutex_);
  buffers_.clear();
  pending_head_ = pending_count_ = 0;
}

void PvrRogueZsBufferRegistry::write_objects() {
  List<SharedPointer<PvrRogueZsBuffer>> copies(allocator_);
  {
    kernel::ScopedMutex hold(mutex_);
    pending_head_ = pending_count_ = 0;
    if (!copies.reserve(buffers_.count())) [[unlikely]] {
      for (const SharedPointer<PvrRogueZsBuffer>& buffer : buffers_) buffer->write_object();   // (the buffers' mutexes are leaves)
      return;
    }
    for (const SharedPointer<PvrRogueZsBuffer>& buffer : buffers_) (void)copies.push_back(buffer);
  }
  for (const SharedPointer<PvrRogueZsBuffer>& buffer : copies) buffer->write_object();
}

bool PvrRogueZsBufferRegistry::on_fwccb(const FwCommand& command) {
  const bool backing = command.type() == fwccb::kZsBufferBacking;
  if (!backing && command.type() != fwccb::kZsBufferUnbacking) [[unlikely]] return false;
  const uint32_t id = command.get32(FwCommand::kPayload + fwif::RogueFwifFwccbCmdZsbufferBackingData::zs_buffer_id.offset);
  kernel::ScopedMutex hold(mutex_);
  if (pending_count_ >= kMaxPending) [[unlikely]] return false;
  pending_[(pending_head_ + pending_count_) % kMaxPending] = ZsBufferRequest{id, backing};
  ++pending_count_;
  return true;
}

uint32_t PvrRogueZsBufferRegistry::pending() {
  kernel::ScopedMutex hold(mutex_);
  return pending_count_;
}

uint32_t PvrRogueZsBufferRegistry::take_requests(ArrayView<ZsBufferRequest> out) {
  kernel::ScopedMutex hold(mutex_);
  uint32_t n = 0;
  for (ZsBufferRequest& slot : out) {
    if (pending_count_ == 0) break;
    slot = pending_[pending_head_];
    pending_head_ = (pending_head_ + 1) % kMaxPending;
    --pending_count_;
    ++n;
  }
  return n;
}

bool PvrRogueZsBufferRegistry::answer(const ZsBufferRequest& request, const PvrRogueDeviceInfo& info, IMmuFlusher& flusher, FwCommand* reply) {
  const SharedPointer<PvrRogueZsBuffer> buffer = find(request.id);
  if (!buffer || !buffer->ready()) [[unlikely]] return false;
  const GpuStatus done = request.backing ? buffer->back(info, flusher) : buffer->unback(flusher);
  *reply = make_zs_buffer_update(request.backing, buffer->fw_address(), done == GpuStatus::Ok);
  return true;
}

}  // namespace hardware::pvr_rogue
