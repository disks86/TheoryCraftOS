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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVirtqueue.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuShared.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuTransportRegisters.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::virtio_gpu {

using namespace wire;

namespace {
// Offsets inside the rings.
constexpr uint32_t kRingFlags = 0, kRingIndex = 2, kRingEntries = 4;
constexpr uint32_t kUsedEntryBytes = 8;
constexpr uint64_t round_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
}  // namespace

bool VgpuVirtqueue::create(allocators::IAllocator& allocator, uint16_t max_size) {
  destroy();
  if (max_size == 0) [[unlikely]] return false;
  uint16_t size = kMaxSize;
  while (size > max_size) size = static_cast<uint16_t>(size >> 1);
  const uint64_t descriptor_bytes = uint64_t{size} * kDescBytes;
  const uint64_t available_bytes = kRingEntries + 2ull * size + 2;   // flags, idx, ring, used_event
  const uint64_t used_bytes = kRingEntries + uint64_t{kUsedEntryBytes} * size + 2;
  const uint64_t used_at = round_up(descriptor_bytes + available_bytes, kCacheLineSeparation);
  if (!memory_.allocate(allocator, used_at + used_bytes, 4096, driver::DmaZone::Anywhere)) [[unlikely]] return false;
  static_assert(kCacheLineSeparation % kDescAlign == 0 && kCacheLineSeparation % kUsedAlign == 0);
  const ByteView all = memory_.view();
  descriptors_ = all.subview(0, descriptor_bytes);
  available_ = all.subview(descriptor_bytes, available_bytes);
  used_ = all.subview(used_at, used_bytes);
  size_ = size;
  reset_lists();
  return true;
}

void VgpuVirtqueue::destroy() {
  memory_.release();
  descriptors_ = available_ = used_ = ByteView();
  size_ = 0;
  free_count_ = 0;
}

void VgpuVirtqueue::reset_lists() {
  for (uint16_t i = 0; i < size_; ++i) {
    next_[i] = static_cast<uint16_t>(i + 1);
    chain_length_[i] = 0;
    writable_bytes_[i] = 0;
    in_flight_[i] = false;
  }
  free_head_ = 0;
  free_count_ = size_;
  available_index_ = published_index_ = last_used_ = 0;
  memory_.view().fill(0);
}

void VgpuVirtqueue::forget_in_flight() {
  if (size_ != 0) reset_lists();
}

Optional<uint16_t> VgpuVirtqueue::add(ArrayView<const Segment> chain) {
  if (chain.empty() || chain.size() > free_count_) return Optional<uint16_t>();   // full: the caller waits for completions
  bool writing = false;
  uint64_t writable = 0;
  for (const Segment& s : chain) {
    if (s.bytes == 0 || (writing && !s.device_writes)) [[unlikely]] return Optional<uint16_t>();   // readable parts must come first
    writing = s.device_writes;
    if (s.device_writes) writable += s.bytes;
  }
  if (writable > 0xFFFF'FFFFull) [[unlikely]] return Optional<uint16_t>();
  const uint16_t head = free_head_;
  uint16_t at = head;
  for (uint64_t i = 0; i < chain.size(); ++i) {
    const Segment& s = chain[i];
    const bool last = i + 1 == chain.size();
    const uint16_t following = next_[at];
    const uint64_t base = uint64_t{at} * kDescBytes;
    uint16_t flags = s.device_writes ? kDescWrite : 0;
    flags = static_cast<uint16_t>(flags | (last ? 0 : kDescNext));
    shared::store64(descriptors_, base + 0, s.bus);
    shared::store32(descriptors_, base + 8, s.bytes);
    shared::store16(descriptors_, base + 12, flags);
    shared::store16(descriptors_, base + 14, last ? 0 : following);
    if (!last) at = following;
    else free_head_ = following;
  }
  free_count_ = static_cast<uint16_t>(free_count_ - chain.size());
  chain_length_[head] = static_cast<uint16_t>(chain.size());
  writable_bytes_[head] = static_cast<uint32_t>(writable);
  in_flight_[head] = true;
  shared::store16(available_, kRingEntries + 2ull * (available_index_ & (size_ - 1)), head);
  available_index_ = static_cast<uint16_t>(available_index_ + 1);
  return Optional<uint16_t>(head);
}

bool VgpuVirtqueue::publish() {
  if (available_index_ == published_index_) return false;
  shared::store16_release(available_, kRingIndex, available_index_);   // the entries and descriptors are visible before the index
  published_index_ = available_index_;
  shared::full_barrier();   // the index store before the flag load (section 6: the device sets NO_NOTIFY in the used ring)
  return (shared::load16(used_, kRingFlags) & kUsedNoNotify) == 0;
}

VgpuVirtqueue::Take VgpuVirtqueue::take(Used* out) {
  if (size_ == 0) return Take::None;
  const uint16_t device_index = shared::load16_acquire(used_, kRingIndex);   // entries are read after the index
  if (device_index == last_used_) return Take::None;
  // The device may not report more entries than chains are in flight.
  if (static_cast<uint16_t>(device_index - last_used_) > in_flight()) [[unlikely]] {
    ++device_errors_;
    last_used_ = device_index;
    return Take::DeviceError;
  }
  const uint64_t entry = kRingEntries + uint64_t{kUsedEntryBytes} * (last_used_ & (size_ - 1));
  const uint32_t id = shared::load32(used_, entry);
  const uint32_t written = shared::load32(used_, entry + 4);
  last_used_ = static_cast<uint16_t>(last_used_ + 1);
  if (id >= size_ || !in_flight_[id] || written > writable_bytes_[id]) [[unlikely]] {
    ++device_errors_;
    return Take::DeviceError;
  }
  // Back onto the free list, following the driver's own links.
  uint16_t last = static_cast<uint16_t>(id);
  for (uint16_t i = 1; i < chain_length_[id]; ++i) last = next_[last];
  next_[last] = free_head_;
  free_head_ = static_cast<uint16_t>(id);
  free_count_ = static_cast<uint16_t>(free_count_ + chain_length_[id]);
  in_flight_[id] = false;
  out->head = static_cast<uint16_t>(id);
  out->written = written;
  return Take::Done;
}

}  // namespace hardware::virtio_gpu
