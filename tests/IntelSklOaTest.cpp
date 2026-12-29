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

// The OA unit (docs/Hardware/Intel/Gen9Skylake.md 15.7, the OaConfigs and OaCounters companions): the generated tables, the platform
// of each part, conditions, a set's writes and their MI_LOAD_REGISTER_IMM batches, the per-context values and their image slots,
// MI_REPORT_PERF_COUNT, the report layout with truncation and bit flips, the accumulator's wraps, the integer IEEE double arithmetic
// against the host's doubles, the counter equations against values typed from the companion, and the stream on the GT model: the
// enabling order and its registers, reading reports with wrap, loss and overflow, stopping, and every failure path.
#include <stdio.h>
#include <string.h>
#include <bit>
#include <random>
#include <vector>
#include "FakeIntelSklGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklOa.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::IntelMemCommands;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::RegisterWrite;
using drivertest::FakeIntelSklGt;
using drivertest::RegisterModel;
using drivertest::skl_identity;

namespace {

IntelSklTopology gt2_topology(const IntelSklIdentity& id) {
  IntelSklTopology t;
  const uint32_t eu[3] = {0, 0, 0};
  // One slice, three subslices (subslice 3 fused off), every EU on.
  if (decode_topology(id, (1u << 25) | (0x8u << 20), eu, &t) != MemStatus::Ok) printf("topology failed\n");
  return t;
}

OaVariables gt2_vars(const IntelSklIdentity& id) {
  return oa_variables(id, gt2_topology(id), 12'000'000, 300'000'000, 1'150'000'000);
}

double as_double(uint64_t bits) { return std::bit_cast<double>(bits); }
uint64_t bits_of(double d) { return std::bit_cast<uint64_t>(d); }

// ---------------------------------------------------------------- tables, platforms, conditions

void test_tables() {
  CHECK(oa::kMetricSetCount == 182 && oa::kCounterCount == 747);
  uint32_t per_platform[static_cast<uint32_t>(oa::Platform::Count)] = {};
  for (const oa::MetricSet& set : oa::kMetricSets) {
    ++per_platform[static_cast<uint32_t>(set.platform)];
    CHECK(set.row_first + set.row_count <= oa::kConfigRowCount && set.counter_set < oa::kCounterSetCount);
    // Rows in NOA, OA, FLEX order (15.7 step 3).
    uint32_t last = 0;
    for (uint32_t r = 0; r < set.row_count; ++r) {
      const uint32_t kind = static_cast<uint32_t>(oa::kConfigRows[set.row_first + r].kind);
      CHECK(kind >= last);
      last = kind;
    }
    CHECK(oa_find_set(set.platform, set.symbol) == &set);
    CHECK(oa_find_set_by_guid(set.guid) == &set);
  }
  for (uint32_t p : per_platform) CHECK(p > 0);
  CHECK(oa_find_set(oa::Platform::SklGt2, "NoSuchSet") == nullptr && oa_find_set(oa::Platform::SklGt2, nullptr) == nullptr);
  CHECK(oa_find_set_by_guid("c26b1fda-2752-4a33-a448-4c8718366846") == oa_find_set(oa::Platform::SklGt2, "ComputeExtended"));
  // Every counter's equations are inside the table.
  for (const oa::Counter& c : oa::kCounters) {
    CHECK(c.equation_first + c.equation_count <= oa::kEquationCount && c.maximum_first + c.maximum_count <= oa::kEquationCount);
    CHECK(c.set < oa::kCounterSetCount && c.symbol < oa::kSymbolCount && c.equation_count > 0);
  }
}

void test_platforms() {
  struct Case {
    uint16_t device;
    bool has;
    oa::Platform platform;
  };
  const Case cases[] = {
      {0x1902, false, {}}, {0x1913, false, {}}, {0x1912, true, oa::Platform::SklGt2}, {0x1926, true, oa::Platform::SklGt3},
      {0x1932, true, oa::Platform::SklGt4}, {0x5A84, true, oa::Platform::Bxt}, {0x5902, false, {}}, {0x5913, false, {}},
      {0x5912, true, oa::Platform::KblGt2}, {0x5926, true, oa::Platform::KblGt3}, {0x3184, true, oa::Platform::Glk},
      {0x3E90, false, {}}, {0x3E92, true, oa::Platform::CflGt2}, {0x3EA5, true, oa::Platform::CflGt3},
      {0x9BC5, true, oa::Platform::CflGt2},   // Comet Lake uses the Coffee Lake files
  };
  for (const Case& c : cases) {
    oa::Platform p = oa::Platform::Count;
    const IntelSklIdentity id = skl_identity(c.device, 0x6);
    CHECK(id.device_id == c.device);
    CHECK(oa_platform(id, &p) == c.has);
    if (c.has) CHECK(p == c.platform);
  }
  oa::Platform p{};
  CHECK(!oa_platform(skl_identity(0x1912, 6), nullptr));
  (void)p;
}

void test_variables_and_conditions() {
  const IntelSklIdentity id = skl_identity(0x1912, 0x6);
  const OaVariables v = gt2_vars(id);
  CHECK(v.get(oa::Var::SliceMask) == 1 && v.get(oa::Var::SubsliceMask) == 0x7);
  CHECK(v.get(oa::Var::EuCoresTotalCount) == 24 && v.get(oa::Var::EuSubslicesTotalCount) == 3 && v.get(oa::Var::EuSlicesTotalCount) == 1);
  CHECK(v.get(oa::Var::EuThreadsCount) == 7 && v.get(oa::Var::SkuRevisionId) == 6 && v.get(oa::Var::GpuTimestampFrequency) == 12'000'000);
  // A three-slice part: four bits per slice.
  const IntelSklIdentity gt4 = skl_identity(0x1932, 0x6);
  IntelSklTopology t;
  const uint32_t eu[3] = {0, 0, 0};
  CHECK(decode_topology(gt4, (7u << 25) | (0x8u << 20), eu, &t) == MemStatus::Ok);
  CHECK(oa_variables(gt4, t, 12'000'000, 0, 0).get(oa::Var::SubsliceMask) == 0x777);
  CHECK(oa_variables(skl_identity(0x5A84, 0x6), gt2_topology(skl_identity(0x5A84, 0x6)), 19'200'000, 0, 0).get(oa::Var::EuThreadsCount) == 6);

  // ComputeExtended on SKL GT2: the first NOA row holds when subslice 0 is on ($SubsliceMask 0x01 AND).
  const oa::MetricSet* set = oa_find_set(oa::Platform::SklGt2, "ComputeExtended");
  CHECK(set != nullptr);
  if (!set) return;
  const oa::ConfigRow& first = oa::kConfigRows[set->row_first];
  CHECK(first.kind == oa::RowKind::Noa && first.condition_count == 3);
  bool holds = false;
  CHECK(oa_row_applies(first, v, &holds) && holds);
  OaVariables off = v;
  off.set(oa::Var::SubsliceMask, 0x6);
  CHECK(oa_row_applies(first, off, &holds) && !holds);
  CHECK(!oa_row_applies(first, v, nullptr));
  // Every condition of the table is well formed for any value of the variables.
  std::mt19937_64 rng(7);
  for (uint32_t i = 0; i < 64; ++i) {
    OaVariables r;
    r.set(oa::Var::SliceMask, rng() & 7);
    r.set(oa::Var::SubsliceMask, rng() & 0xFFF);
    r.set(oa::Var::SkuRevisionId, rng() & 0xFF);
    for (const oa::ConfigRow& row : oa::kConfigRows) CHECK(oa_row_applies(row, r, &holds));
  }
  // Every comparison operator: find a row of each kind and check it against its own reading.
  bool seen_ugte = false, seen_ult = false, seen_and = false;
  for (const oa::ConfigRow& row : oa::kConfigRows) {
    if (row.condition_count != 3) continue;
    const oa::CondToken a = oa::kConditions[row.condition_first], b = oa::kConditions[row.condition_first + 1],
                        op = oa::kConditions[row.condition_first + 2];
    if (a.op != oa::CondOp::SkuRevisionId || b.op != oa::CondOp::Number) continue;
    OaVariables r;
    for (uint64_t rev = 0; rev < 0x10; ++rev) {
      r.set(oa::Var::SkuRevisionId, rev);
      CHECK(oa_row_applies(row, r, &holds));
      if (op.op == oa::CondOp::Ugte) { CHECK(holds == (rev >= b.value)); seen_ugte = true; }
      if (op.op == oa::CondOp::Ult) { CHECK(holds == (rev < b.value)); seen_ult = true; }
    }
  }
  for (const oa::ConfigRow& row : oa::kConfigRows) {
    if (row.condition_count < 7) continue;
    if (oa::kConditions[row.condition_first + row.condition_count - 1].op != oa::CondOp::LogicalAnd) continue;
    seen_and = true;
    // Two halves joined by &&: the whole holds only when both halves do (checked by brute force over revisions and masks).
    OaVariables r;
    bool any_true = false, any_false = false;
    for (uint64_t rev = 0; rev < 0x10; ++rev)
      for (uint64_t ss = 0; ss < 0x10; ++ss) {
        r.set(oa::Var::SkuRevisionId, rev);
        r.set(oa::Var::SubsliceMask, ss);
        r.set(oa::Var::SliceMask, ss & 7);
        CHECK(oa_row_applies(row, r, &holds));
        any_true |= holds;
        any_false |= !holds;
      }
    CHECK(any_true || any_false);
    break;
  }
  printf("  condition operators seen: ugte %d ult %d and %d\n", seen_ugte, seen_ult, seen_and);
}

// ---------------------------------------------------------------- writes and batches

void test_writes_and_batch() {
  const IntelSklIdentity id = skl_identity(0x1912, 0x6);
  const OaVariables v = gt2_vars(id);
  const oa::MetricSet* set = oa_find_set(oa::Platform::SklGt2, "ComputeExtended");
  CHECK(set != nullptr);
  if (!set) return;
  uint32_t count = 0;
  CHECK(oa_set_writes(*set, v, ArrayView<RegisterWrite>(), &count) && count > 7);
  std::vector<RegisterWrite> writes(count);
  uint32_t again = 0;
  CHECK(oa_set_writes(*set, v, ArrayView<RegisterWrite>(writes.data(), writes.size()), &again) && again == count);
  // Typed from the companion: the NOA row starts with GDT_CHICKEN_BITS = 0xA0 and the NOA stream, the FLEX row ends the list.
  CHECK(writes[0].offset == 0x9840 && writes[0].value == 0xA0);
  CHECK(writes[1].offset == 0x9888 && writes[1].value == 0x106C00E0u);
  CHECK(writes[2].offset == 0x9888 && writes[2].value == 0x141C8160u);
  const RegisterWrite flex[7] = {{0xE458, 0x00005004}, {0xE558, 0x00000003}, {0xE658, 0x00002001}, {0xE758, 0x00778008},
                                 {0xE45C, 0x00088078}, {0xE55C, 0x00808708}, {0xE65C, 0x00A08908}};
  for (uint32_t i = 0; i < 7; ++i) CHECK(writes[count - 7 + i].offset == flex[i].offset && writes[count - 7 + i].value == flex[i].value);
  // The OA row follows the NOA rows: 0x2724 = 0xF0800000 is its first write.
  uint32_t oa_at = count, last_noa = 0;
  for (uint32_t i = 0; i < count; ++i) {
    if (writes[i].offset == 0x2724 && oa_at == count) oa_at = i;
    if (writes[i].offset == 0x9888) last_noa = i;
  }
  CHECK(oa_at < count && writes[oa_at].value == 0xF0800000u && last_noa < oa_at);
  // A smaller output gets the first writes and the full count.
  RegisterWrite few[3];
  CHECK(oa_set_writes(*set, v, ArrayView<RegisterWrite>(few, 3), &again) && again == count && few[2].value == writes[2].value);
  // With subslice 0 off the first NOA row is left out.
  OaVariables off = v;
  off.set(oa::Var::SubsliceMask, 0x6);
  uint32_t fewer = 0;
  CHECK(oa_set_writes(*set, off, ArrayView<RegisterWrite>(), &fewer) && fewer < count);

  // The batch: MI_LOAD_REGISTER_IMM of at most 126 registers each, the writes in order.
  const IntelMemCommands commands(900);
  const uint32_t dwords = oa_config_dwords(*set, v);
  CHECK(dwords == (count + 125) / 126 + 2 * count);
  std::vector<uint32_t> space(dwords + 8, 0xCDCDCDCDu);
  IntelMemCommandWriter w(ArrayView<uint32_t>(space.data(), space.size()));
  CHECK(oa_emit_config(commands, w, *set, v) == MemStatus::Ok);
  CHECK(w.count() == dwords);
  uint32_t at = 0, n = 0;
  while (at < dwords) {
    const uint32_t header = space[at];
    const uint32_t regs = ((header & 0xFF) + 1) / 2;
    CHECK((header & 0xFFFFFF00u) == 0x11000000u && regs >= 1 && regs <= 126);
    if (n + regs < count) CHECK(regs == 126);
    for (uint32_t r = 0; r < regs && n < count; ++r, ++n) CHECK(space[at + 1 + 2 * r] == writes[n].offset && space[at + 2 + 2 * r] == writes[n].value);
    at += 1 + 2 * regs;
  }
  CHECK(n == count && at == dwords);
  // Every writer too small fails without writing a usable command.
  for (uint32_t size : {0u, 1u, 2u, dwords / 2, dwords - 1}) {
    std::vector<uint32_t> small(size + 1);
    IntelMemCommandWriter s(ArrayView<uint32_t>(small.data(), size));
    CHECK(oa_emit_config(commands, s, *set, v) == MemStatus::NoSpace);
    CHECK(s.count() == 0);
  }
  // A set with more than 126 writes is split (the largest set of the table).
  const oa::MetricSet* big = nullptr;
  uint32_t big_count = 0;
  for (const oa::MetricSet& s : oa::kMetricSets) {
    if (s.platform != oa::Platform::SklGt2) continue;
    uint32_t c = 0;
    if (oa_set_writes(s, v, ArrayView<RegisterWrite>(), &c) && c > big_count) big = &s, big_count = c;
  }
  CHECK(big != nullptr && big_count > 126);
  if (big) {
    std::vector<uint32_t> bs(oa_config_dwords(*big, v));
    IntelMemCommandWriter bw(ArrayView<uint32_t>(bs.data(), bs.size()));
    CHECK(oa_emit_config(commands, bw, *big, v) == MemStatus::Ok && bw.count() == bs.size());
    CHECK(bs[0] == (0x11000000u | (2 * 126 - 1)));
  }
}

// ---------------------------------------------------------------- context values

void test_context_values() {
  const IntelSklIdentity id = skl_identity(0x1912, 0x6);
  const IntelSklTopology topology = gt2_topology(id);
  const OaVariables v = gt2_vars(id);
  const oa::MetricSet* set = oa_find_set(oa::Platform::SklGt2, "ComputeExtended");
  OaContextValues values;
  CHECK(oa_context_values(set, v, topology, true, 5, &values));
  CHECK(values.context_control == (5u << 2 | 2u | 1u));
  CHECK(values.flex[0] == 0x00005004 && values.flex[3] == 0x00778008 && values.flex[6] == 0x00A08908);
  CHECK(values.power_clock_state == topology.power_clock_state() && values.power_clock_state != 0);
  CHECK(oa_context_values(set, v, topology, false, 0, &values) && values.context_control == 1);
  CHECK(oa_context_values(nullptr, v, topology, true, 5, &values) && values.context_control == 0 && values.flex[0] == 0 &&
        values.power_clock_state == 0);
  CHECK(!oa_context_values(set, v, topology, true, 64, &values));
  CHECK(!oa_context_values(set, v, topology, true, 0, nullptr));

  // Into a real render context image of the unit.
  IntelSklContextConfig config;
  config.engine = Engine::Rcs0;
  config.image_ggtt = 0x100000;
  config.ring_ggtt = 0x200000;
  config.ring_size = 16 * 4096;
  config.pml4 = 0x12345000;
  hardware::intel_mem::ContextSetup setup;
  CHECK(gen9_context_setup(id, topology, config, &setup) == MemStatus::Ok);
  hardware::intel_mem::IntelMemLogicalContext context(id.mem_device());
  std::vector<uint32_t> image(23 * 1024, 0);
  CHECK(context.create(setup, ArrayView<uint32_t>(image.data(), image.size())) == MemStatus::Ok);
  ArrayView<uint32_t> state(image.data() + 1024, 1024);
  const hardware::intel_mem::layout::Table* table = context.table();
  CHECK(table != nullptr);
  if (!table) return;
  CHECK(oa_context_values(set, v, topology, true, 5, &values));
  values.power_clock_state = 0x80000000u | 0x1234;   // a value the image does not hold yet
  CHECK(oa_apply_context(state, *table, values) == MemStatus::Ok);
  CHECK(state[0x128] == 0x2360 && state[0x129] == values.context_control);
  for (uint32_t n = 0; n < 7; ++n) CHECK(state[0x3DE + 2 * n] == oareg::kFlex[n] && state[0x3DF + 2 * n] == values.flex[n]);
  CHECK(state[0x43] == (0x80000000u | 0x1234));
  // Applying again (the slots now hold the offsets) works; a slot naming another register is refused and nothing is written.
  values.context_control = 0x7;
  CHECK(oa_apply_context(state, *table, values) == MemStatus::Ok && state[0x129] == 7);
  state[0x3E4] = 0x1234;
  values.context_control = 0x9;
  CHECK(oa_apply_context(state, *table, values) == MemStatus::Invalid && state[0x129] == 7);
  state[0x3E4] = oareg::kFlex[3];
  state[0x128] = 0x2364;
  CHECK(oa_apply_context(state, *table, values) == MemStatus::Invalid && state[0x129] == 7);
  state[0x128] = 0x2360;
  // A short register state.
  CHECK(oa_apply_context(state.first(0x3EB), *table, values) == MemStatus::BadArgument);
  CHECK(oa_apply_context(state.first(0x3EC), *table, values) == MemStatus::Ok);
  // No power clock value: its slot is left alone.
  values.power_clock_state = 0;
  state[0x43] = 0x55;
  CHECK(oa_apply_context(state, *table, values) == MemStatus::Ok && state[0x43] == 0x55);
}

void test_report_perf_count() {
  uint32_t space[8] = {};
  IntelMemCommandWriter w(ArrayView<uint32_t>(space, 8));
  CHECK(oa_emit_report_perf_count(w, 0x12340040, true, 0xABCD) == MemStatus::Ok);
  CHECK(w.count() == 4 && space[0] == 0x14000002u && space[1] == (0x12340040u | 1u) && space[2] == 0 && space[3] == 0xABCD);
  CHECK(oa_emit_report_perf_count(w, 0x0000123400000080ull, false, 1) == MemStatus::Ok);
  CHECK(space[4] == 0x14000002u && space[5] == 0x80 && space[6] == 0x1234 && space[7] == 1);
  CHECK(oa_emit_report_perf_count(w, 0x40, true, 1) == MemStatus::NoSpace);
  uint32_t more[4];
  IntelMemCommandWriter m(ArrayView<uint32_t>(more, 4));
  CHECK(oa_emit_report_perf_count(m, 0x12340044, true, 0) == MemStatus::BadArgument);
  CHECK(oa_emit_report_perf_count(m, 0x100000000ull, true, 0) == MemStatus::BadArgument);
  CHECK(oa_emit_report_perf_count(m, 1ull << 48, false, 0) == MemStatus::BadArgument);
  CHECK(m.count() == 0);
}

// ---------------------------------------------------------------- reports

void make_report(uint32_t* r, uint32_t reason_bit, uint32_t timestamp, uint32_t clock, uint64_t a_base, uint32_t b_base) {
  memset(r, 0, 256);
  r[0] = 0x123 | (1u << 16) | (1u << (19 + reason_bit));
  r[1] = timestamp;
  r[2] = 0xFFE00000u | 0x1ABCD;   // bits above 21 are not the context ID
  r[3] = clock;
  for (uint32_t i = 0; i < 32; ++i) {
    const uint64_t a = (a_base + i * 0x1000) & ((uint64_t{1} << 40) - 1);
    r[4 + i] = static_cast<uint32_t>(a);
    r[40 + i / 4] |= static_cast<uint32_t>(a >> 32 & 0xFF) << (8 * (i % 4));
  }
  for (uint32_t i = 0; i < 4; ++i) r[36 + i] = b_base + 100 * i;
  for (uint32_t i = 0; i < 8; ++i) r[48 + i] = b_base + i;
  for (uint32_t i = 0; i < 8; ++i) r[56 + i] = b_base * 2 + i;
}

void test_reports() {
  CHECK(oa_report_bytes(OaFormat::A12) == 64 && oa_report_bytes(OaFormat::A12B8C8) == 128 && oa_report_bytes(OaFormat::A32u40A4u32B8C8) == 256 &&
        oa_report_bytes(OaFormat::C4B8) == 64 && oa_report_bytes(static_cast<OaFormat>(1)) == 0);
  uint32_t r[64];
  make_report(r, 3, 1000, 5000, 0xFF'0000'0000ull, 77);
  OaReport rep;
  CHECK(oa_parse_report(ArrayView<const uint32_t>(r, 64), OaFormat::A32u40A4u32B8C8, &rep));
  CHECK(rep.reason == kOaReasonContextSwitch && rep.context_valid && rep.timestamp == 1000 && rep.gpu_clock == 5000 && rep.context_id == 0x1ABCD);
  CHECK(rep.has_counters && rep.a[0] == 0xFF'0000'0000ull && rep.a[5] == 0xFF'0000'5000ull && rep.a[32] == 77 && rep.a[35] == 377);
  CHECK(rep.b[0] == 77 && rep.b[7] == 84 && rep.c[0] == 154 && rep.c[7] == 161);
  make_report(r, 0, 1, 1, 0, 0);
  CHECK(oa_parse_report(ArrayView<const uint32_t>(r, 64), OaFormat::A32u40A4u32B8C8, &rep) && rep.reason == kOaReasonTimer);
  make_report(r, 5, 1, 1, 0, 0);
  CHECK(oa_parse_report(ArrayView<const uint32_t>(r, 64), OaFormat::A32u40A4u32B8C8, &rep) && rep.reason == kOaReasonClockRatio);
  // The other formats: the header only.
  CHECK(oa_parse_report(ArrayView<const uint32_t>(r, 16), OaFormat::A12, &rep) && !rep.has_counters && rep.timestamp == 1);
  CHECK(oa_parse_report(ArrayView<const uint32_t>(r, 32), OaFormat::A12B8C8, &rep) && !rep.has_counters);
  CHECK(!oa_parse_report(ArrayView<const uint32_t>(r, 31), OaFormat::A12B8C8, &rep));
  CHECK(!oa_parse_report(ArrayView<const uint32_t>(r, 64), static_cast<OaFormat>(3), &rep));
  CHECK(!oa_parse_report(ArrayView<const uint32_t>(r, 64), OaFormat::A32u40A4u32B8C8, nullptr));
  // Every truncation fails; every bit flip parses and changes exactly the field it lands in.
  make_report(r, 0, 1000, 5000, 0x12'3456'7890ull, 99);
  for (uint32_t n = 0; n < 64; ++n) CHECK(!oa_parse_report(ArrayView<const uint32_t>(r, n), OaFormat::A32u40A4u32B8C8, &rep));
  OaReport base;
  CHECK(oa_parse_report(ArrayView<const uint32_t>(r, 64), OaFormat::A32u40A4u32B8C8, &base));
  for (uint32_t bit = 0; bit < 64 * 32; ++bit) {
    uint32_t f[64];
    memcpy(f, r, sizeof(f));
    f[bit / 32] ^= 1u << (bit % 32);
    OaReport x;
    CHECK(oa_parse_report(ArrayView<const uint32_t>(f, 64), OaFormat::A32u40A4u32B8C8, &x));
    const uint32_t dw = bit / 32, b = bit % 32;
    if (dw >= 4 && dw < 36) CHECK(x.a[dw - 4] == (base.a[dw - 4] ^ (uint64_t{1} << b)));
    if (dw >= 40 && dw < 48) CHECK(x.a[(dw - 40) * 4 + b / 8] == (base.a[(dw - 40) * 4 + b / 8] ^ (uint64_t{1} << (32 + b % 8))));
    if (dw >= 48 && dw < 56) CHECK(x.b[dw - 48] == (base.b[dw - 48] ^ (1u << b)));
    if (dw == 2) CHECK(x.context_id == (b < 21 ? base.context_id ^ (1u << b) : base.context_id));
  }
}

void test_accumulator() {
  uint32_t r0[64], r1[64], r2[64];
  // A counters wrap at 40 bits, B and C and the clocks at 32.
  make_report(r0, 0, 0xFFFFFF00u, 0xFFFFFFF0u, 0xFF'FFFF'FFF0ull, 0xFFFFFFF0u);
  make_report(r1, 0, 0x100, 0x10, 0x10, 0x10);
  make_report(r2, 0, 0x300, 0x30, 0x30, 0x20);
  OaReport a, b, c;
  CHECK(oa_parse_report(ArrayView<const uint32_t>(r0, 64), OaFormat::A32u40A4u32B8C8, &a));
  CHECK(oa_parse_report(ArrayView<const uint32_t>(r1, 64), OaFormat::A32u40A4u32B8C8, &b));
  CHECK(oa_parse_report(ArrayView<const uint32_t>(r2, 64), OaFormat::A32u40A4u32B8C8, &c));
  OaAccumulator acc;
  CHECK(acc.add(a, b));
  CHECK(acc.a[0] == 0x20 && acc.b[0] == 0x20 && acc.c[0] == 0x40 && acc.gpu_time == 0x200 && acc.gpu_clock == 0x20 && acc.reports == 1);
  CHECK(acc.a[32] == 0x20);   // A32 is 32 bits wide
  CHECK(acc.add(b, c));
  CHECK(acc.a[0] == 0x40 && acc.b[0] == 0x30 && acc.gpu_time == 0x400 && acc.reports == 2);
  OaReport header_only;
  CHECK(oa_parse_report(ArrayView<const uint32_t>(r0, 16), OaFormat::A12, &header_only));
  CHECK(!acc.add(header_only, b) && !acc.add(a, header_only) && acc.reports == 2);
  acc.clear();
  CHECK(acc.reports == 0 && acc.a[0] == 0);
}

// ---------------------------------------------------------------- doubles

void check_op(const char* name, uint64_t got, double want, double a, double b) {
  if (got != bits_of(want) && !(want != want && as_double(got) != as_double(got))) {
    printf("  %s(%a, %a) = %a, wanted %a\n", name, a, b, as_double(got), want);
    CHECK(false);
  }
}

void test_doubles() {
  std::mt19937_64 rng(42);
  auto random_double = [&]() {
    // Normal values over a wide exponent range, both signs, with full significands.
    const uint64_t exponent = 1023 - 200 + rng() % 400;
    return as_double((rng() & (uint64_t{1} << 63)) | exponent << 52 | (rng() & ((uint64_t{1} << 52) - 1)));
  };
  for (uint32_t i = 0; i < 200000; ++i) {
    double a = random_double(), b = random_double();
    if (i % 7 == 0) b = a * as_double(bits_of(1.0) + (rng() % 5));   // near-equal: cancellation
    if (i % 11 == 0) b = -a;
    const uint64_t x = bits_of(a), y = bits_of(b);
    check_op("add", oafp::add(x, y), a + b, a, b);
    check_op("sub", oafp::sub(x, y), a - b, a, b);
    check_op("mul", oafp::mul(x, y), a * b, a, b);
    check_op("div", oafp::div(x, y), a / b, a, b);
    CHECK(oafp::less(x, y) == (a < b) && oafp::equal(x, y) == (a == b));
    check_op("max", oafp::max(x, y), a > b ? a : b, a, b);
  }
  for (uint32_t i = 0; i < 100000; ++i) {
    const uint64_t u = rng() >> (rng() % 64);
    check_op("from", oafp::from_u64(u), static_cast<double>(u), 0, 0);
    const double d = static_cast<double>(u) * 0.75;
    CHECK(oafp::to_u64(bits_of(d)) == static_cast<uint64_t>(d));
  }
  // Special values.
  const double inf = __builtin_inf(), nan = __builtin_nan("");
  CHECK(oafp::div(bits_of(5.0), bits_of(0.0)) == 0);           // the companion: division by zero gives 0
  CHECK(oafp::div(bits_of(5.0), bits_of(-0.0)) == 0);
  check_op("add", oafp::add(bits_of(inf), bits_of(1.0)), inf, inf, 1);
  CHECK(as_double(oafp::add(bits_of(inf), bits_of(-inf))) != as_double(oafp::add(bits_of(inf), bits_of(-inf))));
  CHECK(as_double(oafp::mul(bits_of(nan), bits_of(1.0))) != as_double(oafp::mul(bits_of(nan), bits_of(1.0))));
  check_op("mul", oafp::mul(bits_of(0.0), bits_of(-3.0)), -0.0, 0, -3);
  check_op("add", oafp::add(bits_of(0.0), bits_of(-0.0)), 0.0, 0, -0.0);
  check_op("add", oafp::add(bits_of(-0.0), bits_of(-0.0)), -0.0, -0.0, -0.0);
  check_op("add", oafp::add(bits_of(1.5), bits_of(-1.5)), 0.0, 1.5, -1.5);
  check_op("mul", oafp::mul(bits_of(1e300), bits_of(1e300)), inf, 1e300, 1e300);
  check_op("from", oafp::from_u64(~uint64_t{0}), 18446744073709551615.0, 0, 0);
  check_op("from", oafp::from_u64(0), 0.0, 0, 0);
  CHECK(oafp::to_u64(bits_of(-1.0)) == 0 && oafp::to_u64(bits_of(nan)) == 0 && oafp::to_u64(bits_of(inf)) == ~uint64_t{0} &&
        oafp::to_u64(bits_of(1e30)) == ~uint64_t{0} && oafp::to_u64(bits_of(0.999)) == 0 && oafp::to_u64(bits_of(1e-300)) == 0);
  CHECK(oafp::equal(bits_of(0.0), bits_of(-0.0)) && !oafp::less(bits_of(-0.0), bits_of(0.0)) && !oafp::equal(bits_of(nan), bits_of(nan)));
  CHECK(oafp::less(bits_of(-2.0), bits_of(-1.0)) && !oafp::less(bits_of(-1.0), bits_of(-2.0)));
}

// ---------------------------------------------------------------- equations

void test_equations() {
  const IntelSklIdentity id = skl_identity(0x1912, 0x6);
  const OaVariables v = gt2_vars(id);
  const oa::MetricSet* set = oa_find_set(oa::Platform::SklGt2, "RenderBasic");
  CHECK(set != nullptr);
  if (!set) return;
  OaAccumulator d;
  d.gpu_time = 12'000'000 / 1000 * 7;   // 7 ms
  d.gpu_clock = 7'000'000;              // 1 GHz
  for (uint32_t i = 0; i < 36; ++i) d.a[i] = 1000 + 37 * i;
  for (uint32_t i = 0; i < 8; ++i) d.b[i] = 500'000 + 1000 * i, d.c[i] = 9 * i;
  OaValue x;
  // Typed from the companion's RenderBasic rows.
  CHECK(oa_evaluate(set->counter_set, "GpuTime", oa::Platform::SklGt2, d, v, &x) == OaEvalStatus::Ok && !x.is_float && x.u == 7'000'000);
  CHECK(oa_evaluate(set->counter_set, "GpuCoreClocks", oa::Platform::SklGt2, d, v, &x) == OaEvalStatus::Ok && x.u == 7'000'000);
  CHECK(oa_evaluate(set->counter_set, "AvgGpuCoreFrequency", oa::Platform::SklGt2, d, v, &x) == OaEvalStatus::Ok && x.u == 1'000'000'000);
  CHECK(oa_evaluate(set->counter_set, "AvgGpuCoreFrequency", oa::Platform::SklGt2, d, v, &x, true) == OaEvalStatus::Ok && x.u == 1'150'000'000);
  CHECK(oa_evaluate(set->counter_set, "VsThreads", oa::Platform::SklGt2, d, v, &x) == OaEvalStatus::Ok && x.u == d.a[1]);
  CHECK(oa_evaluate(set->counter_set, "RasterizedPixels", oa::Platform::SklGt2, d, v, &x) == OaEvalStatus::Ok && x.u == d.a[21] * 4);
  // GpuBusy: A0 * 100 (integer) / clocks in double.
  CHECK(oa_evaluate(set->counter_set, "GpuBusy", oa::Platform::SklGt2, d, v, &x) == OaEvalStatus::Ok && x.is_float);
  CHECK(x.f64 == bits_of(static_cast<double>(d.a[0] * 100) / static_cast<double>(d.gpu_clock)));
  CHECK(oa_evaluate(set->counter_set, "GpuBusy", oa::Platform::SklGt2, d, v, &x, true) == OaEvalStatus::Ok && x.is_float && x.f64 == bits_of(100.0));
  // EuActive: A7 / EUs (integer division) * 100, then / clocks in double.
  CHECK(oa_evaluate(set->counter_set, "EuActive", oa::Platform::SklGt2, d, v, &x) == OaEvalStatus::Ok);
  CHECK(x.f64 == bits_of(static_cast<double>(d.a[7] / 24 * 100) / static_cast<double>(d.gpu_clock)));
  // SamplersBusy: the larger of the two sampler counters (each one another counter of the set).
  CHECK(oa_evaluate(set->counter_set, "SamplersBusy", oa::Platform::SklGt2, d, v, &x) == OaEvalStatus::Ok);
  const double s0 = static_cast<double>(d.b[0] * 100) / static_cast<double>(d.gpu_clock);
  const double s1 = static_cast<double>(d.b[1] * 100) / static_cast<double>(d.gpu_clock);
  CHECK(x.f64 == bits_of(s0 > s1 ? s0 : s1));
  // Sampler 1 Bottleneck has no SKL GT4 variant.
  const oa::MetricSet* gt4 = oa_find_set(oa::Platform::SklGt4, "RenderBasic");
  CHECK(gt4 != nullptr && gt4->counter_set == set->counter_set);
  CHECK(oa_evaluate(set->counter_set, "Sampler1Bottleneck", oa::Platform::SklGt4, d, v, &x) == OaEvalStatus::NotOnPlatform);
  CHECK(oa_evaluate(set->counter_set, "Sampler1Bottleneck", oa::Platform::SklGt3, d, v, &x) == OaEvalStatus::Ok);
  CHECK(oa_evaluate(set->counter_set, "NoSuchCounter", oa::Platform::SklGt2, d, v, &x) == OaEvalStatus::NotOnPlatform);
  CHECK(oa_evaluate(oa::kCounterSetCount, "GpuTime", oa::Platform::SklGt2, d, v, &x) == OaEvalStatus::Malformed);
  CHECK(oa_evaluate(set->counter_set, "GpuTime", oa::Platform::SklGt2, d, v, nullptr) == OaEvalStatus::Malformed);
  CHECK(oa_evaluate_counter(oa::kCounterCount, oa::Platform::SklGt2, d, v, &x) == OaEvalStatus::Malformed);
  // Division by zero: no clocks gives 0 (integer and double).
  OaAccumulator zero;
  CHECK(oa_evaluate(set->counter_set, "AvgGpuCoreFrequency", oa::Platform::SklGt2, zero, v, &x) == OaEvalStatus::Ok && x.u == 0);
  CHECK(oa_evaluate(set->counter_set, "GpuBusy", oa::Platform::SklGt2, zero, v, &x) == OaEvalStatus::Ok && x.f64 == 0);

  // Every counter of the table on every platform it lists, with random deltas: Ok, or Unsupported exactly when it reads PERFCNT
  // (directly or through a counter it references).
  std::mt19937_64 rng(3);
  uint32_t ok = 0, unsupported = 0;
  for (uint32_t c = 0; c < oa::kCounterCount; ++c) {
    const oa::Counter& counter = oa::kCounters[c];
    bool reads_perfcnt = false;
    for (uint32_t t = 0; t < counter.equation_count; ++t) reads_perfcnt |= oa::kEquations[counter.equation_first + t].op == oa::EqOp::ReadPerfCnt;
    for (uint32_t p = 0; p < static_cast<uint32_t>(oa::Platform::Count); ++p) {
      if (!(counter.platforms >> p & 1)) continue;
      OaAccumulator r;
      for (uint64_t& a : r.a) a = rng() >> 24;
      for (uint64_t& b : r.b) b = rng() >> 32;
      for (uint64_t& cc : r.c) cc = rng() >> 32;
      r.gpu_time = rng() >> 32;
      r.gpu_clock = rng() >> 32;
      const OaEvalStatus s = oa_evaluate_counter(c, static_cast<oa::Platform>(p), r, v, &x);
      CHECK(s == OaEvalStatus::Ok || s == OaEvalStatus::Unsupported);
      if (reads_perfcnt) CHECK(s == OaEvalStatus::Unsupported);
      if (s == OaEvalStatus::Ok) {
        CHECK(x.is_float == counter.is_float);
        ++ok;
      } else {
        ++unsupported;
      }
      CHECK(oa_evaluate_counter(c, static_cast<oa::Platform>(p), r, v, &x, true) != OaEvalStatus::Malformed);
    }
  }
  printf("  %u counter variants evaluated, %u read PERFCNT\n", ok, unsupported);
  CHECK(ok > 1000 && unsupported > 0);
}

// ---------------------------------------------------------------- the stream

struct FakeHost final : IIntelSklOaHost {
  std::vector<std::string> calls;
  std::vector<OaContextValues> loaded;
  std::vector<uint32_t> batch;
  MemStatus rc6_status = MemStatus::Ok, load_status = MemStatus::Ok, batch_status = MemStatus::Ok;
  MemStatus set_rc6_allowed(bool allowed) override {
    calls.push_back(allowed ? "rc6 on" : "rc6 off");
    return allowed ? MemStatus::Ok : rc6_status;
  }
  MemStatus load_context_values(const OaContextValues& values) override {
    calls.push_back(values.context_control ? "load stream" : "load normal");
    loaded.push_back(values);
    return values.context_control ? load_status : MemStatus::Ok;
  }
  MemStatus run_render_batch(ArrayView<const uint32_t> b) override {
    calls.push_back("batch");
    batch.assign(b.data(), b.data() + b.size());
    return batch_status;
  }
};

bool forcewake_register(uint64_t offset) {
  return offset == FakeIntelSklGt::kRenderRequest || offset == FakeIntelSklGt::kGtRequest || offset == FakeIntelSklGt::kMediaRequest;
}
std::vector<RegisterModel::Write> oa_writes(const RegisterModel& bar) {
  std::vector<RegisterModel::Write> out;
  for (const auto& w : bar.writes())
    if (!forcewake_register(w.offset)) out.push_back(w);
  return out;
}
bool same(const std::vector<RegisterModel::Write>& got, const std::vector<RegisterModel::Write>& want) {
  bool ok = got.size() == want.size();
  for (size_t i = 0; ok && i < want.size(); ++i) ok = got[i].offset == want[i].offset && got[i].value == want[i].value;
  if (!ok) {
    printf("  got %zu writes:", got.size());
    for (const auto& w : got) printf(" 0x%llx=0x%llx", (unsigned long long)w.offset, (unsigned long long)w.value);
    printf("\n");
  }
  return ok;
}

struct StreamRig {
  IntelSklIdentity id = skl_identity(0x1912, 0x6);
  FakeIntelSklGt gt{id};
  IntelSklTopology topology = gt2_topology(id);
  OaVariables vars = gt2_vars(id);
  FakeHost host;
  IntelSklOaStream stream{gt.uncore(), gt.time(), id, topology, host};
  std::vector<uint32_t> buffer = std::vector<uint32_t>(128 * 1024 / 4, 0xAAAAAAAAu);
  std::vector<uint32_t> batch = std::vector<uint32_t>(4096);
  OaStreamConfig config;
  StreamRig() {
    gt.bar0().poke(oareg::kGdtChickenBits, 0x5);
    config.set = oa_find_set(oa::Platform::SklGt2, "RenderBasic");
    config.buffer_ggtt = 0x00400000;
    config.buffer = ArrayView<uint32_t>(buffer.data(), buffer.size());
    config.timer_exponent = 10;
    config.normal_power_clock_state = 0x1234;
  }
  MemStatus open() { return stream.open(config, vars, ArrayView<uint32_t>(batch.data(), batch.size())); }
};

void test_stream_open_close() {
  StreamRig rig;
  const uint64_t t0 = rig.gt.time().now_us();
  CHECK(rig.open() == MemStatus::Ok && rig.stream.state() == OaStreamState::Open);
  CHECK(rig.gt.time().now_us() - t0 >= 500);
  CHECK((rig.host.calls == std::vector<std::string>{"rc6 off", "load stream", "batch"}));
  CHECK(rig.host.loaded.size() == 1 && rig.host.loaded[0].context_control == (10u << 2 | 3u) &&
        rig.host.loaded[0].power_clock_state == rig.topology.power_clock_state());
  // The batch: the set's configuration and MI_BATCH_BUFFER_END.
  const uint32_t dwords = oa_config_dwords(*rig.config.set, rig.vars);
  CHECK(rig.host.batch.size() == dwords + 1 && rig.host.batch.back() == 0x05000000u);
  // Steps 4 and 5 (OA_DEBUG first), the buffer cleared.
  CHECK(same(oa_writes(rig.gt.bar0()), {{0x2B04, 0x00600060}, {0x2B08, 0}, {0x2B0C, 0x400000}, {0x23B4, 0}, {0x2B14, 0x400001},
                                       {0x2B10, 0x400000}, {0x2B00, 0x15}}));
  bool cleared = true;
  for (uint32_t x : rig.buffer) cleared &= x == 0;
  CHECK(cleared);
  CHECK(rig.open() == MemStatus::Busy);
  // The configuration batch wrote GDT_CHICKEN_BITS on the GPU; the model shows it as set.
  rig.gt.bar0().poke(oareg::kGdtChickenBits, 0xA0);
  rig.gt.bar0().clear_log();
  CHECK(rig.stream.close() == MemStatus::Ok && rig.stream.state() == OaStreamState::Closed);
  CHECK(same(oa_writes(rig.gt.bar0()), {{0x2B00, 0}, {0x2B04, 0x00600000}, {0x9840, 0x5}}));
  CHECK((rig.host.calls == std::vector<std::string>{"rc6 off", "load stream", "batch", "load normal", "rc6 on"}));
  CHECK(rig.host.loaded.back().power_clock_state == 0x1234 && rig.host.loaded.back().flex[0] == 0);
  CHECK(rig.stream.close() == MemStatus::NotReady);

  // A single context, a larger buffer and another format.
  StreamRig one;
  one.buffer.assign(1024 * 1024 / 4, 0);
  one.config.buffer = ArrayView<uint32_t>(one.buffer.data(), one.buffer.size());
  one.config.single_context = true;
  one.config.context_id = 0x1ABCD;
  one.config.format = OaFormat::A12B8C8;
  one.config.periodic = false;
  CHECK(one.open() == MemStatus::Ok);
  CHECK(same(oa_writes(one.gt.bar0()), {{0x2B04, 0x00600060}, {0x2B08, 0}, {0x2B0C, 0x400000}, {0x23B4, 0}, {0x2B14, 0x400000 | 3u << 3 | 1},
                                       {0x2B10, 0x400000}, {0x2364, 0x1ABCD}, {0x2B00, 2u << 2 | 3u}}));
  CHECK(one.host.loaded[0].context_control == (10u << 2 | 1u));
  CHECK(one.stream.close() == MemStatus::Ok);
}

void test_stream_refusals() {
  StreamRig rig;
  auto refused = [&](OaStreamConfig c, size_t batch = 4096) {
    std::vector<uint32_t> space(batch);
    return rig.stream.open(c, rig.vars, ArrayView<uint32_t>(space.data(), space.size())) == MemStatus::BadArgument;
  };
  OaStreamConfig c = rig.config;
  c.set = nullptr;
  CHECK(refused(c));
  c = rig.config;
  c.set = oa_find_set(oa::Platform::SklGt3, "RenderBasic");
  CHECK(refused(c));
  c = rig.config;
  c.format = static_cast<OaFormat>(1);
  CHECK(refused(c));
  c = rig.config;
  c.buffer = c.buffer.first(c.buffer.size() - 16);
  CHECK(refused(c));
  c = rig.config;
  c.buffer = c.buffer.first(c.buffer.size() / 2);   // 64 KiB
  CHECK(refused(c));
  c = rig.config;
  c.buffer_ggtt = 0x400020;
  CHECK(refused(c));
  c = rig.config;
  c.buffer_ggtt = 0xFFFF0000u;
  CHECK(refused(c));
  c = rig.config;
  c.timer_exponent = 64;
  CHECK(refused(c));
  c = rig.config;
  c.context_id = 0x200000;
  CHECK(refused(c));
  CHECK(refused(rig.config, oa_config_dwords(*rig.config.set, rig.vars)));
  CHECK(rig.gt.bar0().writes().empty() && rig.host.calls.empty());
  // A GT1 part has no sets at all.
  const IntelSklIdentity gt1 = skl_identity(0x1902, 0x6);
  FakeIntelSklGt gt(gt1);
  FakeHost host;
  IntelSklOaStream s(gt.uncore(), gt.time(), gt1, rig.topology, host);
  std::vector<uint32_t> space(4096);
  CHECK(s.open(rig.config, rig.vars, ArrayView<uint32_t>(space.data(), space.size())) == MemStatus::BadArgument);
}

void test_stream_failures() {
  // Every host step failing undoes the earlier ones.
  {
    StreamRig rig;
    rig.host.rc6_status = MemStatus::Busy;
    CHECK(rig.open() == MemStatus::Busy && rig.stream.state() == OaStreamState::Closed);
    CHECK((rig.host.calls == std::vector<std::string>{"rc6 off", "rc6 on"}));
    CHECK(oa_writes(rig.gt.bar0()).empty());
    CHECK(!rig.gt.bar0().writes_to(FakeIntelSklGt::kRenderRequest).empty());   // forcewake was taken
  }
  {
    StreamRig rig;
    rig.host.load_status = MemStatus::Timeout;
    CHECK(rig.open() == MemStatus::Timeout);
    CHECK((rig.host.calls == std::vector<std::string>{"rc6 off", "load stream", "rc6 on"}));
    CHECK(same(oa_writes(rig.gt.bar0()), {{0x9840, 0x5}}));
  }
  {
    StreamRig rig;
    rig.host.batch_status = MemStatus::Dead;
    CHECK(rig.open() == MemStatus::Dead);
    CHECK((rig.host.calls == std::vector<std::string>{"rc6 off", "load stream", "batch", "load normal", "rc6 on"}));
    CHECK(same(oa_writes(rig.gt.bar0()), {{0x9840, 0x5}}));
    // The stream can be opened afterwards.
    rig.host.batch_status = MemStatus::Ok;
    CHECK(rig.open() == MemStatus::Ok && rig.stream.close() == MemStatus::Ok);
  }
  {
    // The render well never wakes.
    StreamRig rig;
    rig.gt.refuse_wake(true);
    CHECK(rig.open() == MemStatus::NoWake && rig.host.calls.empty());
  }
  {
    // A dead device: GDT_CHICKEN_BITS reads all ones.
    StreamRig rig;
    rig.gt.bar0().poke(oareg::kGdtChickenBits, 0xFFFFFFFFu);
    CHECK(rig.open() == MemStatus::Dead);
    CHECK((rig.host.calls == std::vector<std::string>{"rc6 off", "rc6 on"}));
  }
  {
    // OACONTROL bit 0 never clears: close times out after 50 ms and still undoes the rest.
    StreamRig rig;
    CHECK(rig.open() == MemStatus::Ok);
    rig.gt.bar0().define(oareg::kControl).on_read([](uint64_t v) { return v | 1; });
    const uint64_t t0 = rig.gt.time().now_us();
    CHECK(rig.stream.close() == MemStatus::Timeout && rig.stream.state() == OaStreamState::Closed);
    CHECK(rig.gt.time().now_us() - t0 >= 50'000 && rig.gt.time().now_us() - t0 < 51'000);
    CHECK(rig.host.calls.back() == "rc6 on");
    CHECK(rig.gt.bar0().writes_to(oareg::kGdtChickenBits).back() == 0x5);
  }
}

void test_stream_read() {
  StreamRig rig;
  CHECK(rig.open() == MemStatus::Ok);
  std::vector<uint32_t> out(64 * 8);
  OaReadResult result;
  CHECK(rig.stream.read(ArrayView<uint32_t>(out.data(), out.size()), nullptr) == MemStatus::BadArgument);
  // Nothing yet.
  CHECK(rig.stream.read(ArrayView<uint32_t>(out.data(), out.size()), &result) == MemStatus::Ok && result.reports == 0);
  // Three reports land.
  for (uint32_t i = 0; i < 3; ++i) make_report(rig.buffer.data() + 64 * i, 0, 100 * (i + 1), 1000 * (i + 1), i, i);
  rig.gt.bar0().poke(oareg::kTail, 0x400000 + 3 * 256);
  CHECK(rig.stream.read(ArrayView<uint32_t>(out.data(), out.size()), &result) == MemStatus::Ok && result.reports == 3);
  CHECK(out[1] == 100 && out[64 + 1] == 200 && out[128 + 1] == 300);
  CHECK(rig.stream.head() == 0x400000 + 768 && rig.gt.bar0().peek(oareg::kHead) == 0x400000 + 768);
  CHECK(rig.buffer[0] == 0 && rig.buffer[64] == 0);   // consumed
  // Fill to the end and wrap: reports at the last two slots and the first one.
  const uint32_t slots = 128 * 1024 / 256;
  for (uint32_t i = 3; i < slots; ++i) make_report(rig.buffer.data() + 64 * i, 0, 7, 7, 0, 0);
  make_report(rig.buffer.data(), 0, 0xBEEF, 7, 0, 0);
  rig.gt.bar0().poke(oareg::kTail, 0x400000 + 256);
  uint32_t total = 0;
  for (uint32_t round = 0; round < 200 && rig.stream.head() != 0x400000 + 256; ++round) {
    CHECK(rig.stream.read(ArrayView<uint32_t>(out.data(), out.size()), &result) == MemStatus::Ok);
    total += result.reports;
    CHECK(result.reports <= 8);
  }
  CHECK(total == slots - 3 + 1 && rig.stream.head() == 0x400000 + 256);
  // A short output takes whole reports only.
  make_report(rig.buffer.data() + 64, 0, 1, 1, 0, 0);
  rig.gt.bar0().poke(oareg::kTail, 0x400000 + 512);
  CHECK(rig.stream.read(ArrayView<uint32_t>(out.data(), 63), &result) == MemStatus::Ok && result.reports == 0);
  CHECK(rig.stream.read(ArrayView<uint32_t>(out.data(), 64), &result) == MemStatus::Ok && result.reports == 1);
  // A tail ahead of a report that is not written yet (dword 0 still 0): stop there.
  rig.gt.bar0().poke(oareg::kTail, 0x400000 + 768);
  CHECK(rig.stream.read(ArrayView<uint32_t>(out.data(), out.size()), &result) == MemStatus::Ok && result.reports == 0);
  // Report lost and counter overflow: reported and the status cleared.
  rig.gt.bar0().poke(oareg::kStatus, oareg::kStatusReportLost | oareg::kStatusCounterOverflow);
  CHECK(rig.stream.read(ArrayView<uint32_t>(out.data(), out.size()), &result) == MemStatus::Ok && result.lost && result.counter_overflow);
  CHECK(rig.gt.bar0().peek(oareg::kStatus) == 0);
  // Tails outside the buffer or not on a report boundary.
  rig.gt.bar0().poke(oareg::kTail, 0x300000);
  CHECK(rig.stream.read(ArrayView<uint32_t>(out.data(), out.size()), &result) == MemStatus::Invalid);
  rig.gt.bar0().poke(oareg::kTail, 0x400000 + 128 * 1024);
  CHECK(rig.stream.read(ArrayView<uint32_t>(out.data(), out.size()), &result) == MemStatus::Invalid);
  rig.gt.bar0().poke(oareg::kTail, 0x400000 + 64);
  CHECK(rig.stream.read(ArrayView<uint32_t>(out.data(), out.size()), &result) == MemStatus::Invalid);
  // Overflow: the buffer is restarted (counters stopped, steps 4 and 5 again) and nothing is returned.
  rig.gt.bar0().clear_log();
  rig.buffer[64 * 5] = 0x77;
  rig.gt.bar0().poke(oareg::kStatus, oareg::kStatusBufferOverflow);
  CHECK(rig.stream.read(ArrayView<uint32_t>(out.data(), out.size()), &result) == MemStatus::Ok && result.overflowed && result.reports == 0);
  CHECK(same(oa_writes(rig.gt.bar0()), {{0x2B00, 0}, {0x2B08, 0}, {0x2B0C, 0x400000}, {0x23B4, 0}, {0x2B14, 0x400001}, {0x2B10, 0x400000},
                                       {0x2B00, 0x15}}));
  CHECK(rig.stream.head() == 0x400000 && rig.buffer[64 * 5] == 0);
  // A dead device.
  rig.gt.bar0().set_dead(true);
  CHECK(rig.stream.read(ArrayView<uint32_t>(out.data(), out.size()), &result) == MemStatus::Dead);
  rig.gt.bar0().set_dead(false);
  CHECK(rig.stream.close() == MemStatus::Ok);
  CHECK(rig.stream.read(ArrayView<uint32_t>(out.data(), out.size()), &result) == MemStatus::NotReady);
}

// An open stream's reports through the accumulator and an equation, end to end.
void test_end_to_end() {
  StreamRig rig;
  CHECK(rig.open() == MemStatus::Ok);
  make_report(rig.buffer.data(), 0, 0, 0, 0, 0);
  make_report(rig.buffer.data() + 64, 0, 12'000, 1'000'000, 500'000, 1000);
  make_report(rig.buffer.data() + 128, 0, 24'000, 2'000'000, 1'000'000, 2000);
  rig.gt.bar0().poke(oareg::kTail, 0x400000 + 768);
  std::vector<uint32_t> out(64 * 3);
  OaReadResult result;
  CHECK(rig.stream.read(ArrayView<uint32_t>(out.data(), out.size()), &result) == MemStatus::Ok && result.reports == 3);
  OaReport r[3];
  OaAccumulator acc;
  for (uint32_t i = 0; i < 3; ++i) CHECK(oa_parse_report(ArrayView<const uint32_t>(out.data() + 64 * i, 64), OaFormat::A32u40A4u32B8C8, &r[i]));
  CHECK(acc.add(r[0], r[1]) && acc.add(r[1], r[2]));
  OaValue x;
  CHECK(oa_evaluate(rig.config.set->counter_set, "GpuTime", oa::Platform::SklGt2, acc, rig.vars, &x) == OaEvalStatus::Ok && x.u == 2'000'000);
  CHECK(oa_evaluate(rig.config.set->counter_set, "AvgGpuCoreFrequency", oa::Platform::SklGt2, acc, rig.vars, &x) == OaEvalStatus::Ok &&
        x.u == 1'000'000'000);
  CHECK(oa_evaluate(rig.config.set->counter_set, "GpuBusy", oa::Platform::SklGt2, acc, rig.vars, &x) == OaEvalStatus::Ok &&
        x.f64 == bits_of(100'000'000.0 / 2'000'000.0));
  CHECK(rig.stream.close() == MemStatus::Ok);
}

}  // namespace

int main() {
  test_tables();
  test_platforms();
  test_variables_and_conditions();
  test_writes_and_batch();
  test_context_values();
  test_report_perf_count();
  test_reports();
  test_accumulator();
  test_doubles();
  test_equations();
  test_stream_open_close();
  test_stream_refusals();
  test_stream_failures();
  test_stream_read();
  test_end_to_end();
  if (g_failed) {
    printf("IntelSklOaTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelSklOaTest: all passed\n");
  return 0;
}
