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

// Command streams of docs/Hardware/Intel/Gen8Broadwell.md 11.2, 11.5, 11.6 and 16.3, checked dword by dword against values typed from
// the document (not from the encoders): the render and compute context setup, STATE_BASE_ADDRESS, the sample pattern, the push-constant
// allocation; vertex and index buffers, the VF cache tracker, 3DPRIMITIVE and indirect draws, the depth / HiZ / stencil packets and the
// HiZ operation sequence, the PS invocation fix, the PMA fix condition and its change sequence; the compute dispatch. Every failure path
// (bad argument, a full writer) is checked to write nothing.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Compute.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8ContextSetup.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Draw.hpp"

using namespace hardware::intel_gen8;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Buffer {
  explicit Buffer(uint32_t n) : dwords(n, 0xDEADBEEFu), w(ArrayView<uint32_t>(dwords.data(), dwords.size())) {}
  std::vector<uint32_t> dwords;
  IntelMemCommandWriter w;
  std::vector<uint32_t> written() const { return std::vector<uint32_t>(dwords.begin(), dwords.begin() + w.count()); }
  bool untouched_from(uint64_t i) const {
    for (uint64_t k = i; k < dwords.size(); ++k)
      if (dwords[k] != 0xDEADBEEFu) return false;
    return true;
  }
};

bool equal(const std::vector<uint32_t>& got, std::initializer_list<uint32_t> want) {
  if (got.size() != want.size()) {
    printf("  size %zu, want %zu\n", got.size(), want.size());
    return false;
  }
  size_t i = 0;
  for (uint32_t v : want) {
    if (got[i] != v) {
      printf("  dword %zu: 0x%08x, want 0x%08x\n", i, got[i], v);
      return false;
    }
    ++i;
  }
  return true;
}

bool slice_equal(const std::vector<uint32_t>& got, size_t at, std::initializer_list<uint32_t> want) {
  if (at + want.size() > got.size()) return false;
  std::vector<uint32_t> part(got.begin() + static_cast<long>(at), got.begin() + static_cast<long>(at + want.size()));
  return equal(part, want);
}

// PIPE_CONTROL flags (11.4 table) typed again here.
constexpr uint32_t DEPTH_FLUSH = 1u << 0, SCOREBOARD = 1u << 1, STATE_INV = 1u << 2, CONST_INV = 1u << 3, VF_INV = 1u << 4, DC = 1u << 5;
constexpr uint32_t TEX_INV = 1u << 10, INST_INV = 1u << 11, RT = 1u << 12, DEPTH_STALL = 1u << 13, WRITE_IMM = 1u << 14, CS = 1u << 20;
constexpr uint32_t PC = 0x7a000004;

Gen8StateBases bases() {
  Gen8StateBases b;
  b.surface = 0x100000000ull;
  b.dynamic = 0x200000000ull;
  b.indirect_object = 0;
  b.instruction = 0x300000000ull;
  b.mocs = 0x78;
  return b;
}

// ---------------------------------------------------------------- 11.2
void test_state_base_address() {
  Buffer b(16);
  CHECK(emit_state_base_address(b.w, bases()) == MemStatus::Ok);
  // MOCS 0x78 in bits 10:4 = 0x780, modify enable bit 0; sizes 0xfffff << 12 | 1.
  CHECK(equal(b.written(), {0x6101000e, 0x781, 0, 0x780000, 0x781, 1, 0x781, 2, 0x781, 0, 0x781, 3, 0xfffff001, 0xfffff001, 0xfffff001,
                            0xfffff001}));
  Gen8StateBases bad = bases();
  bad.surface |= 0x10;
  Buffer c(16);
  CHECK(emit_state_base_address(c.w, bad) == MemStatus::BadArgument && c.w.count() == 0);
  bad = bases();
  bad.mocs = 0;
  CHECK(emit_state_base_address(c.w, bad) == MemStatus::BadArgument);
  bad = bases();
  bad.instruction = 1ull << 48;
  CHECK(emit_state_base_address(c.w, bad) == MemStatus::BadArgument);
  Buffer full(15);
  CHECK(emit_state_base_address(full.w, bases()) == MemStatus::NoSpace && full.w.count() == 0);
}

void test_sample_pattern() {
  uint32_t d[9];
  gen8_sample_pattern(d);
  // Bytes: X nibble high, Y nibble low, positions x16.
  // 8x samples 4..7: (3,13) (1,7) (11,15) (15,1) -> 0x3d 0x17 0xbf 0xf1; samples 0..3: (9,5) (7,11) (13,9) (5,3) -> 0x95 0x7b 0xd9 0x53.
  // 4x: (6,2) (14,6) (2,10) (10,14) -> 0x62 0xe6 0x2a 0xae; 2x: (12,12) (4,4) -> 0xcc 0x44; 1x: (8,8) -> 0x88.
  CHECK(d[0] == 0x791c0007 && d[1] == 0 && d[2] == 0 && d[3] == 0 && d[4] == 0);
  CHECK(d[5] == 0xf1bf173d);
  CHECK(d[6] == 0x53d97b95);
  CHECK(d[7] == 0xae2ae662);
  CHECK(d[8] == 0x008844cc);
  CHECK(gen8_sample_positions(3) == nullptr && gen8_sample_positions(16) == nullptr);
  CHECK(gen8_sample_positions(1)[0].x16 == 8 && gen8_sample_positions(8)[7].y16 == 1);
}

void test_push_constants() {
  Buffer b(100);
  CHECK(IntelGen8ContextSetup::emit_push_constant_allocation(b.w) == MemStatus::Ok);
  const std::vector<uint32_t> got = b.written();
  CHECK(got.size() == 10 + 55);
  CHECK(slice_equal(got, 0, {0x79120000, 0x00000006, 0x79130000, 0x00060006, 0x79140000, 0x000c0006, 0x79150000, 0x00120006, 0x79160000,
                             0x00180008}));
  const uint32_t constant[5] = {0x78150009, 0x78190009, 0x781a0009, 0x78160009, 0x78170009};
  for (uint32_t i = 0; i < 5; ++i) {
    CHECK(got[10 + 11 * i] == constant[i]);
    for (uint32_t k = 1; k < 11; ++k) CHECK(got[10 + 11 * i + k] == 0);
  }
  Buffer full(64);
  CHECK(IntelGen8ContextSetup::emit_push_constant_allocation(full.w) == MemStatus::NoSpace && full.w.count() == 0 && full.untouched_from(0));
}

void test_render_setup() {
  Gen8RenderContextSetup s;
  s.l3_cntlreg = 0x60000060;   // row 1: URB 48 << 1, ALL 48 << 25
  s.bases = bases();
  s.scratch = 0x1000;
  Buffer b(400);
  CHECK(IntelGen8ContextSetup::emit_render(b.w, s) == MemStatus::Ok);
  const std::vector<uint32_t> g = b.written();
  size_t at = 0;
  // Step 1: rule 8 then PIPELINE_SELECT 3D.
  CHECK(slice_equal(g, at, {PC, RT | DEPTH_FLUSH | DC | CS, 0, 0, 0, 0}));
  at += 6;
  CHECK(slice_equal(g, at, {PC, TEX_INV | CONST_INV | STATE_INV | INST_INV | CS | SCOREBOARD, 0, 0, 0, 0}));
  at += 6;
  CHECK(slice_equal(g, at, {0x69040000}));
  at += 1;
  // Step 2: the 11.3 change sequence.
  CHECK(slice_equal(g, at, {PC, DC | CS, 0, 0, 0, 0}));
  at += 6;
  CHECK(slice_equal(g, at, {PC, TEX_INV | CONST_INV | INST_INV | STATE_INV | CS | SCOREBOARD, 0, 0, 0, 0}));
  at += 6;
  CHECK(slice_equal(g, at, {PC, DC | CS, 0, 0, 0, 0}));
  at += 6;
  CHECK(slice_equal(g, at, {0x11000001, 0x7034, 0x60000060}));
  at += 3;
  // Step 3: end-of-pipe sync, SBA, invalidate, STATE_SIP.
  CHECK(slice_equal(g, at, {PC, RT | DEPTH_FLUSH | DC | CS | WRITE_IMM, 0x1000, 0, 0, 0}));
  at += 6;
  CHECK(g[at] == 0x6101000e && g[at + 4] == 0x781 && g[at + 5] == 1);
  at += 16;
  CHECK(slice_equal(g, at, {PC, TEX_INV | CONST_INV | STATE_INV | CS | SCOREBOARD, 0, 0, 0, 0}));
  at += 6;
  CHECK(slice_equal(g, at, {0x61020001, 0, 0}));
  at += 3;
  // Step 4: INSTPM.
  CHECK(slice_equal(g, at, {0x11000001, 0x20c0, 0x00400040}));
  at += 3;
  // Step 5: drawing rectangle.
  CHECK(slice_equal(g, at, {0x79000002, 0, 0xffffffff, 0}));
  at += 4;
  // Step 6: sample pattern.
  CHECK(g[at] == 0x791c0007 && g[at + 8] == 0x008844cc);
  at += 9;
  // Step 7: zeroed packets.
  CHECK(slice_equal(g, at, {0x790a0001, 0, 0, 0x784c0000, 0, 0x78520003, 0, 0, 0, 0, 0x79060000, 0}));
  at += 12;
  // Step 8.
  CHECK(g[at] == 0x79120000 && g[at + 9] == 0x00180008);
  at += 65;
  CHECK(at == g.size());

  // Every failure writes nothing more than the writer's state allows: a short buffer fails with NoSpace.
  for (uint32_t n : {0u, 5u, 13u, 40u, 100u, 150u, static_cast<uint32_t>(at - 1)}) {
    Buffer small(n);
    CHECK(IntelGen8ContextSetup::emit_render(small.w, s) == MemStatus::NoSpace);
  }
  Gen8RenderContextSetup bad = s;
  bad.scratch = 0x1004;
  Buffer c(400);
  CHECK(IntelGen8ContextSetup::emit_render(c.w, bad) == MemStatus::BadArgument && c.w.count() == 0);
  bad = s;
  bad.bases.mocs = 0;
  Buffer d(400);
  CHECK(IntelGen8ContextSetup::emit_render(d.w, bad) == MemStatus::BadArgument);
}

void test_compute_setup() {
  Gen8ComputeContextSetup s;
  s.l3_cntlreg = 0x60000021;   // row 6 Broadwell: SLM enable, URB 16 << 1, ALL 48 << 25
  s.bases = bases();
  s.scratch = 0x2000;
  Buffer b(200);
  CHECK(IntelGen8ContextSetup::emit_compute(b.w, s) == MemStatus::Ok);
  const std::vector<uint32_t> g = b.written();
  size_t at = 12;   // the two rule-8 PIPE_CONTROLs
  // 16.3: an empty 3DSTATE_CC_STATE_POINTERS, then PIPELINE_SELECT GPGPU.
  CHECK(slice_equal(g, at, {0x780e0000, 0, 0x69040002}));
  at += 3 + 18;
  CHECK(slice_equal(g, at, {0x11000001, 0x7034, 0x60000021}));
  at += 3;
  CHECK(slice_equal(g, at, {PC, RT | DEPTH_FLUSH | DC | CS | WRITE_IMM, 0x2000, 0, 0, 0}));
  at += 6 + 16;
  CHECK(slice_equal(g, at, {PC, TEX_INV | CONST_INV | STATE_INV | CS | SCOREBOARD, 0, 0, 0, 0}));
  at += 6;
  CHECK(at == g.size());   // no STATE_SIP, no 3D packets
}

// ---------------------------------------------------------------- 11.6 scratch, 11.5 buffers
void test_scratch() {
  uint32_t f = 99;
  CHECK(gen8_scratch_field(1024, &f) && f == 0);
  CHECK(gen8_scratch_field(2048, &f) && f == 1);
  CHECK(gen8_scratch_field(2u << 20, &f) && f == 11);
  CHECK(!gen8_scratch_field(512, &f) && !gen8_scratch_field(3072, &f) && !gen8_scratch_field(4u << 20, &f) && !gen8_scratch_field(0, &f));
  uint64_t total = 0;
  CHECK(gen8_scratch_buffer_bytes(4096, 42 * 3, &total) && total == 4096ull * 126);
  CHECK(!gen8_scratch_buffer_bytes(4096, 0, &total) && !gen8_scratch_buffer_bytes(5000, 10, &total));
}

void test_vertex_buffers() {
  Gen8VertexBuffer vb[2];
  vb[0] = {0, 16, false, 0x78, 0x123456789000ull, 4096};
  vb[1] = {5, 2048, true, 0x18, 0, 0};
  Buffer b(20);
  CHECK(emit_vertex_buffers(b.w, ArrayView<const Gen8VertexBuffer>(vb, 2)) == MemStatus::Ok);
  // DW0 length = 9 - 2 = 7. Element: index << 26 | MOCS << 16 | address modify 1 << 14 | null 1 << 13 | pitch.
  CHECK(equal(b.written(), {0x78080007, 0x00784010, 0x56789000, 0x1234, 4096, 0x14186800, 0, 0, 0}));
  Gen8VertexBuffer bad[2] = {vb[0], vb[0]};
  Buffer c(20);
  CHECK(emit_vertex_buffers(c.w, ArrayView<const Gen8VertexBuffer>(bad, 2)) == MemStatus::BadArgument && c.w.count() == 0);   // same index
  Gen8VertexBuffer pitch = vb[0];
  pitch.pitch = 2049;
  CHECK(emit_vertex_buffers(c.w, ArrayView<const Gen8VertexBuffer>(&pitch, 1)) == MemStatus::BadArgument);
  Gen8VertexBuffer slot = vb[0];
  slot.index = 33;
  CHECK(emit_vertex_buffers(c.w, ArrayView<const Gen8VertexBuffer>(&slot, 1)) == MemStatus::BadArgument);
  Gen8VertexBuffer mocs = vb[0];
  mocs.mocs = 0;
  CHECK(emit_vertex_buffers(c.w, ArrayView<const Gen8VertexBuffer>(&mocs, 1)) == MemStatus::BadArgument);
  CHECK(emit_vertex_buffers(c.w, ArrayView<const Gen8VertexBuffer>()) == MemStatus::BadArgument);
  Buffer small(8);
  CHECK(emit_vertex_buffers(small.w, ArrayView<const Gen8VertexBuffer>(vb, 2)) == MemStatus::NoSpace && small.untouched_from(0));
  CHECK(gen8_vertex_element_offset_ok(2047) && !gen8_vertex_element_offset_ok(2048));

  Buffer ib(5);
  CHECK(emit_index_buffer(ib.w, Gen8IndexFormat::Dword, 0x78, 0x100002000ull, 600) == MemStatus::Ok);
  CHECK(equal(ib.written(), {0x780a0003, 0x278, 0x2000, 1, 600}));
  Buffer ib2(5);
  CHECK(emit_index_buffer(ib2.w, Gen8IndexFormat::Word, 0, 0, 0) == MemStatus::BadArgument && ib2.w.count() == 0);
}

void test_vf_cache() {
  Gen8VfCacheTracker t;
  CHECK(t.bind(0, 0x100000000ull));   // never bound: counts as changed
  CHECK(t.invalidate_pending());
  Buffer b(12);
  CHECK(t.emit_if_needed(b.w, 0x3000) == MemStatus::Ok);
  // VF invalidate + CS stall; rule 3 adds the write immediate to the scratch address.
  CHECK(equal(b.written(), {PC, VF_INV | CS | WRITE_IMM, 0x3000, 0, 0, 0}));
  CHECK(!t.invalidate_pending());
  CHECK(!t.bind(0, 0x1ffff0000ull));   // same bits 47:32: no flush
  CHECK(!t.invalidate_pending());
  Buffer none(12);
  CHECK(t.emit_if_needed(none.w, 0x3000) == MemStatus::Ok && none.w.count() == 0);
  CHECK(t.bind(0, 0x200000000ull));    // bit 33 changes
  CHECK(t.bind(Gen8VfCacheTracker::kIndexSlot, 0x10ull));
  CHECK(!t.bind(34, 0));               // no such slot
  Buffer small(5);
  CHECK(t.emit_if_needed(small.w, 0x3000) == MemStatus::NoSpace && t.invalidate_pending());
  Buffer badscratch(12);
  CHECK(t.emit_if_needed(badscratch.w, 0x3004) == MemStatus::BadArgument && t.invalidate_pending() && badscratch.w.count() == 0);
  t.reset();
  CHECK(!t.invalidate_pending() && t.bind(0, 0x200000000ull));
}

void test_primitive() {
  Gen8Draw d;
  d.topology = 4;   // TRILIST
  d.indexed = true;
  d.vertex_count = 36;
  d.start_vertex = 6;
  d.instance_count = 2;
  d.start_instance = 1;
  d.base_vertex = -3;
  Buffer b(7);
  CHECK(emit_primitive(b.w, d) == MemStatus::Ok);
  CHECK(equal(b.written(), {0x7b000005, 0x104, 36, 6, 2, 1, 0xfffffffd}));
  d.indirect = true;
  d.predicated = true;
  Buffer c(7);
  CHECK(emit_primitive(c.w, d) == MemStatus::Ok);
  CHECK(equal(c.written(), {0x7b000505, 0x104, 0, 0, 0, 0, 0}));
  d.topology = 0x40;
  Buffer e(7);
  CHECK(emit_primitive(e.w, d) == MemStatus::BadArgument && e.w.count() == 0);

  Buffer ind(40);
  CHECK(emit_indirect_draw_parameters(ind.w, 0x5000, true) == MemStatus::Ok);
  // MI_LOAD_REGISTER_MEM (PPGTT): 0x14800002, register, address low, high.
  CHECK(equal(ind.written(), {0x14800002, 0x2434, 0x5000, 0, 0x14800002, 0x2438, 0x5004, 0, 0x14800002, 0x2430, 0x5008, 0, 0x14800002, 0x2440,
                              0x500c, 0, 0x14800002, 0x243c, 0x5010, 0}));
  Buffer ind2(40);
  CHECK(emit_indirect_draw_parameters(ind2.w, 0x6000, false) == MemStatus::Ok);
  CHECK(equal(ind2.written(), {0x14800002, 0x2434, 0x6000, 0, 0x14800002, 0x2438, 0x6004, 0, 0x14800002, 0x2430, 0x6008, 0, 0x14800002, 0x243c,
                               0x600c, 0, 0x11000001, 0x2440, 0}));
  Buffer ind3(40);
  CHECK(emit_indirect_draw_parameters(ind3.w, 0x6002, false) == MemStatus::BadArgument && ind3.w.count() == 0);
  Buffer ind4(18);
  CHECK(emit_indirect_draw_parameters(ind4.w, 0x6000, false) == MemStatus::NoSpace && ind4.untouched_from(0));
}

// ---------------------------------------------------------------- 11.5 depth
Gen8DepthStencil depth_state() {
  Gen8DepthStencil s;
  s.mocs = 0x78;
  s.depth.type = Gen8SurfaceType::Surface2D;
  s.depth.format = Gen8DepthFormat::D24UnormX8;
  s.depth.width = 1920;
  s.depth.height = 1080;
  s.depth.depth = 1;
  s.depth.pitch = 7680;
  s.depth.address = 0x140000000ull;
  s.depth.qpitch = 0;
  s.depth.depth_write = true;
  s.depth.hiz = true;
  s.depth.hiz_pitch = 512;
  s.depth.hiz_address = 0x150000000ull;
  s.stencil.enabled = true;
  s.stencil.write = true;
  s.stencil.pitch = 2048;
  s.stencil.address = 0x160000000ull;
  s.clear_value_bits = 0x3f800000;   // 1.0
  s.clear_value_valid = true;
  return s;
}

void test_depth_stencil() {
  Buffer b(21);
  CHECK(emit_depth_stencil(b.w, depth_state()) == MemStatus::Ok);
  // DW1: 2D << 29 | depth write 1 << 28 | stencil write 1 << 27 | HiZ 1 << 22 | D24 3 << 18 | 7679.
  // DW4: 1079 << 18 | 1919 << 4. DW5: MOCS. DW7: 0. HiZ DW1: 0x78 << 25 | 511. Stencil DW1: 1 << 31 | 0x78 << 22 | (4096 - 1).
  CHECK(equal(b.written(), {0x78050006, 0x384c1dff, 0x40000000, 1, 0x10dc77f0, 0x78, 0, 0,
                            0x78070003, 0xf00001ff, 0x50000000, 1, 0,
                            0x78060003, 0x9e000fff, 0x60000000, 1, 0,
                            0x78040001, 0x3f800000, 1}));
  Gen8DepthStencil null;
  null.mocs = 0x78;
  Buffer c(21);
  CHECK(emit_depth_stencil(c.w, null) == MemStatus::Ok);
  CHECK(equal(c.written(), {0x78050006, 0xe0040000, 0, 0, 0, 0x78, 0, 0, 0x78070003, 0, 0, 0, 0, 0x78060003, 0, 0, 0, 0, 0x78040001, 0, 0}));
  Gen8DepthStencil bad = depth_state();
  bad.depth.width = 16385;
  Buffer d(21);
  CHECK(emit_depth_stencil(d.w, bad) == MemStatus::BadArgument && d.w.count() == 0);
  bad = depth_state();
  bad.mocs = 0;
  CHECK(emit_depth_stencil(d.w, bad) == MemStatus::BadArgument);
  bad = depth_state();
  bad.stencil.pitch = 0;
  CHECK(emit_depth_stencil(d.w, bad) == MemStatus::BadArgument);
  bad = null;
  bad.depth.hiz = true;   // HiZ without a depth buffer
  CHECK(emit_depth_stencil(d.w, bad) == MemStatus::BadArgument);
  bad = depth_state();
  bad.stencil.enabled = false;   // stencil writes without a stencil buffer
  CHECK(emit_depth_stencil(d.w, bad) == MemStatus::BadArgument);
}

void test_hiz_op() {
  Gen8HizOp op;
  op.kind = Gen8HizOpKind::Clear;
  op.clear_depth = true;
  op.full_surface = true;
  op.x0 = 0;
  op.y0 = 0;
  op.x1 = 1920;
  op.y1 = 1080;
  op.samples = 4;
  op.cc_viewport = 0x40;
  op.buffers = depth_state();
  op.scratch = 0x8000;
  Buffer b(100);
  CHECK(emit_hiz_op(b.w, op) == MemStatus::Ok);
  const std::vector<uint32_t> g = b.written();
  CHECK(g.size() == 2 + 2 + 2 + 21 + 5 + 6 + 5);
  CHECK(slice_equal(g, 0, {0x780d0000, 2 << 1, 0x78230000, 0x40, 0x78140000, 0}));
  CHECK(g[6] == 0x78050006 && g[24] == 0x78040001);
  // WM_HZ_OP: depth clear 1 << 30 | full surface 1 << 25 | samples log2 2 << 13; rectangle; sample mask 0xffff.
  CHECK(slice_equal(g, 27, {0x78520003, 0x42004000, 0, (1080u << 16) | 1920, 0xffff}));
  CHECK(slice_equal(g, 32, {PC, WRITE_IMM, 0x8000, 0, 0, 0}));
  CHECK(slice_equal(g, 38, {0x78520003, 0, 0, 0, 0}));

  // Stencil clear and resolves: no viewport pointer.
  Gen8HizOp st = op;
  st.clear_depth = false;
  st.clear_stencil = true;
  st.stencil_value = 0x5a;
  st.full_surface = false;
  st.samples = 1;
  Buffer s(100);
  CHECK(emit_hiz_op(s.w, st) == MemStatus::Ok);
  CHECK(s.written().size() == 2 + 2 + 21 + 5 + 6 + 5);
  CHECK(slice_equal(s.written(), 0, {0x780d0000, 0, 0x78140000, 0}));
  CHECK(s.written()[25] == 0x78520003 && s.written()[26] == 0x805a0000);
  Gen8HizOp res = op;
  res.kind = Gen8HizOpKind::DepthResolve;
  Buffer r(100);
  CHECK(emit_hiz_op(r.w, res) == MemStatus::Ok && r.written()[26] == (0x10000000u | (2u << 13)));
  res.kind = Gen8HizOpKind::HizResolve;
  Buffer r2(100);
  CHECK(emit_hiz_op(r2.w, res) == MemStatus::Ok && r2.written()[26] == (0x08000000u | (2u << 13)));

  // Refusals: nothing written.
  auto refused = [](const Gen8HizOp& o) {
    Buffer x(100);
    return emit_hiz_op(x.w, o) == MemStatus::BadArgument && x.w.count() == 0;
  };
  Gen8HizOp bad = op;
  bad.buffers.clear_value_bits = 0x3f800001;   // just above 1.0
  CHECK(refused(bad));
  bad.buffers.clear_value_bits = 0xbf800000;   // -1.0
  CHECK(refused(bad));
  bad.buffers.clear_value_bits = 0x80000000;   // -0 is in [0, 1]
  CHECK(!refused(bad));
  bad = op;
  bad.buffers.depth.hiz = false;
  CHECK(refused(bad));
  bad = op;
  bad.clear_depth = false;
  CHECK(refused(bad));   // a clear of nothing
  bad = op;
  bad.x1 = 0;
  CHECK(refused(bad));
  bad = op;
  bad.samples = 3;
  CHECK(refused(bad));
  bad = op;
  bad.cc_viewport = 0x44;
  CHECK(refused(bad));
  bad = st;
  bad.buffers.stencil.enabled = false;
  bad.buffers.stencil.write = false;
  CHECK(refused(bad));
  // D16 partial clear at one sample: 8x4 aligned only.
  Gen8HizOp d16 = op;
  d16.buffers.depth.format = Gen8DepthFormat::D16Unorm;
  d16.full_surface = false;
  d16.samples = 1;
  d16.x0 = 8;
  d16.y0 = 4;
  d16.x1 = 64;
  d16.y1 = 32;
  CHECK(!refused(d16));
  d16.x1 = 63;
  CHECK(refused(d16));
  d16.x1 = 64;
  d16.y0 = 2;
  CHECK(refused(d16));
  d16.full_surface = true;
  CHECK(!refused(d16));
  d16.full_surface = false;
  d16.samples = 2;
  CHECK(!refused(d16));
  Buffer small(40);
  CHECK(emit_hiz_op(small.w, op) == MemStatus::NoSpace && small.untouched_from(0));
}

// ---------------------------------------------------------------- queries, limits, PMA
void test_queries_and_limits() {
  CHECK(gen8_ps_invocations(Gen8Platform::Broadwell, 400) == 100);
  CHECK(gen8_ps_invocations(Gen8Platform::Cherryview, 400) == 400);
  CHECK(gen8_push_constant_alloc_ok(24, 8) && !gen8_push_constant_alloc_ok(24, 9) && !gen8_push_constant_alloc_ok(1, 2) &&
        !gen8_push_constant_alloc_ok(30, 4));
  CHECK(gen8_sampler_mip_filter_ok(true, 0) && !gen8_sampler_mip_filter_ok(true, 1) && gen8_sampler_mip_filter_ok(false, 3));
}

void test_pma() {
  Gen8PmaState s;
  s.depth_buffer = s.hiz = s.depth_test = s.ps_valid = true;
  s.ps_computes_depth = true;
  CHECK(gen8_pma_fix_wanted(s));
  Gen8PmaState t = s;
  t.ps_computes_depth = false;
  CHECK(!gen8_pma_fix_wanted(t));      // no kill, no computed depth
  t.ps_kills = true;
  CHECK(!gen8_pma_fix_wanted(t));      // kills but writes nothing
  t.stencil_write = true;
  CHECK(gen8_pma_fix_wanted(t));
  t.stencil_write = false;
  t.depth_write = true;
  t.ps_kills = false;
  t.alpha_to_coverage = true;
  CHECK(gen8_pma_fix_wanted(t));
  t.alpha_to_coverage = false;
  t.alpha_test = true;
  CHECK(gen8_pma_fix_wanted(t));
  t.alpha_test = false;
  t.ps_omask = true;
  CHECK(gen8_pma_fix_wanted(t));
  for (int which = 0; which < 7; ++which) {
    Gen8PmaState u = s;
    switch (which) {
      case 0: u.depth_buffer = false; break;
      case 1: u.hiz = false; break;
      case 2: u.depth_test = false; break;
      case 3: u.ps_valid = false; break;
      case 4: u.ps_early_tests = true; break;
      case 5: u.hiz_op = true; break;
      default: u.force_thread_dispatch = true; break;
    }
    CHECK(!gen8_pma_fix_wanted(u));
  }

  Gen8PmaFixTracker tr;
  Buffer none(20);
  CHECK(tr.update(none.w, false) == MemStatus::Ok && none.w.count() == 0);   // already clear in a fresh context
  Buffer on(20);
  CHECK(tr.update(on.w, true) == MemStatus::Ok && tr.enabled());
  CHECK(equal(on.written(), {PC, CS | DEPTH_FLUSH | RT, 0, 0, 0, 0, 0x11000001, 0x7004, 0x28002800, PC, DEPTH_STALL | DEPTH_FLUSH | RT, 0, 0, 0, 0}));
  Buffer again(20);
  CHECK(tr.update(again.w, true) == MemStatus::Ok && again.w.count() == 0);
  Buffer small(14);
  CHECK(tr.update(small.w, false) == MemStatus::NoSpace && tr.enabled() && small.untouched_from(0));
  Buffer off(20);
  CHECK(tr.update(off.w, false) == MemStatus::Ok && !tr.enabled());
  CHECK(off.written()[8] == 0x28000000);
}

// ---------------------------------------------------------------- 11.6 compute
Gen8ComputeDispatch dispatch() {
  Gen8ComputeDispatch p;
  p.kernel.kernel_offset = 0x1000;
  p.kernel.sampler_state = 0x200;
  p.kernel.sampler_count = 5;
  p.kernel.binding_table = 0x40;
  p.kernel.binding_table_entries = 3;
  p.kernel.simd = Gen8SimdSize::Simd16;
  p.kernel.local_x = 10;
  p.kernel.local_y = 10;
  p.kernel.local_z = 1;   // 100 invocations: 7 SIMD16 threads, last runs 4 channels
  p.kernel.per_thread_constant_registers = 1;
  p.kernel.cross_thread_constant_registers = 2;
  p.kernel.shared_local_memory_bytes = 5000;
  p.kernel.barrier = true;
  p.kernel.scratch_per_thread = 2048;
  p.threads_per_subslice = 56;
  p.subslices = 3;
  p.scratch_base = 0x7000000400ull;
  p.scratch_bytes = 2048ull * 56 * 3;
  p.curbe_offset = 0x800;
  p.descriptor_offset = 0x900;
  p.group_start[0] = 1;
  p.groups[0] = 8;
  p.groups[1] = 4;
  p.groups[2] = 2;
  return p;
}

void test_compute_shape() {
  Gen8ComputeShape s;
  CHECK(gen8_compute_shape(dispatch().kernel, 56, &s) == MemStatus::Ok);
  CHECK(s.invocations == 100 && s.threads == 7 && s.right_mask == 0xf);
  CHECK(s.curbe_registers == 10);   // 1 x 7 + 2 = 9, rounded up to even
  CHECK(s.slm_encoding == 2);       // 5000 bytes -> 8 KiB
  Gen8ComputeKernel k = dispatch().kernel;
  k.local_x = 16;
  k.local_y = 1;
  CHECK(gen8_compute_shape(k, 56, &s) == MemStatus::Ok && s.threads == 1 && s.right_mask == 0xffff);
  k.simd = Gen8SimdSize::Simd32;
  k.local_x = 64;
  CHECK(gen8_compute_shape(k, 56, &s) == MemStatus::Ok && s.threads == 2 && s.right_mask == 0xffffffffu);
  k.simd = Gen8SimdSize::Simd8;
  k.local_x = 8 * 65;   // 65 threads: above the width counter
  CHECK(gen8_compute_shape(k, 128, &s) == MemStatus::BadArgument);
  k.local_x = 8 * 43;   // 43 threads: above a 42-thread subslice
  CHECK(gen8_compute_shape(k, 42, &s) == MemStatus::BadArgument);
  k.local_x = 0;
  CHECK(gen8_compute_shape(k, 42, &s) == MemStatus::BadArgument);
  k = dispatch().kernel;
  k.shared_local_memory_bytes = (64u << 10) + 1;
  CHECK(gen8_compute_shape(k, 56, &s) == MemStatus::BadArgument);
  k.shared_local_memory_bytes = 64u << 10;
  CHECK(gen8_compute_shape(k, 56, &s) == MemStatus::Ok && s.slm_encoding == 16);
  k.shared_local_memory_bytes = 1;
  CHECK(gen8_compute_shape(k, 56, &s) == MemStatus::Ok && s.slm_encoding == 1);
  k.local_x = 0xffffffffu;
  k.local_y = 0xffffffffu;
  CHECK(gen8_compute_shape(k, 56, &s) == MemStatus::BadArgument);   // overflow
}

void test_compute_dispatch() {
  uint32_t idd[8];
  Buffer b(100);
  CHECK(IntelGen8Compute::emit_dispatch(b.w, dispatch(), idd) == MemStatus::Ok);
  // INTERFACE_DESCRIPTOR_DATA: kernel; sampler count (5+3)/4 = 2 << 2 | pointer; BT pointer | entries; read length 1 << 16;
  // threads 7 | SLM 2 << 16 | barrier 1 << 21; cross-thread 2.
  CHECK(idd[0] == 0x1000 && idd[1] == 0 && idd[2] == 0 && idd[3] == 0x208 && idd[4] == 0x43 && idd[5] == 0x10000 &&
        idd[6] == (7u | (2u << 16) | (1u << 21)) && idd[7] == 2);
  const std::vector<uint32_t> g = b.written();
  CHECK(g.size() == 6 + 9 + 4 + 4 + 15 + 2);
  CHECK(slice_equal(g, 0, {PC, CS | SCOREBOARD, 0, 0, 0, 0}));
  // MEDIA_VFE_STATE: scratch base | field 1; high; max threads 167 << 16 | URB entries 2 << 8 | reset timer | bypass gateway; 0;
  // URB entry size 2 << 16 | CURBE 10; scoreboard 0.
  CHECK(slice_equal(g, 6, {0x70000007, 0x00000401, 0x70, (167u << 16) | (2u << 8) | 0xc0, 0, 0x0002000a, 0, 0, 0}));
  CHECK(slice_equal(g, 15, {0x70010002, 0, 320, 0x800}));
  CHECK(slice_equal(g, 19, {0x70020002, 0, 32, 0x900}));
  // GPGPU_WALKER: SIMD16 1 << 30 | width 6; start X 1; X dim 8; Y 4; Z 2; right mask 0xf; bottom all.
  CHECK(slice_equal(g, 23, {0x7105000d, 0, 0, 0, 0x40000006, 1, 0, 8, 0, 0, 4, 0, 2, 0xf, 0xffffffff}));
  CHECK(slice_equal(g, 38, {0x70040000, 0}));

  // Indirect: three register loads before the walker, dimensions 0 in the walker, indirect bit.
  Gen8ComputeDispatch ind = dispatch();
  ind.indirect = true;
  ind.indirect_address = 0x9000;
  ind.predicated = true;
  ind.kernel.scratch_per_thread = 0;
  ind.kernel.per_thread_constant_registers = 0;
  ind.kernel.cross_thread_constant_registers = 0;   // no CURBE load
  Buffer c(100);
  CHECK(IntelGen8Compute::emit_dispatch(c.w, ind, idd) == MemStatus::Ok);
  const std::vector<uint32_t> h = c.written();
  CHECK(h.size() == 6 + 9 + 4 + 12 + 15 + 2);
  CHECK(h[7] == 0 && h[8] == 0 && h[11] == 0x00020000);   // no scratch, CURBE 0
  CHECK(h[15] == 0x70020002);
  CHECK(slice_equal(h, 19, {0x14800002, 0x2500, 0x9000, 0, 0x14800002, 0x2504, 0x9004, 0, 0x14800002, 0x2508, 0x9008, 0}));
  CHECK(slice_equal(h, 31, {0x7105050d, 0, 0, 0, 0x40000006, 1, 0, 0, 0, 0, 0, 0, 0, 0xf, 0xffffffff}));

  auto refused = [](const Gen8ComputeDispatch& p) {
    uint32_t d[8];
    Buffer x(100);
    return IntelGen8Compute::emit_dispatch(x.w, p, d) == MemStatus::BadArgument && x.w.count() == 0;
  };
  Gen8ComputeDispatch bad = dispatch();
  bad.scratch_bytes -= 1;
  CHECK(refused(bad));
  bad = dispatch();
  bad.scratch_base += 0x200;
  CHECK(refused(bad));
  bad = dispatch();
  bad.kernel.scratch_per_thread = 3000;
  CHECK(refused(bad));
  bad = dispatch();
  bad.kernel.kernel_offset = 0x1010;
  CHECK(refused(bad));
  bad = dispatch();
  bad.kernel.sampler_count = 17;
  CHECK(refused(bad));
  bad = dispatch();
  bad.curbe_offset = 0x804;
  CHECK(refused(bad));
  bad = dispatch();
  bad.groups[1] = 0;
  CHECK(refused(bad));
  bad = dispatch();
  bad.subslices = 0;
  CHECK(refused(bad));
  bad = dispatch();
  bad.indirect = true;
  bad.indirect_address = 0x9002;
  CHECK(refused(bad));
  Buffer small(39);
  CHECK(IntelGen8Compute::emit_dispatch(small.w, dispatch(), idd) == MemStatus::NoSpace && small.untouched_from(0));
}

}  // namespace

int main() {
  test_state_base_address();
  test_sample_pattern();
  test_push_constants();
  test_render_setup();
  test_compute_setup();
  test_scratch();
  test_vertex_buffers();
  test_vf_cache();
  test_primitive();
  test_depth_stencil();
  test_hiz_op();
  test_queries_and_limits();
  test_pma();
  test_compute_shape();
  test_compute_dispatch();
  if (g_failed) {
    printf("IntelGen8DrawTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8DrawTest: all passed\n");
  return 0;
}
