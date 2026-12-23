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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Gem.hpp"

namespace hardware::intel_gen3 {

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t kForeverUs = ~uint64_t{0};
constexpr uint32_t kMaxExecObjects = 4096;   // keeps the per-call arrays small; the reference's limit is the size of its arrays
constexpr uint32_t kSwizzleUnknownCode = 5;

bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }
bool range_overflows(uint64_t offset, uint64_t size, uint64_t total) { return offset > total || size > total - offset; }

uint32_t swizzle_code(Swizzle s) { return static_cast<uint32_t>(s); }
// IoctlSemantics 1.10: 9_17 is reported as 9, 9_10_17 as 9_10 (bit 17 is the kernel's), unknown as none.
uint32_t reported_code(Swizzle s) {
  if (s == Swizzle::Bit9_17) return swizzle_code(Swizzle::Bit9);
  if (s == Swizzle::Bit9_10_17) return swizzle_code(Swizzle::Bit9_10);
  return swizzle_code(reported_swizzle(s));
}

GemStatus from_status(Status s) {
  switch (s) {
    case Status::Ok: return GemStatus::Ok;
    case Status::OutOfMemory: return GemStatus::NoMemory;
    case Status::NoSpace: return GemStatus::NoSpace;
    case Status::BadArgument: return GemStatus::Invalid;
    case Status::Timeout:
    case Status::NotReady:
    case Status::Busy: return GemStatus::Again;
    default: return GemStatus::Io;
  }
}

}  // namespace

const char* gem_status_name(GemStatus status) {
  switch (status) {
    case GemStatus::Ok: return "ok";
    case GemStatus::Perm: return "EPERM";
    case GemStatus::NoEntry: return "ENOENT";
    case GemStatus::Io: return "EIO";
    case GemStatus::NoDeviceAddress: return "ENXIO";
    case GemStatus::TooBig: return "E2BIG";
    case GemStatus::Again: return "EAGAIN";
    case GemStatus::NoMemory: return "ENOMEM";
    case GemStatus::Fault: return "EFAULT";
    case GemStatus::Busy: return "EBUSY";
    case GemStatus::NoDevice: return "ENODEV";
    case GemStatus::Invalid: return "EINVAL";
    case GemStatus::NoSpace: return "ENOSPC";
    case GemStatus::Deadlock: return "EDEADLK";
    case GemStatus::Time: return "ETIME";
    case GemStatus::NotSupported: return "EOPNOTSUPP";
  }
  return "?";
}

IntelGen3Gem::IntelGen3Gem(IntelGen3Device& device)
    : device_(device), allocator_(device.allocator()), chip_(device.chip()), objects_(allocator_), handles_(allocator_), fence_pins_(allocator_) {}

IntelGen3Gem::~IntelGen3Gem() {
  kernel::ScopedMutex lock(mutex_);
  if (reserved_low_) device_.set_fence_owner(nullptr);
  for (FencePin& p : fence_pins_) device_.fences().unpin(p.index);
  fence_pins_.clear();
  for (;;) {
    ObjectCursor c;
    if (!objects_.first(&c)) break;
    Object* o = objects_.element(c);
    o->pins = 0;
    destroy(*o);
  }
}

bool IntelGen3Gem::initialize() {
  kernel::ScopedMutex lock(mutex_);
  if (reserved_low_) return true;
  device_.set_fence_owner(this);
  // Everything below 256 KiB that the device left free (page 0 and the firmware's framebuffer are already its own).
  for (uint64_t a = kPage; a < gem::kLowReserve; a += kPage) (void)device_.reserve_ggtt(a, kPage);
  reserved_low_ = true;
  return true;
}

IntelGen3Gem::Object* IntelGen3Gem::lookup(uint32_t handle) {
  if (handle == 0 || handle > handles_.count()) return nullptr;
  return handles_[handle - 1];
}

bool IntelGen3Gem::idle_seqno(uint32_t seqno) {
  if (device_.passed(seqno)) return true;
  // An abandoned request (hang recovery) or a lost device never completes: what it used is idle.
  const Status s = device_.wait(seqno, 0);
  return s == Status::Ok || s == Status::Invalid || s == Status::Dead;
}

bool IntelGen3Gem::object_idle(Object& o, bool writes_only) {
  if (o.writing && idle_seqno(o.write_seqno)) o.writing = false;
  if (o.reading && idle_seqno(o.read_seqno)) o.reading = false;
  return writes_only ? !o.writing : !o.reading && !o.writing;
}

GemStatus IntelGen3Gem::wait_object(Object& o, bool writes_only, uint64_t timeout_us) {
  if (object_idle(o, writes_only)) return GemStatus::Ok;
  const uint32_t seqno = writes_only ? o.write_seqno : o.read_seqno;   // (every use sets read_seqno, so it covers the writes)
  const Status s = device_.wait(seqno, timeout_us);
  if (s == Status::Ok || s == Status::Invalid) {
    o.writing = false;
    if (!writes_only) o.reading = false;
    return GemStatus::Ok;
  }
  if (s == Status::Timeout) return GemStatus::Time;
  return GemStatus::Io;
}

void IntelGen3Gem::retire_fence_pins() {
  for (uint64_t i = 0; i < fence_pins_.count();) {
    if (idle_seqno(fence_pins_[i].seqno)) {
      device_.fences().unpin(fence_pins_[i].index);
      (void)fence_pins_.remove_at(i);
    } else {
      ++i;
    }
  }
}

void IntelGen3Gem::retire() {
  retire_fence_pins();
  for (bool again = true; again;) {
    again = false;
    ObjectCursor c;
    for (bool more = objects_.first(&c); more; more = objects_.next(&c)) {
      Object* o = objects_.element(c);
      if (o->closed && o->pins == 0 && object_idle(*o, false)) {
        destroy(*o);
        again = true;
        break;
      }
    }
  }
}

bool IntelGen3Gem::needs_bit17(const Object& o) const {
  const SwizzleModes s = device_.swizzle();
  return o.tiling != Tiling::None && swizzle_uses_bit17(o.tiling == Tiling::X ? s.x : s.y);
}

uint64_t IntelGen3Gem::fence_bytes_for(const Object& o) const { return fence_region_bytes(chip_, o.size); }

GemStatus IntelGen3Gem::allocate_dma(driver::DmaBuffer& buffer, uint64_t bytes) {
  if (buffer.allocate(allocator_, bytes, kPage, device_.dma_zone())) return GemStatus::Ok;
  // Memory pressure: purge and swap out idle objects, then once more.
  (void)shrink_locked(bytes);
  if (buffer.allocate(allocator_, bytes, kPage, device_.dma_zone())) return GemStatus::Ok;
  return GemStatus::NoMemory;
}

GemStatus IntelGen3Gem::acquire_pages(Object& o) {
  if (o.pages.valid()) return GemStatus::Ok;
  if (o.madv == Madv::Purged) [[unlikely]] return GemStatus::Fault;
  const GemStatus s = allocate_dma(o.pages, o.size);
  if (s != GemStatus::Ok) [[unlikely]] return s;
  if (o.swapped) {
    (void)o.pages.view().copy_from(o.saved.view());
    // 9.5: the pages whose bit 17 differs from the record get the two halves of every 128-byte span swapped.
    if (needs_bit17(o) && o.bit17.count() == (o.size / kPage + 63) / 64) {
      for (uint64_t i = 0; i < o.size / kPage; ++i) {
        const uint64_t bus = o.pages.bus() + i * kPage;
        if (bit17_changed(o.bit17.view(), i, bus)) (void)swap_bit17_halves(o.pages.view().subview(i * kPage, kPage));
      }
    }
    o.saved.clear();
    o.saved.shrink_to_fit();
    o.swapped = false;
  }
  o.pages.clean();   // the zeros (or the restored contents) leave the CPU caches before the GPU reads them
  o.read_domains = gem::kDomainCpu;
  o.write_domain = 0;
  return GemStatus::Ok;
}

void IntelGen3Gem::release_pages(Object& o, bool keep_contents) {
  if (!o.pages.valid()) return;
  if (keep_contents) {
    o.pages.invalidate();
    if (!o.saved.resize(o.size)) [[unlikely]] return;   // nothing given back: the pages stay
    (void)o.saved.view().copy_from(ConstByteView(o.pages.view()));
    if (needs_bit17(o)) {
      const uint64_t pages = o.size / kPage;
      List<uint64_t> buses(allocator_);
      if (!buses.resize(pages) || !o.bit17.resize((pages + 63) / 64)) [[unlikely]] {
        o.saved.clear();
        o.saved.shrink_to_fit();
        return;
      }
      for (uint64_t i = 0; i < pages; ++i) buses[i] = o.pages.bus() + i * kPage;
      (void)record_bit17(buses.view(), o.bit17.view());
    }
    o.swapped = true;
  }
  o.pages.release();
}

GemStatus IntelGen3Gem::unbind_object(Object& o) {
  if (!o.bound) return GemStatus::Ok;
  const GemStatus w = wait_object(o, false, kForeverUs);
  if (w != GemStatus::Ok) [[unlikely]] return w;
  retire_fence_pins();   // (the object is idle: its fence is no longer pinned by a request)
  device_.fences().release(o.id);
  (void)device_.unbind(o.ggtt, o.bound_bytes);
  device_.release_ggtt(o.ggtt);
  o.bound = false;
  o.ggtt = o.bound_bytes = 0;
  return GemStatus::Ok;
}

bool IntelGen3Gem::evict_one(bool mappable) {
  Object* victim = nullptr;
  ObjectCursor c;
  for (bool more = objects_.first(&c); more; more = objects_.next(&c)) {
    Object* o = objects_.element(c);
    if (!o->bound || o->pins != 0 || (mappable && !o->bound_mappable) || !object_idle(*o, false)) continue;
    if (!victim || o->used < victim->used) victim = o;
  }
  return victim && unbind_object(*victim) == GemStatus::Ok;
}

GemStatus IntelGen3Gem::bind_object(Object& o, uint64_t bytes, uint64_t alignment, bool mappable) {
  Optional<uint64_t> address = device_.allocate_ggtt(bytes, alignment, mappable);
  while (!address.has_value()) {
    if (!evict_one(mappable)) [[unlikely]] return GemStatus::NoSpace;
    address = device_.allocate_ggtt(bytes, alignment, mappable);
  }
  const Status s = device_.bind_buffer(o.pages, address.value());
  if (s != Status::Ok) [[unlikely]] {
    (void)device_.unbind(address.value(), bytes);
    device_.release_ggtt(address.value());
    return from_status(s);
  }
  o.bound = true;
  o.ggtt = address.value();
  o.bound_bytes = bytes;
  o.bound_mappable = o.ggtt + bytes <= device_.memory().mappable_bytes();
  return GemStatus::Ok;
}

GemStatus IntelGen3Gem::place(Object& o, uint64_t alignment, uint64_t pad, bool fence, bool mappable) {
  const bool tiled = o.tiling != Tiling::None;
  // 9.3: a tiled object on Gen2/915/945, and one that gets a fence, is bound with the fence size and alignment, in the mappable part.
  const bool fenced_binding = tiled && (chip_.unfenced_tiled_needs_alignment() || fence);
  uint64_t bytes = o.size, align = kPage;
  if (fenced_binding) {
    bytes = fence_bytes_for(o);
    if (bytes == 0) [[unlikely]] return GemStatus::NoSpace;   // larger than any fence region
    align = bytes;
    mappable = true;
  }
  if (pad > bytes) bytes = pad;
  if (alignment > align) align = alignment;
  if (o.bound && (o.bound_bytes < bytes || (o.ggtt & (align - 1)) != 0 || (mappable && !o.bound_mappable))) {
    const GemStatus s = unbind_object(o);
    if (s != GemStatus::Ok) [[unlikely]] return s;
  }
  if (o.bound) return GemStatus::Ok;
  return bind_object(o, bytes, align, mappable);
}

GemStatus IntelGen3Gem::take_fence(Object& o, List<uint32_t>& taken) {
  if (o.tiling == Tiling::None) return GemStatus::Ok;   // (set_tiling gave up the fence when the object became linear)
  uint32_t value = 0, index = 0;
  if (!fence_encode(chip_, o.ggtt, fence_bytes_for(o), o.tiling, o.stride, &value)) [[unlikely]] return GemStatus::Invalid;
  const Status s = device_.fences().acquire(o.id, value, &index);
  if (s == Status::Busy) [[unlikely]] return GemStatus::Deadlock;
  if (s != Status::Ok) [[unlikely]] return GemStatus::Io;
  device_.fences().pin(index);
  device_.fences().touch(o.id);
  if (!taken.push_back(index)) [[unlikely]] {
    device_.fences().unpin(index);
    return GemStatus::NoMemory;
  }
  return GemStatus::Ok;
}

void IntelGen3Gem::destroy(Object& o) {
  (void)unbind_object(o);
  release_pages(o, false);
  if (o.handle != 0 && o.handle <= handles_.count() && handles_[o.handle - 1] == &o) handles_[o.handle - 1] = nullptr;
  (void)objects_.erase(&o);
}

uint64_t IntelGen3Gem::shrink(uint64_t wanted_bytes) {
  kernel::ScopedMutex lock(mutex_);
  return shrink_locked(wanted_bytes);
}

uint64_t IntelGen3Gem::shrink_locked(uint64_t wanted_bytes) {
  uint64_t freed = 0;
  for (uint32_t pass = 0; pass < 2 && freed < wanted_bytes; ++pass) {
    ObjectCursor c;
    for (bool more = objects_.first(&c); more && freed < wanted_bytes; more = objects_.next(&c)) {
      Object& o = *objects_.element(c);
      if (!o.pages.valid() || o.pins != 0 || o.closed || !object_idle(o, false)) continue;
      const bool purge = o.madv == Madv::DontNeed;
      if ((pass == 0) != purge) continue;   // the first pass purges, the second saves the contents
      if (unbind_object(o) != GemStatus::Ok) continue;
      const uint64_t bytes = o.pages.size();
      release_pages(o, !purge);
      if (o.pages.valid()) continue;   // the copy could not be made
      if (purge) o.madv = Madv::Purged;
      freed += bytes;
    }
  }
  return freed;
}

// ---- The services of section 17 ----

GemStatus IntelGen3Gem::get_param(uint32_t param, int32_t* value) {
  kernel::ScopedMutex lock(mutex_);
  *value = 0;
  switch (param) {
    case 1: case 2: case 3: case 14: return GemStatus::NoDevice;   // retired
    case gem::kParamChipsetId: *value = chip_.id.device_id; return GemStatus::Ok;
    case gem::kParamNumFencesAvail: *value = static_cast<int32_t>(device_.fences().count()); return GemStatus::Ok;
    case gem::kParamRevision: *value = device_.device_config().read8(0x08); return GemStatus::Ok;
    // Always 1 in the reference, and true of this interface.
    case 5: case 8: case 9: case 12: case 13: case 15: case 16: case 19: case 21: case 24: case 25: case 26: case 29: case 30: case 43: case 48:
      *value = 1;
      return GemStatus::Ok;
    case 40: *value = 5; return GemStatus::Ok;   // MMAP_GTT_VERSION
    // What Gen2/Gen3 do not have: overlay (the display unit's), BSD/BLT/VEBOX rings, LLC, PPGTT, semaphores, write-through, the command
    // parser, a resource streamer, pooled EUs, a scheduler, context isolation.
    case 7: case 10: case 11: case 17: case 18: case 20: case 22: case 27: case 28: case 31: case 36: case 38: case 39: case 41: case 50:
      return GemStatus::Ok;
    // Interfaces this layer does not offer (an older kernel's answer, so that user mode does not use them): soft pinning (no releasable
    // fixed-address GGTT allocation), sync-file and sync-object fences, error capture of objects, the userptr probe.
    case 37: case 44: case 45: case 49: case 53: case 55: case 56: return GemStatus::Ok;
    case 23: *value = chip_.gen < 6 ? 1 : 0; return GemStatus::Ok;   // HAS_SECURE_BATCHES (the privilege is checked by execbuffer)
    case 35: *value = chip_.has_gdrst() ? 1 : 0; return GemStatus::Ok;   // HAS_GPU_RESET: Gen3 full reset, Gen2 none (15.2)
    case 52: *value = chip_.ggtt_not_coherent() ? 0 : 1; return GemStatus::Ok;   // MMAP_GTT_COHERENT
    case 59: *value = static_cast<int32_t>(GemStatus::Invalid); return GemStatus::Ok;   // HAS_CONTEXT_FREQ_HINT without GuC
    // Zero-valued topology and absent units: ENODEV (1.2). CS timestamps, HuC, perf, OA and PXP do not exist on these chips.
    case 33: case 34: case 42: case 46: case 47: case 51: case 54: case 57: case 58: return GemStatus::NoDevice;
    default: return GemStatus::Invalid;
  }
}

GemStatus IntelGen3Gem::get_aperture(uint64_t* size, uint64_t* available) {
  kernel::ScopedMutex lock(mutex_);
  retire();
  uint64_t unpinned = 0;
  ObjectCursor c;
  for (bool more = objects_.first(&c); more; more = objects_.next(&c)) {
    const Object* o = objects_.element(c);
    if (o->bound && o->pins == 0) unpinned += o->bound_bytes;
  }
  *size = device_.memory().address_space();
  *available = device_.free_ggtt_bytes() + unpinned;
  return GemStatus::Ok;
}

GemStatus IntelGen3Gem::create(uint64_t size, uint32_t* handle) {
  *handle = 0;
  if (size == 0) [[unlikely]] return GemStatus::Invalid;
  if (size > ~uint64_t{0} - (kPage - 1)) [[unlikely]] return GemStatus::TooBig;
  const uint64_t rounded = (size + kPage - 1) & ~(kPage - 1);
  kernel::ScopedMutex lock(mutex_);
  retire();
  if (rounded > device_.memory().address_space()) [[unlikely]] return GemStatus::TooBig;   // could never be bound
  uint64_t slot = handles_.count();
  for (uint64_t i = 0; i < handles_.count(); ++i)
    if (!handles_[i]) {
      slot = i;
      break;
    }
  if (slot == handles_.count() && (slot >= 0xFFFFFFFEu || !handles_.push_back(nullptr))) [[unlikely]] return GemStatus::NoMemory;
  Object* o = objects_.emplace(allocator_);
  if (!o) [[unlikely]] return GemStatus::NoMemory;
  o->handle = static_cast<uint32_t>(slot + 1);
  o->id = ++next_id_ ? next_id_ : ++next_id_;   // (0 is "no owner")
  o->size = rounded;
  handles_[slot] = o;
  *handle = o->handle;
  return GemStatus::Ok;
}

GemStatus IntelGen3Gem::close(uint32_t handle) {
  kernel::ScopedMutex lock(mutex_);
  Object* o = lookup(handle);
  if (!o) [[unlikely]] return GemStatus::NoEntry;
  handles_[handle - 1] = nullptr;
  o->handle = 0;
  o->closed = true;
  retire();
  return GemStatus::Ok;
}

GemStatus IntelGen3Gem::mmap(uint32_t handle, uint64_t offset, uint64_t size, uint64_t flags, ByteView* out) {
  *out = ByteView();
  if ((flags & ~uint64_t{1}) != 0) [[unlikely]] return GemStatus::Invalid;
  if (flags & 1) [[unlikely]] return GemStatus::NoDevice;   // WC: the DMA memory of the driver layer has one caching type
  kernel::ScopedMutex lock(mutex_);
  Object* o = lookup(handle);
  if (!o) [[unlikely]] return GemStatus::NoEntry;
  if (size == 0 || range_overflows(offset, size, o->size)) [[unlikely]] return GemStatus::Invalid;
  const GemStatus s = acquire_pages(*o);
  if (s != GemStatus::Ok) [[unlikely]] return s;
  // (A CPU mapping does not pin the binding. The pages stay while the object is in use; shrink() gives them back only when the object is
  // idle, and the caller must not keep the view across a call that may shrink: the 3D device maps around each use.)
  *out = o->pages.view().subview(offset, size);
  return GemStatus::Ok;
}

GemStatus IntelGen3Gem::mmap_gtt(uint32_t handle, uint64_t* offset) {
  *offset = 0;
  kernel::ScopedMutex lock(mutex_);
  if (!lookup(handle)) [[unlikely]] return GemStatus::NoEntry;
  // 1.4: "type GTT on a part without a mappable aperture: ENODEV". The aperture exists, but this kernel has no way to map it into a
  // process write-combined (the driver layer maps BARs as uncached register spaces only): see the status file.
  return GemStatus::NoDevice;
}

// The pieces of [offset, offset + size) of `o` as they lie in its pages: none crosses a 64-byte boundary, and where 9.5's bit 17 applies the
// piece is moved to the other half of its 128-byte span (user mode swizzles as if bit 17 were 0, the reported mode; where the page's bit
// 17 is set, bit 6 flips once more).
template <typename F>
void IntelGen3Gem::for_each_piece(const Object& o, uint64_t offset, uint64_t size, F&& f) const {
  const bool bit17 = needs_bit17(o);
  for (uint64_t done = 0; done < size;) {
    const uint64_t at = offset + done;
    const uint64_t piece_end = (at | 63) + 1;
    const uint64_t n = piece_end - at < size - done ? piece_end - at : size - done;
    const bool flip = bit17 && ((o.pages.bus() + (at & ~(kPage - 1))) >> 17 & 1) != 0;
    f(flip ? at ^ 64 : at, done, n);
    done += n;
  }
}

void IntelGen3Gem::invalidate_range(Object& o, uint64_t offset, uint64_t size) {
  // Whole 128-byte spans: a piece may live in the other half of its span (bit 17).
  const uint64_t first = offset & ~uint64_t{127};
  uint64_t last = (offset + size + 127) & ~uint64_t{127};
  if (last > o.size) last = o.size;
  driver::dma_invalidate(ConstByteView(o.pages.view().subview(first, last - first)));
}

GemStatus IntelGen3Gem::pread(uint32_t handle, uint64_t offset, ByteView out) {
  if (out.size() == 0) return GemStatus::Ok;
  kernel::ScopedMutex lock(mutex_);
  Object* o = lookup(handle);
  if (!o) [[unlikely]] return GemStatus::NoEntry;
  if (range_overflows(offset, out.size(), o->size)) [[unlikely]] return GemStatus::Invalid;
  GemStatus s = wait_object(*o, true, kForeverUs);
  if (s == GemStatus::Ok) s = acquire_pages(*o);
  if (s != GemStatus::Ok) [[unlikely]] return s;
  invalidate_range(*o, offset, out.size());
  const ByteView pages = o->pages.view();
  for_each_piece(*o, offset, out.size(), [&](uint64_t physical, uint64_t done, uint64_t n) {
    (void)out.subview(done, n).copy_from(ConstByteView(pages.subview(physical, n)));
  });
  return GemStatus::Ok;
}

GemStatus IntelGen3Gem::pwrite(uint32_t handle, uint64_t offset, ConstByteView data) {
  if (data.size() == 0) return GemStatus::Ok;
  kernel::ScopedMutex lock(mutex_);
  Object* o = lookup(handle);
  if (!o) [[unlikely]] return GemStatus::NoEntry;
  if (range_overflows(offset, data.size(), o->size)) [[unlikely]] return GemStatus::Invalid;
  GemStatus s = wait_object(*o, false, kForeverUs);
  if (s == GemStatus::Ok) s = acquire_pages(*o);
  if (s != GemStatus::Ok) [[unlikely]] return s;
  const ByteView pages = o->pages.view();
  for_each_piece(*o, offset, data.size(), [&](uint64_t physical, uint64_t done, uint64_t n) {
    (void)pages.subview(physical, n).copy_from(data.subview(done, n));
  });
  o->pages.clean();   // the GPU sees the new bytes; the object's domains are unchanged
  return GemStatus::Ok;
}

GemStatus IntelGen3Gem::set_domain(uint32_t handle, uint32_t read_domains, uint32_t write_domain) {
  if (((read_domains | write_domain) & gem::kGpuDomains) != 0) [[unlikely]] return GemStatus::Invalid;
  if (write_domain != 0 && write_domain != read_domains) [[unlikely]] return GemStatus::Invalid;
  if (read_domains == 0) return GemStatus::Ok;
  kernel::ScopedMutex lock(mutex_);
  Object* o = lookup(handle);
  if (!o) [[unlikely]] return GemStatus::NoEntry;
  GemStatus s = wait_object(*o, write_domain == 0, kForeverUs);
  if (s == GemStatus::Ok) s = acquire_pages(*o);
  if (s != GemStatus::Ok) [[unlikely]] return s;
  if (o->write_domain == read_domains) return GemStatus::Ok;
  if ((read_domains & gem::kDomainCpu) != 0) {
    if ((o->read_domains & gem::kDomainCpu) == 0) o->pages.invalidate();   // the GPU used it since the CPU last looked
  } else if (o->write_domain == gem::kDomainCpu) {
    o->pages.clean();   // to the GTT or WC domain: the CPU's writes leave its caches
  }
  if (write_domain != 0) {
    o->read_domains = write_domain;
    o->write_domain = write_domain;
  } else {
    o->read_domains |= read_domains;
  }
  return GemStatus::Ok;
}

GemStatus IntelGen3Gem::sw_finish(uint32_t handle) {
  kernel::ScopedMutex lock(mutex_);
  Object* o = lookup(handle);
  if (!o) [[unlikely]] return GemStatus::NoEntry;
  if (o->pages.valid() && o->write_domain == gem::kDomainCpu) o->pages.clean();   // a scanout of the object sees the CPU's writes
  return GemStatus::Ok;
}

GemStatus IntelGen3Gem::set_tiling(uint32_t handle, GemTiling* t) {
  kernel::ScopedMutex lock(mutex_);
  Object* o = lookup(handle);
  if (!o) [[unlikely]] return GemStatus::NoEntry;
  if (t->mode > gem::kTilingY) [[unlikely]] return GemStatus::Invalid;
  Tiling tiling = t->mode == gem::kTilingX ? Tiling::X : t->mode == gem::kTilingY ? Tiling::Y : Tiling::None;
  uint32_t stride = t->stride;
  if (tiling != Tiling::None) {
    const uint32_t width = chip_.gen2() ? 128 : tiling == Tiling::X ? 512 : chip_.y_tile_width();
    if (stride == 0 || stride % width != 0 || stride > 8192 || !power_of_two(stride)) [[unlikely]] return GemStatus::Invalid;
    const SwizzleModes s = device_.swizzle();
    if ((tiling == Tiling::X ? s.x : s.y) == Swizzle::Unknown) tiling = Tiling::None;   // 1.10: turned into linear
  }
  if (tiling == Tiling::None) stride = 0;
  if (tiling != o->tiling || stride != o->stride) {
    // The binding and the fence follow the tiling: wait until the GPU is done, give the fence up, and unbind an object whose binding
    // was or must be a fenced one (size and alignment of 9.3).
    const GemStatus w = wait_object(*o, false, kForeverUs);
    if (w != GemStatus::Ok) [[unlikely]] return w;
    retire_fence_pins();
    device_.fences().release(o->id);
    const bool was_fenced = o->tiling != Tiling::None && chip_.unfenced_tiled_needs_alignment();
    if (o->bound && (was_fenced || tiling != Tiling::None)) {
      const GemStatus s = unbind_object(*o);
      if (s != GemStatus::Ok) [[unlikely]] return s;
    }
    o->tiling = tiling;
    o->stride = stride;
  }
  t->mode = tiling == Tiling::X ? gem::kTilingX : tiling == Tiling::Y ? gem::kTilingY : gem::kTilingNone;
  t->stride = stride;
  const SwizzleModes s = device_.swizzle();
  t->swizzle = tiling == Tiling::None ? 0 : reported_code(tiling == Tiling::X ? s.x : s.y);
  t->phys_swizzle = t->swizzle;
  return GemStatus::Ok;
}

GemStatus IntelGen3Gem::get_tiling(uint32_t handle, GemTiling* t) {
  kernel::ScopedMutex lock(mutex_);
  Object* o = lookup(handle);
  if (!o) [[unlikely]] return GemStatus::NoEntry;
  const SwizzleModes s = device_.swizzle();
  const Swizzle mode = o->tiling == Tiling::X ? s.x : o->tiling == Tiling::Y ? s.y : Swizzle::None;
  t->mode = o->tiling == Tiling::X ? gem::kTilingX : o->tiling == Tiling::Y ? gem::kTilingY : gem::kTilingNone;
  t->stride = o->stride;
  t->swizzle = reported_code(mode);
  // 1.10: the physical mode is unknown on parts whose swizzle depends on bit 17 (and where it is unknown altogether).
  const bool by_bit17 = swizzle_uses_bit17(s.x) || swizzle_uses_bit17(s.y) || s.x == Swizzle::Unknown;
  t->phys_swizzle = by_bit17 ? kSwizzleUnknownCode : t->swizzle;
  return GemStatus::Ok;
}

GemStatus IntelGen3Gem::execbuffer(ArrayView<GemExecObject> objects, const GemExecParams& p) {
  using namespace gem;
  // Step 1: the arguments.
  constexpr uint64_t kKnownFlags = kExecRingMask | kExecConstantsMask | kExecGen7SolReset | kExecSecure | kExecIsPinned | kExecNoReloc |
                                   kExecHandleLut | kExecResourceStreamer | kExecFenceIn | kExecFenceOut | kExecBatchFirst | kExecFenceArray |
                                   kExecFenceSubmit | kExecUseExtensions;
  if (objects.size() == 0 || objects.size() > kMaxExecObjects) [[unlikely]] return GemStatus::Invalid;
  if ((p.flags & ~kKnownFlags) != 0 || (p.flags & (kExecConstantsMask | kExecResourceStreamer)) != 0) [[unlikely]] return GemStatus::Invalid;
  if (p.num_cliprects != 0 && (p.flags & (kExecFenceArray | kExecUseExtensions)) == 0) [[unlikely]] return GemStatus::Invalid;
  const uint32_t dr4 = p.dr4 == 0xFFFFFFFFu ? 0 : p.dr4;
  if (p.dr1 != 0 || dr4 != 0) [[unlikely]] return GemStatus::Invalid;
  if ((p.batch_start_offset | p.batch_len) & 7u) [[unlikely]] return GemStatus::Invalid;
  // Step 2: the secure bit (gen 2 to 5: privileged callers only).
  if ((p.flags & kExecSecure) && !p.privileged) [[unlikely]] return GemStatus::Perm;
  // Steps 2 and 3: this interface has no sync files and no sync objects to take or give fences through (see the status file).
  if (p.flags & (kExecFenceIn | kExecFenceOut | kExecFenceArray | kExecFenceSubmit | kExecUseExtensions)) [[unlikely]] return GemStatus::Invalid;
  if (p.flags & kExecGen7SolReset) [[unlikely]] return GemStatus::Invalid;   // gen 7 render only
  // Step 4: context and engine. Gen2/Gen3 have the render ring alone (17: ring selector RENDER).
  if (p.context != 0) [[unlikely]] return GemStatus::NoEntry;
  const uint64_t ring = p.flags & kExecRingMask;
  if (ring != kExecDefault && ring != kExecRender) [[unlikely]] return GemStatus::Invalid;
  if (device_.lost()) [[unlikely]] return GemStatus::Io;

  kernel::ScopedMutex lock(mutex_);
  retire();
  List<Object*> list(allocator_);
  List<uint8_t> written(allocator_);
  List<uint32_t> fences(allocator_);
  if (!list.resize(objects.size()) || !written.resize(objects.size())) [[unlikely]] return GemStatus::NoMemory;
  const uint64_t batch_index = (p.flags & kExecBatchFirst) ? 0 : objects.size() - 1;
  // Step 5: every object.
  for (uint64_t i = 0; i < objects.size(); ++i) {
    const GemExecObject& e = objects[i];
    Object* o = lookup(e.handle);
    if (!o) [[unlikely]] return GemStatus::NoEntry;
    for (uint64_t j = 0; j < i; ++j)
      if (list[j] == o) [[unlikely]] return GemStatus::Invalid;   // the same object twice
    constexpr uint64_t kKnownObjectFlags = kObjectNeedsFence | kObjectNeedsGtt | kObjectWrite | kObjectAbove4G | kObjectPinned | kObjectPadToSize |
                                           kObjectAsync | kObjectCapture;
    // Soft pinning and object capture are not offered (get_param says so): their flags are refused as unknown.
    if ((e.flags & ~kKnownObjectFlags) != 0 || (e.flags & (kObjectPinned | kObjectCapture)) != 0) [[unlikely]] return GemStatus::Invalid;
    if (e.alignment != 0 && !power_of_two(e.alignment)) [[unlikely]] return GemStatus::Invalid;
    if ((e.flags & kObjectPadToSize) && (e.pad_to_size & (kPage - 1)) != 0) [[unlikely]] return GemStatus::Invalid;
    list[i] = o;
  }
  Object& batch = *list[batch_index];
  const uint64_t batch_len = p.batch_len ? p.batch_len : (batch.size > p.batch_start_offset ? batch.size - p.batch_start_offset : 0);
  if ((objects[batch_index].flags & kObjectWrite) || batch_len == 0 || range_overflows(p.batch_start_offset, batch_len, batch.size) ||
      batch_len > 0xFFFFFFFFu) [[unlikely]]
    return GemStatus::Invalid;

  // The objects stay put while the call runs (pins), whatever happens.
  for (Object* o : list) ++o->pins;
  auto finish = [&](GemStatus status) {
    for (uint64_t i = 0; i < objects.size(); ++i) {
      objects[i].offset = list[i]->bound ? list[i]->ggtt : objects[i].offset;
      --list[i]->pins;
    }
    for (uint32_t index : fences) device_.fences().unpin(index);
    return status;
  };
  // Step 6: pages and placement.
  for (uint64_t i = 0; i < objects.size(); ++i) {
    const GemExecObject& e = objects[i];
    GemStatus s = acquire_pages(*list[i]);
    if (s == GemStatus::Ok) {
      const bool is_batch = i == batch_index;
      // 9.3: the reference treats every batch on Gen2/Gen3 as needing a fence, which places it in the mappable part.
      s = place(*list[i], e.alignment, (e.flags & kObjectPadToSize) ? e.pad_to_size : 0, (e.flags & kObjectNeedsFence) != 0 || is_batch, is_batch);
    }
    if (s != GemStatus::Ok) [[unlikely]] return finish(s);
  }
  // Step 7: relocations (the write is skipped when the presumed offset is current).
  for (uint64_t i = 0; i < objects.size(); ++i) {
    Object& holder = *list[i];
    for (GemRelocation& r : objects[i].relocations) {
      Object* target = nullptr;
      if (p.flags & kExecHandleLut) {
        if (r.target_handle >= objects.size()) [[unlikely]] return finish(GemStatus::NoEntry);
        target = list[r.target_handle];
      } else {
        for (uint64_t j = 0; j < objects.size() && !target; ++j)
          if (objects[j].handle == r.target_handle) target = list[j];
        if (!target) [[unlikely]] return finish(GemStatus::NoEntry);
      }
      if (__builtin_popcount(r.write_domain) > 1 || ((r.read_domains | r.write_domain) & ~kGpuDomains) != 0) [[unlikely]]
        return finish(GemStatus::Invalid);
      if ((r.offset & 3) != 0 || holder.size < 4 || r.offset > holder.size - 4) [[unlikely]] return finish(GemStatus::Invalid);
      if (r.write_domain != 0) {
        for (uint64_t j = 0; j < objects.size(); ++j)
          if (list[j] == target) written[j] = 1;
      }
      if (r.presumed_offset == target->ggtt) continue;
      // The dword is about to change under the CPU: an earlier request that still reads the holder must finish first, or it would execute
      // the new address (the reference moves the holder to the CPU domain, which waits for rendering, before a CPU relocation).
      const GemStatus idle = wait_object(holder, false, kForeverUs);
      if (idle != GemStatus::Ok) [[unlikely]] return finish(idle);
      const uint32_t value = static_cast<uint32_t>(target->ggtt + r.delta);
      ByteView dword = holder.pages.view().subview(r.offset, 4);
      for (uint32_t b = 0; b < 4; ++b) dword[b] = static_cast<uint8_t>(value >> (8 * b));
      driver::dma_clean(ConstByteView(dword));
      r.presumed_offset = target->ggtt;
    }
  }
  // Fences (9.4) for the objects that ask for one, and the batch (17: the reference treats it as needing one on Gen2/Gen3).
  for (uint64_t i = 0; i < objects.size(); ++i) {
    if ((objects[i].flags & kObjectNeedsFence) == 0 && i != batch_index) continue;
    if (i == batch_index && list[i]->tiling == Tiling::None) continue;
    const GemStatus s = take_fence(*list[i], fences);
    if (s != GemStatus::Ok) [[unlikely]] return finish(s);
  }
  // Step 4 of 1.15: the CPU's writes leave its caches (the engine's chipset flush runs before the TAIL write).
  for (Object* o : list) flush_cpu_writes(*o);
  BatchSubmit submit;
  submit.address = batch.ggtt + p.batch_start_offset;
  submit.bytes = static_cast<uint32_t>(batch_len);
  submit.privilege = (p.flags & kExecSecure) ? BatchPrivilege::Kernel : BatchPrivilege::User;
  submit.pinned = true;   // objects never move while a request uses them
  uint32_t seqno = 0;
  const Status st = device_.submit(submit, &seqno);
  if (st != Status::Ok) [[unlikely]] return finish(st == Status::Dead ? GemStatus::Io : from_status(st));
  // Implicit tracking: every object is read by the request, those it writes are written.
  ++clock_;
  for (uint64_t i = 0; i < objects.size(); ++i) {
    Object& o = *list[i];
    o.reading = true;
    o.read_seqno = seqno;
    o.used = clock_;
    o.read_domains = kGpuDomains;
    if ((objects[i].flags & kObjectWrite) || written[i]) {
      o.writing = true;
      o.write_seqno = seqno;
      o.write_domain = kDomainRender;
    }
  }
  for (uint32_t index : fences) (void)fence_pins_.push_back(FencePin{index, seqno});
  fences.clear();   // (now released by retire() when the request completes)
  requests_[request_count_ % kRequestsKept] = Request{seqno, device_.time().now_us()};
  ++request_count_;
  return finish(GemStatus::Ok);
}

void IntelGen3Gem::flush_cpu_writes(Object& o) {
  if (o.write_domain != gem::kDomainCpu || !o.pages.valid()) return;
  o.pages.clean();
  o.write_domain = 0;
}

GemStatus IntelGen3Gem::busy(uint32_t handle, uint32_t* result) {
  kernel::ScopedMutex lock(mutex_);
  *result = 0;
  Object* o = lookup(handle);
  if (!o) [[unlikely]] return GemStatus::NoEntry;
  (void)object_idle(*o, false);
  if (o->reading) *result |= gem::kBusyRenderReader;
  if (o->writing) *result |= gem::kBusyRenderWriter | gem::kBusyRenderReader;
  return GemStatus::Ok;
}

GemStatus IntelGen3Gem::wait(uint32_t handle, uint32_t flags, int64_t* timeout_ns) {
  if (flags != 0) [[unlikely]] return GemStatus::Invalid;
  kernel::ScopedMutex lock(mutex_);
  Object* o = lookup(handle);
  if (!o) [[unlikely]] return GemStatus::NoEntry;
  const int64_t requested = *timeout_ns;
  const uint64_t timeout_us = requested < 0 ? kForeverUs : (static_cast<uint64_t>(requested) + 999) / 1000;
  const uint64_t start = device_.time().now_us();
  const GemStatus s = wait_object(*o, false, timeout_us);
  if (requested > 0) {
    const uint64_t spent_ns = (device_.time().now_us() - start) * 1000;
    *timeout_ns = spent_ns >= static_cast<uint64_t>(requested) ? 0 : requested - static_cast<int64_t>(spent_ns);
  }
  return s;
}

GemStatus IntelGen3Gem::throttle() {
  kernel::ScopedMutex lock(mutex_);
  if (device_.lost()) [[unlikely]] return GemStatus::Io;
  const uint64_t now = device_.time().now_us();
  const uint32_t kept = request_count_ < kRequestsKept ? request_count_ : kRequestsKept;
  // The newest request submitted more than 20 ms ago.
  for (uint32_t k = 0; k < kept; ++k) {
    const Request& r = requests_[(request_count_ - 1 - k) % kRequestsKept];
    if (now - r.time_us < gem::kThrottleUs) continue;
    if (idle_seqno(r.seqno)) return GemStatus::Ok;
    const Status s = device_.wait(r.seqno, kForeverUs);
    return s == Status::Ok || s == Status::Invalid ? GemStatus::Ok : GemStatus::Io;
  }
  return GemStatus::Ok;
}

GemStatus IntelGen3Gem::madvise(uint32_t handle, uint32_t advice, uint32_t* retained) {
  *retained = 0;
  if (advice != gem::kWillNeed && advice != gem::kDontNeed) [[unlikely]] return GemStatus::Invalid;
  kernel::ScopedMutex lock(mutex_);
  Object* o = lookup(handle);
  if (!o) [[unlikely]] return GemStatus::NoEntry;
  if (o->madv != Madv::Purged) {
    o->madv = advice == gem::kDontNeed ? Madv::DontNeed : Madv::WillNeed;
    // 1.7: an object marked DONTNEED that has no pages is truncated at once (saved contents count as pages).
    if (o->madv == Madv::DontNeed && !o->pages.valid()) {
      o->saved.clear();
      o->saved.shrink_to_fit();
      o->swapped = false;
      o->madv = Madv::Purged;
    }
  }
  *retained = o->madv != Madv::Purged;
  return GemStatus::Ok;
}

GemStatus IntelGen3Gem::pin(uint32_t handle, bool mappable, uint64_t* address) {
  *address = 0;
  kernel::ScopedMutex lock(mutex_);
  Object* o = lookup(handle);
  if (!o) [[unlikely]] return GemStatus::NoEntry;
  ++o->pins;
  GemStatus s = acquire_pages(*o);
  if (s == GemStatus::Ok) s = place(*o, 0, 0, false, mappable);
  if (s != GemStatus::Ok) [[unlikely]] {
    --o->pins;
    return s;
  }
  o->used = ++clock_;
  *address = o->ggtt;
  return GemStatus::Ok;
}

void IntelGen3Gem::unpin(uint32_t handle) {
  kernel::ScopedMutex lock(mutex_);
  Object* o = lookup(handle);
  if (o && o->pins) --o->pins;
}

uint64_t IntelGen3Gem::page_bus(uint32_t handle, uint64_t index) {
  kernel::ScopedMutex lock(mutex_);
  Object* o = lookup(handle);
  if (!o || !o->pages.valid() || index >= o->size / kPage) return 0;
  return o->pages.bus() + index * kPage;
}

uint32_t IntelGen3Gem::object_count() {
  kernel::ScopedMutex lock(mutex_);
  retire();
  return static_cast<uint32_t>(objects_.count());
}

bool IntelGen3Gem::revoke_fence(uint32_t owner) {
  // (Runs inside a call of this class, which holds mutex_: see take_fence.)
  ObjectCursor c;
  for (bool more = objects_.first(&c); more; more = objects_.next(&c)) {
    Object* o = objects_.element(c);
    if (o->id != owner) continue;
    if (o->pins != 0) return false;   // in this very execution
    return wait_object(*o, false, kForeverUs) == GemStatus::Ok;
  }
  return true;   // the owner is gone: nothing to wait for
}

}  // namespace hardware::intel_gen3
