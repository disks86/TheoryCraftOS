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
#include "Script/Number.hpp"
#include "Spreadsheet/Evaluator.hpp"
#include "Spreadsheet/Formula.hpp"
#include "Spreadsheet/Functions.hpp"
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

void Sheet::format_number(double v, String* out, uint32_t digits_shown) {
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
  // Whole numbers show all their digits (up to 15), anything else (usually) ten significant digits: 1/3 reads 0.3333333333, and 0.1+0.2 reads 0.3.
  const bool whole = v == floor_of(v) && v < 1e15;
  const int32_t places = whole || digits_shown > 15 ? 15 : static_cast<int32_t>(digits_shown);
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
  made->column = column;
  made->row = row;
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
    if (cell(*column, *row)->holds_something()) return true;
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
  if (c->owner()->typed.equals(typed)) return true;   // nothing changes: nothing is recalculated
  if (c->array) return false;
  if (!c->typed.assign(typed)) [[unlikely]] return false;
  changed();
  c->typed_at = clock_->now;
  c->from_file = false;
  return true;
}

StringView Sheet::text(uint32_t column, uint32_t row) const {
  const Cell* c = cell(column, row);
  return c ? c->owner()->typed.view() : StringView();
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

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Array formulas over several cells

template <class F>
bool Sheet::for_each_cell(const CellRange& range, F f) const {
  for (uint32_t c = range.c0, r = range.r0; next_slot(&c, &r, range.c0, range.c1, range.r1); ++c)
    if (!f(cell(c, r))) return false;
  return true;
}

bool Sheet::array_at(uint32_t column, uint32_t row, CellRange* range) const {
  const Cell* c = cell(column, row);
  if (!c || !c->array) return false;
  *range = c->range();
  return true;
}

bool Sheet::cuts_array(const CellRange& range, CellRange* which) const {
  return !for_each_cell(range, [&](const Cell* c) {
    if (!c->array || range.contains(c->range())) return true;
    if (which) *which = c->range();
    return false;
  });
}

bool Sheet::make_cells(const CellRange& range) {
  for (uint32_t r = range.r0; r <= range.r1; ++r)
    for (uint32_t c = range.c0; c <= range.c1; ++c)
      if (!make_cell(c, r)) [[unlikely]] return false;
  return true;
}

void Sheet::join(const CellRange& range) {
  Cell* first = cell(range.c0, range.r0);
  (void)for_each_cell(range, [&](Cell* c) {
    c->array = first;
    return true;
  });
  first->array_columns = range.c1 - range.c0 + 1;
  first->array_rows = range.r1 - range.r0 + 1;
}

void Sheet::dissolve(Cell* first) {
  changed();
  (void)for_each_cell(first->range(), [&](Cell* c) {
    c->array = nullptr;
    c->array_columns = c->array_rows = 1;
    c->typed.clear();
    c->text.clear();
    c->kind = ValueKind::Empty;
    c->from_file = c->unknown = false;
    c->typed_at = clock_->now;
    return true;
  });
}

void Sheet::remove_array(uint32_t column, uint32_t row) {
  const Cell* c = cell(column, row);
  if (c && c->array) dissolve(c->array);
}

bool Sheet::set_array(const CellRange& range, StringView typed) {
  StringView formula;
  bool array = false;
  if (range.c0 > range.c1 || range.r0 > range.r1 || range.c1 >= kColumns || range.r1 >= kRows || range.count() > kMaxArrayCells) [[unlikely]] return false;
  if (!formula_of(typed, &formula, &array) || cuts_array(range)) return false;
  String text(allocator_);
  if (!text.append("{=") || !text.append(formula) || !text.push_back('}')) [[unlikely]] return false;
  CellRange now;
  if (array_at(range.c0, range.r0, &now) && now == range && this->text(range.c0, range.r0).equals(text.view())) return true;
  if (!make_cells(range)) [[unlikely]] return false;
  // (nothing below can fail)
  changed();
  (void)for_each_cell(range, [&](Cell* c) {
    if (c->array) dissolve(c->array);
    c->typed.clear();
    c->text.clear();
    c->kind = ValueKind::Empty;
    c->from_file = false;
    c->typed_at = clock_->now;
    return true;
  });
  Cell* first = cell(range.c0, range.r0);
  first->typed = util::move(text);
  first->typed_at = clock_->now;
  if (!range.single()) join(range);
  return true;
}

// Gives an array formula that has just been read its cells. One whose cells cannot be right (some belong to another, as only a damaged file says) stays in its
// own cell.
bool Sheet::load_array(Cell* first, const CellRange& range) {
  if (range.single() || !range.begins_at(first->column, first->row) || range.c1 < range.c0 || range.r1 < range.r0 || range.c1 >= kColumns || range.r1 >= kRows || range.count() > kMaxArrayCells) return true;
  if (!for_each_cell(range, [](const Cell* c) { return !c->array; })) return true;
  if (!make_cells(range)) [[unlikely]] return false;
  (void)for_each_cell(range, [&](Cell* c) {
    if (c == first) return true;
    c->typed.clear();
    c->text.clear();
    c->kind = ValueKind::Empty;
    return true;
  });
  join(range);
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Working cells out

Scalar Sheet::value_of(Cell* c, List<Place>* pending) {
  if (!c || !c->holds_something()) return Scalar();
  Cell* owner = c->owner();
  if (owner->generation == clock_->now) {
    switch (c->kind) {
      case ValueKind::Number: return Scalar::of_number(c->number);
      case ValueKind::Boolean: return Scalar::of_truth(c->number != 0);
      case ValueKind::Text: return Scalar::of_text(c->text.view());
      case ValueKind::Error: return Scalar::of_error(c->error);
      default: return Scalar();
    }
  }
  if (owner->evaluating) return Scalar::of_error(ErrorKind::Cycle);   // it is being worked out right now: this formula leads back to itself
  if (!owner->queued) owner->queued = pending->push_back({this, owner});
  return Scalar::of_error(ErrorKind::Pending);
}

// One run of the formula in a cell (the first, for an array formula: all its cells get their values here).
Sheet::Run Sheet::evaluate(Cell* c, List<Place>* pending) {
  const StringView typed = c->typed.view();
  StringView formula;
  bool array = false;
  double number = 0;
  ErrorKind error = ErrorKind::None;
  if (formula_of(typed, &formula, &array)) {
    FormulaEvaluator evaluator(*this, c->column, c->row, pending);
    const CellRange range = c->range();
    const Value result = c->array ? evaluator.run_array(formula, range.c1 - range.c0 + 1, range.r1 - range.r0 + 1) : Value(evaluator.run(formula, array));
    if (evaluator.out_of_memory()) [[unlikely]] return Run::NoMemory;
    if (pending->count() != 0) return Run::Waiting;
    c->changed_at = evaluator.newest() > c->typed_at ? evaluator.newest() : c->typed_at;
    const bool unknown = evaluator.unknown();   // (the result is an error then)
    if (c->from_file && unknown && (evaluator.sees_all() ? c->changed_at : clock_->now) <= clock_->loaded) return Run::Done;   // (the result in the file stands)
    const bool stored = for_each_cell(range, [&](Cell* part) {
      const Scalar value = c->array ? evaluator.element(result, part->column - range.c0, part->row - range.r0) : result.one;
      if (!part->text.assign(value.text())) [[unlikely]] return false;
      part->kind = value.is_empty() ? ValueKind::Number : value.kind();   // (a reference to an empty cell shows as 0)
      part->number = value.number();
      part->error = value.error();
      return true;
    });
    if (!stored) [[unlikely]] return Run::NoMemory;
    c->from_file = false;
    c->unknown = unknown || evaluator.reads_unknown();
    return Run::Done;
  }
  c->changed_at = c->typed_at;
  c->from_file = c->unknown = false;
  c->text.clear();
  c->kind = ValueKind::Empty;
  if (typed.empty()) return Run::Done;
  if (parse_number(typed, &number)) {
    c->kind = ValueKind::Number;
  } else if (typed.equals_ignore_case("TRUE") || typed.equals_ignore_case("FALSE")) {
    c->kind = ValueKind::Boolean;
    number = typed.equals_ignore_case("TRUE");
  } else if (typed[0] == '#' && error_from_text(typed, &error)) {
    c->kind = ValueKind::Error;
  } else {
    c->kind = ValueKind::Text;
    if (!c->text.assign(typed[0] == '\'' ? typed.substr(1) : typed)) [[unlikely]] return Run::NoMemory;
  }
  c->number = number;
  c->error = error;
  return Run::Done;
}

// Works out a cell by keeping the cells to do on a list of our own, not by calling down into each cell a formula reads: a long chain of cells would
// otherwise use as much stack as it is long. The list holds cells that have run and wait for those above them (`evaluating`: one that is read again leads
// back to itself) and cells that have not run yet. One of the latter that is needed sooner moves to the top, and its old entry stays behind empty; those
// are swept out before they outnumber the others, so the list stays within twice the number of cells.
bool Sheet::make_valid(Cell* wanted) {
  const uint32_t now = clock_->now;
  wanted = wanted->owner();
  if (wanted->typed.empty() || wanted->generation == now) return true;
  List<Place> stack(allocator_), pending(allocator_);
  uint32_t empty = 0;
  if (!stack.push_back({this, wanted})) [[unlikely]] return false;
  wanted->place = 1;
  bool ok = true;
  while (stack.count() && ok) {
    const Place top = stack[stack.count() - 1];
    if (!top.cell) {
      (void)stack.remove_at(stack.count() - 1);
      --empty;
      continue;
    }
    pending.clear();
    const Run run = top.sheet->evaluate(top.cell, &pending);
    if (run == Run::Done) {
      top.cell->generation = now;
      top.cell->evaluating = false;
      top.cell->place = 0;
      (void)stack.remove_at(stack.count() - 1);
      continue;
    }
    // It waits for the cells in `pending`: they go on top, the one it reads first uppermost, and the formula runs again once they are done.
    top.cell->evaluating = true;
    for (const Place& p : pending.view()) p.cell->queued = false;
    ok = run == Run::Waiting;
    for (uint64_t i = pending.count(); i > 0 && ok; --i) {
      const Place p = pending[i - 1];
      if (p.cell->place) {
        stack[p.cell->place - 1].cell = nullptr;
        ++empty;
        p.cell->place = 0;
      }
      ok = stack.push_back(p);
      if (ok) p.cell->place = static_cast<uint32_t>(stack.count());
    }
    if (empty > 64 && empty > stack.count() / 2) {
      uint32_t kept = 0;
      for (uint32_t i = 0; i < stack.count(); ++i) {
        if (!stack[i].cell) continue;
        stack[kept] = stack[i];
        stack[kept].cell->place = kept + 1;
        ++kept;
      }
      while (stack.count() > kept) (void)stack.remove_at(stack.count() - 1);
      empty = 0;
    }
  }
  for (const Place& p : stack.view()) {   // out of memory: leave nothing marked
    if (!p.cell) continue;
    p.cell->evaluating = false;
    p.cell->place = 0;
  }
  return ok;
}

bool Sheet::display(uint32_t column, uint32_t row, String* out, bool* right) {
  out->clear();
  if (right) *right = false;
  Cell* c = cell(column, row);
  if (!c || !c->holds_something()) return true;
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
  if (!c || !c->holds_something() || !make_valid(c)) return false;
  if (c->kind != ValueKind::Number) return false;
  *out = c->number;
  return true;
}

bool Sheet::content(uint32_t column, uint32_t row, CellContent* out) {
  *out = CellContent();
  Cell* c = cell(column, row);
  if (!c) return true;
  out->format = c->format;
  if (!c->holds_something()) return true;
  if (!make_valid(c)) [[unlikely]] return false;
  if (c->is_part()) out->array = true;
  else (void)formula_of(c->typed.view(), &out->formula, &out->array);
  out->range = c->range();
  out->kind = c->kind;
  out->number = c->number;
  out->error = c->error;
  out->text = c->text.view();
  out->from_file = c->owner()->from_file;
  out->unknown = c->owner()->unknown;
  return true;
}

bool Sheet::load(uint32_t column, uint32_t row, const CellContent& content) {
  Cell* c = make_cell(column, row);
  if (!c) [[unlikely]] return false;
  if (c->array == c) dissolve(c);   // (the file holds the cell twice)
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
  if (c->is_part()) return c->text.assign(content.text);   // (the value the array formula gives it)
  c->typed_at = clock_->now;
  c->from_file = !content.formula.empty() && content.kind != ValueKind::Empty;
  if (!content.formula.empty()) {
    return c->text.assign(content.text) && c->typed.append(content.array ? "{=" : "=") && c->typed.append(content.formula) && (!content.array || (c->typed.push_back('}') && load_array(c, content.range)));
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
  if (c->is_part()) return true;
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
  const CellRange range{c0, r0, c1, r1};
  (void)for_each_cell(range, [&](Cell* c) {
    if (!c->array) (void)set_text(c->column, c->row, StringView());
    else if (range.contains(c->range())) dissolve(c->array);
    return true;
  });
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
  if (!this->content(column, row, &content)) [[unlikely]] return true;
  if (content.array || content.from_file) return false;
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
