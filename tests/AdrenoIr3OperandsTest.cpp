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

// Host test of the ir3 operand forms (AdrenoIr3Operands) and the Variants rules encode() enforces (AdrenoIr3Isa), against
// docs/Hardware/Qualcomm/Ir3ShaderIsa.md sections 5.1, 5.2, 11.1.1, 11.1.2, 11.2.2, 11.2.6 and the companion's sub-encodings. Golden bit
// patterns were worked out by hand from the tables; every 16-bit multisrc and every 13-bit cat3 source is decoded and re-encoded.
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Operands.hpp"

using namespace hardware::adreno_ir3;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

ChipInfo chip(uint64_t id) { return identify_chip(id).value(); }

EncodeStatus enc(Encoding e, uint8_t gen, std::initializer_list<FieldValue> values, uint64_t* w) {
  return encode(e, gen, ArrayView<const FieldValue>(values.begin(), values.size()), w);
}

uint16_t ms(const Source& s) {
  uint16_t bits = 0xffff;
  CHECK(encode_multisrc(s, &bits));
  return bits;
}

uint16_t c3(uint8_t gen, const Source& s) {
  uint16_t bits = 0xffff;
  CHECK(encode_cat3_src(gen, s, &bits));
  return bits;
}

void test_regids() {
  CHECK_EQ(regid(2, 1), 9);
  CHECK_EQ(regid(61, 0), kRegA0);
  CHECK_EQ(regid(61, 1), kRegA1);
  CHECK_EQ(regid(62, 0), kRegP0);
  CHECK_EQ(regid(63, 0), kRegNotUsed);
  CHECK(reg_class(0x00) == RegClass::Gpr);
  CHECK(reg_class(0xbf) == RegClass::Gpr);
  CHECK(reg_class(0xc0) == RegClass::Shared);
  CHECK(reg_class(0xdf) == RegClass::Shared);
  CHECK(reg_class(0xe0) == RegClass::Reserved);
  CHECK(reg_class(0xf3) == RegClass::Reserved);
  CHECK(reg_class(0xf4) == RegClass::A0);
  CHECK(reg_class(0xf5) == RegClass::A1);
  CHECK(reg_class(0xf6) == RegClass::Reserved);
  CHECK(reg_class(0xfb) == RegClass::Predicate);
  CHECK(reg_class(0xfc) == RegClass::NotUsed);
  CHECK(reg_class(0xff) == RegClass::Reserved);

  const ChipInfo a430 = chip(0x04030000), a530 = chip(0x05030000), a630 = chip(0x06030001);
  CHECK(!regid_valid(a430, 0xc0));   // shared registers from A5xx
  CHECK(regid_valid(a530, 0xc0));
  CHECK(!regid_valid(a430, kRegA1));
  CHECK(regid_valid(a530, kRegA1));
  CHECK(regid_valid(a530, kRegP0));
  CHECK(!regid_valid(a530, kRegP0 + 1));   // p0.y-p0.w from A6xx
  CHECK(regid_valid(a630, kRegP0 + 3));
  CHECK(!regid_valid(a630, kRegNotUsed));
  CHECK(!regid_valid(a630, 0xe0));

  // 5.2 merged registers: hr0.x/hr0.y are the halves of r0.x, hr1.x is the low half of r0.z.
  CHECK_EQ(merged_full_regid(regid(0, 0)), regid(0, 0));
  CHECK(!merged_is_high_half(regid(0, 0)));
  CHECK_EQ(merged_full_regid(regid(0, 1)), regid(0, 0));
  CHECK(merged_is_high_half(regid(0, 1)));
  CHECK_EQ(merged_full_regid(regid(0, 2)), regid(0, 1));
  CHECK_EQ(merged_full_regid(regid(1, 0)), regid(0, 2));
  CHECK_EQ(merged_full_regid(regid(47, 3)), regid(23, 3));   // hr47.w is the high half of r23.w
  // The shared file counts from 0xc0: 0xc1 is the high half of r48.x, 0xc4 the low half of r48.z.
  CHECK_EQ(merged_full_regid(0xc1), 0xc0);
  CHECK(merged_is_high_half(0xc1));
  CHECK_EQ(merged_full_regid(0xc4), 0xc2);
  CHECK_EQ(merged_full_regid(0xdf), 0xcf);
}

void test_multisrc() {
  CHECK_EQ(ms(Source::gpr(9)), 0x0009);
  Source s = Source::gpr(9);
  s.absneg = kAbsnegNeg;
  CHECK_EQ(ms(s), 0x4009);
  s.absneg = kAbsnegAbsNeg;
  s.last = true;
  CHECK_EQ(ms(s), 0xc409);
  CHECK_EQ(ms(Source::constant(4)), 0x1004);           // c1.x
  CHECK_EQ(ms(Source::constant(2047)), 0x17ff);        // c511.w
  CHECK_EQ(ms(Source::immediate(-1)), 0x27ff);
  CHECK_EQ(ms(Source::immediate(1023)), 0x23ff);
  CHECK_EQ(ms(Source::immediate(-1024)), 0x2400);
  CHECK_EQ(ms(Source::flut(2, false)), 0x2802);        // 1.0
  CHECK_EQ(ms(Source::flut(2, true)), 0x2c02);         // 1.0 as f16
  CHECK_EQ(ms(Source::relative_gpr(-2)), 0x0bfe);
  CHECK_EQ(ms(Source::relative_const(4)), 0x0c04);

  uint16_t bits = 0;
  CHECK(!encode_multisrc(Source::immediate(1024), &bits));
  CHECK(!encode_multisrc(Source::immediate(-1025), &bits));
  CHECK(!encode_multisrc(Source::constant(2048), &bits));
  Source wide = Source::gpr(0);
  wide.reg = 0x100;
  CHECK(!encode_multisrc(wide, &bits));
  CHECK(!encode_multisrc(Source::flut(12, false), &bits));
  CHECK(!encode_multisrc(Source::relative_gpr(512), &bits));
  CHECK(!encode_multisrc(Source::relative_const(-513), &bits));
  Source bad = Source::constant(4);
  bad.last = true;   // (last) only on GPRs
  CHECK(!encode_multisrc(bad, &bits));
  bad = Source::gpr(1);
  bad.absneg = 4;
  CHECK(!encode_multisrc(bad, &bits));

  Source d;
  CHECK(!decode_multisrc(0x1804, &d));   // [13:11] = 011
  CHECK(!decode_multisrc(0x3804, &d));   // 111
  CHECK(!decode_multisrc(0x0109, &d));   // GPR with [9:8] set
  CHECK(!decode_multisrc(0x280c, &d));   // float index 12
  CHECK(decode_multisrc(0x3004, &d));    // [13:11] = 110 is a constant too
  CHECK(d.kind == SrcKind::Const && d.reg == 4);
  CHECK(decode_multisrc(0x27ff, &d));
  CHECK(d.kind == SrcKind::Immediate && d.value == -1);
  CHECK(decode_multisrc(0x0bfe, &d));
  CHECK(d.kind == SrcKind::RelativeGpr && d.value == -2);

  // Every 16-bit pattern: what decodes re-encodes to a pattern that decodes to the same operand.
  uint32_t valid = 0;
  for (uint32_t raw = 0; raw < 0x10000; ++raw) {
    Source a;
    if (!decode_multisrc(static_cast<uint16_t>(raw), &a)) continue;
    ++valid;
    uint16_t again = 0;
    CHECK(encode_multisrc(a, &again));
    Source b;
    CHECK(decode_multisrc(again, &b));
    CHECK(a == b);
    // Only the redundant constant form (bit 13 set) changes its bits.
    if (((raw >> 11) & 7) != 0b110) CHECK_EQ(again, raw);
  }
  // 4 absneg values x (GPR 2 x 256 + constant 2 x 2048 + immediate 2048 + float 2 x 12 + relative 2048).
  CHECK_EQ(valid, 4 * (512 + 4096 + 2048 + 24 + 2048));
}

void test_cat3_src() {
  CHECK_EQ(c3(6, Source::gpr(4)), 0x004);
  Source s = Source::gpr(4);
  s.last = true;
  CHECK_EQ(c3(7, s), 0x404);
  CHECK_EQ(c3(6, Source::constant(13)), 0x100d);   // c3.y
  CHECK_EQ(c3(6, Source::relative_gpr(-1)), 0xbff);
  CHECK_EQ(c3(6, Source::relative_const(2)), 0xc02);
  CHECK_EQ(c3(8, Source::flut(2, true)), 0x782);
  CHECK_EQ(c3(8, Source::immediate(-5)), 0x6fb);

  uint16_t bits = 0;
  CHECK(!encode_cat3_src(7, Source::flut(2, true), &bits));    // A8xx only
  CHECK(!encode_cat3_src(7, Source::immediate(1), &bits));
  CHECK(!encode_cat3_src(8, Source::immediate(128), &bits));
  CHECK(!encode_cat3_src(8, Source::immediate(-129), &bits));
  Source neg = Source::gpr(1);
  neg.absneg = kAbsnegNeg;   // cat3 negates with its own bits
  CHECK(!encode_cat3_src(6, neg, &bits));

  Source d;
  CHECK(!decode_cat3_src(7, 0x782, &d));
  CHECK(decode_cat3_src(8, 0x782, &d));
  CHECK(d.kind == SrcKind::FloatLookup && d.value == 2 && d.half);
  CHECK(decode_cat3_src(8, 0x6fb, &d));
  CHECK(d.kind == SrcKind::Immediate && d.value == -5);
  CHECK(!decode_cat3_src(8, 0x10c, &d));   // [12:8] = 00001
  CHECK(!decode_cat3_src(8, 0x20c, &d));   // [12:8] = 00010
  CHECK(!decode_cat3_src(8, 0x70c, &d));   // float index 12
  CHECK(!decode_cat3_src(8, 0x2000, &d));  // wider than 13 bits

  for (uint8_t gen = 3; gen <= 8; ++gen) {
    for (uint32_t raw = 0; raw < 0x2000; ++raw) {
      Source a;
      if (!decode_cat3_src(gen, static_cast<uint16_t>(raw), &a)) continue;
      uint16_t again = 0;
      CHECK(encode_cat3_src(gen, a, &again));
      Source b;
      CHECK(decode_cat3_src(gen, again, &b));
      CHECK(a == b);
    }
  }
}

void test_flut() {
  CHECK_EQ(flut_f32_bits(2), 0x3f800000);
  CHECK_EQ(flut_f16_bits(5), 0x4248);
  CHECK_EQ(flut_f32_bits(12), 0);
  Optional<FlutMatch> m = flut_find_f32(0x3f800000);
  CHECK(m.has_value() && m->index == 2 && !m->negate);
  m = flut_find_f32(0xbf800000);   // -1.0: entry 2 with (neg)
  CHECK(m.has_value() && m->index == 2 && m->negate);
  m = flut_find_f32(0x80000000);   // -0.0
  CHECK(m.has_value() && m->index == 0 && m->negate);
  CHECK(!flut_find_f32(0x40400000).has_value());   // 3.0 goes to the constant file
  m = flut_find_f16(0xbc00);
  CHECK(m.has_value() && m->index == 2 && m->negate);
  m = flut_find_f16(0x4400);
  CHECK(m.has_value() && m->index == 11 && !m->negate);
  CHECK(!flut_find_f16(0x4200).has_value());
  for (uint32_t i = 0; i < kFlutCount; ++i) {
    CHECK(flut_find_f32(flut_f32_bits(i))->index == i);
    CHECK(flut_find_f16(flut_f16_bits(i))->index == i);
  }
}

void test_sizes() {
  uint64_t w = 0;
  CHECK(enc(Encoding::AddF, 6, {{Field::Full, 1}}, &w) == EncodeStatus::Ok);
  CHECK(!operand_sizes(Encoding::AddF, w).src_half && !operand_sizes(Encoding::AddF, w).dst_half);
  CHECK(enc(Encoding::AddF, 6, {}, &w) == EncodeStatus::Ok);   // FULL 0, DST_CONV 0: half in, half out
  CHECK(operand_sizes(Encoding::AddF, w).src_half && operand_sizes(Encoding::AddF, w).dst_half);
  CHECK(enc(Encoding::AddF, 6, {{Field::Full, 1}, {Field::DstConv, 1}}, &w) == EncodeStatus::Ok);
  CHECK(!operand_sizes(Encoding::AddF, w).src_half && operand_sizes(Encoding::AddF, w).dst_half);
  CHECK(enc(Encoding::AddF, 6, {{Field::DstConv, 1}}, &w) == EncodeStatus::Ok);
  CHECK(operand_sizes(Encoding::AddF, w).src_half && !operand_sizes(Encoding::AddF, w).dst_half);
  // A predicate destination is never half.
  CHECK(enc(Encoding::CmpsF, 6, {{Field::Dst, kRegP0}}, &w) == EncodeStatus::Ok);
  CHECK(operand_sizes(Encoding::CmpsF, w).src_half && !operand_sizes(Encoding::CmpsF, w).dst_half);
  CHECK(enc(Encoding::Rcp, 6, {{Field::Full, 1}}, &w) == EncodeStatus::Ok);
  CHECK(!operand_sizes(Encoding::Rcp, w).dst_half);

  CHECK(enc(Encoding::MadF16, 6, {}, &w) == EncodeStatus::Ok);
  CHECK(operand_sizes(Encoding::MadF16, w).src_half && operand_sizes(Encoding::MadF16, w).dst_half);
  CHECK(enc(Encoding::MadF16, 6, {{Field::DstConv, 1}}, &w) == EncodeStatus::Ok);
  CHECK(!operand_sizes(Encoding::MadF16, w).dst_half);
  CHECK(enc(Encoding::MadF32, 6, {}, &w) == EncodeStatus::Ok);
  CHECK(!operand_sizes(Encoding::MadF32, w).src_half && !operand_sizes(Encoding::MadF32, w).dst_half);
  CHECK(enc(Encoding::MadF32, 6, {{Field::DstConv, 1}}, &w) == EncodeStatus::Ok);
  CHECK(operand_sizes(Encoding::MadF32, w).dst_half);
  CHECK(enc(Encoding::Shrm, 6, {{Field::Full, 1}}, &w) == EncodeStatus::Ok);
  CHECK(!operand_sizes(Encoding::Shrm, w).src_half);
  CHECK(enc(Encoding::Shrm, 6, {}, &w) == EncodeStatus::Ok);
  CHECK(operand_sizes(Encoding::Shrm, w).src_half && operand_sizes(Encoding::Shrm, w).dst_half);
  CHECK(enc(Encoding::Dp4acc, 6, {}, &w) == EncodeStatus::Ok);
  CHECK(!operand_sizes(Encoding::Dp4acc, w).src_half && !operand_sizes(Encoding::Dp4acc, w).dst_half);
  CHECK(enc(Encoding::Wmm, 6, {{Field::Full, 1}}, &w) == EncodeStatus::Ok);
  CHECK(!operand_sizes(Encoding::Wmm, w).src_half && operand_sizes(Encoding::Wmm, w).dst_half);

  // cat1: cov.f32f16 reads full and writes half.
  CHECK(enc(Encoding::MovGpr, 6, {{Field::SrcType, 1}, {Field::DstType, 0}}, &w) == EncodeStatus::Ok);
  CHECK(!operand_sizes(Encoding::MovGpr, w).src_half && operand_sizes(Encoding::MovGpr, w).dst_half);
  CHECK(cat1_form(Encoding::MovGpr, w) == Cat1Form::Cov);
  CHECK(enc(Encoding::MovGpr, 6, {{Field::SrcType, 3}, {Field::DstType, 3}}, &w) == EncodeStatus::Ok);
  CHECK(cat1_form(Encoding::MovGpr, w) == Cat1Form::Mov);
  CHECK(enc(Encoding::MovGpr, 6, {{Field::Dst, kRegA0}, {Field::SrcType, 4}, {Field::DstType, 4}}, &w) == EncodeStatus::Ok);
  CHECK(cat1_form(Encoding::MovGpr, w) == Cat1Form::Mova);
  CHECK(enc(Encoding::MovImmed, 6, {{Field::Dst, kRegA1}, {Field::SrcType, 2}, {Field::DstType, 2}}, &w) == EncodeStatus::Ok);
  CHECK(cat1_form(Encoding::MovImmed, w) == Cat1Form::Mova1);
  CHECK(enc(Encoding::MovGpr, 6, {{Field::Dst, kRegA0}, {Field::SrcType, 5}, {Field::DstType, 4}}, &w) == EncodeStatus::Ok);
  CHECK(cat1_form(Encoding::MovGpr, w) == Cat1Form::Cov);   // a0.x written with another type is not mova
  CHECK(cat1_form(Encoding::AddF, w) == Cat1Form::NotCat1);

  // cat5: TYPE f16 is a half destination, .rck (7) a full one; FULL 0 means half coordinates.
  CHECK(enc(Encoding::Sam, 6, {{Field::Full, 1}, {Field::Type, 0}}, &w) == EncodeStatus::Ok);
  CHECK(!operand_sizes(Encoding::Sam, w).src_half && operand_sizes(Encoding::Sam, w).dst_half);
  CHECK(enc(Encoding::Sam, 6, {{Field::Type, 7}}, &w) == EncodeStatus::Ok);
  CHECK(operand_sizes(Encoding::Sam, w).src_half && !operand_sizes(Encoding::Sam, w).dst_half);

  // cat6: TYPE; in the atomics' enumeration 6 is u64, elsewhere u8 (half).
  CHECK(enc(Encoding::Ldg, 6, {{Field::Type, 2}}, &w) == EncodeStatus::Ok);
  CHECK(operand_sizes(Encoding::Ldg, w).dst_half);
  CHECK(enc(Encoding::AtomicGAdd, 7, {{Field::Type, 6}}, &w) == EncodeStatus::Ok);
  CHECK(!operand_sizes(Encoding::AtomicGAdd, w).dst_half);
  CHECK(enc(Encoding::AtomicAdd, 6, {{Field::Type, 6}}, &w) == EncodeStatus::Ok);
  CHECK(operand_sizes(Encoding::AtomicAdd, w).dst_half);
  CHECK(!operand_sizes(Encoding::Nop, 0).dst_half);
}

void test_cat1_sources() {
  uint64_t w = 0;
  Source s;
  // mov.s16s16 hr0.x, -2: a 16-bit immediate, sign-extended for s16.
  CHECK(enc(Encoding::MovImmed, 6, {{Field::Src, 0xfffe}, {Field::SrcType, 4}, {Field::DstType, 4}}, &w) == EncodeStatus::Ok);
  CHECK(cat1_source(Encoding::MovImmed, w, &s));
  CHECK(s.kind == SrcKind::Immediate && s.value == -2);
  CHECK(enc(Encoding::MovImmed, 6, {{Field::Src, 0xfffe}, {Field::SrcType, 2}, {Field::DstType, 2}}, &w) == EncodeStatus::Ok);
  CHECK(cat1_source(Encoding::MovImmed, w, &s));
  CHECK(s.value == 0xfffe);   // u16: zero-extended
  CHECK(enc(Encoding::MovImmed, 6, {{Field::Src, 0x3f800000}, {Field::SrcType, 1}, {Field::DstType, 1}}, &w) == EncodeStatus::Ok);
  CHECK(cat1_source(Encoding::MovImmed, w, &s));
  CHECK(static_cast<uint32_t>(s.value) == 0x3f800000u);
  CHECK(enc(Encoding::MovRelgpr, 6, {{Field::Src, 0x3fc}}, &w) == EncodeStatus::Ok);
  CHECK(cat1_source(Encoding::MovRelgpr, w, &s));
  CHECK(s.kind == SrcKind::RelativeGpr && s.value == -4);
  CHECK(enc(Encoding::MovConst, 6, {{Field::Src, 13}}, &w) == EncodeStatus::Ok);
  CHECK(cat1_source(Encoding::MovConst, w, &s));
  CHECK(s.kind == SrcKind::Const && s.reg == 13);
  CHECK(!cat1_source(Encoding::AddF, w, &s));

  Encoding e = Encoding::Nop;
  int64_t value = 0;
  CHECK(cat1_source_field(Source::immediate(-2), 4, &e, &value));
  CHECK(e == Encoding::MovImmed && value == 0xfffe);
  CHECK(!cat1_source_field(Source::immediate(70000), 4, &e, &value));
  CHECK(cat1_source_field(Source::immediate(70000), 5, &e, &value));
  CHECK(cat1_source_field(Source::relative_const(-512), 3, &e, &value));
  CHECK(e == Encoding::MovRelconst && value == 0x200);
  CHECK(!cat1_source_field(Source::relative_gpr(512), 3, &e, &value));
  CHECK(!cat1_source_field(Source::flut(2, false), 1, &e, &value));
  CHECK(!cat1_source_field(Source::constant(2048), 3, &e, &value));
  CHECK(cat1_source_field(Source::gpr(0xc3), 3, &e, &value));
  CHECK(e == Encoding::MovGpr && value == 0xc3);
}

void test_const_dst() {
  ConstDst d;
  d.offset = 0x12;
  CHECK_EQ(const_dst_field(d), 0x012);
  d.a1_relative = true;
  CHECK_EQ(const_dst_field(d), 0x112);
  CHECK(const_dst_of(0x1ff).a1_relative && const_dst_of(0x1ff).offset == 0xff);
  CHECK(!const_dst_of(0x0ff).a1_relative);
  // stc with a c[a1.x + 3] destination: DST[40:32].
  uint64_t w = 0;
  CHECK(enc(Encoding::Stc, 6, {{Field::Dst, const_dst_field(d)}}, &w) == EncodeStatus::Ok);
  CHECK_EQ((w >> 32) & 0x1ff, 0x112);
}

void test_cat5_select() {
  // Without S2EN: SAMP and TEX immediates.
  uint64_t w = 0;
  CHECK(enc(Encoding::Sam, 6, {{Field::Samp, 3}, {Field::Tex, 0x45}}, &w) == EncodeStatus::Ok);
  TextureSelect t;
  CHECK(cat5_texture_select(Encoding::Sam, 6, w, &t));
  CHECK(!t.s2en && t.samp == 3 && t.tex == 0x45 && t.has_samp && t.has_tex);
  CHECK(!cat5_texture_select(Encoding::AddF, 6, w, &t));

  // Bindless immediate (mode 6), set 5: SRC3 = tex << 4 | samp; BASE_HI = 2 (bit 20), BASE_LO = 1 (bit 47).
  TextureSelect sel;
  sel.s2en = true;
  sel.mode = DescMode::BindlessImmediate;
  sel.base = 5;
  sel.has_samp = sel.has_tex = true;
  sel.samp = 3;
  sel.tex = 5;
  FieldValue fv[5];
  uint32_t n = 0;
  CHECK(cat5_texture_fields(6, sel, fv, &n));
  CHECK_EQ(n, 5);
  CHECK(encode(Encoding::Sam, 6, ArrayView<const FieldValue>(fv, n), &w) == EncodeStatus::Ok);
  CHECK_EQ((w >> 51) & 1, 1);
  CHECK_EQ((w >> 19) & 3, 2);
  CHECK_EQ((w >> 47) & 1, 1);
  CHECK_EQ((w >> 21) & 0xff, 0x53);
  CHECK_EQ((w >> 29) & 7, 6);
  CHECK(cat5_texture_select(Encoding::Sam, 6, w, &t));
  CHECK(t.s2en && t.mode == DescMode::BindlessImmediate && t.base == 5 && t.samp == 3 && t.tex == 5);

  // The a1 immediate mode (7): SRC3 is the 8-bit sampler on A6xx and the 8-bit texture on A7xx+.
  sel = TextureSelect();
  sel.s2en = true;
  sel.mode = DescMode::BindlessA1Immediate;
  sel.has_samp = true;
  sel.samp = 0x21;
  CHECK(cat5_texture_fields(6, sel, fv, &n));
  CHECK(encode(Encoding::Sam, 6, ArrayView<const FieldValue>(fv, n), &w) == EncodeStatus::Ok);
  CHECK(cat5_texture_select(Encoding::Sam, 6, w, &t));
  CHECK(t.has_samp && !t.has_tex && t.samp == 0x21);
  CHECK(!cat5_texture_fields(7, sel, fv, &n));   // A7xx needs the texture there
  CHECK(cat5_texture_select(Encoding::Sam, 7, w, &t));
  CHECK(t.has_tex && !t.has_samp && t.tex == 0x21);

  // A register mode (2, non-uniform bindless): SRC3 names the register pair.
  sel = TextureSelect();
  sel.s2en = true;
  sel.mode = DescMode::BindlessNonuniform;
  sel.base = 1;
  CHECK(!cat5_texture_fields(6, sel, fv, &n));   // the register is missing
  sel.src3_is_register = true;
  sel.src3_reg = regid(4, 0);
  CHECK(cat5_texture_fields(7, sel, fv, &n));
  CHECK(encode(Encoding::Isam, 7, ArrayView<const FieldValue>(fv, n), &w) == EncodeStatus::Ok);
  CHECK(cat5_texture_select(Encoding::Isam, 7, w, &t));
  CHECK(t.src3_is_register && t.src3_reg == regid(4, 0) && t.base == 1 && desc_mode_is_bindless(t.mode) && !desc_mode_uses_a1(t.mode));

  sel.base = 8;
  CHECK(!cat5_texture_fields(7, sel, fv, &n));
  sel = TextureSelect();
  sel.s2en = true;
  sel.mode = DescMode::BindlessImmediate;
  sel.has_samp = sel.has_tex = true;
  sel.tex = 16;   // 4 bits in this mode
  CHECK(!cat5_texture_fields(6, sel, fv, &n));
  sel = TextureSelect();
  sel.has_samp = true;
  sel.samp = 16;
  CHECK(!cat5_texture_fields(6, sel, fv, &n));
}

void test_variants() {
  uint64_t w = 0;
  // (nopN): REPEAT 0 with SRC1_R/SRC2_R. A6xx+ only.
  CHECK(enc(Encoding::AddF, 6, {{Field::Src1R, 1}, {Field::Src2R, 1}}, &w) == EncodeStatus::Ok);
  CHECK(enc(Encoding::AddF, 5, {{Field::Src1R, 1}}, &w) == EncodeStatus::VariantViolation);
  CHECK(check_variants(Encoding::AddF, 5, uint64_t{1} << 43 | kEncodingValue[static_cast<uint16_t>(Encoding::AddF)]) ==
        VariantStatus::NopBeforeA6xx);
  CHECK(enc(Encoding::AddF, 5, {{Field::Src1R, 1}, {Field::Repeat, 1}}, &w) == EncodeStatus::Ok);   // (rpt1) with (r): fine
  CHECK(enc(Encoding::MadF32, 4, {{Field::Src2R, 1}}, &w) == EncodeStatus::VariantViolation);
  CHECK(enc(Encoding::MadF32, 6, {{Field::Src2R, 1}}, &w) == EncodeStatus::Ok);

  // alias: a GPR source has 8 bits, a constant 11; type 3 is not a source type; alias.rt keeps [39:37] clear.
  CHECK(enc(Encoding::Alias, 7, {{Field::SrcRegType, 0}, {Field::Src, 0xff}}, &w) == EncodeStatus::Ok);
  CHECK(enc(Encoding::Alias, 7, {{Field::SrcRegType, 0}, {Field::Src, 0x100}}, &w) == EncodeStatus::VariantViolation);
  CHECK(enc(Encoding::Alias, 7, {{Field::SrcRegType, 1}, {Field::Src, 0x7ff}}, &w) == EncodeStatus::Ok);
  CHECK(enc(Encoding::Alias, 7, {{Field::SrcRegType, 1}, {Field::Src, 0x800}}, &w) == EncodeStatus::VariantViolation);
  CHECK(enc(Encoding::Alias, 7, {{Field::SrcRegType, 2}, {Field::Src, 0x3f800000}}, &w) == EncodeStatus::Ok);
  CHECK(enc(Encoding::Alias, 7, {{Field::SrcRegType, 3}}, &w) == EncodeStatus::VariantViolation);
  CHECK(enc(Encoding::Alias, 7, {{Field::ScopeLo, 1}, {Field::Dst, 0x1f}}, &w) == EncodeStatus::Ok);
  CHECK(enc(Encoding::Alias, 7, {{Field::ScopeLo, 1}, {Field::Dst, 0x20}}, &w) == EncodeStatus::VariantViolation);
  CHECK(enc(Encoding::Alias, 7, {{Field::ScopeHi, 1}, {Field::Dst, 0x20}}, &w) == EncodeStatus::Ok);   // mem scope: a register

  // stib.b/ldib.b: the immediate offset only with HAS_OFFSET.
  CHECK(enc(Encoding::StibB, 6, {{Field::OffsetLo, 1}}, &w) == EncodeStatus::VariantViolation);
  CHECK(enc(Encoding::StibB, 6, {{Field::OffsetHi, 1}}, &w) == EncodeStatus::VariantViolation);
  CHECK(enc(Encoding::LdibB, 6, {{Field::OffsetLo, 1}, {Field::HasOffset, 1}}, &w) == EncodeStatus::Ok);
  CHECK(enc(Encoding::StibB, 6, {{Field::OffsetHi, 3}, {Field::OffsetLo, 31}, {Field::HasOffset, 1}}, &w) == EncodeStatus::Ok);
  CHECK(check_variants(Encoding::StibB, 6, w) == VariantStatus::Ok);
  CHECK(check_variants(Encoding::StibB, 6, w & ~(uint64_t{1} << 23)) == VariantStatus::IbOffsetWithoutFlag);
  CHECK(variant_status_name(VariantStatus::IbOffsetWithoutFlag)[0] != 'u');
  CHECK(encode_status_name(EncodeStatus::VariantViolation)[0] == 'v');
}

}  // namespace

int main() {
  test_regids();
  test_multisrc();
  test_cat3_src();
  test_flut();
  test_sizes();
  test_cat1_sources();
  test_const_dst();
  test_cat5_select();
  test_variants();
  if (g_failed) {
    printf("AdrenoIr3OperandsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoIr3OperandsTest: all passed\n");
  return 0;
}
