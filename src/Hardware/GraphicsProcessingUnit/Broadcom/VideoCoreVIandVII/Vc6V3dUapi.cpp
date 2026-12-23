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

// Section 17 of docs/Hardware/Broadcom/VideoCoreVIandVII.md: the ioctls on Vc6V3dDevice. The order of the checks, and so which error a
// request with several faults gets, follows the Linux driver the section describes.
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dCounters.hpp"

namespace hardware::vc6_v3d {

using namespace uapi;

namespace {

constexpr int32_t kEio = 5;
// A full queue or a suspended device: the submission is retried every millisecond for this long (the hang check resets a stuck job in 500 ms).
constexpr uint64_t kSubmitRetryUs = 30'000'000;
constexpr uint64_t kSubmitRetryStepUs = 1'000;
// A file being closed waits for its jobs in slices of this length.
constexpr uint64_t kCloseWaitUs = 1'000'000;

static_assert(kQueueCount <= kMaxWaits, "one fence per queue must fit a job's waits");

// Adds `fence` to `waits`, keeping one (the latest) per queue: the jobs of a queue finish in order, so the latest covers the earlier ones.
void add_wait(Vc6V3dWaits& waits, const Vc6V3dFence& fence) {
  if (!fence.valid()) return;
  for (uint32_t i = 0; i < waits.count; ++i) {
    Vc6V3dFence& f = waits.fences[i];
    if (f.queue == fence.queue) {
      f.value = fence.value > f.value ? fence.value : f.value;
      return;
    }
  }
  waits.fences[waits.count++] = fence;
}

// User pointer arithmetic: element `index` of `size` bytes from `base`; false if it wraps (the read then fails with -EFAULT).
bool user_element(uint64_t base, uint64_t index, uint64_t size, uint64_t* out) {
  uint64_t offset = 0;
  if (__builtin_mul_overflow(index, size, &offset) || __builtin_add_overflow(base, offset, out)) [[unlikely]] return false;
  return true;
}

template <class T>
[[nodiscard]] bool read_user(IVc6V3dUserMemory& user, uint64_t address, T* out) {
  return user.read(address, bytes_of(*out));
}
template <class T>
[[nodiscard]] bool read_user_element(IVc6V3dUserMemory& user, uint64_t base, uint64_t index, T* out) {
  uint64_t address = 0;
  if (!user_element(base, index, sizeof(T), &address)) [[unlikely]] return false;
  return read_user(user, address, out);
}

// The error a device refusal becomes.
int32_t submit_errno(SubmitError error) {
  switch (error) {
    case SubmitError::None: return 0;
    case SubmitError::NoSuchPerfmon: return -kEnoent;
    case SubmitError::PerfmonGlobal: return -kEagain;
    case SubmitError::Stopped:
    case SubmitError::Lost: return -kEnodev;
    case SubmitError::QueueFull: return -kEbusy;
    case SubmitError::BadJob:
    case SubmitError::NotMapped:
    case SubmitError::BadFence:
    case SubmitError::Unsupported: return -kEinval;
  }
  return -kEinval;
}

int32_t buffer_errno(BufferError error) {
  switch (error) {
    case BufferError::None: return 0;
    case BufferError::BadSize: return -kEinval;
    case BufferError::OutOfMemory:
    case BufferError::BeyondPhysicalLimit: return -kEnomem;
    case BufferError::OutOfAddresses: return -kEnospc;
    case BufferError::Stopped: return -kEnodev;
    case BufferError::FlushFailed: return -kEio;
  }
  return -kEinval;
}

// Copies a NUL-terminated name into `out` (zero-filled, always terminated), as strscpy truncates.
template <uint64_t N>
void copy_name(char (&out)[N], const char* name) {
  for (char& c : out) c = 0;
  if (!name) return;
  for (uint64_t i = 0; i + 1 < N && name[i] != 0; ++i) out[i] = name[i];
}

}  // namespace

// --- buffer objects

void Vc6V3dBufferObject::fences(Vc6V3dFence out[kQueueCount]) {
  kernel::ScopedMutex guard(lock_);
  for (uint32_t i = 0; i < kQueueCount; ++i) out[i] = Vc6V3dFence{static_cast<Queue>(i), fences_[i]};
}

void Vc6V3dBufferObject::add_fence(const Vc6V3dFence& fence) {
  const uint32_t index = static_cast<uint32_t>(fence.queue);
  if (index >= kQueueCount || !fence.valid()) [[unlikely]] return;
  kernel::ScopedMutex guard(lock_);
  if (fence.value > fences_[index]) fences_[index] = fence.value;
}

// --- the driver

UniquePointer<Vc6V3dFile> Vc6V3dDrm::open(bool authenticated) {
  const uint32_t client = __atomic_fetch_add(&next_client_, 1, __ATOMIC_RELAXED);
  return UniquePointer<Vc6V3dFile>::make(allocator_, *this, client, authenticated);
}

// --- the file

struct Vc6V3dFile::SubmitExtensions {
  explicit SubmitExtensions(allocators::IAllocator& allocator)
      : out_syncs(allocator), query_offsets(allocator), query_syncs(allocator), query_perfmons(allocator) {}
  // multisync (17.2 id 1)
  bool multisync = false;
  uint64_t in_syncs = 0;
  uint32_t in_sync_count = 0;
  uint32_t wait_stage = 0;
  List<uint32_t> out_syncs;   // syncobj handles, each found when the extension was read
  // the CPU job (ids 2-7; 0: none)
  uint32_t cpu_kind = 0;
  IndirectCsd indirect = {};
  SharedPointer<Vc6V3dBufferObject> indirect_buffer;
  uint32_t offset = 0, stride = 0, count = 0, nperfmons = 0, ncounters = 0;
  bool do_64bit = false, do_partial = false, availability_bit = false;
  List<uint32_t> query_offsets;    // timestamp queries
  List<uint32_t> query_syncs;      // one syncobj per query
  List<uint32_t> query_perfmons;   // performance queries: nperfmons per query
};

Vc6V3dFile::Vc6V3dFile(Vc6V3dDrm& drm, uint32_t client, bool authenticated)
    : device_(drm.device()),
      allocator_(drm.allocator()),
      client_(client),
      authenticated_(authenticated),
      buffers_(drm.allocator()),
      syncobjs_(drm.allocator()),
      perfmons_(drm.allocator()),
      in_flight_(drm.allocator()) {}

Vc6V3dFile::~Vc6V3dFile() {
  // The jobs keep using the buffers until they finish: wait for them (the hang check ends a stuck one), then let the buffers go.
  kernel::ScopedMutex guard(mutex_);
  for (UniquePointer<InFlight>& flight : in_flight_)
    while (device_.wait(flight->last, kCloseWaitUs) == driver::FenceStatus::TimedOut) {
    }
  in_flight_.clear();
  for (const uint32_t id : perfmons_) (void)device_.perfmon_destroy(id);
  perfmons_.clear();
  syncobjs_.clear();
  buffers_.clear();
}

int32_t Vc6V3dFile::ioctl(uint32_t nr, ByteView argument, IVc6V3dUserMemory& user) {
  // As DRM's ioctl entry: the structure zero-filled, the caller's bytes copied over its start, the structure copied back for the ioctls that
  // return something, whatever the result.
  auto call = [&](auto& value, bool copy_out, auto&& run) -> int32_t {
    ByteView bytes = bytes_of(value);
    bytes.fill(0);
    (void)bytes.copy_from(ConstByteView(argument).at_most(bytes.size()));
    const int32_t result = run(value);
    if (copy_out) (void)argument.copy_from(ConstByteView(bytes).at_most(argument.size()));
    return result;
  };
  const bool submit = nr == kIoctlSubmitCl || nr == kIoctlSubmitTfu || nr == kIoctlSubmitCsd || nr == kIoctlSubmitCpu;
  if (submit && !authenticated_) [[unlikely]] return -kEacces;
  switch (nr) {
    case kIoctlSubmitCl: {
      SubmitCl v;
      return call(v, true, [&](SubmitCl& a) { return submit_cl(a, user); });
    }
    case kIoctlWaitBo: {
      WaitBo v;
      return call(v, true, [&](WaitBo& a) { return wait_bo(a); });
    }
    case kIoctlCreateBo: {
      CreateBo v;
      return call(v, true, [&](CreateBo& a) { return create_bo(a); });
    }
    case kIoctlMmapBo: {
      MmapBo v;
      return call(v, true, [&](MmapBo& a) { return mmap_bo(a); });
    }
    case kIoctlGetParam: {
      GetParam v;
      return call(v, true, [&](GetParam& a) { return get_param(a); });
    }
    case kIoctlGetBoOffset: {
      GetBoOffset v;
      return call(v, true, [&](GetBoOffset& a) { return get_bo_offset(a); });
    }
    case kIoctlSubmitTfu: {
      SubmitTfu v;
      return call(v, false, [&](SubmitTfu& a) { return submit_tfu(a, user); });
    }
    case kIoctlSubmitCsd: {
      SubmitCsd v;
      return call(v, false, [&](SubmitCsd& a) { return submit_csd(a, user); });
    }
    case kIoctlPerfmonCreate: {
      PerfmonCreate v;
      return call(v, true, [&](PerfmonCreate& a) { return perfmon_create(a); });
    }
    case kIoctlPerfmonDestroy: {
      PerfmonDestroy v;
      return call(v, true, [&](PerfmonDestroy& a) { return perfmon_destroy(a); });
    }
    case kIoctlPerfmonGetValues: {
      PerfmonGetValues v;
      return call(v, true, [&](PerfmonGetValues& a) { return perfmon_get_values(a, user); });
    }
    case kIoctlSubmitCpu: {
      SubmitCpu v;
      return call(v, false, [&](SubmitCpu& a) { return submit_cpu(a, user); });
    }
    case kIoctlPerfmonGetCounter: {
      PerfmonGetCounter v;
      return call(v, true, [&](PerfmonGetCounter& a) { return perfmon_get_counter(a); });
    }
    case kIoctlPerfmonSetGlobal: {
      PerfmonSetGlobal v;
      return call(v, false, [&](PerfmonSetGlobal& a) { return perfmon_set_global(a); });
    }
    default: [[unlikely]] return -kEinval;
  }
}

// --- lookups (the mutex held)

Vc6V3dFile::BufferRef* Vc6V3dFile::find_buffer(uint32_t handle) {
  if (handle == 0) [[unlikely]] return nullptr;
  BufferRef* ref = buffers_.get(handle - 1);
  return ref && ref->object ? ref : nullptr;
}

Vc6V3dFile::Syncobj* Vc6V3dFile::find_syncobj(uint32_t handle) {
  if (handle == 0) [[unlikely]] return nullptr;
  Syncobj* s = syncobjs_.get(handle - 1);
  return s && s->handle == handle ? s : nullptr;
}

bool Vc6V3dFile::owns_perfmon(uint32_t id) const {
  if (id == 0) return false;
  for (const uint32_t mine : perfmons_)
    if (mine == id) return true;
  return false;
}

void Vc6V3dFile::forget_perfmon(uint32_t id) {
  for (uint64_t i = 0; i < perfmons_.count(); ++i)
    if (perfmons_[i] == id) {
      (void)perfmons_.remove_at(i);
      return;
    }
}

void Vc6V3dFile::reap() {
  uint64_t i = 0;
  while (i < in_flight_.count()) {
    InFlight& flight = *in_flight_[i];
    if (!device_.finished(flight.last)) {
      ++i;
      continue;
    }
    // A job this file's submission lost to a reset it caused (10.7: the guilty job fails with Hang).
    for (const Vc6V3dFence& fence : flight.fences) context_resets_ += device_.job_error(fence) == JobError::Hang;
    (void)in_flight_.remove_at(i);
  }
}

// --- parameters and buffers

int32_t Vc6V3dFile::get_param(GetParam& a) {
  if (a.pad != 0) [[unlikely]] return -kEinval;
  if (a.param <= kParamCoreIdent2) {
    if (a.value != 0) [[unlikely]] return -kEinval;
    static constexpr Vc6V3dDevice::LiveRegister kRegisters[] = {
        Vc6V3dDevice::LiveRegister::Uifcfg,     Vc6V3dDevice::LiveRegister::HubIdent1,  Vc6V3dDevice::LiveRegister::HubIdent2,
        Vc6V3dDevice::LiveRegister::HubIdent3,  Vc6V3dDevice::LiveRegister::CoreIdent0, Vc6V3dDevice::LiveRegister::CoreIdent1,
        Vc6V3dDevice::LiveRegister::CoreIdent2,
    };
    uint32_t value = 0;
    if (!device_.read_live_register(kRegisters[a.param], &value)) [[unlikely]] return device_.started() ? -kEio : -kEnodev;
    a.value = value;
    return 0;
  }
  const Vc6V3dFeatures& f = device_.features();
  switch (a.param) {
    case kParamSupportsTfu: a.value = f.has_tfu; return 0;
    case kParamSupportsCsd: a.value = f.has_csd; return 0;
    case kParamSupportsCacheFlush: a.value = 1; return 0;
    case kParamSupportsPerfmon: a.value = f.has_perfmon; return 0;
    case kParamSupportsMultisyncExt: a.value = 1; return 0;
    case kParamSupportsCpuQueue: a.value = 1; return 0;
    case kParamMaxPerfCounters: a.value = f.counter_sources; return 0;
    case kParamSupportsSuperPages: a.value = device_.large_pages(); return 0;
    case kParamGlobalResetCounter: a.value = device_.reset_count(); return 0;
    case kParamContextResetCounter: a.value = context_resets(); return 0;
    default: [[unlikely]] return -kEinval;
  }
}

uint64_t Vc6V3dFile::context_resets() {
  kernel::ScopedMutex guard(mutex_);
  reap();
  return context_resets_;
}

int32_t Vc6V3dFile::create_bo(CreateBo& a) {
  if (a.flags != 0) [[unlikely]] return -kEinval;
  Vc6V3dBuffer buffer;
  const BufferError error = device_.create_buffer(a.size, &buffer);
  if (error != BufferError::None) [[unlikely]] return buffer_errno(error);
  SharedPointer<Vc6V3dBufferObject> object = SharedPointer<Vc6V3dBufferObject>::make(allocator_, device_, static_cast<Vc6V3dBuffer&&>(buffer));
  if (!object) [[unlikely]] {
    device_.destroy_buffer(buffer);
    return -kEnomem;
  }
  uint32_t handle = 0;
  const int32_t r = import_buffer(object, &handle);
  if (r != 0) [[unlikely]] return r;
  a.handle = handle;
  a.offset = object->gpu_address();
  return 0;
}

int32_t Vc6V3dFile::import_buffer(const SharedPointer<Vc6V3dBufferObject>& object, uint32_t* handle) {
  if (!object || !handle) [[unlikely]] return -kEinval;
  kernel::ScopedMutex guard(mutex_);
  // The file's handle for this buffer if it has one (PRIME import of its own buffer), else the lowest free handle.
  BufferRef* free_slot = nullptr;
  uint32_t free_handle = 0;
  for (uint64_t i = 0; i < buffers_.count(); ++i) {
    BufferRef& ref = buffers_[i];
    if (ref.object == object) {
      *handle = ref.handle;
      return 0;
    }
    if (!ref.object && !free_slot) {
      free_slot = &ref;
      free_handle = uint32_t(i + 1);
    }
  }
  if (!free_slot) {
    if (buffers_.count() >= 0xFFFFFFFFull) [[unlikely]] return -kEnospc;
    if (!buffers_.push_back(BufferRef{})) [[unlikely]] return -kEnomem;
    free_handle = uint32_t(buffers_.count());
    free_slot = &buffers_[free_handle - 1];
  }
  free_slot->handle = free_handle;
  free_slot->object = object;
  *handle = free_handle;
  return 0;
}

int32_t Vc6V3dFile::close_handle(uint32_t handle) {
  kernel::ScopedMutex guard(mutex_);
  BufferRef* ref = find_buffer(handle);
  if (!ref) [[unlikely]] return -kEinval;
  ref->object.reset();   // the jobs still using it hold their own references
  ref->handle = 0;
  return 0;
}

SharedPointer<Vc6V3dBufferObject> Vc6V3dFile::lookup(uint32_t handle) {
  kernel::ScopedMutex guard(mutex_);
  BufferRef* ref = find_buffer(handle);
  return ref ? ref->object : SharedPointer<Vc6V3dBufferObject>();
}

int32_t Vc6V3dFile::mmap_bo(MmapBo& a) {
  if (a.flags != 0) [[unlikely]] return -kEinval;
  kernel::ScopedMutex guard(mutex_);
  BufferRef* ref = find_buffer(a.handle);
  if (!ref) [[unlikely]] return -kEnoent;
  a.offset = ref->object->mmap_offset();
  return 0;
}

SharedPointer<Vc6V3dBufferObject> Vc6V3dFile::mmap_lookup(uint64_t offset, uint64_t bytes, uint64_t* offset_in_buffer) {
  kernel::ScopedMutex guard(mutex_);
  if (bytes == 0) [[unlikely]] return SharedPointer<Vc6V3dBufferObject>();
  for (const BufferRef& ref : buffers_) {
    if (!ref.object) continue;
    const uint64_t start = ref.object->mmap_offset(), size = ref.object->size();
    if (offset < start || offset - start >= size || bytes > size - (offset - start)) continue;
    if (offset_in_buffer) *offset_in_buffer = offset - start;
    return ref.object;
  }
  return SharedPointer<Vc6V3dBufferObject>();
}

int32_t Vc6V3dFile::get_bo_offset(GetBoOffset& a) {
  kernel::ScopedMutex guard(mutex_);
  BufferRef* ref = find_buffer(a.handle);
  if (!ref) [[unlikely]] return -kEnoent;
  a.offset = ref->object->gpu_address();
  return 0;
}

int32_t Vc6V3dFile::wait_bo(WaitBo& a) {
  if (a.pad != 0) [[unlikely]] return -kEinval;
  driver::ITimeSource* time = device_.time_source();
  if (!time) [[unlikely]] return -kEnodev;
  const uint64_t start_us = time->now_us();
  SharedPointer<Vc6V3dBufferObject> object = lookup(a.handle);
  if (!object) [[unlikely]] return -kEinval;   // (DRM's reservation wait: an unknown handle is -EINVAL)
  Vc6V3dFence fences[kQueueCount];
  object->fences(fences);
  // The timeout in whole microseconds, rounded up so that the wait is never shorter than asked.
  const uint64_t timeout_us = a.timeout_ns / 1000 + (a.timeout_ns % 1000 != 0);
  int32_t result = 0;
  for (const Vc6V3dFence& fence : fences) {
    if (!fence.valid()) continue;
    const uint64_t spent = time->now_us() - start_us;
    const uint64_t left = spent < timeout_us ? timeout_us - spent : 0;
    // A failed job's fence has signalled too: the buffer is idle.
    if (device_.wait(fence, left) == driver::FenceStatus::TimedOut) {
      result = -kEtime;
      break;
    }
  }
  const uint64_t elapsed_us = time->now_us() - start_us;
  const uint64_t elapsed_ns = elapsed_us > UINT64_MAX / 1000 ? UINT64_MAX : elapsed_us * 1000;
  a.timeout_ns = elapsed_ns < a.timeout_ns ? a.timeout_ns - elapsed_ns : 0;
  // Timed out with time left: the wait was shorter than its precision; the caller tries again.
  if (result == -kEtime && a.timeout_ns != 0) result = -kEagain;
  return result;
}

// --- syncobjs

int32_t Vc6V3dFile::syncobj_create(uint32_t flags, uint32_t* handle) {
  if ((flags & ~kSyncobjCreateSignaled) != 0 || !handle) [[unlikely]] return -kEinval;
  kernel::ScopedMutex guard(mutex_);
  Syncobj made;
  made.state.kind = (flags & kSyncobjCreateSignaled) ? Vc6V3dSyncState::Kind::Signaled : Vc6V3dSyncState::Kind::Empty;
  for (uint64_t i = 0; i < syncobjs_.count(); ++i)
    if (syncobjs_[i].handle == 0) {
      made.handle = uint32_t(i + 1);
      syncobjs_[i] = made;
      *handle = made.handle;
      return 0;
    }
  if (syncobjs_.count() >= 0xFFFFFFFFull) [[unlikely]] return -kEnospc;
  made.handle = uint32_t(syncobjs_.count() + 1);
  if (!syncobjs_.push_back(made)) [[unlikely]] return -kEnomem;
  *handle = made.handle;
  return 0;
}

int32_t Vc6V3dFile::syncobj_destroy(uint32_t handle) {
  kernel::ScopedMutex guard(mutex_);
  Syncobj* s = find_syncobj(handle);
  if (!s) [[unlikely]] return -kEinval;
  *s = Syncobj{};
  return 0;
}

int32_t Vc6V3dFile::syncobj_reset(uint32_t handle) {
  kernel::ScopedMutex guard(mutex_);
  Syncobj* s = find_syncobj(handle);
  if (!s) [[unlikely]] return -kEinval;
  s->state = Vc6V3dSyncState{};
  return 0;
}

int32_t Vc6V3dFile::syncobj_signal(uint32_t handle) {
  kernel::ScopedMutex guard(mutex_);
  Syncobj* s = find_syncobj(handle);
  if (!s) [[unlikely]] return -kEinval;
  s->state = Vc6V3dSyncState{Vc6V3dSyncState::Kind::Signaled, Vc6V3dFence{}};
  return 0;
}

int32_t Vc6V3dFile::syncobj_state(uint32_t handle, Vc6V3dSyncState* out) {
  kernel::ScopedMutex guard(mutex_);
  Syncobj* s = find_syncobj(handle);
  if (!s || !out) [[unlikely]] return -kEinval;
  *out = s->state;
  return 0;
}

int32_t Vc6V3dFile::syncobj_replace(uint32_t handle, const Vc6V3dSyncState& state) {
  if (state.kind == Vc6V3dSyncState::Kind::Fence &&
      (static_cast<uint32_t>(state.fence.queue) >= kQueueCount || !state.fence.valid() ||
       state.fence.value > device_.last_fence(state.fence.queue))) [[unlikely]]
    return -kEinval;
  kernel::ScopedMutex guard(mutex_);
  Syncobj* s = find_syncobj(handle);
  if (!s) [[unlikely]] return -kEinval;
  s->state = state;
  return 0;
}

int32_t Vc6V3dFile::syncobj_wait(uint32_t handle, uint64_t timeout_ns) {
  Vc6V3dSyncState state;
  const int32_t r = syncobj_state(handle, &state);
  if (r != 0) [[unlikely]] return r;
  if (state.kind == Vc6V3dSyncState::Kind::Signaled) return 0;
  if (state.kind == Vc6V3dSyncState::Kind::Empty) return -kEinval;
  const uint64_t timeout_us = timeout_ns / 1000 + (timeout_ns % 1000 != 0);
  return device_.wait(state.fence, timeout_us) == driver::FenceStatus::TimedOut ? -kEtime : 0;
}

// --- submission helpers (the mutex held)

int32_t Vc6V3dFile::add_syncobj_wait(uint32_t handle, Vc6V3dWaits& waits) {
  // A handle of 0 is no wait. An unknown handle is -ENOENT; a syncobj with no fence -EINVAL (drm_syncobj_find_fence without WAIT_FOR_SUBMIT).
  if (handle == 0) return 0;
  Syncobj* s = find_syncobj(handle);
  if (!s) [[unlikely]] return -kEnoent;
  switch (s->state.kind) {
    case Vc6V3dSyncState::Kind::Empty: [[unlikely]] return -kEinval;
    case Vc6V3dSyncState::Kind::Signaled: return 0;
    case Vc6V3dSyncState::Kind::Fence:
      if (!device_.finished(s->state.fence)) add_wait(waits, s->state.fence);
      return 0;
  }
  return -kEinval;
}

int32_t Vc6V3dFile::add_in_syncs(Queue queue, uint32_t in_sync, const SubmitExtensions& ext, Vc6V3dWaits& waits, IVc6V3dUserMemory& user) {
  // Without multisync the job's own in_sync; with it, the extension's in_syncs, for the job of queue `wait_stage` only (17.4).
  if (!ext.multisync) return add_syncobj_wait(in_sync, waits);
  if (ext.in_sync_count == 0 || ext.wait_stage != static_cast<uint32_t>(queue)) return 0;
  for (uint32_t i = 0; i < ext.in_sync_count; ++i) {
    Sem sem;
    if (!read_user_element(user, ext.in_syncs, i, &sem)) [[unlikely]] return -kEfault;
    const int32_t r = add_syncobj_wait(sem.handle, waits);
    if (r != 0) [[unlikely]] return r;
  }
  return 0;
}

int32_t Vc6V3dFile::lookup_buffers(uint64_t address, uint32_t count, List<SharedPointer<Vc6V3dBufferObject>>& out, IVc6V3dUserMemory& user) {
  if (count == 0) [[unlikely]] return -kEinval;   // (rendering requires buffers)
  if (!out.reserve(out.count() + count)) [[unlikely]] return -kEnomem;
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t handle = 0;
    if (!read_user_element(user, address, i, &handle)) [[unlikely]] return -kEfault;
    BufferRef* ref = find_buffer(handle);
    if (!ref) [[unlikely]] return -kEnoent;
    if (!out.push_back(ref->object)) [[unlikely]] return -kEnomem;
  }
  return 0;
}

void Vc6V3dFile::add_buffer_waits(const List<SharedPointer<Vc6V3dBufferObject>>& buffers, Vc6V3dWaits& waits) {
  // The implicit dependencies: every fence of every buffer (all are write fences).
  for (const SharedPointer<Vc6V3dBufferObject>& object : buffers) {
    Vc6V3dFence fences[kQueueCount];
    object->fences(fences);
    for (const Vc6V3dFence& fence : fences)
      if (fence.valid() && !device_.finished(fence)) add_wait(waits, fence);
  }
}

int32_t Vc6V3dFile::check_perfmon(uint32_t id) {
  // A global monitor first (-EAGAIN), then the file's own monitors (-ENOENT).
  if (id == 0) return 0;
  if (device_.global_perfmon() != 0) [[unlikely]] return -kEagain;
  if (!owns_perfmon(id)) [[unlikely]] return -kEnoent;
  return 0;
}

template <class Submit>
int32_t Vc6V3dFile::device_submit(const Submit& submit, Vc6V3dSubmitted* out) {
  // A full queue (kQueueDepth jobs) or a device in system sleep holds the submitter until there is room or the device is back, as a scheduler
  // that queues without limit would not need to.
  driver::ITimeSource* time = device_.time_source();
  uint64_t waited = 0;
  for (;;) {
    const SubmitError error = submit(out);
    if (error == SubmitError::None) return 0;
    const bool retry = error == SubmitError::QueueFull || (error == SubmitError::Stopped && device_.started() && !device_.lost());
    if (!retry || !time || waited >= kSubmitRetryUs) [[unlikely]] return submit_errno(error);
    device_.poll();
    time->delay_us(kSubmitRetryStepUs);
    waited += kSubmitRetryStepUs;
  }
}

void Vc6V3dFile::note_jobs(const Vc6V3dSubmitted& done, InFlight& flight) {
  // (the fences are read only for the reset count: one that cannot be noted is not counted)
  for (uint32_t i = 0; i < done.count; ++i)
    if (!flight.fences.push_back(done.jobs[i])) [[unlikely]] break;
  flight.last = done.last;
}

void Vc6V3dFile::finish_submission(UniquePointer<InFlight>&& flight, uint32_t out_sync, const SubmitExtensions& ext) {
  // Every buffer of the submission gets its last fence (17.4); the out-syncs take it too.
  for (const SharedPointer<Vc6V3dBufferObject>& object : flight->buffers) object->add_fence(flight->last);
  const Vc6V3dSyncState done{Vc6V3dSyncState::Kind::Fence, flight->last};
  if (ext.multisync) {
    for (const uint32_t handle : ext.out_syncs)
      if (Syncobj* s = find_syncobj(handle)) s->state = done;
  } else if (Syncobj* s = find_syncobj(out_sync)) {
    s->state = done;
  }
  const Vc6V3dFence last = flight->last;
  if (!in_flight_.push_back(static_cast<UniquePointer<InFlight>&&>(flight))) [[unlikely]] {
    // The jobs are queued and must not lose their buffers while the GPU uses them: wait for them here instead.
    while (device_.wait(last, kCloseWaitUs) == driver::FenceStatus::TimedOut) {
    }
  }
}

int32_t Vc6V3dFile::parse_extensions(uint64_t address, SubmitExtensions& ext, bool cpu, IVc6V3dUserMemory& user) {
  // Each id may appear once (a second multisync or CPU extension is -EINVAL), so a chain that loops ends with an error.
  while (address != 0) {
    Extension header;
    if (!read_user(user, address, &header)) [[unlikely]] return -kEfault;
    if (header.id == kExtMultiSync) {
      if (ext.multisync) [[unlikely]] return -kEinval;
      MultiSync m;
      if (!read_user(user, address, &m)) [[unlikely]] return -kEfault;
      if (m.pad != 0) [[unlikely]] return -kEinval;
      if (m.in_sync_count == 0 && m.out_sync_count == 0) [[unlikely]] return -kEinval;
      for (uint32_t i = 0; i < m.out_sync_count; ++i) {
        Sem sem;
        if (!read_user_element(user, m.out_syncs, i, &sem)) [[unlikely]] return -kEfault;
        if (!find_syncobj(sem.handle)) [[unlikely]] return -kEinval;
        if (!ext.out_syncs.push_back(sem.handle)) [[unlikely]] return -kEnomem;
      }
      ext.multisync = true;
      ext.in_syncs = m.in_syncs;
      ext.in_sync_count = m.in_sync_count;
      ext.wait_stage = m.wait_stage;
    } else if (header.id >= kExtCpuIndirectCsd && header.id <= kExtCpuCopyPerformanceQuery) {
      if (!cpu || ext.cpu_kind != 0) [[unlikely]] return -kEinval;
      const int32_t r = parse_cpu_extension(address, header.id, ext, user);
      if (r != 0) [[unlikely]] return r;
    } else [[unlikely]] {
      return -kEinval;
    }
    address = header.next;
  }
  return 0;
}

int32_t Vc6V3dFile::parse_cpu_extension(uint64_t address, uint32_t id, SubmitExtensions& ext, IVc6V3dUserMemory& user) {
  auto read_queries = [&](uint64_t offsets, uint64_t syncs, uint32_t count, uint32_t first_offset, bool consecutive) -> int32_t {
    for (uint32_t i = 0; i < count; ++i) {
      uint32_t offset = first_offset + 8 * i;   // (reset: 8 bytes apart, in 32-bit arithmetic as the reference computes it)
      if (!consecutive && !read_user_element(user, offsets, i, &offset)) [[unlikely]] return -kEfault;
      uint32_t sync = 0;
      if (!read_user_element(user, syncs, i, &sync)) [[unlikely]] return -kEfault;
      if (!find_syncobj(sync)) [[unlikely]] return -kEnoent;
      if (!ext.query_offsets.push_back(offset) || !ext.query_syncs.push_back(sync)) [[unlikely]] return -kEnomem;
    }
    return 0;
  };
  auto read_performance = [&](uint64_t syncs, uint64_t ids, uint32_t count, uint32_t nperfmons) -> int32_t {
    // kperfmon_ids: one u64 user pointer per query, each to nperfmons u32 monitor ids.
    for (uint32_t i = 0; i < count; ++i) {
      uint32_t sync = 0;
      uint64_t list = 0;
      if (!read_user_element(user, syncs, i, &sync) || !read_user_element(user, ids, i, &list)) [[unlikely]] return -kEfault;
      for (uint32_t j = 0; j < nperfmons; ++j) {
        uint32_t monitor = 0;
        if (!read_user_element(user, list, j, &monitor)) [[unlikely]] return -kEfault;
        if (!ext.query_perfmons.push_back(monitor)) [[unlikely]] return -kEnomem;
      }
      if (!find_syncobj(sync)) [[unlikely]] return -kEnoent;
      if (!ext.query_syncs.push_back(sync)) [[unlikely]] return -kEnomem;
    }
    return 0;
  };
  switch (id) {
    case kExtCpuIndirectCsd: {
      if (!read_user(user, address, &ext.indirect)) [[unlikely]] return -kEfault;
      if (!device_.features().has_csd) [[unlikely]] return -kEinval;
      BufferRef* ref = find_buffer(ext.indirect.indirect);
      if (!ref) [[unlikely]] return -kEnoent;
      ext.indirect_buffer = ref->object;
      ext.offset = ext.indirect.offset;
      break;
    }
    case kExtCpuTimestampQuery: {
      TimestampQuery t;
      if (!read_user(user, address, &t)) [[unlikely]] return -kEfault;
      if (t.pad != 0) [[unlikely]] return -kEinval;
      ext.count = t.count;
      const int32_t r = read_queries(t.offsets, t.syncs, t.count, 0, false);
      if (r != 0) [[unlikely]] return r;
      break;
    }
    case kExtCpuResetTimestampQuery: {
      ResetTimestampQuery t;
      if (!read_user(user, address, &t)) [[unlikely]] return -kEfault;
      ext.offset = t.offset;
      ext.count = t.count;
      const int32_t r = read_queries(0, t.syncs, t.count, t.offset, true);
      if (r != 0) [[unlikely]] return r;
      break;
    }
    case kExtCpuCopyTimestampQuery: {
      CopyTimestampQuery t;
      if (!read_user(user, address, &t)) [[unlikely]] return -kEfault;
      if (t.pad != 0) [[unlikely]] return -kEinval;
      ext.count = t.count;
      const int32_t r = read_queries(t.offsets, t.syncs, t.count, 0, false);
      if (r != 0) [[unlikely]] return r;
      ext.do_64bit = t.do_64bit != 0;
      ext.do_partial = t.do_partial != 0;
      ext.availability_bit = t.availability_bit != 0;
      ext.offset = t.offset;
      ext.stride = t.stride;
      break;
    }
    case kExtCpuResetPerformanceQuery: {
      ResetPerformanceQuery t;
      if (!read_user(user, address, &t)) [[unlikely]] return -kEfault;
      if (t.nperfmons > kMaxQueryPerfmons) [[unlikely]] return -kEinval;   // (more than the 93 sources need: Open gaps)
      ext.count = t.count;
      const int32_t r = read_performance(t.syncs, t.kperfmon_ids, t.count, t.nperfmons);
      if (r != 0) [[unlikely]] return r;
      ext.nperfmons = t.nperfmons;
      break;
    }
    case kExtCpuCopyPerformanceQuery: {
      CopyPerformanceQuery t;
      if (!read_user(user, address, &t)) [[unlikely]] return -kEfault;
      if (t.pad != 0) [[unlikely]] return -kEinval;
      if (t.nperfmons > kMaxQueryPerfmons) [[unlikely]] return -kEinval;
      ext.count = t.count;
      const int32_t r = read_performance(t.syncs, t.kperfmon_ids, t.count, t.nperfmons);
      if (r != 0) [[unlikely]] return r;
      ext.nperfmons = t.nperfmons;
      ext.ncounters = t.ncounters;
      ext.do_64bit = t.do_64bit != 0;
      ext.do_partial = t.do_partial != 0;
      ext.availability_bit = t.availability_bit != 0;
      ext.offset = t.offset;
      ext.stride = t.stride;
      break;
    }
    default: [[unlikely]] return -kEinval;
  }
  ext.cpu_kind = id;
  return 0;
}

// --- SUBMIT_CL, SUBMIT_TFU, SUBMIT_CSD

int32_t Vc6V3dFile::submit_cl(const SubmitCl& a, IVc6V3dUserMemory& user) {
  if (!authenticated_) [[unlikely]] return -kEacces;
  if (a.pad != 0) [[unlikely]] return -kEinval;
  if ((a.flags & ~(kSubmitClFlushCache | kSubmitExtension)) != 0) [[unlikely]] return -kEinval;
  kernel::ScopedMutex guard(mutex_);
  reap();
  SubmitExtensions ext(allocator_);
  if (a.flags & kSubmitExtension) {
    const int32_t r = parse_extensions(a.extensions, ext, false, user);
    if (r != 0) [[unlikely]] return r;
  }
  if (a.out_sync != 0 && !ext.multisync && !find_syncobj(a.out_sync)) [[unlikely]] return -kEnoent;
  Vc6V3dClSubmit job;
  job.bcl_start = a.bcl_start;
  job.bcl_end = a.bcl_end;
  job.rcl_start = a.rcl_start;
  job.rcl_end = a.rcl_end;
  job.qma = a.qma;
  job.qms = a.qms;
  job.qts = a.qts;
  job.flush_cache = (a.flags & kSubmitClFlushCache) != 0;
  job.client = client_;
  int32_t r = 0;
  if (a.bcl_start != a.bcl_end) {   // a bin job only for a non-empty BCL
    r = add_in_syncs(Queue::Bin, a.in_sync_bcl, ext, job.bin_waits, user);
    if (r != 0) [[unlikely]] return r;
  }
  r = add_in_syncs(Queue::Render, a.in_sync_rcl, ext, job.render_waits, user);
  if (r != 0) [[unlikely]] return r;
  UniquePointer<InFlight> flight = UniquePointer<InFlight>::make(allocator_, allocator_);
  if (!flight) [[unlikely]] return -kEnomem;
  r = lookup_buffers(a.bo_handles, a.bo_handle_count, flight->buffers, user);
  if (r != 0) [[unlikely]] return r;
  r = check_perfmon(a.perfmon_id);
  if (r != 0) [[unlikely]] return r;
  job.perfmon = a.perfmon_id;
  // The buffers belong to the render job: it (not the bin job) waits for their fences.
  add_buffer_waits(flight->buffers, job.render_waits);
  Vc6V3dSubmitted done;
  r = device_submit([&](Vc6V3dSubmitted* out) { return device_.submit_cl(job, out); }, &done);
  if (r != 0) [[unlikely]] return r;
  note_jobs(done, *flight);
  finish_submission(static_cast<UniquePointer<InFlight>&&>(flight), a.out_sync, ext);
  return 0;
}

int32_t Vc6V3dFile::submit_tfu(const SubmitTfu& a, IVc6V3dUserMemory& user) {
  if (!authenticated_) [[unlikely]] return -kEacces;
  if (a.flags != 0 && (a.flags & kSubmitExtension) == 0) [[unlikely]] return -kEinval;
  kernel::ScopedMutex guard(mutex_);
  reap();
  SubmitExtensions ext(allocator_);
  if (a.flags & kSubmitExtension) {
    const int32_t r = parse_extensions(a.extensions, ext, false, user);
    if (r != 0) [[unlikely]] return r;
  }
  if (a.out_sync != 0 && !ext.multisync && !find_syncobj(a.out_sync)) [[unlikely]] return -kEnoent;
  Vc6V3dTfuSubmit job;
  int32_t r = add_in_syncs(Queue::Tfu, a.in_sync, ext, job.waits, user);
  if (r != 0) [[unlikely]] return r;
  UniquePointer<InFlight> flight = UniquePointer<InFlight>::make(allocator_, allocator_);
  if (!flight) [[unlikely]] return -kEnomem;
  // Up to four buffers, the list ending at the first 0.
  for (const uint32_t handle : a.bo_handles) {
    if (handle == 0) break;
    BufferRef* ref = find_buffer(handle);
    if (!ref) [[unlikely]] return -kEnoent;
    if (!flight->buffers.push_back(ref->object)) [[unlikely]] return -kEnomem;
  }
  // The register values go through unchecked: the TFU reaches memory only through the MMU (17.4).
  job.icfg = a.icfg;
  job.iia = a.iia;
  job.iis = a.iis;
  job.ica = a.ica;
  job.iua = a.iua;
  job.ioa = a.ioa;
  job.ios = a.ios;
  job.ioc = a.v71.ioc;
  for (uint32_t i = 0; i < 4; ++i) job.coef[i] = a.coef[i];
  job.client = client_;
  add_buffer_waits(flight->buffers, job.waits);
  Vc6V3dSubmitted done;
  r = device_submit([&](Vc6V3dSubmitted* out) { return device_.submit_tfu(job, out); }, &done);
  if (r != 0) [[unlikely]] return r;
  note_jobs(done, *flight);
  finish_submission(static_cast<UniquePointer<InFlight>&&>(flight), a.out_sync, ext);
  return 0;
}

int32_t Vc6V3dFile::submit_csd(const SubmitCsd& a, IVc6V3dUserMemory& user) {
  if (!authenticated_) [[unlikely]] return -kEacces;
  if (a.pad != 0) [[unlikely]] return -kEinval;
  if (!device_.features().has_csd) [[unlikely]] return -kEinval;
  if (a.flags != 0 && (a.flags & kSubmitExtension) == 0) [[unlikely]] return -kEinval;
  kernel::ScopedMutex guard(mutex_);
  reap();
  SubmitExtensions ext(allocator_);
  if (a.flags & kSubmitExtension) {
    const int32_t r = parse_extensions(a.extensions, ext, false, user);
    if (r != 0) [[unlikely]] return r;
  }
  if (a.out_sync != 0 && !ext.multisync && !find_syncobj(a.out_sync)) [[unlikely]] return -kEnoent;
  Vc6V3dCsdSubmit job;
  int32_t r = add_in_syncs(Queue::Csd, a.in_sync, ext, job.waits, user);
  if (r != 0) [[unlikely]] return r;
  UniquePointer<InFlight> flight = UniquePointer<InFlight>::make(allocator_, allocator_);
  if (!flight) [[unlikely]] return -kEnomem;
  r = lookup_buffers(a.bo_handles, a.bo_handle_count, flight->buffers, user);
  if (r != 0) [[unlikely]] return r;
  r = check_perfmon(a.perfmon_id);
  if (r != 0) [[unlikely]] return r;
  for (uint32_t i = 0; i < 7; ++i) job.cfg[i] = a.cfg[i];
  job.perfmon = a.perfmon_id;
  job.client = client_;
  add_buffer_waits(flight->buffers, job.waits);
  Vc6V3dSubmitted done;
  r = device_submit([&](Vc6V3dSubmitted* out) { return device_.submit_csd(job, out); }, &done);
  if (r != 0) [[unlikely]] return r;
  note_jobs(done, *flight);
  finish_submission(static_cast<UniquePointer<InFlight>&&>(flight), a.out_sync, ext);
  return 0;
}

// --- SUBMIT_CPU

int32_t Vc6V3dFile::check_cpu_bounds(const SubmitExtensions& ext, const Buffers& buffers) const {
  // What the job will touch must lie inside its buffers, checked before anything is queued (the device checks again).
  const uint64_t element = ext.do_64bit ? 8 : 4;
  auto extent_ok = [](uint64_t size, uint32_t offset, uint32_t stride, uint32_t count, uint64_t write) {
    if (count == 0) return true;
    const uint64_t last = uint64_t{count - 1} * stride + offset + write;   // (exact in 64 bits: every term is below 2^40)
    return last <= size;
  };
  const uint64_t size0 = buffers.count() > 0 ? buffers[0]->size() : 0;
  switch (ext.cpu_kind) {
    case kExtCpuTimestampQuery:
    case kExtCpuResetTimestampQuery:
      for (const uint32_t offset : ext.query_offsets)
        if (uint64_t{offset} + 8 > size0) [[unlikely]] return -kEinval;
      return 0;
    case kExtCpuCopyTimestampQuery: {
      const uint64_t size1 = buffers[1]->size();
      for (const uint32_t offset : ext.query_offsets)
        if (uint64_t{offset} + 8 > size1) [[unlikely]] return -kEinval;
      if (!extent_ok(size0, ext.offset, ext.stride, ext.count, (ext.availability_bit ? 2 : 1) * element)) [[unlikely]] return -kEinval;
      return 0;
    }
    case kExtCpuCopyPerformanceQuery: {
      uint64_t slots = uint64_t{ext.nperfmons} * kMaxPerfCounters;
      if (ext.availability_bit && uint64_t{ext.ncounters} + 1 > slots) slots = uint64_t{ext.ncounters} + 1;
      if (!extent_ok(size0, ext.offset, ext.stride, ext.count, slots * element)) [[unlikely]] return -kEinval;
      return 0;
    }
    case kExtCpuIndirectCsd:
      if (uint64_t{ext.offset} + 12 > size0) [[unlikely]] return -kEinval;
      for (const uint32_t word : ext.indirect.wg_uniform_offsets)
        if (word != kNoUniformOffset && uint64_t{word} * 4 + 4 > ext.indirect_buffer->size()) [[unlikely]] return -kEinval;
      return 0;
    default: return 0;
  }
}

int32_t Vc6V3dFile::submit_cpu(const SubmitCpu& a, IVc6V3dUserMemory& user) {
  if (!authenticated_) [[unlikely]] return -kEacces;
  if (a.flags != 0 && (a.flags & kSubmitExtension) == 0) [[unlikely]] return -kEinval;
  kernel::ScopedMutex guard(mutex_);
  reap();
  SubmitExtensions ext(allocator_);
  if (a.flags & kSubmitExtension) {
    const int32_t r = parse_extensions(a.extensions, ext, true, user);
    if (r != 0) [[unlikely]] return r;
  }
  if (ext.cpu_kind == 0) [[unlikely]] return -kEinval;   // exactly one CPU-job extension
  // 17.4: the number of buffers each kind takes (by extension id).
  static constexpr uint32_t kBufferCounts[] = {0, 0, 1, 1, 1, 2, 0, 1};
  if (a.bo_handle_count != kBufferCounts[ext.cpu_kind]) [[unlikely]] return -kEinval;
  Vc6V3dWaits waits;
  int32_t r = add_in_syncs(Queue::Cpu, 0, ext, waits, user);
  if (r != 0) [[unlikely]] return r;
  UniquePointer<InFlight> flight = UniquePointer<InFlight>::make(allocator_, allocator_);
  if (!flight) [[unlikely]] return -kEnomem;
  if (a.bo_handle_count != 0) {
    r = lookup_buffers(a.bo_handles, a.bo_handle_count, flight->buffers, user);
    if (r != 0) [[unlikely]] return r;
    r = check_cpu_bounds(ext, flight->buffers);
    if (r != 0) [[unlikely]] return r;
  }
  // The CPU job waits for its buffers' fences.
  add_buffer_waits(flight->buffers, waits);
  r = submit_cpu_parts(ext, waits, *flight, user);
  if (r != 0) [[unlikely]] return r;
  finish_submission(static_cast<UniquePointer<InFlight>&&>(flight), 0, ext);
  return 0;
}

int32_t Vc6V3dFile::submit_cpu_parts(const SubmitExtensions& ext, const Vc6V3dWaits& waits, InFlight& flight, IVc6V3dUserMemory& user) {
  // One device CPU job takes at most kMaxCpuQueries queries: a longer list becomes several jobs in a row on the CPU queue, which runs them in
  // submission order. The submission's fence is the last one's.
  auto submit_part = [&](const Vc6V3dCpuSubmit& part) -> int32_t {
    Vc6V3dSubmitted done;
    const int32_t r = device_submit([&](Vc6V3dSubmitted* out) { return device_.submit_cpu(part, out); }, &done);
    if (r != 0) [[unlikely]] return r;
    note_jobs(done, flight);
    return 0;
  };
  auto set_syncobj = [&](uint32_t handle, const Vc6V3dSyncState& state) {
    if (Syncobj* s = find_syncobj(handle)) s->state = state;
  };
  // A copied query is available once its syncobj has signalled. The syncobj is read now: the CPU queue runs in submission order, so every
  // query job submitted before this one has set its syncobj already.
  auto availability = [&](uint32_t handle, Vc6V3dCpuQuery& query) {
    const Syncobj* s = find_syncobj(handle);
    if (!s) return;
    query.signaled = s->state.kind == Vc6V3dSyncState::Kind::Signaled;
    if (s->state.kind == Vc6V3dSyncState::Kind::Fence) query.available = s->state.fence;
  };
  const uint32_t places = ext.nperfmons > 0 ? ext.nperfmons : 1;   // (no monitors: one place with none)
  auto monitor_of = [&](uint32_t query, uint32_t place) -> uint32_t {
    if (place >= ext.nperfmons) return 0;
    const uint32_t id = ext.query_perfmons[uint64_t{query} * ext.nperfmons + place];
    return owns_perfmon(id) ? id : 0;   // another file's or an unknown monitor is skipped, as Linux skips one it cannot find
  };

  Vc6V3dCpuSubmit part;
  part.client = client_;
  part.waits = waits;
  part.buffer = flight.buffers.count() > 0 ? &flight.buffers[0]->buffer() : nullptr;
  part.second = flight.buffers.count() > 1 ? &flight.buffers[1]->buffer() : nullptr;
  const Vc6V3dSyncState cleared{};

  switch (ext.cpu_kind) {
    case kExtCpuIndirectCsd: {
      // The CSD job after it: the inner submission's in_sync and buffers (with their implicit waits); no monitor of its own; the uniform
      // buffer kept alive (it is not in a job's buffer list, so it takes no fence).
      const SubmitCsd& inner = ext.indirect.submit;
      int32_t r = add_syncobj_wait(inner.in_sync, part.csd.waits);
      if (r != 0) [[unlikely]] return r;
      Buffers csd_buffers(allocator_);
      r = lookup_buffers(inner.bo_handles, inner.bo_handle_count, csd_buffers, user);
      if (r != 0) [[unlikely]] return r;
      add_buffer_waits(csd_buffers, part.csd.waits);
      if (!flight.buffers.append(csd_buffers.view()) || !flight.kept.push_back(ext.indirect_buffer)) [[unlikely]] return -kEnomem;
      part.buffer = &flight.buffers[0]->buffer();   // (the list grew: take the address again)
      part.kind = CpuJobKind::IndirectCsd;
      part.second = &ext.indirect_buffer->buffer();
      part.offset = ext.indirect.offset;
      part.workgroup_size = ext.indirect.wg_size;
      for (uint32_t i = 0; i < 3; ++i) part.uniform_offsets[i] = ext.indirect.wg_uniform_offsets[i];
      for (uint32_t i = 0; i < 7; ++i) part.csd.cfg[i] = inner.cfg[i];
      part.csd.client = client_;
      return submit_part(part);
    }
    case kExtCpuTimestampQuery: {
      if (ext.count == 0) {
        // Nothing to write: a job that only carries the submission's fence.
        part.kind = CpuJobKind::ResetTimestampQuery;
        return submit_part(part);
      }
      part.kind = CpuJobKind::TimestampQuery;
      for (uint32_t first = 0; first < ext.count; first += kMaxCpuQueries) {
        const uint32_t n = ext.count - first < kMaxCpuQueries ? ext.count - first : kMaxCpuQueries;
        part.continuation = first != 0;
        part.count = n;
        for (uint32_t i = 0; i < n; ++i) part.queries[i] = Vc6V3dCpuQuery{ext.query_offsets[first + i], Vc6V3dFence{}, false, {}};
        const int32_t r = submit_part(part);
        if (r != 0) [[unlikely]] return r;
        // Each query's syncobj takes the fence of the job that writes it.
        for (uint32_t i = 0; i < n; ++i) set_syncobj(ext.query_syncs[first + i], Vc6V3dSyncState{Vc6V3dSyncState::Kind::Fence, flight.last});
      }
      return 0;
    }
    case kExtCpuResetTimestampQuery: {
      part.kind = CpuJobKind::ResetTimestampQuery;
      part.offset = ext.offset;
      part.count = ext.count;
      const int32_t r = submit_part(part);
      if (r != 0) [[unlikely]] return r;
      for (const uint32_t handle : ext.query_syncs) set_syncobj(handle, cleared);
      return 0;
    }
    case kExtCpuCopyTimestampQuery:
    case kExtCpuCopyPerformanceQuery: {
      const bool timestamps = ext.cpu_kind == kExtCpuCopyTimestampQuery;
      part.kind = timestamps ? CpuJobKind::CopyTimestampQuery : CpuJobKind::CopyPerformanceQuery;
      part.do_64bit = ext.do_64bit;
      part.do_partial = ext.do_partial;
      part.availability_bit = ext.availability_bit;
      part.stride = ext.stride;
      part.perfmons_per_query = places;
      part.counters = ext.ncounters;
      if (ext.count == 0) {
        part.kind = CpuJobKind::ResetTimestampQuery;   // (nothing to copy: the fence only)
        part.buffer = &flight.buffers[0]->buffer();
        return submit_part(part);
      }
      for (uint32_t first = 0; first < ext.count; first += kMaxCpuQueries) {
        const uint32_t n = ext.count - first < kMaxCpuQueries ? ext.count - first : kMaxCpuQueries;
        // (fits 32 bits: the bounds check put the whole extent inside a buffer of at most 4 GiB)
        part.offset = uint32_t(uint64_t{ext.offset} + uint64_t{first} * ext.stride);
        part.count = n;
        for (uint32_t i = 0; i < n; ++i) {
          Vc6V3dCpuQuery& query = part.queries[i];
          query = Vc6V3dCpuQuery{};
          if (timestamps) query.offset = ext.query_offsets[first + i];
          else
            for (uint32_t m = 0; m < places; ++m) query.perfmons[m] = monitor_of(first + i, m);
          availability(ext.query_syncs[first + i], query);
        }
        const int32_t r = submit_part(part);
        if (r != 0) [[unlikely]] return r;
      }
      return 0;
    }
    case kExtCpuResetPerformanceQuery: {
      part.kind = CpuJobKind::ResetPerformanceQuery;
      part.perfmons_per_query = places;
      if (ext.count == 0) return submit_part(part);
      for (uint32_t first = 0; first < ext.count; first += kMaxCpuQueries) {
        const uint32_t n = ext.count - first < kMaxCpuQueries ? ext.count - first : kMaxCpuQueries;
        part.count = n;
        for (uint32_t i = 0; i < n; ++i) {
          part.queries[i] = Vc6V3dCpuQuery{};
          for (uint32_t m = 0; m < places; ++m) part.queries[i].perfmons[m] = monitor_of(first + i, m);
        }
        const int32_t r = submit_part(part);
        if (r != 0) [[unlikely]] return r;
      }
      for (const uint32_t handle : ext.query_syncs) set_syncobj(handle, cleared);
      return 0;
    }
    default: [[unlikely]] return -kEinval;
  }
}

// --- performance monitors

int32_t Vc6V3dFile::perfmon_create(PerfmonCreate& a) {
  if (a.ncounters == 0 || a.ncounters > kMaxPerfCounters) [[unlikely]] return -kEinval;
  for (uint32_t i = 0; i < a.ncounters; ++i)
    if (a.counters[i] >= device_.features().counter_sources) [[unlikely]] return -kEinval;
  kernel::ScopedMutex guard(mutex_);
  if (!perfmons_.reserve(perfmons_.count() + 1)) [[unlikely]] return -kEnomem;
  uint32_t id = 0;
  const PerfmonError error = device_.perfmon_create(a.counters, a.ncounters, &id);
  if (error == PerfmonError::Full) [[unlikely]] return -kEnomem;
  if (error != PerfmonError::None) [[unlikely]] return -kEinval;
  if (!perfmons_.push_back(id)) [[unlikely]] {
    (void)device_.perfmon_destroy(id);
    return -kEnomem;
  }
  a.id = id;
  return 0;
}

int32_t Vc6V3dFile::perfmon_destroy(const PerfmonDestroy& a) {
  kernel::ScopedMutex guard(mutex_);
  if (!owns_perfmon(a.id)) [[unlikely]] return -kEinval;
  (void)device_.perfmon_destroy(a.id);
  forget_perfmon(a.id);
  return 0;
}

int32_t Vc6V3dFile::perfmon_get_values(const PerfmonGetValues& a, IVc6V3dUserMemory& user) {
  if (a.pad != 0) [[unlikely]] return -kEinval;
  uint64_t values[kMaxPerfCounters] = {};
  uint32_t count = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    if (!owns_perfmon(a.id)) [[unlikely]] return -kEinval;
    // (the device captures the running monitor first if it is this one)
    if (device_.perfmon_values(a.id, values, kMaxPerfCounters, &count) != PerfmonError::None) [[unlikely]] return -kEinval;
  }
  ConstByteView bytes = ConstByteView(bytes_of(values)).first(uint64_t{count} * sizeof(uint64_t));
  if (!user.write(a.values_ptr, bytes)) [[unlikely]] return -kEfault;
  return 0;
}

int32_t Vc6V3dFile::perfmon_get_counter(PerfmonGetCounter& a) {
  for (const uint8_t r : a.reserved)
    if (r != 0) [[unlikely]] return -kEinval;
  const uint32_t sources = device_.features().counter_sources;
  if (sources == 0) [[unlikely]] return -kEopnotsupp;
  if (a.counter >= sources) [[unlikely]] return -kEinval;
  const char* category = nullptr;
  const char* name = nullptr;
  if (device_.perfmon_counter(a.counter, &category, &name) != PerfmonError::None) [[unlikely]] return -kEinval;
  copy_name(a.name, name);
  copy_name(a.category, category);
  copy_name(a.description, "");   // (the descriptions are not in the document: Open gaps)
  return 0;
}

int32_t Vc6V3dFile::perfmon_set_global(const PerfmonSetGlobal& a) {
  if ((a.flags & ~kPerfmonClearGlobal) != 0) [[unlikely]] return -kEinval;
  kernel::ScopedMutex guard(mutex_);
  if (!owns_perfmon(a.id)) [[unlikely]] return -kEinval;
  const PerfmonError error = device_.perfmon_set_global(a.flags, a.id);
  if (error == PerfmonError::Busy) [[unlikely]] return -kEbusy;
  if (error != PerfmonError::None) [[unlikely]] return -kEinval;
  return 0;
}

}  // namespace hardware::vc6_v3d
