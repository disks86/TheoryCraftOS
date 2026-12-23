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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_mem {

namespace {
constexpr uint64_t page_round_up(uint64_t bytes) { return (bytes + 4095) & ~uint64_t{4095}; }
}  // namespace

IntelMemGgtt::IntelMemGgtt(driver::IRegisterSpace& gtt, IntelMemUncore& uncore, IntelMemTlb& tlb, allocators::IAllocator& allocator)
    : gtt_(gtt), uncore_(uncore), tlb_(tlb), device_(uncore.device()), shadow_(allocator) {}

bool IntelMemGgtt::serialize_with_aperture() const {
  return device_.platform == Platform::Cherryview || (device_.platform == Platform::Broxton && device_.vtd_active);
}

MemStatus IntelMemGgtt::initialize(const GgttConfig& config) {
  kernel::ScopedMutex lock(mutex_);
  ready_ = false;
  config_ = config;
  entry_bytes_ = ggtt_entry_bytes(device_);
  const uint64_t max_entries = (uint64_t{4} << 30) / kPage;
  if (config.entries == 0 || config.entries > (uint64_t{1} << 21)) [[unlikely]] return MemStatus::BadArgument;
  if (gtt_.length() / entry_bytes_ < config.entries) [[unlikely]] return MemStatus::BadArgument;
  space_ = (config.entries < max_entries ? config.entries : max_entries) * kPage;
  // Scratch.
  scratch_entry_ = 0;
  if (config.use_scratch) {
    GgttPage page;
    page.address = config.scratch_bus;
    page.cache = CacheLevel::Uncached;
    page.local = config.scratch_local;
    const MemStatus st = ggtt_encode(device_, page, &scratch_entry_);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  // The usable window: the VF slice, below the GuC's reserved top.
  uint64_t low = 0, high = space_;
  if (config.vf_bytes != 0) {
    if ((config.vf_start | config.vf_bytes) & (kPage - 1) || config.vf_start >= space_ || config.vf_bytes > space_ - config.vf_start) [[unlikely]]
      return MemStatus::BadArgument;
    low = config.vf_start;
    high = config.vf_start + config.vf_bytes;
  }
  if (config.guc && high > kGucTop) high = kGucTop;
  if (high <= low + 2 * kPage) [[unlikely]] return MemStatus::BadArgument;
  // Region boundaries: the WOPCM size (GuC) and the mappable limit.
  uint64_t points[4] = {low, high, high, high};
  uint32_t n = 2;
  auto add_point = [&](uint64_t p) {
    if (p <= low || p >= high) return;
    for (uint32_t i = 0; i < n; ++i)
      if (points[i] == p) return;
    points[n++] = p;
  };
  if (config.guc) add_point(config.wopcm_bytes & ~(kPage - 1));
  add_point(config.mappable_bytes & ~(kPage - 1));
  for (uint32_t i = 0; i < n; ++i)   // sort (at most four points)
    for (uint32_t j = i + 1; j < n; ++j)
      if (points[j] < points[i]) {
        const uint64_t t = points[i];
        points[i] = points[j];
        points[j] = t;
      }
  for (Region& r : regions_) r.used = false;
  for (Reservation& r : reservations_) r = Reservation{};
  for (uint32_t i = 0; i + 1 < n && i < kRegions; ++i) {
    Region& r = regions_[i];
    r.start = points[i];
    r.end = points[i + 1];
    r.mappable = config.mappable_bytes != 0 && r.end <= config.mappable_bytes;
    r.guc_ok = !config.guc || r.start >= config.wopcm_bytes;
    r.used = true;
    if (!r.space.reset(r.start, r.end - r.start)) [[unlikely]] return MemStatus::BadArgument;
  }
  // Fixed reservations: two pages at the start (error capture, page-at-a-time CPU reads), the last entry as a guard, the preserved range.
  auto reserve_span = [&](uint64_t start, uint64_t bytes) -> bool {
    for (Region& r : regions_) {
      if (!r.used) continue;
      const uint64_t from = start > r.start ? start : r.start;
      const uint64_t to = start + bytes < r.end ? start + bytes : r.end;
      if (from < to && !r.space.reserve(from, to - from)) return false;
    }
    return true;
  };
  if (!reserve_span(low, 2 * kPage)) [[unlikely]] return MemStatus::BadArgument;
  if (high == space_ && !reserve_span(space_ - kPage, kPage)) [[unlikely]] return MemStatus::BadArgument;
  if (config.preserve_bytes != 0) {
    const uint64_t start = config.preserve_start & ~(kPage - 1);
    const uint64_t bytes = page_round_up(config.preserve_bytes + (config.preserve_start - start));
    if (start >= space_ || bytes > space_ - start || !reserve_span(start, bytes)) [[unlikely]] return MemStatus::BadArgument;
  }
  // The shadow, then every entry.
  if (!shadow_.resize(0) || !shadow_.resize(config.entries)) [[unlikely]] return MemStatus::OutOfMemory;
  const uint64_t keep_first = config.preserve_bytes ? config.preserve_start / kPage : config.entries;
  const uint64_t keep_end = config.preserve_bytes ? (config.preserve_start + config.preserve_bytes + kPage - 1) / kPage : config.entries;
  {
    const bool serialize = serialize_with_aperture();
    if (serialize) aperture_lock_.lock();
    for (uint64_t i = 0; i < config.entries; ++i) {
      if (i >= keep_first && i < keep_end) {
        shadow_[i] = entry_bytes_ == 8 ? gtt_.read64(i * 8) : gtt_.read32(i * 4);
        continue;
      }
      const MemStatus st = write_one(i, scratch_entry_);
      if (st != MemStatus::Ok) [[unlikely]] {
        if (serialize) aperture_lock_.unlock();
        return st;
      }
    }
    if (serialize) {
      uint32_t posting = 0;
      (void)uncore_.read32(kPostingRead, &posting);
      aperture_lock_.unlock();
    }
  }
  const MemStatus st = flush();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  ready_ = true;
  return MemStatus::Ok;
}

MemStatus IntelMemGgtt::write_one(uint64_t index, uint64_t value) {
  if (entry_bytes_ == 8) gtt_.write64(index * 8, value);   // one 64-bit write (9.2)
  else gtt_.write32(index * 4, static_cast<uint32_t>(value));
  shadow_[index] = value;
  if (config_.gmd_id_write_interval != 0 && config_.gmd_id_gt) {   // Wa_22019338487
    if (++writes_since_gmd_ >= config_.gmd_id_write_interval) {
      writes_since_gmd_ = 0;
      ++gmd_id_writes_;
      if (!config_.gmd_id_gt->write32(kGmdId, 0)) [[unlikely]] return MemStatus::NoWake;
    }
  }
  return MemStatus::Ok;
}

MemStatus IntelMemGgtt::write_entries(uint64_t first, uint64_t count, uint64_t fill) {
  const bool serialize = serialize_with_aperture();
  if (serialize) aperture_lock_.lock();
  MemStatus st = MemStatus::Ok;
  for (uint64_t i = 0; i < count && st == MemStatus::Ok; ++i) st = write_one(first + i, fill);
  if (serialize) {
    uint32_t posting = 0;
    if (st == MemStatus::Ok && !uncore_.read32(kPostingRead, &posting)) [[unlikely]] st = MemStatus::NoWake;
    aperture_lock_.unlock();
  }
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return flush();
}

MemStatus IntelMemGgtt::flush() { return tlb_.invalidate_ggtt(config_.wc_mapping, config_.guc_running); }

IntelMemGgtt::Region* IntelMemGgtt::region_of(uint64_t address) {
  for (Region& r : regions_)
    if (r.used && address >= r.start && address < r.end) return &r;
  return nullptr;
}

bool IntelMemGgtt::inside_allocation(uint64_t address, uint64_t bytes) {
  if (bytes == 0 || address >= space_ || bytes > space_ - address) return false;
  if (config_.preserve_bytes != 0 && address >= config_.preserve_start && bytes <= config_.preserve_bytes &&
      address - config_.preserve_start <= config_.preserve_bytes - bytes)
    return true;
  for (const Reservation& r : reservations_)
    if (r.bytes != 0 && address >= r.start && address - r.start < r.bytes && bytes <= r.bytes - (address - r.start)) return true;
  Region* region = region_of(address);
  if (!region) return false;
  const Optional<RangeAllocator<kRecords>::Range> found = region->space.allocation_containing(address);
  if (!found.has_value()) return false;
  const RangeAllocator<kRecords>::Range range = found.value();
  // Sandy Bridge: the last page of every allocation is its scratch guard page, never bound.
  const uint64_t end = device_.platform == Platform::SandyBridge ? range.end() - kPage : range.end();
  return address < end && bytes <= end - address;
}

MemStatus IntelMemGgtt::allocate(uint64_t bytes, const GgttPlacement& placement, uint64_t* address) {
  kernel::ScopedMutex lock(mutex_);
  *address = 0;
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  uint64_t alignment = placement.alignment < kPage ? kPage : placement.alignment;
  if (bytes == 0 || bytes > space_ || (alignment & (alignment - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (placement.mappable && config_.mappable_bytes == 0) [[unlikely]] return MemStatus::Unsupported;
  uint64_t size = page_round_up(bytes);
  // Sandy Bridge (never full PPGTT): the hardware prefetches across pages and the entries carry cache bits, so every object is followed by
  // a scratch guard page; neighbours of different cache level are then never adjacent.
  if (device_.platform == Platform::SandyBridge) size += kPage;
  // Mappable requests use the mappable regions; others try the regions above the aperture first to keep it free.
  for (uint32_t pass = 0; pass < 2; ++pass) {
    for (Region& r : regions_) {
      if (!r.used || (placement.guc && !r.guc_ok)) continue;
      if (placement.mappable ? !r.mappable : (r.mappable != (pass == 1))) continue;
      const Optional<uint64_t> got = r.space.allocate(size, alignment);
      if (got.has_value()) {
        *address = got.value();
        return MemStatus::Ok;
      }
    }
    if (placement.mappable) break;
  }
  return MemStatus::NoSpace;
}

MemStatus IntelMemGgtt::reserve(uint64_t address, uint64_t bytes) {
  kernel::ScopedMutex lock(mutex_);
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  if ((address & (kPage - 1)) != 0 || bytes == 0 || address >= space_ || bytes > space_ - address) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t size = page_round_up(bytes);
  Reservation* slot = nullptr;
  for (Reservation& r : reservations_)
    if (r.bytes == 0) {
      slot = &r;
      break;
    }
  if (!slot) [[unlikely]] return MemStatus::NoSpace;
  Region* region = region_of(address);
  if (!region || size > region->end - address || !region->space.reserve(address, size)) return MemStatus::NoSpace;
  slot->start = address;
  slot->bytes = size;
  return MemStatus::Ok;
}

MemStatus IntelMemGgtt::release(uint64_t address) {
  kernel::ScopedMutex lock(mutex_);
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  Region* region = region_of(address);
  if (!region) [[unlikely]] return MemStatus::BadArgument;
  const Optional<RangeAllocator<kRecords>::Range> found = region->space.allocation_containing(address);
  if (!found.has_value() || found.value().start != address) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t bytes = found.value().bytes;
  const MemStatus st = write_entries(address / kPage, bytes / kPage, scratch_entry_);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (!region->space.release(address)) [[unlikely]] return MemStatus::BadArgument;
  return MemStatus::Ok;
}

MemStatus IntelMemGgtt::bind(uint64_t address, ArrayView<const uint64_t> pages, CacheLevel cache, bool local) {
  kernel::ScopedMutex lock(mutex_);
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  if ((address & (kPage - 1)) != 0 || pages.empty() || pages.size() > space_ / kPage) [[unlikely]] return MemStatus::BadArgument;
  if (!inside_allocation(address, pages.size() * kPage)) [[unlikely]] return MemStatus::BadArgument;
  // Encode everything before writing anything, so that a bad page changes nothing.
  const uint64_t first = address / kPage;
  GgttPage page;
  page.cache = cache;
  page.local = local;
  for (const uint64_t bus : pages) {
    page.address = bus;
    uint64_t entry = 0;
    const MemStatus st = ggtt_encode(device_, page, &entry);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  const bool serialize = serialize_with_aperture();
  if (serialize) aperture_lock_.lock();
  MemStatus st = MemStatus::Ok;
  uint64_t i = 0;
  for (const uint64_t bus : pages) {
    page.address = bus;
    uint64_t entry = 0;
    (void)ggtt_encode(device_, page, &entry);   // (checked above)
    st = write_one(first + i++, entry);
    if (st != MemStatus::Ok) [[unlikely]] break;
  }
  if (serialize) {
    uint32_t posting = 0;
    if (st == MemStatus::Ok && !uncore_.read32(kPostingRead, &posting)) [[unlikely]] st = MemStatus::NoWake;
    aperture_lock_.unlock();
  }
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return flush();
}

MemStatus IntelMemGgtt::bind_contiguous(uint64_t address, uint64_t physical, uint64_t bytes, CacheLevel cache, bool local) {
  if (bytes == 0 || (physical & (kPage - 1)) != 0 || bytes > space_) [[unlikely]] return MemStatus::BadArgument;
  // In chunks, so that no large list is needed.
  const uint64_t pages = page_round_up(bytes) / kPage;
  uint64_t chunk[64];
  for (uint64_t done = 0; done < pages;) {
    const uint64_t n = pages - done < 64 ? pages - done : 64;
    for (uint64_t i = 0; i < n; ++i) chunk[i] = physical + (done + i) * kPage;
    const MemStatus st = bind(address + done * kPage, ArrayView<const uint64_t>(chunk, n), cache, local);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    done += n;
  }
  return MemStatus::Ok;
}

MemStatus IntelMemGgtt::bind_raw(uint64_t address, ArrayView<const uint64_t> entries) {
  kernel::ScopedMutex lock(mutex_);
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  if ((address & (kPage - 1)) != 0 || entries.empty() || entries.size() > space_ / kPage) [[unlikely]] return MemStatus::BadArgument;
  if (!inside_allocation(address, entries.size() * kPage)) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t first = address / kPage;
  MemStatus st = MemStatus::Ok;
  uint64_t i = 0;
  for (const uint64_t value : entries) {
    st = write_one(first + i++, value);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  const uint64_t last = first + entries.size() - 1;
  (void)(entry_bytes_ == 8 ? gtt_.read64(last * 8) : gtt_.read32(last * 4));   // 9.3.1: read the last one back
  return flush();
}

MemStatus IntelMemGgtt::unbind(uint64_t address, uint64_t bytes) {
  kernel::ScopedMutex lock(mutex_);
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  if ((address & (kPage - 1)) != 0 || !inside_allocation(address, page_round_up(bytes))) [[unlikely]] return MemStatus::BadArgument;
  return write_entries(address / kPage, page_round_up(bytes) / kPage, scratch_entry_);
}

MemStatus IntelMemGgtt::restore() {
  kernel::ScopedMutex lock(mutex_);
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  const bool serialize = serialize_with_aperture();
  if (serialize) aperture_lock_.lock();
  MemStatus st = MemStatus::Ok;
  for (uint64_t i = 0; i < shadow_.count() && st == MemStatus::Ok; ++i) st = write_one(i, shadow_[i]);
  if (serialize) {
    uint32_t posting = 0;
    if (st == MemStatus::Ok && !uncore_.read32(kPostingRead, &posting)) [[unlikely]] st = MemStatus::NoWake;
    aperture_lock_.unlock();
  }
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return flush();
}

uint64_t IntelMemGgtt::entry(uint64_t index) const {
  kernel::ScopedMutex lock(mutex_);
  return index < shadow_.count() ? shadow_[index] : 0;
}

}  // namespace hardware::intel_mem
