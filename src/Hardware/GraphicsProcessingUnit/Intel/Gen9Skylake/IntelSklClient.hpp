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

// Client submission on a running Gen9 GT (docs/Hardware/Intel/Gen9Skylake.md 7.3, 10.1, 10.2, 10.5, 14 step 6, 15.6): what the video
// engines' sessions (status file K2) and the 3D device (J11) run their batches through.
//
//  - IntelSklClientBuffer: memory the CPU and the GPU share: page aligned, below the 39-bit limit, bound in the GGTT and mapped at the
//    same address in the GT's kernel address space, so one address serves a privileged ring command (GGTT) and a user batch (PPGTT).
//  - IntelSklClientContext: a logical ring context of its own on one engine (7.3: 22 pages on the render engine, 2 elsewhere, and a
//    guard page; a 16 KiB ring). The render engine's is made from the golden image (7.4) and its first request carries the context
//    workaround list (10.5 step 2). submit() writes the request of 10.5 around a batch (steps 3 to 7, no initial marker, no busy-wait:
//    10.6, the unit never preempts) and hands the context to the execlist port (10.2) once the engine is idle, so a submission never
//    preempts another context ("software that does not want preemption never writes ELSP before the active list has completed").
//    The breadcrumb (10.5 step 5) goes to byte 0x100 of the context's per-process status page; wait() compares it with the sequence
//    number (14 step 6) and, without interrupts, processes the status buffer itself.
//
// Resets (15.6): a request on the engine when it (or the whole GT) is reset is lost. wait() returns Invalid for it; the next submit()
// rewinds the ring past it (HEAD = TAIL, a forced restore), as the reference skips a guilty request. After stop() a context and its
// buffers only free their memory (their GGTT run is gone, epoch()).
//
// Threading: one context or buffer is used by one thread at a time (its owner). Contexts on the same engine serialise on that
// engine's lane in IntelSklGt; the GT's life-cycle operations close the lanes first. Allocation and create() must not race the GT's
// stop() (which frees the GGTT and the address space; suspend and resets do not). Every context and buffer must go before the
// IntelSklGt object itself.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_skl {

class IntelSklClientBuffer {
 public:
  IntelSklClientBuffer() = default;
  ~IntelSklClientBuffer() { release(); }
  IntelSklClientBuffer(const IntelSklClientBuffer&) = delete;
  IntelSklClientBuffer& operator=(const IntelSklClientBuffer&) = delete;

  // `bytes` (rounded up to pages) of zeroed memory. NotReady when the GT does not run; BadArgument for 0 bytes; OutOfMemory (no memory,
  // above 39 bits, no GGTT space); what the address space reports. Nothing is kept on failure. A buffer already held is released first.
  [[nodiscard]] intel_mem::MemStatus allocate(IntelSklGt& gt, uint64_t bytes, intel_mem::CacheLevel cache = intel_mem::CacheLevel::Cached);
  // Unmapped, its GGTT entries back at scratch, then freed. Safe when empty. The GPU must be done with it.
  void release();

  bool valid() const { return gt_ != nullptr; }
  uint64_t address() const { return buffer_.ggtt; }   // GGTT and kernel PPGTT address
  uint64_t bytes() const { return buffer_.memory.size(); }
  ByteView view() const { return buffer_.memory.view(); }
  // The same memory as dwords (empty when not allocated), for batches and status pages.
  ArrayView<uint32_t> dwords() const;
  // Cache maintenance around the GPU's use (no-ops where the GPU snoops: big core with the LLC).
  void clean() const { buffer_.memory.clean(); }
  void invalidate() const { buffer_.memory.invalidate(); }

 private:
  IntelSklGt* gt_ = nullptr;
  IntelSklGt::GpuBuffer buffer_;
  bool mapped_ = false;
};

class IntelSklClientContext {
 public:
  static constexpr uint32_t kRingBytes = 16 * 1024;
  static constexpr uint32_t kSequenceByte = 0x100;          // breadcrumb slot in the per-process status page (8-byte aligned)
  static constexpr uint32_t kFirstSoftwareId = 64;          // below: the GT's kernel contexts (engine index + 1)
  static constexpr uint32_t kMaxPrologueDwords = 256;

  IntelSklClientContext(IntelSklGt& gt, Engine engine) : gt_(gt), engine_(engine), context_(gt.device_) {}
  ~IntelSklClientContext() { destroy(); }
  IntelSklClientContext(const IntelSklClientContext&) = delete;
  IntelSklClientContext& operator=(const IntelSklClientContext&) = delete;

  // The image and the ring. NotReady when the GT is not running or the engine is not there (or the render engine has no golden image);
  // OutOfMemory; Busy when already created.
  [[nodiscard]] intel_mem::MemStatus create();
  // Waits (up to the GT's context timeout) for the context to leave the engine, then frees it. Safe when not created.
  void destroy();
  bool created() const { return image_.valid(); }

  // One request around the batch at `batch` (a kernel PPGTT address: IntelSklClientBuffer::address() plus an offset; dword aligned,
  // ending in MI_BATCH_BUFFER_END). `*sequence` gets its number. NotReady when the GT does not take requests or the context is not
  // created; Invalid when the GT was torn down since create(); BadArgument for a misaligned batch; Timeout when the engine (or this
  // context's ring, to make room) does not drain within the GT's context timeout; what the execlist port reports.
  [[nodiscard]] intel_mem::MemStatus submit(uint64_t batch, uint32_t* sequence);
  // Until `sequence` completed: Ok; Invalid when it was lost to a reset (or is not a sequence submitted here); Timeout.
  [[nodiscard]] intel_mem::MemStatus wait(uint32_t sequence, uint64_t timeout_us);
  bool completed(uint32_t sequence) const;
  uint32_t last_submitted() const { return submitted_; }
  uint32_t breadcrumb() const;

  Engine engine() const { return engine_; }
  uint32_t software_id() const { return software_id_; }
  uint64_t image_address() const { return image_.address(); }
  uint64_t sequence_address() const { return image_.address() + kSequenceByte; }
  uint32_t ring_position() const { return next_; }
  const intel_mem::IntelMemLogicalContext& logical() const { return context_; }

 private:
  // With the lane held: the engine has nothing in flight or pending (status buffer processed here), up to `deadline`.
  [[nodiscard]] intel_mem::MemStatus wait_engine_idle(uint64_t deadline);
  [[nodiscard]] intel_mem::MemStatus build_prologue(ArrayView<uint32_t> space, uint32_t* dwords) const;
  bool lost(uint32_t sequence) const;
  void note_resets();

  IntelSklGt& gt_;
  Engine engine_;
  intel_mem::IntelMemLogicalContext context_;
  IntelSklClientBuffer image_, ring_;
  uint32_t epoch_ = 0;
  uint32_t software_id_ = 0;
  uint32_t generation_ = 0;       // the engine's generation at the last submission
  uint32_t submitted_ = 0;        // the last sequence number submitted
  uint32_t lost_from_ = 1;        // [lost_from_, lost_through_]: sequences that did not complete before a reset (when have_lost_)
  uint32_t lost_through_ = 0;
  bool have_lost_ = false;
  bool rewind_ = false;           // a reset since the last submission: the ring is rewound before the next
  uint32_t next_ = 0;             // byte offset in the ring of the next request
  bool first_ = true;             // the render prologue is still due
};

}  // namespace hardware::intel_skl
