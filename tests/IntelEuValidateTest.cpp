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

// Host test of the IntelEu validator (docs/Hardware/Intel/ExecutionUnitIsa.md sections 6, 11.3, 11.4, 11.5, 11.10.1; checklist D1 to D5):
// for every rule an instruction that keeps it and one that breaks it, with the operand reported; the golden Gen9 kernel and ordinary code
// of every generation validate; random decoded words never upset the validator.
#include <initializer_list>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuValidate.hpp"

using namespace hardware::intel_eu;
using namespace hardware::intel_eu::enums;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

DeviceTraits dev(Generation g) {
  DeviceTraits d = default_device_traits(g);
  d.float64 = g >= Generation::Gen7 && g != Generation::Gen11;
  d.int64 = g >= Generation::Gen8;
  return d;
}

constexpr Validation ok{};
constexpr Validation bad(Violation v, Where w = Where::Instruction) { return Validation{v, w}; }

// Reports the violation when it is not the expected one.
bool expect(const DeviceTraits& d, const Instruction& i, Validation want, int line) {
  const Validation got = validate(d, i);
  if (got == want) return true;
  printf("  line %d: %s on %s: got \"%s\" at %u, want \"%s\" at %u\n", line, mnemonic_name(i.op), generation_info(d.generation).name,
         violation_name(got.violation), unsigned(got.where), violation_name(want.violation), unsigned(want.where));
  return false;
}
#define EXPECT(d, i, want) CHECK(expect(d, i, want, __LINE__))

Instruction two(Mnemonic op, Type t, uint8_t exec = 8) {
  Instruction i;
  i.op = op;
  i.exec_size = exec;
  i.dst = grf_dst(10, 0, t);
  i.src[0] = grf(20, 0, t);
  i.src[1] = grf(30, 0, t);
  return i;
}
Instruction one(Mnemonic op, Type dt, Type st, uint8_t exec = 8) {
  Instruction i;
  i.op = op;
  i.exec_size = exec;
  i.dst = grf_dst(10, 0, dt);
  i.src[0] = grf(20, 0, st);
  return i;
}
Instruction three(Mnemonic op, Type t, uint8_t exec = 8) {
  Instruction i;
  i.op = op;
  i.exec_size = exec;
  i.dst = grf_dst(10, 0, t);
  for (uint32_t k = 0; k < 3; ++k) i.src[k] = grf(static_cast<uint16_t>(20 + 2 * k), 0, t, Region{8, 1, 1});
  return i;
}
Instruction math(uint8_t f, Type t, uint8_t exec = 8) {
  Instruction i = two(Mnemonic::Math, t, exec);
  i.math_function = f;
  return i;
}
Instruction math1(uint8_t f, Type t, uint8_t exec = 8) {
  Instruction i = math(f, t, exec);
  i.src[1] = null_operand(t);
  return i;
}

// --- 6.1 ---------------------------------------------------------------------------------------------------------------------------------

void test_regions() {
  const DeviceTraits g9 = dev(Generation::Gen9);
  Instruction i = two(Mnemonic::Add, Type::F);
  EXPECT(g9, i, ok);
  i.src[0].region = Region{16, 16, 1};
  EXPECT(g9, i, bad(Violation::RegionWidthAboveExecSize, Where::Source0));
  i.src[0].region = Region{4, 8, 1};
  EXPECT(g9, i, bad(Violation::RegionVstrideNotWidthTimesHstride, Where::Source0));
  i.src[0].region = Region{1, 1, 1};
  EXPECT(g9, i, bad(Violation::RegionWidthOneNonzeroHstride, Where::Source0));
  i.src[0].region = Region{1, 1, 0};   // <1;1,0>: one element per row, rows one element apart
  EXPECT(g9, i, ok);
  i.src[0].region = Region{0, 4, 0};
  EXPECT(g9, i, bad(Violation::RegionZeroStridesWidth, Where::Source0));
  i.src[0].region = kScalarRegion;
  EXPECT(g9, i, ok);
  Instruction s = two(Mnemonic::Add, Type::F, 1);
  s.src[0].region = kScalarRegion;
  s.src[1].region = Region{1, 1, 0};
  EXPECT(g9, s, bad(Violation::RegionScalarNonzeroStride, Where::Source1));
  s.src[1].region = kScalarRegion;
  EXPECT(g9, s, ok);

  // Rule 6 counts registers of the device: eight floats two apart are one 64-byte row, which crosses a 32-byte register but fits a 64-byte one.
  i = two(Mnemonic::Add, Type::F);
  i.src[1].region = Region{16, 8, 2};
  EXPECT(g9, i, bad(Violation::RegionRowCrossesRegister, Where::Source1));
  EXPECT(dev(Generation::Xe2), i, ok);
  i.src[1].region = Region{8, 4, 2};   // two rows of 32 bytes
  EXPECT(g9, i, ok);
  // Two rows 64 bytes apart: three registers.
  i = two(Mnemonic::Add, Type::F, 16);
  i.src[0].region = Region{16, 8, 1};
  EXPECT(g9, i, bad(Violation::RegionSpansThreeRegisters, Where::Source0));
  i.src[0].region = Region{8, 8, 1};
  EXPECT(g9, i, ok);
  // A subregister offset moves the row over the boundary.
  i.exec_size = 8;
  i.src[0].subnr = 4;
  EXPECT(g9, i, bad(Violation::RegionRowCrossesRegister, Where::Source0));
  i.src[0].subnr = 0;
  // A SIMD16 double source is four registers on Gen9: the instruction must be split.
  Instruction df = two(Mnemonic::Add, Type::DF, 16);
  df.src[0].region = df.src[1].region = Region{4, 4, 1};
  EXPECT(g9, df, bad(Violation::RegionSpansThreeRegisters, Where::Source0));
  df.exec_size = 4;
  EXPECT(g9, df, ok);

  // Destinations.
  i = two(Mnemonic::Add, Type::F);
  i.dst.hstride = 0;
  EXPECT(g9, i, bad(Violation::DestinationZeroStride, Where::Destination));
  df = two(Mnemonic::Mov, Type::DF, 16);
  df.src[0].region = Region{8, 8, 1};
  df.src[0].type = Type::F;
  EXPECT(g9, df, bad(Violation::DestinationSpansThreeRegisters, Where::Destination));
  Instruction narrow = one(Mnemonic::Mov, Type::W, Type::D);
  EXPECT(g9, narrow, bad(Violation::DestinationStrideNotTypeRatio, Where::Destination));
  narrow.dst.hstride = 2;
  EXPECT(g9, narrow, ok);
  // Bytes: a byte operation executes in words; packed bytes only for a raw MOV.
  Instruction b = two(Mnemonic::Add, Type::B);
  b.src[0].region = b.src[1].region = Region{16, 8, 2};
  EXPECT(g9, b, bad(Violation::PackedByteDestination, Where::Destination));
  b.dst.hstride = 2;
  EXPECT(g9, b, ok);
  Instruction raw = one(Mnemonic::Mov, Type::UB, Type::UB);
  EXPECT(g9, raw, ok);
  raw.src[0].type = Type::B;
  EXPECT(g9, raw, bad(Violation::PackedByteDestination, Where::Destination));
  raw.src[0].type = Type::UB;
  raw.saturate = true;
  EXPECT(g9, raw, bad(Violation::PackedByteDestination, Where::Destination));
  // A scalar destination needs no stride relation.
  narrow = one(Mnemonic::Mov, Type::W, Type::D, 1);
  narrow.src[0].region = kScalarRegion;
  EXPECT(g9, narrow, ok);
  // Three-source Align1 operands (Gen11 and later): spans are counted along the horizontal or vertical stride.
  const DeviceTraits g12 = dev(Generation::Gen12);
  Instruction mad = three(Mnemonic::Mad, Type::F);
  EXPECT(g12, mad, ok);
  mad.src[1].region = Region{8, 1, 4};   // 8 floats 16 bytes apart: 128 bytes, four registers
  EXPECT(g12, mad, bad(Violation::RegionSpansThreeRegisters, Where::Source1));
}

// --- 6.2 ---------------------------------------------------------------------------------------------------------------------------------

void test_align16() {
  Instruction i = two(Mnemonic::Add, Type::F, 8);
  i.align16 = true;
  i.src[0].region = i.src[1].region = Region{4, 4, 1};
  EXPECT(dev(Generation::Gen8), i, ok);
  EXPECT(dev(Generation::Gen11), i, bad(Violation::Align16NotInGeneration));
  i.src[1].region.vstride = 8;
  EXPECT(dev(Generation::Gen8), i, bad(Violation::Align16VerticalStride, Where::Source1));
  i.src[1].region.vstride = 2;   // only for 64-bit types
  EXPECT(dev(Generation::Gen8), i, bad(Violation::Align16VerticalStride, Where::Source1));
  Instruction d = two(Mnemonic::Add, Type::DF, 4);
  d.align16 = true;
  d.src[0].region = Region{2, 2, 1};
  d.src[1].region = Region{0, 4, 1};
  EXPECT(dev(Generation::Gen8), d, ok);
  EXPECT(dev(Generation::Gen7_5), d, ok);
  EXPECT(dev(Generation::Gen7), d, bad(Violation::Align16VerticalStride, Where::Source0));
  i.src[1].region.vstride = 4;
  i.src[1].subnr = 8;
  EXPECT(dev(Generation::Gen8), i, bad(Violation::Align16Subregister, Where::Source1));
  i.src[1].subnr = 16;
  EXPECT(dev(Generation::Gen8), i, ok);
  i.dst.hstride = 2;
  EXPECT(dev(Generation::Gen8), i, bad(Violation::Align16DestinationStride, Where::Destination));
  i.dst.hstride = 1;
  i.dst.subnr = 4;
  EXPECT(dev(Generation::Gen8), i, bad(Violation::Align16Subregister, Where::Destination));
  // Three-source Align16 (Gen6 to Gen9): subregisters in doublewords (Gen8: words).
  Instruction mad = three(Mnemonic::Mad, Type::F);
  mad.align16 = true;
  mad.src[2].subnr = 2;
  EXPECT(dev(Generation::Gen7), mad, bad(Violation::Align16Subregister, Where::Source2));
  EXPECT(dev(Generation::Gen8), mad, ok);
  mad.src[2].subnr = 4;
  EXPECT(dev(Generation::Gen7), mad, ok);
}

// --- 6.3 ---------------------------------------------------------------------------------------------------------------------------------

void test_indirect() {
  const DeviceTraits g9 = dev(Generation::Gen9);
  Instruction mov = one(Mnemonic::Mov, Type::UD, Type::UD);
  mov.dst.indirect = true;
  mov.dst.addr_imm = 64;
  EXPECT(g9, mov, ok);
  Instruction add = two(Mnemonic::Add, Type::UD);
  add.dst.indirect = true;
  EXPECT(g9, add, bad(Violation::IndirectNotAllowed, Where::Destination));
  add.dst.indirect = false;
  add.src[0].indirect = true;
  add.src[0].addr_imm = 511;
  EXPECT(g9, add, ok);
  add.src[0].addr_imm = 512;
  EXPECT(g9, add, bad(Violation::IndirectOffsetRange, Where::Source0));
  EXPECT(dev(Generation::Xe2), add, ok);   // 11 bits from Xe2
  add.src[0].addr_imm = -1025;
  EXPECT(dev(Generation::Xe2), add, bad(Violation::IndirectOffsetRange, Where::Source0));
  add.src[0].addr_imm = 0;
  add.src[0].region = Region{kVxH, 1, 0};
  EXPECT(g9, add, ok);
  add.src[0].region = Region{kVxH, 2, 0};
  EXPECT(g9, add, bad(Violation::IndirectVxHWidth, Where::Source0));
  add.src[0].indirect = false;
  add.src[0].region = Region{kVxH, 1, 0};
  EXPECT(g9, add, bad(Violation::IndirectVxHWidth, Where::Source0));
  Instruction mad = three(Mnemonic::Mad, Type::F);
  mad.src[1].indirect = true;
  EXPECT(dev(Generation::Gen12), mad, bad(Violation::IndirectNotAllowed, Where::Source1));
  // Not in mixed float mode.
  Instruction mixed = two(Mnemonic::Add, Type::F);
  mixed.src[1].type = Type::HF;
  mixed.src[1].region = Region{16, 8, 2};
  EXPECT(g9, mixed, ok);
  mixed.src[0].indirect = true;
  EXPECT(g9, mixed, bad(Violation::IndirectNotAllowed, Where::Source0));
}

// --- 6.4 and 6.5 -------------------------------------------------------------------------------------------------------------------------

void test_modifiers_and_conditions() {
  const DeviceTraits g9 = dev(Generation::Gen9);
  Instruction add = two(Mnemonic::Add, Type::D);
  add.src[1] = immediate(Type::D, 5);
  EXPECT(g9, add, ok);
  add.src[1].negate = true;
  EXPECT(g9, add, bad(Violation::ModifierOnImmediate, Where::Source1));
  Instruction land = two(Mnemonic::And, Type::UD);
  land.src[0].negate = true;   // bitwise NOT on Gen8 and later
  EXPECT(g9, land, ok);
  land.src[0].abs = true;
  EXPECT(g9, land, bad(Violation::AbsOnLogic, Where::Source0));
  EXPECT(dev(Generation::Gen7), land, ok);
  land.src[0] = arf_reg(arf::kAcc0, 0, Type::UD, Region{8, 8, 1});
  land.src[0].negate = true;
  EXPECT(g9, land, bad(Violation::ModifierOnLogicAccumulator, Where::Source0));
  Instruction bfn = three(Mnemonic::Bfn, Type::UD);
  bfn.src[2].negate = true;
  EXPECT(dev(Generation::Gen12_5), bfn, bad(Violation::ModifierNotAllowed, Where::Source2));
  bfn.src[2].negate = false;
  bfn.cond_modifier = 3;
  EXPECT(dev(Generation::Gen12_5), bfn, ok);
  bfn.cond_modifier = 4;
  EXPECT(dev(Generation::Gen12_5), bfn, bad(Violation::BfnCondition));
  Instruction div = math(kMathIntDivQuotient, Type::D);
  EXPECT(g9, div, ok);
  div.src[0].abs = true;
  EXPECT(g9, div, bad(Violation::ModifierNotAllowed, Where::Source0));
  Instruction inv = math1(kMathInv, Type::F);
  inv.src[0].negate = true;
  EXPECT(g9, inv, ok);
  EXPECT(dev(Generation::Gen6), inv, bad(Violation::ModifierNotAllowed, Where::Source0));

  Instruction cmp = two(Mnemonic::Cmp, Type::F);
  cmp.dst = null_operand(Type::F);
  EXPECT(g9, cmp, bad(Violation::ConditionRequired));
  cmp.cond_modifier = kConditionLt;
  EXPECT(g9, cmp, ok);
  Instruction m = math1(kMathSqrt, Type::F);
  m.cond_modifier = kConditionZe;
  EXPECT(g9, m, bad(Violation::ConditionNotAllowed));
  Instruction sel = two(Mnemonic::Sel, Type::F);
  sel.cond_modifier = kConditionGe;
  EXPECT(g9, sel, ok);
  EXPECT(dev(Generation::Gen5), sel, bad(Violation::ConditionNotAllowed));
  sel.pred_control = kPredicateNormal;
  EXPECT(g9, sel, bad(Violation::ConditionWithPredicate));
  sel.cond_modifier = 0;
  EXPECT(g9, sel, ok);
  Instruction lor = two(Mnemonic::Or, Type::UD);
  lor.cond_modifier = kConditionNz;
  EXPECT(g9, lor, ok);
  lor.cond_modifier = kConditionOv;
  EXPECT(g9, lor, bad(Violation::LogicOverflowUnordered));
  lor.cond_modifier = kConditionUn;
  EXPECT(g9, lor, bad(Violation::LogicOverflowUnordered));
  // The round-increment condition exists on Gen4 and Gen5 only.
  Instruction rnd = one(Mnemonic::Rndz, Type::F, Type::F);
  rnd.cond_modifier = 7;
  EXPECT(dev(Generation::Gen5), rnd, ok);
  EXPECT(dev(Generation::Gen6), rnd, bad(Violation::ConditionNotAllowed));
  // Gen12 and later: no condition with a 64-bit immediate.
  Instruction mq = one(Mnemonic::Mov, Type::Q, Type::Q, 1);
  mq.src[0] = immediate(Type::Q, 0x123456789ull);
  mq.dst.hstride = 1;
  EXPECT(dev(Generation::Gen12_5), mq, ok);
  mq.cond_modifier = kConditionNz;
  EXPECT(dev(Generation::Gen12_5), mq, bad(Violation::ConditionWith64BitImmediate, Where::Source0));
  EXPECT(dev(Generation::Gen9), mq, ok);
  // Predicate codes per mode and generation.
  Instruction p = two(Mnemonic::Add, Type::F);
  p.pred_control = kPredicateAny16h;
  EXPECT(g9, p, ok);
  EXPECT(dev(Generation::Xe2), p, bad(Violation::PredicateCode));
  p.pred_control = kPredicateXe2Any;
  EXPECT(dev(Generation::Xe2), p, ok);
  Instruction p16 = two(Mnemonic::Add, Type::F, 8);
  p16.align16 = true;
  p16.src[0].region = p16.src[1].region = Region{4, 4, 1};
  p16.pred_control = kPredicateAny8h;
  EXPECT(g9, p16, bad(Violation::PredicateCode));
  // CSEL: a condition is required and a predicate is refused.
  Instruction csel = three(Mnemonic::Csel, Type::F);
  EXPECT(dev(Generation::Gen12), csel, bad(Violation::ConditionRequired));
  csel.cond_modifier = kConditionLt;
  EXPECT(dev(Generation::Gen12), csel, ok);
  csel.pred_control = kPredicateNormal;
  EXPECT(dev(Generation::Gen12), csel, bad(Violation::PredicateNotAllowed));
  // Branches and SEND take no condition (Gen6 IF has its embedded comparison).
  Instruction br;
  br.op = Mnemonic::If;
  br.cond_modifier = kConditionLt;
  EXPECT(dev(Generation::Gen6), br, ok);
  EXPECT(dev(Generation::Gen7), br, bad(Violation::ConditionNotAllowed));
}

// --- 6.6 ---------------------------------------------------------------------------------------------------------------------------------

void test_accumulator() {
  const DeviceTraits g9 = dev(Generation::Gen9);
  Instruction add = two(Mnemonic::Add, Type::F);
  add.acc_wr_control = true;
  EXPECT(dev(Generation::Gen12_5), add, ok);
  EXPECT(dev(Generation::Xe2), add, bad(Violation::AccWrControlNotInGeneration));
  add.acc_wr_control = false;
  add.src[0] = arf_reg(arf::kAcc0, 0, Type::F, Region{8, 8, 1});
  EXPECT(g9, add, ok);
  add.src[0] = grf(20, 0, Type::F);
  add.src[1] = arf_reg(arf::kAcc0, 0, Type::F, Region{8, 8, 1});
  EXPECT(g9, add, bad(Violation::AccumulatorPosition, Where::Source1));
  Instruction mul = two(Mnemonic::Mul, Type::D);
  mul.src[0] = arf_reg(arf::kAcc0, 0, Type::D, Region{8, 8, 1});
  EXPECT(g9, mul, bad(Violation::AccumulatorSourceNotAllowed, Where::Source0));
  Instruction a16 = two(Mnemonic::Add, Type::F);
  a16.align16 = true;
  a16.src[1].region = Region{4, 4, 1};
  a16.src[0] = arf_reg(arf::kAcc0, 0, Type::F, Region{4, 4, 1});
  EXPECT(dev(Generation::Gen8), a16, bad(Violation::AccumulatorPosition, Where::Source0));
  Instruction inv = math1(kMathInv, Type::F);
  inv.src[0] = arf_reg(arf::kAcc0, 0, Type::F, Region{8, 8, 1});
  EXPECT(g9, inv, bad(Violation::AccumulatorSourceNotAllowed, Where::Source0));
  Instruction invm = math(kMathInvm, Type::DF, 4);
  invm.src[0].region = invm.src[1].region = Region{4, 4, 1};
  invm.src[1] = arf_reg(arf::kAcc0 + 2, 0, Type::DF, Region{4, 4, 1});
  EXPECT(g9, invm, ok);
  EXPECT(dev(Generation::Xe2), invm, bad(Violation::AccumulatorSourceNotAllowed, Where::Source1));

  // MACH needs the MUL that wrote acc0 right before it; on Gen7 and later that MUL views source 1 as UW with stride 2.
  Instruction m1 = two(Mnemonic::Mul, Type::D);
  m1.dst = arf_reg(arf::kAcc0, 0, Type::D);
  m1.dst.hstride = 1;
  m1.src[1].type = Type::UW;
  m1.src[1].region = Region{16, 8, 2};
  Instruction mach = two(Mnemonic::Mach, Type::D);
  const Instruction good[2] = {m1, mach};
  CHECK(validate_program(g9, ArrayView<const Instruction>(good, 2)).ok());
  Instruction m1d = m1;
  m1d.src[1].type = Type::D;
  m1d.src[1].region = Region{8, 8, 1};
  const Instruction dword[2] = {m1d, mach};
  const ProgramValidation pd = validate_program(g9, ArrayView<const Instruction>(dword, 2));
  CHECK(pd.result == bad(Violation::MulForMachSource1, Where::Source1) && pd.index == 0);
  CHECK(validate_program(dev(Generation::Gen6), ArrayView<const Instruction>(dword, 2)).ok());
  const Instruction alone[2] = {two(Mnemonic::Add, Type::D), mach};
  const ProgramValidation pa = validate_program(g9, ArrayView<const Instruction>(alone, 2));
  CHECK(pa.result == bad(Violation::MachWithoutAccumulatorMul) && pa.index == 1);
  CHECK(!validate_program(g9, ArrayView<const Instruction>(&mach, 1)).ok());
  // acc_wr_control on the MUL serves too.
  Instruction m2 = m1;
  m2.dst = grf_dst(40, 0, Type::D);
  m2.acc_wr_control = true;
  const Instruction awc[2] = {m2, mach};
  CHECK(validate_program(g9, ArrayView<const Instruction>(awc, 2)).ok());
}

// --- 6.7 ---------------------------------------------------------------------------------------------------------------------------------

void test_mixed_sizes() {
  DeviceTraits chv = dev(Generation::Gen8);
  chv.restricted_64bit = true;
  Instruction df = two(Mnemonic::Add, Type::DF, 4);
  df.src[0].region = df.src[1].region = Region{4, 4, 1};
  EXPECT(chv, df, ok);
  EXPECT(dev(Generation::Gen8), df, ok);
  Instruction t = df;
  t.no_dd_check = true;
  EXPECT(chv, t, bad(Violation::Restricted64Bit));
  t = df;
  t.exec_size = 2;
  t.src[0].region = t.src[1].region = Region{2, 2, 1};
  t.src[1].subnr = 8;
  EXPECT(chv, t, bad(Violation::Restricted64Bit, Where::Source1));
  EXPECT(dev(Generation::Gen8), t, ok);
  t = df;
  t.src[0] = arf_reg(arf::kAcc0, 0, Type::DF, Region{4, 4, 1});
  EXPECT(chv, t, bad(Violation::Restricted64Bit, Where::Source0));
  t = df;
  t.src[1].region = Region{0, 1, 0};   // a scalar source is exempt
  EXPECT(chv, t, ok);
  t.src[1].region = Region{4, 2, 1};   // two rows of two, a gap between them
  EXPECT(chv, t, bad(Violation::Restricted64Bit, Where::Source1));
  EXPECT(dev(Generation::Gen8), t, ok);
  Instruction cvt = one(Mnemonic::Mov, Type::DF, Type::F, 4);
  cvt.src[0].region = Region{8, 4, 2};   // the float source strides with the double destination
  EXPECT(chv, cvt, ok);
  cvt.src[0].region = Region{4, 4, 1};
  EXPECT(chv, cvt, bad(Violation::Restricted64Bit, Where::Source0));
  Instruction dm = two(Mnemonic::Mul, Type::D);
  dm.no_dd_clear = true;
  EXPECT(chv, dm, bad(Violation::Restricted64Bit));
  EXPECT(dev(Generation::Gen8), dm, ok);

  dm = two(Mnemonic::Mul, Type::D);
  dm.saturate = true;
  EXPECT(dev(Generation::Gen9), dm, bad(Violation::DwordMulSaturateOrCondition));
  dm.saturate = false;
  dm.cond_modifier = kConditionNz;
  EXPECT(dev(Generation::Gen9), dm, bad(Violation::DwordMulSaturateOrCondition));
  Instruction wm = two(Mnemonic::Mul, Type::W);
  wm.dst.hstride = 1;
  wm.saturate = true;
  EXPECT(dev(Generation::Gen9), wm, ok);

  // Mixed float (Gen8 to Gen12.5).
  const DeviceTraits g9 = dev(Generation::Gen9);
  Instruction mf = two(Mnemonic::Add, Type::F, 16);
  mf.src[1].type = Type::HF;
  mf.src[1].region = Region{16, 8, 2};
  mf.src[0].region = Region{8, 8, 1};
  EXPECT(g9, mf, bad(Violation::MixedFloatExecSize));
  mf.exec_size = 8;
  EXPECT(g9, mf, ok);
  Instruction hf = two(Mnemonic::Add, Type::HF, 8);
  hf.src[0].type = Type::F;
  EXPECT(g9, hf, ok);
  hf.dst.subnr = 8;
  EXPECT(g9, hf, bad(Violation::MixedFloatHalfAlignment, Where::Destination));
  hf.dst.subnr = 0;
  hf.exec_size = 16;
  hf.src[0].region = Region{8, 8, 1};
  hf.src[1].region = Region{16, 16, 1};
  EXPECT(g9, hf, bad(Violation::MixedFloatExecSize));
  hf.dst.hstride = 2;   // a strided half-float destination may be SIMD16
  EXPECT(g9, hf, ok);

  // Integer and half-float conversions.
  Instruction c = one(Mnemonic::Mov, Type::HF, Type::W);
  EXPECT(g9, c, bad(Violation::IntegerHalfConversion, Where::Destination));
  c.dst.hstride = 2;
  EXPECT(g9, c, ok);
  c.dst.subnr = 2;
  EXPECT(g9, c, bad(Violation::IntegerHalfConversion, Where::Destination));
  Instruction c2 = one(Mnemonic::Mov, Type::W, Type::HF);
  EXPECT(g9, c2, bad(Violation::IntegerHalfConversion, Where::Destination));
  c2.dst.hstride = 2;
  EXPECT(g9, c2, ok);

  // Gen12 and later: byte source 1 only as a scalar.
  Instruction bs = two(Mnemonic::Add, Type::W);
  bs.src[1].type = Type::B;
  bs.src[1].region = Region{16, 8, 2};
  EXPECT(dev(Generation::Gen11), bs, ok);
  EXPECT(dev(Generation::Gen12), bs, bad(Violation::ByteRegionSource, Where::Source1));
  bs.src[1].region = kScalarRegion;
  EXPECT(dev(Generation::Gen12), bs, ok);
  Instruction m3 = three(Mnemonic::Mad, Type::W);
  m3.src[2].type = Type::UB;
  m3.src[2].region = Region{0, 1, 2};
  EXPECT(dev(Generation::Gen12), m3, bad(Violation::ByteRegionSource, Where::Source2));

  // Xe3P: source 1 advances with the destination's byte stride.
  const DeviceTraits x = dev(Generation::Xe3P);
  Instruction xa = two(Mnemonic::Add, Type::D, 16);
  xa.src[0].region = xa.src[1].region = Region{1, 1, 0};
  EXPECT(x, xa, ok);
  xa.src[1].type = Type::W;
  EXPECT(x, xa, bad(Violation::Xe3pSource1Stride, Where::Source1));
  xa.src[1].region = kScalarRegion;
  EXPECT(x, xa, ok);
}

// --- 6.8 ---------------------------------------------------------------------------------------------------------------------------------

Instruction gather_send(const DeviceTraits& d, uint8_t k, uint8_t mlen) {
  SendRequest r;
  r.sfid = static_cast<uint8_t>(enums::kSfidUgm);
  r.desc = Descriptor{mlen, 1, false, 0};
  r.payload.src0 = grf(10, 0, Type::UD);
  r.response = grf_dst(40, 0, Type::UW);
  r.exec_size = 16;
  const Optional<Instruction> s = build_send(d, r);
  CHECK(s.has_value());
  Instruction i = s.has_value() ? s.value() : Instruction{};
  i.src[0] = arf_reg(arf::kScalar, k, Type::UD, kScalarRegion);
  return i;
}

void test_scalar_register() {
  const DeviceTraits x3 = dev(Generation::Xe3);
  Instruction mov = one(Mnemonic::Mov, Type::UQ, Type::UQ, 1);
  mov.dst = arf_reg(arf::kScalar, 0, Type::UQ);
  mov.dst.hstride = 1;
  mov.src[0] = immediate(Type::UQ, 0x000000000105010Aull);
  EXPECT(x3, mov, ok);
  Instruction t = mov;
  t.exec_size = 2;
  EXPECT(x3, t, bad(Violation::ScalarDestination, Where::Destination));
  t = mov;
  t.cond_modifier = kConditionNz;
  t.src[0] = immediate(Type::UD, 7);
  t.dst.type = Type::UD;
  EXPECT(x3, t, bad(Violation::ScalarDestination, Where::Destination));
  // From a register: within one half of s0.
  t = one(Mnemonic::Mov, Type::UD, Type::UD, 8);
  t.dst = arf_reg(arf::kScalar, 0, Type::UD);
  t.dst.hstride = 1;
  EXPECT(x3, t, ok);
  t.dst.subnr = 4;
  EXPECT(x3, t, bad(Violation::ScalarDestination, Where::Destination));
  t.dst.subnr = 32;
  EXPECT(x3, t, ok);
  t.dst.type = t.src[0].type = Type::UB;
  t.dst.subnr = 0;
  EXPECT(x3, t, bad(Violation::ScalarDestination, Where::Destination));
  Instruction add = two(Mnemonic::Add, Type::UD);
  add.dst = arf_reg(arf::kScalar, 0, Type::UD);
  add.dst.hstride = 1;
  EXPECT(x3, add, bad(Violation::ScalarDestination, Where::Destination));
  // Reads: source 0 of MOV with a scalar region and the destination's type.
  Instruction rd = one(Mnemonic::Mov, Type::UD, Type::UD, 1);
  rd.src[0] = arf_reg(arf::kScalar, 4, Type::UD, kScalarRegion);
  EXPECT(x3, rd, ok);
  rd.src[0].type = Type::D;
  EXPECT(x3, rd, bad(Violation::ScalarSource, Where::Source0));
  Instruction ra = two(Mnemonic::Add, Type::UD, 1);
  ra.src[0].region = kScalarRegion;
  ra.src[1] = arf_reg(arf::kScalar, 0, Type::UD, kScalarRegion);
  EXPECT(x3, ra, bad(Violation::ScalarSource, Where::Source1));
  Instruction both = rd;
  both.src[0].type = Type::UD;
  both.dst = arf_reg(arf::kScalar, 8, Type::UD);
  both.dst.hstride = 1;
  EXPECT(x3, both, bad(Violation::ScalarSource, Where::Source0));
  // Before Xe3 ARF 0x60 is the stack pointer and none of this applies.
  EXPECT(dev(Generation::Xe2), add, ok);

  // Gather sends: an even offset, source 1 null, the list inside s0.
  EXPECT(x3, gather_send(x3, 2, 4), ok);
  EXPECT(x3, gather_send(x3, 3, 4), bad(Violation::GatherList, Where::Source0));
  EXPECT(x3, gather_send(x3, 60, 8), bad(Violation::GatherList, Where::Source0));
  Instruction g = gather_send(x3, 0, 2);
  g.src[1] = grf(50, 0, Type::UD);
  EXPECT(x3, g, bad(Violation::GatherList, Where::Source0));
  Instruction w = gather_send(x3, 0, 2);
  w.dst = arf_reg(arf::kScalar, 0, Type::UD);
  EXPECT(x3, w, bad(Violation::ScalarDestination, Where::Destination));
}

// --- 11.3 --------------------------------------------------------------------------------------------------------------------------------

void test_immediates() {
  const DeviceTraits g9 = dev(Generation::Gen9);
  Instruction mov = one(Mnemonic::Mov, Type::UW, Type::UW);
  mov.src[0] = immediate(Type::UB, 3);
  EXPECT(g9, mov, bad(Violation::ImmediateType, Where::Source0));
  Instruction add = two(Mnemonic::Add, Type::D);
  add.src[0] = immediate(Type::D, 1);
  EXPECT(g9, add, bad(Violation::ImmediatePosition, Where::Source0));
  Instruction addq = two(Mnemonic::Add, Type::Q, 4);
  addq.src[0].region = Region{4, 4, 1};
  addq.src[1] = immediate(Type::Q, 1);
  EXPECT(g9, addq, bad(Violation::ImmediatePosition, Where::Source1));
  Instruction q = one(Mnemonic::Mov, Type::DF, Type::DF, 1);
  q.src[0] = immediate(Type::DF, 0x3FF0000000000000ull);
  EXPECT(g9, q, ok);
  EXPECT(dev(Generation::Gen7), q, bad(Violation::ImmediateType, Where::Source0));
  // Three sources: Align1 (Gen11 and later) sources 0 and 2; never Align16.
  Instruction mad = three(Mnemonic::Mad, Type::W);
  mad.src[2] = immediate(Type::W, 3);
  EXPECT(dev(Generation::Gen12), mad, ok);
  mad.src[2] = grf(24, 0, Type::W, Region{8, 1, 1});
  mad.src[1] = immediate(Type::W, 3);
  EXPECT(dev(Generation::Gen12), mad, bad(Violation::ImmediatePosition, Where::Source1));
  Instruction m16 = three(Mnemonic::Mad, Type::F);
  m16.align16 = true;
  m16.src[0] = immediate(Type::F, 0x3F800000u);
  EXPECT(dev(Generation::Gen9), m16, bad(Violation::ImmediatePosition, Where::Source0));
  // Vector immediates: 16-byte aligned destination with word (V, UV) or doubleword (VF) stride.
  Instruction v = one(Mnemonic::Mov, Type::UW, Type::UW);
  v.src[0] = immediate(Type::UV, 0x76543210u);
  EXPECT(g9, v, ok);
  v.dst.subnr = 2;
  EXPECT(g9, v, bad(Violation::VectorImmediateDestination, Where::Destination));
  v.dst.subnr = 16;
  EXPECT(g9, v, ok);
  v.dst.type = Type::UD;
  EXPECT(g9, v, bad(Violation::VectorImmediateDestination, Where::Destination));
  Instruction vf = one(Mnemonic::Mov, Type::F, Type::F, 4);
  vf.src[0] = immediate(Type::VF, 0x30201000u);
  EXPECT(g9, vf, ok);
  vf.dst.hstride = 2;
  EXPECT(g9, vf, bad(Violation::VectorImmediateDestination, Where::Destination));
}

// --- 11.5 --------------------------------------------------------------------------------------------------------------------------------

void test_math() {
  const DeviceTraits g9 = dev(Generation::Gen9);
  EXPECT(g9, math1(kMathSqrt, Type::F), ok);
  EXPECT(g9, math1(0, Type::F), bad(Violation::MathFunction));
  EXPECT(g9, math1(8, Type::F), bad(Violation::MathFunction));                   // SINCOS: Gen4/5 shared function only
  EXPECT(dev(Generation::Gen12_5), math(kMathFdiv, Type::F), bad(Violation::MathFunction));
  EXPECT(dev(Generation::Gen12_5), math(kMathIntDivQuotient, Type::D), bad(Violation::MathFunction));
  EXPECT(dev(Generation::Gen12), math(kMathPow, Type::F), ok);
  Instruction invm = math(kMathInvm, Type::DF, 4);
  invm.src[0].region = invm.src[1].region = Region{4, 4, 1};
  EXPECT(dev(Generation::Gen7_5), invm, bad(Violation::MathFunction));
  EXPECT(dev(Generation::Gen8), invm, ok);
  Instruction s = math1(kMathExp, Type::F);
  s.saturate = true;
  EXPECT(g9, s, bad(Violation::MathSaturate));
  Instruction wide = math1(kMathLog, Type::F, 16);
  wide.src[0].region = Region{8, 8, 1};
  EXPECT(dev(Generation::Gen7), wide, bad(Violation::MathExecSize));
  EXPECT(dev(Generation::Gen8), wide, ok);
  Instruction mrf = math1(kMathInv, Type::F);
  mrf.dst.file = RegFile::Mrf;
  mrf.dst.nr = 2;
  EXPECT(dev(Generation::Gen6), mrf, bad(Violation::MathOperandForm, Where::Destination));
  Instruction imm0 = math1(kMathInv, Type::F);
  imm0.src[0] = immediate(Type::F, 0x3F800000u);
  EXPECT(g9, imm0, bad(Violation::ImmediatePosition, Where::Source0));
  Instruction one_two = math(kMathSin, Type::F);
  EXPECT(g9, one_two, bad(Violation::MathSecondOperand, Where::Source1));
  Instruction nulltype = math1(kMathSin, Type::F);
  nulltype.src[1].type = Type::UD;
  EXPECT(g9, nulltype, bad(Violation::MathSecondOperand, Where::Source1));
  EXPECT(g9, math1(kMathPow, Type::F), bad(Violation::MathSecondOperand, Where::Source1));
  Instruction di = math(kMathIntDivRemainder, Type::UD);
  di.src[1] = immediate(Type::UD, 7);
  EXPECT(dev(Generation::Gen8), di, ok);
  EXPECT(dev(Generation::Gen7), di, bad(Violation::MathImmediate, Where::Source1));
  Instruction pi = math(kMathPow, Type::F);
  pi.src[1] = immediate(Type::F, 0x40000000u);
  EXPECT(g9, pi, bad(Violation::MathImmediate, Where::Source1));
  EXPECT(g9, math1(kMathInv, Type::D), bad(Violation::MathTypes, Where::Destination));
  EXPECT(g9, math(kMathIntDivBoth, Type::F), bad(Violation::MathTypes, Where::Destination));
  EXPECT(dev(Generation::Gen8), math1(kMathInv, Type::HF), bad(Violation::MathTypes, Where::Destination));
  EXPECT(g9, math1(kMathInv, Type::HF), ok);
  Instruction mixed = math1(kMathInv, Type::F);
  mixed.src[0].type = Type::HF;
  mixed.src[0].region = Region{16, 8, 2};
  mixed.src[1].type = Type::HF;
  EXPECT(g9, mixed, ok);
  EXPECT(dev(Generation::Gen12_5), mixed, bad(Violation::MathTypes, Where::Source0));
  Instruction g6 = math1(kMathInv, Type::F, 4);
  g6.src[0].region = Region{8, 4, 2};
  EXPECT(dev(Generation::Gen6), g6, bad(Violation::MathOperandForm, Where::Source0));
  g6.src[0].region = Region{4, 4, 1};
  EXPECT(dev(Generation::Gen6), g6, ok);
}

// --- 11.4 CSEL ----------------------------------------------------------------------------------------------------------------------------

void test_csel() {
  Instruction c = three(Mnemonic::Csel, Type::F);
  c.cond_modifier = kConditionGe;
  c.align16 = true;
  for (Operand& s : c.src) s.region = Region{4, 4, 1};
  EXPECT(dev(Generation::Gen8), c, ok);
  EXPECT(dev(Generation::Gen9), c, ok);
  Instruction d = c;
  for (Operand& s : d.src) s.type = Type::D;
  d.dst.type = Type::D;
  EXPECT(dev(Generation::Gen8), d, ok);
  EXPECT(dev(Generation::Gen9), d, bad(Violation::CselForm, Where::Destination));
  d.src[1].type = Type::UD;
  EXPECT(dev(Generation::Gen8), d, bad(Violation::CselForm, Where::Source1));
  Instruction a1 = three(Mnemonic::Csel, Type::F);
  a1.cond_modifier = kConditionGe;
  EXPECT(dev(Generation::Gen8), a1, bad(Violation::CselForm));
  EXPECT(dev(Generation::Gen12), a1, ok);
  Instruction mix = a1;
  mix.dst.type = Type::UD;
  mix.src[0].type = mix.src[1].type = Type::D;
  mix.src[2].type = Type::UD;
  EXPECT(dev(Generation::Gen12), mix, ok);   // same kind and size
  mix.src[2].type = Type::F;
  EXPECT(dev(Generation::Gen12), mix, bad(Violation::CselForm, Where::Source2));
  Instruction imm = a1;
  imm.src[2] = immediate(Type::HF, 0x3C00);
  imm.src[2].type = Type::F;
  imm.src[2].imm = 0;
  EXPECT(dev(Generation::Gen11), imm, bad(Violation::CselForm, Where::Source2));
  EXPECT(dev(Generation::Gen12), imm, ok);
  Instruction b = a1;
  b.dst.type = Type::B;
  for (Operand& s : b.src) s.type = Type::B;
  b.dst.hstride = 2;
  EXPECT(dev(Generation::Gen11), b, bad(Violation::CselForm, Where::Destination));
}

// --- 11.10.1 -----------------------------------------------------------------------------------------------------------------------------

Instruction sampler(const DeviceTraits& d, uint16_t dst, uint16_t src, uint8_t mlen, uint8_t rlen, bool eot = false) {
  SendRequest r;
  r.sfid = static_cast<uint8_t>(d.generation >= Generation::Gen9 ? enums::kSfidSampler : enums::kElkSfidSampler);
  r.desc = Descriptor{mlen, rlen, d.generation >= Generation::Gen5, 0};
  r.payload.src0 = grf(src, 0, Type::UD);
  if (has_message_registers(d.generation)) r.payload.src0.file = RegFile::Mrf;   // Gen6: the payload is in m0 to m15
  r.response = rlen ? grf_dst(dst, 0, Type::UW) : null_operand(Type::UW);
  r.exec_size = d.generation >= Generation::Xe2 ? 16 : 8;
  r.eot = eot;
  const Optional<Instruction> s = build_send(d, r);
  CHECK(s.has_value());
  return s.has_value() ? s.value() : Instruction{};
}

void test_send() {
  for (Generation g : {Generation::Gen7, Generation::Gen9, Generation::Gen12, Generation::Xe2}) {
    const DeviceTraits d = dev(g);
    EXPECT(d, sampler(d, 40, 10, 3, 4), ok);
    Instruction n = sampler(d, 40, 10, 3, 4);
    n.dst = null_operand(Type::UW);
    EXPECT(d, n, bad(Violation::SendResponse, Where::Destination));
    Instruction r = sampler(d, 40, 10, 3, 0);
    r.dst = grf_dst(40, 0, Type::UW);
    EXPECT(d, r, bad(Violation::SendResponse, Where::Destination));
    EXPECT(d, sampler(d, 40, 126, 3, 4), bad(Violation::SendRegisterRange, Where::Source0));
    EXPECT(d, sampler(d, 125, 10, 3, 4), bad(Violation::SendRegisterRange, Where::Destination));
    EXPECT(d, sampler(d, 0, 112, 2, 0, true), ok);
    EXPECT(d, sampler(d, 0, 10, 2, 0, true), bad(Violation::SendEotPayload, Where::Source0));
    Instruction p = sampler(d, 40, 10, 3, 4);
    p.pred_control = 4;
    EXPECT(d, p, g >= Generation::Xe2 ? bad(Violation::PredicateCode) : ok);
  }
  // A register descriptor: lengths are known at run time only.
  const DeviceTraits g9 = dev(Generation::Gen9);
  Instruction rd = sampler(g9, 40, 10, 3, 4);
  rd.send.desc = 0;
  rd.send.desc_is_reg = true;
  rd.dst = null_operand(Type::UW);
  EXPECT(g9, rd, ok);
  // Gen6: MRF payloads, m0 to m15.
  const DeviceTraits g6 = dev(Generation::Gen6);
  Instruction m = sampler(g6, 40, 10, 3, 4);
  m.src[0].file = RegFile::Mrf;
  m.src[0].nr = 14;
  EXPECT(g6, m, bad(Violation::SendRegisterRange, Where::Source0));
  m.src[0].nr = 1;
  EXPECT(g6, m, ok);
}

// --- Whole programs ---------------------------------------------------------------------------------------------------------------------

constexpr uint32_t kCopyKernel[] = {
    0x0080005a, 0x2f403ae8, 0x3a0000c0, 0x008d0040,
    0x0080005a, 0x2f803ae8, 0x3a0000d0, 0x008d0040,
    0x02800031, 0x2e203a48, 0x0e8d0f40, 0x08840001,
    0x05800031, 0x20003a40, 0x0e8d0e20, 0x90031000,
};

void test_programs() {
  // The golden Gen9 render-copy kernel of intel-gpu-tools: two PLN and two SENDs, the last one EOT from r112.
  const DeviceTraits g9 = default_device_traits(Generation::Gen9);
  Instruction code[4];
  for (uint32_t i = 0; i < 4; ++i) {
    const Word128 w = Word128::from_dwords(kCopyKernel[4 * i], kCopyKernel[4 * i + 1], kCopyKernel[4 * i + 2], kCopyKernel[4 * i + 3]);
    CHECK(decode(g9, w, code[i]) == DecodeStatus::Ok);
  }
  const ProgramValidation pv = validate_program(g9, ArrayView<const Instruction>(code, 4));
  CHECK(pv.ok());
  if (!pv.ok()) printf("  copy kernel: %s at %u\n", violation_name(pv.result.violation), pv.index);

  // Ordinary code on every generation validates and encodes.
  for (uint32_t gi = 0; gi < kGenerationCount; ++gi) {
    const Generation g = static_cast<Generation>(gi);
    const DeviceTraits d = dev(g);
    Instruction add = two(Mnemonic::Add, Type::F);
    Instruction mov = one(Mnemonic::Mov, Type::UD, Type::UD, 1);
    mov.src[0] = immediate(Type::UD, 42);
    Instruction cmp = two(Mnemonic::Cmp, Type::F);
    cmp.dst = null_operand(Type::F);
    cmp.cond_modifier = kConditionGe;
    Instruction sel = two(Mnemonic::Sel, Type::D);
    sel.pred_control = kPredicateNormal;
    Instruction list[4] = {add, mov, cmp, sel};
    if (g >= Generation::Xe3P)   // source 1 has only a scalar bit: <1;1,0> or <0;1,0>
      for (Instruction& i : list) i.src[1].region = Region{1, 1, 0};
    for (const Instruction& i : list) {
      EXPECT(d, i, ok);
      Word128 w;
      const EncodeStatus e = encode(d, i, w);
      CHECK(e == EncodeStatus::Ok);
      if (e != EncodeStatus::Ok) printf("  %s on %s: %s\n", mnemonic_name(i.op), generation_info(g).name, encode_status_name(e));
    }
    if (g >= Generation::Gen6) {
      EXPECT(d, sampler(d, 40, 10, 2, 4), ok);
      const Optional<Instruction> eot = end_of_thread(d, grf(static_cast<uint16_t>(g >= Generation::Gen7 ? register_limit(g, d.registers_per_thread) - 16 : 1), 0, Type::UD));
      if (g >= Generation::Gen7) {
        CHECK(eot.has_value());
        if (!eot.has_value()) printf("  no end-of-thread message on %s\n", generation_info(g).name);
        if (eot.has_value()) EXPECT(d, eot.value(), ok);
      }
    }
  }
}

// Random words that decode never upset the validator (it runs under ASan and UBSan here), and it answers the same every time.
void test_hostile() {
  uint64_t s = 0x9E3779B97F4A7C15ull;
  auto next = [&]() {
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return s;
  };
  uint32_t decoded = 0, counts[kViolationCount] = {};
  for (uint32_t gi = 0; gi < kGenerationCount; ++gi) {
    const DeviceTraits d = dev(static_cast<Generation>(gi));
    for (uint32_t n = 0; n < 20000; ++n) {
      Word128 w;
      w.qw[0] = next() & ~(uint64_t(1) << 29);
      w.qw[1] = next();
      Instruction inst;
      if (decode(d, w, inst) != DecodeStatus::Ok) continue;
      ++decoded;
      const Validation a = validate(d, inst);
      CHECK(a == validate(d, inst));
      CHECK(static_cast<uint32_t>(a.violation) < kViolationCount);
      ++counts[static_cast<uint32_t>(a.violation)];
      const Instruction pair[2] = {inst, inst};
      (void)validate_program(d, ArrayView<const Instruction>(pair, 2));
    }
  }
  CHECK(decoded > 1000);
  // Random words break rules more often than not, and more than one rule shows up.
  uint32_t kinds = 0;
  for (uint32_t c : counts) kinds += c != 0;
  CHECK(kinds > 10);
  for (uint32_t i = 0; i < kViolationCount; ++i) CHECK(violation_name(static_cast<Violation>(i))[0] != '?');
}

}  // namespace

int main() {
  test_regions();
  test_align16();
  test_indirect();
  test_modifiers_and_conditions();
  test_accumulator();
  test_mixed_sizes();
  test_scalar_register();
  test_immediates();
  test_math();
  test_csel();
  test_send();
  test_programs();
  test_hostile();
  if (g_failed) {
    printf("IntelEuValidateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuValidateTest: all passed\n");
  return 0;
}
