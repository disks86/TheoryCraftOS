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

#include "Spreadsheet/Sheet.hpp"
#include <new>
#include "Math/FloatMath.hpp"
#include "Script/Number.hpp"
#include "Spreadsheet/Formula.hpp"
#include "Spreadsheet/NumberFormat.hpp"
#include "Spreadsheet/Workbook.hpp"
#include "Utility/AllocatedView.hpp"
#include "Utility/Move.hpp"

namespace spreadsheet {

namespace {
double power_of_ten(int32_t n) {
  static const double kTable[23] = {1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
  const bool negative = n < 0;
  uint32_t k = static_cast<uint32_t>(negative ? -n : n);
  double result = 1;
  while (k > 22) {
    result *= 1e22;
    k -= 22;
    if (result > 1e300) break;
  }
  result *= kTable[k > 22 ? 22 : k];
  return negative ? 1.0 / result : result;
}

double floor_of(double x) {
  if (x >= 9e18 || x <= -9e18) return x;
  int64_t t = static_cast<int64_t>(x);
  if (static_cast<double>(t) > x) --t;
  return static_cast<double>(t);
}

bool equal_text(StringView a, StringView b) {
  if (a.size() != b.size()) return false;
  for (uint64_t i = 0; i < a.size(); ++i)
    if (upper(a[i]) != upper(b[i])) return false;
  return true;
}
}  // namespace

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Numbers and names

bool Sheet::parse_number(StringView text, double* out) {
  uint64_t i = 0, n = text.size();
  while (i < n && text[i] == ' ') ++i;
  while (n > i && text[n - 1] == ' ') --n;
  if (i >= n) return false;
  bool negative = false;
  if (text[i] == '-' || text[i] == '+') {
    negative = text[i] == '-';
    ++i;
  }
  const uint64_t start = i;
  bool any = false, dot_last = false;
  while (i < n && is_digit(text[i])) ++i, any = true;
  if (i < n && text[i] == '.') {
    dot_last = true;
    for (++i; i < n && is_digit(text[i]); ++i) any = true, dot_last = false;
  }
  if (!any) return false;
  if (i < n && (text[i] == 'e' || text[i] == 'E')) {
    uint64_t j = i + 1;
    if (j < n && (text[j] == '-' || text[j] == '+')) ++j;
    if (j >= n || !is_digit(text[j])) return false;
    while (j < n && is_digit(text[j])) ++j;
    if (dot_last) return false;
    i = j;
  }
  if (i != n) return false;
  double value = 0;
  if (!script::parse_decimal(text.substr(start, i - start - dot_last), &value)) return false;
  if (value > 1e308) value = 1e308;   // (as large as a sheet's numbers get)
  *out = negative ? -value : value;
  return true;
}

void Sheet::format_number(double v, String* out) {
  out->clear();
  if (v != v || v > 1e308 || v < -1e308) {
    out->assign("#NUM!");
    return;
  }
  if (v == 0) {
    out->assign("0");
    return;
  }
  if (v < 0) {
    out->push_back('-');
    v = -v;
  }
  int32_t e = 0;   // v = m * 10^e with 1 <= m < 10
  double m = v;
  while (m >= 1e16) { m /= 1e16; e += 16; }
  while (m >= 10) { m /= 10; ++e; }
  while (m < 1e-15) { m *= 1e16; e -= 16; }
  while (m < 1) { m *= 10; --e; }
  // Whole numbers show all their digits (up to 15), anything else ten significant digits: 1/3 reads 0.3333333333, and 0.1+0.2 reads 0.3.
  const bool whole = v == floor_of(v) && v < 1e15;
  const int32_t places = whole ? 15 : 10;
  uint64_t d = static_cast<uint64_t>(m * power_of_ten(places - 1) + 0.5);
  if (d >= static_cast<uint64_t>(power_of_ten(places))) {
    d /= 10;
    ++e;
  }
  char digits[16];
  for (int i = places - 1; i >= 0; --i) {
    digits[i] = static_cast<char>('0' + d % 10);
    d /= 10;
  }
  int32_t count = places;
  while (count > 1 && digits[count - 1] == '0') --count;
  if (e >= 15 || e < -5) {   // scientific
    out->push_back(digits[0]);
    if (count > 1) {
      out->push_back('.');
      out->append(StringView(digits + 1, static_cast<uint64_t>(count - 1)));
    }
    out->push_back('E');
    out->push_back(e < 0 ? '-' : '+');
    out->append_uint(static_cast<uint64_t>(e < 0 ? -e : e));
    return;
  }
  if (e >= 0) {
    for (int32_t i = 0; i <= e; ++i) out->push_back(i < count ? digits[i] : '0');
    if (count > e + 1) {
      out->push_back('.');
      out->append(StringView(digits + e + 1, static_cast<uint64_t>(count - e - 1)));
    }
  } else {
    out->append("0.");
    for (int32_t i = 0; i < -e - 1; ++i) out->push_back('0');
    out->append(StringView(digits, static_cast<uint64_t>(count)));
  }
}

namespace {
constexpr const char* kErrorTexts[] = {"", "#DIV/0!", "#VALUE!", "#REF!", "#NAME?", "#NUM!", "#N/A", "#NULL!", "#CYCLE!", "#ERR!", "#ERR!"};
}

const char* Sheet::error_text(ErrorKind error) {
  return error == ErrorKind::None ? "#ERR!" : kErrorTexts[static_cast<uint32_t>(error)];
}

bool error_from_text(StringView text, ErrorKind* error) {
  for (uint32_t i = 1; i <= static_cast<uint32_t>(ErrorKind::Syntax); ++i) {
    if (!text.equals_ignore_case(kErrorTexts[i])) continue;
    *error = static_cast<ErrorKind>(i);
    return true;
  }
  // Errors only newer programs have, as the older ones show them.
  if (text.equals_ignore_case("#GETTING_DATA") || text.equals_ignore_case("#SPILL!") || text.equals_ignore_case("#CALC!")) {
    *error = text[1] == 'G' || text[1] == 'g' ? ErrorKind::NotAvailable : ErrorKind::Value;
    return true;
  }
  return false;
}

void Sheet::column_name(uint32_t column, String* out) {
  out->clear();
  (void)append_column(out, column);
}

bool Sheet::parse_reference(StringView text, uint32_t* column, uint32_t* row) {
  uint64_t at = 0;
  Reference reference;
  if (!read_reference(text, &at, &reference) || at != text.size() || reference.area || !reference.sheet.empty()) return false;
  *column = reference.c0;
  *row = reference.r0;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Formulas

class FormulaParser {
 public:
  FormulaParser(Sheet& sheet, StringView source, List<Sheet::Place>* pending) : sheet_(sheet), a_(sheet.allocator_), src_(source), pending_(pending) {}

  // After parse_all(): was there something in the formula that cannot be worked out here, though another program may know it?
  bool unknown() const { return unknown_ || syntax_; }
  // Was every cell the formula depends on seen all the same?
  bool sees_all() const { return !syntax_ && !hidden_; }
  // When the cells it reads last changed.
  uint32_t newest() const { return newest_; }

  Value parse_all() {
    Value v = expression();
    blanks();
    if (pos_ < src_.size() || syntax_) [[unlikely]] return error(ErrorKind::Syntax);
    if (v.kind == ValueKind::Range) [[unlikely]] {
      unknown_ = true;   // (what programs make of an area where one value belongs differs)
      return error(ErrorKind::Value);
    }
    return v;
  }

 private:
  static constexpr uint32_t kMaxDepth = 40;

  Value empty() { return Value(a_); }
  Value number(double d) {
    Value v(a_);
    v.kind = ValueKind::Number;
    v.number = d;
    return v;
  }
  Value truth(bool b) {
    Value v = number(b ? 1 : 0);
    v.kind = ValueKind::Boolean;
    return v;
  }
  Value error(ErrorKind e) {
    Value v(a_);
    v.kind = ValueKind::Error;
    v.error = e;
    return v;
  }
  Value text(StringView s) {
    Value v(a_);
    v.kind = ValueKind::Text;
    v.text.assign(s);
    return v;
  }
  Value copy(const Value& from) {
    Value v(a_);
    v.kind = from.kind;
    v.number = from.number;
    v.error = from.error;
    v.text.assign(from.text.view());
    v.sheet = from.sheet;
    v.c0 = from.c0; v.r0 = from.r0; v.c1 = from.c1; v.r1 = from.r1;
    return v;
  }

  void blanks() {
    while (pos_ < src_.size() && src_[pos_] == ' ') ++pos_;
  }
  char peek() {
    blanks();
    return pos_ < src_.size() ? src_[pos_] : '\0';
  }
  bool eat(char c) {
    if (peek() != c) return false;
    ++pos_;
    return true;
  }

  // What a value is as a number: Number, an empty cell (0), text that reads as a number. Anything else is the error to give.
  ErrorKind as_number(const Value& v, double* out) {
    switch (v.kind) {
      case ValueKind::Number:
      case ValueKind::Boolean: *out = v.number; return ErrorKind::None;
      case ValueKind::Empty: *out = 0; return ErrorKind::None;
      case ValueKind::Text: return Sheet::parse_number(v.text.view(), out) ? ErrorKind::None : ErrorKind::Value;
      case ValueKind::Error: return v.error;
      default: return ErrorKind::Value;
    }
  }
  void as_text(const Value& v, String* out) {
    if (v.kind == ValueKind::Number) Sheet::format_number(v.number, out);
    else if (v.kind == ValueKind::Boolean) out->assign(v.number != 0 ? "TRUE" : "FALSE");
    else if (v.kind == ValueKind::Text) out->assign(v.text.view());
    else out->clear();
  }

  Value expression() {
    if (++depth_ > kMaxDepth) [[unlikely]] {
      syntax_ = true;
      --depth_;
      return error(ErrorKind::Syntax);
    }
    Value left = concatenation();
    for (;;) {
      blanks();
      if (pos_ >= src_.size()) break;
      const char c = src_[pos_];
      int op = 0;   // 1 =, 2 <>, 3 <, 4 >, 5 <=, 6 >=
      uint32_t length = 1;
      if (c == '=') op = 1;
      else if (c == '<' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '>') { op = 2; length = 2; }
      else if (c == '<' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '=') { op = 5; length = 2; }
      else if (c == '<') op = 3;
      else if (c == '>' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '=') { op = 6; length = 2; }
      else if (c == '>') op = 4;
      if (!op) break;
      pos_ += length;
      Value right = concatenation();
      left = compare(op, left, right);
    }
    --depth_;
    return left;
  }

  Value compare(int op, const Value& l, const Value& r) {
    if (skip_) return number(0);
    if (l.kind == ValueKind::Error) return copy(l);
    if (r.kind == ValueKind::Error) return copy(r);
    if (l.kind == ValueKind::Range || r.kind == ValueKind::Range) [[unlikely]] return area_error(l, r);
    int order;
    if (l.kind == ValueKind::Text && r.kind == ValueKind::Text) {
      order = 0;
      const uint64_t n = l.text.size() < r.text.size() ? l.text.size() : r.text.size();
      for (uint64_t i = 0; i < n && order == 0; ++i) {
        const char a = upper(l.text[i]), b = upper(r.text[i]);
        order = a < b ? -1 : a > b ? 1 : 0;
      }
      if (order == 0) order = l.text.size() < r.text.size() ? -1 : l.text.size() > r.text.size() ? 1 : 0;
    } else if (l.kind == ValueKind::Text || r.kind == ValueKind::Text) {
      order = l.kind == ValueKind::Text ? 1 : -1;   // numbers sort before text
      if (l.kind == ValueKind::Boolean || r.kind == ValueKind::Boolean) order = l.kind == ValueKind::Boolean ? 1 : -1;
      if (l.kind == ValueKind::Empty || r.kind == ValueKind::Empty) order = l.kind == ValueKind::Text ? (l.text.empty() ? 0 : 1) : (r.text.empty() ? 0 : -1);
    } else {
      const bool l_truth = l.kind == ValueKind::Boolean, r_truth = r.kind == ValueKind::Boolean;
      const double a = l.kind == ValueKind::Empty ? 0 : l.number, b = r.kind == ValueKind::Empty ? 0 : r.number;
      const double scale = (a < 0 ? -a : a) > (b < 0 ? -b : b) ? (a < 0 ? -a : a) : (b < 0 ? -b : b);
      const double diff = a - b;
      order = (diff < 0 ? -diff : diff) <= scale * 1e-12 ? 0 : (a < b ? -1 : 1);
      if (l_truth != r_truth && l.kind != ValueKind::Empty && r.kind != ValueKind::Empty) order = l_truth ? 1 : -1;   // truth values sort after everything
    }
    bool result = false;
    switch (op) {
      case 1: result = order == 0; break;
      case 2: result = order != 0; break;
      case 3: result = order < 0; break;
      case 4: result = order > 0; break;
      case 5: result = order <= 0; break;
      default: result = order >= 0; break;
    }
    return truth(result);
  }

  // An area in the place of one value: array formulas work with those.
  Value area_error(const Value& l, const Value& r) {
    see(l);
    see(r);
    unknown_ = true;
    return error(ErrorKind::Value);
  }
  // Marks the cells of an area as read (and asks for those that are not worked out).
  void see(const Value& v) {
    if (v.kind != ValueKind::Range || skip_) return;
    Totals ignored;
    fold_argument(&ignored, v);
  }

  Value concatenation() {
    Value left = additive();
    while (peek() == '&') {
      ++pos_;
      Value right = additive();
      if (skip_) { left = number(0); continue; }
      if (left.kind == ValueKind::Error) continue;
      if (right.kind == ValueKind::Error) { left = copy(right); continue; }
      if (left.kind == ValueKind::Range || right.kind == ValueKind::Range) { left = area_error(left, right); continue; }
      String joined(a_), part(a_);
      as_text(left, &joined);
      as_text(right, &part);
      joined.append(part.view());
      left = text(joined.view());
    }
    return left;
  }

  Value arithmetic(char op, const Value& l, const Value& r) {
    if (skip_) return number(0);
    double a = 0, b = 0;
    if (l.kind == ValueKind::Range || r.kind == ValueKind::Range) [[unlikely]] return area_error(l, r);
    ErrorKind e = as_number(l, &a);
    if (e == ErrorKind::None) e = as_number(r, &b);
    if (e != ErrorKind::None) [[unlikely]] return error(e);
    switch (op) {
      case '+': return number(a + b);
      case '-': return number(a - b);
      case '*': return number(a * b);
      case '/': return b == 0 ? error(ErrorKind::DivideByZero) : number(a / b);
      default: return raise(a, b);
    }
  }

  Value raise(double a, double b) {
    const bool integer = b == floor_of(b) && b >= -1000 && b <= 1000;
    if (integer) {   // by repeated squaring: exact for the usual cases, and defined for a negative base
      if (a == 0 && b < 0) [[unlikely]] return error(ErrorKind::DivideByZero);
      uint32_t k = static_cast<uint32_t>(b < 0 ? -b : b);
      double result = 1, base = a;
      while (k) {
        if (k & 1) result *= base;
        base *= base;
        k >>= 1;
      }
      return number(b < 0 ? 1.0 / result : result);
    }
    if (a < 0) [[unlikely]] return error(ErrorKind::Number);
    if (a == 0) return number(b > 0 ? 0 : 1);
    return number(fmath::pow(a, b));
  }

  Value additive() {
    Value left = multiplicative();
    for (;;) {
      const char c = peek();
      if (c != '+' && c != '-') break;
      ++pos_;
      Value right = multiplicative();
      left = arithmetic(c, left, right);
    }
    return left;
  }

  Value multiplicative() {
    Value left = power();
    for (;;) {
      const char c = peek();
      if (c != '*' && c != '/') break;
      ++pos_;
      Value right = power();
      left = arithmetic(c, left, right);
    }
    return left;
  }

  Value power() {
    Value base = unary();
    while (peek() == '^') {
      ++pos_;
      Value exponent = unary();
      base = arithmetic('^', base, exponent);
    }
    return base;
  }

  Value unary() {
    const char c = peek();
    if (c == '-' || c == '+') {
      ++pos_;
      if (++depth_ > kMaxDepth) [[unlikely]] {
        syntax_ = true;
        --depth_;
        return error(ErrorKind::Syntax);
      }
      Value v = unary();
      --depth_;
      if (c == '+' || skip_) return v;
      double d = 0;
      const ErrorKind e = as_number(v, &d);
      return e != ErrorKind::None ? error(e) : number(-d);
    }
    Value v = primary();
    while (peek() == '%') {
      ++pos_;
      Value hundred = number(100);
      v = arithmetic('/', v, hundred);
    }
    return v;
  }

  // A cell's value, or Pending when the sheet has to work it out first.
  Value cell_value(Sheet& from, uint32_t column, uint32_t row) {
    Value v(a_);
    if (skip_) {
      v.kind = ValueKind::Number;
      return v;
    }
    read_cell(from, from.cell(column, row), &v);
    if (from.cleared_at_ > newest_) newest_ = from.cleared_at_;
    return v;
  }
  void read_cell(Sheet& from, Sheet::Cell* cell, Value* v) {
    if (cell && cell->changed_at > newest_) newest_ = cell->changed_at;
    if (cell && cell->typed_at > newest_) newest_ = cell->typed_at;
    from.value_of(cell, pending_, v);
  }

  // The sheet a reference names, or nullptr.
  Sheet* sheet_of(StringView written) {
    if (written.empty()) return &sheet_;
    String name(a_);
    if (!sheet_.book_ || !append_unquoted_sheet(&name, written)) return nullptr;
    return sheet_.book_->find_sheet(name.view());
  }

  Value primary() {
    const char c = peek();
    if (c == '\0') [[unlikely]] {
      syntax_ = true;
      return error(ErrorKind::Syntax);
    }
    if (c == '(') {
      ++pos_;
      Value v = expression();
      if (!eat(')')) syntax_ = true;
      return v;
    }
    if (c == '"') {
      ++pos_;
      String s(a_);
      for (;;) {
        if (pos_ >= src_.size()) [[unlikely]] {
          syntax_ = true;
          return error(ErrorKind::Syntax);
        }
        const char ch = src_[pos_++];
        if (ch == '"') {
          if (pos_ < src_.size() && src_[pos_] == '"') {   // "" is a quote inside the text
            s.push_back('"');
            ++pos_;
            continue;
          }
          break;
        }
        s.push_back(ch);
      }
      return text(s.view());
    }
    uint64_t after = pos_;
    Reference ref;
    if (read_reference(src_, &after, &ref)) {
      pos_ = after;
      Sheet* from = sheet_of(ref.sheet);
      if (!from) [[unlikely]] return error(ErrorKind::Reference);
      if (!ref.area) return cell_value(*from, ref.c0, ref.r0);
      ref.normalize();
      Value range(a_);
      range.kind = ValueKind::Range;
      range.sheet = from;
      range.c0 = ref.c0;
      range.c1 = ref.c1;
      range.r0 = ref.r0;
      range.r1 = ref.r1;
      return range;
    }
    if (is_digit(c) || c == '.') {
      uint64_t i = pos_;
      while (i < src_.size() && (is_digit(src_[i]) || src_[i] == '.')) ++i;
      if (i < src_.size() && (src_[i] == 'e' || src_[i] == 'E')) {
        uint64_t j = i + 1;
        if (j < src_.size() && (src_[j] == '+' || src_[j] == '-')) ++j;
        if (j < src_.size() && is_digit(src_[j])) {
          while (j < src_.size() && is_digit(src_[j])) ++j;
          i = j;
        }
      }
      double d;
      if (!Sheet::parse_number(src_.substr(pos_, i - pos_), &d)) [[unlikely]] {
        syntax_ = true;
        return error(ErrorKind::Syntax);
      }
      pos_ = i;
      return number(d);
    }
    if (is_letter(c) || c == '$' || c == '_' || c == '\\' || static_cast<uint8_t>(c) >= 0x80) [[unlikely]] {
      const uint64_t start = pos_;
      uint64_t i = pos_;
      while (i < src_.size() && (is_name_char(src_[i]) || src_[i] == '$')) ++i;
      if (i == start) ++i;
      const StringView word = src_.substr(start, i - start);
      if (i < src_.size() && src_[i] == '(') {
        pos_ = i + 1;
        return function(word);
      }
      pos_ = i;
      if (equal_text(word, "TRUE")) return truth(true);
      if (equal_text(word, "FALSE")) return truth(false);
      unknown_ = hidden_ = true;   // (a name: what it stands for is not known)
      return error(ErrorKind::Name);
    }
    if (c == '#') [[unlikely]] {   // an error typed or copied into a formula
      const FormulaPiece piece = next_piece_of(src_, &pos_);
      ErrorKind e = ErrorKind::Reference;
      if (piece.kind != FormulaPiece::Error || !error_from_text(piece.text, &e)) pos_ = src_.size();
      return error(e);
    }
    syntax_ = true;
    return error(ErrorKind::Syntax);
  }

  // --- Functions. The name is read, the opening bracket is consumed.
  // Folds the numbers of one argument (a range or a single value) into the totals; the first error wins.
  struct Totals {
    double sum = 0, min = 0, max = 0;
    uint32_t count = 0;
    ErrorKind error = ErrorKind::None;
  };

  void fold(Totals* t, double d) {
    if (t->count == 0 || d < t->min) t->min = d;
    if (t->count == 0 || d > t->max) t->max = d;
    t->sum += d;
    ++t->count;
  }

  void fold_argument(Totals* t, const Value& v) {
    if (t->error != ErrorKind::None || skip_) return;
    if (v.kind == ValueKind::Error) {
      t->error = v.error;
    } else if (v.kind == ValueKind::Range) {
      if (v.sheet->cleared_at_ > newest_) newest_ = v.sheet->cleared_at_;
      for (uint32_t c = v.c0, r = v.r0; v.sheet->next_slot(&c, &r, v.c0, v.c1, v.r1); ++c) {   // (only the cells that were ever used)
        Value cv(a_);
        read_cell(*v.sheet, v.sheet->cell(c, r), &cv);   // (queues the cells that are not worked out; the value then says Pending)
        if (cv.kind == ValueKind::Error) {
          if (t->error == ErrorKind::None || cv.error == ErrorKind::Pending) t->error = cv.error;
        } else if (cv.kind == ValueKind::Number) {
          fold(t, cv.number);
        }
      }
    } else if (v.kind == ValueKind::Number || v.kind == ValueKind::Boolean) {
      fold(t, v.number);
    } else if (v.kind == ValueKind::Text) {
      double d;
      if (Sheet::parse_number(v.text.view(), &d)) fold(t, d);
      else t->error = ErrorKind::Value;
    }
  }

  // Reads one argument; the sheet marks any cell it needs.
  Value argument() {
    const char c = peek();
    return c == ',' || c == ')' ? empty() : expression();   // (left out)
  }

  bool close() {
    if (eat(')')) return true;
    syntax_ = true;
    return false;
  }

  Value one_number_function(StringView name, const Value& arg) {
    if (skip_) return number(0);
    double d;
    if (arg.kind == ValueKind::Range) [[unlikely]] return area_error(arg, arg);
    const ErrorKind e = as_number(arg, &d);
    if (e != ErrorKind::None) [[unlikely]] return error(e);
    if (equal_text(name, "ABS")) return number(d < 0 ? -d : d);
    if (equal_text(name, "INT")) return number(floor_of(d));
    if (equal_text(name, "SQRT")) return d < 0 ? error(ErrorKind::Number) : number(fmath::sqrt(d));
    return truth(d == 0);   // NOT
  }

  Value function(StringView name) {
    if (++depth_ > kMaxDepth) [[unlikely]] {
      syntax_ = true;
      --depth_;
      return error(ErrorKind::Syntax);
    }
    Value result = function_body(name);
    --depth_;
    return result;
  }

  Value function_body(StringView name) {
    const bool aggregate = equal_text(name, "SUM") || equal_text(name, "AVERAGE") || equal_text(name, "MIN") || equal_text(name, "MAX") || equal_text(name, "COUNT");
    if (aggregate) {
      Totals totals;
      if (peek() != ')') {
        do {
          Value v = argument();
          fold_argument(&totals, v);
        } while (eat(','));
      }
      if (!close()) [[unlikely]] return error(ErrorKind::Syntax);
      if (skip_) return number(0);
      if (totals.error != ErrorKind::None) [[unlikely]] return error(totals.error);
      if (equal_text(name, "SUM")) return number(totals.sum);
      if (equal_text(name, "COUNT")) return number(totals.count);
      if (equal_text(name, "AVERAGE")) return totals.count ? number(totals.sum / totals.count) : error(ErrorKind::DivideByZero);
      if (equal_text(name, "MIN")) return number(totals.count ? totals.min : 0);
      return number(totals.count ? totals.max : 0);
    }
    if (equal_text(name, "IF")) {
      Value condition = argument();
      double truth = 0;
      ErrorKind e = ErrorKind::None;
      if (!skip_) {
        if (condition.kind == ValueKind::Number || condition.kind == ValueKind::Boolean) truth = condition.number;
        else if (condition.kind == ValueKind::Range) {
          (void)area_error(condition, condition);
          e = ErrorKind::Value;
        }
        else if (condition.kind == ValueKind::Empty) truth = 0;
        else e = condition.kind == ValueKind::Error ? condition.error : ErrorKind::Value;
      }
      const bool outer_skip = skip_;
      Value chosen = empty();
      if (!eat(',')) [[unlikely]] { syntax_ = true; return error(ErrorKind::Syntax); }
      skip_ = outer_skip || e != ErrorKind::None || truth == 0;
      Value yes = argument();
      skip_ = outer_skip;
      Value no = this->truth(false);
      bool has_else = false;
      if (eat(',')) {
        has_else = true;
        skip_ = outer_skip || e != ErrorKind::None || truth != 0;
        no = argument();
        skip_ = outer_skip;
      }
      if (!close()) [[unlikely]] return error(ErrorKind::Syntax);
      if (skip_) return number(0);
      if (e != ErrorKind::None) [[unlikely]] return error(e);
      if (truth != 0) return yes.kind == ValueKind::Range ? area_error(yes, yes) : copy(yes);
      if (!has_else) return this->truth(false);
      return no.kind == ValueKind::Range ? area_error(no, no) : copy(no);
    }
    if (equal_text(name, "ABS") || equal_text(name, "INT") || equal_text(name, "SQRT") || equal_text(name, "NOT")) {
      Value arg = argument();
      if (!close()) [[unlikely]] return error(ErrorKind::Syntax);
      return one_number_function(name, arg);
    }
    if (equal_text(name, "LEN")) {
      Value arg = argument();
      if (!close()) [[unlikely]] return error(ErrorKind::Syntax);
      if (skip_) return number(0);
      if (arg.kind == ValueKind::Error) return copy(arg);
      if (arg.kind == ValueKind::Range) [[unlikely]] return area_error(arg, arg);
      String s(a_);
      as_text(arg, &s);
      return number(static_cast<double>(s.size()));
    }
    if (equal_text(name, "ROUND") || equal_text(name, "MOD") || equal_text(name, "POWER")) {
      Value x = argument();
      Value y = empty();
      if (eat(',')) y = argument();
      else syntax_ = true;
      if (!close()) [[unlikely]] return error(ErrorKind::Syntax);
      if (skip_) return number(0);
      double a, b;
      if (x.kind == ValueKind::Range || y.kind == ValueKind::Range) [[unlikely]] return area_error(x, y);
      ErrorKind e = as_number(x, &a);
      if (e == ErrorKind::None) e = as_number(y, &b);
      if (e != ErrorKind::None) [[unlikely]] return error(e);
      if (equal_text(name, "POWER")) return raise(a, b);
      if (equal_text(name, "MOD")) {
        if (b == 0) [[unlikely]] return error(ErrorKind::DivideByZero);
        return number(a - b * floor_of(a / b));
      }
      int32_t digits = static_cast<int32_t>(b < -15 ? -15 : b > 15 ? 15 : floor_of(b));
      const double scale = power_of_ten(digits);
      const double scaled = a * scale;
      if (scaled >= 9e18 || scaled <= -9e18) return number(a);
      const double rounded = scaled < 0 ? -floor_of(-scaled + 0.5) : floor_of(scaled + 0.5);
      return number(rounded / scale);
    }
    if (equal_text(name, "AND") || equal_text(name, "OR")) {
      const bool is_and = equal_text(name, "AND");
      bool result = is_and;
      ErrorKind e = ErrorKind::None;
      if (peek() != ')') {
        do {
          Value v = argument();
          if (skip_) continue;
          if (v.kind == ValueKind::Range) {   // the numbers and truth values in it count, text does not
            if (v.sheet->cleared_at_ > newest_) newest_ = v.sheet->cleared_at_;
            for (uint32_t c = v.c0, r = v.r0; v.sheet->next_slot(&c, &r, v.c0, v.c1, v.r1); ++c) {
              Value cv(a_);
              read_cell(*v.sheet, v.sheet->cell(c, r), &cv);
              if (cv.kind == ValueKind::Error && (e == ErrorKind::None || cv.error == ErrorKind::Pending)) e = cv.error;
              if (cv.kind != ValueKind::Number && cv.kind != ValueKind::Boolean) continue;
              result = is_and ? result && cv.number != 0 : result || cv.number != 0;
            }
            continue;
          }
          double d;
          const ErrorKind ve = as_number(v, &d);
          if (ve != ErrorKind::None) {
            if (e == ErrorKind::None || ve == ErrorKind::Pending) e = ve;
          } else if (is_and) {
            result = result && d != 0;
          } else {
            result = result || d != 0;
          }
        } while (eat(','));
      }
      if (!close()) [[unlikely]] return error(ErrorKind::Syntax);
      if (skip_) return number(0);
      return e != ErrorKind::None ? error(e) : truth(result);
    }
    if (equal_text(name, "TRUE") || equal_text(name, "FALSE")) {
      if (!close()) [[unlikely]] return error(ErrorKind::Syntax);
      return truth(equal_text(name, "TRUE"));
    }
    if (equal_text(name, "NA")) {
      if (!close()) [[unlikely]] return error(ErrorKind::Syntax);
      return error(ErrorKind::NotAvailable);
    }
    // An unknown function: its arguments are read (to find the end, and the cells its value depends on).
    if (!skip_) {
      unknown_ = true;
      // What these read is not in their arguments.
      if (equal_text(name, "INDIRECT") || equal_text(name, "OFFSET") || equal_text(name, "CELL") || equal_text(name, "INFO")) hidden_ = true;
    }
    if (peek() != ')') {
      do {
        see(argument());
      } while (eat(','));
    }
    if (!close()) [[unlikely]] return error(ErrorKind::Syntax);
    return error(ErrorKind::Name);
  }

  Sheet& sheet_;
  allocators::IAllocator& a_;
  StringView src_;
  List<Sheet::Place>* pending_;
  uint32_t newest_ = 0;
  bool unknown_ = false, hidden_ = false;
  uint64_t pos_ = 0;
  bool skip_ = false;
  bool syntax_ = false;
  uint32_t depth_ = 0;
};

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The sheet

Sheet::Sheet(allocators::IAllocator& allocator, Workbook* book)
    : allocator_(allocator), book_(book), clock_(book ? &book->clock() : &own_clock_), pages_(allocator), widths_(allocator) {}

Sheet::~Sheet() { clear(); }

const Sheet::Row* Sheet::row_at(uint32_t row) const {
  const uint32_t page = row / kPageRows;
  return page < pages_.count() && pages_[page] ? &pages_[page]->rows[row % kPageRows] : nullptr;
}

uint32_t Sheet::slot_of(const Row& row, uint32_t column) {
  uint32_t low = 0, high = row.count;
  if (high > 0 && row.slots[high - 1].column < column) return high;   // (files are read from left to right)
  while (low < high) {
    const uint32_t mid = (low + high) / 2;
    if (row.slots[mid].column < column) low = mid + 1;
    else high = mid;
  }
  return low;
}

Sheet::Cell* Sheet::cell(uint32_t column, uint32_t row) const {
  const Row* r = row_at(row);
  if (!r) return nullptr;
  const uint32_t at = slot_of(*r, column);
  return at < r->count && r->slots[at].column == column ? r->slots[at].cell : nullptr;
}

Sheet::Cell* Sheet::make_cell(uint32_t column, uint32_t row) {
  if (column >= kColumns || row >= kRows) return nullptr;
  const uint32_t page = row / kPageRows;
  if (page >= pages_.count() && !pages_.resize(page + 1)) [[unlikely]] return nullptr;
  if (!pages_[page]) {
    void* memory = allocator_.allocate(sizeof(Page));
    if (!memory) [[unlikely]] return nullptr;
    pages_[page] = new (memory) Page;
  }
  Row& r = pages_[page]->rows[row % kPageRows];
  const uint32_t at = slot_of(r, column);
  if (at < r.count && r.slots[at].column == column) return r.slots[at].cell;
  if (r.count == r.slots.size()) {
    ArrayView<Slot> more = allocate_view<Slot>(allocator_, r.count ? uint64_t{r.count} * 2 : 4);
    if (more.empty()) [[unlikely]] return nullptr;
    if (r.count) more.first(r.count).copy_from(ArrayView<const Slot>(r.slots).first(r.count));
    release_view(allocator_, r.slots);
    r.slots = more;
  }
  void* memory = allocator_.allocate(sizeof(Cell));
  if (!memory) [[unlikely]] return nullptr;
  Cell* made = new (memory) Cell(allocator_);
  for (uint32_t i = r.count; i > at; --i) r.slots[i] = r.slots[i - 1];
  r.slots[at] = {column, made};
  ++r.count;
  return made;
}

bool Sheet::next_slot(uint32_t* column, uint32_t* row, uint32_t c0, uint32_t c1, uint32_t r1) const {
  uint32_t c = *column, r = *row;
  while (r <= r1) {
    const uint32_t page = r / kPageRows;
    if (page >= pages_.count()) return false;
    if (!pages_[page]) {
      r = (page + 1) * kPageRows;
      c = c0;
      continue;
    }
    const Row& here = pages_[page]->rows[r % kPageRows];
    if (c <= c1 && here.count != 0) {
      const uint32_t at = slot_of(here, c);
      if (at < here.count && here.slots[at].column <= c1) {
        *column = here.slots[at].column;
        *row = r;
        return true;
      }
    }
    ++r;
    c = c0;
  }
  return false;
}

bool Sheet::next_cell(uint32_t* column, uint32_t* row) const {
  for (; next_slot(column, row, 0, kColumns - 1, kRows - 1); ++*column)
    if (!cell(*column, *row)->typed.empty()) return true;
  return false;
}

bool Sheet::set_text(uint32_t column, uint32_t row, StringView typed) {
  if (column >= kColumns || row >= kRows) return false;
  Cell* c = cell(column, row);
  if (!c) {
    if (typed.empty()) return true;
    c = make_cell(column, row);
    if (!c) return false;
  }
  if (c->typed.equals(typed)) return true;   // nothing changes: nothing is recalculated
  if (!c->typed.assign(typed)) [[unlikely]] return false;
  changed();
  c->typed_at = clock_->now;
  c->from_file = false;
  return true;
}

StringView Sheet::text(uint32_t column, uint32_t row) const {
  const Cell* c = cell(column, row);
  return c ? c->typed.view() : StringView();
}

bool Sheet::is_formula(uint32_t column, uint32_t row) const {
  StringView formula;
  bool array;
  return formula_of(text(column, row), &formula, &array);
}

uint16_t Sheet::format(uint32_t column, uint32_t row) const {
  const Cell* c = cell(column, row);
  return c ? c->format : 0;
}

bool Sheet::set_format(uint32_t column, uint32_t row, uint16_t format) {
  Cell* c = cell(column, row);
  if (!c && format == 0) return true;
  if (!c) c = make_cell(column, row);
  if (!c) return false;
  modified_ = modified_ || c->format != format;
  c->format = format;
  return true;
}

bool Sheet::set_column_width(uint32_t column, uint32_t width) {
  if (column >= kColumns || column_width(column) == width) return true;
  if (column >= widths_.count() && !widths_.resize(column + 1)) [[unlikely]] return false;
  widths_[column] = static_cast<uint16_t>(width > 4000 ? 4000 : width);
  return true;
}

void Sheet::value_of(Cell* c, List<Place>* pending, Value* out) {
  out->kind = ValueKind::Empty;
  out->text.clear();
  if (!c || c->typed.empty()) return;
  if (c->generation == clock_->now) {
    out->kind = c->kind;
    out->number = c->number;
    out->error = c->error;
    out->text.assign(c->text.view());
    return;
  }
  out->kind = ValueKind::Error;
  if (c->evaluating) {   // it is being worked out right now: this formula leads back to itself
    out->error = ErrorKind::Cycle;
    return;
  }
  if (!c->queued) c->queued = pending->push_back({this, c});
  out->error = ErrorKind::Pending;
}

// One run of the formula in a cell. Returns false when it had to give up because a cell it reads is not worked out yet.
bool Sheet::evaluate(Cell* c, List<Place>* pending) {
  Value v(allocator_);
  const StringView typed = c->typed.view();
  StringView formula;
  bool array = false;
  uint32_t changed_at = c->typed_at;
  if (typed.empty()) {
    v.kind = ValueKind::Empty;
  } else if (formula_of(typed, &formula, &array)) {
    FormulaParser parser(*this, formula, pending);
    v = parser.parse_all();
    if (pending->count() != 0) return false;
    changed_at = parser.newest() > changed_at ? parser.newest() : changed_at;
    if (c->from_file && v.kind == ValueKind::Error && parser.unknown() && (parser.sees_all() ? changed_at : clock_->now) <= clock_->loaded) {
      c->changed_at = changed_at;   // (the result in the file stands)
      return true;
    }
    if (v.kind == ValueKind::Empty) {   // (a reference to an empty cell shows as 0)
      v.kind = ValueKind::Number;
      v.number = 0;
    }
  } else if (parse_number(typed, &v.number)) {
    v.kind = ValueKind::Number;
  } else if (typed.equals_ignore_case("TRUE") || typed.equals_ignore_case("FALSE")) {
    v.kind = ValueKind::Boolean;
    v.number = typed.equals_ignore_case("TRUE");
  } else if (typed[0] == '#' && error_from_text(typed, &v.error)) {
    v.kind = ValueKind::Error;
  } else {
    v.kind = ValueKind::Text;
    if (!v.text.assign(typed[0] == '\'' ? typed.substr(1) : typed)) [[unlikely]] v.text.clear();
  }
  c->changed_at = changed_at;
  c->from_file = false;
  c->kind = v.kind;
  c->number = v.number;
  c->error = v.error;
  c->text = util::move(v.text);
  return true;
}

// Works out a cell by keeping the cells to do on a list of our own, not by calling down into each cell a formula reads: a long chain of cells would
// otherwise use as much stack as it is long.
bool Sheet::make_valid(Cell* wanted) {
  const uint32_t now = clock_->now;
  if (wanted->typed.empty() || wanted->generation == now) return true;
  List<Place> stack(allocator_), pending(allocator_);
  if (!stack.push_back({this, wanted})) [[unlikely]] return false;
  wanted->evaluating = true;
  bool ok = true;
  while (stack.count() && ok) {
    const Place top = stack[stack.count() - 1];
    pending.clear();
    if (top.sheet->evaluate(top.cell, &pending)) {
      top.cell->generation = now;
      top.cell->evaluating = false;
      (void)stack.remove_at(stack.count() - 1);
      continue;
    }
    // It waits for the cells in `pending`: they go on top, and the formula runs again once they are done.
    ok = pending.count() != 0 && stack.append(ArrayView<const Place>(pending.view()));
    for (const Place& p : pending.view()) {
      p.cell->queued = false;
      p.cell->evaluating = ok;
    }
  }
  for (const Place& p : stack.view()) p.cell->evaluating = false;   // out of memory: leave nothing marked
  return ok;
}

bool Sheet::display(uint32_t column, uint32_t row, String* out, bool* right) {
  out->clear();
  if (right) *right = false;
  Cell* c = cell(column, row);
  if (!c || c->typed.empty()) return true;
  if (!make_valid(c)) return false;
  const StringView code = book_ ? book_->format(c->format) : StringView();
  switch (c->kind) {
    case ValueKind::Number:
      if (right) *right = true;
      if (!code.empty()) return append_formatted(out, code, c->number);
      format_number(c->number, out);
      return true;
    case ValueKind::Boolean: return out->assign(c->number != 0 ? "TRUE" : "FALSE");
    case ValueKind::Text: return code.empty() ? out->assign(c->text.view()) : append_formatted_text(out, code, c->text.view());
    case ValueKind::Error: return out->assign(error_text(c->error));
    default: return true;
  }
}

bool Sheet::number(uint32_t column, uint32_t row, double* out) {
  Cell* c = cell(column, row);
  if (!c || c->typed.empty() || !make_valid(c)) return false;
  if (c->kind != ValueKind::Number) return false;
  *out = c->number;
  return true;
}

bool Sheet::content(uint32_t column, uint32_t row, CellContent* out) {
  *out = CellContent();
  Cell* c = cell(column, row);
  if (!c) return true;
  out->format = c->format;
  if (c->typed.empty()) return true;
  if (!make_valid(c)) [[unlikely]] return false;
  (void)formula_of(c->typed.view(), &out->formula, &out->array);
  out->kind = c->kind;
  out->number = c->number;
  out->error = c->error;
  out->text = c->text.view();
  out->from_file = c->from_file;
  return true;
}

bool Sheet::load(uint32_t column, uint32_t row, const CellContent& content) {
  Cell* c = make_cell(column, row);
  if (!c) [[unlikely]] return false;
  c->format = content.format;
  c->typed.clear();
  c->text.clear();
  c->kind = content.kind;
  c->number = content.number;
  c->error = content.error;
  if (content.kind == ValueKind::Number && !(content.number >= -1.7976931348623157e308 && content.number <= 1.7976931348623157e308)) {
    c->kind = ValueKind::Error;
    c->error = ErrorKind::Number;
  }
  changed();
  c->typed_at = clock_->now;
  c->from_file = !content.formula.empty() && content.kind != ValueKind::Empty;
  if (!content.formula.empty()) {
    return c->text.assign(content.text) && c->typed.append(content.array ? "{=" : "=") && c->typed.append(content.formula) && (!content.array || c->typed.push_back('}'));
  }
  switch (c->kind) {
    case ValueKind::Number: script::number_to_string(c->number, &c->typed); return !c->typed.empty();
    case ValueKind::Boolean: return c->typed.assign(content.number != 0 ? "TRUE" : "FALSE");
    case ValueKind::Error: return c->typed.assign(error_text(c->error));
    case ValueKind::Text: {
      // Text that would read as something else when typed gets its apostrophe.
      const StringView t = content.text;
      StringView formula;
      double number;
      bool array;
      ErrorKind error;
      const bool mark = !t.empty() && (t[0] == '\'' || parse_number(t, &number) || formula_of(t, &formula, &array) || t.equals_ignore_case("TRUE") || t.equals_ignore_case("FALSE") ||
                                       (t[0] == '#' && error_from_text(t, &error)));
      return (!mark || c->typed.push_back('\'')) && c->typed.append(t);
    }
    default: return true;
  }
}

bool Sheet::replace_formula(uint32_t column, uint32_t row, StringView formula) {
  Cell* c = cell(column, row);
  if (!c) return false;
  const bool array = c->typed.view().starts_with('{');
  String next(allocator_);
  if (!next.append(array ? "{=" : "=") || !next.append(formula) || (array && !next.push_back('}'))) [[unlikely]] return false;
  c->typed = util::move(next);
  changed();
  c->typed_at = clock_->now;
  return true;
}

void Sheet::clear() {
  bool any = false;
  for (Page* page : pages_.view()) {
    if (!page) continue;
    for (Row& row : page->rows) {
      for (uint32_t i = 0; i < row.count; ++i) {
        row.slots[i].cell->~Cell();
        allocator_.deallocate(row.slots[i].cell);
        any = true;
      }
      release_view(allocator_, row.slots);
    }
    allocator_.deallocate(page);
  }
  pages_.clear();
  widths_.clear();
  if (!any) return;
  changed();
  cleared_at_ = clock_->now;
}

void Sheet::clear_range(uint32_t c0, uint32_t r0, uint32_t c1, uint32_t r1) {
  for (uint32_t c = c0, r = r0; next_slot(&c, &r, c0, c1, r1); ++c) set_text(c, r, StringView());
}

void Sheet::used_extent(uint32_t* columns, uint32_t* rows) const {
  uint32_t max_c = 0, max_r = 0;
  for (uint32_t c = 0, r = 0; next_cell(&c, &r); ++c) {
    max_c = c + 1 > max_c ? c + 1 : max_c;
    max_r = r + 1;
  }
  *columns = max_c;
  *rows = max_r;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// CSV

bool Sheet::load_csv(StringView t, uint32_t* dropped, char separator) {
  clear();
  uint32_t lost = 0;
  uint32_t column = 0, row = 0;
  String field(allocator_);
  bool quoted = false, in_quotes = false, field_started = false, ok = true;
  auto finish_field = [&]() {
    if (column < kColumns && row < kRows) {
      if (!field.empty() && !set_text(column, row, field.view())) ok = false;
    } else if (!field.empty()) {
      ++lost;
    }
    field.clear();
    quoted = field_started = false;
  };
  for (uint64_t i = 0; i < t.size() && ok; ++i) {
    const char ch = t[i];
    if (in_quotes) {
      if (ch == '"') {
        if (i + 1 < t.size() && t[i + 1] == '"') {
          field.push_back('"');
          ++i;
        } else {
          in_quotes = false;
        }
      } else {
        field.push_back(ch);
      }
      continue;
    }
    if (ch == '"' && !field_started) {
      in_quotes = quoted = field_started = true;
    } else if (ch == separator) {
      finish_field();
      ++column;
    } else if (ch == '\n' || ch == '\r') {
      if (ch == '\r' && i + 1 < t.size() && t[i + 1] == '\n') ++i;
      finish_field();
      column = 0;
      ++row;
    } else {
      field_started = true;
      field.push_back(ch);
    }
  }
  if (field_started || !field.empty() || column > 0) finish_field();
  (void)quoted;
  modified_ = false;
  if (dropped) *dropped = lost;
  return ok;
}

// Is the cell's formula good in a text file, which has this sheet only and no results? Not one that reads other sheets, an array formula (nothing there
// says it is one) or one whose result only its old file knows.
bool Sheet::stands_alone(uint32_t column, uint32_t row) {
  CellContent content;
  const Cell* c = cell(column, row);
  if (!c || !this->content(column, row, &content)) [[unlikely]] return true;
  if (content.array || c->from_file) return false;
  for (uint64_t at = 0;;) {
    const FormulaPiece piece = next_piece_of(content.formula, &at);
    if (piece.kind == FormulaPiece::End) return true;
    if (piece.kind == FormulaPiece::Reference && !piece.reference.sheet.empty()) return false;
  }
}

bool Sheet::save_csv(String* out, char separator) {
  out->clear();
  uint32_t columns, rows;
  used_extent(&columns, &rows);
  const bool even = uint64_t{columns} * rows <= (16u << 20);   // every row as long as the longest, unless that would be mostly separators
  String shown(allocator_);
  uint32_t next_c = 0, next_r = 0;
  bool more = next_cell(&next_c, &next_r);
  for (uint32_t r = 0; r < rows; ++r) {
    uint32_t written = 0;   // separators in this row
    while (more && next_r == r) {
      for (; written < next_c; ++written)
        if (!out->push_back(separator)) [[unlikely]] return false;
      StringView v = text(next_c, r);
      double d;
      const StringView code = book_ ? book_->format(format(next_c, r)) : StringView();
      if (is_date_kind(format_kind(code)) && parse_number(v, &d)) {
        shown.clear();
        if (!append_formatted(&shown, code, d)) [[unlikely]] return false;
        v = shown.view().trimmed();
      } else if (is_formula(next_c, r) && !stands_alone(next_c, r)) {
        if (!display(next_c, r, &shown)) [[unlikely]] return false;
        v = shown.view().trimmed();
      } else if (v.starts_with('\'')) {
        v = v.substr(1);
      }
      ++next_c;
      more = next_cell(&next_c, &next_r);
      bool quote = !v.empty() && (v[0] == ' ' || v[v.size() - 1] == ' ');
      for (const char ch : v) quote = quote || ch == separator || ch == '"' || ch == '\n' || ch == '\r';
      if (!quote) {
        if (!out->append(v)) [[unlikely]] return false;
        continue;
      }
      if (!out->push_back('"')) [[unlikely]] return false;
      for (const char ch : v)
        if ((ch == '"' && !out->push_back('"')) || !out->push_back(ch)) [[unlikely]] return false;
      if (!out->push_back('"')) [[unlikely]] return false;
    }
    for (; even && written + 1 < columns; ++written)
      if (!out->push_back(separator)) [[unlikely]] return false;
    if (!out->push_back('\n')) [[unlikely]] return false;
  }
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Moving references (pasting a formula somewhere else)

bool Sheet::shift_references(StringView f, int32_t dc, int32_t dr, String* out) {
  out->clear();
  // (the braces of an array formula and the '=' are symbols like any other)
  for (uint64_t at = 0;;) {
    const FormulaPiece p = next_piece_of(f, &at);
    if (p.kind == FormulaPiece::End) return true;
    if (p.kind != FormulaPiece::Reference) {
      if (!out->append(p.text)) [[unlikely]] return false;
      continue;
    }
    Reference ref = p.reference;
    auto shift = [](uint32_t* value, bool fixed, int32_t by, uint32_t limit) {
      const int64_t moved = static_cast<int64_t>(*value) + (fixed ? 0 : by);
      if (moved < 0 || moved >= static_cast<int64_t>(limit)) return false;
      *value = static_cast<uint32_t>(moved);
      return true;
    };
    const bool inside = shift(&ref.c0, ref.c0_fixed, dc, kColumns) && shift(&ref.c1, ref.c1_fixed, dc, kColumns) && shift(&ref.r0, ref.r0_fixed, dr, kRows) && shift(&ref.r1, ref.r1_fixed, dr, kRows);
    if (!(inside ? append_reference(out, ref) : out->append("#REF!"))) [[unlikely]] return false;
  }
}

}  // namespace spreadsheet
