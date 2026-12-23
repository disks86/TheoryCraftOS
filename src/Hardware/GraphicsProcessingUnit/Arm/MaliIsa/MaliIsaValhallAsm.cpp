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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhallAsm.hpp"

namespace hardware::mali_isa::valhall {

namespace {

constexpr uint32_t kMaxLine = 256;

struct Label {
  StringView name;
  uint32_t index;
};

struct Reference {
  StringView name;
  uint32_t item;
  uint32_t line;
};

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r'; }

StringView trim(StringView text) {
  uint64_t a = 0, b = text.size();
  while (a < b && is_space(text[a])) ++a;
  while (b > a && is_space(text[b - 1])) --b;
  return text.substr(a, b - a);
}

bool is_identifier(StringView name) {
  if (name.empty()) return false;
  for (uint64_t i = 0; i < name.size(); ++i) {
    const char c = name[i];
    const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    const bool digit = c >= '0' && c <= '9';
    if (!(letter || (digit && i > 0))) return false;
  }
  return true;
}

// A staging register operand, not a label: `@sr` or `@r<digits>`.
bool is_register_name(StringView name) {
  if (name == "sr") return true;
  if (name.size() < 2 || name[0] != 'r') return false;
  for (uint64_t i = 1; i < name.size(); ++i)
    if (name[i] < '0' || name[i] > '9') return false;
  return true;
}

}  // namespace

const char* assemble_error_name(AssembleError error) {
  static constexpr const char* kNames[] = {"none",           "out of memory",   "bad instruction", "bad label",   "duplicate label",
                                           "unknown label",  "label operand",   "offset out of range", "line too long"};
  const uint32_t i = static_cast<uint32_t>(error);
  return i < 9 ? kNames[i] : "?";
}

AssembleStatus assemble_program(const Codec& codec, uint8_t arch, allocators::IAllocator& allocator, StringView text, List<ProgramItem>& out) {
  AssembleStatus status;
  out.clear();
  List<Label> labels(allocator);
  List<Reference> references(allocator);
  auto fail = [&](AssembleError error, uint32_t line) {
    status.error = error;
    status.line = line;
    out.clear();
    return status;
  };

  uint32_t line_number = 0;
  StringView rest = text;
  while (!rest.empty()) {
    ++line_number;
    StringView line = rest;
    const uint64_t newline = rest.find('\n');
    if (newline == StringView::npos) {
      rest = StringView();
    } else {
      line = rest.substr(0, newline);
      rest = rest.substr(newline + 1);
    }
    for (uint64_t i = 0; i + 1 < line.size(); ++i) {
      if (line[i] == '/' && line[i + 1] == '/') {
        line = line.substr(0, i);
        break;
      }
    }
    line = trim(line);
    // Labels in front of the instruction.
    for (;;) {
      uint64_t end = 0;
      while (end < line.size() && !is_space(line[end]) && line[end] != ':') ++end;
      if (end >= line.size() || line[end] != ':') break;
      const StringView name = line.substr(0, end);
      if (!is_identifier(name) || is_register_name(name)) [[unlikely]] return fail(AssembleError::BadLabel, line_number);
      for (const Label& l : labels)
        if (l.name == name) [[unlikely]] return fail(AssembleError::DuplicateLabel, line_number);
      if (!labels.push_back(Label{name, static_cast<uint32_t>(out.count())})) [[unlikely]] return fail(AssembleError::OutOfMemory, line_number);
      line = trim(line.substr(end + 1));
    }
    if (line.empty()) continue;
    if (line.size() >= kMaxLine) [[unlikely]] return fail(AssembleError::LineTooLong, line_number);

    // `@label` operands become `#0` for the parser; the target is resolved below.
    char buffer[kMaxLine + 8];
    TextWriter rewritten(ArrayView<char>(buffer, sizeof(buffer)));
    StringView reference;
    uint64_t i = 0;
    while (i < line.size()) {
      const char c = line[i];
      const bool starts_operand = c == '@' && (i == 0 || is_space(line[i - 1]) || line[i - 1] == ',');
      if (!starts_operand) {
        rewritten.put(c);
        ++i;
        continue;
      }
      uint64_t end = i + 1;
      while (end < line.size() && line[end] != ',' && !is_space(line[end])) ++end;
      const StringView name = line.substr(i + 1, end - i - 1);
      if (is_register_name(name)) {
        rewritten.put(line.substr(i, end - i));
      } else {
        if (!reference.empty() || !is_identifier(name)) [[unlikely]] return fail(AssembleError::LabelOperand, line_number);
        reference = name;
        rewritten.put("#0");
      }
      i = end;
    }
    if (rewritten.overflow()) [[unlikely]] return fail(AssembleError::LineTooLong, line_number);
    const ParsedInstruction parsed = parse_instruction(codec, arch, Optional<table::Unit>(), rewritten.text());
    if (parsed.error != ParseError::None) [[unlikely]] {
      status.parse = parsed.error;
      return fail(AssembleError::BadInstruction, line_number);
    }
    if (!reference.empty()) {
      InstructionInfo info;
      if (!analyze(codec, arch, parsed.word, &info) || !info.has_label) [[unlikely]] return fail(AssembleError::LabelOperand, line_number);
      if (!references.push_back(Reference{reference, static_cast<uint32_t>(out.count()), line_number})) [[unlikely]]
        return fail(AssembleError::OutOfMemory, line_number);
    }
    if (out.count() >= kNoTarget - 1 || !out.push_back(ProgramItem{parsed.word, kNoTarget, 0})) [[unlikely]]
      return fail(AssembleError::OutOfMemory, line_number);
  }

  for (const Reference& r : references) {
    const Label* found = nullptr;
    for (const Label& l : labels)
      if (l.name == r.name) found = &l;
    if (!found) [[unlikely]] return fail(AssembleError::UnknownLabel, r.line);
    out[r.item].target = found->index;
  }
  uint32_t failed = kNoTarget;
  const ProgramError resolved = resolve_targets(codec, arch, out.view(), &failed);
  if (resolved != ProgramError::None) [[unlikely]] {
    uint32_t line = 0;
    for (const Reference& r : references)
      if (r.item == failed) line = r.line;
    return fail(resolved == ProgramError::OffsetRange ? AssembleError::OffsetRange : AssembleError::LabelOperand, line);
  }
  return status;
}

bool disassemble_program(const Codec& codec, uint8_t arch, allocators::IAllocator& allocator, ArrayView<const uint64_t> words, TextWriter& out) {
  const uint64_t n = words.size();
  if (n >= kNoTarget) [[unlikely]] return false;
  List<uint32_t> label_of(allocator);   // per position 0 .. n: the label number + 1, 0 for none
  List<uint32_t> target_of(allocator);  // per instruction: its target position, kNoTarget for none
  if (!label_of.resize(n + 1) || !target_of.resize(n)) [[unlikely]] return false;
  for (uint64_t i = 0; i < n; ++i) {
    InstructionInfo info;
    if (!analyze(codec, arch, words[i], &info)) [[unlikely]] return false;
    target_of[i] = kNoTarget;
    if (!info.has_label || info.label_bytes % 8 != 0) continue;
    const int64_t target = static_cast<int64_t>(i) + 1 + info.label_bytes / 8;
    if (target < 0 || target > static_cast<int64_t>(n)) continue;
    target_of[i] = static_cast<uint32_t>(target);
    label_of[static_cast<uint64_t>(target)] = 1;
  }
  uint32_t next = 0;
  for (uint64_t p = 0; p <= n; ++p)
    if (label_of[p] != 0) label_of[p] = ++next;

  const table::TableSet& t = codec.tables();
  for (uint64_t i = 0; i <= n; ++i) {
    if (label_of[i] != 0) {
      out.put('L');
      out.put_unsigned(label_of[i] - 1);
      out.put(":\n");
    }
    if (i == n) break;
    DecodedWord d;
    if (codec.decode(words[i], arch, Optional<table::Unit>(), &d) != CodecStatus::Ok) [[unlikely]] return false;
    char buffer[kMaxLine];
    TextWriter line(ArrayView<char>(buffer, sizeof(buffer)));
    if (!format_instruction(codec, arch, d, line)) [[unlikely]] return false;
    const StringView text = line.text();
    out.put("  ");
    if (target_of[i] == kNoTarget) {
      out.put(text);
      out.put('\n');
      continue;
    }
    // The label operand's text (`#bytes`) is replaced: find it by its position among the operands.
    const table::Instruction& ins = t.instructions[d.index];
    uint32_t label_operand = 0;
    for (uint32_t k = 0; k < ins.operand_count; ++k)
      if (t.operands[ins.operand_first + k].kind == table::OperandKind::Label) label_operand = k;
    uint64_t start = text.find(' ');
    for (uint32_t k = 0; k < label_operand && start != StringView::npos; ++k) start = text.find(',', start + 1);
    if (start == StringView::npos) [[unlikely]] return false;
    start += text[start] == ',' ? 2 : 1;   // ", " between operands, " " after the mnemonic
    uint64_t end = text.find(',', start);
    if (end == StringView::npos) end = text.size();
    if (start >= text.size() || text[start] != '#') [[unlikely]] return false;
    out.put(text.substr(0, start));
    out.put("@L");
    out.put_unsigned(label_of[target_of[i]] - 1);
    out.put(text.substr(end));
    out.put('\n');
  }
  return !out.overflow();
}

}  // namespace hardware::mali_isa::valhall
