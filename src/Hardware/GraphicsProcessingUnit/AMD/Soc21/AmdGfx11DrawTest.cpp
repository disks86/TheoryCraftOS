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

// The draw self-test (AmdGfx11Rings::test_draw): one triangle through graphics 11's NGG pipeline on gfx ring 0, into a linear RGBA8 colour
// target, with the state radeonsi programs for such a draw on GFX11.5 (si_state*.c, ac_cmdbuf.c: gfx10_init_graphics_preamble_state; the
// register addresses checked against Linux's gc_11_5_0_offset.h). The CPU then compares every pixel with the triangle's coverage.
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11RingsDetail.hpp"

namespace hardware {

namespace {
using namespace gfx11;

// PM4 register writes by byte address (as Mesa's sid.h names them): SET_CONTEXT_REG from 0x28000, SET_SH_REG from 0xB000, SET_UCONFIG_REG
// from 0x30000.
constexpr uint32_t kOpEventWrite = 0x46, kEventPipelineStatStart = 25, kEventSamplePipelineStat = 30;
constexpr uint32_t kOpSetContextReg = 0x69, kOpSetShRegPkt = 0x76, kOpSetUconfigRegPkt = 0x79, kOpNumInstances = 0x2F, kOpDrawIndexAuto = 0x2D;

// The vertex shader, an NGG passthrough primitive shader (wave32), as llvm-mc 19 assembles it for gfx1151. It first sets EXEC to every lane:
// the hardware does not set it for an NGG wave (the first run on Strix Halo started with lane 0 alone, so two vertices never had a position
// and the clipper dropped the triangle; Mesa's ACO sets it too). Then every lane stores what the hardware gave it (v5 the vertex index, v0 the
// packed primitive, s2 the subgroup's counts, s3 the wave's) at s[8:9] + 16 * lane, for the report; the lanes below the subgroup's primitive
// count (s3[15:8]) export the primitive in v0 (`exp prim v0 done`), and the lanes below its vertex count (s3[7:0]) a position chosen by the
// vertex index: (-0.5, -0.5), (0.5, -0.5), (0, 0.5), z 0, w 1. No GS_ALLOC_REQ: the stage runs with PRIMGEN_PASSTHRU_NO_MSG, as Mesa runs it
// from Navi 23 on. The graphics 11.5 workarounds Mesa's ACO applies are here as well: the wave runs at priority 2 and drops it after an export
// sequence with two NOPs (and a wait for the exports when more code follows); after the scalar unit writes EXEC, s_waitcnt_depctr 0xfff
// (VALUPartialForwardingHazard).
//   s_setprio 2; s_mov_b32 exec_lo, -1; s_waitcnt_depctr 0xfff;
//   v_mbcnt_lo_u32_b32 v6, -1, 0; v_lshlrev_b32 v7, 4, v6; v_mov_b32 v10, v5; v_mov_b32 v11, v0; v_mov_b32 v12, s2; v_mov_b32 v13, s3;
//   global_store_b128 v7, v[10:13], s[8:9];
//   s_bfe_u32 s13, s3, 0x80008; s_mov_b32 s14, exec_lo; v_cmp_gt_u32 vcc_lo, s13, v6; s_and_saveexec_b32 s15, vcc_lo; s_waitcnt_depctr 0xfff;
//   s_cbranch_execz 7; exp prim v0, off, off, off done; s_setprio 0; s_waitcnt_expcnt null, 0x0; s_nop 0; s_nop 0; s_setprio 2;
//   s_mov_b32 exec_lo, s14; s_waitcnt_depctr 0xfff; s_and_b32 s13, s3, 0xff; v_cmp_gt_u32 vcc_lo, s13, v6; s_and_saveexec_b32 s15, vcc_lo;
//   s_waitcnt_depctr 0xfff; s_cbranch_execz 15; v_cmp_eq_u32 vcc_lo, 1, v5; v_cndmask_b32 v1, -0.5, 0.5, vcc_lo;
//   v_cmp_eq_u32 vcc_lo, 2, v5; v_cndmask_b32 v1, v1, 0, vcc_lo; v_cndmask_b32 v2, -0.5, 0.5, vcc_lo; v_mov_b32 v3, 0; v_mov_b32 v4, 1.0;
//   exp pos0 v1, v2, v3, v4 done; s_setprio 0; s_nop 0; s_nop 0; s_endpgm
constexpr uint32_t kVertexShader[] = {
    0xbfb50002u, 0xbefe00c1u, 0xbf880fffu, 0xd71f0006u, 0x000100c1u, 0x300e0c84u, 0x7e140305u, 0x7e160300u, 0x7e180202u, 0x7e1a0203u,
    0xdc760000u, 0x00080a07u, 0x930dff03u, 0x00080008u, 0xbe8e007eu, 0x7c980c0du, 0xbe8f206au, 0xbf880fffu, 0xbfa50007u, 0xf8000941u,
    0x00000000u, 0xbfb50000u, 0xbd7c0000u, 0xbf800000u, 0xbf800000u, 0xbfb50002u, 0xbefe000eu, 0xbf880fffu, 0x8b0dff03u, 0x000000ffu,
    0x7c980c0du, 0xbe8f206au, 0xbf880fffu, 0xbfa5000fu, 0x7c940a81u, 0xd5010001u, 0x01a9e0f1u, 0x7c940a82u, 0xd5010001u, 0x01a90101u,
    0xd5010002u, 0x01a9e0f1u, 0x7e060280u, 0x7e0802f2u, 0xf80008cfu, 0x04030201u, 0xbfb50000u, 0xbf800000u, 0xbf800000u, 0xbfb00000u,
};
static_assert(sizeof(kVertexShader) <= 0x100, "the vertex shader must fit before the pixel shader");
// The pixel shader: stores 0x1234 at s[0:1] (to show it ran), then red, opaque (`exp mrt0 1.0, 0, 0, 1.0 done`, 32-bit ABGR export), with the
// same priority workaround.
//   s_setprio 2; v_mov_b32 v4, 0x1234; v_mov_b32 v5, 0; global_store_b32 v5, v4, s[0:1];
//   v_mov_b32 v0, 1.0; v_mov_b32 v1, 0; v_mov_b32 v2, 0; v_mov_b32 v3, 1.0; exp mrt0 v0, v1, v2, v3 done; s_setprio 0; s_nop 0; s_nop 0;
//   s_endpgm
constexpr uint32_t kPixelShader[] = {0xbfb50002u, 0x7e0802ffu, 0x00001234u, 0x7e0a0280u, 0xdc6a0000u, 0x00000405u, 0x7e0002f2u, 0x7e020280u,
                                     0x7e040280u, 0x7e0602f2u, 0xf800080fu, 0x03020100u, 0xbfb50000u, 0xbf800000u, 0xbf800000u, 0xbfb00000u};
constexpr uint32_t kDrawColor = 0xFF0000FFu;   // R 0xFF, G 0, B 0, A 0xFF as bytes in memory

// The test's memory (one carve-out block): the shaders (256-byte aligned), a fence, the colour target, then the attribute ring (64 KiB
// aligned, 512 KiB for each of up to four shader engines; Mesa gives 768 KiB to 1400 KiB an engine, to keep many waves' attributes). The target is kTargetSize pixels square with that pitch (a multiple of 64 pixels,
// what a linear RGBA8 surface needs on GFX11).
constexpr uint32_t kTargetSize = 64;
constexpr uint64_t kVsOffset = 0, kPsOffset = 0x100, kFenceOffset = 0x200, kVsLanesOffset = 0x400, kPsFlagOffset = 0x600, kStatsOffset = 0x800,
                   kTargetOffset = 0x1000;
constexpr uint32_t kPsFlag = 0x1234;
// SAMPLE_PIPELINESTAT writes 14 64-bit counters on graphics 11 (si_query.c): before the draw at kStatsOffset, after it 128 bytes on.
constexpr uint64_t kStatsAfter = 0x80;
constexpr uint64_t kTargetBytes = uint64_t{kTargetSize} * kTargetSize * 4;
constexpr uint64_t kAttrRingOffset = 0x10000, kAttrRingPerSe = 0x80000, kAttrRingBytes = kAttrRingPerSe * 4;
constexpr uint64_t kDrawBytes = kAttrRingOffset + kAttrRingBytes;
constexpr uint32_t kDrawFence = 0x5EED0001u;
constexpr uint64_t kDrawTimeoutUs = 200000;

static_assert(kVsOffset + sizeof(kVertexShader) <= kPsOffset && kPsOffset + sizeof(kPixelShader) <= kFenceOffset, "the shaders overlap");
static_assert(kTargetOffset + kTargetBytes <= kAttrRingOffset, "the target runs into the attribute ring");
static_assert(kVsLanesOffset + 32 * 16 <= kPsFlagOffset && kStatsOffset + kStatsAfter + 14 * 8 <= kTargetOffset, "the report areas overlap");

constexpr uint32_t f32(float v) { return __builtin_bit_cast(uint32_t, v); }

// Whether the pixel centre (x + 0.5, y + 0.5) is inside the triangle by more than `margin` pixels (1), outside by more than that (-1), or
// too close to an edge to say (0): the rasteriser's tie rules are not modelled. The triangle as the viewport maps it (y down).
int coverage(uint32_t x, uint32_t y, float margin) {
  const float s = static_cast<float>(kTargetSize);
  const float ax = 0.25f * s, ay = 0.25f * s, bx = 0.75f * s, by = 0.25f * s, cx = 0.5f * s, cy = 0.75f * s;
  const float px = static_cast<float>(x) + 0.5f, py = static_cast<float>(y) + 0.5f;
  // Each edge: +1 inside by more than the margin, -1 outside by more, 0 within it (compared squared: no square root in the kernel). The
  // triangle is clockwise in y-down coordinates (A, B, C), so inside is where the cross product is positive.
  auto edge = [&](float x0, float y0, float x1, float y1) {
    const float ex = x1 - x0, ey = y1 - y0;
    const float cross = ex * (py - y0) - ey * (px - x0);
    const bool clear = cross * cross > margin * margin * (ex * ex + ey * ey);
    return clear ? (cross > 0 ? 1 : -1) : 0;
  };
  const int e0 = edge(ax, ay, bx, by), e1 = edge(bx, by, cx, cy), e2 = edge(cx, cy, ax, ay);
  if (e0 < 0 || e1 < 0 || e2 < 0) return -1;
  return e0 > 0 && e1 > 0 && e2 > 0 ? 1 : 0;
}

}  // namespace

AmdGfx11Rings::Error AmdGfx11Rings::test_draw(DrawReport* r) {
  *r = DrawReport{};
  if (!gfx_on_) [[unlikely]] return Error::BadState;
  const uint64_t began = now();
  if (!draw_memory_.valid()) draw_memory_ = memory_.allocate(kDrawBytes, 0x10000);
  if (!draw_memory_.valid()) [[unlikely]] {
    r->step = DrawStep::Memory;
    return Error::NoMemory;
  }
  memory_.fill(draw_memory_, 0, kDrawBytes, 0);
  for (uint32_t i = 0; i < sizeof(kVertexShader) / 4; ++i) memory_.write32(draw_memory_, kVsOffset + i * 4, kVertexShader[i]);
  for (uint32_t i = 0; i < sizeof(kPixelShader) / 4; ++i) memory_.write32(draw_memory_, kPsOffset + i * 4, kPixelShader[i]);
  const uint64_t base = draw_memory_.mc;
  const uint64_t vs = base + kVsOffset, ps = base + kPsOffset, target = base + kTargetOffset, ring = base + kAttrRingOffset;

  const uint64_t first_dword = gfx_.wptr;
  auto ctx = [&](uint32_t reg, uint32_t value) {
    emit(gfx_, packet3(kOpSetContextReg, 1));
    emit(gfx_, (reg - 0x28000u) >> 2);
    emit(gfx_, value);
  };
  auto sh = [&](uint32_t reg, uint32_t value) {
    emit(gfx_, packet3(kOpSetShRegPkt, 1));
    emit(gfx_, (reg - 0xB000u) >> 2);
    emit(gfx_, value);
  };
  auto uconfig = [&](uint32_t reg, uint32_t value) {
    emit(gfx_, packet3(kOpSetUconfigRegPkt, 1));
    emit(gfx_, (reg - 0x30000u) >> 2);
    emit(gfx_, value);
  };

  // Caches: the CPU wrote the shaders through an uncached mapping; drop what the GPU's caches might hold of these pages
  // (gfx_v11_0_emit_mem_sync).
  constexpr uint32_t kGcrCntl = 1u << 14 | 1u << 15 | 1u << 5 | 1u << 4 | 1u << 9 | 1u << 8 | 1u << 7 | 1u << 0;
  emit(gfx_, packet3(kOpAcquireMem, 6));
  emit(gfx_, 0);
  emit(gfx_, 0xFFFFFFFFu);
  emit(gfx_, 0x00FFFFFFu);
  emit(gfx_, 0);
  emit(gfx_, 0);
  emit(gfx_, 0x0000000Au);
  emit(gfx_, kGcrCntl);

  // The preamble (gfx10_init_graphics_preamble_state and radeonsi's GFX11 additions).
  sh(0xB01C, 0xFFFFu | 0x3Fu << 16 | 1u << 22);   // SPI_SHADER_PGM_RSRC3_PS: CU_EN, WAVE_LIMIT, LDS_GROUP_SIZE 1
  sh(0xB324, static_cast<uint32_t>(vs >> 40));      // SPI_SHADER_PGM_HI_ES
  ctx(0x28030, 0);                                   // PA_SC_SCREEN_SCISSOR_TL
  ctx(0x28034, 0x40004000u);                         // PA_SC_SCREEN_SCISSOR_BR
  ctx(0x28240, 0x80000000u);                         // PA_SC_GENERIC_SCISSOR_TL: WINDOW_OFFSET_DISABLE
  ctx(0x28244, 0x40004000u);                         // PA_SC_GENERIC_SCISSOR_BR
  ctx(0x28750, 0xFF);                                // SX_PS_DOWNCONVERT_CONTROL
  ctx(0x28830, 1);                                   // PA_SU_SMALL_PRIM_FILTER_CNTL: SMALL_PRIM_FILTER_ENABLE
  ctx(0x28AAC, 1);                                   // VGT_ESGS_RING_ITEMSIZE
  ctx(0x28C50, 16);                                  // PA_SC_NGG_MODE_CNTL: MAX_DEALLOCS_IN_WAVE
  ctx(0x28C54, 0);                                   // PA_SC_BINNER_CNTL_2: no ping-pong bin order on GFX11.5
  ctx(0x28708, 1);                                   // SPI_SHADER_IDX_FORMAT: 1COMP
  ctx(0x286E0, 0);                                   // SPI_BARYC_CNTL
  ctx(0x28004, 1u << 2);                             // DB_COUNT_CONTROL: DISABLE_CONSERVATIVE_ZPASS_COUNTS
  uconfig(0x30924, 0);                               // GE_MIN_VTX_INDX
  uconfig(0x30964, 0xFFFFFFFFu);                     // GE_MAX_VTX_INDX
  uconfig(0x30928, 0);                               // GE_INDX_OFFSET
  uconfig(0x3092C, 1u << 2);                         // GE_MULTI_PRIM_IB_RESET_EN: DISABLE_FOR_AUTO_INDEX
  uconfig(0x30968, 0);                               // VGT_INSTANCE_BASE_ID
  uconfig(0x3097C, 0);                               // GE_STEREO_CNTL
  uconfig(0x30988, 0);                               // GE_USER_VGPR_EN
  // The attribute ring (ac_emit_cp_gfx11_ge_rings): NGG shaders write their parameters there on GFX11. This draw has none, but radeonsi
  // always programs it.
  uconfig(0x31110, 0x12355123u);                     // SPI_GS_THROTTLE_CNTL1
  uconfig(0x31114, 0x1544Du);                        // SPI_GS_THROTTLE_CNTL2
  uconfig(0x31118, static_cast<uint32_t>(ring >> 16));                                         // SPI_ATTRIBUTE_RING_BASE
  uconfig(0x3111C, (static_cast<uint32_t>(kAttrRingPerSe >> 16) - 1) | 1u << 16 | 1u << 17);    // SIZE (64 KiB units, less one), BIG_PAGE, L1_POLICY 1

  // The NGG stage (gfx10_shader_ngg for a passthrough vertex shader, wave32, no user SGPRs).
  constexpr uint32_t kRsrc1 = 0xC0u << 12 | 1u << 21 | 1u << 25;   // FLOAT_MODE 0xC0, DX10_CLAMP, MEM_ORDERED; VGPRS 0 (8 registers)
  const uint64_t lanes = base + kVsLanesOffset, flag = base + kPsFlagOffset;
  sh(0xB320, static_cast<uint32_t>(vs >> 8));       // SPI_SHADER_PGM_LO_ES
  sh(0xB228, kRsrc1 | 1);                            // SPI_SHADER_PGM_RSRC1_GS: 16 VGPRs (v0 .. v13)
  sh(0xB22C, 2u << 1);                               // SPI_SHADER_PGM_RSRC2_GS: two user SGPRs (s8, s9), VertexID only
  sh(0xB230, lo(lanes));                             // SPI_SHADER_USER_DATA_GS_0, _1: where the lanes' inputs go
  sh(0xB234, hi(lanes));
  sh(0xB21C, 0xFFFFu | 0x3Fu << 16);                 // SPI_SHADER_PGM_RSRC3_GS: CU_EN, WAVE_LIMIT
  sh(0xB204, 1u);                                    // SPI_SHADER_PGM_RSRC4_GS: CU_EN, no late alloc
  ctx(0x287FC, 128);                                 // GE_MAX_OUTPUT_PER_SUBGROUP
  ctx(0x28B4C, 1);                                   // GE_NGG_SUBGRP_CNTL: PRIM_AMP_FACTOR 1
  ctx(0x28A84, 0);                                   // VGT_PRIMITIVEID_EN
  ctx(0x28B38, 1);                                   // VGT_GS_MAX_VERT_OUT
  ctx(0x28B90, 0);                                   // VGT_GS_INSTANCE_CNT
  ctx(0x286C4, 1u << 7);                             // SPI_VS_OUT_CONFIG: NO_PC_EXPORT
  ctx(0x2870C, 4);                                   // SPI_SHADER_POS_FORMAT: POS0 4COMP
  ctx(0x28818, 0x43F);                               // PA_CL_VTE_CNTL: X/Y/Z scale and offset, W0 format
  ctx(0x2881C, 3u << 29);                            // PA_CL_VS_OUT_CNTL: bypass the VRS rate combiners
  ctx(0x28B54, 2u << 3 | 1u << 13 | 2u << 15 | 1u << 22 | 1u << 25 | 1u << 26);   // VGT_SHADER_STAGES_EN: ES real, PRIMGEN, wave32, passthrough
  ctx(0x28838, 30u << 2);                            // PA_CL_NGG_CNTL: VERTEX_REUSE_DEPTH 30
  uconfig(0x3096C, 128u | 128u << 9 | 252u << 21);   // GE_CNTL: 128 primitives and vertices a subgroup, PRIM_GRP_SIZE 252
  uconfig(0x30980, 0x3FFu << 1);                     // GE_PC_ALLOC: no oversubscription
  uconfig(0x30998, 2);                               // VGT_GS_OUT_PRIM_TYPE: TRISTRIP (triangles)
  uconfig(0x30908, 4);                               // VGT_PRIMITIVE_TYPE: DI_PT_TRILIST

  // The pixel shader.
  sh(0xB020, static_cast<uint32_t>(ps >> 8));       // SPI_SHADER_PGM_LO_PS
  sh(0xB024, static_cast<uint32_t>(ps >> 40));      // SPI_SHADER_PGM_HI_PS
  sh(0xB028, kRsrc1);                                // SPI_SHADER_PGM_RSRC1_PS
  sh(0xB02C, 2u << 1);                               // SPI_SHADER_PGM_RSRC2_PS: two user SGPRs (s0, s1)
  sh(0xB030, lo(flag));                              // SPI_SHADER_USER_DATA_PS_0, _1: the flag the pixel shader sets
  sh(0xB034, hi(flag));
  sh(0xB004, 0xFFFFu);                               // SPI_SHADER_PGM_RSRC4_PS: CU_EN
  ctx(0x28710, 0);                                   // SPI_SHADER_Z_FORMAT: none
  ctx(0x28714, 9);                                   // SPI_SHADER_COL_FORMAT: MRT0 32_ABGR
  ctx(0x286CC, 1u << 1);                             // SPI_PS_INPUT_ENA: PERSP_CENTER (one input must be on)
  ctx(0x286D0, 1u << 1);                             // SPI_PS_INPUT_ADDR
  ctx(0x286D8, 1u << 15);                            // SPI_PS_IN_CONTROL: no interpolants, PS_W32_EN
  ctx(0x2880C, 1u << 4);                             // DB_SHADER_CONTROL: EARLY_Z_THEN_LATE_Z
  ctx(0x2823C, 0xF);                                 // CB_SHADER_MASK
  ctx(0x28754, 0);                                   // SX_PS_DOWNCONVERT: no conversion (32-bit export)

  // The target and the fixed function state.
  ctx(0x28C60, static_cast<uint32_t>(target >> 8));  // CB_COLOR0_BASE
  ctx(0x28E40, static_cast<uint32_t>(target >> 40)); // CB_COLOR0_BASE_EXT
  ctx(0x28C6C, 0);                                   // CB_COLOR0_VIEW
  ctx(0x28C70, 10u | 1u << 15 | 1u << 17);           // CB_COLOR0_INFO: COLOR_8_8_8_8, UNORM, SWAP_STD, BLEND_CLAMP, SIMPLE_FLOAT
  ctx(0x28C74, 0);                                   // CB_COLOR0_ATTRIB
  ctx(0x28C78, 0);                                   // CB_COLOR0_FDCC_CONTROL: no DCC
  ctx(0x28C94, 0);                                   // CB_COLOR0_DCC_BASE
  ctx(0x28EC0, (kTargetSize - 1) | (kTargetSize - 1) << 14);   // CB_COLOR0_ATTRIB2: MIP0_HEIGHT, MIP0_WIDTH (the pitch)
  ctx(0x28EE0, 1u << 24);                            // CB_COLOR0_ATTRIB3: linear, 2D
  ctx(0x28CAC, 0);                                   // CB_COLOR1_INFO: no second target
  ctx(0x28040, 0);                                   // DB_Z_INFO: Z_INVALID
  ctx(0x28044, 0);                                   // DB_STENCIL_INFO: STENCIL_INVALID
  ctx(0x28800, 0);                                   // DB_DEPTH_CONTROL
  ctx(0x28000, 1u << 16);                            // DB_RENDER_CONTROL: OREO_MODE O_THEN_B
  ctx(0x28238, 0xF);                                 // CB_TARGET_MASK
  ctx(0x28808, 1u << 4 | 0xCCu << 16);               // CB_COLOR_CONTROL: MODE NORMAL, ROP3 COPY
  ctx(0x28780, 0);                                   // CB_BLEND0_CONTROL: no blending
  ctx(0x28204, 0x80000000u);                         // PA_SC_WINDOW_SCISSOR_TL
  ctx(0x28208, kTargetSize | kTargetSize << 16);     // PA_SC_WINDOW_SCISSOR_BR
  ctx(0x28250, 0x80000000u);                         // PA_SC_VPORT_SCISSOR_0_TL
  ctx(0x28254, kTargetSize | kTargetSize << 16);     // PA_SC_VPORT_SCISSOR_0_BR
  const float half = static_cast<float>(kTargetSize) / 2;
  ctx(0x2843C, f32(half));                           // PA_CL_VPORT_XSCALE
  ctx(0x28440, f32(half));                           // XOFFSET
  ctx(0x28444, f32(half));                           // YSCALE (y down: ndc -1 at the top)
  ctx(0x28448, f32(half));                           // YOFFSET
  ctx(0x2844C, f32(1.0f));                           // ZSCALE
  ctx(0x28450, 0);                                   // ZOFFSET
  ctx(0x282D0, 0);                                   // PA_SC_VPORT_ZMIN_0
  ctx(0x282D4, f32(1.0f));                           // PA_SC_VPORT_ZMAX_0
  ctx(0x28814, 0);                                   // PA_SU_SC_MODE_CNTL: no culling
  ctx(0x28A48, 1u << 1 | 1u << 5);                   // PA_SC_MODE_CNTL_0: VPORT_SCISSOR_ENABLE, ALTERNATE_RBS_PER_TILE
  ctx(0x28804, 1u << 16 | 1u << 17 | 1u << 20);       // DB_EQAA: HIGH_QUALITY_INTERSECTIONS, INCOHERENT_EQAA_READS, STATIC_ANCHOR_ASSOCIATIONS
  ctx(0x28BE0, 0);                                   // PA_SC_AA_CONFIG
  ctx(0x28BE4, 0x2D);                                // PA_SU_VTX_CNTL: PIX_CENTER, ROUND_TO_EVEN, 16.8 fixed point
  ctx(0x28234, 0);                                   // PA_SU_HARDWARE_SCREEN_OFFSET

  // The pipeline statistics around the draw (where its vertices and primitives went, if nothing comes out).
  const uint64_t stats = base + kStatsOffset;
  emit(gfx_, packet3(kOpEventWrite, 0));
  emit(gfx_, kEventPipelineStatStart);
  emit(gfx_, packet3(kOpEventWrite, 2));
  emit(gfx_, kEventSamplePipelineStat | 2u << 8);
  emit(gfx_, lo(stats));
  emit(gfx_, hi(stats));
  // The draw: three vertices, one instance.
  emit(gfx_, packet3(kOpNumInstances, 0));
  emit(gfx_, 1);
  emit(gfx_, packet3(kOpDrawIndexAuto, 1));
  emit(gfx_, 3);
  emit(gfx_, 2);   // VGT_DRAW_INITIATOR: SOURCE_SELECT auto index
  emit(gfx_, packet3(kOpEventWrite, 2));
  emit(gfx_, kEventSamplePipelineStat | 2u << 8);
  emit(gfx_, lo(stats + kStatsAfter));
  emit(gfx_, hi(stats + kStatsAfter));

  // The fence: CACHE_FLUSH_AND_INV_TS_EVENT at the end of the pipe (the colour caches written back), GL2 written back, then the value.
  const uint64_t fence = base + kFenceOffset;
  emit(gfx_, packet3(kOpReleaseMem, 6));
  emit(gfx_, 1u << 22 | 1u << 21 | 1u << 13 | 1u << 12 | 3u << 25 | 0x14u | 5u << 8);
  emit(gfx_, 1u << 29);
  emit(gfx_, lo(fence));
  emit(gfx_, hi(fence));
  emit(gfx_, kDrawFence);
  emit(gfx_, 0);
  emit(gfx_, 0);
  commit(gfx_);
  r->packets_dwords = static_cast<uint32_t>(gfx_.wptr - first_dword);

  const bool done = poll(kDrawTimeoutUs, [&] { return memory_.read32(draw_memory_, kFenceOffset) == kDrawFence; });
  r->microseconds = now() - began;
  r->grbm_status = read(kGrbmStatus);
  r->cp_stat = read(kCpStat);
  r->fence = memory_.read32(draw_memory_, kFenceOffset);
  r->ps_flag = memory_.read32(draw_memory_, kPsFlagOffset);
  for (uint32_t lane = 0; lane < 4; ++lane)
    for (uint32_t i = 0; i < 4; ++i) r->vs_lanes[lane][i] = memory_.read32(draw_memory_, kVsLanesOffset + lane * 16 + i * 4);
  // (Each counter's low 32 bits: the draw's are far below.)
  for (uint32_t i = 0; i < kDrawStats; ++i)
    r->stats[i] = memory_.read32(draw_memory_, kStatsOffset + kStatsAfter + i * 8) - memory_.read32(draw_memory_, kStatsOffset + i * 8);
  if (!done) [[unlikely]] {
    r->step = DrawStep::Fence;
    return Error::Timeout;
  }
  // Every pixel: the triangle's inside red, its outside untouched; the pixels within half a pixel of an edge may be either.
  for (uint32_t y = 0; y < kTargetSize; ++y) {
    for (uint32_t x = 0; x < kTargetSize; ++x) {
      const uint32_t pixel = memory_.read32(draw_memory_, kTargetOffset + (uint64_t{y} * kTargetSize + x) * 4);
      const int c = coverage(x, y, 0.5f);
      const bool drawn = pixel == kDrawColor;
      r->drawn += drawn;
      if (c == 0) continue;
      const bool wrong = c > 0 ? !drawn : pixel != 0;
      if (wrong && r->wrong == 0) {
        r->first_wrong = y * kTargetSize + x;
        r->first_wrong_value = pixel;
      }
      r->wrong += wrong;
      r->inside += c > 0;
    }
  }
  r->center = memory_.read32(draw_memory_, kTargetOffset + (uint64_t{kTargetSize / 2} * kTargetSize + kTargetSize / 2) * 4);
  if (r->wrong != 0 || r->inside == 0) [[unlikely]] {
    r->step = DrawStep::Pixels;
    return Error::BadState;
  }
  r->step = DrawStep::Done;
  return Error::None;
}

}  // namespace hardware
