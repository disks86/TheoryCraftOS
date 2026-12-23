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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxQuery.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"

namespace hardware::adreno_a5xx {

using adreno_cs::StreamWriter;

const char* query_error_name(QueryError error) {
  switch (error) {
    case QueryError::None: return "none";
    case QueryError::BadArgument: return "bad argument";
    case QueryError::Reserved: return "counter reserved by the kernel";
    case QueryError::Stream: return "command stream";
  }
  return "?";
}

namespace {

QueryError finish(const StreamWriter& out) { return out.ok() ? QueryError::None : QueryError::Stream; }

void sample_count_into(StreamWriter& out, uint64_t slot) {
  out.write_register(reg::kRbSampleCountControl, reg::kRbSampleCountControl_Copy.place(1));
  out.write_register64(reg::kRbSampleCountAddr, slot);
  out.event_write(event::kZpassDone);
}

void pipestat_into(StreamWriter& out, uint64_t slot) {
  out.wait_for_idle();
  out.reg_to_mem(reg::kRbbmPipestatCinvocations, 2, slot, true);
}

// The wait of the occlusion end (11): dword 0 = 0x14 (WRITE_NE, POLL_MEMORY), REF and MASK all ones, 0x10 delay cycles.
constexpr uint32_t kOcclusionPollDelay = 0x10;

}  // namespace

QueryError emit_accumulate(StreamWriter& out, const QuerySlots& s, bool wait) {
  using namespace packet::cp_mem_to_mem;
  if (!s.valid()) [[unlikely]] return QueryError::BadArgument;
  const uint32_t control = kDword0_Double.place(1) | kDword0_NegC.place(1) | kDword0_WaitForMemWrites.place(wait ? 1 : 0);
  out.packet(op::kCpMemToMem, {control, static_cast<uint32_t>(s.result), static_cast<uint32_t>(s.result >> 32), static_cast<uint32_t>(s.result),
                               static_cast<uint32_t>(s.result >> 32), static_cast<uint32_t>(s.end), static_cast<uint32_t>(s.end >> 32),
                               static_cast<uint32_t>(s.start), static_cast<uint32_t>(s.start >> 32)});
  return finish(out);
}

QueryError emit_occlusion_begin(StreamWriter& out, const QuerySlots& s) {
  if (!s.valid()) [[unlikely]] return QueryError::BadArgument;
  sample_count_into(out, s.start);
  return finish(out);
}

QueryError emit_occlusion_end(StreamWriter& out, const QuerySlots& s) {
  if (!s.valid()) [[unlikely]] return QueryError::BadArgument;
  const uint32_t ones[2] = {0xFFFFFFFFu, 0xFFFFFFFFu};
  out.mem_write(s.end, ArrayView<const uint32_t>(ones, 2));
  out.wait_mem_writes();
  sample_count_into(out, s.end);
  out.wait_memory(s.end, adreno_cs::Compare::NotEqual, 0xFFFFFFFFu, 0xFFFFFFFFu, kOcclusionPollDelay);
  return emit_accumulate(out, s, false);
}

QueryError emit_timestamp(StreamWriter& out, uint64_t address) {
  if (address == 0 || (address & 7) != 0) [[unlikely]] return QueryError::BadArgument;
  out.event_write(event::kRbDoneTs, false, address, 0, true);
  return finish(out);
}

QueryError emit_time_elapsed_begin(StreamWriter& out, const QuerySlots& s) {
  if (!s.valid()) [[unlikely]] return QueryError::BadArgument;
  return emit_timestamp(out, s.start);
}

QueryError emit_time_elapsed_end(StreamWriter& out, const QuerySlots& s) {
  if (!s.valid()) [[unlikely]] return QueryError::BadArgument;
  const QueryError error = emit_timestamp(out, s.end);
  if (error != QueryError::None) [[unlikely]] return error;
  return emit_accumulate(out, s, true);
}

void emit_primitive_counters(StreamWriter& out, bool start) { out.event_write(start ? event::kStartPrimitiveCtrs : event::kStopPrimitiveCtrs); }

QueryError emit_primitives_begin(StreamWriter& out, const QuerySlots& s) {
  if (!s.valid()) [[unlikely]] return QueryError::BadArgument;
  pipestat_into(out, s.start);
  return finish(out);
}

QueryError emit_primitives_end(StreamWriter& out, const QuerySlots& s) {
  if (!s.valid()) [[unlikely]] return QueryError::BadArgument;
  pipestat_into(out, s.end);
  return emit_accumulate(out, s, true);
}

QueryError emit_perfcounter_select(StreamWriter& out, uint32_t group, uint32_t counter, uint32_t countable) {
  if (group >= kPerfCounterGroupCount || countable > 0xFF) [[unlikely]] return QueryError::BadArgument;
  const PerfCounterGroup& g = kPerfCounterGroups[group];
  if (counter >= g.counters) [[unlikely]] return QueryError::BadArgument;
  if (g.reserved >= 0 && counter == static_cast<uint32_t>(g.reserved)) [[unlikely]] return QueryError::Reserved;
  out.write_register(g.select + counter, countable);
  return finish(out);
}

QueryError emit_perfcounter_read(StreamWriter& out, uint32_t group, uint32_t counter, uint64_t address) {
  if (group >= kPerfCounterGroupCount || address == 0 || (address & 7) != 0) [[unlikely]] return QueryError::BadArgument;
  const PerfCounterGroup& g = kPerfCounterGroups[group];
  if (counter >= g.counters) [[unlikely]] return QueryError::BadArgument;
  if (g.reserved >= 0 && counter == static_cast<uint32_t>(g.reserved)) [[unlikely]] return QueryError::Reserved;
  out.reg_to_mem(g.counter_lo + 2 * counter, 2, address, true);
  return finish(out);
}

}  // namespace hardware::adreno_a5xx
