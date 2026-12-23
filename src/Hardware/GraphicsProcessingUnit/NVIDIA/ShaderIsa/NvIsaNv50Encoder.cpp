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

// NV50 encoder: the operand helpers and the arithmetic, logic, conversion and move instructions (ShaderIsa.Nv50Tesla.md), the program
// writer (nv50_emit) and the target patch.
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Writer.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSystemRegisters.hpp"

namespace hardware::nv_isa {

using namespace nv50_detail;

namespace {

// --- the constant words of the tables ---------------------------------------------------------------------------------------------------

// setSrcFileBits (the source-file bits) and the shared-memory size field.
constexpr uint64_t kFile24 = nv50_word("setSrcFileBits (shared field helper)", "mode is 0x20", "24", 0);
constexpr uint64_t kFile2423 = nv50_word("setSrcFileBits (shared field helper)", "mode is 0x09; if progType == Program::TYPE_GEOMETRY && src0.isIndirect(0)", "24:23", 0);
constexpr uint64_t kFile53 = uint64_t{nv50_word("setSrcFileBits (shared field helper)", "mode is 0x09; otherwise", "53", 1)} << 32;
constexpr uint64_t kFile23 = kFile2423 & ~kFile24;
static_assert(kFile24 == 0x01000000 && kFile23 == 0x00800000 && kFile53 == (uint64_t{1} << 53));

// The CVT word 1 for each (dType, sType) row of the CVT table, built at compile time from the rows.
constexpr uint32_t kTypeCount = 13;
struct CvtTable {
  uint32_t word[kTypeCount][kTypeCount] = {};
  bool present[kTypeCount][kTypeCount] = {};
  uint32_t rows = 0;
};

consteval Nv50Type cvt_type_at(const char* text) {
  struct Name { const char* name; Nv50Type type; };
  constexpr Name kNames[] = {{"TYPE_F64", Nv50Type::F64}, {"TYPE_S64", Nv50Type::S64}, {"TYPE_U64", Nv50Type::U64},
                             {"TYPE_F32", Nv50Type::F32}, {"TYPE_S32", Nv50Type::S32}, {"TYPE_U32", Nv50Type::U32},
                             {"TYPE_F16", Nv50Type::F16}, {"TYPE_S16", Nv50Type::S16}, {"TYPE_U16", Nv50Type::U16},
                             {"TYPE_S8", Nv50Type::S8},   {"TYPE_U8", Nv50Type::U8}};
  for (const Name& n : kNames) {
    if (sm70_detail::starts_with(text, n.name)) {
      const char after = text[sm70_detail::length(n.name)];
      if (after == ';' || after == 0) return n.type;
    }
  }
  sm70_detail::lookup_failed();
  return Nv50Type::None;
}

consteval CvtTable build_cvt() {
  CvtTable t;
  for (const Sm70Row& row : kNv50CodegenRows) {
    if (!sm70_detail::equal(row.instruction, "CVT") || !sm70_detail::starts_with(row.condition, "dType is TYPE_") ||
        !sm70_detail::equal(row.bits, "63:32")) {
      continue;
    }
    const char* at = row.condition + 9;   // past "dType is "
    const Nv50Type d = cvt_type_at(at);
    while (*at != 0 && !sm70_detail::starts_with(at, "; sType is ")) ++at;
    if (*at == 0) sm70_detail::lookup_failed();
    const Nv50Type s = cvt_type_at(at + 11);
    const uint32_t di = static_cast<uint32_t>(d), si = static_cast<uint32_t>(s);
    if (t.present[di][si] || !sm70_detail::starts_with(row.field, "word 1 = 0x")) sm70_detail::lookup_failed();
    t.word[di][si] = nv50_detail::hex_after(row.field);
    t.present[di][si] = true;
    ++t.rows;
  }
  return t;
}
constexpr CvtTable kCvt = build_cvt();
static_assert(kCvt.rows == 71, "every dType / sType row of the CVT table");

// roundMode_CVT.
constexpr uint64_t kCvtRndM = uint64_t{nv50_word("roundMode_CVT (shared field helper)", "rnd is ROUND_M", "49", 1)} << 32;
constexpr uint64_t kCvtRndP = uint64_t{nv50_word("roundMode_CVT (shared field helper)", "rnd is ROUND_P", "50", 1)} << 32;
constexpr uint64_t kCvtRndZ = uint64_t{nv50_word("roundMode_CVT (shared field helper)", "rnd is ROUND_Z", "50:49", 1)} << 32;
constexpr uint64_t kCvtRndI = uint64_t{nv50_word("roundMode_CVT (shared field helper)", "rnd is ROUND_NI", "59", 1)} << 32;
static_assert((uint64_t{nv50_word("roundMode_CVT (shared field helper)", "rnd is ROUND_ZI", "50:49, 59", 1)} << 32) == (kCvtRndZ | kCvtRndI));

uint64_t cvt_round(Nv50Round r) {
  switch (r) {
    case Nv50Round::N: return 0;
    case Nv50Round::M: return kCvtRndM;
    case Nv50Round::P: return kCvtRndP;
    case Nv50Round::Z: return kCvtRndZ;
    case Nv50Round::NI: return kCvtRndI;
    case Nv50Round::MI: return kCvtRndM | kCvtRndI;
    case Nv50Round::PI: return kCvtRndP | kCvtRndI;
    case Nv50Round::ZI: return kCvtRndZ | kCvtRndI;
  }
  return 0;
}
bool integral_round(Nv50Round r) { return r == Nv50Round::NI || r == Nv50Round::MI || r == Nv50Round::PI || r == Nv50Round::ZI; }

constexpr uint64_t word64(uint32_t w0, uint32_t w1) { return uint64_t{w0} | (uint64_t{w1} << 32); }

// --- the operations ---------------------------------------------------------------------------------------------------------------------

constexpr uint64_t kLong = uint64_t{1} << kLongBit;

// A short (Form_MUL) instruction: dst and sources GPR 0-63, no guard, flags, carry or join; `count` sources.
bool short_operands(const Nv50Instr& i, uint32_t count) {
  if (!Encoding::unguarded(i) || i.join || i.dst.file != Nv50File::Gpr || i.dst.reg > 63) return false;
  for (uint32_t k = 0; k < count; ++k) {
    if (i.src[k].file != Nv50File::Gpr || i.src[k].reg > 63) return false;
  }
  for (uint32_t k = count; k < 3; ++k) {
    if (i.src[k].file != Nv50File::None) return false;
  }
  return true;
}

// The short form: the constant, the 6-bit fields and the modifier bits (bit -> set).
struct ShortBits {
  uint32_t constant = 0;
  uint32_t flags = 0;   // modifier bits to set
};
bool write_short(const Nv50Instr& i, uint32_t count, ShortBits bits, Nv50Encoded* out) {
  Writer w(32);
  w.preset(bits.constant);
  uint32_t f = bits.flags;
  while (f != 0) {
    w.flag(static_cast<uint32_t>(__builtin_ctz(f)), true);
    f &= f - 1;
  }
  w.field(kDstBit, 6, i.dst.reg);
  if (count > 0) w.field(kSlot0, 6, i.src[0].reg);
  if (count > 1) w.field(kSlot1, 6, i.src[1].reg);
  if (!w.good()) return false;
  out->short_word = static_cast<uint32_t>(w.bits.low());
  out->layout.short_form = true;
  return true;
}

uint32_t mask_bit(uint32_t bit, bool v) { return v ? (1u << bit) : 0u; }

// The end of every long encode: the join bit, the checks, the layout facts.
Nv50Status long_done(const Nv50Instr& i, Writer& w, bool immediate_form, Nv50Encoded* out) {
  if (i.join) {
    if (immediate_form) [[unlikely]] return Nv50Status::BadOperand;
    w.flag(kJoinBit, true);
  }
  const Nv50Status s = finish(w);
  if (s != Nv50Status::Ok) [[unlikely]] return s;
  out->long_word = w.bits.low();
  out->layout.immediate = immediate_form;
  out->layout.join = i.join;
  out->layout.predicated = !i.guard.is_always();
  return Nv50Status::Ok;
}

// The immediate form's restrictions (no guard, no flags, 6-bit destination).
Nv50Status imm_checks(const Nv50Instr& i, uint32_t dst_bits = 6) {
  if (!i.guard.is_always() || i.flags_write || i.join) [[unlikely]] return Nv50Status::BadOperand;
  if (i.dst.file != Nv50File::Gpr) [[unlikely]] return Nv50Status::BadOperand;
  if (i.dst.reg >= (1u << dst_bits) || (dst_bits == 7 && i.dst.reg == kDiscard)) [[unlikely]] return Nv50Status::BadRegister;
  if (!Encoding::plain(i.dst)) [[unlikely]] return Nv50Status::BadModifier;
  return Nv50Status::Ok;
}

#define NV50_TRY(expr)                                         \
  do {                                                         \
    const Nv50Status status_ = (expr);                         \
    if (status_ != Nv50Status::Ok) [[unlikely]] return status_; \
  } while (0)

// Form_MAD / Form_ADD: bit 0, FlagsRd, FlagsWr, setDst, the sources.
Nv50Status long_form(const Encoding& e, const Nv50Instr& i, Writer& w, Enc enc, uint32_t count, uint32_t dst_pair, uint32_t scale1,
                     uint32_t scale2, uint32_t src_pair) {
  NV50_TRY(Encoding::flags_rd(i, w));
  NV50_TRY(Encoding::flags_wr(i, w));
  NV50_TRY(e.dst(i.dst, w, 7, dst_pair));
  return e.sources(i, w, enc, count, scale1, scale2, src_pair);
}

// --- FADD / DADD / UADD --------------------------------------------------------------------------------------------------------------------

Nv50Status float_add(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  const bool sub = i.op == Nv50Op::Sub;
  const bool neg0 = i.src[0].neg, neg1 = i.src[1].neg != sub;
  if (i.carry_in || i.src[2].file != Nv50File::None) [[unlikely]] return Nv50Status::BadOperand;
  if (i.src[0].abs || i.src[1].abs || i.src[0].invert || i.src[1].invert) [[unlikely]] return Nv50Status::BadModifier;
  if (i.dtype != Nv50Type::F32 || i.stype != Nv50Type::F32) [[unlikely]] return Nv50Status::BadOperand;
  const bool z = i.rnd == Nv50Round::Z;
  if (i.rnd != Nv50Round::N && !z) [[unlikely]] return Nv50Status::BadModifier;
  constexpr uint32_t kOp = nv50_word("FADD", "always", "31:0", 0);
  if (i.src[1].file == Nv50File::Immediate) {
    if (z) [[unlikely]] return Nv50Status::BadModifier;   // the immediate form has no rounding field
    NV50_TRY(imm_checks(i));
    Writer w(64);
    w.preset(word64(kOp | static_cast<uint32_t>(kLong), 0) | kImmediateForm);
    w.flag(nv50_position("FADD", "if src1.getFile() == FILE_IMMEDIATE", "15+", "neg0"), neg0);
    w.flag(nv50_position("FADD", "if src1.getFile() == FILE_IMMEDIATE", "22+", "neg1"), neg1);
    w.flag(nv50_bit("FADD", "if src1.getFile() == FILE_IMMEDIATE; if saturate", "8"), i.sat);
    w.field(kDstBit, 6, i.dst.reg);
    NV50_TRY(e.sources(i, w, Enc::Imm, 2, 4, 4));
    return long_done(i, w, true, out);
  }
  Writer w(64);
  w.preset(word64(kOp | static_cast<uint32_t>(kLong), nv50_word("FADD", "else if encSize == 8", "63:32", 1)));
  w.flag(nv50_position("FADD", "else if encSize == 8", "58+", "neg0"), neg0);
  w.flag(nv50_position("FADD", "else if encSize == 8", "59+", "neg1"), neg1);
  w.flag(nv50_bit("FADD", "else if encSize == 8; if saturate", "61"), i.sat);
  // Rounding (envydis [af32r], 17:16: rn 0, rz 3); slot 1 is free in the add form.
  if (z) w.field(16, 2, nv50_envydis_value("af32r", "`rz`") >> 16);
  NV50_TRY(long_form(e, i, w, Enc::LongAlt, 2, 1, 4, 4, 1));
  NV50_TRY(long_done(i, w, false, out));
  if (!z && short_operands(i, 2)) {
    ShortBits b{kOp, mask_bit(nv50_position("FADD", "otherwise", "15+", "neg0"), neg0) |
                         mask_bit(nv50_position("FADD", "otherwise", "22+", "neg1"), neg1) |
                         mask_bit(nv50_bit("FADD", "otherwise; if saturate", "8"), i.sat)};
    (void)write_short(i, 2, b, out);
  }
  return Nv50Status::Ok;
}

Nv50Status double_add(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  if (!e.encoder().fp64()) [[unlikely]] return Nv50Status::WrongGeneration;
  if (i.dtype != Nv50Type::F64 || i.stype != Nv50Type::F64 || i.sat || i.carry_in) [[unlikely]] return Nv50Status::BadOperand;
  if (i.src[0].abs || i.src[1].abs || i.src[0].invert || i.src[1].invert) [[unlikely]] return Nv50Status::BadModifier;
  const bool neg1 = i.src[1].neg != (i.op == Nv50Op::Sub);
  if (integral_round(i.rnd)) [[unlikely]] return Nv50Status::BadModifier;
  Writer w(64);
  w.preset(word64(nv50_word("DADD", "always", "31:0", 0) | static_cast<uint32_t>(kLong), nv50_word("DADD", "always", "63:32", 1)));
  w.flag(nv50_position("DADD", "always", "58+", "neg0"), i.src[0].neg);
  w.flag(nv50_position("DADD", "always", "59+", "neg1"), neg1);
  // Rounding (envydis [af64r], 17:16: rn 0, rm 1, rp 2, rz 3).
  const uint64_t rnd[] = {0, nv50_envydis_value("af64r", "`rm`"), nv50_envydis_value("af64r", "`rp`"), nv50_envydis_value("af64r", "`rz`")};
  w.preset(rnd[static_cast<uint32_t>(i.rnd)]);
  NV50_TRY(long_form(e, i, w, Enc::LongAlt, 2, 2, 4, 4, 2));
  return long_done(i, w, false, out);
}

Nv50Status int_add(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  const uint32_t bytes = type_bytes(i.dtype);
  if ((bytes != 2 && bytes != 4) || is_float(i.dtype) || i.sat || i.rnd != Nv50Round::N) [[unlikely]] return Nv50Status::BadOperand;
  const bool sub = i.op == Nv50Op::Sub;
  const bool neg0 = i.src[0].neg, neg1 = i.src[1].neg != sub;
  if (i.src[0].abs || i.src[1].abs || i.src[0].invert || (i.src[1].invert && i.src[1].file != Nv50File::Immediate) || (neg0 && neg1) ||
      (i.carry_in && (neg0 || neg1)) || i.src[2].file != Nv50File::None) [[unlikely]] {
    return Nv50Status::BadModifier;   // add, sub, subr, addc: 28 / 22 encode one of them
  }
  const uint32_t neg0_bit = nv50_position("UADD", "always", "28+", "neg0"), neg1_bit = nv50_position("UADD", "always", "22+", "neg1");
  const uint64_t carry = nv50_word("UADD", "if flagsSrc >= 0", "22, 28", 0);
  constexpr uint32_t kOp = nv50_word("UADD", "always", "31:0", 0);
  const uint32_t size32 = bytes == 2 ? 0 : 0x00008000u;   // "(typeSizeof(dType) == 2) ? 0 : 0x00008000"
  if (i.src[1].file == Nv50File::Immediate) {
    // The carry of the immediate form is $c0 (envydis [addc0]): no register field.
    if (i.carry_in && i.carry_reg != 0) [[unlikely]] return Nv50Status::BadOperand;
    NV50_TRY(imm_checks(i));
    Writer w(64);
    w.preset(word64(kOp | size32 | static_cast<uint32_t>(kLong), 0) | kImmediateForm | (i.carry_in ? carry : 0));
    w.flag(neg0_bit, neg0);
    w.flag(neg1_bit, neg1);
    w.field(kDstBit, 6, i.dst.reg);
    Nv50Instr plain = i;
    plain.src[1].neg = false;
    NV50_TRY(e.sources(plain, w, Enc::Imm, 2, bytes, bytes));
    return long_done(i, w, true, out);
  }
  Writer w(64);
  w.preset(word64(kOp | static_cast<uint32_t>(kLong), bytes == 2 ? 0 : nv50_word("UADD", "else if encSize == 8", "63:32", 1)) |
           (i.carry_in ? carry : 0));
  w.flag(neg0_bit, neg0);
  w.flag(neg1_bit, neg1);
  NV50_TRY(long_form(e, i, w, Enc::LongAlt, 2, 1, bytes, bytes, 1));
  NV50_TRY(long_done(i, w, false, out));
  if (short_operands(i, 2)) {
    (void)write_short(i, 2, ShortBits{kOp | size32, mask_bit(neg0_bit, neg0) | mask_bit(neg1_bit, neg1)}, out);
  }
  return Nv50Status::Ok;
}

// --- FMUL / DMUL / IMUL ----------------------------------------------------------------------------------------------------------------------

Nv50Status float_mul(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  if (i.dtype != Nv50Type::F32 || i.stype != Nv50Type::F32 || i.carry_in || i.src[2].file != Nv50File::None) [[unlikely]] {
    return Nv50Status::BadOperand;
  }
  if (i.src[0].abs || i.src[1].abs || i.src[0].invert || i.src[1].invert) [[unlikely]] return Nv50Status::BadModifier;
  const bool neg = i.src[0].neg != i.src[1].neg;
  const bool z = i.rnd == Nv50Round::Z;
  if (i.rnd != Nv50Round::N && !z) [[unlikely]] return Nv50Status::BadModifier;
  constexpr uint32_t kOp = nv50_word("FMUL", "always", "31:0", 0);
  const uint32_t neg15 = nv50_bit("FMUL", "otherwise; if neg", "15"), sat8 = nv50_bit("FMUL", "otherwise; if saturate", "8");
  if (i.src[1].file == Nv50File::Immediate) {
    if (z) [[unlikely]] return Nv50Status::BadModifier;
    NV50_TRY(imm_checks(i));
    Writer w(64);
    w.preset(word64(kOp | static_cast<uint32_t>(kLong), 0) | kImmediateForm);
    w.flag(nv50_bit("FMUL", "if src1.getFile() == FILE_IMMEDIATE; if neg", "15"), neg);
    w.flag(nv50_bit("FMUL", "if src1.getFile() == FILE_IMMEDIATE; if saturate", "8"), i.sat);
    w.field(kDstBit, 6, i.dst.reg);
    NV50_TRY(e.sources(i, w, Enc::Imm, 2, 4, 4));
    return long_done(i, w, true, out);
  }
  Writer w(64);
  w.preset(word64(kOp | static_cast<uint32_t>(kLong), z ? 0x0000c000u : 0));   // "rnd == ROUND_Z ? 0x0000c000 : 0"
  static_assert(nv50_detail::hex_after(nv50_row("FMUL", "else if encSize == 8", "63:32").field) == 0x0000c000u);
  w.flag(nv50_bit("FMUL", "else if encSize == 8; if neg", "59"), neg);
  w.flag(nv50_bit("FMUL", "else if encSize == 8; if saturate", "52"), i.sat);
  NV50_TRY(long_form(e, i, w, Enc::Long, 2, 1, 4, 4, 1));
  NV50_TRY(long_done(i, w, false, out));
  if (!z && short_operands(i, 2)) (void)write_short(i, 2, ShortBits{kOp, mask_bit(neg15, neg) | mask_bit(sat8, i.sat)}, out);
  return Nv50Status::Ok;
}

Nv50Status double_mul(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  if (!e.encoder().fp64()) [[unlikely]] return Nv50Status::WrongGeneration;
  if (i.dtype != Nv50Type::F64 || i.stype != Nv50Type::F64 || i.sat || i.carry_in || i.src[2].file != Nv50File::None) [[unlikely]] {
    return Nv50Status::BadOperand;
  }
  if (i.src[0].abs || i.src[1].abs || i.src[0].invert || i.src[1].invert || integral_round(i.rnd)) [[unlikely]] return Nv50Status::BadModifier;
  Writer w(64);
  w.preset(word64(nv50_word("DMUL", "always", "31:0", 0) | static_cast<uint32_t>(kLong), nv50_word("DMUL", "always", "63:32", 1)) |
           cvt_round(i.rnd));
  // The product negate: codegen sets bit 59, which envydis' DMUL does not read (it has [m1neg] at 58 only). The two disagree and neither
  // has been checked here, so a negated DMUL is refused; the backend negates through DFMA ([m1neg] at 58 in both) or a DADD.
  static_assert(nv50_bit("DMUL", "if neg", "59") == 59 && nv50_envydis_value("m1neg", "`neg`") == (uint64_t{1} << 58));
  if (i.src[0].neg != i.src[1].neg) [[unlikely]] return Nv50Status::BadModifier;
  NV50_TRY(long_form(e, i, w, Enc::Long, 2, 2, 4, 4, 2));
  return long_done(i, w, false, out);
}

Nv50Status int_mul(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  // 16 x 16 -> 32: the sources are 16-bit halves, the destination a 32-bit register.
  if ((i.stype != Nv50Type::U16 && i.stype != Nv50Type::S16) || type_bytes(i.dtype) != 4 || i.sat || i.carry_in ||
      i.rnd != Nv50Round::N || i.src[2].file != Nv50File::None) [[unlikely]] {
    return Nv50Status::BadOperand;
  }
  if (!Encoding::plain(i.src[0]) || !Encoding::plain(i.src[1])) [[unlikely]] return Nv50Status::BadModifier;
  const bool s16 = i.stype == Nv50Type::S16;
  constexpr uint32_t kOp = nv50_word("IMUL", "always", "31:0", 0);
  const uint32_t signs = s16 ? nv50_word("IMUL", "otherwise; if sType == TYPE_S16", "8, 15", 0) : 0;
  if (i.src[1].file == Nv50File::Immediate) {
    NV50_TRY(imm_checks(i));
    Writer w(64);
    w.preset(word64(kOp | signs | static_cast<uint32_t>(kLong), 0) | kImmediateForm);
    w.field(kDstBit, 6, i.dst.reg);
    NV50_TRY(e.sources(i, w, Enc::Imm, 2, 2, 2));
    return long_done(i, w, true, out);
  }
  Writer w(64);
  w.preset(word64(kOp | static_cast<uint32_t>(kLong), s16 ? 0x0000c000u : 0));   // "(sType == TYPE_S16) ? (0x8000 | 0x4000) : 0x0000"
  NV50_TRY(long_form(e, i, w, Enc::Long, 2, 1, 2, 2, 1));
  NV50_TRY(long_done(i, w, false, out));
  if (short_operands(i, 2)) (void)write_short(i, 2, ShortBits{kOp | signs, 0}, out);
  return Nv50Status::Ok;
}

// --- FMAD / DMAD / IMAD ----------------------------------------------------------------------------------------------------------------------

bool same_register(const Nv50Operand& a, const Nv50Operand& b) { return a.file == Nv50File::Gpr && b.file == Nv50File::Gpr && a.reg == b.reg; }

Nv50Status float_mad(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  if (i.dtype != Nv50Type::F32 || i.stype != Nv50Type::F32 || i.carry_in) [[unlikely]] return Nv50Status::BadOperand;
  for (const Nv50Operand& s : i.src) {
    if (s.abs || s.invert) [[unlikely]] return Nv50Status::BadModifier;
  }
  if (i.rnd != Nv50Round::N) [[unlikely]] return Nv50Status::BadModifier;
  const bool neg_mul = i.src[0].neg != i.src[1].neg, neg_add = i.src[2].neg;
  constexpr uint32_t kOp = nv50_word("FMAD", "always", "31:0", 0);
  const uint32_t mul15 = nv50_position("FMAD", "else if encSize == 4", "15+", "neg_mul");
  const uint32_t add22 = nv50_position("FMAD", "else if encSize == 4", "22+", "neg_add");
  const uint32_t sat8 = nv50_bit("FMAD", "else if encSize == 4; if saturate", "8");
  if (i.src[1].file == Nv50File::Immediate) {
    // The third source of the immediate form is the destination (envydis [i]).
    if (!same_register(i.src[2], i.dst)) [[unlikely]] return Nv50Status::BadOperand;
    NV50_TRY(imm_checks(i));
    Writer w(64);
    w.preset(word64(kOp | static_cast<uint32_t>(kLong), 0) | kImmediateForm);
    w.flag(nv50_position("FMAD", "if src1.getFile() == FILE_IMMEDIATE", "15+", "neg_mul"), neg_mul);
    w.flag(nv50_position("FMAD", "if src1.getFile() == FILE_IMMEDIATE", "22+", "neg_add"), neg_add);
    w.flag(nv50_bit("FMAD", "if src1.getFile() == FILE_IMMEDIATE; if saturate", "8"), i.sat);
    w.field(kDstBit, 6, i.dst.reg);
    Nv50Instr two = i;
    two.src[2] = Nv50Operand::none();
    NV50_TRY(e.sources(two, w, Enc::Imm, 2, 4, 4));
    return long_done(i, w, true, out);
  }
  Writer w(64);
  w.preset(word64(kOp | static_cast<uint32_t>(kLong), 0));
  static_assert(sm70_detail::equal(nv50_row("FMAD", "otherwise", "63:32").field, "word 1 = neg_mul << 26"));
  w.flag(32 + 26, neg_mul);
  w.flag(nv50_position("FMAD", "otherwise", "59+", "neg_add"), neg_add);
  w.flag(nv50_bit("FMAD", "otherwise; if saturate", "61"), i.sat);
  NV50_TRY(long_form(e, i, w, Enc::Long, 3, 1, 4, 4, 1));
  NV50_TRY(long_done(i, w, false, out));
  if (same_register(i.src[2], i.dst) && short_operands(i, 2 + 1)) {
    (void)write_short(i, 2, ShortBits{kOp, mask_bit(mul15, neg_mul) | mask_bit(add22, neg_add) | mask_bit(sat8, i.sat)}, out);
  }
  return Nv50Status::Ok;
}

Nv50Status double_mad(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  if (!e.encoder().fp64()) [[unlikely]] return Nv50Status::WrongGeneration;
  if (i.dtype != Nv50Type::F64 || i.stype != Nv50Type::F64 || i.sat || i.carry_in) [[unlikely]] return Nv50Status::BadOperand;
  for (const Nv50Operand& s : i.src) {
    if (s.abs || s.invert) [[unlikely]] return Nv50Status::BadModifier;
  }
  if (integral_round(i.rnd)) [[unlikely]] return Nv50Status::BadModifier;
  const uint64_t m = nv50_mask("roundMode_MAD (shared field helper)", "rnd is ROUND_M", "54");
  const uint64_t p = nv50_mask("roundMode_MAD (shared field helper)", "rnd is ROUND_P", "55");
  const uint64_t z = nv50_mask("roundMode_MAD (shared field helper)", "rnd is ROUND_Z", "55:54");
  const uint64_t rnd[] = {0, m, p, z};
  Writer w(64);
  w.preset(word64(nv50_word("DMAD", "always", "31:0", 0) | static_cast<uint32_t>(kLong), nv50_word("DMAD", "always", "63:32", 1)) |
           rnd[static_cast<uint32_t>(i.rnd)]);
  w.flag(nv50_position("DMAD", "always", "58+", "neg_mul"), i.src[0].neg != i.src[1].neg);
  w.flag(nv50_position("DMAD", "always", "59+", "neg_add"), i.src[2].neg);
  NV50_TRY(long_form(e, i, w, Enc::Long, 3, 2, 4, 4, 2));
  return long_done(i, w, false, out);
}

Nv50Status int_mad(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  // 16 x 16 + 32: sources 0 and 1 are halves, source 2 and the destination 32-bit registers.
  if ((i.stype != Nv50Type::U16 && i.stype != Nv50Type::S16) || type_bytes(i.dtype) != 4 || i.rnd != Nv50Round::N) [[unlikely]] {
    return Nv50Status::BadOperand;
  }
  for (const Nv50Operand& s : i.src) {
    if (!Encoding::plain(s)) [[unlikely]] return Nv50Status::BadModifier;
  }
  const bool sgn = i.stype == Nv50Type::S16;
  if (i.sat && !sgn) [[unlikely]] return Nv50Status::BadModifier;
  const uint32_t mode = !sgn ? 0 : i.sat ? 2 : 1;
  const uint32_t mode_bits = ((mode & 1) << 8) | ((mode & 2) << 14);   // "(mode & 1) << 8 | (mode & 2) << 14"
  constexpr uint32_t kOp = nv50_word("IMAD", "always", "31:0", 0);
  const uint64_t carry = nv50_word("IMAD", "else if encSize == 4; if flagsSrc >= 0", "22, 28", 0);
  if (i.src[1].file == Nv50File::Immediate) {
    if (!same_register(i.src[2], i.dst) || (i.carry_in && i.carry_reg != 0)) [[unlikely]] return Nv50Status::BadOperand;
    NV50_TRY(imm_checks(i));
    Writer w(64);
    w.preset(word64(kOp | mode_bits | static_cast<uint32_t>(kLong), 0) | kImmediateForm | (i.carry_in ? carry : 0));
    w.field(kDstBit, 6, i.dst.reg);
    Nv50Instr two = i;
    two.src[2] = Nv50Operand::none();
    NV50_TRY(e.sources(two, w, Enc::Imm, 2, 2, 2));
    return long_done(i, w, true, out);
  }
  Writer w(64);
  const uint64_t long_carry = nv50_mask("IMAD", "otherwise; if flagsSrc >= 0", "59:58");
  w.preset(word64(kOp | static_cast<uint32_t>(kLong), mode << 29) | (i.carry_in ? long_carry : 0));   // "word 1 = mode << 29"
  NV50_TRY(long_form(e, i, w, Enc::Long, 3, 1, 2, 4, 1));
  NV50_TRY(long_done(i, w, false, out));
  if (same_register(i.src[2], i.dst) && short_operands(i, 3)) (void)write_short(i, 2, ShortBits{kOp | mode_bits, 0}, out);
  return Nv50Status::Ok;
}

// --- ISAD ------------------------------------------------------------------------------------------------------------------------------------

Nv50Status int_sad(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  uint32_t long1 = 0, short0 = 0;
  switch (i.stype) {
    case Nv50Type::U32:
      long1 = nv50_word("ISAD", "if encSize == 8; sType is TYPE_U32", "63:32", 1);
      short0 = nv50_word("ISAD", "otherwise; sType is TYPE_U32", "31:0", 0);
      break;
    case Nv50Type::S32:
      long1 = nv50_word("ISAD", "if encSize == 8; sType is TYPE_S32", "63:32", 1);
      short0 = nv50_word("ISAD", "otherwise; sType is TYPE_S32", "31:0", 0);
      break;
    case Nv50Type::U16:
      long1 = nv50_word("ISAD", "if encSize == 8; sType is TYPE_U16", "63:32", 1);
      short0 = nv50_word("ISAD", "otherwise; sType is TYPE_U16", "31:0", 0);
      break;
    case Nv50Type::S16:
      long1 = nv50_word("ISAD", "if encSize == 8; sType is TYPE_S16", "63:32", 1);
      short0 = nv50_word("ISAD", "otherwise; sType is TYPE_S16", "31:0", 0);
      break;
    default: return Nv50Status::BadOperand;
  }
  if (type_bytes(i.dtype) != 4 || i.sat || i.carry_in || i.rnd != Nv50Round::N) [[unlikely]] return Nv50Status::BadOperand;
  for (const Nv50Operand& s : i.src) {
    if (!Encoding::plain(s)) [[unlikely]] return Nv50Status::BadModifier;
  }
  const uint32_t scale = type_bytes(i.stype);
  Writer w(64);
  w.preset(word64(nv50_word("ISAD", "if encSize == 8", "31:0", 0) | static_cast<uint32_t>(kLong), long1));
  NV50_TRY(long_form(e, i, w, Enc::Long, 3, 1, scale, 4, 1));
  NV50_TRY(long_done(i, w, false, out));
  if (same_register(i.src[2], i.dst) && short_operands(i, 3)) (void)write_short(i, 2, ShortBits{short0, 0}, out);
  return Nv50Status::Ok;
}

// --- MIN / MAX, SET --------------------------------------------------------------------------------------------------------------------------

// The float source modifiers of MINMAX, SET, PreOp and SFN: abs at 52 / 51, neg at 58 / 59.
struct FloatMods {
  uint32_t abs0, neg0, abs1, neg1;
};
void float_mods(Writer& w, const Nv50Instr& i, FloatMods m, uint32_t count) {
  w.flag(m.abs0, i.src[0].abs);
  w.flag(m.neg0, i.src[0].neg);
  if (count > 1) {
    w.flag(m.abs1, i.src[1].abs);
    w.flag(m.neg1, i.src[1].neg);
  }
}

Nv50Status min_max(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  const bool min = i.op == Nv50Op::Min;
  const Nv50Type t = i.dtype;
  if (i.stype != t || i.sat || i.carry_in || i.rnd != Nv50Round::N || i.src[2].file != Nv50File::None) [[unlikely]] return Nv50Status::BadOperand;
  if (i.src[0].invert || i.src[1].invert) [[unlikely]] return Nv50Status::BadModifier;
  const FloatMods mods{nv50_position("MINMAX", "always", "52+", "src0.mod.abs()"), nv50_position("MINMAX", "always", "58+", "src0.mod.neg()"),
                       nv50_position("MINMAX", "always", "51+", "src1.mod.abs()"), nv50_position("MINMAX", "always", "59+", "src1.mod.neg()")};
  uint32_t w0 = 0, w1 = 0;
  uint32_t pair = 1, scale = 4;
  if (t == Nv50Type::F64) {
    if (!e.encoder().fp64()) [[unlikely]] return Nv50Status::WrongGeneration;
    w0 = nv50_word("MINMAX", "if dType == TYPE_F64", "31:0", 0);
    w1 = min ? 0xa0000000u : 0xc0000000u;   // "(op == OP_MIN) ? 0xa0000000 : 0xc0000000"
    static_assert(nv50_detail::hex_after(nv50_row("MINMAX", "if dType == TYPE_F64", "63:32").field) == 0xa0000000u);
    pair = 2;
  } else {
    w0 = nv50_word("MINMAX", "otherwise", "31:0", 0);
    w1 = nv50_word("MINMAX", "otherwise", "63:32", 1);
    if (min) w1 |= nv50_word("MINMAX", "otherwise; if op == OP_MIN", "61", 1);
    switch (t) {
      case Nv50Type::F32: w0 |= nv50_word("MINMAX", "otherwise; dType is TYPE_F32", "31", 0); break;
      case Nv50Type::S32: w1 |= nv50_word("MINMAX", "otherwise; dType is TYPE_S32", "59:58, 63", 1); break;
      case Nv50Type::U32: w1 |= nv50_word("MINMAX", "otherwise; dType is TYPE_U32", "58, 63", 1); break;
      case Nv50Type::S16:
        // The codegen row sets only bit 63, which leaves the operation unsigned; the sign is envydis' [lm2us16] bit 59.
        w1 |= nv50_word("MINMAX", "otherwise; dType is TYPE_S16", "63", 1) | static_cast<uint32_t>(nv50_envydis_value("lm2us16", "`s16`") >> 32);
        scale = 2;
        break;
      case Nv50Type::U16: scale = 2; break;
      default: return Nv50Status::BadOperand;
    }
  }
  if (!is_float(t) && (i.src[0].neg || i.src[0].abs || i.src[1].neg || i.src[1].abs)) [[unlikely]] return Nv50Status::BadModifier;
  Writer w(64);
  w.preset(word64(w0 | static_cast<uint32_t>(kLong), w1));
  if (is_float(t)) float_mods(w, i, mods, 2);
  NV50_TRY(long_form(e, i, w, Enc::Long, 2, pair, scale, scale, pair));
  return long_done(i, w, false, out);
}

Nv50Status set(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  const Nv50Type t = i.stype;
  if (i.sat || i.carry_in || i.rnd != Nv50Round::N || i.src[2].file != Nv50File::None) [[unlikely]] return Nv50Status::BadOperand;
  if (i.src[0].invert || i.src[1].invert) [[unlikely]] return Nv50Status::BadModifier;
  uint32_t w0 = nv50_word("SET", "always", "31:0", 0), w1 = nv50_word("SET", "always", "63:32", 1);
  uint32_t pair = 1, scale = 4;
  switch (t) {
    case Nv50Type::F64:
      if (!e.encoder().fp64()) [[unlikely]] return Nv50Status::WrongGeneration;
      w0 = nv50_word("SET", "sType is TYPE_F64", "31:0", 0);
      w1 = nv50_word("SET", "sType is TYPE_F64", "63:32", 1);
      pair = 2;
      break;
    case Nv50Type::F32: w0 |= nv50_word("SET", "sType is TYPE_F32", "31", 0); break;
    case Nv50Type::S32: w1 |= nv50_word("SET", "sType is TYPE_S32", "59:58", 1); break;
    case Nv50Type::U32: w1 |= nv50_word("SET", "sType is TYPE_U32", "58", 1); break;
    case Nv50Type::S16: w1 |= nv50_word("SET", "sType is TYPE_S16", "59", 1); scale = 2; break;
    case Nv50Type::U16: scale = 2; break;
    default: return Nv50Status::BadOperand;
  }
  // The comparison (CondCode, at 32 + 14): float 4 bits (49:46, unordered kept), integer 3 bits ("enc &= ~0x8").
  uint32_t cond = static_cast<uint32_t>(i.cond);
  if (cond > 0xf || !valid_condition(i.cond)) [[unlikely]] return Nv50Status::OutOfRange;
  if (!is_float(t)) cond &= ~0x8u;
  if (!is_float(t) && (i.src[0].neg || i.src[0].abs || i.src[1].neg || i.src[1].abs)) [[unlikely]] return Nv50Status::BadModifier;
  // A 16-bit comparison writes a 16-bit half; the others a 32-bit register.
  Writer w(64);
  w.preset(word64(w0 | static_cast<uint32_t>(kLong), w1));
  w.field(32 + 14, is_float(t) ? 4 : 3, cond);
  if (is_float(t)) {
    w.flag(nv50_bit("SET", "if src0.mod.neg()", "58"), i.src[0].neg);
    w.flag(nv50_bit("SET", "if src1.mod.neg()", "59"), i.src[1].neg);
    w.flag(nv50_bit("SET", "if src0.mod.abs()", "52"), i.src[0].abs);
    w.flag(nv50_bit("SET", "if src1.mod.abs()", "51"), i.src[1].abs);
  }
  NV50_TRY(long_form(e, i, w, Enc::Long, 2, 1, scale, scale, pair));
  return long_done(i, w, false, out);
}

// --- CVT -------------------------------------------------------------------------------------------------------------------------------------

uint32_t register_pair(Nv50Type t) {
  const uint32_t b = type_bytes(t);
  return b == 8 ? 2 : 1;
}

Nv50Status cvt(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  const uint32_t d = static_cast<uint32_t>(i.dtype), s = static_cast<uint32_t>(i.stype);
  if (d >= kTypeCount || s >= kTypeCount || !kCvt.present[d][s]) [[unlikely]] return Nv50Status::BadOperand;
  const bool f64 = i.dtype == Nv50Type::F64 || i.stype == Nv50Type::F64 || type_bytes(i.dtype) == 8 || type_bytes(i.stype) == 8;
  if (f64 && !e.encoder().fp64()) [[unlikely]] return Nv50Status::WrongGeneration;   // envydis: fmask FP64
  if (i.carry_in || i.src[1].file != Nv50File::None || i.src[2].file != Nv50File::None || i.src[0].invert) [[unlikely]] {
    return Nv50Status::BadOperand;
  }
  // Rounding: to an integral value only between floats; the integer destinations have no saturation (envydis [s35sat] is on the float
  // destinations only).
  const bool f2f = is_float(i.dtype) && is_float(i.stype);
  if (integral_round(i.rnd) && !f2f) [[unlikely]] return Nv50Status::BadModifier;
  // An integer-to-integer conversion has no rounding field (envydis decodes no [cvtrnd] / [cvtrint] there; roundMode_CVT's bits would be
  // left unread).
  if (!is_float(i.dtype) && !is_float(i.stype) && i.rnd != Nv50Round::N) [[unlikely]] return Nv50Status::BadModifier;
  // Between floats the rounding a conversion has depends on the sizes (envydis): a narrowing one rounds to the narrower format (rn, rm, rp,
  // rz), a same-size one only to an integral value (rni ... rzi: floor, ceil, trunc), a widening one is exact and has none.
  if (f2f) {
    const uint32_t db = type_bytes(i.dtype), sb = type_bytes(i.stype);
    const bool ok = db < sb ? !integral_round(i.rnd) : db == sb ? (i.rnd == Nv50Round::N || integral_round(i.rnd)) : i.rnd == Nv50Round::N;
    if (!ok) [[unlikely]] return Nv50Status::BadModifier;
  }
  // Codegen's byte destinations from F16 (word 1 0x80080000 / 0x88080000) set bit 51, which envydis reads only for integer sources; the
  // unit refuses them (the backend converts to 16 bits first).
  if (i.stype == Nv50Type::F16 && type_bytes(i.dtype) == 1) [[unlikely]] return Nv50Status::BadOperand;
  if (i.sat && !is_float(i.dtype)) [[unlikely]] return Nv50Status::BadModifier;
  const bool byte_source = type_bytes(i.stype) == 1;
  if (i.source_full_register && !byte_source) [[unlikely]] return Nv50Status::BadOperand;
  Writer w(64);
  uint64_t constant = word64(nv50_word("CVT", "always", "31:0", 0) | static_cast<uint32_t>(kLong), kCvt.word[d][s]) | cvt_round(i.rnd);
  if (i.source_full_register) constant |= uint64_t{nv50_word("CVT", "if typeSizeof(sType) == 1 && src0->reg.size == 4", "46", 1)} << 32;
  // A rounding bit that the type word already uses (the integer destinations' 59) is not a rounding mode of that conversion.
  if (((cvt_round(i.rnd) >> 32) & kCvt.word[d][s]) != 0) [[unlikely]] return Nv50Status::BadModifier;
  w.preset(constant);
  w.flag(nv50_bit("CVT", "op is OP_ABS", "52"), i.src[0].abs);
  w.flag(nv50_bit("CVT", "if saturate", "51"), i.sat);
  // 6.7: the source negate flips bit 61, the bit the NEG operation sets.
  w.flag(nv50_bit("CVT", "op is OP_NEG", "61"), i.src[0].neg);
  NV50_TRY(Encoding::flags_rd(i, w));
  NV50_TRY(Encoding::flags_wr(i, w));
  NV50_TRY(e.dst(i.dst, w, 7, register_pair(i.dtype)));
  Nv50Instr one = i;
  one.src[0].neg = one.src[0].abs = false;
  NV50_TRY(e.sources(one, w, Enc::Long, 1, 4, 4, register_pair(i.stype)));
  return long_done(i, w, false, out);
}

// --- PRESIN / PREEX2, SFN --------------------------------------------------------------------------------------------------------------------

Nv50Status pre_op(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  if (i.dtype != Nv50Type::F32 || i.stype != Nv50Type::F32 || i.sat || i.carry_in || i.rnd != Nv50Round::N || i.src[0].invert ||
      i.src[1].file != Nv50File::None || i.src[2].file != Nv50File::None) [[unlikely]] {
    return Nv50Status::BadOperand;
  }
  // envydis' PRESIN / PREEX2 have no condition-code destination ([mcdst]); codegen's FlagsWr bits would be left unread.
  if (i.flags_write) [[unlikely]] return Nv50Status::BadOperand;
  Writer w(64);
  // "(op == OP_PREEX2) ? 0xc0004000 : 0xc0000000"
  const uint32_t w1 = i.op == Nv50Op::PreEx2 ? 0xc0004000u : 0xc0000000u;
  static_assert(nv50_detail::hex_after(nv50_row("PreOp (shared field helper)", "always", "63:32").field) == 0xc0004000u);
  w.preset(word64(nv50_word("PreOp (shared field helper)", "always", "31:0", 0) | static_cast<uint32_t>(kLong), w1));
  w.flag(nv50_position("PreOp (shared field helper)", "always", "52+", "src0.mod.abs()"), i.src[0].abs);
  w.flag(nv50_position("PreOp (shared field helper)", "always", "58+", "src0.mod.neg()"), i.src[0].neg);
  NV50_TRY(long_form(e, i, w, Enc::Long, 1, 1, 4, 4, 1));
  return long_done(i, w, false, out);
}

Nv50Status sfn(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  if (i.dtype != Nv50Type::F32 || i.stype != Nv50Type::F32 || i.carry_in || i.rnd != Nv50Round::N || i.src[0].invert ||
      i.src[1].file != Nv50File::None || i.src[2].file != Nv50File::None) [[unlikely]] {
    return Nv50Status::BadOperand;
  }
  // The function numbers of word 1 bits 31:29 (subOp << 29) are envydis' [l] rows; which modifiers each function decodes too.
  uint64_t function = 0;
  bool mods = true, sat = false;
  switch (i.sfn) {
    case Nv50Sfn::Rcp: function = nv50_envydis_value("l", "`rcp` `f32` LLDST"); break;
    case Nv50Sfn::Rsq: function = nv50_envydis_value("l", "`rsqrt`"); break;
    case Nv50Sfn::Lg2: function = nv50_envydis_value("l", "`lg2`"); break;
    case Nv50Sfn::Sin: function = nv50_envydis_value("l", "`sin`"); mods = false; break;
    case Nv50Sfn::Cos: function = nv50_envydis_value("l", "`cos`"); mods = false; break;
    case Nv50Sfn::Ex2: function = nv50_envydis_value("l", "`ex2`"); mods = false; sat = true; break;
  }
  if ((!mods && (i.src[0].neg || i.src[0].abs)) || (!sat && i.sat)) [[unlikely]] return Nv50Status::BadModifier;
  // envydis' SFU forms read a GPR source (LSRC) and write no condition codes: codegen's a[] / s[] source bits and FlagsWr would be unread.
  if (i.flags_write || i.src[0].file != Nv50File::Gpr) [[unlikely]] return Nv50Status::BadOperand;
  constexpr uint32_t kOp = nv50_word("SFnOp (shared field helper)", "always", "31:0", 0);
  if ((function & 0xffffffffu) != kOp) [[unlikely]] return Nv50Status::BadOperand;
  Writer w(64);
  w.preset(function | kLong);
  w.flag(nv50_position("SFnOp (shared field helper)", "otherwise", "52+", "src0.mod.abs()"), i.src[0].abs);
  w.flag(nv50_position("SFnOp (shared field helper)", "otherwise", "58+", "src0.mod.neg()"), i.src[0].neg);
  w.flag(nv50_bit("SFnOp (shared field helper)", "otherwise; if saturate", "59"), i.sat);
  NV50_TRY(long_form(e, i, w, Enc::Long, 1, 1, 4, 4, 1));
  NV50_TRY(long_done(i, w, false, out));
  // The short form is RCP only (envydis [s]).
  if (i.sfn == Nv50Sfn::Rcp && short_operands(i, 1)) {
    const uint32_t abs15 = nv50_position("SFnOp (shared field helper)", "if encSize == 4", "15+", "src0.mod.abs()");
    const uint32_t neg22 = nv50_position("SFnOp (shared field helper)", "if encSize == 4", "22+", "src0.mod.neg()");
    (void)write_short(i, 1, ShortBits{kOp, mask_bit(abs15, i.src[0].abs) | mask_bit(neg22, i.src[0].neg)}, out);
  }
  return Nv50Status::Ok;
}

// --- NOT, AND / OR / XOR, SHL / SHR ------------------------------------------------------------------------------------------------------------

Nv50Status logic(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  const uint32_t bytes = type_bytes(i.dtype);
  if ((bytes != 2 && bytes != 4) || is_float(i.dtype) || i.sat || i.carry_in || i.rnd != Nv50Round::N) [[unlikely]] return Nv50Status::BadOperand;
  for (const Nv50Operand& s : i.src) {
    if (s.neg || s.abs) [[unlikely]] return Nv50Status::BadModifier;
  }
  constexpr uint32_t kOp = nv50_word("LogicOp (shared field helper)", "always", "31:0", 0);
  if (i.op == Nv50Op::Not) {
    if (i.src[1].file != Nv50File::None || i.src[2].file != Nv50File::None || i.src[0].invert || i.src[0].file != Nv50File::Gpr) [[unlikely]] {
      return Nv50Status::BadOperand;
    }
    Writer w(64);
    uint32_t w1 = nv50_word("NOT", "always", "63:32", 1);
    if (bytes == 4) w1 |= nv50_word("NOT", "sType is TYPE_U32 or TYPE_S32", "58", 1);
    w.preset(word64(nv50_word("NOT", "always", "31:0", 0) | static_cast<uint32_t>(kLong), w1));
    NV50_TRY(long_form(e, i, w, Enc::Long, 1, 1, 4, 4, 1));
    w.field(kSlot1, 7, i.src[0].reg);   // "setSrc(i, 0, 1)": source 0 also in slot 1, which mov2 inverts
    return long_done(i, w, false, out);
  }
  if (i.src[2].file != Nv50File::None) [[unlikely]] return Nv50Status::BadOperand;
  if (i.src[1].file == Nv50File::Immediate) {
    if (bytes != 4) [[unlikely]] return Nv50Status::BadOperand;   // envydis [i]: b32 only
    NV50_TRY(imm_checks(i));
    uint32_t w0 = kOp | static_cast<uint32_t>(kLong);
    if (i.op == Nv50Op::Or) w0 |= nv50_word("LogicOp (shared field helper)", "if src1.getFile() == FILE_IMMEDIATE; op is OP_OR", "8", 0);
    if (i.op == Nv50Op::Xor) w0 |= nv50_word("LogicOp (shared field helper)", "if src1.getFile() == FILE_IMMEDIATE; op is OP_XOR", "15", 0);
    Writer w(64);
    w.preset(word64(w0, 0) | kImmediateForm);
    w.flag(nv50_bit("LogicOp (shared field helper)", "if src1.getFile() == FILE_IMMEDIATE; if src0.mod & Modifier(NV50_IR_MOD_NOT)", "22"),
           i.src[0].invert);
    w.field(kDstBit, 6, i.dst.reg);
    Nv50Instr plain = i;
    plain.src[0].invert = false;
    NV50_TRY(e.sources(plain, w, Enc::Imm, 2, 4, 4));
    return long_done(i, w, true, out);
  }
  uint32_t w1 = 0;
  switch (i.op) {
    case Nv50Op::And: w1 = nv50_word("LogicOp (shared field helper)", "otherwise; op is OP_AND", "63:32", 1); break;
    case Nv50Op::Or: w1 = nv50_word("LogicOp (shared field helper)", "otherwise; op is OP_OR", "63:32", 1); break;
    default: w1 = nv50_word("LogicOp (shared field helper)", "otherwise; op is OP_XOR", "63:32", 1); break;
  }
  if (bytes == 4) w1 |= nv50_word("LogicOp (shared field helper)", "otherwise; if typeSizeof(dType) == 4", "58", 1);
  Writer w(64);
  w.preset(word64(kOp | static_cast<uint32_t>(kLong), w1));
  w.flag(nv50_bit("LogicOp (shared field helper)", "otherwise; if src0.mod & Modifier(NV50_IR_MOD_NOT)", "48"), i.src[0].invert);
  w.flag(nv50_bit("LogicOp (shared field helper)", "otherwise; if src1.mod & Modifier(NV50_IR_MOD_NOT)", "49"), i.src[1].invert);
  Nv50Instr plain = i;
  plain.src[0].invert = plain.src[1].invert = false;
  NV50_TRY(long_form(e, plain, w, Enc::Long, 2, 1, bytes, bytes, 1));
  return long_done(i, w, false, out);
}

Nv50Status shift(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  const uint32_t bytes = type_bytes(i.dtype);
  if ((bytes != 2 && bytes != 4) || is_float(i.dtype) || i.sat || i.carry_in || i.rnd != Nv50Round::N || i.src[2].file != Nv50File::None) [[unlikely]] {
    return Nv50Status::BadOperand;
  }
  if (!Encoding::plain(i.src[0]) || !Encoding::plain(i.src[1])) [[unlikely]] return Nv50Status::BadModifier;
  const bool shr = i.op == Nv50Op::Shr;
  uint32_t w1 = shr ? 0xe0000000u : 0xc0000000u;   // "(op == OP_SHR) ? 0xe0000000 : 0xc0000000"
  static_assert(nv50_detail::hex_after(nv50_row("Shift (shared field helper)", "otherwise", "63:32").field) == 0xe0000000u);
  if (bytes == 4) w1 |= nv50_word("Shift (shared field helper)", "otherwise; if typeSizeof(dType) == 4", "58", 1);
  Writer w(64);
  w.preset(word64(nv50_word("Shift (shared field helper)", "otherwise", "31:0", 0), w1));
  w.flag(nv50_bit("Shift (shared field helper)", "otherwise; if op == OP_SHR && isSignedType(sType)", "59"), shr && is_signed(i.dtype));
  if (i.src[1].file == Nv50File::Immediate) {
    if (i.src[1].imm > 0x7f) [[unlikely]] return Nv50Status::OutOfRange;   // "src1->reg.data.u32 & 0x7f": 22:16
    w.flag(nv50_bit("Shift (shared field helper)", "otherwise; if src1.getFile() == FILE_IMMEDIATE", "52"), true);
    w.field(nv50_position("Shift (shared field helper)", "otherwise; if src1.getFile() == FILE_IMMEDIATE", "16+", "src1->reg.data.u32"), 7,
            i.src[1].imm);
    NV50_TRY(Encoding::flags_rd(i, w));
    NV50_TRY(Encoding::flags_wr(i, w));
    if (i.dst.file != Nv50File::Gpr) [[unlikely]] return Nv50Status::BadOperand;
    NV50_TRY(e.dst(i.dst, w, 7));
    NV50_TRY(Encoding::gpr(i.src[0], 7));
    w.field(kSlot0, 7, i.src[0].reg);
    return long_done(i, w, false, out);
  }
  NV50_TRY(long_form(e, i, w, Enc::Long, 2, 1, bytes, bytes, 1));
  return long_done(i, w, false, out);
}

// --- address registers -----------------------------------------------------------------------------------------------------------------------

Nv50Status address_reg(const Encoding& e, const Nv50Operand& a) {
  if (a.file != Nv50File::Address || a.reg < 1 || a.reg > register_files(e.generation()).address_registers) [[unlikely]] {
    return Nv50Status::BadRegister;
  }
  return Nv50Status::Ok;
}

// setARegBits(u): 27:26 = u & 3, 34 = u >> 2.
void areg_bits(Writer& w, uint32_t u) {
  w.field(26, 2, u & 3);
  w.flag(34, (u >> 2) != 0);
}

Nv50Status arl(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  NV50_TRY(address_reg(e, i.dst));
  if (i.shift > 15) [[unlikely]] return Nv50Status::OutOfRange;   // envydis HSHCNT: 19:16
  if (i.src[1].file != Nv50File::None || i.src[2].file != Nv50File::None || i.flags_write || i.carry_in || !Encoding::plain(i.src[0])) [[unlikely]] {
    return Nv50Status::BadOperand;
  }
  Writer w(64);
  w.preset(word64(nv50_word("ARL", "always", "31:0", 0), nv50_word("ARL", "always", "63:32", 1)));
  w.field(16, 6, i.shift);   // "(shl << 16)"
  w.field(kDstBit, 3, i.dst.reg);   // "DDATA(def0).id + 1": the $a number (envydis ADST 4:2)
  NV50_TRY(Encoding::gpr(i.src[0], 7));
  w.field(kSlot0, 7, i.src[0].reg);
  NV50_TRY(Encoding::flags_rd(i, w));
  return long_done(i, w, false, out);
}

Nv50Status aadd(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  NV50_TRY(address_reg(e, i.dst));
  if (i.aadd_offset < -0x8000 || i.aadd_offset > 0xffff) [[unlikely]] return Nv50Status::OutOfRange;
  if (i.src[1].file != Nv50File::None || i.src[2].file != Nv50File::None || i.flags_write || i.carry_in) [[unlikely]] return Nv50Status::BadOperand;
  Writer w(64);
  w.preset(word64(nv50_word("AADD", "always", "31:0", 0), nv50_word("AADD", "always", "63:32", 1)));
  w.field(9, 16, static_cast<uint32_t>(i.aadd_offset) & 0xffffu);   // "getSrc(s)->reg.data.u16 << 9" (envydis OFFS 24:9)
  w.field(kDstBit, 3, i.dst.reg);
  if (i.src[0].file != Nv50File::None) {
    NV50_TRY(address_reg(e, i.src[0]));
    areg_bits(w, i.src[0].reg);
  }
  NV50_TRY(Encoding::flags_rd(i, w));
  return long_done(i, w, false, out);
}

// --- MOV, RDSV -------------------------------------------------------------------------------------------------------------------------------

Nv50Status mov(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  const uint32_t bytes = type_bytes(i.dtype);
  if (i.sat || i.carry_in || i.rnd != Nv50Round::N || i.src[1].file != Nv50File::None || i.src[2].file != Nv50File::None) [[unlikely]] {
    return Nv50Status::BadOperand;
  }
  if (!Encoding::plain(i.src[0])) [[unlikely]] return Nv50Status::BadModifier;
  if (i.lanes > 0xf || i.lanes == 0) [[unlikely]] return Nv50Status::OutOfRange;
  const Nv50File sf = i.src[0].file, df = i.dst.file;
  if (sf == Nv50File::Flags) {
    // GPR <- $c: the flags source is read through FlagsRd (condition TR, its register at 45:44).
    if (!i.guard.is_always() || i.flags_write || i.src[0].reg > 3 || df != Nv50File::Gpr || bytes != 4 || i.lanes != 0xf) [[unlikely]] {
      return Nv50Status::BadOperand;
    }
    Writer w(64);
    w.preset(word64(nv50_word("MOV", "if sf == FILE_FLAGS", "31:0", 0), nv50_word("MOV", "if sf == FILE_FLAGS", "63:32", 1)));
    NV50_TRY(Encoding::gpr(i.dst, 7));
    w.field(kDstBit, 7, i.dst.reg);
    w.field(kCondBit, 5, static_cast<uint32_t>(Nv50Condition::Tr));
    w.field(kCondRegBit, 2, i.src[0].reg);
    return long_done(i, w, false, out);
  }
  if (sf == Nv50File::Address) {
    NV50_TRY(address_reg(e, i.src[0]));
    if (df != Nv50File::Gpr || i.flags_write || bytes != 4 || i.lanes != 0xf) [[unlikely]] return Nv50Status::BadOperand;
    Writer w(64);
    w.preset(word64(nv50_word("MOV", "else if sf == FILE_ADDRESS", "31:0", 0), nv50_word("MOV", "else if sf == FILE_ADDRESS", "63:32", 1)));
    NV50_TRY(Encoding::gpr(i.dst, 7));
    w.field(kDstBit, 7, i.dst.reg);
    areg_bits(w, i.src[0].reg);
    NV50_TRY(Encoding::flags_rd(i, w));
    return long_done(i, w, false, out);
  }
  if (df == Nv50File::Flags) {
    // $c <- GPR: the destination flags register through FlagsWr.
    if (i.flags_write || i.dst.reg > 3 || bytes != 4 || i.lanes != 0xf) [[unlikely]] return Nv50Status::BadOperand;
    Writer w(64);
    w.preset(word64(nv50_word("MOV", "else if df == FILE_FLAGS", "31:0", 0), nv50_word("MOV", "else if df == FILE_FLAGS", "63:32", 1)));
    NV50_TRY(Encoding::gpr(i.src[0], 7));
    w.field(kSlot0, 7, i.src[0].reg);
    NV50_TRY(Encoding::flags_rd(i, w));
    w.flag(kFlagsWriteBit, true);
    w.field(kFlagsRegBit, 2, i.dst.reg);
    return long_done(i, w, false, out);
  }
  if (bytes != 2 && bytes != 4) [[unlikely]] return Nv50Status::BadOperand;
  const uint32_t size32 = bytes == 2 ? 0 : 0x00008000u;   // "(typeSizeof(dType) == 2) ? 0 : 0x00008000"
  if (sf == Nv50File::Immediate) {
    if (i.lanes != 0xf) [[unlikely]] return Nv50Status::BadOperand;
    NV50_TRY(imm_checks(i, 7));
    Writer w(64);
    w.preset(word64(nv50_word("MOV", "else if sf == FILE_IMMEDIATE", "31:0", 0) | size32, nv50_word("MOV", "else if sf == FILE_IMMEDIATE", "63:32", 1)));
    w.field(kDstBit, 7, i.dst.reg);
    immediate(w, i.src[0]);
    return long_done(i, w, true, out);
  }
  if (i.flags_write) [[unlikely]] return Nv50Status::BadOperand;   // envydis: the long MOV has no condition-code destination
  NV50_TRY(Encoding::gpr(i.src[0], 7));
  Writer w(64);
  w.preset(word64(nv50_word("MOV", "otherwise; otherwise", "31:0", 0), bytes == 2 ? 0 : 0x04000000u));   // "(typeSizeof(dType) == 2) ? 0 : 0x04000000"
  w.field(nv50_position("MOV", "otherwise; otherwise", "46+", "lanes"), 4, i.lanes);
  NV50_TRY(e.dst(i.dst, w, 7));
  NV50_TRY(Encoding::flags_rd(i, w));
  w.field(kSlot0, 7, i.src[0].reg);
  NV50_TRY(long_done(i, w, false, out));
  if (i.lanes == 0xf && short_operands(i, 1)) {
    (void)write_short(i, 1, ShortBits{nv50_word("MOV", "otherwise; if encSize == 4", "31:0", 0) | size32, 0}, out);
  }
  return Nv50Status::Ok;
}

Nv50Status rdsv(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  if (sysreg::nv50_sr_name(e.generation(), i.sreg) == nullptr || i.sreg > 0xf) [[unlikely]] return Nv50Status::OutOfRange;
  if (i.src[0].file != Nv50File::None || i.flags_write || i.carry_in || type_bytes(i.dtype) != 4) [[unlikely]] return Nv50Status::BadOperand;
  Writer w(64);
  w.preset(word64(nv50_word("RDSV", "always", "31:0", 0), nv50_word("RDSV", "always", "63:32", 1)));
  w.field(32 + 14, 4, i.sreg);   // "getSRegEncoding(src0) << 14" (envydis SREG 49:46)
  NV50_TRY(Encoding::gpr(i.dst, 7));
  w.field(kDstBit, 7, i.dst.reg);
  NV50_TRY(Encoding::flags_rd(i, w));
  return long_done(i, w, false, out);
}

Nv50Status vote(const Encoding& e, const Nv50Instr& i, Nv50Encoded* out) {
  if (!e.encoder().sm12()) [[unlikely]] return Nv50Status::WrongGeneration;   // envydis: fmask SM12
  if (i.dst.file != Nv50File::Flags || i.dst.reg > 3 || i.flags_write || i.carry_in || i.src[0].file != Nv50File::None) [[unlikely]] {
    return Nv50Status::BadOperand;
  }
  Writer w(64);
  w.preset((i.vote_all ? nv50_envydis_value("l", "`vote` `all`") : nv50_envydis_value("l", "`vote` `any`")) | kLong);
  NV50_TRY(Encoding::flags_rd(i, w));
  w.flag(kFlagsWriteBit, true);
  w.field(kFlagsRegBit, 2, i.dst.reg);
  return long_done(i, w, false, out);
}

}  // namespace

// --- the operand helpers ---------------------------------------------------------------------------------------------------------------------

Nv50Status Encoding::sources(const Nv50Instr& i, Writer& w, Enc enc, uint32_t count, uint32_t scale1, uint32_t scale2, uint32_t pair) const {
  // File codes of setSrcFileBits: GPR 0, input / shared 1, constant 2, immediate 3.
  uint32_t mode = 0;
  for (uint32_t s = 0; s < 3; ++s) {
    const Nv50Operand& o = i.src[s];
    if (s >= count) {
      if (o.file != Nv50File::None) [[unlikely]] return Nv50Status::BadOperand;
      continue;
    }
    uint32_t code = 0;
    switch (o.file) {
      case Nv50File::Gpr: code = 0; break;
      case Nv50File::Input:
      case Nv50File::Shared: code = 1; break;
      case Nv50File::Const: code = 2; break;
      case Nv50File::Immediate: code = 3; break;
      default: return Nv50Status::BadOperand;
    }
    mode |= code << (2 * s);
  }
  const bool imm_form = enc == Enc::Imm;
  const bool src1_imm = ((mode >> 2) & 3) == 3;
  if (imm_form != src1_imm || (mode & 3) >= 2 || ((mode >> 2) & 3) == 1 || (mode >> 4) == 1 || (mode >> 4) == 3) [[unlikely]] {
    return Nv50Status::BadOperand;   // source 0 in c[] or immediate, source 1 in a[] / s[], source 2 in a[] / s[] or immediate
  }
  if (enc == Enc::Short && mode != 0) [[unlikely]] return Nv50Status::BadOperand;
  if (pair > 1 && mode != 0) [[unlikely]] return Nv50Status::BadOperand;   // 64-bit operands are registers

  const Nv50Operand& s0 = i.src[0];
  const bool geometry = type_ == Nv50ProgramType::Geometry;
  const bool prim = geometry && s0.file == Nv50File::Input && s0.index != 0;   // p[] through an address register
  const bool is_long = enc == Enc::Long || enc == Enc::LongAlt;
  if (s0.file == Nv50File::Input && type_ != Nv50ProgramType::Vertex && !geometry) [[unlikely]] return Nv50Status::BadOperand;
  if (s0.file == Nv50File::Shared && type_ != Nv50ProgramType::Compute) [[unlikely]] return Nv50Status::BadOperand;
  // The immediate form's source 0 in memory is p[] (geometry) or s[] (compute) only (envydis [is]).
  if (imm_form && s0.file == Nv50File::Input && !geometry) [[unlikely]] return Nv50Status::BadOperand;

  uint64_t file_bits = 0;
  uint32_t cbuf = 0xff;   // the buffer of the c[] source, if any
  switch (mode & 0x33) {   // the immediate's code (0x0c) adds nothing beyond 0x0d's bit 24
    case 0x00: break;
    case 0x01:
      if (imm_form) {
        file_bits = kFile24;   // mode 0x0d
      } else if (prim) {
        file_bits = kFile2423 | (is_long ? kFile53 : 0);
      } else {
        file_bits = enc == Enc::Short ? kFile24 : kFile53;
      }
      break;
    case 0x20:
      file_bits = kFile24;
      cbuf = i.src[2].buffer;
      break;
    case 0x21:
      if (prim) [[unlikely]] return Nv50Status::BadOperand;   // the table has no p[] form beside a c[] source 2
      file_bits = kFile24 | kFile53;
      cbuf = i.src[2].buffer;
      break;
    default: break;
  }
  if ((mode & 0x0c) == 0x08) {
    // mode 0x08 / 0x09: source 1 in c[].
    if ((mode & 3) == 1 && prim) {
      file_bits = kFile2423;
    } else {
      file_bits |= (enc == Enc::LongAlt ? kFile24 : kFile23) | ((mode & 3) == 1 ? kFile53 : 0);
    }
    cbuf = i.src[1].buffer;
  }
  if (((mode & 0x0c) == 0x08 && (mode & 0x30) != 0)) [[unlikely]] return Nv50Status::BadOperand;   // two c[] sources
  w.preset(file_bits);
  if (cbuf != 0xff) {
    if (cbuf > 15) [[unlikely]] return Nv50Status::BadRegister;
    w.field(kCbufBit, 4, cbuf);
  }
  // The shared-memory element size (compute): at 14, or 13 in the immediate form.
  if ((mode & 3) == 1 && s0.file == Nv50File::Shared) {
    w.field(imm_form ? 13 : 14, 2, static_cast<uint32_t>(s0.shared_type));
  }

  // setSrc per slot, and the one indexed operand (setAReg16).
  const uint32_t slots[3] = {kSlot0, enc == Enc::LongAlt ? kSlot2 : kSlot1, kSlot2};
  const uint32_t scales[3] = {4, scale1, scale2};
  const bool na_const = (mode & 3) == 1 && (type_ == Nv50ProgramType::Compute || prim);   // envydis: the c[] source has no index then
  uint32_t indexed = 0;
  uint32_t index_reg = 0;
  for (uint32_t s = 0; s < count; ++s) {
    const Nv50Operand& o = i.src[s];
    const uint32_t reg_bits = enc == Enc::Short || (imm_form && s == 0) ? 6 : 7;
    if (o.index != 0) {
      if (o.file == Nv50File::Gpr || o.file == Nv50File::Immediate) [[unlikely]] return Nv50Status::BadOperand;
      if (o.index > register_files(generation_).address_registers || (!is_long && o.index > 3)) [[unlikely]] return Nv50Status::BadRegister;
      if (o.file == Nv50File::Input && !prim) [[unlikely]] return Nv50Status::BadOperand;   // a[] has no index outside p[]
      if (o.file == Nv50File::Const && na_const) [[unlikely]] return Nv50Status::BadOperand;
      if (imm_form && !prim) [[unlikely]] return Nv50Status::BadOperand;   // the immediate form indexes only p[]
      ++indexed;
      index_reg = o.index;
    }
    switch (o.file) {
      case Nv50File::Gpr: {
        const Nv50Status st = gpr(o, reg_bits, pair);
        if (st != Nv50Status::Ok) [[unlikely]] return st;
        w.field(slots[s], reg_bits, o.reg);
        break;
      }
      case Nv50File::Input: {
        // a[] / p[] words: 7 bits (LATTR, LPRIM 15:9), 6 in the immediate form (SPRIM 14:9).
        const uint32_t bits = imm_form ? 6 : 7;
        if (o.offset < 0 || (o.offset & 3) != 0 || static_cast<uint32_t>(o.offset) / 4 >= (1u << bits)) [[unlikely]] return Nv50Status::OutOfRange;
        w.field(slots[s], bits, static_cast<uint32_t>(o.offset) / 4);
        break;
      }
      case Nv50File::Shared: {
        // s[] elements: 5 bits (LSHARED 13:9), 4 in the immediate form (SSHARED 12:9).
        const uint32_t size = o.shared_type == Nv50SharedType::U8 ? 1 : o.shared_type == Nv50SharedType::B32 ? 4 : 2;
        const uint32_t bits = imm_form ? 4 : 5;
        if (o.offset < 0 || (static_cast<uint32_t>(o.offset) & (size - 1)) != 0 || static_cast<uint32_t>(o.offset) / size >= (1u << bits)) [[unlikely]] {
          return Nv50Status::OutOfRange;
        }
        w.field(slots[s], bits, static_cast<uint32_t>(o.offset) / size);
        break;
      }
      case Nv50File::Const: {
        // c[] elements of the operation's width: 7 bits (L2CONST 22:16, L3CONST 52:46).
        const uint32_t size = scales[s];
        if (o.offset < 0 || (static_cast<uint32_t>(o.offset) & (size - 1)) != 0 || static_cast<uint32_t>(o.offset) / size >= 128) [[unlikely]] {
          return Nv50Status::OutOfRange;
        }
        w.field(slots[s], 7, static_cast<uint32_t>(o.offset) / size);
        break;
      }
      case Nv50File::Immediate: immediate(w, o); break;
      default: return Nv50Status::BadOperand;
    }
  }
  if (indexed > 1) [[unlikely]] return Nv50Status::BadOperand;   // one address register per instruction
  if (indexed == 1) {
    if (is_long) {
      areg_bits(w, index_reg);
    } else {
      w.field(26, 2, index_reg);   // the immediate form: "26+ reg + 1" (2 bits)
    }
  }
  return Nv50Status::Ok;
}

Nv50Status Nv50Encoder::encode_alu(const Nv50Instr& i, Nv50Encoded* out) const {
  const Encoding e(*this, type_, generation_);
  switch (i.op) {
    case Nv50Op::Add:
    case Nv50Op::Sub:
      if (i.dtype == Nv50Type::F32) return float_add(e, i, out);
      if (i.dtype == Nv50Type::F64) return double_add(e, i, out);
      return int_add(e, i, out);
    case Nv50Op::Mul:
      if (i.dtype == Nv50Type::F32) return float_mul(e, i, out);
      if (i.dtype == Nv50Type::F64) return double_mul(e, i, out);
      return int_mul(e, i, out);
    case Nv50Op::Mad:
      if (i.dtype == Nv50Type::F32) return float_mad(e, i, out);
      if (i.dtype == Nv50Type::F64) return double_mad(e, i, out);
      return int_mad(e, i, out);
    case Nv50Op::Sad: return int_sad(e, i, out);
    case Nv50Op::Min:
    case Nv50Op::Max: return min_max(e, i, out);
    case Nv50Op::Set: return set(e, i, out);
    case Nv50Op::Cvt: return cvt(e, i, out);
    case Nv50Op::PreSin:
    case Nv50Op::PreEx2: return pre_op(e, i, out);
    case Nv50Op::Sfn: return sfn(e, i, out);
    case Nv50Op::Not:
    case Nv50Op::And:
    case Nv50Op::Or:
    case Nv50Op::Xor: return logic(e, i, out);
    case Nv50Op::Shl:
    case Nv50Op::Shr: return shift(e, i, out);
    case Nv50Op::Arl: return arl(e, i, out);
    case Nv50Op::AAdd: return aadd(e, i, out);
    case Nv50Op::Mov: return mov(e, i, out);
    case Nv50Op::RdSv: return rdsv(e, i, out);
    case Nv50Op::Vote: return vote(e, i, out);
    default: return Nv50Status::BadOperand;
  }
}

Nv50Status Nv50Encoder::encode(const Nv50Instr& instr, Nv50Encoded* out) const {
  if (generation_.encoder != Encoder::Nv50) [[unlikely]] return Nv50Status::WrongGeneration;
  Nv50Encoded result;
  Nv50Status status = Nv50Status::BadOperand;
  switch (instr.op) {
    case Nv50Op::Ld:
    case Nv50Op::St:
    case Nv50Op::PFetch:
    case Nv50Op::Interp:
    case Nv50Op::QuadOp:
    case Nv50Op::Atom:
    case Nv50Op::Tex:
    case Nv50Op::Txq:
    case Nv50Op::TexPrep: status = encode_memory(instr, &result); break;
    case Nv50Op::Emit:
    case Nv50Op::Restart:
    case Nv50Op::Nop:
    case Nv50Op::Exit:
    case Nv50Op::Bra:
    case Nv50Op::BraIndirect:
    case Nv50Op::Call:
    case Nv50Op::Ret:
    case Nv50Op::PreBreak:
    case Nv50Op::Break:
    case Nv50Op::QuadOn:
    case Nv50Op::QuadPop:
    case Nv50Op::Bar:
    case Nv50Op::Trap:
    case Nv50Op::JoinAt:
    case Nv50Op::Brkpt:
    case Nv50Op::PreRet:
    case Nv50Op::Discard: status = encode_control(instr, &result); break;
    default: status = encode_alu(instr, &result); break;
  }
  if (status != Nv50Status::Ok) [[unlikely]] return status;
  *out = result;
  return Nv50Status::Ok;
}

// --- program writing ---------------------------------------------------------------------------------------------------------------------

bool nv50_patch_target(uint64_t& long_word, uint32_t target) {
  // A flow instruction: bits 1:0 = 3 (6.1).
  if ((long_word & 3) != 3 || (target & 3) != 0) [[unlikely]] return false;
  const uint64_t units = target >> 2;
  if (units >= (uint64_t{1} << 22)) [[unlikely]] return false;
  constexpr uint64_t kLow = uint64_t{0xffff} << 11, kHigh = uint64_t{0x3f} << 46;
  long_word = (long_word & ~(kLow | kHigh)) | ((units & 0xffff) << 11) | ((units >> 16) << 46);
  return true;
}

bool nv50_emit(ArrayView<const Nv50Encoded> program, ArrayView<const Nv50Placed> placed, List<uint32_t>& words) {
  words.clear();
  // An appended EXIT: a long NOP that executes always ("TR" at 42:39) with the exit bit.
  constexpr uint64_t kExitWord = word64(nv50_word("NOP", "always", "31:0", 0), nv50_word("NOP", "always", "63:32", 1)) |
                                 (uint64_t{static_cast<uint32_t>(Nv50Condition::Tr)} << kCondBit) | (uint64_t{1} << kExitBit);
  uint64_t expected_offset = 0;
  for (const Nv50Placed& p : placed) {
    if (p.offset != expected_offset) [[unlikely]] {
      words.clear();
      return false;
    }
    if (p.instruction == Nv50Placed::kAddedExit) {
      if (!p.long_form || !p.exit_bit || !words.push_back(static_cast<uint32_t>(kExitWord)) || !words.push_back(static_cast<uint32_t>(kExitWord >> 32))) [[unlikely]] {
        words.clear();
        return false;
      }
      expected_offset += 8;
      continue;
    }
    if (p.instruction >= program.size()) [[unlikely]] {
      words.clear();
      return false;
    }
    const Nv50Encoded& e = program[p.instruction];
    if (!p.long_form) {
      if (!e.layout.short_form || p.exit_bit || !words.push_back(e.short_word)) [[unlikely]] {
        words.clear();
        return false;
      }
      expected_offset += 4;
      continue;
    }
    uint64_t word = e.long_word;
    if (p.exit_bit) {
      // The exit bit is bit 32 of a long non-flow instruction that is not the immediate form (6.1).
      if ((word & 3) != 1 || ((word >> 32) & 3) == 3) [[unlikely]] {
        words.clear();
        return false;
      }
      word |= uint64_t{1} << kExitBit;
    }
    if (!words.push_back(static_cast<uint32_t>(word)) || !words.push_back(static_cast<uint32_t>(word >> 32))) [[unlikely]] {
      words.clear();
      return false;
    }
    expected_offset += 8;
  }
  return true;
}

}  // namespace hardware::nv_isa
