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
// The memory and the batches of the kernel's 3D device (IntelXe2GraphicsDevice; docs/Hardware/Intel/Xe2Xe3.md 9.3, 9.5, 9.6, 10.6,
// 11.6) over the xe backend (IntelXe2XeBackend), the same path user space takes:
//
//   - one address space of its own (scratch page behind unmapped addresses) and one render exec queue on the primary GT;
//   - memory: backend objects in system memory only (so they never move or get purged, and the kernel's views of them stay valid),
//     CPU-cached, bound at addresses handed out upwards from 4 GiB (64 KiB aligned, 2 MiB aligned when an object is that large, so
//     the backend can use its 64 KiB and 2 MiB pages) with the PAT's write-back index (9.5). Addresses are not reused: the space is
//     2^48 bytes, and allocate() refuses with OutOfMemory once it is used up;
//   - batches: copied into a batch object with MI_BATCH_BUFFER_END and 4096 bytes of padding behind the end (11.6: the command
//     streamer's prefetch must not run past mapped memory), run as one exec job, waited for. A job that fails or does not end in
//     `job_timeout_us` is reported; a queue the backend banned (a hang, a reset) is replaced by a new one before the next batch.
//
// The CPU writes through cached mappings: the caller cleans what it wrote before a batch and invalidates what the GPU wrote before it
// reads (Xe2GpuMemory::clean, invalidate). Not thread-safe: one user (the 3D device, serialised by ScheduledDevice).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2XeBackend.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xe2 {

inline constexpr uint64_t kXe2RenderVaBase = uint64_t{1} << 32;
inline constexpr uint64_t kXe2RenderVaEnd = uint64_t{1} << 47;   // canonical lower half of the 48-bit space
inline constexpr uint64_t kXe2RenderPrefetchPad = 4096;         // 11.6, render engine
inline constexpr uint64_t kXe2RenderJobTimeoutUs = 6'000'000;   // past the backend's own 5 s job timeout (10.6)
inline constexpr uint64_t kXe2RenderPollUs = 50;

enum class Xe2RenderStatus : uint8_t {
  Ok,
  NotReady,      // initialize() has not succeeded
  Invalid,       // a size of 0, an alignment that is not a power of two, a batch longer than the batch object
  OutOfMemory,   // the backend has no memory, or the address space is used up
  Failed,        // the backend refused the job, or the GPU did not complete it (a hang, a reset, a banned queue)
  TimedOut,      // the job did not end in time
};
const char* xe2_render_status_name(Xe2RenderStatus status);

// GPU memory of the 3D device: one backend object bound at `gpu`.
struct Xe2GpuMemory {
  explicit Xe2GpuMemory(allocators::IAllocator& allocator) : chunks(allocator) {}
  Xe2GpuMemory(const Xe2GpuMemory&) = delete;
  Xe2GpuMemory& operator=(const Xe2GpuMemory&) = delete;

  uint64_t object = 0;      // the backend's token (0: nothing)
  uint64_t gpu = 0;         // the GPU virtual address
  uint64_t bytes = 0;       // the bound size (whole pages)
  List<ByteView> chunks;    // the kernel's views, kXeSystemChunkBytes each

  bool valid() const { return object != 0; }
  // `count` bytes from `offset` when they lie in one chunk (always true for an object of at most one chunk).
  [[nodiscard]] bool view(uint64_t offset, uint64_t count, ByteView* out) const;
  // The 4-byte-aligned dwords from `offset` (see view()).
  [[nodiscard]] bool dwords(uint64_t offset, uint64_t count, ArrayView<uint32_t>* out) const;
  // Writes the CPU's cached lines back to memory / drops them so that the GPU's writes are seen.
  void clean() const;
  void invalidate() const;
};

struct Xe2RenderQueueConfig {
  uint8_t pat_index = 0;           // 9.5: the driver's write-back index of the graphics version
  uint32_t batch_dwords = 16384;   // the longest batch, MI_BATCH_BUFFER_END not counted
  uint64_t job_timeout_us = kXe2RenderJobTimeoutUs;
  bool poll_backend = false;       // the backend has no worker: call its poll() while waiting
};

class IntelXe2RenderQueue {
 public:
  IntelXe2RenderQueue(allocators::IAllocator& allocator, IntelXe2XeBackend& backend, driver::ITimeSource& time,
                      const Xe2RenderQueueConfig& config);
  ~IntelXe2RenderQueue();
  IntelXe2RenderQueue(const IntelXe2RenderQueue&) = delete;
  IntelXe2RenderQueue& operator=(const IntelXe2RenderQueue&) = delete;

  // The address space, the exec queue and the batch object. Everything made is given back on failure.
  [[nodiscard]] Xe2RenderStatus initialize();
  bool ready() const { return ready_; }

  // `bytes` (rounded up to whole pages) of zeroed memory, mapped. `out` must be empty.
  [[nodiscard]] Xe2RenderStatus allocate(uint64_t bytes, uint64_t alignment, Xe2GpuMemory& out);
  // Unmaps and frees it (nothing for an empty one); `memory` is empty afterwards. The GPU must be done with it (every batch is
  // waited for, so it is whenever no batch is running).
  void release(Xe2GpuMemory& memory);

  // Runs `commands` (without the MI_BATCH_BUFFER_END) and waits for the GPU to finish them.
  [[nodiscard]] Xe2RenderStatus run(ArrayView<const uint32_t> commands);

  uint32_t max_batch_dwords() const { return config_.batch_dwords; }
  uint64_t vm_token() const { return vm_; }
  uint64_t queue_token() const { return queue_; }
  uint64_t batch_address() const { return batch_.gpu; }
  uint64_t batches_run() const { return batches_; }
  uint64_t queues_replaced() const { return replaced_; }
  allocators::IAllocator& allocator() { return allocator_; }

 private:
  [[nodiscard]] Xe2RenderStatus wait(const SharedPointer<intel_mem::IntelMemDmaFence>& fence);
  [[nodiscard]] Xe2RenderStatus bind(uint64_t object, uint64_t start, uint64_t bytes, bool map);
  [[nodiscard]] Xe2RenderStatus make_queue();
  void drop_queue();

  allocators::IAllocator& allocator_;
  IntelXe2XeBackend& backend_;
  driver::ITimeSource& time_;
  Xe2RenderQueueConfig config_;
  uint64_t vm_ = 0, queue_ = 0;
  Xe2GpuMemory batch_;
  uint64_t next_va_ = kXe2RenderVaBase;
  uint64_t batches_ = 0, replaced_ = 0;
  bool ready_ = false;
};

}  // namespace hardware::intel_xe2
