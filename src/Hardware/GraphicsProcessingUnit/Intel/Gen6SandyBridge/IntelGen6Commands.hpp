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

// What the Sandy Bridge kernel driver writes into its rings (docs/Hardware/Intel/Gen6SandyBridge.md sections 10.3 to 10.5 and 11.9):
//
//  - PIPE_CONTROL in its 4- and 5-dword forms, every rule of 11.9 checked before a dword is written, and the two-command "post-sync
//    non-zero" preamble;
//  - MI_FLUSH_DW in the 3-dword form Linux uses (bit 21: status-page index; bits 15:14 = 1: immediate dword);
//  - the per-engine flush and invalidate recipes of the 10.3 table;
//  - the request: invalidate, MI_BATCH_BUFFER_START (bit 8: unprivileged, from the PPGTT), the engine's tail (breadcrumb at status page
//    byte 0x100 and MI_USER_INTERRUPT);
//  - the address-space switch from the ring (10.4) and the MI_SET_CONTEXT switch (10.5);
//  - the placement and register rules of batches (10.3: alignment, padding, prefetch page, the forbidden register ranges of register
//    loads and stores).
//
// Every emitter checks its arguments and the writer's room first: on failure nothing of the sequence is written (NoSpace for a full
// writer, BadArgument for an argument against the document).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_gen6 {

enum class Engine : uint8_t { Render = 0, Video = 1, Blitter = 2 };
uint32_t engine_base(Engine engine);   // 0x2000, 0x12000, 0x22000
const char* engine_name(Engine engine);

// ---------------------------------------------------------------- PIPE_CONTROL (11.9)

namespace pc {
inline constexpr uint32_t kDepthCacheFlush = 1u << 0;
inline constexpr uint32_t kStallAtPixelScoreboard = 1u << 1;
inline constexpr uint32_t kStateCacheInvalidate = 1u << 2;
inline constexpr uint32_t kConstantCacheInvalidate = 1u << 3;
inline constexpr uint32_t kVfCacheInvalidate = 1u << 4;
inline constexpr uint32_t kDataCacheFlush = 1u << 5;   // named by the Linux header, not by Mesa's description (10.3)
inline constexpr uint32_t kNotify = 1u << 8;
inline constexpr uint32_t kTextureCacheInvalidate = 1u << 10;
inline constexpr uint32_t kInstructionCacheInvalidate = 1u << 11;
inline constexpr uint32_t kRenderTargetCacheFlush = 1u << 12;
inline constexpr uint32_t kDepthStall = 1u << 13;
inline constexpr uint32_t kPostSyncShift = 14;
inline constexpr uint32_t kPostSyncMask = 3u << 14;
inline constexpr uint32_t kWriteImmediate = 1u << 14;
inline constexpr uint32_t kWriteDepthCount = 2u << 14;
inline constexpr uint32_t kWriteTimestamp = 3u << 14;
inline constexpr uint32_t kTlbInvalidate = 1u << 18;
inline constexpr uint32_t kCsStall = 1u << 20;
inline constexpr uint32_t kAddressGgtt = 1u << 2;      // dword 2 bit 2: destination address type GGTT

inline constexpr uint32_t kFlushBits = kRenderTargetCacheFlush | kDepthCacheFlush | kDataCacheFlush;
inline constexpr uint32_t kInvalidateBits = kStateCacheInvalidate | kConstantCacheInvalidate | kVfCacheInvalidate | kTextureCacheInvalidate |
                                            kInstructionCacheInvalidate | kTlbInvalidate;
// Every bit dword 1 may carry on this generation (the Commands companion plus the data-cache flush of 10.3).
inline constexpr uint32_t kKnownBits = kFlushBits | kInvalidateBits | kStallAtPixelScoreboard | kNotify | (1u << 9) | kDepthStall |
                                       kPostSyncMask | (1u << 16) | (1u << 17) | (1u << 19) | kCsStall;
}  // namespace pc

enum class PipeControlForm : uint8_t {
  Dword4,   // header 0x7A000002: a 32-bit immediate (what the kernel's own sequences use)
  Dword5,   // header 0x7A000003: a 64-bit immediate
};

// Which rule of 11.9 a PIPE_CONTROL breaks.
enum class PipeControlRule : uint8_t {
  None,
  UnknownBits,             // a bit the command does not have
  AddressNotAllowed,       // rule 2: the post-sync address is not 8-byte aligned or does not fit 32 bits
  AddressWithoutPostSync,  // an address is given but no post-sync operation uses it
  DepthStallWithFlush,     // rule 3
  CsStallAlone,            // rule 4 (normalize() adds the scoreboard stall instead)
  TlbWithoutPostSync,      // rule 5: TLB invalidate needs a post-sync operation and a CS stall
  FlushWithInvalidate,     // rule 6
  DepthCountWithoutStall,  // rule 8
  WideImmediateIn4Dwords,  // a 64-bit immediate in the 4-dword form
};
const char* pipe_control_rule_name(PipeControlRule rule);

struct PipeControl {
  uint32_t flags = 0;      // pc:: bits of dword 1
  uint64_t address = 0;    // GGTT address of the post-sync write (rule 2; the GGTT bit is always set)
  uint64_t data = 0;       // the immediate
  PipeControlForm form = PipeControlForm::Dword4;
};

// Rule 4's remedy: a CS stall with nothing it may accompany gets the scoreboard stall.
uint32_t pipe_control_normalize(uint32_t flags);
// Every rule that can be checked on one command.
PipeControlRule pipe_control_check(const PipeControl& command);
// Whether rule 1 asks for the preamble before this command (render-target flush or depth stall).
constexpr bool pipe_control_needs_preamble(uint32_t flags) { return (flags & (pc::kRenderTargetCacheFlush | pc::kDepthStall)) != 0; }

constexpr uint32_t pipe_control_dwords(PipeControlForm form) { return form == PipeControlForm::Dword4 ? 4u : 5u; }
// One PIPE_CONTROL after pipe_control_check (BadArgument if a rule is broken; `*rule` says which when given).
[[nodiscard]] intel_mem::MemStatus emit_pipe_control(intel_mem::IntelMemCommandWriter& w, const PipeControl& command,
                                                     PipeControlRule* rule = nullptr);
// Rule 1's preamble: PIPE_CONTROL(CS stall | stall at pixel scoreboard), then PIPE_CONTROL(write immediate 0 to `scratch`, GGTT).
inline constexpr uint32_t kPreambleDwords = 8;
[[nodiscard]] intel_mem::MemStatus emit_preamble(intel_mem::IntelMemCommandWriter& w, uint64_t scratch);
// A PIPE_CONTROL preceded by the preamble when rule 1 asks for it.
[[nodiscard]] intel_mem::MemStatus emit_pipe_control_with_preamble(intel_mem::IntelMemCommandWriter& w, const PipeControl& command,
                                                                   uint64_t scratch, PipeControlRule* rule = nullptr);

// ---------------------------------------------------------------- MI commands of the kernel's sequences

namespace mi {
inline constexpr uint32_t kNoop = 0x00000000;
inline constexpr uint32_t kNoopWriteId = 1u << 22;              // MI_NOOP: write bits 21:0 to RING_NOPID
inline constexpr uint32_t kNoopIdMask = 0x003FFFFF;
inline constexpr uint32_t kUserInterrupt = 0x01000000;
inline constexpr uint32_t kBatchBufferEnd = 0x05000000;
inline constexpr uint32_t kBatchBufferStart = 0x18800000;
inline constexpr uint32_t kBatchUnprivileged = 1u << 8;         // and, on Sandy Bridge, from the PPGTT
inline constexpr uint32_t kFlushDw3 = 0x13000001;               // the 3-dword form
inline constexpr uint32_t kFlushDwInvalidateBsd = 1u << 7;
inline constexpr uint32_t kFlushDwWriteImmediate = 1u << 14;
inline constexpr uint32_t kFlushDwInvalidateTlb = 1u << 18;
inline constexpr uint32_t kFlushDwStoreIndex = 1u << 21;
inline constexpr uint32_t kFlushDwGgtt = 1u << 2;               // dword 1
inline constexpr uint32_t kLoadRegisterImm = 0x11000000;        // | (2 * pairs - 1)
inline constexpr uint32_t kStoreRegisterMem = 0x12000001;
inline constexpr uint32_t kStoreRegisterMemGgtt = 1u << 22;
inline constexpr uint32_t kSetContext = 0x0C000000;
inline constexpr uint32_t kReportPerfCount = 0x14000001;        // MI_REPORT_PERF_COUNT, opcode 0x28 (15.8)
}  // namespace mi

// MI_FLUSH_DW, 3 dwords: `flags` are header bits (kFlushDwInvalidate*); the post-sync write of `value` goes to status-page byte `index`
// (kFlushDwStoreIndex, 8-byte aligned, inside the page) with the GGTT bit, as Linux and the document's tails do.
inline constexpr uint32_t kFlushDwDwords = 3;
[[nodiscard]] intel_mem::MemStatus emit_flush_dw_index(intel_mem::IntelMemCommandWriter& w, uint32_t flags, uint32_t index, uint32_t value);

// ---------------------------------------------------------------- the recipes of 10.3

struct EngineAddresses {
  uint64_t status_page = 0;    // GGTT address of the engine's status page (page aligned)
  uint64_t scratch = 0;        // GGTT address of a scratch dword pair for dummy post-sync writes (render: a separate page, 10.2)
};
inline constexpr uint32_t kStatusSequenceOffset = 0x100;   // dword 0x40: sequence number of the last completed request
inline constexpr uint32_t kStatusScratchOffset = 0x200;    // dword 0x80: target of flushes that must write something
inline constexpr uint32_t kStatusPageBytes = 4096;

// "Flush": make the results of a batch visible.   "Invalidate": before a batch, after mappings or buffer contents changed.
uint32_t flush_dwords(Engine engine);
uint32_t invalidate_dwords(Engine engine);
[[nodiscard]] intel_mem::MemStatus emit_flush(Engine engine, const EngineAddresses& at, intel_mem::IntelMemCommandWriter& w);
[[nodiscard]] intel_mem::MemStatus emit_invalidate(Engine engine, const EngineAddresses& at, intel_mem::IntelMemCommandWriter& w);

// The tail of a request: render: the preamble pair, PIPE_CONTROL(RT, depth and data-cache flush, write immediate `sequence` to status
// page + 0x100, CS stall), MI_USER_INTERRUPT, MI_NOOP (14 dwords). Video and blitter: MI_FLUSH_DW storing `sequence` at index 0x100, the
// PRM's identification MI_NOOP (RING_NOPID = sequence bits 21:0), MI_USER_INTERRUPT, MI_NOOP (6 dwords).
uint32_t tail_dwords(Engine engine);
[[nodiscard]] intel_mem::MemStatus emit_tail(Engine engine, const EngineAddresses& at, uint32_t sequence, intel_mem::IntelMemCommandWriter& w);

// MI_BATCH_BUFFER_START: privileged batches run from the GGTT, unprivileged ones (bit 8) from the PPGTT (10.3). The address is dword
// aligned and below 4 GiB.
inline constexpr uint32_t kBatchStartDwords = 2;
[[nodiscard]] intel_mem::MemStatus emit_batch_start(intel_mem::IntelMemCommandWriter& w, uint64_t address, bool privileged);

// A whole request: [address-space switch] invalidate, batch start, tail. `switch_directory` asks for the 10.4 sequence first (what Linux
// does at the start of every request with its aliasing PPGTT).
struct Request {
  Engine engine = Engine::Render;
  EngineAddresses at;
  uint64_t batch = 0;
  bool privileged = false;
  uint32_t sequence = 0;
  bool switch_directory = false;
  uint32_t directory_base = 0;   // RING_PP_DIR_BASE value (9.2)
};
uint32_t request_dwords(const Request& request);
[[nodiscard]] intel_mem::MemStatus emit_request(const Request& request, intel_mem::IntelMemCommandWriter& w);

// ---------------------------------------------------------------- 10.4 address-space switch

// The value RING_PP_DIR_BASE takes for a directory whose first entry is in GGTT entry-table slot `slot` (9.2): (slot * 4) << 10. The
// slot must be a multiple of 16 (64-byte aligned in the entry table) and the 512 entries must fit below the 2 GiB slot range.
[[nodiscard]] bool directory_base_value(uint32_t slot, uint32_t* value);
inline constexpr uint32_t kDirectoryValidAll = 0xFFFFFFFFu;   // RING_PP_DIR_DCLV: every 16-entry group valid

// Engine flush; MI_NOOP + MI_LOAD_REGISTER_IMM(DCLV = all); MI_NOOP + MI_LOAD_REGISTER_IMM(PP_DIR_BASE); MI_STORE_REGISTER_MEM of
// PP_DIR_BASE to the scratch (GGTT; stalls until the load is done); MI_NOOP + MI_LOAD_REGISTER_IMM(INSTPM = 0x02000200, TLB invalidate);
// MI_NOOP padding to a qword; engine flush; engine invalidate.
uint32_t address_space_switch_dwords(Engine engine);
[[nodiscard]] intel_mem::MemStatus emit_address_space_switch(Engine engine, const EngineAddresses& at, uint32_t directory_base,
                                                             intel_mem::IntelMemCommandWriter& w);

// ---------------------------------------------------------------- 10.5 MI_SET_CONTEXT

namespace ctx {
inline constexpr uint32_t kRestoreInhibit = 1u << 0;
inline constexpr uint32_t kForceRestore = 1u << 1;
inline constexpr uint32_t kExtendedRestore = 1u << 2;
inline constexpr uint32_t kExtendedSave = 1u << 3;
inline constexpr uint32_t kMustBeOne = 1u << 8;      // the address is a GGTT address
}  // namespace ctx

struct ContextSwitch {
  uint64_t image = 0;            // GGTT address of the context image (page aligned, below 4 GiB)
  bool saved_before = false;     // the image holds a saved state: restore it (bit 2); otherwise restore inhibit (bit 0)
  bool force_restore = false;    // bit 1: reload even if current (never with restore inhibit)
  // 10.5: GTT mappings changed since the previous switch (and GFX_MODE's explicit TLB invalidation is on): a pipelined PIPE_CONTROL with
  // TLB invalidate goes immediately before MI_SET_CONTEXT (with the preamble rule 5 needs).
  bool mappings_changed = false;
  uint64_t scratch = 0;          // GGTT scratch for that PIPE_CONTROL's post-sync write
};
// The flags of dword 1: bits 8 and 3 always, bit 2 or bit 0, bit 1 on request. BadArgument for force restore with restore inhibit.
[[nodiscard]] intel_mem::MemStatus context_switch_flags(const ContextSwitch& sw, uint32_t* flags);
uint32_t context_switch_dwords(const ContextSwitch& sw);
// [preamble + PIPE_CONTROL(TLB invalidate)], MI_NOOP, MI_SET_CONTEXT, address | flags, MI_NOOP.
[[nodiscard]] intel_mem::MemStatus emit_context_switch(const ContextSwitch& sw, intel_mem::IntelMemCommandWriter& w);

// ---------------------------------------------------------------- batch rules (10.3)

// Where a batch may lie: dword-aligned start, a length that is a whole number of quadwords, inside `address_space` bytes together with
// the page after its last dword (the streamer prefetches it; that page must be mapped).
[[nodiscard]] bool batch_placement_ok(uint64_t address, uint64_t length_bytes, uint64_t address_space);
// The end (exclusive) of what must be mapped for a batch: the page after the one holding its last dword.
uint64_t batch_mapping_end(uint64_t address, uint64_t length_bytes);

enum class RegisterAccess : uint8_t { Allowed, Forbidden, DisplayOneAtATime };
// MI_LOAD_REGISTER_IMM targets: never 0x8800-0x88FF or at/above 0xC0000; display registers (0x40000-0xBFFFF) one per command, each
// followed by an MI_STORE_REGISTER_MEM of the same register. The offset must be dword aligned.
RegisterAccess load_register_access(uint32_t offset);
// MI_STORE_REGISTER_MEM sources: never 0x8800-0x88FF or at/above 0x40000, except the read-back of a display register just loaded.
RegisterAccess store_register_access(uint32_t offset, bool display_readback);

// The batch ends with MI_BATCH_BUFFER_END, padded with one MI_NOOP to a multiple of 8 bytes.
[[nodiscard]] intel_mem::MemStatus emit_batch_end(intel_mem::IntelMemCommandWriter& w);

}  // namespace hardware::intel_gen6
