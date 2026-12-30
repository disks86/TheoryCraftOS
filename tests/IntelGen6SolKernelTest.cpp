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

// The Sandy Bridge stream-output geometry kernel (IntelGen6SolKernel; Gen6SandyBridge.md 11.8), run thread by thread on the geometry
// thread model of FakeIntelGen6Gs.hpp: the captured components at the destination indices (the position's y negated, missing outputs
// zero), the room check against the maximum index at its exact edge, the TRISTRIP_REVERSE orders for both provoking conventions,
// points, lines and triangles, a pass-through without entries, vertices longer than one URB write, decomposed polygons' edge bits, the
// surface bounds check, the commit and its wait, and every request the generator refuses.
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>
#include "FakeIntelGen6Batch.hpp"
#include "FakeIntelGen6Gs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuCompaction.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6SolKernel.hpp"
#include "DmaArena.hpp"

using namespace hardware::intel_gen6;
using namespace gen6_batch_test;
namespace eu = hardware::intel_eu;
using fake_gen6_gs::GsPayload;
using fake_gen6_gs::GsThread;
using fake_gen6_gs::SvbSurface;

namespace {

drivertest::DmaArena g_allocator{16ull << 20};

// The kernel's 8-byte units decoded again (compacted instructions expanded).
bool decode(const List<uint64_t>& code, std::vector<fake_intel_eu_shader::Placed>& out) {
  const eu::DeviceTraits traits = eu::default_device_traits(eu::Generation::Gen6);
  uint32_t at = 0;
  while (at < code.count()) {
    fake_intel_eu_shader::Placed p;
    p.offset = at * 8u;
    eu::Word128 w;
    if ((code[at] >> 29) & 1u) {
      if (eu::expand(traits, code[at], w) != eu::ExpandStatus::Ok) return false;
      p.size = 8;
      at += 1;
    } else {
      if (at + 1 >= code.count()) return false;
      w.qw[0] = code[at];
      w.qw[1] = code[at + 1];
      p.size = 16;
      at += 2;
    }
    if (eu::decode(traits, w, p.inst) != eu::DecodeStatus::Ok) return false;
    out.push_back(p);
  }
  return true;
}

// Buffer surfaces at made-up addresses, the memory a map of dwords.
class Targets final : public fake_gen6_gs::SvbTargets {
 public:
  std::vector<SvbSurface> surfaces;
  std::map<uint64_t, uint32_t> memory;   // by byte address
  bool surface(uint32_t binding, SvbSurface* out) override {
    if (binding >= surfaces.size()) return false;
    *out = surfaces[binding];
    return true;
  }
  bool write(uint64_t address, const void* data, uint32_t bytes) override {
    const uint8_t* b = static_cast<const uint8_t*>(data);
    for (uint32_t i = 0; i + 4 <= bytes; i += 4) {
      uint32_t v;
      memcpy(&v, b + i, 4);
      memory[address + i] = v;
    }
    return true;
  }
  bool has(uint64_t address) const { return memory.count(address) != 0; }
  uint32_t at(uint64_t address) const {
    auto it = memory.find(address);
    return it == memory.end() ? 0xDEADBEEFu : it->second;
  }
};

uint32_t bits(float f) { return __builtin_bit_cast(uint32_t, f); }

// Vertex v's VUE of `slots` slots: slot s component c = 1000 v + 10 s + c (as floats).
std::vector<uint32_t> vue(uint32_t v, uint32_t slots) {
  std::vector<uint32_t> d(slots * 4u);
  for (uint32_t s = 0; s < slots; ++s)
    for (uint32_t c = 0; c < 4; ++c) d[s * 4u + c] = bits(float(1000 * v + 10 * s + c));
  return d;
}

struct Run {
  GsThread thread;
  Targets targets;
  SolKernelFacts facts;
  bool ok = false;
};

// Builds the kernel for `r` and runs one thread of it.
bool run(const SolKernelRequest& r, uint32_t r0_dw2, uint32_t svbi0, uint32_t max_index, Run& out) {
  List<uint64_t> code(g_allocator);
  if (build_sol_kernel(g_allocator, r, code, &out.facts) != SolKernelStatus::Ok) {
    printf("  build failed\n");
    return false;
  }
  std::vector<fake_intel_eu_shader::Placed> program;
  if (!decode(code, program)) {
    printf("  decode failed\n");
    return false;
  }
  GsPayload p;
  p.r0_dw2 = r0_dw2;
  p.svbi_enabled = true;
  p.svbi[0] = svbi0;
  p.max_index = max_index;
  p.grf_start = out.facts.grf_start;
  p.read_length = out.facts.urb_read_length;
  for (uint32_t v = 0; v < r.vertices; ++v) p.vertices.push_back(vue(v, r.vue_slots));
  out.ok = out.thread.run(program, p, out.targets);
  if (!out.ok) printf("  thread: %s\n", out.thread.error.c_str());
  return out.ok;
}

// The output vertices are the inputs unchanged, with the start / end bits and the topology in DW2.
void check_outputs(const Run& run, uint32_t vertices, uint32_t slots, uint32_t topology, const uint32_t* flags, const uint32_t* source) {
  CHECK(run.thread.outputs.size() == vertices);
  for (uint32_t k = 0; k < vertices && k < run.thread.outputs.size(); ++k) {
    const fake_gen6_gs::OutputVertex& o = run.thread.outputs[k];
    CHECK(o.dw2 == ((topology << 2) | flags[k]));
    if (o.dw2 != ((topology << 2) | flags[k])) printf("  vertex %u: dw2 %#x, wanted %#x\n", k, o.dw2, (topology << 2) | flags[k]);
    const std::vector<uint32_t> want = vue(source[k], slots);
    bool same = o.rows.size() >= want.size();
    for (size_t i = 0; same && i < want.size(); ++i) same = o.rows[i] == want[i];
    CHECK(same);
  }
}

constexpr uint32_t kTriList = eu::prim::kTriList, kLineList = eu::prim::kLineList, kPointList = eu::prim::kPointList;

void test_triangles() {
  // header, position, two varyings; entries: the whole position (y negated), slot 2's xyz, slot 3's yz, a missing output's x.
  const SolEntry entries[4] = {{1, 0, 4, true, false}, {2, 0, 3, false, false}, {3, 1, 2, false, false}, {0, 0, 1, false, true}};
  SolKernelRequest r;
  r.vertices = 3;
  r.vue_slots = 4;
  r.entries = ArrayView<const SolEntry>(entries, 4);
  Run x;
  x.targets.surfaces = {{0x10000, 1000, 16, 4}, {0x20000, 1000, 12, 3}, {0x30000, 1000, 8, 2}, {0x40000, 1000, 4, 1}};
  CHECK(run(r, kTriList, 5, 100, x));
  CHECK(x.facts.grf_start == 2 && x.facts.urb_read_length == 2 && x.facts.binding_table_entries == 4 && x.facts.vertices_per_primitive == 3);
  for (uint32_t v = 0; v < 3; ++v) {
    const uint32_t index = 5 + v;
    for (uint32_t c = 0; c < 4; ++c) {
      const float value = float(1000 * v + 10 + c);
      CHECK(x.targets.at(0x10000 + index * 16u + 4u * c) == bits(c == 1 ? -value : value));
    }
    for (uint32_t c = 0; c < 3; ++c) CHECK(x.targets.at(0x20000 + index * 12u + 4u * c) == bits(float(1000 * v + 20 + c)));
    for (uint32_t c = 0; c < 2; ++c) CHECK(x.targets.at(0x30000 + index * 8u + 4u * c) == bits(float(1000 * v + 30 + 1 + c)));
    CHECK(x.targets.at(0x40000 + index * 4u) == 0);
  }
  CHECK(x.thread.svb_writes == 12 && x.thread.commits == 1 && x.thread.svb_dropped == 0);
  CHECK(x.thread.ff_syncs == 1 && x.thread.ff_sync_dw1 == 1);
  const uint32_t flags[3] = {2, 0, 1}, source[3] = {0, 1, 2};
  check_outputs(x, 3, 4, kTriList, flags, source);
  // Nothing outside the records was written: 4 + 3 + 2 + 1 dwords for each of three vertices.
  CHECK(x.targets.memory.size() == 30);
}

void test_room() {
  const SolEntry entries[1] = {{1, 0, 4, false, false}};
  SolKernelRequest r;
  r.vertices = 3;
  r.vue_slots = 2;
  r.entries = ArrayView<const SolEntry>(entries, 1);
  // Exactly room: 97 + 3 = 100.
  Run fits;
  fits.targets.surfaces = {{0x10000, 1000, 16, 4}};
  CHECK(run(r, kTriList, 97, 100, fits));
  CHECK(fits.thread.svb_writes == 3 && fits.targets.has(0x10000 + 99u * 16u) && !fits.targets.has(0x10000 + 100u * 16u));
  // One short: nothing is written, the primitive still goes down the pipeline.
  Run full;
  full.targets.surfaces = {{0x10000, 1000, 16, 4}};
  CHECK(run(r, kTriList, 98, 100, full));
  CHECK(full.thread.svb_writes == 0 && full.thread.commits == 0 && full.targets.memory.empty());
  const uint32_t flags[3] = {2, 0, 1}, source[3] = {0, 1, 2};
  check_outputs(full, 3, 2, kTriList, flags, source);
  // An index past the maximum (the device never sets one, but the kernel's test holds): nothing written.
  Run past;
  past.targets.surfaces = {{0x10000, 1000, 16, 4}};
  CHECK(run(r, kTriList, 200, 100, past));
  CHECK(past.thread.svb_writes == 0);
  // A maximum of 0: nothing fits.
  Run none;
  none.targets.surfaces = {{0x10000, 1000, 16, 4}};
  CHECK(run(r, kTriList, 0, 0, none));
  CHECK(none.thread.svb_writes == 0);
  // The surface's bounds check drops what lies past its entries even when the index has room.
  Run bounded;
  bounded.targets.surfaces = {{0x10000, 6, 16, 4}};
  CHECK(run(r, kTriList, 4, 100, bounded));
  CHECK(bounded.thread.svb_writes == 3 && bounded.thread.svb_dropped == 1 && bounded.targets.has(0x10000 + 5u * 16u) &&
        !bounded.targets.has(0x10000 + 6u * 16u));
}

void test_reverse_strips() {
  const SolEntry entries[1] = {{1, 0, 1, false, false}};
  for (int first = 0; first < 2; ++first) {
    SolKernelRequest r;
    r.vertices = 3;
    r.vue_slots = 2;
    r.provoking = first ? eu::ProvokingVertex::First : eu::ProvokingVertex::Last;
    r.entries = ArrayView<const SolEntry>(entries, 1);
    Run x;
    x.targets.surfaces = {{0x10000, 1000, 4, 1}};
    CHECK(run(r, eu::prim::kTriStripReverse, 10, 100, x));
    // Vertex v goes to 10 + order[v]: (0, 2, 1) with the first vertex provoking, (1, 0, 2) with the last.
    const uint32_t order[2][3] = {{1, 0, 2}, {0, 2, 1}};
    for (uint32_t v = 0; v < 3; ++v) CHECK(x.targets.at(0x10000 + (10 + order[first][v]) * 4u) == bits(float(1000 * v + 10)));
    // The URB still receives the vertices in their order, with the topology passed through.
    const uint32_t flags[3] = {2, 0, 1}, source[3] = {0, 1, 2};
    check_outputs(x, 3, 2, eu::prim::kTriStripReverse, flags, source);
  }
  // A strip triangle that is not reversed keeps (0, 1, 2).
  SolKernelRequest r;
  r.vertices = 3;
  r.vue_slots = 2;
  r.entries = ArrayView<const SolEntry>(entries, 1);
  Run x;
  x.targets.surfaces = {{0x10000, 1000, 4, 1}};
  CHECK(run(r, eu::prim::kTriStrip, 0, 100, x));
  for (uint32_t v = 0; v < 3; ++v) CHECK(x.targets.at(0x10000 + v * 4u) == bits(float(1000 * v + 10)));
}

void test_points_and_lines() {
  const SolEntry entries[2] = {{1, 0, 2, true, false}, {2, 3, 1, false, false}};
  for (uint32_t n = 1; n <= 2; ++n) {
    SolKernelRequest r;
    r.vertices = n;
    r.vue_slots = 3;
    r.entries = ArrayView<const SolEntry>(entries, 2);
    Run x;
    x.targets.surfaces = {{0x10000, 1000, 8, 2}, {0x20000, 1000, 4, 1}};
    CHECK(run(r, n == 1 ? kPointList : kLineList, 7, 9, x));
    CHECK(x.facts.vertices_per_primitive == n && x.facts.urb_read_length == 2);
    for (uint32_t v = 0; v < n; ++v) {
      CHECK(x.targets.at(0x10000 + (7 + v) * 8u) == bits(float(1000 * v + 10)));
      CHECK(x.targets.at(0x10000 + (7 + v) * 8u + 4u) == bits(-float(1000 * v + 11)));
      CHECK(x.targets.at(0x20000 + (7 + v) * 4u) == bits(float(1000 * v + 23)));
    }
    CHECK(x.thread.svb_writes == 2 * n && x.thread.commits == 1);
    const uint32_t point[1] = {3}, line[2] = {2, 1}, source[2] = {0, 1};
    check_outputs(x, n, 3, n == 1 ? kPointList : kLineList, n == 1 ? point : line, source);
  }
  // Lines: 8 + 2 = 10 > 9: no room.
  SolKernelRequest r;
  r.vertices = 2;
  r.vue_slots = 3;
  r.entries = ArrayView<const SolEntry>(entries, 2);
  Run x;
  x.targets.surfaces = {{0x10000, 1000, 8, 2}, {0x20000, 1000, 4, 1}};
  CHECK(run(r, kLineList, 8, 9, x));
  CHECK(x.thread.svb_writes == 0 && x.thread.outputs.size() == 2);
}

void test_pass_through_and_long_vertices() {
  // No entries: no SVB message at all.
  SolKernelRequest r;
  r.vertices = 3;
  r.vue_slots = 5;
  Run x;
  CHECK(run(r, kTriList, 0, 100, x));
  CHECK(x.thread.svb_writes == 0 && x.facts.binding_table_entries == 0);
  const uint32_t flags[3] = {2, 0, 1}, source[3] = {0, 1, 2};
  check_outputs(x, 3, 5, kTriList, flags, source);
  // 40 slots: 20 registers a vertex, two URB writes each (14 and 6 data registers), the rows all in place.
  const SolEntry entries[1] = {{39, 2, 2, false, false}};
  SolKernelRequest big;
  big.vertices = 2;
  big.vue_slots = 40;
  big.entries = ArrayView<const SolEntry>(entries, 1);
  Run y;
  y.targets.surfaces = {{0x10000, 1000, 8, 2}};
  CHECK(run(big, kLineList, 0, 100, y));
  CHECK(y.facts.urb_read_length == 20);
  const uint32_t line[2] = {2, 1}, two[2] = {0, 1};
  check_outputs(y, 2, 40, kLineList, line, two);
  for (uint32_t v = 0; v < 2; ++v) CHECK(y.targets.at(0x10000 + v * 8u) == bits(float(1000 * v + 392)));
  // An odd slot count: the half register past the last slot is read but not part of the vertex.
  SolKernelRequest odd;
  odd.vertices = 1;
  odd.vue_slots = 3;
  Run z;
  CHECK(run(odd, kPointList, 0, 100, z));
  const uint32_t point[1] = {3}, zero[1] = {0};
  check_outputs(z, 1, 3, kPointList, point, zero);
}

void test_polygons() {
  SolKernelRequest r;
  r.vertices = 3;
  r.vue_slots = 2;
  r.polygon_edges = true;
  const uint32_t polygon = eu::prim::kPolygon;
  // The first triangle of a polygon (bit 8): all three vertices, the last without "end".
  Run first;
  CHECK(run(r, polygon | (1u << 8), 0, 100, first));
  const uint32_t f1[3] = {2, 0, 0}, s3[3] = {0, 1, 2};
  check_outputs(first, 3, 2, polygon, f1, s3);
  // A middle triangle: vertex 2 alone, without start or end.
  Run middle;
  CHECK(run(r, polygon, 0, 100, middle));
  const uint32_t f2[1] = {0}, s1[1] = {2};
  check_outputs(middle, 1, 2, polygon, f2, s1);
  // The last (bit 9): vertex 2 ends the primitive.
  Run last;
  CHECK(run(r, polygon | (1u << 9), 0, 100, last));
  const uint32_t f3[1] = {1};
  check_outputs(last, 1, 2, polygon, f3, s1);
  // A triangle that is the whole polygon (both bits): start and end.
  Run both;
  CHECK(run(r, polygon | (3u << 8), 0, 100, both));
  const uint32_t f4[3] = {2, 0, 1};
  check_outputs(both, 3, 2, polygon, f4, s3);
}

void test_refusals() {
  List<uint64_t> code(g_allocator);
  SolKernelFacts facts;
  const SolEntry good[1] = {{1, 0, 4, false, false}};
  auto refused = [&](SolKernelRequest r) { return build_sol_kernel(g_allocator, r, code, &facts) == SolKernelStatus::BadRequest; };
  SolKernelRequest r;
  r.entries = ArrayView<const SolEntry>(good, 1);
  CHECK(build_sol_kernel(g_allocator, r, code, &facts) == SolKernelStatus::Ok && code.count() > 0);
  CHECK(build_sol_kernel(g_allocator, r, code, nullptr) == SolKernelStatus::BadRequest);
  SolKernelRequest v0 = r;
  v0.vertices = 0;
  CHECK(refused(v0));
  SolKernelRequest v4 = r;
  v4.vertices = 4;
  CHECK(refused(v4));
  SolKernelRequest s0 = r;
  s0.vue_slots = 0;
  CHECK(refused(s0));
  SolKernelRequest s127 = r;
  s127.vue_slots = kSolMaxVueSlots + 1;
  CHECK(refused(s127));
  SolKernelRequest edges = r;
  edges.vertices = 2;
  edges.polygon_edges = true;
  CHECK(refused(edges));
  const SolEntry bad[5][1] = {{{1, 0, 0, false, false}}, {{1, 3, 2, false, false}}, {{1, 4, 0, false, false}}, {{2, 0, 1, false, false}},
                              {{1, 0, 5, false, false}}};
  for (const auto& b : bad) {
    SolKernelRequest x = r;
    x.entries = ArrayView<const SolEntry>(b, 1);
    CHECK(refused(x));
  }
  // A missing output may name any slot (nothing is read).
  const SolEntry missing[1] = {{9, 1, 3, false, true}};
  SolKernelRequest m = r;
  m.entries = ArrayView<const SolEntry>(missing, 1);
  CHECK(build_sol_kernel(g_allocator, m, code, &facts) == SolKernelStatus::Ok);
  // 64 entries are taken, 65 not.
  std::vector<SolEntry> many(kSolMaxEntries + 1, SolEntry{1, 0, 1, false, false});
  SolKernelRequest most = r;
  most.entries = ArrayView<const SolEntry>(many.data(), kSolMaxEntries);
  CHECK(build_sol_kernel(g_allocator, most, code, &facts) == SolKernelStatus::Ok && facts.binding_table_entries == kSolMaxEntries);
  SolKernelRequest over = r;
  over.entries = ArrayView<const SolEntry>(many.data(), kSolMaxEntries + 1);
  CHECK(refused(over));
  CHECK(strcmp(sol_kernel_status_name(SolKernelStatus::BadRequest), "bad request") == 0);
  CHECK(strcmp(sol_kernel_status_name(static_cast<SolKernelStatus>(9)), "unknown") == 0);
}

// 64 entries of one vertex each: every binding table entry 0 to 63 reached, the commit on the very last.
void test_many_entries() {
  std::vector<SolEntry> entries(kSolMaxEntries);
  for (uint32_t k = 0; k < kSolMaxEntries; ++k) entries[k] = SolEntry{static_cast<uint8_t>(k % 6), static_cast<uint8_t>(k % 4), 1, false, false};
  SolKernelRequest r;
  r.vertices = 1;
  r.vue_slots = 6;
  r.entries = ArrayView<const SolEntry>(entries.data(), kSolMaxEntries);
  Run x;
  for (uint32_t k = 0; k < kSolMaxEntries; ++k) x.targets.surfaces.push_back({0x100000 + k * 0x1000u, 100, 4, 1});
  CHECK(run(r, kPointList, 3, 100, x));
  CHECK(x.thread.svb_writes == kSolMaxEntries && x.thread.commits == 1);
  for (uint32_t k = 0; k < kSolMaxEntries; ++k) CHECK(x.targets.at(0x100000 + k * 0x1000u + 12u) == bits(float(10 * (k % 6) + k % 4)));
}

}  // namespace

int main() {
  test_triangles();
  test_room();
  test_reverse_strips();
  test_points_and_lines();
  test_pass_through_and_long_vertices();
  test_polygons();
  test_refusals();
  test_many_entries();
  if (g_failed) {
    printf("IntelGen6SolKernelTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen6SolKernelTest: all passed\n");
  return 0;
}
