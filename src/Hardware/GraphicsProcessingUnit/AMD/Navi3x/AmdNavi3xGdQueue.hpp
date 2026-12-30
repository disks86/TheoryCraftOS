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

// What the 3D device of the unit (AmdNavi3xGraphicsDevice) runs on: GPU memory the CPU also sees, and a way to run one indirect buffer
// and wait for it (contract section 4.3; the "gfx kernel ring" of the status file's G8a).
//
//   IAmdNavi3xGdQueue        the device's view: allocate / release blocks of GPU memory, run an IB of `dwords` words at `address`.
//   AmdNavi3xGdRingQueue     the queue of a running chip: the memory is the kernel's GTT (AmdNavi3xMemory, 9.1: zeroed system memory
//                            bound into the GART, snooped, so the CPU and the GPU see the same bytes without cache maintenance), the IB
//                            runs as a kernel job on gfx kernel ring 0 (AmdNavi3xKernelRings::run, 10.5: CONTEXT_CONTROL, FRAME_CONTROL,
//                            the IB, RELEASE_MEM of the fence) and the call waits for the fence.
//
// AmdNavi3xMemory hands out at most kMaxBuffers GTT buffers in all (the rings, MQDs and IB pools take some of them), and every buffer
// costs a GART binding and a TLB flush. The ring queue therefore takes GTT memory in chunks of kGdChunkBytes and gives the device
// blocks out of them with a first-fit range allocator; a block larger than kGdDedicatedBytes gets a buffer of its own. A chunk goes
// back to the GTT when its last block does. Blocks are zeroed when they are handed out (a reused range would hold old data).
//
// The GTT and the ring sit behind two small interfaces (IGdGttMemory, IGdJobRing) with adapters over the unit's classes, so that the
// queue's bookkeeping is tested without a chip. Not synchronized: the device serialises its calls (contract 4.3), and the queue has
// one user.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xKernelRings.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSubmit.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::amd_navi3x {

// A block of GPU memory: the CPU's view and the GPU address of its first byte.
struct GdMemory {
  ByteView cpu;
  uint64_t gpu = 0;
  bool valid() const { return !cpu.empty(); }
};

class IAmdNavi3xGdQueue {
 public:
  // `bytes` (non-zero) of zeroed memory at a GPU address aligned to `alignment` (a power of two, at most kGdMaxAlignment). False when
  // there is no memory (nothing is kept then).
  [[nodiscard]] virtual bool allocate(uint64_t bytes, uint64_t alignment, GdMemory* out) = 0;
  // Gives a block back (and clears `memory`); an invalid block is ignored.
  virtual void release(GdMemory& memory) = 0;
  // Runs the IB and waits for it. False when the ring refused it, or it did not finish in time.
  [[nodiscard]] virtual bool run(uint64_t address, uint32_t dwords) = 0;

 protected:
  constexpr IAmdNavi3xGdQueue() = default;
  ~IAmdNavi3xGdQueue() = default;
};

inline constexpr uint64_t kGdMaxAlignment = 64 * 1024;          // the largest the device asks for (64KB_Z_X depth surfaces, 11.3)
inline constexpr uint64_t kGdChunkBytes = 4ull << 20;           // GTT taken in 4 MiB chunks
inline constexpr uint64_t kGdDedicatedBytes = kGdChunkBytes / 2;
inline constexpr uint32_t kGdMaxChunks = 16;
inline constexpr uint32_t kGdMaxDedicated = 24;                 // with the chunks, within AmdNavi3xMemory::kMaxBuffers less the kernel's own
inline constexpr uint32_t kGdChunkRanges = 256;                 // blocks (and free holes) a chunk can track
inline constexpr uint64_t kGdJobTimeoutUs = 2'000'000;          // AmdgpuCore.md 10.6: the 2000 ms job time-out

// The GTT as the ring queue sees it.
class IGdGttMemory {
 public:
  [[nodiscard]] virtual bool allocate(uint64_t bytes, uint64_t alignment, GttBuffer* out) = 0;
  virtual void release(const GttBuffer& buffer) = 0;

 protected:
  constexpr IGdGttMemory() = default;
  ~IGdGttMemory() = default;
};

// A kernel ring as the ring queue sees it: run a job of one IB and wait.
class IGdJobRing {
 public:
  [[nodiscard]] virtual RingSubmitStatus run(const JobIb& ib, uint64_t timeout_us) = 0;

 protected:
  constexpr IGdJobRing() = default;
  ~IGdJobRing() = default;
};

// IGdGttMemory over the kernel's GTT. A failed TLB flush (kTlb) keeps the buffer bound (9.5): the queue hands it out only after its
// first use, by which time the flush has been retried by the next change; it is reported as a failure and the buffer given back.
class AmdNavi3xGdKernelGtt final : public IGdGttMemory {
 public:
  explicit AmdNavi3xGdKernelGtt(AmdNavi3xMemory& memory) : memory_(memory) {}
  bool allocate(uint64_t bytes, uint64_t alignment, GttBuffer* out) override;
  void release(const GttBuffer& buffer) override;
  MemoryStatus last_status() const { return last_; }

 private:
  AmdNavi3xMemory& memory_;
  MemoryStatus last_ = MemoryStatus::kOk;
};

// IGdJobRing over one ring of the kernel ring schedulers.
class AmdNavi3xGdKernelRing final : public IGdJobRing {
 public:
  AmdNavi3xGdKernelRing(AmdNavi3xKernelRings& rings, uint32_t index) : rings_(rings), index_(index) {}
  RingSubmitStatus run(const JobIb& ib, uint64_t timeout_us) override;
  // The first gfx ring of `rings`, or absent when there is none.
  [[nodiscard]] static Optional<uint32_t> gfx_ring(const AmdNavi3xKernelRings& rings) { return rings.find(KernelRingKind::kGfx); }

 private:
  AmdNavi3xKernelRings& rings_;
  uint32_t index_;
};

class AmdNavi3xGdRingQueue final : public IAmdNavi3xGdQueue {
 public:
  AmdNavi3xGdRingQueue(IGdGttMemory& gtt, IGdJobRing& ring, uint64_t timeout_us = kGdJobTimeoutUs) : gtt_(gtt), ring_(ring), timeout_us_(timeout_us) {}
  ~AmdNavi3xGdRingQueue() { release_all(); }
  AmdNavi3xGdRingQueue(const AmdNavi3xGdRingQueue&) = delete;
  AmdNavi3xGdRingQueue& operator=(const AmdNavi3xGdRingQueue&) = delete;

  bool allocate(uint64_t bytes, uint64_t alignment, GdMemory* out) override;
  void release(GdMemory& memory) override;
  bool run(uint64_t address, uint32_t dwords) override;

  // Every block and chunk given back (the device's teardown; blocks still held by it become invalid).
  void release_all();
  RingSubmitStatus last_run() const { return last_run_; }
  uint32_t chunks() const;
  uint32_t dedicated() const;
  uint32_t blocks() const;       // blocks handed out (chunked and dedicated)
  uint32_t unknown_releases() const { return unknown_releases_; }

 private:
  struct Chunk {
    GttBuffer buffer;
    RangeAllocator<kGdChunkRanges> ranges;
    bool used = false;
  };
  struct Dedicated {
    GttBuffer buffer;
    bool used = false;
  };
  [[nodiscard]] bool from_chunk(Chunk& chunk, uint64_t bytes, uint64_t alignment, GdMemory* out);

  IGdGttMemory& gtt_;
  IGdJobRing& ring_;
  uint64_t timeout_us_;
  Chunk chunks_[kGdMaxChunks];
  Dedicated dedicated_[kGdMaxDedicated];
  RingSubmitStatus last_run_ = RingSubmitStatus::kOk;
  uint32_t unknown_releases_ = 0;
};

}  // namespace hardware::amd_navi3x
