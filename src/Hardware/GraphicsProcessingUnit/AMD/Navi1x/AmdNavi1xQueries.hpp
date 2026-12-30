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

// Queries and streamout of Navi 1x (docs/Hardware/AMD/Navi1x.md 11.13): DB_COUNT_CONTROL and the occlusion buffer (one begin/end pair
// of 64-bit counts per render backend, bit 63 "written", harvested backends pre-set), the pipeline statistics (11 counters, 88 bytes,
// the two geometry-shader counters that NGG does not count), the bottom-of-pipe timestamp, the legacy VGT streamout (counter flush,
// buffer registers, STRMOUT_BUFFER_UPDATE from the packet or from memory, the stream and buffer enables, the filled size stored at the
// end) and the streamout statistics.
//
// Every emit function checks the request and the writer's room before it writes a word: a request the packets cannot carry refuses the
// writer (AmdCorePm4Writer::ok() turns false) and nothing is written. The result readers only read the buffer they are given and report
// "not written yet" or a short buffer as an absent result. Not synchronized: the caller owns the writer and the buffers.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDraw.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi1x {

// --- sampling events ----------------------------------------------------------------------------------------------------------------
// EVENT_WRITE with a destination: the event index of 11.9/11.13 (ZPASS_DONE 1, SAMPLE_PIPELINESTAT 2, SAMPLE_STREAMOUTSTATS and
// SAMPLE_STREAMOUTSTATS1..3 3), absent for an event that does not sample.
[[nodiscard]] Optional<uint32_t> sample_event_index(uint32_t event_type);
inline constexpr uint32_t kSampleEventWords = 4;
// The packet: header, EVENT_TYPE | EVENT_INDEX << 8, address low, address high. Graphics rings only (the counters are the render
// backends', the geometry engine's and the streamout unit's); the address is 8-byte aligned and below 2^48.
void emit_sample_event(amd_core::AmdCorePm4Writer& writer, DispatchQueue queue, uint32_t event_type, uint64_t address);

// --- occlusion queries ------------------------------------------------------------------------------------------------------------------
struct OcclusionState {
  bool active = false;          // a query is running
  uint32_t samples = 1;         // samples of the bound depth target: 1, 2, 4, 8 or 16
  bool exact = true;            // a counting query; false: a boolean ("any samples passed") query
  bool conservative = false;    // a boolean query that accepts conservative counts (GFX10); not with `exact`
  bool depth_test = true;
  bool depth_write = true;
  bool colour_write = true;
};
// DB_COUNT_CONTROL. Inactive: 0 (ZPASS_ENABLE 0). Active: ZPASS_ENABLE, SLICE_EVEN_ENABLE and SLICE_ODD_ENABLE 1, SAMPLE_RATE
// log2(samples), PERFECT_ZPASS_COUNTS for exact counts and for a boolean query whose depth test is off or that writes neither depth
// nor colour, DISABLE_CONSERVATIVE_ZPASS_COUNTS unless a conservative boolean query is wanted. Absent for a bad sample count or a
// conservative exact query.
[[nodiscard]] Optional<uint32_t> db_count_control(const OcclusionState& state);

inline constexpr uint32_t kOcclusionPairBytes = 16, kOcclusionEndOffset = 8, kMaxRenderBackends = 32;
inline constexpr uint64_t kOcclusionWritten = uint64_t{1} << 63;
// 16 bytes per render backend (begin at +0, end at +8); 0 for no backends or more than kMaxRenderBackends.
uint32_t occlusion_buffer_bytes(uint32_t render_backends);
// Zeroes the first occlusion_buffer_bytes() bytes and pre-sets bit 63 of both values of each backend not in `enabled_mask`, so the
// result does not wait for harvested backends. False (nothing written) for a short buffer, a bad backend count or a mask with bits
// above the backends.
[[nodiscard]] bool preset_occlusion_buffer(ArrayView<uint8_t> buffer, uint32_t render_backends, uint32_t enabled_mask);
// ZPASS_DONE at the begin (+0) or end (+8) slot of the query buffer at `buffer_address` (8-byte aligned).
void emit_occlusion_begin(amd_core::AmdCorePm4Writer& writer, uint64_t buffer_address);
void emit_occlusion_end(amd_core::AmdCorePm4Writer& writer, uint64_t buffer_address);
// The sum over backends of end - begin (bit 63 removed); absent while any backend has not written both values, or for a short buffer.
[[nodiscard]] Optional<uint64_t> occlusion_result(ArrayView<const uint8_t> buffer, uint32_t render_backends);

// --- pipeline statistics ----------------------------------------------------------------------------------------------------------------
// The order SAMPLE_PIPELINESTAT writes them in.
enum class PipelineStat : uint8_t {
  kPsInvocations,
  kClipperPrimitives,
  kClipperInvocations,
  kVsInvocations,
  kGsInvocations,
  kGsPrimitives,
  kIaPrimitives,
  kIaVertices,
  kHsInvocations,
  kDsInvocations,
  kCsInvocations,
};
inline constexpr uint32_t kPipelineStatCount = 11, kPipelineStatBytes = kPipelineStatCount * 8;
// With the NGG pipeline the hardware does not count the geometry-shader invocations and primitives (Mesa counts them in the shader).
inline constexpr uint32_t kNggUncountedStats = 1u << static_cast<uint32_t>(PipelineStat::kGsInvocations) |
                                               1u << static_cast<uint32_t>(PipelineStat::kGsPrimitives);
struct PipelineStatistics {
  uint64_t counter[kPipelineStatCount] = {};
  uint32_t valid_mask = 0;      // bit i: counter[i] was counted by the hardware
  uint64_t operator[](PipelineStat stat) const { return counter[static_cast<uint32_t>(stat)]; }
};
// SAMPLE_PIPELINESTAT into the 88 bytes at `address` (8-byte aligned).
void emit_pipeline_statistics(amd_core::AmdCorePm4Writer& writer, uint64_t address);
// end - begin of each counter from two samples at `begin_offset` and `end_offset` (bytes into `buffer`); with `ngg` the GS counters
// are left out of valid_mask (and read as 0). Absent if either sample does not lie inside the buffer.
[[nodiscard]] Optional<PipelineStatistics> pipeline_statistics_result(ArrayView<const uint8_t> buffer, uint64_t begin_offset,
                                                                      uint64_t end_offset, bool ngg);

// --- timestamps ---------------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kTimestampWords = 8;
// The RELEASE_MEM DATA_SEL of the GPU clock counter (the document says "data select timestamp" without a number; see the status file).
inline constexpr uint32_t kReleaseMemDataSelTimestamp = 3;
// RELEASE_MEM BOTTOM_OF_PIPE_TS (event index 5) writing the 64-bit timestamp to `address` (8-byte aligned, memory, no interrupt), on a
// graphics or compute ring (the packet is the same on both).
void emit_timestamp(amd_core::AmdCorePm4Writer& writer, uint64_t address);

// --- streamout (legacy VGT) ---------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kStreamoutBuffers = 4, kStreams = 4;
struct StreamoutBinding {
  bool bound = false;
  uint32_t offset = 0;          // bytes into the buffer where writing starts (4-byte aligned)
  uint32_t size = 0;            // bytes the buffer holds after `offset` (4-byte aligned)
  uint32_t stride = 0;          // vertex stride in bytes (4-byte aligned, below 4096)
  bool append = false;          // continue after the filled size saved at `filled_size_address` by an earlier end
  uint64_t filled_size_address = 0;   // the saved filled size (4-byte aligned): read when appending, written at the end
};
struct StreamoutSetup {
  StreamoutBinding buffers[kStreamoutBuffers];
  uint8_t stream_buffers[kStreams] = {};   // bit i: the stream writes buffer i (a bound buffer)
  bool primitives_generated_query = false; // a primitives-generated query runs: streamout is enabled even without buffers
};
struct StreamoutConfig {
  uint32_t strmout_config = 0;         // VGT_STRMOUT_CONFIG
  uint32_t buffer_config = 0;          // VGT_STRMOUT_BUFFER_CONFIG
};
// Step 3: all four stream enables when a stream writes a buffer or a primitives-generated query runs, RAST_STREAM 0; the buffer mask
// of stream n in bits 4n+3:4n. Absent when a stream names a buffer that is not bound or a binding is invalid.
[[nodiscard]] Optional<StreamoutConfig> streamout_config(const StreamoutSetup& setup);

// STRMOUT_BUFFER_UPDATE control word: buffer select [9:8], data type [7] (1 = bytes), offset source [2:1], store filled size [0].
inline constexpr uint32_t kStrmoutStoreFilledSize = 1u << 0, kStrmoutDataTypeBytes = 1u << 7;
enum class StrmoutOffsetSource : uint8_t { kPacket = 0, kMemory = 2, kNone = 3 };
constexpr uint32_t strmout_update_control(uint32_t buffer, StrmoutOffsetSource source, bool store_filled_size, bool bytes) {
  return (buffer & 3u) << 8 | (bytes ? kStrmoutDataTypeBytes : 0u) | static_cast<uint32_t>(source) << 1 |
         (store_filled_size ? kStrmoutStoreFilledSize : 0u);
}
inline constexpr uint32_t kStrmoutBufferUpdateWords = 6, kStreamoutFlushWords = 5 + 2 + 7;
inline constexpr uint32_t kStreamoutFlushPollInterval = 4;
// Step 1: WRITE_DATA 0 to CP_STRMOUT_CNTL from the micro engine, EVENT_WRITE SO_VGTSTREAMOUT_FLUSH, WAIT_REG_MEM until
// OFFSET_UPDATE_DONE (bit 0) is 1, interval 4.
void emit_streamout_flush(amd_core::AmdCorePm4Writer& writer);
// The words emit_streamout_begin()/emit_streamout_end() write, or absent for an invalid setup.
[[nodiscard]] Optional<uint32_t> streamout_begin_words(const StreamoutSetup& setup);
[[nodiscard]] Optional<uint32_t> streamout_end_words(const StreamoutSetup& setup);
// Steps 1-3: the flush; per bound buffer VGT_STRMOUT_BUFFER_SIZE_i = (offset + size) / 4 and VGT_STRMOUT_VTX_STRIDE_i = stride / 4,
// then STRMOUT_BUFFER_UPDATE (data type bytes) with the start offset in dwords from the packet, or the saved filled size from memory
// when appending; then VGT_STRMOUT_CONFIG and VGT_STRMOUT_BUFFER_CONFIG.
void emit_streamout_begin(amd_core::AmdCorePm4Writer& writer, const StreamoutSetup& setup);
// Step 4: the flush; per bound buffer STRMOUT_BUFFER_UPDATE storing the filled size at its filled_size_address (offset source none),
// and VGT_STRMOUT_BUFFER_SIZE_i = 0.
void emit_streamout_end(amd_core::AmdCorePm4Writer& writer, const StreamoutSetup& setup);

// Streamout statistics of one stream: SAMPLE_STREAMOUTSTATS (stream 0) or SAMPLE_STREAMOUTSTATS1..3, event index 3, two 64-bit values
// (primitives written at +0, storage needed at +8); begin and end samples are 16 bytes apart.
inline constexpr uint32_t kStreamoutStatsBytes = 16;
[[nodiscard]] Optional<uint32_t> streamout_stats_event(uint32_t stream);
void emit_streamout_statistics(amd_core::AmdCorePm4Writer& writer, uint32_t stream, uint64_t address);
struct StreamoutStatistics {
  uint64_t primitives_written = 0;
  uint64_t primitives_needed = 0;
  bool overflow() const { return primitives_written != primitives_needed; }
};
// end - begin from a begin sample at `offset` and the end sample 16 bytes after it. Absent if they do not lie inside the buffer.
[[nodiscard]] Optional<StreamoutStatistics> streamout_statistics_result(ArrayView<const uint8_t> buffer, uint64_t offset);

}  // namespace hardware::amd_navi1x
