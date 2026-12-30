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

// What the kernel's 3D device of a Navi 4x GPU runs on (status item H7c-2; docs/Hardware/AMD/Navi4x.md 9.1, 9.2, 10.2, 11.2):
//
//   IAmdNavi4xGdQueue     the device's view: GPU memory the CPU sees (buffers, images, shader code, indirect buffers), GPU-only memory
//                         (the geometry rings of 11.2), one indirect buffer run and waited for, and the 4 GiB window all of it is in.
//   AmdNavi4xGdRingQueue  the queue of a running chip. Memory is system memory mapped into the GART (VMID 0, 9.2: snooped, so the CPU's
//                         writes need no flush before a run and its reads none after one); every block lies in the 4 GiB window of the
//                         GART's first page, which is the shader window of 11.2 (`va32_hi`): shader code and the geometry-ring buffer
//                         must share one window. An IB runs on the kernel graphics ring in the 10.2 frame (CONTEXT_CONTROL, ACQUIRE_MEM
//                         with the kernel's GCR flush, FRAME_CONTROL around the INDIRECT_BUFFER at VMID 0, the ring's RELEASE_MEM fence)
//                         and the call waits for the fence.
//
// Memory comes in three forms. CPU-visible blocks up to kGdChunkedMax share 4 MiB chunks (one DMA buffer each, a first-fit range allocator over it),
// so small objects do not each cost a GART run and a TLB flush. A larger CPU-visible block gets one DMA buffer of its own, so its CPU
// view is contiguous. GPU-only memory (the 10.5 MiB geometry-ring buffer of four shader engines) always has a run of its own, made of several
// DMA buffers of kGdPieceBytes mapped back to back in one GART run, so it needs no physically contiguous 10.5 MiB. Every run of GART pages
// starts on a 64 KiB boundary (the largest alignment the device asks for: 64KB_2D depth surfaces and the rings, 11.2, 11.6). Blocks are
// zeroed when handed out.
//
// The graphics ring is shared with the CS schedulers (AmdNavi4xJobRing): the frame is written under the ring's lock and counted
// (AmdNavi4xCpRing::note_kernel_job), so the next CS job switches context, and its pipeline sync reads the previous fence under the same
// lock.
//
// A fence that does not arrive within the time-out leaves the queue lost: the CP may still read the IB or write any block, so from then
// on nothing is handed out again or freed (release() keeps every block) and allocate() and run() refuse; the blocks go back in the
// destructor, which the owner runs before the graphics core is halted. A fence completed as failed (a ring reset, 15.4, or the rings
// coming back empty after a resume) fails that run only: the reset took the job off the engine.
//
// Not synchronized: the device serialises its calls (contract 4.3) and the queue has one user.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMemory.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::amd_navi4x {

// A block of GPU memory: the CPU's view (empty for GPU-only memory), the GPU address of its first byte and its size.
struct GdMemory {
  ByteView cpu;
  uint64_t gpu = 0;
  uint64_t bytes = 0;
  bool valid() const { return bytes != 0; }
};

inline constexpr uint64_t kGdMaxAlignment = 64ull << 10;     // 64KB_2D depth (11.6) and the geometry rings (11.2)
inline constexpr uint64_t kGdChunkBytes = 4ull << 20;
inline constexpr uint64_t kGdChunkedMax = 1ull << 20;        // blocks up to 1 MiB share chunks
inline constexpr uint64_t kGdPieceBytes = 2ull << 20;        // GPU-only memory in DMA buffers of 2 MiB
inline constexpr uint32_t kGdMaxPieces = 16;                 // 32 MiB of GPU-only memory in one block
inline constexpr uint64_t kGdMaxCpuBlock = 256ull << 20;     // one DMA buffer: a 8192 x 8192 4-byte image is 256 MiB
inline constexpr uint32_t kGdMaxChunks = 16;
inline constexpr uint32_t kGdMaxDedicated = 32;
inline constexpr uint32_t kGdChunkRanges = 256;
inline constexpr uint64_t kGdWindowBytes = 4ull << 30;       // 11.2: shader code and the ring buffer in one 4 GiB window
inline constexpr uint64_t kGdJobTimeoutUs = 2'000'000;       // 10.6: the 2000 ms job time-out
inline constexpr uint32_t kGdMaxIbDwords = 0xFFFFF;          // INDIRECT_BUFFER length field (bits 19:0)

// Whether [gpu, gpu + bytes) lies inside the 4 GiB window at `window` (a multiple of 4 GiB). False for an empty or wrapping range.
constexpr bool gd_in_window(uint64_t gpu, uint64_t bytes, uint64_t window) {
  return bytes != 0 && gpu >= window && gpu - window < kGdWindowBytes && bytes <= kGdWindowBytes - (gpu - window);
}

class IAmdNavi4xGdQueue {
 public:
  // `bytes` (non-zero) of zeroed memory the CPU and the GPU see, at a GPU address aligned to `alignment` (a power of two, at most
  // kGdMaxAlignment). False when there is none (nothing is kept then).
  [[nodiscard]] virtual bool allocate(uint64_t bytes, uint64_t alignment, GdMemory* out) = 0;
  // The same for memory only the GPU uses (`cpu` left empty); it may be made of several pieces of system memory.
  [[nodiscard]] virtual bool allocate_device(uint64_t bytes, uint64_t alignment, GdMemory* out) = 0;
  // Gives a block back (and clears `memory`); an invalid block is ignored.
  virtual void release(GdMemory& memory) = 0;
  // Runs the indirect buffer of `dwords` (a multiple of 256, 10.2) at `address` (32-byte aligned, inside a CPU-visible block of this
  // queue) and waits for it. False when it was refused, failed or timed out.
  [[nodiscard]] virtual bool run(uint64_t address, uint32_t dwords) = 0;
  // The base of the 4 GiB window every block is in (11.2 `va32_hi` = window >> 32).
  virtual uint64_t shader_window() const = 0;

 protected:
  constexpr IAmdNavi4xGdQueue() = default;
  ~IAmdNavi4xGdQueue() = default;
};

enum class GdQueueStatus : uint8_t {
  kOk,
  kBadRequest,      // a size, alignment or IB the queue does not take
  kNoMemory,        // system memory, GART pages or the queue's block records ran out
  kOutsideWindow,   // the GART run left the shader window (a GART that crosses a 4 GiB boundary)
  kSubmit,          // the ring refused the frame (cp_status())
  kFull,            // the ring stayed full for the whole time-out
  kTimedOut,        // the fence did not arrive: the queue is lost
  kFailed,          // the fence was completed as failed (a ring reset or resume)
  kLost,            // an earlier run timed out: nothing is accepted (see above)
};
const char* gd_queue_status_name(GdQueueStatus status);

class AmdNavi4xGdRingQueue final : public IAmdNavi4xGdQueue {
 public:
  AmdNavi4xGdRingQueue(allocators::IAllocator& allocator, AmdNavi4xGart& gart, AmdNavi4xCpRing& ring, driver::ITimeSource& time,
                       uint64_t timeout_us = kGdJobTimeoutUs);
  ~AmdNavi4xGdRingQueue();
  AmdNavi4xGdRingQueue(const AmdNavi4xGdRingQueue&) = delete;
  AmdNavi4xGdRingQueue& operator=(const AmdNavi4xGdRingQueue&) = delete;

  [[nodiscard]] bool allocate(uint64_t bytes, uint64_t alignment, GdMemory* out) override;
  [[nodiscard]] bool allocate_device(uint64_t bytes, uint64_t alignment, GdMemory* out) override;
  void release(GdMemory& memory) override;
  [[nodiscard]] bool run(uint64_t address, uint32_t dwords) override;
  uint64_t shader_window() const override { return window_; }

  GdQueueStatus last_status() const { return status_; }
  CpStatus cp_status() const { return cp_status_; }
  bool lost() const { return lost_; }
  uint64_t runs() const { return runs_; }
  uint32_t chunks() const;
  uint32_t dedicated() const;
  uint32_t blocks() const;   // blocks handed out and not given back
  uint32_t unknown_releases() const { return unknown_releases_; }
  // The words of the frame around one IB (the fence and the padding not included).
  static uint32_t frame_words();

 private:
  // One GART run (64 KiB aligned, inside the window) backed by DMA buffers mapped back to back.
  struct Backing {
    driver::DmaBuffer pieces[kGdMaxPieces];
    uint32_t piece_count = 0;
    uint64_t gart_first = 0, gart_count = 0;   // the GART pages taken (an aligned run inside them is mapped)
    uint64_t mapped_first = 0, mapped_pages = 0;
    uint64_t gpu = 0, bytes = 0;
    bool used = false;
  };
  struct Chunk {
    Backing backing;
    RangeAllocator<kGdChunkRanges> ranges;
  };
  struct Dedicated {
    Backing backing;
    bool cpu_visible = false;
  };

  [[nodiscard]] bool fail(GdQueueStatus status) {
    status_ = status;
    return false;
  }
  [[nodiscard]] bool check_request(uint64_t bytes, uint64_t alignment);
  [[nodiscard]] GdQueueStatus map_backing(Backing& b, uint64_t bytes, uint64_t piece_bytes);
  void unmap_backing(Backing& b);
  [[nodiscard]] bool from_chunks(uint64_t bytes, uint64_t alignment, GdMemory* out);
  [[nodiscard]] bool dedicated_block(uint64_t bytes, bool cpu_visible, GdMemory* out);
  // The CPU-visible block holding [gpu, gpu + bytes), or false.
  bool cpu_block_holds(uint64_t gpu, uint64_t bytes) const;

  allocators::IAllocator& allocator_;
  AmdNavi4xGart& gart_;
  AmdNavi4xCpRing& ring_;
  driver::ITimeSource& time_;
  uint64_t timeout_us_;
  uint64_t window_ = 0;
  Chunk chunks_[kGdMaxChunks];
  Dedicated dedicated_[kGdMaxDedicated];
  uint64_t last_sequence_ = 0;   // the fence of this queue's last run (another number in between: a context switch)
  uint64_t runs_ = 0;
  uint32_t unknown_releases_ = 0;
  GdQueueStatus status_ = GdQueueStatus::kOk;
  CpStatus cp_status_ = CpStatus::kOk;
  bool lost_ = false;
};

}  // namespace hardware::amd_navi4x
