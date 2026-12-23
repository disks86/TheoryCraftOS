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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Disasm.hpp"

#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Builder.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Isa.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Operands.hpp"

namespace hardware::adreno_ir3 {
namespace {

// A bounded text buffer: characters past the end are dropped and remembered as truncation; one byte is kept for the NUL.
class Text {
 public:
  explicit Text(ArrayView<char> buffer) : buffer_(buffer) {}

  void put(char c) {
    if (length_ + 1 < buffer_.size()) {
      buffer_[length_++] = c;
    } else {
      truncated_ = true;
    }
  }
  void str(const char* s) {
    for (; *s; ++s) put(*s);
  }
  void dec(int64_t v) {
    uint64_t magnitude = static_cast<uint64_t>(v);
    if (v < 0) {
      put('-');
      magnitude = 0 - magnitude;
    }
    udec(magnitude);
  }
  void udec(uint64_t v) {
    char digits[20];
    uint32_t n = 0;
    do {
      digits[n++] = static_cast<char>('0' + v % 10);
      v /= 10;
    } while (v != 0);
    while (n > 0) put(digits[--n]);
  }
  void hex(uint64_t v, uint32_t min_digits) {
    static constexpr char kHex[] = "0123456789abcdef";
    char digits[16];
    uint32_t n = 0;
    do {
      digits[n++] = kHex[v & 0xf];
      v >>= 4;
    } while (v != 0 || n < min_digits);
    str("0x");
    while (n > 0) put(digits[--n]);
  }
  uint32_t finish() {
    if (!buffer_.empty()) buffer_[length_] = '\0';
    return length_;
  }
  bool truncated() const { return truncated_ || buffer_.empty(); }

 private:
  ArrayView<char> buffer_;
  uint32_t length_ = 0;
  bool truncated_ = false;
};

constexpr char kComp[4] = {'x', 'y', 'z', 'w'};
constexpr const char* kTypeNames[8] = {"f16", "f32", "u16", "u32", "s16", "s32", "u8", "u8_32"};
constexpr const char* kCondNames[8] = {"lt", "le", "gt", "ge", "eq", "ne", "6", "7"};
constexpr const char* kRoundNames[4] = {"", "(even)", "(pos_infinity)", "(neg_infinity)"};
constexpr const char* kFlutNames[kFlutCount] = {"0.0", "0.5", "1.0", "2.0", "e", "pi", "1/pi", "1/log2(e)", "log2(e)", "1/log2(10)",
                                                "log2(10)", "4.0"};
constexpr const char* kWrmask[16] = {"", "x", "y", "xy", "z", "xz", "yz", "xyz", "w", "xw", "yw", "xyw", "zw", "xzw", "yzw", "xyzw"};

int64_t get(Encoding e, uint64_t word, Field f) {
  int64_t v = 0;
  return read_field(e, word, f, &v) ? v : 0;
}
bool has(Encoding e, uint64_t word, Field f) { return find_field(e, f, uses_bindless_layout(e, word)) != nullptr; }

void reg(Text& t, uint8_t id, bool half) {
  switch (reg_class(id)) {
    case RegClass::A0:
      t.str("a0.x");
      return;
    case RegClass::A1:
      t.str("a1.x");
      return;
    case RegClass::Predicate:
      t.str("p0.");
      t.put(kComp[regid_comp(id)]);
      return;
    default:
      break;
  }
  if (half) t.put('h');
  t.put('r');
  t.udec(regid_num(id));
  t.put('.');
  t.put(kComp[regid_comp(id)]);
}

void const_reg(Text& t, uint16_t id, bool half) {
  if (half) t.put('h');
  t.put('c');
  t.udec(id >> 2);
  t.put('.');
  t.put(kComp[id & 3]);
}

void relative(Text& t, char file, int32_t offset, bool half) {
  if (half) t.put('h');
  t.put(file);
  t.str("<a0.x");
  if (offset != 0) {
    t.str(offset < 0 ? " - " : " + ");
    t.dec(offset < 0 ? -static_cast<int64_t>(offset) : offset);
  }
  t.put('>');
}

void source(Text& t, const Source& s, bool half, bool bitwise, bool repeat_r) {
  if (bitwise) {
    if (s.absneg & 1) t.str("(not)");
    if (s.absneg & 2) t.str("(abs)");
  } else {
    static constexpr const char* kAbsneg[4] = {"", "(neg)", "(abs)", "(absneg)"};
    t.str(kAbsneg[s.absneg & 3]);
  }
  if (repeat_r) t.str("(r)");
  if (s.last) t.str("(last)");
  switch (s.kind) {
    case SrcKind::Gpr:
      reg(t, static_cast<uint8_t>(s.reg), half);
      return;
    case SrcKind::Const:
      const_reg(t, s.reg, half);
      return;
    case SrcKind::Immediate:
      t.dec(s.value);
      return;
    case SrcKind::FloatLookup:
      if (s.half) t.put('h');
      t.put('(');
      t.str(s.value >= 0 && s.value < static_cast<int32_t>(kFlutCount) ? kFlutNames[s.value] : "?");
      t.put(')');
      return;
    case SrcKind::RelativeGpr:
      relative(t, 'r', s.value, half);
      return;
    case SrcKind::RelativeConst:
      relative(t, 'c', s.value, half);
      return;
  }
}

bool ends_with_b(const char* name) {
  uint32_t n = 0;
  while (name[n]) ++n;
  return n >= 2 && name[n - 2] == '.' && name[n - 1] == 'b';
}

// (sy)(ss)(jp) and, where the category has them, (rptN)/(nopN), (ul), (sat), (ei).
struct Prefix {
  bool rpt = true;
  bool nop_form = false;   // cat2/cat3 on A6xx+ with REPEAT 0: SRC1_R/SRC2_R are (nopN)
  uint32_t nop = 0;
};

void common_flags(Text& t, Encoding e, uint64_t word) {
  if (get(e, word, Field::Sy)) t.str("(sy)");
  if (get(e, word, Field::Ss)) t.str("(ss)");
  if (get(e, word, Field::Jp)) t.str("(jp)");
}

void repeat_flag(Text& t, Encoding e, uint64_t word) {
  const int64_t r = get(e, word, Field::Repeat);
  if (r != 0) {
    t.str("(rpt");
    t.dec(r);
    t.put(')');
  }
}

// --- category 0 --------------------------------------------------------------------------------------------------------------------------

void cat0(Text& t, Encoding e, uint64_t word) {
  common_flags(t, e, word);
  if (get(e, word, Field::Eq)) t.str("(eq)");
  if (get(e, word, Field::Eolm)) t.str("(eolm)");
  if (get(e, word, Field::Eogm)) t.str("(eogm)");
  if (get(e, word, Field::Eostsc)) t.str("(eostsc)");
  repeat_flag(t, e, word);
  t.str(mnemonic(e));
  if (e == Encoding::Brac) {
    t.put('.');
    t.dec(get(e, word, Field::Index));
  }
  if (e == Encoding::Getlast) {
    t.str(".w");
    t.dec(int64_t{2} << get(e, word, Field::W));
  }
  bool first = true;
  auto sep = [&]() {
    t.str(first ? " " : ", ");
    first = false;
  };
  if (has(e, word, Field::Comp1)) {
    sep();
    if (get(e, word, Field::Inv1)) t.put('!');
    t.str("p0.");
    t.put(kComp[get(e, word, Field::Comp1) & 3]);
  }
  if (has(e, word, Field::Comp2)) {
    sep();
    if (get(e, word, Field::Inv2)) t.put('!');
    t.str("p0.");
    t.put(kComp[get(e, word, Field::Comp2) & 3]);
  }
  if (is_branch(e)) {
    sep();
    t.put('#');
    t.dec(get(e, word, Field::Immed));
  }
}

// --- category 1 --------------------------------------------------------------------------------------------------------------------------

void cat1_immediate(Text& t, const Source& s, uint32_t type) {
  if (type == kTypeF16) {
    t.str("h(");
    t.hex(static_cast<uint32_t>(s.value) & 0xffff, 4);
    t.put(')');
  } else if (type == kTypeF32) {
    t.put('(');
    t.hex(static_cast<uint32_t>(s.value), 8);
    t.put(')');
  } else if (type == kTypeS16 || type == kTypeS32) {
    t.dec(s.value);
  } else if (static_cast<uint32_t>(s.value) > 0x1000) {
    t.hex(static_cast<uint32_t>(s.value), 1);
  } else {
    t.udec(static_cast<uint32_t>(s.value));
  }
}

void cat1(Text& t, Encoding e, uint64_t word) {
  const Cat1Form form = cat1_form(e, word);
  common_flags(t, e, word);
  repeat_flag(t, e, word);
  if (get(e, word, Field::Ul)) t.str("(ul)");
  const uint32_t st = static_cast<uint32_t>(get(e, word, Field::SrcType)) & 7;
  const uint32_t dt = static_cast<uint32_t>(get(e, word, Field::DstType)) & 7;
  const bool src_r = get(e, word, Field::SrcR) != 0 && get(e, word, Field::Repeat) != 0;
  auto modifiers = [&]() {
    t.str(kRoundNames[get(e, word, Field::Round) & 3]);
    if (get(e, word, Field::Dm)) t.str("(sat)");
  };
  auto print_src = [&]() {
    Source s;
    if (!cat1_source(e, word, &s)) return;
    if (s.kind == SrcKind::Immediate) {
      cat1_immediate(t, s, st);
    } else {
      source(t, s, type_is_half(st), false, src_r);
    }
  };
  switch (form) {
    case Cat1Form::Mov:
    case Cat1Form::Cov: {
      t.str(form == Cat1Form::Mov ? "mov." : "cov.");
      t.str(kTypeNames[st]);
      t.str(kTypeNames[dt]);
      t.put(' ');
      modifiers();
      const uint8_t dst = static_cast<uint8_t>(get(e, word, Field::Dst));
      if (get(e, word, Field::DstRel)) {
        relative(t, 'r', dst, type_is_half(dt));
      } else {
        reg(t, dst, type_is_half(dt));
      }
      t.str(", ");
      print_src();
      return;
    }
    case Cat1Form::Mova:
    case Cat1Form::Mova1:
      t.str(form == Cat1Form::Mova ? "mova " : "mova1 ");
      modifiers();
      t.str(form == Cat1Form::Mova ? "a0.x, " : "a1.x, ");
      print_src();
      return;
    case Cat1Form::MovaR:
      t.str("mova.r ");
      modifiers();
      t.str("a0.x, ");
      print_src();
      t.str(", ");
      t.dec(get(e, word, Field::R0));
      t.str(", ");
      t.dec(get(e, word, Field::R1));
      return;
    case Cat1Form::Movs:
      t.str("movs.");
      t.str(kTypeNames[st]);
      t.str(kTypeNames[dt]);
      t.put(' ');
      reg(t, static_cast<uint8_t>(get(e, word, Field::Dst)), type_is_half(dt));
      t.str(", ");
      print_src();
      t.str(", ");
      if (e == Encoding::MovsA0) {
        t.str("a0.x");
      } else {
        t.dec(get(e, word, Field::Invocation));
      }
      return;
    case Cat1Form::Movmsk:
      t.str("movmsk.w");
      t.dec((get(e, word, Field::Repeat) + 1) * 32);
      t.put(' ');
      reg(t, static_cast<uint8_t>(get(e, word, Field::Dst)), false);
      return;
    case Cat1Form::Swz:
    case Cat1Form::Gat:
    case Cat1Form::Sct: {
      t.str(mnemonic(e));
      t.put('.');
      t.str(kTypeNames[st]);
      t.str(kTypeNames[dt]);
      static constexpr Field kDst[4] = {Field::Dst0, Field::Dst1, Field::Dst2, Field::Dst3};
      static constexpr Field kSrc[4] = {Field::Src0, Field::Src1, Field::Src2, Field::Src3};
      const char* lead = " ";
      for (const Field f : kDst) {
        if (!has(e, word, f)) continue;
        t.str(lead);
        lead = ", ";
        reg(t, static_cast<uint8_t>(get(e, word, f)), type_is_half(dt));
      }
      for (const Field f : kSrc) {
        if (!has(e, word, f)) continue;
        t.str(lead);
        reg(t, static_cast<uint8_t>(get(e, word, f)), type_is_half(st));
      }
      return;
    }
    case Cat1Form::NotCat1:
      t.str(mnemonic(e));
      return;
  }
}

// --- categories 2, 3, 4 ------------------------------------------------------------------------------------------------------------------

Prefix alu_prefix(Encoding e, uint8_t gen, uint64_t word, Field src2_r) {
  Prefix p;
  const int64_t repeat = get(e, word, Field::Repeat);
  if (gen >= 6 && repeat == 0) {
    p.nop = static_cast<uint32_t>(get(e, word, Field::Src1R)) | (static_cast<uint32_t>(get(e, word, src2_r)) << 1);
    p.nop_form = p.nop != 0;
  }
  return p;
}

void alu_flags(Text& t, Encoding e, uint64_t word, const Prefix& p) {
  common_flags(t, e, word);
  if (p.nop_form) {
    t.str("(nop");
    t.udec(p.nop);
    t.put(')');
  } else {
    repeat_flag(t, e, word);
  }
  if (get(e, word, Field::Ul)) t.str("(ul)");
  if (has(e, word, Field::Sat) && get(e, word, Field::Sat)) t.str("(sat)");
}

void cat2(Text& t, Encoding e, uint8_t gen, uint64_t word) {
  const Prefix p = alu_prefix(e, gen, word, Field::Src2R);
  alu_flags(t, e, word, p);
  if (get(e, word, Field::Ei)) t.str("(ei)");
  t.str(mnemonic(e));
  if (e == Encoding::CmpsF || e == Encoding::CmpsU || e == Encoding::CmpsS || e == Encoding::CmpvF || e == Encoding::CmpvU ||
      e == Encoding::CmpvS) {
    t.put('.');
    t.str(kCondNames[get(e, word, Field::Cond) & 7]);
  }
  const OperandSizes sizes = operand_sizes(e, word);
  t.put(' ');
  reg(t, static_cast<uint8_t>(get(e, word, Field::Dst)), sizes.dst_half);
  const bool bitwise = ends_with_b(mnemonic(e));
  const bool repeats = !p.nop_form && get(e, word, Field::Repeat) != 0;
  Source s;
  t.str(", ");
  if (decode_multisrc(static_cast<uint16_t>(get(e, word, Field::Src1)), &s)) {
    source(t, s, sizes.src_half, bitwise, repeats && get(e, word, Field::Src1R));
  } else {
    t.str("?");
  }
  if (has(e, word, Field::Src2)) {
    t.str(", ");
    if (decode_multisrc(static_cast<uint16_t>(get(e, word, Field::Src2)), &s)) {
      source(t, s, sizes.src_half, bitwise, repeats && get(e, word, Field::Src2R));
    } else {
      t.str("?");
    }
  }
}

void cat3_mod(Text& t, Encoding e, Field f, int64_t value) {
  const FieldInfo* info = find_field(e, f, false);
  if (!info) return;
  if (info->type == FieldType::Hilo) {
    t.str(value ? "(high)" : "(low)");
  } else if (info->type == FieldType::Signed) {
    t.str(value ? "(signed)" : "(unsigned)");
  } else if (value) {
    t.str("(neg)");
  }
}

void cat3(Text& t, Encoding e, uint8_t gen, uint64_t word) {
  const Prefix p = alu_prefix(e, gen, word, Field::Src2R);
  alu_flags(t, e, word, p);
  t.str(mnemonic(e));
  const OperandSizes sizes = operand_sizes(e, word);
  const bool repeats = !p.nop_form && get(e, word, Field::Repeat) != 0;
  t.put(' ');
  reg(t, static_cast<uint8_t>(get(e, word, Field::Dst)), sizes.dst_half);
  Source s;
  t.str(", ");
  cat3_mod(t, e, Field::Src1Mod, get(e, word, Field::Src1Mod));
  if (decode_cat3_src(gen, static_cast<uint16_t>(get(e, word, Field::Src1)), &s)) {
    source(t, s, sizes.src_half, false, repeats && get(e, word, Field::Src1R));
  } else {
    t.str("?");
  }
  t.str(", ");
  cat3_mod(t, e, Field::Src2Mod, get(e, word, Field::Src2Mod));
  if (repeats && get(e, word, Field::Src2R)) t.str("(r)");
  reg(t, static_cast<uint8_t>(get(e, word, Field::Src2)), sizes.src_half);
  t.str(", ");
  cat3_mod(t, e, Field::Src3Mod, get(e, word, Field::Src3Mod));
  if (decode_cat3_src(gen, static_cast<uint16_t>(get(e, word, Field::Src3)), &s)) {
    source(t, s, sizes.src_half, false, repeats && get(e, word, Field::Src3R));
  } else {
    t.str("?");
  }
}

void cat4(Text& t, Encoding e, uint64_t word) {
  Prefix p;
  alu_flags(t, e, word, p);
  t.str(mnemonic(e));
  const OperandSizes sizes = operand_sizes(e, word);
  t.put(' ');
  reg(t, static_cast<uint8_t>(get(e, word, Field::Dst)), sizes.dst_half);
  t.str(", ");
  Source s;
  if (decode_multisrc(static_cast<uint16_t>(get(e, word, Field::Src)), &s)) {
    source(t, s, sizes.src_half, false, get(e, word, Field::Repeat) != 0 && get(e, word, Field::SrcR));
  } else {
    t.str("?");
  }
}

// --- category 5 --------------------------------------------------------------------------------------------------------------------------

void cat5(Text& t, Encoding e, uint8_t gen, uint64_t word) {
  common_flags(t, e, word);
  t.str(mnemonic(e));
  if (!has(e, word, Field::Dst)) return;   // tcinv
  struct Mod {
    Field field;
    const char* text;
  };
  static constexpr Mod kMods[] = {{Field::Dim3D, ".3d"}, {Field::A, ".a"}, {Field::O, ".o"}, {Field::P, ".p"}};
  for (const Mod& m : kMods)
    if (has(e, word, m.field) && get(e, word, m.field)) t.str(m.text);
  if (has(e, word, Field::Sv) && get(e, word, Field::Sv)) t.str(e == Encoding::Isam ? ".v" : ".s");
  TextureSelect sel;
  const bool selects = cat5_texture_select(e, gen, word, &sel);
  if (selects && sel.s2en) {
    const bool bindless = desc_mode_is_bindless(sel.mode);
    t.str(bindless ? ".bindless" : ".s2en");
    if (sel.mode == DescMode::Uniform || sel.mode == DescMode::BindlessA1Uniform || sel.mode == DescMode::BindlessUniform) {
      t.str(".uniform");
    } else if (sel.mode == DescMode::Nonuniform || sel.mode == DescMode::BindlessNonuniform || sel.mode == DescMode::BindlessA1Nonuniform) {
      t.str(".nonuniform");
    }
    if (bindless) {
      t.str(".base");
      t.udec(sel.base);
    }
  }
  if (has(e, word, Field::Dim1D) && get(e, word, Field::Dim1D) == 0) t.str(".1d");   // stored inverted
  if (has(e, word, Field::Clp) && get(e, word, Field::Clp)) t.str(".clp");
  const uint32_t type = static_cast<uint32_t>(get(e, word, Field::Type)) & 7;
  const bool rck = type == kCat5TypeRck;
  if (rck) t.str(".rck");
  t.str(" (");
  t.str(rck ? "u32" : kTypeNames[type]);
  t.str(")(");
  t.str(kWrmask[get(e, word, Field::Wrmask) & 0xf]);
  t.put(')');
  const OperandSizes sizes = operand_sizes(e, word);
  reg(t, static_cast<uint8_t>(get(e, word, Field::Dst)), sizes.dst_half && !rck);
  if (has(e, word, Field::Src1)) {
    t.str(", ");
    reg(t, static_cast<uint8_t>(get(e, word, Field::Src1)), sizes.src_half);
  }
  if (has(e, word, Field::Src2) && (get(e, word, Field::Src2) != 0 || get(e, word, Field::O) != 0)) {
    t.str(", ");
    reg(t, static_cast<uint8_t>(get(e, word, Field::Src2)), sizes.src_half);
  }
  if (!selects) return;
  if (!sel.s2en) {
    if (sel.has_samp) {
      t.str(", s#");
      t.udec(sel.samp);
    }
    if (sel.has_tex) {
      t.str(", t#");
      t.udec(sel.tex);
    }
    return;
  }
  if (sel.src3_is_register) {
    t.str(", ");
    reg(t, sel.src3_reg, !desc_mode_is_bindless(sel.mode));
  } else {
    if (sel.has_samp) {
      t.str(", s#");
      t.udec(sel.samp);
    }
    if (sel.has_tex) {
      t.str(", t#");
      t.udec(sel.tex);
    }
  }
  if (desc_mode_uses_a1(sel.mode)) t.str(", a1.x");
}

// --- category 6 --------------------------------------------------------------------------------------------------------------------------

void address(Text& t, char space, uint8_t base_reg, int64_t offset) {
  t.put(space);
  t.put('[');
  reg(t, base_reg, false);
  if (offset != 0) {
    t.put(offset < 0 ? '-' : '+');
    t.dec(offset < 0 ? -offset : offset);
  }
  t.put(']');
}

void cat6(Text& t, Encoding e, uint64_t word) {
  common_flags(t, e, word);
  t.str(mnemonic(e));
  const bool typed = has(e, word, Field::Type);
  const uint32_t type = static_cast<uint32_t>(get(e, word, Field::Type)) & 7;
  if (typed) {
    t.put('.');
    const FieldInfo* info = find_field(e, Field::Type, false);
    t.str(info && info->type == FieldType::TypeAtomic && type == 6 ? "u64" : kTypeNames[type]);
  }
  const bool half = operand_sizes(e, word).dst_half;
  const int64_t size = get(e, word, Field::Size);
  switch (e) {
    case Encoding::Ldg:
      t.put(' ');
      reg(t, static_cast<uint8_t>(get(e, word, Field::Dst)), half);
      t.str(", ");
      address(t, 'g', static_cast<uint8_t>(get(e, word, Field::Src1)), get(e, word, Field::Off));
      t.str(", ");
      t.dec(size);
      return;
    case Encoding::Stg: {
      const int64_t off = get(e, word, Field::OffHi) * 256 + get(e, word, Field::OffLo);
      t.put(' ');
      address(t, 'g', static_cast<uint8_t>(get(e, word, Field::Src1)), off);
      t.str(", ");
      reg(t, static_cast<uint8_t>(get(e, word, Field::Src3)), half);
      t.str(", ");
      t.dec(size);
      return;
    }
    case Encoding::Ldl:
    case Encoding::Ldp:
    case Encoding::Ldlw:
      t.put(' ');
      reg(t, static_cast<uint8_t>(get(e, word, Field::Dst)), half);
      t.str(", ");
      address(t, e == Encoding::Ldp ? 'p' : 'l', static_cast<uint8_t>(get(e, word, Field::Src)), get(e, word, Field::Off));
      t.str(", ");
      t.dec(size);
      return;
    case Encoding::Stl:
    case Encoding::Stp:
    case Encoding::Stlw: {
      const int64_t off = get(e, word, Field::OffHi) * 256 + get(e, word, Field::OffLo);
      t.put(' ');
      address(t, e == Encoding::Stp ? 'p' : 'l', static_cast<uint8_t>(get(e, word, Field::Dst)), off);
      t.str(", ");
      reg(t, static_cast<uint8_t>(get(e, word, Field::Src)), half);
      t.str(", ");
      t.dec(size);
      return;
    }
    case Encoding::Ldlv:
      t.put(' ');
      reg(t, static_cast<uint8_t>(get(e, word, Field::Dst)), half);
      t.str(", l[");
      t.dec(get(e, word, Field::Off));
      t.str("], ");
      t.dec(size);
      return;
    default:
      break;
  }
  // The other forms: their fields by name, in the table's order.
  FieldInfo const* fields[24] = {};
  const uint32_t n = layout_fields(e, uses_bindless_layout(e, word), ArrayView<const FieldInfo*>(fields, 24));
  const char* lead = " ";
  for (uint32_t i = 0; i < n && i < 24; ++i) {
    const Field f = fields[i]->name;
    if (f == Field::Jp || f == Field::Sy || f == Field::Type) continue;
    t.str(lead);
    lead = ", ";
    t.str(kFieldNames[static_cast<uint8_t>(f)]);
    t.put('=');
    if (fields[i]->type == FieldType::RegGpr) {
      reg(t, static_cast<uint8_t>(get(e, word, f)), half);
    } else {
      t.dec(get(e, word, f));
    }
  }
}

// --- category 7 --------------------------------------------------------------------------------------------------------------------------

void cat7(Text& t, Encoding e, uint64_t word) {
  common_flags(t, e, word);
  t.str(mnemonic(e));
  switch (e) {
    case Encoding::Bar:
    case Encoding::Fence:
      if (get(e, word, Field::G)) t.str(".g");
      if (get(e, word, Field::L)) t.str(".l");
      if (get(e, word, Field::R)) t.str(".r");
      if (get(e, word, Field::W)) t.str(".w");
      return;
    case Encoding::Sleep:
      t.str(get(e, word, Field::Duration) ? ".l" : ".s");
      return;
    case Encoding::Dccln:
    case Encoding::Dcinv:
    case Encoding::Dcflu:
      t.str(get(e, word, Field::Type) ? ".all" : ".shr");
      return;
    case Encoding::Alias: {
      static constexpr const char* kScope[4] = {"tex", "rt", "mem", "mem"};
      const uint32_t scope = static_cast<uint32_t>(get(e, word, Field::ScopeLo) | (get(e, word, Field::ScopeHi) << 1)) & 3;
      const bool size32 = get(e, word, Field::TypeSize) != 0;
      const bool bits = get(e, word, Field::Type) != 0;
      t.put('.');
      t.str(kScope[scope]);
      t.put('.');
      t.put(bits ? 'b' : 'f');
      t.str(size32 ? "32" : "16");
      t.put('.');
      t.dec(get(e, word, Field::TableSizeMinusOne));
      t.put(' ');
      const uint8_t dst = static_cast<uint8_t>(get(e, word, Field::Dst));
      if (scope == 1) {
        t.str("rt");
        t.udec(dst >> 2);
        t.put('.');
        t.put(kComp[dst & 3]);
      } else {
        reg(t, dst, !size32);
      }
      t.str(", ");
      const int64_t src = get(e, word, Field::Src);
      switch (get(e, word, Field::SrcRegType)) {
        case 0:
          reg(t, static_cast<uint8_t>(src), !size32);
          break;
        case 1:
          const_reg(t, static_cast<uint16_t>(src), !size32);
          break;
        default:
          if (!size32) t.put('h');
          t.put('(');
          t.hex(static_cast<uint64_t>(src) & (size32 ? 0xffffffffu : 0xffffu), size32 ? 8 : 4);
          t.put(')');
          break;
      }
      return;
    }
    default:
      return;
  }
}

}  // namespace

DisasmStatus disassemble(uint8_t gen, uint64_t word, ArrayView<char> out, uint32_t* length) {
  Text t(out);
  const DecodeResult d = decode(word, gen);
  if (d.status != DecodeStatus::Ok) {
    t.str("(invalid ");
    t.hex(word, 16);
    t.put(')');
    *length = t.finish();
    return t.truncated() ? DisasmStatus::Truncated : DisasmStatus::Invalid;
  }
  switch (category_of(word)) {
    case 0: cat0(t, d.encoding, word); break;
    case 1: cat1(t, d.encoding, word); break;
    case 2: cat2(t, d.encoding, gen, word); break;
    case 3: cat3(t, d.encoding, gen, word); break;
    case 4: cat4(t, d.encoding, word); break;
    case 5: cat5(t, d.encoding, gen, word); break;
    case 6: cat6(t, d.encoding, word); break;
    default: cat7(t, d.encoding, word); break;
  }
  *length = t.finish();
  return t.truncated() ? DisasmStatus::Truncated : DisasmStatus::Ok;
}

}  // namespace hardware::adreno_ir3
