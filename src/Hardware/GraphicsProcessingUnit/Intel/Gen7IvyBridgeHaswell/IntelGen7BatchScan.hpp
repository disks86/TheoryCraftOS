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

// How a user batch runs on Gen7 (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 10, "Batch scanning" and the execbuffer rules
// after it):
//
//  - plan_batch(): the Gen7 rules of the execbuffer call. I915_EXEC_SECURE needs DRM master and CAP_SYS_ADMIN (EPERM) and makes the
//    batch a GGTT batch; I915_EXEC_GEN7_SOL_RESET only on the render engine (EINVAL); the start offset and length multiples of 8
//    (EINVAL); a batch with relocations that is not pinned stays at or above 256 KiB; a batch of length 0 runs unscanned and
//    unprivileged; every other batch is scanned.
//  - scan_batch(): MemoryAndSubmission's command parser (MemoryAndSubmission.md 17.1) on the engine's Gen7 tables, into the shadow
//    copy with its two-dword trampoline. Structural errors fail the call (EINVAL); a policy violation still runs, unprivileged.
//  - emit_batch(): the ring commands: the SOL reset when asked, then the batch start(s): a secure batch privileged from the GGTT; an
//    unscanned one non-secure from the PPGTT; a scanned one as the GGTT shadow at offset 0, privileged, then the trampoline mapping at
//    the batch's length, non-secure.
//  - parser_table_mismatches(): the parser's tables checked row for row against part 2 of this document's Registers companion (the
//    generated reg::kParserRows), so a difference between the two documents is found by the unit's tests.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommandParser.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7 {

// The execbuffer flags these rules read (the i915 uAPI values).
inline constexpr uint64_t kExecSolReset = 0x100;   // I915_EXEC_GEN7_SOL_RESET
inline constexpr uint64_t kExecSecure = 0x200;     // I915_EXEC_SECURE
// Section 10: a relocated, unpinned batch is placed at or above this address.
inline constexpr uint64_t kRelocatedBatchBias = 256 * 1024;

struct Gen7BatchRequest {
  Engine engine = Engine::Render;
  uint64_t flags = 0;
  uint32_t start_offset = 0;   // bytes into the batch object
  uint32_t length = 0;         // bytes; 0: the batch runs unscanned
  bool relocations = false;    // the batch object has relocation entries (and NO_RELOC was not given)
  bool pinned = false;         // the batch has a fixed (soft-pinned) address
  bool drm_master = false;
  bool sys_admin = false;
};

enum class Gen7BatchPath : uint8_t {
  Secure,      // I915_EXEC_SECURE: the user's batch, privileged, from the GGTT
  Unscanned,   // length 0: the user's batch, non-secure, from the PPGTT
  Scanned,     // the shadow copy and its trampoline
};

struct Gen7BatchPlan {
  Gen7BatchPath path = Gen7BatchPath::Unscanned;
  bool sol_reset = false;
  uint64_t bias = 0;   // the lowest address the batch may be placed at
  intel_mem::ParserEngine parser = intel_mem::ParserEngine::None;
};

// 0, -EPERM or -EINVAL (negated Linux errno values).
[[nodiscard]] int32_t plan_batch(const Gen7Variant& variant, const Gen7BatchRequest& request, Gen7BatchPlan* plan);

// The shadow buffer needs room for the batch plus the trampoline (8 bytes).
inline constexpr uint32_t shadow_dwords(uint32_t length_bytes) { return length_bytes / 4 + intel_mem::kParserTrampolineDwords; }

// Scans `batch` (from the start offset on, `length` bytes as dwords) into `shadow` (shadow_dwords(length) long). `batch_address` is the
// PPGTT address of batch[0], the target of the trampoline after a violation. 0 (`*result` says whether the scan allowed everything)
// or -EINVAL (a structural error, a bad argument).
[[nodiscard]] int32_t scan_batch(const Gen7Variant& variant, const Gen7BatchPlan& plan, ArrayView<const uint32_t> batch,
                                 uint32_t batch_address, ArrayView<uint32_t> shadow, intel_mem::ParseResult* result);

struct Gen7BatchAddresses {
  uint32_t batch = 0;          // the batch at its start offset: GGTT for Secure, PPGTT for Unscanned
  uint32_t shadow_ggtt = 0;    // Scanned: the shadow in the GGTT
  uint32_t shadow_ppgtt = 0;   // Scanned: the shadow's read-only PPGTT mapping
  uint32_t length = 0;         // Scanned: the batch length in bytes (the trampoline's offset)
};

// The ring commands that start the batch. Ok, NoSpace (nothing written) or BadArgument.
[[nodiscard]] intel_mem::MemStatus emit_batch(const IntelGen7Commands& commands, const Gen7BatchPlan& plan, const Gen7BatchAddresses& a,
                                              intel_mem::IntelMemCommandWriter& w);
// The same count without writing (the ring space a submission reserves).
uint32_t emit_batch_dwords(const Gen7BatchPlan& plan);

// Rows of reg::kParserRows that the parser's tables do not hold with the same mask, length and action, plus parser rows the companion
// does not list. 0 when the two agree. `first_bad` (optional) receives the name of the first difference.
uint32_t parser_table_mismatches(const char** first_bad = nullptr);

}  // namespace hardware::intel_gen7
