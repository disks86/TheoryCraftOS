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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Vram.hpp"

namespace hardware::intel_xe2 {

namespace {
constexpr uint32_t kPageShift = 12;
constexpr uint64_t block_bytes(uint32_t k) { return kVramPageBytes << k; }
}  // namespace

const char* vram_status_name(VramStatus status) {
  switch (status) {
    case VramStatus::Ok: return "ok";
    case VramStatus::BadArgument: return "bad argument";
    case VramStatus::NoMemory: return "no device memory";
    case VramStatus::OutOfMemory: return "out of memory";
    case VramStatus::NotAllocated: return "not allocated";
    case VramStatus::InUse: return "in use";
    case VramStatus::AlreadyReserved: return "already reserved";
    case VramStatus::NotReady: return "not ready";
  }
  return "?";
}

IntelXe2Vram::IntelXe2Vram(allocators::IAllocator& allocator)
    : orders_{Order(allocator), Order(allocator), Order(allocator), Order(allocator), Order(allocator), Order(allocator), Order(allocator),
              Order(allocator), Order(allocator), Order(allocator), Order(allocator), Order(allocator), Order(allocator), Order(allocator),
              Order(allocator), Order(allocator), Order(allocator), Order(allocator), Order(allocator)},
      allocated_(allocator), reserved_(allocator) {}

uint32_t IntelXe2Vram::order_for(uint64_t bytes) {
  const uint64_t pages = (bytes + kVramPageBytes - 1) >> kPageShift;
  return pages <= 1 ? 0u : static_cast<uint32_t>(64 - __builtin_clzll(pages - 1));
}

bool IntelXe2Vram::test(uint32_t k, uint64_t i) const { return (orders_[k].bits[i >> 6] >> (i & 63)) & 1u; }

void IntelXe2Vram::set_free(uint32_t k, uint64_t i) {
  Order& o = orders_[k];
  o.bits[i >> 6] |= uint64_t{1} << (i & 63);
  ++o.free;
  const uint64_t word = i >> 6;
  o.hint = word < o.hint ? word : o.hint;
}

void IntelXe2Vram::clear_free(uint32_t k, uint64_t i) {
  Order& o = orders_[k];
  o.bits[i >> 6] &= ~(uint64_t{1} << (i & 63));
  --o.free;
}

bool IntelXe2Vram::find_free(uint32_t k, uint64_t* index) {
  Order& o = orders_[k];
  if (o.free == 0) return false;
  const uint64_t words = o.bits.count();
  for (uint64_t w = o.hint; w < words; ++w) {
    const uint64_t bits = o.bits[w];
    if (bits == 0) continue;
    o.hint = w;
    *index = (w << 6) | static_cast<uint64_t>(__builtin_ctzll(bits));
    return true;
  }
  o.hint = words;
  return false;
}

VramStatus IntelXe2Vram::init(const Xe2LocalMemory& local) { return init_range(local.tile_offset, local.usable_size); }

VramStatus IntelXe2Vram::init_range(uint64_t base, uint64_t bytes) {
  kernel::ScopedMutex guard(mutex_);
  if ((base & (kVramPageBytes - 1)) != 0) [[unlikely]] return VramStatus::BadArgument;
  bytes &= ~(kVramPageBytes - 1);
  uint64_t end = 0;
  if (bytes == 0 || __builtin_add_overflow(base, bytes, &end)) [[unlikely]] return VramStatus::BadArgument;
  ready_ = false;
  allocated_.clear();
  reserved_.clear();
  // The largest order whose blocks are aligned in physical addresses too.
  uint32_t max_order = kVramMaxOrder;
  if (base != 0) {
    const uint32_t align = static_cast<uint32_t>(__builtin_ctzll(base)) - kPageShift;
    max_order = align < max_order ? align : max_order;
  }
  const uint64_t pages = bytes >> kPageShift;
  for (uint32_t k = 0; k <= kVramMaxOrder; ++k) {
    Order& o = orders_[k];
    o.blocks = k <= max_order ? pages >> k : 0;
    o.hint = 0;
    o.free = 0;
    o.bits.clear();
    if (!o.bits.resize((o.blocks + 63) / 64)) [[unlikely]] return VramStatus::OutOfMemory;
    for (uint64_t& w : o.bits.view()) w = 0;
  }
  // Greedy: the largest aligned block that fits at each offset.
  uint64_t offset = 0;
  while (offset < bytes) {
    uint32_t k = max_order;
    while (k > 0 && ((offset & (block_bytes(k) - 1)) != 0 || bytes - offset < block_bytes(k))) --k;
    set_free(k, offset >> (kPageShift + k));
    offset += block_bytes(k);
  }
  base_ = base;
  bytes_ = bytes;
  max_order_ = max_order;
  ready_ = true;
  return VramStatus::Ok;
}

void IntelXe2Vram::shutdown() {
  kernel::ScopedMutex guard(mutex_);
  ready_ = false;
  allocated_.clear();
  reserved_.clear();
  for (Order& o : orders_) {
    o.bits.clear();
    o.blocks = o.free = o.hint = 0;
  }
}

VramStatus IntelXe2Vram::allocate(uint64_t bytes, uint64_t alignment, uint64_t* address) {
  if (!address || bytes == 0 || (alignment & (alignment - 1)) != 0) [[unlikely]] return VramStatus::BadArgument;
  if (bytes > block_bytes(kVramMaxOrder) || alignment > block_bytes(kVramMaxOrder)) [[unlikely]] return VramStatus::NoMemory;
  const uint32_t want = order_for(bytes > alignment ? bytes : alignment);
  kernel::ScopedMutex guard(mutex_);
  if (!ready_) [[unlikely]] return VramStatus::NotReady;
  if (want > max_order_) [[unlikely]] return VramStatus::NoMemory;
  uint32_t k = want;
  uint64_t index = 0;
  while (k <= max_order_ && !find_free(k, &index)) ++k;
  if (k > max_order_) return VramStatus::NoMemory;   // (full: an ordinary outcome under pressure)
  const uint64_t offset = index << (kPageShift + k);
  if (!allocated_.put(offset, static_cast<uint8_t>(want))) [[unlikely]] return VramStatus::OutOfMemory;
  clear_free(k, index);
  // Split down: the upper halves stay free.
  while (k > want) {
    --k;
    set_free(k, (offset >> (kPageShift + k)) + 1);
  }
  *address = base_ + offset;
  return VramStatus::Ok;
}

void IntelXe2Vram::release_locked(uint64_t offset, uint32_t k) {
  // Merge with the buddy while it is free at the same order.
  while (k < max_order_) {
    const uint64_t index = offset >> (kPageShift + k);
    const uint64_t buddy = index ^ 1u;
    if (buddy >= orders_[k].blocks || !test(k, buddy)) break;
    clear_free(k, buddy);
    offset &= ~block_bytes(k);
    ++k;
  }
  set_free(k, offset >> (kPageShift + k));
}

VramStatus IntelXe2Vram::free(uint64_t address, uint64_t bytes) {
  if (bytes == 0) [[unlikely]] return VramStatus::BadArgument;
  kernel::ScopedMutex guard(mutex_);
  if (!ready_) [[unlikely]] return VramStatus::NotReady;
  if (address < base_ || address - base_ >= bytes_) [[unlikely]] return VramStatus::BadArgument;
  const uint64_t offset = address - base_;
  const uint8_t* order = allocated_.find(offset);
  // Not an allocation, or larger than it (a smaller size is accepted: the alignment may have raised the block's order).
  if (!order || order_for(bytes) > *order) [[unlikely]] return VramStatus::NotAllocated;
  const uint32_t k = *order;
  (void)allocated_.remove(offset);
  release_locked(offset, k);
  return VramStatus::Ok;
}

VramStatus IntelXe2Vram::reserve(uint64_t address) {
  if ((address & (kVramPageBytes - 1)) != 0) [[unlikely]] return VramStatus::BadArgument;
  kernel::ScopedMutex guard(mutex_);
  if (!ready_) [[unlikely]] return VramStatus::NotReady;
  if (address < base_ || address - base_ >= bytes_) [[unlikely]] return VramStatus::BadArgument;
  const uint64_t offset = address - base_;
  if (reserved_.find(offset)) [[unlikely]] return VramStatus::AlreadyReserved;
  // The free block that holds the page, if any.
  uint32_t k = 0;
  for (; k <= max_order_; ++k) {
    const uint64_t index = offset >> (kPageShift + k);
    if (index < orders_[k].blocks && test(k, index)) break;
  }
  if (k > max_order_) [[unlikely]] return VramStatus::InUse;
  if (!reserved_.put(offset, 0)) [[unlikely]] return VramStatus::OutOfMemory;
  clear_free(k, offset >> (kPageShift + k));
  // Split the block down to the page: the halves that do not hold it stay free.
  uint64_t block = offset & ~(block_bytes(k) - 1);
  while (k > 0) {
    --k;
    const uint64_t half = block_bytes(k);
    const bool upper = (offset - block) >= half;
    set_free(k, ((upper ? block : block + half) >> (kPageShift + k)));
    block += upper ? half : 0;
  }
  return VramStatus::Ok;
}

bool IntelXe2Vram::is_reserved(uint64_t address) {
  kernel::ScopedMutex guard(mutex_);
  return ready_ && address >= base_ && reserved_.find((address - base_) & ~(kVramPageBytes - 1)) != nullptr;
}

VramStats IntelXe2Vram::stats() {
  kernel::ScopedMutex guard(mutex_);
  VramStats s;
  if (!ready_) return s;
  s.total = bytes_;
  for (uint32_t k = 0; k <= max_order_; ++k) {
    s.free += orders_[k].free * block_bytes(k);
    if (orders_[k].free) s.largest_free = block_bytes(k);
  }
  s.reserved = reserved_.count() * kVramPageBytes;
  s.allocations = static_cast<uint32_t>(allocated_.count());
  return s;
}

}  // namespace hardware::intel_xe2
