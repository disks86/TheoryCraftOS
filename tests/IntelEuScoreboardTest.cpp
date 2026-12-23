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

// Host test of the IntelEu software scoreboard field and pipe inference (docs/Hardware/Intel/ExecutionUnitIsa.md 11.9.1, 11.9.2; checklist
// items F1, F2):
//   - every row of the 11.9.1 tables encodes to the value the document gives, on the generations it names;
//   - every 8- and 10-bit field value either decodes and re-encodes to itself or is refused, for every instruction class;
//   - the refusals (pipes and tokens a generation lacks, SET on ordered instructions, waits on an Xe2 SEND, the SBID counter) hold;
//   - the nine pipe rules of 11.9.2 pick the pipe the document gives.
#include <initializer_list>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuScoreboard.hpp"

using namespace hardware::intel_eu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

const Generation kScoreboard[] = {Generation::Gen12, Generation::Gen12_5, Generation::Xe2, Generation::Xe3, Generation::Xe3P};
const SwsbClass kClasses[] = {SwsbClass::Ordered, SwsbClass::Unordered, SwsbClass::Send, SwsbClass::Dpas};

uint16_t enc(Generation g, const Swsb& s, SwsbClass c = SwsbClass::Ordered) {
  const Optional<uint16_t> v = encode_swsb(g, s, c);
  return v.has_value() ? v.value() : 0xFFFF;
}

Swsb combined(uint8_t d, Pipe p, uint8_t sbid, SbidMode m) { return Swsb{d, p, sbid, m, false}; }

void test_tables() {
  // Gen12.0: RegDist d alone, no pipe selectors.
  for (uint8_t d = 1; d <= 7; ++d) {
    CHECK(enc(Generation::Gen12, swsb_regdist(d, Pipe::None)) == d);
    CHECK(enc(Generation::Gen12, swsb_regdist(d, Pipe::Float)) == 0xFFFF);
    // Gen12.5: float 0x10, integer 0x18, long 0x50 (IGA), all 0x08; no plain distance.
    CHECK(enc(Generation::Gen12_5, swsb_regdist(d, Pipe::Float)) == 0x10 + d);
    CHECK(enc(Generation::Gen12_5, swsb_regdist(d, Pipe::Int)) == 0x18 + d);
    CHECK(enc(Generation::Gen12_5, swsb_regdist(d, Pipe::Long)) == 0x50 + d);
    CHECK(enc(Generation::Gen12_5, swsb_regdist(d, Pipe::All)) == 0x08 + d);
    CHECK(enc(Generation::Gen12_5, swsb_regdist(d, Pipe::None)) == 0xFFFF);
    CHECK(enc(Generation::Gen12_5, swsb_regdist(d, Pipe::Math)) == 0xFFFF);
    // Xe2 and later: float, integer, long, math, scalar (Xe3), all.
    for (Generation g : {Generation::Xe2, Generation::Xe3, Generation::Xe3P}) {
      CHECK(enc(g, swsb_regdist(d, Pipe::Float)) == 0x010 + d);
      CHECK(enc(g, swsb_regdist(d, Pipe::Int)) == 0x018 + d);
      CHECK(enc(g, swsb_regdist(d, Pipe::Long)) == 0x020 + d);
      CHECK(enc(g, swsb_regdist(d, Pipe::Math)) == 0x028 + d);
      CHECK(enc(g, swsb_regdist(d, Pipe::Scalar)) == (g >= Generation::Xe3 ? 0x030 + d : 0xFFFF));
      CHECK(enc(g, swsb_regdist(d, Pipe::All)) == 0x008 + d);
    }
  }
  CHECK(enc(Generation::Gen12, swsb_regdist(8, Pipe::None)) == 0xFFFF);
  // Tokens: 16 before Xe3, 32 from Xe3.
  for (uint8_t t = 0; t < 32; ++t) {
    for (Generation g : {Generation::Gen12, Generation::Gen12_5}) {
      CHECK(enc(g, swsb_token(SbidMode::Dst, t)) == (t < 16 ? 0x20 + t : 0xFFFF));
      CHECK(enc(g, swsb_token(SbidMode::Src, t)) == (t < 16 ? 0x30 + t : 0xFFFF));
      CHECK(enc(g, swsb_token(SbidMode::Set, t), SwsbClass::Send) == (t < 16 ? 0x40 + t : 0xFFFF));
      CHECK(enc(g, swsb_token(SbidMode::Set, t)) == 0xFFFF);   // SET only on an unordered instruction
    }
    for (Generation g : {Generation::Xe2, Generation::Xe3, Generation::Xe3P}) {
      const bool fits = t < sbid_count(g);
      CHECK(enc(g, swsb_token(SbidMode::Dst, t)) == (fits ? 0x080 + t : 0xFFFF));
      CHECK(enc(g, swsb_token(SbidMode::Src, t)) == (fits ? 0x0A0 + t : 0xFFFF));
      CHECK(enc(g, swsb_token(SbidMode::Set, t), SwsbClass::Dpas) == (fits ? 0x0C0 + t : 0xFFFF));
      // A SEND waits for tokens on a SYNC.nop before it, never in its own field (11.9.3 rule 6).
      CHECK(enc(g, swsb_token(SbidMode::Dst, t), SwsbClass::Send) == 0xFFFF);
      CHECK(enc(g, swsb_token(SbidMode::Src, t), SwsbClass::Send) == 0xFFFF);
      // Xe3P SBID counter: SEND only.
      CHECK(enc(g, swsb_token(SbidMode::Inc, t), SwsbClass::Send) == (g == Generation::Xe3P && fits ? 0x040 + t : 0xFFFF));
      CHECK(enc(g, swsb_token(SbidMode::Inc, t), SwsbClass::Unordered) == 0xFFFF);
    }
  }
  // Combined forms, Gen12 and Gen12.5: 0x80 + (d << 4) + sbid; SET on unordered, DST on ordered.
  CHECK(enc(Generation::Gen12_5, combined(3, Pipe::None, 5, SbidMode::Set), SwsbClass::Send) == 0xB5);
  CHECK(enc(Generation::Gen12_5, combined(3, Pipe::None, 5, SbidMode::Dst), SwsbClass::Ordered) == 0xB5);
  CHECK(enc(Generation::Gen12_5, combined(3, Pipe::None, 5, SbidMode::Dst), SwsbClass::Send) == 0xFFFF);
  CHECK(enc(Generation::Gen12_5, combined(3, Pipe::None, 5, SbidMode::Src), SwsbClass::Ordered) == 0xFFFF);
  CHECK(enc(Generation::Gen12, combined(7, Pipe::None, 15, SbidMode::Set), SwsbClass::Unordered) == 0xFF);
  // Xe2 and later: (mode << 8) + (d << 5) + sbid.
  const Generation x = Generation::Xe2;
  CHECK(enc(x, combined(2, Pipe::All, 9, SbidMode::Set), SwsbClass::Send) == 0x149);
  CHECK(enc(x, combined(2, Pipe::Float, 9, SbidMode::Set), SwsbClass::Send) == 0x249);
  CHECK(enc(x, combined(2, Pipe::Int, 9, SbidMode::Set), SwsbClass::Send) == 0x349);
  CHECK(enc(x, combined(2, Pipe::Long, 9, SbidMode::Set), SwsbClass::Send) == 0xFFFF);
  CHECK(enc(x, combined(1, Pipe::None, 4, SbidMode::Set), SwsbClass::Dpas) == 0x124);
  CHECK(enc(x, combined(1, Pipe::None, 4, SbidMode::Src), SwsbClass::Dpas) == 0x224);
  CHECK(enc(x, combined(1, Pipe::None, 4, SbidMode::Dst), SwsbClass::Dpas) == 0x324);
  CHECK(enc(x, combined(4, Pipe::None, 0, SbidMode::Dst)) == 0x180);
  CHECK(enc(x, combined(4, Pipe::None, 0, SbidMode::Src)) == 0x280);
  CHECK(enc(x, combined(4, Pipe::All, 0, SbidMode::Dst)) == 0x380);
  CHECK(enc(x, combined(4, Pipe::All, 0, SbidMode::Src)) == 0xFFFF);
  CHECK(enc(x, combined(4, Pipe::None, 0, SbidMode::Set), SwsbClass::Unordered) == 0xFFFF);
  // NoAccSBSet: Xe2 and later, the whole field.
  Swsb special;
  special.no_acc_sb_set = true;
  CHECK(enc(Generation::Xe2, special) == 0x0F0);
  CHECK(enc(Generation::Gen12_5, special) == 0xFFFF);
  special.regdist = 1;
  CHECK(enc(Generation::Xe2, special) == 0xFFFF);
  // Nothing before Gen12; an empty field everywhere.
  CHECK(enc(Generation::Gen11, swsb_regdist(1, Pipe::None)) == 0xFFFF);
  CHECK(enc(Generation::Gen9, Swsb{}) == 0);
  CHECK(!decode_swsb(Generation::Gen11, 1, SwsbClass::Ordered).has_value());
}

void test_exhaustive() {
  for (Generation g : kScoreboard) {
    const uint32_t values = g >= Generation::Xe2 ? 1024 : 256;
    for (SwsbClass c : kClasses) {
      uint32_t accepted = 0;
      for (uint32_t v = 0; v < values; ++v) {
        const Optional<Swsb> s = decode_swsb(g, static_cast<uint16_t>(v), c);
        if (!s.has_value()) continue;
        ++accepted;
        const Optional<uint16_t> again = encode_swsb(g, s.value(), c);
        CHECK(again.has_value() && again.value() == v);
      }
      // Lower bounds from the tables: RegDist forms, token forms, combined forms.
      CHECK(accepted > (g >= Generation::Xe2 ? 300u : 100u));
      CHECK(!decode_swsb(g, static_cast<uint16_t>(values), c).has_value());
    }
    // Every logical value the generation can express survives encode -> decode.
    for (SwsbClass c : kClasses)
      for (uint8_t d = 0; d <= 7; ++d)
        for (uint8_t p = 0; p < 7; ++p)
          for (uint8_t m = 0; m < 5; ++m)
            for (uint8_t t = 0; t < 32; ++t) {
              const Swsb s{d, static_cast<Pipe>(p), m == 0 ? uint8_t(0) : t, static_cast<SbidMode>(m), false};
              const Optional<uint16_t> v = encode_swsb(g, s, c);
              if (!v.has_value()) continue;
              const Optional<Swsb> back = decode_swsb(g, v.value(), c);
              CHECK(back.has_value() && back.value() == s);
            }
  }
  // Values the tables leave unused are refused.
  CHECK(!decode_swsb(Generation::Gen12, 0x11, SwsbClass::Ordered).has_value());     // a pipe selector on Gen12.0
  CHECK(!decode_swsb(Generation::Gen12_5, 0x08, SwsbClass::Ordered).has_value());   // distance 0
  CHECK(!decode_swsb(Generation::Gen12_5, 0x58, SwsbClass::Ordered).has_value());
  CHECK(!decode_swsb(Generation::Gen12_5, 0x80, SwsbClass::Ordered).has_value());   // combined with distance 0
  CHECK(!decode_swsb(Generation::Xe2, 0x038 + 1, SwsbClass::Ordered).has_value());
  CHECK(!decode_swsb(Generation::Xe2, 0x031, SwsbClass::Ordered).has_value());      // scalar pipe from Xe3
  CHECK(decode_swsb(Generation::Xe3, 0x031, SwsbClass::Ordered).has_value());
  CHECK(!decode_swsb(Generation::Xe2, 0x090, SwsbClass::Ordered).has_value());      // token 16 on Xe2
  CHECK(decode_swsb(Generation::Xe3, 0x090, SwsbClass::Ordered).has_value());
  CHECK(!decode_swsb(Generation::Xe2, 0x0E1, SwsbClass::Ordered).has_value());
  CHECK(!decode_swsb(Generation::Xe3, 0x041, SwsbClass::Send).has_value());         // SBID counter on Xe3P only
  CHECK(decode_swsb(Generation::Xe3P, 0x041, SwsbClass::Send).value() == swsb_token(SbidMode::Inc, 1));
  CHECK(decode_swsb(Generation::Gen12_5, 0x53, SwsbClass::Ordered).value() == swsb_regdist(3, Pipe::Long));
  CHECK(decode_swsb(Generation::Gen12_5, 0x23, SwsbClass::Ordered).value() == swsb_token(SbidMode::Dst, 3));
}

Instruction alu(Mnemonic op, Type dst, Type s0, Type s1 = Type::UD) {
  Instruction i;
  i.op = op;
  i.dst = grf_dst(10, 0, dst);
  i.src[0] = grf(11, 0, s0);
  i.src[1] = grf(12, 0, s1);
  return i;
}

void test_pipes() {
  const DeviceTraits g12 = default_device_traits(Generation::Gen12);
  DeviceTraits g125 = default_device_traits(Generation::Gen12_5);
  g125.float64_in_math_pipe = false;   // a data-centre part where DF is in the long pipe
  const DeviceTraits xe2 = default_device_traits(Generation::Xe2);
  const DeviceTraits xe3 = default_device_traits(Generation::Xe3);
  const DeviceTraits xe3p = default_device_traits(Generation::Xe3P);
  Instruction send;
  send.op = Mnemonic::Send;
  // Rule 1: unordered instructions have no pipe; Gen12.0 has one.
  CHECK(execution_pipe(g125, send) == Pipe::None && swsb_class(g125, send) == SwsbClass::Send);
  CHECK(execution_pipe(g12, alu(Mnemonic::Add, Type::F, Type::F, Type::F)) == Pipe::All);
  CHECK(execution_pipe(default_device_traits(Generation::Gen11), alu(Mnemonic::Add, Type::F, Type::F, Type::F)) == Pipe::None);
  // MATH: unordered before Xe2, the math pipe from Xe2 (rule 2).
  const Instruction math = alu(Mnemonic::Math, Type::F, Type::F, Type::F);
  CHECK(is_unordered(g125, math) && execution_pipe(g125, math) == Pipe::None && swsb_class(g125, math) == SwsbClass::Unordered);
  CHECK(!is_unordered(xe2, math) && execution_pipe(xe2, math) == Pipe::Math);
  Instruction dpas;
  dpas.op = Mnemonic::Dpas;
  CHECK(swsb_class(xe2, dpas) == SwsbClass::Dpas && execution_pipe(xe2, dpas) == Pipe::None);
  // Rule 3: MOV of an immediate into s0, execution size 1 (Xe3 and later).
  Instruction s0mov;
  s0mov.op = Mnemonic::Mov;
  s0mov.exec_size = 1;
  s0mov.dst = arf_reg(arf::kScalar, 0, Type::UQ);
  s0mov.src[0] = immediate(Type::UQ, 0x0105010A);
  CHECK(execution_pipe(xe3, s0mov) == Pipe::Scalar);
  CHECK(execution_pipe(xe2, s0mov) == Pipe::Int);   // before Xe3 there is no scalar pipe, and on Xe2 only DF goes long
  s0mov.exec_size = 8;
  CHECK(execution_pipe(xe3, s0mov) == Pipe::Int);
  // Rule 4: MOV with a register-indirect source.
  Instruction ind = alu(Mnemonic::Mov, Type::F, Type::F);
  ind.src[0].indirect = true;
  CHECK(execution_pipe(g125, ind) == Pipe::Int && execution_pipe(xe2, ind) == Pipe::Int);
  // Rule 5: Xe3P converting MOV into a float of 32 bits or less.
  const Instruction cvt = alu(Mnemonic::Mov, Type::F, Type::D);
  CHECK(execution_pipe(xe3p, cvt) == Pipe::Int && execution_pipe(xe3, cvt) == Pipe::Float);
  CHECK(execution_pipe(xe3p, alu(Mnemonic::Mov, Type::F, Type::F)) == Pipe::Float);
  CHECK(execution_pipe(xe3p, alu(Mnemonic::Srnd, Type::HF, Type::F, Type::F)) == Pipe::Int);
  // Rules 6 and 7: the long pipe.
  DeviceTraits xe2_df = xe2;
  xe2_df.float64_in_math_pipe = false;
  CHECK(execution_pipe(xe2_df, alu(Mnemonic::Add, Type::DF, Type::DF, Type::DF)) == Pipe::Long);
  CHECK(execution_pipe(xe2, alu(Mnemonic::Add, Type::Q, Type::Q, Type::Q)) == Pipe::Int);
  CHECK(execution_pipe(g125, alu(Mnemonic::Add, Type::Q, Type::Q, Type::Q)) == Pipe::Long);
  CHECK(execution_pipe(g125, alu(Mnemonic::Add, Type::F, Type::DF, Type::DF)) == Pipe::Long);
  CHECK(execution_pipe(g125, alu(Mnemonic::Mul, Type::D, Type::D, Type::UD)) == Pipe::Long);
  CHECK(execution_pipe(g125, alu(Mnemonic::Mul, Type::D, Type::D, Type::W)) == Pipe::Int);
  Instruction mad = alu(Mnemonic::Mad, Type::D, Type::D, Type::D);
  mad.src[2] = grf(13, 0, Type::UD);
  CHECK(execution_pipe(g125, mad) == Pipe::Long);
  CHECK(execution_pipe(xe2, mad) == Pipe::Int);
  // Rules 8 and 9.
  CHECK(execution_pipe(g125, alu(Mnemonic::Add, Type::HF, Type::HF, Type::HF)) == Pipe::Float);
  CHECK(execution_pipe(g125, alu(Mnemonic::Add, Type::UW, Type::F, Type::F)) == Pipe::Int);
  // 64-bit floats through the math pipe (Meteor Lake and later): unordered.
  const DeviceTraits mtl = default_device_traits(Generation::Gen12_5);
  CHECK(mtl.float64_in_math_pipe && is_unordered(mtl, alu(Mnemonic::Add, Type::DF, Type::DF, Type::DF)));
  // The Gen12.5 combined-form pipe from the sources.
  CHECK(combined_inferred_pipe(g125, alu(Mnemonic::Add, Type::F, Type::F, Type::F)) == Pipe::Float);
  CHECK(combined_inferred_pipe(g125, alu(Mnemonic::Add, Type::F, Type::F, Type::D)) == Pipe::Int);
  CHECK(combined_inferred_pipe(g125, alu(Mnemonic::Add, Type::F, Type::Q, Type::D)) == Pipe::Long);
  CHECK(combined_inferred_pipe(g125, send) == Pipe::None);
}

}  // namespace

int main() {
  test_tables();
  test_exhaustive();
  test_pipes();
  if (g_failed) {
    printf("IntelEuScoreboardTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuScoreboardTest: all passed\n");
  return 0;
}
