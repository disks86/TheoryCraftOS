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

// Incremental rendering for tiler heaps that reach max_chunks (docs/Hardware/Arm/MaliValhallCsf.md 10.9, 10.10). When the kernel gives no chunk on a
// TILER_OOM event, the firmware runs the user stream's TILER_OOM exception handler (SET_EXCEPTION_HANDLER type 2). The handler built here:
//
//   1. selects its own scoreboard entries (the main stream's tiling still holds its entries: waiting on them would never end) and saves every register
//      the stream may use, except the handler's reserved address pair, into the OOM context;
//   2. loads the incremental-render counter from the OOM context and renders the partial frame with the "first" framebuffer (counter 0) or the
//      "middle" one (counter non-zero), through encode_fragment_job: FRAGMENT SRs and RUN_FRAGMENT / RUN_FRAGMENT2, then FINISH_FRAGMENT on the
//      completed chunk range of the Tiler Context (offset 40) with "increment fragment completed", which returns those chunks to the heap;
//   3. increments the counter (SYNC_ADD64 of 1), zeroes the Tiler Context fields at offsets 0, 40 and 48 (the polygon list and the completed range),
//      cleans and invalidates the L2 and LSC caches (FLUSH_CACHE2 3 / 3);
//   4. restores the registers and the main stream's scoreboard selection, and returns (the handler ends at the end of its buffer, as a CALL).
//
// The final fragment pass of the frame (encode_final_fragment) uses the "last" framebuffer when the counter is non-zero and the normal one otherwise,
// and resets the counter for the next frame.
//
// The OOM context (kOomContextBytes, 64-byte aligned, zeroed by init_oom_context) is the driver's own layout: the counter as a u64 at 0 in the shape of
// a sync object (u64 value, u32 error at 8: SYNC_ADD64 propagates errors there), the register save area at kOomSaveOffset (register r at + 4 r).
// What the first / middle / last framebuffers contain (preloading the partial results, writing them back) is the render pass's choice
// (MaliCsfGraphicsDevice); the handler only selects between them.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStream.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_csf {

inline constexpr uint32_t kOomCounterOffset = 0;
inline constexpr uint32_t kOomSaveOffset = 64;
inline constexpr uint32_t kOomMaxRegisters = 128;   // CS registers a save area holds (CS_FEATURES reports at most 128 in the document's range)
inline constexpr uint32_t kOomContextBytes = kOomSaveOffset + kOomMaxRegisters * 4;
inline constexpr uint32_t kOomContextAlignment = 64;

// Zeroes an OOM context. InvalidArgument when `memory` is shorter than kOomContextBytes.
[[nodiscard]] Status init_oom_context(ByteView memory);

struct IncrementalRender {
  uint64_t oom_context_va = 0;          // kOomContextAlignment aligned
  uint64_t tiler_context_va = 0;        // the pass's Tiler Context
  FramebufferEncoded first, middle;     // the incremental-render framebuffers (encode_framebuffer)
  // Registers: `address_reg` (even pair) is the handler's own and must not be used by the main stream (it is not saved); `counter_reg`, the
  // fragment job's `range_reg` (4 registers) and `scratch_reg` (2) are saved and restored like every other register.
  uint32_t address_reg = 0, counter_reg = 0, range_reg = 0, scratch_reg = 0;
  // The handler's scoreboard entries (three distinct ones, none of them the main stream's), and the main stream's selection restored at the end.
  uint32_t endpoint_slot = 0, other_slot = 0, finish_slot = 0;
  uint32_t main_endpoint_slot = 0, main_other_slot = 0;
};

// Writes the TILER_OOM exception handler into `stream` (a buffer of its own, ended with finish()). InvalidArgument for a bad description (registers
// that overlap or are odd, scoreboard entries that are not distinct, a context address of 0 or misaligned, a framebuffer that encode_fragment_job
// refuses); Unsupported when the stream fails (CsBuilder::error(), e.g. Full).
[[nodiscard]] Status encode_oom_handler(uint32_t arch, const IncrementalRender& render, CsBuilder& stream);

// SET_EXCEPTION_HANDLER type 2 for the handler at `handler_va` (8-byte aligned) of `handler_bytes` (non-zero, a multiple of 8, CsBuilder::bytes()),
// through the pair `address_reg` and the register `length_reg`.
[[nodiscard]] Status encode_install_oom_handler(CsBuilder& stream, uint64_t handler_va, uint32_t handler_bytes, uint32_t address_reg, uint32_t length_reg);

// The frame's final fragment pass: `last` when the OOM context's counter is non-zero, else `normal`; the counter is then reset to 0. `job` is the
// fragment job's registers and scoreboard entries (encode_fragment_job), `counter_reg` (even pair) and `address_reg` (even pair) the registers used
// for the counter. InvalidArgument / Unsupported as encode_oom_handler.
[[nodiscard]] Status encode_final_fragment(uint32_t arch, const FramebufferEncoded& normal, const FramebufferEncoded& last, uint64_t oom_context_va,
                                           const FragmentJob& job, uint32_t counter_reg, uint32_t address_reg, CsBuilder& stream);

}  // namespace hardware::mali_csf
