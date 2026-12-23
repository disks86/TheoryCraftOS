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

// Render context images of Sandy Bridge (docs/Hardware/Intel/Gen6SandyBridge.md section 10.5, the GoldenState and ContextImage
// companions):
//
//  - the golden render state (GoldenState companion): the generated buffer copied into a GGTT-bound buffer of two pages (the batch's
//    last dword and the page after it must be mapped, 10.3), the buffer's address added to the five relocated dwords, run once as a
//    privileged batch in the request that first switches to the template context (restore inhibit);
//  - the image layout (ContextImage companion): the register/state context (dwords 0x000 to 0x39F), with the per-process GTT the
//    11-page layout (register/state context, probe list, 4 pages of pipelined state, 4 pages of ring buffer, the per-process status
//    page), the pipelined 3D state blocks, the statistics counters, the semaphore mailboxes the image keeps (RVSYNC, RBSYNC);
//  - IntelGen6ContextImage reads an image (error records, tests) and clears the saved mailboxes when the sequence numbers restart.
//
// The page positions of the 11-page layout follow the companion's order with each part starting on a page: page 0 register/state
// context (0x3A0 dwords fit one page), page 1 probe list, pages 2 to 5 pipelined state, pages 6 to 9 ring buffer, page 10 status page.
// Without the per-process GTT the pipelined state is inside the register/state context at a position the PRM does not give: reading it
// is Unsupported then.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6ContextImageTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6GoldenState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen6 {

// ---------------------------------------------------------------- the golden state (D11)

inline constexpr uint64_t kGoldenBufferBytes = 2 * 4096;   // the buffer and the page the streamer prefetches after the batch

// Copies the golden buffer into `buffer` (at least kGoldenBufferBytes / 4 dwords; the rest is zeroed) and adds `ggtt` (the buffer's
// GTT address, page aligned) to the relocated dwords. BadArgument for a short buffer, an unaligned address, or a buffer whose end would
// pass 4 GiB (the relocated pointers are 32 bits).
[[nodiscard]] intel_mem::MemStatus build_golden_state(ArrayView<uint32_t> buffer, uint64_t ggtt);
// The batch length to start (up to and including MI_BATCH_BUFFER_END).
constexpr uint32_t golden_batch_bytes() { return golden::kGoldenBatchBytes; }

// ---------------------------------------------------------------- the image layout (D12)

namespace image_layout {
inline constexpr uint32_t kPage = 4096;
inline constexpr uint32_t kRegisterContextDwords = 0x3A0;
inline constexpr uint32_t kPpgttPages = 11;
inline constexpr uint32_t kProbeListPage = 1;
inline constexpr uint32_t kPipelinedPage = 2, kPipelinedPages = 4;
inline constexpr uint32_t kRingPage = 6, kRingPages = 4;
inline constexpr uint32_t kStatusPage = 10;
inline constexpr uint32_t kPipelinedDwords = 0x200;
}  // namespace image_layout

// The statistics counters of dwords 0x30 to 0x49 (64 bits each: two dwords, the low one first).
enum class ContextCounter : uint8_t {
  IaVertices, IaPrimitives, VsInvocations, GsInvocations, SoPrimitivesWritten, SoPrimitiveStorageNeeded, GsPrimitives,
  ClInvocations, ClPrimitives, PsInvocations, PsDepth,
};
inline constexpr uint32_t kContextCounters = 11;

// Which part of a switch keeps a range: restored by a switch with restore inhibit, saved and restored with or without the PPGTT.
bool context_range_restored(const context_image::Range& range, bool restore_inhibit, bool per_process_gtt);
bool context_range_saved(const context_image::Range& range, bool per_process_gtt);
// The range of the register/state context holding `dword` (null past the end).
const context_image::Range* context_range_of(uint32_t dword);

class IntelGen6ContextImage {
 public:
  // `image` is the CPU view of a context image; `per_process_gtt` says which layout it has.
  IntelGen6ContextImage(ByteView image, bool per_process_gtt) : image_(image), ppgtt_(per_process_gtt) {}

  // At least one page (11 with the per-process GTT), a whole number of pages.
  bool valid() const;
  uint64_t bytes() const { return image_.size(); }

  // A dword of the register/state context. False past the end or for an invalid image.
  [[nodiscard]] bool dword(uint32_t index, uint32_t* value) const;
  // A range of the register/state context (kRegisterContext).
  [[nodiscard]] bool range(const context_image::Range& range, ArrayView<const uint32_t>* out) const;
  [[nodiscard]] bool counter(ContextCounter counter, uint64_t* value) const;
  // A block of the pipelined 3D state (kPipelinedState). Unsupported without the per-process GTT (the position is not documented).
  [[nodiscard]] intel_mem::MemStatus pipelined(const context_image::Range& range, ArrayView<const uint32_t>* out) const;
  // The per-process status page (the last page of the 11-page image). Unsupported without the per-process GTT.
  [[nodiscard]] intel_mem::MemStatus status_page(ArrayView<const uint32_t>* out) const;

  // The semaphore mailboxes the image keeps (dwords 0x58 and 0x59, 10.6).
  [[nodiscard]] bool mailboxes(uint32_t* rvsync, uint32_t* rbsync) const;
  // Clears them (10.6: the sequence numbers restart). The image must not be in use by the hardware.
  [[nodiscard]] bool clear_mailboxes();

 private:
  ArrayView<uint32_t> words() const { return image_.cast<uint32_t>(); }

  ByteView image_;
  bool ppgtt_ = false;
};

}  // namespace hardware::intel_gen6
