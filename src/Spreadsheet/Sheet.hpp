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

// The model of a sheet: a grid of cells (as many as Excel has: columns A-XFD, rows 1-1048576; only those that hold something take memory), each holding
// the text that was typed into it. Text that starts with '=' is a formula ("{=...}" an array formula), TRUE and FALSE are truth values, the rest is a
// number when it reads as one and plain text otherwise; an apostrophe in front makes anything text ('007). A formula is evaluated when its cell is shown
// (and the value is kept until something changes): numbers, "text", array constants ({1,2;3,4}), cell references (A1, $B$2, Data!A1), ranges (A1:C3, A:A),
// unions (A1:A3,C1) and intersections (A1:C3 B2:B9) of them, the operators + - * / ^ & = <> < > <= >= %, parentheses, and the functions in
// FunctionTable.cpp: Excel's common ones. Evaluator.hpp works them out. In a plain formula a range where one value is wanted stands for its cell in the
// formula's own row or column; an array formula goes through all its cells, and may fill several cells with its result (set_array). A formula that goes
// wrong shows an error (#DIV/0!, #VALUE!, #REF!, #NAME?, #NUM!, #N/A, #NULL!, #CYCLE! for cells that depend on each other, #ERR! for a formula that cannot
// be read).
//
// A formula from a file may use functions that are not worked out here. Its cell then shows the result the file came with, for as long as nothing the
// formula reads has changed; after that it shows #NAME?, and no IFERROR hides that. The formula itself is kept as it is, so saving the file does not lose
// it.
//
// Sheets belong to a Workbook (Workbook.hpp), which formulas find the other sheets through; one on its own works too.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Spreadsheet/Reference.hpp"
#include "Utility/String.hpp"

namespace spreadsheet {

class Workbook;
class Sheet;
class Scalar;   // (Evaluator.hpp)

enum class ValueKind : uint8_t { Empty, Number, Boolean, Text, Error };
enum class ErrorKind : uint8_t { None, DivideByZero, Value, Reference, Name, Number, NotAvailable, Null, Cycle, Syntax, Pending };   // (Pending: internal, a cell the formula needs is not worked out yet)
// "#N/A" and the others. False for anything else.
bool error_from_text(StringView text, ErrorKind* error);

// A rectangle of cells, by its first and last column and row.
struct CellRange {
  uint32_t c0 = 0, r0 = 0, c1 = 0, r1 = 0;
  constexpr bool single() const { return c0 == c1 && r0 == r1; }
  constexpr bool contains(const CellRange& other) const { return other.c0 >= c0 && other.c1 <= c1 && other.r0 >= r0 && other.r1 <= r1; }
  constexpr bool contains(uint32_t column, uint32_t row) const { return column >= c0 && column <= c1 && row >= r0 && row <= r1; }
  constexpr bool begins_at(uint32_t column, uint32_t row) const { return column == c0 && row == r0; }
  constexpr bool operator==(const CellRange&) const = default;
  constexpr uint64_t count() const { return (uint64_t{c1} - c0 + 1) * (uint64_t{r1} - r0 + 1); }
};

// What a cell holds, for writing it into a file or reading it from one. The views are good until the sheet changes.
struct CellContent {
  ValueKind kind = ValueKind::Empty;   // of the cell's value (of its result, for a formula)
  double number = 0;
  ErrorKind error = ErrorKind::None;
  StringView text;
  StringView formula;                  // without the '=' ("": the cell holds no formula)
  bool array = false;                  // an array formula. One that fills several cells is in the first of them; the others have `array` set and no formula
  CellRange range;                     // the cells an array formula fills (only this one, unless it begins here)
  bool from_file = false;              // the value is what a file says the formula gives (set by content())
  bool unknown = false;                // the value is not to be relied on: the formula, or one it reads, has something in it that is not worked out here (set by content())
  uint16_t format = 0;                 // its number format (see Workbook)
};

// Changes are counted, for the whole workbook.
struct ChangeClock {
  uint32_t now = 1;
  uint32_t loaded = 0;   // what `now` was when a file had been read
  uint64_t random = 0;   // where RAND has got to
};

class Sheet {
 public:
  static constexpr uint32_t kDefaultWidth = 80;   // of a column, in pixels
  static constexpr uint64_t kMaxArrayCells = uint64_t{1} << 22;   // that one array formula fills (as many values as a formula can work with)

  explicit Sheet(allocators::IAllocator& allocator, Workbook* book = nullptr);
  ~Sheet();
  Sheet(const Sheet&) = delete;
  Sheet& operator=(const Sheet&) = delete;

  // --- Contents. Columns and rows count from 0 (A1 is column 0, row 0).
  // Sets what is typed into a cell ("" empties it; its number format stays). False if the cell is outside the sheet, is one of several that an array formula
  // fills (see set_array), or memory ran out.
  bool set_text(uint32_t column, uint32_t row, StringView typed);
  // What was typed into the cell ("" for an empty one). All cells of an array formula have its text.
  StringView text(uint32_t column, uint32_t row) const;
  bool is_formula(uint32_t column, uint32_t row) const;
  // How the cell reads: the value of a formula, a number tidied up or in the cell's format, the text itself. `right` says it is a number (the usual place to
  // align it on the right). False only when memory ran out.
  bool display(uint32_t column, uint32_t row, String* out, bool* right = nullptr);
  // The cell's number: true if its value is one (a number, or a formula that gives one).
  bool number(uint32_t column, uint32_t row, double* out);
  // The number format of the cell (an index into the workbook's, 0 the general one).
  uint16_t format(uint32_t column, uint32_t row) const;
  bool set_format(uint32_t column, uint32_t row, uint16_t format);
  // Empties every cell.
  void clear();
  // Empties the cells of a rectangle. An array formula that also fills cells outside it stays.
  void clear_range(uint32_t c0, uint32_t r0, uint32_t c1, uint32_t r1);
  // The columns and rows that have anything in them, counted from the first (0 for an empty sheet).
  void used_extent(uint32_t* columns, uint32_t* rows) const;
  // Finds the first cell that holds something at or after (*column, *row), going along the rows. For going through a sheet:
  //   for (uint32_t c = 0, r = 0; sheet.next_cell(&c, &r); ++c) ...
  bool next_cell(uint32_t* column, uint32_t* row) const;
  // Counts up with every change.
  uint32_t generation() const { return clock_->now; }
  bool modified() const { return modified_; }
  void mark_saved() { modified_ = false; }

  // The widths of the columns in pixels (0: the usual one).
  uint32_t column_width(uint32_t column) const { return column < widths_.count() ? widths_[column] : 0; }
  bool set_column_width(uint32_t column, uint32_t width);
  ArrayView<const uint16_t> column_widths() const { return widths_.view(); }
  uint32_t width_count() const { return static_cast<uint32_t>(widths_.count()); }

  // --- Array formulas that fill several cells. Each cell shows the element of the result at its place: #N/A where the result has none, though a result of one
  // row or one column (or one value) repeats. Such cells change together or not at all.
  // Enters an array formula ("=..." or "{=...}") into the cells, in place of what they hold (their number formats stay). False, and nothing changes, if they
  // are outside the sheet or too many, take in only a part of another array formula, the text is no formula, or memory ran out.
  bool set_array(const CellRange& range, StringView typed);
  // Is the cell one of several that an array formula fills? Which?
  bool array_at(uint32_t column, uint32_t row, CellRange* range) const;
  // Would a change to these cells change only a part of an array formula? `which`: that one's cells.
  bool cuts_array(const CellRange& range, CellRange* which = nullptr) const;
  // Empties all the cells of the array formula this cell belongs to (if it does).
  void remove_array(uint32_t column, uint32_t row);

  // --- For the file formats
  // The cell's value (worked out if it is a formula), formula and format. False only when memory ran out.
  [[nodiscard]] bool content(uint32_t column, uint32_t row, CellContent* out);
  // Puts in what a file holds: `content.text` stays text whatever it looks like, and a formula's value is remembered as the file's own. False if the cell is
  // outside the sheet or memory ran out. An array formula takes the cells of content.range (if that begins here and they are free); what is loaded into the
  // others after that is their value.
  [[nodiscard]] bool load(uint32_t column, uint32_t row, const CellContent& content);
  // Writes a cell's formula another way (its value stays what it is, the file's too). `formula` is without its '='. An array formula is written where it
  // begins.
  [[nodiscard]] bool replace_formula(uint32_t column, uint32_t row, StringView formula);

  // --- CSV. load_csv replaces the sheet (cells outside it are dropped; `dropped` says how many); save_csv appends nothing but the file's text: the typed
  // text of each cell (formulas included), in quotes where it needs them. A date is written the way it shows, and a formula that reads
  // other sheets, is an array formula or is not understood here as its result.
  bool load_csv(StringView text, uint32_t* dropped = nullptr, char separator = ',');
  bool save_csv(String* out, char separator = ',');

  // --- Helpers
  // "A", "B", ... "Z", "AA", ... for a column.
  static void column_name(uint32_t column, String* out);
  // Reads "B7" or "$B$7" (all of `text`) into column and row. False if it is not a cell of the sheet.
  static bool parse_reference(StringView text, uint32_t* column, uint32_t* row);
  // Copies `formula` with its relative cell references moved by (columns, rows) - what pasting a copied formula somewhere else does. A reference that
  // would leave the sheet becomes #REF!. References with a $ on the column or the row keep that part.
  static bool shift_references(StringView formula, int32_t columns, int32_t rows, String* out);
  // The text of a number the way a cell shows it (10 significant digits, no trailing zeros), or with as many digits as asked for (at most 15).
  static void format_number(double value, String* out, uint32_t digits = 10);
  // Reads a number from the whole of `text` (blanks around are fine). False if it is not one.
  static bool parse_number(StringView text, double* out);
  static const char* error_text(ErrorKind error);

 private:
  bool stands_alone(uint32_t column, uint32_t row);
  struct Cell {
    explicit Cell(allocators::IAllocator& allocator) : typed(allocator), text(allocator) {}
    // The cell whose formula gives this one its value: itself, or the one its array formula begins in. What is said about a formula and when it was
    // worked out is kept there only; a cell's own are its value (kind, number, error, text) and its format.
    Cell* owner() { return array ? array : this; }
    const Cell* owner() const { return array ? array : this; }
    bool holds_something() const { return array || !typed.empty(); }
    bool is_part() const { return array && array != this; }
    CellRange range() const {
      const Cell* first = owner();
      return {first->column, first->row, first->column + first->array_columns - 1, first->row + first->array_rows - 1};
    }
    String typed;
    String text;
    double number = 0;
    // The kept value, good while `generation` is the workbook's.
    uint32_t generation = 0;
    uint32_t typed_at = 0;        // when it was last typed into
    uint32_t changed_at = 0;      // when its value may last have changed: that, or a change to a cell it reads
    uint32_t column = 0, row = 0;
    Cell* array = nullptr;        // for each of several cells that an array formula fills: the first, which holds the formula
    uint32_t array_columns = 1, array_rows = 1;   // in that one: how many it fills
    uint16_t format = 0;
    ValueKind kind = ValueKind::Empty;
    ErrorKind error = ErrorKind::None;
    uint32_t place = 0;           // while make_valid() runs: where the cell is in its list, counted from 1 (0: nowhere)
    bool evaluating = false;      // it has run and waits for other cells
    bool queued = false;          // it is in `pending`
    bool from_file = false;       // kind, number, error and text are what a file says the formula's result is
    bool unknown = false;         // see CellContent
  };
  // A row's cells, by column.
  struct Slot {
    uint32_t column;
    Cell* cell;
  };
  struct Row {
    ArrayView<Slot> slots;
    uint32_t count = 0;
  };
  static constexpr uint32_t kPageRows = 256;
  struct Page {
    Row rows[kPageRows];
  };
  struct Place {
    Sheet* sheet;
    Cell* cell;
  };
  friend class FormulaEvaluator;

  const Row* row_at(uint32_t row) const;
  // Where the column is, or would go, in the row.
  static uint32_t slot_of(const Row& row, uint32_t column);
  Cell* cell(uint32_t column, uint32_t row) const;
  Cell* make_cell(uint32_t column, uint32_t row);
  // Like next_cell(), for the cells there is memory for (they may be empty) in the columns c0 to c1 and the rows up to r1.
  bool next_slot(uint32_t* column, uint32_t* row, uint32_t c0, uint32_t c1, uint32_t r1) const;
  // The value of a cell as the formula that reads it needs it; its text is the cell's own. A cell that is not worked out yet is queued (in `pending`) and
  // the value says Pending; the driver (make_valid) works those out first and runs the formula again, so no chain of cells is ever followed by recursion.
  Scalar value_of(Cell* cell, List<Place>* pending);
  // Works out a cell and everything it depends on.
  bool make_valid(Cell* cell);
  // Runs the cell's formula once. Waiting: it needs cells that are not worked out (they are in `pending`).
  enum class Run : uint8_t { Done, Waiting, NoMemory };
  Run evaluate(Cell* cell, List<Place>* pending);
  // Makes the cells of `range` (there is memory for them) those of the array formula in its first one.
  bool make_cells(const CellRange& range);
  void join(const CellRange& range);
  // Takes the array formula that begins in `first` away from its cells, which are empty then.
  void dissolve(Cell* first);
  [[nodiscard]] bool load_array(Cell* first, const CellRange& range);
  // Calls f(cell) for the cells of `range` there is memory for, until it gives false. Is that never?
  template <class F>
  bool for_each_cell(const CellRange& range, F f) const;
  void changed() {
    ++clock_->now;
    modified_ = true;
  }

  allocators::IAllocator& allocator_;
  Workbook* book_;
  ChangeClock own_clock_;
  ChangeClock* clock_;
  List<Page*> pages_;
  List<uint16_t> widths_;
  uint32_t cleared_at_ = 0;
  bool modified_ = false;
};

}  // namespace spreadsheet
