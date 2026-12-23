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

// The heaps of GPU-visible kernel objects (Agx.md 9.1.5, 9.1.6, 10.10): a range of a UAT address space that grows in chunks of device
// memory, each mapped with one protection, and hands out 0x80-byte granular pieces of them.
//
// A piece never straddles two chunks (each chunk is its own block of memory, so only a piece inside one chunk has a contiguous CPU view).
// A heap whose objects the firmware may cache (the private and GPU read-only kernel heaps, 10.10) keeps freed pieces aside until the owner
// has flushed the firmware's object cache: flush_wanted() says when the 16 MiB / 2048-object limit is passed, release_pending() makes them
// reusable after the flush completed.
//
// Not synchronized: the owner (the firmware address space or the VM) serializes every call. allocate() allocates and maps, so not under a
// spin lock or in an interrupt routine.
#pragma once
#include <stdint.h>
#include "AgxStatus.hpp"
#include "AgxUat.hpp"
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/RangeAllocator.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::agx {

// Maps and unmaps in one UAT address space, with the TLB maintenance that space needs (9.1.4). Implemented by the firmware address space
// (context 0) and by each user VM.
class IAgxMapper {
 public:
  // Maps [va, va + bytes) to [physical, ...) (`repeat`: the single page at `physical` over the whole range). Busy when part is mapped.
  [[nodiscard]] virtual Status map(uint64_t va, uint64_t physical, uint64_t bytes, uat::Protection protection, bool repeat) = 0;
  // Unmaps [va, va + bytes) and invalidates the TLB for it.
  [[nodiscard]] virtual Status unmap(uint64_t va, uint64_t bytes) = 0;

 protected:
  constexpr IAgxMapper() = default;
  ~IAgxMapper() = default;
};

// A piece of a heap: its GPU (or firmware) virtual address and where the CPU sees it.
struct AgxAllocation {
  uint64_t gpu = 0;
  ByteView cpu;
  bool valid() const { return gpu != 0; }
};

class AgxHeap {
 public:
  static constexpr uint64_t kGranule = 0x80;                     // 9.1.5: 0x80-byte granularity
  static constexpr uint64_t kFlushBytes = uint64_t{16} << 20;    // 10.10: flush the object cache past 16 MiB ...
  static constexpr uint64_t kFlushObjects = 2048;                // ... or 2048 freed objects
  static constexpr uint32_t kPiecesPerChunk = 512;               // records per chunk; a full chunk makes the heap grow
  static constexpr uint64_t kMaxAlignment = 0x8000;              // the 32 KiB tiler page (10.13), the per-VM heaps' minimum (9.1.6)

  struct Config {
    uint64_t base = 0;            // the heap's range, 16 KiB aligned
    uint64_t bytes = 0;
    uint64_t chunk_bytes = 0;     // growth step, a multiple of 16 KiB
    uat::Protection protection = uat::Protection::FwPrivateRw;
    bool deferred_free = false;   // freed pieces wait for the firmware's object-cache flush (10.10)
  };

  AgxHeap(allocators::IAllocator& allocator, IAgxMapper& mapper, const Config& config)
      : allocator_(allocator), mapper_(mapper), config_(config), chunks_(allocator), pending_(allocator), next_va_(config.base) {}
  ~AgxHeap() { shutdown(); }
  AgxHeap(const AgxHeap&) = delete;
  AgxHeap& operator=(const AgxHeap&) = delete;

  // Invalid when the configuration is not usable (unaligned range or chunk size, empty range, a range that wraps).
  [[nodiscard]] bool valid() const;

  // `bytes` (rounded up to 0x80) aligned to `alignment` (a power of two, at least 0x80, at most 32 KiB), zeroed. OutOfMemory when the
  // range is used up or memory runs out; Invalid for a bad size or alignment.
  [[nodiscard]] Status allocate(uint64_t bytes, uint64_t alignment, AgxAllocation* out);
  // Gives a piece back by its GPU address. Invalid when no piece starts there. With deferred_free the piece is kept until release_pending().
  [[nodiscard]] Status free(uint64_t gpu);
  // Whether a heap with deferred frees has passed the flush limits of 10.10.
  bool flush_wanted() const { return pending_bytes_ > kFlushBytes || pending_.count() > kFlushObjects; }
  // After the firmware's object cache was flushed: every piece freed before makes room again.
  void release_pending();
  // Unmaps every chunk and frees the memory. Only when the firmware can no longer use the heap (stopped, or the context unbound).
  void shutdown();

  // Where the CPU sees [gpu, gpu + bytes), if that lies inside one chunk.
  ByteView cpu_view(uint64_t gpu, uint64_t bytes) const;
  uint64_t chunk_count() const { return chunks_.count(); }
  uint64_t mapped_bytes() const { return mapped_bytes_; }
  uint64_t live_pieces() const { return live_pieces_; }
  uint64_t pending_pieces() const { return pending_.count(); }
  uint64_t pending_bytes() const { return pending_bytes_; }
  const Config& config() const { return config_; }

 private:
  struct Chunk {
    uint64_t va = 0;
    uint64_t bytes = 0;
    uint8_t* memory = nullptr;   // device memory from the allocator, owned
    RangeAllocator<kPiecesPerChunk> pieces;
  };

  Chunk* chunk_of(uint64_t gpu) const;
  [[nodiscard]] Status grow(uint64_t bytes, uint64_t alignment, Chunk** out);
  void destroy_chunk(Chunk& chunk, bool unmap);

  allocators::IAllocator& allocator_;
  IAgxMapper& mapper_;
  Config config_;
  List<UniquePointer<Chunk>> chunks_;   // in ascending address order (chunks are only appended at next_va_)
  List<uint64_t> pending_;              // GPU addresses of pieces freed while the firmware may cache them
  uint64_t next_va_;
  uint64_t mapped_bytes_ = 0, live_pieces_ = 0, pending_bytes_ = 0;
};

}  // namespace hardware::agx
