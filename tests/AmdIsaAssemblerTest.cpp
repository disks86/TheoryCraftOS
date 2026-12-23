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

// The AmdIsa assembler (GcnShaderIsa.md 5.2.1-5.2.4, 5.9.5, 5.9.6). The GFX8 and GFX11.5 expectations are LLVM's encodings
// (llvm-mc -mcpu=polaris10 / gfx1151, as recorded in tests/GcnIsaFixtures.inc and tests/Rdna3IsaFixtures.inc); the others are worked
// out by hand from the document's layouts and its examples, with the field arithmetic written next to them. Then the failure paths: every
// EncodeStatus, stickiness, and running out of memory.
#include "FakeAmdIsaHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaAssembler.hpp"

using namespace hardware::amd_isa;
using amdisatest::level;
using amdisatest::TestAllocator;

namespace {

struct Case {
  const char* what;
  GfxLevel lv;
  void (*run)(AmdIsaAssembler&);
  uint32_t words[4];
  uint32_t count;
};

constexpr Operand f(uint32_t which) { return inline_float(which); }   // 0 0.5, 1 -0.5, 2 1.0, 3 -1.0, 4 2.0, 5 -2.0, 6 4.0, 7 -4.0, 8 1/(2pi)
Vop3Mods mods(uint8_t abs, uint8_t neg, bool clamp = false, uint8_t omod = 0) {
  Vop3Mods m;
  m.abs = abs;
  m.neg = neg;
  m.clamp = clamp;
  m.omod = omod;
  return m;
}
SmemArgs smem_args(const Operand& sdata, uint32_t sbase, int32_t offset) {
  SmemArgs a;
  a.sdata = sdata;
  a.sbase = sbase;
  a.offset = offset;
  return a;
}

const Case kCases[] = {
    // ---- GFX8 (LLVM, polaris10)
    {"s_mov_b32 s0, s1", GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.sop1(Sop1::s_mov_b32, sgpr(0), sgpr(1)); }, {0xBE800001u}, 1},
    {"s_mov_b32 s5, 0x12345678", GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.sop1(Sop1::s_mov_b32, sgpr(5), literal(0x12345678u)); },
     {0xBE8500FFu, 0x12345678u}, 2},
    {"s_mov_b32 s5, -16", GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.sop1(Sop1::s_mov_b32, sgpr(5), inline_int(-16)); }, {0xBE8500D0u}, 1},
    {"s_mov_b32 m0, s3", GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.sop1(Sop1::s_mov_b32, m0(), sgpr(3)); }, {0xBEFC0003u}, 1},
    {"s_mov_b64 s[2:3], exec", GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.sop1(Sop1::s_mov_b64, sgpr(2), exec()); }, {0xBE82017Eu}, 1},
    {"s_add_u32 s0, s1, 0x100", GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.sop2(Sop2::s_add_u32, sgpr(0), sgpr(1), literal(0x100)); },
     {0x8000FF01u, 0x00000100u}, 2},
    {"s_andn2_b64 exec, exec, vcc", GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.sop2(Sop2::s_andn2_b64, exec(), exec(), vcc()); }, {0x89FE6A7Eu}, 1},
    {"s_movk_i32 s0, 0x1234", GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.sopk(Sopk::s_movk_i32, sgpr(0), 0x1234); }, {0xB0001234u}, 1},
    {"s_cmp_lt_i32 s2, 0x10000", GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.sopc(Sopc::s_cmp_lt_i32, sgpr(2), literal(0x10000)); },
     {0xBF04FF02u, 0x00010000u}, 2},
    {"s_endpgm", GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.sopp(Sopp::s_endpgm); }, {0xBF810000u}, 1},
    {"s_waitcnt vmcnt(0)", GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.sopp(Sopp::s_waitcnt, 0x0F70); }, {0xBF8C0F70u}, 1},
    {"s_branch 5", GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.branch(Sopp::s_branch, 6); }, {0xBF820005u}, 1},
    {"s_load_dwordx4 s[0:3], s[4:5], 0x10", GfxLevel::Gfx8,
     [](AmdIsaAssembler& a) { a.smem(Smem::s_load_dwordx4, smem_args(sgpr(0), 4, 0x10)); }, {0xC00A0002u, 0x00000010u}, 2},
    {"s_load_dword s3, s[2:3], 0xfffff", GfxLevel::Gfx8,
     [](AmdIsaAssembler& a) { a.smem(Smem::s_load_dword, smem_args(sgpr(3), 2, 0xFFFFF)); }, {0xC00200C1u, 0x000FFFFFu}, 2},
    {"s_buffer_load_dword s0, s[4:7], 0x4", GfxLevel::Gfx8,
     [](AmdIsaAssembler& a) { a.smem(Smem::s_buffer_load_dword, smem_args(sgpr(0), 4, 4)); }, {0xC0220002u, 0x00000004u}, 2},
    {"v_mov_b32 v7, s3", GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.vop1(Vop1::v_mov_b32, vgpr(7), sgpr(3)); }, {0x7E0E0203u}, 1},
    {"v_mov_b32 v7, 1.0", GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.vop1(Vop1::v_mov_b32, vgpr(7), f(2)); }, {0x7E0E02F2u}, 1},
    {"v_mov_b32 v255, -4.0", GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.vop1(Vop1::v_mov_b32, vgpr(255), f(7)); }, {0x7FFE02F7u}, 1},
    {"v_readfirstlane_b32 s4, v2", GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.vop1(Vop1::v_readfirstlane_b32, sgpr(4), vgpr(2)); },
     {0x7E080502u}, 1},
    {"v_add_f32 v0, v1, v2", GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.vop2(Vop2::v_add_f32, vgpr(0), vgpr(1), vgpr(2)); }, {0x02000501u}, 1},
    {"v_add_f32 v0, 0x40490fdb, v1", GfxLevel::Gfx8,
     [](AmdIsaAssembler& a) { a.vop2(Vop2::v_add_f32, vgpr(0), literal(0x40490FDBu), vgpr(1)); }, {0x020002FFu, 0x40490FDBu}, 2},
    {"v_cndmask_b32 v0, v1, v2, vcc", GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.vop2(Vop2::v_cndmask_b32, vgpr(0), vgpr(1), vgpr(2)); },
     {0x00000501u}, 1},
    {"v_madmk_f32 v0, v1, 0x3f800000, v2", GfxLevel::Gfx8,
     [](AmdIsaAssembler& a) { a.vop2_k(Vop2::v_madmk_f32, vgpr(0), vgpr(1), vgpr(2), 0x3F800000u); }, {0x2E000501u, 0x3F800000u}, 2},
    {"v_madak_f32 v0, v1, v2, 0x3f800000", GfxLevel::Gfx8,
     [](AmdIsaAssembler& a) { a.vop2_k(Vop2::v_madak_f32, vgpr(0), vgpr(1), vgpr(2), 0x3F800000u); }, {0x30000501u, 0x3F800000u}, 2},
    {"v_cmp_lt_f32 vcc, v1, v2", GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.vopc(Vopc::v_cmp_lt_f32, vgpr(1), vgpr(2)); }, {0x7C820501u}, 1},
    {"v_cmp_eq_u32 vcc, s3, v2", GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.vopc(Vopc::v_cmp_eq_u32, sgpr(3), vgpr(2)); }, {0x7D940403u}, 1},
    {"v_cmp_lt_f32 s[0:1], v1, v2", GfxLevel::Gfx8,
     [](AmdIsaAssembler& a) { a.vop3(vop3_op(Vopc::v_cmp_lt_f32), sgpr(0), vgpr(1), vgpr(2), Operand()); }, {0xD0410000u, 0x00020501u}, 2},
    {"v_cmp_gt_f32 s[4:5], |v1|, -v2", GfxLevel::Gfx8,
     [](AmdIsaAssembler& a) { a.vop3(vop3_op(Vopc::v_cmp_gt_f32), sgpr(4), vgpr(1), vgpr(2), Operand(), mods(1, 2)); },
     {0xD0440104u, 0x40020501u}, 2},
    {"v_add_u32_e64 v5, s[0:1], -1, v3", GfxLevel::Gfx8,
     [](AmdIsaAssembler& a) { a.vop3(vop3_op(Vop2::v_add_co_u32), vgpr(5), inline_int(-1), vgpr(3), Operand(), Vop3Mods(), sgpr(0)); },
     {0xD1190005u, 0x000206C1u}, 2},
    {"v_mad_f32 v0, -v1, |v2|, v3 clamp mul:2", GfxLevel::Gfx8,
     [](AmdIsaAssembler& a) { a.vop3(vop3_op(Vop3::v_mad_f32), vgpr(0), vgpr(1), vgpr(2), vgpr(3), mods(2, 1, true, 1)); },
     {0xD1C18200u, 0x2C0E0501u}, 2},
    {"v_mad_f32 v0, v1, 2.0, -v3 mul:4", GfxLevel::Gfx8,
     [](AmdIsaAssembler& a) { a.vop3(vop3_op(Vop3::v_mad_f32), vgpr(0), vgpr(1), f(4), vgpr(3), mods(0, 4, false, 2)); },
     {0xD1C10000u, 0x940DE901u}, 2},
    {"v_add_f32_e64 v0, -v1, |v2|", GfxLevel::Gfx8,
     [](AmdIsaAssembler& a) { a.vop3(vop3_op(Vop2::v_add_f32), vgpr(0), vgpr(1), vgpr(2), Operand(), mods(2, 1)); },
     {0xD1010200u, 0x20020501u}, 2},
    {"v_floor_f32_e64 v0, |v1|", GfxLevel::Gfx8,
     [](AmdIsaAssembler& a) { a.vop3(vop3_op(Vop1::v_floor_f32), vgpr(0), vgpr(1), Operand(), Operand(), mods(1, 0)); },
     {0xD15F0100u, 0x00000101u}, 2},
    {"v_cndmask_b32_e64 v0, v1, v2, s[4:5]", GfxLevel::Gfx8,
     [](AmdIsaAssembler& a) { a.vop3(vop3_op(Vop2::v_cndmask_b32), vgpr(0), vgpr(1), vgpr(2), sgpr(4)); }, {0xD1000000u, 0x00120501u}, 2},

    // ---- GFX11.5 (LLVM, gfx1151)
    {"s_mov_b32 m0, s3", GfxLevel::Gfx11_5, [](AmdIsaAssembler& a) { a.sop1(Sop1::s_mov_b32, m0(), sgpr(3)); }, {0xBEFD0003u}, 1},
    {"s_mov_b32 s0, null", GfxLevel::Gfx11_5, [](AmdIsaAssembler& a) { a.sop1(Sop1::s_mov_b32, sgpr(0), null()); }, {0xBE80007Cu}, 1},
    {"s_endpgm", GfxLevel::Gfx11_5, [](AmdIsaAssembler& a) { a.sopp(Sopp::s_endpgm); }, {0xBFB00000u}, 1},
    {"s_cbranch_vccnz -2", GfxLevel::Gfx11_5, [](AmdIsaAssembler& a) { a.emit(0); a.branch(Sopp::s_cbranch_vccnz, 0); },
     {0x00000000u, 0xBFA4FFFEu}, 2},
    {"s_waitcnt_depctr 0xfff", GfxLevel::Gfx11_5, [](AmdIsaAssembler& a) { a.sopp(Sopp::s_waitcnt_depctr, 0xFFF); }, {0xBF880FFFu}, 1},
    {"s_waitcnt_vscnt null, 0x0", GfxLevel::Gfx11_5, [](AmdIsaAssembler& a) { a.sopk(Sopk::s_waitcnt_vscnt, null(), 0); }, {0xBC7C0000u}, 1},
    {"s_load_b32 s5, s[6:7], 0x10", GfxLevel::Gfx11_5, [](AmdIsaAssembler& a) { a.smem(Smem::s_load_dword, smem_args(sgpr(5), 6, 0x10)); },
     {0xF4000143u, 0xF8000010u}, 2},
    {"s_load_b64 s[0:1], s[2:3], -0x8", GfxLevel::Gfx11_5,
     [](AmdIsaAssembler& a) { a.smem(Smem::s_load_dwordx2, smem_args(sgpr(0), 2, -8)); }, {0xF4040001u, 0xF81FFFF8u}, 2},
    {"s_buffer_load_b128 s[16:19], s[8:11], 0xfff00", GfxLevel::Gfx11_5,
     [](AmdIsaAssembler& a) { a.smem(Smem::s_buffer_load_dwordx4, smem_args(sgpr(16), 8, 0xFFF00)); }, {0xF4280404u, 0xF80FFF00u}, 2},
    {"v_mov_b32 v1, 0.15915494", GfxLevel::Gfx11_5, [](AmdIsaAssembler& a) { a.vop1(Vop1::v_mov_b32, vgpr(1), f(8)); }, {0x7E0202F8u}, 1},
    {"v_rsq_f32 v3, s4", GfxLevel::Gfx11_5, [](AmdIsaAssembler& a) { a.vop1(Vop1::v_rsq_f32, vgpr(3), sgpr(4)); }, {0x7E065C04u}, 1},
    {"v_fmac_f32 v1, v2, v3", GfxLevel::Gfx11_5, [](AmdIsaAssembler& a) { a.vop2(Vop2::v_fmac_f32, vgpr(1), vgpr(2), vgpr(3)); }, {0x56020702u}, 1},
    {"v_cndmask_b32 v1, -0.5, v3, vcc_lo", GfxLevel::Gfx11_5,
     [](AmdIsaAssembler& a) { a.vop2(Vop2::v_cndmask_b32, vgpr(1), f(1), vgpr(3)); }, {0x020206F1u}, 1},
    {"v_fmamk_f32 v0, v1, 0x3f800000, v2", GfxLevel::Gfx11_5,
     [](AmdIsaAssembler& a) { a.vop2_k(Vop2::v_fmamk_f32, vgpr(0), vgpr(1), vgpr(2), 0x3F800000u); }, {0x58000501u, 0x3F800000u}, 2},
    {"v_cmp_gt_u32 vcc_lo, s13, v6", GfxLevel::Gfx11_5, [](AmdIsaAssembler& a) { a.vopc(Vopc::v_cmp_gt_u32, sgpr(13), vgpr(6)); },
     {0x7C980C0Du}, 1},
    {"v_fma_f32 v1, v2, s3, 1.0", GfxLevel::Gfx11_5,
     [](AmdIsaAssembler& a) { a.vop3(vop3_op(Vop3::v_fma_f32), vgpr(1), vgpr(2), sgpr(3), f(2)); }, {0xD6130001u, 0x03C80702u}, 2},
    {"v_fma_f32 v1, v2, 0x12345678, v3", GfxLevel::Gfx11_5,
     [](AmdIsaAssembler& a) { a.vop3(vop3_op(Vop3::v_fma_f32), vgpr(1), vgpr(2), literal(0x12345678u), vgpr(3)); },
     {0xD6130001u, 0x040DFF02u, 0x12345678u}, 3},
    {"v_fma_f32 v1, -v2, |v3|, -|v4| clamp", GfxLevel::Gfx11_5,
     [](AmdIsaAssembler& a) { a.vop3(vop3_op(Vop3::v_fma_f32), vgpr(1), vgpr(2), vgpr(3), vgpr(4), mods(6, 5, true)); },
     {0xD6138601u, 0xA4120702u}, 2},
    {"v_mul_hi_u32 v1, v2, s3", GfxLevel::Gfx11_5,
     [](AmdIsaAssembler& a) { a.vop3(vop3_op(Vop3::v_mul_hi_u32), vgpr(1), vgpr(2), sgpr(3), Operand()); }, {0xD72D0001u, 0x00000702u}, 2},
    {"v_rcp_f32_e64 v1, |v2|", GfxLevel::Gfx11_5,
     [](AmdIsaAssembler& a) { a.vop3(vop3_op(Vop1::v_rcp_f32), vgpr(1), vgpr(2), Operand(), Operand(), mods(1, 0)); },
     {0xD5AA0101u, 0x00000102u}, 2},
    {"v_cmp_lt_f32_e64 vcc_lo, -v1, |v2|", GfxLevel::Gfx11_5,
     [](AmdIsaAssembler& a) { a.vop3(vop3_op(Vopc::v_cmp_lt_f32), vcc(), vgpr(1), vgpr(2), Operand(), mods(2, 1)); },
     {0xD411026Au, 0x20020501u}, 2},
    {"v_add_co_u32 v1, s4, v2, v3", GfxLevel::Gfx11_5,
     [](AmdIsaAssembler& a) { a.vop3(vop3_op(Vop3::v_add_co_u32_e64), vgpr(1), vgpr(2), vgpr(3), Operand(), Vop3Mods(), sgpr(4)); },
     {0xD7000401u, 0x00020702u}, 2},
    {"v_mad_u64_u32 v[0:1], s2, v1, v2, v[4:5]", GfxLevel::Gfx11_5,
     [](AmdIsaAssembler& a) { a.vop3(vop3_op(Vop3::v_mad_u64_u32), vgpr(0), vgpr(1), vgpr(2), vgpr(4), Vop3Mods(), sgpr(2)); },
     {0xD6FE0200u, 0x04120501u}, 2},

    // ---- by hand from the document
    // SMRD (GFX6): op [26:22], sdst [21:15], sbase/2 [14:9], imm [8], offset [7:0] in dwords: 0xC0000000 | 5<<15 | 3<<9 | 1<<8 | 4.
    {"s_load_dword s5, s[6:7], 0x4 (GFX6)", GfxLevel::Gfx6, [](AmdIsaAssembler& a) { a.smem(Smem::s_load_dword, smem_args(sgpr(5), 6, 16)); },
     {0xC0028704u}, 1},
    // GFX7: a dword offset above 255 goes in a literal (offset field 255, imm 0).
    {"s_load_dword s5, s[6:7], 0x400 (GFX7)", GfxLevel::Gfx7,
     [](AmdIsaAssembler& a) { a.smem(Smem::s_load_dword, smem_args(sgpr(5), 6, 0x1000)); }, {0xC00286FFu, 0x00000400u}, 2},
    // GFX10 SMEM: soffset NULL is 125 on GFX10 (0xFA000000 in w1).
    {"s_load_dword s5, s[6:7], 0x10 (GFX10)", GfxLevel::Gfx10,
     [](AmdIsaAssembler& a) { a.smem(Smem::s_load_dword, smem_args(sgpr(5), 6, 0x10)); }, {0xF4000143u, 0xFA000010u}, 2},
    // GFX12 SMEM: op [18:13], NULL soffset 124.
    {"s_load_b32 s5, s[6:7], 0x10 (GFX12)", GfxLevel::Gfx12, [](AmdIsaAssembler& a) { a.smem(Smem::s_load_dword, smem_args(sgpr(5), 6, 0x10)); },
     {0xF4000143u, 0xF8000010u}, 2},
    // GFX9 SMEM with soe: an SGPR offset (w1 [31:25]) and an immediate one.
    {"s_load_dword s5, s[6:7], s9 offset:0x10 (GFX9)", GfxLevel::Gfx9,
     [](AmdIsaAssembler& a) {
       SmemArgs s = smem_args(sgpr(5), 6, 0x10);
       s.soffset = sgpr(9);
       a.smem(Smem::s_load_dword, s);
     },
     {0xC0024143u, 0x12000010u}, 2},
    // GFX7 VOP3 (GFX6 layout): op [25:17]; v_mad_f32 is 0x141.
    {"v_mad_f32 v0, v1, v2, v3 (GFX7)", GfxLevel::Gfx7,
     [](AmdIsaAssembler& a) { a.vop3(vop3_op(Vop3::v_mad_f32), vgpr(0), vgpr(1), vgpr(2), vgpr(3)); }, {0xD2820000u, 0x040E0501u}, 2},
    // GFX7 VOP1 promoted: + 0x180 (v_floor_f32 0x24 -> 0x1A4).
    {"v_floor_f32_e64 v0, v1 (GFX7)", GfxLevel::Gfx7,
     [](AmdIsaAssembler& a) { a.vop3(vop3_op(Vop1::v_floor_f32), vgpr(0), vgpr(1), Operand(), Operand()); }, {0xD3480000u, 0x00000101u}, 2},
    // GFX10: one literal in VOP3, shared by two sources with the same value.
    {"v_fma_f32 v1, 0x40490fdb, 0x40490fdb, v3 (GFX10)", GfxLevel::Gfx10,
     [](AmdIsaAssembler& a) { a.vop3(vop3_op(Vop3::v_fma_f32), vgpr(1), literal(0x40490FDBu), literal(0x40490FDBu), vgpr(3)); },
     {0xD54B0001u, 0x040DFEFFu, 0x40490FDBu}, 3},
    // VOP3P: GFX9 prefix 0x1A7 [31:23], GFX10+ 0xCC [31:24]; default opsel_hi 0b111 -> w0 bit 14 and w1 [28:27].
    {"v_pk_add_f16 v0, v1, v2 (GFX9)", GfxLevel::Gfx9,
     [](AmdIsaAssembler& a) { a.vop3p(Vop3p::v_pk_add_f16, vgpr(0), vgpr(1), vgpr(2), Operand()); }, {0xD38F4000u, 0x18020501u}, 2},
    {"v_pk_add_f16 v0, v1, v2 (GFX10)", GfxLevel::Gfx10,
     [](AmdIsaAssembler& a) { a.vop3p(Vop3p::v_pk_add_f16, vgpr(0), vgpr(1), vgpr(2), Operand()); }, {0xCC0F4000u, 0x18020501u}, 2},
    {"v_pk_add_f16 v0, v1, v2 op_sel:[1,0] op_sel_hi:[0,1] neg_lo:[1,0] neg_hi:[0,1] clamp (GFX9)", GfxLevel::Gfx9,
     [](AmdIsaAssembler& a) {
       Vop3pMods m;
       m.opsel = 1;
       m.opsel_hi = 2;
       m.neg_lo = 1;
       m.neg_hi = 2;
       m.clamp = true;
       a.vop3p(Vop3p::v_pk_add_f16, vgpr(0), vgpr(1), vgpr(2), Operand(), m);
     },
     {0xD38F8A00u, 0x30020501u}, 2},
    // DPP16 (GFX9): src0 = 250, then row_mask [31:28], bank_mask [27:24], bound_ctrl [19], dpp_ctrl [16:8], src0 [7:0].
    {"v_mov_b32_dpp v0, v1 quad_perm:[0,1,2,3] bound_ctrl:0", GfxLevel::Gfx9,
     [](AmdIsaAssembler& a) {
       VopExtension e;
       e.kind = VopExtension::Kind::Dpp16;
       e.dpp16.bound_ctrl = true;
       a.vop1(Vop1::v_mov_b32, vgpr(0), vgpr(1), e);
     },
     {0x7E0002FAu, 0xFF08E401u}, 2},
    {"v_add_f32_dpp v0, -v1, |v2| row_shr:1 row_mask:0x5 bank_mask:0x3", GfxLevel::Gfx9,
     [](AmdIsaAssembler& a) {
       VopExtension e;
       e.kind = VopExtension::Kind::Dpp16;
       e.dpp16.ctrl = dpp::row_shr(1);
       e.dpp16.row_mask = 5;
       e.dpp16.bank_mask = 3;
       e.dpp16.src0_neg = true;
       e.dpp16.src1_abs = true;
       a.vop2(Vop2::v_add_f32, vgpr(0), vgpr(1), vgpr(2), e);
     },
     {0x020004FAu, 0x53911101u}, 2},
    // SDWA (GFX9): src0 = 249; src1_sel default dword (6) in [26:24].
    {"v_mov_b32_sdwa v1, v2 src0_sel:WORD_1", GfxLevel::Gfx9,
     [](AmdIsaAssembler& a) {
       VopExtension e;
       e.kind = VopExtension::Kind::Sdwa;
       e.sdwa.src0_sel = 5;
       a.vop1(Vop1::v_mov_b32, vgpr(1), vgpr(2), e);
     },
     {0x7E0202F9u, 0x06050602u}, 2},
    // SDWA VOPC with an SGPR destination (bit 15 + sdst [14:8]) and an SGPR src1 (bit 31, number in vsrc1).
    {"v_cmp_lt_f32_sdwa s[6:7], v1, s2 src0_sel:BYTE_1", GfxLevel::Gfx9,
     [](AmdIsaAssembler& a) {
       VopExtension e;
       e.kind = VopExtension::Kind::Sdwa;
       e.sdwa.src0_sel = 1;
       e.sdwa.vopc_sdst = sgpr(6);
       a.vopc(Vopc::v_cmp_lt_f32, vgpr(1), sgpr(2), e);
     },
     {0x7C8204F9u, 0x86018601u}, 2},
    // DPP8 (GFX10): src0 = 233, three bits per lane from bit 8.
    {"v_mov_b32_dpp v0, v1 dpp8:[7,6,5,4,3,2,1,0]", GfxLevel::Gfx10,
     [](AmdIsaAssembler& a) {
       VopExtension e;
       e.kind = VopExtension::Kind::Dpp8;
       for (uint8_t i = 0; i < 8; ++i) e.dpp8.lanes[i] = static_cast<uint8_t>(7 - i);
       a.vop1(Vop1::v_mov_b32, vgpr(0), vgpr(1), e);
     },
     {0x7E0002E9u, ((7u | 6u << 3 | 5u << 6 | 4u << 9 | 3u << 12 | 2u << 15 | 1u << 18) << 8) | 1u}, 2},
    // VOP3 with DPP16 (GFX11): src0 field 250, third dword the DPP word.
    {"v_fma_f32_e64_dpp v1, v2, v3, v4 row_mirror (GFX11)", GfxLevel::Gfx11,
     [](AmdIsaAssembler& a) {
       VopExtension e;
       e.kind = VopExtension::Kind::Dpp16;
       e.dpp16.ctrl = dpp::kRowMirror;
       a.vop3(vop3_op(Vop3::v_fma_f32), vgpr(1), vgpr(2), vgpr(3), vgpr(4), Vop3Mods(), Operand(), e);
     },
     {0xD6130001u, 0x041206FAu, 0xFF014002u}, 3},
    // GFX12.5 64-bit literal (5.9.6, the document's example).
    {"s_mov_b64 s[2:3], 0x10abcdef12345678 (GFX12.5)", GfxLevel::Gfx12_5,
     [](AmdIsaAssembler& a) { a.sop1(Sop1::s_mov_b64, sgpr(2), literal64(0x10abcdef12345678ull)); }, {0xBE8201FEu, 0x12345678u, 0x10ABCDEFu}, 3},
    // GFX12.5 MSBs (5.9.5): s_set_vgpr_msb (SOPP 0x06), new value [7:0] = src0 | src1<<2 | src2<<4 | dst<<6, previous value [15:8].
    {"s_set_vgpr_msb dst=1; v_mov_b32 v259, v1; s_set_vgpr_msb 0", GfxLevel::Gfx12_5,
     [](AmdIsaAssembler& a) {
       a.set_vgpr_msb(1, 0, 0, 0);
       a.vop1(Vop1::v_mov_b32, vgpr(256 + 3), vgpr(1));
       a.set_vgpr_msb(0, 0, 0, 0);
     },
     {0xBF860040u, 0x7E060301u, 0xBF864000u}, 3},
};

void test_cases() {
  for (const Case& c : kCases) {
    TestAllocator alloc;
    {
      AmdIsaAssembler a(alloc, level(c.lv));
      c.run(a);
      const EncodeStatus st = a.finish();
      bool same = st == EncodeStatus::Ok && a.size() == c.count;
      for (uint32_t i = 0; same && i < c.count; ++i) same = a.words()[i] == c.words[i];
      if (!same) {
        printf("FAILED %s (%s): status %s, %u words:", c.what, level_name(c.lv), encode_status_name(st), a.size());
        for (const uint32_t w : a.words()) printf(" %08X", w);
        printf("\n");
        ++amdisatest::g_failed;
      }
    }
    CHECK(alloc.live == 0);
  }
}

EncodeStatus status_after(GfxLevel lv, void (*run)(AmdIsaAssembler&)) {
  TestAllocator alloc;
  AmdIsaAssembler a(alloc, level(lv));
  run(a);
  return a.status();
}

void test_failures() {
  // Instructions and formats a generation lacks.
  CHECK(status_after(GfxLevel::Gfx11, [](AmdIsaAssembler& a) { a.vop2_k(Vop2::v_madmk_f32, vgpr(0), vgpr(1), vgpr(2), 0); }) ==
        EncodeStatus::NotOnTarget);
  CHECK(status_after(GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.vop3p(Vop3p::v_pk_add_f16, vgpr(0), vgpr(1), vgpr(2), Operand()); }) ==
        EncodeStatus::NotOnTarget);
  CHECK(status_after(GfxLevel::Gfx12, [](AmdIsaAssembler& a) { a.set_vgpr_msb(1, 0, 0, 0); }) == EncodeStatus::NotOnTarget);
  CHECK(status_after(GfxLevel::Gfx8, [](AmdIsaAssembler& a) {
          Vop3Mods m;
          m.opsel = 1;
          a.vop3(vop3_op(Vop3::v_mad_f32), vgpr(0), vgpr(1), vgpr(2), vgpr(3), m);
        }) == EncodeStatus::NotOnTarget);
  CHECK(status_after(GfxLevel::Gfx11, [](AmdIsaAssembler& a) {
          VopExtension e;
          e.kind = VopExtension::Kind::Sdwa;
          a.vop1(Vop1::v_mov_b32, vgpr(0), vgpr(1), e);
        }) == EncodeStatus::NotOnTarget);
  CHECK(status_after(GfxLevel::Gfx7, [](AmdIsaAssembler& a) {
          VopExtension e;
          e.kind = VopExtension::Kind::Dpp16;
          a.vop1(Vop1::v_mov_b32, vgpr(0), vgpr(1), e);
        }) == EncodeStatus::NotOnTarget);
  CHECK(status_after(GfxLevel::Gfx9, [](AmdIsaAssembler& a) {
          VopExtension e;
          e.kind = VopExtension::Kind::Dpp8;
          a.vop1(Vop1::v_mov_b32, vgpr(0), vgpr(1), e);
        }) == EncodeStatus::NotOnTarget);
  CHECK(status_after(GfxLevel::Gfx8, [](AmdIsaAssembler& a) {
          VopExtension e;
          e.kind = VopExtension::Kind::Sdwa;
          a.vop1(Vop1::v_mov_b32, vgpr(0), sgpr(1), e);   // SGPR SDWA source: GFX9+
        }) == EncodeStatus::NotOnTarget);
  CHECK(status_after(GfxLevel::Gfx9, [](AmdIsaAssembler& a) { a.sop1(Sop1::s_mov_b32, null(), sgpr(1)); }) == EncodeStatus::NotOnTarget);
  CHECK(status_after(GfxLevel::Gfx6, [](AmdIsaAssembler& a) {
          SmemArgs s = smem_args(sgpr(0), 2, 0);
          s.glc = true;
          a.smem(Smem::s_load_dword, s);
        }) == EncodeStatus::NotOnTarget);
  CHECK(status_after(GfxLevel::Gfx11, [](AmdIsaAssembler& a) {
          SmemArgs s = smem_args(sgpr(0), 2, 0);
          s.scope = 1;
          a.smem(Smem::s_load_dword, s);
        }) == EncodeStatus::NotOnTarget);
  CHECK(status_after(GfxLevel::Gfx8, [](AmdIsaAssembler& a) {
          SmemArgs s = smem_args(sgpr(0), 2, 4);
          s.soffset = sgpr(3);   // GFX8 cannot add an SGPR and an immediate offset
          a.smem(Smem::s_load_dword, s);
        }) == EncodeStatus::NotOnTarget);
  // VINTRP has no VOP3 form on GFX6/7 or GFX11+.
  CHECK(vop3_promoted_opcode(level(GfxLevel::Gfx7), vop3_op(Vintrp::v_interp_p1_f32)) == kNo);
  CHECK(vop3_promoted_opcode(level(GfxLevel::Gfx11), vop3_op(Vintrp::v_interp_p1_f32)) == kNo);
  CHECK(vop3_promoted_opcode(level(GfxLevel::Gfx8), vop3_op(Vintrp::v_interp_p1_f32)) == 0x270);
  CHECK(vop3_promoted_opcode(level(GfxLevel::Gfx10), vop3_op(Vintrp::v_interp_p1_f32)) == 0x200);
  CHECK(vop3_promoted_opcode(level(GfxLevel::Gfx9), vop3_op(Vop1::v_mov_b32)) == 0x141);
  CHECK(vop3_promoted_opcode(level(GfxLevel::Gfx10), vop3_op(Vop1::v_mov_b32)) == 0x181);
  CHECK(vop3_promoted_opcode(level(GfxLevel::Gfx10), vop3_op(Vop2::v_add_f32)) == 0x103);

  // Literals.
  CHECK(status_after(GfxLevel::Gfx9, [](AmdIsaAssembler& a) {
          a.vop3(vop3_op(Vop3::v_fma_f32), vgpr(0), vgpr(1), literal(5), vgpr(3));
        }) == EncodeStatus::LiteralNotAllowed);
  CHECK(status_after(GfxLevel::Gfx10, [](AmdIsaAssembler& a) {
          a.vop3(vop3_op(Vop3::v_fma_f32), vgpr(0), literal(5), literal(6), vgpr(3));
        }) == EncodeStatus::TwoLiterals);
  CHECK(status_after(GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.sop2(Sop2::s_add_u32, sgpr(0), literal(1000), literal(2000)); }) ==
        EncodeStatus::TwoLiterals);
  CHECK(status_after(GfxLevel::Gfx12_5, [](AmdIsaAssembler& a) {
          a.vop3(vop3_op(Vop3::v_fma_f32), vgpr(0), literal64(1ull << 40), vgpr(2), vgpr(3));
        }) == EncodeStatus::LiteralNotAllowed);
  CHECK(status_after(GfxLevel::Gfx11, [](AmdIsaAssembler& a) {
          VopExtension e;
          e.kind = VopExtension::Kind::Dpp16;
          a.vop3(vop3_op(Vop3::v_fma_f32), vgpr(1), vgpr(2), literal(7), vgpr(4), Vop3Mods(), Operand(), e);
        }) == EncodeStatus::LiteralNotAllowed);
  CHECK(status_after(GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.vop2_k(Vop2::v_add_f32, vgpr(0), vgpr(1), vgpr(2), 0); }) ==
        EncodeStatus::LiteralNotAllowed);
  CHECK(status_after(GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.sopk_literal(Sopk::s_movk_i32, sgpr(0), 0, 1); }) ==
        EncodeStatus::LiteralNotAllowed);
  CHECK(status_after(GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.vop2_k(Vop2::v_madmk_f32, vgpr(0), literal(1), vgpr(2), 2); }) ==
        EncodeStatus::TwoLiterals);

  // Operands.
  CHECK(status_after(GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.vop2(Vop2::v_add_f32, vgpr(0), vgpr(1), sgpr(2)); }) == EncodeStatus::BadOperand);
  CHECK(status_after(GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.sop1(Sop1::s_mov_b32, sgpr(0), vgpr(1)); }) == EncodeStatus::BadOperand);
  CHECK(status_after(GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.sopk(Sopk::s_setreg_imm32_b32, Operand(), 0); }) == EncodeStatus::BadOperand);
  CHECK(status_after(GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.smem(Smem::s_load_dword, smem_args(sgpr(0), 3, 0)); }) ==
        EncodeStatus::BadOperand);   // odd sbase
  CHECK(status_after(GfxLevel::Gfx8, [](AmdIsaAssembler& a) {
          a.vop3(vop3_op(Vop2::v_add_co_u32), vgpr(5), vgpr(1), vgpr(3), Operand(), mods(1, 0), sgpr(0));
        }) == EncodeStatus::BadOperand);   // VOP3b has no abs
  CHECK(status_after(GfxLevel::Gfx9, [](AmdIsaAssembler& a) {
          a.vop3(vop3_op(Vop3::v_fma_f32), vgpr(0), vgpr(1), special(OperandKind::LdsDirect), vgpr(3));
        }) == EncodeStatus::BadOperand);   // LDS_DIRECT only as src0

  // Field ranges.
  CHECK(status_after(GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.branch(Sopp::s_branch, 40000); }) == EncodeStatus::FieldRange);
  CHECK(status_after(GfxLevel::Gfx8, [](AmdIsaAssembler& a) { a.smem(Smem::s_load_dword, smem_args(sgpr(0), 2, 0x100000)); }) ==
        EncodeStatus::FieldRange);
  CHECK(status_after(GfxLevel::Gfx6, [](AmdIsaAssembler& a) { a.smem(Smem::s_load_dword, smem_args(sgpr(0), 2, 0x1000)); }) ==
        EncodeStatus::FieldRange);   // GFX6 has no literal offset
  CHECK(status_after(GfxLevel::Gfx6, [](AmdIsaAssembler& a) { a.smem(Smem::s_load_dword, smem_args(sgpr(0), 2, 6)); }) ==
        EncodeStatus::FieldRange);   // not a dword multiple
  CHECK(status_after(GfxLevel::Gfx10, [](AmdIsaAssembler& a) { a.smem(Smem::s_load_dword, smem_args(sgpr(0), 2, 0x100000)); }) ==
        EncodeStatus::FieldRange);   // 21-bit signed
  CHECK(status_after(GfxLevel::Gfx12, [](AmdIsaAssembler& a) { a.smem(Smem::s_load_dword, smem_args(sgpr(0), 2, 0x100000)); }) ==
        EncodeStatus::Ok);           // 24-bit signed on GFX12
  CHECK(status_after(GfxLevel::Gfx10, [](AmdIsaAssembler& a) {
          VopExtension e;
          e.kind = VopExtension::Kind::Dpp16;
          e.dpp16.ctrl = dpp::kWaveShl1;   // the wave shifts are GFX8/9 only
          a.vop1(Vop1::v_mov_b32, vgpr(0), vgpr(1), e);
        }) == EncodeStatus::FieldRange);
  CHECK(status_after(GfxLevel::Gfx9, [](AmdIsaAssembler& a) {
          VopExtension e;
          e.kind = VopExtension::Kind::Dpp16;
          e.dpp16.ctrl = dpp::row_share(1);   // GFX10+
          a.vop1(Vop1::v_mov_b32, vgpr(0), vgpr(1), e);
        }) == EncodeStatus::FieldRange);
  CHECK(status_after(GfxLevel::Gfx9, [](AmdIsaAssembler& a) { a.vop3(vop3_op(Vop3::v_mad_f32), vgpr(0), vgpr(1), vgpr(2), vgpr(3), mods(8, 0)); }) ==
        EncodeStatus::FieldRange);
  CHECK(status_after(GfxLevel::Gfx12_5, [](AmdIsaAssembler& a) { a.set_vgpr_msb(4, 0, 0, 0); }) == EncodeStatus::FieldRange);
  CHECK(!dpp::valid(level(GfxLevel::Gfx9), 0x100) && !dpp::valid(level(GfxLevel::Gfx9), 0x1FF) && dpp::valid(level(GfxLevel::Gfx9), 0x10F));

  // GFX12.5 VGPR MSBs: a VGPR above 255 without its MSBs in force, and a low VGPR while they are set.
  CHECK(status_after(GfxLevel::Gfx12_5, [](AmdIsaAssembler& a) { a.vop1(Vop1::v_mov_b32, vgpr(300), vgpr(1)); }) == EncodeStatus::VgprMsb);
  CHECK(status_after(GfxLevel::Gfx12_5, [](AmdIsaAssembler& a) {
          a.set_vgpr_msb(0, 2, 0, 0);
          a.vop1(Vop1::v_mov_b32, vgpr(1), vgpr(1));
        }) == EncodeStatus::VgprMsb);
  CHECK(status_after(GfxLevel::Gfx12_5, [](AmdIsaAssembler& a) {
          a.set_vgpr_msb(0, 2, 0, 0);
          a.vop1(Vop1::v_mov_b32, vgpr(1), vgpr(512 + 1));
        }) == EncodeStatus::Ok);
  CHECK(status_after(GfxLevel::Gfx12_5, [](AmdIsaAssembler& a) {
          a.set_vgpr_msb(0, 0, 3, 0);
          a.vop2(Vop2::v_add_f32, vgpr(0), vgpr(1), vgpr(1023));
        }) == EncodeStatus::Ok);

  // gfx1251 additions: encodable on gfx1251 only.
  CHECK(status_after(GfxLevel::Gfx12_5, [](AmdIsaAssembler& a) { a.vop3p(Vop3p::v_pk_add_f64, vgpr(0), vgpr(2), vgpr(4), Operand()); }) ==
        EncodeStatus::NotOnTarget);
  {
    TestAllocator alloc;
    IsaTarget t = level(GfxLevel::Gfx12_5);
    t.quirks |= kQuirkGfx1251;
    AmdIsaAssembler a(alloc, t);
    a.vop3p(Vop3p::v_pk_add_f64, vgpr(0), vgpr(2), vgpr(4), Operand());
    CHECK(a.finish() == EncodeStatus::Ok && a.size() == 2 && (a.words()[0] & 0xFFFF0000u) == 0xCC4B0000u);
  }

  // Stickiness: after the first failure nothing more is written and the first status and position stay.
  {
    TestAllocator alloc;
    AmdIsaAssembler a(alloc, level(GfxLevel::Gfx9));
    a.sopp(Sopp::s_nop);
    a.sop1(Sop1::s_mov_b32, null(), sgpr(1));   // fails: no NULL on GFX9
    a.sop2(Sop2::s_add_u32, sgpr(0), literal(1), literal(2));
    a.sopp(Sopp::s_endpgm);
    CHECK(a.finish() == EncodeStatus::NotOnTarget && a.error_at() == 1 && a.size() == 1);
  }
  // Running out of memory at the first and at a later growth.
  for (int64_t n = 0; n < 4; ++n) {
    TestAllocator alloc;
    alloc.fail_after = n;
    {
      AmdIsaAssembler a(alloc, level(GfxLevel::Gfx10));
      for (uint32_t i = 0; i < 4096 && a.status() == EncodeStatus::Ok; ++i) a.vop1(Vop1::v_mov_b32, vgpr(i & 255), literal(i));
      CHECK(a.status() == EncodeStatus::OutOfMemory);
      CHECK(a.size() == a.error_at() && a.size() % 2 == 0);   // never half an instruction
    }
    CHECK(alloc.live == 0);
  }
  CHECK(encode_status_name(EncodeStatus::VgprMsb) != nullptr && encode_status_name(static_cast<EncodeStatus>(77)) != nullptr);
}

VopdHalf half(const Operand& dst, const Operand& src0, const Operand& vsrc1 = Operand(), const Operand& vsrc2 = Operand()) {
  VopdHalf h;
  h.dst = dst;
  h.src0 = src0;
  h.vsrc1 = vsrc1;
  h.vsrc2 = vsrc2;
  return h;
}

void test_vopd() {
  // LLVM (gfx1100): v_dual_mul_f32 v0, v0, v2 :: v_dual_mul_f32 v1, v1, v3 = 0xC8C60500, 0x00000701. Layout of 5.2.3.
  {
    TestAllocator alloc;
    AmdIsaAssembler a(alloc, level(GfxLevel::Gfx11));
    a.vopd(VopdX::v_dual_mul_f32, half(vgpr(0), vgpr(0), vgpr(2)), VopdY::v_dual_mul_f32, half(vgpr(1), vgpr(1), vgpr(3)));
    CHECK(a.finish() == EncodeStatus::Ok && a.size() == 2 && a.words()[0] == 0xC8C60500u && a.words()[1] == 0x00000701u);
  }
  // fmaak X with K and a mov Y reading an SGPR: one shared literal after the two dwords; dstY >> 1 in [23:17].
  {
    TestAllocator alloc;
    AmdIsaAssembler a(alloc, level(GfxLevel::Gfx12));
    a.vopd(VopdX::v_dual_fmaak_f32, half(vgpr(4), vgpr(1), vgpr(2)), VopdY::v_dual_mov_b32, half(vgpr(7), sgpr(5)), literal(0x3F800000u));
    CHECK(a.finish() == EncodeStatus::Ok && a.size() == 3);
    CHECK(a.words()[0] == (0x32u << 26 | 1u << 22 | 8u << 17 | 2u << 9 | 257u));
    CHECK(a.words()[1] == (4u << 24 | 3u << 17 | 0u << 9 | 5u) && a.words()[2] == 0x3F800000u);
  }
  const IsaTarget g11 = level(GfxLevel::Gfx11), g117 = level(GfxLevel::Gfx11_7), g12 = level(GfxLevel::Gfx12), g10 = level(GfxLevel::Gfx10);
  const auto check = [](const IsaTarget& t, VopdX ox, const VopdHalf& x, VopdY oy, const VopdHalf& y, const Operand& k = Operand()) {
    return vopd_check(t, ox, x, oy, y, k);
  };
  CHECK(check(g10, VopdX::v_dual_mul_f32, half(vgpr(0), vgpr(0), vgpr(2)), VopdY::v_dual_mul_f32, half(vgpr(1), vgpr(1), vgpr(3))) ==
        VopdViolation::NotOnTarget);
  // Rule 1.
  CHECK(check(g12, VopdX::v_dual_mul_f32, half(vgpr(0), vgpr(0), vgpr(2)), VopdY::v_dual_mul_f32, half(vgpr(2), vgpr(1), vgpr(3))) ==
        VopdViolation::DstParity);
  CHECK(check(g12, VopdX::v_dual_mul_f32, half(vgpr(1), vgpr(0), vgpr(2)), VopdY::v_dual_mul_f32, half(vgpr(1), vgpr(1), vgpr(3))) ==
        VopdViolation::DstOverlap);
  // Rule 2: banks (VGPR number mod 4).
  CHECK(check(g12, VopdX::v_dual_mul_f32, half(vgpr(0), vgpr(0), vgpr(2)), VopdY::v_dual_mul_f32, half(vgpr(1), vgpr(4), vgpr(3))) ==
        VopdViolation::Src0Bank);
  CHECK(check(g12, VopdX::v_dual_mul_f32, half(vgpr(0), vgpr(0), vgpr(2)), VopdY::v_dual_mul_f32, half(vgpr(1), vgpr(1), vgpr(6))) ==
        VopdViolation::Vsrc1Bank);
  // Rule 3: GFX11.0/11.5 also need opposite parity; GFX11.7 and GFX12 do not.
  const VopdHalf px = half(vgpr(0), vgpr(0), vgpr(2)), py = half(vgpr(1), vgpr(2), vgpr(3));   // src0 v0 / v2: banks differ, parity equal
  CHECK(check(g11, VopdX::v_dual_mul_f32, px, VopdY::v_dual_mul_f32, py) == VopdViolation::Src0Parity);
  CHECK(check(level(GfxLevel::Gfx11_5), VopdX::v_dual_mul_f32, px, VopdY::v_dual_mul_f32, py) == VopdViolation::Src0Parity);
  CHECK(check(g117, VopdX::v_dual_mul_f32, px, VopdY::v_dual_mul_f32, py) == VopdViolation::None);
  CHECK(check(g11, VopdX::v_dual_mul_f32, half(vgpr(0), vgpr(0), vgpr(1)), VopdY::v_dual_mul_f32, half(vgpr(1), vgpr(1), vgpr(3))) ==
        VopdViolation::Vsrc1Parity);
  // Rule 4: two movs skip the source checks from GFX11.7 on; GFX12 lets one VGPR feed the same port of both halves.
  CHECK(check(g11, VopdX::v_dual_mov_b32, half(vgpr(0), vgpr(4)), VopdY::v_dual_mov_b32, half(vgpr(1), vgpr(8))) == VopdViolation::Src0Bank);
  CHECK(check(g117, VopdX::v_dual_mov_b32, half(vgpr(0), vgpr(4)), VopdY::v_dual_mov_b32, half(vgpr(1), vgpr(8))) == VopdViolation::None);
  CHECK(check(g12, VopdX::v_dual_mul_f32, half(vgpr(0), vgpr(5), vgpr(2)), VopdY::v_dual_add_f32, half(vgpr(1), vgpr(5), vgpr(3))) ==
        VopdViolation::None);
  CHECK(check(g117, VopdX::v_dual_mul_f32, half(vgpr(0), vgpr(5), vgpr(2)), VopdY::v_dual_add_f32, half(vgpr(1), vgpr(5), vgpr(3))) ==
        VopdViolation::Src0Bank);
  // Rule 5: literals and scalar values.
  CHECK(check(g12, VopdX::v_dual_mov_b32, half(vgpr(0), literal(1)), VopdY::v_dual_mov_b32, half(vgpr(1), literal(2))) == VopdViolation::Literal);
  CHECK(check(g12, VopdX::v_dual_mov_b32, half(vgpr(0), literal(1)), VopdY::v_dual_mov_b32, half(vgpr(1), literal(1))) == VopdViolation::None);
  CHECK(check(g12, VopdX::v_dual_cndmask_b32, half(vgpr(0), sgpr(3), vgpr(2)), VopdY::v_dual_mul_f32, half(vgpr(1), vgpr(1), vgpr(3))) ==
        VopdViolation::ScalarCount);   // SGPR and VCC in one half
  CHECK(check(g12, VopdX::v_dual_cndmask_b32, half(vgpr(0), vgpr(0), vgpr(2)), VopdY::v_dual_mov_b32, half(vgpr(1), sgpr(3))) ==
        VopdViolation::None);          // VCC and s3: two values
  CHECK(check(g12, VopdX::v_dual_mov_b32, half(vgpr(0), sgpr(4)), VopdY::v_dual_fmaak_f32, half(vgpr(1), vgpr(1), vgpr(3)), literal(7)) ==
        VopdViolation::None);          // s4 and K
  CHECK(check(g12, VopdX::v_dual_fmaak_f32, half(vgpr(0), literal(7), vgpr(2)), VopdY::v_dual_mul_f32, half(vgpr(1), vgpr(1), vgpr(3)),
              literal(7)) == VopdViolation::None);   // a literal src0 equal to K
  CHECK(check(g12, VopdX::v_dual_fmaak_f32, half(vgpr(0), vgpr(0), vgpr(2)), VopdY::v_dual_mul_f32, half(vgpr(1), vgpr(1), vgpr(3))) ==
        VopdViolation::MissingK);
  CHECK(check(g12, VopdX::v_dual_mul_f32, half(vgpr(0), vgpr(0), vgpr(2)), VopdY::v_dual_mul_f32, half(vgpr(1), vgpr(1), vgpr(3)), literal(1)) ==
        VopdViolation::MissingK);
  CHECK(check(g12, VopdX::v_dual_mul_f32, half(sgpr(0), vgpr(0), vgpr(2)), VopdY::v_dual_mul_f32, half(vgpr(1), vgpr(1), vgpr(3))) ==
        VopdViolation::NotVgpr);
  CHECK(check(g12, VopdX::v_dual_mul_f32, half(vgpr(0), vgpr(0), sgpr(2)), VopdY::v_dual_mul_f32, half(vgpr(1), vgpr(1), vgpr(3))) ==
        VopdViolation::NotVgpr);
  // GFX12.5 lost the dot2acc halves; its Y list gained sub_nc_u32.
  CHECK(check(level(GfxLevel::Gfx12_5), VopdX::v_dual_dot2acc_f32_f16, half(vgpr(0), vgpr(0), vgpr(2)), VopdY::v_dual_mul_f32,
              half(vgpr(1), vgpr(1), vgpr(3))) == VopdViolation::NotOnTarget);
  CHECK(check(g12, VopdX::v_dual_mul_f32, half(vgpr(0), vgpr(0), vgpr(2)), VopdY::v_dual_sub_nc_u32, half(vgpr(1), vgpr(1), vgpr(3))) ==
        VopdViolation::NotOnTarget);
  {
    TestAllocator alloc;
    AmdIsaAssembler a(alloc, g12);
    a.vopd(VopdX::v_dual_mul_f32, half(vgpr(0), vgpr(0), vgpr(2)), VopdY::v_dual_mul_f32, half(vgpr(2), vgpr(1), vgpr(3)));
    CHECK(a.status() == EncodeStatus::VopdPairing && a.vopd_violation() == VopdViolation::DstParity && a.size() == 0);
  }
  CHECK(vopd_violation_name(VopdViolation::Src0Bank) != nullptr && vopd_violation_name(static_cast<VopdViolation>(99)) != nullptr);

  // VOPD3 (GFX12.5): w0 0xcf | opX [23:18] | opY [17:12] | src0X; w1 vsrc2X, vsrc1X, neg [14:9], src0Y; w2 vdstY, vsrc2Y, vsrc1Y, vdstX.
  {
    TestAllocator alloc;
    AmdIsaAssembler a(alloc, level(GfxLevel::Gfx12_5));
    a.vopd3(Vopd3X::v_dual_fma_f32, half(vgpr(10), vgpr(1), vgpr(2), vgpr(3)), Vopd3Y::v_dual_fma_f32, half(vgpr(12), vgpr(4), vgpr(5), vgpr(6)),
            0x21);
    CHECK(a.finish() == EncodeStatus::Ok && a.size() == 3);
    CHECK(a.words()[0] == (0xCFu << 24 | 0x13u << 18 | 0x13u << 12 | 257u));
    CHECK(a.words()[1] == (3u << 24 | 2u << 16 | 0x21u << 9 | 260u));
    CHECK(a.words()[2] == (12u << 24 | 6u << 16 | 5u << 8 | 10u));
    a.vopd3(Vopd3X::v_dual_mov_b32, half(vgpr(0), sgpr(1)), Vopd3Y::v_dual_bitop2_b32, half(vgpr(1), vgpr(2), vgpr(3), inline_int(0x88)));
    CHECK(a.finish() == EncodeStatus::Ok && a.size() == 6 && ((a.words()[5] >> 16) & 0xFF) == 0x88);
  }
  {
    TestAllocator alloc;
    AmdIsaAssembler a(alloc, level(GfxLevel::Gfx12_5));
    a.vopd3(Vopd3X::v_dual_add_f64, half(vgpr(10), vgpr(0), vgpr(2)), Vopd3Y::v_dual_mul_f32, half(vgpr(11), vgpr(4), vgpr(5)));
    CHECK(a.status() == EncodeStatus::VopdPairing && a.vopd_violation() == VopdViolation::DstOverlap);
  }
  CHECK(status_after(GfxLevel::Gfx12, [](AmdIsaAssembler& a) {
          a.vopd3(Vopd3X::v_dual_fma_f32, half(vgpr(0), vgpr(1), vgpr(2), vgpr(3)), Vopd3Y::v_dual_fma_f32, half(vgpr(1), vgpr(4), vgpr(5), vgpr(6)));
        }) == EncodeStatus::NotOnTarget);
  CHECK(status_after(GfxLevel::Gfx13, [](AmdIsaAssembler& a) {
          a.vopd3(Vopd3X::v_dual_fma_f64, half(vgpr(0), vgpr(2), vgpr(4), vgpr(6)), Vopd3Y::v_dual_fma_f32, half(vgpr(9), vgpr(4), vgpr(5), vgpr(6)));
        }) == EncodeStatus::NotOnTarget);   // no f64 VOPD3 on GFX13
  CHECK(status_after(GfxLevel::Gfx12_5, [](AmdIsaAssembler& a) {
          a.vopd3(Vopd3X::v_dual_fma_f32, half(vgpr(0), literal(5), vgpr(2), vgpr(3)), Vopd3Y::v_dual_fma_f32, half(vgpr(1), vgpr(4), vgpr(5), vgpr(6)));
        }) == EncodeStatus::LiteralNotAllowed);
}

void test_branches() {
  TestAllocator alloc;
  AmdIsaAssembler a(alloc, level(GfxLevel::Gfx10));
  const uint32_t skip = a.branch_forward(Sopp::s_cbranch_execz);
  a.vop1(Vop1::v_mov_b32, vgpr(0), vgpr(1));
  a.vop1(Vop1::v_mov_b32, vgpr(0), literal(9));
  a.patch_branch(skip, a.size());
  a.branch(Sopp::s_branch, 0);   // a loop back to the start
  CHECK(a.finish() == EncodeStatus::Ok && a.size() == 5);
  CHECK((a.words()[0] & 0xFFFFu) == 3);                    // over three dwords
  CHECK((a.words()[4] & 0xFFFFu) == 0xFFFBu);              // -5
  a.patch_branch(99, 0);
  CHECK(a.status() == EncodeStatus::FieldRange);
}

void test_every_level() {
  // The basic instructions exist and encode on every level.
  for (const GfxLevel lv : amdisatest::kAllLevels) {
    TestAllocator alloc;
    AmdIsaAssembler a(alloc, level(lv));
    a.sop1(Sop1::s_mov_b32, sgpr(0), inline_int(1));
    a.sop2(Sop2::s_add_u32, sgpr(1), sgpr(0), literal(0x1234));
    a.sopc(Sopc::s_cmp_lt_i32, sgpr(1), sgpr(0));
    a.smem(Smem::s_load_dwordx4, smem_args(sgpr(4), 0, 16));
    a.vop1(Vop1::v_mov_b32, vgpr(0), sgpr(4));
    a.vop2(Vop2::v_add_f32, vgpr(1), f(2), vgpr(0));
    a.vopc(Vopc::v_cmp_lt_f32, vgpr(0), vgpr(1));
    a.vop3(vop3_op(Vop3::v_fma_f32), vgpr(2), vgpr(0), vgpr(1), f(0));
    a.vop3(vop3_op(Vopc::v_cmp_lt_f32), sgpr(10), vgpr(0), vgpr(1), Operand());
    a.sopp(Sopp::s_endpgm);
    if (a.finish() != EncodeStatus::Ok) printf("  %s: %s at %u\n", level_name(lv), encode_status_name(a.status()), a.error_at());
    CHECK(a.finish() == EncodeStatus::Ok);
  }
}

}  // namespace

int main() {
  test_cases();
  test_failures();
  test_branches();
  test_vopd();
  test_every_level();
  if (amdisatest::g_failed != 0) {
    printf("AmdIsaAssemblerTest: %d failed\n", amdisatest::g_failed);
    return 1;
  }
  printf("AmdIsaAssemblerTest: all passed (%u encodings)\n", static_cast<uint32_t>(sizeof(kCases) / sizeof(kCases[0])));
  return 0;
}
