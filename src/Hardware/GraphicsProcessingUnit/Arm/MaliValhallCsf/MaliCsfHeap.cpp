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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfHeap.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfCsg.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::mali_csf {

Status MaliCsfHeapPool::initialize() {
  if (pool_va_ != 0) [[unlikely]] return Status::Busy;
  if (!pool_.allocate(allocator_, heap_pool_bytes(stride_), 4096, driver::DmaZone::Anywhere)) [[unlikely]] return Status::OutOfMemory;
  pool_.clean();   // (zeroed by the allocation; the GPU must see the zeros)
  uint64_t va = 0;
  const Status s = vm_.map_auto(pool_, kMapNoExec, &va);
  if (s != Status::Ok) [[unlikely]] {
    // MmuStuck with the tables written: the pool is mapped and is kept as the pool (the reset this asks for makes it usable); freeing it could
    // leave the GPU a stale TLB entry to freed memory.
    if (s == Status::MmuStuck && va != 0) {
      pool_va_ = va;
      return s;
    }
    pool_.release();
    return s;
  }
  pool_va_ = va;
  return Status::Ok;
}

Status MaliCsfHeapPool::add_chunk(uint32_t heap, uint32_t bytes, uint64_t next, uint64_t* va) {
  Chunk chunk;
  chunk.heap = heap;
  if (!chunk.buffer.allocate(allocator_, bytes, 4096, driver::DmaZone::Anywhere)) [[unlikely]] return Status::OutOfMemory;
  ByteWriter header(chunk.buffer.view().first(kChunkHeaderBytes));
  header.le64(next);   // (the 14 words after it are zero: the buffer was zeroed)
  driver::dma_clean(chunk.buffer.view().first(kChunkHeaderBytes));
  // Listed before it is mapped, so that a mapping the GPU might still see is never freed with nothing left to keep it.
  if (!chunks_.push_back(static_cast<Chunk&&>(chunk))) [[unlikely]] return Status::OutOfMemory;
  const uint64_t index = chunks_.count() - 1;
  Chunk& listed = chunks_[index];
  const Status s = vm_.map_auto(listed.buffer, kMapNoExec, &listed.va);
  if (s != Status::Ok) [[unlikely]] {
    free_chunk_at(index);   // (unmapped first when the tables were written; kept as stale if that unmap is stuck too)
    return s;
  }
  *va = listed.va;
  return Status::Ok;
}

void MaliCsfHeapPool::free_chunk_at(uint64_t index) {
  Chunk& c = chunks_[index];
  // (an unmap of a range this pool mapped cannot cut a block: chunks are mapped whole)
  if (c.va != 0 && vm_.unmap(c.va, c.buffer.size()) == Status::MmuStuck) [[unlikely]] {
    // The entries are gone, but the GPU may hold them in its TLB until the reset: the memory stays until shutdown() (9.4, 15.4).
    c.heap = kStaleChunk;
    c.va = 0;
    ++stale_;
    return;
  }
  c.buffer.release();
  (void)chunks_.remove_at(index);
}

void MaliCsfHeapPool::free_heap_chunks(uint32_t heap) {
  for (uint64_t i = chunks_.count(); i-- > 0;)
    if (chunks_[i].heap == heap) free_chunk_at(i);
}

Status MaliCsfHeapPool::create(const HeapCreate& request, HeapInfo* out) {
  *out = HeapInfo{};
  if (pool_va_ == 0) [[unlikely]] return Status::NotFound;
  if (request.initial_chunk_count < 1 || request.initial_chunk_count > request.max_chunks) [[unlikely]] return Status::InvalidArgument;
  if ((request.chunk_size & 0xFFF) != 0 || request.chunk_size < kMinChunkBytes || request.chunk_size > kMaxChunkBytes) [[unlikely]]
    return Status::InvalidArgument;
  uint32_t id = kMaxHeaps;
  for (uint32_t i = 0; i < kMaxHeaps; ++i) {
    if (!heaps_[i].used) {
      id = i;
      break;
    }
  }
  if (id == kMaxHeaps) [[unlikely]] return Status::Busy;
  // Each new chunk goes in front, its `next` pointing at the previous first chunk.
  uint64_t first = 0, first_va = 0;
  for (uint32_t n = 0; n < request.initial_chunk_count; ++n) {
    uint64_t va = 0;
    const Status s = add_chunk(id, request.chunk_size, first, &va);
    if (s != Status::Ok) [[unlikely]] {
      free_heap_chunks(id);
      return s;
    }
    first = chunk_encoding(va, request.chunk_size);
    first_va = va;
  }
  const ByteView context = pool_.view().subview(uint64_t{id} * stride_, kHeapContextBytes);
  context.fill(0);
  driver::dma_clean(context);
  Heap& h = heaps_[id];
  h.used = true;
  h.chunk_size = request.chunk_size;
  h.max_chunks = request.max_chunks;
  h.target_in_flight = request.target_in_flight;
  h.chunks = request.initial_chunk_count;
  out->id = id;
  out->context_va = pool_va_ + uint64_t{id} * stride_;
  out->first_chunk_va = first_va;
  return Status::Ok;
}

Status MaliCsfHeapPool::destroy(uint32_t id) {
  if (id >= kMaxHeaps || !heaps_[id].used) [[unlikely]] return Status::NotFound;
  free_heap_chunks(id);
  heaps_[id] = Heap{};
  return Status::Ok;
}

bool MaliCsfHeapPool::heap_of(uint64_t context_va, uint32_t* id) const {
  if (pool_va_ == 0 || context_va < pool_va_) return false;
  const uint64_t offset = context_va - pool_va_;
  if (offset % stride_ != 0 || offset / stride_ >= kMaxHeaps) return false;
  const uint32_t index = static_cast<uint32_t>(offset / stride_);
  if (!heaps_[index].used) return false;
  *id = index;
  return true;
}

GrowResult MaliCsfHeapPool::grow(uint64_t heap_address, uint32_t vt_start, uint32_t vt_end, uint32_t frag_end) {
  GrowResult result;
  uint32_t id = 0;
  if (!heap_of(heap_address, &id)) [[unlikely]] {
    result.status = Status::NotFound;
    return result;
  }
  // Step 2: the counters as the document gives them (an OOM happens while a vertex/tiler pass runs, so vt_start > vt_end).
  if (frag_end > vt_end || vt_end >= vt_start) [[unlikely]] {
    result.status = Status::InvalidArgument;
    return result;
  }
  Heap& h = heaps_[id];
  const uint32_t in_flight = vt_start - frag_end;
  // Step 3.
  result.refused_in_flight = in_flight > h.target_in_flight;
  result.refused_max = h.chunks >= h.max_chunks;
  if (result.refused_in_flight || result.refused_max) return result;
  uint64_t va = 0;
  const Status s = add_chunk(id, h.chunk_size, 0, &va);   // (next = 0: the firmware links it)
  if (s == Status::OutOfMemory) {
    result.out_of_memory = true;   // (lack of memory: no chunk, not a fault)
    return result;
  }
  if (s != Status::Ok) [[unlikely]] {
    result.status = s;
    return result;
  }
  ++h.chunks;
  result.chunk = chunk_encoding(va, h.chunk_size);
  return result;
}

Status MaliCsfHeapPool::release_chunk(uint32_t id, uint64_t chunk) {
  if (id >= kMaxHeaps || !heaps_[id].used || chunk == 0) [[unlikely]] return Status::NotFound;
  for (uint64_t i = chunks_.count(); i-- > 0;) {
    if (chunks_[i].heap != id || chunk_encoding(chunks_[i].va, heaps_[id].chunk_size) != chunk) continue;
    free_chunk_at(i);
    --heaps_[id].chunks;
    return Status::Ok;
  }
  return Status::NotFound;
}

void MaliCsfHeapPool::shutdown() {
  // (the VM is off its AS by now, or the GPU is off: stale chunks can go too)
  for (Chunk& c : chunks_)
    if (c.va != 0) (void)vm_.unmap(c.va, c.buffer.size());
  chunks_.clear();
  stale_ = 0;
  for (Heap& h : heaps_) h = Heap{};
  if (pool_va_ != 0) {
    (void)vm_.unmap(pool_va_, pool_.size());
    pool_va_ = 0;
  }
  pool_.release();
}

Status handle_tiler_oom(MaliCsfCsgSlots& slots, MaliCsfHeapPool& heaps, uint32_t slot, uint32_t cs, uint64_t* chunk) {
  *chunk = 0;
  const MaliCsfCsgSlots::HeapCounters counters = slots.read_heap_counters(slot, cs);   // step 1
  const GrowResult grown = heaps.grow(counters.heap_address, counters.vt_start, counters.vt_end, counters.frag_end);   // steps 2, 3
  if (grown.status != Status::Ok) [[unlikely]] return grown.status;
  if (slots.state(slot) != CsgState::Active || ((slots.queue_mask(slot) >> cs) & 1) == 0) [[unlikely]] {
    // Step 6.
    uint32_t id = 0;
    if (grown.chunk != 0 && heaps.heap_of(counters.heap_address, &id)) (void)heaps.release_chunk(id, grown.chunk);
    return Status::Lost;
  }
  const Status s = slots.answer_tiler_oom(slot, cs, grown.chunk);   // steps 4, 5
  if (s != Status::Ok) [[unlikely]] {
    uint32_t id = 0;
    if (grown.chunk != 0 && heaps.heap_of(counters.heap_address, &id)) (void)heaps.release_chunk(id, grown.chunk);
    return s;
  }
  *chunk = grown.chunk;
  return Status::Ok;
}

}  // namespace hardware::mali_csf
