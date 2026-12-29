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

// The OA unit of docs/Hardware/Intel/Gen8Broadwell.md 17.1 and the metric sets of Gen8Broadwell.OaMetrics.md: the generated tables
// against the companion's own numbers and examples, the writes of a set for different slice and subslice masks, the LRI batch and the
// context-image slots, the report decode of every format (with truncated reports and every bit of a report flipped), differences
// modulo 2^40 and 2^32, and the MMIO half on the GT register model: the start sequence of step 5 in its order, reading with reports not
// yet written, a wrap, a short output buffer, an overflow, a lost report, a bad tail, a dead device, and disabling with its 50 ms wait.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeIntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8ContextImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Oa.hpp"

using namespace hardware::intel_gen8;
namespace intel_mem = hardware::intel_mem;
using drivertest::IntelGen8Rig;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t total_writes(Gen8Platform platform) {
  uint32_t n = 0;
  for (uint32_t i = 0; i < gen8_oa_set_count(platform); ++i) {
    const oa::MetricSet* set = gen8_oa_set(platform, i);
    n += set->oa_count + set->flex_count;
    for (uint32_t g = 0; g < set->noa_count; ++g) n += oa::kNoaGroups[set->noa_first + g].count;
  }
  return n;
}

uint32_t total_counters(Gen8Platform platform) {
  uint32_t n = 0;
  for (uint32_t i = 0; i < gen8_oa_set_count(platform); ++i) n += gen8_oa_set(platform, i)->counter_count;
  return n;
}

void test_tables() {
  // The companion's summary table.
  CHECK(gen8_oa_set_count(Gen8Platform::Broadwell) == 24 && gen8_oa_set_count(Gen8Platform::Cherryview) == 14);
  CHECK(total_counters(Gen8Platform::Broadwell) == 863 && total_counters(Gen8Platform::Cherryview) == 577);
  CHECK(total_writes(Gen8Platform::Broadwell) == 3525 && total_writes(Gen8Platform::Cherryview) == 1651);
  CHECK(gen8_oa_set(Gen8Platform::Broadwell, 24) == nullptr && gen8_oa_set(Gen8Platform::Cherryview, 14) == nullptr);

  const oa::MetricSet* basic = gen8_oa_find_set(Gen8Platform::Broadwell, "RenderBasic");
  CHECK(basic != nullptr && !basic->cherryview && StringView(basic->name) == "Render Metrics Basic set");
  CHECK(gen8_oa_find_set(Gen8Platform::Broadwell, "b541bd57-0e0f-4154-b4c0-5858010a2bf7") == basic);
  const oa::MetricSet* chv = gen8_oa_find_set(Gen8Platform::Cherryview, "RenderBasic");
  CHECK(chv != nullptr && chv != basic && chv->cherryview && StringView(chv->guid) == "9d8a3af5-c02c-4a4a-b947-f1672469e0fb");
  CHECK(gen8_oa_find_set(Gen8Platform::Cherryview, "MemoryReads") == nullptr);   // a Broadwell-only set
  CHECK(gen8_oa_find_set(Gen8Platform::Broadwell, "") == nullptr && gen8_oa_find_set(Gen8Platform::Broadwell, "Render") == nullptr);
  if (!basic) return;

  // Counters: the first, a conditional one, the PERFCNT ones being query-mode only.
  ArrayView<const oa::Counter> counters = gen8_oa_counters(*basic);
  CHECK(counters.size() == basic->counter_count && counters.size() > 40);
  CHECK(StringView(counters[0].symbol) == "GpuTime" && StringView(counters[0].units) == "ns");
  CHECK(StringView(counters[0].equation) == "GPU_TIME 0 READ 1000000000 UMUL $GpuTimestampFrequency UDIV");
  bool sampler0 = false;
  for (const oa::Counter& c : counters) {
    if (StringView(c.symbol) != "Sampler0Busy") continue;
    sampler0 = c.condition == oa::Condition::SubsliceMask && c.mask == 0x09;
  }
  CHECK(sampler0);
  uint32_t query = 0;
  for (const oa::Counter& c : ArrayView<const oa::Counter>(oa::kCounters)) query += c.condition == oa::Condition::QueryMode;
  CHECK(query == 20);

  // 17.1's examples: Render Basic writes 0x00005004 to EU_PERF_CNT_CTL0; Compute L3 Cache gives A13 event 0, fine filter 1.
  uint32_t flex[7];
  gen8_oa_flex_values(*basic, flex);
  const uint32_t expected[7] = {0x00005004, 0x00010003, 0x00012011, 0x00015014, 0x00051050, 0x00053052, 0x00055054};
  CHECK(memcmp(flex, expected, sizeof(flex)) == 0);
  const oa::MetricSet* l3 = gen8_oa_find_set(Gen8Platform::Broadwell, "ComputeL3Cache");
  CHECK(l3 != nullptr);
  if (l3) {
    gen8_oa_flex_values(*l3, flex);
    CHECK((flex[3] & 0xfff) == 0x100);   // CTL3 bits 11:0 feed A13: event 0, coarse 0, fine 1
  }
  // Every FLEX value keeps bits 31:24 clear (17.1 field table).
  for (uint32_t i = 0; i < oa::kSetCount; ++i) {
    const oa::MetricSet& set = oa::kSets[i];
    for (uint32_t k = 0; k < set.flex_count; ++k) CHECK((oa::kWrites[set.flex_first + k].value >> 24) == 0);
  }
}

void test_set_writes() {
  const oa::MetricSet* basic = gen8_oa_find_set(Gen8Platform::Broadwell, "RenderBasic");
  if (!basic) return;
  std::vector<oa::RegisterWrite> out(400);
  uint32_t count = 0;
  // Slice 0 only: the first NOA group (107), the OA group (5), the FLEX group (7).
  Gen8OaMasks masks{1, 0x7};
  CHECK(gen8_oa_set_writes(*basic, masks, ArrayView<oa::RegisterWrite>(out.data(), out.size()), &count) == MemStatus::Ok);
  CHECK(count == 119);
  CHECK(out[0].address == 0x9840 && out[0].value == 0xa0 && out[1].address == 0x9888 && out[1].value == 0x143f000f);
  CHECK(out[106].address == 0x9840 && out[106].value == 0x80);
  CHECK(out[107].address == 0x2710 && out[107].value == 0 && out[108].value == 0x00800000);
  CHECK(out[112].address == 0xe458 && out[112].value == 0x00005004 && out[118].address == 0xe65c);
  // Slice 1 only: the second group (112 writes; its second write differs from the first group's).
  masks = Gen8OaMasks{2, 0x38};
  CHECK(gen8_oa_set_writes(*basic, masks, ArrayView<oa::RegisterWrite>(out.data(), out.size()), &count) == MemStatus::Ok);
  CHECK(count == 124 && out[2].address == 0x9888 && out[2].value == 0x14bf000f);
  // Both slices: priority 0 then priority 1.
  masks = Gen8OaMasks{3, 0x3f};
  CHECK(gen8_oa_set_writes(*basic, masks, ArrayView<oa::RegisterWrite>(out.data(), out.size()), &count) == MemStatus::Ok);
  CHECK(count == 231 && out[107].address == 0x9840 && out[107].value == 0xa0 && out[109].value == 0x14bf000f);
  // A short output: NoSpace, the count needed, nothing written.
  std::vector<oa::RegisterWrite> small(10, oa::RegisterWrite{0x1234, 0x5678});
  CHECK(gen8_oa_set_writes(*basic, masks, ArrayView<oa::RegisterWrite>(small.data(), small.size()), &count) == MemStatus::NoSpace);
  CHECK(count == 231 && small[0].address == 0x1234);
  CHECK(gen8_oa_set_writes(*basic, masks, ArrayView<oa::RegisterWrite>(), nullptr) == MemStatus::BadArgument);
  // Masks from a topology: subslices numbered with 3 bits per slice.
  Gen8Topology t;
  t.slice_mask = 0x3;
  t.subslice_mask[0] = 0x5;
  t.subslice_mask[1] = 0x3;
  const Gen8OaMasks m = gen8_oa_masks(t);
  CHECK(m.slices == 3 && m.subslices == (0x5u | (0x3u << 3)));
  CHECK(gen8_oa_condition_holds(oa::Condition::SubsliceMask, 0x09, m) && !gen8_oa_condition_holds(oa::Condition::SubsliceMask, 0x02, m));
  CHECK(!gen8_oa_condition_holds(oa::Condition::QueryMode, 0, m) && gen8_oa_condition_holds(oa::Condition::QueryMode, 0, m, true));

  // The LRI batch: 231 writes in two commands of 120 and 111 registers.
  std::vector<uint32_t> batch(600, 0xdeadbeef);
  intel_mem::IntelMemCommandWriter w(ArrayView<uint32_t>(batch.data(), batch.size()));
  CHECK(gen8_oa_emit_writes(w, ArrayView<const oa::RegisterWrite>(out.data(), 231)) == MemStatus::Ok);
  CHECK(w.count() == 1 + 240 + 1 + 222);
  CHECK(batch[0] == (0x11000000u | 239) && batch[1] == 0x9840 && batch[2] == 0xa0);
  CHECK(batch[241] == (0x11000000u | 221) && batch[242] == out[120].address && batch[243] == out[120].value);
  std::vector<uint32_t> tiny(100);
  intel_mem::IntelMemCommandWriter t2(ArrayView<uint32_t>(tiny.data(), tiny.size()));
  CHECK(gen8_oa_emit_writes(t2, ArrayView<const oa::RegisterWrite>(out.data(), 231)) == MemStatus::NoSpace);

  // The per-context registers.
  uint32_t flex[7];
  gen8_oa_flex_values(*basic, flex);
  std::vector<uint32_t> ctx(17);
  intel_mem::IntelMemCommandWriter w3(ArrayView<uint32_t>(ctx.data(), ctx.size()));
  CHECK(gen8_oa_emit_context_registers(w3, gen8_oa_context_control(16, true), flex) == MemStatus::Ok);
  CHECK(ctx[0] == (0x11000000u | 15) && ctx[1] == 0x2360 && ctx[2] == ((16u << 2) | 3u));
  CHECK(ctx[3] == 0xe458 && ctx[4] == 0x00005004 && ctx[15] == 0xe65c && ctx[16] == 0x00055054);
  intel_mem::IntelMemCommandWriter w4(ArrayView<uint32_t>(ctx.data(), 16));
  CHECK(gen8_oa_emit_context_registers(w4, 1, flex) == MemStatus::NoSpace);
}

void test_context_image() {
  uint32_t flex[7] = {1, 2, 3, 4, 5, 6, 7};
  std::vector<uint32_t> page(1024, 0);
  page[0x120] = 0x2360;
  for (uint32_t i = 0; i < 7; ++i) page[0x2ce + 2 * i] = oa_reg::kEuPerfCntCtl[i];
  ArrayView<uint32_t> view(page.data(), page.size());
  CHECK(gen8_oa_write_context_image(view, 0x43, flex) == MemStatus::Ok);
  CHECK(page[0x121] == 0x43);
  for (uint32_t i = 0; i < 7; ++i) CHECK(page[0x2cf + 2 * i] == i + 1);
  // A register found elsewhere in the page (a default image that moved it).
  page[0x2ce + 6] = 0;
  page[0x300] = oa_reg::kEuPerfCntCtl[3];
  CHECK(gen8_oa_write_context_image(view, 0x43, flex) == MemStatus::Ok && page[0x301] == 4);
  // Absent: Invalid.
  page[0x300] = 0;
  CHECK(gen8_oa_write_context_image(view, 0x43, flex) == MemStatus::Invalid);
  CHECK(gen8_oa_context_control(0, false) == 1 && gen8_oa_context_control(31, true) == ((31u << 2) | 3u));
  CHECK(gen8_oa_period_ns(0) == 160 && gen8_oa_period_ns(16) == 10485760 && gen8_oa_period_ns(32) == 0);
}

void put(std::vector<uint8_t>& r, uint32_t dword, uint32_t value) { memcpy(&r[4 * dword], &value, 4); }

void test_decode() {
  CHECK(gen8_oa_report_bytes(Gen8OaFormat::A12) == 64 && gen8_oa_report_bytes(Gen8OaFormat::A12B8C8) == 128);
  CHECK(gen8_oa_report_bytes(Gen8OaFormat::A32u40A4u32B8C8) == 256 && gen8_oa_report_bytes(Gen8OaFormat::C4B8) == 64);
  CHECK(gen8_oa_report_bytes(static_cast<Gen8OaFormat>(3)) == 0);

  std::vector<uint8_t> r(256);
  for (uint32_t i = 0; i < 64; ++i) put(r, i, 0x1000 + i);
  put(r, 0, kOaIdContextValid | kOaIdReasonTimer | kOaIdTimerEnabled);
  for (uint32_t n = 0; n < 32; ++n) r[160 + n] = static_cast<uint8_t>(0x80 + n);
  Gen8OaReport d;
  CHECK(gen8_oa_decode(Gen8OaFormat::A32u40A4u32B8C8, ConstByteView(r.data(), r.size()), &d));
  CHECK(d.reason() == kOaIdReasonTimer && (d.id & kOaIdContextValid) != 0);
  CHECK(d.timestamp == 0x1001 && d.context_id == 0x1002 && d.gpu_ticks == 0x1003);
  CHECK(d.a[0] == (0x1004ull | (0x80ull << 32)) && d.a[31] == (0x1023ull | (0x9full << 32)));
  CHECK(d.a[32] == 0x1024 && d.a[35] == 0x1027 && d.b[0] == 0x1030 && d.b[7] == 0x1037 && d.c[0] == 0x1038 && d.c[7] == 0x103f);
  CHECK(d.a_present == 0xfffffffffull && d.a_wide == 0xffffffffull && d.b_present && d.c_present);
  // Every bit flipped changes exactly the field it belongs to (dwords 40..47 are the A high bytes), so the decode reads each byte once.
  for (uint32_t bit = 0; bit < 256 * 8; ++bit) {
    std::vector<uint8_t> f = r;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    Gen8OaReport g;
    CHECK(gen8_oa_decode(Gen8OaFormat::A32u40A4u32B8C8, ConstByteView(f.data(), f.size()), &g));
    uint32_t changed = (g.id != d.id) + (g.timestamp != d.timestamp) + (g.context_id != d.context_id) + (g.gpu_ticks != d.gpu_ticks);
    for (uint32_t n = 0; n < kOaACounters; ++n) changed += g.a[n] != d.a[n];
    for (uint32_t n = 0; n < 8; ++n) changed += (g.b[n] != d.b[n]) + (g.c[n] != d.c[n]);
    CHECK(changed == 1);
  }
  // Truncated: one byte short of each format.
  CHECK(!gen8_oa_decode(Gen8OaFormat::A32u40A4u32B8C8, ConstByteView(r.data(), 255), &d));
  CHECK(!gen8_oa_decode(Gen8OaFormat::A12B8C8, ConstByteView(r.data(), 127), &d));
  CHECK(!gen8_oa_decode(Gen8OaFormat::A12, ConstByteView(r.data(), 63), &d));
  CHECK(!gen8_oa_decode(Gen8OaFormat::C4B8, ConstByteView(), &d));
  CHECK(!gen8_oa_decode(static_cast<Gen8OaFormat>(1), ConstByteView(r.data(), r.size()), &d));
  CHECK(!gen8_oa_decode(Gen8OaFormat::A12, ConstByteView(r.data(), r.size()), nullptr));
  // The small formats.
  Gen8OaReport a12;
  CHECK(gen8_oa_decode(Gen8OaFormat::A12, ConstByteView(r.data(), 64), &a12));
  CHECK(a12.a[7] == 0x1004 && a12.a[18] == 0x100f && a12.a_present == (0xfffull << 7) && a12.a_wide == 0 && !a12.b_present);
  Gen8OaReport abc;
  CHECK(gen8_oa_decode(Gen8OaFormat::A12B8C8, ConstByteView(r.data(), 128), &abc));
  CHECK(abc.b[0] == 0x1010 && abc.c[7] == 0x101f && abc.b_present && abc.c_present);
  Gen8OaReport cb;
  CHECK(gen8_oa_decode(Gen8OaFormat::C4B8, ConstByteView(r.data(), 64), &cb));
  CHECK(cb.c[0] == 0x1004 && cb.c[3] == 0x1007 && cb.c[4] == 0 && cb.b[0] == 0x1008 && cb.b[7] == 0x100f && cb.a_present == 0);

  // Differences: 40-bit wrap, 32-bit wrap.
  Gen8OaReport start = d, end = d, diff;
  start.a[0] = (1ull << 40) - 10;
  end.a[0] = 5;
  start.a[33] = 0xfffffff0u;
  end.a[33] = 0x10;
  start.b[2] = 0xffffffffu;
  end.b[2] = 1;
  start.timestamp = 0xfffffffeu;
  end.timestamp = 2;
  CHECK(gen8_oa_difference(start, end, &diff));
  CHECK(diff.a[0] == 15 && diff.a[33] == 0x20 && diff.b[2] == 2 && diff.timestamp == 4 && diff.a[5] == 0);
  CHECK(!gen8_oa_difference(a12, d, &diff) && !gen8_oa_difference(d, d, nullptr));
}

// ---------------------------------------------------------------- the MMIO half

struct OaRig {
  explicit OaRig(uint64_t bytes = 128 * 1024) : rig(0x1616), unit(rig.uncore, rig.time), memory(bytes, 0xff) {
    buffer.ggtt = 0x00400000;
    buffer.cpu = ByteView(memory.data(), memory.size());
  }
  // A report the "GPU" wrote at `offset`: ID, timestamp, then a marker.
  void report(uint32_t offset, uint32_t marker, uint32_t bytes = 256) {
    for (uint32_t i = 0; i < bytes; i += 4) {
      const uint32_t v = i == 0 ? (kOaIdReasonTimer | kOaIdTimerEnabled) : i == 4 ? marker : marker + i;
      memcpy(&memory[offset + i], &v, 4);
    }
  }
  uint32_t reg(uint32_t offset) { return static_cast<uint32_t>(rig.gt.regs.read(offset, 4)); }

  IntelGen8Rig rig;
  IntelGen8OaUnit unit;
  std::vector<uint8_t> memory;
  Gen8OaBufferPlacement buffer;
};

void test_unit_start() {
  OaRig o;
  CHECK(o.rig.fw.reset() == intel_mem::ForcewakeStatus::Ok);
  const size_t from = o.rig.gt.regs.writes().size();
  CHECK(o.unit.start(o.buffer, Gen8OaFormat::A32u40A4u32B8C8) == MemStatus::Ok && o.unit.running());
  // Step 5's order, then step 6 (forcewake writes may lie between; only the OA registers are compared).
  std::vector<std::pair<uint64_t, uint64_t>> oa;
  const auto all = o.rig.gt.regs.writes();
  for (size_t i = from; i < all.size(); ++i)
    if ((all[i].offset >= 0x2b00 && all[i].offset <= 0x2b14) || all[i].offset == 0x23b4) oa.push_back({all[i].offset, all[i].value});
  const std::vector<std::pair<uint64_t, uint64_t>> expected = {
      {0x2b08, 0}, {0x2b0c, 0x00400000}, {0x23b4, 0}, {0x2b14, 0x00400000 | (0u << 3) | 1u}, {0x2b10, 0x00400000}, {0x2b00, (5u << 2) | 1u}};
  CHECK(oa == expected);
  bool cleared = true;
  for (uint8_t b : o.memory) cleared &= b == 0;
  CHECK(cleared);
  CHECK(o.unit.start(o.buffer, Gen8OaFormat::A12) == MemStatus::Busy);

  // Size codes and refusals.
  uint32_t code = 0;
  CHECK(gen8_oa_size_code(16ull << 20, &code) && code == 7 && gen8_oa_size_code(256 * 1024, &code) && code == 1);
  CHECK(!gen8_oa_size_code(64 * 1024, &code) && !gen8_oa_size_code(32ull << 20, &code) && !gen8_oa_size_code(3 * 128 * 1024, &code));
  OaRig bad(192 * 1024);
  CHECK(bad.unit.start(bad.buffer, Gen8OaFormat::A12) == MemStatus::BadArgument);
  OaRig unaligned;
  unaligned.buffer.ggtt = 0x00410000;   // not a multiple of 128 KiB
  CHECK(unaligned.unit.start(unaligned.buffer, Gen8OaFormat::A12) == MemStatus::BadArgument);
  OaRig high;
  high.buffer.ggtt = 0x100000000ull;    // OABUFFER_UDW stays 0: below 4 GiB only
  CHECK(high.unit.start(high.buffer, Gen8OaFormat::A12) == MemStatus::BadArgument);
  OaRig format;
  CHECK(format.unit.start(format.buffer, static_cast<Gen8OaFormat>(4)) == MemStatus::BadArgument && !format.unit.running());
  Gen8OaReadResult result;
  CHECK(format.unit.read(ByteView(), &result) == MemStatus::NotReady && format.unit.stop() == MemStatus::Ok);
}

void test_unit_read() {
  OaRig o;
  CHECK(o.unit.start(o.buffer, Gen8OaFormat::A32u40A4u32B8C8) == MemStatus::Ok);
  // Three reports in memory, the tail one report further (written by the hardware's pointer before the data).
  o.report(0, 100);
  o.report(256, 200);
  o.report(512, 300);
  o.rig.gt.regs.poke(oa_reg::kOaTailPtr, 0x00400000 + 4 * 256);
  std::vector<uint8_t> out(4096);
  Gen8OaReadResult r;
  CHECK(o.unit.read(ByteView(out.data(), out.size()), &r) == MemStatus::Ok);
  CHECK(r.reports == 3 && r.bytes == 768 && !r.report_lost && !r.overflow_restarted);
  uint32_t v = 0;
  memcpy(&v, &out[4], 4);
  CHECK(v == 100);
  memcpy(&v, &out[512 + 4], 4);
  CHECK(v == 300);
  CHECK(o.reg(oa_reg::kOaHeadPtr) == 0x00400000 + 768 && o.unit.head() == 768);
  // The consumed reports' ID and timestamp are zero again; the rest is untouched.
  memcpy(&v, &o.memory[256], 4);
  CHECK(v == 0);
  memcpy(&v, &o.memory[256 + 4], 4);
  CHECK(v == 0);
  memcpy(&v, &o.memory[256 + 8], 4);
  CHECK(v == 208);
  // Nothing new: nothing read, the head not written again.
  const size_t writes = o.rig.gt.regs.writes().size();
  CHECK(o.unit.read(ByteView(out.data(), out.size()), &r) == MemStatus::Ok && r.reports == 0);
  CHECK(o.rig.gt.regs.writes().size() == writes);

  // A wrap: the head near the end, two reports across the end of the buffer.
  OaRig w;
  CHECK(w.unit.start(w.buffer, Gen8OaFormat::A32u40A4u32B8C8) == MemStatus::Ok);
  const uint32_t size = 128 * 1024;
  for (uint32_t off = 0; off < size - 256; off += 256) w.report(off, off);
  w.rig.gt.regs.poke(oa_reg::kOaTailPtr, 0x00400000 + size - 256);
  std::vector<uint8_t> big(size);
  CHECK(w.unit.read(ByteView(big.data(), big.size()), &r) == MemStatus::Ok && r.reports == size / 256 - 1);
  w.report(size - 256, 7000);
  w.report(0, 8000);
  w.rig.gt.regs.poke(oa_reg::kOaTailPtr, 0x00400000 + 256);
  CHECK(w.unit.read(ByteView(big.data(), big.size()), &r) == MemStatus::Ok && r.reports == 2);
  memcpy(&v, &big[4], 4);
  CHECK(v == 7000);
  memcpy(&v, &big[256 + 4], 4);
  CHECK(v == 8000);
  CHECK(w.reg(oa_reg::kOaHeadPtr) == 0x00400000 + 256);

  // A short output buffer: one report at a time.
  OaRig s;
  CHECK(s.unit.start(s.buffer, Gen8OaFormat::A12) == MemStatus::Ok);
  s.report(0, 1, 64);
  s.report(64, 2, 64);
  s.rig.gt.regs.poke(oa_reg::kOaTailPtr, 0x00400000 + 128);
  std::vector<uint8_t> one(100);
  CHECK(s.unit.read(ByteView(one.data(), one.size()), &r) == MemStatus::Ok && r.reports == 1 && r.bytes == 64);
  CHECK(s.unit.read(ByteView(one.data(), one.size()), &r) == MemStatus::Ok && r.reports == 1);
  memcpy(&v, &one[4], 4);
  CHECK(v == 2);

  // Report lost: OASTATUS rewritten with bits 0 and 2 cleared and both wrap bits set.
  s.rig.gt.regs.poke(oa_reg::kOaStatus, oa_reg::kStatusReportLost | oa_reg::kStatusCounterOverflow | oa_reg::kStatusOverrun);
  CHECK(s.unit.read(ByteView(one.data(), one.size()), &r) == MemStatus::Ok && r.report_lost);
  CHECK(s.reg(oa_reg::kOaStatus) == (oa_reg::kStatusOverrun | oa_reg::kStatusHeadWrap | oa_reg::kStatusTailWrap));

  // Overflow: the buffer starts again (step 5's writes, the memory cleared, the head at the start).
  s.rig.gt.regs.poke(oa_reg::kOaStatus, oa_reg::kStatusBufferOverflow);
  s.report(128, 3, 64);
  CHECK(s.unit.read(ByteView(one.data(), one.size()), &r) == MemStatus::Ok && r.overflow_restarted && r.reports == 0);
  CHECK(s.reg(oa_reg::kOaStatus) == 0 && s.reg(oa_reg::kOaHeadPtr) == 0x00400000 && s.reg(oa_reg::kOaTailPtr) == 0x00400000);
  CHECK(s.unit.head() == 0 && s.memory[128 + 4] == 0);

  // A tail outside the buffer; a dead device.
  s.rig.gt.regs.poke(oa_reg::kOaTailPtr, 0x00400000 + 128 * 1024);
  CHECK(s.unit.read(ByteView(one.data(), one.size()), &r) == MemStatus::Invalid);
  s.rig.gt.regs.poke(oa_reg::kOaTailPtr, 0x00300000);
  CHECK(s.unit.read(ByteView(one.data(), one.size()), &r) == MemStatus::Invalid);
  s.rig.gt.regs.poke(oa_reg::kOaTailPtr, 0xffffffffu);
  CHECK(s.unit.read(ByteView(one.data(), one.size()), &r) == MemStatus::Dead);
  CHECK(s.unit.read(ByteView(one.data(), one.size()), nullptr) == MemStatus::BadArgument);
}

void test_unit_stop() {
  // The model's OACONTROL is plain storage: the write of 0 reads back 0 at once.
  OaRig o;
  CHECK(o.unit.start(o.buffer, Gen8OaFormat::A12) == MemStatus::Ok);
  o.rig.gt.regs.poke(oa_reg::kGdtChickenBits, 0xa0);
  CHECK(o.unit.stop() == MemStatus::Ok && !o.unit.running() && o.reg(oa_reg::kOaControl) == 0);
  CHECK(o.unit.disable_noa() == MemStatus::Ok && o.reg(oa_reg::kGdtChickenBits) == 0x20);
  CHECK(o.unit.stop() == MemStatus::Ok);   // not running: nothing
  // A unit that never confirms: Timeout after 50 ms of the driver's time.
  OaRig stuck;
  CHECK(stuck.unit.start(stuck.buffer, Gen8OaFormat::A12) == MemStatus::Ok);
  stuck.rig.gt.regs.define(oa_reg::kOaControl).on_read([](uint64_t) -> uint64_t { return 1; });
  const uint64_t t0 = stuck.rig.time.now_us();
  CHECK(stuck.unit.stop() == MemStatus::Timeout && !stuck.unit.running());
  CHECK(stuck.rig.time.now_us() - t0 >= IntelGen8OaUnit::kDisableTimeoutUs);
  // A dead device.
  OaRig dead;
  CHECK(dead.unit.start(dead.buffer, Gen8OaFormat::A12) == MemStatus::Ok);
  dead.rig.gt.regs.define(oa_reg::kOaControl).on_read([](uint64_t) -> uint64_t { return 0xffffffffu; });
  CHECK(dead.unit.stop() == MemStatus::Dead);
  dead.rig.gt.regs.define(oa_reg::kGdtChickenBits).on_read([](uint64_t) -> uint64_t { return 0xffffffffu; });
  CHECK(dead.unit.disable_noa() == MemStatus::Dead);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_tables();
  test_set_writes();
  test_context_image();
  test_decode();
  test_unit_start();
  test_unit_read();
  test_unit_stop();
  if (g_failed) {
    printf("IntelGen8OaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8OaTest: all passed\n");
  return 0;
}
