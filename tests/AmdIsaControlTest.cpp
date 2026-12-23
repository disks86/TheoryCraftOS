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

// The control-instruction immediates of GcnShaderIsa.md 5.4 to 5.6 and 5.9: s_waitcnt packing per level (GFX11 values are LLVM's,
// from tests/Rdna3IsaFixtures.inc), the GFX12/12.5 waits, depctr, delay_alu, messages, hardware registers, MODE and HW_ID.
#include "FakeAmdIsaHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaControl.hpp"

using namespace hardware::amd_isa;
using amdisatest::level;
using amdisatest::TestAllocator;

static uint16_t wc(GfxLevel lv, uint8_t vm, uint8_t exp, uint8_t lgkm) {
  const Optional<uint16_t> v = waitcnt_imm(level(lv), vm, exp, lgkm);
  return v.has_value() ? v.value() : 0xDEAD;
}

static void test_waitcnt() {
  // GFX6-8: vm [3:0], exp [6:4], lgkm [11:8], bits 15:12 set (5.4).
  CHECK(wc(GfxLevel::Gfx8, 0, kNoWait, kNoWait) == 0xFF70);
  CHECK(wc(GfxLevel::Gfx6, 2, 1, 3) == 0xF312);
  CHECK(wc(GfxLevel::Gfx8, 16, kNoWait, kNoWait) == 0xDEAD);
  // GFX9: vm 6 bits ([3:0] and [15:14]), 0x3000 set.
  CHECK(wc(GfxLevel::Gfx9, 0, kNoWait, kNoWait) == 0x3F70);
  CHECK(wc(GfxLevel::Gfx9, kNoWait, kNoWait, 0) == 0xF07F);
  CHECK(wc(GfxLevel::Gfx9, 0x25, 0, 0) == 0xB005);
  CHECK(wc(GfxLevel::Gfx9, kNoWait, kNoWait, 16) == 0xDEAD);
  // GFX10: lgkm 6 bits [13:8].
  CHECK(wc(GfxLevel::Gfx10, kNoWait, kNoWait, 0) == 0xC07F);
  CHECK(wc(GfxLevel::Gfx10_3, 0, kNoWait, kNoWait) == 0x3F70);
  // GFX11 (LLVM gfx1151): vm [15:10], lgkm [9:4], exp [2:0].
  CHECK(wc(GfxLevel::Gfx11_5, 0, kNoWait, 0) == 0x0007);
  CHECK(wc(GfxLevel::Gfx11_5, 0, kNoWait, kNoWait) == 0x03F7);
  CHECK(wc(GfxLevel::Gfx11_5, kNoWait, kNoWait, 0) == 0xFC07);
  CHECK(wc(GfxLevel::Gfx11_5, kNoWait, 0, kNoWait) == 0xFFF0);
  CHECK(wc(GfxLevel::Gfx11_5, 5, 2, 3) == 0x1432);
  CHECK(wc(GfxLevel::Gfx12, 0, 0, 0) == 0xDEAD);
  CHECK(waitcnt_max(level(GfxLevel::Gfx12)).vm == 0);
  // Decoding gives back what was packed, on every level that has s_waitcnt.
  for (const GfxLevel lv : amdisatest::kAllLevels) {
    if (at_least(level(lv), GfxLevel::Gfx12)) continue;
    const WaitcntMax max = waitcnt_max(level(lv));
    for (uint32_t vm = 0; vm <= max.vm; vm += 3) {
      for (uint32_t lgkm = 0; lgkm <= max.lgkm; lgkm += 5) {
        const uint8_t exp = static_cast<uint8_t>((vm + lgkm) % 8);
        const Optional<uint16_t> imm = waitcnt_imm(level(lv), static_cast<uint8_t>(vm), exp, static_cast<uint8_t>(lgkm));
        CHECK(imm.has_value());
        if (!imm.has_value()) continue;
        const WaitCounts c = decode_waitcnt(level(lv), imm.value());
        CHECK(c.vm == (vm == max.vm ? kNoWait : vm) && c.lgkm == (lgkm == max.lgkm ? kNoWait : lgkm) && c.exp == (exp == 7 ? kNoWait : exp));
      }
    }
    const WaitCounts none = decode_waitcnt(level(lv), waitcnt_imm(level(lv), kNoWait, kNoWait, kNoWait).value());
    CHECK(none.vm == kNoWait && none.exp == kNoWait && none.lgkm == kNoWait);
  }
}

static uint32_t emitted(GfxLevel lv, const WaitCounts& c, uint32_t* words, EncodeStatus* status) {
  TestAllocator alloc;
  AmdIsaAssembler a(alloc, level(lv));
  emit_wait(a, c);
  *status = a.status();
  uint32_t n = 0;
  for (const uint32_t w : a.words()) {
    if (n < 8) words[n] = w;
    ++n;
  }
  return n;
}

static void test_emit_wait() {
  uint32_t w[8] = {};
  EncodeStatus st = EncodeStatus::Ok;
  WaitCounts c;
  CHECK(emitted(GfxLevel::Gfx9, c, w, &st) == 0 && st == EncodeStatus::Ok);   // nothing to wait for
  c.vm = 0;
  c.vs = 0;
  CHECK(emitted(GfxLevel::Gfx11_5, c, w, &st) == 2 && st == EncodeStatus::Ok && w[0] == 0xBF8903F7u && w[1] == 0xBC7C0000u);
  CHECK(emitted(GfxLevel::Gfx10, c, w, &st) == 2 && w[0] == 0xBF8C3F70u && w[1] == 0xBBFD0000u);   // vscnt SOPK 0x17, NULL 125
  CHECK(emitted(GfxLevel::Gfx9, c, w, &st) == 1 && st == EncodeStatus::NotOnTarget);                // no vscnt before GFX10
  c = WaitCounts();
  c.load = 0;
  CHECK(emitted(GfxLevel::Gfx11, c, w, &st) == 0 && st == EncodeStatus::NotOnTarget);
  c.ds = 0;
  CHECK(emitted(GfxLevel::Gfx12, c, w, &st) == 1 && st == EncodeStatus::Ok && w[0] == 0xBFC80000u);   // s_wait_loadcnt_dscnt 0
  c = WaitCounts();
  c.store = 2;
  c.ds = 3;
  c.km = 0;
  CHECK(emitted(GfxLevel::Gfx12, c, w, &st) == 2 && st == EncodeStatus::Ok && w[0] == 0xBFC90203u && w[1] == 0xBFC70000u);
  c = WaitCounts();
  c.load = 1;
  c.store = 2;
  c.ds = 3;   // ds goes with load; store alone
  CHECK(emitted(GfxLevel::Gfx12, c, w, &st) == 2 && w[0] == 0xBFC80103u && w[1] == 0xBFC10002u);
  c = WaitCounts();
  c.exp = 0;
  CHECK(emitted(GfxLevel::Gfx12, c, w, &st) == 1 && w[0] == 0xBFC40000u);
  CHECK(emitted(GfxLevel::Gfx12_5, c, w, &st) == 0 && st == EncodeStatus::NotOnTarget);           // no exports on GFX12.5
  c = WaitCounts();
  c.x = 0;
  CHECK(emitted(GfxLevel::Gfx12_5, c, w, &st) == 1 && st == EncodeStatus::Ok && w[0] == 0xBFC50000u);
  CHECK(emitted(GfxLevel::Gfx12, c, w, &st) == 0 && st == EncodeStatus::NotOnTarget);
  CHECK(emitted(GfxLevel::Gfx13, c, w, &st) == 0 && st == EncodeStatus::NotOnTarget);              // xcnt is GFX12.5 only
  c = WaitCounts();
  c.tensor = 1;
  CHECK(emitted(GfxLevel::Gfx13, c, w, &st) == 1 && st == EncodeStatus::Ok && w[0] == 0xBFCB0001u);
  c = WaitCounts();
  c.km = 32;
  CHECK(emitted(GfxLevel::Gfx12, c, w, &st) == 0 && st == EncodeStatus::FieldRange);
  c = WaitCounts();
  c.vm = 0;
  CHECK(emitted(GfxLevel::Gfx12, c, w, &st) == 0 && st == EncodeStatus::NotOnTarget);              // GFX12 has no vmcnt
}

static void test_depctr_delay_nop() {
  DepCtr d;
  CHECK(depctr_imm(d).value() == 0xFFFF);
  d.vm_vsrc = 0;
  CHECK(depctr_imm(d).value() == 0xFFE3);
  d = DepCtr();
  d.sa_sdst = 0;
  CHECK(depctr_imm(d).value() == 0xFFFE);
  d = DepCtr();
  d.va_vdst = 0;
  CHECK(depctr_imm(d).value() == 0x0FFF);
  d = DepCtr();
  d.va_vcc = 0;
  CHECK(depctr_imm(d).value() == 0xFFFD);
  d = DepCtr();
  d.va_sdst = 0;
  CHECK(depctr_imm(d).value() == 0xF1FF);
  const DepCtr back = decode_depctr(0xF1FF);
  CHECK(back.va_sdst == 0 && back.va_vdst == 15 && back.vm_vsrc == 7 && back.sa_sdst == 1);
  d = DepCtr();
  d.va_vdst = 16;
  CHECK(!depctr_imm(d).has_value());

  CHECK(delay_alu_imm(DelayId::Valu1).value() == 0x0001);
  CHECK(delay_alu_imm(DelayId::Valu2, 1, DelayId::Valu1).value() == 0x0092);
  CHECK(delay_alu_imm(DelayId::SaluCycle3).value() == 11);
  CHECK(!delay_alu_imm(DelayId::Valu1, 8, DelayId::None).has_value());
  CHECK(!delay_alu_imm(static_cast<DelayId>(12)).has_value());

  TestAllocator alloc;
  AmdIsaAssembler a(alloc, level(GfxLevel::Gfx9));
  emit_nops(a, 20);
  CHECK(a.finish() == EncodeStatus::Ok && a.size() == 2 && a.words()[0] == 0xBF80000Fu && a.words()[1] == 0xBF800003u);
  emit_nops(a, 0);
  CHECK(a.size() == 2);
}

static void test_messages() {
  const IsaTarget g6 = level(GfxLevel::Gfx6), g8 = level(GfxLevel::Gfx8), g9 = level(GfxLevel::Gfx9), g10 = level(GfxLevel::Gfx10),
                  g11 = level(GfxLevel::Gfx11), g115 = level(GfxLevel::Gfx11_5), g12 = level(GfxLevel::Gfx12), g125 = level(GfxLevel::Gfx12_5);
  CHECK(sendmsg_imm(g115, static_cast<uint32_t>(Message::GsAllocReq)).value() == 9);   // LLVM gfx1151: s_sendmsg 0xBFB60009
  CHECK(!sendmsg_imm(g8, static_cast<uint32_t>(Message::GsAllocReq)).has_value());
  CHECK(sendmsg_imm(g11, static_cast<uint32_t>(Message::HsTessfactor)).value() == 2);
  CHECK(!sendmsg_imm(g10, 2).has_value());   // GS needs its operation on GFX10
  CHECK(sendmsg_imm(g11, static_cast<uint32_t>(Message::DeallocVgprs)).value() == 3);
  CHECK(!sendmsg_imm(g6, static_cast<uint32_t>(Message::SaveWave)).has_value() && sendmsg_imm(g8, 4).has_value());
  CHECK(sendmsg_imm(g11, 5).has_value() && !sendmsg_imm(g12, 5).has_value());
  CHECK(sendmsg_imm(g10, 11).has_value() && !sendmsg_imm(g9, 11).has_value() && !sendmsg_imm(g11, 11).has_value());
  CHECK(!sendmsg_imm(g9, 0).has_value() && !sendmsg_imm(g9, 12).has_value() && !sendmsg_imm(g11, 200).has_value());
  CHECK(sendmsg_gs_imm(g9, 2, GsOp::Emit, 1).value() == 0x122);
  CHECK(sendmsg_gs_imm(g6, 3, GsOp::Nop, 0).value() == 3);
  CHECK(!sendmsg_gs_imm(g9, 2, GsOp::Nop, 0).has_value() && !sendmsg_gs_imm(g9, 3, GsOp::Cut, 0).has_value());
  CHECK(!sendmsg_gs_imm(g9, 2, GsOp::Cut, 4).has_value() && !sendmsg_gs_imm(g11, 2, GsOp::Cut, 0).has_value());
  CHECK(sendmsg_sys_imm(g8, SysmsgOp::HostTrapAck).value() == 0x3F && !sendmsg_sys_imm(g9, SysmsgOp::HostTrapAck).has_value());
  CHECK(sendmsg_sys_imm(g12, SysmsgOp::TtracePc).value() == 0x4F);
  CHECK(gs_alloc_req_m0(3, 1).value() == 0x1003 && gs_alloc_req_m0(2047, 2047).value() == 0x7FF7FF && !gs_alloc_req_m0(2048, 0).has_value());
  CHECK(!sendmsg_rtn_imm(g10, MessageRtn::GetRealtime).has_value() && sendmsg_rtn_imm(g11, MessageRtn::GetRealtime).value() == 131);
  CHECK(!sendmsg_rtn_imm(g11, MessageRtn::GetSeAidId).has_value() && sendmsg_rtn_imm(g12, MessageRtn::GetSeAidId).value() == 135);
  CHECK(!sendmsg_rtn_imm(g12, MessageRtn::SaveWaveHasTdm).has_value() && sendmsg_rtn_imm(g125, MessageRtn::SaveWaveHasTdm).value() == 152);
  CHECK(wait_event_imm(g11, true).value() == 0 && wait_event_imm(g11, false).value() == 1);
  CHECK(wait_event_imm(g12, true).value() == 2 && wait_event_imm(level(GfxLevel::Gfx13), true).value() == 2);
  CHECK(!wait_event_imm(g10, true).has_value() && !wait_event_imm(g125, true).has_value());
}

static void test_hwreg() {
  const IsaTarget g6 = level(GfxLevel::Gfx6), g9 = level(GfxLevel::Gfx9), g10 = level(GfxLevel::Gfx10), g11 = level(GfxLevel::Gfx11),
                  g12 = level(GfxLevel::Gfx12), g125 = level(GfxLevel::Gfx12_5), g13 = level(GfxLevel::Gfx13);
  CHECK(hwreg_imm(g9, hwreg::kMode).value() == 0xF801);
  CHECK(hwreg_imm(g9, hwreg::kMode, 0, 4).value() == 0x1801);
  CHECK(hwreg_imm(g9, hwreg::kGprAlloc, 8, 6).value() == ((5u << 11) | (8u << 6) | 5u));
  CHECK(!hwreg_imm(g9, hwreg::kMode, 30, 3).has_value() && !hwreg_imm(g9, hwreg::kMode, 0, 0).has_value());
  CHECK(!hwreg_imm(g9, 64).has_value() && !hwreg_imm(g9, hwreg::kMode, 32, 1).has_value());
  CHECK(hwreg_exists(g6, hwreg::kHwId) && hwreg_exists(g10, hwreg::kHwId) && !hwreg_exists(g11, hwreg::kHwId) && hwreg_exists(g12, hwreg::kStatePriv));
  CHECK(!hwreg_exists(g6, hwreg::kShMemBases) && hwreg_exists(g9, hwreg::kShMemBases));
  CHECK(hwreg_exists(g9, hwreg::kPcLo) && !hwreg_exists(g10, hwreg::kPcLo));
  CHECK(hwreg_exists(g10, hwreg::kHwId1) && !hwreg_exists(g9, hwreg::kHwId1) && hwreg_exists(cdna_target(Cdna::Gfx942), hwreg::kHwId1));
  CHECK(hwreg_exists(g10, hwreg::kXnackMaskGfx10) && !hwreg_exists(level(GfxLevel::Gfx10_3), hwreg::kXnackMaskGfx10));
  CHECK(!hwreg_exists(g10, hwreg::kShaderCycles) && hwreg_exists(level(GfxLevel::Gfx10_3), hwreg::kShaderCycles));
  CHECK(hwreg_exists(g12, hwreg::kShaderCyclesHi) && !hwreg_exists(g13, hwreg::kShaderCyclesHi));
  CHECK(hwreg_exists(g125, hwreg::kXnackMask) && !hwreg_exists(g12, hwreg::kXnackMask));
  CHECK(!hwreg_exists(g12, hwreg::kTrapsts) && hwreg_exists(g11, hwreg::kTrapsts));
  CHECK(!hwreg_exists(g6, 0) && !hwreg_exists(g125, 35));
  for (uint32_t imm = 0; imm < 0x10000; imm += 7) {
    const HwregField f = decode_hwreg(static_cast<uint16_t>(imm));
    CHECK(f.id < 64 && f.offset < 32 && f.size >= 1 && f.size <= 32);
    if (f.offset + f.size <= 32 && hwreg_exists(g9, f.id)) CHECK(hwreg_imm(g9, f.id, f.offset, f.size).value() == imm);
  }

  FloatMode m;
  CHECK(float_mode_byte(m) == 0xC0);
  m.round_f32 = RoundMode::TowardZero;
  m.denorm_f32 = DenormMode::KeepBoth;
  CHECK(float_mode_byte(m) == 0xF3 && round_mode_imm(m) == 0x3 && denorm_mode_imm(m) == 0xF);
  for (uint32_t b = 0; b < 256; ++b) CHECK(float_mode_byte(decode_float_mode(static_cast<uint8_t>(b))) == b);
  CHECK(mode_vgpr_msb_bits(1, 2, 3, 0) == 0x39000u && mode_vgpr_msb_bits(3, 3, 3, 3) == 0xFF000u);

  CHECK(gpr_alloc_vgpr_size(g9).offset == 8 && gpr_alloc_vgpr_size(g9).size == 6);
  CHECK(gpr_alloc_vgpr_size(g10).size == 8 && gpr_alloc_vgpr_size(g11).offset == 12 && gpr_alloc_vgpr_size(g125).size == 0);
  CHECK(gpr_alloc_sgpr_size(g9).offset == 24 && gpr_alloc_sgpr_size(g9).size == 3 && gpr_alloc_sgpr_size(g10).size == 0);
  CHECK(lds_alloc_lds_size(g9).offset == 12 && lds_alloc_lds_size(g9).size == 9);
  CHECK(lds_alloc_vgpr_shared_size(g10).offset == 24 && lds_alloc_vgpr_shared_size(g11).size == 0);

  const HwId h = decode_hw_id(0x5u | 2u << 4 | 1u << 6 | 3u << 8 | 1u << 12 | 2u << 13 | 1u << 15 | 4u << 16 | 9u << 20 | 6u << 24 | 5u << 27 | 2u << 30);
  CHECK(h.wave == 0x15 && h.simd == 2 && h.pipe == 1 && h.cu == 3 && h.sh == 1 && h.se == 2 && h.tg == 4 && h.vm == 9 && h.queue == 6 &&
        h.state == 5 && h.me == 2);
  const HwId1 h1 = decode_hw_id1(0x13u | 3u << 8 | 9u << 10 | 1u << 16 | 2u << 18);
  CHECK(h1.wave == 0x13 && h1.simd == 3 && h1.wgp == 9 && h1.sa == 1 && h1.se == 2);
}

int main() {
  test_waitcnt();
  test_emit_wait();
  test_depctr_delay_nop();
  test_messages();
  test_hwreg();
  if (amdisatest::g_failed != 0) {
    printf("AmdIsaControlTest: %d failed\n", amdisatest::g_failed);
    return 1;
  }
  printf("AmdIsaControlTest: all passed\n");
  return 0;
}
