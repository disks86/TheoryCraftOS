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

// The pipeline state of docs/Hardware/Intel/Gen12XeLP.md 11.1 (context start-up, 3D and compute) and 11.5 (PIPE_CONTROL rules,
// CONSTANT_ALL, the new packets, vertex buffers, preemption and protected-content sequences), and the generated field layouts and
// accessors they are built on. Expected dwords are worked out by hand from the document and its companions.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPipeline.hpp"

using namespace hardware::intel_xelp;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(cond)                                                             \
  do {                                                                          \
    if (!(cond)) {                                                              \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                               \
    }                                                                           \
  } while (0)

static XeLpFeatures features_for(uint16_t device) {
  XeLpIdentity id;
  CHECK(identify(kIntelVendor, device, 0, &id));
  return features_of(id);
}

static const XeLpFeatures kTgl = features_for(0x9a49);
static const XeLpFeatures kAdlS = features_for(0x4680);
static const XeLpFeatures kDg1 = features_for(0x4905);
static constexpr uint64_t kScratch = 0x10000;

static void test_fields() {
  uint32_t d[3] = {};
  // A plain field: shifted in, its old value replaced, overflow refused.
  CHECK(put_field(d, Field{1, 4, 3, false}, 5) && d[1] == 0x50);
  CHECK(put_field(d, Field{1, 4, 3, false}, 2) && d[1] == 0x20);
  CHECK(!put_field(d, Field{1, 4, 3, false}, 8) && d[1] == 0x20);
  // An address across two dwords: low bits must be clear, placed as it is.
  CHECK(put_field(d, Field{1, 12, 52, true}, 0x123456789000ull) && d[1] == 0x56789020u && d[2] == 0x1234u);
  CHECK(get_field(d, Field{1, 12, 52, true}) == 0x123456789000ull);
  CHECK(!put_field(d, Field{1, 12, 52, true}, 0x123456789800ull));
  // Outside the view (truncated packet), degenerate fields.
  CHECK(!put_field(d, Field{2, 12, 52, true}, 0x1000) && get_field(d, Field{2, 12, 52, true}) == 0);
  CHECK(!put_field(d, Field{3, 0, 1, false}, 1) && !put_field(d, Field{0, 0, 0, false}, 0) && !put_field(d, Field{0, 40, 30, false}, 0));
  CHECK(put_field(ArrayView<uint32_t>(d, 2), Field{0, 0, 64, false}, ~0ull) && d[0] == ~0u && d[1] == ~0u);
  // Every single-bit flip of a value lands in exactly that bit of the field, and reads back.
  for (uint32_t bit = 0; bit < 46; ++bit) {
    uint32_t e[2] = {};
    const Field address{0, 2, 46, true};
    CHECK(put_field(e, address, uint64_t{1} << (bit + 2)) && get_field(e, address) == (uint64_t{1} << (bit + 2)));
  }
  CHECK(masked_field(pkt::gt_mode::kBindingTableAlignment, pkt::gt_mode::kBindingTableAlignmentMask, 1) == 0x04000400u);
  CHECK(masked_field(pkt::cs_chicken1::kReplayMode, pkt::cs_chicken1::kReplayModeMask, 0) == 0x00010000u);
}

static void test_generated_layouts() {
  // The generated headers against the facts of the main document and the hand constants of the wave 1 / earlier passes.
  CHECK(pkt::pipe_control::kHeader == xcmd::kPipeControl && pkt::pipe_control::kDwords == 6);
  CHECK(field_mask(pkt::pipe_control::kHDCPipelineFlushEnable) == xcmd::kPc0HdcPipelineFlush);
  CHECK(pkt::pipe_control::kCommandStreamerStallEnable.dword == 1 && field_mask(pkt::pipe_control::kCommandStreamerStallEnable) == xcmd::kPcCsStall);
  CHECK(pkt::pipe_control::kDepthStallEnable.shift == 13 && pkt::pipe_control::kProtectedMemoryEnable.shift == 22 &&
        pkt::pipe_control::kProtectedMemoryDisable.shift == 27 && pkt::pipe_control::kL3ReadOnlyCacheInvalidationEnable.shift == 10);
  CHECK(pkt::state3d_3d_mode::kHeader == k3dModeHeader && pkt::state_base_address::kDwords == 22);
  CHECK(pkt::pipeline_select::kHeader == 0x69040000u && pkt::state3d_constant_all::kHeader == 0x786d0000u);
  CHECK(pkt::state3d_depth_bounds::kHeader == 0x78710002u && pkt::state3d_primitive_replication::kHeader == 0x786c0004u);
  CHECK(pkt::state3d_so_buffer_index_0::kHeader == 0x78600006u && pkt::state3d_so_buffer_index_3::kHeader == 0x78630006u);
  CHECK(pkt::l3alloc::kOffset == kL3Alloc && pkt::gt_mode::kOffset == 0x7008 && pkt::ff_mode2::kOffset == 0x6604);
  CHECK(pkt::common_slice_chicken1::kOffset == 0x7010 && pkt::hiz_chicken::kOffset == 0x7018 && pkt::cs_debug_mode2::kOffset == 0x20d8);
  CHECK(pkt::cs_chicken1::kOffset == 0x2580);
  CHECK(pkt::render_surface_state::kDwords == 16 && pkt::render_surface_state::kAuxiliarySurfaceMode.dword == 6 &&
        pkt::render_surface_state::kClearValueAddress.dword == 12 && pkt::render_surface_state::kClearValueAddress.shift == 6);
}

// Expected PIPE_CONTROL of the start-up's first step.
static bool is_pc(const uint32_t* d, uint32_t dw0, uint32_t dw1, uint64_t address = 0) {
  return d[0] == (0x7a000004u | dw0) && d[1] == dw1 && d[2] == static_cast<uint32_t>(address) && d[3] == static_cast<uint32_t>(address >> 32) &&
         d[4] == 0 && d[5] == 0;
}
static bool is_lri(const uint32_t* d, uint32_t offset, uint32_t value) { return d[0] == 0x11000001u && d[1] == offset && d[2] == value; }

static void check_sba(const uint32_t* d) {
  // MOCS index 2 -> field 4.
  CHECK(d[0] == 0x61010014u);
  CHECK(d[1] == 0x41 && d[2] == 0 && d[3] == 0x00040000u);
  CHECK(d[4] == 0x41 && d[5] == 1 && d[6] == 0x41 && d[7] == 2 && d[8] == 0x41 && d[9] == 0 && d[10] == 0x41 && d[11] == 0);
  CHECK(d[12] == 0xfffff001u && d[13] == 0xfffff001u && d[14] == 0xfffff001u && d[15] == 0xfffff001u);
  CHECK(d[16] == 0x41 && d[17] == 1 && d[18] == 0xfffff000u && d[19] == 0x41 && d[20] == 2 && d[21] == 0xfffff000u);
}

static void test_startup_3d() {
  XeLpStartup s;
  s.bases.mocs = mocs_field(2);
  s.scratch_address = kScratch;
  uint32_t space[256] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  CHECK(emit_context_startup(w, kTgl, s) == MemStatus::Ok);
  CHECK(w.count() == 94);
  const uint32_t* d = space;
  // 1. CS stall + HDC pipeline flush, PIPELINE_SELECT 3D with mask 0x13 and DOP clock gate enable.
  CHECK(is_pc(d, 0x200, 0x00100000u));
  CHECK(d[6] == 0x69041310u);
  // 2. L3ALLOC default (URB 32, ALL 88).
  CHECK(is_lri(d + 7, 0xb134, 0xb0000040u));
  // 3. RT + depth + DC flush (+ depth stall), CS stall, post-sync immediate; SBA; texture + constant + state invalidate with HDC flush.
  CHECK(is_pc(d + 10, 0, 0x00107021u, kScratch));
  check_sba(d + 16);
  CHECK(is_pc(d + 38, 0x200, 0x0010440cu, kScratch));
  // 4 to 8.
  CHECK(is_lri(d + 44, 0x7008, 0x04000400u));
  CHECK(is_lri(d + 47, 0x20d8, 0x00100010u));
  CHECK(is_lri(d + 50, 0x6604, 0xe004e000u));
  CHECK(is_lri(d + 53, 0x7010, 0x40004000u));
  CHECK(is_lri(d + 56, 0x7018, 0x20002000u));
  // 9: a fully fused TGL GT2 needs no hash. 10: drawing rectangle, sample pattern, zeroed packets.
  CHECK(d[59] == 0x79000002u && d[60] == 0 && d[61] == 0xffffffffu && d[62] == 0);
  CHECK(d[63] == 0x791c0007u);
  CHECK(d[63 + 8] == 0x008844ccu);   // 2x (0.75, 0.75) (0.25, 0.25), 1x (0.5, 0.5)
  CHECK(d[63 + 7] == 0xae2ae662u);   // 4x
  CHECK(d[63 + 6] == 0x53d97b95u);   // 8x samples 0-3: (9,5) (7,11) (13,9) (5,3)
  CHECK(d[63 + 5] == 0xf1bf173du);   // 8x samples 4-7: (3,13) (1,7) (11,15) (15,1)
  CHECK(d[63 + 1] == 0xc75a7599u);   // 16x samples 0-3: (9,9) (7,5) (5,10) (12,7)
  CHECK(d[72] == 0x790a0001u && d[73] == 0 && d[74] == 0 && d[75] == 0x784c0000u && d[76] == 0 && d[77] == 0x78520003u);
  CHECK(d[78] == 0 && d[79] == 0 && d[80] == 0 && d[81] == 0 && d[82] == 0x79060000u && d[83] == 0);
  // 11: VS 0/6, HS 6/6, DS 12/6, GS 18/6, PS 24/8.
  CHECK(d[84] == 0x79120000u && d[85] == 0x00000006u && d[86] == 0x79130000u && d[87] == 0x00060006u);
  CHECK(d[88] == 0x79140000u && d[89] == 0x000c0006u && d[90] == 0x79150000u && d[91] == 0x00120006u);
  CHECK(d[92] == 0x79160000u && d[93] == 0x00180008u);

  // With an unbalanced fusing and the aux table: the hash packets before the drawing rectangle, the base load at the end.
  XeLpTopology topo;
  topo.dss_mask = 0x07;   // pipes 2, 1, 0 DSS
  CHECK(pixel_hash(topo, &s.hash) == MemStatus::Ok && s.hash.needed);
  s.aux_table = 0x40000;
  IntelMemCommandWriter w2{ArrayView<uint32_t>(space)};
  CHECK(emit_context_startup(w2, kTgl, s) == MemStatus::Ok && w2.count() == 94 + 16 + 5);
  CHECK(space[59] == kSubsliceHashTableHeader && space[73] == k3dModeHeader && space[75] == 0x79000002u);
  CHECK(space[110] == 0x11000003u && space[111] == 0x4200 && space[112] == 0x40000 && space[113] == 0x4204 && space[114] == 0);

  // DG1: full-way L3.
  s.hash = XeLpPixelHash{};
  s.aux_table = 0;
  IntelMemCommandWriter w3{ArrayView<uint32_t>(space)};
  CHECK(emit_context_startup(w3, kDg1, s) == MemStatus::Ok && is_lri(space + 7, 0xb134, 0x200));
}

static void test_startup_compute() {
  XeLpStartup s;
  s.pipeline = XeLpPipeline::Gpgpu;
  s.bases.mocs = mocs_field(2);
  s.scratch_address = kScratch;
  s.l3_config = 1;
  uint32_t space[256] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  CHECK(emit_context_startup(w, kTgl, s) == MemStatus::Ok && w.count() == 59);
  CHECK(is_pc(space, 0x200, 0x00100000u) && space[6] == 0x69041312u);
  CHECK(is_lri(space + 7, 0xb134, 0xd0000020u));
  CHECK(is_lri(space + 56, 0x7018, 0x20002000u));
  // Alder Lake: Wa_1607156449 puts a CS stall before each post-sync PIPE_CONTROL of the compute pipeline.
  IntelMemCommandWriter w2{ArrayView<uint32_t>(space)};
  CHECK(emit_context_startup(w2, kAdlS, s) == MemStatus::Ok && w2.count() == 71);
  CHECK(is_pc(space + 10, 0, 0x00100000u) && is_pc(space + 16, 0, 0x00107021u, kScratch) && space[22] == 0x61010014u);
  CHECK(is_pc(space + 44, 0, 0x00100000u) && is_pc(space + 50, 0x200, 0x0010440cu, kScratch));
  // The same on Alder Lake's 3D pipeline: no extra stall.
  s.pipeline = XeLpPipeline::Render3d;
  IntelMemCommandWriter w3{ArrayView<uint32_t>(space)};
  CHECK(emit_context_startup(w3, kAdlS, s) == MemStatus::Ok && w3.count() == 94);
}

static void test_startup_failures() {
  XeLpStartup good;
  good.bases.mocs = mocs_field(2);
  good.scratch_address = kScratch;
  uint32_t space[256] = {};
  auto status = [&](const XeLpStartup& s, const XeLpFeatures& f) {
    IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
    const MemStatus st = emit_context_startup(w, f, s);
    CHECK(st == MemStatus::Ok || w.count() == 0);   // nothing written on failure
    return st;
  };
  CHECK(status(good, kTgl) == MemStatus::Ok);
  XeLpStartup s = good;
  s.bases.mocs = 0;
  CHECK(status(s, kTgl) == MemStatus::BadArgument);
  s = good;
  s.bases.surface += 0x800;   // not 4 KiB aligned
  CHECK(status(s, kTgl) == MemStatus::BadArgument);
  s = good;
  s.bases.dynamic = uint64_t{1} << 48;
  CHECK(status(s, kTgl) == MemStatus::BadArgument);
  s = good;
  s.scratch_address = 0;
  CHECK(status(s, kTgl) == MemStatus::BadArgument);
  s.scratch_address = kScratch + 4;
  CHECK(status(s, kTgl) == MemStatus::BadArgument);
  s = good;
  s.l3_config = 2;
  CHECK(status(s, kTgl) == MemStatus::BadArgument);
  s.l3_config = 1;   // DG1 has only the full-way allocation
  CHECK(status(s, kDg1) == MemStatus::BadArgument);
  s = good;
  s.aux_table = 0x1000;
  CHECK(status(s, kTgl) == MemStatus::BadArgument);
  s = good;
  s.push_constants.size_kib[4] = 9;   // PS 24 + 9 > 32
  CHECK(status(s, kTgl) == MemStatus::BadArgument);
  s = good;
  s.push_constants.offset_kib[1] = 4;   // HS overlaps VS
  CHECK(status(s, kTgl) == MemStatus::BadArgument);
  s = good;
  s.pipeline = static_cast<XeLpPipeline>(1);
  CHECK(status(s, kTgl) == MemStatus::BadArgument);
  // No room: nothing written, the writer failed.
  const uint32_t rooms[] = {0u, 1u, 58u, 93u};
  for (uint32_t room : rooms) {
    IntelMemCommandWriter w{ArrayView<uint32_t>(space, room)};
    CHECK(emit_context_startup(w, kTgl, good) == MemStatus::NoSpace && w.count() == 0);
  }
  // One part at a time.
  uint32_t small[10] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(small, 8)};
  CHECK(emit_sample_pattern(w) == MemStatus::NoSpace && w.count() == 0);
  IntelMemCommandWriter w2{ArrayView<uint32_t>(small)};
  CHECK(emit_pipeline_select(w2, XeLpPipeline::Gpgpu, true) == MemStatus::Ok && w2.count() == 7);
  CHECK(small[1] == (0x00100000u | (1u << 12) | 1u | (1u << 13)) && small[6] == 0x69041312u);
  IntelMemCommandWriter w3{ArrayView<uint32_t>(small)};
  CHECK(emit_rhwo_optimization(w3, false) == MemStatus::Ok && is_lri(small, 0x7010, 0x40000000u));
}

static void test_pipe_control_rules() {
  XeLpPipeControl pc;
  pc.flags = xcmd::kPcDepthCacheFlush;
  CHECK(corrected_pipe_control(pc).flags == (xcmd::kPcDepthCacheFlush | xcmd::kPcDepthStall));
  pc.flags = xcmd::kPcConstantCacheInvalidate;
  CHECK(corrected_pipe_control(pc).dword0 == xcmd::kPc0HdcPipelineFlush &&
        corrected_pipe_control(pc).flags == xcmd::kPcConstantCacheInvalidate);
  pc.flags = 0;
  pc.dword0 = kPc0L3ReadOnlyInvalidate;
  CHECK(corrected_pipe_control(pc).flags == xcmd::kPcStateCacheInvalidate);

  uint32_t space[16] = {};
  XeLpPipeControl post;
  post.flags = kPcPostSyncImmediate;
  post.address = 0x2000;
  post.value = 0x1122334455667788ull;
  CHECK(!needs_cs_stall_before_post_sync(kTgl, XeLpPipeline::Gpgpu, post));
  CHECK(needs_cs_stall_before_post_sync(kAdlS, XeLpPipeline::Gpgpu, post));
  CHECK(!needs_cs_stall_before_post_sync(kAdlS, XeLpPipeline::Render3d, post));
  CHECK(!needs_cs_stall_before_post_sync(kAdlS, XeLpPipeline::Gpgpu, XeLpPipeControl{}));
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  CHECK(emit_pipe_control_rules(w, kAdlS, XeLpPipeline::Gpgpu, post) == MemStatus::Ok && w.count() == 12);
  CHECK(is_pc(space, 0, 0x00100000u) && space[6] == 0x7a000004u && space[7] == 0x4000 && space[8] == 0x2000 && space[10] == 0x55667788u &&
        space[11] == 0x11223344u);
  // Failures: nothing written.
  IntelMemCommandWriter w2{ArrayView<uint32_t>(space)};
  post.address = 0x2004;
  CHECK(emit_pipe_control_rules(w2, kTgl, XeLpPipeline::Render3d, post) == MemStatus::BadArgument && w2.count() == 0);
  post.address = 0x2000;
  post.dword0 = 1u << 11;
  CHECK(emit_pipe_control_rules(w2, kTgl, XeLpPipeline::Render3d, post) == MemStatus::BadArgument && w2.count() == 0);
  post.dword0 = 0;
  post.ggtt = true;
  post.flags |= xcmd::kPcStoreDataIndex;
  CHECK(emit_pipe_control_rules(w2, kTgl, XeLpPipeline::Render3d, post) == MemStatus::BadArgument && w2.count() == 0);
  IntelMemCommandWriter w3{ArrayView<uint32_t>(space, 11)};
  post = XeLpPipeControl{0, kPcPostSyncImmediate, 0x2000, 0, false};
  CHECK(emit_pipe_control_rules(w3, kAdlS, XeLpPipeline::Gpgpu, post) == MemStatus::NoSpace && w3.count() == 0);
}

static void test_new_packets() {
  uint32_t space[160] = {};
  // CONSTANT_ALL: VS and PS, two buffers.
  {
    const XeLpConstantBuffer buffers[] = {{0x100000, 4}, {0x200020, 31}};
    IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
    CHECK(emit_constant_all(w, 0x11, mocs_field(48), buffers) == MemStatus::Ok && w.count() == 6);
    CHECK(space[0] == (0x786d0000u | (0x11u << 8) | 4u) && space[1] == ((3u << 16) | 96u));
    CHECK(space[2] == 0x00100004u && space[3] == 0 && space[4] == 0x0020003fu && space[5] == 0);
    const XeLpConstantBuffer misaligned[] = {{0x100010, 4}};
    const XeLpConstantBuffer zero_length[] = {{0x100000, 0}};
    const XeLpConstantBuffer too_long[] = {{0x100000, 32}};
    const XeLpConstantBuffer five[] = {{0x1000, 1}, {0x1000, 1}, {0x1000, 1}, {0x1000, 1}, {0x1000, 1}};
    IntelMemCommandWriter w2{ArrayView<uint32_t>(space)};
    CHECK(emit_constant_all(w2, 0x11, 96, misaligned) == MemStatus::BadArgument);
    CHECK(emit_constant_all(w2, 0x11, 96, zero_length) == MemStatus::BadArgument);
    CHECK(emit_constant_all(w2, 0x11, 96, too_long) == MemStatus::BadArgument);
    CHECK(emit_constant_all(w2, 0x11, 96, five) == MemStatus::BadArgument);
    CHECK(emit_constant_all(w2, 0, 96, buffers) == MemStatus::BadArgument && emit_constant_all(w2, 0x20, 96, buffers) == MemStatus::BadArgument);
    CHECK(emit_constant_all(w2, 1, 0, buffers) == MemStatus::BadArgument && w2.count() == 0);
    CHECK(emit_constant_all(w2, 0x1f, 96, ArrayView<const XeLpConstantBuffer>()) == MemStatus::Ok && w2.count() == 2 &&
          space[0] == 0x786d1f00u && space[1] == 96);
  }
  // DEPTH_BOUNDS.
  {
    IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
    CHECK(emit_depth_bounds(w, true, 0x3e800000u, 0x3f800000u) == MemStatus::Ok && space[0] == 0x78710002u && space[1] == 1 &&
          space[2] == 0x3e800000u && space[3] == 0x3f800000u);
  }
  // PRIMITIVE_REPLICATION: two views.
  {
    XeLpReplication r;
    r.count = 2;
    r.mask = 0x3;
    r.viewport_offset[1] = 1;
    r.rtai_offset[1] = 1;
    r.viewport_offset[9] = 15;
    IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
    CHECK(emit_primitive_replication(w, r) == MemStatus::Ok && w.count() == 6);
    CHECK(space[0] == 0x786c0004u && space[1] == 0x00030001u && space[2] == 0x10 && space[3] == 0xf0 && space[4] == 0x10 && space[5] == 0);
    r.mask = 0x1;
    CHECK(emit_primitive_replication(w, r) == MemStatus::BadArgument);
    r.mask = 3;
    r.rtai_offset[0] = 16;
    CHECK(emit_primitive_replication(w, r) == MemStatus::BadArgument);
    r.rtai_offset[0] = 0;
    r.count = 0;
    CHECK(emit_primitive_replication(w, r) == MemStatus::BadArgument);
    r.count = 17;
    CHECK(emit_primitive_replication(w, r) == MemStatus::BadArgument && w.count() == 6);
  }
  // SO_BUFFER_INDEX_2.
  {
    XeLpSoBuffer b;
    b.enable = true;
    b.mocs = mocs_field(48);
    b.base = 0x123400;
    b.surface_size = 0xfff;
    b.offset_address = 0x8000;
    b.write_offset = true;
    b.offset = 16;
    IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
    CHECK(emit_so_buffer_index(w, 2, b) == MemStatus::Ok && w.count() == 8);
    CHECK(space[0] == 0x78620006u && space[1] == ((1u << 31) | (96u << 22) | (1u << 21) | (1u << 20)));
    CHECK(space[2] == 0x123400 && space[3] == 0 && space[4] == 0xfff && space[5] == 0x8000 && space[6] == 0 && space[7] == 16);
    CHECK(emit_so_buffer_index(w, 4, b) == MemStatus::BadArgument);
    b.base = 0x123402;
    CHECK(emit_so_buffer_index(w, 0, b) == MemStatus::BadArgument);
    b.base = 0x123400;
    b.surface_size = 1u << 30;
    CHECK(emit_so_buffer_index(w, 0, b) == MemStatus::BadArgument);
    b.surface_size = 0;
    b.mocs = 0;
    CHECK(emit_so_buffer_index(w, 0, b) == MemStatus::BadArgument && w.count() == 8);
    b.enable = false;   // a disabled buffer may carry MOCS 0
    CHECK(emit_so_buffer_index(w, 0, b) == MemStatus::Ok);
  }
  // VF_SGVS_2.
  {
    XeLpSgvs2 s;
    s.xp0 = true;
    s.xp0_element = 3;
    s.xp0_component = 2;
    s.xp0_vertex_location = true;
    s.xp2 = true;
    s.xp2_element = 5;
    s.xp2_component = 1;
    IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
    CHECK(emit_vf_sgvs_2(w, s) == MemStatus::Ok && space[0] == 0x78560001u);
    CHECK(space[1] == (3u | (1u << 12) | (2u << 13) | (1u << 15)) && space[2] == (5u | (1u << 13) | (1u << 15)));
    s.xp1_component = 4;
    CHECK(emit_vf_sgvs_2(w, s) == MemStatus::BadArgument);
    s.xp1_component = 0;
    s.xp1_element = 64;
    CHECK(emit_vf_sgvs_2(w, s) == MemStatus::BadArgument && w.count() == 3);
  }
  // Vertex buffers: L3 bypass disable always set.
  {
    const XeLpVertexBuffer buffers[] = {{0, 16, mocs_field(2), 0x10000, 4096, false}, {5, 0, mocs_field(2), 0, 0, true}};
    IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
    CHECK(emit_vertex_buffers(w, buffers) == MemStatus::Ok && w.count() == 9);
    CHECK(space[0] == 0x78080007u);
    CHECK(space[1] == (16u | (1u << 14) | (4u << 16) | (1u << 25)) && space[2] == 0x10000 && space[3] == 0 && space[4] == 4096);
    CHECK(space[5] == ((1u << 13) | (1u << 14) | (4u << 16) | (1u << 25) | (5u << 26)) && space[6] == 0 && space[8] == 0);
    const XeLpVertexBuffer bad_pitch[] = {{0, 4096, 4, 0x10000, 1, false}};
    const XeLpVertexBuffer bad_index[] = {{33, 4, 4, 0x10000, 1, false}};
    const XeLpVertexBuffer no_address[] = {{0, 4, 4, 0, 1, false}};
    const XeLpVertexBuffer no_mocs[] = {{0, 4, 0, 0x1000, 1, false}};
    IntelMemCommandWriter w2{ArrayView<uint32_t>(space)};
    CHECK(emit_vertex_buffers(w2, bad_pitch) == MemStatus::BadArgument && emit_vertex_buffers(w2, bad_index) == MemStatus::BadArgument);
    CHECK(emit_vertex_buffers(w2, no_address) == MemStatus::BadArgument && emit_vertex_buffers(w2, no_mocs) == MemStatus::BadArgument);
    CHECK(emit_vertex_buffers(w2, ArrayView<const XeLpVertexBuffer>()) == MemStatus::BadArgument && w2.count() == 0);
    uint32_t three[3] = {};
    CHECK(!encode_vertex_buffer(buffers[0], three));
  }
}

static void test_preemption_and_protected() {
  uint32_t space[32] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  CHECK(emit_object_level_preemption(w, true) == MemStatus::Ok && is_lri(space, 0x2580, 0x00010001u));
  CHECK(emit_3dprimitive_preemption_disable(w, true) == MemStatus::Ok && is_lri(space + 3, 0x2580, 0x04000400u));
  CHECK(emit_3dprimitive_preemption_disable(w, false) == MemStatus::Ok && is_lri(space + 6, 0x2580, 0x04000000u));
  CHECK(emit_gpgpu_thread_group_preemption(w) == MemStatus::Ok && is_lri(space + 9, 0x2580, 0x00060002u));

  IntelMemCommandWriter w2{ArrayView<uint32_t>(space)};
  CHECK(emit_protected_enter(w2, 0xf, XeLpAppType::Transcode) == MemStatus::Ok && w2.count() == 13);
  const uint32_t flush = (1u << 20) | (1u << 12);
  CHECK(is_pc(space, 0, flush | (1u << 27)) && space[6] == (0x07000000u | 0x80u | 0xfu) && is_pc(space + 7, 0, flush | (1u << 22)));
  CHECK(emit_protected_leave(w2) == MemStatus::Ok && is_pc(space + 13, 0, flush | (1u << 27)));
  IntelMemCommandWriter w3{ArrayView<uint32_t>(space)};
  CHECK(emit_protected_enter(w3, 128, XeLpAppType::Display) == MemStatus::BadArgument && w3.count() == 0);
  IntelMemCommandWriter w4{ArrayView<uint32_t>(space, 12)};
  CHECK(emit_protected_enter(w4, 1, XeLpAppType::Display) == MemStatus::NoSpace && w4.count() == 0);
  CHECK(hs_state_every_draw(true) && !hs_state_every_draw(false));
}

int main() {
  test_fields();
  test_generated_layouts();
  test_startup_3d();
  test_startup_compute();
  test_startup_failures();
  test_pipe_control_rules();
  test_new_packets();
  test_preemption_and_protected();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpPipelineTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeLpPipelineTest: all passed\n");
  return 0;
}
