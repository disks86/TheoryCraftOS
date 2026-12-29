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

// Stream-out, queries and depth / colour compression of GFX6 and GFX7 (docs/Hardware/AMD/SouthernSeaIslands.md 11.8, 11.9, 11.10):
//   - 11.8 VGT_STRMOUT_CONFIG / BUFFER_CONFIG, the flush of the VGT stream-out state (CP_STRMOUT_CNTL, SO_VGTSTREAMOUT_FLUSH, the wait on
//     OFFSET_UPDATE_DONE), begin (buffer sizes, strides, STRMOUT_BUFFER_UPDATE from the packet or from a saved filled size), end (filled
//     sizes stored, buffer sizes cleared), and the draw from stream-out (COPY_DATA of the filled size, DRAW_INDEX_AUTO with USE_OPAQUE);
//   - 11.9 occlusion counting (DB_COUNT_CONTROL, ZPASS_DONE per render backend with the disabled backends' entries pre-filled), pipeline
//     statistics (SAMPLE_PIPELINESTAT, PIPELINESTAT_START / STOP), stream-out statistics per stream, timestamps through the end-of-pipe
//     packets, SET_PREDICATION; and the results the driver computes from the begin / end pairs;
//   - 11.10 the depth fast clear, depth decompression and depth-to-colour copy passes (DB_RENDER_CONTROL, DB_RENDER_OVERRIDE2, the clear
//     values), the colour passes of CB_COLOR_CONTROL (fast-clear elimination, FMASK decompression with the CB metadata flushes around it),
//     the fast-clear decisions, and the flush before the texture unit reads a DB / CB surface.
// Every write function checks first and writes all of its packets or nothing.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDraw.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_si {

// --- 11.8 stream-out ---
inline constexpr uint32_t kStreamoutBuffers = 4;
inline constexpr uint32_t kStreamoutBufferStride = 16;   // VGT_STRMOUT_BUFFER_SIZE_n / VTX_STRIDE_n / BUFFER_OFFSET_n per buffer
struct StreamoutBuffer {
  bool bound = false;
  uint32_t offset = 0;              // bytes from the start of the buffer object (4-aligned)
  uint32_t size = 0;                // bytes (4-aligned); BUFFER_SIZE_n = (offset + size) / 4
  uint32_t stride_words = 0;        // VTX_STRIDE_n (10 bits)
  bool append = false;              // begin: continue after the filled size saved at `filled_size` (else start at `offset`)
  uint64_t filled_size = 0;         // the 4-byte slot the end stores the filled size in bytes to, and an append reads
};
// VGT_STRMOUT_CONFIG: all four streams on while stream-out or a primitives-generated query is active (Mesa), RAST_STREAM; and
// VGT_STRMOUT_BUFFER_CONFIG: the bound buffers repeated for each stream.
[[nodiscard]] DrawStatus write_streamout_config(AmdSiPm4Writer& writer, bool active, uint32_t bound_mask, uint32_t rast_stream);
// Steps 3 and 4: the flush of the VGT stream-out state.
[[nodiscard]] DrawStatus write_streamout_flush(AmdSiPm4Writer& writer);
[[nodiscard]] DrawStatus write_streamout_begin(AmdSiPm4Writer& writer, const StreamoutBuffer (&buffers)[kStreamoutBuffers]);
[[nodiscard]] DrawStatus write_streamout_end(AmdSiPm4Writer& writer, const StreamoutBuffer (&buffers)[kStreamoutBuffers]);
// Step 5: a draw of the vertices buffer `filled_size` (the saved slot) holds, `stride` bytes each (9 bits).
[[nodiscard]] DrawStatus write_draw_streamout(AmdSiPm4Writer& writer, Chip chip, uint32_t stride, uint64_t filled_size,
                                              const DrawOptions& options = {});

// --- 11.9 queries ---
// The render backends that may write an occlusion slot: SEs x RBs per SE.
uint32_t max_render_backends(Chip chip);
// 16 bytes per backend and 16 for a fence.
uint32_t occlusion_slot_bytes(Chip chip);
// DB_COUNT_CONTROL for counting (`samples` 1 to 16, a power of two) or for stopping.
[[nodiscard]] DrawStatus occlusion_count_control(Generation generation, bool enable, uint32_t samples, uint32_t* value);
[[nodiscard]] DrawStatus write_occlusion_counting(AmdSiPm4Writer& writer, bool enable, uint32_t samples);
// The slot before use: zero, and the high word of both entries of every disabled backend 0x80000000 (valid, zero). `slot` holds at
// least occlusion_slot_bytes / 4 words; `enabled_rb_mask` as RbConfig::enabled_mask.
[[nodiscard]] bool prepare_occlusion_slot(Chip chip, uint32_t enabled_rb_mask, ArrayView<uint32_t> slot);
// ZPASS_DONE (event index 1) at the slot (16-byte aligned) for the begin, slot + 8 for the end.
[[nodiscard]] DrawStatus write_occlusion_sample(AmdSiPm4Writer& writer, uint64_t slot, bool end);
// The samples passed: the sum over the backends of end - begin. False while any entry lacks its valid bit (not written yet).
[[nodiscard]] bool occlusion_result(Chip chip, ArrayView<const uint32_t> slot, uint64_t* samples);

inline constexpr uint32_t kPipelineStatCounters = 11;
inline constexpr uint32_t kPipelineStatEndOffset = 88;
struct PipelineStatistics {
  // In the hardware's order.
  uint64_t ps_invocations, c_primitives, c_invocations, vs_invocations, gs_invocations, gs_primitives, ia_primitives, ia_vertices,
      hs_invocations, ds_invocations, cs_invocations;
};
// SAMPLE_PIPELINESTAT (index 2) at slot (8-byte aligned) or slot + 88.
[[nodiscard]] DrawStatus write_pipeline_stats_sample(AmdSiPm4Writer& writer, uint64_t slot, bool end);
// PIPELINESTAT_START / STOP.
[[nodiscard]] DrawStatus write_pipeline_stats_enable(AmdSiPm4Writer& writer, bool enable);
// The 22 counters (11 begin, 11 end) of a slot.
[[nodiscard]] bool pipeline_statistics(ArrayView<const uint64_t> slot, PipelineStatistics* out);

// SAMPLE_STREAMOUTSTATS / _STATS1 / 2 / 3 for stream 0 to 3 (index 3), begin at slot (8-byte aligned), end at slot + 16.
[[nodiscard]] DrawStatus write_streamout_stats_sample(AmdSiPm4Writer& writer, uint32_t stream, uint64_t slot, bool end);
struct StreamoutStatistics {
  uint64_t generated = 0;           // primitives needed
  uint64_t written = 0;
  bool overflow = false;            // written differs from needed
};
// From the four 64-bit values of a slot (begin generated, begin written, end generated, end written). False while one lacks its valid bit.
[[nodiscard]] bool streamout_statistics(ArrayView<const uint64_t> slot, StreamoutStatistics* out);

// A 64-bit GPU timestamp at `address` (8-byte aligned) when the work before it is done: EVENT_WRITE_EOP (GFX6; GFX7 graphics ring) or
// RELEASE_MEM (GFX7 compute queue) with BOTTOM_OF_PIPE_TS, data select GPU clock, no interrupt.
[[nodiscard]] DrawStatus write_timestamp(AmdSiPm4Writer& writer, RingKind ring, uint64_t address);

enum class PredicationOp : uint8_t { Clear = 0, Occlusion = 1, PrimitiveCount = 2, Boolean64 = 3 };
struct Predication {
  PredicationOp op = PredicationOp::Clear;
  uint64_t address = 0;             // 16-byte aligned, below 2^40 (ignored for Clear)
  bool draw_if_visible = true;      // bit 8
  bool wait = true;                 // false: hint "draw if not yet written" (bit 12 = 1)
  bool continue_previous = false;   // bit 31
};
[[nodiscard]] DrawStatus write_set_predication(AmdSiPm4Writer& writer, const Predication& predication);

// --- 11.10 compression ---
// A depth / stencil fast clear is allowed only for the whole surface (every layer of the level) with HTILE.
[[nodiscard]] bool depth_fast_clear_allowed(bool has_htile, bool whole_surface);
// A colour fast clear needs a tiled surface, mip level 0 whole, CMASK, and is skipped for single-sampled surfaces of at most 512 x 512.
[[nodiscard]] bool color_fast_clear_allowed(bool tiled, bool has_cmask, uint32_t level, bool whole_level, uint32_t samples, uint32_t width,
                                            uint32_t height);
// HTILE starts as 0; the CMASK of a multisampled surface with FMASK as 0xCCCCCCCC.
inline constexpr uint32_t kHtileInitialValue = 0;
inline constexpr uint32_t kCmaskInitialValueWithFmask = 0xCCCCCCCCu;

struct DepthClear {
  bool depth = false, stencil = false;   // what to clear (at least one)
  uint32_t depth_bits = 0;          // DB_DEPTH_CLEAR: the clear depth as IEEE single-precision bits (the kernel builds without FP)
  uint32_t stencil_value = 0;       // DB_STENCIL_CLEAR bits 7:0
  bool depth_changed = false;       // the value differs from the previous fast clear
  bool stencil_changed = false;
  uint32_t log2_samples = 0;        // keeps DECOMPRESS_Z_ON_FLUSH with 4 or more samples
};
// Before the full-surface rectangle: the clear values, DB_RENDER_OVERRIDE2 (the expclear optimisations off for a changed value),
// DB_RENDER_CONTROL DEPTH_CLEAR_ENABLE / STENCIL_CLEAR_ENABLE. After it: DB_RENDER_CONTROL 0 and DB_RENDER_OVERRIDE2 back.
[[nodiscard]] DrawStatus write_depth_clear_begin(AmdSiPm4Writer& writer, const DepthClear& clear);
[[nodiscard]] DrawStatus write_depth_pass_end(AmdSiPm4Writer& writer, uint32_t log2_samples, bool has_htile);
// Depth decompression in place: DEPTH_COMPRESS_DISABLE and / or STENCIL_COMPRESS_DISABLE (at least one).
[[nodiscard]] DrawStatus write_depth_decompress_begin(AmdSiPm4Writer& writer, bool depth, bool stencil);
// Depth copy to the bound colour target: DEPTH_COPY / STENCIL_COPY, COPY_CENTROID, COPY_SAMPLE = sample (0 to 15).
[[nodiscard]] DrawStatus write_depth_copy_begin(AmdSiPm4Writer& writer, bool depth, bool stencil, uint32_t sample);

enum class CbPass : uint8_t { EliminateFastClear, FmaskDecompress };
// The colour passes: FLUSH_AND_INV_CB_META first for FMASK decompression, CB_COLOR_CONTROL.MODE, blend 0 off, target 0 mask 0xF. The end
// writes FLUSH_AND_INV_CB_META again right after the draw (FMASK) and CB_COLOR_CONTROL back to normal with ROP3 copy.
[[nodiscard]] DrawStatus write_cb_pass_begin(AmdSiPm4Writer& writer, CbPass pass);
[[nodiscard]] DrawStatus write_cb_pass_end(AmdSiPm4Writer& writer, CbPass pass);
// Before the texture unit reads what the DB / CB wrote: FLUSH_AND_INV_DB_META, FLUSH_AND_INV_CB_META, CACHE_FLUSH_AND_INV_EVENT, then the
// shader-cache flush of 10.3 / 10.4.
[[nodiscard]] DrawStatus write_flush_for_texture_read(AmdSiPm4Writer& writer, RingKind ring, uint32_t vmid);

}  // namespace hardware::amd_si
