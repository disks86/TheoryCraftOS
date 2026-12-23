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

// Host test of the IntelEu native encoder and decoder for Gen9, Gen11, Gen12, Gen12.5, Xe2, Xe3 and Xe3P
// (docs/Hardware/Intel/ExecutionUnitIsa.md 11.1 to 11.3, 11.5, 11.6, 11.8; checklist items C6 to C13 for those generations):
//   - words from a real Gen9 kernel (the intel-gpu-tools render copy) decode and re-encode bit for bit;
//   - single fields land where the document puts them;
//   - random valid instructions survive encode -> decode -> encode;
//   - every refusal of the encoder has its status;
//   - random and bit-flipped words never upset the decoder, and whatever it accepts re-encodes to an equivalent instruction.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInstruction.hpp"

using namespace hardware::intel_eu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

const Generation kNative[] = {Generation::Gen4, Generation::G45,     Generation::Gen5, Generation::Gen6, Generation::Gen7,
                              Generation::Gen7_5, Generation::Gen8,  Generation::Gen9, Generation::Gen11, Generation::Gen12,
                              Generation::Gen12_5, Generation::Xe2, Generation::Xe3, Generation::Xe3P};

// Every type the device has, so random instructions exercise all codes.
DeviceTraits full_device(Generation g) {
  DeviceTraits d = default_device_traits(g);
  d.float64 = g != Generation::Gen11;
  d.int64 = true;
  d.bfloat16 = g >= Generation::Gen12;
  return d;
}

struct Rng {
  uint64_t s;
  uint32_t next() {
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return static_cast<uint32_t>(s >> 11);
  }
  uint32_t below(uint32_t n) { return n ? next() % n : 0; }
  bool coin() { return next() & 1; }
};

// --- Golden words: the Gen9 render-copy kernel of intel-gpu-tools (lib/i915/shaders/ps/blit.g7a as rendercopy_gen9.c uses it; the same
// dwords are in src/Hardware/GraphicsProcessingUnit/Intel/IntelRenderBatch.cpp). Two PLN instructions and two SENDs.
constexpr uint32_t kCopyKernel[] = {
    0x0080005a, 0x2f403ae8, 0x3a0000c0, 0x008d0040,
    0x0080005a, 0x2f803ae8, 0x3a0000d0, 0x008d0040,
    0x02800031, 0x2e203a48, 0x0e8d0f40, 0x08840001,
    0x05800031, 0x20003a40, 0x0e8d0e20, 0x90031000,
};

void test_golden_gen9() {
  const DeviceTraits d = default_device_traits(Generation::Gen9);
  for (uint32_t i = 0; i < 4; ++i) {
    const Word128 w = Word128::from_dwords(kCopyKernel[4 * i], kCopyKernel[4 * i + 1], kCopyKernel[4 * i + 2], kCopyKernel[4 * i + 3]);
    Instruction inst;
    const DecodeStatus s = decode(d, w, inst);
    if (i >= 2) {
      // send(16) g113<1>:UW g122<8;8,1>:F sampler, desc 0x08840001 (mlen 4, rlen 8); send(16) null g112 render cache with EOT, desc
      // 0x10031000 (mlen 8). The assembler wrote the descriptor immediate with type D, which this layout reads as ex_desc bits 31:28 = 1.
      CHECK(s == DecodeStatus::Ok && inst.op == Mnemonic::Send && inst.exec_size == 16);
      CHECK(inst.send.sfid == (i == 2 ? 2 : 5) && inst.send.eot == (i == 3) && !inst.send.desc_is_reg && inst.send.ex_desc == 0x10000000u);
      CHECK(inst.send.desc == (i == 2 ? 0x08840001u : 0x10031000u));
      CHECK(inst.dst.type == Type::UW && inst.dst.nr == (i == 2 ? 113 : 0) && inst.dst.file == (i == 2 ? RegFile::Grf : RegFile::Arf));
      CHECK(inst.src[0].file == RegFile::Grf && inst.src[0].nr == (i == 2 ? 122 : 113) && (inst.src[0].region == Region{8, 8, 1}));
      Word128 again;
      CHECK(encode(d, inst, again) == EncodeStatus::Ok);
      CHECK(again == w);
      continue;
    }
    CHECK(s == DecodeStatus::Ok);
    // pln(16) g122<1>:F g6.0<0;1,0>:F g2<8;8,1>:F (and g124 / g6.16 for the second).
    CHECK(inst.op == Mnemonic::Pln && inst.exec_size == 16 && !inst.align16 && inst.pred_control == 0 && !inst.no_mask);
    CHECK(inst.dst.file == RegFile::Grf && inst.dst.type == Type::F && inst.dst.nr == (i == 0 ? 122 : 124) && inst.dst.subnr == 0 && inst.dst.hstride == 1);
    CHECK(inst.src[0].file == RegFile::Grf && inst.src[0].type == Type::F && inst.src[0].nr == 6 && inst.src[0].subnr == (i == 0 ? 0 : 16));
    CHECK(inst.src[0].region == kScalarRegion);
    CHECK(inst.src[1].file == RegFile::Grf && inst.src[1].nr == 2 && (inst.src[1].region == Region{8, 8, 1}));
    Word128 again;
    CHECK(encode(d, inst, again) == EncodeStatus::Ok);
    CHECK(again == w);
  }
}

// --- Field positions ----------------------------------------------------------------------------------------------------------------

void test_positions_gen9() {
  const DeviceTraits d = default_device_traits(Generation::Gen9);
  // add(8) r10.4<2>:D r20.0<8;8,1>:D 0x12345678:UD, predicated (-f1.1), saturate, NoMask, quarter 2 nibble 1 (channel offset 20).
  Instruction i;
  i.op = Mnemonic::Add;
  i.exec_size = 8;
  i.channel_offset = 20;
  i.pred_control = 1;
  i.pred_inv = true;
  i.flag_nr = 1;
  i.flag_subnr = 1;
  i.no_mask = true;
  i.saturate = true;
  i.dst = grf_dst(10, 4, Type::D, 2);
  i.src[0] = grf(20, 0, Type::D);
  i.src[1] = immediate(Type::UD, 0x12345678);
  Word128 w;
  CHECK(encode(d, i, w) == EncodeStatus::Ok);
  CHECK(w.bits(6, 0) == 64);                  // ADD
  CHECK(w.bits(23, 21) == 3);                 // execution size 8
  CHECK(w.bits(13, 12) == 2 && w.bit(11));    // quarter and nibble control
  CHECK(w.bits(19, 16) == 1 && w.bit(20));    // predicate normal, inverted
  CHECK(w.bit(31) && w.bit(32) && w.bit(33) && w.bit(34));
  CHECK(w.bits(36, 35) == 1 && w.bits(40, 37) == 1);   // destination GRF, D
  CHECK(w.bits(60, 53) == 10 && w.bits(52, 48) == 4 && w.bits(62, 61) == 2);
  CHECK(w.bits(42, 41) == 1 && w.bits(46, 43) == 1);   // source 0 GRF D
  CHECK(w.bits(76, 69) == 20 && w.bits(88, 85) == 4 && w.bits(84, 82) == 3 && w.bits(81, 80) == 1);
  CHECK(w.bits(90, 89) == 3 && w.bits(94, 91) == 0);   // source 1 immediate UD
  CHECK(w.bits(127, 96) == 0x12345678);
  // Indirect source with a negative offset: sign bit 95 (11.2.1).
  Instruction m;
  m.op = Mnemonic::Mov;
  m.exec_size = 8;
  m.dst = grf_dst(1, 0, Type::UD);
  m.src[0] = grf(0, 0, Type::UD, Region{kVxH, 1, 0});
  m.src[0].indirect = true;
  m.src[0].subnr = 3;
  m.src[0].addr_imm = -4;
  CHECK(encode(d, m, w) == EncodeStatus::Ok);
  CHECK(w.bit(79) && w.bits(76, 73) == 3 && w.bit(95) && w.bits(72, 64) == (0x3FCu & 0x1FF) && w.bits(88, 85) == 15);
  // A 16-bit immediate is replicated, a 64-bit one fills 127:64, and a one-source immediate repeats its type in source 1 (11.2.1).
  m.src[0] = immediate(Type::HF, 0x3C00);
  m.dst = grf_dst(1, 0, Type::HF);
  CHECK(encode(d, m, w) == EncodeStatus::Ok);
  CHECK(w.bits(127, 96) == 0x3C003C00u && w.bits(94, 91) == 11 && w.bits(90, 89) == 0);
  m.src[0] = immediate(Type::DF, 0x3FF0000000000000ull);
  m.dst = grf_dst(1, 0, Type::DF);
  CHECK(encode(d, m, w) == EncodeStatus::Ok);
  CHECK(w.bits(127, 64) == 0x3FF0000000000000ull && w.bits(42, 41) == 3 && w.bits(46, 43) == 10);
  // IF: destination null D, source 0 immediate D, JIP 127:96, UIP 95:64 (11.6).
  Instruction br;
  br.op = Mnemonic::If;
  br.exec_size = 16;
  br.pred_control = 1;
  br.jip = 48;
  br.uip = 96;
  CHECK(encode(d, br, w) == EncodeStatus::Ok);
  CHECK(w.bits(6, 0) == 34 && w.bits(127, 96) == 48 && w.bits(95, 64) == 96 && w.bits(42, 41) == 3 && w.bits(46, 43) == 1);
  br.op = Mnemonic::Endif;
  br.uip = 0;
  br.pred_control = 0;
  CHECK(encode(d, br, w) == EncodeStatus::Ok);
  CHECK(w.bits(90, 89) == 0 && w.bits(94, 91) == 1 && w.bits(127, 96) == 48);
  // ELSE with branch control (bit 28).
  br.op = Mnemonic::Else;
  br.branch_control = true;
  CHECK(encode(d, br, w) == EncodeStatus::Ok && w.bit(28));
  // MATH: the function in the condition-modifier field (11.5).
  Instruction math;
  math.op = Mnemonic::Math;
  math.exec_size = 8;
  math.math_function = 5;
  math.dst = grf_dst(3, 0, Type::F);
  math.src[0] = grf(4, 0, Type::F);
  math.src[1] = null_operand(Type::F);
  CHECK(encode(d, math, w) == EncodeStatus::Ok && w.bits(27, 24) == 5 && w.bits(6, 0) == 56);
  // Align16 three-source MAD with an HF source 2 (bit 35), replicated source 1, write mask .xy.
  Instruction mad;
  mad.op = Mnemonic::Mad;
  mad.exec_size = 8;
  mad.align16 = true;
  mad.dst = grf_dst(5, 16, Type::F);
  mad.dst.writemask = 0x3;
  mad.src[0] = grf(6, 0, Type::F);
  mad.src[1] = grf(7, 4, Type::F);
  mad.src[1].replicate = true;
  mad.src[2] = grf(8, 2, Type::HF);
  mad.src[2].swizzle = 0x1B;
  CHECK(encode(d, mad, w) == EncodeStatus::Ok);
  CHECK(w.bit(8) && w.bit(35) && !w.bit(36) && w.bits(45, 43) == 0 && w.bits(48, 46) == 0 && w.bits(52, 49) == 3 && w.bits(55, 53) == 4);
  CHECK(w.bit(85) && w.bits(96, 94) == 1 && w.bits(114, 107) == 0x1B && w.bit(126) && w.bits(117, 115) == 0);
  Instruction back;
  CHECK(decode(d, w, back) == DecodeStatus::Ok && back.src[2].type == Type::HF && back.src[2].subnr == 2 && back.src[1].replicate);
}

void test_positions_gen11() {
  const DeviceTraits d = default_device_traits(Generation::Gen11);
  // Align1 three-source: mad(8) r1.8<2>:F r2<1;0>:F 1.0hf r4<2>:F is not valid (the float types must agree in kind only): HF immediate
  // in source 0 with an F destination.
  Instruction mad;
  mad.op = Mnemonic::Mad;
  mad.exec_size = 8;
  mad.dst = grf_dst(1, 8, Type::F, 2);
  mad.src[0] = immediate(Type::HF, 0x3C00);
  mad.src[1] = grf(3, 4, Type::F, Region{2, 1, 0});
  mad.src[2] = grf(4, 0, Type::F, Region{0, 1, 2});
  Word128 w;
  CHECK(encode(d, mad, w) == EncodeStatus::Ok);
  CHECK(w.bit(35) && !w.bit(36) && w.bit(43) && !w.bit(44) && !w.bit(45) && w.bit(49));
  CHECK(w.bits(55, 53) == 2 && w.bits(63, 56) == 1 && w.bits(82, 67) == 0x3C00 && w.bits(66, 64) == 0);
  CHECK(w.bits(89, 88) == 1 && w.bits(96, 92) == 4 && w.bits(104, 97) == 3 && w.bits(112, 111) == 2);
  // Gen11 type codes: F is 9 (5.4).
  Instruction mov;
  mov.op = Mnemonic::Mov;
  mov.exec_size = 16;
  mov.dst = grf_dst(1, 0, Type::F);
  mov.src[0] = immediate(Type::VF, 0x30303030);
  CHECK(encode(d, mov, w) == EncodeStatus::Ok && w.bits(40, 37) == 9 && w.bits(46, 43) == 11);
  // Thread control 3 ("no preempt") exists on Gen11 only.
  mov.thread_control = 3;
  CHECK(encode(d, mov, w) == EncodeStatus::Ok && w.bits(15, 14) == 3);
  CHECK(encode(default_device_traits(Generation::Gen9), mov, w) == EncodeStatus::BadControl);
}

void test_positions_xe() {
  // Gen12: mov(8) r10.0<1>:F r20.0<8;8,1>:F with SWSB 0x12.
  DeviceTraits d = default_device_traits(Generation::Gen12);
  Instruction mov;
  mov.op = Mnemonic::Mov;
  mov.exec_size = 8;
  mov.swsb = 0x12;
  mov.dst = grf_dst(10, 0, Type::F);
  mov.src[0] = grf(20, 4, Type::F);
  Word128 w;
  CHECK(encode(d, mov, w) == EncodeStatus::Ok);
  CHECK(w.bits(6, 0) == 97 && w.bits(15, 8) == 0x12 && w.bits(18, 16) == 3);
  CHECK(w.bits(39, 36) == 10 && w.bit(50) && w.bits(63, 56) == 10 && w.bits(49, 48) == 1);
  CHECK(w.bits(43, 40) == 10 && w.bit(66) && w.bits(71, 67) == 4 && w.bits(79, 72) == 20);
  CHECK(w.bits(87, 84) == 4 && w.bits(83, 81) == 3 && w.bits(65, 64) == 1);
  // Channel offset 12 -> 3 in 21:19 (offset / 4).
  mov.channel_offset = 12;
  CHECK(encode(d, mov, w) == EncodeStatus::Ok && w.bits(21, 19) == 3);
  mov.channel_offset = 0;
  // A 64-bit immediate MOV fills both immediate doublewords.
  d.int64 = true;
  Instruction q = mov;
  q.dst = grf_dst(10, 0, Type::UQ);
  q.src[0] = immediate(Type::UQ, 0x1122334455667788ull);
  CHECK(encode(d, q, w) == EncodeStatus::Ok && w.bits(127, 96) == 0x55667788u && w.bits(95, 64) == 0x11223344u && w.bit(46));

  // Xe2: subregister stored >> 1, its low bit in the extra bit (33 destination, 87 source 0).
  const DeviceTraits x = default_device_traits(Generation::Xe2);
  Instruction b;
  b.op = Mnemonic::Mov;
  b.exec_size = 16;
  b.dst = grf_dst(3, 5, Type::UB, 4);
  b.src[0] = grf(4, 7, Type::UB, Region{16, 16, 1});
  CHECK(encode(x, b, w) == EncodeStatus::Ok);
  CHECK(w.bits(55, 51) == 2 && w.bit(33) && w.bits(71, 67) == 3 && w.bit(87) && w.bits(86, 84) == 5);
  CHECK(w.bits(20, 18) == 4);   // execution size at 20:18 on Xe2
  Instruction back;
  CHECK(decode(x, w, back) == DecodeStatus::Ok && back.dst.subnr == 5 && back.src[0].subnr == 7);
  // Source 1 has no extra bit: an odd byte offset cannot be encoded (status file, open gaps).
  Instruction add;
  add.op = Mnemonic::Add;
  add.exec_size = 16;
  add.dst = grf_dst(3, 0, Type::W);
  add.src[0] = grf(4, 0, Type::W, Region{16, 16, 1});
  add.src[1] = grf(5, 3, Type::B, Region{16, 16, 1});
  CHECK(encode(x, add, w) == EncodeStatus::BadOperand);
  add.src[1].subnr = 2;
  CHECK(encode(x, add, w) == EncodeStatus::Ok && w.bits(103, 99) == 1);
  // Xe2 indirect offset: 11 bits, stored >> 1 with the low bit in the extra bit.
  Instruction ind;
  ind.op = Mnemonic::Mov;
  ind.exec_size = 1;
  ind.dst = grf_dst(1, 0, Type::UD);
  ind.src[0] = grf(0, 2, Type::UD, kScalarRegion);
  ind.src[0].indirect = true;
  ind.src[0].addr_imm = -1023;
  CHECK(encode(x, ind, w) == EncodeStatus::Ok && w.bit(80) && w.bits(79, 76) == 2 && w.bit(87));
  CHECK(decode(x, w, back) == DecodeStatus::Ok && back.src[0].addr_imm == -1023 && back.src[0].indirect);
  ind.src[0].addr_imm = 1024;
  CHECK(encode(x, ind, w) == EncodeStatus::BadOperand);
  // Xe2 flag f3.1, predicate "any" (code 2), channel offset 24 -> 3.
  Instruction f = mov;
  f.swsb = 0;
  f.flag_nr = 3;
  f.flag_subnr = 1;
  f.pred_control = 2;
  f.channel_offset = 24;
  CHECK(encode(x, f, w) == EncodeStatus::Ok && w.bits(23, 22) == 3 && w.bit(21) && w.bits(27, 26) == 2 && w.bits(25, 24) == 3);
  f.pred_control = 4;
  CHECK(encode(x, f, w) == EncodeStatus::BadControl);

  // Xe3P: source 1 is a scalar bit (116); source 0 a 3-bit type with the destination's float bit (39).
  const DeviceTraits p = default_device_traits(Generation::Xe3P);
  Instruction s;
  s.op = Mnemonic::Mul;
  s.exec_size = 16;
  s.dst = grf_dst(3, 0, Type::F);
  s.src[0] = grf(4, 0, Type::F, Region{1, 1, 0});
  s.src[1] = grf(5, 8, Type::F, kScalarRegion);
  CHECK(encode(p, s, w) == EncodeStatus::Ok);
  CHECK(w.bit(116) && w.bits(42, 40) == 2 && w.bit(39) && w.bits(91, 88) == 10);
  s.src[1].region = Region{8, 8, 1};
  CHECK(encode(p, s, w) == EncodeStatus::BadRegion);
  s.src[1].region = Region{1, 1, 0};
  s.src[0].type = Type::D;
  CHECK(encode(p, s, w) == EncodeStatus::BadType);   // integer source 0 under a float execution type

  // SYNC.allwr: function 3 in 95:92 (11.8).
  Instruction sync;
  sync.op = Mnemonic::Sync;
  sync.exec_size = 1;
  sync.no_mask = true;
  sync.sync_function = 3;
  CHECK(encode(d, sync, w) == EncodeStatus::Ok && w.bits(6, 0) == 1 && w.bits(95, 92) == 3 && w.bit(31));
  // Branches: both "is immediate" bits, JIP low doubleword, UIP high (11.6).
  Instruction br;
  br.op = Mnemonic::Break;
  br.exec_size = 16;
  br.pred_control = 1;
  br.jip = -32;
  br.uip = 64;
  CHECK(encode(d, br, w) == EncodeStatus::Ok && w.bit(46) && w.bit(47) && w.bits(127, 96) == 0xFFFFFFE0u && w.bits(95, 64) == 64);
  CHECK(decode(d, w, back) == DecodeStatus::Ok && back.jip == -32 && back.uip == 64 && back.op == Mnemonic::Break);
  // BFN (Gen12.5): truth table split over 95:92 and 87:84, 2-bit condition in 45:44.
  const DeviceTraits h = default_device_traits(Generation::Gen12_5);
  Instruction bfn;
  bfn.op = Mnemonic::Bfn;
  bfn.exec_size = 16;
  bfn.bfn_function = 0xCA;   // s0 ? s1 : s2 for the masks 0xAA, 0xCC, 0xF0
  bfn.cond_modifier = 1;
  bfn.dst = grf_dst(3, 0, Type::UD);
  bfn.src[0] = grf(4, 0, Type::UD, Region{1, 1, 0});
  bfn.src[1] = grf(5, 0, Type::UD, Region{1, 1, 0});
  bfn.src[2] = grf(6, 0, Type::UD, Region{1, 1, 1});
  CHECK(encode(h, bfn, w) == EncodeStatus::Ok && w.bits(95, 92) == 0xC && w.bits(87, 84) == 0xA && w.bits(45, 44) == 1);
  CHECK(decode(h, w, back) == DecodeStatus::Ok && back.bfn_function == 0xCA && back.cond_modifier == 1);
  // DPAS: repeat count - 1 and the depth code (8 -> 3).
  Instruction dp;
  dp.op = Mnemonic::Dpas;
  dp.exec_size = 8;
  dp.dpas_repeat = 8;
  dp.dpas_depth = 8;
  dp.dst = grf_dst(10, 0, Type::F);
  dp.src[0] = grf(10, 0, Type::F);
  dp.src[1] = grf(20, 0, Type::HF);
  dp.src[2] = grf(30, 0, Type::HF);
  CHECK(encode(h, dp, w) == EncodeStatus::Ok && w.bits(45, 43) == 7 && w.bits(49, 48) == 3);
  CHECK(decode(h, w, back) == DecodeStatus::Ok && back.dpas_repeat == 8 && back.dpas_depth == 8 && back.src[1].type == Type::HF);
  dp.dpas_depth = 3;
  CHECK(encode(h, dp, w) == EncodeStatus::BadControl);
}

Instruction simple_mov() {
  Instruction m;
  m.op = Mnemonic::Mov;
  m.exec_size = 8;
  m.dst = grf_dst(1, 0, Type::F);
  m.src[0] = grf(2, 0, Type::F);
  return m;
}

void test_positions_legacy() {
  Word128 w;
  Instruction back;
  // Gen7: add(8) r10.4<2>:D r20<8;8,1>:D 5:D, predicated on f1.1: 3-bit types at 36:34 / 41:39 / 46:44, files at 33:32 / 38:37 / 43:42,
  // flag register 90, flag subregister 89, nibble control 47 (channel offset 4).
  const DeviceTraits g7 = default_device_traits(Generation::Gen7);
  Instruction a;
  a.op = Mnemonic::Add;
  a.exec_size = 8;
  a.channel_offset = 4;
  a.pred_control = 1;
  a.flag_nr = 1;
  a.flag_subnr = 1;
  a.no_mask = true;
  a.dst = grf_dst(10, 4, Type::D, 2);
  a.src[0] = grf(20, 0, Type::D);
  a.src[1] = immediate(Type::D, 5);
  CHECK(encode(g7, a, w) == EncodeStatus::Ok);
  CHECK(w.bits(6, 0) == 64 && w.bits(33, 32) == 1 && w.bits(36, 34) == 1 && w.bits(38, 37) == 1 && w.bits(43, 42) == 3 && w.bits(46, 44) == 1);
  CHECK(w.bit(90) && w.bit(89) && w.bit(47) && w.bits(13, 12) == 0 && w.bit(9));
  CHECK(w.bits(60, 53) == 10 && w.bits(52, 48) == 4 && w.bits(76, 69) == 20 && w.bits(127, 96) == 5);
  CHECK(decode(g7, w, back) == DecodeStatus::Ok && back.channel_offset == 4 && back.flag_nr == 1 && back.src[1].imm == 5);
  // Gen7 IF: JIP 111:96 and UIP 127:112 in 8-byte units, source 1 an immediate W.
  Instruction br;
  br.op = Mnemonic::If;
  br.exec_size = 8;
  br.pred_control = 1;
  br.jip = 32;
  br.uip = -48;
  CHECK(encode(g7, br, w) == EncodeStatus::Ok && w.bits(111, 96) == 4 && w.bits(127, 112) == 0xFFFA && w.bits(43, 42) == 3 && w.bits(46, 44) == 3);
  CHECK(decode(g7, w, back) == DecodeStatus::Ok && back.jip == 32 && back.uip == -48);
  br.branch_control = true;
  CHECK(encode(g7, br, w) == EncodeStatus::BadControl);   // branch control is Gen8 and later
  br.branch_control = false;
  br.jip = 8 * 40000;
  CHECK(encode(g7, br, w) == EncodeStatus::BadBranchOffset);
  // Gen8: 4-bit types at 40:37, flags at 33:32, mask control at 34, byte offsets in 127:96.
  const DeviceTraits g8 = default_device_traits(Generation::Gen8);
  br.jip = 32;
  CHECK(encode(g8, br, w) == EncodeStatus::Ok && w.bits(127, 96) == 32 && w.bits(95, 64) == static_cast<uint32_t>(-48));
  a.channel_offset = 12;
  CHECK(encode(g8, a, w) == EncodeStatus::Ok && w.bits(40, 37) == 1 && w.bit(33) && w.bit(32) && w.bit(34) && w.bit(11) && w.bits(13, 12) == 1);
  // Gen8 indirect source 0: 4-bit address subregister 76:73, sign bit 95.
  Instruction m = simple_mov();
  m.src[0] = grf(0, 9, Type::F, Region{kVxH, 1, 0});
  m.src[0].indirect = true;
  m.src[0].addr_imm = -2;
  CHECK(encode(g8, m, w) == EncodeStatus::Ok && w.bits(76, 73) == 9 && w.bit(95) && w.bits(72, 64) == 0x1FE);
  CHECK(encode(g7, m, w) == EncodeStatus::BadOperand);   // three subregister bits before Gen8
  m.src[0].subnr = 5;
  CHECK(encode(g7, m, w) == EncodeStatus::Ok && w.bits(76, 74) == 5 && w.bits(73, 64) == 0x3FE);
  CHECK(decode(g7, w, back) == DecodeStatus::Ok && back.src[0].addr_imm == -2 && back.src[0].subnr == 5);
  // Gen5: compression control "compressed" for a 16-wide instruction; an MRF destination with COMPR4.
  const DeviceTraits g5 = default_device_traits(Generation::Gen5);
  Instruction c = simple_mov();
  c.exec_size = 16;
  c.compression = 2;
  c.dst.file = RegFile::Mrf;
  c.dst.nr = 0x80 | 2;
  CHECK(encode(g5, c, w) == EncodeStatus::Ok && w.bits(13, 12) == 2 && w.bits(33, 32) == 2 && w.bits(60, 53) == 0x82);
  CHECK(encode(default_device_traits(Generation::Gen6), c, w) == EncodeStatus::BadOperand);   // COMPR4 is Gen4/Gen5 only
  c.compression = 2;
  c.exec_size = 8;
  CHECK(encode(g5, c, w) == EncodeStatus::BadControl);
  c.exec_size = 16;
  c.dst.nr = 16;
  CHECK(encode(g5, c, w) == EncodeStatus::BadOperand);   // m0 to m15
  c.dst = grf_dst(1, 0, Type::F);
  c.acc_wr_control = true;
  CHECK(encode(g5, c, w) == EncodeStatus::BadControl);   // accumulator write control from Gen6
  c.acc_wr_control = false;
  c.channel_offset = 8;
  CHECK(encode(g5, c, w) == EncodeStatus::BadControl);   // Gen4 to Gen6 use compression control
  // Gen6 three-source: float only, MRF destination allowed, NoMask at bit 9.
  const DeviceTraits g6 = default_device_traits(Generation::Gen6);
  Instruction mad;
  mad.op = Mnemonic::Mad;
  mad.exec_size = 8;
  mad.align16 = true;
  mad.dst = grf_dst(3, 0, Type::F);
  mad.dst.file = RegFile::Mrf;
  mad.src[0] = grf(4, 0, Type::F);
  mad.src[1] = grf(5, 8, Type::F);
  mad.src[2] = grf(6, 0, Type::F);
  CHECK(encode(g6, mad, w) == EncodeStatus::Ok && w.bit(32) && w.bits(63, 56) == 3 && w.bits(96, 94) == 2 && w.bit(8));
  CHECK(decode(g6, w, back) == DecodeStatus::Ok && back.dst.file == RegFile::Mrf && back.src[1].subnr == 8);
  mad.src[2].type = Type::D;
  CHECK(encode(g6, mad, w) == EncodeStatus::BadType);
  CHECK(encode(g7, mad, w) == EncodeStatus::BadOperand);   // MRF destination only on Gen6
  // Gen7.5 DIM: a DF immediate under the F type code, bits 127:64.
  const DeviceTraits g75 = default_device_traits(Generation::Gen7_5);
  Instruction dim;
  dim.op = Mnemonic::Dim;
  dim.exec_size = 4;
  dim.dst = grf_dst(2, 0, Type::DF);
  dim.src[0] = immediate(Type::DF, 0x400921FB54442D18ull);
  CHECK(encode(g75, dim, w) == EncodeStatus::Ok && w.bits(127, 64) == 0x400921FB54442D18ull && w.bits(41, 39) == 7);
  CHECK(decode(g75, w, back) == DecodeStatus::Ok && back.src[0].imm == 0x400921FB54442D18ull && back.src[0].type == Type::DF);
  CHECK(encode(g7, dim, w) == EncodeStatus::NotInGeneration);
  // No 64-bit immediates before Gen8.
  Instruction q = simple_mov();
  q.dst = grf_dst(1, 0, Type::DF);
  q.src[0] = immediate(Type::DF, 1);
  CHECK(encode(g7, q, w) == EncodeStatus::BadType);
  // Align16 register-indirect: Gen8 keeps bits 8:4 of the immediate in 72:68 and the sign in 95; refused before Gen8 (layout not given).
  Instruction a16 = simple_mov();
  a16.align16 = true;
  a16.dst.hstride = 1;
  a16.dst.writemask = 0xF;
  a16.src[0].region = Region{4, 1, 0};
  a16.src[0].indirect = true;
  a16.src[0].subnr = 3;
  a16.src[0].addr_imm = -32;
  CHECK(encode(g7, a16, w) == EncodeStatus::NotSupportedYet);
  CHECK(encode(g8, a16, w) == EncodeStatus::Ok && w.bits(72, 68) == 0x1E && w.bit(95) && w.bits(76, 73) == 3);
  CHECK(decode(g8, w, back) == DecodeStatus::Ok && back.src[0].addr_imm == -32 && back.src[0].indirect && back.src[0].swizzle == a16.src[0].swizzle);   // swizzle stays at 67:64
  a16.src[0].addr_imm = -24;
  CHECK(encode(g8, a16, w) == EncodeStatus::BadOperand);   // not a multiple of 16
}

// --- Failure paths -----------------------------------------------------------------------------------------------------------------------

void test_refusals() {
  Word128 w;
  const DeviceTraits g9 = default_device_traits(Generation::Gen9), g11 = default_device_traits(Generation::Gen11);
  const DeviceTraits g12 = default_device_traits(Generation::Gen12), x2 = default_device_traits(Generation::Xe2);
  Instruction m = simple_mov();
  CHECK(encode(g9, m, w) == EncodeStatus::Ok);
  m.op = Mnemonic::Rol;
  CHECK(encode(g9, m, w) == EncodeStatus::NotInGeneration);
  m.op = Mnemonic::Pln;
  CHECK(encode(g12, m, w) == EncodeStatus::NotInGeneration);
  m = simple_mov();
  m.exec_size = 3;
  CHECK(encode(g9, m, w) == EncodeStatus::BadExecSize);
  m.exec_size = 64;
  CHECK(encode(g12, m, w) == EncodeStatus::BadExecSize);
  m = simple_mov();
  m.dst.type = Type::DF;
  CHECK(encode(g11, m, w) == EncodeStatus::BadType);   // no DF on Gen11
  CHECK(encode(g12, m, w) == EncodeStatus::BadType);   // the default Gen12 part has no DF
  m = simple_mov();
  m.src[0] = immediate(Type::B, 1);
  CHECK(encode(g9, m, w) == EncodeStatus::BadType);    // no byte immediates (5.4)
  m = simple_mov();
  m.dst.nr = 128;
  CHECK(encode(g12, m, w) == EncodeStatus::BadOperand);
  m.dst.nr = 1;
  m.dst.file = RegFile::Mrf;
  CHECK(encode(g9, m, w) == EncodeStatus::BadOperand);
  m = simple_mov();
  m.src[0].subnr = 32;
  CHECK(encode(g12, m, w) == EncodeStatus::BadOperand);
  m = simple_mov();
  m.src[0].region = Region{8, 32, 1};
  CHECK(encode(g9, m, w) == EncodeStatus::BadRegion);
  m.src[0].region = Region{32, 8, 1};
  CHECK(encode(x2, m, w) == EncodeStatus::BadRegion);   // a vertical stride of 32 needs the 4-bit field
  CHECK(encode(g12, m, w) == EncodeStatus::Ok);
  m = simple_mov();
  m.dst.hstride = 0;
  CHECK(encode(g9, m, w) == EncodeStatus::BadRegion);
  // Immediates.
  Instruction a;
  a.op = Mnemonic::Add;
  a.exec_size = 8;
  a.dst = grf_dst(1, 0, Type::D);
  a.src[0] = immediate(Type::D, 1);
  a.src[1] = grf(2, 0, Type::D);
  CHECK(encode(g9, a, w) == EncodeStatus::BadImmediate);   // only the last source may be an immediate
  CHECK(encode(g12, a, w) == EncodeStatus::BadImmediate);
  DeviceTraits g12q = g12;
  g12q.int64 = true;
  Instruction q = simple_mov();
  q.dst = grf_dst(1, 0, Type::Q);
  q.src[0] = immediate(Type::Q, 5);
  q.cond_modifier = 1;
  CHECK(encode(g12q, q, w) == EncodeStatus::BadImmediate);   // no condition modifier with a 64-bit immediate (6.5)
  q.cond_modifier = 0;
  CHECK(encode(g12q, q, w) == EncodeStatus::Ok);
  Instruction h = simple_mov();
  h.dst = grf_dst(1, 0, Type::W);
  h.src[0] = immediate(Type::W, 0x10000);
  CHECK(encode(g9, h, w) == EncodeStatus::BadImmediate);
  // Controls.
  m = simple_mov();
  m.align16 = true;
  CHECK(encode(g11, m, w) == EncodeStatus::BadControl);
  CHECK(encode(g12, m, w) == EncodeStatus::BadControl);
  m = simple_mov();
  m.pred_control = 14;
  CHECK(encode(g9, m, w) == EncodeStatus::BadControl);
  m.pred_control = 8;
  m.align16 = true;
  m.dst.writemask = 0xF;
  m.src[0].region = Region{4, 1, 0};
  CHECK(encode(g9, m, w) == EncodeStatus::BadControl);   // Align16 predicates end at 7
  m = simple_mov();
  m.flag_nr = 2;
  CHECK(encode(g12, m, w) == EncodeStatus::BadControl);
  CHECK(encode(x2, m, w) == EncodeStatus::Ok);
  m = simple_mov();
  m.channel_offset = 4;
  CHECK(encode(x2, m, w) == EncodeStatus::BadControl);
  CHECK(encode(g12, m, w) == EncodeStatus::Ok);
  m.channel_offset = 2;
  CHECK(encode(g9, m, w) == EncodeStatus::BadControl);
  m = simple_mov();
  m.thread_control = 1;
  CHECK(encode(g12, m, w) == EncodeStatus::BadControl);
  m = simple_mov();
  m.acc_wr_control = true;
  CHECK(encode(x2, m, w) == EncodeStatus::BadControl);
  CHECK(encode(g12, m, w) == EncodeStatus::Ok);
  m = simple_mov();
  m.cond_modifier = 7;
  CHECK(encode(g9, m, w) == EncodeStatus::BadControl);   // "R" is Gen4/Gen5 only
  m = simple_mov();
  m.swsb = 0x100;
  CHECK(encode(g12, m, w) == EncodeStatus::BadControl);   // 8 bits on Gen12
  CHECK(encode(x2, m, w) == EncodeStatus::Ok);
  m.swsb = 0x400;
  CHECK(encode(x2, m, w) == EncodeStatus::BadControl);
  CHECK(encode(g9, simple_mov(), w) == EncodeStatus::Ok);
  m = simple_mov();
  m.swsb = 1;
  CHECK(encode(g9, m, w) == EncodeStatus::BadControl);
  // MATH needs a function; SYNC function range.
  Instruction math;
  math.op = Mnemonic::Math;
  math.dst = grf_dst(1, 0, Type::F);
  math.src[0] = grf(2, 0, Type::F);
  math.src[1] = null_operand(Type::F);
  CHECK(encode(g12, math, w) == EncodeStatus::BadControl);
  math.math_function = 1;
  CHECK(encode(g12, math, w) == EncodeStatus::Ok);
  // Branches.
  Instruction br;
  br.op = Mnemonic::Endif;
  br.exec_size = 16;
  br.jip = 3;
  CHECK(encode(g9, br, w) == EncodeStatus::BadBranchOffset);
  br.jip = 16;
  br.uip = 16;
  CHECK(encode(g12, br, w) == EncodeStatus::BadBranchOffset);   // ENDIF has no UIP
  br.uip = 0;
  br.op = Mnemonic::Join;
  br.branch_control = true;
  CHECK(encode(g9, br, w) == EncodeStatus::BadControl);   // JOIN has no branch control
  br.op = Mnemonic::Call;
  br.branch_control = false;
  CHECK(encode(g12, br, w) == EncodeStatus::BadOperand);   // CALL needs its return register (IntelEuFlowTest has the forms)
  // A SEND needs a payload register (its own tests are in IntelEuSendTest); DPAS does not exist before Gen12.5.
  Instruction send;
  send.op = Mnemonic::Send;
  CHECK(encode(g9, send, w) == EncodeStatus::BadOperand);
  // The SEND fields are refused on anything else.
  Instruction mov_with_sfid;
  mov_with_sfid.op = Mnemonic::Mov;
  mov_with_sfid.dst = grf_dst(1, 0, Type::UD);
  mov_with_sfid.src[0] = grf(2, 0, Type::UD);
  mov_with_sfid.send.sfid = 2;
  CHECK(encode(g9, mov_with_sfid, w) == EncodeStatus::BadControl);
  Instruction if6;
  if6.op = Mnemonic::If;
  if6.exec_size = 8;
  CHECK(encode(default_device_traits(Generation::Gen6), if6, w) == EncodeStatus::Ok);   // Gen6 jump counts (IntelEuFlowTest)
  Instruction dp;
  dp.op = Mnemonic::Dpas;
  CHECK(encode(g12, dp, w) == EncodeStatus::NotInGeneration);
  // Three sources: Align16 is required on Gen9, immediates only in sources 0 and 2, sources 1 and 2 HF or the shared type.
  Instruction mad;
  mad.op = Mnemonic::Mad;
  mad.dst = grf_dst(1, 0, Type::F);
  mad.src[0] = grf(2, 0, Type::F);
  mad.src[1] = grf(3, 0, Type::F);
  mad.src[2] = grf(4, 0, Type::F);
  CHECK(encode(g9, mad, w) == EncodeStatus::BadControl);
  mad.align16 = true;
  CHECK(encode(g9, mad, w) == EncodeStatus::Ok);
  mad.src[2].type = Type::D;
  CHECK(encode(g9, mad, w) == EncodeStatus::BadType);
  mad.src[2].type = Type::F;
  mad.src[1].subnr = 1;
  CHECK(encode(g9, mad, w) == EncodeStatus::BadOperand);
  Instruction mad12;
  mad12.op = Mnemonic::Mad;
  mad12.dst = grf_dst(1, 0, Type::F);
  mad12.src[0] = grf(2, 0, Type::F, Region{1, 1, 0});
  mad12.src[1] = immediate(Type::HF, 0x3C00);
  mad12.src[2] = grf(4, 0, Type::F, Region{0, 1, 1});
  CHECK(encode(g12, mad12, w) == EncodeStatus::BadOperand);
  mad12.src[1] = grf(3, 0, Type::F, Region{1, 1, 0});
  mad12.src[0] = immediate(Type::F, 0x3F800000);
  CHECK(encode(g12, mad12, w) == EncodeStatus::BadImmediate);   // 16-bit immediates only
  mad12.src[0] = immediate(Type::HF, 0x3C00);
  CHECK(encode(g12, mad12, w) == EncodeStatus::Ok);
  mad12.src[1].type = Type::D;
  CHECK(encode(g12, mad12, w) == EncodeStatus::BadType);
  // Xe2 three-source operands keep only byte offset >> 1.
  Instruction mad2 = mad12;
  mad2.src[1] = grf(3, 0, Type::HF, Region{1, 1, 0});
  mad2.dst = grf_dst(1, 3, Type::HF);
  CHECK(encode(x2, mad2, w) == EncodeStatus::BadOperand);
  mad2.dst.subnr = 2;
  CHECK(encode(x2, mad2, w) == EncodeStatus::Ok);
}

// --- Round trips -------------------------------------------------------------------------------------------------------------------------

const Type kAllTypes[] = {Type::UB, Type::B, Type::UW, Type::W, Type::UD, Type::D, Type::UQ, Type::Q, Type::HF, Type::F, Type::DF, Type::BF};

Type random_register_type(Rng& r, const DeviceTraits& d, bool want_float, bool any) {
  for (uint32_t tries = 0; tries < 64; ++tries) {
    const Type t = kAllTypes[r.below(sizeof(kAllTypes) / sizeof(kAllTypes[0]))];
    if (register_type_supported(d, t) && (any || type_is_float(t) == want_float)) return t;
  }
  return want_float ? Type::F : Type::D;
}

Region random_region(Rng& r, Generation g) {
  const uint8_t vs[] = {0, 1, 2, 4, 8, 16, 32};
  const uint8_t ws[] = {1, 2, 4, 8, 16};
  const uint8_t hs[] = {0, 1, 2, 4};
  Region reg;
  reg.vstride = vs[r.below(g >= Generation::Xe2 ? 6 : 7)];
  reg.width = ws[r.below(5)];
  reg.hstride = hs[r.below(4)];
  return reg;
}

Operand random_source(Rng& r, const DeviceTraits& d, Type t, bool allow_indirect) {
  const Generation g = d.generation;
  Operand o = grf(static_cast<uint16_t>(r.below(128)), 0, t, random_region(r, g));
  const uint32_t limit = g >= Generation::Xe2 ? 64 : 32;
  o.subnr = static_cast<uint8_t>(r.below(limit));
  o.negate = r.coin();
  o.abs = r.coin();
  if (r.below(8) == 0) {
    o.file = RegFile::Arf;
    o.nr = static_cast<uint16_t>(r.below(256));
  }
  if (allow_indirect && r.below(6) == 0) {
    o.indirect = true;
    o.file = RegFile::Grf;
    o.nr = 0;
    o.subnr = static_cast<uint8_t>(r.below(16));
    o.addr_imm = static_cast<int16_t>(static_cast<int32_t>(r.below(1024)) - 512);
  }
  return o;
}

Operand random_immediate(Rng& r, const DeviceTraits& d, Type t) {
  const uint32_t size = type_size(t);
  uint64_t v = (uint64_t(r.next()) << 32) | r.next();
  if (size == 2) v &= 0xFFFF;
  else if (size <= 4) v &= 0xFFFFFFFFu;
  (void)d;
  return immediate(t, v);
}

Instruction random_instruction(Rng& r, const DeviceTraits& d) {
  const Generation g = d.generation;
  Instruction i;
  // A mnemonic the generation has and the native encoder handles.
  for (;;) {
    const Mnemonic m = static_cast<Mnemonic>(r.below(kMnemonicCount));
    if (!opcode_of(g, m).has_value() || is_send(m)) continue;
    const Format f = format_of(m);
    if ((f == Format::BranchOneSource || f == Format::BranchTwoSources)) {
      if (m != Mnemonic::If && m != Mnemonic::Else && m != Mnemonic::Endif && m != Mnemonic::While && m != Mnemonic::Break &&
          m != Mnemonic::Continue && m != Mnemonic::Halt && m != Mnemonic::Goto && m != Mnemonic::Join && m != Mnemonic::Jmpi &&
          m != Mnemonic::Iff && m != Mnemonic::Do && m != Mnemonic::Call && m != Mnemonic::Calla && m != Mnemonic::Ret &&
          m != Mnemonic::Brd && m != Mnemonic::Brc)
        continue;
    }
    i.op = m;
    break;
  }
  const uint8_t sizes[] = {1, 2, 4, 8, 16, 32};
  i.exec_size = sizes[r.below(6)];
  const bool xe = g >= Generation::Gen12;
  i.channel_offset = static_cast<uint8_t>(g >= Generation::Xe2 ? 8 * r.below(4) : 4 * r.below(8));
  if (g <= Generation::Gen6) {
    // Compression control instead of a channel offset (11.2.1).
    i.channel_offset = 0;
    i.compression = static_cast<uint8_t>(r.below(3));
    if (i.compression == 2) i.exec_size = 16;
  }
  i.no_mask = r.coin();
  i.pred_control = static_cast<uint8_t>(r.below(g >= Generation::Xe2 ? 4 : 14));
  i.pred_inv = r.coin();
  i.flag_nr = static_cast<uint8_t>(r.below(flag_register_count(g)));
  i.flag_subnr = static_cast<uint8_t>(r.below(2));
  i.debug = r.below(8) == 0;
  if (xe) {
    i.swsb = static_cast<uint16_t>(r.below(g >= Generation::Xe2 ? 1024 : 256));
    i.atomic = r.coin();
  } else {
    i.thread_control = static_cast<uint8_t>(r.below(g == Generation::Gen11 ? 4 : 3));
    i.no_dd_check = r.coin();
    i.no_dd_clear = r.coin();
  }
  const Format f = format_of(i.op);
  if (f == Format::BranchOneSource || f == Format::BranchTwoSources) {
    i.jip = static_cast<int32_t>(r.below(1u << 20)) * 8 - (1 << 22);
    if (properties_of(i.op) & kHasUip) i.uip = static_cast<int32_t>(r.below(1u << 20)) * 8;
    i.branch_control = (properties_of(i.op) & kBranchControl) && g >= Generation::Gen8 && r.coin();
    if (g <= Generation::Gen7_5) {
      i.jip = static_cast<int32_t>(r.below(1u << 16)) * 8 - (1 << 18);
      if (properties_of(i.op) & kHasUip) i.uip = static_cast<int32_t>(r.below(1u << 15)) * 8;
    }
    if (g < Generation::Gen12) i.dst = null_operand(Type::D);
    if (g <= Generation::Gen6) {
      // Jump counts: 16-byte units on Gen4/G45, 8-byte units on Gen5 and Gen6, 16 bits; Gen4/5 pop counts; no UIP but on Gen6 BREAK,
      // CONTINUE and HALT.
      const int32_t unit = g <= Generation::G45 ? 16 : 8;
      i.jip = (static_cast<int32_t>(r.below(1u << 16)) - 32768) * unit;
      i.branch_control = false;
      const bool gen6_jip_uip = g == Generation::Gen6 && (i.op == Mnemonic::Break || i.op == Mnemonic::Continue || i.op == Mnemonic::Halt);
      if (!gen6_jip_uip) i.uip = 0;
      if (g <= Generation::Gen5) i.pop_count = static_cast<uint8_t>(r.below(16));
      if (i.op == Mnemonic::Endif && g <= Generation::Gen5) i.jip = 0;
      if (i.op == Mnemonic::Do) i.jip = i.pop_count = 0;
    }
    if (i.op == Mnemonic::Jmpi) {
      i.uip = 0;
      i.pop_count = 0;
      i.branch_control = false;
      i.jip += 16;
      if (g >= Generation::Gen7 && r.coin()) {
        i.jip = 0;
        i.src[0] = grf(static_cast<uint16_t>(r.below(100)), static_cast<uint8_t>(4 * r.below(8)), Type::D, kScalarRegion);
      }
    }
    const Mnemonic op = i.op;
    if (op == Mnemonic::Call || op == Mnemonic::Calla || op == Mnemonic::Ret || op == Mnemonic::Brd || op == Mnemonic::Brc) {
      // CALL/CALLA: a return register and a target; RET: the return register; BRD/BRC: offsets or a register (W before Gen8).
      i.uip = 0;
      i.pop_count = 0;
      i.branch_control = false;
      i.dst = Operand{};
      i.src[0] = Operand{};
      if (op == Mnemonic::Call || op == Mnemonic::Calla)
        i.dst = grf_dst(static_cast<uint16_t>(r.below(100)), 0, r.coin() ? Type::D : Type::UD);
      if (op == Mnemonic::Calla) i.jip = static_cast<int32_t>(r.below(1u << 20)) * 8;
      if (op == Mnemonic::Ret) {
        i.jip = 0;
        i.src[0] = grf(static_cast<uint16_t>(r.below(100)), 0, Type::UD, kScalarRegion);
      } else if (op != Mnemonic::Calla && r.coin()) {
        i.jip = 0;
        const Type t = (op == Mnemonic::Brd || op == Mnemonic::Brc) && g < Generation::Gen8 ? Type::W : Type::D;
        i.src[0] = grf(static_cast<uint16_t>(r.below(100)), static_cast<uint8_t>(4 * r.below(8)), t, kScalarRegion);
      } else if (op == Mnemonic::Brc) {
        i.uip = static_cast<int32_t>(r.below(1u << 15)) * 8;
      }
    }
    return i;
  }
  if (f == Format::Nop || f == Format::Illegal) return i;
  i.saturate = r.coin();
  if (has_acc_wr_control(g) && g >= Generation::Gen6) i.acc_wr_control = r.coin();
  if (f == Format::ThreeSources || f == Format::Dpas) {
    const bool fl = r.coin();
    const Type dt = random_register_type(r, d, fl, false);
    i.dst = grf_dst(static_cast<uint16_t>(r.below(128)), static_cast<uint8_t>(4 * r.below(8)), dt, static_cast<uint8_t>(1 + r.below(2)));
    if (g >= Generation::Xe2) i.dst.subnr = static_cast<uint8_t>(2 * r.below(32));
    if (g <= Generation::Gen9) {
      i.align16 = true;
      i.pred_control = static_cast<uint8_t>(r.below(8));
      i.dst.hstride = 1;
      i.dst.writemask = static_cast<uint8_t>(r.below(16));
      const Optional<uint8_t> c = three_source_type_code(g, dt);
      if (!c.has_value()) i.dst.type = Type::F;
      if (g == Generation::Gen6 && r.below(4) == 0) {
        i.dst.file = RegFile::Mrf;
        i.dst.nr = static_cast<uint16_t>(r.below(16));
      }
    }
    for (uint32_t k = 0; k < 3; ++k) {
      Type t = random_register_type(r, d, type_is_float(i.dst.type), false);
      Operand o = grf(static_cast<uint16_t>(r.below(128)), static_cast<uint8_t>(r.below(32)), t,
                      Region{static_cast<uint8_t>(1u << r.below(4) & 0xF), 1, static_cast<uint8_t>(r.below(3))});
      o.region.vstride = (uint8_t[]){0, 1, 4, 8}[r.below(4)];
      if (g == Generation::Gen11 && o.region.vstride == 1) o.region.vstride = 2;
      if (g >= Generation::Xe2) o.subnr &= 0x3E;
      o.negate = r.coin();
      o.abs = r.coin();
      if (g <= Generation::Gen9) {
        o.type = k == 0 ? i.dst.type : (r.coin() ? Type::HF : i.src[0].type);
        if (o.type == Type::DF || i.dst.type == Type::DF) o.type = k == 0 ? o.type : i.src[0].type;
        if (g == Generation::Gen6) o.type = Type::F;
        o.subnr &= g <= Generation::Gen8 ? 0x1C : 0x1E;
        o.swizzle = static_cast<uint8_t>(r.below(256));
        o.replicate = r.coin();
      }
      if (g >= Generation::Xe3P && k == 1) o.region = r.coin() ? kScalarRegion : Region{1, 1, 0};
      if ((k == 0 || k == 2) && g >= Generation::Gen11 && f != Format::Dpas && r.below(4) == 0) {
        const Type it = type_is_float(i.dst.type) ? Type::HF : (r.coin() ? Type::W : Type::UW);
        o = immediate(it, r.below(0x10000));
      }
      i.src[k] = o;
    }
    i.cond_modifier = static_cast<uint8_t>((uint8_t[]){0, 1, 2, 3, 4, 5, 6, 8, 9}[r.below(9)]);
    if (i.op == Mnemonic::Bfn) {
      i.bfn_function = static_cast<uint8_t>(r.below(256));
      i.cond_modifier = static_cast<uint8_t>(r.below(4));
      for (Operand& o : i.src) o.negate = o.abs = false;
    }
    if (f == Format::Dpas) {
      i.dpas_repeat = static_cast<uint8_t>(1 + r.below(8));
      i.dpas_depth = static_cast<uint8_t>(2u << r.below(4));
      i.dpas_src1_subbyte = static_cast<uint8_t>(r.below(4));
      i.dpas_src2_subbyte = static_cast<uint8_t>(r.below(4));
      i.cond_modifier = 0;
      for (Operand& o : i.src) o.negate = o.abs = false;
    }
    return i;
  }
  // One or two sources.
  const bool fl = r.coin();
  const Type dt = random_register_type(r, d, fl, true);
  i.dst = grf_dst(static_cast<uint16_t>(r.below(128)), static_cast<uint8_t>(r.below(g >= Generation::Xe2 ? 64 : 32)), dt,
                  static_cast<uint8_t>(1u << r.below(3)));
  if (r.below(6) == 0) {
    i.dst.indirect = true;
    i.dst.nr = 0;
    i.dst.subnr = static_cast<uint8_t>(r.below(g <= Generation::Gen7_5 ? 8 : 16));
    i.dst.addr_imm = static_cast<int16_t>(static_cast<int32_t>(r.below(1024)) - 512);
  } else if (g <= Generation::Gen6 && r.below(6) == 0) {
    i.dst.file = RegFile::Mrf;
    i.dst.nr = static_cast<uint16_t>(r.below(16) | (g <= Generation::Gen5 && r.coin() ? 0x80 : 0));
  }
  i.cond_modifier = static_cast<uint8_t>((uint8_t[]){0, 1, 2, 3, 4, 5, 6, 8, 9}[r.below(9)]);
  const Type t0 = g >= Generation::Xe3P && f == Format::TwoSources ? random_register_type(r, d, type_is_float(dt), false)
                                                                     : random_register_type(r, d, fl, true);
  i.src[0] = random_source(r, d, t0, true);
  if (f == Format::OneSource && r.below(4) == 0) {
    const Type imm_types[] = {Type::UD, Type::D, Type::UW, Type::W, Type::F, Type::HF, Type::V, Type::UV, Type::VF, Type::UQ, Type::Q, Type::DF};
    const Type it = imm_types[r.below(sizeof(imm_types) / sizeof(imm_types[0]))];
    i.src[0] = random_immediate(r, d, it);
    if (type_size(it) == 8) i.cond_modifier = 0;
  }
  if (f == Format::TwoSources) {
    i.src[1] = random_source(r, d, random_register_type(r, d, fl, true), true);
    if (g >= Generation::Xe2) {
      i.src[1].subnr &= 0x3E;
      if (i.src[1].indirect) i.src[1].addr_imm = static_cast<int16_t>(i.src[1].addr_imm & ~1);
    }
    if (g >= Generation::Xe3P) i.src[1].region = r.coin() ? kScalarRegion : Region{1, 1, 0};
    if (r.below(4) == 0) {
      const Type imm_types[] = {Type::UD, Type::D, Type::UW, Type::W, Type::F, Type::HF, Type::V, Type::UV, Type::VF};
      i.src[1] = random_immediate(r, d, imm_types[r.below(sizeof(imm_types) / sizeof(imm_types[0]))]);
    }
  }
  // Align16 one- and two-source forms (Gen4 to Gen9).
  if (g <= Generation::Gen9 && r.below(4) == 0) {
    i.align16 = true;
    i.pred_control = static_cast<uint8_t>(r.below(8));
    if (!i.dst.indirect || g <= Generation::Gen7_5) {
      i.dst.indirect = false;
      i.dst.subnr = static_cast<uint8_t>(16 * r.below(2));
      if (i.dst.file != RegFile::Mrf) i.dst.nr = static_cast<uint16_t>(r.below(128));
    } else {
      i.dst.addr_imm = static_cast<int16_t>(i.dst.addr_imm & ~15);
    }
    i.dst.hstride = 1;
    i.dst.writemask = static_cast<uint8_t>(r.below(16));
    for (uint32_t k = 0; k < 2; ++k) {
      Operand& o = i.src[k];
      if (o.file == RegFile::Immediate) continue;
      if (!o.indirect || g <= Generation::Gen7_5) {
        o.indirect = false;
        o.subnr = static_cast<uint8_t>(16 * r.below(2));
        o.nr = static_cast<uint16_t>(r.below(128));
      } else {
        o.addr_imm = static_cast<int16_t>(o.addr_imm & ~15);
      }
      o.region = Region{static_cast<uint8_t>((uint8_t[]){0, 4, 2}[r.below(3)]), 1, 0};
      o.swizzle = static_cast<uint8_t>(r.below(256));
    }
  }
  if (g <= Generation::Gen7_5)
    for (uint32_t k = 0; k < 2; ++k)
      if (i.src[k].indirect) i.src[k].subnr &= 7;   // three address-subregister bits before Gen8
  if (i.op == Mnemonic::Math) {
    i.math_function = static_cast<uint8_t>(1 + r.below(15));
    i.cond_modifier = 0;
  }
  if (i.op == Mnemonic::Sync) {
    i.sync_function = static_cast<uint8_t>(r.below(16));
    i.cond_modifier = 0;
  }
  return i;
}

void test_round_trips() {
  for (Generation g : kNative) {
    const DeviceTraits d = full_device(g);
    Rng r{0x9E3779B97F4A7C15ull ^ static_cast<uint64_t>(g)};
    uint32_t encoded = 0, formats[9] = {};
    for (uint32_t n = 0; n < 40000; ++n) {
      const Instruction i = random_instruction(r, d);
      Word128 w;
      if (encode(d, i, w) != EncodeStatus::Ok) continue;
      ++encoded;
      ++formats[static_cast<uint32_t>(format_of(i.op))];
      CHECK(!w.compacted());
      Instruction back;
      const DecodeStatus ds = decode(d, w, back);
      CHECK(ds == DecodeStatus::Ok);
      if (ds != DecodeStatus::Ok) {
        printf("  %s %s: %s\n", generation_info(g).name, mnemonic_name(i.op), decode_status_name(ds));
        continue;
      }
      CHECK(back.op == i.op && back.exec_size == i.exec_size && back.pred_control == i.pred_control && back.swsb == i.swsb);
      Word128 again;
      const EncodeStatus es = encode(d, back, again);
      CHECK(es == EncodeStatus::Ok);
      CHECK(again == w);
      if (es != EncodeStatus::Ok || !(again == w)) {
        printf("  %s %s: re-encode %s %016llx%016llx -> %016llx%016llx\n", generation_info(g).name, mnemonic_name(i.op), encode_status_name(es),
               static_cast<unsigned long long>(w.qw[1]), static_cast<unsigned long long>(w.qw[0]), static_cast<unsigned long long>(again.qw[1]),
               static_cast<unsigned long long>(again.qw[0]));
      }
    }
    // Enough of every format got through for the round trip to mean something.
    CHECK(encoded > 2000);
    CHECK(formats[static_cast<uint32_t>(Format::OneSource)] > 100 && formats[static_cast<uint32_t>(Format::TwoSources)] > 100);
    if (has_three_source(g)) CHECK(formats[static_cast<uint32_t>(Format::ThreeSources)] > 20);
    CHECK(formats[static_cast<uint32_t>(Format::BranchTwoSources)] > 20 && formats[static_cast<uint32_t>(Format::BranchOneSource)] > 20);
    if (has_dpas(g)) CHECK(formats[static_cast<uint32_t>(Format::Dpas)] > 5);
  }
}

// --- Hostile words ------------------------------------------------------------------------------------------------------------------------

// Whatever the decoder accepts, encoding it again gives a word that decodes to the same instruction.
void check_stable(const DeviceTraits& d, const Word128& w) {
  Instruction a;
  if (decode(d, w, a) != DecodeStatus::Ok) return;
  Word128 again;
  if (encode(d, a, again) != EncodeStatus::Ok) return;
  Instruction b;
  CHECK(decode(d, again, b) == DecodeStatus::Ok);
  CHECK(a == b);
}

void test_hostile_words() {
  for (Generation g : kNative) {
    const DeviceTraits d = full_device(g);
    Rng r{0xD1B54A32D192ED03ull + static_cast<uint64_t>(g)};
    for (uint32_t n = 0; n < 20000; ++n) {
      Word128 w;
      w.qw[0] = (uint64_t(r.next()) << 32) | r.next();
      w.qw[1] = (uint64_t(r.next()) << 32) | r.next();
      check_stable(d, w);
    }
    // Bit flips of valid instructions.
    for (uint32_t n = 0; n < 300; ++n) {
      const Instruction i = random_instruction(r, d);
      Word128 w;
      if (encode(d, i, w) != EncodeStatus::Ok) continue;
      for (uint32_t bit = 0; bit < 128; ++bit) {
        Word128 f = w;
        f.qw[bit >> 6] ^= uint64_t(1) << (bit & 63);
        check_stable(d, f);
      }
    }
  }
  // The golden Gen9 words with every bit flipped.
  const DeviceTraits d9 = default_device_traits(Generation::Gen9);
  for (uint32_t k = 0; k < 4; ++k) {
    const Word128 w = Word128::from_dwords(kCopyKernel[4 * k], kCopyKernel[4 * k + 1], kCopyKernel[4 * k + 2], kCopyKernel[4 * k + 3]);
    for (uint32_t bit = 0; bit < 128; ++bit) {
      Word128 f = w;
      f.qw[bit >> 6] ^= uint64_t(1) << (bit & 63);
      check_stable(d9, f);
    }
  }
  // A compacted word and an all-zero word (ILLEGAL).
  Instruction i;
  Word128 c;
  c.qw[0] = 1u << 29;
  CHECK(decode(d9, c, i) == DecodeStatus::Compacted);
  CHECK(decode(d9, Word128{}, i) == DecodeStatus::Ok && i.op == Mnemonic::Illegal);
  CHECK(decode(default_device_traits(Generation::Gen6), Word128{}, i) == DecodeStatus::Ok && i.op == Mnemonic::Illegal);
}

}  // namespace

int main() {
  test_golden_gen9();
  test_positions_gen9();
  test_positions_gen11();
  test_positions_xe();
  test_positions_legacy();
  test_refusals();
  test_round_trips();
  test_hostile_words();
  if (g_failed) {
    printf("IntelEuEncodingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuEncodingTest: all passed\n");
  return 0;
}
