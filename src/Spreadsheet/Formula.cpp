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

#include "Spreadsheet/Formula.hpp"

#include "Script/Number.hpp"
#include "Utility/Move.hpp"

namespace spreadsheet {

// ----------------------------------------------------------------------------------------------------------------------------------------------------
// Pieces

namespace {
constexpr const char* kErrors[] = {"#DIV/0!", "#VALUE!", "#REF!", "#NAME?", "#NUM!", "#N/A", "#NULL!", "#GETTING_DATA", "#SPILL!", "#CALC!"};

uint64_t bracket_end(StringView text, uint64_t at) {
  uint32_t depth = 0;
  for (; at < text.size(); ++at) {
    if (text[at] == '\'' && at + 1 < text.size()) { ++at; continue; }   // (an apostrophe escapes a bracket in a column's name)
    depth += text[at] == '[';
    if (text[at] == ']' && --depth == 0) return at + 1;
  }
  return at;
}
uint64_t error_length(StringView text) {
  for (const char* e : kErrors)
    if (text.size() >= StringView(e).size() && text.first(StringView(e).size()).equals_ignore_case(e)) return StringView(e).size();
  return 0;
}
}  // namespace

FormulaPiece next_piece_of(StringView f, uint64_t* at) {
  FormulaPiece p;
  const uint64_t start = *at;
  if (start >= f.size()) return p;
  auto take = [&](FormulaPiece::Kind kind, uint64_t end) {
    p.kind = kind;
    p.text = f.substr(start, end - start);
    *at = end;
    return p;
  };
  const char c = f[start];
  uint64_t i = start;
  if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
    while (i < f.size() && (f[i] == ' ' || f[i] == '\n' || f[i] == '\r' || f[i] == '\t')) ++i;
    return take(FormulaPiece::Space, i);
  }
  if (c == '"') return take(FormulaPiece::Text, quoted_end(f, start));
  if (c == '#') {
    const uint64_t n = error_length(f.substr(start));
    if (n) return take(FormulaPiece::Error, start + n);
  }
  if (read_reference(f, &i, &p.reference)) return take(FormulaPiece::Reference, i);
  if (is_digit(c) || (c == '.' && start + 1 < f.size() && is_digit(f[start + 1]))) {
    while (i < f.size() && (is_digit(f[i]) || f[i] == '.')) ++i;
    if (i < f.size() && (f[i] | 0x20) == 'e') {
      uint64_t j = i + 1;
      if (j < f.size() && (f[j] == '+' || f[j] == '-')) ++j;
      if (j < f.size() && is_digit(f[j])) {
        while (j < f.size() && is_digit(f[j])) ++j;
        i = j;
      }
    }
    return take(FormulaPiece::Number, i);
  }
  if (c == '[' || c == '\'' || is_name_char(c)) {
    i = c == '[' ? bracket_end(f, start) : c == '\'' ? quoted_end(f, start) : start;
    bool foreign = c == '[' || c == '\'';
    while (i < f.size() && is_name_char(f[i])) ++i;
    if (i < f.size() && f[i] == ':' && i + 1 < f.size() && is_name_char(f[i + 1])) {   // Sheet1:Sheet3!A1
      uint64_t j = i + 1;
      while (j < f.size() && is_name_char(f[j])) ++j;
      if (j < f.size() && f[j] == '!') { i = j; foreign = true; }
    }
    if (i < f.size() && f[i] == '!') {
      const uint64_t n = error_length(f.substr(i + 1));
      if (n) return take(FormulaPiece::Error, i + 1 + n);   // Sheet1!#REF!
      foreign = true;
      ++i;
      while (i < f.size() && (is_name_char(f[i]) || f[i] == '$' || f[i] == ':')) ++i;
    } else if (i < f.size() && f[i] == '[') {
      i = bracket_end(f, i);
      foreign = true;
    }
    if (foreign) return take(FormulaPiece::Foreign, i);
    return take(i < f.size() && f[i] == '(' ? FormulaPiece::Function : FormulaPiece::Name, i);
  }
  const char d = start + 1 < f.size() ? f[start + 1] : '\0';
  const bool two = (c == '<' && (d == '=' || d == '>')) || (c == '>' && d == '=');
  return take(FormulaPiece::Symbol, start + (two ? 2 : 1));
}

bool formula_of(StringView typed, StringView* formula, bool* array) {
  *array = typed.size() > 3 && typed[0] == '{' && typed[1] == '=' && typed.ends_with('}');
  if (*array) {
    *formula = typed.substr(2, typed.size() - 3);
    return true;
  }
  if (typed.size() < 2 || typed[0] != '=') return false;
  *formula = typed.substr(1);
  return true;
}

bool is_portable_formula(allocators::IAllocator& allocator, StringView formula) {
  FormulaTree tree(allocator);
  return tree.parse(formula);
}

// ----------------------------------------------------------------------------------------------------------------------------------------------------
// The tree. Index 0 is a place holder, so that 0 means "none" - which is also what the parsing functions give back when they fail.

uint32_t FormulaTree::add(const FormulaNode& node) {
  if (nodes_.count() >= kMaxNodes) [[unlikely]] return 0;
  if (!nodes_.push_back(node)) [[unlikely]] {
    out_of_memory_ = true;
    return 0;
  }
  return static_cast<uint32_t>(nodes_.count() - 1);
}

void FormulaTree::advance() {
  space_before_ = false;
  for (;;) {
    piece_ = next_piece_of(source_, &at_);
    if (piece_.kind != FormulaPiece::Space) return;
    space_before_ = true;
  }
}

bool FormulaTree::symbol(const char* text) { return piece_.kind == FormulaPiece::Symbol && piece_.text.equals(text); }

bool FormulaTree::parse(StringView formula) {
  nodes_.clear();
  source_ = formula;
  at_ = 0;
  out_of_memory_ = false;
  if (add(FormulaNode()) != 0 || nodes_.count() != 1) [[unlikely]] return false;
  advance();
  root_ = comparison(0);
  return root_ != 0 && piece_.kind == FormulaPiece::End;
}

uint32_t FormulaTree::comparison(uint32_t depth) { return depth > kMaxDepth ? 0 : binary(1, depth); }

// The levels of binary operators, the loosest first: comparisons, &, + and -, * and /, ^.
uint32_t FormulaTree::binary(uint32_t level, uint32_t depth) {
  if (level > 5) return unary(depth);
  uint32_t left = binary(level + 1, depth);
  while (left != 0 && piece_.kind == FormulaPiece::Symbol && binding_of(piece_.text) == level) {
    FormulaNode node;
    node.kind = NodeKind::Binary;
    node.op = piece_.text.equals("<=") ? 'l' : piece_.text.equals(">=") ? 'g' : piece_.text.equals("<>") ? 'n' : piece_.text[0];
    advance();
    const uint32_t right = binary(level + 1, depth);
    if (right == 0) return 0;
    node.child = left;
    nodes_[left].next = right;
    left = add(node);
  }
  return left;
}

uint32_t FormulaTree::unary(uint32_t depth) {
  if (!symbol("-") && !symbol("+")) return postfix(depth);
  if (depth > kMaxDepth) [[unlikely]] return 0;
  FormulaNode node;
  node.kind = NodeKind::Unary;
  node.op = piece_.text[0];
  advance();
  node.child = unary(depth + 1);
  return node.child ? add(node) : 0;
}

uint32_t FormulaTree::postfix(uint32_t depth) {
  uint32_t inner = ranges(depth);
  while (inner != 0 && symbol("%")) {
    advance();
    FormulaNode node;
    node.kind = NodeKind::Percent;
    node.child = inner;
    inner = add(node);
  }
  return inner;
}

// A1:INDEX(...) and, where a blank stands between two references, their intersection.
uint32_t FormulaTree::ranges(uint32_t depth) {
  uint32_t left = primary(depth);
  while (left != 0) {
    const bool colon = symbol(":");
    const bool meet = !colon && space_before_ && (piece_.kind == FormulaPiece::Reference || piece_.kind == FormulaPiece::Name || piece_.kind == FormulaPiece::Function);
    if (!colon && !meet) break;
    if (colon) advance();
    FormulaNode node;
    node.kind = NodeKind::Binary;
    node.op = colon ? ':' : '_';
    const uint32_t right = primary(depth);
    if (right == 0) return 0;
    node.child = left;
    nodes_[left].next = right;
    left = add(node);
  }
  return left;
}

uint32_t FormulaTree::array() {
  FormulaNode node;
  node.kind = NodeKind::Array;
  uint32_t last = 0, columns = 0;
  advance();   // the '{'
  for (;;) {
    FormulaNode item;
    const bool negative = symbol("-");
    if (negative || symbol("+")) advance();
    if (piece_.kind == FormulaPiece::Number) {
      item.kind = NodeKind::Number;
      if (!Sheet::parse_number(piece_.text, &item.number)) return 0;
      if (negative) item.number = -item.number;
    } else if (negative) {
      return 0;
    } else if (piece_.kind == FormulaPiece::Text) {
      item.kind = NodeKind::Text;
      item.text = piece_.text;
    } else if (piece_.kind == FormulaPiece::Name && (piece_.text.equals_ignore_case("TRUE") || piece_.text.equals_ignore_case("FALSE"))) {
      item.kind = NodeKind::Boolean;
      item.number = piece_.text.equals_ignore_case("TRUE");
    } else if (piece_.kind == FormulaPiece::Error) {
      item.kind = NodeKind::Error;
      if (!error_from_text(piece_.text, &item.error)) return 0;
    } else {
      return 0;
    }
    advance();
    const uint32_t index = add(item);
    if (index == 0) return 0;
    if (last) nodes_[last].next = index;
    else node.child = index;
    last = index;
    ++columns;
    const bool row_ends = symbol(";"), ends = symbol("}");
    if (row_ends || ends) {
      if (node.count == 0) node.count = columns;
      if (node.count != columns) return 0;
      columns = 0;
    } else if (!symbol(",")) {
      return 0;
    }
    advance();
    if (ends) return add(node);
  }
}

uint32_t FormulaTree::primary(uint32_t depth) {
  if (depth > kMaxDepth) [[unlikely]] return 0;
  FormulaNode node;
  switch (piece_.kind) {
    case FormulaPiece::Number:
      node.kind = NodeKind::Number;
      if (!Sheet::parse_number(piece_.text, &node.number)) return 0;
      break;
    case FormulaPiece::Text:
      node.kind = NodeKind::Text;
      node.text = piece_.text;
      if (node.text.size() < 2 || !node.text.ends_with('"') || quoted_end(node.text, 0) != node.text.size()) return 0;
      break;
    case FormulaPiece::Reference:
      node.kind = NodeKind::Reference;
      node.reference = piece_.reference;
      break;
    case FormulaPiece::Error:
      node.kind = NodeKind::Error;
      if (!error_from_text(piece_.text.substr(piece_.text.rfind('#')), &node.error)) return 0;
      break;
    case FormulaPiece::Name:
      node.kind = piece_.text.equals_ignore_case("TRUE") || piece_.text.equals_ignore_case("FALSE") ? NodeKind::Boolean : NodeKind::Name;
      node.number = piece_.text.equals_ignore_case("TRUE");
      node.text = piece_.text;
      break;
    case FormulaPiece::Function: {
      node.kind = NodeKind::Function;
      node.text = piece_.text;
      advance();   // to the '('
      advance();
      uint32_t last = 0;
      if (symbol(")")) break;
      for (;;) {
        uint32_t argument = symbol(",") || symbol(")") ? add(FormulaNode()) : comparison(depth + 1);
        if (argument == 0) return 0;
        if (last) nodes_[last].next = argument;
        else node.child = argument;
        last = argument;
        ++node.count;
        if (symbol(")")) break;
        if (!symbol(",")) return 0;
        advance();
      }
      break;
    }
    case FormulaPiece::Symbol: {
      if (symbol("{")) return array();
      if (!symbol("(")) return 0;
      advance();
      uint32_t inner = comparison(depth + 1);
      while (inner != 0 && symbol(",")) {   // (A1:A3,C1:C3): both areas
        advance();
        FormulaNode both;
        both.kind = NodeKind::Binary;
        both.op = ',';
        const uint32_t right = comparison(depth + 1);
        if (right == 0) return 0;
        both.child = inner;
        nodes_[inner].next = right;
        inner = add(both);
      }
      if (inner == 0 || !symbol(")")) return 0;
      node.kind = NodeKind::Group;
      node.child = inner;
      break;
    }
    default: return 0;
  }
  advance();
  return add(node);
}

uint8_t binding_of(StringView op) {
  if (op.empty()) return 0;
  switch (op[0]) {
    case '=':
    case '<':
    case '>': return 1;
    case '&': return 2;
    case '+':
    case '-': return 3;
    case '*':
    case '/': return 4;
    case '^': return 5;
    default: return 0;
  }
}

// ----------------------------------------------------------------------------------------------------------------------------------------------------
// Functions

namespace {
constexpr FunctionInfo kFunctions[] = {
    {"COUNT", 0, 0, 255, 'V', "R"}, {"IF", 1, 2, 3, 'R', "VR"}, {"ISNA", 2, 1, 1, 'V', "V"}, {"ISERROR", 3, 1, 1, 'V', "V"}, {"SUM", 4, 0, 255, 'V', "R"},
    {"AVERAGE", 5, 1, 255, 'V', "R"}, {"MIN", 6, 1, 255, 'V', "R"}, {"MAX", 7, 1, 255, 'V', "R"}, {"ROW", 8, 0, 1, 'V', "R"}, {"COLUMN", 9, 0, 1, 'V', "R"},
    {"NA", 10, 0, 0, 'V', ""}, {"NPV", 11, 2, 255, 'V', "VR"}, {"STDEV", 12, 1, 255, 'V', "R"}, {"DOLLAR", 13, 1, 2, 'V', "V"}, {"FIXED", 14, 1, 3, 'V', "V"},
    {"SIN", 15, 1, 1, 'V', "V"}, {"COS", 16, 1, 1, 'V', "V"}, {"TAN", 17, 1, 1, 'V', "V"}, {"ATAN", 18, 1, 1, 'V', "V"}, {"PI", 19, 0, 0, 'V', ""},
    {"SQRT", 20, 1, 1, 'V', "V"}, {"EXP", 21, 1, 1, 'V', "V"}, {"LN", 22, 1, 1, 'V', "V"}, {"LOG10", 23, 1, 1, 'V', "V"}, {"ABS", 24, 1, 1, 'V', "V"},
    {"INT", 25, 1, 1, 'V', "V"}, {"SIGN", 26, 1, 1, 'V', "V"}, {"ROUND", 27, 2, 2, 'V', "V"}, {"LOOKUP", 28, 2, 3, 'V', "VR"}, {"INDEX", 29, 2, 4, 'R', "RV"},
    {"REPT", 30, 2, 2, 'V', "V"}, {"MID", 31, 3, 3, 'V', "V"}, {"LEN", 32, 1, 1, 'V', "V"}, {"VALUE", 33, 1, 1, 'V', "V"}, {"TRUE", 34, 0, 0, 'V', ""},
    {"FALSE", 35, 0, 0, 'V', ""}, {"AND", 36, 1, 255, 'V', "R"}, {"OR", 37, 1, 255, 'V', "R"}, {"NOT", 38, 1, 1, 'V', "V"}, {"MOD", 39, 2, 2, 'V', "V"},
    {"DCOUNT", 40, 3, 3, 'V', "R"}, {"DSUM", 41, 3, 3, 'V', "R"}, {"DAVERAGE", 42, 3, 3, 'V', "R"}, {"DMIN", 43, 3, 3, 'V', "R"}, {"DMAX", 44, 3, 3, 'V', "R"},
    {"DSTDEV", 45, 3, 3, 'V', "R"}, {"VAR", 46, 1, 255, 'V', "R"}, {"DVAR", 47, 3, 3, 'V', "R"}, {"TEXT", 48, 2, 2, 'V', "V"}, {"LINEST", 49, 1, 4, 'A', "RRVV"},
    {"TREND", 50, 1, 4, 'A', "RRRV"}, {"LOGEST", 51, 1, 4, 'A', "RRVV"}, {"GROWTH", 52, 1, 4, 'A', "RRRV"}, {"PV", 56, 3, 5, 'V', "V"}, {"FV", 57, 3, 5, 'V', "V"},
    {"NPER", 58, 3, 5, 'V', "V"}, {"PMT", 59, 3, 5, 'V', "V"}, {"RATE", 60, 3, 6, 'V', "V"}, {"MIRR", 61, 3, 3, 'V', "RV"}, {"IRR", 62, 1, 2, 'V', "RV"},
    {"RAND", 63, 0, 0, 'V', ""}, {"MATCH", 64, 2, 3, 'V', "VRR"}, {"DATE", 65, 3, 3, 'V', "V"}, {"TIME", 66, 3, 3, 'V', "V"}, {"DAY", 67, 1, 1, 'V', "V"},
    {"MONTH", 68, 1, 1, 'V', "V"}, {"YEAR", 69, 1, 1, 'V', "V"}, {"WEEKDAY", 70, 1, 2, 'V', "V"}, {"HOUR", 71, 1, 1, 'V', "V"}, {"MINUTE", 72, 1, 1, 'V', "V"},
    {"SECOND", 73, 1, 1, 'V', "V"}, {"NOW", 74, 0, 0, 'V', ""}, {"AREAS", 75, 1, 1, 'V', "R"}, {"ROWS", 76, 1, 1, 'V', "R"}, {"COLUMNS", 77, 1, 1, 'V', "R"},
    {"OFFSET", 78, 3, 5, 'R', "RV"}, {"SEARCH", 82, 2, 3, 'V', "V"}, {"TRANSPOSE", 83, 1, 1, 'A', "A"}, {"TYPE", 86, 1, 1, 'V', "V"}, {"ATAN2", 97, 2, 2, 'V', "V"},
    {"ASIN", 98, 1, 1, 'V', "V"}, {"ACOS", 99, 1, 1, 'V', "V"}, {"CHOOSE", 100, 2, 255, 'R', "VR"}, {"HLOOKUP", 101, 3, 4, 'V', "VRRV"}, {"VLOOKUP", 102, 3, 4, 'V', "VRRV"},
    {"ISREF", 105, 1, 1, 'V', "R"}, {"LOG", 109, 1, 2, 'V', "V"}, {"CHAR", 111, 1, 1, 'V', "V"}, {"LOWER", 112, 1, 1, 'V', "V"}, {"UPPER", 113, 1, 1, 'V', "V"},
    {"PROPER", 114, 1, 1, 'V', "V"}, {"LEFT", 115, 1, 2, 'V', "V"}, {"RIGHT", 116, 1, 2, 'V', "V"}, {"EXACT", 117, 2, 2, 'V', "V"}, {"TRIM", 118, 1, 1, 'V', "V"},
    {"REPLACE", 119, 4, 4, 'V', "V"}, {"SUBSTITUTE", 120, 3, 4, 'V', "V"}, {"CODE", 121, 1, 1, 'V', "V"}, {"FIND", 124, 2, 3, 'V', "V"}, {"CELL", 125, 1, 2, 'V', "VR"},
    {"ISERR", 126, 1, 1, 'V', "V"}, {"ISTEXT", 127, 1, 1, 'V', "V"}, {"ISNUMBER", 128, 1, 1, 'V', "V"}, {"ISBLANK", 129, 1, 1, 'V', "V"}, {"T", 130, 1, 1, 'V', "R"},
    {"N", 131, 1, 1, 'V', "R"}, {"DATEVALUE", 140, 1, 1, 'V', "V"}, {"TIMEVALUE", 141, 1, 1, 'V', "V"}, {"SLN", 142, 3, 3, 'V', "V"}, {"SYD", 143, 4, 4, 'V', "V"},
    {"DDB", 144, 4, 5, 'V', "V"}, {"INDIRECT", 148, 1, 2, 'R', "V"}, {"CLEAN", 162, 1, 1, 'V', "V"}, {"MDETERM", 163, 1, 1, 'V', "A"}, {"MINVERSE", 164, 1, 1, 'A', "A"},
    {"MMULT", 165, 2, 2, 'A', "A"}, {"IPMT", 167, 4, 6, 'V', "V"}, {"PPMT", 168, 4, 6, 'V', "V"}, {"COUNTA", 169, 0, 255, 'V', "R"}, {"PRODUCT", 183, 0, 255, 'V', "R"},
    {"FACT", 184, 1, 1, 'V', "V"}, {"DPRODUCT", 189, 3, 3, 'V', "R"}, {"ISNONTEXT", 190, 1, 1, 'V', "V"}, {"STDEVP", 193, 1, 255, 'V', "R"}, {"VARP", 194, 1, 255, 'V', "R"},
    {"DSTDEVP", 195, 3, 3, 'V', "R"}, {"DVARP", 196, 3, 3, 'V', "R"}, {"TRUNC", 197, 1, 2, 'V', "V"}, {"ISLOGICAL", 198, 1, 1, 'V', "V"}, {"DCOUNTA", 199, 3, 3, 'V', "R"},
    {"USDOLLAR", 204, 1, 2, 'V', "V"}, {"FINDB", 205, 2, 3, 'V', "V"}, {"SEARCHB", 206, 2, 3, 'V', "V"}, {"REPLACEB", 207, 4, 4, 'V', "V"}, {"LEFTB", 208, 1, 2, 'V', "V"},
    {"RIGHTB", 209, 1, 2, 'V', "V"}, {"MIDB", 210, 3, 3, 'V', "V"}, {"LENB", 211, 1, 1, 'V', "V"}, {"ROUNDUP", 212, 2, 2, 'V', "V"}, {"ROUNDDOWN", 213, 2, 2, 'V', "V"},
    {"ASC", 214, 1, 1, 'V', "V"}, {"DBCS", 215, 1, 1, 'V', "V"}, {"RANK", 216, 2, 3, 'V', "VRV"}, {"ADDRESS", 219, 2, 5, 'V', "V"}, {"DAYS360", 220, 2, 3, 'V', "V"},
    {"TODAY", 221, 0, 0, 'V', ""}, {"VDB", 222, 5, 7, 'V', "V"}, {"MEDIAN", 227, 1, 255, 'V', "R"}, {"SUMPRODUCT", 228, 1, 255, 'V', "A"}, {"SINH", 229, 1, 1, 'V', "V"},
    {"COSH", 230, 1, 1, 'V', "V"}, {"TANH", 231, 1, 1, 'V', "V"}, {"ASINH", 232, 1, 1, 'V', "V"}, {"ACOSH", 233, 1, 1, 'V', "V"}, {"ATANH", 234, 1, 1, 'V', "V"},
    {"DGET", 235, 3, 3, 'V', "R"}, {"INFO", 244, 1, 1, 'V', "V"}, {"DB", 247, 4, 5, 'V', "V"}, {"FREQUENCY", 252, 2, 2, 'A', "R"}, {"ERROR.TYPE", 261, 1, 1, 'V', "V"},
    {"AVEDEV", 269, 1, 255, 'V', "R"}, {"BETADIST", 270, 3, 5, 'V', "V"}, {"GAMMALN", 271, 1, 1, 'V', "V"}, {"BETAINV", 272, 3, 5, 'V', "V"}, {"BINOMDIST", 273, 4, 4, 'V', "V"},
    {"CHIDIST", 274, 2, 2, 'V', "V"}, {"CHIINV", 275, 2, 2, 'V', "V"}, {"COMBIN", 276, 2, 2, 'V', "V"}, {"CONFIDENCE", 277, 3, 3, 'V', "V"}, {"CRITBINOM", 278, 3, 3, 'V', "V"},
    {"EVEN", 279, 1, 1, 'V', "V"}, {"EXPONDIST", 280, 3, 3, 'V', "V"}, {"FDIST", 281, 3, 3, 'V', "V"}, {"FINV", 282, 3, 3, 'V', "V"}, {"FISHER", 283, 1, 1, 'V', "V"},
    {"FISHERINV", 284, 1, 1, 'V', "V"}, {"FLOOR", 285, 2, 2, 'V', "V"}, {"GAMMADIST", 286, 4, 4, 'V', "V"}, {"GAMMAINV", 287, 3, 3, 'V', "V"}, {"CEILING", 288, 2, 2, 'V', "V"},
    {"HYPGEOMDIST", 289, 4, 4, 'V', "V"}, {"LOGNORMDIST", 290, 3, 3, 'V', "V"}, {"LOGINV", 291, 3, 3, 'V', "V"}, {"NEGBINOMDIST", 292, 3, 3, 'V', "V"}, {"NORMDIST", 293, 4, 4, 'V', "V"},
    {"NORMSDIST", 294, 1, 1, 'V', "V"}, {"NORMINV", 295, 3, 3, 'V', "V"}, {"NORMSINV", 296, 1, 1, 'V', "V"}, {"STANDARDIZE", 297, 3, 3, 'V', "V"}, {"ODD", 298, 1, 1, 'V', "V"},
    {"PERMUT", 299, 2, 2, 'V', "V"}, {"POISSON", 300, 3, 3, 'V', "V"}, {"TDIST", 301, 3, 3, 'V', "V"}, {"WEIBULL", 302, 4, 4, 'V', "V"}, {"SUMXMY2", 303, 2, 2, 'V', "A"},
    {"SUMX2MY2", 304, 2, 2, 'V', "A"}, {"SUMX2PY2", 305, 2, 2, 'V', "A"}, {"CHITEST", 306, 2, 2, 'V', "A"}, {"CORREL", 307, 2, 2, 'V', "A"}, {"COVAR", 308, 2, 2, 'V', "A"},
    {"FORECAST", 309, 3, 3, 'V', "VA"}, {"FTEST", 310, 2, 2, 'V', "A"}, {"INTERCEPT", 311, 2, 2, 'V', "A"}, {"PEARSON", 312, 2, 2, 'V', "A"}, {"RSQ", 313, 2, 2, 'V', "A"},
    {"STEYX", 314, 2, 2, 'V', "A"}, {"SLOPE", 315, 2, 2, 'V', "A"}, {"TTEST", 316, 4, 4, 'V', "AAVV"}, {"PROB", 317, 3, 4, 'V', "AAVV"}, {"DEVSQ", 318, 1, 255, 'V', "R"},
    {"GEOMEAN", 319, 1, 255, 'V', "R"}, {"HARMEAN", 320, 1, 255, 'V', "R"}, {"SUMSQ", 321, 0, 255, 'V', "R"}, {"KURT", 322, 1, 255, 'V', "R"}, {"SKEW", 323, 1, 255, 'V', "R"},
    {"ZTEST", 324, 2, 3, 'V', "RV"}, {"LARGE", 325, 2, 2, 'V', "RV"}, {"SMALL", 326, 2, 2, 'V', "RV"}, {"QUARTILE", 327, 2, 2, 'V', "RV"}, {"PERCENTILE", 328, 2, 2, 'V', "RV"},
    {"PERCENTRANK", 329, 2, 3, 'V', "RV"}, {"MODE", 330, 1, 255, 'V', "A"}, {"TRIMMEAN", 331, 2, 2, 'V', "RV"}, {"TINV", 332, 2, 2, 'V', "V"}, {"CONCATENATE", 336, 0, 255, 'V', "V"},
    {"POWER", 337, 2, 2, 'V', "V"}, {"RADIANS", 342, 1, 1, 'V', "V"}, {"DEGREES", 343, 1, 1, 'V', "V"}, {"SUBTOTAL", 344, 2, 255, 'V', "VR"}, {"SUMIF", 345, 2, 3, 'V', "RVR"},
    {"COUNTIF", 346, 2, 2, 'V', "RV"}, {"COUNTBLANK", 347, 1, 1, 'V', "R"}, {"ISPMT", 350, 4, 4, 'V', "V"}, {"DATEDIF", 351, 3, 3, 'V', "V"}, {"DATESTRING", 352, 1, 1, 'V', "V"},
    {"NUMBERSTRING", 353, 2, 2, 'V', "V"}, {"ROMAN", 354, 1, 2, 'V', "V"}, {"GETPIVOTDATA", 358, 2, 255, 'V', "V"}, {"HYPERLINK", 359, 1, 2, 'V', "V"}, {"PHONETIC", 360, 1, 1, 'V', "R"},
    {"AVERAGEA", 361, 1, 255, 'V', "R"}, {"MAXA", 362, 1, 255, 'V', "R"}, {"MINA", 363, 1, 255, 'V', "R"}, {"STDEVPA", 364, 1, 255, 'V', "R"}, {"VARPA", 365, 1, 255, 'V', "R"},
    {"STDEVA", 366, 1, 255, 'V', "R"}, {"VARA", 367, 1, 255, 'V', "R"}, {"BAHTTEXT", 368, 1, 1, 'V', "V"}, {"CUBEVALUE", 380, 1, 255, 'V', "V"},
    {"HEX2BIN", 384, 1, 2, 'V', "V"}, {"HEX2DEC", 385, 1, 1, 'V', "V"}, {"HEX2OCT", 386, 1, 2, 'V', "V"}, {"DEC2BIN", 387, 1, 2, 'V', "V"}, {"DEC2HEX", 388, 1, 2, 'V', "V"},
    {"DEC2OCT", 389, 1, 2, 'V', "V"}, {"OCT2BIN", 390, 1, 2, 'V', "V"}, {"OCT2HEX", 391, 1, 2, 'V', "V"}, {"OCT2DEC", 392, 1, 1, 'V', "V"}, {"BIN2DEC", 393, 1, 1, 'V', "V"},
    {"BIN2OCT", 394, 1, 2, 'V', "V"}, {"BIN2HEX", 395, 1, 2, 'V', "V"}, {"IMSUB", 396, 2, 2, 'V', "V"}, {"IMDIV", 397, 2, 2, 'V', "V"}, {"IMPOWER", 398, 2, 2, 'V', "V"},
    {"IMABS", 399, 1, 1, 'V', "V"}, {"IMSQRT", 400, 1, 1, 'V', "V"}, {"IMLN", 401, 1, 1, 'V', "V"}, {"IMLOG2", 402, 1, 1, 'V', "V"}, {"IMLOG10", 403, 1, 1, 'V', "V"},
    {"IMSIN", 404, 1, 1, 'V', "V"}, {"IMCOS", 405, 1, 1, 'V', "V"}, {"IMEXP", 406, 1, 1, 'V', "V"}, {"IMARGUMENT", 407, 1, 1, 'V', "V"}, {"IMCONJUGATE", 408, 1, 1, 'V', "V"},
    {"IMAGINARY", 409, 1, 1, 'V', "V"}, {"IMREAL", 410, 1, 1, 'V', "V"}, {"COMPLEX", 411, 2, 3, 'V', "V"}, {"IMSUM", 412, 1, 255, 'V', "R"}, {"IMPRODUCT", 413, 1, 255, 'V', "R"},
    {"SERIESSUM", 414, 4, 4, 'V', "VVVR"}, {"FACTDOUBLE", 415, 1, 1, 'V', "V"}, {"SQRTPI", 416, 1, 1, 'V', "V"}, {"QUOTIENT", 417, 2, 2, 'V', "V"}, {"DELTA", 418, 1, 2, 'V', "V"},
    {"GESTEP", 419, 1, 2, 'V', "V"}, {"ISEVEN", 420, 1, 1, 'V', "V"}, {"ISODD", 421, 1, 1, 'V', "V"}, {"MROUND", 422, 2, 2, 'V', "V"}, {"ERF", 423, 1, 2, 'V', "V"},
    {"ERFC", 424, 1, 1, 'V', "V"}, {"BESSELJ", 425, 2, 2, 'V', "V"}, {"BESSELK", 426, 2, 2, 'V', "V"}, {"BESSELY", 427, 2, 2, 'V', "V"}, {"BESSELI", 428, 2, 2, 'V', "V"},
    {"XIRR", 429, 2, 3, 'V', "RRV"}, {"XNPV", 430, 3, 3, 'V', "VRR"}, {"PRICEMAT", 431, 5, 6, 'V', "V"}, {"YIELDMAT", 432, 5, 6, 'V', "V"}, {"INTRATE", 433, 4, 5, 'V', "V"},
    {"RECEIVED", 434, 4, 5, 'V', "V"}, {"DISC", 435, 4, 5, 'V', "V"}, {"PRICEDISC", 436, 4, 5, 'V', "V"}, {"YIELDDISC", 437, 4, 5, 'V', "V"}, {"TBILLEQ", 438, 3, 3, 'V', "V"},
    {"TBILLPRICE", 439, 3, 3, 'V', "V"}, {"TBILLYIELD", 440, 3, 3, 'V', "V"}, {"PRICE", 441, 6, 7, 'V', "V"}, {"YIELD", 442, 6, 7, 'V', "V"}, {"DOLLARDE", 443, 2, 2, 'V', "V"},
    {"DOLLARFR", 444, 2, 2, 'V', "V"}, {"NOMINAL", 445, 2, 2, 'V', "V"}, {"EFFECT", 446, 2, 2, 'V', "V"}, {"CUMPRINC", 447, 6, 6, 'V', "V"}, {"CUMIPMT", 448, 6, 6, 'V', "V"},
    {"EDATE", 449, 2, 2, 'V', "V"}, {"EOMONTH", 450, 2, 2, 'V', "V"}, {"YEARFRAC", 451, 2, 3, 'V', "V"}, {"COUPDAYBS", 452, 3, 4, 'V', "V"}, {"COUPDAYS", 453, 3, 4, 'V', "V"},
    {"COUPDAYSNC", 454, 3, 4, 'V', "V"}, {"COUPNCD", 455, 3, 4, 'V', "V"}, {"COUPNUM", 456, 3, 4, 'V', "V"}, {"COUPPCD", 457, 3, 4, 'V', "V"}, {"DURATION", 458, 5, 6, 'V', "V"},
    {"MDURATION", 459, 5, 6, 'V', "V"}, {"ODDLPRICE", 460, 7, 8, 'V', "V"}, {"ODDLYIELD", 461, 7, 8, 'V', "V"}, {"ODDFPRICE", 462, 8, 9, 'V', "V"}, {"ODDFYIELD", 463, 8, 9, 'V', "V"},
    {"RANDBETWEEN", 464, 2, 2, 'V', "V"}, {"WEEKNUM", 465, 1, 2, 'V', "V"}, {"AMORDEGRC", 466, 6, 7, 'V', "V"}, {"AMORLINC", 467, 6, 7, 'V', "V"}, {"CONVERT", 468, 3, 3, 'V', "V"},
    {"ACCRINT", 469, 6, 8, 'V', "V"}, {"ACCRINTM", 470, 4, 5, 'V', "V"}, {"WORKDAY", 471, 2, 3, 'V', "VVR"}, {"NETWORKDAYS", 472, 2, 3, 'V', "VVR"}, {"GCD", 473, 1, 255, 'V', "R"},
    {"MULTINOMIAL", 474, 1, 255, 'V', "R"}, {"LCM", 475, 1, 255, 'V', "R"}, {"FVSCHEDULE", 476, 2, 2, 'V', "VR"},
    {"IFERROR", 480, 2, 2, 'V', "V"}, {"COUNTIFS", 481, 2, 254, 'V', "RV"}, {"SUMIFS", 482, 3, 255, 'V', "RRV"}, {"AVERAGEIF", 483, 2, 3, 'V', "RVR"}, {"AVERAGEIFS", 484, 3, 255, 'V', "RRV"},
};

// Functions that came after Excel 2007: files name them with a prefix.
constexpr StringView kFuture =
    ";ACOT;ACOTH;AGGREGATE;ARABIC;ARRAYTOTEXT;BASE;BETA.DIST;BETA.INV;BINOM.DIST;BINOM.DIST.RANGE;BINOM.INV;BITAND;BITLSHIFT;BITOR;BITRSHIFT;BITXOR;BYCOL;BYROW;CEILING.MATH;CEILING.PRECISE;"
    "CHISQ.DIST;CHISQ.DIST.RT;CHISQ.INV;CHISQ.INV.RT;CHISQ.TEST;CHOOSECOLS;CHOOSEROWS;COMBINA;CONCAT;CONFIDENCE.NORM;CONFIDENCE.T;COT;COTH;COVARIANCE.P;COVARIANCE.S;CSC;CSCH;DAYS;DECIMAL;DROP;"
    "ERF.PRECISE;ERFC.PRECISE;EXPAND;EXPON.DIST;F.DIST;F.DIST.RT;F.INV;F.INV.RT;F.TEST;FILTERXML;FLOOR.MATH;FLOOR.PRECISE;FORECAST.ETS;FORECAST.ETS.CONFINT;FORECAST.ETS.SEASONALITY;"
    "FORECAST.ETS.STAT;FORECAST.LINEAR;FORMULATEXT;GAMMA;GAMMA.DIST;GAMMA.INV;GAMMALN.PRECISE;GAUSS;HSTACK;HYPGEOM.DIST;IFNA;IFS;IMCOSH;IMCOT;IMCSC;IMCSCH;IMSEC;IMSECH;IMSINH;IMTAN;"
    "ISFORMULA;ISOMITTED;ISOWEEKNUM;LAMBDA;LET;LOGNORM.DIST;LOGNORM.INV;MAKEARRAY;MAP;MAXIFS;MINIFS;MODE.MULT;MODE.SNGL;MUNIT;NEGBINOM.DIST;NORM.DIST;NORM.INV;NORM.S.DIST;NORM.S.INV;NUMBERVALUE;"
    "PDURATION;PERCENTILE.EXC;PERCENTILE.INC;PERCENTRANK.EXC;PERCENTRANK.INC;PERMUTATIONA;PHI;POISSON.DIST;QUARTILE.EXC;QUARTILE.INC;RANDARRAY;RANK.AVG;RANK.EQ;REDUCE;RRI;SCAN;SEC;SECH;"
    "SEQUENCE;SHEET;SHEETS;SKEW.P;SORTBY;STDEV.P;STDEV.S;SWITCH;T.DIST;T.DIST.2T;T.DIST.RT;T.INV;T.INV.2T;T.TEST;TAKE;TEXTAFTER;TEXTBEFORE;TEXTJOIN;TEXTSPLIT;TOCOL;TOROW;UNICHAR;UNICODE;UNIQUE;"
    "VALUETOTEXT;VAR.P;VAR.S;VSTACK;WEBSERVICE;WEIBULL.DIST;WRAPCOLS;WRAPROWS;XLOOKUP;XMATCH;XOR;Z.TEST;";
constexpr StringView kWorksheetFuture = ";FILTER;SORT;";
// Of those, the ones OpenFormula has under their own name. The others are "COM.MICROSOFT.NAME" there.
constexpr StringView kOpenFormulaHas =
    ";ACOT;ACOTH;ARABIC;BASE;BINOM.DIST.RANGE;BITAND;BITLSHIFT;BITOR;BITRSHIFT;BITXOR;COMBINA;COT;COTH;CSC;CSCH;DAYS;DECIMAL;GAMMA;GAUSS;IFNA;IMCOSH;IMCOT;IMCSC;IMCSCH;IMSEC;IMSECH;IMSINH;IMTAN;"
    "ISFORMULA;ISOWEEKNUM;MUNIT;NUMBERVALUE;PDURATION;PERMUTATIONA;PHI;RRI;SEC;SECH;SHEET;SHEETS;UNICHAR;UNICODE;XOR;";
constexpr const char* kOpenFormulaNames[][2] = {{"CHIDIST", "LEGACY.CHIDIST"}, {"CHIINV", "LEGACY.CHIINV"}, {"CHITEST", "LEGACY.CHITEST"}, {"FDIST", "LEGACY.FDIST"}, {"FINV", "LEGACY.FINV"},
                                                {"NORMSDIST", "LEGACY.NORMSDIST"}, {"NORMSINV", "LEGACY.NORMSINV"}, {"TDIST", "LEGACY.TDIST"}, {"FORMULATEXT", "FORMULA"}, {"SKEW.P", "SKEWP"}};

bool in_list(StringView list, StringView name) {
  if (name.empty() || name.size() > 40) return false;
  for (uint64_t at = list.find(';'); at != StringView::npos && at + 1 < list.size(); at = list.find(';', at + 1))
    if (at + 1 + name.size() < list.size() && list[at + 1 + name.size()] == ';' && list.substr(at + 1, name.size()).equals_ignore_case(name)) return true;
  return false;
}
}  // namespace

const FunctionInfo* find_function(StringView name) {
  for (const FunctionInfo& f : kFunctions)
    if (name.equals_ignore_case(f.name)) return &f;
  return nullptr;
}

const FunctionInfo* find_function(uint32_t id) {   // (the table is in the order of the numbers)
  uint64_t low = 0, high = sizeof(kFunctions) / sizeof(kFunctions[0]);
  while (low < high) {
    const uint64_t mid = (low + high) / 2;
    if (kFunctions[mid].id < id) low = mid + 1;
    else high = mid;
  }
  return low < sizeof(kFunctions) / sizeof(kFunctions[0]) && kFunctions[low].id == id ? &kFunctions[low] : nullptr;
}

bool is_future_function(StringView name, bool* worksheet) {
  const bool sheet = in_list(kWorksheetFuture, name);
  if (worksheet) *worksheet = sheet;
  return sheet || in_list(kFuture, name);
}

// ----------------------------------------------------------------------------------------------------------------------------------------------------
// Notations

bool append_with_prefixes(String* out, StringView f) {
  for (uint64_t at = 0;;) {
    const FormulaPiece p = next_piece_of(f, &at);
    if (p.kind == FormulaPiece::End) return true;
    bool worksheet = false;
    if (p.kind == FormulaPiece::Function && is_future_function(p.text, &worksheet) && !out->append(worksheet ? "_xlfn._xlws." : "_xlfn.")) [[unlikely]] return false;
    if (!out->append(p.text)) [[unlikely]] return false;
  }
}

StringView without_prefix(StringView name) {
  static constexpr const char* kPrefixes[] = {"_xlfn.", "_xlws."};
  for (const char* prefix : kPrefixes)
    if (name.size() > 6 && name.first(6).equals_ignore_case(prefix)) name = name.substr(6);
  return name;
}

bool append_without_prefixes(String* out, StringView f) {
  for (uint64_t at = 0;;) {
    const FormulaPiece p = next_piece_of(f, &at);
    if (p.kind == FormulaPiece::End) return true;
    StringView text = p.text;
    if (p.kind == FormulaPiece::Function) {
      text = without_prefix(text);
    }
    if (!out->append(text)) [[unlikely]] return false;
  }
}

bool append_r1c1(String* out, StringView f, uint32_t column, uint32_t row) {
  auto part = [&](char letter, uint32_t value, uint32_t here, bool fixed) {
    if (!out->push_back(letter)) [[unlikely]] return false;
    if (fixed) return out->append_uint(uint64_t{value} + 1);
    if (value == here) return true;
    return out->push_back('[') && out->append_int(static_cast<int64_t>(value) - static_cast<int64_t>(here)) && out->push_back(']');
  };
  for (uint64_t at = 0;;) {
    const FormulaPiece p = next_piece_of(f, &at);
    if (p.kind == FormulaPiece::End) return true;
    if (p.kind != FormulaPiece::Reference) {
      if (!out->append(p.text)) [[unlikely]] return false;
      continue;
    }
    const Reference& r = p.reference;
    if (!r.sheet.empty() && (!out->append(r.sheet) || !out->push_back('!'))) [[unlikely]] return false;
    const bool first = (r.whole_columns || part('R', r.r0, row, r.r0_fixed)) && (r.whole_rows || part('C', r.c0, column, r.c0_fixed));
    if (!first) [[unlikely]] return false;
    if ((r.whole_columns && r.c0 == r.c1 && r.c0_fixed == r.c1_fixed) || (r.whole_rows && r.r0 == r.r1 && r.r0_fixed == r.r1_fixed)) continue;   // ("C1" is all of column A)
    if (r.area && (!out->push_back(':') || !(r.whole_columns || part('R', r.r1, row, r.r1_fixed)) || !(r.whole_rows || part('C', r.c1, column, r.c1_fixed)))) [[unlikely]] return false;
  }
}

namespace {
// R, R5, R[-2] (or the same with C).
bool read_r1c1_part(StringView f, uint64_t* at, char letter, uint32_t here, uint32_t limit, uint32_t* value, bool* fixed) {
  uint64_t i = *at;
  if (i >= f.size() || upper(f[i]) != letter) return false;
  ++i;
  *fixed = false;
  int64_t n = 0;
  if (i < f.size() && f[i] == '[') {
    ++i;
    const bool negative = i < f.size() && f[i] == '-';
    i += negative;
    const uint64_t digits = i;
    while (i < f.size() && is_digit(f[i]) && i - digits < 8) n = n * 10 + (f[i++] - '0');
    if (i == digits || i >= f.size() || f[i] != ']') return false;
    ++i;
    n = static_cast<int64_t>(here) + (negative ? -n : n);
    if (n < 0) n += limit;   // (Excel goes round the sheet's edge)
    if (n >= static_cast<int64_t>(limit)) n -= limit;
  } else if (i < f.size() && is_digit(f[i])) {
    const uint64_t digits = i;
    while (i < f.size() && is_digit(f[i]) && i - digits < 8) n = n * 10 + (f[i++] - '0');
    --n;
    *fixed = true;
  } else {
    n = here;
  }
  if (n < 0 || n >= static_cast<int64_t>(limit)) return false;
  *value = static_cast<uint32_t>(n);
  *at = i;
  return true;
}

// One corner: RC, R alone (a row) or C alone (a column).
bool read_r1c1_corner(StringView f, uint64_t* at, uint32_t column, uint32_t row, uint32_t* c, bool* cf, uint32_t* r, bool* rf, bool* has_c, bool* has_r) {
  uint64_t i = *at;
  *has_r = read_r1c1_part(f, &i, 'R', row, kRows, r, rf);
  *has_c = read_r1c1_part(f, &i, 'C', column, kColumns, c, cf);
  if (!*has_r && !*has_c) return false;
  if (i < f.size() && (is_name_char(f[i]) || f[i] == '(' || f[i] == '!')) return false;
  *at = i;
  return true;
}
}  // namespace

bool append_from_r1c1(String* out, StringView f, uint32_t column, uint32_t row) {
  uint64_t at = 0;
  while (at < f.size()) {
    const char ch = f[at];
    if (ch == '"') {
      const uint64_t end = quoted_end(f, at);
      if (!out->append(f.substr(at, end - at))) [[unlikely]] return false;
      at = end;
      continue;
    }
    if (ch != '\'' && !is_name_char(ch)) {
      if (!out->push_back(ch)) [[unlikely]] return false;
      ++at;
      continue;
    }
    // A word: a sheet's name with its '!', a reference, a number, or a name.
    Reference ref;
    uint64_t i = at;
    uint64_t word = ch == '\'' ? quoted_end(f, at) : at;
    if (word == at) while (word < f.size() && is_name_char(f[word])) ++word;
    if (word < f.size() && f[word] == '!') {
      ref.sheet = f.substr(at, word - at);
      i = word + 1;
    }
    bool has_c, has_r, has_c1, has_r1;
    if (read_r1c1_corner(f, &i, column, row, &ref.c0, &ref.c0_fixed, &ref.r0, &ref.r0_fixed, &has_c, &has_r)) {
      ref.c1 = ref.c0;
      ref.r1 = ref.r0;
      ref.c1_fixed = ref.c0_fixed;
      ref.r1_fixed = ref.r0_fixed;
      uint64_t j = i + 1;
      if (i < f.size() && f[i] == ':' && read_r1c1_corner(f, &j, column, row, &ref.c1, &ref.c1_fixed, &ref.r1, &ref.r1_fixed, &has_c1, &has_r1) && has_c1 == has_c && has_r1 == has_r) {
        ref.area = true;
        i = j;
      }
      ref.whole_columns = !has_r;
      ref.whole_rows = !has_c;
      if (!append_reference(out, ref)) [[unlikely]] return false;
      at = i;
      continue;
    }
    if (!out->append(f.substr(at, word - at))) [[unlikely]] return false;
    at = word;
    if (at < f.size() && f[at] == '!') {
      if (!out->push_back('!')) [[unlikely]] return false;
      ++at;
    }
  }
  return true;
}

bool append_open_formula(String* out, StringView f) {
  // What each open bracket is: a function's (its commas separate arguments), a plain one (its commas join areas) or an array's.
  char open[256];
  uint32_t depth = 0;
  bool function = false;
  for (uint64_t at = 0;;) {
    const FormulaPiece p = next_piece_of(f, &at);
    if (p.kind == FormulaPiece::End) return true;
    bool ok = true;
    if (p.kind == FormulaPiece::Reference) {
      const Reference& r = p.reference;
      auto corner = [&](uint32_t c, bool cf, uint32_t rw, bool rf) {
        return out->push_back('.') && (!cf || out->push_back('$')) && append_column(out, c) && (!rf || out->push_back('$')) && out->append_uint(uint64_t{rw} + 1);
      };
      ok = out->push_back('[') && (r.sheet.empty() || (out->push_back('$') && out->append(r.sheet))) && corner(r.c0, r.c0_fixed, r.r0, r.r0_fixed) &&
           (!r.area || (out->push_back(':') && corner(r.c1, r.c1_fixed, r.r1, r.r1_fixed))) && out->push_back(']');
    } else if (p.kind == FormulaPiece::Function) {
      StringView name = p.text;
      for (const auto& pair : kOpenFormulaNames)
        if (name.equals_ignore_case(pair[0])) name = pair[1];
      if (name.data() == p.text.data() && is_future_function(name) && !in_list(kOpenFormulaHas, name)) ok = out->append("COM.MICROSOFT.");
      ok = ok && out->append(name);
    } else if (p.kind == FormulaPiece::Name && (p.text.equals_ignore_case("TRUE") || p.text.equals_ignore_case("FALSE"))) {
      ok = out->append(p.text) && out->append("()");
    } else if (p.kind == FormulaPiece::Symbol) {
      const char c = p.text[0];
      const char inside = depth > 0 && depth <= sizeof open ? open[depth - 1] : 'f';
      if (c == '(' || c == '{') {
        if (depth < sizeof open) open[depth] = c == '{' ? 'a' : function ? 'f' : 'g';
        ++depth;
      }
      if ((c == ')' || c == '}') && depth > 0) --depth;
      if (c == ',') ok = out->push_back(inside == 'g' ? '~' : ';');
      else if (c == ';' && inside == 'a') ok = out->push_back('|');
      else ok = out->append(p.text);
    } else {
      ok = out->append(p.text);
    }
    if (!ok) [[unlikely]] return false;
    function = p.kind == FormulaPiece::Function;
  }
}

namespace {
// "$Sheet1.A1", ".B2", "$'a b'.$A$1" up to ':' or the end: the sheet goes to *sheet (as a formula writes it), the rest to *cell.
bool split_open_corner(StringView text, String* sheet, StringView* cell, bool* ok) {
  if (text.starts_with('$') && text.size() > 1 && !text.starts_with("$.")) {
    uint64_t probe = 0;
    Reference plain;
    if (!read_reference(text, &probe, &plain)) text = text.substr(1);
  }
  uint64_t dot = StringView::npos;
  if (text.starts_with('\'')) {
    const uint64_t end = quoted_end(text, 0);
    if (end < text.size() && text[end] == '.') dot = end;
  } else {
    dot = text.rfind('.');
  }
  if (dot == StringView::npos) return false;
  if (dot > 0) {
    String name(sheet->allocator());
    sheet->clear();
    if (!append_unquoted_sheet(&name, text.first(dot)) || !append_sheet_name(sheet, name.view())) [[unlikely]] *ok = false;
  }
  *cell = text.substr(dot + 1);
  return true;
}
}  // namespace

bool append_from_open_formula(String* out, StringView f) {
  if (f.starts_with("of:")) f = f.substr(3);
  else if (f.starts_with("oooc:") || f.starts_with("msoxl:")) f = f.substr(f.find(':') + 1);
  if (f.starts_with('=')) f = f.substr(1);
  uint64_t at = 0;
  while (at < f.size()) {
    const char ch = f[at];
    if (ch == '"' || ch == '\'') {
      const uint64_t end = quoted_end(f, at);
      if (!out->append(f.substr(at, end - at))) [[unlikely]] return false;
      at = end;
      continue;
    }
    if (ch == '[') {
      uint64_t end = at + 1;
      uint64_t colon = StringView::npos;
      while (end < f.size() && f[end] != ']') {
        if (f[end] == '\'') { end = quoted_end(f, end); continue; }
        if (f[end] == ':') colon = end;
        ++end;
      }
      const StringView inside = f.substr(at + 1, end - at - 1);
      String sheet(out->allocator()), other(out->allocator());
      StringView a, b;
      bool ok = true;
      if (inside.contains("#REF!")) {
        ok = out->append("#REF!");
      } else if (split_open_corner(colon == StringView::npos ? inside : inside.first(colon - at - 1), &sheet, &a, &ok)) {
        if (ok && !sheet.empty()) ok = out->append(sheet.view()) && out->push_back('!');
        const bool area = ok && colon != StringView::npos && split_open_corner(inside.substr(colon - at), &other, &b, &ok);
        // "A1:C1048576" is how whole columns are written there.
        Reference first, last;
        uint64_t i = 0, k = 0;
        if (area && read_reference(a, &i, &first) && read_reference(b, &k, &last) && i == a.size() && k == b.size() && !first.area && !last.area &&
            ((first.r0 == 0 && last.r0 == kRows - 1) || (first.c0 == 0 && last.c0 == kColumns - 1))) {
          first.whole_columns = first.r0 == 0 && last.r0 == kRows - 1;
          first.whole_rows = !first.whole_columns;
          first.area = true;
          first.c1 = last.c0, first.r1 = last.r0, first.c1_fixed = last.c0_fixed, first.r1_fixed = last.r0_fixed;
          ok = ok && append_reference(out, first);
        } else {
          ok = ok && out->append(a) && (!area || (out->push_back(':') && out->append(b)));
        }
      } else {
        ok = ok && out->push_back('[') && out->append(inside) && out->push_back(']');
      }
      if (!ok) [[unlikely]] return false;
      at = end < f.size() ? end + 1 : end;
      continue;
    }
    if (is_name_char(ch) && !is_digit(ch)) {
      uint64_t end = at;
      while (end < f.size() && is_name_char(f[end])) ++end;
      StringView word = f.substr(at, end - at);
      if (end < f.size() && f[end] == '(') {
        if (word.size() > 14 && word.first(14).equals_ignore_case("COM.MICROSOFT.")) word = word.substr(14);
        for (const auto& pair : kOpenFormulaNames)
          if (word.equals_ignore_case(pair[1])) word = pair[0];
        if (end + 1 < f.size() && f[end + 1] == ')' && (word.equals_ignore_case("TRUE") || word.equals_ignore_case("FALSE"))) end += 2;
      }
      if (!out->append(word)) [[unlikely]] return false;
      at = end;
      continue;
    }
    const char mapped = ch == ';' || ch == '~' ? ',' : ch == '|' ? ';' : ch == '!' ? ' ' : ch;
    if (!out->push_back(mapped)) [[unlikely]] return false;
    ++at;
  }
  return true;
}

bool append_renamed(String* out, StringView f, IFormulaNames& names, bool* changed) {
  bool failed = false;
  for (uint64_t at = 0;;) {
    const FormulaPiece p = next_piece_of(f, &at);
    if (p.kind == FormulaPiece::End) return true;
    if ((p.kind == FormulaPiece::Name || p.kind == FormulaPiece::Foreign) && names.replace_name(p.text, out, &failed)) {
      *changed = true;
      continue;
    }
    if (p.kind == FormulaPiece::Reference && !p.reference.sheet.empty()) {
      if (names.replace_sheet(p.reference.sheet, out, &failed)) {
        *changed = true;
        if (failed || !out->append(p.text.substr(p.reference.sheet.size()))) [[unlikely]] return false;
        continue;
      }
    }
    if (failed || !out->append(p.text)) [[unlikely]] return false;
  }
}

// ----------------------------------------------------------------------------------------------------------------------------------------------------
// The printer

bool FormulaPrinter::operand(StringView text, uint8_t binding) {
  if (text.size() > kMaxText) [[unlikely]] return false;
  Operand o(allocator_);
  o.binding = binding;
  return o.text.assign(text) && stack_.push_back(util::move(o));
}

bool FormulaPrinter::number(double value) {
  String text(allocator_);
  script::number_to_string(value, &text);
  return operand(text.view(), value < 0 ? 6 : 10);
}

bool FormulaPrinter::text(StringView value) {
  Operand o(allocator_);
  if (value.size() > kMaxText || !o.text.push_back('"')) [[unlikely]] return false;
  for (const char c : value)
    if ((c == '"' && !o.text.push_back(c)) || !o.text.push_back(c)) [[unlikely]] return false;
  return o.text.push_back('"') && stack_.push_back(util::move(o));
}

bool FormulaPrinter::reference(const Reference& reference) {
  Operand o(allocator_);
  return append_reference(&o.text, reference) && stack_.push_back(util::move(o));
}

bool FormulaPrinter::unary(char op) {
  if (stack_.count() < 1) return false;
  Operand& o = stack_[stack_.count() - 1];
  if (o.text.size() > kMaxText || (o.binding < 6 && !group())) [[unlikely]] return false;
  if (!o.text.insert(0, StringView(&op, 1))) [[unlikely]] return false;
  o.binding = 6;
  return true;
}

bool FormulaPrinter::percent() {
  if (stack_.count() < 1) return false;
  Operand& o = stack_[stack_.count() - 1];
  if (o.binding < 7 && !group()) [[unlikely]] return false;
  o.binding = 7;
  return o.text.push_back('%');
}

bool FormulaPrinter::group() {
  if (stack_.count() < 1) return false;
  Operand& o = stack_[stack_.count() - 1];
  o.binding = 10;
  return o.text.size() <= kMaxText && o.text.insert(0, "(") && o.text.push_back(')');
}

bool FormulaPrinter::binary(StringView op, uint8_t binding) {
  if (stack_.count() < 2) return false;
  Operand right = util::move(stack_[stack_.count() - 1]);
  (void)stack_.remove_at(stack_.count() - 1);
  Operand& left = stack_[stack_.count() - 1];
  if (left.binding < binding && !group()) [[unlikely]] return false;
  if (left.text.size() + right.text.size() > kMaxText || !left.text.append(op)) [[unlikely]] return false;
  left.binding = binding;
  if (right.binding > binding) return left.text.append(right.text.view());   // (equal: 1-(2-3) needs its brackets)
  return left.text.push_back('(') && left.text.append(right.text.view()) && left.text.push_back(')');
}

bool FormulaPrinter::function(StringView name, uint32_t arguments) {
  if (stack_.count() < arguments) return false;
  const uint64_t first = stack_.count() - arguments;
  Operand made(allocator_);
  if (!made.text.append(name) || !made.text.push_back('(')) [[unlikely]] return false;
  for (uint64_t i = first; i < stack_.count(); ++i) {
    if (i > first && !made.text.push_back(',')) [[unlikely]] return false;
    if (made.text.size() > kMaxText || !made.text.append(stack_[i].text.view())) [[unlikely]] return false;
  }
  if (!made.text.push_back(')')) [[unlikely]] return false;
  while (stack_.count() > first) (void)stack_.remove_at(stack_.count() - 1);
  return stack_.push_back(util::move(made));
}

bool FormulaPrinter::call(uint32_t arguments) {
  if (stack_.count() <= arguments) return false;
  const uint64_t below = stack_.count() - arguments - 1;
  String name = util::move(stack_[below].text);
  return function(name.view(), arguments) && stack_.remove_at(below);
}

bool FormulaPrinter::finish(String* out) const { return stack_.count() == 1 && out->append(stack_[0].text.view()); }

}  // namespace spreadsheet
