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

// What the parser makes of a statement. All of it lives in an Arena. The resolver fills in what names mean (the fields marked so), and the planner how a SELECT is
// carried out.
#pragma once
#include "Database/Sqlite/Common.hpp"
#include "Database/Sqlite/Value.hpp"

namespace database::sqlite {

struct Select;
struct Expr;
struct Table;
struct Index;
struct Trigger;
struct SelectPlan;
struct FunctionInfo;

// A name: what it says, and where it stands in the SQL (with its quotes), so that it can be replaced there.
struct Name {
  StringView text;
  StringView token;
  bool empty() const { return text.empty() && token.empty(); }
};

enum class Conflict : uint8_t { Default, Rollback, Abort, Fail, Ignore, Replace };

enum class Op : uint8_t {
  Null, Integer, Real, String, Blob, Variable,
  Name,       // not resolved yet: [[schema.]table.]name
  Column,     // column `column` (-1: the rowid) of the row that cursor `cursor` is at
  Not, Negate, Plus, BitNot, IsNull, NotNull, IsTrue /* IS [NOT] TRUE/FALSE: `integer` has the bits */,
  And, Or,
  Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual, Is, IsNot,
  Add, Subtract, Multiply, Divide, Remainder, BitAnd, BitOr, ShiftLeft, ShiftRight, Concat,
  Between,    // left BETWEEN list[0] AND list[1]
  In,         // left IN (list) or IN (select)
  Case,       // CASE left WHEN list[0] THEN list[1] ... ELSE right
  Cast, Collate, Function, Exists, Subquery, Vector /* (a, b, c) */, Raise,
  Aggregate,  // the result of aggregate number `slot`
  Window,     // the result of window function number `slot`
  Field,      // column `column` of the row that the subquery `left` gives
  Shared,     // the value of `left`, which stands elsewhere too (an alias, a part of GROUP BY)
};

struct OrderTerm {
  Expr* expr = nullptr;
  bool descending = false;
  uint8_t nulls = 0;             // 0: as usual (first when ascending), 1: FIRST, 2: LAST
  bool nulls_first() const { return nulls ? nulls == 1 : !descending; }
};

enum class FrameType : uint8_t { Rows, Range, Groups };
enum class FrameBound : uint8_t { UnboundedPreceding, Preceding, CurrentRow, Following, UnboundedFollowing };
enum class FrameExclude : uint8_t { NoOthers, CurrentRow, Group, Ties };
struct WindowSpec {
  Name name;                     // of a definition in WINDOW, or the one that OVER refers to
  Name base;                     // OVER (base ...)
  bool reference = false;        // OVER name
  Vec<Expr*> partition;
  Vec<OrderTerm> order;
  bool has_frame = false;
  FrameType type = FrameType::Range;
  FrameBound start = FrameBound::UnboundedPreceding, end = FrameBound::CurrentRow;
  Expr* start_offset = nullptr;
  Expr* end_offset = nullptr;
  FrameExclude exclude = FrameExclude::NoOthers;
};

struct Expr {
  Op op = Op::Null;
  bool quoted = false;           // a Name in "..."
  bool negated = false;          // NOT IN, NOT BETWEEN (a NOT EXISTS is a Not around it)
  bool distinct = false;         // count(DISTINCT x)
  bool star = false;             // count(*)
  bool parenthesized = false;
  bool computed = false;         // a Column that holds what an aggregate or window function gave
  Affinity affinity = Affinity::None;   // of a Column, a Cast
  Collation collation = Collation::Binary;
  bool has_collation = false;    // (a column's, or COLLATE)
  Conflict raise = Conflict::Default;
  uint32_t height = 1;
  int32_t cursor = -1, column = -1;
  uint32_t slot = 0;             // of an Aggregate or Window; the number of a Variable; a subquery's place in the running statement
  int64_t integer = 0;
  double real = 0;
  Name name;                     // of a column, a function, a collation, the type of a Cast
  Name table, schema;
  StringView text;               // of a String or Blob
  StringView span;               // the SQL it was made from
  Expr* left = nullptr;
  Expr* right = nullptr;
  Vec<Expr*> list;
  Select* select = nullptr;
  Vec<OrderTerm> order;          // group_concat(x ORDER BY y)
  Expr* filter = nullptr;
  WindowSpec* window = nullptr;
  const FunctionInfo* function = nullptr;
  const Table* of_table = nullptr;   // (resolved) of a Column, where it is one of a table in the schema
};

struct ResultColumn {
  Expr* expr = nullptr;
  Name alias;
  StringView span;
  bool star = false;             // * or table.*
  Name star_table;
  StringView name;               // (resolved) what the column is called
  StringView origin;             // ... the table it comes from (in joins in parentheses, whose tables can still be named)
  bool only_qualified = false;   // ... and only table.column finds it, since USING has made it the same as another one
  StringView declared;           // the type that the column behind it was declared with, or ""
  Affinity affinity = Affinity::None;   // of the column, when the SELECT is used as a table
  Collation collation = Collation::Binary;
  Expr* unresolved = nullptr;    // a copy, for those that refer to the column by its alias
};

enum JoinFlags : uint8_t { kJoinInner = 0, kJoinCross = 1, kJoinLeft = 2, kJoinRight = 4, kJoinNatural = 8 };

// One thing in a FROM clause.
struct SourceItem {
  Name schema, name, alias;
  uint8_t join = kJoinInner;     // how it is joined with what is to its left
  Select* select = nullptr;      // a subquery
  bool has_arguments = false;    // a table-valued function
  Vec<Expr*> arguments;
  Expr* on = nullptr;
  Vec<Name> using_columns;
  Name indexed_by;
  bool not_indexed = false;
  bool only_qualified = false;   // new, old, excluded: their columns are found only with that name in front
  bool is_group = false;         // the subquery stands for joins in parentheses: names look through it
  // (resolved)
  const Table* table = nullptr;
  int32_t cursor = -1;
  Select* shape = nullptr;       // whose result says what the columns are (the first part of `select`)
  Select* recursion = nullptr;   // the CTE whose recursive part this is in: the item stands for the rows found last
  uint64_t used = 0;             // the columns that are looked at (bit 63: one behind the 63rd)
  StringView exposed_name() const { return alias.empty() ? name.text : alias.text; }
};

struct CommonTable {
  Name name;
  Vec<Name> columns;
  StringView body;               // the SELECT, as text: it is parsed again for every use
  uint32_t first_variable = 0;   // the number of "?" in front of it
  uint8_t materialized = 0;      // 1: MATERIALIZED, 2: NOT MATERIALIZED
};
struct With {
  bool recursive = false;
  Vec<CommonTable*> tables;
};

enum class Compound : uint8_t { None, Union, UnionAll, Intersect, Except };

struct Select {
  Compound compound = Compound::None;   // how it goes together with `prior`
  Select* prior = nullptr;       // the part to its left; ORDER BY, LIMIT and WITH are with the last one
  With* with = nullptr;
  bool distinct = false;
  bool values = false;           // VALUES (...), (...)
  bool changing = false;         // finds the rows for UPDATE or DELETE
  bool group = false;            // made for joins in parentheses
  Vec<Vec<Expr*>> rows;          // ... its rows, when there are several
  Vec<ResultColumn> result;
  Vec<SourceItem*> from;
  Expr* where = nullptr;
  Vec<Expr*> group_by;
  Expr* having = nullptr;
  Vec<WindowSpec*> windows;
  Vec<OrderTerm> order_by;
  Expr* limit = nullptr;
  Expr* offset = nullptr;
  SelectPlan* plan = nullptr;    // (resolved)
};

// --- Statements

struct IndexedColumn {
  Expr* expr = nullptr;          // a Name for a plain column
  bool descending = false;
  StringView span;
};

struct ForeignKeyDef {
  Vec<Name> columns;
  Name parent;
  Vec<Name> parent_columns;
  enum class Action : uint8_t { NoAction, SetNull, SetDefault, Cascade, Restrict };
  Action on_delete = Action::NoAction, on_update = Action::NoAction;
  bool deferred = false;
};

struct CheckDef {
  Name name;
  StringView text;               // the expression
  Expr* expr = nullptr;
};

struct KeyDef {                  // PRIMARY KEY (...) or UNIQUE (...)
  bool primary = false;
  Vec<IndexedColumn> columns;
  Conflict on_conflict = Conflict::Default;
};

struct ColumnDef {
  Name name;
  StringView type;               // "" when none is given
  StringView span;               // the whole definition
  bool not_null = false;
  Conflict not_null_conflict = Conflict::Default;
  bool primary_key = false, primary_descending = false, autoincrement = false;
  Conflict primary_conflict = Conflict::Default;
  bool unique = false;
  StringView default_text;       // the expression; "" when there is none
  Expr* default_expr = nullptr;
  bool default_parenthesized = false;
  Name collation;
  StringView generated_text;
  Expr* generated = nullptr;
  bool stored = false;
};

struct TableDef {
  Vec<ColumnDef> columns;
  Vec<KeyDef> keys;              // in the order they are written, those of columns too
  Vec<CheckDef> checks;
  Vec<ForeignKeyDef> foreign_keys;
  bool autoincrement = false, without_rowid = false, strict = false;
};

struct Assignment {
  Vec<Name> columns;             // several for (a, b) = (...)
  Expr* value = nullptr;
};
struct Upsert {
  Vec<IndexedColumn> target;     // empty: any conflict
  Expr* target_where = nullptr;
  bool nothing = false;
  Vec<Assignment> set;
  Expr* where = nullptr;
  const Index* index = nullptr;  // (resolved)
  bool rowid = false;
};

enum class StatementKind : uint8_t {
  Select, Insert, Update, Delete, CreateTable, CreateIndex, CreateView, CreateTrigger, CreateVirtual, DropTable, DropIndex, DropView, DropTrigger,
  RenameTable, AddColumn, RenameColumn, DropColumn, Begin, Commit, Rollback, Savepoint, Release, Pragma, Attach, Detach, Vacuum, Reindex, Analyze, Explain,
};

enum class TriggerTime : uint8_t { Before, After, InsteadOf };
enum class TriggerEvent : uint8_t { Insert, Update, Delete };

struct Statement {
  StatementKind kind = StatementKind::Select;
  StringView span;               // its text, without the ';'
  With* with = nullptr;
  Select* select = nullptr;      // a SELECT, the rows of an INSERT, the AS of CREATE TABLE and CREATE VIEW
  // INSERT, UPDATE, DELETE
  SourceItem* target = nullptr;
  Conflict on_conflict = Conflict::Default;
  Vec<Name> columns;             // of an INSERT or a CREATE VIEW
  bool has_columns = false;
  bool default_values = false;
  Vec<Upsert*> upserts;
  Vec<Assignment> set;
  Vec<SourceItem*> from;         // UPDATE ... FROM
  Expr* where = nullptr;
  Vec<OrderTerm> order_by;
  Expr* limit = nullptr;
  Expr* offset = nullptr;
  bool has_returning = false;
  Vec<ResultColumn> returning;
  // CREATE and DROP
  bool temp = false, if_exists = false /* or IF NOT EXISTS */, unique = false;
  Name schema, name, table;      // `table`: what an index or a trigger is on
  Name module;                   // of a virtual table
  TableDef* definition = nullptr;
  Vec<IndexedColumn> indexed;
  Expr* index_where = nullptr;
  StringView index_where_text;
  StringView body;               // CREATE from the name on (what is kept in the schema: "CREATE TABLE " + body)
  TriggerTime time = TriggerTime::Before;
  TriggerEvent event = TriggerEvent::Insert;
  Vec<Name> update_of;
  Expr* when = nullptr;
  Vec<Statement*> steps;
  // ALTER TABLE
  Name new_name;
  ColumnDef* column = nullptr;
  Vec<CheckDef> column_checks;
  Vec<ForeignKeyDef> column_keys;
  // Transactions, PRAGMA, ATTACH, ...
  uint8_t begin_mode = 0;        // 0 deferred, 1 immediate, 2 exclusive
  Expr* value = nullptr;         // the file of ATTACH
  Expr* value_as = nullptr;      // its name
  StringView argument;           // of a PRAGMA
  bool has_argument = false;
};

// Makes nodes that are not in any SQL.
inline Expr* make_expr(Arena& arena, Op op, Expr* left = nullptr, Expr* right = nullptr) {
  Expr* e = arena.make<Expr>();
  if (!e) [[unlikely]] return nullptr;
  e->op = op;
  e->left = left;
  e->right = right;
  const uint32_t a = left ? left->height : 0, b = right ? right->height : 0;
  e->height = 1 + (a > b ? a : b);
  return e;
}

// Goes through a tree of expressions without stepping into subqueries: visit(Expr*) returns whether to look below that one. Trees are at most kMaxExprDepth deep.
constexpr uint32_t kMaxExprDepth = 1000;
template <class Visit>
void walk(Expr* e, Visit&& visit) {
  if (!e || !visit(e)) return;
  walk(e->left, visit);
  walk(e->right, visit);
  for (Expr* x : e->list) walk(x, visit);
  for (OrderTerm& term : e->order) walk(term.expr, visit);
  walk(e->filter, visit);
  if (e->window) {
    for (Expr* x : e->window->partition) walk(x, visit);
    for (OrderTerm& term : e->window->order) walk(term.expr, visit);
    walk(e->window->start_offset, visit);
    walk(e->window->end_offset, visit);
  }
}

}  // namespace database::sqlite
