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

#include "AgxHeap.hpp"
#include "Hardware/Driver/DmaMemory.hpp"

namespace hardware::agx {

using uat::kPageBytes;

bool AgxHeap::valid() const {
  const Config& c = config_;
  if (c.bytes == 0 || c.chunk_bytes == 0) return false;
  if (((c.base | c.bytes | c.chunk_bytes) & (kPageBytes - 1)) != 0) return false;
  return c.bytes - 1 <= ~c.base;
}

AgxHeap::Chunk* AgxHeap::chunk_of(uint64_t gpu) const {
  uint64_t lo = 0, hi = chunks_.count();
  while (lo < hi) {
    const uint64_t mid = (lo + hi) / 2;
    if (chunks_[mid]->va <= gpu) lo = mid + 1; else hi = mid;
  }
  if (lo == 0) return nullptr;
  Chunk* chunk = chunks_[lo - 1].get();
  return gpu - chunk->va < chunk->bytes ? chunk : nullptr;
}

Status AgxHeap::grow(uint64_t bytes, uint64_t alignment, Chunk** out) {
  // The first piece of a fresh chunk starts at the chunk, which starts at a multiple of `alignment` (and of 16 KiB), so `alignment`
  // never adds to the size; a larger alignment leaves a hole of address space before the chunk.
  const uint64_t step = alignment > kPageBytes ? alignment : kPageBytes;
  const uint64_t needed = (bytes + kPageBytes - 1) & ~(kPageBytes - 1);
  const uint64_t size = needed > config_.chunk_bytes ? needed : config_.chunk_bytes;
  const uint64_t end = config_.base + config_.bytes;   // valid(): does not wrap past the top (end 0 means the top of the space)
  const uint64_t hole = (step - (next_va_ & (step - 1))) & (step - 1);
  if (hole > end - next_va_ || size > end - next_va_ - hole) [[unlikely]] return Status::OutOfMemory;
  const uint64_t start = next_va_ + hole;

  void* memory = allocator_.allocate_device(size, kPageBytes);
  if (!memory) [[unlikely]] return Status::OutOfMemory;
  ByteView(static_cast<uint8_t*>(memory), size).fill(0);

  UniquePointer<Chunk> chunk = UniquePointer<Chunk>::make(allocator_);
  if (!chunk) [[unlikely]] {
    allocator_.deallocate(memory);
    return Status::OutOfMemory;
  }
  chunk->va = start;
  chunk->bytes = size;
  chunk->memory = static_cast<uint8_t*>(memory);
  if (!chunk->pieces.reset(start, size)) [[unlikely]] {
    allocator_.deallocate(memory);
    return Status::Invalid;
  }
  if (!chunks_.reserve(chunks_.count() + 1)) [[unlikely]] {
    allocator_.deallocate(memory);
    return Status::OutOfMemory;
  }
  const Status mapped = mapper_.map(start, driver::dma_bus_address(memory), size, config_.protection, false);
  if (mapped != Status::Ok) [[unlikely]] {
    allocator_.deallocate(memory);
    return mapped;
  }
  Chunk* raw = chunk.get();
  (void)chunks_.push_back(util::move(chunk));   // room reserved above
  next_va_ = start + size;
  mapped_bytes_ += size;
  *out = raw;
  return Status::Ok;
}

Status AgxHeap::allocate(uint64_t bytes, uint64_t alignment, AgxAllocation* out) {
  *out = AgxAllocation();
  if (!valid()) [[unlikely]] return Status::Invalid;
  if (bytes == 0 || bytes > config_.bytes) [[unlikely]] return Status::Invalid;
  if (alignment < kGranule || alignment > kMaxAlignment || (alignment & (alignment - 1)) != 0) [[unlikely]] return Status::Invalid;
  const uint64_t rounded = (bytes + kGranule - 1) & ~(kGranule - 1);

  Chunk* home = nullptr;
  Optional<uint64_t> gpu;
  for (UniquePointer<Chunk>& chunk : chunks_) {
    gpu = chunk->pieces.allocate(rounded, alignment);
    if (gpu.has_value()) {
      home = chunk.get();
      break;
    }
  }
  if (!home) {
    const Status grown = grow(rounded, alignment, &home);
    if (grown != Status::Ok) [[unlikely]] return grown;
    gpu = home->pieces.allocate(rounded, alignment);
    if (!gpu.has_value()) [[unlikely]] return Status::OutOfMemory;   // cannot happen: a fresh chunk holds the piece
  }
  ByteView cpu(home->memory + (gpu.value() - home->va), rounded);
  cpu.fill(0);
  out->gpu = gpu.value();
  out->cpu = cpu;
  ++live_pieces_;
  return Status::Ok;
}

Status AgxHeap::free(uint64_t gpu) {
  Chunk* chunk = chunk_of(gpu);
  if (!chunk) [[unlikely]] return Status::Invalid;
  const Optional<RangeAllocator<kPiecesPerChunk>::Range> piece = chunk->pieces.allocation_containing(gpu);
  if (!piece.has_value() || piece.value().start != gpu) [[unlikely]] return Status::Invalid;
  if (config_.deferred_free) {
    for (uint64_t waiting : pending_)
      if (waiting == gpu) [[unlikely]] return Status::Invalid;   // freed twice
    if (!pending_.push_back(gpu)) [[unlikely]] return Status::OutOfMemory;   // the piece stays allocated: safe, reclaimed at shutdown
    pending_bytes_ += piece.value().bytes;
    --live_pieces_;
    return Status::Ok;
  }
  if (!chunk->pieces.release(gpu)) [[unlikely]] return Status::OutOfMemory;   // the chunk's free table is full: kept allocated
  --live_pieces_;
  return Status::Ok;
}

void AgxHeap::release_pending() {
  for (uint64_t gpu : pending_) {
    Chunk* chunk = chunk_of(gpu);
    if (chunk) (void)chunk->pieces.release(gpu);   // a full free table keeps the piece: it only costs room
  }
  pending_.clear();
  pending_bytes_ = 0;
}

void AgxHeap::destroy_chunk(Chunk& chunk, bool unmap) {
  if (unmap) (void)mapper_.unmap(chunk.va, chunk.bytes);
  allocator_.deallocate(chunk.memory);
  chunk.memory = nullptr;
}

void AgxHeap::shutdown() {
  for (UniquePointer<Chunk>& chunk : chunks_) destroy_chunk(*chunk, true);
  chunks_.clear();
  pending_.clear();
  next_va_ = config_.base;
  mapped_bytes_ = live_pieces_ = pending_bytes_ = 0;
}

ByteView AgxHeap::cpu_view(uint64_t gpu, uint64_t bytes) const {
  const Chunk* chunk = chunk_of(gpu);
  if (!chunk) return ByteView();
  const uint64_t offset = gpu - chunk->va;
  if (bytes > chunk->bytes - offset) return ByteView();
  return ByteView(chunk->memory + offset, bytes);
}

}  // namespace hardware::agx
