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

// The batch frame of the Gen4Gen5 unit (docs/Hardware/Intel/Gen4Gen5.md 11.1, 11.2, 11.15, 11.16): STATE_BASE_ADDRESS per generation,
// the prologue of 11.2, the draw-state block with its order (the Ironlake MI_FLUSH, the URB erratum padding, CONSTANT_BUFFER, the 965
// workaround), every refusal leaving the writer untouched, the flush tracker's decisions, the query snapshots and the timestamp
// arithmetic, and the fixed-point helpers. Expected dwords are worked out by hand from the document's field tables.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Pipeline.hpp"

using namespace hardware::intel_gen4;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Buffer {
  std::vector<uint32_t> space;
  IntelMemCommandWriter w;
  explicit Buffer(size_t n = 256) : space(n, 0xDEADBEEF), w(ArrayView<uint32_t>(space.data(), space.size())) {}
  uint32_t operator[](size_t i) const { return space[i]; }
};

constexpr uint32_t kMiFlushDword = 0x02000000;

void test_state_base_address() {
  BaseAddressSetting s;
  s.surface = 0x00123000;
  {
    Buffer b;
    CHECK(emit_state_base_address(GenIndex::Gen4, s, b.w) == MemStatus::Ok);
    CHECK(b.w.count() == 6);
    CHECK(b[0] == 0x61010004u && b[1] == 1u && b[2] == (0x00123000u | 1u) && b[3] == 1u && b[4] == 0xFFFFF001u && b[5] == 1u);
  }
  {
    Buffer b;
    CHECK(emit_state_base_address(GenIndex::G4x, s, b.w) == MemStatus::Ok && b.w.count() == 6 && b[0] == 0x61010004u);
  }
  {
    Buffer b;
    s.instruction = 0x00400000;
    CHECK(emit_state_base_address(GenIndex::Ironlake, s, b.w) == MemStatus::Ok);
    CHECK(b.w.count() == 8);
    CHECK(b[0] == 0x61010006u && b[1] == 1u && b[2] == 0x00123001u && b[3] == 1u && b[4] == 0x00400001u && b[5] == 0xFFFFF001u &&
          b[6] == 1u && b[7] == 1u);
    // No instruction base before Ironlake.
    Buffer c;
    CHECK(emit_state_base_address(GenIndex::G4x, s, c.w) == MemStatus::BadArgument && c.w.count() == 0);
    s.instruction = 0;
  }
  {
    Buffer b;
    s.surface = 0x00123040;   // not 4 KiB aligned
    CHECK(emit_state_base_address(GenIndex::Gen4, s, b.w) == MemStatus::BadArgument && b.w.count() == 0);
  }
  {
    std::vector<uint32_t> small(5);
    IntelMemCommandWriter w(ArrayView<uint32_t>(small.data(), small.size()));
    BaseAddressSetting t;
    CHECK(emit_state_base_address(GenIndex::Gen4, t, w) == MemStatus::NoSpace);
  }
}

void test_prologue() {
  for (GenIndex gen : {GenIndex::Gen4, GenIndex::G4x, GenIndex::Ironlake}) {
    Buffer b;
    BatchPrologue pro;
    pro.bases.surface = 0x10000;
    pro.statistics = true;
    CHECK(emit_batch_prologue(gen, pro, b.w) == MemStatus::Ok);
    CHECK(b.w.count() == prologue_dwords(gen));
    uint32_t i = 0;
    CHECK(b[i++] == kMiFlushDword);
    CHECK(b[i++] == (gen == GenIndex::Gen4 ? 0x61040000u : 0x69040000u));   // PIPELINE_SELECT 3D
    CHECK(b[i++] == 0x61020000u && b[i++] == 0u);                           // STATE_SIP 0
    if (gen != GenIndex::Gen4) {
      CHECK(b[i++] == 0x790A0001u && b[i++] == 0u && b[i++] == 0u);         // AA line parameters, all 0
    }
    CHECK(b[i++] == 0x79060000u && b[i++] == 0u);                           // poly stipple offset 0, 0
    CHECK(b[i] == (gen == GenIndex::Ironlake ? 0x61010006u : 0x61010004u));
    i += gen == GenIndex::Ironlake ? 8 : 6;
    CHECK(b[i] == ((gen == GenIndex::Gen4 ? 0x780B0000u : 0x680B0000u) | 1u));   // VF statistics enabled
    CHECK(i + 1 == b.w.count());
  }
  // Refusals write nothing.
  Buffer b;
  BatchPrologue bad;
  bad.bases.instruction = 0x1000;
  CHECK(emit_batch_prologue(GenIndex::Gen4, bad, b.w) == MemStatus::BadArgument && b.w.count() == 0);
  std::vector<uint32_t> small(10);
  IntelMemCommandWriter w(ArrayView<uint32_t>(small.data(), small.size()));
  BatchPrologue ok;
  CHECK(emit_batch_prologue(GenIndex::Gen4, ok, w) == MemStatus::NoSpace && w.count() == 0);
}

DrawStateBlock sample_block(Group group) {
  DrawStateBlock blk;
  blk.units.vs = 0x20000;
  blk.units.clip_enable = true;
  blk.units.clip = 0x20040;
  blk.units.sf = 0x20080;
  blk.units.wm = 0x200C0;
  blk.units.cc = 0x20100;
  blk.binding.vs = 0x30020;
  blk.binding.ps = 0x30040;
  CHECK(allocate_urb(group, {2, 2, 2}, &blk.urb) == MemStatus::Ok);
  blk.curbe.valid = true;
  blk.curbe.address = 0x40000;
  blk.curbe.units = 2;
  return blk;
}

void test_draw_state() {
  StateBases bases;
  bases.surface = 0x30000;
  {
    // 965G: no flush before the pointers; the source-depth workaround after CONSTANT_BUFFER.
    Buffer b;
    DrawStateBlock blk = sample_block(Group::I965G);
    blk.curbe.kernel_reads_source_depth = true;
    CHECK(emit_draw_state(Group::I965G, bases, blk, 0, b.w) == MemStatus::Ok);
    CHECK(b[0] == 0x78000005u);
    CHECK(b[1] == 0x20000u && b[2] == 0u && b[3] == (0x20040u | 1u) && b[4] == 0x20080u && b[5] == 0x200C0u && b[6] == 0x20100u);
    CHECK(b[7] == 0x78010004u && b[8] == 0x20u && b[9] == 0 && b[10] == 0 && b[11] == 0 && b[12] == 0x40u);
    // URB_FENCE at batch dword 13: 13 & 15 = 13 > 12, so three MI_NOOPs pad to dword 16.
    CHECK(b[13] == 0 && b[14] == 0 && b[15] == 0 && b[16] == (0x60000001u | (0x3Fu << 8)));
    CHECK(b[19] == 0x60010000u && b[20] == (4u | (1u << 4)));
    CHECK(b[21] == 0x60020000u + 0x100u && b[22] == (0x40000u | 1u));   // valid, length = units - 1
    CHECK(b[23] == 0x79090000u && b[24] == 0u);                         // 3DSTATE_GLOBAL_DEPTH_OFFSET_CLAMP 0
    CHECK(b.w.count() == 25);
  }
  {
    // Ironlake: MI_FLUSH immediately before the pointers; no 965 workaround. Offset 3 into the batch moves the fence to dword 16.
    Buffer b;
    DrawStateBlock blk = sample_block(Group::Ironlake);
    blk.curbe.kernel_reads_source_depth = true;
    CHECK(emit_draw_state(Group::Ironlake, bases, blk, 3, b.w) == MemStatus::Ok);
    CHECK(b[0] == kMiFlushDword && b[1] == 0x78000005u && b[8] == 0x78010004u);
    // The writer's dword 14 is batch dword 17: no padding needed.
    CHECK(b[14] == (0x60000001u | (0x3Fu << 8)));
    CHECK(b[17] == 0x60010000u && b[19] == 0x60020100u && b.w.count() == 21);
  }
  {
    // GS enabled: the pointer carries the enable bit.
    Buffer b;
    DrawStateBlock blk = sample_block(Group::G45);
    blk.units.gs_enable = true;
    blk.units.gs = 0x20200;
    CHECK(emit_draw_state(Group::G45, bases, blk, 0, b.w) == MemStatus::Ok && b[2] == (0x20200u | 1u));
  }
  {
    // An invalid CURBE: CONSTANT_BUFFER with every field 0.
    Buffer b;
    DrawStateBlock blk = sample_block(Group::G45);
    blk.curbe = ConstantBufferSetting{};
    CHECK(emit_draw_state(Group::G45, bases, blk, 0, b.w) == MemStatus::Ok);
    CHECK(b[b.w.count() - 2] == 0x60020000u && b[b.w.count() - 1] == 0u);
  }
  // Refusals: nothing written.
  auto refused = [&](DrawStateBlock blk, Group group) {
    Buffer b;
    const MemStatus st = emit_draw_state(group, bases, blk, 0, b.w);
    return st == MemStatus::BadArgument && b.w.count() == 0;
  };
  DrawStateBlock blk = sample_block(Group::G45);
  DrawStateBlock x = blk;
  x.units.vs = 0x20010;   // not 32-byte aligned
  CHECK(refused(x, Group::G45));
  x = blk;
  x.units.cc = 0x20120;   // COLOR_CALC_STATE needs 64 bytes
  CHECK(refused(x, Group::G45));
  x = blk;
  x.units.gs_enable = true;   // enabled without a state
  CHECK(refused(x, Group::G45));
  x = blk;
  x.units.wm = 0;
  CHECK(refused(x, Group::G45));
  x = blk;
  x.binding.ps = 0x2FFE0;   // below the surface base
  CHECK(refused(x, Group::Ironlake));
  x = blk;
  x.curbe.units = 3;   // disagrees with the URB's CS entry size
  CHECK(refused(x, Group::G45));
  x = blk;
  x.curbe.address = 0x40020;   // not 64-byte aligned
  CHECK(refused(x, Group::G45));
  x = blk;
  x.urb.cs_rows = 0;
  x.curbe.units = 0;
  x.curbe.valid = false;
  CHECK(refused(x, Group::G45));
  {
    std::vector<uint32_t> small(20);
    IntelMemCommandWriter w(ArrayView<uint32_t>(small.data(), small.size()));
    CHECK(emit_draw_state(Group::G45, bases, blk, 0, w) == MemStatus::NoSpace && w.count() == 0);
  }
}

void test_flush_tracker() {
  // Render then sample: the render-cache flush. G4X adds the texture-cache flush; the 965 has none.
  {
    Buffer b;
    RenderFlushTracker t(GenIndex::G4x);
    CHECK(t.render_to(0x100000, b.w) == MemStatus::Ok && b.w.count() == 0);
    CHECK(t.sample_from(0x200000, b.w) == MemStatus::Ok && b.w.count() == 0);   // another surface: nothing
    CHECK(t.sample_from(0x100000, b.w) == MemStatus::Ok && b.w.count() == 4);
    CHECK(b[0] == (0x7A000002u | (1u << 12) | (1u << 10)));
    CHECK(t.sample_from(0x100000, b.w) == MemStatus::Ok && b.w.count() == 4);   // clean now
    CHECK(t.flushes_emitted() == 1);
  }
  {
    Buffer b;
    RenderFlushTracker t(GenIndex::Gen4);
    CHECK(t.render_to(0x100000, b.w) == MemStatus::Ok && t.sample_from(0x100000, b.w) == MemStatus::Ok);
    CHECK(b.w.count() == 4 && b[0] == (0x7A000002u | (1u << 12)));
  }
  {
    // 3D then BLT on the same surface, then BLT then 3D: MI_FLUSH each way.
    Buffer b;
    RenderFlushTracker t(GenIndex::Ironlake);
    CHECK(t.render_to(0x100000, b.w) == MemStatus::Ok);
    CHECK(t.blt_access(0x300000, false, b.w) == MemStatus::Ok && b.w.count() == 0);
    CHECK(t.blt_access(0x100000, true, b.w) == MemStatus::Ok && b.w.count() == 1 && b[0] == kMiFlushDword);
    CHECK(t.render_to(0x100000, b.w) == MemStatus::Ok && b.w.count() == 2 && b[1] == kMiFlushDword);
    CHECK(t.blt_access(0x400000, true, b.w) == MemStatus::Ok && b.w.count() == 2);
    CHECK(t.read_after_blt(0x400000, b.w) == MemStatus::Ok && b.w.count() == 3);
    CHECK(t.read_after_blt(0x400000, b.w) == MemStatus::Ok && b.w.count() == 3);
    // A BLT-written surface sampled: MI_FLUSH (not the PIPE_CONTROL).
    CHECK(t.blt_access(0x500000, true, b.w) == MemStatus::Ok && t.sample_from(0x500000, b.w) == MemStatus::Ok);
    CHECK(b.w.count() == 4 && b[3] == kMiFlushDword);
    t.reset();
    CHECK(t.flushes_emitted() == 0);
  }
  {
    // More surfaces than tracked: every later read flushes.
    Buffer b(1024);
    RenderFlushTracker t(GenIndex::G4x);
    for (uint32_t i = 0; i <= RenderFlushTracker::kTracked; ++i) CHECK(t.render_to(0x100000 + i * 0x10000, b.w) == MemStatus::Ok);
    CHECK(t.sample_from(0x900000, b.w) == MemStatus::Ok && b.w.count() == 4);
  }
  {
    // A full writer: the error is passed up and the surface stays pending.
    std::vector<uint32_t> none(2);
    IntelMemCommandWriter w(ArrayView<uint32_t>(none.data(), none.size()));
    RenderFlushTracker t(GenIndex::G4x);
    CHECK(t.render_to(0x100000, w) == MemStatus::Ok);
    CHECK(t.sample_from(0x100000, w) == MemStatus::NoSpace);
    Buffer b;
    CHECK(t.sample_from(0x100000, b.w) == MemStatus::Ok && b.w.count() == 4);
  }
}

void test_queries() {
  Buffer b;
  CHECK(emit_occlusion_snapshot(GenIndex::G4x, 0x80008, b.w) == MemStatus::Ok);
  CHECK(b[0] == (0x7A000002u | (2u << 14) | (1u << 13)) && b[1] == (0x80008u | 4u) && b[2] == 0 && b[3] == 0);
  CHECK(emit_timestamp_snapshot(GenIndex::Ironlake, 0x80010, b.w) == MemStatus::Ok);
  CHECK(b[4] == (0x7A000002u | (3u << 14)) && b[5] == (0x80010u | 4u));
  CHECK(emit_occlusion_snapshot(GenIndex::G4x, 0x80004, b.w) == MemStatus::BadArgument);
  CHECK(emit_timestamp_snapshot(GenIndex::G4x, 0, b.w) == MemStatus::BadArgument);
  CHECK(b.w.count() == 8);
  CHECK(occlusion_result(100, 350) == 250);

  uint64_t ns = 0;
  // G4X: upper dword in 1024 ns ticks; the low dword is ignored.
  CHECK(timestamp_delta_ns(Group::G45, 0, (uint64_t{10} << 32) | 0xFFF00000u, uint64_t{13} << 32, &ns) == MemStatus::Ok && ns == 3 * 1024);
  // Ironlake: 1000 ns, the 32-bit wrap of the upper dword.
  CHECK(timestamp_delta_ns(Group::Ironlake, 0, uint64_t{0xFFFFFFFEu} << 32, uint64_t{1} << 32, &ns) == MemStatus::Ok && ns == 3000);
  // 965: FSB / 4; an 800 MHz FSB ticks at 200 MHz, 5 ns per tick; the 36-bit wrap.
  CHECK(timestamp_delta_ns(Group::I965G, 800'000'000, 1000, 3000, &ns) == MemStatus::Ok && ns == 10000);
  CHECK(timestamp_delta_ns(Group::I965GM, 800'000'000, (uint64_t{1} << 36) - 10, 10, &ns) == MemStatus::Ok && ns == 100);
  // The largest 36-bit difference does not overflow: (2^36 - 1) * 5 ns.
  CHECK(timestamp_delta_ns(Group::I965G, 800'000'000, 0, (uint64_t{1} << 36) - 1, &ns) == MemStatus::Ok &&
        ns == ((uint64_t{1} << 36) - 1) * 5);
  CHECK(timestamp_delta_ns(Group::I965G, 0, 0, 1, &ns) == MemStatus::Unsupported && ns == 0);
}

void test_fixed_point() {
  CHECK(to_ufixed(1.5f, 1, 15) == 3 && to_ufixed(100.0f, 1, 15) == 15 && to_ufixed(-1.0f, 1, 15) == 0);
  CHECK(to_ufixed(__builtin_nanf(""), 3, 2047) == 0 && to_ufixed(1.0f, 3, 2047) == 8);
  CHECK(to_sfixed(-16.0f, 6, -1024, 1023) == -1024 && to_sfixed(0.5f, 6, -1024, 1023) == 32 && to_sfixed(-0.5f, 6, -1024, 1023) == -32);
  CHECK(to_sfixed(40.0f, 6, -1024, 1023) == 1023 && to_sfixed(__builtin_nanf(""), 6, -1024, 1023) == 0);
  CHECK(float_to_half(1.0f) == 0x3C00 && float_to_half(-2.0f) == 0xC000 && float_to_half(0.0f) == 0 && float_to_half(-0.0f) == 0x8000);
  CHECK(float_to_half(65504.0f) == 0x7BFF && float_to_half(1e6f) == 0x7C00 && float_to_half(__builtin_inff()) == 0x7C00);
  CHECK((float_to_half(__builtin_nanf("")) & 0x7C00) == 0x7C00 && (float_to_half(__builtin_nanf("")) & 0x3FF) != 0);
  CHECK(float_to_half(5.960464477539063e-8f) == 0x0001);   // the smallest subnormal half
  CHECK(float_to_half(6.103515625e-5f) == 0x0400);         // the smallest normal half
  CHECK(float_to_half(1.00048828125f) == 0x3C00);          // halfway between 1.0 and the next half: even (1.0)
  CHECK(float_to_half(1.00146484375f) == 0x3C02);          // halfway, odd below: rounds up to even
  uint32_t field = 0;
  CHECK(grf_count_field(16, &field) && field == 0 && grf_count_field(17, &field) && field == 1 && grf_count_field(128, &field) && field == 7);
  CHECK(!grf_count_field(0, &field) && !grf_count_field(129, &field));
  CHECK(scratch_space_code(0, &field) && field == 0 && scratch_space_code(1024, &field) && field == 0);
  CHECK(scratch_space_code(8192, &field) && field == 3 && !scratch_space_code(3000, &field) && !scratch_space_code(512, &field));
  CHECK(!scratch_space_code(1u << 22, &field));
  StateBases bases{0, 0x10000, 0x200000};
  uint32_t ptr = 0;
  CHECK(kernel_pointer(GenIndex::G4x, bases, 0x200040, &ptr) && ptr == 0x200040);
  CHECK(kernel_pointer(GenIndex::Ironlake, bases, 0x200040, &ptr) && ptr == 0x40);
  CHECK(!kernel_pointer(GenIndex::Ironlake, bases, 0x100000, &ptr) && !kernel_pointer(GenIndex::G4x, bases, 0x200020, &ptr));
  CHECK(surface_offset(bases, 0x10020, &ptr) && ptr == 0x20 && !surface_offset(bases, 0x10010, &ptr) && !surface_offset(bases, 0x20, &ptr));
  CHECK(general_pointer(bases, 0x40, 64, &ptr) && ptr == 0x40 && !general_pointer(bases, 0x20, 64, &ptr));
}

}  // namespace

int main() {
  test_state_base_address();
  test_prologue();
  test_draw_state();
  test_flush_tracker();
  test_queries();
  test_fixed_point();
  if (g_failed != 0) {
    printf("IntelGen4PipelineTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4PipelineTest: all passed\n");
  return 0;
}
