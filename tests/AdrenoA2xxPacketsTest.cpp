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

// Host test of the A2xx packet builders (docs/Hardware/Qualcomm/AdrenoA2xx.md 7, 10, 11, 16 and the Commands companion): CP_SET_CONSTANT in its five
// spaces with every range refusal, CP_LOAD_CONSTANT_CONTEXT, the shader-upload packets, the A22x and A20x draw initiators and draw packets with the
// index-size encoding, the A20x DMA workaround, the draw splitting, the restore sequence of section 7 dword by dword for A20x and A22x (also with
// memory running out at every allocation), and the performance-counter query packets. Every expected dword is written out by hand from the document.
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxPerfCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a2xx;
using adreno_cs::Generation;
using adreno_cs::WriterError;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t pkt3(uint32_t opcode, uint32_t count) { return 0xC0000000u | (count - 1) << 16 | opcode << 8; }
constexpr uint32_t pkt0(uint32_t reg, uint32_t count) { return (count - 1) << 16 | reg; }

std::vector<uint32_t> words(const List<uint32_t>& list) {
  std::vector<uint32_t> out;
  for (uint32_t w : list.view()) out.push_back(w);
  return out;
}

void append(std::vector<uint32_t>& v, std::initializer_list<uint32_t> w) { v.insert(v.end(), w.begin(), w.end()); }
// A one-register CP_SET_CONSTANT type 4.
void sc(std::vector<uint32_t>& v, uint32_t reg, uint32_t value) { append(v, {pkt3(0x2d, 2), 0x00040000u | (reg - 0x2000), value}); }

void test_constants(DmaArena& arena) {
  List<uint32_t> out(arena);
  {
    StreamWriter w(Generation::A2xx, out);
    const uint32_t c[4] = {1, 2, 3, 4};
    set_constant(w, ConstantSpace::Alu, alu_constant_offset(kPsConstantBase, 0), ArrayView<const uint32_t>(c, 4));
    set_context_register(w, reg::kPaSuScModeCntl, 7);
    const uint32_t f[2] = {0x01000003u, 64};
    set_constant(w, ConstantSpace::Fetch, vertex_constant_offset(20, 1), ArrayView<const uint32_t>(f, 2));
    const uint32_t b[8] = {};
    set_constant(w, ConstantSpace::Boolean, 0, ArrayView<const uint32_t>(b, 8));
    const uint32_t loops[56] = {};
    set_constant(w, ConstantSpace::Loop, 0, ArrayView<const uint32_t>(loops, 56));
    load_constant_context(w, 0x01005000u, ConstantSpace::Register, 0x0F, 1);
    CHECK(w.ok());
  }
  std::vector<uint32_t> want = {pkt3(0x2d, 5), 0x00000480u, 1, 2, 3, 4};   // PS C0 at 0x480 (10)
  sc(want, 0x2205, 7);
  append(want, {pkt3(0x2d, 3), 0x00010000u | 0x7A, 0x01000003u, 64});      // slot 20 sub-slot 1 = 6 x 20 + 2
  append(want, {pkt3(0x2d, 9), 0x00020000u, 0, 0, 0, 0, 0, 0, 0, 0});
  want.push_back(pkt3(0x2d, 57));
  want.push_back(0x00030000u);
  for (uint32_t i = 0; i < 56; ++i) want.push_back(0);
  append(want, {pkt3(0x2e, 3), 0x01005000u, 0x0004000Fu, 1});
  CHECK(words(out) == want);
  CHECK_EQ(alu_constant_offset(kVsConstantBase, 65), 0x184);
  CHECK_EQ(alu_constant_offset(kPsConstantBase, 64), 0x580);
  CHECK_EQ(texture_constant_offset(19), 0x72);
  CHECK_EQ(vertex_constant_offset(26, 0), 0x9C);
  // Refusals: nothing appended, the error kept.
  struct Bad {
    ConstantSpace space;
    uint32_t offset, count;
  };
  const Bad bad[] = {
      {ConstantSpace::Alu, 2047, 2}, {ConstantSpace::Alu, 2048, 1}, {ConstantSpace::Fetch, 190, 3}, {ConstantSpace::Boolean, 8, 1},
      {ConstantSpace::Boolean, 0, 9}, {ConstantSpace::Loop, 55, 2}, {ConstantSpace::Register, 0x3FF, 2}, {ConstantSpace::Alu, 0, 0},
      {static_cast<ConstantSpace>(5), 0, 1},
  };
  std::vector<uint32_t> values(16, 0);
  for (const Bad& b : bad) {
    List<uint32_t> o(arena);
    StreamWriter w(Generation::A2xx, o);
    set_constant(w, b.space, b.offset, ArrayView<const uint32_t>(values.data(), b.count));
    CHECK(!w.ok() && w.error() == WriterError::BadArgument && o.count() == 0);
  }
  {
    List<uint32_t> o(arena);
    StreamWriter w(Generation::A2xx, o);
    set_context_register(w, 0x1FFF, 0);
    CHECK(!w.ok() && o.count() == 0);
  }
  {
    List<uint32_t> o(arena);
    StreamWriter w(Generation::A2xx, o);
    set_context_register(w, 0x2400, 0);
    CHECK(!w.ok() && o.count() == 0);
  }
  {
    List<uint32_t> o(arena);
    StreamWriter w(Generation::A2xx, o);
    load_constant_context(w, 0x01005002u, ConstantSpace::Alu, 0, 4);   // misaligned
    CHECK(!w.ok() && o.count() == 0);
  }
  {
    List<uint32_t> o(arena);
    StreamWriter w(Generation::A2xx, o);
    load_constant_context(w, 0x01005000u, ConstantSpace::Fetch, 0, 193);
    CHECK(!w.ok() && o.count() == 0);
  }
  // After a refusal nothing more is appended.
  {
    List<uint32_t> o(arena);
    StreamWriter w(Generation::A2xx, o);
    set_context_register(w, 0x1000, 0);
    set_context_register(w, 0x2000, 0);
    CHECK(o.count() == 0);
  }
}

void test_shaders(DmaArena& arena) {
  List<uint32_t> out(arena);
  StreamWriter w(Generation::A2xx, out);
  const uint32_t program[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
  im_load_immediate(w, ShaderStage::Pixel, 0, ArrayView<const uint32_t>(program, 6));
  im_load(w, ShaderStage::Shared, 0x01004000u, 0x180, 9);
  set_shader_bases(w, 0x80000300u);
  set_draw_init_flags(w, 0x01006000u);
  CHECK(w.ok());
  const std::vector<uint32_t> want = {pkt3(0x2b, 8), 1, 6, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, pkt3(0x27, 2), 0x01004002u, 0x01800009u,
                                      pkt3(0x4a, 1), 0x80000300u, pkt3(0x4b, 1), 0x01006000u};
  CHECK(words(out) == want);
  auto refused = [&](auto&& build) {
    List<uint32_t> o(arena);
    StreamWriter rw(Generation::A2xx, o);
    build(rw);
    return !rw.ok() && o.count() == 0;
  };
  CHECK(refused([&](StreamWriter& x) { im_load_immediate(x, ShaderStage::Vertex, 0, ArrayView<const uint32_t>(program, 5)); }));
  CHECK(refused([&](StreamWriter& x) { im_load_immediate(x, ShaderStage::Vertex, 0, ArrayView<const uint32_t>()); }));
  CHECK(refused([&](StreamWriter& x) { im_load_immediate(x, ShaderStage::Vertex, 0x10000, ArrayView<const uint32_t>(program, 3)); }));
  CHECK(refused([&](StreamWriter& x) { im_load(x, ShaderStage::Vertex, 0x01004001u, 0, 3); }));
  CHECK(refused([&](StreamWriter& x) { im_load(x, ShaderStage::Vertex, 0x01004000u, 0, 4); }));
  CHECK(refused([&](StreamWriter& x) { im_load(x, ShaderStage::Vertex, 0, 0, 3); }));
}

void test_draws(DmaArena& arena) {
  // Initiators.
  CHECK_EQ(index_size_bits(IndexSize::Bits16), 0);
  CHECK_EQ(index_size_bits(IndexSize::Bits32), 1u << 11);
  CHECK_EQ(index_size_bits(IndexSize::Bits8), 1u << 13);
  CHECK_EQ(a22x_initiator(Primitive::TriList, IndexSource::AutoIndex, IndexSize::Bits16), 0x4084u);
  CHECK_EQ(a22x_initiator(Primitive::TriList, IndexSource::Dma, IndexSize::Bits32), 0x4804u);
  CHECK_EQ(a22x_initiator(Primitive::LineLoop, IndexSource::Dma, IndexSize::Bits8, true, 2), 0x02006207u);
  CHECK_EQ(a20x_initiator(Primitive::RectList, IndexSource::AutoIndex, IndexSize::Bits16, 3), 0x00030088u);
  CHECK_EQ(a20x_initiator(Primitive::TriStrip, IndexSource::Dma, IndexSize::Bits8, 0x1234, FaceCull::Back), 0x12342206u);
  List<uint32_t> out(arena);
  StreamWriter w(Generation::A2xx, out);
  draw_a22x(w, 0x4084u, 3);
  draw_a22x(w, 0x4804u, 6, 0x01003000u, 24);
  draw_a20x(w, 0x00030088u);
  const uint32_t indexed20 = a20x_initiator(Primitive::TriList, IndexSource::Dma, IndexSize::Bits16, 6);
  draw_a20x(w, indexed20, 0x01003000u, 12);
  draw_bin_a20x(w, indexed20, 100, 6, 0x01003000u, 12);
  draw_bin_a20x(w, a20x_initiator(Primitive::TriList, IndexSource::AutoIndex, IndexSize::Bits16, 3), 7, 3);
  a20x_dma_workaround(w, 0x01007000u);
  CHECK(w.ok());
  const std::vector<uint32_t> want = {
      pkt3(0x22, 3), 0, 0x4084u, 3,
      pkt3(0x22, 5), 0, 0x4804u, 6, 0x01003000u, 24,
      pkt3(0x22, 2), 0, 0x00030088u,
      pkt3(0x22, 4), 0, indexed20, 0x01003000u, 12,
      pkt3(0x34, 6), 0, indexed20 | 0xC000u, 100, 6, 0x01003000u, 12,
      pkt3(0x34, 4), 0, 0x00030084u | 0xC000u, 7, 3,
      pkt3(0x52, 4), 0x5D0, 0, 0x1000, 1,
      pkt3(0x34, 6), 0, 0x0003C004u, 0, 3, 0x01007000u, 6,
  };
  CHECK(words(out) == want);
  auto refused = [&](auto&& build) {
    List<uint32_t> o(arena);
    StreamWriter rw(Generation::A2xx, o);
    build(rw);
    return !rw.ok() && o.count() == 0;
  };
  CHECK(refused([&](StreamWriter& x) { draw_a22x(x, 0x4804u, 6, 0x01003000u, 20); }));   // 6 x 4 bytes needed
  CHECK(refused([&](StreamWriter& x) { draw_a22x(x, 0x4804u, 6, 0, 24); }));
  CHECK(refused([&](StreamWriter& x) { draw_a22x(x, 0x4084u, 3, 0x01003000u, 6); }));   // auto-index takes no buffer
  CHECK(refused([&](StreamWriter& x) { draw_a22x(x, 0x4084u, 0); }));
  CHECK(refused([&](StreamWriter& x) { draw_a22x(x, 0x4004u | (1u << 11) | (1u << 13), 3, 0x01003000u, 64); }));   // index size 3
  CHECK(refused([&](StreamWriter& x) { draw_a20x(x, 0x00000088u); }));   // count 0
  CHECK(refused([&](StreamWriter& x) { draw_bin_a20x(x, 0x4u, 0, 0x10000, 0x01003000u, 0x20000); }));
  CHECK(refused([&](StreamWriter& x) { a20x_dma_workaround(x, 0x01007001u); }));
  CHECK(refused([&](StreamWriter& x) { a20x_dma_workaround(x, 0); }));
}

void test_split() {
  auto chunks = [](Primitive prim, uint32_t first, uint32_t count) {
    std::vector<DrawChunk> out;
    DrawSplitter s(prim, first, count);
    DrawChunk c;
    while (s.next(c)) out.push_back(c);
    return out;
  };
  auto v = chunks(Primitive::LineStrip, 5, 40000);
  CHECK(v.size() == 2 && v[0].first == 5 && v[0].count == 32766 && v[1].first == 5 + 32765 && v[1].count == 40000 - 32765);
  v = chunks(Primitive::TriStrip, 0, 70000);
  CHECK(v.size() == 3 && v[1].first == 32764 && v[1].count == 32766 && v[2].first == 65528 && v[2].count == 4472);
  v = chunks(Primitive::TriList, 0, 65532);
  CHECK(v.size() == 2 && v[1].first == 32766 && v[1].count == 32766);
  v = chunks(Primitive::PointList, 10, 32766);
  CHECK(v.size() == 1 && v[0].first == 10 && v[0].count == 32766);
  CHECK(chunks(Primitive::TriList, 0, 0).empty());
  DrawSplitter fan(Primitive::TriFan, 0, 40000);
  CHECK(!fan.valid());
  DrawChunk c;
  CHECK(!fan.next(c));
  CHECK(chunks(Primitive::LineLoop, 0, 100).size() == 1);
  CHECK(chunks(Primitive::TriStripAdj, 0, 32767).empty());
  // Every chunk fits the A20x 16-bit count, and a list's chunks are whole primitives.
  for (const DrawChunk& k : chunks(Primitive::TriList, 0, 100000)) CHECK(k.count <= kA20xMaxCount && (k.count % 3 == 0 || k.first + k.count == 100000));
}

std::vector<uint32_t> restore_tail() {
  std::vector<uint32_t> v;
  append(v, {pkt0(0x444, 1), 0, pkt0(0x39c, 1), 0xFFFFFFFFu, pkt0(0x39d, 1), 0xFFFu, pkt0(0xe1e, 1), 2});
  append(v, {pkt3(0x3b, 1), 0x7FFF});
  sc(v, 0x2307, 0x00100020u);
  sc(v, 0x2308, 0x000E0120u);
  sc(v, 0x2100, 0xFFFFFFFFu);
  sc(v, 0x2101, 0);
  sc(v, 0x2102, 0);
  sc(v, 0x2181, 4);   // SC_SAMPLE_CNTL(CENTERS_ONLY)
  sc(v, 0x2182, 0xFFFFFFFFu);
  sc(v, 0x2301, 0);
  sc(v, 0x2300, 0);
  sc(v, 0x2080, 0);
  sc(v, 0x2208, 4);   // EDRAM_MODE(COLOR_DEPTH)
  sc(v, 0x220A, 0x88888888u);
  sc(v, 0x2326, 0xFFFFFFFFu);
  sc(v, 0x231B, 0x0003C000u);   // COLORX_4_4_4_4 | the four WRITE bits
  sc(v, 0x2183, 0);
  sc(v, 0x2184, 0);
  append(v, {pkt3(0x4b, 1), 0});
  append(v, {pkt3(0x52, 4), 0x5D0, 0, 0x5F601000u, 1});
  append(v, {pkt0(0xd02, 1), 0x180, pkt3(0x3b, 1), 0x300, pkt3(0x4a, 1), 0x80000180u});
  append(v, {pkt3(0x2d, 13), 0, 0, 0, 0, 0, 0x469C4000u, 0x3F800000u, 0x3F000000u, 0, 0x40000000u, 0x3F400000u, 0x3EC00000u, 0x3E800000u});
  sc(v, 0x2104, 0xF);
  sc(v, 0x2105, 0);
  sc(v, 0x2106, 0);
  sc(v, 0x2107, 0);
  sc(v, 0x2108, 0xFF);
  sc(v, 0x2206, 0x43F);   // VTX_W0_FMT and the six viewport enables
  return v;
}

void test_restore(DmaArena& arena) {
  {
    List<uint32_t> out(arena);
    StreamWriter w(Generation::A2xx, out);
    emit_restore_state(w, chip_info(Model::A220));
    CHECK(w.ok());
    std::vector<uint32_t> want;
    sc(want, 0x2316, 0x3B);
    const std::vector<uint32_t> tail = restore_tail();
    want.insert(want.end(), tail.begin(), tail.end());
    CHECK(words(out) == want);
  }
  {
    List<uint32_t> out(arena);
    StreamWriter w(Generation::A2xx, out);
    RestoreOptions options;
    options.performance_counters = true;
    emit_restore_state(w, chip_info(Model::A200), options);
    CHECK(w.ok());
    std::vector<uint32_t> want = {pkt0(0xf01, 1), 0x1C004046u};
    sc(want, 0x2293, 0x20);
    sc(want, 0x2316, 2);
    sc(want, 0x2317, 2);
    std::vector<uint32_t> tail = restore_tail();
    tail[1] = 1;   // CP_PERFMON_CNTL = 1
    want.insert(want.end(), tail.begin(), tail.end());
    CHECK(words(out) == want);
  }
  // Memory running out at every allocation: the writer reports it, nothing leaks.
  const uint64_t heap = arena.live_heap_allocations();
  for (uint32_t n = 0; n < 64; ++n) {
    List<uint32_t> out(arena);
    arena.fail_after(n);
    StreamWriter w(Generation::A2xx, out);
    emit_restore_state(w, chip_info(Model::A225));
    arena.clear_failures();
    if (w.ok()) break;
    CHECK(w.error() == WriterError::OutOfMemory);
  }
  CHECK_EQ(arena.live_heap_allocations(), heap);
}

void test_perf_queries(DmaArena& arena) {
  CHECK(perf_selection_valid({0, 0, 0}));
  CHECK(!perf_selection_valid({0, 0, 4}));    // CP countable 4 is not listed
  CHECK(!perf_selection_valid({0, 1, 0}));    // CP has one counter
  CHECK(!perf_selection_valid({13, 0, 0}));   // 13 groups
  List<uint32_t> out(arena);
  StreamWriter w(Generation::A2xx, out);
  const PerfSelection sel[] = {{0, 0, 1}, {11, 1, 1}};   // CP TRANS_FIFO_FULL, RBBM counter 1
  perf_query_begin(w, sel, 0x01008000u);
  perf_query_end(w, sel, 0x01008010u);
  CHECK(w.ok());
  const uint32_t rbbm_select = perf::kGroups[11].counters[1].select, rbbm_lo = perf::kGroups[11].counters[1].lo;
  const std::vector<uint32_t> want = {
      pkt3(0x26, 1), 0, pkt0(0x445, 1), 1, pkt0(rbbm_select, 1), 1,
      pkt3(0x3e, 2), 0x446u | 0x80000000u, 0x01008000u, pkt3(0x3e, 2), rbbm_lo | 0x80000000u, 0x01008004u,
      pkt3(0x26, 1), 0, pkt3(0x3e, 2), 0x446u | 0x80000000u, 0x01008010u, pkt3(0x3e, 2), rbbm_lo | 0x80000000u, 0x01008014u,
  };
  CHECK(words(out) == want);
  CHECK_EQ(perf_query_result(10, 25), 15);
  CHECK_EQ(perf_query_result(0xFFFFFFF0u, 0x10), 0x20);   // the low halves wrap
  auto refused = [&](ArrayView<const PerfSelection> s, uint32_t address) {
    List<uint32_t> o(arena);
    StreamWriter rw(Generation::A2xx, o);
    perf_query_begin(rw, s, address);
    return !rw.ok() && o.count() == 0;
  };
  const PerfSelection bad[] = {{0, 0, 4}};
  CHECK(refused(bad, 0x01008000u));
  CHECK(refused(sel, 0x01008002u));
  CHECK(refused(ArrayView<const PerfSelection>(), 0x01008000u));
  CHECK(refused(sel, 0xFFFFFFFCu));   // the second sample would wrap
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  test_constants(arena);
  test_shaders(arena);
  test_draws(arena);
  test_split();
  test_restore(arena);
  test_perf_queries(arena);
  CHECK_EQ(arena.live_heap_allocations(), heap);
  if (g_failed) {
    printf("AdrenoA2xxPacketsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA2xxPacketsTest: all passed\n");
  return 0;
}
