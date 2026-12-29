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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Abi16.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Timer.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::nv_nv30 {

namespace mf = nv_memfifo;
using I = mf::NvMemFifoIoctl;
using E = Nv30Errno;

namespace {

constexpr uint32_t kIoctlTypeDrm = 'd';
constexpr uint32_t kNone = ~0u;
constexpr uint32_t kGraph1540 = 0x001540;   // section 17: GRAPH_UNITS is the 0x001540 value

// The rows of the ioctls MemoryAndFifo's table leaves without a structure (section 17).
struct Deprecated {
  I number;
  mf::NvMemFifoIoctlDirection direction;
  uint16_t size;
};
constexpr Deprecated kDeprecated[] = {
    {I::GrObjAlloc, mf::NvMemFifoIoctlDirection::Write, sizeof(Nv30Abi16GrobjAlloc)},
    {I::NotifierObjAlloc, mf::NvMemFifoIoctlDirection::ReadWrite, sizeof(mf::NvMemFifoUapiNotifierObjAlloc)},
    {I::GpuObjFree, mf::NvMemFifoIoctlDirection::Write, sizeof(Nv30Abi16GpuobjFree)},
};

constexpr uint32_t code_of(mf::NvMemFifoIoctlDirection direction, uint32_t size, I number) {
  return (static_cast<uint32_t>(direction) << 30) | (size << 16) | (kIoctlTypeDrm << 8) | (mf::kNvmfDrmCommandBase + static_cast<uint32_t>(number));
}

E from_status(Nv30Status status) {
  switch (status) {
    case Nv30Status::Ok: return E::Ok;
    case Nv30Status::OutOfMemory: return E::Enomem;
    case Nv30Status::NoDevice: return E::Enodev;
    case Nv30Status::Timeout:
    case Nv30Status::Busy: return E::Ebusy;
    case Nv30Status::Unsupported:
    case Nv30Status::BadArgument: return E::Einval;
  }
  return E::Einval;
}

uint8_t nv30_domains(uint32_t gem_domains) {
  uint8_t d = 0;
  if ((gem_domains & mf::kNvmfDomainVram) != 0) d |= kNv30DomainVram;
  // CPU memory is system memory the GPU reaches through the GART.
  if ((gem_domains & (mf::kNvmfDomainGart | mf::kNvmfDomainCpu)) != 0) d |= kNv30DomainGart;
  return d;
}

uint32_t gem_domain(uint8_t domain) { return domain == kNv30DomainVram ? mf::kNvmfDomainVram : mf::kNvmfDomainGart; }

// The bytes of a list of uAPI structures, for copying them from and to user memory. Safe: the structures are plain data whose every byte
// pattern is valid (integers only), bytes may alias any object, and a byte has no alignment to keep.
template <class T>
ByteView array_bytes(List<T>& list) {
  return ByteView(reinterpret_cast<uint8_t*>(list.view().data()), list.count() * sizeof(T));
}

// The GEM handle of an mmap offset: handle << 32 (buffers are at most 4 GiB).
constexpr uint64_t map_handle_of(uint32_t handle) { return uint64_t{handle} << 32; }

// The device's values for GETPARAM.
class Params final : public mf::INvMemFifoUapiDevice {
 public:
  explicit Params(Nv30Device& device) : device_(device) {}
  uint16_t pci_vendor() const override { return 0x10de; }
  uint16_t pci_device() const override { return device_.config().pci_device; }
  mf::NvMemFifoBusType bus_type() const override {
    if (device_.agp()) return mf::NvMemFifoBusType::Agp;
    return device_.config().pcie ? mf::NvMemFifoBusType::Pcie : mf::NvMemFifoBusType::Pci;
  }
  uint64_t vram_for_buffers() const override { return device_.buffers()->vram_bytes(); }
  uint64_t gart_for_buffers() const override { return device_.gart()->aperture_bytes(); }
  uint64_t bar1_bytes() const override { return device_.config().bar1_bytes; }
  uint64_t vram_in_use() const override { return device_.buffers()->vram_used(); }
  uint64_t gpu_time_ns() override {
    const Optional<uint64_t> t = nv30_timer_read(*device_.config().bar0);
    return t.has_value() ? t.value() : 0;
  }
  Optional<uint64_t> graph_units() override { return uint64_t{device_.config().bar0->read32(kGraph1540)}; }

 private:
  Nv30Device& device_;
};

}  // namespace

Nv30Errno nv30_errno(mf::NvMemFifoErrno error) { return static_cast<E>(static_cast<int32_t>(error)); }

uint32_t nv30_abi16_code(I ioctl) {
  for (const Deprecated& d : kDeprecated) {
    if (d.number == ioctl) return code_of(d.direction, d.size, d.number);
  }
  const mf::NvMemFifoIoctlInfo* info = mf::nvmf_ioctl_info(static_cast<uint32_t>(ioctl));
  return info != nullptr && info->offered ? mf::nvmf_ioctl_code(*info) : 0;
}

Nv30Errno nv30_abi16_decode(uint32_t code, I* ioctl, uint32_t* size) {
  for (const Deprecated& d : kDeprecated) {
    if (code_of(d.direction, d.size, d.number) == code) {
      *ioctl = d.number;
      *size = d.size;
      return E::Ok;
    }
  }
  const mf::NvMemFifoIoctlInfo* info = nullptr;
  const mf::NvMemFifoErrno e = mf::nvmf_ioctl_decode(code, &info);
  if (e != mf::NvMemFifoErrno::Ok) [[unlikely]] return nv30_errno(e);
  *ioctl = info->number;
  *size = info->size;
  return E::Ok;
}

// The GEM layer below NvMemFifoUapiPushbuf: this client's handles over the buffer manager. A buffer placed for the submission is pinned
// until the submission ends (so that placing a later buffer cannot evict it); a push buffer may only be placed in the GART.
class Nv30Abi16Client::Buffers final : public mf::INvMemFifoUapiPushbufBuffers {
 public:
  // `pinned` must have room reserved for one entry per buffer of the submission.
  Buffers(Nv30Abi16Client& client, Nv30BufferManager& manager, List<Nv30Buffer*>& pinned) : client_(client), manager_(manager), pinned_(pinned) {}

  Optional<mf::NvMemFifoUapiPushbufBuffer> lookup(uint32_t handle) override {
    const Gem* g = client_.find(handle);
    if (g == nullptr) return {};
    return mf::NvMemFifoUapiPushbufBuffer{g->buffer->bytes(), g->layout.domains};
  }

  mf::NvMemFifoErrno place(uint32_t handle, uint32_t domains, mf::NvMemFifoUapiPlacement* out) override {
    Gem* g = client_.find(handle);
    if (g == nullptr) [[unlikely]] return mf::NvMemFifoErrno::Enoent;
    uint8_t want = nv30_domains(domains & (mf::kNvmfDomainVram | mf::kNvmfDomainGart));
    if (g->push) want &= kNv30DomainGart;   // CALL targets are offsets in the ring's GART DMA object
    if (want == 0) [[unlikely]] return mf::NvMemFifoErrno::Einval;
    Nv30Buffer* b = g->buffer;
    if ((b->domain() & want) == 0 && g->uses != 0) {
      // It must move and earlier submissions still use it where it is: wait for them first.
      const E waited = client_.wait_gem(handle, false);
      if (waited != E::Ok) [[unlikely]] return mf::NvMemFifoErrno::Ebusy;
    }
    const Nv30Status s = manager_.place(b, want);
    if (s != Nv30Status::Ok) [[unlikely]] {
      return s == Nv30Status::OutOfMemory ? mf::NvMemFifoErrno::Enomem
             : s == Nv30Status::NoDevice  ? mf::NvMemFifoErrno::Enodev
             : s == Nv30Status::BadArgument ? mf::NvMemFifoErrno::Einval
                                            : mf::NvMemFifoErrno::Ebusy;
    }
    if (!pinned_.push_back(b)) [[unlikely]] return mf::NvMemFifoErrno::Enomem;
    manager_.pin(b);
    *out = mf::NvMemFifoUapiPlacement{gem_domain(b->domain()), b->offset()};
    return mf::NvMemFifoErrno::Ok;
  }

  ByteView cpu_view(uint32_t handle) override {
    Gem* g = client_.find(handle);
    return g == nullptr ? ByteView() : manager_.cpu_view(g->buffer);
  }

  // The pins of the placement step; the submission's own (in-flight) pins are taken separately.
  void unpin_all() {
    for (Nv30Buffer* b : pinned_) manager_.unpin(b);
    pinned_.clear();
  }

 private:
  Nv30Abi16Client& client_;
  Nv30BufferManager& manager_;
  List<Nv30Buffer*>& pinned_;
};

Nv30Abi16Client::Nv30Abi16Client(Nv30Device& device, allocators::IAllocator& allocator)
    : device_(device), allocator_(allocator), client_(mf::NvMemFifoChip{}), gems_(allocator) {
  if (device_.fifo() != nullptr) {
    chip_ = device_.fifo()->fifo_chip();
    client_ = mf::NvMemFifoUapiClient(chip_);
  }
}

Nv30Abi16Client::~Nv30Abi16Client() {
  kernel::ScopedMutex guard(device_.lock());
  for (UniquePointer<Channel>& c : channels_) {
    if (c) {
      close_channel(*c);
      c.reset();
    }
  }
  Nv30BufferManager* manager = device_.kept_buffers();   // also while suspended: the buffers are freed from their pages
  for (auto& entry : gems_) {
    Gem& g = entry.value;
    if (manager == nullptr) continue;   // the device stopped: the manager dropped every buffer already
    while (g.uses != 0) {
      manager->unpin(g.buffer);
      --g.uses;
    }
    if (g.notifier) manager->unpin(g.buffer);
    (void)manager->destroy(g.buffer);
  }
  gems_.clear();
}

bool Nv30Abi16Client::live() const {
  Nv30Device& d = device_;
  return d.running() && d.buffers() != nullptr && d.fifo() != nullptr && d.objects() != nullptr && d.gart() != nullptr;
}

Nv30Abi16Client::Gem* Nv30Abi16Client::find(uint32_t handle) {
  Gem* g = gems_.find(handle);
  return g == nullptr || g->closed ? nullptr : g;
}

Nv30Abi16Client::Channel* Nv30Abi16Client::channel(int64_t id) {
  if (id < 0 || id >= kNv30Channels) [[unlikely]] return nullptr;
  return channels_[id].get();
}

uint32_t Nv30Abi16Client::channels() const {
  uint32_t n = 0;
  for (const UniquePointer<Channel>& c : channels_) n += c ? 1 : 0;
  return n;
}

uint64_t Nv30Abi16Client::in_flight() const {
  uint64_t n = 0;
  for (const UniquePointer<Channel>& c : channels_) n += c ? c->in_flight.count() : 0;
  return n;
}

// ---- Fences ----

void Nv30Abi16Client::retire(Channel& c, bool all) {
  Nv30BufferManager* manager = device_.buffers();
  for (uint64_t i = 0; i < c.in_flight.count();) {
    const InFlight f = c.in_flight[i];
    if (!all && !c.ring.fence_done(f.sequence)) {
      ++i;
      continue;
    }
    (void)c.in_flight.remove_at(i);
    Gem* g = gems_.find(f.handle);
    if (g == nullptr) continue;
    if (manager != nullptr) manager->unpin(g->buffer);
    if (g->uses != 0) --g->uses;
    if (g->closed && g->uses == 0) free_buffer(f.handle);
  }
}

void Nv30Abi16Client::retire() {
  for (UniquePointer<Channel>& c : channels_) {
    if (c) retire(*c, false);
  }
}

Nv30Errno Nv30Abi16Client::wait_gem(uint32_t handle, bool no_wait) {
  for (UniquePointer<Channel>& c : channels_) {
    if (!c) continue;
    // The latest submission of this channel that uses the buffer.
    bool used = false;
    uint32_t latest = 0;
    for (const InFlight& f : c->in_flight) {
      if (f.handle != handle) continue;
      if (!used || static_cast<int32_t>(f.sequence - latest) > 0) latest = f.sequence;
      used = true;
    }
    if (!used || c->ring.fence_done(latest)) continue;
    if (no_wait) return E::Ebusy;
    const Nv30Status s = c->ring.wait(latest, kNv30CpuPrepWaitUs);
    if (s != Nv30Status::Ok) [[unlikely]] return s == Nv30Status::NoDevice ? E::Enodev : E::Ebusy;
  }
  retire();
  return E::Ok;
}

// ---- Buffers ----

Nv30Errno Nv30Abi16Client::new_buffer(const Nv30BufferDesc& desc, const mf::NvMemFifoUapiBufferLayout& layout, bool notifier,
                                      uint32_t* handle) {
  if (next_handle_ == 0 || next_handle_ == kNone) [[unlikely]] return E::Enomem;   // every handle was given out once
  Nv30Buffer* b = nullptr;
  const Nv30Status s = device_.buffers()->create(desc, &b);
  if (s != Nv30Status::Ok) [[unlikely]] return from_status(s);
  Gem g;
  g.buffer = b;
  g.layout = layout;
  g.notifier = notifier;
  if (!gems_.put(next_handle_, g)) [[unlikely]] {
    (void)device_.buffers()->destroy(b);
    return E::Enomem;
  }
  if (notifier) device_.buffers()->pin(b);
  *handle = next_handle_++;
  client_.buffer_created();
  return E::Ok;
}

void Nv30Abi16Client::free_buffer(uint32_t handle) {
  Gem* g = gems_.find(handle);
  if (g == nullptr) return;
  Nv30BufferManager* manager = device_.kept_buffers();
  if (manager != nullptr) {
    if (g->notifier) manager->unpin(g->buffer);
    (void)manager->destroy(g->buffer);
  }
  (void)gems_.remove(handle);
}

Nv30Errno Nv30Abi16Client::gem_new(mf::NvMemFifoUapiGemNew& args) {
  kernel::ScopedMutex guard(device_.lock());
  if (!live()) [[unlikely]] return E::Enodev;
  retire();
  mf::NvMemFifoUapiBufferLayout layout;
  const Nv30Chip& chip = device_.chip();
  const mf::NvMemFifoErrno checked = mf::nvmf_uapi_gem_new(chip_, args, 0, chip.zcomp_base != 0, &layout);
  if (checked != mf::NvMemFifoErrno::Ok) [[unlikely]] return nv30_errno(checked);
  if (layout.size > (uint64_t{1} << 32)) [[unlikely]] return E::Einval;   // the DMA objects reach 4 GiB
  Nv30BufferDesc desc;
  desc.bytes = layout.size;
  desc.domains = nv30_domains(layout.domains);
  desc.preferred = (desc.domains & kNv30DomainVram) != 0 ? kNv30DomainVram : kNv30DomainGart;
  desc.alignment = layout.align;
  desc.mappable = (layout.domains & mf::kNvmfDomainMappable) != 0;
  // Section 17: the tile pitch (tile_mode) and the zeta/bpp flags take effect while the buffer is in VRAM.
  if ((desc.domains & kNv30DomainVram) != 0 && layout.tile_mode != 0) {
    desc.tile_pitch = layout.tile_mode;
    desc.zeta = (layout.legacy_tiling & 0x4) != 0;
    desc.bpp32 = (layout.legacy_tiling & 0x2) != 0;
    desc.compress = desc.zeta && chip.zcomp_base != 0;
  }
  uint32_t handle = 0;
  const E e = new_buffer(desc, layout, false, &handle);
  if (e != E::Ok) [[unlikely]] return e;
  const Gem* g = gems_.find(handle);
  mf::nvmf_uapi_gem_info(chip_, handle, gem_domain(g->buffer->domain()), layout, g->buffer->offset(), map_handle_of(handle), &args.info);
  return E::Ok;
}

Nv30Errno Nv30Abi16Client::gem_info(mf::NvMemFifoUapiGemInfo& args) {
  kernel::ScopedMutex guard(device_.lock());
  if (!live()) [[unlikely]] return E::Enodev;
  const Gem* g = find(args.handle);
  if (g == nullptr) [[unlikely]] return E::Enoent;
  const Nv30Buffer& b = *g->buffer;
  // A buffer evicted to its system pages has no GPU address until a submission places it again: offset 0, domain GART (where it goes).
  const uint64_t offset = b.domain() == kNv30DomainSystem ? 0 : b.offset();
  mf::nvmf_uapi_gem_info(chip_, args.handle, gem_domain(b.domain()), g->layout, offset, map_handle_of(args.handle), &args);
  return E::Ok;
}

Nv30Errno Nv30Abi16Client::gem_cpu_prep(const mf::NvMemFifoUapiCpuPrep& args) {
  kernel::ScopedMutex guard(device_.lock());
  if (!live()) [[unlikely]] return E::Enodev;
  retire();
  Gem* g = find(args.handle);
  if (g == nullptr) [[unlikely]] return E::Enoent;
  const mf::NvMemFifoUapiCpuWait wait = mf::nvmf_uapi_cpu_prep(args);
  // Every GPU use counts, whether the CPU reads or writes: the submissions do not say which buffers the GPU writes.
  E e = wait_gem(args.handle, wait.no_wait);
  if (e != E::Ok) return e;
  Nv30BufferManager& manager = *device_.buffers();
  g = find(args.handle);
  if (g == nullptr) [[unlikely]] return E::Enoent;
  if (manager.busy(g->buffer)) {
    // A move of the kernel's own (a placement or an eviction) is still copying it.
    if (wait.no_wait) return E::Ebusy;
    const Nv30Status s = manager.wait(g->buffer);
    if (s != Nv30Status::Ok) [[unlikely]] return from_status(s);
  }
  manager.sync_for_cpu(g->buffer);
  return E::Ok;
}

Nv30Errno Nv30Abi16Client::gem_cpu_fini(const mf::NvMemFifoUapiCpuFini& args) {
  kernel::ScopedMutex guard(device_.lock());
  if (!live()) [[unlikely]] return E::Enodev;
  Gem* g = find(args.handle);
  if (g == nullptr) [[unlikely]] return E::Enoent;
  device_.buffers()->sync_for_device(g->buffer);
  return E::Ok;
}

Nv30Errno Nv30Abi16Client::gem_close(uint32_t handle) {
  kernel::ScopedMutex guard(device_.lock());
  Gem* g = find(handle);
  if (g == nullptr || g->notifier) [[unlikely]] return E::Enoent;   // a notifier belongs to its channel
  if (!live()) {
    free_buffer(handle);   // suspended: nothing on the GPU uses it any more (lose_gart)
    return E::Ok;
  }
  retire();
  g = find(handle);
  if (g == nullptr) [[unlikely]] return E::Enoent;
  if (g->uses != 0) {
    g->closed = true;   // freed by retire() once its last submission is done
    return E::Ok;
  }
  free_buffer(handle);
  return E::Ok;
}

Optional<Nv30MapTarget> Nv30Abi16Client::map_target(uint64_t map_handle) {
  kernel::ScopedMutex guard(device_.lock());
  if (!live() || (map_handle & 0xffffffffu) != 0) [[unlikely]] return {};
  const uint32_t handle = static_cast<uint32_t>(map_handle >> 32);
  Gem* g = find(handle);
  if (g == nullptr) [[unlikely]] return {};
  Nv30MapTarget t;
  t.handle = handle;
  t.bytes = g->buffer->bytes();
  if (g->buffer->domain() == kNv30DomainVram) {
    t.vram = true;
    t.vram_offset = g->buffer->offset();
  } else {
    t.pages = device_.buffers()->cpu_view(g->buffer);
    if (t.pages.empty()) [[unlikely]] return {};
  }
  return t;
}

// ---- GETPARAM ----

Nv30Errno Nv30Abi16Client::getparam(mf::NvMemFifoUapiGetParam& args) {
  kernel::ScopedMutex guard(device_.lock());
  if (!live()) [[unlikely]] return E::Enodev;
  if (args.param == mf::kNvmfParamHasPageflip) {
    // Page flips are the display's (Nv30Display::queue_flip through the kernel channel): 1 once the board has a display.
    args.value = device_.display() != nullptr ? 1 : 0;
    return E::Ok;
  }
  Params params(device_);
  uint64_t value = 0;
  const mf::NvMemFifoErrno e = mf::nvmf_uapi_getparam(chip_, params, args.param, &value);
  if (e != mf::NvMemFifoErrno::Ok) [[unlikely]] return nv30_errno(e);
  args.value = value;
  return E::Ok;
}

// ---- Channels ----

void Nv30Abi16Client::close_channel(Channel& c) {
  Nv30Objects* objects = device_.objects();
  Nv30Mpeg* mpeg = device_.mpeg();
  Nv30Fifo* fifo = device_.fifo();
  // Let the GPU finish what was submitted (bounded), so that no object or buffer is freed while it is still read.
  if (c.ring.is_open()) (void)c.ring.wait(c.ring.last_sequence());
  retire(c, true);
  if (objects != nullptr) {
    for (const Object& o : c.objects) {
      (void)objects->unbind(c.id, o.handle);
      (void)objects->destroy(o.instance, o.bytes);
    }
  }
  c.objects.clear();
  c.ring.close();
  if (mpeg != nullptr) {
    if (c.mpeg_claimed) mpeg->release(c.id);
    if (c.mpeg_context != 0 && fifo != nullptr) (void)mpeg->destroy_context(c.id, c.mpeg_context, *fifo);
  }
  c.mpeg_claimed = false;
  c.mpeg_context = 0;
  if (c.push_mapped && device_.gart() != nullptr) (void)device_.gart()->unmap(c.push_gart);
  c.push_mapped = false;
  c.push.release();
  if (c.notifier_handle != 0) free_buffer(c.notifier_handle);
  c.notifier_handle = 0;
  device_.free_channel_id(c.id);
}

Nv30Errno Nv30Abi16Client::channel_alloc(mf::NvMemFifoUapiChannelAlloc& args) {
  kernel::ScopedMutex guard(device_.lock());
  if (!live()) [[unlikely]] return E::Enodev;
  retire();
  mf::NvMemFifoUapiEngine engine = mf::NvMemFifoUapiEngine::Gr;
  const mf::NvMemFifoErrno checked =
      mf::nvmf_uapi_channel_engine(chip_, args.fb_ctxdma_handle, args.tt_ctxdma_handle, mf::nvmf_uapi_engine_bit(engine), &engine);
  if (checked != mf::NvMemFifoErrno::Ok) [[unlikely]] return nv30_errno(checked);
  const uint32_t fb = args.fb_ctxdma_handle, tt = args.tt_ctxdma_handle;
  if (fb == 0 || tt == 0 || fb == kNone || tt == kNone || fb == tt) [[unlikely]] return E::Einval;

  const Optional<uint32_t> id = device_.allocate_channel_id();
  if (!id.has_value()) [[unlikely]] return E::Enospc;
  UniquePointer<Channel> made = UniquePointer<Channel>::make(allocator_, allocator_);
  if (!made) [[unlikely]] {
    device_.free_channel_id(id.value());
    return E::Enomem;
  }
  Channel& c = *made;
  c.id = id.value();
  Nv30Gart& gart = *device_.gart();
  E e = E::Ok;
  if (!c.push.allocate(allocator_, kNv30PushBytes, kNv30PageBytes, driver::DmaZone::Below4G)) [[unlikely]] e = E::Enomem;
  if (e == E::Ok) {
    uint64_t pages[kNv30PushBytes / kNv30PageBytes];
    for (uint64_t i = 0; i < kNv30PushBytes / kNv30PageBytes; ++i) pages[i] = c.push.bus() + i * kNv30PageBytes;
    c.push.view().fill(0);
    c.push.clean();
    const Optional<uint64_t> at = gart.map(ArrayView<const uint64_t>(pages));
    if (!at.has_value()) [[unlikely]] {
      e = E::Enomem;
    } else {
      c.push_gart = at.value();
      c.push_mapped = true;
    }
  }
  if (e == E::Ok) {
    Nv30ChannelSetup setup;
    setup.chip = &device_.chip();
    setup.bar0 = device_.config().bar0;
    setup.time = device_.config().time;
    setup.fifo = device_.fifo();
    setup.objects = device_.objects();
    setup.software = device_.software();
    setup.gart = &gart;
    setup.graph = device_.graph();
    setup.channel = c.id;
    setup.push = nv30_push_words(c.push);
    setup.push_offset = c.push_gart;
    setup.push_in_gart = true;
    setup.vram_bytes = device_.memory().vram_bytes;
    setup.vram_handle = fb;
    setup.gart_handle = tt;
    setup.kernel_objects = false;
    setup.clean_push = kNv30CleanPush;
    setup.big_endian = device_.config().host_big_endian;
    const Nv30Status s = c.ring.open(setup);
    if (s != Nv30Status::Ok) [[unlikely]] e = from_status(s);
  }
  if (e == E::Ok) {
    // Section 17: a one-page GART buffer for notifiers; NOTIFIEROBJ_ALLOC carves it up. Pinned, so its GART offset never changes.
    mf::NvMemFifoUapiBufferLayout layout;
    layout.domains = mf::kNvmfDomainGart;
    layout.size = kNv30NotifierBytes;
    layout.align = kNv30PageBytes;
    Nv30BufferDesc desc;
    desc.bytes = kNv30NotifierBytes;
    desc.domains = kNv30DomainGart;
    desc.preferred = kNv30DomainGart;
    e = new_buffer(desc, layout, true, &c.notifier_handle);
    if (e == E::Ok) {
      const Gem* g = gems_.find(c.notifier_handle);
      c.notifier_gart = g->buffer->offset();
    }
  }
  if (e != E::Ok) [[unlikely]] {
    close_channel(c);
    return e;
  }
  mf::NvMemFifoUapiChannelReply reply;
  reply.channel = c.id;
  reply.ring_domain = mf::kNvmfDomainGart;
  reply.notifier_handle = c.notifier_handle;
  const mf::NvMemFifoErrno replied = mf::nvmf_uapi_channel_reply(chip_, reply, &args);
  if (replied != mf::NvMemFifoErrno::Ok) [[unlikely]] {
    close_channel(c);
    return nv30_errno(replied);
  }
  client_.channel_created();
  channels_[c.id] = static_cast<UniquePointer<Channel>&&>(made);
  return E::Ok;
}

Nv30Errno Nv30Abi16Client::channel_free(const mf::NvMemFifoUapiChannelFree& args) {
  kernel::ScopedMutex guard(device_.lock());
  Channel* c = channel(args.channel);
  if (c == nullptr) [[unlikely]] return E::Enoent;
  close_channel(*c);
  channels_[args.channel].reset();
  return E::Ok;
}

// ---- Objects ----

bool Nv30Abi16Client::class_allowed(uint32_t cls) const {
  // Section 11, "PGRAPH object classes".
  constexpr uint16_t kCommon[] = {0x0012, 0x0019, 0x0030, 0x0039, 0x0043, 0x0044, 0x004a, 0x0062, 0x0072, 0x0089, 0x008a, 0x009f};
  constexpr uint16_t kRankine[] = {0x0362, 0x0389, 0x038a, 0x039e, 0x0597};
  constexpr uint16_t kCurie[] = {0x3062, 0x3089, 0x309e};
  for (const uint16_t c : kCommon) {
    if (c == cls) return true;
  }
  const Nv30Chip& chip = device_.chip();
  if (cls == chip.row.class_3d) return true;
  if (chip.rankine) {
    for (const uint16_t c : kRankine) {
      if (c == cls) return true;
    }
  } else {
    for (const uint16_t c : kCurie) {
      if (c == cls) return true;
    }
  }
  return false;
}

Nv30Errno Nv30Abi16Client::bind_object(Channel& c, uint32_t handle, Nv30Engine engine, uint32_t instance, uint32_t bytes, bool mpeg,
                                       uint32_t notifier_offset, uint32_t notifier_size) {
  Nv30Objects& objects = *device_.objects();
  Object o;
  o.handle = handle;
  o.instance = instance;
  o.bytes = bytes;
  o.mpeg = mpeg;
  o.notifier_offset = notifier_offset;
  o.notifier_size = notifier_size;
  if (!c.objects.push_back(o)) [[unlikely]] {
    (void)objects.destroy(instance, bytes);
    return E::Enomem;
  }
  const mf::NvMemFifoRamhtStatus s = objects.bind(c.id, handle, engine, instance);
  if (s != mf::NvMemFifoRamhtStatus::Ok) [[unlikely]] {
    (void)c.objects.remove_at(c.objects.count() - 1);
    (void)objects.destroy(instance, bytes);
    return s == mf::NvMemFifoRamhtStatus::Exists ? E::Eexist : s == mf::NvMemFifoRamhtStatus::Full ? E::Enospc : E::Einval;
  }
  return E::Ok;
}

Nv30Errno Nv30Abi16Client::grobj_alloc(const Nv30Abi16GrobjAlloc& args) {
  kernel::ScopedMutex guard(device_.lock());
  if (!live()) [[unlikely]] return E::Enodev;
  Channel* c = channel(args.channel);
  if (c == nullptr) [[unlikely]] return E::Enoent;
  if (args.handle == kNone || args.handle == 0) [[unlikely]] return E::Einval;
  const uint32_t cls = static_cast<uint32_t>(args.grclass);
  for (const Object& o : c->objects) {
    if (o.handle == args.handle) [[unlikely]] return E::Eexist;
  }
  Nv30Objects& objects = *device_.objects();
  if (cls == kNv30MpegClass) {
    Nv30Mpeg* mpeg = device_.mpeg();
    if (mpeg == nullptr) [[unlikely]] return E::Einval;   // a chip without PMPEG (NV30, NV35), or the engine did not start
    // Section 13: the NV31/NV40 engine belongs to one channel at a time; the NV44 engine has a context per channel.
    if (!c->mpeg_claimed && c->mpeg_context == 0) {
      const Nv30Status claimed = mpeg->claim(c->id);
      if (claimed == Nv30Status::Ok) {
        c->mpeg_claimed = true;
      } else if (claimed == Nv30Status::Unsupported) {
        const Nv30Status made = mpeg->create_context(c->id, *device_.fifo(), &c->mpeg_context);
        if (made != Nv30Status::Ok) [[unlikely]] return from_status(made);
      } else {
        return from_status(claimed);
      }
    }
    const Optional<uint32_t> instance = objects.create_mpeg();
    if (!instance.has_value()) [[unlikely]] return E::Enomem;
    return bind_object(*c, args.handle, Nv30Engine::Mpeg, instance.value(), 16, true, 0, 0);
  }
  if (!class_allowed(cls)) [[unlikely]] return E::Einval;
  const Optional<uint32_t> instance = objects.create_graphics(cls, device_.config().host_big_endian);
  if (!instance.has_value()) [[unlikely]] return E::Enomem;
  const uint32_t bytes = device_.chip().rankine ? kNv30RankineObjectBytes : kNv30CurieObjectBytes;
  return bind_object(*c, args.handle, Nv30Engine::Graphics, instance.value(), bytes, false, 0, 0);
}

Optional<uint32_t> Nv30Abi16Client::carve_notifier(Channel& c, uint32_t size) const {
  // First fit over the free gaps between the ranges in use, 16-byte aligned.
  const uint32_t rounded = (size + kNv30NotifierAlign - 1) & ~(kNv30NotifierAlign - 1);
  uint32_t at = 0;
  for (;;) {
    bool moved = false;
    for (const Object& o : c.objects) {
      if (o.notifier_size == 0) continue;
      const uint32_t end = o.notifier_offset + ((o.notifier_size + kNv30NotifierAlign - 1) & ~(kNv30NotifierAlign - 1));
      if (at < end && o.notifier_offset < at + rounded) {
        at = end;
        moved = true;
      }
    }
    if (rounded > kNv30NotifierBytes || at > kNv30NotifierBytes - rounded) return {};
    if (!moved) return at;
  }
}

Nv30Errno Nv30Abi16Client::notifierobj_alloc(mf::NvMemFifoUapiNotifierObjAlloc& args) {
  kernel::ScopedMutex guard(device_.lock());
  if (!live()) [[unlikely]] return E::Enodev;
  Channel* c = channel(args.channel);
  if (c == nullptr) [[unlikely]] return E::Enoent;
  if (args.handle == kNone || args.handle == 0 || args.size == 0) [[unlikely]] return E::Einval;
  for (const Object& o : c->objects) {
    if (o.handle == args.handle) [[unlikely]] return E::Eexist;
  }
  const Optional<uint32_t> offset = carve_notifier(*c, args.size);
  if (!offset.has_value()) [[unlikely]] return E::Enomem;
  // A DMA object (class 0x3d, read-write) over that range of the notifier buffer, through the GART.
  const Optional<uint32_t> instance = device_.gart()->create_dma_object(*device_.objects(), mf::kNvmfDmaInMemory,
                                                                        mf::NvMemFifoDmaAccess::ReadWrite, c->notifier_gart + offset.value(),
                                                                        args.size);
  if (!instance.has_value()) [[unlikely]] return E::Enomem;
  const E e = bind_object(*c, args.handle, Nv30Engine::Graphics, instance.value(), 16, false, offset.value(), args.size);
  if (e != E::Ok) [[unlikely]] return e;
  args.offset = offset.value();
  return E::Ok;
}

Nv30Errno Nv30Abi16Client::gpuobj_free(const Nv30Abi16GpuobjFree& args) {
  kernel::ScopedMutex guard(device_.lock());
  if (!live()) [[unlikely]] return E::Enodev;
  Channel* c = channel(args.channel);
  if (c == nullptr) [[unlikely]] return E::Enoent;
  for (uint64_t i = 0; i < c->objects.count(); ++i) {
    const Object o = c->objects[i];
    if (o.handle != args.handle) continue;
    // Methods already queued may still name the object: let them run first (bounded).
    (void)c->ring.wait(c->ring.last_sequence());
    (void)device_.objects()->unbind(c->id, o.handle);
    (void)device_.objects()->destroy(o.instance, o.bytes);
    (void)c->objects.remove_at(i);
    return E::Ok;
  }
  return E::Enoent;
}

// ---- GEM_PUSHBUF ----

Nv30Errno Nv30Abi16Client::gem_pushbuf(mf::NvMemFifoUapiGemPushbuf& args, ArrayView<mf::NvMemFifoUapiPushbufBo> bos,
                                       ArrayView<const mf::NvMemFifoUapiPushbufReloc> relocs,
                                       ArrayView<const mf::NvMemFifoUapiPushbufPush> pushes) {
  kernel::ScopedMutex guard(device_.lock());
  presumed_updated_ = 0;
  if (!live()) [[unlikely]] return E::Enodev;
  Channel* c = channel(args.channel);
  if (c == nullptr) [[unlikely]] return E::Enoent;
  retire();
  Nv30BufferManager& manager = *device_.buffers();

  List<mf::NvMemFifoUapiPlacement> placements(allocator_);
  if (!placements.resize(bos.size())) [[unlikely]] return E::Enomem;
  List<Nv30Buffer*> pinned(allocator_);
  if (!pinned.reserve(bos.size())) [[unlikely]] return E::Enomem;
  Buffers buffers(*this, manager, pinned);
  mf::NvMemFifoUapiPushbuf pushbuf(chip_, buffers, placements.view());
  const mf::NvMemFifoErrno checked = pushbuf.check(client_, args, ArrayView<const mf::NvMemFifoUapiPushbufBo>(bos.data(), bos.size()), relocs,
                                                   pushes);
  if (checked != mf::NvMemFifoErrno::Ok) [[unlikely]] return nv30_errno(checked);

  // Room for every entry the submission adds to the in-flight list, before anything is placed or written.
  if (!c->in_flight.reserve(c->in_flight.count() + bos.size())) [[unlikely]] return E::Enomem;
  for (const mf::NvMemFifoUapiPushbufBo& bo : bos) {
    Gem* g = find(bo.handle);
    if (g != nullptr) g->push = false;
  }
  for (const mf::NvMemFifoUapiPushbufPush& p : pushes) {
    Gem* g = find(bos[p.bo_index].handle);
    if (g != nullptr) g->push = true;
  }
  const mf::NvMemFifoErrno placed = pushbuf.place_and_relocate(bos, relocs);
  presumed_updated_ = pushbuf.presumed_updated();
  if (placed != mf::NvMemFifoErrno::Ok) [[unlikely]] {
    buffers.unpin_all();
    return nv30_errno(placed);
  }
  // The CPU wrote relocations into system pages: make them visible to the GPU.
  for (const mf::NvMemFifoUapiPushbufBo& bo : bos) {
    Gem* g = find(bo.handle);
    if (g != nullptr && pushbuf.relocations_applied() != 0) manager.sync_for_device(g->buffer);
  }

  // Every push reachable by a CALL before anything is written.
  for (const mf::NvMemFifoUapiPushbufPush& p : pushes) {
    const uint64_t base = placements[p.bo_index].offset;
    if (base > ~uint64_t{0} - p.offset || !c->ring.call_reachable(base + p.offset, p.length & ~mf::kNvmfPushNoPrefetch)) [[unlikely]] {
      buffers.unpin_all();
      return E::Einval;
    }
  }
  // One reservation: a CALL and a NOP per push, then the fence (SET_REFERENCE: a header and its value). With the room taken and every
  // range checked, the writes below cannot fail.
  const uint32_t words = static_cast<uint32_t>(pushes.size()) * 2 + 2;
  Nv30Status s = c->ring.reserve_words(words);
  if (s != Nv30Status::Ok) [[unlikely]] {
    buffers.unpin_all();
    return from_status(s);
  }
  for (const mf::NvMemFifoUapiPushbufPush& p : pushes) {
    if (s == Nv30Status::Ok) s = c->ring.call(placements[p.bo_index].offset + p.offset, p.length & ~mf::kNvmfPushNoPrefetch);
  }
  uint32_t sequence = 0;
  if (s == Nv30Status::Ok) s = c->ring.fence(&sequence);
  if (s != Nv30Status::Ok) [[unlikely]] {
    buffers.unpin_all();
    return from_status(s);
  }
  // Each buffer stays pinned until the fence passes.
  for (const mf::NvMemFifoUapiPushbufBo& bo : bos) {
    Gem* g = find(bo.handle);
    if (g == nullptr) continue;
    g->push = false;
    manager.pin(g->buffer);
    ++g->uses;
    (void)c->in_flight.push_back(InFlight{bo.handle, sequence});
  }
  buffers.unpin_all();
  if (mf::nvmf_uapi_pushbuf_sync(args)) {
    s = c->ring.wait(sequence);
    if (s != Nv30Status::Ok) [[unlikely]] return from_status(s);
    retire(*c, false);
  }
  mf::nvmf_uapi_pushbuf_reply(chip_, c->ring.push_offset(), c->ring.ring()->current(), manager.vram_available(), manager.gart_available(),
                              &args);
  return E::Ok;
}

// ---- ioctl ----

Nv30Errno Nv30Abi16Client::pushbuf_from_user(ByteView args, INv30UserMemory& user) {
  mf::NvMemFifoUapiGemPushbuf request;
  if (!mf::nvmf_uapi_load(ConstByteView(args.data(), args.size()), &request)) [[unlikely]] return E::Einval;
  // The limits first, so that the copies below are bounded (check() tests them again with the lists).
  if (request.nr_buffers > mf::kNvmfPushbufMaxBuffers || request.nr_relocs > mf::kNvmfPushbufMaxRelocs ||
      request.nr_push > mf::kNvmfPushbufMaxPush) [[unlikely]]
    return E::Einval;
  List<mf::NvMemFifoUapiPushbufBo> bos(allocator_);
  List<mf::NvMemFifoUapiPushbufReloc> relocs(allocator_);
  List<mf::NvMemFifoUapiPushbufPush> pushes(allocator_);
  if (!bos.resize(request.nr_buffers) || !relocs.resize(request.nr_relocs) || !pushes.resize(request.nr_push)) [[unlikely]] return E::Enomem;
  const ByteView bo_bytes = array_bytes(bos);
  const ByteView reloc_bytes = array_bytes(relocs);
  const ByteView push_bytes = array_bytes(pushes);
  if ((!bo_bytes.empty() && !user.copy_in(request.buffers, bo_bytes)) || (!reloc_bytes.empty() && !user.copy_in(request.relocs, reloc_bytes)) ||
      (!push_bytes.empty() && !user.copy_in(request.push, push_bytes))) [[unlikely]]
    return E::Efault;
  const E e = gem_pushbuf(request, bos.view(), ArrayView<const mf::NvMemFifoUapiPushbufReloc>(relocs.view()),
                          ArrayView<const mf::NvMemFifoUapiPushbufPush>(pushes.view()));
  // The presumed placements go back whenever one changed, also when a later step failed (user space then knows where the buffers are).
  if (presumed_updated_ != 0 && !user.copy_out(request.buffers, ConstByteView(bo_bytes.data(), bo_bytes.size()))) [[unlikely]] return E::Efault;
  if (e != E::Ok) return e;
  if (!mf::nvmf_uapi_store(request, args)) [[unlikely]] return E::Einval;
  return E::Ok;
}

template <class T>
static Nv30Errno load(ByteView args, T* out) {
  return mf::nvmf_uapi_load(ConstByteView(args.data(), args.size()), out) ? E::Ok : E::Einval;
}
template <class T>
static Nv30Errno store(const T& value, ByteView args) {
  return mf::nvmf_uapi_store(value, args) ? E::Ok : E::Einval;
}

Nv30Errno Nv30Abi16Client::ioctl(uint32_t code, ByteView args, INv30UserMemory& user) {
  I number = I::GetParam;
  uint32_t size = 0;
  const E decoded = nv30_abi16_decode(code, &number, &size);
  if (decoded != E::Ok) [[unlikely]] return decoded;
  if (args.size() != size) [[unlikely]] return E::Einval;
  return dispatch(number, args, user);
}

Nv30Errno Nv30Abi16Client::dispatch(I number, ByteView args, INv30UserMemory& user) {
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
    case I::GrObjAlloc: {
      Nv30Abi16GrobjAlloc a;
      if ((e = load(args, &a)) != E::Ok) return e;
      return grobj_alloc(a);
    }
    case I::NotifierObjAlloc: {
      mf::NvMemFifoUapiNotifierObjAlloc a;
      if ((e = load(args, &a)) != E::Ok || (e = notifierobj_alloc(a)) != E::Ok) return e;
      return store(a, args);
    }
    case I::GpuObjFree: {
      Nv30Abi16GpuobjFree a;
      if ((e = load(args, &a)) != E::Ok) return e;
      return gpuobj_free(a);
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
    // The NV50+ interface (address spaces, EXEC, SVM, zcull): not on these chips.
    case I::VmInit:
    case I::VmBind:
    case I::Exec:
    case I::SvmInit:
    case I::SvmBind:
    case I::GetZcullInfo: return E::Enosys;
    case I::SetParam:
    case I::Nvif: return E::Einval;
  }
  return E::Einval;
}

}  // namespace hardware::nv_nv30
