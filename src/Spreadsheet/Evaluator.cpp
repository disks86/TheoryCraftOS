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

#include "Spreadsheet/Evaluator.hpp"

#include "FileSystem/FileSystemTypes.hpp"
#include "Spreadsheet/Functions.hpp"
#include "Spreadsheet/Workbook.hpp"
#include "Utility/AllocatedView.hpp"

namespace spreadsheet {

ArrayView<uint8_t> EvaluatorMemory::allocate(uint64_t bytes) {
  if (failed_) [[unlikely]] return ArrayView<uint8_t>();
  bytes = (bytes + kAlignment - 1) & ~(kAlignment - 1);
  if (bytes > free_.size()) {
    const bool own = bytes > next_block_ / 2;   // (a large piece gets a block to itself; the current one keeps its room)
    ArrayView<uint8_t> block = allocate_view<uint8_t>(allocator_, own ? bytes : next_block_, kAlignment);
    if (block.empty() || !blocks_.push_back(block.data())) [[unlikely]] {
      release_view(allocator_, block);
      failed_ = true;
      return ArrayView<uint8_t>();
    }
    if (own) return block;
    free_ = block;
    next_block_ = next_block_ < kLastBlock ? next_block_ * 2 : next_block_;
  }
  const ArrayView<uint8_t> piece = free_.first(bytes);
  free_ = free_.dropped(bytes);
  return piece;
}

// ----------------------------------------------------------------------------------------------------------------------------------------------------
// Values

void FormulaEvaluator::give_up() {
  exhausted_ = unknown_ = true;
  unknown_error_ = ErrorKind::Number;
}

Scalar FormulaEvaluator::not_known(ErrorKind e, bool hidden) {
  if (!unknown_) unknown_error_ = e;
  unknown_ = true;
  hidden_ = hidden_ || hidden;
  return error(e);
}

// (SplitMix64: numbers to play with, not secrets)
double FormulaEvaluator::random() {
  uint64_t& state = sheet_.clock_->random;
  if (state == 0) state = filesystem::unix_time_now() * 1000003 + sheet_.clock_->now;
  state += 0x9E3779B97F4A7C15ull;
  uint64_t z = state;
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return static_cast<double>((z ^ (z >> 31)) >> 11) / 9007199254740992.0;
}

StringView FormulaEvaluator::keep(StringView text) {
  const ArrayView<char> kept = memory_.make<char>(text.size());
  (void)kept.copy_from(text.chars());
  return StringView(kept.data(), kept.size());
}

Scalar FormulaEvaluator::text(StringView text) {
  if (text.size() > kMaxText && character_count(text) > kMaxText) [[unlikely]] return error(ErrorKind::Value);
  return Scalar::of_text(keep(text));
}

Scalar FormulaEvaluator::number(double value) {
  const bool finite = value >= -1.7976931348623157e308 && value <= 1.7976931348623157e308;
  return finite ? Scalar::of_number(value) : error(ErrorKind::Number);
}

Value FormulaEvaluator::area(const Area& area) {
  const ArrayView<Area> kept = memory_.make<Area>(1);
  if (kept.empty()) [[unlikely]] return no_room();
  kept[0] = area;
  Value v;
  v.shape = Value::Shape::Areas;
  v.areas = kept;
  return v;
}

Matrix* FormulaEvaluator::matrix(uint32_t columns, uint32_t rows, uint32_t stored) {
  const uint64_t count = uint64_t{columns} * (uint64_t{stored} + (stored < rows));
  if (count == 0 || count > kMaxCells - cells_) [[unlikely]] {
    give_up();
    return nullptr;
  }
  cells_ += count;
  const ArrayView<Matrix> made = memory_.make<Matrix>(1);
  const ArrayView<Scalar> cells = memory_.make<Scalar>(count);
  if (made.empty() || cells.empty()) [[unlikely]] return nullptr;
  made[0].columns = columns;
  made[0].rows = rows;
  made[0].stored = stored;
  made[0].cells = cells;
  return made.data();
}

Scalar FormulaEvaluator::read(const Area& area, uint32_t column, uint32_t row) {
  spend(1);
  if (exhausted_) [[unlikely]] return error(ErrorKind::Number);
  Sheet& from = *area.sheet;
  Sheet::Cell* cell = from.cell(area.c0 + column, area.r0 + row);
  uint32_t newest = from.cleared_at_;
  const Sheet::Cell* owner = cell ? cell->owner() : nullptr;   // (what is known about a cell of an array formula is in the first)
  if (owner) {
    newest = owner->changed_at > newest ? owner->changed_at : newest;
    newest = owner->typed_at > newest ? owner->typed_at : newest;
  }
  newest_ = newest > newest_ ? newest : newest_;
  const Scalar value = from.value_of(cell, pending_);
  if (value.error() == ErrorKind::Pending && !owner->queued) [[unlikely]] memory_.set_failed();   // (there was no room on the list of cells to do)
  cycle_ |= value.error() == ErrorKind::Cycle;
  reads_unknown_ |= owner && !owner->typed.empty() && owner->unknown;
  return value;
}

Scalar FormulaEvaluator::at(const Value& value, uint32_t column, uint32_t row) {
  return value.is_areas() ? read(value.areas[0], column, row) : value.is_array() ? value.array->at(column, row) : value.one;
}

bool FormulaEvaluator::spreads(const Value& value) const {
  if (value.is_array()) return value.array->columns > 1 || value.array->rows > 1;
  return array_ && value.is_areas() && value.areas.size() == 1 && (value.areas[0].c0 != value.areas[0].c1 || value.areas[0].r0 != value.areas[0].r1);
}

Scalar FormulaEvaluator::first(const Value& value) { return value.is_areas() && value.areas.size() != 1 ? error(ErrorKind::Value) : at(value, 0, 0); }

Scalar FormulaEvaluator::single(const Value& value) {
  if (!value.is_areas() || array_ || value.areas.size() != 1) return first(value);
  const Area& a = value.areas[0];
  if (a.c0 == a.c1 && a.r0 == a.r1) return read(a, 0, 0);
  // The cell of the area beside, above or below the formula.
  if (a.c0 == a.c1 && row_ >= a.r0 && row_ <= a.r1) return read(a, 0, row_ - a.r0);
  if (a.r0 == a.r1 && column_ >= a.c0 && column_ <= a.c1) return read(a, column_ - a.c0, 0);
  return error(ErrorKind::Value);
}

uint32_t FormulaEvaluator::live_rows(const Value& value) const {
  if (value.is_one()) return 1;
  if (value.is_array()) return value.array->stored;
  const Area& a = value.areas[0];
  uint32_t end = a.r1 + 1;   // the rows from here on are empty
  const uint64_t kept = uint64_t{a.sheet->pages_.count()} * Sheet::kPageRows;
  end = end > kept ? static_cast<uint32_t>(kept) : end;
  for (; end > a.r0; --end) {
    const Sheet::Row* row = a.sheet->row_at(end - 1);
    if (!row || row->count == 0) continue;
    const uint32_t slot = Sheet::slot_of(*row, a.c0);
    if (slot < row->count && row->slots[slot].column <= a.c1) break;
  }
  return end > a.r0 ? end - a.r0 : 0;
}

ErrorKind FormulaEvaluator::to_number(const Scalar& value, double* out) {
  *out = value.number();
  if (value.is_error()) return value.error();
  return value.is_text() && !number_of_text(value.text(), out) ? ErrorKind::Value : ErrorKind::None;
}

ErrorKind FormulaEvaluator::to_truth(const Scalar& value, bool* out) {
  *out = value.number() != 0;
  if (value.is_error()) return value.error();
  if (!value.is_text()) return ErrorKind::None;
  *out = value.text().equals_ignore_case("TRUE");
  return *out || value.text().equals_ignore_case("FALSE") ? ErrorKind::None : ErrorKind::Value;
}

StringView FormulaEvaluator::to_text(const Scalar& value) {
  if (value.is_truth()) return value.number() != 0 ? StringView("TRUE") : StringView("FALSE");
  if (!value.is_number()) return value.text();
  String digits(allocator());
  Sheet::format_number(value.number(), &digits, 15);
  if (digits.empty()) [[unlikely]] memory_.set_failed();
  return keep(digits.view());
}

namespace {
bool equal_numbers(double a, double b) {
  if (a == b) return true;
  const double difference = magnitude(a - b), larger = magnitude(a) > magnitude(b) ? magnitude(a) : magnitude(b);
  return difference <= larger * 1e-15 && !(a == floor_of(a) && b == floor_of(b));   // (whole numbers are exact)
}
}  // namespace

// Numbers come before text and text before truth values; an empty cell is whatever makes it equal to nothing: 0, "" or FALSE.
int FormulaEvaluator::compare(const Scalar& a, const Scalar& b) {
  const ValueKind x = a.is_empty() ? b.kind() : a.kind(), y = b.is_empty() ? x : b.kind();
  static constexpr uint8_t kOrder[] = {0, 1, 3, 2, 4};   // by ValueKind
  if (x != y) return kOrder[static_cast<uint32_t>(x)] < kOrder[static_cast<uint32_t>(y)] ? -1 : 1;
  if (x == ValueKind::Text) return compare_text(a.text(), b.text());
  return equal_numbers(a.number(), b.number()) ? 0 : a.number() < b.number() ? -1 : 1;
}

bool FormulaEvaluator::same(const Scalar& a, const Scalar& b) { return a.kind() == b.kind() && !a.is_error() && compare(a, b) == 0; }

Sheet* FormulaEvaluator::sheet_of(StringView written) const {
  if (written.empty()) return &sheet_;
  String name(allocator());
  if (!sheet_.book_ || !append_unquoted_sheet(&name, written)) return nullptr;
  return sheet_.book_->find_sheet(name.view());
}

// ----------------------------------------------------------------------------------------------------------------------------------------------------
// The tree

bool FormulaEvaluator::parse(StringView formula) {
  if (tree_.parse(formula)) return true;
  if (tree_.out_of_memory()) [[unlikely]] memory_.set_failed();
  syntax_ = true;
  return false;
}

Scalar FormulaEvaluator::run(StringView formula, bool array) {
  if (!parse(formula)) return error(ErrorKind::Syntax);
  array_ = array;
  return settled(single(evaluate(tree_.root_index())));
}

Value FormulaEvaluator::run_array(StringView formula, uint32_t columns, uint32_t rows) {
  if (!parse(formula)) return error(ErrorKind::Syntax);
  array_ = true;
  filled_columns_ = columns;
  filled_rows_ = rows;
  const Value result = evaluate(tree_.root_index());
  if (!result.is_areas()) return result;
  if (result.areas.size() != 1) return error(ErrorKind::Value);
  // Cells: their values are taken now, all that are wanted, since any of them may still have to be worked out.
  const Area& area = result.areas[0];
  Matrix* made = matrix(area.columns() < columns ? area.columns() : columns, area.rows() < rows ? area.rows() : rows);
  if (!made) [[unlikely]] return no_room();
  for (uint32_t r = 0; r < made->rows && !stopped(); ++r)
    for (uint32_t c = 0; c < made->columns; ++c) made->at(c, r) = read(area, c, r);
  return array(made);
}

Scalar FormulaEvaluator::element(const Value& result, uint32_t column, uint32_t row) const {
  if (!result.is_array()) return settled(result.one);
  const Matrix& m = *result.array;
  const uint32_t c = m.columns == 1 ? 0 : column, r = m.rows == 1 ? 0 : row;   // (one row or column repeats)
  return settled(c < m.columns && r < m.rows ? m.at(c, r) : error(ErrorKind::NotAvailable));
}

// What a cell gets to show, once the formula has been worked out.
Scalar FormulaEvaluator::settled(const Scalar& result) const {
  if (syntax_) [[unlikely]] return error(ErrorKind::Syntax);
  // Which cell of a circle is looked at first must not matter, so IFERROR and the like cannot hide one.
  if (cycle_) [[unlikely]] return error(ErrorKind::Cycle);
  // What depends on something not known here is not known either, whatever IFERROR or COUNT made of it.
  return unknown_ && !result.is_error() ? error(unknown_error_) : result;
}

// Sums can be as deep as they are long, so the left operands are followed without recursion.
Value FormulaEvaluator::evaluate(uint32_t index) {
  uint32_t levels = 0, leaf_at = index;
  for (; tree_.node(leaf_at).kind == NodeKind::Binary || tree_.node(leaf_at).kind == NodeKind::Percent; leaf_at = tree_.node(leaf_at).child) ++levels;
  Value left = leaf(tree_.node(leaf_at));
  if (levels == 0) return left;
  const ArrayView<uint32_t> path = memory_.make<uint32_t>(levels);
  if (path.empty()) [[unlikely]] return no_room();
  for (uint32_t at = index, i = levels; i > 0; at = tree_.node(at).child) path[--i] = at;
  for (const uint32_t at : path) {
    const FormulaNode& node = tree_.node(at);
    if (node.kind == NodeKind::Percent) left = binary('%', left, number(100));
    else left = binary(node.op, left, evaluate(tree_.node(node.child).next));
  }
  return left;
}

Value FormulaEvaluator::leaf(const FormulaNode& node) {
  switch (node.kind) {
    case NodeKind::Number: return number(node.number);
    case NodeKind::Boolean: return truth(node.number != 0);
    case NodeKind::Error: return error(node.error);
    case NodeKind::Missing: {
      Value nothing;
      nothing.missing = true;
      return nothing;
    }
    case NodeKind::Text: {
      const StringView inside = node.text.substr(1, node.text.size() - 2);
      if (!inside.contains('"')) return Scalar::of_text(inside);
      TextBuilder unquoted(allocator());
      for (uint64_t i = 0; i < inside.size(); ++i) {
        unquoted.add(inside[i]);
        i += inside[i] == '"';   // ("" is a quote inside the text)
      }
      if (!unquoted.ok()) [[unlikely]] memory_.set_failed();
      return Scalar::of_text(keep(unquoted.view()));
    }
    case NodeKind::Reference: {
      Reference ref = node.reference;
      ref.normalize();
      Sheet* from = sheet_of(ref.sheet);
      if (!from) return error(ErrorKind::Reference);
      return area({from, ref.c0, ref.r0, ref.c1, ref.r1});
    }
    case NodeKind::Name: return not_known(ErrorKind::Name, true);   // (what it stands for is not known)
    case NodeKind::Unary: {
      const Value inner = evaluate(node.child);
      return node.op == '+' ? inner : binary('~', inner, Scalar());
    }
    case NodeKind::Group: return evaluate(node.child);
    case NodeKind::Array: return array_constant(node);
    default: return call(node);
  }
}

Value FormulaEvaluator::array_constant(const FormulaNode& node) {
  uint32_t count = 0;
  for (uint32_t at = node.child; at != 0; at = tree_.node(at).next) ++count;
  Matrix* made = matrix(node.count, count / node.count);
  if (!made) [[unlikely]] return no_room();
  uint32_t i = 0;
  for (uint32_t at = node.child; at != 0; at = tree_.node(at).next) made->cells[i++] = leaf(tree_.node(at)).one;
  return array(made);
}

// One letter of FunctionEntry::classes.
static char class_of(StringView classes, uint32_t argument) {
  const uint64_t star = classes.find('*');
  if (star == StringView::npos || argument < star) return argument < classes.size() ? classes[argument] : 'V';
  return classes[star + 1 + (argument - star) % (classes.size() - star - 1)];
}

Value FormulaEvaluator::call(const FormulaNode& node) {
  const FunctionEntry* function = find_evaluated_function(without_prefix(node.text));
  if (!function) {   // its arguments are worked out for the cells its value depends on
    const StringView name = node.text;
    const bool more = name.equals_ignore_case("CELL") || name.equals_ignore_case("INFO") || name.equals_ignore_case("FORMULATEXT");   // (what these read is not in their arguments)
    for (uint32_t at = node.child; at != 0; at = tree_.node(at).next) see(evaluate(at));
    return not_known(ErrorKind::Name, more);
  }
  if (node.count < function->least || node.count > function->most) [[unlikely]] {
    syntax_ = true;
    return error(ErrorKind::Syntax);
  }
  const ArrayView<uint32_t> nodes = memory_.make<uint32_t>(node.count);
  const ArrayView<Value> values = memory_.make<Value>(node.count);
  if (nodes.size() != node.count || values.size() != node.count) [[unlikely]] return no_room();
  uint32_t i = 0;
  for (uint32_t at = node.child; at != 0; at = tree_.node(at).next, ++i) {
    nodes[i] = at;
    const char kind = class_of(function->classes, i);
    if (kind == 'L') {
      values[i].missing = tree_.node(at).kind == NodeKind::Missing;
      continue;
    }
    const bool outer = array_;
    array_ = array_ || kind == 'A';
    values[i] = evaluate(at);
    array_ = outer;
  }
  return invoke(*function, values, nodes);
}

Value FormulaEvaluator::invoke(const FunctionEntry& function, ArrayView<const Value> given, ArrayView<const uint32_t> nodes) {
  const ArrayView<Value> values = memory_.make<Value>(given.size());
  const ArrayView<bool> spread = memory_.make<bool>(given.size());
  if (values.size() != given.size() || spread.size() != given.size()) [[unlikely]] return no_room();
  bool several = false;
  for (uint32_t i = 0; i < given.size(); ++i) {
    const char kind = class_of(function.classes, i);
    const bool one = kind == 'V' || kind == 'E';
    values[i] = given[i];
    spread[i] = one && spreads(given[i]);
    several = several || spread[i];
    if (!one || spread[i]) continue;
    values[i] = single(given[i]);
    values[i].missing = given[i].missing;
  }
  auto once = [&](ArrayView<const Value> arguments) -> Value {
    for (uint32_t i = 0; i < arguments.size(); ++i) {
      if (!arguments[i].is_error()) continue;
      const char kind = class_of(function.classes, i);
      if (kind == 'V' || (kind == 'E' && arguments[i].one.error() == ErrorKind::Pending)) return arguments[i];
    }
    Arguments all{*this, arguments, nodes, function.variant};
    return function.run(all);
  };
  if (several && (function.run == fn_if || function.run == fn_choose)) {
    Arguments all{*this, values, nodes};
    return choose_each(all, function.run == fn_if);
  }
  return several ? lift(values, spread, once) : once(values);
}

void FormulaEvaluator::see(const Value& value) {
  if (!value.is_areas()) return;
  each(value, [](const Scalar&, uint64_t, const Area*, uint32_t, uint32_t) { return true; });
}

// ----------------------------------------------------------------------------------------------------------------------------------------------------
// Operators

// Both areas, the cells they have in common, or all from one to the other.
Value FormulaEvaluator::join_areas(char op, const Value& left, const Value& right) {
  if (left.is_error()) return left;
  if (right.is_error()) return right;
  if (!left.is_areas() || !right.is_areas()) return error(ErrorKind::Value);
  Value joined;
  joined.shape = Value::Shape::Areas;
  if (op == ':') {
    if (left.areas.size() != 1 || right.areas.size() != 1 || left.areas[0].sheet != right.areas[0].sheet) return error(ErrorKind::Value);
    Area a = left.areas[0];
    const Area& b = right.areas[0];
    a.c0 = b.c0 < a.c0 ? b.c0 : a.c0;
    a.r0 = b.r0 < a.r0 ? b.r0 : a.r0;
    a.c1 = b.c1 > a.c1 ? b.c1 : a.c1;
    a.r1 = b.r1 > a.r1 ? b.r1 : a.r1;
    return area(a);
  }
  if (op == ',') {
    // (the areas met so far are copied each time: not for more than anybody writes)
    if (left.areas.size() > 1024) [[unlikely]] return not_known(ErrorKind::Number, true);
    const ArrayView<Area> all = memory_.make<Area>(left.areas.size() + right.areas.size());
    if (all.empty()) [[unlikely]] return no_room();
    (void)all.copy_from(left.areas);
    (void)all.subview(left.areas.size()).copy_from(right.areas);
    joined.areas = all;
    return joined;
  }
  if (left.areas.size() * right.areas.size() > 4096) [[unlikely]] return not_known(ErrorKind::Number, true);
  const ArrayView<Area> common = memory_.make<Area>(left.areas.size() * right.areas.size());
  if (common.empty()) [[unlikely]] return no_room();
  uint64_t count = 0;
  for (const Area& a : left.areas) {
    for (const Area& b : right.areas) {
      const Area both{a.sheet, a.c0 > b.c0 ? a.c0 : b.c0, a.r0 > b.r0 ? a.r0 : b.r0, a.c1 < b.c1 ? a.c1 : b.c1, a.r1 < b.r1 ? a.r1 : b.r1};
      if (a.sheet == b.sheet && both.c0 <= both.c1 && both.r0 <= both.r1) common[count++] = both;
    }
  }
  if (count == 0) return error(ErrorKind::Null);
  joined.areas = common.first(count);
  return joined;
}

Value FormulaEvaluator::binary(char op, const Value& left, const Value& right) {
  if (op == ',' || op == '_' || op == ':') return join_areas(op, left, right);
  const bool spread[2] = {spreads(left), spreads(right)};
  const Value values[2] = {spread[0] ? left : Value(single(left)), spread[1] ? right : Value(single(right))};
  if (!spread[0] && !spread[1]) return operate(op, values[0].one, values[1].one);
  return lift(ArrayView<const Value>(values), ArrayView<const bool>(spread), [&](ArrayView<const Value> v) { return Value(operate(op, v[0].one, v[1].one)); });
}

// '~' is the minus sign in front of a number, '%' the sign after one.
Scalar FormulaEvaluator::operate(char op, const Scalar& left, const Scalar& right) {
  if (left.is_error()) return left;
  if (right.is_error()) return right;
  switch (op) {
    case '=': return truth(compare(left, right) == 0);
    case 'n': return truth(compare(left, right) != 0);
    case '<': return truth(compare(left, right) < 0);
    case '>': return truth(compare(left, right) > 0);
    case 'l': return truth(compare(left, right) <= 0);
    case 'g': return truth(compare(left, right) >= 0);
    case '&': {
      TextBuilder joined(allocator());
      joined.add(to_text(left));
      joined.add(to_text(right));
      if (!joined.ok()) [[unlikely]] memory_.set_failed();
      return text(joined.view());
    }
    default: break;
  }
  double a = 0, b = 0;
  ErrorKind wrong = to_number(left, &a);
  if (wrong == ErrorKind::None) wrong = to_number(right, &b);
  if (wrong != ErrorKind::None) [[unlikely]] return error(wrong);
  switch (op) {
    case '~': return number(a == 0 ? 0 : -a);
    case '+': return number(a + b);
    case '-': return number(a - b);
    case '*': return number(a * b);
    case '/':
    case '%': return b == 0 ? error(ErrorKind::DivideByZero) : number(a / b);
    default: return power_of(a, b);
  }
}

// ----------------------------------------------------------------------------------------------------------------------------------------------------
// Arguments

double Arguments::number(uint32_t i, double otherwise) {
  if (i >= count()) return otherwise;
  double value = 0;
  const ErrorKind wrong = e.to_number(values[i].one, &value);
  if (wrong != ErrorKind::None) [[unlikely]] fail(wrong);
  return value;
}

int64_t Arguments::whole(uint32_t i, int64_t otherwise) {
  if (i >= count()) return otherwise;
  const double value = number(i);
  if (!(magnitude(value) < 1e15)) [[unlikely]] {
    fail(ErrorKind::Number);
    return 0;
  }
  return static_cast<int64_t>(value);
}

bool Arguments::truth(uint32_t i, bool otherwise) {
  if (i >= count()) return otherwise;
  bool value = false;
  const ErrorKind wrong = e.to_truth(values[i].one, &value);
  if (wrong != ErrorKind::None) [[unlikely]] fail(wrong);
  return value;
}

StringView Arguments::text(uint32_t i, StringView otherwise) {
  if (i >= count()) return otherwise;
  if (values[i].is_error()) [[unlikely]] fail(values[i].one.error());
  return e.to_text(values[i].one);
}

}  // namespace spreadsheet
