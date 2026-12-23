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

// Request construction on an engine's ring (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 10 "Submitting"): each request is
//
//  1. the cache and TLB invalidating flush;
//  2. render engine with a residual clear (switching between two unprivileged contexts, section 10 "Residual clear"): the kernel's
//     address space, MI_SET_CONTEXT to the kernel's default context with restore inhibit, the clear batch (privileged), a flush and an
//     invalidate; the request's own address space is then always loaded again;
//  3. the address-space switch when the request's PPGTT differs from the engine's (section 10 "Switching address spaces");
//  4. render engine, if the context differs: MI_SET_CONTEXT with its arbitration, PSMI and L3 remap steps;
//  5. the stream-output offset reset when the batch asked for it (I915_EXEC_GEN7_SOL_RESET, render engine);
//  6. MI_BATCH_BUFFER_START for each batch the caller gives (the command parser's shadow and its trampoline are chosen by the
//     submission path: status file item F8);
//  7. a flush, then the breadcrumb: the sequence number to the status page and the user interrupt (completion: IntelGen7Completion).
//
// The request is assembled into a staging buffer first so that the ring is reserved once for the exact size (and a request that does
// not fit is refused before anything reaches the ring). The ring offsets of the request and of its payload (the batch starts) are
// returned for hang recovery, which overwrites a guilty request's payload with MI_NOOP and keeps its breadcrumb (section 15, blame).
//
// Not synchronized: the engine's submission path owns the object, as it owns the ring.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRing.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7 {

struct Gen7Batch {
  uint32_t address = 0;                                    // dword aligned
  intel_mem::BatchMode mode = intel_mem::BatchMode::User;  // Privileged: GGTT and secure (the parser's shadow, the driver's batches)
};

struct Gen7ResidualClear {
  uint32_t batch = 0;           // GGTT address of the object build_residual_clear() wrote
  uint32_t kernel_pp_dir = 0;   // RING_PP_DIR_BASE of the kernel's own address space
  uint32_t default_image = 0;   // GGTT address of the kernel's default context image
};

struct Gen7Request {
  Engine engine = Engine::Render;
  uint32_t status_page = 0;                        // GGTT address of the engine's status page
  uint32_t seqno = 0;                              // IntelGen7Completion::seqno() of the request's fence
  bool switch_address_space = false;               // the engine's PPGTT is another one (or its entries changed)
  uint32_t pp_dir = 0;
  const ContextSwitch* context = nullptr;          // render engine: switch to this context first
  const Gen7ResidualClear* residual_clear = nullptr;   // render engine, with `context`: clear the old context's state first
  bool sol_reset = false;                          // render engine
  ArrayView<const Gen7Batch> batches;              // may be empty (a heartbeat or a pure breadcrumb)
};

// Byte offsets in the ring.
struct Gen7RequestSpan {
  uint32_t start = 0;           // where the request begins (after any wrap fill)
  uint32_t payload_start = 0;   // the first batch start
  uint32_t payload_end = 0;     // after the last one
  uint32_t end = 0;             // the new tail (write it to RING_TAIL to submit)
};

class IntelGen7Requests {
 public:
  static constexpr uint32_t kMaxDwords = 1024;

  IntelGen7Requests(IntelGen7Commands& commands, const Gen7Variant& variant) : commands_(commands), variant_(variant) {}
  IntelGen7Requests(const IntelGen7Requests&) = delete;
  IntelGen7Requests& operator=(const IntelGen7Requests&) = delete;

  // Assembles the request into `w`; `*payload_start` / `*payload_end` are dword counts of `w` around the batch starts. BadArgument for
  // an engine the chip lacks, a context or SOL reset off the render engine, a residual clear without a context switch; NoSpace if `w`
  // is too small (what was written is then unusable).
  [[nodiscard]] intel_mem::MemStatus assemble(const Gen7Request& request, intel_mem::IntelMemCommandWriter& w, uint32_t* payload_start,
                                              uint32_t* payload_end);
  // Assembles the request and writes it into the ring (one reservation). NoSpace if the ring has no room now (nothing changed:
  // retire requests and retry), or if the request is longer than kMaxDwords. The ring's tail is then span->end.
  [[nodiscard]] intel_mem::MemStatus emit(intel_mem::IntelMemRing& ring, const Gen7Request& request, Gen7RequestSpan* span);

  // Hang recovery: the payload of a request already in the ring overwritten with MI_NOOP (its breadcrumb is kept, so it still
  // signals). BadArgument for a span that is not inside the ring.
  [[nodiscard]] static intel_mem::MemStatus blank_payload(intel_mem::IntelMemRing& ring, const Gen7RequestSpan& span);

 private:
  IntelGen7Commands& commands_;
  Gen7Variant variant_;
  uint32_t staging_[kMaxDwords] = {};
};

}  // namespace hardware::intel_gen7
