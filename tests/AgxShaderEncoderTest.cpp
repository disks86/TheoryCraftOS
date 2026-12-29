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

// The AGX shader instruction encoder (Agx.md 11.9, Agx.Opcodes.md): instructions packed by hand from the document's tables, short and
// long forms, operand cases, every refusal (operand count, kind, range, alignment, unknown and repeated fields, enumeration values,
// bits that conflict with an alias or another field), and the decoder: every instruction's own match pattern, operand decoding,
// truncated input and flipped bits.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderEncoder.hpp"

using namespace hardware::agx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

bool bytes_are(const AgxInstruction& ins, const uint8_t* expected, uint32_t length) {
  return ins.length == length && memcmp(ins.bytes, expected, length) == 0;
}

AgxEncodeError enc(AgxOp op, ArrayView<const AgxOperand> operands, ArrayView<const AgxFieldValue> fields, AgxInstruction& out) {
  return agx_encode(op, operands, fields, out);
}

void test_fixed_instructions() {
  AgxInstruction ins;
  CHECK(enc(AgxOp::Stop, {}, {}, ins) == AgxEncodeError::None);
  const uint8_t stop[] = {0x88, 0x00};
  CHECK(bytes_are(ins, stop, 2) && !ins.long_form);
  CHECK(enc(AgxOp::Trap, {}, {}, ins) == AgxEncodeError::None);
  const uint8_t trap[] = {0x08, 0x00};
  CHECK(bytes_are(ins, trap, 2));
  // wait: slot in bit 8 (Agx.md 11.9)
  const AgxFieldValue group_b[] = {{AgxField::Group, static_cast<uint8_t>(AgxGroup::B)}};
  CHECK(enc(AgxOp::Wait, {}, group_b, ins) == AgxEncodeError::None);
  const uint8_t wait_b[] = {0x38, 0x01};
  CHECK(bytes_are(ins, wait_b, 2));
  CHECK(enc(AgxOp::Wait, {}, {}, ins) == AgxEncodeError::None);
  const uint8_t wait_a[] = {0x38, 0x00};
  CHECK(bytes_are(ins, wait_a, 2));
  CHECK(enc(AgxOp::MemoryBarrier, {}, {}, ins) == AgxEncodeError::None);
  const uint8_t barrier[] = {0xf5, 0x96};
  CHECK(bytes_are(ins, barrier, 2));
}

void test_ldimm() {
  AgxInstruction ins;
  // ldimm16 r2l, 0x1234: dest dalu = reg << 2 (halves) at bits 7..14, the immediate at 16..31; short form.
  const AgxOperand r2l[] = {AgxOperand::reg(4, 16)};
  const AgxFieldValue imm[] = {{AgxField::Imm, 0x1234}};
  CHECK(enc(AgxOp::Ldimm16, r2l, imm, ins) == AgxEncodeError::None);
  const uint8_t short_form[] = {0x62, 0x08, 0x34, 0x12};
  CHECK(bytes_are(ins, short_form, 4) && !ins.long_form);
  // r100l (half 200): the dest's bits 8..9 go to bits 44..45, so the long form with bit 15 set.
  const AgxOperand high[] = {AgxOperand::reg(200, 16)};
  CHECK(enc(AgxOp::Ldimm16, high, imm, ins) == AgxEncodeError::None);
  const uint64_t expect = 0x62 | 0x8000 | (0x20ull << 7) | (0x1234ull << 16) | (3ull << 44);
  uint8_t long_form[6];
  for (uint32_t i = 0; i < 6; ++i) long_form[i] = static_cast<uint8_t>(expect >> (8 * i));
  CHECK(bytes_are(ins, long_form, 6) && ins.long_form);
  // A 32-bit destination sets the dest's size bit (bit 1), which lands on bit 8: fixed to 0 in ldimm16 (bit 8 is what makes ldimm32).
  const AgxOperand r1[] = {AgxOperand::reg(2, 32)};
  CHECK(enc(AgxOp::Ldimm16, r1, imm, ins) == AgxEncodeError::Conflict);
  CHECK(enc(AgxOp::Ldimm32, r1, imm, ins) == AgxEncodeError::None);
  const uint64_t word32 = ins.bytes[0] | ins.bytes[1] << 8 | ins.bytes[2] << 16 | static_cast<uint64_t>(ins.bytes[3]) << 24 |
                          static_cast<uint64_t>(ins.bytes[4]) << 32 | static_cast<uint64_t>(ins.bytes[5]) << 40;
  CHECK(ins.length == 6 && !ins.long_form && word32 == (0x162u | (0xAu << 7) | (0x1234ull << 16)));
  // Refusals: the immediate does not fit 16 bits, the register does not fit 8 bits, wrong operand count, a field ldimm16 lacks,
  // a field named twice.
  const AgxFieldValue too_big[] = {{AgxField::Imm, 0x10000}};
  CHECK(enc(AgxOp::Ldimm16, r2l, too_big, ins) == AgxEncodeError::Range);
  const AgxOperand r300[] = {AgxOperand::reg(300, 16)};
  int32_t failed = 7;
  CHECK(agx_encode(AgxOp::Ldimm16, r300, imm, ins, &failed) == AgxEncodeError::Range && failed == 0);
  CHECK(enc(AgxOp::Ldimm16, {}, imm, ins) == AgxEncodeError::OperandCount);
  const AgxFieldValue wrong[] = {{AgxField::Offset, 1}};
  CHECK(enc(AgxOp::Ldimm16, r2l, wrong, ins) == AgxEncodeError::UnknownField);
  const AgxFieldValue twice[] = {{AgxField::Imm, 1}, {AgxField::Imm, 2}};
  CHECK(enc(AgxOp::Ldimm16, r2l, twice, ins) == AgxEncodeError::UnknownField);
  // An immediate is not a destination.
  const AgxOperand not_dest[] = {AgxOperand::imm(1)};
  CHECK(enc(AgxOp::Ldimm16, not_dest, imm, ins) == AgxEncodeError::NoCase);
  // A failed encode leaves the output alone.
  AgxInstruction kept;
  kept.length = 3;
  CHECK(enc(AgxOp::Ldimm16, r300, imm, kept) != AgxEncodeError::None && kept.length == 3);
}

void test_fadd() {
  AgxInstruction ins;
  // fadd r0, r1, #fimm 0x08: dest 0x2 << 7, fsrc1 register case (reg 2, hint none = 1 at bits 6..7, size32 bit 9) << 16,
  // fsrc2 immediate case 0x08 << 28: everything below bit 32, so the 4-byte short form.
  const AgxOperand ops[] = {AgxOperand::reg(0, 32), AgxOperand::reg(2, 32), AgxOperand::fimm(0x08)};
  CHECK(enc(AgxOp::Fadd, ops, {}, ins) == AgxEncodeError::None);
  const uint8_t short_form[] = {0x2a, 0x01, 0x42, 0x82};
  CHECK(bytes_are(ins, short_form, 4) && !ins.long_form);
  // fadd r0, r1, u4 (32-bit uniform): fsrc2 = 01 at bits 8..9, size32 bit 7, reg 4: 0x184 << 28 reaches bit 36: the long form.
  const AgxOperand uni[] = {AgxOperand::reg(0, 32), AgxOperand::reg(2, 32), AgxOperand::uniform(4, 32)};
  CHECK(enc(AgxOp::Fadd, uni, {}, ins) == AgxEncodeError::None);
  const uint8_t long_form[] = {0x2a, 0x81, 0x42, 0x42, 0x18, 0x00};
  CHECK(bytes_are(ins, long_form, 6) && ins.long_form);
  // Modifiers: abs (bit 10) and neg (bit 11) of a float source; saturate at bit 6.
  AgxOperand neg = AgxOperand::reg(2, 32);
  neg.neg = true;
  neg.abs = true;
  const AgxOperand mods[] = {AgxOperand::reg(0, 32), neg, AgxOperand::fimm(0)};
  const AgxFieldValue sat[] = {{AgxField::Saturate, 1}};
  CHECK(enc(AgxOp::Fadd, mods, sat, ins) == AgxEncodeError::None);
  const uint32_t word = ins.bytes[0] | ins.bytes[1] << 8 | ins.bytes[2] << 16 | static_cast<uint32_t>(ins.bytes[3]) << 24;
  CHECK(ins.length == 4 && word == (0x2au | 0x40 | 0x100 | (0xE42u << 16)));
  // A 64-bit float source has no case; a float source does not take an integer immediate.
  const AgxOperand wide[] = {AgxOperand::reg(0, 32), AgxOperand::reg(2, 64), AgxOperand::fimm(0)};
  CHECK(enc(AgxOp::Fadd, wide, {}, ins) == AgxEncodeError::NoCase);
  const AgxOperand int_imm[] = {AgxOperand::reg(0, 32), AgxOperand::imm(1), AgxOperand::fimm(0)};
  CHECK(enc(AgxOp::Fadd, int_imm, {}, ins) == AgxEncodeError::NoCase);
  // The register hint: discard (3) on the last use.
  AgxOperand last = AgxOperand::reg(2, 32);
  last.hint = AgxHint::Discard;
  const AgxOperand hinted[] = {AgxOperand::reg(0, 32), last, AgxOperand::fimm(0)};
  CHECK(enc(AgxOp::Fadd, hinted, {}, ins) == AgxEncodeError::None && ((ins.bytes[2] >> 6) & 3) == 3);
}

void test_decode() {
  const uint8_t fadd[] = {0x2a, 0x01, 0x42, 0x82};
  AgxDecoded d;
  CHECK(agx_decode(fadd, d) && d.op == AgxOp::Fadd && d.length == 4 && !d.long_form);
  CHECK(d.field_count == 5 && d.raw[0] == 0x2 && d.raw[1] == 0x242 && d.raw[2] == 0x8);
  AgxOperandEncoding e;
  CHECK(agx_operand_encoding(AgxOp::Fadd, 1, e) && e == AgxOperandEncoding::Float);
  CHECK(!agx_operand_encoding(AgxOp::Fadd, 3, e));
  AgxOperand op;
  CHECK(agx_decode_operand(AgxOperandEncoding::Float, d.raw[1], op) && op.kind == AgxValueKind::Reg && op.value == 2 && op.size == 32 &&
        op.hint == AgxHint::None);
  CHECK(agx_decode_operand(AgxOperandEncoding::Float, d.raw[2], op) && op.kind == AgxValueKind::Fimm && op.value == 8);
  CHECK(agx_decode_operand(AgxOperandEncoding::Dalu, d.raw[0], op) && op.kind == AgxValueKind::Reg && op.value == 0 && op.size == 32);
  uint32_t v = 9;
  CHECK(agx_decoded_field(d, AgxField::Saturate, v) && v == 0);
  CHECK(!agx_decoded_field(d, AgxField::Imm, v));
  // Truncated: one byte short of the short form, and empty.
  CHECK(!agx_decode(ArrayView<const uint8_t>(fadd, 3), d) || d.length <= 3);
  CHECK(!agx_decode(ArrayView<const uint8_t>(), d));
  // A long form whose extension bytes are missing.
  const uint8_t long_fadd[] = {0x2a, 0x81, 0x42, 0x42};
  CHECK(!agx_decode(long_fadd, d) || d.op != AgxOp::Fadd);
  // Every instruction's own match pattern decodes to it, or to an alias that is more specific and agrees with it.
  for (uint32_t i = 0; i < kAgxOpCount; ++i) {
    const AgxOpcodeInfo& info = kAgxOpcodes[i];
    uint8_t bytes[kAgxMaxInstructionBytes] = {};
    for (uint32_t b = 0; b < kAgxMaxInstructionBytes; ++b) bytes[b] = static_cast<uint8_t>(info.match[b >> 3] >> ((b & 7) * 8));
    const bool needs_long = info.short_bytes != info.long_bytes && (info.short_bytes * 8 < 64 ? (info.match[0] >> (info.short_bytes * 8)) != 0 || info.match[1] != 0
                                                                                              : info.match[1] >> (info.short_bytes * 8 - 64) != 0);
    if (needs_long) continue;   // the fixed bits need the long form, whose length bit is not part of the match: covered by the encode round trips
    AgxDecoded got;
    const bool ok = agx_decode(ArrayView<const uint8_t>(bytes, info.short_bytes), got);
    CHECK(ok);
    if (!ok) {
      printf("  %s\n", info.mnemonic);
      continue;
    }
    const AgxOpcodeInfo& found = kAgxOpcodes[static_cast<uint8_t>(got.op)];
    const bool same = static_cast<uint32_t>(got.op) == i;
    const bool more_specific = (found.match[0] & info.mask[0]) == info.match[0] && (found.match[1] & info.mask[1]) == info.match[1] && found.alias;
    CHECK(same || more_specific);
    if (!same && !more_specific) printf("  %s decoded as %s\n", info.mnemonic, found.mnemonic);
  }
  // Flipped bits in a stream never read past the input.
  uint8_t noise[kAgxMaxInstructionBytes];
  uint32_t seed = 0x1234567u;
  for (uint32_t round = 0; round < 20000; ++round) {
    for (uint8_t& b : noise) {
      seed = seed * 1103515245u + 12345u;
      b = static_cast<uint8_t>(seed >> 16);
    }
    const uint32_t length = 1 + (seed >> 8) % kAgxMaxInstructionBytes;
    if (agx_decode(ArrayView<const uint8_t>(noise, length), d)) {
      CHECK(d.length <= length && d.length >= 2);
      for (uint32_t n = 0; n < 4; ++n) {
        AgxOperandEncoding oe;
        if (!agx_operand_encoding(d.op, n, oe)) break;
        (void)agx_decode_operand(oe, 0, op);
      }
    }
  }
}

// Every instruction without operands encodes with no fields and decodes back to itself (or its more specific alias).
void test_round_trip_without_operands() {
  for (uint32_t i = 0; i < kAgxOpCount; ++i) {
    const AgxOp op = static_cast<AgxOp>(i);
    AgxOperandEncoding e;
    if (agx_operand_encoding(op, 0, e)) continue;
    AgxInstruction ins;
    const AgxEncodeError err = agx_encode(op, {}, {}, ins);
    CHECK(err == AgxEncodeError::None);
    if (err != AgxEncodeError::None) {
      printf("  %s: %s\n", kAgxOpcodes[i].mnemonic, agx_encode_error_name(err));
      continue;
    }
    AgxDecoded d;
    CHECK(agx_decode(ins.view(), d) && d.length == ins.length);
    const AgxOpcodeInfo& found = kAgxOpcodes[static_cast<uint8_t>(d.op)];
    CHECK(static_cast<uint32_t>(d.op) == i || found.alias);
  }
}

void test_control_flow() {
  AgxInstruction ins;
  // jmp_any -6: a 32-bit signed offset at byte 2.
  const AgxFieldValue back[] = {{AgxField::Offset, static_cast<uint32_t>(-6)}};
  CHECK(enc(AgxOp::JmpAny, {}, back, ins) == AgxEncodeError::None);
  const uint8_t jmp[] = {0x00, 0xc0, 0xfa, 0xff, 0xff, 0xff};
  CHECK(bytes_are(ins, jmp, 6));
  AgxDecoded d;
  uint32_t offset = 0;
  CHECK(agx_decode(jmp, d) && d.op == AgxOp::JmpAny && agx_decoded_field(d, AgxField::Offset, offset) && offset == 0xfffffffau);
  // if_icmp r1l == 0, nest 1: an enumeration value not listed (icond 3) is refused.
  const AgxOperand cmp[] = {AgxOperand::reg(2, 16), AgxOperand::imm(0)};
  const AgxFieldValue bad[] = {{AgxField::Cond, 3}, {AgxField::Nest, 1}};
  CHECK(enc(AgxOp::IfIcmp, cmp, bad, ins) == AgxEncodeError::BadEnum);
  const AgxFieldValue good[] = {{AgxField::Cond, static_cast<uint8_t>(AgxIcond::Ine)}, {AgxField::Nest, 1}};
  CHECK(enc(AgxOp::IfIcmp, cmp, good, ins) == AgxEncodeError::None && ins.length == 6);
  // cond at bits 13..15, 8: ine = 8 -> bit 8 set, bits 13..15 clear; nest at 11..12.
  CHECK((ins.bytes[1] & 0x01) == 1 && (ins.bytes[1] >> 5) == 0 && ((ins.bytes[1] >> 3) & 3) == 1);
  const AgxFieldValue nest_big[] = {{AgxField::Nest, 4}};
  CHECK(enc(AgxOp::IfIcmp, cmp, nest_big, ins) == AgxEncodeError::Range);
  // pop_exec is an alias of if_icmp's layout: decoding it reports pop_exec, not if_icmp.
  const AgxFieldValue pop[] = {{AgxField::Nest, 2}};
  CHECK(enc(AgxOp::PopExec, {}, pop, ins) == AgxEncodeError::None);
  CHECK(agx_decode(ins.view(), d) && d.op == AgxOp::PopExec);
  // ret r1 (the link register, exreg32: register pairs, stored >> 1): an odd half is misaligned.
  const AgxOperand link[] = {AgxOperand::reg(2, 32)};
  CHECK(enc(AgxOp::Ret, link, {}, ins) == AgxEncodeError::None && ins.length == 2 && ins.bytes[0] == 0x14 && ins.bytes[1] == (1 << 1));
  const AgxOperand odd[] = {AgxOperand::reg(3, 32)};
  CHECK(enc(AgxOp::Ret, odd, {}, ins) == AgxEncodeError::Misaligned);
  const AgxOperand half[] = {AgxOperand::reg(2, 16)};
  CHECK(enc(AgxOp::Ret, half, {}, ins) == AgxEncodeError::NoCase);
}

void test_memory() {
  AgxInstruction ins;
  // device load r4 (4 x 32-bit), base u2 (64-bit uniform pair), index #-1: the signed immediate case of memindex.
  AgxOperand dest = AgxOperand::reg(8, 32);
  dest.mask = 0xF;
  AgxOperand index = AgxOperand::imm(static_cast<uint32_t>(-1));
  const AgxOperand ops[] = {dest, AgxOperand::uniform(4, 64), index};
  const AgxFieldValue fields[] = {{AgxField::Format, static_cast<uint8_t>(AgxFormat::I32)}, {AgxField::Mask, 0xF}};
  CHECK(enc(AgxOp::Load, ops, fields, ins) == AgxEncodeError::None);
  AgxDecoded d;
  CHECK(agx_decode(ins.view(), d) && d.op == AgxOp::Load && d.length == ins.length);
  AgxOperand back;
  CHECK(agx_decode_operand(AgxOperandEncoding::Memindex, d.raw[2], back) && back.kind == AgxValueKind::Imm && back.value == 0xffffffffu &&
        back.force_case == 1);
  CHECK(agx_decode_operand(AgxOperandEncoding::Membase, d.raw[1], back) && back.kind == AgxValueKind::Uniform && back.value == 4 && back.size == 64);
  CHECK(agx_decode_operand(AgxOperandEncoding::Memory, d.raw[0], back) && back.kind == AgxValueKind::Reg && back.value == 8 && back.mask == 0xF &&
        back.size == 32);
  // 0x8000 does not fit the signed case; the zero-extended case 3 takes it.
  const AgxOperand big[] = {dest, AgxOperand::uniform(4, 64), AgxOperand::imm(0x8000)};
  CHECK(enc(AgxOp::Load, big, fields, ins) == AgxEncodeError::None);
  CHECK(agx_decode(ins.view(), d) && agx_decode_operand(AgxOperandEncoding::Memindex, d.raw[2], back) && back.force_case == 2 && back.value == 0x8000);
  // 0x10000 fits neither.
  const AgxOperand huge[] = {dest, AgxOperand::uniform(4, 64), AgxOperand::imm(0x10000)};
  CHECK(enc(AgxOp::Load, huge, fields, ins) == AgxEncodeError::Range);
  // A register base must be an even pair: r1h (half 3) is misaligned, and a 32-bit base has no case.
  const AgxOperand odd_base[] = {dest, AgxOperand::reg(3, 64), index};
  CHECK(enc(AgxOp::Load, odd_base, fields, ins) == AgxEncodeError::Misaligned);
  const AgxOperand narrow_base[] = {dest, AgxOperand::reg(4, 32), index};
  CHECK(enc(AgxOp::Load, narrow_base, fields, ins) == AgxEncodeError::NoCase);
  // The mask is written by the operand and by the field: they must agree.
  const AgxFieldValue other_mask[] = {{AgxField::Format, static_cast<uint8_t>(AgxFormat::I32)}, {AgxField::Mask, 0x3}};
  CHECK(enc(AgxOp::Load, ops, other_mask, ins) == AgxEncodeError::Conflict);
  // A format value the enumeration does not list (9).
  const AgxFieldValue bad_format[] = {{AgxField::Format, 9}, {AgxField::Mask, 0xF}};
  CHECK(enc(AgxOp::Load, ops, bad_format, ins) == AgxEncodeError::BadEnum);
}

void test_atomic_conflict() {
  AgxInstruction ins;
  // atomic's op (bits 6..9) shares its bits with bits 8..11 of a two-register source (0011, cmpxchg's compare and swap values).
  AgxOperand pair = AgxOperand::reg(10, 32);
  pair.count = 2;
  const AgxOperand ops[] = {AgxOperand::reg(4, 32), pair, AgxOperand::uniform(0, 64), AgxOperand::imm(0)};
  const AgxFieldValue add[] = {{AgxField::Op, static_cast<uint8_t>(AgxAtomic::Add)}};
  int32_t failed = 0;
  CHECK(agx_encode(AgxOp::Atomic, ops, add, ins, &failed) == AgxEncodeError::Conflict);
  const AgxFieldValue cmpxchg[] = {{AgxField::Op, static_cast<uint8_t>(AgxAtomic::Cmpxchg)}};
  CHECK(agx_encode(AgxOp::Atomic, ops, cmpxchg, ins) == AgxEncodeError::None && ins.length == 8);
  // A single register source with op add.
  const AgxOperand single[] = {AgxOperand::reg(4, 32), AgxOperand::reg(10, 32), AgxOperand::uniform(0, 64), AgxOperand::imm(0)};
  CHECK(agx_encode(AgxOp::Atomic, single, add, ins) == AgxEncodeError::None);
  // A count the encoding has no case for.
  AgxOperand three = AgxOperand::reg(10, 32);
  three.count = 3;
  const AgxOperand bad[] = {AgxOperand::reg(4, 32), three, AgxOperand::uniform(0, 64), AgxOperand::imm(0)};
  CHECK(agx_encode(AgxOp::Atomic, bad, add, ins) == AgxEncodeError::NoCase);
}

void test_names() {
  CHECK(strcmp(agx_encode_error_name(AgxEncodeError::Conflict), "conflicting bits") == 0);
  CHECK(strcmp(agx_encode_error_name(static_cast<AgxEncodeError>(200)), "?") == 0);
  CHECK(strcmp(agx_opcode(AgxOp::IfIcmp).assembler, "if") == 0 && strcmp(agx_opcode(AgxOp::IfIcmp).mnemonic, "if_icmp") == 0);
  CHECK(agx_opcode(AgxOp::Smpf).long_bytes == 12 && agx_opcode(AgxOp::Smpf).short_bytes == 8);
  AgxInstruction ins;
  CHECK(agx_encode(static_cast<AgxOp>(250), {}, {}, ins) == AgxEncodeError::UnknownField);
}


class TestAllocator final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t size) override { return take() ? malloc(size ? size : 1) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (!take()) return nullptr;
    const uint64_t rounded = (size + alignment - 1) / alignment * alignment;
    return aligned_alloc(alignment, rounded ? rounded : alignment);
  }
  void deallocate(void* p) override { free(p); }
  int64_t fail_at = -1;

 private:
  int64_t count_ = 0;
  bool take() { return fail_at < 0 || count_++ < fail_at; }
};

void test_program_writer() {
  TestAllocator allocator;
  ByteBuffer code(allocator);
  AgxProgramWriter w(code);
  // A loop shape: jmp_none forward over a body, a jmp_any back to the start, then the end of program.
  uint32_t forward = 0, back = 0;
  const uint32_t top = w.offset();
  CHECK(w.jump(AgxOp::JmpNone, &forward) && forward == 0);
  const AgxOperand r0[] = {AgxOperand::reg(0, 16)};
  const AgxFieldValue one[] = {{AgxField::Imm, 1}};
  CHECK(w.emit(AgxOp::Ldimm16, r0, one));
  CHECK(w.jump(AgxOp::JmpAny, &back) && back == 10);
  CHECK(w.bind(back, top));
  CHECK(w.bind(forward, w.offset()));
  CHECK(w.end() && w.ok());
  CHECK(code.size() == 16 + 2 + 16);
  AgxDecoded d;
  uint32_t offset = 0;
  CHECK(agx_decode(code.view(), d) && d.op == AgxOp::JmpNone && agx_decoded_field(d, AgxField::Offset, offset) && offset == 16);
  CHECK(agx_decode(code.view().subview(10), d) && d.op == AgxOp::JmpAny && agx_decoded_field(d, AgxField::Offset, offset) &&
        offset == static_cast<uint32_t>(-10));
  CHECK(agx_decode(code.view().subview(16), d) && d.op == AgxOp::Stop);
  for (uint32_t i = 0; i < 8; ++i) CHECK(agx_decode(code.view().subview(18 + 2 * i), d) && d.op == AgxOp::Trap);
  // bind() refuses a site that is not a direct jump, or past the program; jump() refuses other instructions.
  {
    ByteBuffer c2(allocator);
    AgxProgramWriter w2(c2);
    CHECK(w2.emit(AgxOp::Ldimm16, r0, one));
    CHECK(!w2.bind(0, 4) && w2.error() == AgxEncodeError::Range);
    CHECK(!w2.emit(AgxOp::Stop) && c2.size() == 4);   // the failure sticks
  }
  {
    ByteBuffer c3(allocator);
    AgxProgramWriter w3(c3);
    CHECK(!w3.bind(100, 0) && !w3.ok());
    ByteBuffer c4(allocator);
    AgxProgramWriter w4(c4);
    uint32_t site;
    CHECK(!w4.jump(AgxOp::Stop, &site) && w4.error() == AgxEncodeError::UnknownField);
  }
  // An encoding failure names the instruction.
  {
    ByteBuffer c5(allocator);
    AgxProgramWriter w5(c5);
    const AgxFieldValue too_big[] = {{AgxField::Imm, 0x10000}};
    CHECK(!w5.emit(AgxOp::Ldimm16, r0, too_big) && w5.error() == AgxEncodeError::Range && w5.failed_op() == AgxOp::Ldimm16 && c5.size() == 0);
  }
  // Out of memory.
  {
    TestAllocator failing;
    failing.fail_at = 0;
    ByteBuffer c6(failing);
    AgxProgramWriter w6(c6);
    CHECK(!w6.end() && w6.out_of_memory() && !w6.ok());
  }
}

}  // namespace

int main() {
  test_fixed_instructions();
  test_ldimm();
  test_fadd();
  test_decode();
  test_round_trip_without_operands();
  test_control_flow();
  test_memory();
  test_atomic_conflict();
  test_names();
  test_program_writer();
  if (g_failed) {
    printf("AgxShaderEncoderTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxShaderEncoderTest: all passed\n");
  return 0;
}
