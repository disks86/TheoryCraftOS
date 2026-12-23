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

// Host test of A5xx draws, compute dispatches and queries (docs/Hardware/Qualcomm/AdrenoA5xx.md 11 "Draws", "Queries"): the draw word fields, the
// 3- and 7-dword CP_DRAW_INDX_OFFSET, the two indirect draws, CP_DRAW_AUTO with its waits, HLSQ_CS_NDRANGE and CP_EXEC_CS(_INDIRECT); the
// occlusion sequence (all-ones end slot, CP_WAIT_REG_MEM 0x14, CP_MEM_TO_MEM result += end - start), timestamps, primitive counters, performance
// counters with the kernel's reserved counter refused, and every refused input.
#include <stdio.h>
#include "DmaArena.hpp"
#include "FakeAdrenoA5xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxQuery.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"
#include "ObjectContainer/List.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::FakeAdrenoA5xxStream;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

void test_draws() {
  drivertest::DmaArena arena;
  List<uint32_t> words(arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  DrawDesc d;
  d.primitive = penum::pc_di_primtype::kDiPtTristrip;
  d.count = 300;
  d.instances = 2;
  d.vertex_offset = 7;
  d.first_instance = 3;
  CHECK(emit_draw(out, d) == DrawError::None);
  DrawDesc i = d;
  i.index = IndexSize::U16;
  i.index_address = 0x123456782ull;
  i.max_indices = 500;
  i.use_visibility = true;
  i.vertex_offset = -4;
  CHECK(emit_draw(out, i) == DrawError::None);
  FakeAdrenoA5xxStream s;
  CHECK(s.decode(words.view()));
  const auto draws = s.packets(op::kCpDrawIndxOffset);
  CHECK_EQ(draws.size(), 2);
  CHECK_EQ(draws[0]->payload.size(), 3);
  CHECK_EQ(draws[0]->payload[0], 6u | 2u << 6);   // TRISTRIP, AUTO_INDEX, IGNORE_VISIBILITY
  CHECK_EQ(draws[0]->payload[1], 2);
  CHECK_EQ(draws[0]->payload[2], 300);
  CHECK_EQ(draws[1]->payload.size(), 7);
  CHECK_EQ(draws[1]->payload[0], 6u | 0u << 6 | 1u << 8 | 1u << 10);   // DMA, USE_VISIBILITY, 16-bit
  CHECK_EQ(draws[1]->payload[3], 0);
  CHECK_EQ(draws[1]->payload[4], 0x23456782u);
  CHECK_EQ(draws[1]->payload[5], 1);
  CHECK_EQ(draws[1]->payload[6], 500);
  CHECK_EQ(s.writes(reg::kVfdIndexOffset), 2);
  CHECK_EQ(s.value(reg::kVfdIndexOffset), static_cast<uint32_t>(-4));
  CHECK_EQ(s.value(reg::kVfdInstanceStartOffset), 3);
  CHECK(s.write_index(reg::kVfdIndexOffset, 1) < s.packet_index(op::kCpDrawIndxOffset, 1));
  CHECK_EQ(draw_initiator(4, 0, false, IndexSize::U32), 4u | 2u << 10);
  CHECK_EQ(draw_initiator(4, 0, false, IndexSize::U8), 4u);
  // Refused.
  List<uint32_t> none(arena);
  adreno_cs::StreamWriter out2(adreno_cs::Generation::A5xx, none);
  DrawDesc bad = d;
  bad.primitive = 0;
  CHECK(emit_draw(out2, bad) == DrawError::BadArgument);
  bad.primitive = 0x3f;
  CHECK(emit_draw(out2, bad) == DrawError::BadArgument);
  bad = d;
  bad.count = 0;
  CHECK(emit_draw(out2, bad) == DrawError::BadArgument);
  bad = d;
  bad.instances = 0;
  CHECK(emit_draw(out2, bad) == DrawError::BadArgument);
  bad = i;
  bad.index_address = 0x1001;   // not 2-byte aligned
  CHECK(emit_draw(out2, bad) == DrawError::BadArgument);
  bad = i;
  bad.count = 501;              // past the buffer
  CHECK(emit_draw(out2, bad) == DrawError::BadArgument);
  bad = i;
  bad.index_address = 0;
  CHECK(emit_draw(out2, bad) == DrawError::BadArgument);
  CHECK_EQ(none.count(), 0);
}

void test_indirect_and_auto() {
  drivertest::DmaArena arena;
  List<uint32_t> words(arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  IndirectDraw d;
  d.primitive = penum::pc_di_primtype::kDiPtTrilist;
  d.arguments = 0x9000000004ull;
  CHECK(emit_draw_indirect(out, d) == DrawError::None);
  IndirectDraw x = d;
  x.index = IndexSize::U32;
  x.index_buffer = 0x5000;
  x.max_indices = 1000;
  CHECK(emit_draw_indirect(out, x) == DrawError::None);
  AutoDraw a;
  a.primitive = penum::pc_di_primtype::kDiPtPointlist;
  a.instances = 4;
  a.counter_address = 0x7000;
  a.counter_offset = 16;
  a.stride = 12;
  CHECK(emit_draw_auto(out, a) == DrawError::None);
  FakeAdrenoA5xxStream s;
  CHECK(s.decode(words.view()));
  const auto ind = s.packets(op::kCpDrawIndirect);
  CHECK_EQ(ind.size(), 1);
  CHECK_EQ(ind[0]->payload.size(), 3);
  CHECK_EQ(ind[0]->payload[0], 4u | 2u << 6);
  CHECK_EQ(ind[0]->payload[1], 4);
  CHECK_EQ(ind[0]->payload[2], 0x90);
  const auto idx = s.packets(op::kCpDrawIndxIndirect);
  CHECK_EQ(idx.size(), 1);
  CHECK_EQ(idx[0]->payload.size(), 6);
  CHECK_EQ(idx[0]->payload[0], 4u | 2u << 10);
  CHECK_EQ(idx[0]->payload[1], 0x5000);
  CHECK_EQ(idx[0]->payload[3], 1000);
  CHECK_EQ(idx[0]->payload[4], 4);
  CHECK_EQ(idx[0]->payload[5], 0x90);
  const auto au = s.packets(op::kCpDrawAuto);
  CHECK_EQ(au.size(), 1);
  CHECK_EQ(au[0]->payload.size(), 6);
  CHECK_EQ(au[0]->payload[0], 9u | 3u << 6);   // POINTLIST, AUTO_XFB
  CHECK_EQ(au[0]->payload[1], 4);
  CHECK_EQ(au[0]->payload[2], 0x7000);
  CHECK_EQ(au[0]->payload[4], 16);
  CHECK_EQ(au[0]->payload[5], 12);
  CHECK(s.packet_index(op::kCpWaitMemWrites) < s.packet_index(op::kCpWaitForMe));
  CHECK(s.packet_index(op::kCpWaitForMe) < s.packet_index(op::kCpDrawAuto));
  // Refused.
  IndirectDraw bad = d;
  bad.arguments = 0x9002;
  CHECK(emit_draw_indirect(out, bad) == DrawError::BadArgument);
  bad = x;
  bad.index_buffer = 0x5002;
  CHECK(emit_draw_indirect(out, bad) == DrawError::BadArgument);
  AutoDraw ab = a;
  ab.stride = 0x800;
  CHECK(emit_draw_auto(out, ab) == DrawError::BadArgument);
  ab = a;
  ab.counter_address = 0;
  CHECK(emit_draw_auto(out, ab) == DrawError::BadArgument);
}

void test_dispatch() {
  drivertest::DmaArena arena;
  List<uint32_t> words(arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  Dispatch d;
  d.local[0] = 64;
  d.local[1] = 2;
  d.local[2] = 1;
  d.groups[0] = 10;
  d.groups[1] = 3;
  d.groups[2] = 2;
  d.offset[0] = 128;
  CHECK(emit_dispatch(out, d) == DrawError::None);
  Dispatch ind = d;
  ind.indirect = 0x4000;
  CHECK(emit_dispatch(out, ind) == DrawError::None);
  FakeAdrenoA5xxStream s;
  CHECK(s.decode(words.view()));
  const size_t first = s.write_index(reg::kHlsqCsNdrange0);
  CHECK_EQ(s.entries()[first].value, 3u | 63u << 2 | 1u << 12 | 0u << 22);
  CHECK_EQ(s.entries()[first + 1].value, 640);
  CHECK_EQ(s.entries()[first + 2].value, 128);
  CHECK_EQ(s.entries()[first + 3].value, 6);
  CHECK_EQ(s.entries()[first + 5].value, 2);
  CHECK_EQ(s.value(reg::kHlsqCsKernelGroupX), 1);
  CHECK_EQ(s.value(reg::kHlsqCsKernelGroupX + 2), 1);
  const auto exec = s.packets(op::kCpExecCs);
  CHECK_EQ(exec.size(), 1);
  CHECK_EQ(exec[0]->payload.size(), 4);
  CHECK_EQ(exec[0]->payload[0], 0);
  CHECK_EQ(exec[0]->payload[1], 10);
  CHECK_EQ(exec[0]->payload[3], 2);
  const auto ex2 = s.packets(op::kCpExecCsIndirect);
  CHECK_EQ(ex2.size(), 1);
  CHECK_EQ(ex2[0]->payload[1], 0x4000);
  CHECK_EQ(ex2[0]->payload[3], 63u << 2 | 1u << 12);
  // Refused.
  Dispatch bad = d;
  bad.local[0] = 1025;
  CHECK(emit_dispatch(out, bad) == DrawError::BadArgument);
  bad = d;
  bad.local[2] = 0;
  CHECK(emit_dispatch(out, bad) == DrawError::BadArgument);
  bad = d;
  bad.groups[1] = 0;
  CHECK(emit_dispatch(out, bad) == DrawError::BadArgument);
  bad = d;
  bad.groups[0] = 0x10000000;   // 64 x 2^28 overflows 32 bits
  CHECK(emit_dispatch(out, bad) == DrawError::BadArgument);
  bad = ind;
  bad.indirect = 0x4002;
  CHECK(emit_dispatch(out, bad) == DrawError::BadArgument);
}

void test_queries() {
  drivertest::DmaArena arena;
  List<uint32_t> words(arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  const QuerySlots q{0x100000, 0x100010, 0x100020};
  CHECK(emit_occlusion_begin(out, q) == QueryError::None);
  CHECK(emit_occlusion_end(out, q) == QueryError::None);
  FakeAdrenoA5xxStream s;
  CHECK(s.decode(words.view()));
  CHECK_EQ(s.writes(reg::kRbSampleCountControl), 2);
  CHECK_EQ(s.value(reg::kRbSampleCountControl), 2);   // COPY
  CHECK_EQ(s.entries()[s.write_index(reg::kRbSampleCountAddr)].value, 0x100000);
  CHECK_EQ(s.value(reg::kRbSampleCountAddr), 0x100010);
  CHECK_EQ(s.events(op::kCpEventWrite, event::kZpassDone).size(), 2);
  const auto mw = s.packets(op::kCpMemWrite);
  CHECK_EQ(mw.size(), 1);
  CHECK_EQ(mw[0]->payload[0], 0x100010);
  CHECK_EQ(mw[0]->payload[2], 0xFFFFFFFF);
  CHECK_EQ(mw[0]->payload[3], 0xFFFFFFFF);
  CHECK(s.packet_index(op::kCpMemWrite) < s.packet_index(op::kCpWaitMemWrites));
  CHECK(s.packet_index(op::kCpWaitMemWrites) < s.write_index(reg::kRbSampleCountAddr, 1));
  const auto wait = s.packets(op::kCpWaitRegMem);
  CHECK_EQ(wait.size(), 1);
  CHECK_EQ(wait[0]->payload.size(), 6);
  CHECK_EQ(wait[0]->payload[0], 0x14);
  CHECK_EQ(wait[0]->payload[1], 0x100010);
  CHECK_EQ(wait[0]->payload[3], 0xFFFFFFFF);
  CHECK_EQ(wait[0]->payload[4], 0xFFFFFFFF);
  CHECK_EQ(wait[0]->payload[5], 0x10);
  const auto m2m = s.packets(op::kCpMemToMem);
  CHECK_EQ(m2m.size(), 1);
  CHECK_EQ(m2m[0]->payload.size(), 9);
  CHECK_EQ(m2m[0]->payload[0], 1u << 29 | 1u << 2);   // DOUBLE | NEG_C
  CHECK_EQ(m2m[0]->payload[1], 0x100020);
  CHECK_EQ(m2m[0]->payload[3], 0x100020);
  CHECK_EQ(m2m[0]->payload[5], 0x100010);
  CHECK_EQ(m2m[0]->payload[7], 0x100000);
  // Time elapsed and primitives.
  List<uint32_t> w2(arena);
  adreno_cs::StreamWriter o2(adreno_cs::Generation::A5xx, w2);
  CHECK(emit_time_elapsed_begin(o2, q) == QueryError::None);
  CHECK(emit_time_elapsed_end(o2, q) == QueryError::None);
  emit_primitive_counters(o2, true);
  CHECK(emit_primitives_begin(o2, q) == QueryError::None);
  CHECK(emit_primitives_end(o2, q) == QueryError::None);
  emit_primitive_counters(o2, false);
  FakeAdrenoA5xxStream s2;
  CHECK(s2.decode(w2.view()));
  const auto ts = s2.events(op::kCpEventWrite, event::kRbDoneTs);
  CHECK_EQ(ts.size(), 2);
  CHECK_EQ(ts[0]->payload[0], event::kRbDoneTs | 1u << 30);
  CHECK_EQ(ts[0]->payload[1], 0x100000);
  CHECK_EQ(ts[1]->payload[1], 0x100010);
  const auto acc = s2.packets(op::kCpMemToMem);
  CHECK_EQ(acc.size(), 2);
  CHECK_EQ(acc[0]->payload[0], 1u << 30 | 1u << 29 | 1u << 2);   // WAIT_FOR_MEM_WRITES | DOUBLE | NEG_C
  const auto r2m = s2.packets(op::kCpRegToMem);
  CHECK_EQ(r2m.size(), 2);
  CHECK_EQ(r2m[0]->payload[0], reg::kRbbmPipestatCinvocations | 2u << 18 | 1u << 30);
  CHECK_EQ(r2m[1]->payload[1], 0x100010);
  CHECK_EQ(s2.packets(op::kCpWaitForIdle).size(), 2);
  CHECK_EQ(s2.events(op::kCpEventWrite, event::kStartPrimitiveCtrs).size(), 1);
  CHECK_EQ(s2.events(op::kCpEventWrite, event::kStopPrimitiveCtrs).size(), 1);
  // Performance counters: SP counter 3 (SP keeps 0 for the kernel), countable 0x2a.
  List<uint32_t> w3(arena);
  adreno_cs::StreamWriter o3(adreno_cs::Generation::A5xx, w3);
  uint32_t sp = 0;
  for (uint32_t g = 0; g < kPerfCounterGroupCount; ++g) {
    if (kPerfCounterGroups[g].name[0] == 'S' && kPerfCounterGroups[g].name[1] == 'P' && kPerfCounterGroups[g].name[2] == 0) sp = g;
  }
  CHECK(emit_perfcounter_select(o3, sp, 3, 0x2a) == QueryError::None);
  CHECK(emit_perfcounter_read(o3, sp, 3, 0x200000) == QueryError::None);
  CHECK(emit_perfcounter_select(o3, sp, 0, 1) == QueryError::Reserved);
  CHECK(emit_perfcounter_read(o3, sp, 0, 0x200000) == QueryError::Reserved);
  CHECK(emit_perfcounter_select(o3, sp, 12, 1) == QueryError::BadArgument);
  CHECK(emit_perfcounter_select(o3, kPerfCounterGroupCount, 0, 1) == QueryError::BadArgument);
  CHECK(emit_perfcounter_read(o3, sp, 3, 0x200004) == QueryError::BadArgument);
  FakeAdrenoA5xxStream s3;
  CHECK(s3.decode(w3.view()));
  CHECK_EQ(s3.value(reg::kSpPerfctrSpSel0 + 3), 0x2a);
  const auto rd = s3.packets(op::kCpRegToMem);
  CHECK_EQ(rd.size(), 1);
  CHECK_EQ(rd[0]->payload[0], (reg::kRbbmPerfctrSp0Lo + 6) | 2u << 18 | 1u << 30);
  // Refused slots.
  QuerySlots bad = q;
  bad.end = 0x100018;   // not 16-byte aligned
  CHECK(emit_occlusion_begin(out, bad) == QueryError::BadArgument);
  CHECK(emit_occlusion_end(out, bad) == QueryError::BadArgument);
  CHECK(emit_accumulate(out, bad, false) == QueryError::BadArgument);
  CHECK(emit_timestamp(out, 0x100004) == QueryError::BadArgument);
  bad = q;
  bad.result = 0;
  CHECK(emit_primitives_end(out, bad) == QueryError::BadArgument);
}

}  // namespace

int main() {
  test_draws();
  test_indirect_and_auto();
  test_dispatch();
  test_queries();
  if (g_failed) {
    printf("AdrenoA5xxDrawTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxDrawTest: all passed\n");
  return 0;
}
