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

// Divergent control flow (GcnShaderIsa.md 6.3) and the GFX12.5 VGPR-MSB rules of 5.9.5 that the assembler enforces: zero MSBs at
// branches, calls and branch targets, unknown MSBs after an s_setreg of MODE, an s_nop between such an s_setreg and s_set_vgpr_msb.
// Each program is decoded back and the branch targets are followed.
#include <initializer_list>

#include "FakeAmdIsaHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaControl.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaControlFlow.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaDecoder.hpp"

using namespace hardware::amd_isa;
using amdisatest::level;
using amdisatest::TestAllocator;

namespace {

struct Listing {
  const char* names[64];
  uint32_t at[64];
  uint32_t count = 0;
};

bool list(const IsaTarget& t, ArrayView<const uint32_t> words, Listing& out) {
  uint32_t at = 0;
  out.count = 0;
  while (at < words.size() && out.count < 64) {
    DecodedInstruction d;
    if (decode_instruction(t, words.subview(at), &d) != DecodeStatus::Ok) return false;
    out.names[out.count] = d.name;
    out.at[out.count++] = at;
    at += d.dwords;
  }
  return at == words.size();
}

bool same(const char* a, const char* b) {
  while (*a && *a == *b) {
    ++a;
    ++b;
  }
  return *a == *b;
}

// The dword a SOPP branch at `at` goes to.
uint32_t target_of(ArrayView<const uint32_t> words, uint32_t at) {
  return static_cast<uint32_t>(static_cast<int32_t>(at) + 1 + static_cast<int16_t>(words[at] & 0xFFFF));
}

// The SOP1/SOP2 field values: sdst [22:16], src0 [7:0], src1 [15:8].
uint32_t sdst(uint32_t w) { return (w >> 16) & 0x7F; }
uint32_t ssrc0(uint32_t w) { return w & 0xFF; }
uint32_t ssrc1(uint32_t w) { return (w >> 8) & 0xFF; }

void test_if_else() {
  TestAllocator alloc;
  for (const bool wave64 : {true, false}) {
    const IsaTarget t = level(GfxLevel::Gfx10_3);
    AmdIsaAssembler a(alloc, t);
    DivergentIf block;
    begin_if(a, wave64, vcc(), 20, block);
    a.vop1(Vop1::v_mov_b32, vgpr(0), inline_int(1));
    begin_else(a, block);
    a.vop1(Vop1::v_mov_b32, vgpr(0), inline_int(2));
    end_if(a, block);
    a.sopp(Sopp::s_endpgm);
    CHECK(a.finish() == EncodeStatus::Ok);
    Listing l;
    CHECK(list(t, a.words(), l) && l.count == 8);
    const ArrayView<const uint32_t> w = a.words();
    CHECK(same(l.names[0], wave64 ? "s_and_saveexec_b64" : "s_and_saveexec_b32"));
    CHECK(sdst(w[0]) == 20 && ssrc0(w[0]) == 106);                   // saved = s20, condition = VCC
    CHECK(same(l.names[1], "s_cbranch_execz"));
    CHECK(same(l.names[3], wave64 ? "s_andn2_b64" : "s_andn2_b32"));
    CHECK(sdst(w[l.at[3]]) == 126 && ssrc0(w[l.at[3]]) == 20 && ssrc1(w[l.at[3]]) == 126);   // exec = saved & ~exec
    CHECK(target_of(w, l.at[1]) == l.at[3]);                        // the then part's skip lands on the else mask
    CHECK(same(l.names[4], "s_cbranch_execz"));
    CHECK(same(l.names[6], wave64 ? "s_or_b64" : "s_or_b32"));
    CHECK(sdst(w[l.at[6]]) == 126 && ssrc0(w[l.at[6]]) == 126 && ssrc1(w[l.at[6]]) == 20);
    CHECK(target_of(w, l.at[4]) == l.at[6]);                        // the else skip lands on the restore
  }
  // Without else: the skip lands on the restore.
  {
    const IsaTarget t = level(GfxLevel::Gfx9);
    AmdIsaAssembler a(alloc, t);
    DivergentIf block;
    begin_if(a, true, sgpr(8), 20, block);
    a.vop1(Vop1::v_mov_b32, vgpr(0), inline_int(1));
    end_if(a, block);
    CHECK(a.finish() == EncodeStatus::Ok);
    Listing l;
    CHECK(list(t, a.words(), l) && l.count == 4 && target_of(a.words(), l.at[1]) == l.at[3]);
  }
  // Wave32 does not exist before GFX10; a wave64 pair must be even; end without begin.
  {
    AmdIsaAssembler a(alloc, level(GfxLevel::Gfx9));
    DivergentIf block;
    begin_if(a, false, vcc(), 20, block);
    CHECK(a.finish() == EncodeStatus::NotOnTarget);
    AmdIsaAssembler b(alloc, level(GfxLevel::Gfx10));
    DivergentIf block2;
    begin_if(b, true, vcc(), 21, block2);
    CHECK(b.finish() == EncodeStatus::BadOperand);
    AmdIsaAssembler c(alloc, level(GfxLevel::Gfx10));
    DivergentIf block3;
    end_if(c, block3);
    CHECK(c.finish() == EncodeStatus::BadOperand);
    AmdIsaAssembler d(alloc, level(GfxLevel::Gfx10));
    DivergentIf block4;
    begin_if(d, true, vcc(), 20, block4);
    begin_else(d, block4);
    begin_else(d, block4);
    CHECK(d.finish() == EncodeStatus::BadOperand);
  }
  CHECK(alloc.live == 0);
}

void test_loop() {
  TestAllocator alloc;
  const IsaTarget t = level(GfxLevel::Gfx11);
  {
  AmdIsaAssembler a(alloc, t);
  DivergentLoop loop;
  begin_loop(a, false, 30, loop);
  a.vop1(Vop1::v_mov_b32, vgpr(0), inline_int(1));
  loop_break(a, loop, sgpr(4));
  a.vop1(Vop1::v_mov_b32, vgpr(1), inline_int(1));
  loop_break(a, loop, sgpr(5));
  end_loop(a, loop);
  a.sopp(Sopp::s_endpgm);
  CHECK(a.finish() == EncodeStatus::Ok);
  Listing l;
  const ArrayView<const uint32_t> w = a.words();
  CHECK(list(t, w, l) && l.count == 10);
  CHECK(same(l.names[0], "s_mov_b32") && sdst(w[0]) == 30 && ssrc0(w[0]) == 126);
  CHECK(same(l.names[2], "s_andn2_b32") && sdst(w[l.at[2]]) == 126 && ssrc0(w[l.at[2]]) == 126 && ssrc1(w[l.at[2]]) == 4);
  CHECK(same(l.names[3], "s_cbranch_execz") && same(l.names[6], "s_cbranch_execz"));
  CHECK(same(l.names[7], "s_cbranch_execnz") && target_of(w, l.at[7]) == l.at[1]);   // back to the head
  CHECK(same(l.names[8], "s_mov_b32") && sdst(w[l.at[8]]) == 126 && ssrc0(w[l.at[8]]) == 30);
  CHECK(target_of(w, l.at[3]) == l.at[8] && target_of(w, l.at[6]) == l.at[8]);   // breaks go to the restore
  // Too many breaks.
  AmdIsaAssembler b(alloc, t);
  DivergentLoop loop2;
  begin_loop(b, true, 30, loop2);
  for (uint32_t i = 0; i <= kMaxLoopBreaks; ++i) loop_break(b, loop2, vcc());
  CHECK(b.finish() == EncodeStatus::FieldRange);
  }
  CHECK(alloc.live == 0);
}

void test_vgpr_msb_rules() {
  TestAllocator alloc;
  const IsaTarget t = level(GfxLevel::Gfx12_5);
  // A branch with non-zero MSBs resets them first; a branch with zero MSBs does not.
  {
    AmdIsaAssembler a(alloc, t);
    a.set_vgpr_msb(1, 0, 0, 0);
    a.vop1(Vop1::v_mov_b32, vgpr(256), vgpr(0));
    a.branch(Sopp::s_branch, 0);
    a.branch(Sopp::s_branch, 0);
    CHECK(a.finish() == EncodeStatus::Ok);
    Listing l;
    CHECK(list(t, a.words(), l) && l.count == 5);
    CHECK(same(l.names[2], "s_set_vgpr_msb") && (a.words()[l.at[2]] & 0xFFFF) == 0x4000);   // before: dst 1 ([15:14]), after: 0
    CHECK(same(l.names[3], "s_branch") && target_of(a.words(), l.at[3]) == 0);
    CHECK(same(l.names[4], "s_branch") && target_of(a.words(), l.at[4]) == 0);
  }
  // A forward branch, a call and s_setpc reset too; a label after non-zero MSBs resets on the fall-through path.
  {
    AmdIsaAssembler a(alloc, t);
    a.set_vgpr_msb(0, 2, 0, 0);
    const uint32_t fwd = a.branch_forward(Sopp::s_cbranch_scc0);
    a.set_vgpr_msb(0, 0, 3, 0);
    const uint32_t here = a.label();
    a.patch_branch(fwd, here);
    a.set_vgpr_msb(0, 0, 0, 1);
    a.sop1(Sop1::s_setpc_b64, Operand(), sgpr(4));
    CHECK(a.finish() == EncodeStatus::Ok);
    Listing l;
    CHECK(list(t, a.words(), l) && l.count == 8);
    CHECK(same(l.names[1], "s_set_vgpr_msb") && same(l.names[2], "s_cbranch_scc0"));
    CHECK(same(l.names[4], "s_set_vgpr_msb") && here == l.at[5]);
    CHECK(target_of(a.words(), l.at[2]) == here);
    CHECK(same(l.names[6], "s_set_vgpr_msb") && same(l.names[7], "s_setpc_b64"));
    CHECK(a.vgpr_msb_dst() == 0);
  }
  // s_setreg_b32 of MODE makes the MSBs unknown: VGPR operands are refused until s_set_vgpr_msb, which needs an s_nop right after it.
  {
    AmdIsaAssembler a(alloc, t);
    const Optional<uint16_t> mode = hwreg_imm(t, hwreg::kMode, 0, 4);
    CHECK(mode.has_value());
    a.sopk(Sopk::s_setreg_b32, sgpr(2), mode.value());
    CHECK(!a.vgpr_msb_known());
    a.set_vgpr_msb(0, 0, 0, 0);
    a.vop1(Vop1::v_mov_b32, vgpr(1), vgpr(2));
    CHECK(a.finish() == EncodeStatus::Ok);
    Listing l;
    CHECK(list(t, a.words(), l) && l.count == 4);
    CHECK(same(l.names[1], "s_nop") && same(l.names[2], "s_set_vgpr_msb"));
    AmdIsaAssembler b(alloc, t);
    b.sopk(Sopk::s_setreg_b32, sgpr(2), mode.value());
    b.vop1(Vop1::v_mov_b32, vgpr(1), vgpr(2));
    CHECK(b.finish() == EncodeStatus::VgprMsb);
  }
  // s_setreg_imm32_b32 writing all of MODE [19:12] leaves known values: dst 1, src0 2, src1 3, src2 0.
  {
    AmdIsaAssembler a(alloc, t);
    const Optional<uint16_t> field = hwreg_imm(t, hwreg::kMode, 12, 8);
    CHECK(field.has_value());
    a.sopk_literal(Sopk::s_setreg_imm32_b32, Operand(), field.value(), 1u | 2u << 2 | 3u << 4);
    CHECK(a.vgpr_msb_known() && a.vgpr_msb_dst() == 1);
    a.vop1(Vop1::v_mov_b32, vgpr(256 + 1), vgpr(512 + 2));
    CHECK(a.finish() == EncodeStatus::Ok);
    // Covering only part of it: unknown.
    AmdIsaAssembler b(alloc, t);
    b.sopk_literal(Sopk::s_setreg_imm32_b32, Operand(), hwreg_imm(t, hwreg::kMode, 12, 4).value(), 0);
    CHECK(!b.vgpr_msb_known());
    // Another register: unaffected, and no s_nop before s_set_vgpr_msb.
    AmdIsaAssembler c(alloc, t);
    c.sopk(Sopk::s_setreg_b32, sgpr(2), hwreg_imm(t, hwreg::kTrapsts, 0, 4).value());
    c.set_vgpr_msb(0, 0, 0, 0);
    CHECK(c.vgpr_msb_known() && c.finish() == EncodeStatus::Ok && c.size() == 2);
  }
  // Other levels: no MSB instructions are added.
  {
    AmdIsaAssembler a(alloc, level(GfxLevel::Gfx12));
    a.branch(Sopp::s_branch, 0);
    a.sopk(Sopk::s_setreg_b32, sgpr(2), hwreg_imm(level(GfxLevel::Gfx12), hwreg::kMode, 0, 4).value());
    a.vop1(Vop1::v_mov_b32, vgpr(1), vgpr(2));
    CHECK(a.finish() == EncodeStatus::Ok && a.size() == 3);
  }
  CHECK(alloc.live == 0);
}

}  // namespace

int main() {
  test_if_else();
  test_loop();
  test_vgpr_msb_rules();
  if (amdisatest::g_failed != 0) {
    printf("AmdIsaControlFlowTest: %d failed\n", amdisatest::g_failed);
    return 1;
  }
  printf("AmdIsaControlFlowTest: all passed\n");
  return 0;
}
