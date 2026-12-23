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

// The command sequences a kernel driver emits on Xe-LP (docs/Hardware/Intel/Gen12XeLP.md sections 6.5, 9.4, 10.1, 10.5, 10.6, 13.2), on
// the wave 1 dword writer and encoders (IntelMemCommandWriter, IntelMemCommands):
//
//  - register commands with the Gen12 header bits of 6.5: bit 19 (offsets relative to the executing engine's base, below 0x1000 inside a
//    context image), bit 17 (MMIO remap), LRI's bit 12 (posted), and MI_LOAD_REGISTER_REG's separate source and destination bits 16/18;
//  - PIPE_CONTROL in its 12.0 form with the HDC pipeline flush in dword 0 (bit 9) and MI_SEMAPHORE_WAIT in register-poll mode;
//  - the aux table's per-engine registers (5.1), the base load (2-register LRI, 32 KiB alignment) and the aux-TLB invalidation (9.4);
//  - the flush and invalidate recipes, batch start and request markers of 10.5, the indirect-context batch of 10.6;
//  - the per-context watchdog counter of 13.2;
//  - MI_FORCE_WAKEUP, the video-box power-well request of 13.1.
//
// Every emitter checks its arguments and the room first: on failure nothing of the sequence is written (NoSpace, BadArgument, Unsupported).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xelp {

using intel_mem::EngineClass;
using intel_mem::IntelMemCommandWriter;
using intel_mem::RegisterWrite;

// ---------------------------------------------------------------- 10.1 headers and bits
namespace xcmd {
inline constexpr uint32_t kNoop = 0x00000000, kUserInterrupt = 0x01000000, kArbCheck = 0x02800000, kArbOnOff = 0x04000000;
inline constexpr uint32_t kBatchBufferEnd = 0x05000000;
inline constexpr uint32_t kSemaphoreWaitToken = 0x0e000003;
inline constexpr uint32_t kStoreDwordImm = 0x10000002;
inline constexpr uint32_t kLoadRegisterImm = 0x11000000;
inline constexpr uint32_t kFlushDw = 0x13000002;
inline constexpr uint32_t kLoadRegisterMem = 0x14800002;
inline constexpr uint32_t kStoreRegisterMem = 0x12000002;
inline constexpr uint32_t kLoadRegisterReg = 0x15000001;
inline constexpr uint32_t kBatchBufferStart = 0x18800001;
inline constexpr uint32_t kPipeControl = 0x7a000004;

inline constexpr uint32_t kGgtt = 1u << 22;              // memory address is a GGTT address
inline constexpr uint32_t kEngineRelative = 1u << 19;    // LRI/LRM/SRM; LRR destination
inline constexpr uint32_t kSourceRelative = 1u << 18;    // LRR source
inline constexpr uint32_t kRemap = 1u << 17;             // LRI/LRM/SRM; LRR destination
inline constexpr uint32_t kSourceRemap = 1u << 16;       // LRR source
inline constexpr uint32_t kPosted = 1u << 12;            // LRI force posted
inline constexpr uint32_t kBatchPpgtt = 1u << 8;         // MI_BATCH_BUFFER_START: a user (PPGTT, non-privileged) batch
inline constexpr uint32_t kArbPreParserMask = 1u << 8;   // MI_ARB_CHECK

// MI_SEMAPHORE_WAIT
inline constexpr uint32_t kSemRegisterPoll = 1u << 16, kSemPollMode = 1u << 15;
inline constexpr uint32_t kSemCompareEqual = 4u << 12;

// MI_FLUSH_DW
inline constexpr uint32_t kFlushStoreIndex = 1u << 21, kFlushInvalidateTlb = 1u << 18, kFlushCcs = 1u << 16;
inline constexpr uint32_t kFlushPostSyncDword = 1u << 14, kFlushInvalidateBsd = 1u << 7;

// PIPE_CONTROL dword 0 and dword 1
inline constexpr uint32_t kPc0HdcPipelineFlush = 1u << 9;
inline constexpr uint32_t kPcDepthCacheFlush = 1u << 0, kPcStallAtScoreboard = 1u << 1, kPcStateCacheInvalidate = 1u << 2;
inline constexpr uint32_t kPcConstantCacheInvalidate = 1u << 3, kPcVfCacheInvalidate = 1u << 4, kPcDcFlush = 1u << 5;
inline constexpr uint32_t kPcFlushEnable = 1u << 7, kPcTextureCacheInvalidate = 1u << 10, kPcInstructionCacheInvalidate = 1u << 11;
inline constexpr uint32_t kPcRenderTargetFlush = 1u << 12, kPcDepthStall = 1u << 13, kPcQwordWrite = 1u << 14;
inline constexpr uint32_t kPcPostSyncMask = 3u << 14;
inline constexpr uint32_t kPcTlbInvalidate = 1u << 18, kPcCsStall = 1u << 20, kPcStoreDataIndex = 1u << 21, kPcGgtt = 1u << 24;
inline constexpr uint32_t kPcL3FabricFlush = 1u << 27, kPcTileCacheFlush = 1u << 28, kPcCommandCacheInvalidate = 1u << 29;
}  // namespace xcmd

// Status-page dwords the kernel uses (10.5): per-process page scratch 0x34 (byte 0xd0); global page preempt flag 0x32, sequence 0x40.
inline constexpr uint32_t kScratchByte = 0xd0;
inline constexpr uint32_t kPreemptDword = 0x32, kSequenceDword = 0x40;

// ---------------------------------------------------------------- 6.5 register commands
struct XeLpRegisterAccess {
  bool engine_relative = false;   // bit 19: offsets from the executing engine's base (bits 22:2)
  bool remap = false;             // bit 17: looked up in the engine class's remap table first
  bool in_context_image = false;  // the command sits in a context image: with bit 19 only bits 11:2 count, so offsets below 0x1000
};
// MI_LOAD_REGISTER_IMM of 1 to 128 registers. BadArgument for an unaligned offset, an engine-relative offset of 23 bits or more, or one
// at or above 0x1000 in a context image.
[[nodiscard]] intel_mem::MemStatus emit_lri(IntelMemCommandWriter& w, ArrayView<const RegisterWrite> writes, XeLpRegisterAccess access = {},
                                            bool posted = false);
[[nodiscard]] intel_mem::MemStatus emit_lri(IntelMemCommandWriter& w, uint32_t offset, uint32_t value, XeLpRegisterAccess access = {});
// MI_LOAD_REGISTER_MEM / MI_STORE_REGISTER_MEM: 4 dwords, the memory address dword aligned (GGTT when `ggtt`).
[[nodiscard]] intel_mem::MemStatus emit_lrm(IntelMemCommandWriter& w, uint32_t offset, uint64_t address, bool ggtt, XeLpRegisterAccess access = {});
[[nodiscard]] intel_mem::MemStatus emit_srm(IntelMemCommandWriter& w, uint32_t offset, uint64_t address, bool ggtt, XeLpRegisterAccess access = {});
// MI_LOAD_REGISTER_REG: destination = source, each side with its own relative (18 source, 19 destination) and remap (16, 17) bit.
[[nodiscard]] intel_mem::MemStatus emit_lrr(IntelMemCommandWriter& w, uint32_t source, uint32_t destination, XeLpRegisterAccess source_access = {},
                                            XeLpRegisterAccess destination_access = {});
// The header dword of each (for validators and tests).
uint32_t lri_header(uint32_t registers, XeLpRegisterAccess access, bool posted);

// ---------------------------------------------------------------- 10.1 PIPE_CONTROL, semaphores
// PIPE_CONTROL (6 dwords): `dword0` takes only kPc0HdcPipelineFlush; `flags` is dword 1. With a post-sync operation the address is 8-byte
// aligned; `ggtt` sets bit 24 (not with store-data-index, where the address is a status-page offset).
[[nodiscard]] intel_mem::MemStatus emit_pipe_control(IntelMemCommandWriter& w, uint32_t dword0, uint32_t flags, uint64_t address = 0,
                                                     uint64_t value = 0, bool ggtt = false);
// MI_SEMAPHORE_WAIT (token form) polling register `offset` until it equals `data` (HSD 22012751911).
[[nodiscard]] intel_mem::MemStatus emit_register_poll(IntelMemCommandWriter& w, uint32_t offset, uint32_t data);

// ---------------------------------------------------------------- 5.1, 9.4 aux table
struct XeLpAuxRegisters {
  uint32_t base = 0;         // low dword of the base pointer (high at base + 4); 0: the engine has no base (the blitter on 12.0)
  uint32_t invalidate = 0;   // the aux-TLB invalidation register
};
// The registers of an engine that an Xe-LP part can have (render, blitter, video decode 0 and 2, video enhancement 0). False otherwise.
[[nodiscard]] bool aux_registers(EngineClass engine, uint32_t instance, XeLpAuxRegisters* out);
inline constexpr uint64_t kAuxTableAlignment = 32 * 1024;
// The base load (9.4): one 2-register MI_LOAD_REGISTER_IMM, low then high. Unsupported on the blitter; BadArgument for an address that is
// not 32 KiB aligned or above 48 bits.
[[nodiscard]] intel_mem::MemStatus emit_aux_table_base(IntelMemCommandWriter& w, EngineClass engine, uint32_t instance, uint64_t l3_address);
// The media driver's form for a video-decode context (5.1): the VD0 and the VD2 bases with absolute offsets in one LRI, so the context
// works on whichever box it runs.
[[nodiscard]] intel_mem::MemStatus emit_aux_table_base_any_video(IntelMemCommandWriter& w, uint64_t l3_address);
// Steps 2 and 3 of the aux-TLB invalidation (9.4): LRI of 1 to the engine's register (bit 17 when `remap`, as the kernel writes it), then
// the register poll until it reads 0.
[[nodiscard]] intel_mem::MemStatus emit_aux_invalidate(IntelMemCommandWriter& w, EngineClass engine, uint32_t instance, bool remap);
uint32_t aux_invalidate_dwords();
// The whole sequence from inside a render batch (9.4, a user-mode driver changing the table): the end-of-pipe PIPE_CONTROL (DC flush,
// L3 fabric flush, CS stall, render-target flush, depth flush and depth stall; for a compute batch DC flush, L3 fabric flush, CS stall),
// then steps 2 and 3 on 0x4208.
[[nodiscard]] intel_mem::MemStatus emit_render_aux_table_invalidate(IntelMemCommandWriter& w, bool compute);

// ---------------------------------------------------------------- 10.5 flushes and invalidations
// The PIPE_CONTROL dword-1 flags of the render flush ("after a render batch") and of the invalidation's step 2.
uint32_t render_flush_flags(bool l3_fabric_flush);
uint32_t render_invalidate_flags();
// Before a user batch on the render engine: steps 0 to 4 (flush without L3 unless `flush_l3`, pre-parser off, invalidate, aux TLB, pre-parser on).
[[nodiscard]] intel_mem::MemStatus emit_render_invalidate(IntelMemCommandWriter& w, bool flush_l3);
// After a render batch.
[[nodiscard]] intel_mem::MemStatus emit_render_flush(IntelMemCommandWriter& w);
// Other engines: MI_FLUSH_DW storing 0 to the scratch dword; when invalidating also the TLB, the BSD cache (video decode) and the CCS
// (blitter), then the engine's aux-TLB invalidation, all of it between pre-parser disable and enable.
[[nodiscard]] intel_mem::MemStatus emit_engine_flush(IntelMemCommandWriter& w, EngineClass engine, uint32_t instance, bool invalidate);

// ---------------------------------------------------------------- 10.5 request framing
struct XeLpRequest {
  EngineClass engine = EngineClass::Render;
  uint32_t instance = 0;
  uint64_t batch = 0;                  // the user batch (PPGTT), dword aligned
  bool user_batch = true;              // bit 8 of MI_BATCH_BUFFER_START
  uint32_t sequence = 0;               // the request's sequence number (not 0)
  uint64_t sequence_address = 0;       // GGTT address of the sequence slot (status-page dword 0x40), 8-byte aligned
  uint64_t preempt_address = 0;        // GGTT address of the preempt flag (status-page dword 0x32)
  bool invalidate = true;              // caches and TLBs invalidated before the batch
  bool flush_l3 = false;               // the caller asked for a flush with the invalidation (step 0's L3 fabric flush)
  bool preempt_busy_wait = true;       // execlist submission on an engine that uses semaphores
};
// Start marker, invalidation, batch start with arbitration, end marker, user interrupt, the preemption busy-wait, final MI_ARB_CHECK and
// MI_NOOP. BadArgument for a zero sequence, a misaligned or zero address, an engine an Xe-LP part does not have.
[[nodiscard]] intel_mem::MemStatus emit_request(IntelMemCommandWriter& w, const XeLpRequest& request);
uint32_t request_dwords(const XeLpRequest& request);

// ---------------------------------------------------------------- 10.6 indirect-context batch
struct XeLpIndirectContext {
  EngineClass engine = EngineClass::Render;
  uint32_t instance = 0;
  uint64_t register_state = 0;   // GGTT address of the context image's register state (image + 4096), dword aligned
};
// The image dwords 10.6 restores from (the same on every class; CMD_BUF_CCTL in the render image only).
inline constexpr uint32_t kImageTimestamp = 0x23, kImageGpr0 = 0x75, kImageCmdBufCctl = 0xb7;
// Steps 1 to 6 into `w` (the batch page), padded to 64 bytes. `*bytes` gets the length for RING_INDIRECT_CTX. BadArgument for an engine
// an Xe-LP part does not have or a register state that is not dword aligned.
[[nodiscard]] intel_mem::MemStatus emit_indirect_context(IntelMemCommandWriter& w, const XeLpIndirectContext& context, uint32_t* bytes);
// RING_INDIRECT_CTX value: the batch's GGTT address | its length in 64-byte lines (10.2). BadArgument if the address is not 64-byte aligned
// or the length not a whole number of lines from 1 to 63.
[[nodiscard]] intel_mem::MemStatus indirect_ctx_value(uint64_t address, uint32_t bytes, uint32_t* value);

// ---------------------------------------------------------------- 13.2 watchdog counter
inline constexpr uint32_t kWatchdogControl = 0x178, kWatchdogThreshold = 0x17c;   // engine base +
inline constexpr uint32_t kWatchdogStart = 0, kWatchdogStop = 1;
inline constexpr uint32_t kWatchdogCountsPerMs = 19'200;   // the media driver's assumption: a 19.2 MHz timestamp
enum class WatchdogWorkload : uint8_t { Decode, Encode };
// The media driver's Gen12 threshold in milliseconds for a frame of `width` x `height` pixels.
uint32_t watchdog_threshold_ms(WatchdogWorkload workload, uint32_t width, uint32_t height);
// Timestamp counts for `ms` at `counts_per_ms` (kWatchdogCountsPerMs, or the real timestamp frequency / 1000). BadArgument on overflow.
[[nodiscard]] intel_mem::MemStatus watchdog_counts(uint32_t ms, uint32_t counts_per_ms, uint32_t* counts);
// The start of a batch: PR_CTR_CTL = stop, PR_CTR_THRSH = threshold, PR_CTR_CTL = start, at the engine's own base.
[[nodiscard]] intel_mem::MemStatus emit_watchdog_start(IntelMemCommandWriter& w, uint32_t engine_base, uint32_t threshold_counts);
// The end of a batch: PR_CTR_CTL = stop.
[[nodiscard]] intel_mem::MemStatus emit_watchdog_stop(IntelMemCommandWriter& w, uint32_t engine_base);

// ---------------------------------------------------------------- 13.1 MI_FORCE_WAKEUP (video-box power wells)
// The media power wells of a decode box that MI_FORCE_WAKEUP dword 1 controls (Commands companion): bit 8 HEVC (HCP), bit 9 MFX, each
// with its write-enable in the mask bits 31:16. The last request is saved in the video engines' context image (dword 0xb6).
enum class XeLpMediaWell : uint8_t { Hevc, Mfx };
// The codecs whose well 13.1 names (the media driver at the start of every decode batch): MFX for AVC, MPEG-2, VC-1, JPEG and VP8, HEVC for
// HEVC and VP9. AV1 (the AVP pipe) is not in the list: no source the document read names its well (status file, open gaps).
enum class XeLpDecodeCodec : uint8_t { Avc, Mpeg2, Vc1, Jpeg, Vp8, Hevc, Vp9 };
constexpr XeLpMediaWell decode_codec_well(XeLpDecodeCodec codec) {
  return codec == XeLpDecodeCodec::Hevc || codec == XeLpDecodeCodec::Vp9 ? XeLpMediaWell::Hevc : XeLpMediaWell::Mfx;
}
// MI_FORCE_WAKEUP turning `well` on (`on` true) or releasing it, with only that well's mask bit set so the other well's request stays as it
// was. Only on a video decode engine (BadArgument otherwise); NoSpace leaves nothing written.
[[nodiscard]] intel_mem::MemStatus emit_force_wakeup(IntelMemCommandWriter& w, EngineClass engine, XeLpMediaWell well, bool on);
// The start of a decode batch for `codec` (13.1): its well forced on.
[[nodiscard]] intel_mem::MemStatus emit_decode_force_wakeup(IntelMemCommandWriter& w, EngineClass engine, XeLpDecodeCodec codec);

}  // namespace hardware::intel_xelp
