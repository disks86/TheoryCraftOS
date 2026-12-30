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

// What the kernel's own UVD decoding sessions of an R600/R700 run on (docs/Hardware/AMD/R600R700.md 13.1, 13.2; RadeonKmsCore.md 13.1):
// the session buffers of the 13.2 table as separate objects in the GTT (AmdR600Asic::bind_gtt over device memory) or in VRAM
// (AmdR600Asic::allocate_vram, the CPU's view through BAR 0), placed by the 256 MiB segment rules (no buffer crosses a segment boundary;
// the message and feedback buffer lies in the segment of the VCPU buffer, in VRAM when the GTT is not there), and the IB path a user
// process takes: the IB with its relocation chunk goes through the same stream check (IAmdR600UvdSubmissions, which also raises the
// decode clocks and tracks the session handles of each client), is copied into the IB pool and scheduled on the UVD ring with a fence.
//
// Each decoding session is one client of the stream check (new_client()); close_client() sends the destroys the session left open.
//
// A job that does not finish leaves the engine writing into memory nobody can know it is done with: such buffers are given to
// quarantine() and only freed by release_quarantine(), which the owner calls once UVD has been stopped (suspend, recovery, teardown).
//
// Threads: every call may come from any thread; sessions are independent. The quarantine list is under a kernel::Mutex (freeing a GTT
// range takes the address-space lock of AmdR600Asic, which sleeps).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Asic.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600UvdCs.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r600 {

// The two places a session buffer can be (13.2 "Buffers": Domain).
enum class AmdR600VideoMemory : uint8_t { Gtt, Vram };

// RadeonKmsCore.md 13.1: the VCPU addresses memory as a 28-bit offset in the segment its address extension names.
inline constexpr uint32_t kUvdSegmentShift = 28;
// A picture takes milliseconds; two seconds is a dead engine.
inline constexpr uint64_t kVideoJobTimeoutUs = 2'000'000;

// One session buffer: a move-only owner of the memory; give it back with AmdR600VideoEngine::release() or quarantine().
class AmdR600VideoBuffer {
 public:
  AmdR600VideoBuffer() = default;
  AmdR600VideoBuffer(AmdR600VideoBuffer&& other) { take(other); }
  AmdR600VideoBuffer& operator=(AmdR600VideoBuffer&& other) {
    if (this != &other) take(other);
    return *this;
  }
  AmdR600VideoBuffer(const AmdR600VideoBuffer&) = delete;
  AmdR600VideoBuffer& operator=(const AmdR600VideoBuffer&) = delete;

  bool valid() const { return gpu_ != 0; }
  uint64_t gpu() const { return gpu_; }
  uint64_t bytes() const { return bytes_; }
  AmdR600VideoMemory domain() const { return domain_; }

 private:
  friend class AmdR600VideoEngine;
  void take(AmdR600VideoBuffer& other) {
    dma_ = static_cast<driver::DmaBuffer&&>(other.dma_);
    gpu_ = other.gpu_;
    bytes_ = other.bytes_;
    window_ = other.window_;
    domain_ = other.domain_;
    other.gpu_ = other.bytes_ = other.window_ = 0;
  }
  driver::DmaBuffer dma_;   // GTT: the pages behind the range
  uint64_t gpu_ = 0;        // MC address (VRAM) or GTT address
  uint64_t bytes_ = 0;      // a multiple of 4 KiB
  uint64_t window_ = 0;     // VRAM: the offset in BAR 0
  AmdR600VideoMemory domain_ = AmdR600VideoMemory::Gtt;
};

enum class AmdR600VideoJob : uint8_t {
  Ok,
  NotRunning,   // UVD is not started (or the sequence driver is not running)
  ClockFailed,  // the decode clocks could not be raised
  Refused,      // the stream check refused the IB (`*error` says why)
  NoMemory,     // no room in the IB pool
  Failed,       // the scheduler did not take the IB
};
const char* video_job_name(AmdR600VideoJob job);

class AmdR600VideoEngine {
 public:
  // `bar0` is the CPU's window onto VRAM from its start, `visible_bytes` how much of it is backed (AmdR600MemoryConfig::visible_bytes).
  AmdR600VideoEngine(allocators::IAllocator& allocator, const AmdR600Chip& chip, AmdR600Asic& asic, IAmdR600UvdBlock& uvd,
                     IAmdR600UvdSubmissions& submissions, driver::IRegisterSpace& bar0, uint64_t visible_bytes);
  ~AmdR600VideoEngine();
  AmdR600VideoEngine(const AmdR600VideoEngine&) = delete;
  AmdR600VideoEngine& operator=(const AmdR600VideoEngine&) = delete;

  // 13.2 "Availability": the UVD ring works (the sequence driver is running and UVD started).
  bool usable() const;
  const AmdR600EngineConfig& engine_config() const { return asic_.engine(); }
  const AmdR600Chip& chip() const { return chip_; }

  // A cleared buffer of `bytes` (rounded to 4 KiB). `firmware_segment`: it must lie in the VCPU buffer's 256 MiB segment (the message
  // and feedback buffer); a GTT range outside it is given back and the buffer is made in VRAM instead. `cpu_visible`: VRAM must lie in
  // the part BAR 0 reaches (the CPU writes or reads it). False when nothing fits.
  [[nodiscard]] bool allocate(AmdR600VideoMemory domain, uint64_t bytes, bool firmware_segment, bool cpu_visible, AmdR600VideoBuffer* out);
  void release(AmdR600VideoBuffer& buffer);
  // The engine may still write into `buffer` (a job that never finished): kept until release_quarantine().
  void quarantine(AmdR600VideoBuffer& buffer);
  // UVD has been stopped: what quarantine() kept is freed.
  void release_quarantine();
  uint64_t quarantined_bytes() const;

  // CPU access (GTT: the device memory, written back for the GPU after a write; VRAM: BAR 0). False outside the buffer, or for VRAM
  // that BAR 0 does not reach.
  [[nodiscard]] bool write(AmdR600VideoBuffer& buffer, uint64_t offset, ConstByteView data);
  [[nodiscard]] bool read(const AmdR600VideoBuffer& buffer, uint64_t offset, ByteView out);
  [[nodiscard]] bool clear(AmdR600VideoBuffer& buffer);

  // One decode-ring IB of `client`: relocation i is relocs[i]. The IB is relocated in place by the stream check, copied into the pool
  // and scheduled on the UVD ring; `*fence` is its fence.
  [[nodiscard]] AmdR600VideoJob submit(ArrayView<uint32_t> ib, ArrayView<const AmdR600VideoBuffer* const> relocs, uint64_t client,
                                       amd_radeon::RingFence* fence, amd_radeon::CsError* error);
  // Waits for a fence of submit(). False on a timeout or a fence that failed (a reset).
  [[nodiscard]] bool wait(const amd_radeon::RingFence& fence, uint64_t timeout_us = kVideoJobTimeoutUs);

  // A client id of the stream check for one kernel session (never one a user process gets: bit 63 set).
  uint64_t new_client();
  // A stream handle (13.2 "Stream handle", the kernel as process 0): never 0.
  uint32_t new_handle();
  // The session ended: destroy messages for the handles `client` still holds.
  void close_client(uint64_t client);

  // How many relocations an IB may name.
  static constexpr uint32_t kMaxRelocs = 8;

 private:
  class Relocs;
  [[nodiscard]] bool vram_window(uint64_t mc, uint64_t bytes, uint64_t* window) const;
  void free_buffer(AmdR600VideoBuffer& buffer);

  allocators::IAllocator& allocator_;
  const AmdR600Chip& chip_;
  AmdR600Asic& asic_;
  IAmdR600UvdBlock& uvd_;
  IAmdR600UvdSubmissions& submissions_;
  driver::IRegisterSpace& bar0_;
  uint64_t visible_bytes_;
  mutable kernel::Mutex quarantine_lock_;
  List<AmdR600VideoBuffer> quarantine_;   // under quarantine_lock_
  uint64_t quarantined_bytes_ = 0;        // under quarantine_lock_
  uint64_t next_client_ = 0;              // atomic
  uint32_t next_handle_ = 0;              // atomic
};

}  // namespace hardware::amd_r600
