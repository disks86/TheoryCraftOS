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

// The rules of docs/Hardware/Intel/Gen11IceLake.md section 11 for user-space command streams: the 11.4 context initialisation in its
// order with every value (3D and compute, symmetric and asymmetric pixel pipes, with and without a binder, Elkhart Lake's repacking),
// its refusals with nothing written, the 11.5 draw rules and PIPE_CONTROL rules, and the 11.1/11.7 compute limits.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclRenderState.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware;
using namespace hardware::intel_icl;
using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
namespace pc = intel_mem::cmd;

static uint32_t g_space[1024];

static IntelMemCommandWriter writer(uint32_t size = 1024) {
  for (uint32_t& d : g_space) d = 0xDEADBEEF;
  return IntelMemCommandWriter{ArrayView<uint32_t>(g_space, size)};
}

static IclTopology topology(uint32_t subslice_disable) {
  IclFuses f;
  f.subslice_disable = subslice_disable;
  IclTopology t;
  if (decode_topology(IclPlatform::IceLake, f, &t) != MemStatus::Ok) printf("topology refused\n");
  return t;
}

// One decoded packet of a stream.
struct Packet {
  uint64_t at;
  uint32_t length;
};

static uint32_t length_of(uint32_t h) {
  const uint32_t type = h >> 29;
  if (type == 0) {
    const uint32_t op = (h >> 23) & 0x3F;
    if (op == 0) return 1;   // MI_NOOP
    return (h & 0xFF) + 2;
  }
  if (type == 3) {
    if (h == command::pipeline_select::kHeader || (h & 0xFFFF0000u) == command::pipeline_select::kHeader) return 1;
    const uint32_t pipeline = (h >> 27) & 3;
    if (pipeline == 2) return (h & 0xFFFF) + 2;   // media: 16-bit length
    return (h & 0xFF) + 2;
  }
  return 0;
}

static uint32_t walk(uint64_t count, Packet* out, uint32_t max) {
  uint32_t n = 0;
  uint64_t i = 0;
  while (i < count && n < max) {
    const uint32_t len = length_of(g_space[i]);
    if (len == 0) return 0;
    out[n++] = Packet{i, len};
    i += len;
  }
  return i == count ? n : 0;
}

static bool is(const Packet& p, uint32_t header) { return (g_space[p.at] & 0xFFFF0000u) == (header & 0xFFFF0000u); }
static bool is_lri(const Packet& p) { return (g_space[p.at] >> 23) == (0x11000000u >> 23); }

static SamplePositions samples() {
  SamplePositions s{};
  s.x1[0] = 8;
  s.y1[0] = 8;
  s.x2[0] = 4;
  s.y2[0] = 4;
  s.x2[1] = 12;
  s.y2[1] = 12;
  for (uint32_t i = 0; i < 16; ++i) {
    s.x16[i] = static_cast<uint8_t>(i);
    s.y16[i] = static_cast<uint8_t>(15 - i);
  }
  return s;
}

static RenderInitConfig config_3d(const IclTopology* t, const SamplePositions* s, ArrayView<uint32_t> table) {
  RenderInitConfig c;
  c.topology = t;
  c.samples = s;
  c.scratch_address = 0x7000;
  c.bases.surface_state = 0x100000000ull;
  c.bases.dynamic_state = 0x200000000ull;
  c.bases.dynamic_state_pages = 0x10000;
  c.bases.instruction = 0x300000000ull;
  c.bases.instruction_pages = 0x8000;
  c.bases.bindless_surface = 0x400000000ull;
  c.bases.bindless_surface_size = 0x3FF;
  c.bases.bindless_sampler = 0x500000000ull;
  c.bases.bindless_sampler_size = 0x10;
  c.hash_table = table;
  c.hash_table_offset = 0x1000;
  c.drawing_width = 1920;
  c.drawing_height = 1080;
  return c;
}

static void test_init_3d_symmetric() {
  const IclTopology t = topology(0);
  const SamplePositions s = samples();
  uint32_t table[32] = {};
  RenderInitConfig c = config_3d(&t, &s, ArrayView<uint32_t>(table));
  IntelMemCommandWriter w = writer();
  CHECK(emit_context_init(w, c) == MemStatus::Ok);
  Packet p[32];
  const uint32_t n = walk(w.count(), p, 32);
  // PIPELINE_SELECT, 2 PC, LRI L3, PC, SBA, PC, LRI regs, SAMPLE_PATTERN, CPS, VF_SGVS_2, POLY_STIPPLE_OFFSET, DRAWING_RECTANGLE,
  // BINDING_TABLE_POOL_ALLOC (no hashing: symmetric pipes).
  CHECK(n == 14);
  if (n != 14) return;
  CHECK(g_space[0] == (command::pipeline_select::kHeader | (3u << 8) | 0u));
  CHECK(is(p[1], command::pipe_control::kHeader) && is(p[2], command::pipe_control::kHeader));
  CHECK((g_space[p[1].at + 1] & (pc::kPipeControlCsStall | pc::kPipeControlDcFlushEnable | pc::kPipeControlTextureCacheInvalidate)) ==
        (pc::kPipeControlCsStall | pc::kPipeControlDcFlushEnable | pc::kPipeControlTextureCacheInvalidate));
  // The second one has only CS stall and the invalidates: stall at scoreboard added by the CS-stall rule.
  CHECK((g_space[p[2].at + 1] & pc::kPipeControlDcFlushEnable) == 0 && (g_space[p[2].at + 1] & pc::kPipeControlStallAtScoreboard) != 0);
  CHECK(is_lri(p[3]) && g_space[p[3].at + 1] == 0x7034 && g_space[p[3].at + 2] == 0x80000640);
  // End-of-pipe sync: RT, depth and DC flush with a post-sync write to the scratch address (PPGTT).
  const uint32_t eop = g_space[p[4].at + 1];
  CHECK((eop & pc::kPipeControlRenderTargetCacheFlush) && (eop & pc::kPipeControlDepthCacheFlush) && (eop & pc::kPipeControlDcFlushEnable) &&
        (eop & pc::kPipeControlCsStall) && (eop & pc::kPipeControlPostSyncOpMask) == pc::kPipeControlQwWrite &&
        (eop & pc::kPipeControlGlobalGttIvb) == 0 && g_space[p[4].at + 2] == 0x7000);
  // STATE_BASE_ADDRESS: 22 dwords, every MOCS set, every modify enable, the general state size, the bases.
  CHECK(is(p[5], command::state_base_address::kHeader) && p[5].length == 22);
  ArrayView<const uint32_t> sba(g_space + p[5].at, 22);
  uint64_t v = 0;
  for (const CommandField f : command::state_base_address::kNonzero) CHECK(get_field(sba, f, &v) && v == kMocsDriverOwned);
  CHECK(get_field(sba, command::state_base_address::kGeneralStateBufferSize, &v) && v == 0xFFFFF);
  CHECK(get_field(sba, command::state_base_address::kDynamicStateBaseAddress, &v) && (v << 12) == 0x200000000ull);
  CHECK(get_field(sba, command::state_base_address::kBindlessSamplerStateBaseAddress, &v) && (v << 12) == 0x500000000ull);
  CHECK(get_field(sba, command::state_base_address::kBindlessSurfaceStateSize, &v) && v == 0x3FF);
  CHECK(get_field(sba, command::state_base_address::kInstructionBufferSizeModifyEnable, &v) && v == 1);
  CHECK(get_field(sba, command::state_base_address::kBindlessSamplerStateBaseAddressModifyEnable, &v) && v == 1);
  const uint32_t after = g_space[p[6].at + 1];
  CHECK(after == (pc::kPipeControlTextureCacheInvalidate | pc::kPipeControlConstCacheInvalidate | pc::kPipeControlStateCacheInvalidate));
  // The registers in the document's order, no GT_MODE (default binding table format), no CACHE_MODE_0 on Ice Lake.
  CHECK(is_lri(p[7]) && p[7].length == 1 + 2 * 5);
  const uint32_t expected[10] = {0xE18C, (1u << 21) | (1u << 5), 0xE194, (1u << 17) | 2u, 0x20D8, (1u << 20) | (1u << 4), 0xB0A4, 0xF,
                                 0x2580, (1u << 16) | (1u << 26) | (1u << 10)};
  for (uint32_t i = 0; i < 10; ++i) CHECK(g_space[p[7].at + 1 + i] == expected[i]);
  // Sample pattern: 1x sample at (8, 8), 16x sample 3 at (3, 12).
  CHECK(is(p[8], command::gfx3dstate_sample_pattern::kHeader) && p[8].length == 9);
  ArrayView<const uint32_t> pat(g_space + p[8].at, 9);
  CHECK(get_field(pat, command::gfx3dstate_sample_pattern::k1xSample0XOffset, &v) && v == 8);
  CHECK(get_field(pat, command::gfx3dstate_sample_pattern::k16xSample3XOffset, &v) && v == 3);
  CHECK(get_field(pat, command::gfx3dstate_sample_pattern::k16xSample3YOffset, &v) && v == 12);
  CHECK(is(p[9], command::gfx3dstate_cps::kHeader) && p[9].length == 9);
  for (uint32_t i = 1; i < 9; ++i) CHECK(g_space[p[9].at + i] == 0);
  CHECK(is(p[10], command::gfx3dstate_vf_sgvs_2::kHeader) && g_space[p[10].at + 1] == 0 && g_space[p[10].at + 2] == 0);
  CHECK(is(p[11], command::gfx3dstate_poly_stipple_offset::kHeader) && g_space[p[11].at + 1] == 0);
  CHECK(is(p[12], command::gfx3dstate_drawing_rectangle::kHeader) && g_space[p[12].at + 1] == 0 &&
        g_space[p[12].at + 2] == ((1079u << 16) | 1919u) && g_space[p[12].at + 3] == 0);
  // Pool disabled (Vulkan): MOCS set, enable 0.
  CHECK(is(p[13], command::gfx3dstate_binding_table_pool_alloc::kHeader) && g_space[p[13].at + 1] == kMocsDriverOwned);
  for (uint32_t d : table) CHECK(d == 0);   // no hash table written
}

static void test_init_3d_asymmetric_binder() {
  const IclTopology t = topology(0x10);   // subslice 4 fused off: pipe 1 has 3 subslices
  CHECK(needs_pixel_hash(t));
  const SamplePositions s = samples();
  uint32_t table[32] = {};
  RenderInitConfig c = config_3d(&t, &s, ArrayView<uint32_t>(table));
  c.binder = true;
  c.binder_address = 0x600000000ull;
  c.binder_pages = 16;
  c.binding_table_256 = true;
  c.platform_repacking = true;
  IntelMemCommandWriter w = writer();
  CHECK(emit_context_init(w, c) == MemStatus::Ok);
  Packet p[32];
  const uint32_t n = walk(w.count(), p, 32);
  // + SLICE_TABLE_STATE_POINTERS, 3D_MODE, the PIPE_CONTROL before the binder.
  CHECK(n == 17);
  if (n != 17) return;
  CHECK(p[7].length == 1 + 2 * 7);
  CHECK(g_space[p[7].at + 5] == 0x7008 && g_space[p[7].at + 6] == ((1u << 26) | (1u << 10)));
  CHECK(g_space[p[7].at + 11] == 0x7000 && g_space[p[7].at + 12] == ((1u << 31) | (1u << 15)));
  CHECK(is(p[8], kSliceTableStatePointersHeader) && is(p[9], k3dModeHeader));
  // The table: what pack_slice_hash_table makes of the 11.3 table.
  uint8_t ref[256];
  uint32_t packed[32];
  pixel_hash_table(t, ref);
  pack_slice_hash_table(ref, packed);
  bool same = true;
  for (uint32_t i = 0; i < 32; ++i) same &= table[i] == packed[i];
  CHECK(same);
  CHECK(is(p[15], command::pipe_control::kHeader) && (g_space[p[15].at + 1] & pc::kPipeControlCsStall) != 0);
  ArrayView<const uint32_t> bt(g_space + p[16].at, 4);
  uint64_t v = 0;
  CHECK(get_field(bt, command::gfx3dstate_binding_table_pool_alloc::kBindingTablePoolEnable, &v) && v == 1);
  CHECK(get_field(bt, command::gfx3dstate_binding_table_pool_alloc::kBindingTablePoolBaseAddress, &v) && (v << 12) == 0x600000000ull);
  CHECK(get_field(bt, command::gfx3dstate_binding_table_pool_alloc::kBindingTablePoolBufferSize, &v) && v == 16);
}

static void test_init_compute_and_refusals() {
  RenderInitConfig c;
  c.compute = true;
  c.scratch_address = 0x8000;
  IntelMemCommandWriter w = writer();
  CHECK(emit_context_init(w, c) == MemStatus::Ok);
  Packet p[32];
  const uint32_t n = walk(w.count(), p, 32);
  CHECK(n == 9);   // no 3D packets
  CHECK(g_space[0] == (command::pipeline_select::kHeader | (3u << 8) | 2u));

  const IclTopology t = topology(0x10);
  const SamplePositions s = samples();
  uint32_t table[32] = {};
  // Refusals leave the writer as it was.
  RenderInitConfig bad = config_3d(&t, &s, ArrayView<uint32_t>(table));
  IntelMemCommandWriter w2 = writer();
  bad.bases.dynamic_state = 0x200000800ull;
  CHECK(emit_context_init(w2, bad) == MemStatus::BadArgument);
  bad = config_3d(&t, &s, ArrayView<uint32_t>(table));
  bad.bases.mocs = 0;
  CHECK(emit_context_init(w2, bad) == MemStatus::BadArgument);
  bad.bases.mocs = 3;
  CHECK(emit_context_init(w2, bad) == MemStatus::BadArgument);
  bad = config_3d(&t, &s, ArrayView<uint32_t>(table));
  bad.scratch_address = 0x7004;
  CHECK(emit_context_init(w2, bad) == MemStatus::BadArgument);
  bad = config_3d(&t, &s, ArrayView<uint32_t>(table));
  bad.hash_table_offset = 0x1020;
  CHECK(emit_context_init(w2, bad) == MemStatus::BadArgument);
  bad = config_3d(&t, &s, ArrayView<uint32_t>(table, 31));
  CHECK(emit_context_init(w2, bad) == MemStatus::BadArgument);
  bad = config_3d(&t, nullptr, ArrayView<uint32_t>(table));
  CHECK(emit_context_init(w2, bad) == MemStatus::BadArgument);
  SamplePositions wrong = s;
  wrong.y8[7] = 16;
  bad = config_3d(&t, &wrong, ArrayView<uint32_t>(table));
  CHECK(emit_context_init(w2, bad) == MemStatus::BadArgument);
  bad = config_3d(&t, &s, ArrayView<uint32_t>(table));
  bad.drawing_width = 16385;
  CHECK(emit_context_init(w2, bad) == MemStatus::BadArgument);
  bad = config_3d(&t, &s, ArrayView<uint32_t>(table));
  bad.binder = true;
  CHECK(emit_context_init(w2, bad) == MemStatus::BadArgument);   // no pages
  CHECK(w2.count() == 0 && w2.ok() && g_space[0] == 0xDEADBEEF);
  // A writer one dword short: NoSpace, nothing written, the table untouched.
  RenderInitConfig good = config_3d(&t, &s, ArrayView<uint32_t>(table));
  IntelMemCommandWriter probe = writer();
  CHECK(emit_context_init(probe, good) == MemStatus::Ok);
  for (uint32_t& d : table) d = 0;
  IntelMemCommandWriter small = writer(static_cast<uint32_t>(probe.count() - 1));
  CHECK(emit_context_init(small, good) == MemStatus::NoSpace);
  CHECK(small.count() == 0 && g_space[0] == 0xDEADBEEF);
  bool untouched = true;
  for (uint32_t d : table) untouched &= d == 0;
  CHECK(untouched);
}

static void test_pipe_control_rules() {
  uint32_t f = 0;
  CHECK(pipe_control_rules(pc::kPipeControlCsStall, &f) == MemStatus::Ok && f == (pc::kPipeControlCsStall | pc::kPipeControlStallAtScoreboard));
  CHECK(pipe_control_rules(pc::kPipeControlCsStall | pc::kPipeControlDcFlushEnable, &f) == MemStatus::Ok &&
        f == (pc::kPipeControlCsStall | pc::kPipeControlDcFlushEnable));
  CHECK(pipe_control_rules(pc::kPipeControlTlbInvalidate, &f) == MemStatus::Ok &&
        f == (pc::kPipeControlTlbInvalidate | pc::kPipeControlCsStall | pc::kPipeControlStallAtScoreboard));
  CHECK(pipe_control_rules(pc::kPipeControlQwWrite, &f) == MemStatus::Ok && f == pc::kPipeControlQwWrite);   // post-sync alone is fine
  CHECK(pipe_control_rules(pc::kPipeControlDepthStall, &f) == MemStatus::Ok && f == pc::kPipeControlDepthStall);
  CHECK(pipe_control_rules(pc::kPipeControlGlobalSnapshotReset, &f) == MemStatus::BadArgument);
  IntelMemCommandWriter w = writer();
  CHECK(emit_pipe_control(w, pc::kPipeControlGlobalSnapshotReset | pc::kPipeControlCsStall) == MemStatus::BadArgument && w.count() == 0);
  CHECK(IntelIclDrawRules::kHdcFlush == (1u << 5));
}

static void test_draw_rules() {
  // Wa_1604061319: five constants packets then the pointers.
  uint32_t k[5][11] = {};
  const uint32_t headers[5] = {command::gfx3dstate_constant_vs::kHeader, command::gfx3dstate_constant_hs::kHeader,
                               command::gfx3dstate_constant_ds::kHeader, command::gfx3dstate_constant_gs::kHeader,
                               command::gfx3dstate_constant_ps::kHeader};
  for (uint32_t s = 0; s < 5; ++s) {
    k[s][0] = headers[s] | 9u;
    k[s][1] = 0x100 + s;
  }
  const ArrayView<const uint32_t> constants[5] = {ArrayView<const uint32_t>(k[0]), ArrayView<const uint32_t>(k[1]), ArrayView<const uint32_t>(k[2]),
                                                  ArrayView<const uint32_t>(k[3]), ArrayView<const uint32_t>(k[4])};
  const uint32_t pointers[2] = {command::gfx3dstate_binding_table_pointers_ps::kHeader | 0u, 0x40};
  IntelMemCommandWriter w = writer();
  CHECK(IntelIclDrawRules::emit_binding_table_pointers(w, constants, ArrayView<const uint32_t>(pointers)) == MemStatus::Ok);
  CHECK(w.count() == 57 && g_space[0] == k[0][0] && g_space[44] == k[4][0] && g_space[55] == pointers[0]);
  // A constants packet in the wrong slot, a non-pointer packet: refused, nothing written.
  const ArrayView<const uint32_t> swapped[5] = {constants[1], constants[0], constants[2], constants[3], constants[4]};
  IntelMemCommandWriter w2 = writer();
  CHECK(IntelIclDrawRules::emit_binding_table_pointers(w2, swapped, ArrayView<const uint32_t>(pointers)) == MemStatus::BadArgument);
  CHECK(IntelIclDrawRules::emit_binding_table_pointers(w2, constants, ArrayView<const uint32_t>(k[0], 2)) == MemStatus::BadArgument);
  CHECK(w2.count() == 0);
  IntelMemCommandWriter full = writer(56);
  CHECK(IntelIclDrawRules::emit_binding_table_pointers(full, constants, ArrayView<const uint32_t>(pointers)) == MemStatus::NoSpace);
  CHECK(full.count() == 0);

  // Wa_1306463417.
  uint32_t hs[9] = {command::gfx3dstate_hs::kHeader | 7u};
  uint32_t prim[7] = {command::gfx3dprimitive::kHeader | 5u};
  IntelMemCommandWriter w3 = writer();
  CHECK(IntelIclDrawRules::emit_primitive(w3, true, ArrayView<const uint32_t>(hs), ArrayView<const uint32_t>(prim)) == MemStatus::Ok);
  CHECK(w3.count() == 16 && g_space[0] == hs[0] && g_space[9] == prim[0]);
  CHECK(IntelIclDrawRules::emit_primitive(w3, false, ArrayView<const uint32_t>(), ArrayView<const uint32_t>(prim)) == MemStatus::Ok);
  CHECK(w3.count() == 23);
  uint32_t ext[10] = {command::gfx3dprimitive::kHeader | 8u};
  CHECK(IntelIclDrawRules::emit_primitive(w3, false, ArrayView<const uint32_t>(), ArrayView<const uint32_t>(ext)) == MemStatus::BadArgument);
  ext[0] |= 1u << 11;
  CHECK(IntelIclDrawRules::emit_primitive(w3, false, ArrayView<const uint32_t>(), ArrayView<const uint32_t>(ext)) == MemStatus::Ok);
  CHECK(IntelIclDrawRules::emit_primitive(w3, true, ArrayView<const uint32_t>(prim), ArrayView<const uint32_t>(prim)) == MemStatus::BadArgument);

  // Wa_1606682166.
  uint32_t ps[12] = {command::gfx3dstate_ps::kHeader | 10u, 0, 0, 0xFFFFFFFFu};
  CHECK(IntelIclDrawRules::clear_sampler_count(ArrayView<uint32_t>(ps), Stage::Ps) == MemStatus::Ok);
  CHECK(ps[3] == (0xFFFFFFFFu & ~(7u << 27)));
  uint32_t hs2[9] = {command::gfx3dstate_hs::kHeader | 7u, 0xFFFFFFFFu};
  CHECK(IntelIclDrawRules::clear_sampler_count(ArrayView<uint32_t>(hs2), Stage::Hs) == MemStatus::Ok && hs2[1] == (0xFFFFFFFFu & ~(7u << 27)));
  CHECK(IntelIclDrawRules::clear_sampler_count(ArrayView<uint32_t>(ps), Stage::Vs) == MemStatus::BadArgument);
  CHECK(IntelIclDrawRules::clear_sampler_count(ArrayView<uint32_t>(ps, 9), Stage::Ps) == MemStatus::BadArgument);

  // Render target rebind and the CS-stall followers.
  IntelMemCommandWriter w4 = writer();
  CHECK(IntelIclDrawRules::emit_render_target_rebind(w4) == MemStatus::Ok);
  CHECK(g_space[1] == (pc::kPipeControlRenderTargetCacheFlush | pc::kPipeControlStallAtScoreboard));
  const uint32_t stipple[3] = {command::gfx3dstate_line_stipple::kHeader | 1u, 0x1234, 0x5678};
  CHECK(IntelIclDrawRules::emit_with_cs_stall(w4, ArrayView<const uint32_t>(stipple)) == MemStatus::Ok);
  CHECK(g_space[6] == stipple[0] && (g_space[10] & pc::kPipeControlCsStall) != 0 && (g_space[10] & pc::kPipeControlStallAtScoreboard) != 0);
  const uint32_t so[5] = {command::gfx3dstate_so_decl_list::kHeader | 3u, 0, 0, 0, 0};
  CHECK(IntelIclDrawRules::emit_with_cs_stall(w4, ArrayView<const uint32_t>(so)) == MemStatus::Ok);
  CHECK(IntelIclDrawRules::emit_with_cs_stall(w4, ArrayView<const uint32_t>(so, 4)) == MemStatus::BadArgument);   // length mismatch
  CHECK(IntelIclDrawRules::emit_with_cs_stall(w4, ArrayView<const uint32_t>(prim)) == MemStatus::BadArgument);

  // Wa_18022508906.
  uint32_t sol[5] = {command::gfx3dstate_streamout::kHeader | 3u};
  CHECK(IntelIclDrawRules::apply_streamout_query_rule(ArrayView<uint32_t>(sol), true, true) == MemStatus::Ok && sol[1] == 0);
  CHECK(IntelIclDrawRules::apply_streamout_query_rule(ArrayView<uint32_t>(sol), false, false) == MemStatus::Ok && sol[1] == 0);
  CHECK(IntelIclDrawRules::apply_streamout_query_rule(ArrayView<uint32_t>(sol), true, false) == MemStatus::Ok && sol[1] == (3u << 23));
  // Wa_14014097488.
  IntelMemCommandWriter w5 = writer();
  CHECK(IntelIclDrawRules::emit_depth_stencil_change_in_hiz(w5, 0x9000) == MemStatus::Ok);
  CHECK(g_space[1] == pc::kPipeControlQwWrite && g_space[2] == 0x9000);
  CHECK(IntelIclDrawRules::emit_depth_stencil_change_in_hiz(w5, 0x9004) == MemStatus::BadArgument);
  // Scissor alignment, Wa_1207137018, R11G11B10_FLOAT.
  CHECK(IntelIclDrawRules::scissor_offset_ok(0x40) && !IntelIclDrawRules::scissor_offset_ok(0x20));
  CHECK(IntelIclDrawRules::max_miptail_start_lod(true) == 2 && IntelIclDrawRules::max_miptail_start_lod(false) == 15);
  CHECK(!IntelIclDrawRules::ccs_e_allowed(0xD3) && IntelIclDrawRules::ccs_e_allowed(0xC7));
}

static void test_compute() {
  const IclTopology t = topology(0);
  uint32_t enc = 0;
  CHECK(scratch_space_encoding(1024, &enc) == MemStatus::Ok && enc == 0);
  CHECK(scratch_space_encoding(2u << 20, &enc) == MemStatus::Ok && enc == 11);
  CHECK(scratch_space_encoding(3072, &enc) == MemStatus::BadArgument);
  CHECK(scratch_space_encoding(512, &enc) == MemStatus::BadArgument);
  CHECK(scratch_space_encoding(4u << 20, &enc) == MemStatus::BadArgument);
  CHECK(scratch_buffer_bytes(t, 2048) == 8ull * 64 * 2048);
  CHECK(max_threads_per_group(t) == 56 && vfe_max_threads_field(t) == 511);
  const IclTopology small = topology(0xF0);   // 4 subslices
  CHECK(vfe_max_threads_field(small) == 255);

  IntelMemCommandWriter w = writer();
  VfeState vfe;
  vfe.scratch_address = 0x40000;
  vfe.per_thread_scratch = 4096;
  vfe.urb_entries = 2;
  vfe.urb_entry_size = 2;
  vfe.curbe_size = 4;
  CHECK(emit_vfe_state(w, t, vfe) == MemStatus::Ok);
  CHECK(w.count() == 9 && g_space[0] == (command::media_vfe_state::kHeader | 7u));
  CHECK(g_space[1] == (0x40000u | 2u) && g_space[3] == ((511u << 16) | (2u << 8)) && g_space[4] == 0 && g_space[5] == ((2u << 16) | 4u));
  vfe.scratch_address = 0x40200;   // not 1 KiB aligned
  CHECK(emit_vfe_state(w, t, vfe) == MemStatus::BadArgument);
  vfe.scratch_address = 0;
  CHECK(emit_vfe_state(w, t, vfe) == MemStatus::BadArgument);   // scratch size without a buffer
  vfe.per_thread_scratch = 0;
  vfe.urb_entries = 256;
  CHECK(emit_vfe_state(w, t, vfe) == MemStatus::BadArgument);   // 8-bit field
  CHECK(w.count() == 9);

  uint32_t desc[8] = {};
  desc[6] = 56;
  CHECK(interface_descriptor_threads_ok(t, ArrayView<const uint32_t>(desc)));
  desc[6] = 57;
  CHECK(!interface_descriptor_threads_ok(t, ArrayView<const uint32_t>(desc)));
  CHECK(!interface_descriptor_threads_ok(t, ArrayView<const uint32_t>(desc, 7)));

  IntelMemCommandWriter w2 = writer();
  GpgpuWalk g;
  g.simd = 16;
  g.group_size = 40;
  g.threads_per_group = 3;
  g.groups_x = 10;
  g.groups_y = 2;
  g.groups_z = 1;
  CHECK(emit_gpgpu_walker(w2, t, g) == MemStatus::Ok);
  CHECK(w2.count() == 17 && g_space[0] == (command::gpgpu_walker::kHeader | 13u));
  CHECK(g_space[4] == ((1u << 30) | 2u) && g_space[7] == 10 && g_space[10] == 2 && g_space[12] == 1);
  CHECK(g_space[13] == 0xFFu && g_space[14] == 0xFFFFFFFFu);   // 40 = 2 x 16 + 8
  CHECK(g_space[15] == (command::media_state_flush::kHeader | 0u));
  g.threads_per_group = 2;
  CHECK(emit_gpgpu_walker(w2, t, g) == MemStatus::BadArgument);
  g.simd = 12;
  CHECK(emit_gpgpu_walker(w2, t, g) == MemStatus::BadArgument);
  g.simd = 8;
  g.group_size = 57 * 8;
  g.threads_per_group = 57;
  CHECK(emit_gpgpu_walker(w2, t, g) == MemStatus::BadArgument);   // above 56 threads
  g.group_size = 32;
  g.threads_per_group = 4;
  g.indirect = true;
  g.groups_x = 0;
  CHECK(emit_gpgpu_walker(w2, t, g) == MemStatus::Ok);
  CHECK((g_space[17] & (1u << 10)) != 0 && g_space[17 + 7] == 0 && g_space[17 + 13] == 0xFFu);

  IntelMemCommandWriter w3 = writer();
  CHECK(emit_indirect_dispatch_load(w3, 0x123400) == MemStatus::Ok);
  CHECK(w3.count() == 12 && g_space[1] == 0x2500 && g_space[2] == 0x123400 && g_space[5] == 0x2504 && g_space[6] == 0x123404 &&
        g_space[9] == 0x2508 && g_space[10] == 0x123408);
  CHECK((g_space[0] & (1u << 22)) == 0);   // PPGTT
  CHECK(emit_indirect_dispatch_load(w3, 0x123402) == MemStatus::BadArgument);
}

int main() {
  test_init_3d_symmetric();
  test_init_3d_asymmetric_binder();
  test_init_compute_and_refusals();
  test_pipe_control_rules();
  test_draw_rules();
  test_compute();
  if (g_failed) {
    printf("IntelIclRenderStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelIclRenderStateTest: all passed\n");
  return 0;
}
