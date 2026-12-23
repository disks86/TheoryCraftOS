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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreGem.hpp"

namespace hardware::amd_core {

namespace d = uapi::drm;
using namespace uapi_err;

namespace {

constexpr uint32_t kSpecialDomains = d::kAmdgpuGemDomainGds | d::kAmdgpuGemDomainGws | d::kAmdgpuGemDomainOa;
constexpr uint32_t kNormalDomains = d::kAmdgpuGemDomainCpu | d::kAmdgpuGemDomainGtt | d::kAmdgpuGemDomainVram;

// Round `value` up to a multiple of `step` (a power of two); false when that wraps.
bool round_up(uint64_t value, uint64_t step, uint64_t* out) {
  if (value > ~uint64_t{0} - (step - 1)) [[unlikely]] return false;
  *out = (value + step - 1) & ~(step - 1);
  return true;
}

}  // namespace

bool gem_domains_valid(uint32_t domains) {
  const uint32_t special = d::kAmdgpuGemDomainMask & ~kNormalDomains;
  const uint32_t normal_mask = domains & kNormalDomains;
  const uint32_t special_mask = domains & special;
  if (special_mask == 0) return true;
  if (normal_mask != 0) return false;
  return (special_mask & (special_mask - 1)) == 0;
}

uint32_t gem_place_domain(GemPlace place) {
  switch (place) {
    case GemPlace::kCpu:
      return d::kAmdgpuGemDomainCpu;
    case GemPlace::kGtt:
    case GemPlace::kUserptr:
      return d::kAmdgpuGemDomainGtt;
    case GemPlace::kVram:
      return d::kAmdgpuGemDomainVram;
    case GemPlace::kGds:
      return d::kAmdgpuGemDomainGds;
    case GemPlace::kGws:
      return d::kAmdgpuGemDomainGws;
    case GemPlace::kOa:
      return d::kAmdgpuGemDomainOa;
    case GemPlace::kDoorbell:
      return d::kAmdgpuGemDomainDoorbell;
    case GemPlace::kNone:
      break;
  }
  return 0;
}

// --- AmdCoreRangeSpace -----------------------------------------------------------------------------------------------------------------

bool AmdCoreRangeSpace::reset(uint64_t start, uint64_t bytes) {
  free_.clear();
  live_ = 0;
  start_ = start;
  size_ = 0;
  if (bytes == 0) return true;
  if (bytes > ~uint64_t{0} - start) [[unlikely]] return false;
  Range all;
  all.start = start;
  all.bytes = bytes;
  if (!free_.push_back(all)) [[unlikely]] return false;
  size_ = bytes;
  return true;
}

Optional<uint64_t> AmdCoreRangeSpace::allocate(uint64_t bytes, uint64_t alignment) {
  if (bytes == 0 || alignment == 0) [[unlikely]] return {};
  // Free ranges are separated by live ones, so there are at most live + 1 of them: with room for live + 2 this allocation's split
  // fits, and every later release() fits without growing.
  if (!free_.reserve(uint64_t{live_} + 2)) [[unlikely]] return {};
  const ArrayView<Range> all = free_.view();
  for (uint64_t i = 0; i < all.size(); ++i) {
    const Range f = all[i];
    const uint64_t remainder = f.start % alignment;
    const uint64_t pad = remainder != 0 ? alignment - remainder : 0;
    if (pad >= f.bytes || f.bytes - pad < bytes) continue;
    const uint64_t at = f.start + pad;
    const uint64_t tail = f.bytes - pad - bytes;
    if (pad == 0 && tail == 0) {
      (void)free_.remove_at(i);
    } else if (pad == 0) {
      all[i].start = at + bytes;
      all[i].bytes = tail;
    } else if (tail == 0) {
      all[i].bytes = pad;
    } else {
      all[i].bytes = pad;
      Range rest;
      rest.start = at + bytes;
      rest.bytes = tail;
      (void)free_.insert(i + 1, rest);   // (room reserved above)
    }
    ++live_;
    return Optional<uint64_t>(at);
  }
  return {};
}

bool AmdCoreRangeSpace::release(uint64_t start, uint64_t bytes) {
  if (live_ == 0 || bytes == 0 || start < start_ || bytes > size_ || start - start_ > size_ - bytes) [[unlikely]] return false;
  const ArrayView<Range> all = free_.view();
  uint64_t index = 0;
  while (index < all.size() && all[index].start < start) ++index;
  const bool has_prev = index > 0;
  const bool has_next = index < all.size();
  if (has_prev && all[index - 1].start + all[index - 1].bytes > start) [[unlikely]] return false;
  if (has_next && start + bytes > all[index].start) [[unlikely]] return false;
  const bool join_prev = has_prev && all[index - 1].start + all[index - 1].bytes == start;
  const bool join_next = has_next && start + bytes == all[index].start;
  if (join_prev && join_next) {
    all[index - 1].bytes += bytes + all[index].bytes;
    (void)free_.remove_at(index);
  } else if (join_prev) {
    all[index - 1].bytes += bytes;
  } else if (join_next) {
    all[index].start = start;
    all[index].bytes += bytes;
  } else {
    Range r;
    r.start = start;
    r.bytes = bytes;
    (void)free_.insert(index, r);   // within the capacity allocate() kept
  }
  --live_;
  return true;
}

uint64_t AmdCoreRangeSpace::free_bytes() const {
  uint64_t total = 0;
  for (const Range& r : free_.view()) total += r.bytes;
  return total;
}

// --- AmdCoreGemObject ------------------------------------------------------------------------------------------------------------------

AmdCoreGemObject::AmdCoreGemObject(AmdCoreGemDevice& device, allocators::IAllocator& allocator)
    : device_(device), placement_(allocator), metadata_(allocator), reservation_(allocator) {}

AmdCoreGemObject::~AmdCoreGemObject() { device_.release_object(*this); }

bool gem_segments(const AmdGemPlacement& p, uint64_t size, uint64_t offset, uint64_t bytes, List<GemSegment>& out) {
  if (bytes == 0 || offset > size || bytes > size - offset) [[unlikely]] return false;
  GemSegment s;
  s.place = p.place;
  switch (p.place) {
    case GemPlace::kVram:
    case GemPlace::kDoorbell:
    case GemPlace::kGds:
    case GemPlace::kGws:
    case GemPlace::kOa:
      s.address = p.offset + offset;
      s.bytes = bytes;
      return out.push_back(s);
    case GemPlace::kCpu:
    case GemPlace::kGtt: {
      uint64_t at = offset;
      uint64_t left = bytes;
      while (left != 0) {
        const driver::DmaBuffer* block = p.blocks.get(at / gem::kSystemBlock);
        if (block == nullptr) [[unlikely]] return false;
        const uint64_t inside = at % gem::kSystemBlock;
        if (inside >= block->size()) [[unlikely]] return false;
        const uint64_t take = block->size() - inside < left ? block->size() - inside : left;
        s.address = block->bus() + inside;
        s.bytes = take;
        if (!out.push_back(s)) [[unlikely]] return false;
        at += take;
        left -= take;
      }
      return true;
    }
    case GemPlace::kUserptr: {
      // One page per entry: neighbouring pages that are neighbours in memory too make one segment.
      const uint64_t first = offset / gem::kPage;
      const uint64_t last = (offset + bytes - 1) / gem::kPage;
      bool open = false;
      for (uint64_t page = first; page <= last; ++page) {
        const uint64_t* address = p.pages.get(page);
        if (address == nullptr) [[unlikely]] return false;
        const uint64_t lo = page == first ? offset % gem::kPage : 0;
        const uint64_t hi = page == last ? (offset + bytes - 1) % gem::kPage + 1 : gem::kPage;
        if (open && s.address + s.bytes == *address + lo) {
          s.bytes += hi - lo;
          continue;
        }
        if (open && !out.push_back(s)) [[unlikely]] return false;
        s.address = *address + lo;
        s.bytes = hi - lo;
        open = true;
      }
      return !open || out.push_back(s);
    }
    case GemPlace::kNone:
      break;
  }
  return false;
}

bool AmdCoreGemObject::segments(uint64_t offset, uint64_t bytes, List<GemSegment>& out) const {
  return gem_segments(placement_, size_, offset, bytes, out);
}

// --- AmdCoreGemDevice ------------------------------------------------------------------------------------------------------------------

AmdCoreGemDevice::AmdCoreGemDevice(allocators::IAllocator& allocator, IAmdGemDevicePlatform& platform, driver::ITimeSource& time,
                                   const AmdGemDeviceConfig& config)
    : allocator_(allocator),
      platform_(platform),
      time_(time),
      config_(config),
      visible_(allocator),
      invisible_(allocator),
      gds_(allocator),
      gws_(allocator),
      oa_(allocator),
      doorbells_(allocator),
      mmap_(allocator),
      mmaps_(allocator),
      retired_(allocator) {}

AmdCoreGemDevice::~AmdCoreGemDevice() {
  // The buffers still waiting for their fences: wait (the fences are bounded by the job time-outs), then free.
  for (;;) {
    Retired* entry = nullptr;
    for (Retired& r : retired_) {
      entry = &r;
      break;
    }
    if (entry == nullptr) break;
    (void)amd_wait_all(entry->fences.view(), AmdCoreFence::kForever, time_);
    entry->fences.clear();
    reap();
  }
}

bool AmdCoreGemDevice::initialize() {
  kernel::ScopedMutex hold(lock_);
  const AmdGemDeviceConfig& c = config_;
  if (c.vram_bytes > ~uint64_t{0} - c.vram_start) [[unlikely]] return false;
  const uint64_t end = c.vram_start + c.vram_bytes;
  const uint64_t split = c.visible_vram_bytes < c.vram_start ? c.vram_start : c.visible_vram_bytes > end ? end : c.visible_vram_bytes;
  return visible_.reset(c.vram_start, split - c.vram_start) && invisible_.reset(split, end - split) && gds_.reset(0, c.gds_bytes) &&
         gws_.reset(0, c.gws_count) && oa_.reset(0, c.oa_count) && doorbells_.reset(c.doorbell_start, c.doorbell_bytes) &&
         mmap_.reset(gem::kMmapOffsetStart, gem::kMmapOffsetBytes);
}

int AmdCoreGemDevice::place_locked(GemPlace place, uint64_t bytes, uint64_t alignment, bool visible_only, bool prefer_invisible,
                                   AmdGemPlacement& out) {
  Optional<uint64_t> at;
  switch (place) {
    case GemPlace::kVram: {
      bool visible = !prefer_invisible || visible_only;
      at = visible ? visible_.allocate(bytes, alignment) : invisible_.allocate(bytes, alignment);
      if (!at.has_value() && !visible_only) {
        visible = !visible;
        at = visible ? visible_.allocate(bytes, alignment) : invisible_.allocate(bytes, alignment);
      }
      if (!at.has_value()) return kEnomem;
      out.visible = visible;
      break;
    }
    case GemPlace::kGds:
      at = gds_.allocate(bytes, alignment);
      break;
    case GemPlace::kGws:
      at = gws_.allocate(bytes, alignment);
      break;
    case GemPlace::kOa:
      at = oa_.allocate(bytes, alignment);
      break;
    case GemPlace::kDoorbell:
      at = doorbells_.allocate(bytes, alignment);
      break;
    case GemPlace::kCpu:
    case GemPlace::kGtt: {
      // GTT is limited to its size; system memory the GPU does not reach only by what can be allocated.
      if (place == GemPlace::kGtt && (bytes > config_.gtt_bytes || gtt_used_ > config_.gtt_bytes - bytes)) return kEnomem;
      const uint64_t count = (bytes + gem::kSystemBlock - 1) / gem::kSystemBlock;
      if (!out.blocks.resize(count)) [[unlikely]] return kEnomem;
      uint64_t left = bytes;
      for (driver::DmaBuffer& block : out.blocks.view()) {
        const uint64_t take = left < gem::kSystemBlock ? left : gem::kSystemBlock;
        if (!block.allocate(allocator_, take, gem::kPage, driver::DmaZone::Anywhere)) [[unlikely]] {
          out.blocks.clear();
          return kEnomem;
        }
        left -= take;
      }
      (place == GemPlace::kGtt ? gtt_used_ : cpu_used_) += bytes;
      out.place = place;
      out.bytes = bytes;
      return 0;
    }
    case GemPlace::kUserptr:
    case GemPlace::kNone:
      return kEinval;
  }
  if (!at.has_value()) return kEnomem;
  out.place = place;
  out.offset = at.value();
  out.bytes = bytes;
  return 0;
}

int AmdCoreGemDevice::place_any(uint32_t domains, uint64_t bytes, uint64_t alignment, uint64_t flags, bool visible_only,
                                AmdGemPlacement& out, const EvictScope* evict) {
  uint64_t budget = 0;
  {
    kernel::ScopedMutex hold(lock_);
    const int r = place_try_locked(domains, bytes, alignment, flags, visible_only, out);
    if (r != kEnomem || evict == nullptr) return r;
    // Every buffer can be evicted at most once for this placement unless another thread brings it back: bound the attempts.
    budget = mmaps_.count() + 1;
  }
  // No room anywhere it may go: evict for the preferred pool first (VRAM, then GTT), as TTM does with the placement list.
  const bool special = (domains & (kSpecialDomains | d::kAmdgpuGemDomainDoorbell)) != 0;
  if (special) return kEnomem;
  if ((domains & d::kAmdgpuGemDomainVram) != 0) {
    const bool required = visible_only || (flags & d::kAmdgpuGemCreateCpuAccessRequired) != 0;
    const bool prefer_invisible = (flags & d::kAmdgpuGemCreateNoCpuAccess) != 0;
    for (uint64_t tries = 0; tries < budget; ++tries) {
      if (!evict_one(GemPlace::kVram, required, *evict)) break;
      kernel::ScopedMutex hold(lock_);
      if (place_locked(GemPlace::kVram, bytes, alignment, required, prefer_invisible, out) == 0) return 0;
    }
  }
  if ((domains & d::kAmdgpuGemDomainGtt) != 0) {
    for (uint64_t tries = 0; tries < budget; ++tries) {
      if (!evict_one(GemPlace::kGtt, false, *evict)) break;
      kernel::ScopedMutex hold(lock_);
      if (place_locked(GemPlace::kGtt, bytes, alignment, false, false, out) == 0) return 0;
    }
  }
  return kEnomem;
}

int AmdCoreGemDevice::place_try_locked(uint32_t domains, uint64_t bytes, uint64_t alignment, uint64_t flags, bool visible_only,
                                       AmdGemPlacement& out) {
  if ((domains & d::kAmdgpuGemDomainGds) != 0) return place_locked(GemPlace::kGds, bytes >> 12, alignment, false, false, out);
  if ((domains & d::kAmdgpuGemDomainGws) != 0) return place_locked(GemPlace::kGws, bytes >> 12, alignment, false, false, out);
  if ((domains & d::kAmdgpuGemDomainOa) != 0) return place_locked(GemPlace::kOa, bytes >> 12, alignment, false, false, out);
  if ((domains & d::kAmdgpuGemDomainDoorbell) != 0) return place_locked(GemPlace::kDoorbell, bytes, alignment, false, false, out);
  int r = kEnomem;
  if ((domains & d::kAmdgpuGemDomainVram) != 0) {
    // A buffer the CPU will never touch goes to the invisible part first; CPU_ACCESS_REQUIRED keeps it in the visible part.
    const bool required = visible_only || (flags & d::kAmdgpuGemCreateCpuAccessRequired) != 0;
    r = place_locked(GemPlace::kVram, bytes, alignment, required, (flags & d::kAmdgpuGemCreateNoCpuAccess) != 0, out);
    if (r == 0) return 0;
  }
  if ((domains & d::kAmdgpuGemDomainGtt) != 0) {
    r = place_locked(GemPlace::kGtt, bytes, alignment, false, false, out);
    if (r == 0) return 0;
  }
  // No domain at all is system memory the GPU does not reach (TTM_PL_SYSTEM).
  if ((domains & d::kAmdgpuGemDomainCpu) != 0 || (domains & (kNormalDomains | kSpecialDomains | d::kAmdgpuGemDomainDoorbell)) == 0) {
    r = place_locked(GemPlace::kCpu, bytes, alignment, false, false, out);
  }
  return r;
}

void AmdCoreGemDevice::free_locked(AmdGemPlacement& p) {
  switch (p.place) {
    case GemPlace::kVram:
      (void)(p.visible ? visible_.release(p.offset, p.bytes) : invisible_.release(p.offset, p.bytes));
      break;
    case GemPlace::kGds:
      (void)gds_.release(p.offset, p.bytes);
      break;
    case GemPlace::kGws:
      (void)gws_.release(p.offset, p.bytes);
      break;
    case GemPlace::kOa:
      (void)oa_.release(p.offset, p.bytes);
      break;
    case GemPlace::kDoorbell:
      (void)doorbells_.release(p.offset, p.bytes);
      break;
    case GemPlace::kCpu:
    case GemPlace::kGtt:
      (p.place == GemPlace::kGtt ? gtt_used_ : cpu_used_) -= p.bytes;
      p.blocks.clear();
      break;
    case GemPlace::kUserptr:
    case GemPlace::kNone:
      break;
  }
  p.place = GemPlace::kNone;
  p.offset = p.bytes = 0;
  p.visible = false;
}

int AmdCoreGemDevice::clear_vram(const AmdGemPlacement& placement, uint64_t bytes) {
  GemSegment s;
  s.place = GemPlace::kVram;
  s.address = placement.offset;
  s.bytes = bytes;
  return platform_.clear(ArrayView<const GemSegment>(&s, 1));
}

int AmdCoreGemDevice::create(const CreateRequest& request, AmdGemRef* out) {
  reap();
  const uint32_t domains = request.domains;
  uint64_t size = 0, report_alignment = 0, alignment = 1;
  if ((domains & (d::kAmdgpuGemDomainGws | d::kAmdgpuGemDomainOa)) != 0) {
    // One page of size per resource; no alignment beyond what was asked.
    if (request.bytes > (~uint64_t{0} >> 12) || request.alignment > (~uint64_t{0} >> 12)) [[unlikely]] return kEnomem;
    size = request.bytes << 12;
    report_alignment = request.alignment << 12;
    alignment = request.alignment != 0 ? request.alignment : 1;
  } else if ((domains & d::kAmdgpuGemDomainGds) != 0) {
    // Size and alignment in multiples of 4 bytes, one page of size per byte.
    uint64_t bytes = 0, align = 0;
    if (!round_up(request.bytes, 4, &bytes) || !round_up(request.alignment, 4, &align) || bytes > (~uint64_t{0} >> 12) ||
        align > (~uint64_t{0} >> 12)) [[unlikely]] {
      return kEnomem;
    }
    size = bytes << 12;
    report_alignment = align << 12;
    alignment = align != 0 ? align : 1;
  } else {
    if (!round_up(request.bytes, gem::kPage, &size) || !round_up(request.alignment, gem::kPage, &report_alignment)) [[unlikely]] {
      return kEnomem;
    }
    alignment = report_alignment != 0 ? report_alignment : gem::kPage;
  }
  if (size == 0) [[unlikely]] return kEinval;
  // amdgpu_bo_validate_size: a buffer that may live in GTT must fit GTT, else one that may live in VRAM must fit VRAM.
  if ((domains & d::kAmdgpuGemDomainGtt) != 0) {
    if (size >= config_.gtt_bytes) [[unlikely]] return kEnomem;
  } else if ((domains & d::kAmdgpuGemDomainVram) != 0) {
    if (size >= config_.vram_bytes) [[unlikely]] return kEnomem;
  }

  AmdGemRef object = AmdGemRef::make(allocator_, *this, allocator_);
  if (!object) [[unlikely]] return kEnomem;
  AmdCoreGemObject& o = *object;
  o.size_ = size;
  o.alignment_ = report_alignment;
  o.placement_alignment_ = alignment;
  o.preferred_ = domains;
  o.allowed_ = domains;
  const bool user_buffer_vram_only = (request.flags & d::kAmdgpuGemCreateDiscardable) == 0 && domains == d::kAmdgpuGemDomainVram;
  if (user_buffer_vram_only) o.allowed_ |= d::kAmdgpuGemDomainGtt;
  o.flags_ = request.flags | d::kAmdgpuGemCreateVramWipeOnRelease;
  if (!config_.uswc) o.flags_ &= ~uint64_t{d::kAmdgpuGemCreateCpuGttUswc};
  o.owner_ = request.owner;

  // GDS, GWS and OA get their resources when a submission validates them (they start in no memory at all).
  if ((domains & kSpecialDomains) == 0) {
    const EvictScope scope;   // no file lock held: every file's buffers may be evicted (try-lock)
    const int r = place_any(domains, size, alignment, o.flags_, false, o.placement_, &scope);
    if (r != 0) [[unlikely]] return r;
    if (o.placement_.place == GemPlace::kVram && (o.flags_ & d::kAmdgpuGemCreateVramCleared) != 0) {
      const int cleared = clear_vram(o.placement_, size);
      if (cleared != 0) [[unlikely]] return cleared;   // the object's destructor gives the VRAM back
    }
  }
  // CPU_ACCESS_REQUIRED from user mode is a hint for the first placement only (dropped before an eviction scan can see the buffer).
  o.flags_ &= ~uint64_t{d::kAmdgpuGemCreateCpuAccessRequired};
  {
    kernel::ScopedMutex hold(lock_);
    const Optional<uint64_t> offset = mmap_.allocate(size, gem::kPage);
    if (!offset.has_value()) [[unlikely]] return kEnomem;
    MmapEntry entry;
    entry.offset = offset.value();
    entry.object = object.get();
    uint64_t index = 0;
    while (index < mmaps_.count() && mmaps_[index].offset < entry.offset) ++index;
    if (!mmaps_.insert(index, entry)) [[unlikely]] {
      (void)mmap_.release(entry.offset, size);
      return kEnomem;
    }
    o.mmap_offset_ = entry.offset;
    touch_locked(o);
  }
  *out = object;
  return 0;
}

int AmdCoreGemDevice::create_userptr(uint64_t address, uint64_t bytes, uint32_t userptr_flags, const void* owner, AmdGemRef* out) {
  reap();
  if (bytes == 0) [[unlikely]] return kEinval;
  AmdGemRef object = AmdGemRef::make(allocator_, *this, allocator_);
  if (!object) [[unlikely]] return kEnomem;
  AmdCoreGemObject& o = *object;
  o.size_ = bytes;
  o.preferred_ = o.allowed_ = d::kAmdgpuGemDomainGtt;
  o.flags_ = d::kAmdgpuGemCreateVramWipeOnRelease;
  o.userptr_ = true;
  o.userptr_address_ = address;
  o.userptr_flags_ = userptr_flags;
  o.owner_ = owner;
  {
    kernel::ScopedMutex hold(lock_);
    const Optional<uint64_t> offset = mmap_.allocate(bytes, gem::kPage);
    if (!offset.has_value()) [[unlikely]] return kEnomem;
    MmapEntry entry;
    entry.offset = offset.value();
    entry.object = object.get();
    uint64_t index = 0;
    while (index < mmaps_.count() && mmaps_[index].offset < entry.offset) ++index;
    if (!mmaps_.insert(index, entry)) [[unlikely]] {
      (void)mmap_.release(entry.offset, bytes);
      return kEnomem;
    }
    o.mmap_offset_ = entry.offset;
  }
  *out = object;
  return 0;
}

int AmdCoreGemDevice::move(AmdCoreGemObject& object, uint32_t domains, bool visible_only, AmdCoreGemFile* locked, bool evict) {
  EvictScope scope;
  scope.locked = locked;
  scope.self = &object;
  return move_impl(object, domains, visible_only, evict ? &scope : nullptr);
}

int AmdCoreGemDevice::move_impl(AmdCoreGemObject& object, uint32_t domains, bool visible_only, const EvictScope* evict) {
  if (object.userptr_) [[unlikely]] return kEperm;
  const AmdGemPlacement& now = object.placement_;
  const bool in_domain = (gem_place_domain(now.place) & domains) != 0 ||
                         (now.place == GemPlace::kCpu && (domains & (kNormalDomains | kSpecialDomains | d::kAmdgpuGemDomainDoorbell)) == 0);
  if (now.place != GemPlace::kNone && in_domain && (!visible_only || now.place != GemPlace::kVram || now.visible)) return 0;

  AmdGemPlacement fresh(allocator_);
  int r = place_any(domains, object.size_, object.placement_alignment_, object.flags_ & ~uint64_t{d::kAmdgpuGemCreateCpuAccessRequired},
                    visible_only, fresh, evict);
  if (r != 0) [[unlikely]] return r;
  // The GPU's work on the old memory finishes before its data is taken.
  List<AmdFenceRef> fences(allocator_);
  if (!object.reservation_.collect(FenceUsage::kBookkeep, fences)) [[unlikely]] {
    kernel::ScopedMutex hold(lock_);
    free_locked(fresh);
    return kEnomem;
  }
  (void)amd_wait_all(fences.view(), AmdCoreFence::kForever, time_);

  const bool data = now.place == GemPlace::kVram || now.place == GemPlace::kGtt || now.place == GemPlace::kCpu ||
                    now.place == GemPlace::kDoorbell;
  const bool takes_data = fresh.place == GemPlace::kVram || fresh.place == GemPlace::kGtt || fresh.place == GemPlace::kCpu ||
                          fresh.place == GemPlace::kDoorbell;
  if (data && takes_data) {
    List<GemSegment> from(allocator_), to(allocator_);
    if (!gem_segments(now, object.size_, 0, object.size_, from) || !gem_segments(fresh, object.size_, 0, object.size_, to)) [[unlikely]] {
      r = kEnomem;
    }
    if (r == 0) r = platform_.copy(from.view(), to.view(), object.size_);
  } else if (fresh.place == GemPlace::kVram && (object.flags_ & d::kAmdgpuGemCreateVramCleared) != 0) {
    r = clear_vram(fresh, object.size_);
  }
  if (r != 0) [[unlikely]] {
    kernel::ScopedMutex hold(lock_);
    free_locked(fresh);
    return r;
  }
  platform_.unmap_cpu(object.mmap_offset_, object.size_);
  {
    kernel::ScopedMutex hold(lock_);
    AmdGemPlacement& p = object.placement_;
    const GemPlace old_place = p.place;
    const uint64_t old_offset = p.offset, old_bytes = p.bytes;
    const bool old_visible = p.visible;
    (void)p.blocks.swap(fresh.blocks);
    p.place = fresh.place;
    p.offset = fresh.offset;
    p.bytes = fresh.bytes;
    p.visible = fresh.visible;
    fresh.place = old_place;
    fresh.offset = old_offset;
    fresh.bytes = old_bytes;
    fresh.visible = old_visible;
    free_locked(fresh);
    if (data && takes_data) bytes_moved_ += object.size_;
  }
  ++object.generation_;
  if (object.generation_ == 0) object.generation_ = 1;
  return 0;
}

int AmdCoreGemDevice::discard(AmdCoreGemObject& object) {
  List<AmdFenceRef> fences(allocator_);
  if (!object.reservation_.collect(FenceUsage::kBookkeep, fences)) [[unlikely]] return kEnomem;
  (void)amd_wait_all(fences.view(), AmdCoreFence::kForever, time_);
  platform_.unmap_cpu(object.mmap_offset_, object.size_);
  AmdGemPlacement& p = object.placement_;
  if (p.place == GemPlace::kVram && (object.flags_ & d::kAmdgpuGemCreateVramWipeOnRelease) != 0) (void)clear_vram(p, object.size_);
  {
    kernel::ScopedMutex hold(lock_);
    free_locked(p);
  }
  ++object.generation_;
  if (object.generation_ == 0) object.generation_ = 1;
  return 0;
}

bool AmdCoreGemDevice::evict_one(GemPlace place, bool visible_only, const EvictScope& scope) {
  AmdGemRef victim;
  AmdCoreGemFile* owner = nullptr;
  // The least recently validated buffer that may go, whose file can be locked without waiting and whose user queues can be stopped.
  // Stamps are unique, so `floor` steps past the ones that could not be taken without needing memory for a list of them.
  uint64_t floor = 0;
  for (;;) {
    {
      kernel::ScopedMutex hold(lock_);
      for (;;) {
        AmdCoreGemObject* best = nullptr;
        AmdCoreGemFile* best_file = nullptr;
        for (const MmapEntry& e : mmaps_.view()) {
          AmdCoreGemObject* o = e.object;
          const AmdGemPlacement& p = o->placement_;
          const bool eligible = !o->userptr_ && o != scope.self && p.place == place &&
                                (place != GemPlace::kVram || !visible_only || p.visible) && o->pins_ == 0 && o->holds_ == 0 &&
                                (o->flags_ & d::kAmdgpuGemCreateVmAlwaysValid) == 0 && o->lru_ > floor;
          if (!eligible || (best != nullptr && o->lru_ >= best->lru_)) continue;
          AmdCoreGemFile* file = files_;
          while (file != nullptr && static_cast<const void*>(file) != o->owner_) file = file->next_file_;
          if (file == nullptr) continue;   // no open file owns it (nothing to lock its readers out with)
          best = o;
          best_file = file;
        }
        if (best == nullptr) return false;
        floor = best->lru_;
        // A try-lock under the device's lock never waits, so no order between file locks is needed; the file cannot go while the
        // device's lock is held (its destructor detaches first), and once its lock is held its destructor waits for it.
        const bool own = best_file == scope.locked;
        if (!own && !best_file->lock_.try_lock()) continue;
        victim = best_file->find_ref_locked(best);
        if (!victim) {
          if (!own) best_file->lock_.unlock();
          continue;
        }
        owner = best_file;
        break;
      }
    }
    // The file's user queues stop touching memory before any of it moves (the reference's eviction fence).
    if (owner->platform_.suspend_user_queues() == 0) break;
    victim.reset();
    if (owner != scope.locked) owner->lock_.unlock();
    owner = nullptr;
  }
  // The victim's file is locked: nothing reads its placement and nothing can hold or pin it until it has moved.
  AmdCoreGemObject& o = *victim;
  int r = 0;
  if (place == GemPlace::kVram && (o.flags_ & d::kAmdgpuGemCreateDiscardable) != 0) {
    r = discard(o);
  } else {
    // VRAM goes to GTT, else to system memory; GTT to system memory. No further eviction for it.
    const uint32_t to = place == GemPlace::kVram ? d::kAmdgpuGemDomainGtt | d::kAmdgpuGemDomainCpu : d::kAmdgpuGemDomainCpu;
    r = move_impl(o, to, false, nullptr);
  }
  if (r == 0) {
    {
      kernel::ScopedMutex hold(lock_);
      o.evicted_ = true;
      ++evictions_;
    }
    // Its mappings follow it now (or lose their entries), so its VM never points at memory another buffer gets.
    (void)owner->update_locked(true, false, &o);
  }
  owner->platform_.resume_user_queues();
  if (owner != scope.locked) owner->lock_.unlock();
  return r == 0;
}

void AmdCoreGemDevice::unhold(AmdCoreGemObject& object) {
  kernel::ScopedMutex hold(lock_);
  if (object.holds_ != 0) --object.holds_;
}

void AmdCoreGemDevice::attach(AmdCoreGemFile& file) {
  kernel::ScopedMutex hold(lock_);
  file.next_file_ = files_;
  files_ = &file;
}

void AmdCoreGemDevice::detach(AmdCoreGemFile& file) {
  kernel::ScopedMutex hold(lock_);
  AmdCoreGemFile** link = &files_;
  while (*link != nullptr && *link != &file) link = &(*link)->next_file_;
  if (*link != nullptr) *link = file.next_file_;
  file.next_file_ = nullptr;
}

bool AmdCoreGemObject::pinned() const {
  kernel::ScopedMutex hold(device_.lock_);
  return pins_ != 0;
}

bool AmdCoreGemObject::evicted() const {
  kernel::ScopedMutex hold(device_.lock_);
  return evicted_;
}

bool AmdCoreGemObject::held() const {
  kernel::ScopedMutex hold(device_.lock_);
  return holds_ != 0;
}

uint64_t AmdCoreGemObject::lru() const {
  kernel::ScopedMutex hold(device_.lock_);
  return lru_;
}

const void* AmdCoreGemDevice::find_mmap(uint64_t offset, uint64_t bytes, uint64_t* start) const {
  kernel::ScopedMutex hold(lock_);
  for (const MmapEntry& e : mmaps_.view()) {
    if (e.offset > offset) break;
    const uint64_t size = e.object->size_;
    if (offset - e.offset < size && bytes <= size - (offset - e.offset)) {
      *start = e.offset;
      return e.object;
    }
  }
  return nullptr;
}

void AmdCoreGemDevice::forget_mmap_locked(uint64_t offset) {
  for (uint64_t i = 0; i < mmaps_.count(); ++i) {
    if (mmaps_[i].offset == offset) {
      (void)mmaps_.remove_at(i);
      return;
    }
  }
}

void AmdCoreGemDevice::release_object(AmdCoreGemObject& object) {
  AmdGemPlacement& p = object.placement_;
  {
    kernel::ScopedMutex hold(lock_);
    if (object.mmap_offset_ != 0) {
      forget_mmap_locked(object.mmap_offset_);
      (void)mmap_.release(object.mmap_offset_, object.size_);
    }
  }
  if (p.place == GemPlace::kNone) return;
  List<AmdFenceRef> fences(allocator_);
  const bool collected = object.reservation_.collect(FenceUsage::kBookkeep, fences);
  if (collected && fences.count() != 0) {
    kernel::ScopedMutex hold(lock_);
    Retired* entry = retired_.emplace(allocator_);
    if (entry != nullptr) {
      (void)entry->fences.swap(fences);
      (void)entry->placement.blocks.swap(p.blocks);
      (void)entry->placement.pages.swap(p.pages);
      entry->placement.place = p.place;
      entry->placement.offset = p.offset;
      entry->placement.bytes = p.bytes;
      entry->placement.visible = p.visible;
      entry->pinner = object.pinner_;
      entry->readonly = object.readonly();
      entry->wipe = (object.flags_ & d::kAmdgpuGemCreateVramWipeOnRelease) != 0;
      entry->size = object.size_;
      p.place = GemPlace::kNone;
      return;
    }
  }
  // Nothing to wait for, or no memory to wait in the background: wait here (bounded by the job time-outs) and free now.
  if (!collected) {
    for (;;) {
      object.reservation_.prune();
      if (object.reservation_.count() == 0) break;
      time_.delay_us(1000);
    }
  } else {
    (void)amd_wait_all(fences.view(), AmdCoreFence::kForever, time_);
  }
  if (p.place == GemPlace::kVram && (object.flags_ & d::kAmdgpuGemCreateVramWipeOnRelease) != 0) (void)clear_vram(p, object.size_);
  if (p.place == GemPlace::kUserptr && object.pinner_ != nullptr) {
    object.pinner_->unpin_user_pages(p.pages.view(), !object.readonly());
    p.pages.clear();
  }
  kernel::ScopedMutex hold(lock_);
  free_locked(p);
}

void AmdCoreGemDevice::reap() {
  for (;;) {
    AmdGemPlacement taken(allocator_);
    IAmdGemFilePlatform* pinner = nullptr;
    bool readonly = false, wipe = false;
    uint64_t size = 0;
    {
      kernel::ScopedMutex hold(lock_);
      Retired* done = nullptr;
      for (Retired& r : retired_) {
        bool all = true;
        for (const AmdFenceRef& f : r.fences.view()) all = all && f->signaled();
        if (all) {
          done = &r;
          break;
        }
      }
      if (done == nullptr) return;
      (void)taken.blocks.swap(done->placement.blocks);
      (void)taken.pages.swap(done->placement.pages);
      taken.place = done->placement.place;
      taken.offset = done->placement.offset;
      taken.bytes = done->placement.bytes;
      taken.visible = done->placement.visible;
      pinner = done->pinner;
      readonly = done->readonly;
      wipe = done->wipe;
      size = done->size;
      (void)retired_.erase(done);
    }
    if (taken.place == GemPlace::kVram && wipe) (void)clear_vram(taken, size);
    if (taken.place == GemPlace::kUserptr && pinner != nullptr) {
      pinner->unpin_user_pages(taken.pages.view(), !readonly);
      taken.pages.clear();
    }
    kernel::ScopedMutex hold(lock_);
    free_locked(taken);
  }
}

uint32_t AmdCoreGemDevice::retired() const {
  kernel::ScopedMutex hold(lock_);
  return static_cast<uint32_t>(retired_.count());
}

uint64_t AmdCoreGemDevice::vram_free() const {
  kernel::ScopedMutex hold(lock_);
  return visible_.free_bytes() + invisible_.free_bytes();
}

uint64_t AmdCoreGemDevice::visible_vram_free() const {
  kernel::ScopedMutex hold(lock_);
  return visible_.free_bytes();
}

uint64_t AmdCoreGemDevice::gtt_used() const {
  kernel::ScopedMutex hold(lock_);
  return gtt_used_;
}

uint64_t AmdCoreGemDevice::cpu_used() const {
  kernel::ScopedMutex hold(lock_);
  return cpu_used_;
}

uint64_t AmdCoreGemDevice::evictions() const {
  kernel::ScopedMutex hold(lock_);
  return evictions_;
}

uint64_t AmdCoreGemDevice::bytes_moved() const {
  kernel::ScopedMutex hold(lock_);
  return bytes_moved_;
}

uint64_t AmdCoreGemDevice::vram_cpu_page_faults() const {
  kernel::ScopedMutex hold(lock_);
  return vram_cpu_page_faults_;
}

}  // namespace hardware::amd_core
