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

// The ring command sequences of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 10, in their exact Gen7 forms: the flush and
// invalidate of each engine, the breadcrumb that ends a request (with the 32 repeated stores of the non-render engines), the batch
// start of each chip and the batch end, the address-space switch from the ring, the render context switch (Haswell's PSMI bracket,
// the forced reload, MI_SET_CONTEXT, the L3 remap loads) and the stream-output offset reset. Each writes into an IntelMemCommandWriter
// and writes nothing when the sequence does not fit (NoSpace) or an argument is against the document (BadArgument).
//
// The PIPE_CONTROLs of these sequences already satisfy the rules of section 11; when an IntelGen7PipeControl tracks the same stream,
// pass it so that its every-fourth count sees them.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7PipeControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7 {

enum class Engine : uint8_t { Render, Video, Blitter, VideoEnhance };
inline constexpr uint32_t kEngineCount = 4;
uint32_t engine_base(Engine engine);
// Whether the chip has the engine (the video enhancement engine is Haswell's).
bool has_engine(const Gen7Variant& variant, Engine engine);

// Status page layout used by the sequences (section 10).
inline constexpr uint32_t kSeqnoOffset = 0x100;        // dword index 0x40: the last completed sequence number
inline constexpr uint32_t kFlushScratchOffset = 0x200; // dword index 0x80: the target of the non-render flushes
// GT scratch page offsets (section 10): the render flush's write target and the serializing store target.
inline constexpr uint32_t kScratchFlushOffset = 128;
inline constexpr uint32_t kScratchStoreOffset = 0;

// MI encodings of section 10's table.
namespace mi {
inline constexpr uint32_t kNoop = 0x00000000;
inline constexpr uint32_t kUserInterrupt = 0x01000000;
inline constexpr uint32_t kArbOff = 0x04000000, kArbOn = 0x04000001;
inline constexpr uint32_t kBatchBufferEnd = 0x05000000;
inline constexpr uint32_t kSetContext = 0x0c000000;   // + 1 (DW0 length)
inline constexpr uint32_t kSetContextGgtt = 1u << 8, kSaveExtended = 1u << 3, kRestoreExtended = 1u << 2, kForceRestore = 1u << 1,
                          kRestoreInhibit = 1u << 0;
inline constexpr uint32_t kStoreDwordIndex = 0x10800001;
inline constexpr uint32_t kLoadRegisterImm = 0x11000000;   // | (2n - 1)
inline constexpr uint32_t kStoreRegisterMemGgtt = 0x12000001 | (1u << 22);
inline constexpr uint32_t kFlushDw = 0x13000001;
inline constexpr uint32_t kFlushDwStoreIndex = 1u << 21, kFlushDwTlbInvalidate = 1u << 18, kFlushDwStoreDword = 1u << 14,
                          kFlushDwVideoInvalidate = 1u << 7;
inline constexpr uint32_t kFlushDwGgtt = 1u << 2;   // DW1
inline constexpr uint32_t kBatchBufferStart = 0x18800000;
inline constexpr uint32_t kBatchPpgtt = 1u << 8;        // Ivy Bridge, Bay Trail: non-secure from the PPGTT; Haswell: the PPGTT
inline constexpr uint32_t kBatchNonSecureHsw = 1u << 13;
}  // namespace mi

// Masked-register helpers for MI_LOAD_REGISTER_IMM values.
constexpr uint32_t masked_bit_enable(uint32_t bits) { return (bits << 16) | bits; }
constexpr uint32_t masked_bit_disable(uint32_t bits) { return bits << 16; }

// RING_PP_DIR_BASE for a directory at GGTT slot `first_slot` (section 9: a multiple of 16).
constexpr uint32_t pp_dir_for_slot(uint32_t first_slot) { return (first_slot * 4u) << 10; }

// The L3 remap data of one slice (section 14): GEN7_L3LOG(slice, 0..31).
struct L3RemapSlice {
  uint32_t slice = 0;
  uint32_t log[32] = {};
};

struct ContextSwitch {
  uint32_t image = 0;                  // GGTT address of the incoming context's image (page aligned)
  bool image_valid = false;            // true: the image holds saved state (restore it); false: never used (restore inhibit)
  bool force_reload = false;           // switch to `default_image` first so that a switch to the same context is not skipped
  uint32_t default_image = 0;          // the kernel's default context (page aligned), for force_reload
  ArrayView<const L3RemapSlice> l3_remap;   // slices whose remap data this context has not loaded yet
};

class IntelGen7Commands {
 public:
  // `scratch_ggtt`: the GT scratch page (page aligned); `stream`: the PIPE_CONTROL tracker of the render ring, if any.
  IntelGen7Commands(const Gen7Variant& variant, uint32_t scratch_ggtt, IntelGen7PipeControl* stream = nullptr)
      : hsw_(variant.hsw()), variant_(variant), scratch_(scratch_ggtt), stream_(stream) {}

  // Section 10 "Flushes".
  [[nodiscard]] intel_mem::MemStatus flush(intel_mem::IntelMemCommandWriter& w, Engine engine);
  [[nodiscard]] intel_mem::MemStatus invalidate(intel_mem::IntelMemCommandWriter& w, Engine engine);
  [[nodiscard]] intel_mem::MemStatus flush_and_invalidate(intel_mem::IntelMemCommandWriter& w, Engine engine);
  // Section 10 "Breadcrumb": the sequence number to the status page (GGTT address `status_page`), then the user interrupt.
  [[nodiscard]] intel_mem::MemStatus breadcrumb(intel_mem::IntelMemCommandWriter& w, Engine engine, uint32_t status_page, uint32_t seqno);
  static uint32_t breadcrumb_dwords(Engine engine) { return engine == Engine::Render ? 6u : 104u; }
  // Section 10 "Starting a batch". The address is dword aligned (GGTT for privileged batches, PPGTT for user batches).
  [[nodiscard]] intel_mem::MemStatus batch_start(intel_mem::IntelMemCommandWriter& w, uint32_t address, intel_mem::BatchMode mode) const;
  // MI_BATCH_BUFFER_END, padded to an even number of dwords (into the batch buffer's own writer).
  [[nodiscard]] intel_mem::MemStatus batch_end(intel_mem::IntelMemCommandWriter& w) const;
  // Section 10 "Switching address spaces".
  [[nodiscard]] intel_mem::MemStatus switch_address_space(intel_mem::IntelMemCommandWriter& w, Engine engine, uint32_t pp_dir);
  // Section 10 "Logical context switch" (render engine).
  [[nodiscard]] intel_mem::MemStatus switch_context(intel_mem::IntelMemCommandWriter& w, const ContextSwitch& context);
  // I915_EXEC_GEN7_SOL_RESET (section 10, batch scanning): the four GEN7_SO_WRITE_OFFSET registers to 0, then MI_NOOP. Render only.
  [[nodiscard]] intel_mem::MemStatus sol_reset(intel_mem::IntelMemCommandWriter& w, Engine engine) const;

 private:
  bool hsw_;
  Gen7Variant variant_;
  uint32_t scratch_;
  IntelGen7PipeControl* stream_;
};

}  // namespace hardware::intel_gen7
