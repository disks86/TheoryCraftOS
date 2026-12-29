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

// Queries, conditional rendering, stream-out and the GDS append counters of docs/Hardware/AMD/EvergreenNorthernIslands.md 11.11 and
// 11.13:
//   - the result blocks of occlusion, timer, stream-out statistics and pipeline-statistics queries, the packets that fill them and
//     the CPU side that turns a block into a result;
//   - SET_PREDICATION over the result blocks of a query, and the predicate bit of a draw header;
//   - the stream-out buffer and enable registers, the STRMOUT_BUFFER_UPDATE start/stop packets, the flush and draw-auto;
//   - loading and storing the append counters (Evergreen/BTC/Fusion through GDS_APPEND_COUNT_n, Cayman/Aruba through GDS memory) and
//     the wait for the stores.
// Each emitter has an exact `*_words` value and writes nothing (returns false) when its arguments break a rule of the document or
// the writer has too little room. Result blocks are read as little-endian 64-bit words (the GPU writes them so).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenStartState.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_evergreen::query {

// --- event codes (11.8, R600R700.StateRegisters.md section 1) and EVENT_WRITE_EOP fields.
inline constexpr uint32_t kEventZpassDone = 0x15;
inline constexpr uint32_t kEventPipelineStatStart = 0x19, kEventPipelineStatStop = 0x1A;
inline constexpr uint32_t kEventSamplePipelineStat = 0x1E;
inline constexpr uint32_t kEventSoVgtStreamoutFlush = 0x1F;
inline constexpr uint32_t kEventSampleStreamoutStats = 0x20;   // stream 0; streams 1-3 use 0x01-0x03
inline constexpr uint32_t kEventBottomOfPipeTs = 0x28;
inline constexpr uint32_t kEventCsDone = 0x2F, kEventPsDone = 0x30;
inline constexpr uint32_t kEopTimestampEventIndex = 5;
inline constexpr uint32_t kEopDataSel32 = 1u << 29, kEopDataSelCounter64 = 3u << 29;
inline constexpr uint32_t kQueryFenceValue = 0x80000000u;   // the "results complete" marker
inline constexpr uint64_t kResultValidBit = uint64_t{1} << 63;

inline constexpr uint32_t kEventWriteAddressWords = 4;   // EVENT_WRITE with an address (header, event, low, high)
inline constexpr uint32_t kEventWriteWords = 2;          // EVENT_WRITE without an address
inline constexpr uint32_t kEopWords = 6;
inline constexpr uint32_t kEosWords = 5;
inline constexpr uint32_t kWaitRegMemWords = 7;

// --- occlusion queries (samples passed, any samples passed).
inline constexpr uint32_t kMaxBackends = 16;
// 16 bytes per backend and 16 for the fence.
constexpr uint32_t occlusion_block_bytes(uint32_t backends) { return backends * 16 + 16; }
constexpr uint32_t occlusion_block_words64(uint32_t backends) { return backends * 2 + 2; }
// Step 1: zero the block and mark the begin and end of every backend set in `disabled_rb_mask` complete (bit 63). `block` must hold
// occlusion_block_words64(backends) entries; false (nothing written) otherwise or for 0 or more than 16 backends.
[[nodiscard]] bool init_occlusion_block(ArrayView<uint64_t> block, uint32_t backends, uint32_t disabled_rb_mask);
// Step 2: EVENT_WRITE ZPASS_DONE (index 1) at the block (8-byte aligned, 40 bits).
inline constexpr uint32_t kOcclusionBeginWords = kEventWriteAddressWords;
[[nodiscard]] bool emit_occlusion_begin(AmdEvergreenWordWriter& out, uint64_t block_address);
// Step 3: ZPASS_DONE at the block + 8, then the BOTTOM_OF_PIPE_TS fence 0x80000000 at block + backends x 16.
inline constexpr uint32_t kOcclusionEndWords = kEventWriteAddressWords + kEopWords;
[[nodiscard]] bool emit_occlusion_end(AmdEvergreenWordWriter& out, uint64_t block_address, uint32_t backends);
// Whether the fence dword after the backend slots holds the marker.
[[nodiscard]] bool occlusion_block_complete(ArrayView<const uint64_t> block, uint32_t backends);
// Step 4: adds (end - begin), bit 63 cleared, of every backend whose begin and end both have bit 63 set, to *samples (so that the
// spans of a suspended query add up). False when the block is too short or not complete (fence missing).
[[nodiscard]] bool accumulate_occlusion(ArrayView<const uint64_t> block, uint32_t backends, uint64_t* samples);

// --- timer queries.
inline constexpr uint32_t kTimeElapsedBlockBytes = 24, kTimestampBlockBytes = 16;
// A BOTTOM_OF_PIPE_TS EOP with the 64-bit GPU clock at `address` (8-byte aligned).
inline constexpr uint32_t kTimerSampleWords = kEopWords;
[[nodiscard]] bool emit_timer_sample(AmdEvergreenWordWriter& out, uint64_t address);
// The 0x80000000 fence after the end sample (`address` 4-byte aligned).
inline constexpr uint32_t kQueryFenceWords = kEopWords;
[[nodiscard]] bool emit_query_fence(AmdEvergreenWordWriter& out, uint64_t address);
// TIME_ELAPSED: begin = sample at 0; end = sample at 8, fence at 16.
inline constexpr uint32_t kTimeElapsedBeginWords = kTimerSampleWords;
inline constexpr uint32_t kTimeElapsedEndWords = kTimerSampleWords + kQueryFenceWords;
[[nodiscard]] bool emit_time_elapsed_begin(AmdEvergreenWordWriter& out, uint64_t block_address);
[[nodiscard]] bool emit_time_elapsed_end(AmdEvergreenWordWriter& out, uint64_t block_address);
// TIMESTAMP: sample at 0, fence at 8.
inline constexpr uint32_t kTimestampWords = kTimerSampleWords + kQueryFenceWords;
[[nodiscard]] bool emit_timestamp(AmdEvergreenWordWriter& out, uint64_t block_address);
// Ticks of a TIME_ELAPSED block (end - begin); false when the fence is missing or the end is before the begin.
[[nodiscard]] bool time_elapsed_ticks(ArrayView<const uint64_t> block, uint64_t* ticks);
// The value of a TIMESTAMP block; false when the fence is missing.
[[nodiscard]] bool timestamp_ticks(ArrayView<const uint64_t> block, uint64_t* ticks);
// Ticks of the crystal clock (in kHz, the RADEON_INFO_CLOCK_CRYSTAL_FREQ value) to nanoseconds, saturating; 0 for a 0 clock.
uint64_t ticks_to_nanoseconds(uint64_t ticks, uint32_t crystal_khz);

// --- stream-out statistics.
inline constexpr uint32_t kStreams = 4;
inline constexpr uint32_t kStreamoutStatsBlockBytes = 32;
constexpr uint32_t streamout_stats_event(uint32_t stream) { return stream == 0 ? kEventSampleStreamoutStats : stream; }
// EVENT_WRITE SAMPLE_STREAMOUTSTATS<n> (index 3) at `address` (8-byte aligned): begin at block + 0, end at block + 16.
inline constexpr uint32_t kStreamoutStatsSampleWords = kEventWriteAddressWords;
[[nodiscard]] bool emit_streamout_stats_sample(AmdEvergreenWordWriter& out, uint32_t stream, uint64_t address);
struct StreamoutStats {
  uint64_t primitives_written = 0;
  uint64_t primitives_generated = 0;
  bool overflow = false;
};
// One 32-byte block (4 words: begin written, begin needed, end written, end needed). False for a short block or an end before the
// begin.
[[nodiscard]] bool streamout_stats(ArrayView<const uint64_t> block, StreamoutStats* out);
// Overflow on any stream: one 32-byte block per stream, back to back (16 words).
[[nodiscard]] bool streamout_overflow_any(ArrayView<const uint64_t> blocks, bool* overflow);

// --- pipeline statistics.
inline constexpr uint32_t kPipelineStatCounters = 11;
inline constexpr uint32_t kPipelineStatBlockBytes = 184, kPipelineStatEndOffset = 88, kPipelineStatFenceOffset = 176;
enum class PipelineStat : uint8_t {
  PsInvocations, CPrimitives, CInvocations, VsInvocations, GsInvocations, GsPrimitives, IaPrimitives, IaVertices, HsInvocations,
  DsInvocations, CsInvocations
};
inline constexpr uint32_t kPipelineStatSampleWords = kEventWriteAddressWords;
// EVENT_WRITE SAMPLE_PIPELINESTAT (index 2) at block + 0 (begin) or block + 88 (end); the end adds the fence at 176.
[[nodiscard]] bool emit_pipeline_stat_begin(AmdEvergreenWordWriter& out, uint64_t block_address);
inline constexpr uint32_t kPipelineStatEndWords = kPipelineStatSampleWords + kQueryFenceWords;
[[nodiscard]] bool emit_pipeline_stat_end(AmdEvergreenWordWriter& out, uint64_t block_address);
// PIPELINESTAT_START / PIPELINESTAT_STOP (index 0).
void emit_pipeline_stat_counting(AmdEvergreenWordWriter& out, bool start);
// Adds each counter's (end - begin) to out[0..10]. False for a short block, a missing fence or a counter that went backwards.
[[nodiscard]] bool accumulate_pipeline_stats(ArrayView<const uint64_t> block, ArrayView<uint64_t> out);

// --- conditional rendering (SET_PREDICATION).
enum class PredicateOp : uint32_t { Clear = 0, Zpass = 1, PrimCount = 2, Bool64 = 3 };
inline constexpr uint32_t kSetPredicationWords = 3;
inline constexpr uint32_t kPredicateDrawVisible = 1u << 8, kPredicateHintNoWait = 1u << 12, kPredicateContinue = 1u << 31;
// One packet. `address` must be 16-byte aligned and within 40 bits (0 with Clear).
[[nodiscard]] bool emit_set_predication(AmdEvergreenWordWriter& out, uint64_t address, PredicateOp op, bool draw_visible,
                                        bool wait, bool continued);
// A predicate over every result block of a query: one packet per block, CONTINUE on all but the first. `render_when_true` is the
// API's sense (render when the query result is true / non-zero); for PrimCount (stream-out overflow) it is inverted before choosing
// DRAW_VISIBLE. False for no blocks, a Clear op, or a bad address.
constexpr uint32_t predicate_words(uint32_t blocks) { return blocks * kSetPredicationWords; }
[[nodiscard]] bool emit_predicate(AmdEvergreenWordWriter& out, ArrayView<const uint64_t> block_addresses, PredicateOp op,
                                  bool render_when_true, bool wait);
// Ends conditional rendering (op Clear).
[[nodiscard]] bool emit_predicate_clear(AmdEvergreenWordWriter& out);
// The predicate bit (bit 0) of a type-3 draw header.
constexpr uint32_t predicated(uint32_t header) { return header | 1u; }

// --- stream-out.
inline constexpr uint32_t kStreamoutBuffers = 4;
// Step 1: VGT_STRMOUT_BUFFER_SIZE_n = (offset + size) / 4, VGT_STRMOUT_VTX_STRIDE_n = stride, VGT_STRMOUT_BUFFER_BASE_n = address >> 8.
// `address` must be 256-byte aligned, offset and size 4-byte aligned, the end within the buffer field (32 bits of dwords) and the
// stride non-zero (the companion gives no width for VGT_STRMOUT_VTX_STRIDE_n).
[[nodiscard]] bool build_streamout_buffer(uint32_t buffer, uint64_t address, uint64_t bound_offset, uint64_t bound_size,
                                          uint32_t stride_dwords, StateWrites* out);
// Step 2: VGT_STRMOUT_CONFIG (streams enabled, the rasterized stream) and VGT_STRMOUT_BUFFER_CONFIG (the buffers each stream writes).
// A stream that writes buffers must be enabled; rast_stream 0..3.
[[nodiscard]] bool build_streamout_enable(uint32_t stream_mask, uint32_t rast_stream, const uint8_t (&stream_buffers)[kStreams],
                                          StateWrites* out);
enum class OffsetSource : uint32_t { Packet = 0, VgtFilledSize = 1, Memory = 2, None = 3 };
inline constexpr uint32_t kStrmoutBufferUpdateWords = 6;
// Step 3 for a fresh bind: source 0 with the starting offset in dwords.
[[nodiscard]] bool emit_streamout_start_offset(AmdEvergreenWordWriter& out, uint32_t buffer, uint32_t offset_dwords);
// Step 3 for an append: source 2 from the saved filled size at `saved_address` (4-byte aligned).
[[nodiscard]] bool emit_streamout_start_append(AmdEvergreenWordWriter& out, uint32_t buffer, uint64_t saved_address);
// Step 4's flush: CP_STRMOUT_CNTL = 0, SO_VGTSTREAMOUT_FLUSH, WAIT_REG_MEM on OFFSET_UPDATE_DONE.
inline constexpr uint32_t kStreamoutFlushWords = pm4::kSetConfigRegWords + kEventWriteWords + kWaitRegMemWords;
[[nodiscard]] bool emit_streamout_flush(AmdEvergreenWordWriter& out);
// Step 4 and 1's stop: the flush, then per buffer in `buffer_mask` a store of the filled size (bytes) at filled_size_addresses[n]
// (4-byte aligned), then VGT_STRMOUT_BUFFER_SIZE_n = 0.
uint32_t streamout_stop_words(uint32_t buffer_mask);
[[nodiscard]] bool emit_streamout_stop(AmdEvergreenWordWriter& out, uint32_t buffer_mask,
                                       const uint64_t (&filled_size_addresses)[kStreamoutBuffers]);
// Step 5: draw-auto from the filled size saved at `filled_size_address`: the stride, COPY_DW memory -> register, DRAW_INDEX_AUTO
// with USE_OPAQUE. `predicate` sets the draw header's predicate bit.
inline constexpr uint32_t kDrawAutoWords = 3 + 6 + 3;
[[nodiscard]] bool emit_draw_auto(AmdEvergreenWordWriter& out, uint32_t stride_dwords, uint64_t filled_size_address, bool predicate);

// --- GDS append counters (11.13).
inline constexpr uint32_t kMaxAppendCounters = 12;
// Before the draw or dispatch: Evergreen/BTC/Fusion one SET_APPEND_CNT per counter from counter_addresses[i] (counter i =
// first + i); Cayman/Aruba one CP_DMA of all counters to GDS from counter_addresses[0] (the counters are consecutive 32-bit values).
uint32_t append_counters_load_words(const AmdEvergreenChip& chip, uint32_t counters);
[[nodiscard]] bool emit_append_counters_load(AmdEvergreenWordWriter& out, const AmdEvergreenChip& chip, uint32_t first,
                                             ArrayView<const uint64_t> counter_addresses);
// After it: Evergreen one EVENT_WRITE_EOS (data select 0, the counter's register) per counter to counter_addresses[i]; Cayman one
// EVENT_WRITE_EOS (data select 1, first | count << 16) to counter_addresses[0]. PS_DONE, or CS_DONE for compute.
uint32_t append_counters_store_words(const AmdEvergreenChip& chip, uint32_t counters);
[[nodiscard]] bool emit_append_counters_store(AmdEvergreenWordWriter& out, const AmdEvergreenChip& chip, bool compute, uint32_t first,
                                              ArrayView<const uint64_t> counter_addresses);
// The wait for the stores: EVENT_WRITE_EOS (data select 2) of `value` at `fence_address`, then WAIT_REG_MEM (memory, >=, PFP).
inline constexpr uint32_t kAppendFenceWords = kEosWords + kWaitRegMemWords;
[[nodiscard]] bool emit_append_counters_fence(AmdEvergreenWordWriter& out, bool compute, uint64_t fence_address, uint32_t value);

}  // namespace hardware::amd_evergreen::query
