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

// Host test of the A6xx performance counters (docs/Hardware/Qualcomm/AdrenoA6xx.md 5, 18 item 14; CpAndDescriptors.md countables): the
// generated groups against the register table, the countable lookups, the allocator (sharing, exhaustion, the pinned CP counter 0, release
// rules), the select and read packets decoded back, and every refusal.
#include <stdint.h>
#include <stdio.h>
#include "DmaArena.hpp"
#include "FakeAdrenoA6xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxPerfCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using namespace hardware::adreno_a6xx::reg::gpu;
using adreno_cs::Generation;
using drivertest::DmaArena;
using perf::GroupId;
namespace op = hardware::adreno_cs::op;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

DmaArena g_arena;

template <typename F>
void expect_refused(int line, F emit) {
  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  emit(w);
  if (w.ok() || list.count() != 0) {
    printf("FAILED line %d: not refused (ok %d, %llu dwords)\n", line, w.ok(), (unsigned long long)list.count());
    ++g_failed;
  }
}

void test_table() {
  CHECK_EQ(kPerfGroupCount, 16u);
  CHECK_EQ(perf::kCountableRows, 543u);
  // The select and counter arrays of the register table.
  struct Expect {
    GroupId id;
    uint32_t select, counter, counters, countables;
  };
  const Expect expect[] = {
      {GroupId::Cp, kCpPerfctrCpSel, kRbbmPerfctrCp, 14, 50},
      {GroupId::Rbbm, kRbbmPerfctrRbbmSel, kRbbmPerfctrRbbm, 4, 14},
      {GroupId::Pc, kPcPerfctrPcSel, kRbbmPerfctrPc, 8, 42},
      {GroupId::Vfd, kVfdPerfctrVfdSel, kRbbmPerfctrVfd, 8, 23},
      {GroupId::Hlsq, kHlsqPerfctrHlsqSel, kRbbmPerfctrHlsq, 6, 21},
      {GroupId::Vpc, kVpcPerfctrVpcSel, kRbbmPerfctrVpc, 6, 28},
      {GroupId::Tse, kGrasPerfctrTseSel, kRbbmPerfctrTse, 4, 20},
      {GroupId::Ras, kGrasPerfctrRasSel, kRbbmPerfctrRas, 4, 13},
      {GroupId::Uche, kUchePerfctrUcheSel, kRbbmPerfctrUche, 12, 40},
      {GroupId::Tp, kTpl1PerfctrTpSel, kRbbmPerfctrTp, 12, 57},
      {GroupId::Sp, kSpPerfctrSpSel, kRbbmPerfctrSp, 24, 85},
      {GroupId::Rb, kRbPerfctrRbSel, kRbbmPerfctrRb, 8, 48},
      {GroupId::Vsc, kVscPerfctrVscSel, kRbbmPerfctrVsc, 2, 5},
      {GroupId::Ccu, kRbPerfctrCcuSel, kRbbmPerfctrCcu, 5, 29},
      {GroupId::Lrz, kGrasPerfctrLrzSel, kRbbmPerfctrLrz, 4, 28},
      {GroupId::Cmp, kRbPerfctrCmpSel, kRbbmPerfctrCmp, 4, 40},
  };
  uint32_t total = 0;
  for (const Expect& e : expect) {
    const perf::Group* g = perf_group(e.id);
    CHECK(g != nullptr);
    if (g == nullptr) continue;
    CHECK_EQ(g->select_reg, e.select);
    CHECK_EQ(g->counter_reg, e.counter);
    CHECK_EQ(g->counters, e.counters);
    CHECK_EQ(g->countables.size(), e.countables);
    // Every list of the document numbers its countables 0 .. n-1 (no name lost to a line break).
    for (uint64_t i = 0; i < g->countables.size(); ++i) CHECK_EQ(g->countables[i].value, i);
    total += g->counters;
    const Optional<GroupId> by_name = perf_group_by_name(g->name);
    CHECK(by_name.has_value() && *by_name == e.id);
  }
  CHECK_EQ(total, PerfCounterAllocator::kTotalCounters);
  CHECK(perf_group(GroupId::Count) == nullptr);
  CHECK(!perf_group_by_name("XYZ").has_value());
  CHECK(!perf_group_by_name("C").has_value());

  // Lookups by value and name.
  const perf::Countable* c = perf_countable(GroupId::Cp, 0);
  CHECK(c != nullptr && StringView(c->name).equals("PERF_CP_ALWAYS_COUNT"));
  c = perf_countable(GroupId::Cp, 49);
  CHECK(c != nullptr && StringView(c->name).equals("PERF_CP_SQE_INSTR_COUNTER"));
  CHECK(perf_countable(GroupId::Cp, 50) == nullptr);
  c = perf_countable(GroupId::Lrz, 21);
  CHECK(c != nullptr && StringView(c->name).equals("PERF_LRZ_FEEDBACK_ACCEPT"));
  c = perf_countable(GroupId::Uche, 35);   // wrapped over two lines in the document ("... =" / "35")
  CHECK(c != nullptr && StringView(c->name).equals("PERF_UCHE_DCMP_LATENCY_CYCLES"));
  c = perf_countable_by_name(GroupId::Rb, "PERF_RB_EARLY_Z_SKIP_GRANT");
  CHECK(c != nullptr && c->value == 47);
  CHECK(perf_countable_by_name(GroupId::Rb, "PERF_CP_ALWAYS_COUNT") == nullptr);
  CHECK(perf_countable(GroupId::Count, 0) == nullptr);

  // Register of each counter.
  Optional<uint32_t> r = perf_select_register(GroupId::Sp, 23);
  CHECK(r.has_value() && *r == kSpPerfctrSpSel + 23);
  r = perf_counter_register(GroupId::Sp, 23);
  CHECK(r.has_value() && *r == kRbbmPerfctrSp + 46);
  CHECK(!perf_select_register(GroupId::Sp, 24).has_value());
  CHECK(!perf_counter_register(GroupId::Vsc, 2).has_value());
  // No two groups share a counter or a select register.
  for (uint32_t i = 0; i < kPerfGroupCount; ++i) {
    for (uint32_t j = i + 1; j < kPerfGroupCount; ++j) {
      const perf::Group& a = perf::kGroups[i];
      const perf::Group& b = perf::kGroups[j];
      CHECK(a.counter_reg + 2u * a.counters <= b.counter_reg || b.counter_reg + 2u * b.counters <= a.counter_reg);
      CHECK(a.select_reg + a.counters <= b.select_reg || b.select_reg + b.counters <= a.select_reg);
    }
  }
}

void test_allocator() {
  PerfCounterAllocator a;
  // CP counter 0 is pinned to ALWAYS_COUNT.
  CHECK_EQ(a.users(GroupId::Cp, 0), 1u);
  CHECK(a.countable_of(GroupId::Cp, 0).has_value() && *a.countable_of(GroupId::Cp, 0) == 0);
  CHECK_EQ(a.free_counters(GroupId::Cp), 13u);
  CHECK(!a.release(GroupId::Cp, 0));
  // Asking for ALWAYS_COUNT shares counter 0; the extra user can be released, the pin cannot.
  Optional<uint32_t> c = a.acquire(GroupId::Cp, 0);
  CHECK(c.has_value() && *c == 0);
  CHECK_EQ(a.users(GroupId::Cp, 0), 2u);
  CHECK(a.release(GroupId::Cp, 0));
  CHECK(!a.release(GroupId::Cp, 0));
  // Other countables take the lowest free counter; the same countable shares.
  c = a.acquire(GroupId::Cp, 2);
  CHECK(c.has_value() && *c == 1);
  c = a.acquire(GroupId::Cp, 3);
  CHECK(c.has_value() && *c == 2);
  c = a.acquire(GroupId::Cp, 2);
  CHECK(c.has_value() && *c == 1);
  CHECK_EQ(a.users(GroupId::Cp, 1), 2u);
  CHECK(a.release(GroupId::Cp, 1));
  CHECK(a.release(GroupId::Cp, 1));
  CHECK(!a.release(GroupId::Cp, 1));
  CHECK(!a.countable_of(GroupId::Cp, 1).has_value());
  // A freed counter is reused first.
  c = a.acquire(GroupId::Cp, 10);
  CHECK(c.has_value() && *c == 1);
  // Unknown countables and groups.
  CHECK(!a.acquire(GroupId::Cp, 50).has_value());
  CHECK(!a.acquire(GroupId::Count, 0).has_value());
  CHECK(!a.release(GroupId::Count, 0));
  CHECK(!a.release(GroupId::Vsc, 2));
  CHECK_EQ(a.users(GroupId::Vsc, 2), 0u);
  // Exhaustion: VSC has two counters.
  CHECK(a.acquire(GroupId::Vsc, 0).has_value());
  CHECK(a.acquire(GroupId::Vsc, 1).has_value());
  CHECK(!a.acquire(GroupId::Vsc, 2).has_value());
  CHECK(a.acquire(GroupId::Vsc, 1).has_value());   // sharing still works when full
  CHECK_EQ(a.free_counters(GroupId::Vsc), 0u);
  // Groups are independent.
  CHECK_EQ(a.free_counters(GroupId::Sp), 24u);
  for (uint16_t i = 0; i < 24; ++i) CHECK(a.acquire(GroupId::Sp, i).has_value());
  CHECK(!a.acquire(GroupId::Sp, 24).has_value());
  CHECK_EQ(a.free_counters(GroupId::Rb), 8u);
  // The user count saturates instead of wrapping.
  PerfCounterAllocator b;
  for (uint32_t i = 0; i < 65535; ++i) {
    if (!b.acquire(GroupId::Rb, 5).has_value()) {
      printf("FAILED: acquire %u refused\n", i);
      ++g_failed;
      break;
    }
  }
  CHECK_EQ(b.users(GroupId::Rb, 0), 65535u);
  CHECK(!b.acquire(GroupId::Rb, 5).has_value());
}

void test_select_and_read() {
  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  emit_perf_select(w, GroupId::Sp, 3, 1);
  emit_perf_read(w, GroupId::Sp, 3, 0x123450);
  emit_perf_read(w, GroupId::Cp, 0, 0x123458, true);
  emit_perf_select(w, GroupId::Cp, 0, kPerfCpAlwaysCount);   // re-selecting the pinned countable is allowed
  CHECK(w.ok());
  const fakeadreno6::Stream s = fakeadreno6::parse(list);
  CHECK(s.ok);
  CHECK(s.items.size() == 6);
  if (s.items.size() != 6) return;
  CHECK(s.items[0].opcode == op::kCpWaitForIdle);
  CHECK(s.items[1].is_reg && s.items[1].reg == kSpPerfctrSpSel + 3 && s.items[1].value == 1);
  CHECK(s.items[2].opcode == op::kCpRegToMem);
  CHECK_EQ(s.items[2].payload[0], (kRbbmPerfctrSp + 6) | (2u << 18) | (1u << 30));
  CHECK_EQ(s.items[2].payload[1], 0x123450u);
  CHECK_EQ(s.items[2].payload[2], 0u);
  CHECK_EQ(s.items[3].payload[0], kRbbmPerfctrCp | (2u << 18) | (1u << 30) | (1u << 31));
  CHECK(s.items[5].is_reg && s.items[5].reg == kCpPerfctrCpSel && s.items[5].value == 0);

  expect_refused(__LINE__, [](StreamWriter& o) { emit_perf_select(o, GroupId::Sp, 24, 1); });
  expect_refused(__LINE__, [](StreamWriter& o) { emit_perf_select(o, GroupId::Sp, 0, 85); });
  expect_refused(__LINE__, [](StreamWriter& o) { emit_perf_select(o, GroupId::Cp, 0, 2); });
  expect_refused(__LINE__, [](StreamWriter& o) { emit_perf_select(o, GroupId::Count, 0, 0); });
  expect_refused(__LINE__, [](StreamWriter& o) { emit_perf_read(o, GroupId::Sp, 24, 0x1000); });
  expect_refused(__LINE__, [](StreamWriter& o) { emit_perf_read(o, GroupId::Sp, 0, 0); });
  expect_refused(__LINE__, [](StreamWriter& o) { emit_perf_read(o, GroupId::Sp, 0, 0x1004); });
  // A failed writer stays failed.
  List<uint32_t> l2(g_arena);
  StreamWriter w2(Generation::A6xx, l2);
  w2.reject(adreno_cs::WriterError::BadArgument);
  emit_perf_select(w2, GroupId::Sp, 0, 0);
  emit_perf_read(w2, GroupId::Sp, 0, 0x1000);
  CHECK_EQ(l2.count(), 0u);
}

}  // namespace

int main() {
  test_table();
  test_allocator();
  test_select_and_read();
  if (g_failed != 0) {
    printf("AdrenoA6xxPerfCountersTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxPerfCountersTest: all passed\n");
  return 0;
}
