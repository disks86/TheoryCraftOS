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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaText.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhall.hpp"

namespace hardware::mali_isa {

using table::Instruction;
using table::Kind;
using table::OperandKind;
using table::Role;
using table::Slot;

void TextWriter::put(char c) {
  if (used_ >= out_.size()) [[unlikely]] {
    overflow_ = true;
    return;
  }
  out_[used_++] = c;
}

void TextWriter::put(StringView text) {
  for (const char c : text) put(c);
}

void TextWriter::put_unsigned(uint64_t value, bool hex) {
  char digits[24];
  uint32_t n = 0;
  const uint64_t base = hex ? 16 : 10;
  do {
    const uint32_t d = static_cast<uint32_t>(value % base);
    digits[n++] = static_cast<char>(d < 10 ? '0' + d : 'A' + d - 10);
    value /= base;
  } while (value != 0 && n < sizeof(digits));
  if (hex) put("0x");
  while (n > 0) put(digits[--n]);
}

void TextWriter::put_signed(int64_t value) {
  if (value < 0) {
    put('-');
    put_unsigned(0 - static_cast<uint64_t>(value));
  } else {
    put_unsigned(static_cast<uint64_t>(value));
  }
}

const char* parse_error_name(ParseError error) {
  static constexpr const char* kNames[] = {"none", "unknown mnemonic", "bad modifier", "missing modifier", "bad operand", "wrong operand count",
                                           "not encodable"};
  const uint32_t i = static_cast<uint32_t>(error);
  return i < 7 ? kNames[i] : "?";
}

namespace {

bool is_source_kind(Kind kind) { return kind == Kind::Source || kind == Kind::Source64; }
bool table_sources(const table::TableSet& t) { return t.isa == Isa::Valhall || t.isa == Isa::V15; }

bool parse_number(StringView text, int64_t* out) {
  if (text.empty()) return false;
  bool negative = false;
  uint64_t i = 0;
  if (text[0] == '-') {
    negative = true;
    i = 1;
  }
  uint64_t base = 10;
  if (text.size() > i + 2 && text[i] == '0' && (text[i + 1] == 'x' || text[i + 1] == 'X')) {
    base = 16;
    i += 2;
  }
  if (i >= text.size()) return false;
  uint64_t v = 0;
  for (; i < text.size(); ++i) {
    const char c = text[i];
    uint64_t d;
    if (c >= '0' && c <= '9') d = static_cast<uint64_t>(c - '0');
    else if (base == 16 && c >= 'a' && c <= 'f') d = static_cast<uint64_t>(c - 'a' + 10);
    else if (base == 16 && c >= 'A' && c <= 'F') d = static_cast<uint64_t>(c - 'A' + 10);
    else return false;
    if (v > (~uint64_t{0} - d) / base) [[unlikely]] return false;
    v = v * base + d;
  }
  *out = negative ? static_cast<int64_t>(0 - v) : static_cast<int64_t>(v);
  return true;
}

// Splits `text` at the first `c`: `head` before it, `rest` after it (empty without one).
void split_at(StringView text, char c, StringView* head, StringView* rest) {
  const uint64_t at = text.find(c);
  if (at == StringView::npos) {
    *head = text;
    *rest = StringView();
    return;
  }
  *head = text.substr(0, at);
  *rest = text.substr(at + 1);
}

StringView trim(StringView text) {
  uint64_t a = 0, b = text.size();
  while (a < b && text[a] == ' ') ++a;
  while (b > a && text[b - 1] == ' ') --b;
  return text.substr(a, b - a);
}

// The FAU page an instruction's sources imply (0xFF: none of them reads the FAU).
uint8_t implied_page(const Codec& codec, const Instruction& ins, const DecodedWord& d) {
  const table::TableSet& t = codec.tables();
  if (!table_sources(t)) return 0xFF;
  for (uint32_t k = 0; k < ins.operand_count; ++k) {
    const table::Operand& op = t.operands[ins.operand_first + k];
    if (op.kind != OperandKind::Source || op.slot == table::kNone) continue;
    const Slot& s = t.slot(ins, op.slot);
    if (!is_source_kind(s.kind)) continue;
    const valhall::Source src = valhall::decode_source(static_cast<uint16_t>(d.values[s.canon]), 0, t.isa == Isa::V15);
    if (src.kind == valhall::SourceKind::Uniform || src.kind == valhall::SourceKind::Special) {
      const Optional<uint32_t> page = codec.slot_named(d.index, "fau_page_index");
      return page.has_value() ? static_cast<uint8_t>(d.values[page.value()]) : 0;
    }
  }
  return 0xFF;
}

void put_value(const Codec& codec, const Slot& s, uint8_t arch, int64_t v, TextWriter& out) {
  if (s.kind == Kind::Enum) {
    const Optional<StringView> sym = codec.enum_symbol(s.enum_name, arch, v);
    if (sym.has_value()) {
      out.put(sym.value());
      return;
    }
  }
  if (s.kind == Kind::Int || s.kind == Kind::PcRelSigned) out.put_signed(v);
  else out.put_unsigned(static_cast<uint64_t>(v), s.kind == Kind::Bits || s.kind == Kind::Float32 || is_source_kind(s.kind));
}

// Whether a modifier is left out of the text: one the opcode fixes (the word implies it); its default; without one, "none" (an enumeration) or zero
// (a number).
bool modifier_silent(const Codec& codec, const Slot& s, uint8_t arch, int64_t v) {
  if (s.role == Role::Fixed || s.role == Role::StateFixed) return true;
  if ((s.flags & table::kSlotHasDefault) != 0) return v == static_cast<int64_t>(s.value);
  if (s.kind != Kind::Enum) return v == 0;
  const Optional<uint32_t> none = codec.enum_value(s.enum_name, arch, "none");
  return none.has_value() && static_cast<int64_t>(none.value()) == v;
}

// The value a field the syntax does not name has when the text leaves it out.
int64_t hidden_default(const Slot& s) { return (s.flags & table::kSlotHasDefault) != 0 ? static_cast<int64_t>(s.value) : 0; }

void put_modifier(const Codec& codec, const Slot& s, uint8_t arch, int64_t v, TextWriter& out, bool with_name = false) {
  out.put('.');
  if (with_name || s.kind != Kind::Enum || !codec.enum_symbol(s.enum_name, arch, v).has_value()) {
    out.put(codec.tables().name(s.name));
    out.put('=');
  }
  put_value(codec, s, arch, v, out);
}

void put_valhall_source(const valhall::Source& src, uint8_t arch, TextWriter& out) {
  switch (src.kind) {
    case valhall::SourceKind::Register:
      if (src.last_use) out.put('^');
      out.put('r');
      out.put_unsigned(src.index);
      return;
    case valhall::SourceKind::Uniform:
      out.put('u');
      out.put_unsigned(src.index);
      out.put(src.word ? ".w1" : ".w0");
      return;
    case valhall::SourceKind::Constant: {
      const uint32_t value = valhall::small_constant(src.index, arch);
      const Optional<uint8_t> first = valhall::find_small_constant(value, arch);
      if (first.has_value() && first.value() == src.index) {
        out.put_unsigned(value, true);
      } else {
        out.put('k');
        out.put_unsigned(src.index);
      }
      return;
    }
    case valhall::SourceKind::Special: {
      const StringView name = valhall::special_name(src.page, src.index);
      if (!name.empty()) {
        out.put(name);
      } else {
        out.put('s');
        out.put_unsigned(src.page);
        out.put('_');
        out.put_unsigned(src.index);
      }
      out.put(src.word ? ".w1" : ".w0");
      return;
    }
    case valhall::SourceKind::Unknown:
      out.put("raw");
      out.put_unsigned(src.raw, true);
      return;
  }
}

}  // namespace

bool format_instruction(const Codec& codec, uint8_t arch, const DecodedWord& d, TextWriter& out) {
  const table::TableSet& t = codec.tables();
  if (d.index >= codec.instruction_count()) [[unlikely]] return false;
  const Instruction& ins = t.instructions[d.index];
  const bool v15 = t.isa == Isa::V15;
  out.put(t.name(ins.name));

  // Which slots the syntax names; the others are written as .name=value when not zero.
  bool named[kMaxSlots] = {};
  for (uint32_t k = 0; k < ins.modifier_count; ++k) named[t.slot(ins, t.modifier_refs[ins.modifier_first + k]).canon] = true;
  for (uint32_t k = 0; k < ins.operand_count; ++k) {
    const table::Operand& op = t.operands[ins.operand_first + k];
    if (op.slot != table::kNone) named[t.slot(ins, op.slot).canon] = true;
    for (uint32_t m = 0; m < op.modifier_count; ++m) named[t.slot(ins, t.modifier_refs[op.modifier_first + m]).canon] = true;
  }
  for (uint32_t k = 0; k < ins.modifier_count; ++k) {
    const Slot& s = t.slot(ins, t.modifier_refs[ins.modifier_first + k]);
    if (!modifier_silent(codec, s, arch, d.values[s.canon])) put_modifier(codec, s, arch, d.values[s.canon], out);
  }
  const uint8_t page = implied_page(codec, ins, d);
  for (uint32_t i = 0; i < ins.slot_count; ++i) {
    const Slot& s = t.slot(ins, i);
    const bool settable = s.role == Role::Field || s.role == Role::Virtual || s.role == Role::StateField;
    if (!settable || named[s.canon] || s.canon != i || d.values[s.canon] == hidden_default(s)) continue;
    if (page != 0xFF && t.name(s.name) == "fau_page_index") continue;
    put_modifier(codec, s, arch, d.values[s.canon], out, true);
    named[s.canon] = true;
  }

  for (uint32_t k = 0; k < ins.operand_count; ++k) {
    const table::Operand& op = t.operands[ins.operand_first + k];
    out.put(k == 0 ? " " : ", ");
    const Slot* s = op.slot != table::kNone ? &t.slot(ins, op.slot) : nullptr;
    switch (op.kind) {
      case OperandKind::Dest:
        out.put('r');
        out.put_unsigned(s ? static_cast<uint64_t>(d.values[s->canon]) : 0);
        break;
      case OperandKind::StagingRead:
      case OperandKind::StagingWrite:
        if (s) {
          out.put("@r");
          out.put_unsigned(static_cast<uint64_t>(d.values[s->canon]));
        } else {
          out.put("@sr");
        }
        break;
      case OperandKind::StagingBifrost:
        out.put("@sr");
        break;
      case OperandKind::Source:
        if (!s) {
          out.put(t.name(op.name));   // read through the tuple's FAU index (Bifrost ATEST's datum)
        } else if (is_source_kind(s->kind) && table_sources(t)) {
          const uint8_t fau = page == 0xFF ? 0 : page;
          valhall::Source src = valhall::decode_source(static_cast<uint16_t>(d.values[s->canon]), fau, v15);
          put_valhall_source(src, arch, out);
        } else {
          put_value(codec, *s, arch, d.values[s->canon], out);
        }
        break;
      case OperandKind::Immediate:
      case OperandKind::Label:
        out.put('#');
        if (s) put_value(codec, *s, arch, d.values[s->canon], out);
        break;
    }
    for (uint32_t m = 0; m < op.modifier_count; ++m) {
      const Slot& ms = t.slot(ins, t.modifier_refs[op.modifier_first + m]);
      if (!modifier_silent(codec, ms, arch, d.values[ms.canon])) put_modifier(codec, ms, arch, d.values[ms.canon], out);
    }
  }
  return !out.overflow();
}

namespace {

// One modifier token against a list of modifier slots, starting at `*position` (they come in syntax order).
bool assign_modifier(const Codec& codec, const Instruction& ins, uint8_t arch, ArrayView<const uint16_t> slots, uint32_t* position, StringView token,
                     int64_t (&values)[kMaxSlots], bool (&assigned)[kMaxSlots]) {
  const table::TableSet& t = codec.tables();
  StringView name, value_text;
  split_at(token, '=', &name, &value_text);
  for (uint32_t k = *position; k < slots.size(); ++k) {
    const Slot& s = t.slot(ins, slots[k]);
    if (!value_text.empty() || token.find('=') != StringView::npos) {
      if (t.name(s.name) != name) continue;
      int64_t v = 0;
      if (s.kind == Kind::Enum) {
        const Optional<uint32_t> e = codec.enum_value(s.enum_name, arch, value_text);
        if (e.has_value()) v = e.value();
        else if (!parse_number(value_text, &v)) return false;
      } else if (!parse_number(value_text, &v)) {
        return false;
      }
      values[s.canon] = v;
      assigned[s.canon] = true;
      *position = k + 1;
      return true;
    }
    if (s.kind != Kind::Enum) continue;
    const Optional<uint32_t> e = codec.enum_value(s.enum_name, arch, token);
    if (!e.has_value()) continue;
    values[s.canon] = e.value();
    assigned[s.canon] = true;
    *position = k + 1;
    return true;
  }
  return false;
}

bool parse_valhall_source(StringView* parts, uint32_t part_count, uint32_t* used, uint8_t arch, valhall::Source* out) {
  const StringView base = parts[0];
  if (base.empty()) return false;
  auto word_of = [&](uint8_t* word) {
    if (part_count < 2 || (parts[1] != "w0" && parts[1] != "w1")) return false;
    *word = parts[1] == "w1" ? 1 : 0;
    *used = 2;
    return true;
  };
  int64_t n = 0;
  *used = 1;
  const bool digit1 = base.size() > 1 && base[1] >= '0' && base[1] <= '9';
  if (base[0] == '^' || (base[0] == 'r' && (digit1 || base.starts_with("raw")))) {
    if (base.starts_with("raw")) {
      if (!parse_number(base.substr(3), &n) || n < 0 || n > 0x1FF) return false;
      out->kind = valhall::SourceKind::Unknown;
      out->raw = static_cast<uint16_t>(n);
      return true;
    }
    const bool last = base[0] == '^';
    const StringView reg = base.substr(last ? 1 : 0);
    if (reg.size() < 2 || reg[0] != 'r' || !parse_number(reg.substr(1), &n) || n < 0 || n > 127) return false;
    *out = valhall::register_source(static_cast<uint8_t>(n), last);
    return true;
  }
  if (base[0] == 'u' && base.size() > 1 && base[1] >= '0' && base[1] <= '9') {
    uint8_t w = 0;
    if (!parse_number(base.substr(1), &n) || n < 0 || n > 127 || !word_of(&w)) return false;
    *out = valhall::uniform_source(static_cast<uint8_t>(n), w);
    return true;
  }
  if (base[0] == 'k' && base.size() > 1 && base[1] >= '0' && base[1] <= '9') {
    if (!parse_number(base.substr(1), &n) || n < 0 || n > 31) return false;
    *out = valhall::constant_source(static_cast<uint8_t>(n));
    return true;
  }
  if (base[0] >= '0' && base[0] <= '9') {
    if (!parse_number(base, &n) || n < 0 || n > 0xFFFFFFFFLL) return false;
    const Optional<uint8_t> index = valhall::find_small_constant(static_cast<uint32_t>(n), arch);
    if (!index.has_value()) return false;
    *out = valhall::constant_source(index.value());
    return true;
  }
  uint8_t page = 0, index = 0, w = 0;
  if (valhall::find_special(base, &page, &index)) {
    if (!word_of(&w)) return false;
    *out = valhall::special_source(page, index, w);
    return true;
  }
  if (base[0] == 's') {
    StringView p, i;
    split_at(base.substr(1), '_', &p, &i);
    int64_t pv = 0, iv = 0;
    if (!parse_number(p, &pv) || !parse_number(i, &iv) || pv < 0 || pv > 3 || iv < 0 || iv > 15 || !word_of(&w)) return false;
    *out = valhall::special_source(static_cast<uint8_t>(pv), static_cast<uint8_t>(iv), w);
    return true;
  }
  return false;
}

constexpr uint32_t kMaxParts = 12;

uint32_t split_dots(StringView text, StringView (&parts)[kMaxParts]) {
  uint32_t n = 0;
  StringView rest = text;
  while (n < kMaxParts) {
    StringView head;
    split_at(rest, '.', &head, &rest);
    parts[n++] = head;
    if (rest.empty() && text.size() > 0 && text[text.size() - 1] != '.') break;
    if (rest.empty()) break;
  }
  return n;
}

ParsedInstruction try_parse(const Codec& codec, uint8_t arch, uint16_t index, StringView modifiers_text, StringView operands_text) {
  const table::TableSet& t = codec.tables();
  const Instruction& ins = t.instructions[index];
  ParsedInstruction r;
  r.index = index;
  codec.set_defaults(index, r.values);
  bool assigned[kMaxSlots] = {};
  // Instruction modifiers, then the fields the syntax does not name.
  uint16_t hidden[kMaxSlots];
  uint32_t hidden_count = 0;
  bool named[kMaxSlots] = {};
  for (uint32_t k = 0; k < ins.modifier_count; ++k) named[t.slot(ins, t.modifier_refs[ins.modifier_first + k]).canon] = true;
  for (uint32_t k = 0; k < ins.operand_count; ++k) {
    const table::Operand& op = t.operands[ins.operand_first + k];
    if (op.slot != table::kNone) named[t.slot(ins, op.slot).canon] = true;
    for (uint32_t m = 0; m < op.modifier_count; ++m) named[t.slot(ins, t.modifier_refs[op.modifier_first + m]).canon] = true;
  }
  for (uint32_t i = 0; i < ins.slot_count; ++i) {
    const Slot& s = t.slot(ins, i);
    if ((s.role == Role::Field || s.role == Role::Virtual || s.role == Role::StateField) && !named[s.canon] && s.canon == i)
      hidden[hidden_count++] = static_cast<uint16_t>(i);
  }
  const ArrayView<const uint16_t> ins_mods = t.modifier_refs.subview(ins.modifier_first, ins.modifier_count);
  uint32_t position = 0, hidden_position = 0;
  StringView rest = modifiers_text;
  while (!rest.empty()) {
    StringView token;
    split_at(rest, '.', &token, &rest);
    if (assign_modifier(codec, ins, arch, ins_mods, &position, token, r.values, assigned)) continue;
    if (token.find('=') != StringView::npos &&
        assign_modifier(codec, ins, arch, ArrayView<const uint16_t>(hidden, hidden_count), &hidden_position, token, r.values, assigned))
      continue;
    r.error = ParseError::BadModifier;
    return r;
  }

  // Operands.
  uint8_t page = 0xFF;
  const bool v15 = t.isa == Isa::V15;
  uint32_t count = 0;
  rest = trim(operands_text);
  while (!rest.empty()) {
    StringView item;
    split_at(rest, ',', &item, &rest);
    item = trim(item);
    rest = trim(rest);
    if (count >= ins.operand_count) {
      r.error = ParseError::OperandCount;
      return r;
    }
    const table::Operand& op = t.operands[ins.operand_first + count];
    ++count;
    StringView parts[kMaxParts];
    const uint32_t part_count = split_dots(item, parts);
    uint32_t used = 1;
    const Slot* s = op.slot != table::kNone ? &t.slot(ins, op.slot) : nullptr;
    int64_t n = 0;
    bool ok = false;
    switch (op.kind) {
      case OperandKind::Dest:
        ok = s && parts[0].size() >= 2 && parts[0][0] == 'r' && parse_number(parts[0].substr(1), &n);
        break;
      case OperandKind::StagingRead:
      case OperandKind::StagingWrite:
        if (!s) ok = parts[0] == "@sr";
        else ok = parts[0].size() >= 3 && parts[0].starts_with("@r") && parse_number(parts[0].substr(2), &n);
        break;
      case OperandKind::StagingBifrost:
        ok = parts[0] == "@sr";
        break;
      case OperandKind::Source:
        if (!s) {
          ok = parts[0] == t.name(op.name);
        } else if (is_source_kind(s->kind) && table_sources(t)) {
          valhall::Source src;
          uint16_t field = 0;
          ok = parse_valhall_source(parts, part_count, &used, arch, &src);
          src.wide = s->kind == Kind::Source64;
          ok = ok && valhall::encode_source(src, v15, &field, &page);
          n = field;
        } else if (s->kind == Kind::Enum) {
          const Optional<uint32_t> e = codec.enum_value(s->enum_name, arch, parts[0]);
          ok = e.has_value();
          if (ok) n = e.value();
        } else {
          ok = parse_number(parts[0], &n);
        }
        break;
      case OperandKind::Immediate:
      case OperandKind::Label:
        ok = s && parts[0].size() >= 2 && parts[0][0] == '#';
        if (ok) {
          const StringView v = parts[0].substr(1);
          const Optional<uint32_t> e = s->kind == Kind::Enum ? codec.enum_value(s->enum_name, arch, v) : Optional<uint32_t>();
          if (e.has_value()) n = e.value();
          else ok = parse_number(v, &n);
        }
        break;
    }
    if (!ok) {
      r.error = ParseError::BadOperand;
      return r;
    }
    if (s) {
      r.values[s->canon] = n;
      assigned[s->canon] = true;
    }
    const ArrayView<const uint16_t> op_mods = t.modifier_refs.subview(op.modifier_first, op.modifier_count);
    uint32_t op_position = 0;
    for (uint32_t p = used; p < part_count; ++p) {
      if (!assign_modifier(codec, ins, arch, op_mods, &op_position, parts[p], r.values, assigned)) {
        r.error = ParseError::BadModifier;
        return r;
      }
    }
  }
  if (count != ins.operand_count) {
    r.error = ParseError::OperandCount;
    return r;
  }
  if (page != 0xFF) {
    const Optional<uint32_t> fau = codec.slot_named(index, "fau_page_index");
    if (!fau.has_value()) {
      r.error = ParseError::BadOperand;
      return r;
    }
    if (assigned[fau.value()] && r.values[fau.value()] != page) {
      r.error = ParseError::BadOperand;
      return r;
    }
    r.values[fau.value()] = page;
  }

  // Modifiers left out: the default (already set), or "none" for one without a default.
  for (uint32_t i = 0; i < ins.slot_count; ++i) {
    const Slot& s = t.slot(ins, i);
    if (assigned[s.canon] || (s.flags & table::kSlotHasDefault) != 0 || !named[s.canon] || s.kind != Kind::Enum) continue;
    bool is_modifier = false;
    for (uint32_t k = 0; k < ins.modifier_count; ++k) is_modifier = is_modifier || t.slot(ins, t.modifier_refs[ins.modifier_first + k]).canon == s.canon;
    for (uint32_t k = 0; k < ins.operand_count; ++k) {
      const table::Operand& op = t.operands[ins.operand_first + k];
      for (uint32_t m = 0; m < op.modifier_count; ++m) is_modifier = is_modifier || t.slot(ins, t.modifier_refs[op.modifier_first + m]).canon == s.canon;
    }
    if (!is_modifier) continue;
    const Optional<uint32_t> none = codec.enum_value(s.enum_name, arch, "none");
    if (!none.has_value()) {
      r.error = ParseError::MissingModifier;
      return r;
    }
    r.values[s.canon] = none.value();
    assigned[s.canon] = true;
  }
  r.codec = codec.encode(index, arch, r.values, &r.word);
  if (r.codec != CodecStatus::Ok) r.error = ParseError::NotEncodable;
  return r;
}

}  // namespace

ParsedInstruction parse_instruction(const Codec& codec, uint8_t arch, Optional<table::Unit> unit, StringView text) {
  ParsedInstruction best;
  best.error = ParseError::UnknownMnemonic;
  text = trim(text);
  StringView head, operands;
  split_at(text, ' ', &head, &operands);
  // The mnemonic is the longest dotted prefix of the head that names an instruction; the rest are modifiers.
  for (uint64_t end = head.size(); end > 0; --end) {
    if (end != head.size() && head[end] != '.') continue;
    const StringView mnemonic = head.substr(0, end);
    const StringView modifiers = end == head.size() ? StringView() : head.substr(end + 1);
    uint16_t from = 0;
    for (;;) {
      const Optional<uint16_t> index = codec.find(mnemonic, arch, unit, from);
      if (!index.has_value()) break;
      ParsedInstruction r = try_parse(codec, arch, index.value(), modifiers, operands);
      if (r.error == ParseError::None) return r;
      if (best.error == ParseError::UnknownMnemonic || r.error == ParseError::NotEncodable) best = r;
      from = static_cast<uint16_t>(index.value() + 1);
    }
  }
  return best;
}

}  // namespace hardware::mali_isa
