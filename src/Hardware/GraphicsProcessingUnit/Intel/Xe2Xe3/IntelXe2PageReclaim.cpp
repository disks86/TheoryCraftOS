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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2PageReclaim.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Cache.hpp"

namespace hardware::intel_xe2 {

const char* reclaim_abandon_name(ReclaimAbandon reason) {
  switch (reason) {
    case ReclaimAbandon::None: return "valid";
    case ReclaimAbandon::Full: return "more than 511 pages";
    case ReclaimAbandon::UnsupportedSize: return "page size not listable";
    case ReclaimAbandon::UnwrittenEntry: return "unwritten entry";
    case ReclaimAbandon::UnlistedTable: return "table not listed";
  }
  return "unknown";
}

void Xe2PageReclaimList::add(uint64_t physical, uint8_t size_code) {
  if (reason_ != ReclaimAbandon::None) return;
  if (size_code != kReclaimCode4K && size_code != kReclaimCode64K && size_code != kReclaimCode2M) [[unlikely]] {
    abandon(ReclaimAbandon::UnsupportedSize);
    return;
  }
  if (count_ == kReclaimMaxEntries) [[unlikely]] {
    abandon(ReclaimAbandon::Full);
    return;
  }
  entries_[count_++] = reclaim_entry(physical, size_code);
}

void Xe2PageReclaimList::abandon(ReclaimAbandon reason) {
  if (reason_ == ReclaimAbandon::None) reason_ = reason;
}

void Xe2PageReclaimList::clear() {
  count_ = 0;
  reason_ = ReclaimAbandon::None;
}

bool Xe2PageReclaimList::write_to(ByteView out) const {
  if (!valid() || out.size() < bytes()) [[unlikely]] return false;
  for (uint32_t i = 0; i <= count_; ++i) {
    const uint64_t entry = i < count_ ? entries_[i] : 0;   // the all-zero terminator
    for (uint32_t b = 0; b < 8; ++b) out[uint64_t{i} * 8 + b] = static_cast<uint8_t>(entry >> (8 * b));
  }
  return true;
}

bool Xe2ReclaimPool::initialize(allocators::IAllocator& allocator, driver::DmaZone zone) {
  shutdown();
  if (!memory_.allocate(allocator, kPoolBytes, kReclaimBufferBytes, zone)) [[unlikely]] return false;
  gpu_base_ = memory_.bus();
  return true;
}

void Xe2ReclaimPool::shutdown() {
  memory_.release();
  for (uint64_t& word : used_) __atomic_store_n(&word, 0, __ATOMIC_RELAXED);
}

Optional<uint32_t> Xe2ReclaimPool::allocate() {
  if (!memory_.valid()) [[unlikely]] return {};
  for (uint32_t w = 0; w < kSlots / 64; ++w) {
    uint64_t word = __atomic_load_n(&used_[w], __ATOMIC_RELAXED);
    while (word != ~uint64_t{0}) {
      const uint32_t bit = static_cast<uint32_t>(__builtin_ctzll(~word));
      if (__atomic_compare_exchange_n(&used_[w], &word, word | (uint64_t{1} << bit), true, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        return w * 64 + bit;
      }
    }
  }
  return {};
}

void Xe2ReclaimPool::release(uint32_t slot) {
  if (slot >= kSlots) [[unlikely]] return;
  __atomic_fetch_and(&used_[slot / 64], ~(uint64_t{1} << (slot % 64)), __ATOMIC_RELEASE);
}

uint32_t Xe2ReclaimPool::in_use() const {
  uint32_t n = 0;
  for (const uint64_t& word : used_) n += static_cast<uint32_t>(__builtin_popcountll(__atomic_load_n(&word, __ATOMIC_RELAXED)));
  return n;
}

bool Xe2ReclaimPool::fill(uint32_t slot, const Xe2PageReclaimList& list) const {
  if (slot >= kSlots || !memory_.valid()) [[unlikely]] return false;
  const ByteView view = slot_view(slot);
  if (!list.write_to(view)) [[unlikely]] return false;
  driver::dma_clean(view.first(list.bytes()));
  return true;
}

uint32_t transient_display_pat_mask(uint16_t graphics_version) {
  Xe2PatTable table;
  if (!pat_table(graphics_version, &table)) [[unlikely]] return 0;
  uint32_t mask = 0;
  for (uint32_t i = 0; i < table.count; ++i) {
    if (table.listed[i] && pat_l3_policy(table.value[i]) == L3Policy::TransientDisplay) mask |= 1u << i;
  }
  return mask;
}

}  // namespace hardware::intel_xe2
