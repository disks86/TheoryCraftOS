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

// GPU memory objects of the Gen8 unit (docs/Hardware/Intel/Gen8Broadwell.md 7 steps 9 and 10, 9.2, 10.1, 10.5, 10.8):
//
//  - Gen8GgttBuffer: one zeroed DMA block bound into the GGTT (status pages, workaround and state batches, context images, rings,
//    timeline pages). The GGTT range is released (its entries back to scratch) before the memory is freed.
//  - IntelGen8Context: one logical ring context: its image (IntelGen8ContextImage over the image buffer), its ring (IntelMemRing), a
//    timeline page of its own (10.8: the sequence number at byte 0x100, so the request framing's initial breadcrumb applies) and the
//    scheduler's Gen8SchedContext. Built fresh (restore inhibit, 10.5 last paragraph) or from the engine's default image (10.6), and
//    rebuilt from it after a reset found it guilty (15.4 step 7).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8ContextImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Scheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRing.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_gen8 {

using intel_mem::MemStatus;

class Gen8GgttBuffer {
 public:
  Gen8GgttBuffer() = default;
  ~Gen8GgttBuffer() { release(); }
  Gen8GgttBuffer(const Gen8GgttBuffer&) = delete;
  Gen8GgttBuffer& operator=(const Gen8GgttBuffer&) = delete;

  // `bytes` (rounded up to pages) of zeroed memory, a GGTT range for it under `placement`, the entries bound with `cache`. OutOfMemory,
  // or the GGTT's NoSpace / bind status; nothing is left allocated on failure.
  [[nodiscard]] MemStatus allocate(allocators::IAllocator& allocator, intel_mem::IntelMemGgtt& ggtt, uint64_t bytes, CacheLevel cache,
                                   const intel_mem::GgttPlacement& placement = intel_mem::GgttPlacement{});
  // The GGTT range back (entries to scratch), then the memory freed. Nothing happens for an empty buffer.
  void release();

  bool valid() const { return buffer_.valid(); }
  uint64_t ggtt() const { return address_; }
  uint64_t bytes() const { return buffer_.size(); }
  ByteView view() const { return buffer_.view(); }
  // The block as dwords (DmaBuffer blocks are page aligned and a whole number of pages).
  ArrayView<uint32_t> dwords() const { return buffer_.view().cast<uint32_t>(); }
  // The CPU wrote what the GPU will read; the GPU wrote what the CPU will read.
  void clean() const { buffer_.clean(); }
  void invalidate() const { buffer_.invalidate(); }

 private:
  intel_mem::IntelMemGgtt* ggtt_ = nullptr;
  driver::DmaBuffer buffer_;
  uint64_t address_ = 0;
};

struct Gen8ContextConfig {
  Gen8Engine engine = Gen8Engine::Rcs;
  uint32_t ring_bytes = 16 * 1024;       // 4 KiB to 2 MiB in 4 KiB steps (10.5 RING_CTL)
  IntelGen8AddressSpace* vm = nullptr;   // required: the PPGTT the context's user batches run in
  uint64_t wa_batch_ggtt = 0;            // render: the indirect-context workaround batch (10.7); 0: none
  uint32_t wa_batch_bytes = 0;
  uint32_t power_clock_state = 0;        // render: R_PWR_CLK_STATE (5.9)
};

class IntelGen8Context {
 public:
  static constexpr uint32_t kSeqnoDword = 0x40;   // 10.8: byte 0x100 of the timeline page

  IntelGen8Context(const Gen8DeviceInfo& device, const intel_mem::IntelMemDevice& mem_device);
  IntelGen8Context(const IntelGen8Context&) = delete;
  IntelGen8Context& operator=(const IntelGen8Context&) = delete;
  ~IntelGen8Context() { release(); }

  // Allocates and binds the image, the ring and the timeline page and writes the image: from `default_image` (page 1 onwards of a
  // recorded image) when it is not empty, else fresh. BadArgument for a configuration the image writer or the ring refuses (no address
  // space, an engine the device lacks, a bad ring size); OutOfMemory / NoSpace from the allocations. Nothing stays allocated on failure.
  [[nodiscard]] MemStatus build(allocators::IAllocator& allocator, intel_mem::IntelMemGgtt& ggtt, const Gen8ContextConfig& config,
                                ConstByteView default_image);
  // 15.4 step 7 / a context the CPU must start over: the image written again (from `default_image`, or fresh when it is empty) with the
  // same parameters, the ring emptied at its current tail and the timeline left as it is; the next submission forces a restore.
  [[nodiscard]] MemStatus rebuild(ConstByteView default_image);
  void release();

  bool ready() const { return sched_.has_value(); }
  Gen8Engine engine() const { return params_.engine; }
  Gen8SchedContext& sched() { return sched_.value(); }
  const Gen8ContextParams& params() const { return params_; }
  IntelGen8ContextImage& image_writer() { return writer_; }
  const Gen8GgttBuffer& image() const { return image_; }
  const intel_mem::IntelMemRing& ring() const { return ring_; }
  // The last sequence number the GPU stored for this context.
  uint32_t completed_seqno() const { return sched_.has_value() ? sched_.value().completed_seqno() : 0; }

 private:
  [[nodiscard]] MemStatus write_image(ConstByteView default_image);

  const Gen8DeviceInfo& device_;
  intel_mem::IntelMemDevice mem_device_;
  Gen8ContextParams params_;
  Gen8GgttBuffer image_, ring_memory_, timeline_;
  IntelGen8ContextImage writer_;
  intel_mem::IntelMemRing ring_;
  Optional<Gen8SchedContext> sched_;
};

}  // namespace hardware::intel_gen8
