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

// IntelGen7Query against sections 5, 10 and 11: the exact commands of each query kind, the slots a small render-engine model writes
// (PIPE_CONTROL post-sync depth count, timestamp and immediate writes; MI_STORE_REGISTER_MEM of the statistics and stream-output
// registers), the results with the 32-bit timestamp wrap, Haswell's PS invocation count, the stream-output overflow test, NotReady
// before the availability write, and the rejections and NoSpace with nothing written.
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Query.hpp"

using namespace hardware::intel_gen7;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kScratch = 0x00100080;
constexpr uint32_t kSlotBase = 0x00400000;

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

// The render engine as far as queries see it: 64-bit registers, the depth count and the timestamp, and memory as dwords.
struct Model {
  std::map<uint32_t, uint32_t> regs;
  std::map<uint32_t, uint32_t> memory;
  uint64_t depth_count = 0, timestamp = 0;
  uint32_t errors = 0, pipe_controls = 0, stores = 0;
  void set64(uint32_t reg, uint64_t v) {
    regs[reg] = uint32_t(v);
    regs[reg + 4] = uint32_t(v >> 32);
  }
  void write64(uint32_t a, uint64_t v) {
    memory[a] = uint32_t(v);
    memory[a + 4] = uint32_t(v >> 32);
  }
  void run(const uint32_t* d, uint64_t n) {
    uint64_t i = 0;
    while (i < n) {
      const uint32_t h = d[i];
      if (h == 0x7a000002u) {
        const uint32_t flags = d[i + 1], address = d[i + 2], data = d[i + 3];
        const uint32_t post = (flags >> 14) & 3;
        if (post == 1) memory[address] = data;
        if (post == 2) write64(address, depth_count);
        if (post == 3) write64(address, timestamp);
        if (post != 0 && (flags & (1u << 24)) != 0) ++errors;   // the tests use PPGTT slots
        ++pipe_controls;
        i += 4;
        continue;
      }
      if ((h & ~(1u << 22)) == 0x12000001u) {
        memory[d[i + 2]] = regs[d[i + 1]];
        ++stores;
        i += 3;
        continue;
      }
      ++errors;
      return;
    }
  }
  std::vector<uint32_t> slot(uint32_t address, uint32_t bytes) {
    std::vector<uint32_t> out(bytes / 4);
    for (uint32_t k = 0; k < bytes / 4; ++k) out[k] = memory.count(address + 4 * k) ? memory[address + 4 * k] : 0;
    return out;
  }
};

struct Batch {
  std::vector<uint32_t> space;
  IntelMemCommandWriter w;
  explicit Batch(uint32_t n = 256) : space(n, 0), w(ArrayView<uint32_t>(space.data(), n)) {}
};

void test_table() {
  CHECK(statistic_register(Statistic::HsInvocations) == 0x2300 && statistic_register(Statistic::DsInvocations) == 0x2308);
  CHECK(statistic_register(Statistic::IaVertices) == 0x2310 && statistic_register(Statistic::PsDepthCount) == 0x2350);
  CHECK(statistic_register(Statistic::ClipperPrimitives) == 0x2340 && statistic_register(Statistic::GpgpuThreads) == 0x2290);
  CHECK(statistic_register(Statistic::Count) == 0);
  CHECK(query_slot_bytes(QueryKind::Occlusion) == 24 && query_available_offset(QueryKind::Occlusion) == 16);
  CHECK(query_slot_bytes(QueryKind::SoOverflow) == 40 && query_available_offset(QueryKind::SoOverflow) == 32);
}

void test_commands() {
  const Gen7Variant hsw = variant(0x0412);
  IntelGen7PipeControl stream(hsw, kScratch);
  Query q;
  q.kind = QueryKind::PipelineStatistic;
  q.statistic = Statistic::IaVertices;
  q.address = kSlotBase;
  Batch b;
  CHECK(emit_query_begin(b.w, stream, q) == MemStatus::Ok);
  // CS stall | stall at scoreboard, then the two halves.
  const uint32_t want[] = {0x7a000002u, (1u << 20) | (1u << 1), 0, 0, 0x12000001u, 0x2310, kSlotBase, 0x12000001u, 0x2314, kSlotBase + 4};
  CHECK(b.w.count() == 10 && memcmp(b.space.data(), want, sizeof want) == 0);
  // End: the same at +8, then the availability write immediate with CS stall.
  Batch e;
  CHECK(emit_query_end(e.w, stream, q) == MemStatus::Ok && e.w.count() == 14);
  CHECK(e.space[5] == 0x2310 && e.space[6] == kSlotBase + 8 && e.space[9] == kSlotBase + 12);
  CHECK(e.space[10] == 0x7a000002u && e.space[11] == ((1u << 20) | (1u << 14)) && e.space[12] == kSlotBase + 16 && e.space[13] == 1);
  // GGTT slots (a privileged batch): bit 22 on the stores, bit 24 on the PIPE_CONTROL write.
  q.ggtt = true;
  Batch g;
  CHECK(emit_query_end(g.w, stream, q) == MemStatus::Ok && g.space[4] == (0x12000001u | (1u << 22)) && (g.space[11] & (1u << 24)) != 0);
  // Occlusion: depth stall with the depth-count write; timestamp: CS stall with the timestamp write; a timestamp has no begin.
  Query o;
  o.kind = QueryKind::Occlusion;
  o.address = kSlotBase;
  Batch ob;
  CHECK(emit_query_begin(ob.w, stream, o) == MemStatus::Ok && ob.w.count() == 4 && ob.space[1] == ((1u << 13) | (2u << 14)) && ob.space[2] == kSlotBase);
  Query t;
  t.kind = QueryKind::Timestamp;
  t.address = kSlotBase;
  Batch tb;
  CHECK(emit_query_begin(tb.w, stream, t) == MemStatus::Ok && tb.w.count() == 0);
  CHECK(emit_query_end(tb.w, stream, t) == MemStatus::Ok && tb.w.count() == 8 && tb.space[1] == ((1u << 20) | (3u << 14)) && tb.space[2] == kSlotBase + 8);
  // Stream output stream 2: GEN7_SO_NUM_PRIMS_WRITTEN(2) = 0x5210; overflow stores written then needed.
  Query so;
  so.kind = QueryKind::SoOverflow;
  so.stream = 2;
  so.address = kSlotBase;
  Batch sb;
  CHECK(emit_query_begin(sb.w, stream, so) == MemStatus::Ok && sb.w.count() == 4 + 12);
  CHECK(sb.space[5] == 0x5210 && sb.space[8] == 0x5214 && sb.space[11] == 0x5250 && sb.space[12] == kSlotBase + 8 && sb.space[14] == 0x5254);
}

void run_query(Model& m, IntelGen7PipeControl& stream, const Query& q, void (*between)(Model&)) {
  Batch b;
  CHECK(emit_query_begin(b.w, stream, q) == MemStatus::Ok);
  m.run(b.space.data(), b.w.count());
  between(m);
  Batch e;
  CHECK(emit_query_end(e.w, stream, q) == MemStatus::Ok);
  m.run(e.space.data(), e.w.count());
  CHECK(m.errors == 0);
}

void test_results() {
  const Gen7Variant ivb = variant(0x0162), hsw = variant(0x0412);
  uint64_t v = 0;
  for (const Gen7Variant* var : {&ivb, &hsw}) {
    IntelGen7PipeControl stream(*var, kScratch);
    // Occlusion: 1234 samples.
    {
      Model m;
      m.depth_count = 1000;
      Query q;
      q.kind = QueryKind::Occlusion;
      q.address = kSlotBase;
      // Not ready before the end.
      std::vector<uint32_t> empty(6, 0);
      CHECK(query_result(*var, q, ArrayView<const uint32_t>(empty.data(), 6), &v) == MemStatus::NotReady);
      run_query(m, stream, q, [](Model& mm) { mm.depth_count += 1234; });
      const std::vector<uint32_t> s = m.slot(kSlotBase, 24);
      CHECK(query_result(*var, q, ArrayView<const uint32_t>(s.data(), 6), &v) == MemStatus::Ok && v == 1234);
      CHECK(query_result(*var, q, ArrayView<const uint32_t>(s.data(), 5), &v) == MemStatus::BadArgument);
    }
    // Time elapsed across the 32-bit wrap: 0x20 ticks = 2560 ns; the upper half is ignored.
    {
      Model m;
      m.timestamp = 0x7fffffff0ull;
      Query q;
      q.kind = QueryKind::TimeElapsed;
      q.address = kSlotBase + 0x100;
      run_query(m, stream, q, [](Model& mm) { mm.timestamp = 0x800000010ull; });
      const std::vector<uint32_t> s = m.slot(q.address, 24);
      CHECK(query_result(*var, q, ArrayView<const uint32_t>(s.data(), 6), &v) == MemStatus::Ok && v == 2560);
      Query t;
      t.kind = QueryKind::Timestamp;
      t.address = q.address;
      CHECK(query_result(*var, t, ArrayView<const uint32_t>(s.data(), 6), &v) == MemStatus::Ok && v == 0x10u * 80u);
    }
    // PS invocations: Haswell counts four per invocation.
    {
      Model m;
      m.set64(0x2348, 0x1'0000'0000ull);
      Query q;
      q.kind = QueryKind::PipelineStatistic;
      q.statistic = Statistic::PsInvocations;
      q.address = kSlotBase + 0x200;
      run_query(m, stream, q, [](Model& mm) { mm.set64(0x2348, 0x1'0000'0000ull + 4000); });
      const std::vector<uint32_t> s = m.slot(q.address, 24);
      CHECK(query_result(*var, q, ArrayView<const uint32_t>(s.data(), 6), &v) == MemStatus::Ok && v == (var->hsw() ? 1000u : 4000u));
      // Other counters are not scaled, and a 64-bit counter is read whole (the high half moved).
      Query vs = q;
      vs.statistic = Statistic::VsInvocations;
      vs.address = kSlotBase + 0x300;
      Model m2;
      m2.set64(0x2320, 0xffffffffull);
      run_query(m2, stream, vs, [](Model& mm) { mm.set64(0x2320, 0x100000005ull); });
      const std::vector<uint32_t> s2 = m2.slot(vs.address, 24);
      CHECK(query_result(*var, vs, ArrayView<const uint32_t>(s2.data(), 6), &v) == MemStatus::Ok && v == 6);
    }
    // Stream output: written 10 -> 20; needed 10 -> 25 overflows, 10 -> 20 does not.
    for (uint64_t needed_end : {25ull, 20ull}) {
      Model m;
      m.set64(0x5208, 10);
      m.set64(0x5248, 10);
      Query q;
      q.kind = QueryKind::SoOverflow;
      q.stream = 1;
      q.address = kSlotBase + 0x400;
      static uint64_t s_end;
      s_end = needed_end;
      run_query(m, stream, q, [](Model& mm) { mm.set64(0x5208, 20); mm.set64(0x5248, s_end); });
      const std::vector<uint32_t> s = m.slot(q.address, 40);
      CHECK(query_result(*var, q, ArrayView<const uint32_t>(s.data(), 10), &v) == MemStatus::Ok && v == (needed_end != 20 ? 1u : 0u));
      Query w = q;
      w.kind = QueryKind::SoPrimitivesWritten;
      Model m3;
      m3.set64(0x5208, 3);
      run_query(m3, stream, w, [](Model& mm) { mm.set64(0x5208, 10); });
      const std::vector<uint32_t> s3 = m3.slot(w.address, 24);
      CHECK(query_result(*var, w, ArrayView<const uint32_t>(s3.data(), 6), &v) == MemStatus::Ok && v == 7);
    }
  }
}

void test_failures() {
  const Gen7Variant ivb = variant(0x0162);
  IntelGen7PipeControl stream(ivb, kScratch);
  Query q;
  q.kind = QueryKind::PipelineStatistic;
  q.address = kSlotBase + 4;   // not 8-byte aligned
  Batch b;
  CHECK(emit_query_begin(b.w, stream, q) == MemStatus::BadArgument);
  q.address = 0xfffffff0u;     // the slot runs past 4 GiB
  CHECK(emit_query_end(b.w, stream, q) == MemStatus::BadArgument);
  q.address = kSlotBase;
  q.statistic = Statistic::Count;
  CHECK(emit_query_begin(b.w, stream, q) == MemStatus::BadArgument);
  q.statistic = Statistic::IaPrimitives;
  q.kind = QueryKind::SoPrimitivesNeeded;
  q.stream = 4;
  CHECK(emit_query_begin(b.w, stream, q) == MemStatus::BadArgument);
  q.kind = QueryKind(9);
  CHECK(emit_query_begin(b.w, stream, q) == MemStatus::BadArgument);
  CHECK(b.w.count() == 0);
  uint64_t v = 0;
  const uint32_t ones[10] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
  CHECK(query_result(ivb, q, ArrayView<const uint32_t>(ones, 10), &v) == MemStatus::BadArgument);

  // NoSpace: an end needs 14 dwords; 13 writes nothing and leaves the every-fourth count alone.
  q.kind = QueryKind::PipelineStatistic;
  q.stream = 0;
  Batch small(13);
  const uint32_t before = stream.since_cs_stall();
  CHECK(emit_query_end(small.w, stream, q) == MemStatus::NoSpace && small.w.count() == 0 && small.w.ok() && stream.since_cs_stall() == before);

  // Ivy Bridge: occlusion PIPE_CONTROLs have no CS stall; the fourth gets one, and the room check counts it.
  Query o;
  o.kind = QueryKind::Occlusion;
  o.address = kSlotBase;
  IntelGen7PipeControl fresh(ivb, kScratch);
  Batch ob(64);
  for (int i = 0; i < 4; ++i) CHECK(emit_query_begin(ob.w, fresh, o) == MemStatus::Ok);
  uint32_t stalls = 0;
  for (uint64_t i = 0; i + 3 < ob.w.count(); i += 4) stalls += (ob.space[i + 1] & pc::kCsStall) != 0;
  CHECK(stalls >= 1 && ob.w.count() % 4 == 0);
}

}  // namespace

int main() {
  test_table();
  test_commands();
  test_results();
  test_failures();
  if (g_failed != 0) {
    printf("IntelGen7QueryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7QueryTest: all passed\n");
  return 0;
}
