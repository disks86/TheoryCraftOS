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

// The flush commands of docs/Hardware/Intel/Gen4Gen5.md 10.2 in the form of each generation, with the rules the document attaches to
// them, and the request sequence of 10.4 with the logical-context switch of 10.5.
//
//  - MI_FLUSH: bit 1 invalidates the state/instruction cache, bit 2 inhibits the render-cache flush, bit 3 resets the global snapshot
//    count, bit 5 invalidates the indirect state pointers (G4X and Ironlake only); bit 0 is left 0.
//  - PIPE_CONTROL (4 dwords, header 0x7A000002): post-sync operation, depth stall, write-cache flush, instruction/state cache invalidate
//    (not on Ironlake), texture cache flush and indirect state pointers disable (G4X, ILK), notify. Rules enforced (BadArgument): a
//    post-sync write needs an 8-byte aligned GGTT address (dword 1 bit 2 is set by the encoder); depth stall is not combined with a
//    write-cache flush; a depth-count or timestamp write is not combined with a write-cache flush; on Ironlake dword 1 bit 0 (depth
//    cache flush inhibit) stays 0 (erratum) and bit 1 (stall at pixel scoreboard) is allowed only without a post-sync write.
//
// The request (10.4), render engine: the invalidating flush (MI_FLUSH with invalidate, PIPE_CONTROL write to the scratch page, twelve
// MI_FLUSH, the same PIPE_CONTROL, MI_FLUSH again), the context switch, MI_BATCH_BUFFER_START, the breadcrumb (MI_FLUSH, 16 dummy
// stores to status-page dword 0x80 (8 on Ironlake), 8 stores to dword 0x40, MI_USER_INTERRUPT), padded to a qword. Video engine: the
// flush is MI_FLUSH, MI_NOOP; no context switch; the rest the same.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"

namespace hardware::intel_gen4 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

// MI_FLUSH flag bits (10.2).
inline constexpr uint32_t kMiFlush = 0x02000000;
inline constexpr uint32_t kMiFlushInvalidate = 1u << 1;
inline constexpr uint32_t kMiFlushNoRenderCacheFlush = 1u << 2;
inline constexpr uint32_t kMiFlushResetSnapshotCount = 1u << 3;
inline constexpr uint32_t kMiFlushInvalidateIndirectState = 1u << 5;   // G4X, ILK

[[nodiscard]] MemStatus mi_flush(GenIndex gen, uint32_t flags, IntelMemCommandWriter& w);

enum class PostSync : uint8_t { None = 0, WriteImmediate = 1, WriteDepthCount = 2, WriteTimestamp = 3 };

struct PipeControl {
  PostSync post_sync = PostSync::None;
  bool depth_stall = false;
  bool write_cache_flush = false;
  bool instruction_cache_invalidate = false;   // 965G, 965GM, G4X
  bool texture_cache_flush = false;            // G4X, ILK
  bool indirect_state_pointers_disable = false;   // G4X, ILK
  bool notify = false;
  uint32_t address = 0;          // GGTT address of the post-sync write (8-byte aligned)
  uint64_t immediate = 0;        // for WriteImmediate
  bool stall_at_pixel_scoreboard = false;   // ILK dword 1 bit 1
};
inline constexpr uint32_t kPipeControlDwords = 4;
[[nodiscard]] MemStatus pipe_control(GenIndex gen, const PipeControl& pc, IntelMemCommandWriter& w);

// --- 10.5 logical context switch

struct ContextSwitch {
  uint32_t image = 0;            // GGTT address of the image (page aligned)
  bool image_valid = false;      // false the first time (and after a reset): restore inhibit instead of restore extended state
  // The forced restore of an image the hardware believes loaded: first a switch to the driver's default image with restore inhibit.
  bool forced_restore = false;
  uint32_t default_image = 0;
};
// MI_SET_CONTEXT dword 1 flags (10.2, 10.5).
inline constexpr uint32_t kSetContextGtt = 0x100, kSetContextSaveExtended = 0x8, kSetContextRestoreExtended = 0x4,
                          kSetContextRestoreInhibit = 0x1;
uint32_t context_switch_dwords(GenIndex gen, const ContextSwitch& sw);
[[nodiscard]] MemStatus emit_context_switch(GenIndex gen, const ContextSwitch& sw, IntelMemCommandWriter& w);

// --- 10.4 the request

// Status page byte offsets of 10.4.
inline constexpr uint32_t kStatusSequenceOffset = 0x100;   // dword 0x40: the completed sequence number
inline constexpr uint32_t kStatusScratchOffset = 0x200;    // dword 0x80: the dummy stores
uint32_t dummy_store_count(GenIndex gen);                   // 16 on 965/G4X, 8 on Ironlake
inline constexpr uint32_t kRealStoreCount = 8;
inline constexpr uint32_t kInvalidateDelayFlushes = 12;

struct Request {
  Engine engine = Engine::Render;
  uint32_t scratch = 0;            // GGTT address of the 4 KiB scratch buffer the invalidating PIPE_CONTROL writes (render)
  bool switch_context = false;
  ContextSwitch context;           // render only
  uint32_t batch = 0;              // GGTT address of the batch
  intel_mem::BatchMode mode = intel_mem::BatchMode::User;   // 0x18800180 (user) or 0x18800080 (privileged)
  uint32_t sequence = 0;
};

uint32_t request_dwords(GenIndex gen, const Request& request);
// Emits the whole request. BadArgument for a request against the document (no scratch on the render engine, a context switch on the
// video engine, a misaligned address); NoSpace if the writer is too small (nothing useful was written: the caller drops the reservation).
[[nodiscard]] MemStatus emit_request(GenIndex gen, const Request& request, IntelMemCommandWriter& w);
// The invalidating flush alone (10.4 step 1), render engine.
[[nodiscard]] MemStatus emit_invalidating_flush(GenIndex gen, uint32_t scratch, IntelMemCommandWriter& w);
inline constexpr uint32_t kInvalidatingFlushDwords = 1 + kPipeControlDwords + kInvalidateDelayFlushes + kPipeControlDwords + 1;
// The breadcrumb (10.4 step 4).
[[nodiscard]] MemStatus emit_breadcrumb(GenIndex gen, uint32_t sequence, IntelMemCommandWriter& w);
uint32_t breadcrumb_dwords(GenIndex gen);

// Completion (10.4): status page dword 0x40 has reached `sequence` (wrap-safe signed compare).
inline bool sequence_passed(uint32_t seen, uint32_t wanted) { return static_cast<int32_t>(seen - wanted) >= 0; }

}  // namespace hardware::intel_gen4
