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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaDecoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaFraming.hpp"
#include "Utility/StringView.hpp"

namespace hardware::nv_isa {

namespace {

constexpr DecodeEntry kSm70Entries[] = {
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70DecodeRows.inc"
};
constexpr DecodeEntry kSm50Entries[] = {
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm50DecodeRows.inc"
};
constexpr DecodeEntry kSm32Entries[] = {
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm32DecodeRows.inc"
};
constexpr DecodeEntry kSm20Entries[] = {
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm20DecodeRows.inc"
};
#define NVISA_DECODE_FIELDS
constexpr DecodeField kSm70Fields[] = {
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70DecodeRows.inc"
};
constexpr DecodeField kSm50Fields[] = {
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm50DecodeRows.inc"
};
constexpr DecodeField kSm32Fields[] = {
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm32DecodeRows.inc"
};
constexpr DecodeField kSm20Fields[] = {
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm20DecodeRows.inc"
};
#undef NVISA_DECODE_FIELDS

constexpr bool fields_in_bounds(const DecodeEntry* entries, uint64_t entry_count, uint64_t field_count) {
  for (uint64_t i = 0; i < entry_count; ++i) {
    if (uint64_t{entries[i].first_field} + entries[i].field_count > field_count) return false;
  }
  return true;
}
static_assert(fields_in_bounds(kSm70Entries, sizeof(kSm70Entries) / sizeof(kSm70Entries[0]), sizeof(kSm70Fields) / sizeof(kSm70Fields[0])));
static_assert(fields_in_bounds(kSm50Entries, sizeof(kSm50Entries) / sizeof(kSm50Entries[0]), sizeof(kSm50Fields) / sizeof(kSm50Fields[0])));
static_assert(fields_in_bounds(kSm32Entries, sizeof(kSm32Entries) / sizeof(kSm32Entries[0]), sizeof(kSm32Fields) / sizeof(kSm32Fields[0])));
static_assert(fields_in_bounds(kSm20Entries, sizeof(kSm20Entries) / sizeof(kSm20Entries[0]), sizeof(kSm20Fields) / sizeof(kSm20Fields[0])));

struct Table {
  ArrayView<const DecodeEntry> entries;
  ArrayView<const DecodeField> fields;
};

template <uint64_t E, uint64_t F>
Table make_table(const DecodeEntry (&entries)[E], const DecodeField (&fields)[F]) {
  return Table{ArrayView<const DecodeEntry>(entries, E), ArrayView<const DecodeField>(fields, F)};
}

Table table(Encoder encoder) {
  switch (encoder) {
    case Encoder::Sm70: return make_table(kSm70Entries, kSm70Fields);
    case Encoder::Sm50: return make_table(kSm50Entries, kSm50Fields);
    case Encoder::Sm32: return make_table(kSm32Entries, kSm32Fields);
    case Encoder::Sm20: return make_table(kSm20Entries, kSm20Fields);
    case Encoder::Nv50: break;
  }
  return Table{};
}

// --- 128-bit helpers --------------------------------------------------------------------------------------------------------------------

uint64_t low_mask(uint32_t width) { return width >= 64 ? ~uint64_t{0} : (uint64_t{1} << width) - 1; }

// Bits [lo, lo + width) of a 128-bit value (width 1-64; bits past 127 read as 0).
uint64_t get(const uint64_t (&b)[2], uint32_t lo, uint32_t width) {
  if (width == 0 || lo >= 128) return 0;
  uint64_t value;
  if (lo >= 64) {
    value = b[1] >> (lo - 64);
  } else if (lo == 0) {
    value = b[0];
  } else {
    value = (b[0] >> lo) | (b[1] << (64 - lo));
  }
  return value & low_mask(width);
}

void mark(uint64_t (&u)[2], uint32_t lo, uint32_t width) {
  for (uint32_t i = 0; i < width && lo + i < 128; ++i) u[(lo + i) / 64] |= uint64_t{1} << ((lo + i) % 64);
}

// Portable population count (the target's popcount instruction is not in every kernel's baseline).
uint32_t bit_count(uint64_t v) {
  v = v - ((v >> 1) & 0x5555555555555555ull);
  v = (v & 0x3333333333333333ull) + ((v >> 2) & 0x3333333333333333ull);
  v = (v + (v >> 4)) & 0x0f0f0f0f0f0f0f0full;
  return static_cast<uint32_t>((v * 0x0101010101010101ull) >> 56);
}

bool sm_in(uint8_t lo, uint8_t hi, uint8_t sm) { return sm >= lo && (hi == 255 || sm < hi); }

// --- fields -------------------------------------------------------------------------------------------------------------------------------

struct Ranges {
  DecodeRange r[3];
  uint32_t width = 0;
};

Ranges effective(const DecodeField& f, const Generation& generation) {
  Ranges out;
  for (uint32_t i = 0; i < 3; ++i) {
    out.r[i] = f.ranges[i];
    if (i == 0 && (f.flags & kDecodeUgprWide) != 0 && generation.wide_uniform_registers && out.r[0].width == 6) out.r[0].width = 8;
    out.width += out.r[i].width;
  }
  return out;
}

uint64_t field_value(const uint64_t (&b)[2], const Ranges& r) {
  uint64_t value = 0;
  uint32_t shift = 0;
  for (const DecodeRange& range : r.r) {
    if (range.width == 0) continue;
    if (shift < 64) value |= get(b, range.lo, range.width) << shift;
    shift += range.width;
  }
  return value;
}

void mark_field(uint64_t (&u)[2], const Ranges& r) {
  for (const DecodeRange& range : r.r) mark(u, range.lo, range.width);
}

bool is_space(char c) { return c == ' '; }

// Parses the number at `text` (decimal, 0x hexadecimal, true / false). False when there is none.
bool number_at(StringView text, uint64_t* out) {
  if (text.starts_with("true")) {
    *out = 1;
    return true;
  }
  if (text.starts_with("false")) {
    *out = 0;
    return true;
  }
  uint64_t value = 0;
  uint32_t digits = 0;
  if (text.size() >= 3 && text[0] == '0' && text[1] == 'x') {
    for (uint64_t i = 2; i < text.size() && digits < 16; ++i, ++digits) {
      const char c = text[i];
      const uint32_t d = uint32_t(c - '0') < 10 ? uint32_t(c - '0') : uint32_t(c - 'a') < 6 ? uint32_t(c - 'a') + 10 : 16u;
      if (d == 16) break;
      value = value * 16 + d;
    }
  } else {
    for (uint64_t i = 0; i < text.size() && digits < 19; ++i, ++digits) {
      if (uint32_t(text[i] - '0') >= 10) break;
      value = value * 10 + uint32_t(text[i] - '0');
    }
  }
  if (digits == 0) return false;
  *out = value;
  return true;
}

// An enumeration written in a field's text ("rnd_mode: RN = 0, RM = 1, ..."): whether there is one (two or more "Name = number" pairs, in a
// row that is not a register or predicate operand), whether `value` is listed, and the name it is listed under. A "_ = n" entry admits
// every value.
struct Enumeration {
  bool present = false;
  bool listed = false;
  bool wildcard = false;
  StringView name;
};

Enumeration enumeration(StringView text, uint64_t value) {
  Enumeration e;
  if (text.contains("GPR") || text.contains("predicate")) return e;
  uint32_t pairs = 0;
  for (uint64_t at = 0; at + 3 <= text.size(); ++at) {
    if (!(text[at] == ' ' && text[at + 1] == '=' && text[at + 2] == ' ')) continue;
    uint64_t number = 0;
    if (!number_at(text.substr(at + 3), &number)) continue;
    uint64_t begin = at;
    while (begin > 0 && text[begin - 1] != ',' && text[begin - 1] != ':' && text[begin - 1] != '(') --begin;
    while (begin < at && is_space(text[begin])) ++begin;
    const StringView name = text.substr(begin, at - begin);
    ++pairs;
    if (name == "_") e.wildcard = true;
    if (number == value && !e.listed) {
      e.listed = true;
      e.name = name;
    }
  }
  e.present = pairs >= 2;
  return e;
}

// The label of a field: the text before its first ':' (if that comes before any '('; for a helper's row "set_tex_dim: dim" the name after
// it), else the text before " (".
StringView label(StringView text) {
  for (uint64_t i = 0; i < text.size(); ++i) {
    if (text[i] == '(') break;
    if (text[i] == ':') {
      if (!text.starts_with("set_")) return text.substr(0, i);
      StringView rest = text.substr(i + 1).trimmed();
      for (uint64_t k = 0; k < rest.size(); ++k) {
        if (rest[k] == ' ') return rest.substr(0, k);
      }
      return rest;
    }
  }
  for (uint64_t i = 0; i + 1 < text.size(); ++i) {
    if (text[i] == ' ' && text[i + 1] == '(') return text.substr(0, i);
  }
  return text;
}

bool append_hex(FixedString<256>& s, uint64_t v) {
  constexpr char kDigits[] = "0123456789abcdef";
  char digits[16];
  uint32_t n = 0;
  do {
    digits[n++] = kDigits[v & 0xf];
    v >>= 4;
  } while (v != 0 && n < 16);
  if (!s.append("0x")) [[unlikely]] return false;
  while (n > 0) {
    if (!s.push_back(digits[--n])) [[unlikely]] return false;
  }
  return true;
}

// --- one candidate --------------------------------------------------------------------------------------------------------------------------

struct Candidate {
  bool ok = false;
  uint32_t constrained = 0;   // bits the entry checks (opcode, constants, form, zero slots): the most specific entry wins
};

struct Context {
  const Generation& generation;
  const RegisterFiles files;
  const uint64_t (&bits)[2];
  uint64_t used[2] = {0, 0};
  uint64_t covered[2] = {0, 0};   // the bits of the entry's own fields (an unused ALU slot may hold them: HSETP2's set_op in 71:64)
  uint64_t operand[2] = {0, 0};   // the bits an immediate or constant-buffer operand takes (a constant row under them is not checked)
  FixedString<256>* text = nullptr;   // null while only checking
  bool text_ok = true;

  Context(const Generation& g, const uint64_t (&b)[2]) : generation(g), files(register_files(g)), bits(b) {}

  void emit(StringView s) {
    if (text == nullptr) return;
    if (!text->empty() && !text->push_back(' ')) [[unlikely]] text_ok = false;
    if (!text->append(s)) [[unlikely]] text_ok = false;
  }
  void emit_hex(uint64_t v) {
    if (text != nullptr && !append_hex(*text, v)) [[unlikely]] text_ok = false;
  }
  void put(StringView s) {
    if (text != nullptr && !text->append(s)) [[unlikely]] text_ok = false;
  }
  void put_uint(uint64_t v) {
    if (text != nullptr && !text->append_uint(v)) [[unlikely]] text_ok = false;
  }
};

// --- SM 7.0+ ALU forms (ShaderIsa.md 6.5) ---------------------------------------------------------------------------------------------

constexpr uint32_t kForm = 9, kUniformBit = 91;
constexpr uint32_t kBundleInstructions = 3;   // Maxwell: a control word and three instructions (6.4)
constexpr uint32_t kDst = 16, kSrc0 = 24, kSlot32 = 32, kSlot64 = 64;
constexpr uint32_t kCbOffset = 38, kCbOffsetBits = 16, kCbIndex = 54, kCbIndexBits = 5, kCbHandleBits = 6;

struct Mods {
  uint8_t abs = 0, neg = 0, swizzle = 0;   // bit positions; 0: none
};

// The modifier bits of a slot: (abs, neg, swizzle) for the standard and the FP16 layout.
Mods slot_mods(uint32_t slot, bool fp16) {
  if (slot == kSrc0) return Mods{73, 72, uint8_t(fp16 ? 74 : 0)};
  if (slot == kSlot32) return Mods{62, 63, uint8_t(fp16 ? 60 : 0)};
  return fp16 ? Mods{83, 84, 81} : Mods{74, 75, 0};
}

// Marks a source's modifiers as used (the standard bits, the FP16 ones for the FP16 form, both for a form that takes the source type) and
// writes them around `body` in the text.
struct ModText {
  bool neg = false, abs = false;
  uint64_t swizzle = 0;
  bool has_swizzle = false;
};

ModText use_mods(Context& c, uint32_t slot, DecodeForm form, bool typed) {
  ModText m;
  const bool standard = form != DecodeForm::Fp16Alu;
  const bool fp16 = form == DecodeForm::Fp16Alu || typed;
  if (standard) {
    const Mods s = slot_mods(slot, false);
    mark(c.used, s.abs, 1);
    mark(c.used, s.neg, 1);
    m.abs = m.abs || get(c.bits, s.abs, 1) != 0;
    m.neg = m.neg || get(c.bits, s.neg, 1) != 0;
  }
  if (fp16) {
    const Mods h = slot_mods(slot, true);
    mark(c.used, h.abs, 1);
    mark(c.used, h.neg, 1);
    mark(c.used, h.swizzle, 2);
    if (!standard) {
      m.abs = get(c.bits, h.abs, 1) != 0;
      m.neg = get(c.bits, h.neg, 1) != 0;
    }
    m.swizzle = get(c.bits, h.swizzle, 2);
    m.has_swizzle = true;
  }
  return m;
}

void emit_operand_start(Context& c, StringView role, const ModText& m) {
  c.emit(role);
  c.put("=");
  if (m.neg) c.put("-");
  if (m.abs) c.put("|");
}
void emit_operand_end(Context& c, const ModText& m) {
  if (m.abs) c.put("|");
  if (m.has_swizzle && m.swizzle != 0) {
    c.put(".swz");
    c.put_uint(m.swizzle);
  }
}

void emit_register(Context& c, uint64_t value, bool uniform) {
  const uint64_t zero = uniform ? c.files.uniform_zero : 255;
  if (value == zero) {
    c.put(uniform ? "URZ" : "RZ");
    return;
  }
  c.put(uniform ? "UR" : "R");
  c.put_uint(value);
}

// A register slot holding `role`: the operand (any register), the zero register, or nothing (0 or the zero register). False when a zero or
// unused slot holds something else.
bool register_slot(Context& c, Candidate& cand, StringView name, uint32_t slot, DecodeRole role, bool uniform, DecodeForm form, bool typed,
                   bool with_mods) {
  const uint32_t width = uniform ? (c.generation.wide_uniform_registers ? 8 : 6) : 8;
  const uint64_t zero = uniform ? c.files.uniform_zero : 255;
  const uint64_t value = get(c.bits, slot, width);
  mark(c.used, slot, width);
  if (role == DecodeRole::Zero) {
    cand.constrained += width;
    return value == zero;
  }
  if (role == DecodeRole::Unused) {
    // Nothing is encoded: zero or the zero register, in the bits the entry's own fields do not take.
    const uint64_t free = ~get(c.covered, slot, width) & low_mask(width);
    return (value & free) == 0 || (value & free) == (zero & free);
  }
  ModText m;
  if (with_mods) m = use_mods(c, slot, form, typed);
  emit_operand_start(c, name, m);
  emit_register(c, value, uniform);
  emit_operand_end(c, m);
  return true;
}

// UMOV: form 6 (a uniform register at 32, bit 91) or 4 (an immediate at 63:32); the destination is a row of the table.
bool uniform_mov(Context& c, Candidate& cand, uint32_t form) {
  if (form != 4 && form != 6) return false;
  c.emit("form");
  c.put_uint(form);
  c.emit("src=");
  if (form == 4) {
    mark(c.used, kSlot32, 32);
    mark(c.operand, kSlot32, 32);
    c.emit_hex(get(c.bits, kSlot32, 32));
    return true;
  }
  const uint32_t width = c.generation.wide_uniform_registers ? 8 : 6;
  mark(c.used, kSlot32, width);
  mark(c.used, kUniformBit, 1);
  cand.constrained += 1;
  emit_register(c, get(c.bits, kSlot32, width), true);
  return get(c.bits, kUniformBit, 1) == 1;
}

bool alu_form(Context& c, Candidate& cand, const DecodeEntry& e) {
  const bool uniform = e.form == DecodeForm::UniformAlu;
  const uint32_t form = static_cast<uint32_t>(get(c.bits, kForm, 3));
  mark(c.used, kForm, 3);
  cand.constrained += 3;
  if (e.form == DecodeForm::UniformMov) return uniform_mov(c, cand, form);
  // Which forms the entry admits: the uniform datapath has 1, 2 and 4; a source that is the zero register or unused must sit in a register
  // slot (source 1: forms 1, 2, 3, 7; source 2: forms 1, 4, 5, 6); forms 6 and 7 need uniform registers.
  bool allowed = form >= 1 && form <= 7;
  if (uniform) allowed = allowed && (form == 1 || form == 2 || form == 4);
  if (e.src1 != DecodeRole::Operand) allowed = allowed && (form == 1 || form == 2 || form == 3 || form == 7);
  if (e.src2 != DecodeRole::Operand) allowed = allowed && (form == 1 || form == 4 || form == 5 || form == 6);
  if ((form == 6 || form == 7) && !c.generation.uniform_datapath) allowed = false;
  if (!allowed) return false;
  c.emit("form");
  c.put_uint(form);

  if (uniform) {
    mark(c.used, kUniformBit, 1);
    cand.constrained += 1;
    if (get(c.bits, kUniformBit, 1) != 1) return false;
  }
  bool ok = register_slot(c, cand, "dst", kDst, e.dst, uniform, e.form, e.typed, false);
  ok = register_slot(c, cand, "src0", kSrc0, e.src0, uniform, e.form, e.typed, true) && ok;

  // Source 1 and source 2: which slot each takes in this form.
  // Forms 4-6 put source 1 (an immediate, constant buffer or uniform register) at 63:32, forms 2, 3 and 7 source 2; the form check above
  // keeps a zero or unused source out of that slot.
  const bool src1_wide = form >= 4 && form <= 6;
  const StringView wide_name = src1_wide ? StringView("src1") : StringView("src2");
  if (form == 1) {
    ok = register_slot(c, cand, "src1", kSlot32, e.src1, uniform, e.form, e.typed, true) && ok;
    ok = register_slot(c, cand, "src2", kSlot64, e.src2, uniform, e.form, e.typed, true) && ok;
    return ok;
  }
  // The register source of a two-slot form sits at 71:64 with source 2's modifier bits.
  ok = register_slot(c, cand, src1_wide ? "src2" : "src1", kSlot64, src1_wide ? e.src2 : e.src1, uniform, e.form, e.typed, true) && ok;
  const uint32_t kind = form == 2 || form == 4 ? 0 : form == 3 || form == 5 ? 1 : 2;   // immediate, constant buffer, uniform register
  if (kind == 0) {
    mark(c.used, kSlot32, 32);
    mark(c.operand, kSlot32, 32);
    c.emit(wide_name);
    c.put("=");
    c.emit_hex(get(c.bits, kSlot32, 32));
    return ok;
  }
  const ModText m = use_mods(c, kSlot32, e.form, e.typed);
  emit_operand_start(c, wide_name, m);
  if (kind == 1) {
    mark(c.used, kCbOffset, kCbOffsetBits);
    mark(c.operand, kCbOffset, kCbOffsetBits);
    const bool bindless = get(c.bits, kUniformBit, 1) != 0;
    mark(c.used, kUniformBit, 1);
    if (bindless) {
      // Addressed through a uniform register: its number in the low 6 bits of the field (37:32); there is no buffer index.
      if (!c.generation.uniform_datapath) return false;
      mark(c.used, kSlot32, kCbHandleBits);
      mark(c.operand, kSlot32, kCbHandleBits);
      c.put("c[UR");
      c.put_uint(get(c.bits, kSlot32, kCbHandleBits));
    } else {
      mark(c.used, kCbIndex, kCbIndexBits);
      mark(c.operand, kCbIndex, kCbIndexBits);
      c.put("c[");
      c.emit_hex(get(c.bits, kCbIndex, kCbIndexBits));
    }
    c.put("][");
    c.emit_hex(get(c.bits, kCbOffset, kCbOffsetBits));
    c.put("]");
  } else {
    // A uniform register source (forms 6 and 7) sets bit 91.
    const uint32_t width = c.generation.wide_uniform_registers ? 8 : 6;
    mark(c.used, kSlot32, width);
    mark(c.used, kUniformBit, 1);
    cand.constrained += 1;
    if (get(c.bits, kUniformBit, 1) != 1) return false;
    emit_register(c, get(c.bits, kSlot32, width), true);
  }
  emit_operand_end(c, m);
  return ok;
}

// --- SM 2.x / 3.0 operand forms (ShaderIsa.md 6.2) and SM 3.2 ALU forms (6.3) --------------------------------------------------------------

bool is_sm70_form(DecodeForm form) {
  return form == DecodeForm::Alu || form == DecodeForm::UniformAlu || form == DecodeForm::Fp16Alu || form == DecodeForm::UniformMov;
}

// The register slots of a generation's forms: width, the zero register, and the bit positions.
struct OldLayout {
  uint8_t reg_bits, zero, dst, src0, src1, src2;
};
constexpr OldLayout kSm20Layout{6, 63, 14, 20, 26, 49};    // 6.2
constexpr OldLayout kSm32Layout{8, 255, 2, 10, 23, 42};    // 6.3
constexpr uint32_t kSm20Kind = 46, kSm20Imm = 26, kSm20ImmSign = 45, kSm20Limm = 26;
constexpr uint32_t kSm20CbOffset = 26, kSm20CbOffsetBits = 16, kSm20CbIndex = 42, kSm20CbIndexBits = 4;
constexpr uint32_t kSm32Order = 62, kSm32Imm = 23, kSm32ImmSign = 59;
constexpr uint32_t kSm32CbOffset = 23, kSm32CbOffsetBits = 14, kSm32CbIndex = 37, kSm32CbIndexBits = 5;
constexpr uint32_t kImm20Bits = 19;   // the immediate's low 19 bits; the sign is a separate bit

// A register operand of an SM 2.x - 3.7 form. An operand the form does not have ("unused", "no dst") is not part of the form: its bits are
// read only where a row of the table claims them, so a stray value shows as an unused bit.
void old_register(Context& c, StringView name, uint32_t lo, const OldLayout& l) {
  const uint64_t value = get(c.bits, lo, l.reg_bits);
  mark(c.used, lo, l.reg_bits);
  c.emit(name);
  c.put("=");
  if (value == l.zero) {
    c.put("RZ");
    return;
  }
  c.put("R");
  c.put_uint(value);
}

// A constant-buffer word: c[index][byte offset] (SM 3.2 stores the offset in words).
void old_cbuf(Context& c, StringView name, uint32_t offset_lo, uint32_t offset_bits, uint32_t index_lo, uint32_t index_bits, uint32_t scale) {
  mark(c.used, offset_lo, offset_bits);
  mark(c.operand, offset_lo, offset_bits);
  mark(c.used, index_lo, index_bits);
  mark(c.operand, index_lo, index_bits);
  c.emit(name);
  c.put("=c[");
  c.emit_hex(get(c.bits, index_lo, index_bits));
  c.put("][");
  c.emit_hex(get(c.bits, offset_lo, offset_bits) * scale);
  c.put("]");
}

// A 20-bit immediate: the low 19 bits and the sign elsewhere. A float immediate is the value's top 20 bits; an integer sign-extends.
void old_imm20(Context& c, StringView name, uint32_t lo, uint32_t sign_bit, bool float_imm) {
  mark(c.used, lo, kImm20Bits);
  mark(c.operand, lo, kImm20Bits);
  mark(c.used, sign_bit, 1);
  mark(c.operand, sign_bit, 1);
  const uint64_t raw = get(c.bits, lo, kImm20Bits) | (get(c.bits, sign_bit, 1) << kImm20Bits);
  const uint64_t value = float_imm ? raw << 12 : (raw | (0u - (raw >> kImm20Bits)) << 20) & 0xffffffffu;
  c.emit(name);
  c.put("=");
  c.emit_hex(value);
}

// SM 2.x / 3.0: the destination, source 0, then source 1 in the variable slot (or the 32-bit immediate) and source 2.
bool sm20_form(Context& c, Candidate& cand, const DecodeEntry& e) {
  const OldLayout& l = kSm20Layout;
  if (e.dst == DecodeRole::Operand) old_register(c, "dst", l.dst, l);
  if (e.src0 == DecodeRole::Operand) old_register(c, "src0", l.src0, l);
  if (e.form == DecodeForm::Sm20Imm32) {
    mark(c.used, kSm20Limm, 32);
    mark(c.operand, kSm20Limm, 32);
    c.emit("src1=");
    c.emit_hex(get(c.bits, kSm20Limm, 32));
    return true;
  }
  const uint32_t kind = static_cast<uint32_t>(get(c.bits, kSm20Kind, 2));
  mark(c.used, kSm20Kind, 2);
  cand.constrained += 2;
  const bool has_src2 = e.src2 == DecodeRole::Operand;
  switch (kind) {
    case 0:
      old_register(c, "src1", l.src1, l);
      break;
    case 1:
      old_cbuf(c, "src1", kSm20CbOffset, kSm20CbOffsetBits, kSm20CbIndex, kSm20CbIndexBits, 1);
      break;
    case 2:
      // The constant buffer is source 2; source 1 (a register) moves to the source-2 slot. Only forms with a source 2 have it.
      if (!has_src2) return false;
      old_register(c, "src1", l.src2, l);
      old_cbuf(c, "src2", kSm20CbOffset, kSm20CbOffsetBits, kSm20CbIndex, kSm20CbIndexBits, 1);
      return true;
    default:
      old_imm20(c, "src1", kSm20Imm, kSm20ImmSign, e.typed);
      break;
  }
  if (has_src2) old_register(c, "src2", l.src2, l);
  return true;
}

// SM 3.2: the immediate form (selector 1, in the opcode) or the register / c[] form with its operand order in 63:62.
bool sm32_form(Context& c, Candidate& cand, const DecodeEntry& e) {
  const OldLayout& l = kSm32Layout;
  if (e.dst == DecodeRole::Operand) old_register(c, "dst", l.dst, l);
  old_register(c, "src0", l.src0, l);
  const bool has_src2 = e.src2 == DecodeRole::Operand;
  if (e.form == DecodeForm::Sm32AluImm) {
    old_imm20(c, "src1", kSm32Imm, kSm32ImmSign, e.typed);
    if (has_src2) old_register(c, "src2", l.src2, l);
    return true;
  }
  const uint32_t order = static_cast<uint32_t>(get(c.bits, kSm32Order, 2));
  mark(c.used, kSm32Order, 2);
  cand.constrained += 2;
  switch (order) {
    case 3:   // register, register, register
      old_register(c, "src1", l.src1, l);
      break;
    case 1:   // register, c[], register
      old_cbuf(c, "src1", kSm32CbOffset, kSm32CbOffsetBits, kSm32CbIndex, kSm32CbIndexBits, 4);
      break;
    case 2:   // register, register, c[]: only forms with a source 2
      if (!has_src2) return false;
      old_register(c, "src1", l.src2, l);
      old_cbuf(c, "src2", kSm32CbOffset, kSm32CbOffsetBits, kSm32CbIndex, kSm32CbIndexBits, 4);
      return true;
    default:
      return false;
  }
  if (has_src2) old_register(c, "src2", l.src2, l);
  return true;
}

// --- the common fields ----------------------------------------------------------------------------------------------------------------

// The guard and, from Volta, the control fields inside the instruction. False for a barrier index of 6.
bool common_fields(Context& c) {
  GuardField guard;
  if (guard_field(c.generation, &guard)) {
    mark(c.used, guard.predicate_bit, 3);
    mark(c.used, guard.invert_bit, 1);
    const uint64_t p = get(c.bits, guard.predicate_bit, 3);
    const bool inv = get(c.bits, guard.invert_bit, 1) != 0;
    if (p != 7 || inv) {
      c.emit("@");
      if (inv) c.put("!");
      c.put("P");
      c.put_uint(p);
    }
  }
  if (c.generation.encoder != Encoder::Sm70) return true;
  mark(c.used, 105, 4);                // stall
  mark(c.used, 110, 3);                // write barrier
  mark(c.used, 113, 3);                // read barrier
  mark(c.used, 116, 6);                // wait mask
  if (c.generation.control_yield_reuse) {
    mark(c.used, 109, 1);              // yield
    mark(c.used, 122, 4);              // reuse
  }
  return get(c.bits, 110, 3) != 6 && get(c.bits, 113, 3) != 6;
}

// Checks (and with a text, describes) one entry. Fills c.used.
Candidate evaluate(Context& c, const DecodeEntry& e, ArrayView<const DecodeField> fields) {
  Candidate cand;
  cand.constrained = bit_count(e.mask[0]) + bit_count(e.mask[1]);
  for (uint32_t w = 0; w < 2; ++w) c.used[w] |= e.mask[w];
  c.emit(e.instruction);
  bool ok = common_fields(c);
  for (uint32_t i = 0; i < e.field_count; ++i) {
    const DecodeField& f = fields[e.first_field + i];
    if (sm_in(f.sm_lo, f.sm_hi, c.generation.sm)) mark_field(c.covered, effective(f, c.generation));
  }
  if (is_sm70_form(e.form)) {
    // The operation bits of an ALU opcode are 8:0 (the mask); the form is checked here.
    ok = alu_form(c, cand, e) && ok;
  } else if (e.form == DecodeForm::Sm20Slot || e.form == DecodeForm::Sm20Imm32) {
    ok = sm20_form(c, cand, e) && ok;
  } else if (e.form == DecodeForm::Sm32AluImm || e.form == DecodeForm::Sm32AluReg) {
    ok = sm32_form(c, cand, e) && ok;
  }
  for (uint32_t i = 0; i < e.field_count; ++i) {
    const DecodeField& f = fields[e.first_field + i];
    if (!sm_in(f.sm_lo, f.sm_hi, c.generation.sm)) continue;
    const Ranges r = effective(f, c.generation);
    mark_field(c.used, r);
    const uint64_t value = field_value(c.bits, r);
    if (!f.definite) continue;   // its bits are allowed; whether the row applies is not visible in the bits
    if (f.kind == DecodeKind::Fixed) {
      // A constant row under an immediate or constant-buffer operand of this form is the operand's (I2F's "61:60 = 0" in form 4).
      uint64_t bits_of[2] = {0, 0};
      mark_field(bits_of, r);
      if (((bits_of[0] & c.operand[0]) | (bits_of[1] & c.operand[1])) != 0) continue;
      cand.constrained += r.width;
      if (value != f.value) ok = false;
      continue;
    }
    const StringView text(f.text);
    const Enumeration en = enumeration(text, value);
    if (en.present && !en.listed && !en.wildcard) ok = false;
    if (value == 0 && !(en.present && en.listed)) continue;   // a field at zero is not shown
    c.emit(label(text));
    c.put("=");
    if (en.present && en.listed && !en.wildcard) {
      c.put(en.name);
    } else {
      c.emit_hex(value);
    }
  }
  cand.ok = ok;
  return cand;
}

DecodeStatus decode(const Generation& generation, Encoder encoder, const uint64_t (&bits)[2], Decoded* out) {
  const Table t = table(encoder);
  // The entry that reads every set bit wins over one that leaves some unread (a codegen form beside NAK's: BAR with a result register), then
  // the one that constrains the most bits.
  const DecodeEntry* best = nullptr;
  const DecodeEntry* first_match = nullptr;
  uint32_t best_constrained = 0;
  bool best_complete = false;
  for (const DecodeEntry& e : t.entries) {
    if (!sm_in(e.sm_lo, e.sm_hi, generation.sm)) continue;
    if ((bits[0] & e.mask[0]) != e.value[0] || (bits[1] & e.mask[1]) != e.value[1]) continue;
    if (first_match == nullptr) first_match = &e;
    Context c(generation, bits);
    const Candidate cand = evaluate(c, e, t.fields);
    if (!cand.ok) continue;
    const bool complete = ((bits[0] & ~c.used[0]) | (bits[1] & ~c.used[1])) == 0;
    if (best == nullptr || (complete && !best_complete) || (complete == best_complete && cand.constrained > best_constrained)) {
      best = &e;
      best_constrained = cand.constrained;
      best_complete = complete;
    }
  }
  out->bits[0] = bits[0];
  out->bits[1] = bits[1];
  out->form = 0;
  out->text.clear();
  if (best == nullptr) [[unlikely]] {
    out->entry = first_match;
    out->used[0] = out->used[1] = 0;
    out->unused[0] = bits[0];
    out->unused[1] = bits[1];
    return first_match == nullptr ? DecodeStatus::Invalid : DecodeStatus::BadField;
  }
  Context c(generation, bits);
  c.text = &out->text;
  (void)evaluate(c, *best, t.fields);
  out->entry = best;
  out->form = is_sm70_form(best->form) ? static_cast<uint8_t>(get(bits, kForm, 3)) : 0;
  out->used[0] = c.used[0];
  out->used[1] = c.used[1];
  out->unused[0] = bits[0] & ~c.used[0];
  out->unused[1] = bits[1] & ~c.used[1];
  out->text_complete = c.text_ok;
  return DecodeStatus::Ok;
}

// A Maxwell control field (6.4): the write barrier (7:5) and read barrier (10:8) are scoreboards 0-5 or 7 (none).
bool control_field_ok(uint32_t field) { return ((field >> 5) & 7) != 6 && ((field >> 8) & 7) != 6; }

}  // namespace

ArrayView<const DecodeEntry> decode_entries(Encoder encoder) { return table(encoder).entries; }
ArrayView<const DecodeField> decode_fields(Encoder encoder) { return table(encoder).fields; }

DecodeStatus sm70_decode(ArrayView<const uint32_t> words, const Generation& generation, Decoded* out) {
  if (generation.encoder != Encoder::Sm70) [[unlikely]] return DecodeStatus::WrongGeneration;
  if (words.size() < 4) [[unlikely]] return DecodeStatus::Truncated;
  const uint64_t bits[2] = {uint64_t{words[0]} | (uint64_t{words[1]} << 32), uint64_t{words[2]} | (uint64_t{words[3]} << 32)};
  return decode(generation, Encoder::Sm70, bits, out);
}

DecodeStatus sm50_decode(ArrayView<const uint32_t> words, const Generation& generation, Decoded* out) {
  if (generation.encoder != Encoder::Sm50) [[unlikely]] return DecodeStatus::WrongGeneration;
  if (words.size() < 2) [[unlikely]] return DecodeStatus::Truncated;
  const uint64_t bits[2] = {uint64_t{words[0]} | (uint64_t{words[1]} << 32), 0};
  return decode(generation, Encoder::Sm50, bits, out);
}

DecodeStatus sm32_decode(ArrayView<const uint32_t> words, const Generation& generation, Decoded* out) {
  if (generation.encoder != Encoder::Sm32) [[unlikely]] return DecodeStatus::WrongGeneration;
  if (words.size() < 2) [[unlikely]] return DecodeStatus::Truncated;
  const uint64_t bits[2] = {uint64_t{words[0]} | (uint64_t{words[1]} << 32), 0};
  return decode(generation, Encoder::Sm32, bits, out);
}

DecodeStatus sm20_decode(ArrayView<const uint32_t> words, const Generation& generation, Decoded* out) {
  if (generation.encoder != Encoder::Sm20) [[unlikely]] return DecodeStatus::WrongGeneration;
  if (words.size() < 2) [[unlikely]] return DecodeStatus::Truncated;
  const uint64_t bits[2] = {uint64_t{words[0]} | (uint64_t{words[1]} << 32), 0};
  return decode(generation, Encoder::Sm20, bits, out);
}

DecodeStatus decode_instruction(ArrayView<const uint32_t> words, const Generation& generation, Decoded* out) {
  switch (generation.encoder) {
    case Encoder::Sm70: return sm70_decode(words, generation, out);
    case Encoder::Sm50: return sm50_decode(words, generation, out);
    case Encoder::Sm32: return sm32_decode(words, generation, out);
    case Encoder::Sm20: return sm20_decode(words, generation, out);
    case Encoder::Nv50: break;
  }
  return DecodeStatus::WrongGeneration;
}

bool kepler_byte_known(uint8_t byte) {
  // 0x20-0x3f and 0x40-0x5f: stall n (after an attribute store for the second); 0x00 long wait; 0x04 dual issue; 0xc2 TEXBAR (6.3).
  const uint32_t high = byte & 0xe0u;
  return high == 0x20u || high == 0x40u || byte == kKeplerLongWait || byte == kKeplerDualIssue || byte == kKeplerTexBar;
}

namespace {

// A Kepler scheduling word (6.3): the fixed bits of the generation's base value, the seven bytes known. `*dual` carries "the previous
// instruction's byte was dual issue" across groups: two in a row are not allowed.
bool kepler_sched_ok(uint64_t word, Framing framing, bool* dual) {
  const bool sm30 = framing == Framing::KeplerSm30;
  const uint64_t base = sm30 ? kKeplerSm30SchedBase : kKeplerSm32SchedBase;
  const uint32_t first = sm30 ? 4 : 2;
  const uint64_t byte_bits = ((uint64_t{1} << (8 * kKeplerGroupInstructions)) - 1) << first;
  if ((word & ~byte_bits) != base) [[unlikely]] return false;
  for (uint32_t i = 0; i < kKeplerGroupInstructions; ++i) {
    const uint8_t byte = static_cast<uint8_t>(word >> (first + 8 * i));
    if (!kepler_byte_known(byte)) [[unlikely]] return false;
    const bool this_dual = byte == kKeplerDualIssue;
    if (this_dual && *dual) [[unlikely]] return false;
    *dual = this_dual;
  }
  return true;
}

// Every 64-bit instruction from `at` (in 32-bit words) through `count` instructions decodes with no unused bit.
DecodeStatus check_instructions(ArrayView<const uint32_t> words, const Generation& generation, uint64_t at, uint64_t count, uint32_t* offset,
                                bool* unused_bits) {
  Decoded decoded;
  for (uint64_t i = 0; i < count; ++i) {
    const uint64_t word = at + i * 2;
    *offset = static_cast<uint32_t>(word * 4);
    if (words.size() - word < 2) [[unlikely]] return DecodeStatus::Truncated;
    const DecodeStatus status = decode_instruction(words.subview(word, 2), generation, &decoded);
    if (status != DecodeStatus::Ok) [[unlikely]] return status;
    if (decoded.unused[0] != 0) [[unlikely]] {
      *unused_bits = true;
      return DecodeStatus::Ok;
    }
  }
  return DecodeStatus::Ok;
}

}  // namespace

DecodeStatus validate_program(ArrayView<const uint32_t> words, const Generation& generation, uint32_t* offset, bool* unused_bits) {
  *offset = 0;
  *unused_bits = false;
  Decoded decoded;
  if (generation.encoder == Encoder::Sm20 && generation.framing == Framing::None) {
    // Fermi: 64-bit instructions with nothing between them (6.2).
    if (words.size() % 2 != 0) [[unlikely]] {
      *offset = static_cast<uint32_t>((words.size() - 1) * 4);
      return DecodeStatus::Truncated;
    }
    return check_instructions(words, generation, 0, words.size() / 2, offset, unused_bits);
  }
  if ((generation.encoder == Encoder::Sm20 || generation.encoder == Encoder::Sm32) &&
      (generation.framing == Framing::KeplerSm30 || generation.framing == Framing::KeplerSm32)) {
    // Groups of a scheduling word and seven instructions (6.3).
    constexpr uint64_t kGroupWords = 2 * (kKeplerGroupInstructions + 1);
    bool dual = false;
    for (uint64_t at = 0; at < words.size(); at += kGroupWords) {
      *offset = static_cast<uint32_t>(at * 4);
      if (words.size() - at < kGroupWords) [[unlikely]] return DecodeStatus::Truncated;
      const uint64_t sched = uint64_t{words[at]} | (uint64_t{words[at + 1]} << 32);
      if (!kepler_sched_ok(sched, generation.framing, &dual)) [[unlikely]] return DecodeStatus::BadField;
      const DecodeStatus status = check_instructions(words, generation, at + 2, kKeplerGroupInstructions, offset, unused_bits);
      if (status != DecodeStatus::Ok || *unused_bits) [[unlikely]] return status;
    }
    return DecodeStatus::Ok;
  }
  if (generation.encoder == Encoder::Sm70) {
    for (uint64_t at = 0; at < words.size(); at += 4) {
      *offset = static_cast<uint32_t>(at * 4);
      if (words.size() - at < 4) [[unlikely]] return DecodeStatus::Truncated;
      const DecodeStatus status = sm70_decode(words.subview(at, 4), generation, &decoded);
      if (status != DecodeStatus::Ok) [[unlikely]] return status;
      if ((decoded.unused[0] | decoded.unused[1]) != 0) [[unlikely]] {
        *unused_bits = true;
        return DecodeStatus::Ok;
      }
    }
    return DecodeStatus::Ok;
  }
  if (generation.encoder == Encoder::Sm50) {
    // Bundles of a control word and three instructions (6.4).
    for (uint64_t at = 0; at < words.size(); at += 8) {
      *offset = static_cast<uint32_t>(at * 4);
      if (words.size() - at < 8) [[unlikely]] return DecodeStatus::Truncated;
      const uint64_t control = uint64_t{words[at]} | (uint64_t{words[at + 1]} << 32);
      if ((control >> 63) != 0) [[unlikely]] {
        *unused_bits = true;
        return DecodeStatus::Ok;
      }
      for (uint32_t i = 0; i < kBundleInstructions; ++i) {
        if (!control_field_ok(static_cast<uint32_t>((control >> (21 * i)) & 0x1fffff))) [[unlikely]] return DecodeStatus::BadField;
      }
      for (uint64_t i = 0; i < kBundleInstructions; ++i) {
        const uint64_t word = at + 2 + i * 2;
        *offset = static_cast<uint32_t>(word * 4);
        const DecodeStatus status = sm50_decode(words.subview(word, 2), generation, &decoded);
        if (status != DecodeStatus::Ok) [[unlikely]] return status;
        if (decoded.unused[0] != 0) [[unlikely]] {
          *unused_bits = true;
          return DecodeStatus::Ok;
        }
      }
    }
    return DecodeStatus::Ok;
  }
  return DecodeStatus::WrongGeneration;
}

}  // namespace hardware::nv_isa
