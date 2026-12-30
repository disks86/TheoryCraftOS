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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringKinds.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::nv_turing {

namespace mf = nv_memfifo;
using E = NvTuringErrno;
using F = NvTuringFifoStatus;
using M = NvTuringMemStatus;
using I = mf::NvMemFifoIoctl;
using A = mf::NvMemFifoAperture;

namespace {

constexpr uint64_t kPage = 0x1000;
constexpr uint64_t kPollUs = 50;          // the first poll interval of a wait, doubled up to kPollMaxUs
constexpr uint64_t kPollMaxUs = 1000;
constexpr uint64_t kMaxBindOps = uint64_t{1} << 20;   // a VM_BIND list longer than this is refused as nouveau's allocation would be

// The client's lock, with the waits that must not hold it (CPU_PREP, fences, SYNC) letting it go in between.
class Lock {
 public:
  explicit Lock(kernel::Mutex& m) : m_(m) { m_.lock(); }
  ~Lock() {
    if (held_) m_.unlock();
  }
  Lock(const Lock&) = delete;
  Lock& operator=(const Lock&) = delete;
  void unlock() {
    if (held_) m_.unlock();
    held_ = false;
  }
  void relock() {
    if (!held_) m_.lock();
    held_ = true;
  }

 private:
  kernel::Mutex& m_;
  bool held_ = true;
};

E from_fifo(F status) {
  switch (status) {
    case F::Ok: return E::Ok;
    case F::Killed:
    case F::Dead: return E::Enodev;
    case F::NoRoom:
    case F::Timeout: return E::Ebusy;
    case F::BadArgument: return E::Einval;
    case F::Unsupported: return E::Einval;
    case F::Failed: return E::Enomem;
  }
  return E::Einval;
}

// Fence `seq` has passed when the slot's value is at or after it (wrap-around compare, 10.10).
bool passed(uint32_t value, uint32_t seq) { return static_cast<int32_t>(value - seq) >= 0; }

template <class T>
E load(ByteView args, T* out) {
  return mf::nvmf_uapi_load(ConstByteView(args.data(), args.size()), out) ? E::Ok : E::Einval;
}
template <class T>
E store(const T& value, ByteView args) {
  return mf::nvmf_uapi_store(value, args) ? E::Ok : E::Einval;
}
// The bytes of a list of uAPI structures, for the copies from and to user memory. Safe: the structures are trivially copyable plain
// little-endian data (MemoryAndFifo's static_asserts fix their layout), and the view lives no longer than the list it reads.
template <class T>
ByteView array_bytes(List<T>& list) {
  return ByteView(reinterpret_cast<uint8_t*>(list.view().data()), list.count() * sizeof(T));
}
// Copies `count` structures from user memory at `address`. Enomem when the list cannot hold them, Efault for unreadable memory.
template <class T>
E copy_array(INvTuringUserMemory& user, uint64_t address, uint64_t count, List<T>* out) {
  if (!out->resize(count)) [[unlikely]] return E::Enomem;
  if (count == 0) return E::Ok;
  if (!user.copy_in(address, array_bytes(*out))) [[unlikely]] return E::Efault;
  return E::Ok;
}

}  // namespace

// ---- The adapters ----

Optional<mf::NvMemFifoUapiVmBuffer> NvTuringUapiClient::VmBuffers::lookup(uint32_t handle) {
  const Object* o = client_.by_handle(handle);
  if (o == nullptr) return {};
  return object(o->id);
}

Optional<mf::NvMemFifoUapiVmBuffer> NvTuringUapiClient::VmBuffers::object(uint64_t id) {
  const Object* o = client_.by_id(id);
  if (o == nullptr || o->notifier) [[unlikely]] return {};
  mf::NvMemFifoUapiVmBuffer b;
  b.object = o->id;
  b.size = o->layout.size;
  b.page_shift = o->layout.page_shift;
  b.kind = o->layout.kind;
  b.aperture = o->domain == mf::kNvmfDomainVram ? A::Vram : A::SystemCoherent;
  b.physical = o->domain == mf::kNvmfDomainVram ? o->vram.address : o->system.bus();
  return b;
}

void NvTuringUapiClient::VmBuffers::reference(uint64_t id) {
  Object* o = client_.by_id(id);
  if (o != nullptr) ++o->vm_refs;
}

void NvTuringUapiClient::VmBuffers::release(uint64_t id) {
  Object* o = client_.by_id(id);
  if (o == nullptr || o->vm_refs == 0) [[unlikely]] return;
  --o->vm_refs;
  // A mapping going away may still be used by submitted work (EXEC names no buffers): the buffer stays busy until every channel's last
  // fence at this moment has passed.
  for (uint32_t slot = 0; slot < kNvTuringUapiChannels; ++slot) {
    const Channel& c = client_.channels_[slot];
    if (!c.used || c.host->channel.last_sequence() == 0) continue;
    Use& u = o->uses[slot];
    u.generation = c.generation;
    u.write = c.host->channel.last_sequence();
    u.has_write = true;
  }
}

Optional<mf::NvMemFifoUapiPushbufBuffer> NvTuringUapiClient::PushbufBuffers::lookup(uint32_t handle) {
  const Object* o = client_.by_handle(handle);
  if (o == nullptr) return {};
  mf::NvMemFifoUapiPushbufBuffer b;
  b.size = o->layout.size;
  b.domains = o->layout.domains;
  return b;
}

NvTuringErrno NvTuringUapiClient::PushbufBuffers::place(uint32_t handle, uint32_t domains, mf::NvMemFifoUapiPlacement* out) {
  const Object* o = client_.by_handle(handle);
  if (o == nullptr) [[unlikely]] return E::Enoent;
  // Buffers do not move between VRAM and system memory here (status file, Open gaps): one whose place is not allowed is refused.
  const uint32_t allowed = domains | ((domains & mf::kNvmfDomainCpu) != 0 ? mf::kNvmfDomainGart : 0u);
  if ((allowed & o->domain) == 0) [[unlikely]] return E::Einval;
  out->domain = o->domain;
  out->offset = o->legacy_va;
  return E::Ok;
}

ByteView NvTuringUapiClient::PushbufBuffers::cpu_view(uint32_t handle) {
  const Object* o = client_.by_handle(handle);
  if (o == nullptr || o->domain != mf::kNvmfDomainGart) return ByteView();
  return o->system.view();
}

uint64_t NvTuringUapiClient::Device::vram_for_buffers() const {
  uint64_t total = 0;
  const mf::NvMemFifoVram& vram = client_.host_.vram();
  for (uint32_t i = 0; i < vram.heap_count && i < 2; ++i) total += vram.heaps[i].bytes;
  return total;
}

uint64_t NvTuringUapiClient::Device::vram_in_use() const { return client_.host_.instmem().counts().bytes; }

uint64_t NvTuringUapiClient::Device::gpu_time_ns() {
  const Optional<uint64_t> t = client_.host_.gpu_time_ns();
  return t.has_value() ? t.value() : 0;
}

// ---- The client ----

NvTuringUapiClient::NvTuringUapiClient(NvTuringHost& host, allocators::IAllocator& allocator, const NvTuringUapiDeviceInfo& info)
    : host_(host), allocator_(allocator), info_(info), client_(mf::NvMemFifoChip{}), objects_(allocator), handles_(allocator),
      ids_(allocator) {}

NvTuringUapiClient::~NvTuringUapiClient() {
  // Off the host's list first: host_stopping() can no longer come in, then everything is given back.
  if (registered_) host_.remove_user(this);
  registered_ = false;
  Lock lock(lock_);
  release_all();
}

NvTuringErrno NvTuringUapiClient::open() {
  Lock lock(lock_);
  if (opened_ || lost_) [[unlikely]] return E::Einval;
  if (!host_.running()) [[unlikely]] return E::Enodev;
  chip_ = host_.chip();
  mchip_ = host_.instmem().memfifo_chip();
  client_ = mf::NvMemFifoUapiClient(mchip_);
  space_.emplace(allocator_, host_.instmem());
  if (nv_turing_space_init(chip_, space_.value(), 0, client_.va_end()) != M::Ok) [[unlikely]] {
    space_.reset();
    return E::Enomem;
  }
  vm_.emplace(mchip_, allocator_, space_.value(), client_, vm_buffers_, kPage);
  // GRAPH_UNITS (17): GPC count, total TPCs and ROPs from the 7.3 topology registers; empty (GETPARAM EINVAL) when they do not read.
  NvTuringGrTopology topology;
  if (nv_turing_gr_read_topology(chip_, *host_.bar0(), &topology) == NvTuringGrStatus::Ok) {
    graph_units_ = uint64_t{topology.gpc_nr} | (uint64_t{topology.tpc_total} << 8) | (uint64_t{topology.rop_nr} << 32);
  }
  lock.unlock();
  if (!host_.add_user(this)) [[unlikely]] {
    lock.relock();
    vm_.reset();
    space_.reset();
    return E::Enomem;
  }
  lock.relock();
  registered_ = true;
  opened_ = true;
  return E::Ok;
}

void NvTuringUapiClient::host_stopping() {
  Lock lock(lock_);
  release_all();
  lost_ = true;
}

void NvTuringUapiClient::release_all() {
  if (!space_.has_value()) return;
  for (uint32_t slot = 0; slot < kNvTuringUapiChannels; ++slot) {
    if (channels_[slot].used) free_channel(slot, !lost_ && host_.running());
  }
  if (vm_.has_value()) vm_.value().clear();
  // Every buffer goes: the channels are gone, so no submission uses them any more.
  List<Object*> all(allocator_);
  for (Object& o : objects_) (void)all.push_back(&o);
  for (Object* o : all.view()) free_object(o);
  handles_.clear();
  vm_.reset();
  space_.reset();
}

NvTuringUapiClient::Object* NvTuringUapiClient::by_handle(uint32_t handle) {
  Object** o = handles_.find(handle);
  return o != nullptr ? *o : nullptr;
}

NvTuringUapiClient::Object* NvTuringUapiClient::by_id(uint64_t id) {
  Object** o = ids_.find(id);
  return o != nullptr ? *o : nullptr;
}

int32_t NvTuringUapiClient::slot_of(uint32_t hardware_channel) const {
  for (uint32_t slot = 0; slot < kNvTuringUapiChannels; ++slot) {
    if (channels_[slot].used && channels_[slot].host->channel.id() == hardware_channel) return static_cast<int32_t>(slot);
  }
  return -1;
}

const NvTuringHostChannel* NvTuringUapiClient::host_channel(uint32_t channel) const {
  const int32_t slot = slot_of(channel);
  return slot < 0 ? nullptr : channels_[slot].host;
}

uint32_t NvTuringUapiClient::channels() const {
  uint32_t n = 0;
  for (const Channel& c : channels_) n += c.used;
  return n;
}

// ---- Buffers ----

bool NvTuringUapiClient::channel_pending(uint32_t slot) {
  const Channel& c = channels_[slot];
  if (!c.used || c.host->channel.killed()) return false;
  const uint32_t last = c.host->channel.last_sequence();
  if (last == 0) return false;
  const Optional<uint32_t> value = c.host->channel.fence_value();
  // A GPU that reads as gone runs nothing any more.
  return value.has_value() && !passed(value.value(), last);
}

bool NvTuringUapiClient::busy(const Object& o, bool for_write) {
  // A buffer mapped into the VM may be used by any submission (17.4: EXEC names no buffers).
  if (o.vm_refs > 0) {
    for (uint32_t slot = 0; slot < kNvTuringUapiChannels; ++slot) {
      if (channel_pending(slot)) return true;
    }
  }
  for (uint32_t slot = 0; slot < kNvTuringUapiChannels; ++slot) {
    const Channel& c = channels_[slot];
    const Use& u = o.uses[slot];
    if (!c.used || u.generation != c.generation || c.host->channel.killed()) continue;
    const Optional<uint32_t> value = c.host->channel.fence_value();
    if (!value.has_value()) continue;
    if (u.has_write && !passed(value.value(), u.write)) return true;
    if (for_write && u.has_read && !passed(value.value(), u.read)) return true;
  }
  return false;
}

NvTuringErrno NvTuringUapiClient::new_object(const mf::NvMemFifoUapiBufferLayout& layout, bool notifier, Object** out) {
  *out = nullptr;
  Object* o = objects_.emplace(next_object_);
  if (o == nullptr) [[unlikely]] return E::Enomem;
  o->layout = layout;
  o->notifier = notifier;
  if (!ids_.put(o->id, o)) [[unlikely]] {
    (void)objects_.erase(o);
    return E::Enomem;
  }
  ++next_object_;
  const bool vram_allowed = (layout.domains & mf::kNvmfDomainVram) != 0;
  const bool system_allowed = (layout.domains & (mf::kNvmfDomainGart | mf::kNvmfDomainCpu)) != 0;
  E result = E::Enomem;
  if (vram_allowed) {
    const Optional<NvTuringVramObject> v = host_.instmem().allocate(layout.size, layout.align, false);
    if (v.has_value()) {
      o->vram = v.value();
      // New VRAM holds what its last owner left there: cleared by the copy engine before anyone sees it.
      const F cleared = host_.clear_vram(o->vram.address, o->vram.bytes, layout.page_shift);
      if (cleared == F::Ok) {
        o->domain = mf::kNvmfDomainVram;
        *out = o;
        return E::Ok;
      }
      (void)host_.instmem().release(o->vram);
      o->vram = NvTuringVramObject{};
      result = from_fifo(cleared) == E::Enomem ? E::Enomem : E::Enodev;
    }
  }
  // System memory: 4 KiB GPU pages only (17.3; the layout chose them when GART or CPU was allowed), zeroed by the allocation.
  if (system_allowed && layout.page_shift == 12 && (!vram_allowed || result == E::Enomem)) {
    if (o->system.allocate(allocator_, layout.size, kPage, driver::DmaZone::Anywhere)) {
      o->domain = mf::kNvmfDomainGart;
      *out = o;
      return E::Ok;
    }
    result = E::Enomem;
  }
  (void)ids_.remove(o->id);
  (void)objects_.erase(o);
  return result;
}

bool NvTuringUapiClient::map_object(Object& o, uint64_t va) {
  NvTuringMapping m;
  m.va = va;
  m.bytes = o.layout.size;
  m.aperture = o.domain == mf::kNvmfDomainVram ? A::Vram : A::SystemCoherent;
  m.physical = o.domain == mf::kNvmfDomainVram ? o.vram.address : o.system.bus();
  m.page_shift = o.domain == mf::kNvmfDomainVram ? o.layout.page_shift : 12;
  m.kind = o.layout.kind;
  if (nv_turing_map(chip_, NvTuringMemoryConfig{}, space_.value(), m) != M::Ok ||
      host_.invalidate(space_.value(), NvTuringTlbReason::Map) != M::Ok) [[unlikely]] {
    (void)space_.value().unmap(va, m.bytes);
    return false;
  }
  o.legacy_va = va;
  return true;
}

void NvTuringUapiClient::free_object(Object* o) {
  if (o->legacy_va != 0 && space_.has_value()) {
    (void)space_.value().unmap(o->legacy_va, o->layout.size);
    if (host_.running()) (void)host_.invalidate(space_.value(), NvTuringTlbReason::Unmap);
    (void)kernel_va_.release(o->legacy_va);
  }
  if (o->bar1_mapped) host_.bar1_unmap(o->bar1, o->layout.size);
  if (o->vram.valid()) (void)host_.instmem().release(o->vram);
  o->system.release();
  if (o->handle != 0) (void)handles_.remove(o->handle);
  (void)ids_.remove(o->id);
  (void)objects_.erase(o);
}

void NvTuringUapiClient::retire() {
  List<Object*> done(allocator_);
  for (Object& o : objects_) {
    if (o.handle == 0 && !o.notifier && o.vm_refs == 0 && !busy(o, true)) (void)done.push_back(&o);
  }
  for (Object* o : done.view()) free_object(o);
}

NvTuringErrno NvTuringUapiClient::gem_new(mf::NvMemFifoUapiGemNew& args) {
  Lock lock(lock_);
  if (!usable()) [[unlikely]] return E::Enodev;
  retire();
  mf::NvMemFifoUapiBufferLayout layout;
  // No compression tags without GSP-RM (16): a compressed kind falls back to its uncompressed one.
  const E checked = mf::nvmf_uapi_gem_new(mchip_, args, 0, false, &layout);
  if (checked != E::Ok) [[unlikely]] return checked;
  client_.buffer_created();
  if (!va_ready_ && client_.mode() == mf::NvMemFifoUapiClient::Mode::Legacy) {
    va_ready_ = kernel_va_.reset(kNvTuringLegacyVaStart, kNvTuringLegacyVaEnd - kNvTuringLegacyVaStart);
  }
  uint32_t handle = next_handle_;
  while (handle == 0 || handles_.contains(handle)) ++handle;
  Object* o = nullptr;
  const E made = new_object(layout, false, &o);
  if (made != E::Ok) [[unlikely]] return made;
  if (client_.mode() == mf::NvMemFifoUapiClient::Mode::Legacy) {
    // 17.3: a legacy client's buffers live in its default address space at an address the kernel chose (GEM_INFO offset).
    const uint64_t align = uint64_t{1} << (o->domain == mf::kNvmfDomainVram ? layout.page_shift : 12);
    const Optional<uint64_t> va = va_ready_ ? kernel_va_.allocate(layout.size, layout.align > align ? layout.align : align) : Optional<uint64_t>();
    if (!va.has_value()) [[unlikely]] {
      free_object(o);
      return E::Enomem;
    }
    if (!map_object(*o, va.value())) [[unlikely]] {
      (void)kernel_va_.release(va.value());
      free_object(o);
      return E::Enomem;
    }
  }
  if (!handles_.put(handle, o)) [[unlikely]] {
    free_object(o);
    return E::Enomem;
  }
  o->handle = handle;
  next_handle_ = handle + 1;
  mf::nvmf_uapi_gem_info(mchip_, handle, o->domain, o->layout, o->legacy_va, kNvTuringUapiMapHandleBase + (o->id << 12), &args.info);
  return E::Ok;
}

NvTuringErrno NvTuringUapiClient::gem_info(mf::NvMemFifoUapiGemInfo& args) {
  Lock lock(lock_);
  if (!usable()) [[unlikely]] return E::Enodev;
  const Object* o = by_handle(args.handle);
  if (o == nullptr) [[unlikely]] return E::Enoent;
  mf::nvmf_uapi_gem_info(mchip_, args.handle, o->domain, o->layout, o->legacy_va, kNvTuringUapiMapHandleBase + (o->id << 12), &args);
  return E::Ok;
}

NvTuringErrno NvTuringUapiClient::gem_cpu_prep(const mf::NvMemFifoUapiCpuPrep& args) {
  const mf::NvMemFifoUapiCpuWait wait = mf::nvmf_uapi_cpu_prep(args);
  Lock lock(lock_);
  if (!usable()) [[unlikely]] return E::Enodev;
  const Object* o = by_handle(args.handle);
  if (o == nullptr) [[unlikely]] return E::Enoent;
  const uint64_t id = o->id;
  driver::ITimeSource& time = *host_.time();
  const uint64_t start = time.now_us();
  uint64_t poll = kPollUs;
  for (;;) {
    const Object* now = by_id(id);
    // Closed meanwhile by another thread, or the host went: nothing to wait for any more.
    if (now == nullptr || !usable()) return now == nullptr ? E::Ok : E::Enodev;
    const bool b = busy(*now, wait.for_write);
    if (!b || wait.no_wait) return mf::nvmf_uapi_cpu_prep_result(wait, b);
    if (time.now_us() - start >= kNvTuringUapiCpuPrepWaitUs) [[unlikely]] return E::Ebusy;
    lock.unlock();
    time.delay_us(poll);
    poll = poll * 2 > kPollMaxUs ? kPollMaxUs : poll * 2;
    lock.relock();
  }
}

NvTuringErrno NvTuringUapiClient::gem_cpu_fini(const mf::NvMemFifoUapiCpuFini& args) {
  Lock lock(lock_);
  if (!usable()) [[unlikely]] return E::Enodev;
  // Every buffer is coherent memory (snooped system memory, or VRAM through BAR1): nothing to write back (17.3).
  return by_handle(args.handle) != nullptr ? E::Ok : E::Enoent;
}

NvTuringErrno NvTuringUapiClient::gem_close(uint32_t handle) {
  Lock lock(lock_);
  Object* o = by_handle(handle);
  if (o == nullptr || o->notifier) [[unlikely]] return E::Enoent;
  (void)handles_.remove(handle);
  o->handle = 0;
  if (o->vm_refs == 0 && !busy(*o, true)) free_object(o);
  retire();
  return E::Ok;
}

Optional<NvTuringMapTarget> NvTuringUapiClient::map_target(uint64_t map_handle) {
  Lock lock(lock_);
  if (!usable() || map_handle < kNvTuringUapiMapHandleBase || ((map_handle - kNvTuringUapiMapHandleBase) & (kPage - 1)) != 0) [[unlikely]] {
    return {};
  }
  Object* o = by_id((map_handle - kNvTuringUapiMapHandleBase) >> 12);
  if (o == nullptr || o->handle == 0) [[unlikely]] return {};
  NvTuringMapTarget t;
  t.handle = o->handle;
  t.bytes = o->layout.size;
  if (o->domain == mf::kNvmfDomainGart) {
    t.pages = o->system.view();
    return t;
  }
  if (!o->bar1_mapped) {
    // 9.6: the CPU reaches VRAM through BAR1; the uncompressed kind, so the CPU sees the bytes it wrote.
    const Optional<uint64_t> offset = host_.bar1_map(o->vram.address, o->layout.size, o->layout.kind);
    if (!offset.has_value()) [[unlikely]] return {};
    o->bar1 = offset.value();
    o->bar1_mapped = true;
  }
  t.vram = true;
  t.bar1_offset = o->bar1;
  return t;
}

// ---- GETPARAM, VM_INIT ----

NvTuringErrno NvTuringUapiClient::getparam(mf::NvMemFifoUapiGetParam& args) {
  Lock lock(lock_);
  if (!usable()) [[unlikely]] return E::Enodev;
  return mf::nvmf_uapi_getparam(mchip_, device_, args.param, &args.value);
}

NvTuringErrno NvTuringUapiClient::vm_init(const mf::NvMemFifoUapiVmInit& args) {
  Lock lock(lock_);
  if (!usable()) [[unlikely]] return E::Enodev;
  const E e = client_.vm_init(args);
  if (e != E::Ok) [[unlikely]] return e;
  // The kernel range holds the channels' rings and fences and the notifiers; GPFIFO and push buffer addresses stay below 2^40 (10.2, 10.4),
  // so only the part below 2^40 is used. A range with no such part leaves CHANNEL_ALLOC without room (ENOMEM).
  const uint64_t start = client_.kernel_start() < kPage ? kPage : client_.kernel_start();
  const uint64_t end = client_.kernel_end() < kNvTuringLegacyVaEnd ? client_.kernel_end() : kNvTuringLegacyVaEnd;
  const uint64_t first = (start + kPage - 1) & ~(kPage - 1);
  const uint64_t last = end & ~(kPage - 1);
  va_ready_ = last > first && kernel_va_.reset(first, last - first);
  return E::Ok;
}

// ---- Channels ----

NvTuringErrno NvTuringUapiClient::channel_alloc(mf::NvMemFifoUapiChannelAlloc& args) {
  Lock lock(lock_);
  if (!usable()) [[unlikely]] return E::Enodev;
  return channel_alloc_locked(args);
}

NvTuringErrno NvTuringUapiClient::channel_alloc_locked(mf::NvMemFifoUapiChannelAlloc& args) {
  // Only copy channels on this path: GR needs the golden context (B8), NVDEC GSP-RM (13).
  uint32_t engines = 0;
  for (const NvTuringRunlistInfo& r : host_.fifo().runlists()) {
    bool copy = false;
    for (uint32_t i = 0; i < r.engine_count; ++i) copy |= r.engine_ids[i].kind == NvTuringEngineKind::Copy;
    if (copy && !r.graphics) engines |= mf::nvmf_uapi_engine_bit(mf::NvMemFifoUapiEngine::Ce);
  }
  mf::NvMemFifoUapiEngine engine = mf::NvMemFifoUapiEngine::Gr;
  const E chosen = mf::nvmf_uapi_channel_engine(mchip_, args.fb_ctxdma_handle, args.tt_ctxdma_handle, engines, &engine);
  if (chosen != E::Ok) [[unlikely]] return chosen;
  client_.channel_created();
  if (!va_ready_ && client_.mode() == mf::NvMemFifoUapiClient::Mode::Legacy) {
    va_ready_ = kernel_va_.reset(kNvTuringLegacyVaStart, kNvTuringLegacyVaEnd - kNvTuringLegacyVaStart);
  }
  uint32_t slot = kNvTuringUapiChannels;
  for (uint32_t i = 0; i < kNvTuringUapiChannels && slot == kNvTuringUapiChannels; ++i) slot = channels_[i].used ? slot : i;
  if (slot == kNvTuringUapiChannels) [[unlikely]] return E::Enospc;
  if (!va_ready_) [[unlikely]] return E::Enomem;
  Channel& c = channels_[slot];
  const Optional<uint64_t> va = kernel_va_.allocate(kNvTuringUserChannelVaBytes, kPage);
  if (!va.has_value()) [[unlikely]] return E::Enomem;
  NvTuringUserChannelRequest request;
  request.space = &space_.value();
  request.va = va.value();
  F made = F::Unsupported;
  for (uint8_t ce = 0; ce < 16 && made == F::Unsupported; ++ce) {
    request.copy_instance = ce;
    made = host_.create_user_channel(request, &c.host);
  }
  if (made != F::Ok) [[unlikely]] {
    (void)kernel_va_.release(va.value());
    c.host = nullptr;
    return made == F::NoRoom ? E::Enospc : from_fifo(made);
  }
  c.va = va.value();
  c.used = true;
  ++c.generation;
  if (c.generation == 0) c.generation = 1;
  // 17.3: the 4 KiB GART notifier buffer, mapped into the channel's VM.
  mf::NvMemFifoUapiBufferLayout layout;
  layout.domains = mf::kNvmfDomainGart;
  layout.size = kNvTuringNotifierBytes;
  layout.align = kPage;
  layout.page_shift = 12;
  layout.kind = kinds::kPitch;
  Object* n = nullptr;
  E e = new_object(layout, true, &n);
  const Optional<uint64_t> nva = e == E::Ok ? kernel_va_.allocate(kNvTuringNotifierBytes, kPage) : Optional<uint64_t>();
  if (e == E::Ok && (!nva.has_value() || !map_object(*n, nva.value()))) [[unlikely]] {
    if (nva.has_value()) (void)kernel_va_.release(nva.value());
    free_object(n);
    e = E::Enomem;
  }
  uint32_t handle = next_handle_;
  while (e == E::Ok && (handle == 0 || handles_.contains(handle))) ++handle;
  if (e == E::Ok && !handles_.put(handle, n)) [[unlikely]] {
    free_object(n);
    e = E::Enomem;
  }
  if (e != E::Ok) [[unlikely]] {
    free_channel(slot, false);
    return e;
  }
  n->handle = handle;
  next_handle_ = handle + 1;
  c.notifier = handle;
  c.notifier_object = n;
  c.notifier_va = n->legacy_va;
  mf::NvMemFifoUapiChannelReply reply;
  reply.channel = c.host->channel.id();
  reply.notifier_handle = handle;
  const E replied = mf::nvmf_uapi_channel_reply(mchip_, reply, &args);
  if (replied != E::Ok) [[unlikely]] {
    free_channel(slot, false);
    return replied;
  }
  return E::Ok;
}

void NvTuringUapiClient::free_channel(uint32_t slot, bool wait) {
  Channel& c = channels_[slot];
  if (!c.used) return;
  if (wait && !c.host->channel.killed() && c.host->channel.last_sequence() != 0) {
    (void)host_.wait(*c.host, c.host->channel.last_sequence(), kNvTuringUapiChannelIdleUs);
  }
  (void)host_.destroy_channel(c.host);
  (void)kernel_va_.release(c.va);
  if (c.notifier_object != nullptr) {
    c.notifier_object->notifier = false;
    free_object(c.notifier_object);
  }
  // A new generation: uses and fences of the old channel in this slot no longer count.
  c.host = nullptr;
  c.va = 0;
  c.notifier = 0;
  c.notifier_object = nullptr;
  c.notifier_va = 0;
  c.used = false;
  c.generation = c.generation + 1 == 0 ? 1 : c.generation + 1;
}

NvTuringErrno NvTuringUapiClient::channel_free(const mf::NvMemFifoUapiChannelFree& args) {
  Lock lock(lock_);
  if (!usable()) [[unlikely]] return E::Enodev;
  const int32_t slot = args.channel < 0 ? -1 : slot_of(static_cast<uint32_t>(args.channel));
  if (slot < 0) [[unlikely]] return E::Enoent;
  free_channel(static_cast<uint32_t>(slot), true);
  retire();
  return E::Ok;
}

// ---- Fences and syncs ----

driver::FenceStatus NvTuringUapiClient::fence_locked(const NvTuringUapiFence& fence) {
  if (fence.channel == kNvTuringUapiNoChannel) return driver::FenceStatus::Done;
  if (fence.channel >= kNvTuringUapiChannels) [[unlikely]] return driver::FenceStatus::Failed;
  const Channel& c = channels_[fence.channel];
  // A channel freed since: CHANNEL_FREE (or the host's stop) waited for its work, or it can no longer run.
  if (!c.used || c.generation != fence.generation) return driver::FenceStatus::Done;
  if (c.host->channel.killed()) return driver::FenceStatus::Failed;
  const Optional<uint32_t> value = c.host->channel.fence_value();
  if (!value.has_value()) [[unlikely]] return driver::FenceStatus::Failed;
  return passed(value.value(), fence.sequence) ? driver::FenceStatus::Done : driver::FenceStatus::TimedOut;
}

driver::FenceStatus NvTuringUapiClient::fence_status(const NvTuringUapiFence& fence) {
  Lock lock(lock_);
  if (lost_) return fence.channel == kNvTuringUapiNoChannel ? driver::FenceStatus::Done : driver::FenceStatus::Failed;
  return fence_locked(fence);
}

driver::FenceStatus NvTuringUapiClient::wait_fence(const NvTuringUapiFence& fence, uint64_t timeout_us) {
  Lock lock(lock_);
  driver::ITimeSource& time = *host_.time();
  const uint64_t start = time.now_us();
  uint64_t poll = kPollUs;
  for (;;) {
    if (lost_) return fence.channel == kNvTuringUapiNoChannel ? driver::FenceStatus::Done : driver::FenceStatus::Failed;
    const driver::FenceStatus s = fence_locked(fence);
    if (s != driver::FenceStatus::TimedOut) return s;
    if (time.now_us() - start >= timeout_us) return driver::FenceStatus::TimedOut;
    lock.unlock();
    time.delay_us(poll);
    poll = poll * 2 > kPollMaxUs ? kPollMaxUs : poll * 2;
    lock.relock();
  }
}

NvTuringErrno NvTuringUapiClient::check_syncs(ArrayView<const mf::NvMemFifoUapiSync> syncs, INvTuringUapiSyncs* table) {
  for (const mf::NvMemFifoUapiSync& s : syncs) {
    mf::NvMemFifoSyncType type = mf::NvMemFifoSyncType::Binary;
    const E e = mf::nvmf_uapi_check_sync(s, &type);
    if (e != E::Ok) [[unlikely]] return e;
    if (table == nullptr || !table->exists(s.handle)) [[unlikely]] return E::Enoent;
  }
  return E::Ok;
}

NvTuringErrno NvTuringUapiClient::wait_syncs(ArrayView<const mf::NvMemFifoUapiSync> syncs, INvTuringUapiSyncs* table) {
  for (const mf::NvMemFifoUapiSync& s : syncs) {
    mf::NvMemFifoSyncType type = mf::NvMemFifoSyncType::Binary;
    (void)mf::nvmf_uapi_check_sync(s, &type);
    const E e = table->wait(type, s.handle, s.timeline_value);
    if (e != E::Ok) [[unlikely]] return e;
  }
  return E::Ok;
}

void NvTuringUapiClient::signal_syncs(ArrayView<const mf::NvMemFifoUapiSync> syncs, INvTuringUapiSyncs* table, const NvTuringUapiFence& fence) {
  for (const mf::NvMemFifoUapiSync& s : syncs) {
    mf::NvMemFifoSyncType type = mf::NvMemFifoSyncType::Binary;
    (void)mf::nvmf_uapi_check_sync(s, &type);
    table->signal(type, s.handle, s.timeline_value, fence);
  }
}

// ---- VM_BIND, EXEC, GEM_PUSHBUF ----

NvTuringErrno NvTuringUapiClient::vm_bind(const mf::NvMemFifoUapiVmBind& args, ArrayView<const mf::NvMemFifoUapiVmBindOp> ops,
                                          ArrayView<const mf::NvMemFifoUapiSync> waits, ArrayView<const mf::NvMemFifoUapiSync> signals,
                                          INvTuringUapiSyncs* syncs) {
  Lock lock(lock_);
  if (!usable()) [[unlikely]] return E::Enodev;
  const E header = mf::nvmf_uapi_check_vm_bind(client_, args);
  if (header != E::Ok) [[unlikely]] return header;
  if (ops.size() != args.op_count || waits.size() != args.wait_count || signals.size() != args.sig_count) [[unlikely]] return E::Einval;
  for (const mf::NvMemFifoUapiVmBindOp& op : ops) {
    const E e = vm_.value().check(op);
    if (e != E::Ok) [[unlikely]] return e;
  }
  if (const E e = check_syncs(waits, syncs); e != E::Ok) [[unlikely]] return e;
  if (const E e = check_syncs(signals, syncs); e != E::Ok) [[unlikely]] return e;
  // RUN_ASYNC: the operations run here once the waits are met; the signals get a fence that is already done.
  if (!waits.empty()) {
    lock.unlock();
    const E waited = wait_syncs(waits, syncs);
    lock.relock();
    if (waited != E::Ok) [[unlikely]] return waited;
    if (!usable()) [[unlikely]] return E::Enodev;
  }
  const E ran = vm_.value().run(ops);
  if (vm_.value().changed()) {
    // 9.5: unmaps need the global acknowledgement; one invalidation covers every operation of the call.
    const M invalidated = host_.invalidate(space_.value(), NvTuringTlbReason::Unmap);
    vm_.value().reset_changed();
    if (invalidated != M::Ok && ran == E::Ok) [[unlikely]] return E::Enodev;
  }
  retire();
  if (ran == E::Ok) signal_syncs(signals, syncs, NvTuringUapiFence{});
  return ran;
}

NvTuringErrno NvTuringUapiClient::exec(const mf::NvMemFifoUapiExec& args, ArrayView<const mf::NvMemFifoUapiExecPush> pushes,
                                       ArrayView<const mf::NvMemFifoUapiSync> waits, ArrayView<const mf::NvMemFifoUapiSync> signals,
                                       INvTuringUapiSyncs* syncs, NvTuringUapiFence* fence) {
  Lock lock(lock_);
  if (!usable()) [[unlikely]] return E::Enodev;
  const int32_t slot = slot_of(args.channel);
  const mf::NvMemFifoUapiChannelState state = slot < 0 ? mf::NvMemFifoUapiChannelState::Unknown
                                              : channels_[slot].host->channel.killed() ? mf::NvMemFifoUapiChannelState::Killed
                                                                                       : mf::NvMemFifoUapiChannelState::Alive;
  List<mf::NvMemFifoGpEntry> entries(allocator_);
  if (!entries.resize(mf::NvMemFifoUapiGpBuilder::worst_case(pushes.size()))) [[unlikely]] return E::Enomem;
  uint64_t count = 0;
  const E built = mf::nvmf_uapi_exec(mchip_, client_, state, args, pushes, entries.view(), &count);
  if (built != E::Ok) [[unlikely]] return built;
  if (waits.size() != args.wait_count || signals.size() != args.sig_count) [[unlikely]] return E::Einval;
  if (const E e = check_syncs(waits, syncs); e != E::Ok) [[unlikely]] return e;
  if (const E e = check_syncs(signals, syncs); e != E::Ok) [[unlikely]] return e;
  const uint32_t generation = channels_[slot].generation;
  if (!waits.empty()) {
    lock.unlock();
    const E waited = wait_syncs(waits, syncs);
    lock.relock();
    if (waited != E::Ok) [[unlikely]] return waited;
    // The channel may have been freed or killed while this thread waited.
    if (!usable() || !channels_[slot].used || channels_[slot].generation != generation) [[unlikely]] return E::Enoent;
    if (channels_[slot].host->channel.killed()) [[unlikely]] return E::Enodev;
  }
  if (count == 0) {
    // No pushes: the signals still get a fence that is done once the channel's earlier work is.
    NvTuringUapiFence done{static_cast<uint32_t>(slot), generation, channels_[slot].host->channel.last_sequence()};
    if (done.sequence == 0) done = NvTuringUapiFence{};
    signal_syncs(signals, syncs, done);
    if (fence != nullptr) *fence = done;
    return E::Ok;
  }
  uint32_t sequence = 0;
  const F submitted = host_.submit_entries(*channels_[slot].host, ArrayView<const mf::NvMemFifoGpEntry>(entries.view().first(count)), &sequence);
  if (submitted != F::Ok) [[unlikely]] return from_fifo(submitted);
  const NvTuringUapiFence done{static_cast<uint32_t>(slot), generation, sequence};
  signal_syncs(signals, syncs, done);
  if (fence != nullptr) *fence = done;
  return E::Ok;
}

NvTuringErrno NvTuringUapiClient::gem_pushbuf(mf::NvMemFifoUapiGemPushbuf& args, ArrayView<mf::NvMemFifoUapiPushbufBo> bos,
                                              ArrayView<const mf::NvMemFifoUapiPushbufReloc> relocs,
                                              ArrayView<const mf::NvMemFifoUapiPushbufPush> pushes, NvTuringUapiFence* fence) {
  Lock lock(lock_);
  presumed_updated_ = 0;
  if (!usable()) [[unlikely]] return E::Enodev;
  retire();
  List<mf::NvMemFifoUapiPlacement> placements(allocator_);
  if (!placements.resize(bos.size())) [[unlikely]] return E::Enomem;
  mf::NvMemFifoUapiPushbuf pushbuf(mchip_, pushbuf_buffers_, placements.view());
  const E checked = pushbuf.check(client_, args, ArrayView<const mf::NvMemFifoUapiPushbufBo>(bos.data(), bos.size()), relocs, pushes);
  if (checked != E::Ok) [[unlikely]] return checked;
  const int32_t slot = slot_of(args.channel);
  if (slot < 0) [[unlikely]] return E::Enoent;
  Channel& c = channels_[slot];
  if (c.host->channel.killed()) [[unlikely]] return E::Enodev;
  const E placed = pushbuf.place_and_relocate(bos, relocs);
  presumed_updated_ = pushbuf.presumed_updated();
  if (placed != E::Ok) [[unlikely]] return placed;
  List<mf::NvMemFifoGpEntry> entries(allocator_);
  if (!entries.resize(mf::NvMemFifoUapiGpBuilder::worst_case(pushes.size()))) [[unlikely]] return E::Enomem;
  uint64_t count = 0;
  const E built = pushbuf.gp_entries(pushes, entries.view(), &count);
  if (built != E::Ok) [[unlikely]] return built;
  uint32_t sequence = c.host->channel.last_sequence();
  if (count != 0) {
    const F submitted = host_.submit_entries(*c.host, ArrayView<const mf::NvMemFifoGpEntry>(entries.view().first(count)), &sequence);
    if (submitted != F::Ok) [[unlikely]] return from_fifo(submitted);
  }
  // Every buffer of the submission is in use until its fence: written ones for any CPU access, read ones for CPU writes (17.3).
  for (const mf::NvMemFifoUapiPushbufBo& bo : bos) {
    Object* o = by_handle(bo.handle);
    if (o == nullptr || sequence == 0) continue;
    Use& u = o->uses[slot];
    if (u.generation != c.generation) u = Use{};
    u.generation = c.generation;
    if (bo.write_domains != 0) {
      u.write = sequence;
      u.has_write = true;
    } else {
      u.read = sequence;
      u.has_read = true;
    }
  }
  const NvTuringUapiFence done = sequence == 0 ? NvTuringUapiFence{} : NvTuringUapiFence{static_cast<uint32_t>(slot), c.generation, sequence};
  if (fence != nullptr) *fence = done;
  const bool sync = mf::nvmf_uapi_pushbuf_sync(args);
  const uint64_t total = device_.vram_for_buffers(), used = device_.vram_in_use();
  mf::nvmf_uapi_pushbuf_reply(mchip_, 0, 0, total > used ? total - used : 0, info_.gart_bytes, &args);
  if (!sync || done.channel == kNvTuringUapiNoChannel) return E::Ok;
  // SYNC: wait for the fence before returning (the lock is let go while polling).
  driver::ITimeSource& time = *host_.time();
  const uint64_t start = time.now_us();
  uint64_t poll = kPollUs;
  for (;;) {
    const driver::FenceStatus s = lost_ ? driver::FenceStatus::Failed : fence_locked(done);
    if (s == driver::FenceStatus::Done) return E::Ok;
    if (s == driver::FenceStatus::Failed) [[unlikely]] return E::Enodev;
    if (time.now_us() - start >= kNvTuringUapiCpuPrepWaitUs) [[unlikely]] return E::Ebusy;
    lock.unlock();
    time.delay_us(poll);
    poll = poll * 2 > kPollMaxUs ? kPollMaxUs : poll * 2;
    lock.relock();
  }
}

// ---- The ioctl entry ----

NvTuringErrno NvTuringUapiClient::ioctl(uint32_t code, ByteView args, INvTuringUserMemory& user, INvTuringUapiSyncs* syncs) {
  const mf::NvMemFifoIoctlInfo* info = nullptr;
  const E decoded = mf::nvmf_ioctl_decode(code, &info);
  if (decoded != E::Ok) [[unlikely]] return decoded;
  if (args.size() != info->size) [[unlikely]] return E::Einval;
  return dispatch(info->number, args, user, syncs);
}

NvTuringErrno NvTuringUapiClient::vm_bind_from_user(ByteView args, INvTuringUserMemory& user, INvTuringUapiSyncs* syncs) {
  mf::NvMemFifoUapiVmBind a;
  if (const E e = load(args, &a); e != E::Ok) [[unlikely]] return e;
  if (a.op_count > kMaxBindOps) [[unlikely]] return E::Enomem;
  if (a.wait_count > kNvTuringUapiMaxSyncs || a.sig_count > kNvTuringUapiMaxSyncs) [[unlikely]] return E::Einval;
  List<mf::NvMemFifoUapiVmBindOp> ops(allocator_);
  List<mf::NvMemFifoUapiSync> waits(allocator_), signals(allocator_);
  if (const E e = copy_array(user, a.op_ptr, a.op_count, &ops); e != E::Ok) [[unlikely]] return e;
  if (const E e = copy_array(user, a.wait_ptr, a.wait_count, &waits); e != E::Ok) [[unlikely]] return e;
  if (const E e = copy_array(user, a.sig_ptr, a.sig_count, &signals); e != E::Ok) [[unlikely]] return e;
  return vm_bind(a, ArrayView<const mf::NvMemFifoUapiVmBindOp>(ops.view()), ArrayView<const mf::NvMemFifoUapiSync>(waits.view()),
                 ArrayView<const mf::NvMemFifoUapiSync>(signals.view()), syncs);
}

NvTuringErrno NvTuringUapiClient::exec_from_user(ByteView args, INvTuringUserMemory& user, INvTuringUapiSyncs* syncs) {
  mf::NvMemFifoUapiExec a;
  if (const E e = load(args, &a); e != E::Ok) [[unlikely]] return e;
  if (a.wait_count > kNvTuringUapiMaxSyncs || a.sig_count > kNvTuringUapiMaxSyncs) [[unlikely]] return E::Einval;
  // More pushes than EXEC_PUSH_MAX are not copied: nvmf_uapi_exec refuses them in the document's order (after the channel checks).
  const uint64_t pushes = a.push_count > mf::nvmf_uapi_exec_push_max(mchip_) ? 0 : a.push_count;
  List<mf::NvMemFifoUapiExecPush> push(allocator_);
  List<mf::NvMemFifoUapiSync> waits(allocator_), signals(allocator_);
  if (const E e = copy_array(user, a.push_ptr, pushes, &push); e != E::Ok) [[unlikely]] return e;
  if (const E e = copy_array(user, a.wait_ptr, a.wait_count, &waits); e != E::Ok) [[unlikely]] return e;
  if (const E e = copy_array(user, a.sig_ptr, a.sig_count, &signals); e != E::Ok) [[unlikely]] return e;
  return exec(a, ArrayView<const mf::NvMemFifoUapiExecPush>(push.view()), ArrayView<const mf::NvMemFifoUapiSync>(waits.view()),
              ArrayView<const mf::NvMemFifoUapiSync>(signals.view()), syncs);
}

NvTuringErrno NvTuringUapiClient::pushbuf_from_user(ByteView args, INvTuringUserMemory& user) {
  mf::NvMemFifoUapiGemPushbuf request;
  if (const E e = load(args, &request); e != E::Ok) [[unlikely]] return e;
  // The limits first, so that the copies below are bounded (check() tests them again with the lists).
  if (request.nr_buffers > mf::kNvmfPushbufMaxBuffers || request.nr_relocs > mf::kNvmfPushbufMaxRelocs ||
      request.nr_push > mf::kNvmfPushbufMaxPush) [[unlikely]] {
    return E::Einval;
  }
  List<mf::NvMemFifoUapiPushbufBo> bos(allocator_);
  List<mf::NvMemFifoUapiPushbufReloc> relocs(allocator_);
  List<mf::NvMemFifoUapiPushbufPush> pushes(allocator_);
  if (const E e = copy_array(user, request.buffers, request.nr_buffers, &bos); e != E::Ok) [[unlikely]] return e;
  if (const E e = copy_array(user, request.relocs, request.nr_relocs, &relocs); e != E::Ok) [[unlikely]] return e;
  if (const E e = copy_array(user, request.push, request.nr_push, &pushes); e != E::Ok) [[unlikely]] return e;
  const E e = gem_pushbuf(request, bos.view(), ArrayView<const mf::NvMemFifoUapiPushbufReloc>(relocs.view()),
                          ArrayView<const mf::NvMemFifoUapiPushbufPush>(pushes.view()));
  // The presumed placements go back whenever one changed, also when a later step failed.
  const ByteView bo_bytes = array_bytes(bos);
  if (presumed_updated_ != 0 && !user.copy_out(request.buffers, ConstByteView(bo_bytes.data(), bo_bytes.size()))) [[unlikely]] return E::Efault;
  if (e != E::Ok) return e;
  return store(request, args);
}

NvTuringErrno NvTuringUapiClient::dispatch(I number, ByteView args, INvTuringUserMemory& user, INvTuringUapiSyncs* syncs) {
  E e = E::Ok;
  switch (number) {
    case I::GetParam: {
      mf::NvMemFifoUapiGetParam a;
      if ((e = load(args, &a)) != E::Ok || (e = getparam(a)) != E::Ok) return e;
      return store(a, args);
    }
    case I::ChannelAlloc: {
      mf::NvMemFifoUapiChannelAlloc a;
      if ((e = load(args, &a)) != E::Ok || (e = channel_alloc(a)) != E::Ok) return e;
      return store(a, args);
    }
    case I::ChannelFree: {
      mf::NvMemFifoUapiChannelFree a;
      if ((e = load(args, &a)) != E::Ok) return e;
      return channel_free(a);
    }
    case I::GemNew: {
      mf::NvMemFifoUapiGemNew a;
      if ((e = load(args, &a)) != E::Ok || (e = gem_new(a)) != E::Ok) return e;
      return store(a, args);
    }
    case I::GemInfo: {
      mf::NvMemFifoUapiGemInfo a;
      if ((e = load(args, &a)) != E::Ok || (e = gem_info(a)) != E::Ok) return e;
      return store(a, args);
    }
    case I::GemCpuPrep: {
      mf::NvMemFifoUapiCpuPrep a;
      if ((e = load(args, &a)) != E::Ok) return e;
      return gem_cpu_prep(a);
    }
    case I::GemCpuFini: {
      mf::NvMemFifoUapiCpuFini a;
      if ((e = load(args, &a)) != E::Ok) return e;
      return gem_cpu_fini(a);
    }
    case I::GemPushbuf: return pushbuf_from_user(args, user);
    case I::VmInit: {
      mf::NvMemFifoUapiVmInit a;
      if ((e = load(args, &a)) != E::Ok) return e;
      return vm_init(a);
    }
    case I::VmBind: return vm_bind_from_user(args, user, syncs);
    case I::Exec: return exec_from_user(args, user, syncs);
    // Shared virtual memory needs the CPU page-table mirroring the kernel's memory manager does not have (status file, Open gaps).
    case I::SvmInit:
    case I::SvmBind: return E::Enosys;
    // 17.5: the values come from GSP-RM or the GR firmware; neither runs graphics on this path (status file B8).
    case I::GetZcullInfo: return E::Enodev;
    case I::SetParam:
    case I::GrObjAlloc:
    case I::NotifierObjAlloc:
    case I::GpuObjFree:
    case I::Nvif: return E::Einval;
  }
  return E::Einval;
}

}  // namespace hardware::nv_turing
