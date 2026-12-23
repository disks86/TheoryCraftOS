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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Decoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Table.hpp"

namespace hardware::nv_isa {

namespace {

constexpr uint32_t kMaxDepth = 8;

ArrayView<const Nv50EnvydisTable> tables() { return ArrayView<const Nv50EnvydisTable>(kNv50EnvydisTables, sizeof(kNv50EnvydisTables) / sizeof(kNv50EnvydisTables[0])); }
ArrayView<const Nv50EnvydisRow> rows() { return ArrayView<const Nv50EnvydisRow>(kNv50EnvydisRows, sizeof(kNv50EnvydisRows) / sizeof(kNv50EnvydisRows[0])); }
ArrayView<const Nv50OperandDef> operands() { return ArrayView<const Nv50OperandDef>(kNv50OperandDefs, sizeof(kNv50OperandDefs) / sizeof(kNv50OperandDefs[0])); }

const Nv50EnvydisTable* find_table(StringView name) {
  for (const Nv50EnvydisTable& t : tables()) {
    if (StringView(t.name) == name) return &t;
  }
  return nullptr;
}

const Nv50OperandDef* find_operand(StringView name) {
  for (const Nv50OperandDef& o : operands()) {
    if (StringView(o.name) == name) return &o;
  }
  return nullptr;
}

uint64_t field_mask(Nv50Bits b) { return b.width == 0 ? 0 : (b.width >= 64 ? ~uint64_t{0} : ((uint64_t{1} << b.width) - 1)) << b.lo; }
uint64_t extract(uint64_t bits, Nv50Bits b) { return b.width == 0 ? 0 : (bits & field_mask(b)) >> b.lo; }
// A field split over two ranges, the first holding the low bits.
uint64_t extract2(uint64_t bits, const Nv50Bits (&f)[2]) { return extract(bits, f[0]) | (extract(bits, f[1]) << f[0].width); }
uint64_t mask2(const Nv50Bits (&f)[2]) { return field_mask(f[0]) | field_mask(f[1]); }
uint32_t width2(const Nv50Bits (&f)[2]) { return uint32_t{f[0].width} + f[1].width; }

struct Context {
  uint64_t bits;
  uint8_t type_bit;
  uint8_t chips;
  Nv50Decoded* out;
  bool long_form;
};

bool emit(Context& c, StringView text) {
  if (!c.out->text.empty() && !c.out->text.push_back(' ')) [[unlikely]] return false;
  return c.out->text.append(text);
}

bool append_hex(FixedString<64>& s, uint64_t v) {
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

// A value of `width` bits, sign-extended when the operand is signed.
bool append_value(FixedString<64>& s, uint64_t v, uint32_t width, bool is_signed) {
  if (is_signed && width > 0 && width < 64 && ((v >> (width - 1)) & 1) != 0) {
    const uint64_t magnitude = (uint64_t{1} << width) - v;
    return s.push_back('-') && append_hex(s, magnitude);
  }
  return append_hex(s, v);
}

bool append_register(FixedString<64>& s, StringView file, uint64_t number, uint8_t registers, bool half) {
  if (!s.push_back('$') || !s.append(file)) [[unlikely]] return false;
  if (half) return s.append_uint(number >> 1) && s.push_back((number & 1) != 0 ? 'h' : 'l');
  if (!s.append_uint(number)) [[unlikely]] return false;
  if (registers == 2) return s.push_back('d');
  if (registers == 4) return s.push_back('q');
  return true;
}

Nv50DecodeStatus operand(Context& c, const Nv50OperandDef& o, uint32_t depth);
Nv50DecodeStatus table(Context& c, const Nv50EnvydisTable& t, uint32_t depth);

// One entry's "decodes as" text, token by token.
Nv50DecodeStatus entry(Context& c, StringView text, uint32_t depth) {
  uint64_t at = 0;
  while (at < text.size()) {
    while (at < text.size() && text[at] == ' ') ++at;
    if (at >= text.size()) break;
    uint64_t end = at;
    if (text[at] == '(') {
      // "(invalid)" or "(nothing)"
      while (end < text.size() && text[end] != ')') ++end;
      if (end < text.size()) ++end;
    } else {
      while (end < text.size() && text[end] != ' ') ++end;
    }
    const StringView token = text.substr(at, end - at);
    at = end;
    if (token == "(invalid)") return Nv50DecodeStatus::Invalid;
    if (token == "(nothing)") continue;
    if (token.size() >= 2 && token[0] == '`' && token[token.size() - 1] == '`') {
      if (!emit(c, token.substr(1, token.size() - 2))) [[unlikely]] return Nv50DecodeStatus::TextTooLong;
      continue;
    }
    if (token.size() >= 2 && token[0] == '[' && token[token.size() - 1] == ']') {
      const Nv50EnvydisTable* t = find_table(token.substr(1, token.size() - 2));
      if (t == nullptr) [[unlikely]] return Nv50DecodeStatus::Invalid;
      const Nv50DecodeStatus s = table(c, *t, depth + 1);
      if (s != Nv50DecodeStatus::Ok) [[unlikely]] return s;
      continue;
    }
    if (token == "OP4B" || token == "OP8B") continue;   // the size, known from bit 0
    if (token == "SESTART") {
      if (!emit(c, "(")) [[unlikely]] return Nv50DecodeStatus::TextTooLong;
      continue;
    }
    if (token == "SEEND") {
      if (!emit(c, ")")) [[unlikely]] return Nv50DecodeStatus::TextTooLong;
      continue;
    }
    if (token == "DISCARD") {
      if (!emit(c, "#")) [[unlikely]] return Nv50DecodeStatus::TextTooLong;
      continue;
    }
    const Nv50OperandDef* o = find_operand(token);
    if (o == nullptr) [[unlikely]] return Nv50DecodeStatus::Invalid;
    const Nv50DecodeStatus s = operand(c, *o, depth);
    if (s != Nv50DecodeStatus::Ok) [[unlikely]] return s;
  }
  return Nv50DecodeStatus::Ok;
}

Nv50DecodeStatus table(Context& c, const Nv50EnvydisTable& t, uint32_t depth) {
  if (depth > kMaxDepth) [[unlikely]] return Nv50DecodeStatus::TooDeep;
  const uint64_t visible = c.long_form ? ~uint64_t{0} : 0xffffffffull;
  for (uint32_t k = 0; k < t.count; ++k) {
    const Nv50EnvydisRow& r = rows()[uint64_t{t.first} + k];
    if ((c.bits & r.mask) != r.value) continue;
    // The restrictions: one of the entry's program types; all of its chip features.
    if (r.program_types != 0 && (r.program_types & c.type_bit) == 0) continue;
    if ((r.chips & c.chips) != r.chips) continue;
    c.out->used_bits |= r.mask & visible;
    return entry(c, StringView(r.decodes), depth);
  }
  return Nv50DecodeStatus::Invalid;
}

Nv50DecodeStatus operand(Context& c, const Nv50OperandDef& o, uint32_t depth) {
  FixedString<64> s;
  const bool is_signed = (o.flags & kNv50OperandSigned) != 0;
  switch (o.kind) {
    case Nv50OperandKind::Ignored:
      c.out->used_bits |= mask2(o.field);
      return Nv50DecodeStatus::Ok;
    case Nv50OperandKind::Table: {
      // "see table [lldst]": the table of the operand's name in lower case.
      FixedString<32> name;
      for (const char* p = o.name; *p != 0; ++p) {
        const char ch = (*p >= 'A' && *p <= 'Z') ? static_cast<char>(*p - 'A' + 'a') : *p;
        if (!name.push_back(ch)) [[unlikely]] return Nv50DecodeStatus::Invalid;
      }
      const Nv50EnvydisTable* t = find_table(name.view());
      if (t == nullptr) [[unlikely]] return Nv50DecodeStatus::Invalid;
      return table(c, *t, depth + 1);
    }
    case Nv50OperandKind::Implied:
      if (!append_register(s, o.file, 0, 0, false)) [[unlikely]] return Nv50DecodeStatus::TextTooLong;
      break;
    case Nv50OperandKind::Register:
      c.out->used_bits |= mask2(o.field);
      if (!append_register(s, o.file, extract2(c.bits, o.field), o.registers, (o.flags & kNv50OperandHalf) != 0)) [[unlikely]] {
        return Nv50DecodeStatus::TextTooLong;
      }
      break;
    case Nv50OperandKind::Immediate:
      c.out->used_bits |= mask2(o.field);
      if (!append_value(s, extract2(c.bits, o.field) * o.scale, width2(o.field), is_signed)) [[unlikely]] return Nv50DecodeStatus::TextTooLong;
      break;
    case Nv50OperandKind::Target:
      c.out->used_bits |= mask2(o.field);
      if (!append_hex(s, extract2(c.bits, o.field) * o.scale)) [[unlikely]] return Nv50DecodeStatus::TextTooLong;
      break;
    case Nv50OperandKind::GlobalMemory: {
      c.out->used_bits |= mask2(o.field) | mask2(o.buffer);
      bool ok = s.append(o.file) && s.append_uint(extract2(c.bits, o.buffer)) && s.push_back('[');
      ok = ok && append_register(s, "r", extract2(c.bits, o.field), 0, false) && s.push_back(']');
      if (!ok) [[unlikely]] return Nv50DecodeStatus::TextTooLong;
      break;
    }
    case Nv50OperandKind::Memory: {
      c.out->used_bits |= mask2(o.field) | mask2(o.buffer) | mask2(o.index);
      bool ok = s.append(o.file);
      if (width2(o.buffer) != 0) ok = ok && s.append_uint(extract2(c.bits, o.buffer));
      ok = ok && s.push_back('[');
      // The $a index; a post-increment form is shown with its register even when that is $a0 (no index), so that the two forms differ.
      const uint64_t index = extract2(c.bits, o.index);
      const bool post_increment = (o.flags & kNv50OperandPostIncrement) != 0;
      if (index != 0 || post_increment) {
        ok = ok && append_register(s, "a", index, 0, false) && s.append(post_increment ? "++" : "+");
      }
      // The offset in bytes: the field times the element size, a signed field sign-extended first.
      const uint32_t w = width2(o.field);
      uint64_t raw = extract2(c.bits, o.field);
      if (is_signed && w > 0 && ((raw >> (w - 1)) & 1) != 0) {
        ok = ok && s.push_back('-') && append_hex(s, ((uint64_t{1} << w) - raw) * o.scale);
      } else {
        ok = ok && append_hex(s, raw * o.scale);
      }
      ok = ok && s.push_back(']');
      if (!ok) [[unlikely]] return Nv50DecodeStatus::TextTooLong;
      break;
    }
    case Nv50OperandKind::Vector: {
      // Consecutive registers from the base: the fixed count or the count field plus one, then only those the mask keeps (each kept
      // component takes the next register).
      c.out->used_bits |= mask2(o.field) | mask2(o.count) | mask2(o.mask);
      const uint64_t base = extract2(c.bits, o.field);
      uint32_t n = o.fixed_count != 0 ? o.fixed_count : static_cast<uint32_t>(extract2(c.bits, o.count)) + 1;
      if (width2(o.mask) != 0) n = static_cast<uint32_t>(__builtin_popcountll(extract2(c.bits, o.mask)));
      bool ok = s.push_back('{');
      for (uint32_t k = 0; k < n; ++k) {
        if (k != 0) ok = ok && s.push_back(' ');
        ok = ok && append_register(s, o.file, base + k, 0, false);
      }
      ok = ok && s.push_back('}');
      if (!ok) [[unlikely]] return Nv50DecodeStatus::TextTooLong;
      break;
    }
  }
  if (!emit(c, s.view())) [[unlikely]] return Nv50DecodeStatus::TextTooLong;
  return Nv50DecodeStatus::Ok;
}

uint8_t chip_features(const Generation& g) {
  uint8_t f = 0;
  f |= g.chipset >= 0x84 ? kNv50ChipSm11 : 0;
  f |= g.sm >= 12 ? kNv50ChipSm12 : 0;
  f |= g.sm == 13 ? kNv50ChipFp64 : 0;
  f |= g.sm == 12 ? kNv50ChipD3d10_1 : 0;
  return f;
}

uint8_t type_bit(Nv50ProgramType t) {
  constexpr uint8_t kBits[] = {kNv50TypeVp, kNv50TypeGp, kNv50TypeFp, kNv50TypeCp};
  return kBits[static_cast<uint32_t>(t) & 3];
}

}  // namespace

Nv50DecodeStatus nv50_decode(ArrayView<const uint32_t> words, const Generation& generation, Nv50ProgramType type, Nv50Decoded* out) {
  if (generation.encoder != Encoder::Nv50) [[unlikely]] return Nv50DecodeStatus::WrongGeneration;
  Nv50Decoded d;
  uint32_t w0 = 0, w1 = 0;
  if (!words.try_get(0, &w0)) [[unlikely]] return Nv50DecodeStatus::Truncated;
  const bool long_form = (w0 & 1u) != 0;
  if (long_form && !words.try_get(1, &w1)) [[unlikely]] return Nv50DecodeStatus::Truncated;
  d.size = long_form ? 8 : 4;
  d.bits = uint64_t{w0} | (uint64_t{w1} << 32);
  Context c{d.bits, type_bit(type), chip_features(generation), &d, long_form};
  const Nv50EnvydisTable* root = find_table("root");
  if (root == nullptr) [[unlikely]] return Nv50DecodeStatus::Invalid;
  const Nv50DecodeStatus s = table(c, *root, 0);
  if (s != Nv50DecodeStatus::Ok) [[unlikely]] return s;
  const uint64_t visible = long_form ? ~uint64_t{0} : 0xffffffffull;
  d.used_bits &= visible;
  d.unused_bits = d.bits & ~d.used_bits & visible;
  *out = d;
  return Nv50DecodeStatus::Ok;
}

Nv50DecodeStatus nv50_validate(ArrayView<const uint32_t> words, const Generation& generation, Nv50ProgramType type, uint32_t* offset,
                               bool* has_unused_bits) {
  *has_unused_bits = false;
  uint64_t at = 0;
  while (at < words.size()) {
    *offset = static_cast<uint32_t>(at * 4);
    Nv50Decoded d;
    const Nv50DecodeStatus s = nv50_decode(words.subview(at, words.size() - at), generation, type, &d);
    if (s != Nv50DecodeStatus::Ok) [[unlikely]] return s;
    if (d.unused_bits != 0) [[unlikely]] {
      *has_unused_bits = true;
      return Nv50DecodeStatus::Invalid;
    }
    at += d.size / 4;
  }
  *offset = static_cast<uint32_t>(at * 4);
  return Nv50DecodeStatus::Ok;
}

}  // namespace hardware::nv_isa
