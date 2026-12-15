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

// Formulas as text and as trees, for the file formats. The sheet keeps every formula the way Excel writes it in English ("=SUM(A1:B3,2)", an array formula
// as "{=...}"); the formats have notations of their own: R1C1 references (SYLK, Excel 2003 XML), OpenFormula (OpenDocument) and token streams (.xls,
// .xlsb, Lotus), which are made from the tree here and turned back into text with FormulaPrinter.
#pragma once
#include <stdint.h>

#include "ObjectContainer/List.hpp"
#include "Spreadsheet/Reference.hpp"
#include "Spreadsheet/Sheet.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace spreadsheet {

// --- The pieces of a formula's text
struct FormulaPiece {
  enum Kind : uint8_t {
    End,
    Space,
    Text,        // "..." (the quotes included)
    Number,
    Reference,   // reference
    Function,    // the name; the '(' is the next piece
    Name,        // a defined name, TRUE or FALSE
    Foreign,     // what only means something in the file it came from: Table1[Column], [1]Sheet1!A1
    Error,       // #REF!, #N/A ...
    Symbol,      // an operator (one or two characters), a separator, a bracket
  } kind = End;
  StringView text;
  spreadsheet::Reference reference;
};
FormulaPiece next_piece_of(StringView formula, uint64_t* at);

// --- The tree
enum class NodeKind : uint8_t { Number, Text, Boolean, Error, Missing, Reference, Name, Unary, Binary, Percent, Group, Function, Array };

struct FormulaNode {
  NodeKind kind = NodeKind::Missing;
  char op = 0;                // Unary: + -   Binary: + - * / ^ & = < > l (<=) g (>=) n (<>) , (union) _ (intersection) : (range of two expressions)
  ErrorKind error = ErrorKind::None;
  uint32_t count = 0;         // Function: its arguments. Array: its columns
  double number = 0;          // Number, Boolean
  StringView text;            // Text (as written, with its quotes), Name, Function
  spreadsheet::Reference reference;
  uint32_t child = 0, next = 0;   // indexes into the tree's nodes (0: none)
};

class FormulaTree {
 public:
  static constexpr uint32_t kMaxDepth = 48;
  static constexpr uint32_t kMaxNodes = 16384;
  explicit FormulaTree(allocators::IAllocator& allocator) : nodes_(allocator) {}
  // Reads a formula (without the '=' or braces around it). False if it is not one Excel could read, refers to something Foreign, is nested too
  // deeply, or memory ran out. The views point into `formula`.
  [[nodiscard]] bool parse(StringView formula);
  const FormulaNode& root() const { return nodes_[root_]; }
  uint32_t root_index() const { return root_; }
  // Did parse() fail for lack of memory rather than for what the formula is?
  bool out_of_memory() const { return out_of_memory_; }
  const FormulaNode& node(uint32_t index) const { return nodes_[index]; }
  // The nodes are 1 .. node_count() - 1, every one after its children and these in their order: going through them once gives the formula in
  // postfix order, and going backwards meets every node before its children. (A long sum is as deep as it is long: nothing here recurses.)
  uint32_t node_count() const { return static_cast<uint32_t>(nodes_.count()); }

 private:
  uint32_t add(const FormulaNode& node);
  void advance();
  bool symbol(const char* text);
  uint32_t comparison(uint32_t depth);
  uint32_t binary(uint32_t level, uint32_t depth);
  uint32_t unary(uint32_t depth);
  uint32_t postfix(uint32_t depth);
  uint32_t ranges(uint32_t depth);
  uint32_t primary(uint32_t depth);
  uint32_t array();

  List<FormulaNode> nodes_;
  StringView source_;
  uint64_t at_ = 0;
  FormulaPiece piece_;
  bool space_before_ = false;
  uint32_t root_ = 0;
  bool out_of_memory_ = false;
};

// The formula inside "=..." or "{=...}". False if the typed text is no formula.
bool formula_of(StringView typed, StringView* formula, bool* array);
// Can the typed formula be written into a file other programs read (see FormulaTree::parse)?
bool is_portable_formula(allocators::IAllocator& allocator, StringView formula);
// The number format that suits what the typed formula gives: one for dates or times when its outermost function gives those, else "".
StringView format_of_result(allocators::IAllocator& allocator, StringView typed);

// --- Functions
struct FunctionInfo {
  const char* name;
  uint16_t id;        // in Excel's binary files (kNoFunctionId: it has none)
  uint8_t least, most;
  char result;        // the class of its value: V, R (reference), A (array)
  const char* classes;   // of its arguments: V, R, A; the last one goes for the rest
};
inline constexpr uint16_t kNoFunctionId = 0xFFFF;
inline constexpr uint16_t kFirstAddInFunctionId = 384;   // from here to kLastAddIn: the Analysis ToolPak's, which .xls files name instead
inline constexpr uint16_t kLastAddInFunctionId = 476;
const FunctionInfo* find_function(StringView name);
const FunctionInfo* find_function(uint32_t id);
// Is it one that Office files write as "_xlfn.NAME" (a function newer than Excel 2007)? *worksheet: as "_xlfn._xlws.NAME".
bool is_future_function(StringView name, bool* worksheet = nullptr);

// --- Other notations. All append to *out and give false only when memory ran out; `formula` is without its '='.
// For Office XML: the future functions with their prefix, and back.
[[nodiscard]] bool append_with_prefixes(String* out, StringView formula);
[[nodiscard]] bool append_without_prefixes(String* out, StringView formula);
StringView without_prefix(StringView name);   // of one function
// R1C1 references, relative to the cell the formula is in.
[[nodiscard]] bool append_r1c1(String* out, StringView formula, uint32_t column, uint32_t row);
[[nodiscard]] bool append_from_r1c1(String* out, StringView formula, uint32_t column, uint32_t row);
// OpenFormula: "[.A1:.B3]", ';' between arguments.
[[nodiscard]] bool append_open_formula(String* out, StringView formula);
[[nodiscard]] bool append_from_open_formula(String* out, StringView formula);
// Puts other sheets' names, or the meaning of defined names, into a formula.
class IFormulaNames {
 public:
  // True if the name is known; then the replacement (a formula of its own, or a sheet's name as written) was appended to *out.
  virtual bool replace_name(StringView name, String* out, bool* failed) = 0;
  virtual bool replace_sheet(StringView sheet, String* out, bool* failed) = 0;

 protected:
  ~IFormulaNames() = default;
};
[[nodiscard]] bool append_renamed(String* out, StringView formula, IFormulaNames& names, bool* changed);

// --- From tokens back to text: a stack of operands, each with how tightly its outermost operator binds, so that brackets stand only where needed.
class FormulaPrinter {
 public:
  static constexpr uint64_t kMaxText = 1 << 16;
  explicit FormulaPrinter(allocators::IAllocator& allocator) : allocator_(allocator), stack_(allocator) {}
  [[nodiscard]] bool operand(StringView text, uint8_t binding = 10);
  [[nodiscard]] bool number(double value);
  [[nodiscard]] bool text(StringView value);      // puts it in quotes
  [[nodiscard]] bool reference(const Reference& reference);
  [[nodiscard]] bool unary(char op);
  [[nodiscard]] bool percent();
  [[nodiscard]] bool binary(StringView op, uint8_t binding);
  [[nodiscard]] bool group();
  [[nodiscard]] bool function(StringView name, uint32_t arguments);   // takes its arguments off the stack
  // The same with the function's name as the operand below them.
  [[nodiscard]] bool call(uint32_t arguments);
  uint64_t count() const { return stack_.count(); }
  // The last operand, and taking it off.
  StringView top() const { return stack_.count() ? stack_[stack_.count() - 1].text.view() : StringView(); }
  void drop() { (void)stack_.remove_at(stack_.count() - 1); }
  // The formula, when exactly one operand is left.
  [[nodiscard]] bool finish(String* out) const;

 private:
  struct Operand {
    explicit Operand(allocators::IAllocator& allocator) : text(allocator) {}
    String text;
    uint8_t binding = 10;
  };
  allocators::IAllocator& allocator_;
  List<Operand> stack_;
};
// How tightly a binary operator binds (for FormulaPrinter::binary): comparisons 1, & 2, + - 3, * / 4, ^ 5.
uint8_t binding_of(StringView op);

}  // namespace spreadsheet
