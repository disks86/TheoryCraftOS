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

// Long-lived machine code in the USC heap (Agx.md 9.2, 11.2, 18 items 3 and 5): the linked programs of pipelines and the helper program
// stay in GPU memory for as long as their owner lives, unlike the per-submit AgxArena. A program is placed on a 128-byte boundary in a
// chunk of the USC heap (one AgxClient buffer, sub-allocated with a RangeAllocator); a program larger than a chunk gets a chunk of its
// own. Programs are written once through the buffer's pages (the GPU reads them only after the submit that names them) and freed with
// free(); a chunk that becomes empty is kept for the next program, release_all() gives every chunk back.
//
// The code is followed by at least 128 bytes inside its range that nothing else uses: the USC prefetches past a program's last stop
// (Mesa pads the end with eight traps, which the backend writes, and leaves room after it).
//
// Not thread-safe: the 3D device serializes its callers (AgxClient.hpp).
#pragma once
#include <stdint.h>
#include "AgxClient.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::agx {

inline constexpr uint64_t kAgxCodeChunkBytes = 256 * 1024;
inline constexpr uint64_t kAgxCodeAlignment = 128;
inline constexpr uint64_t kAgxCodeTailBytes = 128;   // free bytes kept after each program (prefetch)
inline constexpr uint32_t kAgxCodeChunks = 256;
inline constexpr uint32_t kAgxCodeRangesPerChunk = 256;

// One program in the heap.
struct AgxCode {
  uint64_t gpu = 0;          // 0: none
  uint32_t usc_offset = 0;   // from usc_exec_base (what USC records and helper fields take)
  uint32_t bytes = 0;
  bool valid() const { return gpu != 0; }
};

class AgxCodeHeap {
 public:
  AgxCodeHeap(allocators::IAllocator& allocator, AgxClient& client, uint64_t chunk_bytes = kAgxCodeChunkBytes)
      : allocator_(allocator), client_(client), chunk_bytes_(chunk_bytes), chunks_(allocator) {}
  ~AgxCodeHeap() { release_all(); }
  AgxCodeHeap(const AgxCodeHeap&) = delete;
  AgxCodeHeap& operator=(const AgxCodeHeap&) = delete;

  // Copies `code` (nonempty, at most 4 GiB) into the heap. Invalid for empty code; OutOfMemory when the client cannot allocate a chunk
  // or kAgxCodeChunks are in use. On failure `*out` is empty and nothing stays allocated.
  [[nodiscard]] Status upload(ConstByteView code, AgxCode* out);
  // Frees the program (no-op for an empty one) and empties it. A program this heap did not hand out is left alone (returns false).
  bool free(AgxCode& code);
  // Reads a program back (tests, disassembly). Range when [offset, offset + out.size()) is outside it.
  [[nodiscard]] Status read(const AgxCode& code, uint64_t offset, ByteView out) const;
  // Frees every chunk; programs handed out become invalid.
  void release_all();

  uint32_t chunk_count() const { return static_cast<uint32_t>(chunks_.count()); }
  uint32_t program_count() const;

 private:
  struct Chunk {
    AgxClientBuffer buffer;
    RangeAllocator<kAgxCodeRangesPerChunk> ranges;
    uint32_t programs = 0;
  };
  [[nodiscard]] Chunk* chunk_of(uint64_t gpu) const;

  allocators::IAllocator& allocator_;
  AgxClient& client_;
  uint64_t chunk_bytes_;
  List<UniquePointer<Chunk>> chunks_;
};

}  // namespace hardware::agx
