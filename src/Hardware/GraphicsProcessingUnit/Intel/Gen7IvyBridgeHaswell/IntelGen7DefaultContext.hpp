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

// The default render context (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 7 step 11 and section 10 "Logical context switch"):
//
//  - the image size: Haswell 17 pages; Ivy Bridge and Bay Trail from GEN7_CXT_SIZE, (bits 15:9 + bits 5:0) x 64 bytes rounded up to a
//    page;
//  - the recording: on the render engine, a switch to the new image with restore inhibit, a flush, the context workaround registers as
//    one MI_LOAD_REGISTER_IMM (section 16), a flush, the golden state batch (GoldenState companion) relocated to its GGTT address and
//    run privileged, then a switch to a second, scratch image so that the hardware saves the default one;
//  - the kept copy: once the recording has completed, the saved image is copied to system memory; every new context image starts as
//    that copy (and its first MI_SET_CONTEXT is then a normal restore). The copy and the default image survive suspend.
//
// The GGTT objects come from IIntelGen7GgttObjects and the commands run through IIntelGen7RenderRing (the registration provides both:
// the GGTT of MemoryAndSubmission and the render ring of this unit).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mmio.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_gen7 {

inline constexpr uint32_t kHaswellContextBytes = 17 * 4096;
inline constexpr uint32_t kGen7CxtSize = 0x21a8;

// Section 10: the render context image size. BadArgument on an Ivy Bridge or Bay Trail whose GEN7_CXT_SIZE reads 0 (no size),
// Dead when it reads all-ones, NoWake when it cannot be read.
[[nodiscard]] intel_mem::MemStatus context_image_bytes(const Gen7Variant& variant, IIntelGen7Mmio& mmio, uint32_t* bytes);

// The golden batch with its relocations applied for a buffer at GGTT address `ggtt`, as little-endian dwords into `out` (at least
// golden::kBatchDwords * 4 bytes). BadArgument when `out` is too small or a relocated value would wrap past 4 GiB.
[[nodiscard]] intel_mem::MemStatus write_golden_batch(ByteView out, uint32_t ggtt);

struct Gen7GgttObject {
  uint32_t ggtt = 0;   // its GGTT address (page aligned)
  ByteView cpu;        // the CPU's view of its pages
  uint64_t handle = 0;
};

class IIntelGen7GgttObjects {
 public:
  // `bytes` rounded up to pages, mapped in the GGTT with `usage`. Ok, OutOfMemory or NoSpace.
  [[nodiscard]] virtual intel_mem::MemStatus allocate(uint32_t bytes, Gen7Usage usage, Gen7GgttObject* out) = 0;
  virtual void release(const Gen7GgttObject& object) = 0;

 protected:
  ~IIntelGen7GgttObjects() = default;
};

class IIntelGen7RenderRing {
 public:
  // Runs `commands` on the render ring and waits until they have completed. Ok, Timeout (a hang), NoSpace, or the ring's error.
  [[nodiscard]] virtual intel_mem::MemStatus run(ArrayView<const uint32_t> commands) = 0;

 protected:
  ~IIntelGen7RenderRing() = default;
};

class IntelGen7DefaultContext {
 public:
  // The recording's ring commands fit in this many dwords.
  static constexpr uint32_t kRecordingDwords = 512;

  IntelGen7DefaultContext(const Gen7Variant& variant, IIntelGen7Mmio& mmio, IntelGen7Commands& commands, IIntelGen7GgttObjects& objects,
                          IIntelGen7RenderRing& ring, allocators::IAllocator& allocator)
      : variant_(variant), mmio_(mmio), commands_(commands), objects_(objects), ring_(ring), kept_(allocator) {}
  IntelGen7DefaultContext(const IntelGen7DefaultContext&) = delete;
  IntelGen7DefaultContext& operator=(const IntelGen7DefaultContext&) = delete;
  ~IntelGen7DefaultContext() { destroy(); }

  // Section 7 step 11. Busy when already made; on failure nothing is kept.
  [[nodiscard]] intel_mem::MemStatus create();
  void destroy();
  bool ready() const { return ready_; }

  // The recording sequence alone (for tests): the ring commands for images `image` and `save`, the golden batch at `batch`.
  [[nodiscard]] intel_mem::MemStatus record(intel_mem::IntelMemCommandWriter& w, uint32_t image, uint32_t save, uint32_t batch);

  uint32_t image_bytes() const { return bytes_; }
  // The default context's image (the target of forced reloads).
  uint32_t image_ggtt() const { return image_.ggtt; }
  // A new context image starts as the kept copy. BadArgument when `image` is not image_bytes() long; NotReady before create().
  [[nodiscard]] intel_mem::MemStatus fill_new_image(ByteView image) const;
  ConstByteView kept() const { return kept_.view(); }

 private:
  Gen7Variant variant_;
  IIntelGen7Mmio& mmio_;
  IntelGen7Commands& commands_;
  IIntelGen7GgttObjects& objects_;
  IIntelGen7RenderRing& ring_;
  ByteBuffer kept_;
  Gen7GgttObject image_;
  uint32_t bytes_ = 0;
  bool ready_ = false;
};

}  // namespace hardware::intel_gen7
