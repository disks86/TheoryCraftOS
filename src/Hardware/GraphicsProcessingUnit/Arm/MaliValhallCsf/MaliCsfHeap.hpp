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

// The tiler heaps of one VM (docs/Hardware/Arm/MaliValhallCsf.md 10.10):
//
//   - the chunk-header encoding `(chunk_va & ~0xFFF) | (chunk_size >> 12)`, used by a chunk's `next`, the free-list head of a heap context and the
//     CS heap_start / heap_end words;
//   - the heap-context pool: one buffer of 128 contexts of `align(32, L2 line)` bytes, mapped in the VM; heap `id` owns the context at
//     pool_va + id * stride, and the firmware's heap_address finds it again;
//   - create(): the checks, `initial_chunk_count` zeroed chunks linked front-first through their headers, the context zeroed; destroy();
//   - grow(): steps 1..3 of the OOM handling (the counters, the in-flight rule, max_chunks, a new chunk with a zeroed header, or none); the answer
//     to the firmware (steps 4, 5) is MaliCsfCsgSlots::answer_tiler_oom(), and step 6 (the group evicted meanwhile) is release_chunk().
//
//   MaliCsfHeapPool heaps(allocator, vm, id.l2_line_bytes());
//   if (heaps.initialize() != Status::Ok) ...
//   HeapInfo info;
//   if (heaps.create({1, 64, 2u << 20, 8}, &info) != Status::Ok) ...                       // HEAP_SET with info.context_va
//   // TILER_OOM on CS j (MaliCsfCsgSlots read the counters from the CS output):
//   GrowResult grown = heaps.grow(heap_address, vt_start, vt_end, frag_end);
//   if (grown.status != Status::Ok) -> the queue is fatal (no acknowledgement);  else answer_tiler_oom(slot, j, grown.chunk)
//
// Memory: chunks are device memory (DmaBuffer) mapped in the VM without execute permission; the CPU writes only their 64-byte headers and the
// 32-byte contexts, each cleaned to memory after the write. Locking: not synchronized; the scheduler's OOM work and the user interface's heap
// calls of one VM are serialized by the VM's owner.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::mali_csf {
class MaliCsfCsgSlots;
}

namespace hardware::mali_csf {

inline constexpr uint32_t kChunkHeaderBytes = 64;
inline constexpr uint32_t kMinChunkBytes = 128u << 10, kMaxChunkBytes = 8u << 20;
inline constexpr uint32_t kHeapContextBytes = 32, kMaxHeaps = 128;
inline constexpr uint32_t kStaleChunk = kMaxHeaps;   // the heap a stale chunk belongs to (none)

constexpr uint64_t chunk_encoding(uint64_t chunk_va, uint32_t chunk_size) { return (chunk_va & ~uint64_t{0xFFF}) | (chunk_size >> 12); }
// The context stride: 32 rounded up to the L2 line size (a power of two).
constexpr uint32_t heap_context_stride(uint32_t l2_line_bytes) {
  const uint32_t line = l2_line_bytes < kHeapContextBytes ? kHeapContextBytes : l2_line_bytes;
  return (kHeapContextBytes + line - 1) & ~(line - 1);
}
constexpr uint64_t heap_pool_bytes(uint32_t stride) { return (uint64_t{kMaxHeaps} * stride + 0xFFF) & ~uint64_t{0xFFF}; }
static_assert(heap_context_stride(64) == 64 && heap_context_stride(16) == 32 && heap_context_stride(128) == 128 && heap_pool_bytes(64) == 0x2000);
static_assert(chunk_encoding(0x1'2345'6000ull, 2u << 20) == 0x1'2345'6200ull);

struct HeapCreate {
  uint32_t initial_chunk_count = 0;   // 1..max_chunks
  uint32_t max_chunks = 0;
  uint32_t chunk_size = 0;            // multiple of 4 KiB in 128 KiB..8 MiB
  uint32_t target_in_flight = 0;      // render passes in flight before the heap stops growing
};

struct HeapInfo {
  uint32_t id = 0;
  uint64_t context_va = 0;
  uint64_t first_chunk_va = 0;
};

struct GrowResult {
  Status status = Status::Ok;   // NotFound: no pool or an unknown heap context; InvalidArgument: inconsistent counters (the queue is fatal)
  uint64_t chunk = 0;           // chunk_encoding() of the new chunk, 0 when none is given (the firmware waits or runs the OOM handler)
  bool refused_in_flight = false, refused_max = false, out_of_memory = false;   // why none was given
};

class MaliCsfHeapPool {
 public:
  MaliCsfHeapPool(allocators::IAllocator& allocator, MaliCsfVm& vm, uint32_t l2_line_bytes)
      : allocator_(allocator), vm_(vm), stride_(heap_context_stride(l2_line_bytes)), chunks_(allocator) {}
  ~MaliCsfHeapPool() { shutdown(); }
  MaliCsfHeapPool(const MaliCsfHeapPool&) = delete;
  MaliCsfHeapPool& operator=(const MaliCsfHeapPool&) = delete;

  // The context pool, mapped in the VM. Busy when done already; OutOfMemory; the VM's map status.
  [[nodiscard]] Status initialize();
  bool ready() const { return pool_va_ != 0; }
  uint64_t pool_va() const { return pool_va_; }
  uint32_t stride() const { return stride_; }

  // InvalidArgument for a rule of 10.10 broken; Busy when all 128 heaps exist; OutOfMemory (nothing is left allocated or mapped); NotFound
  // without initialize().
  [[nodiscard]] Status create(const HeapCreate& request, HeapInfo* out);
  // Frees every chunk of heap `id`. NotFound for a heap that does not exist.
  [[nodiscard]] Status destroy(uint32_t id);
  // The heap of a context VA the firmware reports (heap_address), if it is one.
  [[nodiscard]] bool heap_of(uint64_t context_va, uint32_t* id) const;
  uint32_t chunk_count(uint32_t id) const { return id < kMaxHeaps && heaps_[id].used ? heaps_[id].chunks : 0; }

  // 10.10 OOM steps 2, 3 for the heap whose context is at `heap_address`.
  [[nodiscard]] GrowResult grow(uint64_t heap_address, uint32_t vt_start, uint32_t vt_end, uint32_t frag_end);
  // Step 6: the group was evicted while the chunk was allocated; the chunk given by grow() is freed again. NotFound when no such chunk exists.
  [[nodiscard]] Status release_chunk(uint32_t id, uint64_t chunk);

  // Destroys every heap and the pool, stale chunks included. Called when the VM is no longer on an AS (or the GPU is off).
  void shutdown();
  // Chunks whose unmap found the MMU stuck: their memory is kept (the GPU's TLB may still reach it until the reset) until shutdown().
  uint32_t stale_chunks() const { return stale_; }

 private:
  struct Chunk {
    driver::DmaBuffer buffer;
    uint64_t va = 0;
    uint32_t heap = 0;
  };
  struct Heap {
    bool used = false;
    uint32_t chunk_size = 0, max_chunks = 0, target_in_flight = 0, chunks = 0;
  };
  // A zeroed chunk of `bytes` mapped in the VM with `next` in its header. OutOfMemory or the map status; nothing is left on failure.
  [[nodiscard]] Status add_chunk(uint32_t heap, uint32_t bytes, uint64_t next, uint64_t* va);
  void free_chunk_at(uint64_t index);
  void free_heap_chunks(uint32_t heap);

  allocators::IAllocator& allocator_;
  MaliCsfVm& vm_;
  uint32_t stride_;
  driver::DmaBuffer pool_;
  uint64_t pool_va_ = 0;
  List<Chunk> chunks_;
  uint32_t stale_ = 0;
  Heap heaps_[kMaxHeaps];
};

// The OOM work for TILER_OOM on queue `cs` of `slot` (10.10 steps 1..6): the counters, grow(), then the answer to the firmware. Ok: answered (with
// a chunk or with none, `*chunk` says which). NotFound / InvalidArgument (grow's): the queue is to be marked fatal and a tick run, the event is left
// unacknowledged. Lost: the group left its slot (or the queue its group) meanwhile: the new chunk was freed again and nothing was answered.
[[nodiscard]] Status handle_tiler_oom(MaliCsfCsgSlots& slots, MaliCsfHeapPool& heaps, uint32_t slot, uint32_t cs, uint64_t* chunk);

}  // namespace hardware::mali_csf
