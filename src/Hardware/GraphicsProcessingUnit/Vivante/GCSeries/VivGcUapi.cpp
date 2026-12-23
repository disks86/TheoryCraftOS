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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcUapi.hpp"

namespace hardware::viv_gc {

namespace {

// The words of a buffer's memory, for the performance-monitor results the core writes there. Safe: DMA memory is page-aligned (so 4-byte
// aligned) and the view lives as long as the buffer, which is not freed while a submission that names it is in flight.
ArrayView<uint32_t> words_of(ByteView bytes) {
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4);
}

// Whether a view starts on a page boundary. Only the address's low bits are looked at; nothing is read through it.
bool page_aligned(ConstByteView bytes) { return (reinterpret_cast<uintptr_t>(bytes.data()) & (uapi::kPageBytes - 1)) == 0; }

uint32_t le32(ConstByteView bytes, uint64_t at) {
  return uint32_t(bytes[at]) | uint32_t(bytes[at + 1]) << 8 | uint32_t(bytes[at + 2]) << 16 | uint32_t(bytes[at + 3]) << 24;
}

UapiError from_map(MapStatus status) {
  switch (status) {
    case MapStatus::Done: return UapiError::None;
    case MapStatus::OutOfMemory: return UapiError::OutOfMemory;
    case MapStatus::NoAddressSpace:
    case MapStatus::AlreadyMapped:   // (softpin onto another buffer: the reference's range reservation answers ENOSPC)
    case MapStatus::ModeConflict:    // (this unit's limit: status file, Open gaps)
      return UapiError::NoSpace;
    case MapStatus::BadRange: return UapiError::Invalid;
    case MapStatus::NotReady: return UapiError::Io;
  }
  return UapiError::Io;
}

UapiError from_submit(SubmitStatus status) {
  switch (status) {
    case SubmitStatus::Done: return UapiError::None;
    case SubmitStatus::BadStream:
    case SubmitStatus::BadPipe:
    case SubmitStatus::BadPerfRequest: return UapiError::Invalid;
    case SubmitStatus::Busy:
    case SubmitStatus::Suspended: return UapiError::Busy;
    case SubmitStatus::Stopped: return UapiError::NoDevice;
    case SubmitStatus::PowerFailed:
    case SubmitStatus::HardwareError: return UapiError::Io;
  }
  return UapiError::Io;
}

}  // namespace

const char* uapi_error_name(UapiError error) {
  switch (error) {
    case UapiError::None: return "none";
    case UapiError::Invalid: return "EINVAL";
    case UapiError::NoDevice: return "ENXIO";
    case UapiError::NoEntry: return "ENOENT";
    case UapiError::TimedOut: return "ETIMEDOUT";
    case UapiError::Busy: return "EBUSY";
    case UapiError::OutOfMemory: return "ENOMEM";
    case UapiError::NoSpace: return "ENOSPC";
    case UapiError::Io: return "EIO";
  }
  return "unknown";
}

int uapi_errno(UapiError error) {
  static constexpr int kErrno[] = {0, 22, 6, 2, 110, 16, 12, 28, 5};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kErrno) / sizeof(kErrno[0]) ? kErrno[index] : 5;
}

// --- cores and parameters ----------------------------------------------------------------------------------------------------------------

VivGcGpu* VivGcDevice::core(uint32_t pipe) const {
  if (pipe >= kMaxPipes || !cores_) [[unlikely]] return nullptr;
  VivGcGpu* gpu = cores_(pipe);
  return gpu && gpu->started() ? gpu : nullptr;
}

UapiError VivGcDevice::get_param(uint32_t pipe, uint32_t param, uint64_t* value) const {
  if (!value || pipe >= kMaxPipes) [[unlikely]] return UapiError::Invalid;
  const VivGcGpu* gpu = core(pipe);
  if (!gpu) [[unlikely]] return UapiError::NoDevice;
  const VivGcIdentity& id = gpu->identity();
  using namespace uapi;
  if (param >= kParamFeatures0 && param <= kParamFeatures12) {
    *value = id.features[param - kParamFeatures0];   // FEATURES_0 = chipFeatures, FEATURES_n = chipMinorFeatures(n - 1)
    return UapiError::None;
  }
  switch (param) {
    case kParamGpuModel: *value = id.model; break;
    case kParamGpuRevision: *value = id.revision; break;
    case kParamStreamCount: *value = id.stream_count; break;
    case kParamRegisterMax: *value = id.register_max; break;
    case kParamThreadCount: *value = id.thread_count; break;
    case kParamVertexCacheSize: *value = id.vertex_cache_size; break;
    case kParamShaderCoreCount: *value = id.shader_core_count; break;
    case kParamPixelPipes: *value = id.pixel_pipes; break;
    case kParamVertexOutputBufferSize: *value = id.vertex_output_buffer_size; break;
    case kParamBufferSize: *value = id.buffer_size; break;
    case kParamInstructionCount: *value = id.instruction_count; break;
    case kParamNumConstants: *value = id.num_constants; break;
    case kParamNumVaryings: *value = id.varyings_count; break;
    case kParamSoftpinStartAddr: *value = id.mmu == MmuVersion::V2 ? uint64_t{VivGcAddressSpace::kSoftpinStart} : ~uint64_t{0}; break;
    case kParamProductId: *value = id.product_id; break;
    case kParamCustomerId: *value = id.customer_id; break;
    case kParamEcoId: *value = id.eco_id; break;
    default: return UapiError::Invalid;
  }
  return UapiError::None;
}

UapiError VivGcDevice::pm_query_domain(uint32_t pipe, uint32_t iter, PerfDomainInfo* out) const {
  if (pipe >= kMaxPipes || !out) [[unlikely]] return UapiError::Invalid;
  const VivGcGpu* gpu = core(pipe);
  if (!gpu) [[unlikely]] return UapiError::NoDevice;
  return perf_query_domain_info(gpu->identity(), iter, out) ? UapiError::None : UapiError::Invalid;
}

UapiError VivGcDevice::pm_query_signal(uint32_t pipe, uint32_t domain, uint32_t iter, PerfSignalInfo* out) const {
  if (pipe >= kMaxPipes || !out) [[unlikely]] return UapiError::Invalid;
  const VivGcGpu* gpu = core(pipe);
  if (!gpu) [[unlikely]] return UapiError::NoDevice;
  return perf_query_signal_info(gpu->identity(), domain, iter, out) ? UapiError::None : UapiError::Invalid;
}

// --- buffers -----------------------------------------------------------------------------------------------------------------------------

VivGcDevice::Buffer* VivGcDevice::find_locked(uint32_t handle) {
  Buffer** found = handles_.find(handle);
  return found ? *found : nullptr;
}

const VivGcDevice::Buffer* VivGcDevice::find_locked(uint32_t handle) const {
  Buffer* const* found = handles_.find(handle);
  return found ? *found : nullptr;
}

bool VivGcDevice::mapping_live(const Mapping& mapping) const {
  return mapping.core && mapping.core->started() && mapping.core->session() == mapping.session;
}

UapiError VivGcDevice::gem_new(uint64_t size, uint32_t flags, uint32_t* handle) {
  if (!handle) [[unlikely]] return UapiError::Invalid;
  *handle = 0;
  if ((flags & ~(uapi::kBoCacheMask | uapi::kBoForceMmu)) != 0) [[unlikely]] return UapiError::Invalid;
  const uint32_t mode = flags & uapi::kBoCacheMask;
  if (mode != uapi::kBoCached && mode != uapi::kBoWc && mode != uapi::kBoUncached) [[unlikely]] return UapiError::Invalid;
  if (size == 0) [[unlikely]] return UapiError::Invalid;
  // A GPU address space is 32 bits wide: nothing larger could ever be mapped.
  if (size > (uint64_t{1} << 32) - uapi::kPageBytes) [[unlikely]] return UapiError::OutOfMemory;
  const uint64_t bytes = (size + uapi::kPageBytes - 1) & ~(uapi::kPageBytes - 1);

  kernel::ScopedMutex guard(mutex_);
  reap_locked();
  Buffer* buffer = bos_.emplace(allocator_);
  if (!buffer) [[unlikely]] return UapiError::OutOfMemory;
  if (!buffer->memory.allocate(allocator_, bytes, uapi::kPageBytes)) [[unlikely]] {
    (void)bos_.erase(buffer);
    return UapiError::OutOfMemory;
  }
  buffer->memory.clean();   // (the zeroes reach memory before any core reads it)
  const UapiError published = publish_locked(buffer, flags, handle);
  if (published != UapiError::None) [[unlikely]] {
    buffer->memory.release();
    (void)bos_.erase(buffer);
  }
  return published;
}

UapiError VivGcDevice::publish_locked(Buffer* buffer, uint32_t flags, uint32_t* handle) {
  // A handle not in use (0 is never one).
  uint32_t candidate = next_handle_;
  while (candidate == 0 || handles_.find(candidate)) ++candidate;
  if (!handles_.put(candidate, buffer)) [[unlikely]] return UapiError::OutOfMemory;
  next_handle_ = candidate + 1;
  buffer->handle = candidate;
  buffer->flags = flags;
  *handle = candidate;
  return UapiError::None;
}

UapiError VivGcDevice::gem_userptr(const uapi::UserptrArgs& args, uint32_t* handle) {
  using namespace uapi;
  if (!handle) [[unlikely]] return UapiError::Invalid;
  *handle = 0;
  if (args.flags == 0 || (args.flags & ~(kUserptrRead | kUserptrWrite)) != 0) [[unlikely]] return UapiError::Invalid;
  if (args.cpu.empty() || !page_aligned(args.cpu) || (args.cpu.size() & (uapi::kPageBytes - 1)) != 0) [[unlikely]] return UapiError::Invalid;
  // A GPU address space is 32 bits wide: nothing larger could ever be mapped.
  if (args.cpu.size() > (uint64_t{1} << 32) - uapi::kPageBytes) [[unlikely]] return UapiError::OutOfMemory;
  if (args.pages.size() != args.cpu.size() / uapi::kPageBytes) [[unlikely]] return UapiError::Invalid;
  for (const uint64_t page : args.pages)
    if ((page & (uapi::kPageBytes - 1)) != 0) [[unlikely]] return UapiError::Invalid;

  kernel::ScopedMutex guard(mutex_);
  reap_locked();
  Buffer* buffer = bos_.emplace(allocator_);
  if (!buffer) [[unlikely]] return UapiError::OutOfMemory;
  if (!buffer->pages.resize(args.pages.size())) [[unlikely]] {
    (void)bos_.erase(buffer);
    return UapiError::OutOfMemory;
  }
  for (uint64_t i = 0; i < args.pages.size(); ++i) buffer->pages[i] = args.pages[i];
  buffer->user_memory = true;
  buffer->user = args.cpu;
  buffer->gpu_writeable = (args.flags & kUserptrWrite) != 0;
  const UapiError published = publish_locked(buffer, kBoCached, handle);
  if (published != UapiError::None) [[unlikely]] {
    (void)bos_.erase(buffer);   // (the owner keeps its pages: it is not told)
    return published;
  }
  buffer->owner = args.owner;
  return UapiError::None;
}

UapiError VivGcDevice::gem_info(uint32_t handle, ByteView* cpu) {
  if (!cpu) [[unlikely]] return UapiError::Invalid;
  kernel::ScopedMutex guard(mutex_);
  const Buffer* buffer = find_locked(handle);
  if (!buffer) [[unlikely]] return UapiError::NoEntry;
  *cpu = buffer->cpu();
  return UapiError::None;
}

UapiError VivGcDevice::gem_close(uint32_t handle) {
  kernel::ScopedMutex guard(mutex_);
  Buffer* buffer = find_locked(handle);
  if (!buffer) [[unlikely]] return UapiError::NoEntry;
  (void)handles_.remove(handle);
  buffer->closed = true;
  if (idle_locked(*buffer)) free_locked(buffer);
  return UapiError::None;
}

bool VivGcDevice::idle_locked(const Buffer& buffer) const {
  for (uint32_t pipe = 0; pipe < kMaxPipes; ++pipe) {
    const Mapping& mapping = buffer.mappings[pipe];
    if (!mapping_live(mapping)) continue;   // the core stopped: its jobs were failed with it
    const uint64_t newest = buffer.read_fence[pipe] > buffer.write_fence[pipe] ? buffer.read_fence[pipe] : buffer.write_fence[pipe];
    if (newest > mapping.core->completed_fence()) return false;
  }
  return true;
}

void VivGcDevice::release_locked(Buffer* buffer) {
  for (uint32_t pipe = 0; pipe < kMaxPipes; ++pipe) {
    Mapping& mapping = buffer->mappings[pipe];
    if (mapping_live(mapping)) (void)mapping.core->unmap_buffer(mapping.gpu, buffer->bytes());
    mapping = Mapping{};
  }
  if (!buffer->closed) (void)handles_.remove(buffer->handle);
  if (buffer->user_memory) {
    IVivGcUserPages* owner = buffer->owner;
    buffer->owner = nullptr;
    buffer->user = ByteView();
    if (owner) owner->release();
  } else {
    buffer->memory.release();
  }
}

void VivGcDevice::free_locked(Buffer* buffer) {
  release_locked(buffer);
  (void)bos_.erase(buffer);
}

void VivGcDevice::reap_locked() {
  ObjectCursor cursor;
  for (bool more = bos_.first(&cursor); more;) {
    Buffer* buffer = bos_.element(cursor);
    if (buffer->closed && idle_locked(*buffer)) {
      release_locked(buffer);
      more = bos_.erase(&cursor);
    } else {
      more = bos_.next(&cursor);
    }
  }
  for (bool more = pending_.first(&cursor); more;) {
    const Pending* pending = pending_.element(cursor);
    const bool finished = !pending->core->started() || pending->core->session() != pending->session || pending->core->completed_fence() >= pending->fence;
    more = finished ? pending_.erase(&cursor) : pending_.next(&cursor);
  }
}

uint64_t VivGcDevice::buffer_count() const {
  kernel::ScopedMutex guard(mutex_);
  return bos_.count();
}

uint32_t VivGcDevice::gpu_address(uint32_t handle, uint32_t pipe) const {
  if (pipe >= kMaxPipes) [[unlikely]] return 0;
  kernel::ScopedMutex guard(mutex_);
  const Buffer* buffer = find_locked(handle);
  if (!buffer || !mapping_live(buffer->mappings[pipe])) return 0;
  return buffer->mappings[pipe].gpu;
}

// --- waiting -----------------------------------------------------------------------------------------------------------------------------

uint32_t VivGcDevice::wait_targets_locked(const Buffer& buffer, bool writers_only, int32_t only_pipe, WaitTarget (&out)[2 * kMaxPipes]) const {
  uint32_t count = 0;
  for (uint32_t pipe = 0; pipe < kMaxPipes; ++pipe) {
    if (only_pipe >= 0 && static_cast<uint32_t>(only_pipe) != pipe) continue;
    const Mapping& mapping = buffer.mappings[pipe];
    if (!mapping_live(mapping)) continue;
    if (buffer.write_fence[pipe] != 0) out[count++] = {mapping.core, buffer.write_fence[pipe]};
    if (!writers_only && buffer.read_fence[pipe] != 0) out[count++] = {mapping.core, buffer.read_fence[pipe]};
  }
  return count;
}

UapiError VivGcDevice::wait_all(const WaitTarget* targets, uint32_t count, bool nonblock, uint64_t deadline_us) {
  for (uint32_t i = 0; i < count; ++i) {
    VivGcGpu& gpu = *targets[i].core;
    if (gpu.wait(targets[i].fence, 0) != driver::FenceStatus::TimedOut) continue;   // done or failed: no longer in use
    if (nonblock) return UapiError::Busy;
    const uint64_t now = time_.now_us();
    if (now >= deadline_us) return UapiError::TimedOut;
    if (gpu.wait(targets[i].fence, deadline_us - now) == driver::FenceStatus::TimedOut) return UapiError::TimedOut;
  }
  return UapiError::None;
}

UapiError VivGcDevice::wait_fence(uint32_t pipe, uint64_t fence, uint32_t flags, uint64_t deadline_us) {
  if ((flags & ~uapi::kWaitNonblock) != 0 || pipe >= kMaxPipes) [[unlikely]] return UapiError::Invalid;
  VivGcGpu* gpu = core(pipe);
  if (!gpu) [[unlikely]] return UapiError::NoDevice;
  if (fence > gpu->last_fence()) [[unlikely]] return UapiError::Invalid;   // never issued
  const WaitTarget target{gpu, fence};
  return wait_all(&target, 1, (flags & uapi::kWaitNonblock) != 0, deadline_us);
}

UapiError VivGcDevice::gem_wait(uint32_t pipe, uint32_t handle, uint32_t flags, uint64_t deadline_us) {
  if ((flags & ~uapi::kWaitNonblock) != 0 || pipe >= kMaxPipes) [[unlikely]] return UapiError::Invalid;
  if (!core(pipe)) [[unlikely]] return UapiError::NoDevice;
  WaitTarget targets[2 * kMaxPipes];
  uint32_t count = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    const Buffer* buffer = find_locked(handle);
    if (!buffer) [[unlikely]] return UapiError::NoEntry;
    count = wait_targets_locked(*buffer, false, static_cast<int32_t>(pipe), targets);
  }
  return wait_all(targets, count, (flags & uapi::kWaitNonblock) != 0, deadline_us);
}

UapiError VivGcDevice::gem_cpu_prep(uint32_t handle, uint32_t op, uint64_t deadline_us) {
  if ((op & ~(uapi::kPrepRead | uapi::kPrepWrite | uapi::kPrepNoSync)) != 0) [[unlikely]] return UapiError::Invalid;
  WaitTarget targets[2 * kMaxPipes];
  uint32_t count = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    const Buffer* buffer = find_locked(handle);
    if (!buffer) [[unlikely]] return UapiError::NoEntry;
    // Reading waits for the writers; writing waits for every user.
    count = wait_targets_locked(*buffer, (op & uapi::kPrepWrite) == 0, -1, targets);
  }
  const UapiError waited = wait_all(targets, count, (op & uapi::kPrepNoSync) != 0, deadline_us);
  if (waited != UapiError::None) return waited;
  kernel::ScopedMutex guard(mutex_);
  if (const Buffer* buffer = find_locked(handle)) buffer->invalidate();   // what the GPU wrote, not stale lines
  return UapiError::None;
}

UapiError VivGcDevice::gem_cpu_fini(uint32_t handle, uint32_t flags) {
  if (flags != 0) [[unlikely]] return UapiError::Invalid;
  kernel::ScopedMutex guard(mutex_);
  const Buffer* buffer = find_locked(handle);
  if (!buffer) [[unlikely]] return UapiError::NoEntry;
  buffer->clean();
  return UapiError::None;
}

// --- submission --------------------------------------------------------------------------------------------------------------------------

UapiError VivGcDevice::map_locked(Buffer& buffer, uint32_t pipe, VivGcGpu& gpu, bool softpin, uint64_t presumed) {
  Mapping& mapping = buffer.mappings[pipe];
  if (mapping_live(mapping) && mapping.core == &gpu) {
    if (softpin && mapping.gpu != presumed) [[unlikely]] return UapiError::Invalid;   // a buffer has one address per core
    return UapiError::None;
  }
  // A mapping of a core that stopped went with its address space; the fences of that session are over too.
  mapping = Mapping{};
  buffer.read_fence[pipe] = buffer.write_fence[pipe] = 0;
  uint32_t address = 0;
  MapStatus status = MapStatus::Done;
  if (softpin) {
    if (presumed < VivGcAddressSpace::kSoftpinStart || presumed > VivGcAddressSpace::kTop - buffer.bytes() ||
        (presumed & (uapi::kPageBytes - 1)) != 0) [[unlikely]]
      return UapiError::Invalid;
    address = static_cast<uint32_t>(presumed);
    status = buffer.user_memory ? gpu.map_page_list_at(address, buffer.pages.view(), buffer.gpu_writeable)
                                : gpu.map_buffer_at(address, buffer.memory.bus(), buffer.memory.size());
  } else if (buffer.user_memory) {
    status = gpu.map_page_list(buffer.pages.view(), buffer.gpu_writeable, &address);
  } else {
    status = gpu.map_buffer(buffer.memory.bus(), buffer.memory.size(), (buffer.flags & uapi::kBoForceMmu) != 0, &address);
  }
  if (status != MapStatus::Done) [[unlikely]] return from_map(status);
  mapping = Mapping{&gpu, gpu.session(), address};
  return UapiError::None;
}

UapiError VivGcDevice::gem_submit(const uapi::SubmitArgs& args, uint64_t* fence) {
  using namespace uapi;
  if (!fence) [[unlikely]] return UapiError::Invalid;
  *fence = 0;
  // The checks that need no core and no buffer (section 17).
  if (args.pipe >= kMaxPipes || args.exec_state > kPipeVg || (args.flags & ~kSubmitFlags) != 0) [[unlikely]] return UapiError::Invalid;
  if (args.stream.empty() || (args.stream.size() & 3) != 0 || args.stream.size() > kMaxStreamBytes) [[unlikely]] return UapiError::Invalid;
  if (args.bos.size() > kMaxSubmitBos || args.relocs.size() > kMaxSubmitRelocs || args.pmrs.size() > kMaxSubmitPmrs) [[unlikely]]
    return UapiError::Invalid;
  // No sync-file objects in this OS (status file): a fence fd cannot be taken or given.
  if ((args.flags & (kSubmitFenceFdIn | kSubmitFenceFdOut)) != 0) [[unlikely]] return UapiError::Invalid;
  VivGcGpu* gpu = core(args.pipe);
  if (!gpu) [[unlikely]] return UapiError::NoDevice;
  const bool softpin = (args.flags & kSubmitSoftpin) != 0;
  if (softpin && (gpu->identity().mmu == MmuVersion::V1 || !args.relocs.empty())) [[unlikely]] return UapiError::Invalid;
  // VG jobs run on GC355-class cores (FE20); VivGcGpu::submit refuses an exec state the core does not have (EINVAL).
  const Pipe pipe = args.exec_state == kPipe3d ? Pipe::ThreeD : args.exec_state == kPipe2d ? Pipe::TwoD : Pipe::Vg;
  for (const SubmitBo& bo : args.bos)
    if ((bo.flags & ~(kSubmitBoRead | kSubmitBoWrite)) != 0) [[unlikely]] return UapiError::Invalid;
  uint64_t previous_end = 0;
  for (const SubmitReloc& reloc : args.relocs) {
    if ((reloc.submit_offset & 3) != 0 || reloc.submit_offset < previous_end || reloc.submit_offset > args.stream.size() - 4 ||
        reloc.reloc_idx >= args.bos.size() || reloc.flags != 0) [[unlikely]]
      return UapiError::Invalid;
    previous_end = uint64_t{reloc.submit_offset} + 4;   // increasing: the next one starts after this word
  }
  for (const SubmitPmr& pmr : args.pmrs)
    if (pmr.read_idx >= args.bos.size()) [[unlikely]] return UapiError::Invalid;

  kernel::ScopedMutex guard(mutex_);
  reap_locked();
  // The buffers, mapped on this core.
  List<Buffer*> buffers(allocator_);
  if (!buffers.resize(args.bos.size())) [[unlikely]] return UapiError::OutOfMemory;
  for (uint64_t i = 0; i < args.bos.size(); ++i) {
    Buffer* buffer = find_locked(args.bos[i].handle);
    if (!buffer) [[unlikely]] return UapiError::NoEntry;
    const UapiError mapped = map_locked(*buffer, args.pipe, *gpu, softpin, args.bos[i].presumed);
    if (mapped != UapiError::None) [[unlikely]] return mapped;
    buffers[i] = buffer;
  }
  // The stream, with the relocations written in.
  List<uint32_t> words(allocator_);
  List<uint32_t> relocation_offsets(allocator_);
  if (!words.resize(args.stream.size() / 4) || !relocation_offsets.resize(args.relocs.size())) [[unlikely]] return UapiError::OutOfMemory;
  for (uint64_t i = 0; i < words.count(); ++i) words[i] = le32(args.stream, i * 4);
  for (uint64_t i = 0; i < args.relocs.size(); ++i) {
    const SubmitReloc& reloc = args.relocs[i];
    const Buffer& target = *buffers[reloc.reloc_idx];
    if (reloc.reloc_offset > target.bytes() - 4) [[unlikely]] return UapiError::Invalid;   // must lie inside the buffer
    words[reloc.submit_offset / 4] = target.mappings[args.pipe].gpu + static_cast<uint32_t>(reloc.reloc_offset);
    relocation_offsets[i] = reloc.submit_offset;
  }
  // Implicit synchronisation: this core runs its own jobs in order; work of the other cores that this job must follow is waited for here.
  if ((args.flags & kSubmitNoImplicit) == 0) {
    for (uint64_t i = 0; i < args.bos.size(); ++i) {
      WaitTarget targets[2 * kMaxPipes];
      const uint32_t count = wait_targets_locked(*buffers[i], (args.bos[i].flags & kSubmitBoWrite) == 0, -1, targets);
      for (uint32_t t = 0; t < count; ++t) {
        if (targets[t].core == gpu) continue;
        const UapiError waited = wait_all(&targets[t], 1, false, time_.now_us() + kSubmitWaitUs);
        if (waited != UapiError::None) [[unlikely]] return UapiError::Busy;
      }
    }
  }
  // The performance-monitor requests, kept with the submission until its fence.
  Pending* pending = nullptr;
  if (!args.pmrs.empty()) {
    pending = pending_.emplace(allocator_);
    if (!pending || !pending->requests.resize(args.pmrs.size())) [[unlikely]] {
      if (pending) (void)pending_.erase(pending);
      return UapiError::OutOfMemory;
    }
    for (uint64_t i = 0; i < args.pmrs.size(); ++i) {
      const SubmitPmr& pmr = args.pmrs[i];
      VivGcPerfRequest& request = pending->requests[i];
      request.flags = pmr.flags;
      request.domain = pmr.domain;
      request.signal = pmr.signal;
      request.sequence = pmr.sequence;
      request.read_offset = pmr.read_offset;
      request.buffer = words_of(buffers[pmr.read_idx]->cpu());
    }
  }
  // Write-combined and uncached buffers: what the CPU wrote must be in memory before the core reads it (status file: they are cached memory
  // here, kept coherent at submission and at CPU_PREP / CPU_FINI).
  for (Buffer* buffer : buffers)
    if ((buffer->flags & kBoCacheMask) != kBoCached) buffer->clean();

  VivGcJob job;
  job.stream = words.view();
  job.relocation_offsets = relocation_offsets.view();
  job.pipe = pipe;
  if (pending) job.perf = pending->requests.view();
  uint64_t issued = 0;
  const SubmitStatus status = gpu->submit(job, &issued);
  if (status != SubmitStatus::Done) [[unlikely]] {
    if (pending) (void)pending_.erase(pending);
    return from_submit(status);
  }
  if (pending) {
    pending->core = gpu;
    pending->session = gpu->session();
    pending->fence = issued;
  }
  for (uint64_t i = 0; i < args.bos.size(); ++i) {
    if (args.bos[i].flags & kSubmitBoRead) buffers[i]->read_fence[args.pipe] = issued;
    if (args.bos[i].flags & kSubmitBoWrite) buffers[i]->write_fence[args.pipe] = issued;
  }
  // A buffer named by a performance request is written by the core (the samples): CPU_PREP must wait for the job.
  for (const SubmitPmr& pmr : args.pmrs) buffers[pmr.read_idx]->write_fence[args.pipe] = issued;
  *fence = issued;
  return UapiError::None;
}

// --- teardown ----------------------------------------------------------------------------------------------------------------------------

VivGcDevice::~VivGcDevice() {
  kernel::ScopedMutex guard(mutex_);
  ObjectCursor cursor;
  for (bool more = pending_.first(&cursor); more;) {
    const Pending* pending = pending_.element(cursor);
    if (pending->core && pending->core->started() && pending->core->session() == pending->session) {
      const WaitTarget target{pending->core, pending->fence};
      (void)wait_all(&target, 1, false, time_.now_us() + kCloseWaitUs);
    }
    more = pending_.erase(&cursor);
  }
  while (bos_.first(&cursor)) {
    Buffer* buffer = bos_.element(cursor);
    WaitTarget targets[2 * kMaxPipes];
    const uint32_t count = wait_targets_locked(*buffer, false, -1, targets);
    (void)wait_all(targets, count, false, time_.now_us() + kCloseWaitUs);
    free_locked(buffer);
  }
}

}  // namespace hardware::viv_gc
