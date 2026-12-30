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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGdQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xJob.hpp"

namespace hardware::amd_navi4x {

namespace {
constexpr uint64_t kPage = kGpuPageBytes;
constexpr uint64_t kMapBatch = 128;              // GART entries mapped per call (a bounded stack array)
constexpr uint64_t kFullRetryUs = 10;            // a full ring: polled again after this
constexpr uint64_t round_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }
}  // namespace

const char* gd_queue_status_name(GdQueueStatus status) {
  switch (status) {
    case GdQueueStatus::kOk: return "ok";
    case GdQueueStatus::kBadRequest: return "bad request";
    case GdQueueStatus::kNoMemory: return "no memory";
    case GdQueueStatus::kOutsideWindow: return "outside the shader window";
    case GdQueueStatus::kSubmit: return "ring refused the frame";
    case GdQueueStatus::kFull: return "ring full";
    case GdQueueStatus::kTimedOut: return "timed out";
    case GdQueueStatus::kFailed: return "job failed";
    case GdQueueStatus::kLost: return "queue lost";
  }
  return "unknown";
}

AmdNavi4xGdRingQueue::AmdNavi4xGdRingQueue(allocators::IAllocator& allocator, AmdNavi4xGart& gart, AmdNavi4xCpRing& ring,
                                           driver::ITimeSource& time, uint64_t timeout_us)
    : allocator_(allocator), gart_(gart), ring_(ring), time_(time), timeout_us_(timeout_us),
      window_(gart.gpu_address(0) & ~(kGdWindowBytes - 1)) {}

AmdNavi4xGdRingQueue::~AmdNavi4xGdRingQueue() {
  // The owner runs this before the graphics core is halted (or after the run that was lost ended): every block goes back now.
  for (Chunk& c : chunks_) {
    if (c.backing.used) unmap_backing(c.backing);
  }
  for (Dedicated& d : dedicated_) {
    if (d.backing.used) unmap_backing(d.backing);
  }
}

namespace {
// The 10.2 frame of one kernel IB on the graphics ring: CONTEXT_CONTROL, ACQUIRE_MEM, FRAME_CONTROL start, INDIRECT_BUFFER at VMID 0,
// FRAME_CONTROL end. No COND_EXEC (a kernel job is not preempted), no pipeline sync or VM flush (VMID 0 and the GART do not change).
Gfx12Job kernel_frame(const amd_core::JobIb& ib) {
  Gfx12Job j;
  j.context_control = true;
  j.memory_sync = true;   // the CPU wrote vertices, constants, descriptors and code: GL2 and the L1s invalidated before the IB
  j.frame_control = true;
  j.ibs = ArrayView<const amd_core::JobIb>(&ib, 1);
  return j;
}
}  // namespace

uint32_t AmdNavi4xGdRingQueue::frame_words() {
  const amd_core::JobIb ib{0, kPm4AlignDwords, amd_core::IbOptions{}};
  return gfx12_job_words(kernel_frame(ib));
}

uint32_t AmdNavi4xGdRingQueue::chunks() const {
  uint32_t n = 0;
  for (const Chunk& c : chunks_) n += c.backing.used;
  return n;
}

uint32_t AmdNavi4xGdRingQueue::dedicated() const {
  uint32_t n = 0;
  for (const Dedicated& d : dedicated_) n += d.backing.used;
  return n;
}

uint32_t AmdNavi4xGdRingQueue::blocks() const {
  uint32_t n = dedicated();
  for (const Chunk& c : chunks_) n += c.backing.used ? c.ranges.allocation_count() : 0;
  return n;
}

bool AmdNavi4xGdRingQueue::check_request(uint64_t bytes, uint64_t alignment) {
  if (lost_) [[unlikely]] return fail(GdQueueStatus::kLost);
  const bool bad_alignment = alignment == 0 || (alignment & (alignment - 1)) != 0 || alignment > kGdMaxAlignment;
  if (bytes == 0 || bad_alignment) [[unlikely]] return fail(GdQueueStatus::kBadRequest);
  return true;
}

GdQueueStatus AmdNavi4xGdRingQueue::map_backing(Backing& b, uint64_t bytes, uint64_t piece_bytes) {
  const uint64_t total = round_up(bytes, kPage);
  const uint64_t pieces = (total + piece_bytes - 1) / piece_bytes;
  if (pieces == 0 || pieces > kGdMaxPieces) [[unlikely]] return GdQueueStatus::kBadRequest;
  // Every piece first: nothing goes into the GART before all the memory is there.
  for (uint64_t i = 0; i < pieces; ++i) {
    const uint64_t size = i + 1 < pieces ? piece_bytes : total - i * piece_bytes;
    if (!b.pieces[i].allocate(allocator_, size, kPage)) [[unlikely]] {
      for (uint64_t k = 0; k < i; ++k) b.pieces[k].release();
      return GdQueueStatus::kNoMemory;
    }
  }
  b.piece_count = static_cast<uint32_t>(pieces);
  const uint64_t pages = total / kPage;
  // A 64 KiB aligned run: up to 15 pages more than needed, the run placed at the first aligned page inside them.
  const uint64_t slack = kGdMaxAlignment / kPage - 1;
  const Optional<uint64_t> first = gart_.allocate(pages + slack);
  if (!first.has_value()) [[unlikely]] {
    for (uint32_t k = 0; k < b.piece_count; ++k) b.pieces[k].release();
    b.piece_count = 0;
    return GdQueueStatus::kNoMemory;
  }
  const uint64_t base = gart_.gpu_address(first.value());
  const uint64_t gpu = round_up(base, kGdMaxAlignment);
  const uint64_t mapped_first = first.value() + (gpu - base) / kPage;
  if (!gd_in_window(gpu, total, window_)) [[unlikely]] {
    (void)gart_.release(first.value());
    for (uint32_t k = 0; k < b.piece_count; ++k) b.pieces[k].release();
    b.piece_count = 0;
    return GdQueueStatus::kOutsideWindow;
  }
  // The pieces back to back: GART page mapped_first + n holds page n of the block.
  uint64_t done = 0;
  for (uint32_t k = 0; k < b.piece_count; ++k) {
    const driver::DmaBuffer& piece = b.pieces[k];
    const uint64_t piece_pages = piece.size() / kPage;
    for (uint64_t at = 0; at < piece_pages;) {
      uint64_t bus[kMapBatch];
      const uint64_t count = piece_pages - at < kMapBatch ? piece_pages - at : kMapBatch;
      for (uint64_t i = 0; i < count; ++i) bus[i] = piece.bus() + (at + i) * kPage;
      if (gart_.map(mapped_first + done, ArrayView<const uint64_t>(bus, count)) != MemoryStatus::kOk) [[unlikely]] {
        if (done != 0) (void)gart_.unmap(mapped_first, done);
        (void)gart_.release(first.value());
        for (uint32_t r = 0; r < b.piece_count; ++r) b.pieces[r].release();
        b.piece_count = 0;
        return GdQueueStatus::kNoMemory;
      }
      at += count;
      done += count;
    }
  }
  b.gart_first = first.value();
  b.gart_count = pages + slack;
  b.mapped_first = mapped_first;
  b.mapped_pages = pages;
  b.gpu = gpu;
  b.bytes = total;
  b.used = true;
  return GdQueueStatus::kOk;
}

void AmdNavi4xGdRingQueue::unmap_backing(Backing& b) {
  (void)gart_.unmap(b.mapped_first, b.mapped_pages);
  (void)gart_.release(b.gart_first);
  for (uint32_t k = 0; k < b.piece_count; ++k) b.pieces[k].release();
  b = Backing();
}

bool AmdNavi4xGdRingQueue::from_chunks(uint64_t bytes, uint64_t alignment, GdMemory* out) {
  const uint64_t size = round_up(bytes, 256);   // every block on its own 256-byte granule (11.3 / 11.4 address units)
  const uint64_t align = alignment < 256 ? 256 : alignment;
  Chunk* empty = nullptr;
  for (Chunk& c : chunks_) {
    if (!c.backing.used) {
      if (!empty) empty = &c;
      continue;
    }
    const Optional<uint64_t> at = c.ranges.allocate(size, align);
    if (!at.has_value()) continue;
    ByteView cpu = c.backing.pieces[0].view().subview(at.value(), size);
    cpu.fill(0);   // a reused range still holds an earlier block's bytes
    *out = GdMemory{cpu.first(bytes), c.backing.gpu + at.value(), bytes};
    status_ = GdQueueStatus::kOk;
    return true;
  }
  if (!empty) [[unlikely]] return fail(GdQueueStatus::kNoMemory);
  const GdQueueStatus mapped = map_backing(empty->backing, kGdChunkBytes, kGdChunkBytes);
  if (mapped != GdQueueStatus::kOk) [[unlikely]] return fail(mapped);
  if (!empty->ranges.reset(0, kGdChunkBytes)) [[unlikely]] {
    unmap_backing(empty->backing);
    return fail(GdQueueStatus::kNoMemory);
  }
  const Optional<uint64_t> at = empty->ranges.allocate(size, align);
  if (!at.has_value()) [[unlikely]] {   // cannot happen for size <= kGdChunkedMax: the chunk is empty and aligned
    unmap_backing(empty->backing);
    return fail(GdQueueStatus::kNoMemory);
  }
  ByteView cpu = empty->backing.pieces[0].view().subview(at.value(), size);
  *out = GdMemory{cpu.first(bytes), empty->backing.gpu + at.value(), bytes};   // fresh: zeroed by DmaBuffer
  status_ = GdQueueStatus::kOk;
  return true;
}

bool AmdNavi4xGdRingQueue::dedicated_block(uint64_t bytes, bool cpu_visible, GdMemory* out) {
  Dedicated* slot = nullptr;
  for (Dedicated& d : dedicated_) {
    if (!d.backing.used) {
      slot = &d;
      break;
    }
  }
  if (!slot) [[unlikely]] return fail(GdQueueStatus::kNoMemory);
  // A CPU-visible block is one DMA buffer (a contiguous CPU view); GPU-only memory may be several.
  const uint64_t piece = cpu_visible ? round_up(bytes, kPage) : kGdPieceBytes;
  const GdQueueStatus mapped = map_backing(slot->backing, bytes, piece);
  if (mapped != GdQueueStatus::kOk) [[unlikely]] return fail(mapped);
  slot->cpu_visible = cpu_visible;
  *out = GdMemory{cpu_visible ? slot->backing.pieces[0].view().first(bytes) : ByteView(), slot->backing.gpu, bytes};
  status_ = GdQueueStatus::kOk;
  return true;
}

bool AmdNavi4xGdRingQueue::allocate(uint64_t bytes, uint64_t alignment, GdMemory* out) {
  if (!check_request(bytes, alignment)) [[unlikely]] return false;
  if (bytes > kGdMaxCpuBlock) [[unlikely]] return fail(GdQueueStatus::kBadRequest);
  return bytes <= kGdChunkedMax ? from_chunks(bytes, alignment, out) : dedicated_block(bytes, true, out);
}

bool AmdNavi4xGdRingQueue::allocate_device(uint64_t bytes, uint64_t alignment, GdMemory* out) {
  if (!check_request(bytes, alignment)) [[unlikely]] return false;
  if (bytes > kGdPieceBytes * kGdMaxPieces) [[unlikely]] return fail(GdQueueStatus::kBadRequest);
  // Always a block of its own: a chunk is CPU-visible memory, and run() must be able to refuse an IB in memory the CPU never wrote.
  return dedicated_block(bytes, false, out);
}

void AmdNavi4xGdRingQueue::release(GdMemory& memory) {
  if (!memory.valid()) return;
  const uint64_t gpu = memory.gpu;
  memory = GdMemory();
  if (lost_) return;   // the CP may still write into it: kept until the destructor
  for (Chunk& c : chunks_) {
    if (!c.backing.used || gpu < c.backing.gpu || gpu - c.backing.gpu >= c.backing.bytes) continue;
    if (!c.ranges.release(gpu - c.backing.gpu)) [[unlikely]] {
      ++unknown_releases_;
      return;
    }
    if (c.ranges.allocation_count() == 0) unmap_backing(c.backing);
    return;
  }
  for (Dedicated& d : dedicated_) {
    if (d.backing.used && d.backing.gpu == gpu) {
      unmap_backing(d.backing);
      d.cpu_visible = false;
      return;
    }
  }
  ++unknown_releases_;
}

bool AmdNavi4xGdRingQueue::cpu_block_holds(uint64_t gpu, uint64_t bytes) const {
  for (const Chunk& c : chunks_) {
    if (!c.backing.used || gpu < c.backing.gpu || gpu - c.backing.gpu >= c.backing.bytes) continue;
    const Optional<RangeAllocator<kGdChunkRanges>::Range> block = c.ranges.allocation_containing(gpu - c.backing.gpu);
    if (!block.has_value()) return false;
    const uint64_t offset = gpu - c.backing.gpu - block.value().start;
    return bytes <= block.value().bytes - offset;
  }
  for (const Dedicated& d : dedicated_) {
    if (d.backing.used && d.cpu_visible && gpu >= d.backing.gpu && gpu - d.backing.gpu < d.backing.bytes) {
      return bytes <= d.backing.bytes - (gpu - d.backing.gpu);
    }
  }
  return false;
}

bool AmdNavi4xGdRingQueue::run(uint64_t address, uint32_t dwords) {
  if (lost_) [[unlikely]] return fail(GdQueueStatus::kLost);
  const bool bad_size = dwords == 0 || dwords > kGdMaxIbDwords || dwords % kPm4AlignDwords != 0;
  if (bad_size || (address & (job::kIbAlignBytes - 1)) != 0 || !cpu_block_holds(address, uint64_t{dwords} * 4)) [[unlikely]] {
    return fail(GdQueueStatus::kBadRequest);
  }
  const amd_core::JobIb ib{address, dwords, amd_core::IbOptions{}};   // VMID 0: the GART
  Gfx12Job j = kernel_frame(ib);
  amd_core::AmdCoreFences* fences = ring_.fences();
  if (!fences) [[unlikely]] {
    cp_status_ = CpStatus::kNotReady;
    return fail(GdQueueStatus::kSubmit);
  }
  const uint64_t start = time_.now_us();
  uint64_t sequence = 0;
  CpStatus status = CpStatus::kOk;
  for (;;) {
    status = ring_.submit_fenced(gfx12_job_words(j), true, &sequence, [&](amd_core::AmdCorePm4Writer& w) {
      // Under the ring's lock: a fence between this queue's last run and this one is another context's job (10.2 context switch).
      j.context_switch = fences->last_emitted() - 1 != last_sequence_ || last_sequence_ == 0;
      emit_gfx12_job(w, j);
      ring_.note_kernel_job();
    });
    if (status != CpStatus::kFull) break;
    if (time_.now_us() - start >= timeout_us_) [[unlikely]] {
      cp_status_ = status;
      return fail(GdQueueStatus::kFull);
    }
    time_.delay_us(kFullRetryUs);
  }
  cp_status_ = status;
  if (status != CpStatus::kOk) [[unlikely]] {
    // A refused frame was replaced by its fence alone (submit_fenced): the timeline stays whole, nothing of the IB ran.
    if (sequence != 0) last_sequence_ = sequence;
    return fail(GdQueueStatus::kSubmit);
  }
  last_sequence_ = sequence;
  ++runs_;
  const uint64_t used = time_.now_us() - start;
  const CpStatus waited = ring_.wait(sequence, used >= timeout_us_ ? 0 : timeout_us_ - used);
  cp_status_ = waited;
  if (waited == CpStatus::kOk) {
    status_ = GdQueueStatus::kOk;
    return true;
  }
  if (waited == CpStatus::kFailed) [[unlikely]] return fail(GdQueueStatus::kFailed);
  lost_ = true;
  return fail(GdQueueStatus::kTimedOut);
}

}  // namespace hardware::amd_navi4x
