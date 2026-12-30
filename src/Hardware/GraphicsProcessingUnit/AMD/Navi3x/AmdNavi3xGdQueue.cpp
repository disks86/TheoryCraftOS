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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGdQueue.hpp"

namespace hardware::amd_navi3x {

namespace {

bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

// The block inside a GTT buffer that starts `offset` bytes into it.
GdMemory block_of(const GttBuffer& buffer, uint64_t offset, uint64_t bytes) {
  GdMemory m;
  m.cpu = buffer.cpu.subview(offset, bytes);
  m.gpu = buffer.gpu + offset;
  return m;
}

}  // namespace

// ------------------------------------------------------------------------------------------------------------------------- adapters

bool AmdNavi3xGdKernelGtt::allocate(uint64_t bytes, uint64_t alignment, GttBuffer* out) {
  const uint64_t a = alignment < kGpuPageBytes ? kGpuPageBytes : alignment;
  GttBuffer b;
  last_ = memory_.allocate(bytes, &b, a);
  if (last_ == MemoryStatus::kTlb) [[unlikely]] {
    // Bound, but the hubs may hold stale entries for its pages: not used.
    (void)memory_.release(b);
    return false;
  }
  if (last_ != MemoryStatus::kOk) [[unlikely]] return false;
  *out = b;
  return true;
}

void AmdNavi3xGdKernelGtt::release(const GttBuffer& buffer) { last_ = memory_.release(buffer); }

RingSubmitStatus AmdNavi3xGdKernelRing::run(const JobIb& ib, uint64_t timeout_us) {
  return rings_.run(index_, ArrayView<const JobIb>(&ib, 1), timeout_us);
}

// ------------------------------------------------------------------------------------------------------------------------- ring queue

bool AmdNavi3xGdRingQueue::from_chunk(Chunk& chunk, uint64_t bytes, uint64_t alignment, GdMemory* out) {
  const Optional<uint64_t> at = chunk.ranges.allocate(bytes, alignment);
  if (!at) return false;   // full (a miss, not an error: the next chunk is tried)
  *out = block_of(chunk.buffer, at.value() - chunk.buffer.gpu, bytes);
  out->cpu.fill(0);
  return true;
}

bool AmdNavi3xGdRingQueue::allocate(uint64_t bytes, uint64_t alignment, GdMemory* out) {
  if (bytes == 0 || !power_of_two(alignment) || alignment > kGdMaxAlignment || bytes > (uint64_t{1} << 40)) [[unlikely]] return false;
  if (bytes > kGdDedicatedBytes) {
    for (Dedicated& d : dedicated_) {
      if (d.used) continue;
      GttBuffer b;
      if (!gtt_.allocate(bytes, alignment, &b)) [[unlikely]] return false;
      if (b.cpu.size() < bytes || (b.gpu & (alignment - 1)) != 0) [[unlikely]] {
        gtt_.release(b);
        return false;
      }
      d.buffer = b;
      d.used = true;
      *out = block_of(b, 0, bytes);   // (the GTT is zeroed when it is handed out)
      return true;
    }
    return false;   // every dedicated record taken
  }
  for (Chunk& c : chunks_) {
    if (c.used && from_chunk(c, bytes, alignment, out)) return true;
  }
  for (Chunk& c : chunks_) {
    if (c.used) continue;
    GttBuffer b;
    if (!gtt_.allocate(kGdChunkBytes, kGdMaxAlignment, &b)) [[unlikely]] return false;
    if (b.cpu.size() < kGdChunkBytes || (b.gpu & (kGdMaxAlignment - 1)) != 0 || !c.ranges.reset(b.gpu, kGdChunkBytes)) [[unlikely]] {
      gtt_.release(b);
      return false;
    }
    c.buffer = b;
    c.used = true;
    if (!from_chunk(c, bytes, alignment, out)) [[unlikely]] {
      // Cannot happen for a block of at most half a chunk in an empty chunk; give the chunk back rather than keep it.
      gtt_.release(c.buffer);
      c = Chunk{};
      return false;
    }
    return true;
  }
  return false;   // every chunk taken and full
}

void AmdNavi3xGdRingQueue::release(GdMemory& memory) {
  if (!memory.valid()) return;
  for (Dedicated& d : dedicated_) {
    if (d.used && d.buffer.gpu == memory.gpu) {
      gtt_.release(d.buffer);
      d = Dedicated{};
      memory = GdMemory{};
      return;
    }
  }
  for (Chunk& c : chunks_) {
    if (!c.used || memory.gpu < c.buffer.gpu || memory.gpu - c.buffer.gpu >= kGdChunkBytes) continue;
    if (!c.ranges.release(memory.gpu)) [[unlikely]] break;   // not a block that starts there
    if (c.ranges.allocation_count() == 0) {
      gtt_.release(c.buffer);
      c.used = false;
      c.buffer = GttBuffer{};
    }
    memory = GdMemory{};
    return;
  }
  ++unknown_releases_;
  memory = GdMemory{};
}

void AmdNavi3xGdRingQueue::release_all() {
  for (Dedicated& d : dedicated_) {
    if (d.used) gtt_.release(d.buffer);
    d = Dedicated{};
  }
  for (Chunk& c : chunks_) {
    if (c.used) gtt_.release(c.buffer);
    c.used = false;
    c.buffer = GttBuffer{};
  }
}

bool AmdNavi3xGdRingQueue::run(uint64_t address, uint32_t dwords) {
  last_run_ = ring_.run(JobIb{address, dwords}, timeout_us_);
  return last_run_ == RingSubmitStatus::kOk;
}

uint32_t AmdNavi3xGdRingQueue::chunks() const {
  uint32_t n = 0;
  for (const Chunk& c : chunks_) n += c.used;
  return n;
}

uint32_t AmdNavi3xGdRingQueue::dedicated() const {
  uint32_t n = 0;
  for (const Dedicated& d : dedicated_) n += d.used;
  return n;
}

uint32_t AmdNavi3xGdRingQueue::blocks() const {
  uint32_t n = dedicated();
  for (const Chunk& c : chunks_) n += c.used ? c.ranges.allocation_count() : 0;
  return n;
}

}  // namespace hardware::amd_navi3x
