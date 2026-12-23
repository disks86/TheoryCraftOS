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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Query.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7DocTables.hpp"

namespace hardware::intel_gen7 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

static_assert(doc::kStatisticRegisterCount == uint32_t(Statistic::Count), "one Statistic per generated register");

namespace {

constexpr uint32_t kSrmGgtt = 1u << 22;
constexpr uint32_t kSrmHeader = 0x12000001u;   // section 10: MI_STORE_REGISTER_MEM, 3 dwords
constexpr uint32_t kSrmDwords = 3;
constexpr uint32_t kMaxSteps = 6;               // a PIPE_CONTROL, four register stores, the availability write

// One step of a query sequence: a PIPE_CONTROL request, or a register stored to memory.
struct Step {
  bool pipe_control = false;
  PipeControlRequest request;
  uint32_t reg = 0, address = 0;
};

struct Sequence {
  Step steps[kMaxSteps];
  uint32_t count = 0;
  void pc(uint32_t flags, PostSync post, uint32_t address, bool ggtt, uint32_t data = 0) {
    Step& s = steps[count++];
    s.pipe_control = true;
    s.request.flags = flags;
    s.request.post = post;
    s.request.address = address;
    s.request.ggtt = ggtt;
    s.request.data = data;
  }
  void store64(uint32_t reg, uint32_t address) {
    steps[count++] = Step{false, {}, reg, address};
    steps[count++] = Step{false, {}, reg + 4, address + 4};
  }
};

bool valid(const Query& q) {
  if (uint32_t(q.kind) > uint32_t(QueryKind::SoOverflow)) return false;
  if (q.kind == QueryKind::PipelineStatistic && uint32_t(q.statistic) >= uint32_t(Statistic::Count)) return false;
  const bool so = q.kind == QueryKind::SoPrimitivesWritten || q.kind == QueryKind::SoPrimitivesNeeded || q.kind == QueryKind::SoOverflow;
  if (so && q.stream >= kSoStreams) return false;
  if ((q.address & 7u) != 0) return false;
  return uint64_t(q.address) + query_slot_bytes(q.kind) <= (uint64_t(1) << 32);
}

// The registers a query snapshots (none for the PIPE_CONTROL kinds).
uint32_t value_register(const Query& q, uint32_t value) {
  switch (q.kind) {
    case QueryKind::PipelineStatistic: return statistic_register(q.statistic);
    case QueryKind::SoPrimitivesWritten: return kSoNumPrimsWritten + 8 * q.stream;
    case QueryKind::SoPrimitivesNeeded: return kSoPrimStorageNeeded + 8 * q.stream;
    case QueryKind::SoOverflow: return (value == 0 ? kSoNumPrimsWritten : kSoPrimStorageNeeded) + 8 * q.stream;
    default: return 0;
  }
}

// The snapshot of a query's values at `address` (begin or end).
void add_snapshot(Sequence& s, const Query& q, uint32_t address) {
  switch (q.kind) {
    case QueryKind::Occlusion: s.pc(pc::kDepthStall, PostSync::WriteDepthCount, address, q.ggtt); return;
    case QueryKind::Timestamp:
    case QueryKind::TimeElapsed: s.pc(pc::kCsStall, PostSync::WriteTimestamp, address, q.ggtt); return;
    default: break;
  }
  // Counters: wait until the work before has finished updating them, then store both halves of each.
  s.pc(pc::kCsStall | pc::kStallAtScoreboard, PostSync::None, 0, q.ggtt);
  for (uint32_t v = 0; v < query_values(q.kind); ++v) s.store64(value_register(q, v), address + 8 * v);
}

MemStatus write_sequence(IntelMemCommandWriter& w, IntelGen7PipeControl& stream, const Sequence& s, bool ggtt) {
  // Size the whole sequence on a copy of the PIPE_CONTROL counter, so nothing is written when it does not fit.
  IntelGen7PipeControl probe = stream;
  uint64_t dwords = 0;
  for (uint32_t i = 0; i < s.count; ++i) {
    const Step& step = s.steps[i];
    if (!step.pipe_control) {
      dwords += kSrmDwords;
      continue;
    }
    PipeControlCommand cmds[IntelGen7PipeControl::kMaxCommands];
    uint32_t n = 0;
    const MemStatus st = probe.plan(step.request, cmds, &n);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    for (uint32_t c = 0; c < n; ++c) probe.observe(cmds[c].dw[1]);
    dwords += uint64_t(n) * pc::kDwords;
  }
  if (!w.room(dwords)) [[unlikely]] return MemStatus::NoSpace;
  for (uint32_t i = 0; i < s.count; ++i) {
    const Step& step = s.steps[i];
    if (step.pipe_control) {
      const MemStatus st = stream.emit(w, step.request);
      if (st != MemStatus::Ok) [[unlikely]] return st;   // cannot happen: planned and sized above
      continue;
    }
    const uint32_t srm[kSrmDwords] = {kSrmHeader | (ggtt ? kSrmGgtt : 0u), step.reg, step.address};
    if (!w.emit(ArrayView<const uint32_t>(srm, kSrmDwords))) [[unlikely]] return MemStatus::NoSpace;
  }
  return MemStatus::Ok;
}

uint64_t read64(ArrayView<const uint32_t> slot, uint32_t byte_offset) {
  return uint64_t(slot[byte_offset / 4]) | (uint64_t(slot[byte_offset / 4 + 1]) << 32);
}

}  // namespace

uint32_t statistic_register(Statistic statistic) {
  const uint32_t i = uint32_t(statistic);
  return i < doc::kStatisticRegisterCount ? doc::kStatisticRegisters[i].offset : 0u;
}

uint32_t query_values(QueryKind kind) { return kind == QueryKind::SoOverflow ? 2u : 1u; }
uint32_t query_available_offset(QueryKind kind) { return 16u * query_values(kind); }
uint32_t query_slot_bytes(QueryKind kind) { return query_available_offset(kind) + 8u; }

MemStatus emit_query_begin(IntelMemCommandWriter& w, IntelGen7PipeControl& stream, const Query& q) {
  if (!valid(q)) [[unlikely]] return MemStatus::BadArgument;
  if (q.kind == QueryKind::Timestamp) return MemStatus::Ok;   // a timestamp has only an end
  Sequence s;
  add_snapshot(s, q, q.address);
  return write_sequence(w, stream, s, q.ggtt);
}

MemStatus emit_query_end(IntelMemCommandWriter& w, IntelGen7PipeControl& stream, const Query& q) {
  if (!valid(q)) [[unlikely]] return MemStatus::BadArgument;
  Sequence s;
  add_snapshot(s, q, q.address + 8 * query_values(q.kind));
  // The availability dword, written after the end values have landed.
  s.pc(pc::kCsStall, PostSync::WriteImmediate, q.address + query_available_offset(q.kind), q.ggtt, 1);
  return write_sequence(w, stream, s, q.ggtt);
}

MemStatus query_result(const Gen7Variant& variant, const Query& q, ArrayView<const uint32_t> slot, uint64_t* value) {
  if (!valid(q)) [[unlikely]] return MemStatus::BadArgument;
  if (slot.size() < query_slot_bytes(q.kind) / 4) [[unlikely]] return MemStatus::BadArgument;
  if (slot[query_available_offset(q.kind) / 4] == 0) return MemStatus::NotReady;
  const uint32_t n = query_values(q.kind);
  const uint64_t begin = read64(slot, 0), end = read64(slot, 8 * n);
  const uint64_t hz = facts(variant).timestamp_hz;
  switch (q.kind) {
    case QueryKind::Timestamp:
      // The counter is 32 bits (section 5): the time is that of the low half.
      *value = (end & 0xffffffffull) * 1000000000ull / hz;
      return MemStatus::Ok;
    case QueryKind::TimeElapsed:
      *value = uint64_t(uint32_t(end - begin)) * 1000000000ull / hz;
      return MemStatus::Ok;
    case QueryKind::SoOverflow: {
      const uint64_t written = end - begin;
      const uint64_t needed = read64(slot, 8 * n + 8) - read64(slot, 8);
      *value = needed != written ? 1u : 0u;
      return MemStatus::Ok;
    }
    case QueryKind::PipelineStatistic:
      // Haswell counts every pixel shader invocation four times (WaDividePSInvocationCountBy4).
      *value = end - begin;
      if (q.statistic == Statistic::PsInvocations && variant.hsw()) *value /= 4;
      return MemStatus::Ok;
    default:
      *value = end - begin;
      return MemStatus::Ok;
  }
}

}  // namespace hardware::intel_gen7
