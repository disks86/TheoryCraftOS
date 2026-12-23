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

// Host test of the instruction bit fields (NvIsaBits.hpp) and of the framing of NVIDIA shader code (NvIsaFraming): Kepler scheduling words,
// Maxwell control words, Volta control fields and the branch-offset fields of every generation (docs/Hardware/Nvidia/ShaderIsa.md 6.1-6.5).
// The expected words were worked out by hand from the document's bit positions.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaFraming.hpp"

using namespace hardware::nv_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Generation gen(uint32_t chipset) {
  Generation g;
  CHECK(generation_for_chipset(chipset, &g));
  return g;
}

void test_bits() {
  InstructionBits i64(64);
  CHECK(i64.set(0, 8, 0xab) && i64.get(0, 8) == 0xab && i64.ok());
  CHECK(!i64.set(60, 8, 1));            // leaves the instruction
  CHECK(!i64.ok() && i64.low() == 0xab);   // nothing written
  InstructionBits fit(64);
  CHECK(!fit.set(0, 4, 16) && fit.low() == 0 && !fit.ok());
  CHECK(!InstructionBits(64).set(0, 0, 0));
  CHECK(!InstructionBits(64).set(0, 65, 0));

  InstructionBits w(128);
  CHECK(w.set(56, 16, 0xbeef) && w.low() == 0xef00000000000000ull && w.high() == 0xbe);   // straddles the halves
  CHECK(w.get(56, 16) == 0xbeef && w.word32(1) == 0xef000000u && w.word32(2) == 0xbe && w.word32(4) == 0);
  CHECK(w.set_range(127, 120, 0x81) && w.get_bit(127) && w.get_bit(120) && !w.get_bit(121) && !w.get_bit(128));
  CHECK(!w.overlapped());
  CHECK(w.set(0, 4, 1) && w.set(2, 4, 0) && w.overlapped());
  CHECK(w.ok());
  CHECK(w.flip(127) && !w.get_bit(127) && !w.flip(128));

  InstructionBits s(128);
  CHECK(s.set_signed(34, 48, -1) && s.low() == 0xfffffffc00000000ull && s.high() == 0x3ffff);
  CHECK(!s.set_signed(0, 8, 128) && !s.set_signed(0, 8, -129));
  InstructionBits s2(64);
  CHECK(s2.set_signed(0, 8, -128) && s2.low() == 0x80 && s2.set_signed(8, 8, 127) && s2.get(8, 8) == 0x7f);

  InstructionBits split(128);
  CHECK(split.set_split(16, 8, 34, 48, 0x123456) && split.get(16, 8) == 0x56 && split.get(34, 48) == 0x1234);
  CHECK(!split.set_split(0, 4, 8, 4, 0x100));   // does not fit 8 bits
  CHECK(!InstructionBits(128).set_split(0, 0, 8, 4, 1) && !InstructionBits(128).set_split(121, 8, 0, 4, 1));
  CHECK(!InstructionBits(200).set(0, 1, 1));    // more than 128 bits: an empty instruction
}

void test_kepler() {
  uint8_t byte = 0;
  CHECK(kepler_stall_byte(1, false, &byte) && byte == 0x20);
  CHECK(kepler_stall_byte(32, false, &byte) && byte == 0x3f);
  CHECK(kepler_stall_byte(5, true, &byte) && byte == 0x44);
  CHECK(!kepler_stall_byte(0, false, &byte) && !kepler_stall_byte(33, false, &byte));
  CHECK(kepler_byte_cost(0x20) == 1 && kepler_byte_cost(0x3f) == 32 && kepler_byte_cost(0x44) == 5);
  CHECK(kepler_byte_cost(kKeplerDualIssue) == 0 && kepler_byte_cost(kKeplerLongWait) == 32 && kepler_byte_cost(kKeplerTexBar) == 5);
  CHECK(kepler_byte_cost(0x80) == 1 && kepler_byte_cost(0x8f) == 31);

  uint64_t word = 0;
  const uint8_t two[] = {0x21, 0x04};
  CHECK(kepler_sched_word(Framing::KeplerSm30, two, &word) && word == 0x2202020202004217ull);
  CHECK(kepler_sched_word(Framing::KeplerSm32, ArrayView<const uint8_t>(), &word) && word == 0x0880808080808080ull);
  const uint8_t eight[8] = {};
  CHECK(!kepler_sched_word(Framing::KeplerSm30, eight, &word));
  CHECK(!kepler_sched_word(Framing::Maxwell, two, &word));

  CHECK(kepler_instruction_offset(0) == 8 && kepler_instruction_offset(6) == 56 && kepler_instruction_offset(7) == 72);
  CHECK(kepler_instruction_offset(13) == 120 && kepler_instruction_offset(14) == 136);
  CHECK(kepler_framed_words(0) == 0 && kepler_framed_words(1) == 8 && kepler_framed_words(7) == 8 && kepler_framed_words(8) == 16);

  uint64_t instructions[8];
  uint8_t bytes[8];
  for (uint64_t i = 0; i < 8; ++i) {
    instructions[i] = 0x1000 + i;
    bytes[i] = static_cast<uint8_t>(0x20 + i);
  }
  uint64_t out[16] = {};
  uint64_t written = 0;
  CHECK(kepler_frame(Framing::KeplerSm32, instructions, bytes, 0xdead, out, &written) && written == 16);
  CHECK((out[0] & 0xfc00000000000003ull) == kKeplerSm32SchedBase && ((out[0] >> 2) & 0xff) == 0x20 && ((out[0] >> 50) & 0xff) == 0x26);
  CHECK(out[1] == 0x1000 && out[7] == 0x1006 && out[9] == 0x1007 && out[10] == 0xdead && out[15] == 0xdead);
  CHECK(((out[8] >> 2) & 0xff) == 0x27 && ((out[8] >> 10) & 0xff) == 0x20);   // padding NOPs stall 1
  uint64_t small[15];
  CHECK(!kepler_frame(Framing::KeplerSm32, instructions, bytes, 0, small, &written) && written == 0);
  CHECK(!kepler_frame(Framing::KeplerSm32, instructions, ArrayView<const uint8_t>(bytes, 7), 0, out, &written));
  CHECK(!kepler_frame(Framing::None, instructions, bytes, 0, out, &written));
}

void test_control_fields() {
  ControlFields f;
  f.stall = 13;
  f.yield = true;
  f.write_barrier = 2;
  f.read_barrier = kNoBarrier;
  f.wait_mask = 0x21;
  f.reuse = 5;
  uint32_t field = 0;
  CHECK(encode_control(f, &field) && field == 0xb0f5d);
  const ControlFields back = decode_control(field);
  CHECK(back.stall == 13 && back.yield && back.write_barrier == 2 && back.read_barrier == 7 && back.wait_mask == 0x21 && back.reuse == 5);
  CHECK(encode_control(ControlFields{}, &field) && field == 0x7e0);   // stall 0, no barriers
  ControlFields bad = f;
  bad.stall = 16;
  CHECK(!encode_control(bad, &field));
  bad = f;
  bad.write_barrier = 6;
  CHECK(!encode_control(bad, &field));
  bad = f;
  bad.read_barrier = 6;
  CHECK(!encode_control(bad, &field));
  bad = f;
  bad.wait_mask = 0x40;
  CHECK(!encode_control(bad, &field));
  bad = f;
  bad.reuse = 0x10;
  CHECK(!encode_control(bad, &field));

  ControlFields one;
  one.stall = 1;
  uint64_t word = 0;
  CHECK(maxwell_control_word(ArrayView<const ControlFields>(&one, 1), &word));
  CHECK(word == (0x7e1ull | (0x7e0ull << 21) | (0x7e0ull << 42)) && (word >> 63) == 0);
  const ControlFields four[4] = {};
  CHECK(!maxwell_control_word(four, &word));
  CHECK(maxwell_instruction_offset(0) == 8 && maxwell_instruction_offset(2) == 24 && maxwell_instruction_offset(3) == 40);
  CHECK(maxwell_framed_words(4) == 8 && maxwell_framed_words(3) == 4);
  CHECK(maxwell_branch_target(0x40) == 0x48 && maxwell_branch_target(0x48) == 0x48 && maxwell_branch_target(0x58) == 0x58);

  const uint64_t instructions[4] = {1, 2, 3, 4};
  ControlFields fields[4];
  fields[3].stall = 9;
  uint64_t out[8] = {};
  uint64_t written = 0;
  CHECK(maxwell_frame(instructions, fields, 0x50b0000000000f00ull, out, &written) && written == 8);
  CHECK(out[1] == 1 && out[3] == 3 && out[5] == 4 && out[6] == 0x50b0000000000f00ull && out[7] == 0x50b0000000000f00ull);
  CHECK((out[4] & 0x1fffff) == 0x7e9 && ((out[4] >> 21) & 0x1fffff) == 0x7e0);
  fields[0].stall = 20;
  CHECK(!maxwell_frame(instructions, fields, 0, out, &written) && written == 0);

  // Volta: the field at 125:105 of the 128-bit instruction.
  ControlFields v;
  v.stall = 2;
  v.yield = true;
  v.write_barrier = 0;
  v.read_barrier = 1;
  v.wait_mask = 3;
  v.reuse = 1;
  InstructionBits turing(128);
  CHECK(volta_set_control(turing, gen(0x164), v) && turing.high() == (0x21912ull << 41) && turing.low() == 0);
  const ControlFields read = volta_control(turing);
  CHECK(read.stall == 2 && read.yield && read.write_barrier == 0 && read.read_barrier == 1 && read.wait_mask == 3 && read.reuse == 1);
  InstructionBits blackwell_b(128);
  CHECK(volta_set_control(blackwell_b, gen(0x1b0), v) && blackwell_b.high() == (0x1902ull << 41));   // yield and reuse dropped on SM 12.x
  InstructionBits blackwell_a(128);
  CHECK(volta_set_control(blackwell_a, gen(0x1a0), v) && blackwell_a.high() == (0x21912ull << 41));
  InstructionBits short_word(64);
  CHECK(!volta_set_control(short_word, gen(0x164), v));
  InstructionBits maxwell(128);
  CHECK(!volta_set_control(maxwell, gen(0x118), v));
  v.stall = 16;
  InstructionBits refused(128);
  CHECK(!volta_set_control(refused, gen(0x164), v) && refused.high() == 0);
}

void test_branches() {
  InstructionBits nv50(64);
  CHECK(nv50_set_branch_target(nv50, 0x40004) && nv50.low() == (0x800ull | (1ull << 46)));
  InstructionBits nv50b(64);
  CHECK(!nv50_set_branch_target(nv50b, 0x40006) && !nv50_set_branch_target(nv50b, 1ull << 24));
  CHECK(nv50_set_branch_target(nv50b, (1ull << 24) - 4) && nv50b.get(11, 16) == 0xffff && nv50b.get(46, 6) == 0x3f);
  InstructionBits nv50c(64);
  CHECK(!set_branch_offset(nv50c, gen(0x050), BranchKind::Bra, 0, 8));

  InstructionBits fermi(64);
  CHECK(set_branch_offset(fermi, gen(0x0c0), BranchKind::Bra, 0x10, 0x100) && fermi.low() == (0xe8ull << 26));
  InstructionBits back(64);
  CHECK(set_branch_offset(back, gen(0x0c0), BranchKind::Bra, 0x100, 0) && back.get(26, 24) == 0xfffef8);
  InstructionBits far(64);
  CHECK(!set_branch_offset(far, gen(0x0c0), BranchKind::Bra, 0, 0x1000000));   // beyond 24 signed bits
  InstructionBits ssy(64);
  CHECK(!set_branch_offset(ssy, gen(0x0c0), BranchKind::Bssy, 0, 8));

  InstructionBits kepler(64);
  CHECK(set_branch_offset(kepler, gen(0x0f0), BranchKind::Bra, 0x08, 0x48) && kepler.low() == (0x38ull << 23));
  InstructionBits kepler_odd(64);
  CHECK(!set_branch_offset(kepler_odd, gen(0x0f0), BranchKind::Bra, 0x08, 0x4c));

  InstructionBits maxwell(64);
  CHECK(set_branch_offset(maxwell, gen(0x118), BranchKind::Bra, 0x28, 0x68) && maxwell.low() == (0x38ull << 20));

  InstructionBits volta(128);
  CHECK(set_branch_offset(volta, gen(0x164), BranchKind::Bra, 0x100, 0x200) && volta.low() == (0x3cull << 34) && volta.high() == 0);
  InstructionBits volta_back(128);
  CHECK(set_branch_offset(volta_back, gen(0x164), BranchKind::Bra, 0x100, 0) && volta_back.get(34, 48) == 0xffffffffffbcull);
  CHECK(volta_back.high() == 0x3ffff);
  InstructionBits bssy(128);
  CHECK(set_branch_offset(bssy, gen(0x164), BranchKind::Bssy, 0x100, 0x200) && bssy.get(34, 30) == 0x3c);
  InstructionBits bssy_far(128);
  CHECK(!set_branch_offset(bssy_far, gen(0x164), BranchKind::Bssy, 0, 1ull << 32));
  InstructionBits sm100(128);
  CHECK(set_branch_offset(sm100, gen(0x1a0), BranchKind::Bra, 0x100, 0x200) && sm100.get(16, 8) == 0x3c && sm100.get(34, 48) == 0);
  InstructionBits sm100_back(128);
  CHECK(set_branch_offset(sm100_back, gen(0x1b0), BranchKind::Bra, 0x100, 0) && sm100_back.get(16, 8) == 0xbc);
  CHECK(sm100_back.get(34, 48) == 0xffffffffffffull);
  InstructionBits sm100_far(128);
  CHECK(set_branch_offset(sm100_far, gen(0x1b0), BranchKind::Bra, 0, 0x1000) && sm100_far.get(16, 8) == 0xfc && sm100_far.get(34, 48) == 3);
  InstructionBits unaligned(128);
  CHECK(!set_branch_offset(unaligned, gen(0x164), BranchKind::Bra, 0x100, 0x102));
  InstructionBits wrong_width(64);
  CHECK(!set_branch_offset(wrong_width, gen(0x164), BranchKind::Bra, 0x100, 0x200));
}

}  // namespace

int main() {
  test_bits();
  test_kepler();
  test_control_fields();
  test_branches();
  if (g_failed) {
    printf("NvIsaFramingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvIsaFramingTest: all passed\n");
  return 0;
}
