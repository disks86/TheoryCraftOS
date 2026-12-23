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

// One split virtqueue (docs/Hardware/Virtual/VirtioGpu.md section 6, "Virtqueues"): the 16-byte descriptor table, the available ring the
// driver writes and the used ring the device writes, in one DMA block. The used ring starts kCacheLineSeparation bytes apart from the rest, so
// the lines the device writes are never the lines the driver writes.
//
// Chains are taken from a free list the driver keeps in its own memory (the device can overwrite the table, never the list). add() writes the
// descriptors and the available entry; publish() moves the available index once for everything added (batched kicks) and says whether the
// device asked to be notified. take() returns finished chains and checks what the device reports: an id that is not the head of a chain in
// flight, or a written length beyond the chain's device-writable bytes, is a device error and is not used.
//
// Not synchronized: the owner (VgpuControl) serializes every call under its lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::virtio_gpu {

class VgpuVirtqueue {
 public:
  static constexpr uint16_t kMaxSize = 256;

  struct Segment {
    uint64_t bus = 0;          // device address of the bytes
    uint32_t bytes = 0;
    bool device_writes = false;
  };
  struct Used {
    uint16_t head = 0;
    uint32_t written = 0;      // bytes the device wrote into the chain's writable part
  };
  enum class Take : uint8_t { None, Done, DeviceError };

  VgpuVirtqueue() = default;
  VgpuVirtqueue(const VgpuVirtqueue&) = delete;
  VgpuVirtqueue& operator=(const VgpuVirtqueue&) = delete;

  // A queue of the largest power of two not above `max_size` and kMaxSize. False when `max_size` is 0 or memory runs out.
  [[nodiscard]] bool create(allocators::IAllocator& allocator, uint16_t max_size);
  void destroy();
  bool valid() const { return size_ != 0; }

  uint16_t size() const { return size_; }
  uint64_t descriptor_bus() const { return driver::dma_bus_address(descriptors_.data()); }
  uint64_t driver_bus() const { return driver::dma_bus_address(available_.data()); }
  uint64_t device_bus() const { return driver::dma_bus_address(used_.data()); }
  uint16_t free_count() const { return free_count_; }
  uint16_t in_flight() const { return static_cast<uint16_t>(size_ - free_count_); }

  // Places `chain` (device-readable segments first, then device-writable ones, as virtio requires) and its available entry. Empty when the
  // queue has too few free descriptors or the chain is empty or misordered.
  [[nodiscard]] Optional<uint16_t> add(ArrayView<const Segment> chain);
  // Makes every chain added since the last call visible to the device. True if the device wants a notification (it has not set NO_NOTIFY).
  [[nodiscard]] bool publish();
  // The next finished chain; its descriptors are free again. DeviceError: the device reported something impossible (counted; the entry is
  // skipped).
  Take take(Used* out);
  uint32_t device_errors() const { return device_errors_; }
  // After a device reset the device no longer holds anything: every chain in flight is free again and the rings start over.
  void forget_in_flight();

  // For tests and dumps: whether descriptor `head` is a chain head the device holds.
  bool head_in_flight(uint16_t head) const { return head < size_ && in_flight_[head]; }

 private:
  void reset_lists();

  driver::DmaBuffer memory_;
  ByteView descriptors_, available_, used_;
  uint16_t size_ = 0;
  uint16_t free_head_ = 0;
  uint16_t free_count_ = 0;
  uint16_t available_index_ = 0;   // the driver's next available index (free-running)
  uint16_t published_index_ = 0;   // the last one the device was shown
  uint16_t last_used_ = 0;         // the used index read up to
  uint32_t device_errors_ = 0;
  uint16_t next_[kMaxSize] = {};          // the driver's own free list and chain links
  uint16_t chain_length_[kMaxSize] = {};
  uint32_t writable_bytes_[kMaxSize] = {};
  bool in_flight_[kMaxSize] = {};
};

}  // namespace hardware::virtio_gpu
