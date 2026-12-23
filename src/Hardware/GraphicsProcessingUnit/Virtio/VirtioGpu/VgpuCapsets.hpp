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

// GET_CAPSET (docs/Hardware/Virtual/VirtioGpu.md sections 10 and 17, GET_CAPS): the data of one capability set at one version, fetched once
// and cached per (id, version) because it does not change.
//
// Rules (section 10 and the GET_CAPS ioctl of section 17):
//  - a request for a version above the capset's max_version, or for an ID the device did not report, is refused before anything is sent;
//  - the response is sized from GET_CAPSET_INFO's max_size (24-byte header plus max_size bytes); a response that does not fit the command
//    slot is received into a DMA buffer chained after the slot's header part;
//  - the wait is 5 s; a timeout is reported (the ioctl's EBUSY) and the buffer the device may still write is kept until the device is reset;
//  - the caller gets min(its size, max_size) bytes.
//
// Threads: one kernel::Mutex over the cache, held while a capset is fetched (fetches are rare and serialized, as in the Linux driver).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuDevice.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::virtio_gpu {

class VgpuCapsets {
 public:
  enum class Result : uint8_t {
    Ok,
    BadRequest,     // an empty destination (the ioctl's EINVAL for size 0)
    NoCapsets,      // the device reported none, or they were discarded (ENOSYS)
    Unknown,        // no capset of that ID with max_version at least the version asked for (EINVAL)
    Timeout,        // no answer within 5 s (EBUSY)
    DeviceError,    // an error answer, a wrong type or a short answer
    OutOfMemory,
    NotRunning,
  };
  static const char* result_name(Result result);
  static constexpr uint32_t kCacheEntries = 16;
  static constexpr uint32_t kHeldBuffers = 4;
  static constexpr uint64_t kTimeoutUs = 5'000'000;

  VgpuCapsets(VgpuDevice& device, allocators::IAllocator& allocator) : device_(device), allocator_(allocator) {}
  VgpuCapsets(const VgpuCapsets&) = delete;
  VgpuCapsets& operator=(const VgpuCapsets&) = delete;

  // Copies the capset's data into `out`: min(out.size(), max_size) bytes, their number in *copied.
  [[nodiscard]] Result get(uint32_t id, uint32_t version, ByteView out, uint32_t* copied);
  // The max_size of capset `id` (0 if the device has none of that ID).
  uint32_t max_size(uint32_t id) const;
  // GET_CAPSET_INFO's answer for capset `id`; false if the device reported none of that ID.
  bool info(uint32_t id, VgpuCapsetInfo* out) const { return find_info(id, out); }
  allocators::IAllocator& allocator() const { return allocator_; }
  // After the device was reset (stop, resume): the buffers it held are freed. The cache is kept unless `forget` (a resumed device may be a
  // different host: the caller that knows clears it).
  void device_reset(bool forget);
  uint32_t cached() const;
  uint32_t fetches() const { return __atomic_load_n(&fetches_, __ATOMIC_RELAXED); }

 private:
  struct Entry {
    uint32_t id = 0, version = 0;
    Optional<ByteBuffer> data;
  };
  bool find_info(uint32_t id, VgpuCapsetInfo* out) const;
  Result fetch_locked(const VgpuCapsetInfo& info, uint32_t version, ByteBuffer& out);

  VgpuDevice& device_;
  allocators::IAllocator& allocator_;
  mutable kernel::Mutex lock_;
  Entry entries_[kCacheEntries];
  driver::DmaBuffer held_[kHeldBuffers];
  uint32_t fetches_ = 0;
};

}  // namespace hardware::virtio_gpu
