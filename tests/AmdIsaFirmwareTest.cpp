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

// The firmware-facing parts of the ISA (GcnShaderIsa.md sections 8, 14 and 15): trap handler addresses per stage and per VMID, the CWSR
// area, reading TMA from a shader, TTMP0/TTMP1 at trap entry, RADV's trap dump, SQ interrupt decoding and SQ_CMD. Expected values are
// worked out by hand from the document's bit positions.
#include <initializer_list>
#include "FakeAmdIsaHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaSq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaTrap.hpp"
#include "Utility/ByteBuffer.hpp"

using namespace hardware::amd_isa;
using amdisatest::level;

namespace {

amdisatest::TestAllocator g_alloc;

// ---------------------------------------------------------------- 8.1 per-stage TBA/TMA (GFX6-8)

void test_trap_stage_registers() {
  const uint64_t tba = 0x12'3456'7800ull;   // 40-bit, 256-byte aligned
  const uint64_t tma = 0xAB'CDEF'0100ull;
  for (const GfxLevel l : {GfxLevel::Gfx6, GfxLevel::Gfx7, GfxLevel::Gfx8}) {
    TrapStageRegisters r;
    CHECK(trap_stage_registers(level(l), HwStage::Ps, tba, tma, &r) == TrapStatus::Ok);
    CHECK(r.tba_lo.address == 0xB000 && r.tba_lo.value == 0x12345678u && r.tba_lo.reg == ShaderReg::SpiShaderTbaLoPs);
    CHECK(r.tba_hi.address == 0xB004 && r.tba_hi.value == 0x00 && r.tba_hi.reg == ShaderReg{});
    CHECK(r.tma_lo.address == 0xB008 && r.tma_lo.value == 0xABCDEF01u && r.tma_lo.reg == ShaderReg::SpiShaderTmaLoPs);
    CHECK(r.tma_hi.address == 0xB00C && r.tma_hi.value == 0x00);

    CHECK(trap_stage_registers(level(l), HwStage::Cs, tba, tma, &r) == TrapStatus::Ok);
    CHECK(r.tba_lo.address == 0xB838 && r.tba_lo.reg == ShaderReg::ComputeTbaLo && r.tba_lo.value == 0x12345678u);
    CHECK(r.tba_hi.address == 0xB83C && r.tba_hi.reg == ShaderReg::ComputeTbaHi);
    CHECK(r.tma_lo.address == 0xB840 && r.tma_hi.address == 0xB844 && r.tma_hi.reg == ShaderReg::ComputeTmaHi);

    const struct { HwStage stage; uint32_t base; } stages[] = {
        {HwStage::Vs, 0xB100}, {HwStage::Gs, 0xB200}, {HwStage::Es, 0xB300}, {HwStage::Hs, 0xB400}, {HwStage::Ls, 0xB500},
    };
    for (const auto& s : stages) {
      CHECK(trap_stage_registers(level(l), s.stage, tba, tma, &r) == TrapStatus::Ok);
      CHECK(r.tba_lo.address == s.base && r.tba_hi.address == s.base + 4 && r.tma_lo.address == s.base + 8 &&
            r.tma_hi.address == s.base + 12);
      CHECK(r.tba_lo.value == 0x12345678u && r.tma_lo.value == 0xABCDEF01u);
    }
  }
  // The high byte: address bits 47:40.
  TrapStageRegisters r;
  CHECK(trap_stage_registers(level(GfxLevel::Gfx8), HwStage::Cs, 0xFE00'0000'0000ull, 0x0100'0000'0100ull, &r) == TrapStatus::Ok);
  CHECK(r.tba_lo.value == 0 && r.tba_hi.value == 0xFE && r.tma_lo.value == 1 && r.tma_hi.value == 0x01);
  // Failure paths: alignment, address width, level, the output untouched.
  r.tba_lo.value = 0xDEAD;
  CHECK(trap_stage_registers(level(GfxLevel::Gfx8), HwStage::Ps, tba + 4, tma, &r) == TrapStatus::Misaligned);
  CHECK(trap_stage_registers(level(GfxLevel::Gfx8), HwStage::Ps, tba, tma | 0x80, &r) == TrapStatus::Misaligned);
  CHECK(trap_stage_registers(level(GfxLevel::Gfx8), HwStage::Ps, 1ull << 48, tma, &r) == TrapStatus::AddressTooHigh);
  CHECK(trap_stage_registers(level(GfxLevel::Gfx9), HwStage::Ps, tba, tma, &r) == TrapStatus::NotOnLevel);
  CHECK(trap_stage_registers(level(GfxLevel::Gfx11), HwStage::Cs, tba, tma, &r) == TrapStatus::NotOnLevel);
  CHECK(r.tba_lo.value == 0xDEAD);
}

// ---------------------------------------------------------------- 8.1 per-VMID TBA/TMA (GFX9+)

void test_trap_vmid_registers() {
  const uint64_t tba = 0x7F12'3456'7800ull, tma = 0x7F12'3456'8A00ull;
  TrapVmidRegisters r;
  CHECK(trap_vmid_registers(level(GfxLevel::Gfx9), tba, tma, true, &r) == TrapStatus::Ok);
  CHECK(r.tba_lo.reg == GcRegister{0x031C, 0} && r.tba_hi.reg == GcRegister{0x031D, 0} && r.tma_lo.reg == GcRegister{0x031E, 0} &&
        r.tma_hi.reg == GcRegister{0x031F, 0});
  CHECK(r.tba_lo.value == 0x12345678u && r.tba_hi.value == 0x7F && r.tma_lo.value == 0x1234568Au && r.tma_hi.value == 0x7F);
  // GFX9 has no TRAP_EN: disabling is refused.
  CHECK(trap_vmid_registers(level(GfxLevel::Gfx9), tba, tma, false, &r) == TrapStatus::NotAllowed);
  CHECK(trap_vmid_registers(cdna_target(Cdna::Gfx90a), tba, tma, true, &r) == TrapStatus::Ok && r.tba_lo.reg.offset == 0x031C);

  for (const GfxLevel l : {GfxLevel::Gfx10, GfxLevel::Gfx10_3}) {
    CHECK(trap_vmid_registers(level(l), tba, tma, true, &r) == TrapStatus::Ok);
    CHECK(r.tba_lo.reg == GcRegister{0x10BC, 0} && r.tma_hi.reg == GcRegister{0x10BF, 0});
    CHECK(r.tba_hi.value == (0x7Fu | kSqShaderTrapEn) && r.tma_hi.value == 0x7F);
  }
  for (const GfxLevel l : {GfxLevel::Gfx11, GfxLevel::Gfx11_5, GfxLevel::Gfx12}) {
    CHECK(trap_vmid_registers(level(l), tba, tma, true, &r) == TrapStatus::Ok);
    CHECK(r.tba_lo.reg == GcRegister{0x09E6, 1} && r.tba_hi.reg == GcRegister{0x09E7, 1} && r.tma_lo.reg == GcRegister{0x09E8, 1} &&
          r.tma_hi.reg == GcRegister{0x09E9, 1});
    CHECK(r.tba_hi.value == 0x8000007Fu);
    CHECK(trap_vmid_registers(level(l), tba, tma, false, &r) == TrapStatus::Ok && r.tba_hi.value == 0x7Fu);
  }
  for (const GfxLevel l : {GfxLevel::Gfx6, GfxLevel::Gfx8, GfxLevel::Gfx11_7, GfxLevel::Gfx12_5, GfxLevel::Gfx13}) {
    CHECK(trap_vmid_registers(level(l), tba, tma, true, &r) == TrapStatus::NotOnLevel);
  }
  CHECK(trap_vmid_registers(level(GfxLevel::Gfx10), tba | 1, tma, true, &r) == TrapStatus::Misaligned);
  CHECK(trap_vmid_registers(level(GfxLevel::Gfx10), tba, 1ull << 48, true, &r) == TrapStatus::AddressTooHigh);
  CHECK(trap_status_name(TrapStatus::NotAllowed)[0] != '?');
}

void test_cwsr_area() {
  const Optional<CwsrTrapArea> a = cwsr_trap_area(0x7FFF'0000'0000ull, 4096);
  CHECK(a && a->tba == 0x7FFF'0000'0000ull && a->tma == 0x7FFF'0000'1800ull && a->size == 8192);
  const Optional<CwsrTrapArea> b = cwsr_trap_area(0x10000, 65536);
  CHECK(b && b->tma == 0x10000 + 65536 + 2048 && b->size == 131072);
  CHECK(!cwsr_trap_area(0x1000, 2048));                     // below 4 KiB
  CHECK(!cwsr_trap_area(0x3000, 12288));                    // not a power of two
  CHECK(!cwsr_trap_area(0x1800, 4096));                     // base not page aligned
  CHECK(!cwsr_trap_area((1ull << 48) - 4096, 4096));        // second page leaves 48 bits
  CHECK(cwsr_trap_area((1ull << 48) - 8192, 4096));
  CHECK(!cwsr_trap_area(0, 1ull << 63));                    // 2 pages would wrap
  // Both addresses satisfy the 256-byte alignment of the registers.
  TrapVmidRegisters r;
  CHECK(trap_vmid_registers(level(GfxLevel::Gfx11), a->tba, a->tma, true, &r) == TrapStatus::Ok);
}

void test_read_tma() {
  {
    AmdIsaAssembler code(g_alloc, level(GfxLevel::Gfx8));
    CHECK(emit_read_tma(code, 4) == EncodeStatus::Ok && code.size() == 1 && code.words()[0] == 0xBE84016Eu);   // s_mov_b64 s[4:5], tma
  }
  {
    AmdIsaAssembler code(g_alloc, level(GfxLevel::Gfx6));
    CHECK(emit_read_tma(code, 4) == EncodeStatus::Ok && code.words()[0] == 0xBE84046Eu);   // GFX6/7 s_mov_b64 is opcode 4
  }
  {
    AmdIsaAssembler code(g_alloc, level(GfxLevel::Gfx9));
    CHECK(emit_read_tma(code, 4) == EncodeStatus::Ok && code.size() == 2);
    CHECK(code.words()[0] == 0xB884F812u && code.words()[1] == 0xB885F813u);   // s_getreg_b32 s4, hwreg(18) ; s5, hwreg(19)
  }
  {
    AmdIsaAssembler code(g_alloc, level(GfxLevel::Gfx10));
    CHECK(emit_read_tma(code, 2) == EncodeStatus::Ok && code.size() == 2);
    CHECK(code.words()[0] == 0xB902F812u && code.words()[1] == 0xB903F813u);   // GFX10 s_getreg_b32 is SOPK 0x12
  }
  {
    AmdIsaAssembler code(g_alloc, level(GfxLevel::Gfx11));
    CHECK(emit_read_tma(code, 0) == EncodeStatus::Ok && code.size() == 1 && code.words()[0] == 0xBE804D82u);   // s_sendmsg_rtn_b64
  }
  {
    AmdIsaAssembler code(g_alloc, level(GfxLevel::Gfx12));
    CHECK(emit_read_tma(code, 8) == EncodeStatus::Ok && code.words()[0] == 0xBE884D82u);
  }
  {
    AmdIsaAssembler code(g_alloc, level(GfxLevel::Gfx11));
    CHECK(emit_read_tma(code, 3) == EncodeStatus::BadOperand && code.size() == 0);
  }
  {
    // Out of memory while emitting: the assembler's status comes back.
    g_alloc.fail_after = 0;
    AmdIsaAssembler code(g_alloc, level(GfxLevel::Gfx9));
    CHECK(emit_read_tma(code, 4) == EncodeStatus::OutOfMemory);
    g_alloc.fail_after = -1;
  }
}

// ---------------------------------------------------------------- 8.2 trap entry

void test_trap_entry() {
  // GFX9: PC 0x7F12_3456_7890, trap ID 0x42, host trap, pc_rewind 3.
  const uint32_t ttmp1 = 0x7F12u | 0x42u << 16 | 1u << 24 | 3u << 25;
  Optional<TrapEntry> e = decode_trap_entry(level(GfxLevel::Gfx9), 0x34567890u, ttmp1);
  CHECK(e && e->pc == 0x7F12'3456'7890ull && e->trap_id == 0x42 && e->host_trap && e->pc_rewind == 3 && e->has_rewind);
  CHECK(e->faulting_pc == 0x7F12'3456'7890ull - 12);
  for (const GfxLevel l : {GfxLevel::Gfx6, GfxLevel::Gfx8, GfxLevel::Gfx10_3, GfxLevel::Gfx11, GfxLevel::Gfx11_7}) {
    e = decode_trap_entry(level(l), 0x34567890u, ttmp1);
    CHECK(e && e->trap_id == 0x42 && e->pc_rewind == 3);
  }
  // A rewind past 0 wraps inside 48 bits.
  e = decode_trap_entry(level(GfxLevel::Gfx10), 4, 2u << 25);
  CHECK(e && e->faulting_pc == 0xFFFF'FFFF'FFFCull);
  // Bits 31:29 and the other high bits do not leak into the fields.
  e = decode_trap_entry(level(GfxLevel::Gfx11), 0, 0xFFFF'FFFFu);
  CHECK(e && e->pc == 0xFFFF'0000'0000ull && e->trap_id == 0xFF && e->host_trap && e->pc_rewind == 15);
  // GFX12: trap ID in [31:28], no rewind, no host-trap bit.
  e = decode_trap_entry(level(GfxLevel::Gfx12), 0x1000u, 0x9000'0001u | 1u << 24 | 7u << 25);
  CHECK(e && e->pc == 0x1'0000'1000ull && e->trap_id == 9 && !e->host_trap && e->pc_rewind == 0 && !e->has_rewind && e->faulting_pc == e->pc);
  CHECK(!decode_trap_entry(level(GfxLevel::Gfx12_5), 0, 0) && !decode_trap_entry(level(GfxLevel::Gfx13), 0, 0));
}

// ---------------------------------------------------------------- 8.3 the debug trap dump

void test_trap_dump_layout() {
  CHECK(trap_dump::kTtmp0 == 512 && trap_dump::kHwRegs == 520 && trap_dump::kM0 == 560 && trap_dump::kExecHi == 568);
  CHECK(trap_dump::kSgprs == 572 && trap_dump::kVgprs == 572 + 432 && trap_dump::kLds == 1004 + 65536 && trap_dump::kBytes == 132076);
  CHECK(trap_dump_register_order(level(GfxLevel::Gfx6)).size() == 0 && trap_dump_register_order(level(GfxLevel::Gfx7)).size() == 0);
  CHECK(trap_dump_register_order(level(GfxLevel::Gfx12_5)).size() == 0 && trap_dump_register_order(level(GfxLevel::Gfx13)).size() == 0);
  const ArrayView<const TrapDumpReg> g8 = trap_dump_register_order(level(GfxLevel::Gfx8));
  CHECK(g8.size() == 10 && g8[0] == TrapDumpReg::Status && g8[2] == TrapDumpReg::Trapsts && g8[3] == TrapDumpReg::HwId &&
        g8[6] == TrapDumpReg::IbSts && g8[7] == TrapDumpReg::Reserved && g8[9] == TrapDumpReg::Reserved);
  CHECK(trap_dump_register_order(level(GfxLevel::Gfx11_7)).size() == 10 && trap_dump_register_order(level(GfxLevel::Gfx11_7))[0] == TrapDumpReg::Status);
  const ArrayView<const TrapDumpReg> g12 = trap_dump_register_order(level(GfxLevel::Gfx12));
  CHECK(g12.size() == 10 && g12[0] == TrapDumpReg::StatePriv && g12[2] == TrapDumpReg::Status && g12[6] == TrapDumpReg::ExcpFlagPriv &&
        g12[8] == TrapDumpReg::TrapCtrl && g12[9] == TrapDumpReg::HwId);
  CHECK(trap_dump_reg_name(TrapDumpReg::TrapCtrl)[0] == 'T');
}

void test_trap_dump_view() {
  // A TMA area whose every dword holds its own byte offset from TMA.
  ByteBuffer area(g_alloc);
  const uint32_t total = trap_dump::kOffsetInTma + trap_dump::kBytes;
  for (uint32_t offset = 0; offset < total; offset += 4) CHECK(area.put32(offset));
  const uint32_t d = trap_dump::kOffsetInTma;
  {
    const Optional<TrapDumpView> v = TrapDumpView::parse(level(GfxLevel::Gfx9), area.view());
    CHECK(v.has_value());
    CHECK(v->descriptor_word(0) == 0 && v->descriptor_word(3) == 12 && v->descriptor_word(4) == 0);
    CHECK(v->ttmp0() == d + 512 && v->ttmp1() == d + 516);
    CHECK(v->hw_register(TrapDumpReg::Status) == Optional<uint32_t>(d + 520u));
    CHECK(v->hw_register(TrapDumpReg::HwId) == Optional<uint32_t>(d + 532u));
    CHECK(v->hw_register(TrapDumpReg::IbSts) == Optional<uint32_t>(d + 544u));
    CHECK(!v->hw_register(TrapDumpReg::StatePriv) && !v->hw_register(TrapDumpReg::Reserved));
    CHECK(v->m0() == d + 560 && v->exec() == ((uint64_t(d + 568) << 32) | (d + 564)));
    CHECK(v->sgpr(0) == Optional<uint32_t>(d + 572u) && v->sgpr(107) == Optional<uint32_t>(d + 572u + 428u) && !v->sgpr(108));
    CHECK(v->vgpr(0, 0) == Optional<uint32_t>(d + 1004u) && v->vgpr(1, 0) == Optional<uint32_t>(d + 1004u + 256u));
    CHECK(v->vgpr(255, 63) == Optional<uint32_t>(d + 1004u + (255u * 64u + 63u) * 4u) && !v->vgpr(256, 0) && !v->vgpr(0, 64));
    CHECK(v->saved_vgpr(1, 2) == Optional<uint32_t>(d + 256u + 8u) && !v->saved_vgpr(2, 0));
    CHECK(v->lds_dword(16383) == Optional<uint32_t>(total - 4) && !v->lds_dword(16384));
    const Optional<TrapEntry> e = v->entry();
    CHECK(e && e->pc == (uint64_t((d + 516) & 0xFFFF) << 32 | (d + 512)));
  }
  {
    const Optional<TrapDumpView> v = TrapDumpView::parse(level(GfxLevel::Gfx12), area.view());
    CHECK(v && v->hw_register(TrapDumpReg::StatePriv) == Optional<uint32_t>(d + 520u) &&
          v->hw_register(TrapDumpReg::HwId) == Optional<uint32_t>(d + 556u) && !v->hw_register(TrapDumpReg::Trapsts));
  }
  CHECK(!TrapDumpView::parse(level(GfxLevel::Gfx7), area.view()));
  CHECK(!TrapDumpView::parse(level(GfxLevel::Gfx13), area.view()));
  // Every truncated prefix is refused; a longer area is accepted.
  bool all_refused = true;
  for (uint32_t n = 0; n < total; ++n) all_refused &= !TrapDumpView::parse(level(GfxLevel::Gfx8), area.view().first(n)).has_value();
  CHECK(all_refused);
  CHECK(area.put32(0xFFFFFFFFu) && TrapDumpView::parse(level(GfxLevel::Gfx8), area.view()).has_value());
  // Bit flips change only the dword they hit (no field reads outside its slot).
  ByteView bytes = area.writable_view();
  const uint32_t flip_at = d + trap_dump::kSgprs + 5 * 4;
  bytes[flip_at] ^= 0x80;
  const Optional<TrapDumpView> v = TrapDumpView::parse(level(GfxLevel::Gfx8), area.view());
  CHECK(v && v->sgpr(5) == Optional<uint32_t>((d + trap_dump::kSgprs + 20u) ^ 0x80u) && v->sgpr(4) == Optional<uint32_t>(d + trap_dump::kSgprs + 16u));
}

// ---------------------------------------------------------------- 14 SQ interrupts

void test_sq_interrupt_gfx9() {
  const IsaTarget t = level(GfxLevel::Gfx9);
  // Auto: thread-trace buffer full and immediate overflow.
  Optional<SqInterrupt> i = decode_sq_interrupt(t, (1u << 2) | (1u << 7), 0);
  CHECK(i && i->encoding == SqIntEncoding::Auto && i->auto_causes == (sq_auto::kThreadTraceBufferFull | sq_auto::kImmediateOverflow));
  CHECK(sq_interrupt_action(*i) == SqIntAction::None);
  i = decode_sq_interrupt(t, 0x1FF, 0);
  CHECK(i && i->auto_causes == 0x7FFu - sq_auto::kThreadTraceBuffer0Full - sq_auto::kThreadTraceBuffer1Full);

  // Wave message: data 0xABC | 0xD << 12 | 0xEF << 16, SH 1, PRIV 0, wave 9, SIMD 2, CU 11, SE 3.
  const uint32_t ctx0 = 0xABCu | 1u << 12 | 9u << 14 | 2u << 18 | 11u << 20 | 3u << 24 | 1u << 26 | 0xDu << 28;
  i = decode_sq_interrupt(t, ctx0, 0xEF);
  CHECK(i && i->encoding == SqIntEncoding::Wave && i->data == 0xEFDABCu && i->sh_id == 1 && !i->priv && i->wave_id == 9 &&
        i->simd_id == 2 && i->cu_id == Optional<uint8_t>(11) && i->se_id == Optional<uint8_t>(3) && !i->wgp_id);
  CHECK(i->error_type == 0 && sq_interrupt_action(*i) == SqIntAction::SignalEvent);

  // Error: memory violation (type 2 in data [23:20]) with PRIV: doorbell 0x123, trap code 0x1A5 (data [18:10]).
  const uint32_t data = 0x123u | 0x1A5u << 10;                   // fits 19 bits; type goes in [23:20]
  const uint32_t full = data | 2u << 20;
  const uint32_t c0 = (full & 0xFFF) | 1u << 13 | 2u << 26 | ((full >> 12) & 0xF) << 28;
  i = decode_sq_interrupt(t, c0, full >> 16);
  CHECK(i && i->encoding == SqIntEncoding::Error && i->error_type == 2 && i->priv && i->doorbell_id == 0x123 && i->trap_code == 0x1A5);
  CHECK(sq_interrupt_action(*i) == SqIntAction::SignalEventAndDebugger);
  // EDC types go to RAS; an unknown type is ignored; encoding 3 is reserved.
  i = decode_sq_interrupt(t, 2u << 26, 3u << 4);
  CHECK(i && i->error_type == 3 && sq_interrupt_action(*i) == SqIntAction::RasPoison);
  i = decode_sq_interrupt(t, 2u << 26, 0);
  CHECK(i && i->error_type == 0 && sq_interrupt_action(*i) == SqIntAction::RasPoison);
  i = decode_sq_interrupt(t, 2u << 26, 9u << 4);
  CHECK(i && sq_interrupt_action(*i) == SqIntAction::Ignore);
  i = decode_sq_interrupt(t, 3u << 26, 0);
  CHECK(i && i->encoding == SqIntEncoding::Reserved && sq_interrupt_action(*i) == SqIntAction::Ignore);
  CHECK(decode_sq_interrupt(cdna_target(Cdna::Gfx90a), 0, 0).has_value());
  CHECK(!decode_sq_interrupt(cdna_target(Cdna::Gfx942), 0, 0) && !decode_sq_interrupt(cdna_target(Cdna::Gfx950), 0, 0));
}

void test_sq_interrupt_gfx10() {
  for (const GfxLevel l : {GfxLevel::Gfx10, GfxLevel::Gfx10_3}) {
    const IsaTarget t = level(l);
    Optional<SqInterrupt> i = decode_sq_interrupt(t, 1u | 4u | 1u << 7, 2u << 4);
    CHECK(i && i->encoding == SqIntEncoding::Auto && i->se_id == Optional<uint8_t>(2) &&
          i->auto_causes == (sq_auto::kThreadTrace | sq_auto::kThreadTraceBuffer0Full | sq_auto::kThreadTraceUtcError));
    // Wave: data 0x7ABCDE (23 bits), SA 1, PRIV 1, wave 21, SIMD 3, WGP 5, SE 1.
    const uint32_t ctx0 = 0x7ABCDEu | 1u << 23 | 1u << 24 | 21u << 25 | 3u << 30;
    i = decode_sq_interrupt(t, ctx0, 5u | 1u << 4 | 1u << 6);
    CHECK(i && i->encoding == SqIntEncoding::Wave && i->data == 0x7ABCDEu && i->sh_id == 1 && i->priv && i->wave_id == 21 &&
          i->simd_id == 3 && i->wgp_id == Optional<uint8_t>(5) && i->se_id == Optional<uint8_t>(1) && !i->cu_id);
    CHECK(i->doorbell_id == (0x7ABCDEu & 0x3FF) && i->trap_code == ((0x7ABCDEu >> 10) & 0x1FF));
    // Error: illegal instruction, type in ctx0 [22:19].
    i = decode_sq_interrupt(t, 1u << 19, 2u << 6);
    CHECK(i && i->encoding == SqIntEncoding::Error && i->error_type == 1 && sq_interrupt_action(*i) == SqIntAction::SignalEvent);
    CHECK(sq_cp_bad_opcode_code(t, 0xBEEFu << 10) == Optional<uint16_t>(0xBEEF));
  }
  CHECK(!sq_cp_bad_opcode_code(level(GfxLevel::Gfx9), 0) && !sq_cp_bad_opcode_code(level(GfxLevel::Gfx11), 0));
}

void test_sq_interrupt_gfx11_gfx121() {
  for (const GfxLevel l : {GfxLevel::Gfx11, GfxLevel::Gfx11_5, GfxLevel::Gfx11_7, GfxLevel::Gfx12}) {
    const IsaTarget t = level(l);
    // Wave: data 0xFEDCBA, SH 1, PRIV 0, wave 30, SIMD 2, WGP 13.
    const uint32_t ctx0 = 0xFEDCBAu | 1u << 25 | 30u << 27;
    Optional<SqInterrupt> i = decode_sq_interrupt(t, ctx0, 2u | 13u << 2 | 1u << 6);
    CHECK(i && i->encoding == SqIntEncoding::Wave && i->data == 0xFEDCBAu && i->sh_id == 1 && !i->priv && i->wave_id == 30 &&
          i->simd_id == 2 && i->wgp_id == Optional<uint8_t>(13) && !i->se_id && !i->cu_id);
    // Error: memory violation (type [24:21] = 2), detail [20:0].
    i = decode_sq_interrupt(t, 2u << 21 | 0x1ABCDEu, 2u << 6);
    CHECK(i && i->error_type == 2 && i->error_detail == 0x1ABCDEu && i->memory_violation_kind == 0);
    // PRIV: trap code [18:10] (9 bits).
    i = decode_sq_interrupt(t, 1u << 26 | 0x3FFu | 0x1FFu << 10 | 1u << 19, 1u << 6);
    CHECK(i && i->priv && i->doorbell_id == 0x3FF && i->trap_code == 0x1FF);
    i = decode_sq_interrupt(t, 1u << 7, 0);
    CHECK(i && i->auto_causes == sq_auto::kThreadTraceUtcError);
  }
  const IsaTarget t = level(GfxLevel::Gfx12_5);
  Optional<SqInterrupt> i = decode_sq_interrupt(t, 2u << 21 | 3u << 19 | 0x7FFFFu, 2u << 6);
  CHECK(i && i->error_type == 2 && i->error_detail == 0x7FFFFu && i->memory_violation_kind == 3);
  i = decode_sq_interrupt(t, 1u << 26 | 0x155u | 0x3FFFu << 10, 1u << 6);
  CHECK(i && i->priv && i->doorbell_id == 0x155 && i->trap_code == 0x3FFF);
  i = decode_sq_interrupt(t, 1u << 8 | 1u << 7, 0);
  CHECK(i && i->auto_causes == sq_auto::kThreadTraceUtcError);   // bit 7 means nothing on GFX12.1
  for (const GfxLevel l : {GfxLevel::Gfx6, GfxLevel::Gfx7, GfxLevel::Gfx8, GfxLevel::Gfx13}) CHECK(!decode_sq_interrupt(level(l), 0, 0));

  // Bit flips of a valid context never produce out-of-width fields, and the encoding follows its bits.
  for (const GfxLevel l : amdisatest::kAllLevels) {
    const IsaTarget lt = level(l);
    if (!decode_sq_interrupt(lt, 0, 0)) continue;
    const uint32_t base0 = 0x5A5A5A5Au, base1 = 0x000000A5u;
    for (uint32_t bit = 0; bit < 64; ++bit) {
      const uint32_t c0 = bit < 32 ? base0 ^ (1u << bit) : base0;
      const uint32_t c1 = bit >= 32 ? base1 ^ (1u << (bit - 32)) : base1;
      const Optional<SqInterrupt> f = decode_sq_interrupt(lt, c0, c1);
      CHECK(f.has_value());
      if (!f) continue;
      CHECK(f->data < (1u << 24) && f->wave_id < 32 && f->simd_id < 4 && f->sh_id < 2 && f->error_type < 16);
      CHECK(f->trap_code < (1u << 14) && f->doorbell_id < (1u << 10) && f->auto_causes < (1u << 11));
      const uint32_t enc = l == GfxLevel::Gfx9 ? (c0 >> 26) & 3 : (c1 >> 6) & 3;
      CHECK(static_cast<uint32_t>(f->encoding) == enc);
    }
  }
}

// ---------------------------------------------------------------- 15 SQ_CMD

void test_sq_cmd() {
  SqCmdWrite w;
  // amdgpu's GFX9 soft recovery: CMD 3, MODE 1, CHECK_VMID 1, VM_ID 5.
  CHECK(sq_kill_vmid(level(GfxLevel::Gfx9), 5, &w) == SqCmdStatus::Ok);
  CHECK(w.write.reg == GcRegister{0x037B, 0} && w.write.value == (3u | 1u << 4 | 1u << 7 | 5u << 28) && !w.needs_gfx_index);
  CHECK(has_sq_soft_recovery(level(GfxLevel::Gfx9)) && !has_sq_soft_recovery(level(GfxLevel::Gfx10)));
  for (const GfxLevel l : {GfxLevel::Gfx10, GfxLevel::Gfx10_3, GfxLevel::Gfx11, GfxLevel::Gfx11_5, GfxLevel::Gfx12, GfxLevel::Gfx12_5}) {
    CHECK(sq_kill_vmid(level(l), 15, &w) == SqCmdStatus::Ok && w.write.reg == GcRegister{0x111B, 0} &&
          w.write.value == (3u | 1u << 4 | 1u << 7 | 15u << 28));
  }
  CHECK(sq_kill_vmid(level(GfxLevel::Gfx9), 16, &w) == SqCmdStatus::FieldRange);

  // A single-wave halt on GFX9: wave 13, SIMD 2, queue 6, data 0xA.
  SqCommand c;
  c.cmd = SqCmd::SetHalt;
  c.mode = SqCmdMode::SingleWave;
  c.data = 0xA;
  c.wave_id = 13;
  c.simd_id = 2;
  c.queue_id = 6;
  c.vmid = 7;
  CHECK(encode_sq_cmd(level(GfxLevel::Gfx9), c, &w) == SqCmdStatus::Ok && w.needs_gfx_index);
  CHECK(w.write.value == (1u | 0xAu << 8 | 13u << 16 | 2u << 20 | 6u << 24 | 7u << 28));
  Optional<SqCommand> back = decode_sq_cmd(level(GfxLevel::Gfx9), w.write.value);
  CHECK(back && back->cmd == SqCmd::SetHalt && back->wave_id == 13 && back->simd_id == 2 && back->queue_id == 6 && back->vmid == 7 &&
        back->data == 0xA && !back->check_vmid);
  // GFX9 limits: 4-bit wave, no single step; GFX10+: 5-bit wave, no SIMD field.
  c.wave_id = 16;
  CHECK(encode_sq_cmd(level(GfxLevel::Gfx9), c, &w) == SqCmdStatus::FieldRange);
  c.simd_id = 0;
  CHECK(encode_sq_cmd(level(GfxLevel::Gfx10), c, &w) == SqCmdStatus::Ok && w.write.value == (1u | 0xAu << 8 | 16u << 16 | 6u << 24 | 7u << 28));
  c.wave_id = 31;
  c.cmd = SqCmd::SingleStep;
  CHECK(encode_sq_cmd(level(GfxLevel::Gfx11), c, &w) == SqCmdStatus::Ok && (w.write.value & 0xF) == 8 && ((w.write.value >> 16) & 0x1F) == 31);
  back = decode_sq_cmd(level(GfxLevel::Gfx11), w.write.value);
  CHECK(back && back->cmd == SqCmd::SingleStep && back->wave_id == 31 && back->simd_id == 0);
  CHECK(encode_sq_cmd(level(GfxLevel::Gfx9), c, &w) == SqCmdStatus::NotOnLevel);
  c.cmd = SqCmd::Trap;
  c.simd_id = 1;
  CHECK(encode_sq_cmd(level(GfxLevel::Gfx10), c, &w) == SqCmdStatus::FieldRange);
  c.simd_id = 0;
  c.mode = static_cast<SqCmdMode>(5);
  CHECK(encode_sq_cmd(level(GfxLevel::Gfx10), c, &w) == SqCmdStatus::FieldRange);
  c.mode = SqCmdMode::BroadcastMe;
  c.data = 16;
  CHECK(encode_sq_cmd(level(GfxLevel::Gfx10), c, &w) == SqCmdStatus::FieldRange);
  c.data = 0;
  c.queue_id = 8;
  CHECK(encode_sq_cmd(level(GfxLevel::Gfx10), c, &w) == SqCmdStatus::FieldRange);
  c.queue_id = 0;
  c.cmd = static_cast<SqCmd>(9);
  CHECK(encode_sq_cmd(level(GfxLevel::Gfx10), c, &w) == SqCmdStatus::FieldRange);
  for (const GfxLevel l : {GfxLevel::Gfx6, GfxLevel::Gfx8, GfxLevel::Gfx11_7, GfxLevel::Gfx13}) {
    CHECK(sq_kill_vmid(level(l), 1, &w) == SqCmdStatus::NotOnLevel && !decode_sq_cmd(level(l), 3));
  }
  // Undefined CMD and MODE values do not decode.
  CHECK(!decode_sq_cmd(level(GfxLevel::Gfx10), 9) && !decode_sq_cmd(level(GfxLevel::Gfx10), 5u << 4));
  CHECK(decode_sq_cmd(level(GfxLevel::Gfx9), 9).has_value());   // GFX9's CMD is 3 bits: bit 3 is not part of it
  // Every encodable command decodes back to itself.
  bool round_trip = true;
  for (uint32_t cmd = 0; cmd <= 8; ++cmd) {
    for (uint32_t mode = 0; mode <= 4; ++mode) {
      for (const GfxLevel l : {GfxLevel::Gfx9, GfxLevel::Gfx12}) {
        SqCommand x;
        x.cmd = static_cast<SqCmd>(cmd);
        x.mode = static_cast<SqCmdMode>(mode);
        x.check_vmid = (cmd & 1) != 0;
        x.data = static_cast<uint8_t>(cmd + 3);
        x.wave_id = static_cast<uint8_t>(mode * 3);
        x.queue_id = static_cast<uint8_t>(mode);
        x.vmid = static_cast<uint8_t>(15 - cmd);
        SqCmdWrite out;
        if (encode_sq_cmd(level(l), x, &out) != SqCmdStatus::Ok) continue;
        const Optional<SqCommand> y = decode_sq_cmd(level(l), out.write.value);
        round_trip &= y && y->cmd == x.cmd && y->mode == x.mode && y->check_vmid == x.check_vmid && y->data == x.data &&
                      y->wave_id == x.wave_id && y->queue_id == x.queue_id && y->vmid == x.vmid;
      }
    }
  }
  CHECK(round_trip);
}

}  // namespace

int main() {
  test_trap_stage_registers();
  test_trap_vmid_registers();
  test_cwsr_area();
  test_read_tma();
  test_trap_entry();
  test_trap_dump_layout();
  test_trap_dump_view();
  test_sq_interrupt_gfx9();
  test_sq_interrupt_gfx10();
  test_sq_interrupt_gfx11_gfx121();
  test_sq_cmd();
  CHECK(g_alloc.live == 0);
  if (amdisatest::g_failed != 0) {
    printf("AmdIsaFirmwareTest: %d failed\n", amdisatest::g_failed);
    return 1;
  }
  printf("AmdIsaFirmwareTest: all passed\n");
  return 0;
}
