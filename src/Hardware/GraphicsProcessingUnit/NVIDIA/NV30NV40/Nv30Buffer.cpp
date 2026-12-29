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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Buffer.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::nv_nv30 {

namespace {

constexpr uint64_t round_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }
constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

}  // namespace

uint32_t nv30_tile_pitch(const Nv30Chip& chip, uint32_t pitch) {
  if (pitch == 0) return 0;
  const uint32_t base = chip.rankine ? 256u : 1024u;
  const uint32_t quarter = pitch / 4u;
  const uint32_t largest = quarter == 0 ? 0u : (1u << (31 - __builtin_clz(quarter)));
  const uint64_t align = largest > base ? largest : base;
  const uint64_t rounded = round_up(pitch, align);
  return rounded <= 0xff00u ? static_cast<uint32_t>(rounded) : 0u;
}

Optional<Nv30Copy> nv30_page_copy(bool src_vram, uint64_t src, bool dst_vram, uint64_t dst, uint64_t bytes) {
  if (bytes == 0 || bytes % kNv30PageBytes != 0) [[unlikely]] return {};
  constexpr uint64_t kLimit = uint64_t{1} << 32;
  if (src >= kLimit || dst >= kLimit || bytes > kLimit - src || bytes > kLimit - dst) [[unlikely]] return {};
  Nv30Copy c;
  c.src_handle = src_vram ? kNv30HandleVram : kNv30HandleGart;
  c.dst_handle = dst_vram ? kNv30HandleVram : kNv30HandleGart;
  c.src_offset = static_cast<uint32_t>(src);
  c.dst_offset = static_cast<uint32_t>(dst);
  c.src_pitch = static_cast<int32_t>(kNv30PageBytes);
  c.dst_pitch = static_cast<int32_t>(kNv30PageBytes);
  c.line_bytes = static_cast<uint32_t>(kNv30PageBytes);
  c.lines = static_cast<uint32_t>(bytes / kNv30PageBytes);
  return c;
}

// ---------------------------------------------------------------------------------------------------------------------------------

Nv30Status Nv30BufferManager::initialize(const Nv30BufferConfig& config) {
  shutdown();
  if (config.chip == nullptr || config.backend == nullptr || config.vram_end <= config.vram_start ||
      config.vram_start % kNv30PageBytes != 0 || config.vram_end % kNv30PageBytes != 0) [[unlikely]]
    return Nv30Status::BadArgument;
  if (!vram_.reset(config.vram_start, config.vram_end - config.vram_start)) [[unlikely]] return Nv30Status::BadArgument;
  config_ = config;
  regions_used_ = 0;
  vram_used_ = gart_used_ = 0;
  clock_ = 0;
  ready_ = true;
  return Nv30Status::Ok;
}

void Nv30BufferManager::shutdown() {
  buffers_.clear();   // DmaBuffer destructors free the pages; the device's reset forgets regions and GART entries
  ready_ = false;
  regions_used_ = 0;
  vram_used_ = gart_used_ = 0;
}

uint64_t Nv30BufferManager::vram_alignment(const Nv30Buffer& b) const {
  uint64_t a = b.desc_.alignment == 0 ? kNv30PageBytes : b.desc_.alignment;
  if (a < kNv30PageBytes) a = kNv30PageBytes;
  if (b.desc_.tile_pitch != 0 && config_.chip->tile_granularity > a) a = config_.chip->tile_granularity;
  return a;
}

bool Nv30BufferManager::vram_alloc(Nv30Buffer& b, uint64_t* offset) {
  const Optional<uint64_t> at = vram_.allocate(b.bytes_, vram_alignment(b));
  if (!at.has_value()) return false;
  if (b.desc_.mappable && (at.value() + b.bytes_ > config_.bar1_bytes)) {
    (void)vram_.release(at.value());
    return false;
  }
  *offset = at.value();
  return true;
}

Nv30Status Nv30BufferManager::wait_idle(Nv30Buffer& b) {
  if (b.fenced_ && !config_.backend->fence_done(b.fence_)) {
    const Nv30Status s = config_.backend->wait(b.fence_);
    if (s != Nv30Status::Ok) [[unlikely]] return s;
  }
  b.fenced_ = false;
  return Nv30Status::Ok;
}

Nv30Status Nv30BufferManager::ensure_pages(Nv30Buffer& b) {
  if (b.pages_.valid()) return Nv30Status::Ok;
  // Below 4 GiB: every GART format (the NV04 table's 32-bit entries) reaches it.
  if (!b.pages_.allocate(allocator_, b.bytes_, kNv30PageBytes, driver::DmaZone::Below4G)) [[unlikely]] return Nv30Status::OutOfMemory;
  return Nv30Status::Ok;
}

Nv30Status Nv30BufferManager::map_gart(Nv30Buffer& b) {
  if (b.gart_mapped_) return Nv30Status::Ok;
  Nv30Status s = ensure_pages(b);
  if (s != Nv30Status::Ok) [[unlikely]] return s;
  List<uint64_t> pages(allocator_);
  if (!pages.reserve(b.bytes_ / kNv30PageBytes)) [[unlikely]] return Nv30Status::OutOfMemory;
  for (uint64_t off = 0; off < b.bytes_; off += kNv30PageBytes) (void)pages.push_back(b.pages_.bus() + off);
  b.pages_.clean();
  for (;;) {
    const Optional<uint64_t> at = config_.backend->gart_map(ArrayView<const uint64_t>(pages.view()));
    if (at.has_value()) {
      b.gart_offset_ = at.value();
      b.gart_mapped_ = true;
      gart_used_ += b.bytes_;
      return Nv30Status::Ok;
    }
    if ((s = make_room_gart(b)) != Nv30Status::Ok) [[unlikely]] return s;
  }
}

void Nv30BufferManager::unmap_gart(Nv30Buffer& b) {
  if (!b.gart_mapped_) return;
  (void)config_.backend->gart_unmap(b.gart_offset_);
  b.gart_mapped_ = false;
  gart_used_ -= b.bytes_;
}

// A GART buffer that is not pinned and not busy goes back to its system pages (no copy: the pages are its memory).
Nv30Status Nv30BufferManager::make_room_gart(Nv30Buffer& keep) {
  Nv30Buffer* victim = nullptr;
  for (Nv30Buffer& b : buffers_) {
    if (&b == &keep || b.domain_ != kNv30DomainGart || b.pins_ != 0) continue;
    if (b.fenced_ && !config_.backend->fence_done(b.fence_)) continue;
    if (victim == nullptr || b.last_use_ < victim->last_use_) victim = &b;
  }
  if (victim == nullptr) [[unlikely]] return Nv30Status::OutOfMemory;
  victim->fenced_ = false;
  unmap_gart(*victim);
  victim->domain_ = kNv30DomainSystem;
  return Nv30Status::Ok;
}

void Nv30BufferManager::attach_tile(Nv30Buffer& b) {
  if (b.desc_.tile_pitch == 0 || b.domain_ != kNv30DomainVram) return;
  for (uint32_t i = 0; i < config_.chip->tile_regions; ++i) {
    if ((regions_used_ >> i) & 1u) continue;
    Nv30TileRequest r;
    r.start = b.vram_offset_;
    r.bytes = b.bytes_;
    r.pitch = b.desc_.tile_pitch;
    r.zeta = b.desc_.zeta;
    r.bpp32 = b.desc_.bpp32;
    r.compress = b.desc_.compress;
    // A region the hardware does not take leaves the buffer linear, which every reader sees the same way (section 17).
    if (config_.backend->set_tile_region(i, r) == Nv30Status::Ok) {
      b.tile_region_ = static_cast<int32_t>(i);
      regions_used_ |= 1u << i;
    }
    return;
  }
}

Nv30Status Nv30BufferManager::detach_tile(Nv30Buffer& b) {
  if (b.tile_region_ < 0) return Nv30Status::Ok;
  // Until the region is off, its range keeps the tiled layout: the VRAM stays with the buffer when this fails.
  const Nv30Status s = config_.backend->set_tile_region(static_cast<uint32_t>(b.tile_region_), Nv30TileRequest{});
  if (s != Nv30Status::Ok) [[unlikely]] return s;
  regions_used_ &= ~(1u << b.tile_region_);
  b.tile_region_ = -1;
  return Nv30Status::Ok;
}

Nv30Status Nv30BufferManager::release_vram(Nv30Buffer& b) {
  const Nv30Status s = detach_tile(b);
  if (s != Nv30Status::Ok) [[unlikely]] return s;
  (void)vram_.release(b.vram_offset_);
  vram_used_ -= b.bytes_;
  return Nv30Status::Ok;
}

// Copies the buffer between VRAM at `vram_offset` and its system pages, a window of at most kNv30StagingBytes mapped into the GART at a
// time, each step fenced and waited for.
Nv30Status Nv30BufferManager::move_through_window(Nv30Buffer& b, uint64_t vram_offset, bool to_vram) {
  if (to_vram) b.pages_.clean();
  List<uint64_t> pages(allocator_);
  if (!pages.reserve(kNv30StagingBytes / kNv30PageBytes)) [[unlikely]] return Nv30Status::OutOfMemory;
  for (uint64_t off = 0; off < b.bytes_; off += kNv30StagingBytes) {
    const uint64_t n = b.bytes_ - off < kNv30StagingBytes ? b.bytes_ - off : kNv30StagingBytes;
    pages.clear();
    for (uint64_t p = 0; p < n; p += kNv30PageBytes) (void)pages.push_back(b.pages_.bus() + off + p);
    Optional<uint64_t> window = config_.backend->gart_map(ArrayView<const uint64_t>(pages.view()));
    while (!window.has_value()) {
      const Nv30Status room = make_room_gart(b);
      if (room != Nv30Status::Ok) [[unlikely]] return room;
      window = config_.backend->gart_map(ArrayView<const uint64_t>(pages.view()));
    }
    Nv30Status s = to_vram ? config_.backend->copy(false, window.value(), true, vram_offset + off, n)
                           : config_.backend->copy(true, vram_offset + off, false, window.value(), n);
    uint32_t sequence = 0;
    if (s == Nv30Status::Ok) s = config_.backend->fence(&sequence);
    if (s == Nv30Status::Ok) s = config_.backend->wait(sequence);
    (void)config_.backend->gart_unmap(window.value());
    if (s != Nv30Status::Ok) [[unlikely]] return s;
  }
  if (!to_vram) b.pages_.invalidate();
  return Nv30Status::Ok;
}

Nv30Status Nv30BufferManager::vram_to_system(Nv30Buffer& b) {
  Nv30Status s = ensure_pages(b);
  if (s != Nv30Status::Ok) [[unlikely]] return s;
  if ((s = wait_idle(b)) != Nv30Status::Ok) [[unlikely]] return s;
  if ((s = move_through_window(b, b.vram_offset_, false)) != Nv30Status::Ok) [[unlikely]] return s;
  if ((s = release_vram(b)) != Nv30Status::Ok) [[unlikely]] return s;
  b.domain_ = kNv30DomainSystem;
  return Nv30Status::Ok;
}

Nv30Status Nv30BufferManager::evict_one_vram(const Nv30Buffer& keep, bool allow_busy) {
  Nv30Buffer* victim = nullptr;
  for (Nv30Buffer& b : buffers_) {
    if (&b == &keep || b.domain_ != kNv30DomainVram || b.pins_ != 0) continue;
    if (!allow_busy && b.fenced_ && !config_.backend->fence_done(b.fence_)) continue;
    if (victim == nullptr || b.last_use_ < victim->last_use_) victim = &b;
  }
  if (victim == nullptr) return Nv30Status::OutOfMemory;
  return vram_to_system(*victim);
}

Nv30Status Nv30BufferManager::make_room_vram(Nv30Buffer& b, uint64_t* offset) {
  for (;;) {
    if (vram_alloc(b, offset)) return Nv30Status::Ok;
    Nv30Status s = evict_one_vram(b, false);
    if (s == Nv30Status::OutOfMemory) s = evict_one_vram(b, true);
    if (s != Nv30Status::Ok) return s;
  }
}

Nv30Status Nv30BufferManager::to_vram(Nv30Buffer& b) {
  if (b.domain_ == kNv30DomainVram) return Nv30Status::Ok;
  // A pinned buffer keeps its GPU address; one in system pages has none, so it may come back (restore after a suspend).
  if (b.pins_ != 0 && b.domain_ == kNv30DomainGart) [[unlikely]] return Nv30Status::Busy;
  uint64_t offset = 0;
  Nv30Status s = make_room_vram(b, &offset);
  if (s != Nv30Status::Ok) return s;
  if ((s = wait_idle(b)) == Nv30Status::Ok) {
    if (b.domain_ == kNv30DomainGart) {
      uint32_t sequence = 0;
      s = config_.backend->copy(false, b.gart_offset_, true, offset, b.bytes_);
      if (s == Nv30Status::Ok) s = config_.backend->fence(&sequence);
      if (s == Nv30Status::Ok) s = config_.backend->wait(sequence);
    } else if (b.fresh_ && config_.bar1 != nullptr && offset <= config_.bar1_bytes && b.bytes_ <= config_.bar1_bytes - offset) {
      for (uint64_t at = 0; at < b.bytes_; at += 4) config_.bar1->write32(offset + at, 0);   // a new buffer reads as zeros
    } else {
      s = ensure_pages(b);
      if (s == Nv30Status::Ok) s = move_through_window(b, offset, true);
    }
  }
  if (s != Nv30Status::Ok) [[unlikely]] {
    (void)vram_.release(offset);
    return s;
  }
  unmap_gart(b);
  b.pages_.release();   // VRAM is the buffer's memory now; pages come back when it is evicted
  b.fresh_ = false;
  b.vram_offset_ = offset;
  b.domain_ = kNv30DomainVram;
  vram_used_ += b.bytes_;
  attach_tile(b);
  return Nv30Status::Ok;
}

Nv30Status Nv30BufferManager::to_gart(Nv30Buffer& b) {
  if (b.domain_ == kNv30DomainGart) return Nv30Status::Ok;
  if (b.pins_ != 0 && b.domain_ == kNv30DomainVram) [[unlikely]] return Nv30Status::Busy;
  Nv30Status s = wait_idle(b);
  if (s != Nv30Status::Ok) [[unlikely]] return s;
  if ((s = map_gart(b)) != Nv30Status::Ok) return s;
  if (b.domain_ == kNv30DomainVram) {
    uint32_t sequence = 0;
    s = config_.backend->copy(true, b.vram_offset_, false, b.gart_offset_, b.bytes_);
    if (s == Nv30Status::Ok) s = config_.backend->fence(&sequence);
    if (s == Nv30Status::Ok) s = config_.backend->wait(sequence);
    if (s == Nv30Status::Ok) s = release_vram(b);
    if (s != Nv30Status::Ok) [[unlikely]] {
      unmap_gart(b);
      return s;
    }
    b.pages_.invalidate();
  }
  b.fresh_ = false;
  b.domain_ = kNv30DomainGart;
  return Nv30Status::Ok;
}

Nv30Status Nv30BufferManager::create(const Nv30BufferDesc& desc, Nv30Buffer** out) {
  *out = nullptr;
  if (!ready_) [[unlikely]] return Nv30Status::Unsupported;
  constexpr uint8_t kGpuDomains = kNv30DomainVram | kNv30DomainGart;
  if (desc.bytes == 0 || desc.bytes > (uint64_t{1} << 32) || (desc.domains & kGpuDomains) == 0 || (desc.domains & ~kGpuDomains) != 0 ||
      (desc.preferred & desc.domains) == 0 || (desc.preferred != kNv30DomainVram && desc.preferred != kNv30DomainGart)) [[unlikely]]
    return Nv30Status::BadArgument;
  if (desc.alignment != 0 && (!power_of_two(desc.alignment) || desc.alignment > (uint64_t{1} << 30))) [[unlikely]] return Nv30Status::BadArgument;
  if (desc.tile_pitch != 0 && ((desc.domains & kNv30DomainVram) == 0 || nv30_tile_pitch(*config_.chip, desc.tile_pitch) != desc.tile_pitch))
      [[unlikely]]
    return Nv30Status::BadArgument;
  if (desc.compress && !desc.zeta) [[unlikely]] return Nv30Status::BadArgument;
  Nv30Buffer* b = buffers_.emplace();
  if (b == nullptr) [[unlikely]] return Nv30Status::OutOfMemory;
  b->desc_ = desc;
  uint64_t bytes = round_up(desc.bytes, kNv30PageBytes);
  if (desc.tile_pitch != 0) bytes = round_up(bytes, config_.chip->tile_granularity);
  b->bytes_ = bytes;
  b->last_use_ = ++clock_;
  // A new buffer reads as zeros wherever it is placed (zeroed pages, or VRAM cleared through BAR1 or copied from zeroed pages), so no
  // placement shows another buffer's old contents.
  b->fresh_ = true;
  const bool vram_first = desc.preferred == kNv30DomainVram;
  Nv30Status s = vram_first ? to_vram(*b) : to_gart(*b);
  if (s == Nv30Status::OutOfMemory && (desc.domains & (vram_first ? kNv30DomainGart : kNv30DomainVram)) != 0)
    s = vram_first ? to_gart(*b) : to_vram(*b);
  if (s != Nv30Status::Ok) [[unlikely]] {
    unmap_gart(*b);
    (void)buffers_.erase(b);
    return s;
  }
  *out = b;
  return Nv30Status::Ok;
}

Nv30Status Nv30BufferManager::destroy(Nv30Buffer* buffer) {
  if (buffer == nullptr || !buffers_.contains(buffer)) [[unlikely]] return Nv30Status::BadArgument;
  Nv30Status s = wait_idle(*buffer);
  if (s != Nv30Status::Ok) [[unlikely]] return s;
  if (buffer->domain_ == kNv30DomainVram && (s = release_vram(*buffer)) != Nv30Status::Ok) [[unlikely]] return s;
  unmap_gart(*buffer);
  (void)buffers_.erase(buffer);
  return Nv30Status::Ok;
}

Nv30Status Nv30BufferManager::place(Nv30Buffer* buffer, uint8_t domains) {
  if (buffer == nullptr || !buffers_.contains(buffer)) [[unlikely]] return Nv30Status::BadArgument;
  domains &= buffer->desc_.domains;
  if (domains == 0) [[unlikely]] return Nv30Status::BadArgument;
  buffer->last_use_ = ++clock_;
  if ((buffer->domain_ & domains) != 0) return Nv30Status::Ok;
  Nv30Status s = Nv30Status::OutOfMemory;
  if ((domains & kNv30DomainVram) != 0) s = to_vram(*buffer);
  if (s == Nv30Status::OutOfMemory && (domains & kNv30DomainGart) != 0) s = to_gart(*buffer);
  return s;
}

void Nv30BufferManager::pin(Nv30Buffer* buffer) {
  if (buffer != nullptr && buffers_.contains(buffer)) ++buffer->pins_;
}

void Nv30BufferManager::unpin(Nv30Buffer* buffer) {
  if (buffer != nullptr && buffers_.contains(buffer) && buffer->pins_ != 0) --buffer->pins_;
}

void Nv30BufferManager::mark_used(Nv30Buffer* buffer, uint32_t sequence) {
  if (buffer == nullptr || !buffers_.contains(buffer)) [[unlikely]] return;
  buffer->fence_ = sequence;
  buffer->fenced_ = true;
  buffer->last_use_ = ++clock_;
}

Nv30Status Nv30BufferManager::write(Nv30Buffer* buffer, uint64_t offset, ConstByteView data) {
  if (buffer == nullptr || !buffers_.contains(buffer) || offset > buffer->bytes_ || data.size() > buffer->bytes_ - offset) [[unlikely]]
    return Nv30Status::BadArgument;
  Nv30Status s = wait_idle(*buffer);
  if (s != Nv30Status::Ok) [[unlikely]] return s;
  if (buffer->domain_ != kNv30DomainVram) {
    if ((s = ensure_pages(*buffer)) != Nv30Status::Ok) [[unlikely]] return s;
    buffer->fresh_ = false;
    buffer->pages_.view().subview(offset, data.size()).copy_from(data);
    buffer->pages_.clean();
    return Nv30Status::Ok;
  }
  const uint64_t at = buffer->vram_offset_ + offset;
  if (config_.bar1 == nullptr || at > config_.bar1_bytes || data.size() > config_.bar1_bytes - at) [[unlikely]] return Nv30Status::Unsupported;
  for (uint64_t i = 0; i < data.size(); ++i) config_.bar1->write8(at + i, data[i]);
  return Nv30Status::Ok;
}

Nv30Status Nv30BufferManager::read(Nv30Buffer* buffer, uint64_t offset, ByteView out) {
  if (buffer == nullptr || !buffers_.contains(buffer) || offset > buffer->bytes_ || out.size() > buffer->bytes_ - offset) [[unlikely]]
    return Nv30Status::BadArgument;
  Nv30Status s = wait_idle(*buffer);
  if (s != Nv30Status::Ok) [[unlikely]] return s;
  if (buffer->domain_ != kNv30DomainVram) {
    if ((s = ensure_pages(*buffer)) != Nv30Status::Ok) [[unlikely]] return s;
    buffer->pages_.invalidate();
    out.copy_from(buffer->pages_.view().subview(offset, out.size()));
    return Nv30Status::Ok;
  }
  const uint64_t at = buffer->vram_offset_ + offset;
  if (config_.bar1 == nullptr || at > config_.bar1_bytes || out.size() > config_.bar1_bytes - at) [[unlikely]] return Nv30Status::Unsupported;
  for (uint64_t i = 0; i < out.size(); ++i) out[i] = config_.bar1->read8(at + i);
  return Nv30Status::Ok;
}

Nv30Status Nv30BufferManager::evict_all() {
  for (Nv30Buffer& b : buffers_) {
    if (b.domain_ != kNv30DomainVram) {
      b.was_vram_ = false;
      continue;
    }
    const Nv30Status s = vram_to_system(b);
    if (s != Nv30Status::Ok) [[unlikely]] return s;
    b.was_vram_ = true;
  }
  return Nv30Status::Ok;
}

void Nv30BufferManager::lose_gart() {
  for (Nv30Buffer& b : buffers_) {
    if (b.gart_mapped_) {
      b.gart_mapped_ = false;
      gart_used_ -= b.bytes_;
    }
    if (b.domain_ == kNv30DomainGart) b.domain_ = kNv30DomainSystem;
    // A buffer still in VRAM (evict_all failed for it) lost its contents and its region with the device.
    b.tile_region_ = -1;
    b.fenced_ = false;   // the channel and its sequence numbers start again
  }
  regions_used_ = 0;
}

Nv30Status Nv30BufferManager::restore() {
  Nv30Status first = Nv30Status::Ok;
  for (Nv30Buffer& b : buffers_) {
    if (b.domain_ == kNv30DomainVram) {
      attach_tile(b);
      continue;
    }
    Nv30Status s = Nv30Status::Ok;
    if (b.was_vram_ && (b.desc_.domains & kNv30DomainVram) != 0) {
      s = to_vram(b);
      if (s == Nv30Status::OutOfMemory && (b.desc_.domains & kNv30DomainGart) != 0) s = to_gart(b);
    } else if ((b.desc_.domains & kNv30DomainGart) != 0) {
      s = to_gart(b);
    } else {
      s = to_vram(b);
    }
    b.was_vram_ = false;
    if (s != Nv30Status::Ok && first == Nv30Status::Ok) first = s;   // the others are still tried; the buffer stays in system pages
  }
  return first;
}

}  // namespace hardware::nv_nv30
