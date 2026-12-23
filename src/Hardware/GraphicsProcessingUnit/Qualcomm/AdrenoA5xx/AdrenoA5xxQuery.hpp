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

// Queries of an A5xx (docs/Hardware/Qualcomm/AdrenoA5xx.md 11 "Queries"), every result a 64-bit value in GPU memory that the CP accumulates:
//
//   occlusion          RB_SAMPLE_COUNT_CONTROL COPY, RB_SAMPLE_COUNT_ADDR, ZPASS_DONE into the start slot; at the end the end slot is set to all
//                      ones, sampled the same way, waited for with CP_WAIT_REG_MEM until its low dword changes, then result += end - start
//   timestamp          CP_EVENT_WRITE RB_DONE_TS with TIMESTAMP: the 64-bit always-on counter; time elapsed = end - start added to the result
//   primitives         WFI, CP_REG_TO_MEM of RBBM_PIPESTAT_CINVOCATIONS (64-bit) at the start and the end; the counters run between
//                      START_PRIMITIVE_CTRS and STOP_PRIMITIVE_CTRS
//   performance        a countable selected in a group's select register, the 64-bit counter read with CP_REG_TO_MEM
//
// A query's memory is one QuerySlots block: start, end and result, each 64-bit, at 16-byte aligned addresses (the occlusion slots must be).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"

namespace hardware::adreno_a5xx {

enum class QueryError : uint8_t { None, BadArgument, Reserved, Stream };
const char* query_error_name(QueryError error);

struct QuerySlots {
  uint64_t start = 0, end = 0, result = 0;
  bool valid() const { return start != 0 && end != 0 && result != 0 && ((start | end | result) & 15) == 0; }
};

[[nodiscard]] QueryError emit_occlusion_begin(adreno_cs::StreamWriter& out, const QuerySlots& slots);
[[nodiscard]] QueryError emit_occlusion_end(adreno_cs::StreamWriter& out, const QuerySlots& slots);

// The always-on counter into `address` (8-byte aligned).
[[nodiscard]] QueryError emit_timestamp(adreno_cs::StreamWriter& out, uint64_t address);
[[nodiscard]] QueryError emit_time_elapsed_begin(adreno_cs::StreamWriter& out, const QuerySlots& slots);
[[nodiscard]] QueryError emit_time_elapsed_end(adreno_cs::StreamWriter& out, const QuerySlots& slots);

// START_PRIMITIVE_CTRS / STOP_PRIMITIVE_CTRS around the draws that count; in GMEM only around the first pass (the binning pass or the first bin).
void emit_primitive_counters(adreno_cs::StreamWriter& out, bool start);
[[nodiscard]] QueryError emit_primitives_begin(adreno_cs::StreamWriter& out, const QuerySlots& slots);
[[nodiscard]] QueryError emit_primitives_end(adreno_cs::StreamWriter& out, const QuerySlots& slots);

// result += end - start (CP_MEM_TO_MEM DOUBLE | NEG_C, and WAIT_FOR_MEM_WRITES when `wait`).
[[nodiscard]] QueryError emit_accumulate(adreno_cs::StreamWriter& out, const QuerySlots& slots, bool wait);

// Performance counters: `group` indexes kPerfCounterGroups. The counter the kernel keeps for itself is refused (QueryError::Reserved).
[[nodiscard]] QueryError emit_perfcounter_select(adreno_cs::StreamWriter& out, uint32_t group, uint32_t counter, uint32_t countable);
[[nodiscard]] QueryError emit_perfcounter_read(adreno_cs::StreamWriter& out, uint32_t group, uint32_t counter, uint64_t address);

}  // namespace hardware::adreno_a5xx
