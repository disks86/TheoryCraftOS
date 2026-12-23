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

// Buffer objects of the msm interface (docs/Hardware/Qualcomm/AdrenoA4xx.md 9, 10, 17) on top of AdrenoA4xxGpu: GEM_NEW with a cache mode, GEM_INFO,
// the CPU view, GEM_CPU_PREP / GEM_CPU_FINI, GEM_CLOSE, and GEM_SUBMIT with its buffer list (READ / WRITE), command buffers given as (buffer, offset,
// size) and relocation lists, with implicit synchronisation through each buffer's last fences.
//
//   AdrenoA4xxBufferObjects objects(gpu, allocator);
//   uint32_t handle;
//   if (objects.create(65536, BoCache::WriteCombined, &handle) != BoError::None) ...
//   ByteView cpu = objects.cpu_view(handle);           // write commands
//   BoSubmitBuffer list[] = {{handle, kBoRead}};
//   BoCommand command{CommandBufferType::Buffer, 0, 0, bytes, {}};
//   uint64_t fence;
//   if (objects.submit({list, {&command, 1}, 0}, &fence) != BoError::None) ...
//   if (objects.cpu_prep(handle, kPrepRead, 1'000'000) != BoError::None) ...   // waits for the GPU's writes, then invalidates
//
// The GPU is not coherent with the CPU caches (9), and every buffer here is cacheable CPU memory (driver::DmaBuffer has no write-combined mapping:
// status file, integration request 8). The two cache modes keep their msm meaning with explicit maintenance:
//   - WriteCombined: what the CPU wrote is what the GPU sees at the next submit (every WriteCombined buffer of a submit is cleaned before the ring is
//     written) and what the GPU wrote is what the CPU sees after cpu_prep (invalidated after the wait). No call is needed in between, as with a real
//     write-combined mapping.
//   - Cached: the KGSL rule (IOCTL_KGSL_GPUMEM_SYNC_CACHE): cpu_prep invalidates after the wait, cpu_fini cleans. A CPU write to a cached buffer that is
//     not followed by cpu_fini is not seen by the GPU.
// Relocations written by the kernel into a command buffer are cleaned whatever the mode.
//
// Error values follow the msm ioctls: Invalid = EINVAL, NoEntry = ENOENT (no such handle), Busy = EBUSY (NOSYNC and still in use), TimedOut =
// ETIMEDOUT, OutOfMemory = ENOMEM; the submit errors of AdrenoA4xxGpu are passed through (Stopped and NoPower = EIO, QueueFull and RingStuck =
// EAGAIN in a ioctl layer).
//
// Not here: fence file descriptors (MSM_SUBMIT_FENCE_FD_IN/OUT), sync objects and SUBMITQUEUE_NEW belong to the layer that owns file descriptors
// (status file, integration request 8); a submit carries the fence number that WAIT_FENCE takes (AdrenoA4xxGpu::wait).
//
// Locking: one mutex for the table, never held while waiting for a fence (submit holds it while the GPU writes the ring, as the msm submit lock
// is held). Lock order: this table's mutex -> the GPU's.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxGpu.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a4xx {

enum class BoCache : uint8_t { WriteCombined, Cached };   // MSM_BO_WC, MSM_BO_CACHED

enum class BoError : uint8_t { None, Invalid, NoEntry, Busy, TimedOut, OutOfMemory, Stopped, QueueFull, NoPower, RingStuck };
const char* bo_error_name(BoError error);

// Buffer-list flags (MSM_SUBMIT_BO_READ / WRITE). MSM_SUBMIT_BO_DUMP (0x4, "put this buffer in the crash dump") is refused: the crash dump holds
// registers and shader memory only.
inline constexpr uint32_t kBoRead = 0x1, kBoWrite = 0x2;
// cpu_prep operations (MSM_PREP_READ / WRITE / NOSYNC / BOOST).
inline constexpr uint32_t kPrepRead = 0x1, kPrepWrite = 0x2, kPrepNoSync = 0x4, kPrepBoost = 0x8;

inline constexpr uint32_t kMaxSubmitBuffers = 1024;
inline constexpr uint32_t kMaxBufferObjects = (1u << 20) - 1;   // handle index bits
inline constexpr uint64_t kBoPageBytes = 4096;

struct BoInfo {
  uint32_t gpu = 0;      // GEM_INFO IOVA: 32 bits on A4xx
  uint64_t bytes = 0;    // the size, rounded up to whole pages
  BoCache cache = BoCache::WriteCombined;
  uint64_t last_read_fence = 0, last_write_fence = 0;   // the fences of the last submits that used it (0: never)
};

struct BoSubmitBuffer {
  uint32_t handle = 0;
  uint32_t flags = 0;    // kBoRead | kBoWrite; 0 counts as a read
};

// One relocation (struct drm_msm_gem_submit_reloc): the dword at `submit_offset` bytes into the command's buffer becomes
// low 32 bits of ((address of buffer `reloc_index` + reloc_offset) shifted left by `shift`, or right by -shift) | or_value.
struct BoRelocation {
  uint32_t submit_offset = 0;
  uint32_t or_value = 0;
  int32_t shift = 0;
  uint32_t reloc_index = 0;
  uint64_t reloc_offset = 0;
};

struct BoCommand {
  CommandBufferType type = CommandBufferType::Buffer;
  uint32_t submit_index = 0;    // into BoSubmit::buffers
  uint32_t submit_offset = 0;   // bytes into that buffer, 4-aligned
  uint32_t size = 0;            // bytes, a non-zero multiple of 4
  ArrayView<const BoRelocation> relocations;
};

struct BoSubmit {
  ArrayView<const BoSubmitBuffer> buffers;
  ArrayView<const BoCommand> commands;   // 1 .. kMaxCommandBuffers
  uint32_t context = 0;                  // the submitting context (ContextRestore buffers)
};

class AdrenoA4xxBufferObjects {
 public:
  AdrenoA4xxBufferObjects(AdrenoA4xxGpu& gpu, allocators::IAllocator& allocator)
      : gpu_(gpu), allocator_(allocator), objects_(allocator), slots_(allocator), free_(allocator) {}
  // Waits (bounded by the GPU's hang check) for every buffer still in use, then gives them all back. Destroy it while the GPU is running or after
  // stop(), never in between from another thread.
  ~AdrenoA4xxBufferObjects();
  AdrenoA4xxBufferObjects(const AdrenoA4xxBufferObjects&) = delete;
  AdrenoA4xxBufferObjects& operator=(const AdrenoA4xxBufferObjects&) = delete;

  // GEM_NEW: `bytes` rounded up to whole pages, zeroed, below 4 GiB. Invalid for 0 or more than the 32-bit address space.
  [[nodiscard]] BoError create(uint64_t bytes, BoCache cache, uint32_t* handle);
  // GEM_CLOSE: the handle is gone at once; the memory goes back when the GPU no longer uses it.
  [[nodiscard]] BoError close(uint32_t handle);
  // GEM_INFO.
  [[nodiscard]] BoError info(uint32_t handle, BoInfo* out);
  // The CPU's view (the mmap of the msm interface); empty for a bad handle. Valid until close().
  ByteView cpu_view(uint32_t handle);
  // GEM_CPU_PREP: waits for the last write (kPrepRead) or for every use (kPrepWrite) up to `timeout_us`, or with kPrepNoSync answers Busy instead of
  // waiting; then invalidates the CPU caches over the buffer. kPrepBoost raises the GPU clock first. Unknown bits are Invalid.
  [[nodiscard]] BoError cpu_prep(uint32_t handle, uint32_t op, uint64_t timeout_us);
  // GEM_CPU_FINI: cleans the CPU caches over the buffer, so the GPU sees what the CPU wrote.
  [[nodiscard]] BoError cpu_fini(uint32_t handle);
  // GEM_SUBMIT (see the header comment). On any validation error nothing is written to the ring; relocations already applied stay applied.
  [[nodiscard]] BoError submit(const BoSubmit& submit, uint64_t* fence);

  uint32_t live() const { return live_count_; }        // open handles
  uint32_t retiring() const { return zombie_count_; }   // closed, memory still held for the GPU

 private:
  struct Object {
    GpuBuffer buffer;
    BoCache cache = BoCache::WriteCombined;
    uint64_t last_read = 0, last_write = 0;
    uint64_t mark = 0;      // the submit that last listed it (duplicates in one list are refused)
    bool closed = false;
  };
  struct Slot {
    Object* object = nullptr;
    uint16_t generation = 0;
  };

  Object* lookup_locked(uint32_t handle);
  bool finished(uint64_t fence);
  void reap_locked();
  void free_object_locked(Object* object);

  AdrenoA4xxGpu& gpu_;
  allocators::IAllocator& allocator_;
  kernel::Mutex mutex_;
  Hive<Object> objects_;
  List<Slot> slots_;
  List<uint32_t> free_;    // slot indices to reuse, most recent last (LIFO)
  uint32_t live_count_ = 0, zombie_count_ = 0;
  uint64_t submit_mark_ = 0;
};

}  // namespace hardware::adreno_a4xx
