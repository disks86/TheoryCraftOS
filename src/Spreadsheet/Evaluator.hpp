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

// Working out formulas. A formula is read into a tree (FormulaTree) and the tree is walked; nothing here calls down into another cell: a cell that is not
// worked out yet is put on the list of cells to do, the run is given up, and the sheet runs the formula again once that cell is done (Sheet::make_valid).
// The functions are in a table (FunctionTable.cpp) that says what each wants for its arguments; they live in the Functions*.cpp files.
//
// The values of a run:
//   Scalar   one value: nothing, a number, a truth value, text or an error. It is small and refers to its text, which belongs to a cell or to the run's
//            memory; neither changes while a formula runs.
//   Matrix   an array. Formulas like to name whole columns, so an array keeps only its first rows and one more that stands for all the others.
//   Value    what a part of a formula gives: a scalar, an array, or areas of cells (more than one for a union).
//
// Where one value is wanted and an area is given, a plain formula takes the cell of the area in the formula's own row or column (as files from other
// programs expect); an array formula, and the arguments of functions like SUMPRODUCT, work with every cell of it.
#pragma once
#include <new>

#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Spreadsheet/Formula.hpp"
#include "Spreadsheet/Sheet.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace spreadsheet {

class Scalar {
 public:
  constexpr Scalar() : number_(0) {}
  static Scalar of_number(double value) {
    Scalar s;
    s.kind_ = ValueKind::Number;
    s.number_ = value;
    return s;
  }
  static Scalar of_truth(bool value) {
    Scalar s;
    s.kind_ = ValueKind::Boolean;
    s.number_ = value ? 1 : 0;
    return s;
  }
  static Scalar of_error(ErrorKind error) {
    Scalar s;
    s.kind_ = ValueKind::Error;
    s.error_ = error;
    return s;
  }
  // The text must outlive the run (a cell's, the formula's or FormulaEvaluator::keep()'s).
  static Scalar of_text(StringView text) {
    Scalar s;
    s.kind_ = ValueKind::Text;
    s.length_ = static_cast<uint32_t>(text.size() < 0xFFFFFFFFu ? text.size() : 0xFFFFFFFFu);
    s.text_ = text.data();
    return s;
  }

  ValueKind kind() const { return kind_; }
  bool is_number() const { return kind_ == ValueKind::Number; }
  bool is_truth() const { return kind_ == ValueKind::Boolean; }
  bool is_text() const { return kind_ == ValueKind::Text; }
  bool is_error() const { return kind_ == ValueKind::Error; }
  bool is_empty() const { return kind_ == ValueKind::Empty; }
  // 0 for what is neither a number nor a truth value; None for what is no error; "" for what is no text.
  double number() const { return is_number() || is_truth() ? number_ : 0; }
  ErrorKind error() const { return error_; }
  StringView text() const { return is_text() ? StringView(text_, length_) : StringView(); }

 private:
  ValueKind kind_ = ValueKind::Empty;
  ErrorKind error_ = ErrorKind::None;
  uint32_t length_ = 0;
  union {   // (which one: kind_)
    double number_;
    const char* text_;
  };
};
static_assert(sizeof(Scalar) == 16);

struct Area {
  Sheet* sheet = nullptr;
  uint32_t c0 = 0, r0 = 0, c1 = 0, r1 = 0;   // inclusive corners, c0 <= c1 and r0 <= r1
  uint32_t columns() const { return c1 - c0 + 1; }
  uint32_t rows() const { return r1 - r0 + 1; }
};

struct Matrix {
  uint32_t columns = 0, rows = 0;
  uint32_t stored = 0;        // the rows `cells` has one by one; if there are more, one more row of it goes for all of those
  ArrayView<Scalar> cells;
  bool has_rest() const { return stored < rows; }
  Scalar& at(uint32_t column, uint32_t row) const { return cells[uint64_t{row < stored ? row : stored} * columns + column]; }
};

struct Value {
  enum class Shape : uint8_t { One, Areas, Array };
  Shape shape = Shape::One;
  bool missing = false;              // an argument that is left out: F(1,,2)
  Scalar one;
  ArrayView<const Area> areas;
  const Matrix* array = nullptr;

  Value() = default;
  Value(const Scalar& scalar) : one(scalar) {}
  bool is_areas() const { return shape == Shape::Areas; }
  bool is_array() const { return shape == Shape::Array; }
  bool is_one() const { return shape == Shape::One; }
  bool is_error() const { return is_one() && one.is_error(); }
};

// The memory of one run: small pieces that are all freed at its end.
class EvaluatorMemory {
 public:
  explicit EvaluatorMemory(allocators::IAllocator& allocator) : allocator_(allocator), blocks_(allocator) {}
  ~EvaluatorMemory() {
    for (void* block : blocks_.view()) allocator_.deallocate(block);
  }
  EvaluatorMemory(const EvaluatorMemory&) = delete;
  EvaluatorMemory& operator=(const EvaluatorMemory&) = delete;

  // `count` fresh elements; an empty view if memory ran out (failed() then says so).
  template <class T>
  ArrayView<T> make(uint64_t count) {
    static_assert(alignof(T) <= kAlignment);
    if (count == 0) return ArrayView<T>();
    if (count > kMaxBytes / sizeof(T)) [[unlikely]] {
      failed_ = true;
      return ArrayView<T>();
    }
    const ArrayView<uint8_t> bytes = allocate(count * sizeof(T));
    if (bytes.empty()) [[unlikely]] return ArrayView<T>();
    // (aligned by allocate(), big enough, and good until the run ends; the elements need no destructor)
    T* first = reinterpret_cast<T*>(bytes.data());
    for (uint64_t i = 0; i < count; ++i) new (first + i) T();
    return ArrayView<T>(first, count);
  }
  bool failed() const { return failed_; }
  void set_failed() { failed_ = true; }

 private:
  static constexpr uint64_t kAlignment = 16, kMaxBytes = uint64_t{1} << 30, kFirstBlock = 1024, kLastBlock = 64 * 1024;
  ArrayView<uint8_t> allocate(uint64_t bytes);

  allocators::IAllocator& allocator_;
  List<void*> blocks_;
  ArrayView<uint8_t> free_;
  uint64_t next_block_ = kFirstBlock;
  bool failed_ = false;
};

struct Arguments;

// A function. `classes` says what it wants, one letter for each argument; what follows a '*' repeats for the rest:
//   V  one value. An error is the function's result; an array (or, in an array formula, an area) makes the function run for each of its elements.
//   E  the same, but the function looks at errors itself.
//   R  whatever it is: areas, an array or one value.
//   A  the same, worked out as in an array formula.
//   L  not worked out: the function does that itself when it needs to (FormulaEvaluator::evaluate(arguments.nodes[i])).
struct FunctionEntry {
  const char* name;
  uint8_t least, most;
  const char* classes;
  uint8_t variant;       // for functions that share their code
  Value (*run)(Arguments& arguments);
};
// The function of that name (letters compare without regard to case), or nullptr.
const FunctionEntry* find_evaluated_function(StringView name);

class FormulaEvaluator {
 public:
  static constexpr uint64_t kMaxText = 32767;                // characters in a cell, as in Excel
  static constexpr uint64_t kMaxCells = uint64_t{1} << 22;   // in all arrays of a run together
  static constexpr uint64_t kMaxSteps = uint64_t{1} << 28;   // cells looked at in a run

  // For the formula of the cell (column, row). Cells that have to be worked out first go to `pending`.
  FormulaEvaluator(Sheet& sheet, uint32_t column, uint32_t row, List<Sheet::Place>* pending)
      : sheet_(sheet), column_(column), row_(row), pending_(pending), memory_(sheet.allocator_), tree_(sheet.allocator_) {}

  // Works the formula out (it is without its '='). The text of the result is good as long as this object. The result means nothing if cells are pending or
  // memory ran out.
  Scalar run(StringView formula, bool array);
  // The same for an array formula that fills this many cells, from the formula's own on. element() gives each its value.
  Value run_array(StringView formula, uint32_t columns, uint32_t rows);
  Scalar element(const Value& result, uint32_t column, uint32_t row) const;
  // How many cells the formula fills.
  uint32_t filled_columns() const { return filled_columns_; }
  uint32_t filled_rows() const { return filled_rows_; }

  // After run(): was there something in the formula that cannot be worked out here, though another program may know it?
  bool unknown() const { return unknown_ || syntax_; }
  // Has it read a cell whose value is not known for that reason?
  bool reads_unknown() const { return reads_unknown_; }
  // Was every cell the formula depends on seen all the same?
  bool sees_all() const { return !syntax_ && !hidden_; }
  // When the cells it reads last changed.
  uint32_t newest() const { return newest_; }
  bool out_of_memory() const { return memory_.failed(); }

  // --- For the functions
  Sheet& sheet() const { return sheet_; }
  uint32_t column() const { return column_; }
  uint32_t row() const { return row_; }
  allocators::IAllocator& allocator() const { return sheet_.allocator_; }
  EvaluatorMemory& memory() { return memory_; }
  bool array_mode() const { return array_; }
  // Waits this run for a cell (its result will not be used)?
  bool waiting() const { return pending_->count() != 0; }
  // Should long work stop: out of memory or of steps?
  bool stopped() const { return exhausted_ || memory_.failed(); }
  double random();   // 0 <= x < 1
  // Counts work that is not reading cells.
  void spend(uint64_t steps) {
    steps_ += steps;
    if (steps_ > kMaxSteps) [[unlikely]] give_up();
  }
  // Says that the formula holds something another program may know but that cannot be worked out here; the cell then shows `error`. `hidden`: it may read
  // cells that were not seen.
  Scalar not_known(ErrorKind error, bool hidden);

  Value evaluate(uint32_t node);
  // The text in memory that lasts as long as the run.
  StringView keep(StringView text);
  Scalar text(StringView text);             // keeps it; #VALUE! if a cell cannot hold it
  static Scalar number(double value);       // #NUM! for what is no finite number
  static Scalar error(ErrorKind error) { return Scalar::of_error(error); }
  static Scalar truth(bool value) { return Scalar::of_truth(value); }
  Value area(const Area& area);
  // An array to fill in; nullptr if there is no room (return no_room() then). `stored` as in Matrix.
  Matrix* matrix(uint32_t columns, uint32_t rows, uint32_t stored);
  Matrix* matrix(uint32_t columns, uint32_t rows) { return matrix(columns, rows, rows); }
  Scalar no_room() { return error(ErrorKind::Number); }
  static Value array(const Matrix* matrix) {
    Value v;
    v.shape = Value::Shape::Array;
    v.array = matrix;
    return v;
  }

  // One value out of any: see the top of the file.
  Scalar single(const Value& value);
  // The first value of any.
  Scalar first(const Value& value);
  // Does the value stand for several where one is wanted?
  bool spreads(const Value& value) const;
  // The size of a value (of the first area, for a union), and the rows from which on all are like the last: row live_rows() and those after it.
  uint32_t columns(const Value& value) const { return value.is_areas() ? value.areas[0].columns() : value.is_array() ? value.array->columns : 1; }
  uint32_t rows(const Value& value) const { return value.is_areas() ? value.areas[0].rows() : value.is_array() ? value.array->rows : 1; }
  uint32_t live_rows(const Value& value) const;
  Scalar at(const Value& value, uint32_t column, uint32_t row);
  Scalar read(const Area& area, uint32_t column, uint32_t row);   // (column and row counted from the area's corner)
  Sheet* sheet_of(StringView written) const;
  // The typed text of a cell.
  static StringView typed(const Area& area, uint32_t column, uint32_t row) { return area.sheet->text(area.c0 + column, area.r0 + row); }

  // Calls f(value, times, area, column, row) for every value, along the rows; cells that were never used are left out. `area` is nullptr for what is not in a
  // cell. f gives false to stop early - but cells that wait to be worked out are all asked for first.
  template <class F>
  void each(const Value& value, F f);

  // What a value is as a number, a truth value or text. The error to give if it is none.
  ErrorKind to_number(const Scalar& value, double* out);
  ErrorKind to_truth(const Scalar& value, bool* out);
  StringView to_text(const Scalar& value);   // "" for an error
  // A comparison as the operators make it: -1, 0 or 1. Neither is an error.
  static int compare(const Scalar& a, const Scalar& b);
  // Two values of the same kind that are equal (numbers: in all the digits a cell can show).
  static bool same(const Scalar& a, const Scalar& b);

  // Runs `one` for each element of what the arguments whose `spread` is true spread to. `one` gets the arguments for the element.
  template <class F>
  Value lift(ArrayView<const Value> arguments, ArrayView<const bool> spread, F one);

 private:
  Value leaf(const FormulaNode& node);
  Value call(const FormulaNode& node);
  Value invoke(const FunctionEntry& function, ArrayView<const Value> values, ArrayView<const uint32_t> nodes);
  Value array_constant(const FormulaNode& node);
  Value binary(char op, const Value& left, const Value& right);
  Value join_areas(char op, const Value& left, const Value& right);
  Scalar operate(char op, const Scalar& left, const Scalar& right);
  bool parse(StringView formula);
  Scalar settled(const Scalar& result) const;
  void see(const Value& value);
  void give_up();

  Sheet& sheet_;
  uint32_t column_, row_;
  uint32_t filled_columns_ = 1, filled_rows_ = 1;
  List<Sheet::Place>* pending_;
  EvaluatorMemory memory_;
  FormulaTree tree_;
  uint64_t steps_ = 0, cells_ = 0;
  uint32_t newest_ = 0;
  ErrorKind unknown_error_ = ErrorKind::Name;
  bool array_ = false;
  bool unknown_ = false, hidden_ = false, syntax_ = false, exhausted_ = false, cycle_ = false, reads_unknown_ = false;
};

// What a function is called with. The getters note the first argument that is not what it should be; give failure() back then.
struct Arguments {
  FormulaEvaluator& e;
  ArrayView<const Value> values;
  ArrayView<const uint32_t> nodes;
  uint8_t variant = 0;
  ErrorKind error = ErrorKind::None;

  uint32_t count() const { return static_cast<uint32_t>(values.size()); }
  const Value& operator[](uint32_t i) const { return values[i]; }
  bool given(uint32_t i) const { return i < values.size() && !values[i].missing; }
  // `otherwise` goes for an argument that is not there at all; one left empty between commas is 0, "" or FALSE.
  double number(uint32_t i, double otherwise = 0);
  // Without its fraction. Numbers no function has a use for (beyond 10^15) are an error.
  int64_t whole(uint32_t i, int64_t otherwise = 0);
  bool truth(uint32_t i, bool otherwise = false);
  StringView text(uint32_t i, StringView otherwise = StringView());
  void fail(ErrorKind e) { error = error == ErrorKind::None ? e : error; }
  bool failed() const { return error != ErrorKind::None; }
  Scalar failure() const { return Scalar::of_error(error); }
};

// ----------------------------------------------------------------------------------------------------------------------------------------------------

template <class F>
void FormulaEvaluator::each(const Value& value, F f) {
  bool more = true;
  if (value.is_one()) {
    (void)f(value.one, uint64_t{1}, nullptr, 0u, 0u);
  } else if (value.is_array()) {
    const Matrix& m = *value.array;
    for (uint32_t r = 0; r < m.stored && more; ++r)
      for (uint32_t c = 0; c < m.columns && more; ++c) more = f(m.at(c, r), uint64_t{1}, nullptr, c, r);
    for (uint32_t c = 0; m.has_rest() && c < m.columns && more; ++c) more = f(m.at(c, m.stored), uint64_t{m.rows - m.stored}, nullptr, c, m.stored);
    spend(m.cells.size());
  } else {
    for (const Area& area : value.areas) {
      if (area.sheet->cleared_at_ > newest_) newest_ = area.sheet->cleared_at_;
      for (uint32_t c = area.c0, r = area.r0; !stopped() && area.sheet->next_slot(&c, &r, area.c0, area.c1, area.r1); ++c) {
        const Scalar s = read(area, c - area.c0, r - area.r0);
        if (more && !(s.is_error() && s.error() == ErrorKind::Pending)) more = f(s, uint64_t{1}, &area, c - area.c0, r - area.r0);
      }
    }
  }
}

template <class F>
Value FormulaEvaluator::lift(ArrayView<const Value> arguments, ArrayView<const bool> spread, F one) {
  uint32_t columns = 1, rows = 1, stored = 1;
  for (uint64_t i = 0; i < arguments.size(); ++i) {
    if (!spread[i]) continue;
    const uint32_t c = this->columns(arguments[i]), r = this->rows(arguments[i]);
    columns = c > columns ? c : columns;
    rows = r > rows ? r : rows;
  }
  if (rows > 1) stored = 0;
  for (uint64_t i = 0; rows > 1 && i < arguments.size(); ++i) {
    if (!spread[i]) continue;
    const uint32_t r = this->rows(arguments[i]);
    const uint32_t live = r == 1 ? 0 : r < rows ? r : live_rows(arguments[i]);   // (a shorter array ends in #N/A, from its own last row on)
    stored = live > stored ? live : stored;
  }
  Matrix* made = matrix(columns, rows, stored);
  ArrayView<Value> picked = memory_.make<Value>(arguments.size());
  if (!made || picked.size() != arguments.size()) [[unlikely]] return no_room();
  for (uint64_t i = 0; i < arguments.size(); ++i) picked[i] = arguments[i];
  const uint32_t last = stored < rows ? stored + 1 : stored;
  for (uint32_t r = 0; r < last && !stopped(); ++r) {
    for (uint32_t c = 0; c < columns; ++c) {
      for (uint64_t i = 0; i < arguments.size(); ++i) {
        if (!spread[i]) continue;
        const uint32_t width = this->columns(arguments[i]), height = this->rows(arguments[i]);
        const uint32_t x = width == 1 ? 0 : c, y = height == 1 ? 0 : r;
        picked[i] = x < width && y < height ? at(arguments[i], x, y) : error(ErrorKind::NotAvailable);
      }
      made->at(c, r) = first(one(ArrayView<const Value>(picked)));
    }
    spend(columns);
  }
  return array(made);
}

}  // namespace spreadsheet
