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

// Host test of Navi1x.md 11.1 to 11.5: every row of the VGT_SHADER_STAGES_EN table and the refused combinations, the program registers
// of each stage, RSRC1/RSRC2 encodings with hand-computed words and every field that does not fit, the CU masks, late allocation by each
// of its rules with GE_PC_ALLOC, NGG subgroup sizing worked by hand for seven input sets (no GS, LDS-bound, wave 32, GS, per-instance
// mode, adjacency, a subgroup that cannot fit), the NGG registers and the GFX10 GE_CNTL workaround, the legacy geometry registers, and
// the words of the NGG shader interface.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xShaderState.hpp"

using namespace hardware::amd_navi1x;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t stages(const StageSetup& s) {
  Optional<uint32_t> v = shader_stages_en(s);
  return v ? *v : 0xDEADBEEFu;
}

void test_stages() {
  constexpr uint32_t kPrimgrp = 2u << 15;
  StageSetup s;
  // NGG, no tessellation, no GS: ES_EN = real (2) [4:3], PRIMGEN_EN [13], passthrough [25].
  s.ngg = true;
  CHECK(stages(s) == (kPrimgrp | 2u << 3 | 1u << 13 | 1u << 25));
  s.ngg_culling = true;   // culling: no passthrough
  CHECK(stages(s) == (kPrimgrp | 2u << 3 | 1u << 13));
  s.ngg_culling = false;
  s.geometry_shader = true;   // NGG with an API GS: GS_EN [5], no passthrough
  CHECK(stages(s) == (kPrimgrp | 2u << 3 | 1u << 5 | 1u << 13));
  s.ordered_wave_id = true;
  CHECK(stages(s) == (kPrimgrp | 2u << 3 | 1u << 5 | 1u << 13 | 1u << 24));
  // Tessellation + NGG: LS_EN 1, HS_EN, DYNAMIC_HS, ES_EN = DS (1), PRIMGEN_EN, passthrough without GS.
  s = StageSetup{};
  s.tessellation = true;
  CHECK(stages(s) == (kPrimgrp | 1u | 1u << 2 | 1u << 8 | 1u << 3 | 1u << 13 | 1u << 25));
  // Tessellation, legacy GS: ES_EN DS, GS_EN, VS_EN copy shader (2) [7:6].
  s.ngg = false;
  s.geometry_shader = true;
  CHECK(stages(s) == (kPrimgrp | 1u | 1u << 2 | 1u << 8 | 1u << 3 | 1u << 5 | 2u << 6));
  // Tessellation, legacy, no GS: VS_EN = DS (1).
  s.geometry_shader = false;
  CHECK(stages(s) == (kPrimgrp | 1u | 1u << 2 | 1u << 8 | 1u << 6));
  // Legacy GS without tessellation: ES real, GS, VS copy shader.
  s = StageSetup{};
  s.ngg = false;
  s.geometry_shader = true;
  CHECK(stages(s) == (kPrimgrp | 2u << 3 | 1u << 5 | 2u << 6));
  // Legacy VS only: 0 apart from MAX_PRIMGRP_IN_WAVE; the VS may be wave32, and so may the copy shader.
  s.geometry_shader = false;
  CHECK(stages(s) == kPrimgrp);
  s.vs_wave32 = true;
  CHECK(stages(s) == (kPrimgrp | 1u << 23));
  s.streamout = true;   // streamout on the legacy pipeline: no extra bit
  CHECK(stages(s) == (kPrimgrp | 1u << 23));
  // Wave-size bits.
  s = StageSetup{};
  s.tessellation = true;
  s.hs_wave32 = s.gs_wave32 = true;
  CHECK(stages(s) == (kPrimgrp | 1u | 1u << 2 | 1u << 8 | 1u << 3 | 1u << 13 | 1u << 25 | 1u << 21 | 1u << 22));
  // Refusals.
  s = StageSetup{};
  s.streamout = true;   // NGG streamout does not exist on GFX10.1
  CHECK(!shader_stages_en(s));
  s = StageSetup{};
  s.ngg = false;
  s.geometry_shader = true;
  s.gs_wave32 = true;   // legacy GS is wave64 only
  CHECK(!shader_stages_en(s));
  s = StageSetup{};
  s.ngg = false;
  s.ngg_culling = true;
  CHECK(!shader_stages_en(s));
  s = StageSetup{};
  s.ngg = false;
  s.ordered_wave_id = true;
  CHECK(!shader_stages_en(s));
  s = StageSetup{};
  s.hs_wave32 = true;   // no HS without tessellation
  CHECK(!shader_stages_en(s));
}

void test_stage_registers() {
  CHECK(stage_registers(HwStage::kPs).pgm_lo == 0x0B020 && stage_registers(HwStage::kPs).pgm_hi == 0x0B024);
  CHECK(stage_registers(HwStage::kPs).rsrc1 == 0x0B028 && stage_registers(HwStage::kPs).rsrc2 == 0x0B02C &&
        stage_registers(HwStage::kPs).user_data0 == 0x0B030 && stage_registers(HwStage::kPs).rsrc3 == 0x0B01C &&
        stage_registers(HwStage::kPs).rsrc4 == 0x0B004);
  CHECK(stage_registers(HwStage::kVs).pgm_lo == 0x0B120 && stage_registers(HwStage::kVs).rsrc1 == 0x0B128 &&
        stage_registers(HwStage::kVs).rsrc2 == 0x0B12C && stage_registers(HwStage::kVs).user_data0 == 0x0B130 &&
        stage_registers(HwStage::kVs).rsrc3 == 0x0B118 && stage_registers(HwStage::kVs).rsrc4 == 0x0B104);
  CHECK(stage_registers(HwStage::kGs).pgm_lo == 0x0B320 && stage_registers(HwStage::kGs).pgm_hi == 0x0B324 &&
        stage_registers(HwStage::kGs).rsrc1 == 0x0B228 && stage_registers(HwStage::kGs).rsrc2 == 0x0B22C &&
        stage_registers(HwStage::kGs).user_data0 == 0x0B230 && stage_registers(HwStage::kGs).rsrc3 == 0x0B21C &&
        stage_registers(HwStage::kGs).rsrc4 == 0x0B204);
  CHECK(stage_registers(HwStage::kHs).pgm_lo == 0x0B520 && stage_registers(HwStage::kHs).rsrc1 == 0x0B428 &&
        stage_registers(HwStage::kHs).rsrc2 == 0x0B42C && stage_registers(HwStage::kHs).user_data0 == 0x0B430 &&
        stage_registers(HwStage::kHs).rsrc3 == 0x0B41C && stage_registers(HwStage::kHs).rsrc4 == 0x0B404);
  CHECK(stage_registers(HwStage::kCompute).pgm_lo == 0x0B830 && stage_registers(HwStage::kCompute).pgm_hi == 0x0B834 &&
        stage_registers(HwStage::kCompute).rsrc1 == 0x0B848 && stage_registers(HwStage::kCompute).rsrc2 == 0x0B84C &&
        stage_registers(HwStage::kCompute).user_data0 == 0x0B900 && stage_registers(HwStage::kCompute).rsrc3 == 0x0B8A0 &&
        stage_registers(HwStage::kCompute).rsrc4 == 0);
}

void test_resources() {
  ResourceWords w;
  ShaderResources r;
  // PS: 32 VGPRs wave64 -> 7, 16 SGPRs -> 1, DX10 clamp [21], MEM_ORDERED [25], float mode 0xC0 [19:12]; 4 user SGPRs, scratch.
  r.vgprs = 32;
  r.sgprs = 16;
  r.float_mode = 0xC0;
  r.dx10_clamp = true;
  r.user_sgprs = 4;
  r.scratch = true;
  CHECK(encode_resources(HwStage::kPs, r, &w));
  CHECK(w.rsrc1 == (7u | 1u << 6 | 0xC0u << 12 | 1u << 21 | 1u << 25));
  CHECK(w.rsrc2 == (1u | 4u << 1));
  CHECK(w.rsrc3 == 0);
  // Wave32: (32 - 1) / 8 = 3; shared VGPRs 16 -> 2 blocks in [31:28].
  r.wave32 = true;
  r.shared_vgprs = 16;
  CHECK(encode_resources(HwStage::kPs, r, &w));
  CHECK((w.rsrc1 & 0x3F) == 3 && w.rsrc2 >> 28 == 2);
  // 32 user SGPRs: low five bits 0, USER_SGPR_MSB [27].
  r = ShaderResources{};
  r.user_sgprs = 32;
  CHECK(encode_resources(HwStage::kVs, r, &w));
  CHECK(w.rsrc2 == 1u << 27);
  r.user_sgprs = 33;
  CHECK(!encode_resources(HwStage::kVs, r, &w));
  // VS: VGPR_COMP_CNT [25:24], MEM_ORDERED at [27], OC_LDS_EN [7], exceptions [21:13].
  r = ShaderResources{};
  r.input_vgprs = 3;
  r.offchip_lds = true;
  r.exceptions = 0x1FF;
  CHECK(encode_resources(HwStage::kVs, r, &w));
  CHECK(w.rsrc1 == (3u << 24 | 1u << 27));
  CHECK(w.rsrc2 == (1u << 7 | 0x1FFu << 13));
  // GS: WGP_MODE [27], GS_VGPR_COMP_CNT [30:29]; RSRC2 ES_VGPR_COMP_CNT [17:16], LDS_SIZE [26:19] in 512-byte units rounded up.
  r = ShaderResources{};
  r.wgp_mode = true;
  r.input_vgprs = 2;
  r.es_input_vgprs = 3;
  r.lds_bytes = 7168 * 4 + 1;   // 28673 bytes -> 57 units
  r.user_sgprs = 8;
  CHECK(encode_resources(HwStage::kGs, r, &w));
  CHECK(w.rsrc1 == (1u << 25 | 1u << 27 | 2u << 29));
  CHECK(w.rsrc2 == (8u << 1 | 3u << 16 | 57u << 19));
  r.lds_bytes = 256 * 512;   // 256 units do not fit the 8-bit GS field
  CHECK(!encode_resources(HwStage::kGs, r, &w));
  // HS: LS_VGPR_COMP_CNT [29:28], WGP_MODE [26], MEM_ORDERED [24]; TG_SIZE_EN [8], LDS_SIZE [26:18].
  r = ShaderResources{};
  r.wgp_mode = true;
  r.input_vgprs = 1;
  r.tg_size = true;
  r.lds_bytes = 512;
  CHECK(encode_resources(HwStage::kHs, r, &w));
  CHECK(w.rsrc1 == (1u << 24 | 1u << 26 | 1u << 28));
  CHECK(w.rsrc2 == (1u << 8 | 1u << 18));
  // Compute: TGID_X/Y/Z [9:7], TG_SIZE [10], TIDIG [12:11], LDS_SIZE [23:15], EXCP_EN split [30:24] and [14:13], RSRC3 shared VGPRs.
  r = ShaderResources{};
  r.vgprs = 256;
  r.sgprs = 108;
  r.wgp_mode = true;
  r.tgid_x = r.tgid_y = r.tgid_z = r.tg_size = true;
  r.tidig_components = 2;
  r.lds_bytes = 65536;
  r.exceptions = 0x181;
  r.user_sgprs = 16;
  CHECK(encode_resources(HwStage::kCompute, r, &w));
  CHECK(w.rsrc1 == (63u | 13u << 6 | 1u << 29 | 1u << 30));
  CHECK(w.rsrc2 == (16u << 1 | 7u << 7 | 1u << 10 | 2u << 11 | 3u << 13 | 128u << 15 | 0x01u << 24));
  r.wave32 = true;
  r.shared_vgprs = 24;
  CHECK(encode_resources(HwStage::kCompute, r, &w));
  CHECK(w.rsrc3 == 3 && (w.rsrc1 & 0x3F) == 31);
  r.user_sgprs = 17;   // 16 compute user-data registers
  CHECK(!encode_resources(HwStage::kCompute, r, &w));
  // Refusals, each leaving the output untouched.
  const ResourceWords before = w;
  auto refused = [&](HwStage stage, ShaderResources bad) {
    ResourceWords out = before;
    return !encode_resources(stage, bad, &out) && out.rsrc1 == before.rsrc1 && out.rsrc2 == before.rsrc2 && out.rsrc3 == before.rsrc3;
  };
  ShaderResources b;
  b.vgprs = 0;
  CHECK(refused(HwStage::kPs, b));
  b = {};
  b.vgprs = 257;
  CHECK(refused(HwStage::kPs, b));
  b = {};
  b.sgprs = 109;
  CHECK(refused(HwStage::kPs, b));
  b = {};
  b.wgp_mode = true;   // no WGP_MODE on PS or VS
  CHECK(refused(HwStage::kPs, b) && refused(HwStage::kVs, b));
  b = {};
  b.lds_bytes = 512;   // no LDS_SIZE on PS or VS
  CHECK(refused(HwStage::kPs, b) && refused(HwStage::kVs, b));
  b = {};
  b.shared_vgprs = 8;   // only for 32-lane waves
  CHECK(refused(HwStage::kPs, b));
  b.wave32 = true;
  b.shared_vgprs = 12;  // not a multiple of 8
  CHECK(refused(HwStage::kPs, b));
  b = {};
  b.es_input_vgprs = 1;
  CHECK(refused(HwStage::kHs, b));
  b = {};
  b.input_vgprs = 4;
  CHECK(refused(HwStage::kVs, b));
  b = {};
  b.input_vgprs = 1;   // PS has no input VGPR count field
  CHECK(refused(HwStage::kPs, b));
  b = {};
  b.tgid_x = true;
  CHECK(refused(HwStage::kGs, b));
  b = {};
  b.tg_size = true;
  CHECK(refused(HwStage::kPs, b));
  b = {};
  b.tidig_components = 3;
  CHECK(refused(HwStage::kCompute, b));
  b = {};
  b.exceptions = 0x200;
  CHECK(refused(HwStage::kPs, b));
  b = {};
  b.float_mode = 0x100;
  CHECK(refused(HwStage::kPs, b));
  b = {};
  b.offchip_lds = true;
  CHECK(refused(HwStage::kPs, b) && refused(HwStage::kCompute, b));
  b = {};
  b.lds_bytes = 512 * 512;   // 9-bit compute field
  CHECK(refused(HwStage::kCompute, b));
}

void test_cu_masks() {
  CuMaskWords w;
  CHECK(cu_mask_words(HwStage::kPs, 0xFFFFFFFFu, 0x3F, &w) && w.rsrc3 == (0xFFFFu | 0x3Fu << 16) && w.rsrc4 == 0xFFFF);
  CHECK(cu_mask_words(HwStage::kVs, 0x0003FFF3u, 4, &w) && w.rsrc3 == (0xFFF3u | 4u << 16) && w.rsrc4 == 3);
  CHECK(cu_mask_words(HwStage::kGs, 0x12345678u, 1, &w) && w.rsrc3 == (0x5678u | 1u << 16) && w.rsrc4 == 0x1234);
  // HS: CU_EN in [31:16], WAVE_LIMIT in [5:0].
  CHECK(cu_mask_words(HwStage::kHs, 0x0000FFFFu, 0x3F, &w) && w.rsrc3 == (0xFFFF0000u | 0x3Fu) && w.rsrc4 == 0);
  CHECK(!cu_mask_words(HwStage::kPs, 1, 0x40, &w));
  CHECK(!cu_mask_words(HwStage::kCompute, 1, 1, &w));
}

void test_late_alloc() {
  LateAllocInput in;
  LateAlloc la;
  in.chip = Chip::kNavi10;
  in.good_cus_per_array = 10;
  in.pc_lines = 1024;
  // NGG, not culling: 10 * 4 = 40; CUs 2 and 3 leave the mask; GE_PC_ALLOC: 1024 / 4 = 256 lines -> OVERSUB_EN, NUM_PC_LINES 255.
  CHECK(late_alloc(in, &la));
  CHECK(la.limit == 40 && la.cu_mask == 0xFFFFFFF3u);
  CHECK(la.rsrc3 == (0xFFF3u | 0x3Fu << 16) && la.rsrc4 == (0xFFFFu | 40u << 16) && la.late_alloc_vs == 0);
  CHECK(la.ge_pc_alloc == (1u | 255u << 1));
  // Culling NGG: 10 * 10 = 100, capped at 64; lines * 2 / 3 / 4 by parameter exports.
  in.ngg_culling = true;
  in.param_exports = 2;
  CHECK(late_alloc(in, &la) && la.limit == 64 && la.ge_pc_alloc == (1u | 511u << 1));
  in.param_exports = 4;
  CHECK(late_alloc(in, &la) && la.ge_pc_alloc == (1u | 767u << 1));
  in.param_exports = 5;
  CHECK(late_alloc(in, &la) && la.ge_pc_alloc == (1u | 1023u << 1));
  in.param_exports = 9;   // still 4 * 256 = 1024 lines: fits the 10-bit field as 1023
  CHECK(late_alloc(in, &la) && la.ge_pc_alloc == (1u | 1023u << 1));
  in.pc_lines = 2048;     // 512 * 4 = 2048 lines does not fit
  CHECK(!late_alloc(in, &la));
  in.pc_lines = 1024;
  // Legacy VS: 10 * 4 = 40 in SPI_SHADER_LATE_ALLOC_VS, mask in the VS (PS layout) words.
  in.ngg = false;
  in.ngg_culling = false;
  CHECK(late_alloc(in, &la) && la.limit == 40 && la.late_alloc_vs == 40 && la.rsrc3 == (0xFFF3u | 0x3Fu << 16) && la.rsrc4 == 0xFFFF);
  in.good_cus_per_array = 16;   // 64 does not fit the 6-bit legacy field
  CHECK(!late_alloc(in, &la));
  in.good_cus_per_array = 10;
  // No late allocation: 2 or fewer good CUs, scratch, NGG on Navi 14. Mask untouched, GE_PC_ALLOC 0.
  in.ngg = true;
  in.good_cus_per_array = 2;
  CHECK(late_alloc(in, &la) && la.limit == 0 && la.cu_mask == 0xFFFFFFFFu && la.ge_pc_alloc == 0 && la.rsrc4 == 0xFFFF);
  in.good_cus_per_array = 3;
  CHECK(late_alloc(in, &la) && la.limit == 12);
  in.scratch = true;
  CHECK(late_alloc(in, &la) && la.limit == 0);
  in.scratch = false;
  in.chip = Chip::kNavi14;
  CHECK(late_alloc(in, &la) && la.limit == 0 && la.ge_pc_alloc == 0);
  in.ngg = false;   // the Navi 14 bug is NGG only
  CHECK(late_alloc(in, &la) && la.limit == 12);
  // The kernel's restricted CU mask is ANDed in.
  in.cu_mask = 0x000000FFu;
  CHECK(late_alloc(in, &la) && la.cu_mask == 0xF3 && la.rsrc4 == 0);
  // Refusals.
  in = LateAllocInput{};
  in.pc_lines = 0;
  CHECK(!late_alloc(in, &la));
  in.pc_lines = 1024;
  in.ngg = false;
  in.ngg_culling = true;
  CHECK(!late_alloc(in, &la));
}

NggSubgroup size(const NggSizingInput& in, bool* ok) {
  NggSubgroup sg{};
  *ok = size_ngg_subgroup(in, &sg);
  return sg;
}

void test_subgroup() {
  bool ok = false;
  NggSizingInput in;
  // A: no GS, no LDS per vertex: 256 / 256, max out 256, no LDS.
  NggSubgroup sg = size(in, &ok);
  CHECK(ok && sg.max_es_vertices == 256 && sg.max_gs_primitives == 256 && sg.max_out_vertices == 256 && !sg.per_instance && sg.lds_dwords == 0);
  // B: 512 bytes per vertex: 16384 / 128 = 128 vertices, 128 primitives, the whole LDS.
  in.output_vertex_bytes = 512;
  sg = size(in, &ok);
  CHECK(ok && sg.max_es_vertices == 128 && sg.max_gs_primitives == 128 && sg.max_out_vertices == 128 && sg.lds_dwords == 16384);
  // C: 260 bytes (65 dwords): 252 vertices; rounding to 256 is clamped back by the budget.
  in.output_vertex_bytes = 260;
  sg = size(in, &ok);
  CHECK(ok && sg.max_es_vertices == 252 && sg.max_gs_primitives == 252 && sg.lds_dwords == 252 * 65);
  // Wave 32, 200 bytes: 256 / 256.
  in.output_vertex_bytes = 200;
  in.wave_size = 32;
  sg = size(in, &ok);
  CHECK(ok && sg.max_es_vertices == 256 && sg.max_gs_primitives == 256 && sg.lds_dwords == 256 * 50);
  // Scratch takes from the budget and is added to the request.
  in.wave_size = 64;
  in.output_vertex_bytes = 512;
  in.scratch_lds_dwords = 128;
  sg = size(in, &ok);
  CHECK(ok && sg.max_es_vertices == 127 && sg.max_gs_primitives == 127 && sg.lds_dwords == 127 * 128 + 128);
  // D: GS, 4 vertices out, 1 invocation, 16-dword stride and output: 192 / 64, max out 256, LDS 3072 + 4096.
  in = NggSizingInput{};
  in.geometry_shader = true;
  in.gs_max_out_vertices = 4;
  in.esgs_vertex_stride_bytes = 64;
  in.output_vertex_bytes = 64;
  sg = size(in, &ok);
  CHECK(ok && sg.max_es_vertices == 192 && sg.max_gs_primitives == 64 && sg.max_out_vertices == 256 && !sg.per_instance &&
        sg.lds_dwords == 7168);
  // E: 128 vertices x 4 invocations > 256: one instance per subgroup, ES raised to the minimum 26.
  in.gs_max_out_vertices = 128;
  in.gs_invocations = 4;
  sg = size(in, &ok);
  CHECK(ok && sg.per_instance && sg.max_gs_primitives == 1 && sg.max_es_vertices == 26 && sg.max_out_vertices == 128 &&
        sg.lds_dwords == 3 * 16 + 128 * 16);
  // Adjacency halves what the vertices feed: 192 vertices feed 32 primitives.
  in = NggSizingInput{};
  in.geometry_shader = true;
  in.adjacency = true;
  in.gs_max_out_vertices = 1;
  in.esgs_vertex_stride_bytes = 64;
  in.output_vertex_bytes = 64;
  sg = size(in, &ok);
  CHECK(ok && sg.max_es_vertices == 192 && sg.max_gs_primitives == 32 && sg.max_out_vertices == 32 && sg.lds_dwords == 96 * 16 + 32 * 16);
  // A primitive whose output exceeds the budget even in per-instance mode cannot be sized.
  in = NggSizingInput{};
  in.geometry_shader = true;
  in.gs_max_out_vertices = 64;
  in.output_vertex_bytes = 1024;
  in.esgs_vertex_stride_bytes = 64;
  in.scratch_lds_dwords = 100;
  NggSubgroup untouched{1, 2, 3, true, 4};
  CHECK(!size_ngg_subgroup(in, &untouched) && untouched.max_es_vertices == 1 && untouched.lds_dwords == 4);
  // Points and lines: minimum ES vertices 24 and 25 do not limit the sizes here.
  in = NggSizingInput{};
  in.vertices_per_primitive = 1;
  in.output_vertex_bytes = 512;
  sg = size(in, &ok);
  CHECK(ok && sg.max_es_vertices == 128 && sg.max_gs_primitives == 128);
  // Bad inputs.
  auto bad = [](NggSizingInput b) {
    NggSubgroup s{};
    return !size_ngg_subgroup(b, &s);
  };
  NggSizingInput b;
  b.vertices_per_primitive = 0;
  CHECK(bad(b));
  b = {};
  b.vertices_per_primitive = 4;
  CHECK(bad(b));
  b = {};
  b.wave_size = 16;
  CHECK(bad(b));
  b = {};
  b.output_vertex_bytes = 6;
  CHECK(bad(b));
  b = {};
  b.geometry_shader = true;   // no output vertices
  CHECK(bad(b));
  b.gs_max_out_vertices = 4;
  b.gs_invocations = 33;
  CHECK(bad(b));
  b = {};
  b.adjacency = true;   // adjacency without a geometry shader
  CHECK(bad(b));
  b = {};
  b.scratch_lds_dwords = 16 * 1024 + 1;
  CHECK(bad(b));
}

void test_ngg_registers() {
  using namespace hardware::amd_navi1x::st;
  NggGeometry g;
  g.stages.geometry_shader = true;
  g.gs_max_out_vertices = 4;
  g.esgs_vertex_stride_bytes = 64;
  g.outputs.param_exports = 2;
  g.outputs.position_exports = 2;
  g.outputs.point_size = true;
  g.outputs.clip_distances = 0x03;
  g.outputs.cull_distances = 0x10;
  g.outputs.next_stage_reads_primitive_id = true;
  NggSubgroup sg{192, 64, 256, false, 7168};
  GeometryRegisters r;
  CHECK(ngg_registers(g, sg, &r));
  CHECK(r.count == 12);
  CHECK(*r.find(kSpiVsOutConfig) == 0x2);
  CHECK(*r.find(kSpiShaderIdxFormat) == 1);
  CHECK(*r.find(kSpiShaderPosFormat) == 0x44);
  // clip 0x03 [7:0], cull 0x10 [15:8], USE_VTX_POINT_SIZE [16], MISC_VEC [21], CCDIST0 [22] (0x03), CCDIST1 [23] (0x10), SIDE_BUS [24].
  CHECK(*r.find(kPaClVsOutCntl) == (0x03u | 0x10u << 8 | 1u << 16 | 1u << 21 | 1u << 22 | 1u << 23 | 1u << 24));
  CHECK(*r.find(kVgtPrimitiveidEn) == 1);
  CHECK(*r.find(kGeMaxOutputPerSubgroup) == 256);
  CHECK(*r.find(kGeNggSubgrpCntl) == 4);
  CHECK(*r.find(kVgtGsInstanceCnt) == 4);
  CHECK(*r.find(kVgtGsOnchipCntl) == 0x100200C0u);
  CHECK(*r.find(kVgtGsMaxVertOut) == 4);
  CHECK(*r.find(kGeCntl) == (64u | 187u << 9));   // 192 - 5 vertices per group (GFX10 workaround)
  CHECK(*r.find(kVgtEsgsRingItemsize) == 16);
  CHECK(!r.find(kGePcAlloc));
  // No GS, no parameters, four positions, per-primitive layer: NO_PC_EXPORT, 2-component index, all positions; ESGS itemsize 1; a vertex
  // primitive shader exporting the primitive id turns provoking-vertex reuse off. 256 vertices: no workaround, BREAK_WAVE_AT_EOI.
  NggGeometry v;
  v.outputs.position_exports = 4;
  v.outputs.per_primitive_layer_viewport_rate = true;
  v.outputs.exports_primitive_id = true;
  v.tess_or_next_uses_primitive_id = true;
  CHECK(ngg_registers(v, NggSubgroup{256, 256, 256, false, 0}, &r));
  CHECK(*r.find(kSpiVsOutConfig) == 0x80 && *r.find(kSpiShaderIdxFormat) == 2 && *r.find(kSpiShaderPosFormat) == 0x4444);
  CHECK(*r.find(kVgtPrimitiveidEn) == 4 && *r.find(kGeNggSubgrpCntl) == 1 && *r.find(kVgtGsMaxVertOut) == 0);
  CHECK(*r.find(kGeCntl) == (256u | 256u << 9 | 1u << 18) && *r.find(kVgtEsgsRingItemsize) == 1);
  CHECK(*r.find(kPaClVsOutCntl) == 0);
  // Few vertices: the workaround goes to 0 rather than negative; with tessellation it does not apply.
  CHECK(ngg_registers(v, NggSubgroup{5, 1, 5, false, 0}, &r) && (*r.find(kGeCntl) >> 9 & 0x1FF) == 0);
  v.stages.tessellation = true;
  CHECK(ngg_registers(v, NggSubgroup{100, 33, 100, false, 0}, &r) && (*r.find(kGeCntl) >> 9 & 0x1FF) == 100);
  CHECK(*r.find(kVgtPrimitiveidEn) == 0);   // provoking-vertex reuse stays on after tessellation
  // Instances and per-instance mode.
  g.gs_invocations = 3;
  CHECK(ngg_registers(g, NggSubgroup{26, 1, 4, true, 0}, &r));
  CHECK(*r.find(kVgtGsInstanceCnt) == (1u | 3u << 2 | 1u << 31) && *r.find(kVgtGsOnchipCntl) == (26u | 1u << 11 | 3u << 22));
  // Refusals: per-primitive parameters (no PRIM_EXPORT_COUNT field), positions out of range, the legacy pipeline, an empty subgroup.
  GeometryRegisters keep;
  keep.count = 3;
  NggGeometry x = g;
  x.outputs.prim_param_exports = 1;
  CHECK(!ngg_registers(x, sg, &keep) && keep.count == 3);
  x = g;
  x.outputs.position_exports = 0;
  CHECK(!ngg_registers(x, sg, &keep));
  x.outputs.position_exports = 5;
  CHECK(!ngg_registers(x, sg, &keep));
  x = g;
  x.stages.ngg = false;
  CHECK(!ngg_registers(x, sg, &keep));
  CHECK(!ngg_registers(g, NggSubgroup{0, 1, 1, false, 0}, &keep));
  CHECK(!ngg_registers(g, NggSubgroup{1, 1, 257, false, 0}, &keep));
  x = g;
  x.gs_max_out_vertices = 512;   // PRIM_AMP_FACTOR is 9 bits
  CHECK(!ngg_registers(x, sg, &keep) && keep.count == 3);
  // PA_CL_NGG_CNTL.
  CHECK(ngg_cntl(true) == 2 && ngg_cntl(false) == 0);
}

void test_legacy() {
  using namespace hardware::amd_navi1x::st;
  GeometryRegisters r;
  LegacyGeometry g;
  CHECK(legacy_geometry_registers(g, &r) && r.count == 1 && *r.find(kGeCntl) == (128u | 256u << 9));
  g.next_uses_primitive_id = true;
  CHECK(legacy_geometry_registers(g, &r) && *r.find(kGeCntl) == (128u | 256u << 9 | 1u << 18));
  g = {};
  g.tessellation = true;
  g.patches_per_group = 32;
  CHECK(legacy_geometry_registers(g, &r) && r.count == 2 && *r.find(kGeCntl) == (32u | 256u << 9 | 1u << 18));
  CHECK(*r.find(kVgtGsOnchipCntl) == (250u | 126u << 11 | 126u << 22));
  g.patches_per_group = 0;
  CHECK(!legacy_geometry_registers(g, &r));
  // A legacy GS with two streams of 4 and 8 components, 16 vertices.
  g = {};
  g.geometry_shader = true;
  g.gs_prims_per_subgroup = 64;
  g.es_verts_per_subgroup = 128;
  g.gs_max_out_vertices = 16;
  g.gs_invocations = 2;
  g.stream_components[0] = 4;
  g.stream_components[1] = 8;
  g.esgs_vertex_stride_dwords = 12;
  CHECK(legacy_geometry_registers(g, &r));
  CHECK(*r.find(kGeCntl) == (64u | 256u << 9));
  CHECK(*r.find(kVgtGsOnchipCntl) == (128u | 64u << 11 | 128u << 22));
  CHECK(*r.find(kVgtGsvsRingOffset1) == 64 && *r.find(kVgtGsvsRingOffset2) == 192 && *r.find(kVgtGsvsRingOffset3) == 192);
  CHECK(*r.find(kVgtGsvsRingItemsize) == 192);
  CHECK(*r.find(kVgtGsVertItemsize) == 4 && *r.find(kVgtGsVertItemsize1) == 8 && *r.find(kVgtGsVertItemsize2) == 0 &&
        *r.find(kVgtGsVertItemsize3) == 0);
  CHECK(*r.find(kVgtGsMaxVertOut) == 16 && *r.find(kVgtGsInstanceCnt) == (1u | 2u << 2) && *r.find(kVgtEsgsRingItemsize) == 12);
  g.stream_components[0] = 0;   // no output at all
  g.stream_components[1] = 0;
  CHECK(!legacy_geometry_registers(g, &r));
  g.stream_components[0] = 4096;   // 4096 * 16 words overflow the 15-bit offsets
  CHECK(!legacy_geometry_registers(g, &r));
}

void test_interface() {
  GroupInfo gi = decode_group_info(0x7u | 100u << 12 | 50u << 22);
  CHECK(gi.ordered_wave_id == 7 && gi.vertices == 100 && gi.primitives == 50);
  MergedWaveInfo mw = decode_merged_wave_info(0x40u | 0x20u << 8 | 0x05u << 16 | 3u << 24 | 4u << 28);
  CHECK(mw.es_lanes == 0x40 && mw.gs_lanes == 0x20 && mw.gs_wave_id == 5 && mw.wave_index == 3 && mw.waves == 4);
  const uint32_t idx[3] = {1, 2, 0x1FF};
  const bool edges[3] = {true, false, true};
  CHECK(*passthrough_primitive(idx, edges) == (1u | 1u << 9 | 2u << 10 | 0x1FFu << 20 | 1u << 29));
  CHECK(*passthrough_primitive(idx, edges, true) == (1u | 1u << 9 | 2u << 10 | 0x1FFu << 20 | 1u << 29 | 1u << 31));
  const uint32_t too_big[3] = {0, 0x200, 0};
  CHECK(!passthrough_primitive(too_big, edges));
  CHECK(*gs_alloc_request(256, 128) == (256u | 128u << 12));
  CHECK(*gs_alloc_request(0x7FF, 0x7FF) == 0x7FF7FFu && !gs_alloc_request(0x800, 0) && !gs_alloc_request(0, 0x800));
  CHECK(*gs_emit_message(kGsOpEmit) == 0x22 && *gs_emit_message(kGsOpCut) == 0x12 && *gs_emit_message(kGsOpEmitCut) == 0x32);
  CHECK(!gs_emit_message(0) && !gs_emit_message(4));
  CHECK(kMsgGsAllocRequest == 9 && kMsgGsDone == 3);
}

}  // namespace

int main() {
  test_stages();
  test_stage_registers();
  test_resources();
  test_cu_masks();
  test_late_alloc();
  test_subgroup();
  test_ngg_registers();
  test_legacy();
  test_interface();
  if (g_failed) {
    printf("AmdNavi1xShaderStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xShaderStateTest: all passed\n");
  return 0;
}
