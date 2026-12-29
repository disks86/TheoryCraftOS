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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFile.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::adreno_a6xx {

using namespace adreno_cs::uapi;
using adreno_cs::VmStatus;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint32_t kFenceIdMax = 0x7fff'ffff;   // INT_MAX: the kernel-chosen fence numbers cycle through 1..INT_MAX
constexpr uint32_t kSubmitRetries = 10;         // QueueFull / RingFull: each try already waited 1 s for space
constexpr uint64_t kCommandLineMax = 4096;      // SET_PARAM COMM / CMDLINE: at most PAGE_SIZE bytes (Linux adreno_set_param)

// Fields of the argument structures (the ioctl layer hands the full structure: a field outside the view reads 0 and is not written).
uint32_t le32_at(ConstByteView v, uint64_t offset) {
  ConstByteView field;
  if (!v.try_subview(offset, 4, &field)) [[unlikely]] return 0;
  ByteReader in(field);
  return in.le32();
}
uint64_t le64_at(ConstByteView v, uint64_t offset) {
  ConstByteView field;
  if (!v.try_subview(offset, 8, &field)) [[unlikely]] return 0;
  ByteReader in(field);
  return in.le64();
}
void put32_at(ByteView v, uint64_t offset, uint32_t value) {
  ByteView field;
  if (!v.try_subview(offset, 4, &field)) [[unlikely]] return;
  ByteWriter out(field);
  out.le32(value);
}
void put64_at(ByteView v, uint64_t offset, uint64_t value) {
  ByteView field;
  if (!v.try_subview(offset, 8, &field)) [[unlikely]] return;
  ByteWriter out(field);
  out.le64(value);
}

// The one place bytes and characters are reinterpreted: both are one byte wide with alignment 1, and the view only lives for the call.
StringView chars_of(ConstByteView bytes) { return StringView(reinterpret_cast<const char*>(bytes.data()), bytes.size()); }
ConstByteView bytes_of(const char* text, uint64_t length) { return ConstByteView(reinterpret_cast<const uint8_t*>(text), length); }

// drm_msm_timespec (s64 tv_sec, s64 tv_nsec) as an absolute CLOCK_MONOTONIC time in nanoseconds, clamped to the u64 range.
uint64_t deadline_from(ConstByteView v, uint64_t offset) {
  const int64_t sec = static_cast<int64_t>(le64_at(v, offset));
  const int64_t nsec = static_cast<int64_t>(le64_at(v, offset + 8));
  if (sec < 0) return 0;
  uint64_t ns = 0;
  if (__builtin_mul_overflow(static_cast<uint64_t>(sec), uint64_t{1'000'000'000}, &ns)) return UINT64_MAX;
  if (nsec < 0) {
    const uint64_t back = static_cast<uint64_t>(-(nsec + 1)) + 1;   // |nsec| without overflowing at INT64_MIN
    return ns >= back ? ns - back : 0;
  }
  uint64_t total = 0;
  if (__builtin_add_overflow(ns, static_cast<uint64_t>(nsec), &total)) return UINT64_MAX;
  return total;
}

Err vm_error(VmStatus status) {
  switch (status) {
    case VmStatus::Ok: return Err::Ok;
    case VmStatus::OutOfMemory: return Err::NoMem;
    case VmStatus::NoSpace: return msm_errno::kNoSpace;
    case VmStatus::AlreadyMapped: return msm_errno::kNoSpace;
    default: return Err::Inval;
  }
}

}  // namespace

AdrenoA6xxFile::AdrenoA6xxFile(allocators::IAllocator& allocator, IAdrenoA6xxFileHost& host, IAdrenoA6xxUserMemory& user, IAdrenoA6xxSync* sync,
                               const OpenInfo& info)
    : allocator_(allocator),
      host_(host),
      user_(user),
      sync_(sync),
      info_(info),
      properties_(host.properties()),
      objects_(allocator),
      handles_(allocator),
      zombies_(allocator),
      bindings_(allocator),
      queues_(allocator),
      comm_(allocator),
      cmdline_(allocator) {
  file_.perfmon_capable = info.perfmon_capable;
}

AdrenoA6xxFile::~AdrenoA6xxFile() {
  // postclose: no ioctl can run any more. Wait for everything the file submitted, then free.
  if (last_fence_ != 0) {
    while (host_.wait(last_fence_, 1'000'000) == driver::FenceStatus::TimedOut) {
    }
  }
  kernel::ScopedMutex guard(mutex_);
  if (space_ && space_->user_managed()) {
    for (const Binding& b : bindings_) (void)space_->unbind(b.iova, b.bytes);
  }
  bindings_.clear();
  for (UniquePointer<GemObject>& object : objects_) {
    if (object->iova != 0 && space_) (void)space_->unmap(object->iova);
    object->iova = 0;
  }
  objects_.clear();
  handles_.clear();
  zombies_.clear();
  queues_.clear();
  if (space_) host_.close_process_space(space_);
  if (holding_awake_) host_.hold_awake(false);
  if (AdrenoA6xxPerfcntrs* counters = host_.perfcntrs()) counters->release_file(info_.context_id);
}

bool AdrenoA6xxFile::open() {
  kernel::ScopedMutex guard(mutex_);
  if (queues_.count() != 0) return true;
  UniquePointer<Queue> queue = UniquePointer<Queue>::make(allocator_, allocator_);
  if (!queue) [[unlikely]] return false;
  const uint32_t priority = adreno_cs::default_priority(properties_.rings);
  if (validate_submitqueue(0, priority, properties_.rings, false, properties_.preemption_disabled, &queue->config) != Err::Ok) [[unlikely]] {
    return false;
  }
  queue->id = 0;
  if (!queues_.push_back(static_cast<UniquePointer<Queue>&&>(queue))) [[unlikely]] return false;
  next_queue_id_ = 1;
  return true;
}

Err AdrenoA6xxFile::ioctl(uint32_t nr, ByteView args, int32_t* value) {
  if (value != nullptr) *value = 0;
  struct Entry {
    uint64_t bytes;
    Err (AdrenoA6xxFile::*call)(ByteView);
  };
  // Indexed by the ioctl number; null: no entry (GEM_SVM_NEW is reserved). PERFCNTR_CONFIG, the one with a value, is dispatched before.
  static constexpr Entry kTable[] = {
      {msm_args::kParam, &AdrenoA6xxFile::get_param},
      {msm_args::kParam, &AdrenoA6xxFile::set_param},
      {msm_args::kGemNew, &AdrenoA6xxFile::gem_new},
      {msm_args::kGemInfo, &AdrenoA6xxFile::gem_info},
      {msm_args::kCpuPrep, &AdrenoA6xxFile::gem_cpu_prep},
      {msm_args::kCpuFini, &AdrenoA6xxFile::gem_cpu_fini},
      {msm_args::kSubmit, &AdrenoA6xxFile::gem_submit},
      {msm_args::kWaitFence, &AdrenoA6xxFile::wait_fence},
      {msm_args::kMadvise, &AdrenoA6xxFile::gem_madvise},
      {0, nullptr},
      {msm_args::kSubmitqueue, &AdrenoA6xxFile::submitqueue_new},
      {msm_args::kSubmitqueueClose, &AdrenoA6xxFile::submitqueue_close},
      {msm_args::kSubmitqueueQuery, &AdrenoA6xxFile::submitqueue_query},
      {msm_args::kVmBind, &AdrenoA6xxFile::vm_bind},
  };
  if (nr == static_cast<uint32_t>(MsmIoctl::PerfcntrConfig)) {
    if (args.size() < msm_args::kPerfcntrConfig) [[unlikely]] return Err::Inval;
    int32_t fd = 0;
    const Err result = perfcntr_config(args, &fd);
    if (value != nullptr) *value = fd;
    return result;
  }
  if (nr >= sizeof(kTable) / sizeof(kTable[0]) || kTable[nr].call == nullptr) [[unlikely]] return Err::Inval;
  // The DRM core copies the structure's full size (zero-extending a shorter one from older user space); a short view here is the caller's bug.
  if (args.size() < kTable[nr].bytes) [[unlikely]] return Err::Inval;
  return (this->*kTable[nr].call)(args);
}

// --- performance counters (AdrenoCommandStream.md 17.6) ---

Err AdrenoA6xxFile::perfcntr_config(ByteView args, int32_t* value) {
  *value = 0;
  AdrenoA6xxPerfcntrs* counters = host_.perfcntrs();
  if (counters == nullptr) [[unlikely]] return perfcntr::kNoDevice;
  // The device's own lock covers it; the file's tables are not touched.
  return counters->configure(info_.context_id, args.first(msm_args::kPerfcntrConfig), info_.perfmon_capable, user_, sync_, value);
}

// --- parameters ---

Err AdrenoA6xxFile::ensure_vm_locked() {
  if (space_) return Err::Ok;
  const VmStatus status = host_.open_process_space(file_, &space_);
  if (status != VmStatus::Ok) [[unlikely]] return status == VmStatus::OutOfMemory ? Err::NoMem : Err::Inval;
  return Err::Ok;
}

Err AdrenoA6xxFile::get_param(ByteView args) {
  const Optional<ParamArgs> parsed = parse_param(args);
  if (!parsed.has_value()) [[unlikely]] return Err::Inval;
  if (parsed->len != 0) [[unlikely]] return Err::Inval;   // adreno_get_param: "invalid len"
  kernel::ScopedMutex guard(mutex_);
  const Param param = static_cast<Param>(parsed->param);
  if (parsed->pipe == kPipe3d0 && (param == Param::VaStart || param == Param::VaSize)) {
    // Linux creates the file's VM here (msm_context_vm), so these answer as soon as the GPU has per-process tables.
    const Err e = ensure_vm_locked();
    if (e != Err::Ok) [[unlikely]] return e;
  }
  uint64_t value = 0;
  const Err e = host_.get_param(*parsed, file_, &value);
  if (e != Err::Ok) return e;
  put64_at(args, 8, value);
  return Err::Ok;
}

Err AdrenoA6xxFile::set_param(ByteView args) {
  const Optional<ParamArgs> parsed = parse_param(args);
  if (!parsed.has_value()) [[unlikely]] return Err::Inval;
  const Param param = static_cast<Param>(parsed->param);
  const bool string_param = param == Param::Comm || param == Param::Cmdline;
  // adreno_set_param: COMM/CMDLINE take up to PAGE_SIZE bytes, every other parameter len 0.
  if (string_param ? parsed->len > kCommandLineMax : parsed->len != 0) [[unlikely]] return Err::Inval;
  ByteBuffer text(allocator_);
  if (string_param && parsed->pipe == kPipe3d0 && parsed->len != 0) {
    if (parsed->value == 0) [[unlikely]] return Err::Fault;
    if (!text.put_zeros(parsed->len)) [[unlikely]] return Err::NoMem;
    if (!user_.read(parsed->value, text.writable_view())) [[unlikely]] return Err::Fault;
  }
  kernel::ScopedMutex guard(mutex_);
  SetAction action = SetAction::None;
  const Err e = adreno_cs::uapi::set_param(*parsed, file_, &action);
  if (e != Err::Ok) return e;
  switch (action) {
    case SetAction::Sysprof: {
      const bool hold = file_.sysprof >= 2;
      if (hold != holding_awake_) {
        host_.hold_awake(hold);
        holding_awake_ = hold;
      }
      return Err::Ok;
    }
    case SetAction::Comm:
    case SetAction::Cmdline: {
      // memdup_user_nul: the string ends at the first NUL or after len bytes.
      const ConstByteView bytes = text.view();
      uint64_t length = 0;
      while (length < bytes.size() && bytes[length] != 0) ++length;
      String& target = action == SetAction::Comm ? comm_ : cmdline_;
      if (!target.assign(chars_of(bytes.first(length)))) [[unlikely]] return Err::NoMem;
      return Err::Ok;
    }
    case SetAction::EnableVmBind:
    case SetAction::None:
      return Err::Ok;
  }
  return Err::Ok;
}

// --- objects ---

AdrenoA6xxFile::GemObject* AdrenoA6xxFile::object_locked(uint32_t handle) const {
  if (handle == 0) return nullptr;
  GemObject* const* slot = handles_.get(handle - 1);
  return slot ? *slot : nullptr;
}

uint32_t AdrenoA6xxFile::live_objects() const {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(objects_.count());
}

uint32_t AdrenoA6xxFile::queues() const {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(queues_.count());
}

uint64_t AdrenoA6xxFile::iova_of(uint32_t handle) const {
  kernel::ScopedMutex guard(mutex_);
  const GemObject* object = object_locked(handle);
  return object ? object->iova : 0;
}

Err AdrenoA6xxFile::gem_new(ByteView args) {
  const uint64_t size = le64_at(args, 0);
  const uint32_t flags = le32_at(args, 8);
  GemNew request;
  const Err e = validate_gem_new(size, flags, properties_.io_coherent, &request);
  if (e != Err::Ok) [[unlikely]] return e;
  UniquePointer<GemObject> object = UniquePointer<GemObject>::make(allocator_, allocator_);
  if (!object) [[unlikely]] return Err::NoMem;
  // Zeroed, page aligned, physically contiguous (one run for VM_BIND).
  if (!object->memory.allocate(allocator_, request.bytes, kPage)) [[unlikely]] return Err::NoMem;
  object->bytes = request.bytes;
  object->flags = flags;
  object->map_flags = request.map_flags();
  object->coherent = request.cache == CacheMode::CachedCoherent;
  object->refs = 1;
  // The zeroes must reach memory before the GPU or an uncached view reads the object.
  object->memory.clean();

  kernel::ScopedMutex guard(mutex_);
  reap_locked(false);
  // Lowest free handle, as idr_alloc(.., 1, 0) gives.
  uint64_t index = 0;
  while (index < handles_.count() && handles_[index] != nullptr) ++index;
  if (index >= kFenceIdMax) [[unlikely]] return Err::NoMem;
  if (index == handles_.count() && !handles_.push_back(nullptr)) [[unlikely]] return Err::NoMem;
  GemObject* raw = object.get();
  if (!objects_.push_back(static_cast<UniquePointer<GemObject>&&>(object))) [[unlikely]] {
    if (index + 1 == handles_.count()) (void)handles_.remove_at(index);
    return Err::NoMem;
  }
  handles_[index] = raw;
  put32_at(args, 12, static_cast<uint32_t>(index + 1));
  return Err::Ok;
}

Err AdrenoA6xxFile::map_object_locked(GemObject& object) {
  if (object.iova != 0) return Err::Ok;
  const Err e = ensure_vm_locked();
  if (e != Err::Ok) [[unlikely]] return e;
  if (space_->user_managed()) [[unlikely]] return Err::Inval;
  uint64_t iova = 0;
  const VmStatus status = space_->map(object.memory.bus(), object.bytes, object.map_flags, &iova);
  if (status != VmStatus::Ok) [[unlikely]] return status == VmStatus::NoSpace ? Err::NoMem : vm_error(status);
  object.iova = iova;
  return Err::Ok;
}

void AdrenoA6xxFile::unref_locked(GemObject* object) {
  if (--object->refs != 0) return;
  // The GPU may still use it in a submit not finished yet: freed once the file's last fence at this moment has signalled.
  object->release_fence = last_fence_;
  if (!zombies_.push_back(object)) [[unlikely]] {
    // No room to defer: wait for the file's work now, so that the memory is never freed while the GPU can reach it.
    if (object->release_fence != 0) {
      while (host_.wait(object->release_fence, 1'000'000) == driver::FenceStatus::TimedOut) {
      }
    }
    object->release_fence = 0;
    if (!zombies_.push_back(object)) {
      // Still no memory: leave it in objects_ with no references; the file's destructor frees it.
      return;
    }
  }
  reap_locked(false);
}

void AdrenoA6xxFile::reap_locked(bool wait) {
  uint64_t i = 0;
  while (i < zombies_.count()) {
    GemObject* object = zombies_[i];
    if (object->tlb_stale) {   // kept until the file goes (the GPU is idle then and the space is torn down)
      ++i;
      continue;
    }
    if (object->release_fence != 0 && host_.wait(object->release_fence, wait ? 1'000'000 : 0) == driver::FenceStatus::TimedOut) {
      ++i;
      continue;
    }
    if (object->iova != 0 && space_) {
      if (space_->unmap(object->iova) == VmStatus::TlbTimeout) [[unlikely]] {
        // The entries are gone but the TLB may still hold them: keep the memory (the GPU can never reach freed memory).
        object->iova = 0;
        object->tlb_stale = true;
        ++i;
        continue;
      }
      object->iova = 0;
    }
    (void)zombies_.remove_at(i);
    for (uint64_t k = 0; k < objects_.count(); ++k) {
      if (objects_[k].get() == object) {
        (void)objects_.remove_at(k);
        break;
      }
    }
  }
}

Err AdrenoA6xxFile::close_handle(uint32_t handle) {
  kernel::ScopedMutex guard(mutex_);
  GemObject* object = object_locked(handle);
  if (!object) [[unlikely]] return Err::Inval;
  handles_[handle - 1] = nullptr;
  unref_locked(object);
  return Err::Ok;
}

Err AdrenoA6xxFile::gem_info(ByteView args) {
  const Optional<GemInfoArgs> parsed = parse_gem_info(args);
  if (!parsed.has_value()) [[unlikely]] return Err::Inval;
  const GemInfoArgs a = *parsed;
  if (a.pad != 0) [[unlikely]] return Err::Inval;
  const GemInfo info = static_cast<GemInfo>(a.info);
  switch (info) {
    case GemInfo::MmapOffset:
    case GemInfo::Iova:
    case GemInfo::SetIova:
    case GemInfo::GetFlags:
      if (a.len != 0) [[unlikely]] return Err::Inval;   // immediate values
      break;
    case GemInfo::SetName:
    case GemInfo::GetName:
    case GemInfo::SetMetadata:
    case GemInfo::GetMetadata:
      break;
    default:
      return Err::Inval;
  }
  // What SET_NAME / SET_METADATA copy in, read before the lock.
  uint8_t incoming[kGemMetadataMax] = {};
  const bool copies_in = info == GemInfo::SetName || info == GemInfo::SetMetadata;
  if (copies_in) {
    const uint32_t limit = info == GemInfo::SetName ? kGemNameMax : kGemMetadataMax;
    if (a.len > limit) [[unlikely]] return Err::Inval;
    if (a.len != 0 && (a.value == 0 || !user_.read(a.value, ByteView(incoming, a.len)))) [[unlikely]] return Err::Fault;
  }

  kernel::ScopedMutex guard(mutex_);
  GemObject* object = object_locked(a.handle);
  if (!object) [[unlikely]] return Err::NoEnt;
  if (info == GemInfo::SetIova || info == GemInfo::Iova) {
    if (file_.vm_bind_mode) [[unlikely]] return Err::Inval;
    const Err e = ensure_vm_locked();
    if (e != Err::Ok) [[unlikely]] return e;
  }
  const Err checked = validate_gem_info(a, file_, object->bytes);
  if (checked != Err::Ok) [[unlikely]] return checked;

  switch (info) {
    case GemInfo::MmapOffset:
      if (object->mmap_offset == 0) {
        if (next_mmap_ > UINT64_MAX - object->bytes) [[unlikely]] return Err::NoMem;
        object->mmap_offset = next_mmap_;
        next_mmap_ += object->bytes;
      }
      put64_at(args, 8, object->mmap_offset);
      return Err::Ok;
    case GemInfo::Iova: {
      const Err e = map_object_locked(*object);
      if (e != Err::Ok) [[unlikely]] return e;
      put64_at(args, 8, object->iova);
      return Err::Ok;
    }
    case GemInfo::SetIova: {
      if (object->iova == a.value) return Err::Ok;
      if (object->iova != 0) {
        // msm_gem_set_iova: a mapping at another address is dropped and the call fails.
        if (space_->unmap(object->iova) == VmStatus::Ok) object->iova = 0;
        return Err::Busy;
      }
      const VmStatus status = space_->map_pinned(a.value, object->memory.bus(), object->bytes, object->map_flags);
      if (status != VmStatus::Ok) [[unlikely]] return vm_error(status);
      object->iova = a.value;
      return Err::Ok;
    }
    case GemInfo::GetFlags:
      put64_at(args, 8, object->flags);
      return Err::Ok;
    case GemInfo::SetName: {
      // Non-printable characters become '_' (msm_ioctl_gem_info SET_NAME).
      uint32_t i = 0;
      for (; i < a.len; ++i) {
        const uint8_t c = incoming[i];
        if (c == 0) break;
        object->name[i] = (c >= 0x20 && c < 0x7f) ? static_cast<char>(c) : '_';
      }
      object->name[i] = 0;
      return Err::Ok;
    }
    case GemInfo::GetName: {
      uint32_t length = 0;
      while (length < kGemNameMax && object->name[length] != 0) ++length;
      Err e = Err::Ok;
      if (a.value != 0 && a.len < length) e = msm_errno::kTooSmall;
      put32_at(args, 16, length);
      if (e == Err::Ok && a.value != 0 && length != 0 &&
          !user_.write(a.value, bytes_of(object->name, length))) [[unlikely]] {
        e = Err::Fault;
      }
      return e;
    }
    case GemInfo::SetMetadata: {
      object->metadata.clear();
      if (!object->metadata.append(ConstByteView(incoming, a.len))) [[unlikely]] return Err::NoMem;
      return Err::Ok;
    }
    case GemInfo::GetMetadata: {
      const uint32_t length = static_cast<uint32_t>(object->metadata.size());
      if (a.value == 0) {   // the size only
        put32_at(args, 16, length);
        return Err::Ok;
      }
      if (a.len < length) return msm_errno::kTooSmall;
      if (length != 0 && !user_.write(a.value, object->metadata.view())) [[unlikely]] return Err::Fault;
      put32_at(args, 16, length);
      return Err::Ok;
    }
  }
  return Err::Inval;
}

Err AdrenoA6xxFile::wait_device_fence(uint64_t fence, uint64_t deadline_ns, bool no_block) {
  if (fence == 0 || host_.wait(fence, 0) != driver::FenceStatus::TimedOut) return Err::Ok;
  const uint64_t now = host_.monotonic_ns();
  // msm_gem_cpu_prep: no time left (NOSYNC, or a deadline already passed) is EBUSY; running out while waiting is ETIMEDOUT.
  if (no_block || deadline_ns <= now) return Err::Busy;
  const uint64_t remaining_us = (deadline_ns - now + 999) / 1000;
  return host_.wait(fence, remaining_us) == driver::FenceStatus::TimedOut ? msm_errno::kTimedOut : Err::Ok;
}

Err AdrenoA6xxFile::gem_cpu_prep(ByteView args) {
  const uint32_t handle = le32_at(args, 0);
  const uint32_t op = le32_at(args, 4);
  const uint64_t deadline = deadline_from(args, 8);
  const Err checked = validate_cpu_prep(op);
  if (checked != Err::Ok) [[unlikely]] return checked;
  GemObject* object = nullptr;
  uint64_t fence = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    object = object_locked(handle);
    if (!object) [[unlikely]] return Err::NoEnt;
    // The CPU writing waits for every GPU access; the CPU reading only for GPU writes. In VM_BIND mode the submits list no buffers: every
    // object waits for the file's last submit (conservative: status file).
    if (file_.vm_bind_mode) {
      fence = last_fence_;
    } else {
      fence = (op & cpu_prep::kWrite) ? (object->last_read > object->last_write ? object->last_read : object->last_write) : object->last_write;
    }
    ++object->refs;
  }
  // MSM_PREP_BOOST raises the GPU clock while waiting: this unit runs the GPU at one operating point (no DCVS), so there is nothing to raise.
  const Err e = wait_device_fence(fence, deadline, (op & cpu_prep::kNoSync) != 0);
  kernel::ScopedMutex guard(mutex_);
  if (e == Err::Ok && !object->coherent) object->memory.invalidate();
  unref_locked(object);
  return e;
}

Err AdrenoA6xxFile::gem_cpu_fini(ByteView args) {
  const uint32_t handle = le32_at(args, 0);
  kernel::ScopedMutex guard(mutex_);
  GemObject* object = object_locked(handle);
  if (!object) [[unlikely]] return Err::NoEnt;
  // The end of a CPU access: what the CPU wrote goes to memory for the GPU.
  if (!object->coherent) object->memory.clean();
  return Err::Ok;
}

Err AdrenoA6xxFile::gem_madvise(ByteView args) {
  const uint32_t handle = le32_at(args, 0);
  const uint32_t madv = le32_at(args, 4);
  const Err checked = validate_madvise(madv);
  if (checked != Err::Ok) [[unlikely]] return checked;
  kernel::ScopedMutex guard(mutex_);
  GemObject* object = object_locked(handle);
  if (!object) [[unlikely]] return Err::NoEnt;
  object->madv = madv;
  // `retained`: whether the backing store still exists. This OS has no GPU memory shrinker, so a DONTNEED object is never purged.
  put32_at(args, 8, 1);
  return Err::Ok;
}

bool AdrenoA6xxFile::mmap_acquire(uint64_t offset, uint64_t bytes, ByteView* out) {
  kernel::ScopedMutex guard(mutex_);
  for (GemObject* object : handles_) {
    if (!object || object->mmap_offset == 0 || offset < object->mmap_offset || offset - object->mmap_offset >= object->bytes) continue;
    const uint64_t within = offset - object->mmap_offset;
    if (bytes == 0 || bytes > object->bytes - within) [[unlikely]] return false;
    *out = object->memory.view().subview(within, bytes);
    ++object->refs;
    ++object->mmaps;
    return true;
  }
  return false;
}

void AdrenoA6xxFile::mmap_release(uint64_t offset) {
  kernel::ScopedMutex guard(mutex_);
  for (UniquePointer<GemObject>& object : objects_) {
    if (object->mmaps == 0 || offset < object->mmap_offset || offset - object->mmap_offset >= object->bytes) continue;
    --object->mmaps;
    unref_locked(object.get());
    return;
  }
}

// --- submit queues ---

AdrenoA6xxFile::Queue* AdrenoA6xxFile::queue_locked(uint32_t id) const {
  for (const UniquePointer<Queue>& queue : queues_) {
    if (queue->id == id) return queue.get();
  }
  return nullptr;
}

void AdrenoA6xxFile::prune_queue_locked(Queue& queue) {
  uint64_t i = 0;
  while (i < queue.fences.count()) {
    const QueueFence& f = queue.fences[i];
    const driver::FenceStatus status = f.fence == 0 ? driver::FenceStatus::Done : host_.wait(f.fence, 0);
    if (status == driver::FenceStatus::TimedOut) {
      ++i;
      continue;
    }
    // A fence that failed was a job the recovery abandoned (15.6): the queue's fault count (SUBMITQUEUE_QUERY FAULTS).
    queue.faults += status == driver::FenceStatus::Failed;
    (void)queue.fences.remove_at(i);
  }
}

Err AdrenoA6xxFile::submitqueue_new(ByteView args) {
  const uint32_t flags = le32_at(args, 0);
  const uint32_t priority = le32_at(args, 4);
  kernel::ScopedMutex guard(mutex_);
  UniquePointer<Queue> queue = UniquePointer<Queue>::make(allocator_, allocator_);
  if (!queue) [[unlikely]] return Err::NoMem;
  const Err e = validate_submitqueue(flags, priority, properties_.rings, file_.vm_bind_mode, properties_.preemption_disabled, &queue->config);
  if (e != Err::Ok) [[unlikely]] return e;
  if (queue->config.vm_bind) {
    // A VM_BIND queue needs the file's VM (msm_submitqueue_create creates it).
    const Err vm = ensure_vm_locked();
    if (vm != Err::Ok) [[unlikely]] return vm;
  }
  if (next_queue_id_ == UINT32_MAX) [[unlikely]] return Err::NoMem;
  queue->id = next_queue_id_;
  if (!queues_.push_back(static_cast<UniquePointer<Queue>&&>(queue))) [[unlikely]] return Err::NoMem;
  ++next_queue_id_;
  put32_at(args, 8, queues_[queues_.count() - 1]->id);
  return Err::Ok;
}

Err AdrenoA6xxFile::submitqueue_close(ByteView args) {
  const uint32_t id = le32_at(args, 0);
  if (id == 0) [[unlikely]] return Err::NoEnt;   // the default queue lives as long as the file
  kernel::ScopedMutex guard(mutex_);
  for (uint64_t i = 0; i < queues_.count(); ++i) {
    if (queues_[i]->id == id) {
      // The queue's submits keep running; their device fences outlive it (the file's last fence covers its objects).
      (void)queues_.remove_at(i);
      return Err::Ok;
    }
  }
  return Err::NoEnt;
}

Err AdrenoA6xxFile::submitqueue_query(ByteView args) {
  const uint64_t data = le64_at(args, 0);
  const uint32_t id = le32_at(args, 8);
  const uint32_t param = le32_at(args, 12);
  const uint32_t len = le32_at(args, 16);
  const uint32_t pad = le32_at(args, 20);
  if (pad != 0) [[unlikely]] return Err::Inval;
  uint32_t faults = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    Queue* queue = queue_locked(id);
    if (!queue) [[unlikely]] return Err::NoEnt;
    if (param != kMsmSubmitqueueParamFaults) [[unlikely]] return Err::Inval;
    prune_queue_locked(*queue);
    faults = queue->faults;
  }
  if (len == 0) {   // the size only
    put32_at(args, 16, 4);
    return Err::Ok;
  }
  const uint32_t size = len < 4 ? len : 4;
  put32_at(args, 16, size);
  uint8_t bytes[4] = {static_cast<uint8_t>(faults), static_cast<uint8_t>(faults >> 8), static_cast<uint8_t>(faults >> 16),
                      static_cast<uint8_t>(faults >> 24)};
  if (!user_.write(data, ConstByteView(bytes, size))) [[unlikely]] return Err::Fault;
  return Err::Ok;
}

// --- submit ---

Err AdrenoA6xxFile::read_array(uint64_t address, uint64_t count, uint64_t stride, ByteBuffer& out) {
  out.clear();
  if (count == 0) return Err::Ok;
  if (count > kMaxUserArrayBytes / stride) [[unlikely]] return Err::NoMem;
  if (!out.put_zeros(count * stride)) [[unlikely]] return Err::NoMem;
  if (address == 0 || !user_.read(address, out.writable_view())) [[unlikely]] return Err::Fault;
  return Err::Ok;
}

Err AdrenoA6xxFile::wait_in_syncobjs(ConstByteView entries, uint32_t count, uint32_t stride, List<uint32_t>& reset) {
  for (uint32_t i = 0; i < count; ++i) {
    const uint64_t at = uint64_t{i} * stride;
    const uint32_t handle = le32_at(entries, at);
    const uint32_t flags = le32_at(entries, at + 4);
    const uint64_t point = le64_at(entries, at + 8);
    if ((flags & ~kSyncobjReset) != 0) [[unlikely]] return Err::Inval;
    const Err e = sync_->wait_syncobj(handle, point);
    if (e != Err::Ok) [[unlikely]] return e;
    if ((flags & kSyncobjReset) && !reset.push_back(handle)) [[unlikely]] return Err::NoMem;
  }
  return Err::Ok;
}

Err AdrenoA6xxFile::check_out_syncobjs(ConstByteView entries, uint32_t count, uint32_t stride) {
  for (uint32_t i = 0; i < count; ++i) {
    const uint64_t at = uint64_t{i} * stride;
    if (le32_at(entries, at + 4) != 0) [[unlikely]] return Err::Inval;   // no flags on out syncobjs
    if (sync_->find_syncobj(le32_at(entries, at)) != Err::Ok) [[unlikely]] return Err::Inval;
  }
  return Err::Ok;
}

void AdrenoA6xxFile::signal_out_syncobjs(ConstByteView entries, uint32_t count, uint32_t stride, uint64_t fence) {
  for (uint32_t i = 0; i < count; ++i) {
    const uint64_t at = uint64_t{i} * stride;
    // (checked before the job was written; a syncobj the process destroyed since then has nobody left to see the fence)
    (void)sync_->signal_syncobj(le32_at(entries, at), le64_at(entries, at + 8), host_.timeline(), fence);
  }
}

Err AdrenoA6xxFile::gpu_error(GpuStatus status) {
  switch (status) {
    case GpuStatus::Ok: return Err::Ok;
    case GpuStatus::BadArgument: return Err::Inval;
    case GpuStatus::OutOfMemory: return Err::NoMem;
    case GpuStatus::QueueFull:
    case GpuStatus::RingFull:
    case GpuStatus::Busy: return Err::Busy;
    default: return msm_errno::kIo;   // not running, lost, failed power-up or hw_init
  }
}

Err AdrenoA6xxFile::gem_submit(ByteView args) {
  const Optional<SubmitArgs> parsed = parse_submit(args);
  if (!parsed.has_value()) [[unlikely]] return Err::Inval;
  const SubmitArgs a = *parsed;
  const bool fence_fd_in = (a.flags & submit_flag::kFenceFdIn) != 0, fence_fd_out = (a.flags & submit_flag::kFenceFdOut) != 0;
  const uint32_t nr_in = (a.flags & submit_flag::kSyncobjIn) ? a.nr_in_syncobjs : 0;
  const uint32_t nr_out = (a.flags & submit_flag::kSyncobjOut) ? a.nr_out_syncobjs : 0;

  // 1. The header against the queue.
  {
    kernel::ScopedMutex guard(mutex_);
    reap_locked(false);
    Queue* queue = queue_locked(a.queue_id);
    if (!queue) [[unlikely]] return Err::NoEnt;
    if (queue->config.vm_bind) [[unlikely]] return Err::Inval;
    if (vm_unusable_) [[unlikely]] return Err::Pipe;
    SubmitContext context;
    context.generation = properties_.generation;
    context.vm_bind_mode = file_.vm_bind_mode;
    context.privileged = info_.privileged;
    context.last_fence = queue->last_fence;
    context.any_fence = queue->any_fence;
    const Err e = validate_submit(a, context);
    if (e != Err::Ok) [[unlikely]] return e;
  }
  if ((fence_fd_in || fence_fd_out || nr_in || nr_out) && sync_ == nullptr) [[unlikely]] return Err::Inval;

  // 2. The arrays, copied in and parsed.
  ByteBuffer bo_bytes(allocator_), cmd_bytes(allocator_), in_bytes(allocator_), out_bytes(allocator_);
  Err e = read_array(a.bos, a.nr_bos, kSubmitBoBytes, bo_bytes);
  if (e == Err::Ok) e = read_array(a.cmds, a.nr_cmds, kSubmitCmdBytes, cmd_bytes);
  if (e == Err::Ok) e = read_array(a.in_syncobjs, nr_in, a.syncobj_stride, in_bytes);
  if (e == Err::Ok) e = read_array(a.out_syncobjs, nr_out, a.syncobj_stride, out_bytes);
  if (e != Err::Ok) [[unlikely]] return e;
  List<SubmitBo> bos(allocator_);
  List<RawSubmitCmd> raw(allocator_);
  if (!bos.resize(a.nr_bos) || !raw.resize(a.nr_cmds)) [[unlikely]] return Err::NoMem;
  e = parse_submit_bos(bo_bytes.view(), a.nr_bos, bos.view());
  if (e == Err::Ok) e = parse_submit_cmds(cmd_bytes.view(), a.nr_cmds, raw.view());
  if (e != Err::Ok) [[unlikely]] return e;

  // 3. In-fences (waited here: no scheduler in front of the ring), out syncobjs checked.
  List<uint32_t> resets(allocator_);
  if (fence_fd_in) {
    e = sync_->wait_fence_fd(a.fence_fd);
    if (e != Err::Ok) [[unlikely]] return e;
  }
  if (nr_in) {
    e = wait_in_syncobjs(in_bytes.view(), nr_in, a.syncobj_stride, resets);
    if (e != Err::Ok) [[unlikely]] return e;
  }
  if (nr_out) {
    e = check_out_syncobjs(out_bytes.view(), nr_out, a.syncobj_stride);
    if (e != Err::Ok) [[unlikely]] return e;
  }

  // 4. Resolve and write the job.
  uint64_t device_fence = 0;
  uint32_t fence_id = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    Queue* queue = queue_locked(a.queue_id);
    if (!queue) [[unlikely]] return Err::NoEnt;   // closed while the in-fences were waited for
    if (vm_unusable_) [[unlikely]] return Err::Pipe;
    prune_queue_locked(*queue);
    // The fence number: the user's (newer than the queue's last, and not in use) or the next of the cycle 1..INT_MAX.
    if (a.flags & submit_flag::kFenceSnIn) {
      if (queue->any_fence && !adreno_cs::fence_before(queue->last_fence, a.fence)) [[unlikely]] return Err::Inval;
      for (const QueueFence& f : queue->fences) {
        if (f.id == a.fence) [[unlikely]] return Err::Inval;
      }
      fence_id = a.fence;
    } else {
      uint32_t candidate = queue->cyclic;
      bool free_id = false;
      for (uint32_t tries = 0; tries <= queue->fences.count() && !free_id; ++tries) {
        candidate = candidate >= kFenceIdMax ? 1 : candidate + 1;
        free_id = true;
        for (const QueueFence& f : queue->fences) free_id &= f.id != candidate;
      }
      if (!free_id) [[unlikely]] return Err::NoMem;
      fence_id = candidate;
    }
    const Err vm = ensure_vm_locked();
    if (vm != Err::Ok) [[unlikely]] return vm;

    List<ResolvedBo> resolved(allocator_);
    List<GemObject*> used(allocator_);
    if (!resolved.resize(a.nr_bos) || !used.resize(a.nr_bos)) [[unlikely]] return Err::NoMem;
    for (uint32_t i = 0; i < a.nr_bos; ++i) {
      GemObject* object = object_locked(bos[i].handle);
      if (!object) [[unlikely]] return Err::Inval;   // "invalid handle"
      const Err mapped = map_object_locked(*object);
      if (mapped != Err::Ok) [[unlikely]] return mapped;
      resolved[i] = ResolvedBo{object->iova, object->bytes};
      used[i] = object;
    }
    List<adreno_cs::SubmitCmd> cmds(allocator_);
    if (!cmds.resize(a.nr_cmds)) [[unlikely]] return Err::NoMem;
    uint32_t count = 0;
    e = resolve_submit_cmds(raw.view(), resolved.view(), properties_.generation, file_.vm_bind_mode, cmds.view(), &count);
    if (e != Err::Ok) [[unlikely]] return e;

    // What the CPU wrote reaches memory before the GPU reads it.
    if (file_.vm_bind_mode) {
      for (const Binding& b : bindings_) {
        if (!b.object->coherent) b.object->memory.clean();
      }
    } else {
      for (GemObject* object : used) {
        if (!object->coherent) object->memory.clean();
      }
    }

    if (count == 0) {
      // Every command ran nothing (VM_BIND mode, sizes below 4 bytes): the job is done when everything written before it is.
      device_fence = host_.timeline().last_created();
    } else {
      AdrenoA6xxSubmission job;
      job.cmds = cmds.view().first(count);
      job.context_id = info_.context_id;
      job.has_pagetable = true;
      job.ttbr0 = space_->ttbr(0);
      job.asid = 0;
      job.sysprof = file_.sysprof != 0;
      GpuStatus status = GpuStatus::QueueFull;
      for (uint32_t tries = 0; tries < kSubmitRetries && (status == GpuStatus::QueueFull || status == GpuStatus::RingFull); ++tries) {
        status = host_.submit(job, &device_fence);
      }
      if (status != GpuStatus::Ok) [[unlikely]] return gpu_error(status);
    }
    if (!queue->fences.push_back(QueueFence{fence_id, device_fence})) [[unlikely]] {
      // Untracked fences count as signalled for WAIT_FENCE, which would then return early: wait for the job instead.
      if (device_fence != 0) {
        while (host_.wait(device_fence, 1'000'000) == driver::FenceStatus::TimedOut) {
        }
      }
    }
    if (!(a.flags & submit_flag::kFenceSnIn)) queue->cyclic = fence_id;
    if (!queue->any_fence || adreno_cs::fence_before(queue->last_fence, fence_id)) queue->last_fence = fence_id;
    queue->any_fence = true;
    if (device_fence > last_fence_) last_fence_ = device_fence;
    for (uint32_t i = 0; i < a.nr_bos; ++i) {
      if (bos[i].flags & bo_flag::kWrite) used[i]->last_write = device_fence;
      if (bos[i].flags & bo_flag::kRead) used[i]->last_read = device_fence;
    }
    put32_at(args, 4, fence_id);
  }

  // 5. Out fences.
  for (const uint32_t handle : resets) sync_->reset_syncobj(handle);
  if (fence_fd_out) {
    int32_t fd = -1;
    e = sync_->export_fence(host_.timeline(), device_fence, &fd);
    if (e != Err::Ok) [[unlikely]] return e;
    put32_at(args, 32, static_cast<uint32_t>(fd));
  }
  if (nr_out) signal_out_syncobjs(out_bytes.view(), nr_out, a.syncobj_stride, device_fence);
  return Err::Ok;
}

Err AdrenoA6xxFile::wait_fence(ByteView args) {
  const uint32_t fence_id = le32_at(args, 0);
  const uint32_t flags = le32_at(args, 4);
  const uint64_t deadline = deadline_from(args, 8);
  const uint32_t queue_id = le32_at(args, 24);
  uint64_t device_fence = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    Queue* queue = queue_locked(queue_id);
    if (!queue) [[unlikely]] return Err::NoEnt;
    const Err e = validate_wait_fence(fence_id, flags, queue->last_fence);
    if (e != Err::Ok) [[unlikely]] return e;
    bool tracked = false;
    for (const QueueFence& f : queue->fences) {
      if (f.id == fence_id) {
        device_fence = f.fence;
        tracked = true;
      }
    }
    // A fence no longer tracked has retired.
    if (!tracked) return Err::Ok;
  }
  // MSM_WAIT_FENCE_BOOST is a deadline hint for frequency scaling; the GPU runs at one operating point here.
  if (device_fence == 0 || host_.wait(device_fence, 0) != driver::FenceStatus::TimedOut) return Err::Ok;
  const uint64_t now = host_.monotonic_ns();
  if (deadline <= now) return msm_errno::kTimedOut;
  const uint64_t remaining_us = (deadline - now + 999) / 1000;
  return host_.wait(device_fence, remaining_us) == driver::FenceStatus::TimedOut ? msm_errno::kTimedOut : Err::Ok;
}

// --- VM_BIND ---

bool AdrenoA6xxFile::lookup(uint32_t handle, uint64_t* bytes, uint32_t* map_flags) {
  const GemObject* object = object_locked(handle);
  if (!object) return false;
  *bytes = object->bytes;
  *map_flags = object->map_flags;
  return true;
}

bool AdrenoA6xxFile::physical_run(uint32_t handle, uint64_t offset, uint64_t* physical, uint64_t* run_bytes) {
  const GemObject* object = object_locked(handle);
  if (!object || offset >= object->bytes) return false;
  // One contiguous block per object.
  *physical = object->memory.bus() + offset;
  *run_bytes = object->bytes - offset;
  return true;
}

// Takes [iova, iova + bytes) out of the binding records: a record inside is dropped (its object reference with it), one that overlaps an end
// is shortened, one that covers the range from both sides is split in two.
Err AdrenoA6xxFile::trim_bindings_locked(uint64_t iova, uint64_t bytes) {
  const uint64_t end = iova + bytes;
  uint64_t i = 0;
  while (i < bindings_.count()) {
    Binding& b = bindings_[i];
    const uint64_t b_end = b.iova + b.bytes;
    if (b_end <= iova || b.iova >= end) {
      ++i;
      continue;
    }
    const bool keeps_head = b.iova < iova, keeps_tail = b_end > end;
    if (keeps_head && keeps_tail) {
      Binding tail{end, b_end - end, b.object_offset + (end - b.iova), b.object};
      b.bytes = iova - b.iova;
      if (!bindings_.push_back(tail)) [[unlikely]] return Err::NoMem;
      ++tail.object->refs;
      ++i;
    } else if (keeps_head) {
      b.bytes = iova - b.iova;
      ++i;
    } else if (keeps_tail) {
      b.object_offset += end - b.iova;
      b.bytes = b_end - end;
      b.iova = end;
      ++i;
    } else {
      GemObject* object = b.object;
      (void)bindings_.remove_at(i);
      unref_locked(object);
    }
  }
  return Err::Ok;
}

Err AdrenoA6xxFile::unbind_range_locked(uint64_t iova, uint64_t bytes) {
  if (space_->unbind(iova, bytes) != VmStatus::Ok) [[unlikely]] return Err::Inval;
  return trim_bindings_locked(iova, bytes);
}

Err AdrenoA6xxFile::vm_bind(ByteView args) {
  const Optional<VmBindArgs> parsed = parse_vm_bind(args);
  if (!parsed.has_value()) [[unlikely]] return Err::Inval;
  const VmBindArgs a = *parsed;
  {
    kernel::ScopedMutex guard(mutex_);
    Queue* queue = queue_locked(a.queue_id);
    if (!queue) [[unlikely]] return Err::NoEnt;
    if (!queue->config.vm_bind) [[unlikely]] return Err::Inval;
    if (vm_unusable_) [[unlikely]] return Err::Pipe;
    const Err e = validate_vm_bind(a, file_.vm_bind_mode);
    if (e != Err::Ok) [[unlikely]] return e;
  }
  const bool fence_in = (a.flags & vm_bind_flag::kFenceFdIn) != 0, fence_out = (a.flags & vm_bind_flag::kFenceFdOut) != 0;
  if ((fence_in || fence_out || a.nr_in_syncobjs || a.nr_out_syncobjs) && sync_ == nullptr) [[unlikely]] return Err::Inval;

  // The ops: inline or copied in at op_stride (the first 40 bytes of each element).
  List<VmBindOp> ops(allocator_);
  if (a.nr_ops == 1) {
    if (!ops.push_back(a.inline_op)) [[unlikely]] return Err::NoMem;
  } else {
    ByteBuffer bytes(allocator_);
    Err e = read_array(a.ops, a.nr_ops, a.op_stride, bytes);
    if (e != Err::Ok) [[unlikely]] return e;
    if (!ops.resize(a.nr_ops)) [[unlikely]] return Err::NoMem;
    for (uint32_t i = 0; i < a.nr_ops; ++i) {
      const Optional<VmBindOp> op = parse_vm_bind_op(bytes.view().subview(uint64_t{i} * a.op_stride, kVmBindOpBytes));
      if (!op.has_value()) [[unlikely]] return Err::Inval;
      ops[i] = *op;
    }
  }
  ByteBuffer in_bytes(allocator_), out_bytes(allocator_);
  Err e = read_array(a.in_syncobjs, a.nr_in_syncobjs, a.syncobj_stride, in_bytes);
  if (e == Err::Ok) e = read_array(a.out_syncobjs, a.nr_out_syncobjs, a.syncobj_stride, out_bytes);
  if (e != Err::Ok) [[unlikely]] return e;

  // Ioctl-time checks of every op.
  {
    kernel::ScopedMutex guard(mutex_);
    if (!space_) [[unlikely]] return Err::Inval;
    for (const VmBindOp& op : ops) {
      const Err checked = validate_vm_bind_op(op, space_->range(), properties_.has_prr, *this);
      if (checked != Err::Ok) [[unlikely]] return checked;
    }
  }
  List<uint32_t> resets(allocator_);
  if (fence_in) {
    e = sync_->wait_fence_fd(a.fence_fd);
    if (e != Err::Ok) [[unlikely]] return e;
  }
  if (a.nr_in_syncobjs) {
    e = wait_in_syncobjs(in_bytes.view(), a.nr_in_syncobjs, a.syncobj_stride, resets);
    if (e != Err::Ok) [[unlikely]] return e;
  }
  if (a.nr_out_syncobjs) {
    e = check_out_syncobjs(out_bytes.view(), a.nr_out_syncobjs, a.syncobj_stride);
    if (e != Err::Ok) [[unlikely]] return e;
  }

  // Run them in order. Linux runs them after the ioctl returned, so a failure here does not fail the ioctl: the VM becomes unusable (EPIPE for
  // every later submit and bind).
  {
    kernel::ScopedMutex guard(mutex_);
    for (const VmBindOp& op : ops) {
      if (vm_unusable_) break;
      const VmBindOpKind kind = static_cast<VmBindOpKind>(op.op);
      GemObject* object = kind == VmBindOpKind::Map ? object_locked(op.handle) : nullptr;
      if (kind == VmBindOpKind::Map && !object) {   // closed between the check and now
        vm_unusable_ = true;
        break;
      }
      // A map replaces whatever the range held (drm_gpuvm remaps); an unmap takes out every page of it.
      if (unbind_range_locked(op.iova, op.range) != Err::Ok) [[unlikely]] {
        vm_unusable_ = true;
        break;
      }
      if (kind == VmBindOpKind::Unmap) continue;
      if (execute_vm_bind_op(op, *space_, *this) != VmStatus::Ok) [[unlikely]] {
        vm_unusable_ = true;
        break;
      }
      if (object) {
        if (!bindings_.push_back(Binding{op.iova, op.range, op.obj_offset, object})) [[unlikely]] {
          (void)space_->unbind(op.iova, op.range);
          vm_unusable_ = true;
          break;
        }
        ++object->refs;
      }
    }
  }
  for (const uint32_t handle : resets) sync_->reset_syncobj(handle);
  // The work is done: the out fence is signalled already (fence 0).
  if (fence_out) {
    int32_t fd = -1;
    e = sync_->export_fence(host_.timeline(), 0, &fd);
    if (e != Err::Ok) [[unlikely]] return e;
    put32_at(args, 8, static_cast<uint32_t>(fd));
  }
  if (a.nr_out_syncobjs) signal_out_syncobjs(out_bytes.view(), a.nr_out_syncobjs, a.syncobj_stride, 0);
  return Err::Ok;
}

}  // namespace hardware::adreno_a6xx
