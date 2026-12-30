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

// Performance counters and the streaming performance monitor of Navi 1x (docs/Hardware/AMD/Navi1x.md 11.13, the blocks of
// Navi1x.PerfCounters.md in AmdNavi1xPerfCounterTables.hpp):
//
// - sampled counters: block instances selected through GRBM_GFX_INDEX, the select sequence (disable and reset, SQ stage mask, the
//   perf-monitor clock kept on, SELECT/SELECT1, PERFCOUNTER_START), the stop sequence (bottom-of-pipe fence, PERFCOUNTER_SAMPLE,
//   PERFCOUNTER_STOP, the GFX10 "never stop" state) and the 64-bit reads with COPY_DATA from the perf-counter space;
// - SPM: the counter-to-wire mapping of each block (16-bit counters in pairs on the generic blocks' modules, 32-bit SQ counters), the
//   mux-select lines of every segment (even and odd lines, the timestamp entries, the segment line counts), the RLC programming, the
//   start/stop/reset states and the decoding of the ring.
//
// Every emit function counts its words first and writes nothing (refusing the writer) when the request is invalid or does not fit.
// Not synchronized: the caller owns the writer, the plan and the ring view.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPerfCounterTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi1x {

// --- blocks and instances ---------------------------------------------------------------------------------------------------------
// The chip's layout as far as the counter blocks need it (from the GC information of 7.5).
struct PerfChipShape {
  uint32_t shader_engines = 0;
  uint32_t arrays_per_engine = 0;
  uint32_t instance_groups = 0;     // instances per shader array of the INSTANCE_GROUPS blocks (CB, DB, RMI, TA, TCP, TD)
};
struct PerfInstance {
  uint32_t se = 0, sa = 0, instance = 0;
};
// The index into perf::kBlocks of a block name ("CB", "SQ", ...), absent for an unknown name.
[[nodiscard]] Optional<uint32_t> perf_block_index(const char* name);
// Instances of a block per scope: the table's fixed count, the chip's count for INSTANCE_GROUPS blocks, else one.
uint32_t perf_block_instances(const perf::BlockInfo& block, const PerfChipShape& shape);
// GRBM_GFX_INDEX selecting one instance: SE and SA broadcast for a global block, SA broadcast for a per-engine block. Absent when the
// instance does not exist.
[[nodiscard]] Optional<uint32_t> perf_grbm_gfx_index(const perf::BlockInfo& block, const PerfChipShape& shape, PerfInstance instance);
inline constexpr uint32_t kGrbmBroadcast = 0xE0000000u;   // SE, SA and instance broadcast writes
// The byte offset of counter `counter`'s LO register (its HI register follows).
[[nodiscard]] Optional<uint32_t> perf_counter_lo(const perf::BlockInfo& block, uint32_t counter);

// --- sampled counters -------------------------------------------------------------------------------------------------------------
struct PerfCounterSelect {
  uint32_t block = 0;               // index into perf::kBlocks
  PerfInstance instance;
  uint32_t counter = 0;             // the block's counter (SELECT register) number
  uint32_t event = 0;               // below the block's selector count
};
inline constexpr uint32_t kSqAllStages = 0x7F;   // PS, VS, GS, ES, HS, LS, CS
struct PerfSession {
  ArrayView<const PerfCounterSelect> counters;
  uint32_t sq_stages = kSqAllStages;           // SQ_PERFCOUNTER_CTRL bits 0-6, when an SQ counter is selected
};
// Whether a session is valid: every block, instance, counter and event exists, no counter of one instance is selected twice.
bool perf_session_valid(const PerfSession& session, const PerfChipShape& shape);
// Steps 1-5 on a graphics or compute ring: wait for idle, CP_PERFMON_CNTL disable and reset, SQ_PERFCOUNTER_CTRL, RLC_PERFMON_CLK_CNTL,
// per instance its SELECT registers and 0 to its SELECT1 registers, broadcast restored, PERFCOUNTER_START, PERFMON_STATE start.
[[nodiscard]] Optional<uint32_t> perf_start_words(const PerfSession& session, const PerfChipShape& shape, DispatchQueue queue);
void emit_perf_start(amd_core::AmdCorePm4Writer& writer, const PerfSession& session, const PerfChipShape& shape, DispatchQueue queue);
// Step 6: RELEASE_MEM bottom-of-pipe writing `fence_value` to `fence_address` (4-byte aligned) and the wait for it, PERFCOUNTER_SAMPLE,
// wait for idle, PERFCOUNTER_STOP, CP_PERFMON_CNTL = PERFMON_SAMPLE_ENABLE with PERFMON_STATE start (GFX10 leaves the counters
// counting), then each counter's 64-bit value with COPY_DATA to `results_address` + 8 k (8-byte aligned), broadcast restored.
[[nodiscard]] Optional<uint32_t> perf_stop_words(const PerfSession& session, const PerfChipShape& shape, DispatchQueue queue);
void emit_perf_stop(amd_core::AmdCorePm4Writer& writer, const PerfSession& session, const PerfChipShape& shape, DispatchQueue queue,
                    uint64_t fence_address, uint32_t fence_value, uint64_t results_address);

// --- streaming performance monitor --------------------------------------------------------------------------------------------------
inline constexpr uint32_t kSpmEntriesPerLine = 16, kSpmLineBytes = 32, kSpmLineDwords = 8;
inline constexpr uint32_t kSpmMaxShaderEngines = 4, kSpmSegments = 1 + kSpmMaxShaderEngines;
inline constexpr uint32_t kSpmMaxLines = 16;             // per segment (the plan's capacity)
inline constexpr uint32_t kSpmMaxCounters = 64, kSpmMaxInstances = 32;
inline constexpr uint32_t kSpmGlobalSegment = 0;         // segment s > 0 is shader engine s - 1
inline constexpr uint16_t kSpmTimestampEntry = 0xF0F0;   // the four entries that carry the 64-bit sample time
inline constexpr uint32_t kSpmTimestampEntries = 4;
inline constexpr uint32_t kSpmRingHeaderBytes = 32, kSpmMinSampleInterval = 32;
inline constexpr uint32_t kSpmGenericCounterMode = 1, kSpmSqMode = 3;   // CNTR_MODE "16-bit clamp", SQ SPM_MODE "32-bit clamp"

struct SpmCounter {
  uint32_t block = 0;               // index into perf::kBlocks (a block with SPM modules or wires)
  PerfInstance instance;
  uint32_t event = 0;
};
// Where one counter streams: its segment, its mux entry and its place in a sample.
struct SpmCounterPlace {
  uint8_t segment = 0;
  uint8_t line = 0;                 // within the segment
  uint8_t entry = 0;                // within the line
  bool even = true;
  uint16_t muxsel = 0;              // counter [5:0], block [9:6], shader array [10], instance [15:11]
};
// The select values of one block instance.
struct SpmInstanceSelects {
  uint32_t block = 0;
  PerfInstance instance;
  uint32_t grbm_gfx_index = 0;
  uint32_t select[perf::kMaxSelects] = {};
  uint32_t select1[perf::kMaxSelect1] = {};
  uint16_t used = 0;                // bit m: select register m in use
  uint8_t slots[perf::kMaxSelect1] = {};   // generic blocks: bit k = 16-bit slot k of module m taken
  uint8_t sq_counters = 0;          // SQ: counters taken
};
struct SpmPlan {
  uint32_t shader_engines = 0;
  uint16_t lines[kSpmSegments][kSpmMaxLines][kSpmEntriesPerLine] = {};
  uint32_t line_count[kSpmSegments] = {};   // the segment sizes of step 2 (rule of step 6)
  uint32_t total_lines = 0;
  SpmCounterPlace places[kSpmMaxCounters] = {};
  uint32_t counter_count = 0;
  SpmInstanceSelects instances[kSpmMaxInstances] = {};
  uint32_t instance_count = 0;
};
enum class SpmStatus : uint8_t { kOk, kBadCounter, kNoWire, kTooMany };
// Maps every counter to a wire and a mux entry and lays out the lines (step 6). kBadCounter: a block without SPM, a bad instance or
// event; kNoWire: an instance has no free 16-bit slot or SQ counter left; kTooMany: past the plan's capacity.
[[nodiscard]] SpmStatus plan_spm(ArrayView<const SpmCounter> counters, const PerfChipShape& shape, SpmPlan* plan);
// The line of `entry` (16 bits each, in mux order) packed as the 8 dwords of RLC_SPM_*_MUXSEL_DATA.
void spm_line_dwords(const SpmPlan& plan, uint32_t segment, uint32_t line, ArrayView<uint32_t> out);

struct SpmRing {
  uint64_t address = 0;             // 32-byte aligned, below 2^48
  uint32_t bytes = 0;               // multiple of 32, at least the header and one sample
  uint32_t sample_interval = 0;     // clocks, at least 32
};
// Steps 1-4: the RLC ring and its controls, the segment sizes, every mux-select line (global ones broadcast, each engine's selected),
// the counter selects of each instance, broadcast restored.
[[nodiscard]] Optional<uint32_t> spm_setup_words(const SpmPlan& plan, const SpmRing& ring);
void emit_spm_setup(amd_core::AmdCorePm4Writer& writer, const SpmPlan& plan, const SpmRing& ring);
// Step 5: CP_PERFMON_CNTL with SPM_PERFMON_STATE 1 (start; the GFX10 stop writes the same) or both states 0 (reset).
inline constexpr uint32_t kSpmStateWords = 3;
void emit_spm_start(amd_core::AmdCorePm4Writer& writer);
void emit_spm_stop(amd_core::AmdCorePm4Writer& writer);
void emit_spm_reset(amd_core::AmdCorePm4Writer& writer);

// Step 7: the ring.
struct SpmRingContents {
  uint32_t samples = 0;
  bool overflow = false;            // the written size is not a whole number of samples
};
[[nodiscard]] Optional<SpmRingContents> spm_ring_contents(ArrayView<const uint8_t> ring, uint32_t total_lines);
[[nodiscard]] Optional<uint64_t> spm_sample_timestamp(ArrayView<const uint8_t> ring, uint32_t total_lines, uint32_t sample);
// The 16-bit value of planned counter `counter` in sample `sample`.
[[nodiscard]] Optional<uint16_t> spm_counter_value(ArrayView<const uint8_t> ring, const SpmPlan& plan, uint32_t sample, uint32_t counter);

}  // namespace hardware::amd_navi1x
