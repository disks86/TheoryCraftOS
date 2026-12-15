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

// Finds out what the names in a statement mean: columns, tables, functions, common table expressions; and what each expression's affinity and collation are.
#pragma once
#include "Database/Sqlite/Plan.hpp"

namespace database::sqlite {

// --- The rules of SQLite for what an expression is compared as.
Affinity expression_affinity(const Expr* e);
Collation expression_collation(const Expr* e, bool* found = nullptr);
// How two expressions are compared: the affinity that is applied to both sides, and the collation.
Affinity comparison_affinity(const Expr* a, const Expr* b);
Affinity comparison_affinity(Affinity a, Affinity b);
Collation comparison_collation(const Expr* a, const Expr* b);
// How many values an expression gives.
uint32_t expression_width(const Expr* e);
// Whether two (resolved) expressions are the same. `cursor_a`/`cursor_b`: cursors that count as equal (an index's own table and the one in the query).
bool same_expression(const Expr* a, const Expr* b, int32_t cursor_a = -1, int32_t cursor_b = -1);
// A copy of an expression (or a SELECT) that is not resolved yet.
Expr* copy_expression(Arena& arena, const Expr* e);
// Visits all expressions of a SELECT, those of its subqueries and FROM too. `visit` as in walk().
template <class Visit>
void walk_select(Select* s, Visit&& visit);

// The cursor that stands for the row itself in the expressions of a schema (CHECK, generated columns, indexes).
constexpr int32_t kSelfCursor = -2;
// The first item of the FROM that an expression belongs to (the table that an UPDATE or a DELETE is about), before that one has its cursor.
constexpr int32_t kFirstItemCursor = -3;
enum class SelfUse : uint8_t { Constraint, Index, PartialIndex, Check, Generated, Default };
[[nodiscard]] bool resolve_schema_expression(const SchemaContext& context, Table* table, Expr* e, SelfUse use, StringView name);

// Common table expressions that can be seen somewhere.
struct CommonInstance {
  CommonTable* table = nullptr;
  bool busy = false;             // being resolved: a reference to it is to itself
  Select* select = nullptr;      // resolved, and usable by everybody
  Select* running = nullptr;     // ... the whole SELECT that is busy
  Select* leftmost = nullptr;    // set once the recursive parts are being resolved
};
struct WithScope {
  WithScope* outer = nullptr;
  Vec<CommonInstance*> tables;
};

enum class Misuse : uint8_t { Function, Where, GroupBy };
struct Scope {
  Scope* outer = nullptr;
  WithScope* with = nullptr;
  Vec<SourceItem*> items;
  Select* select = nullptr;      // whose names these are
  const Vec<ResultColumn>* aliases = nullptr;   // columns of the result that can be named
  bool aggregates = false, windows = false;     // allowed here
  Misuse misuse = Misuse::Function;   // what to say about an aggregate where none may be
  uint32_t depth = 0;
  // Expressions of the schema:
  Table* self = nullptr;
  SelfUse use = SelfUse::Check;
  bool schema = false, loading = false;
};

// Notes where in the SQL a table or one of its columns is named (for ALTER TABLE ... RENAME).
struct NameWatch {
  const Table* table = nullptr;
  int32_t column = -1;
  bool whole_table = false;      // the table itself, and not the column
  bool quoted = false;           // neither, but what is in "quotes" and is a text
  Vec<StringView> found;         // parts of the SQL that was parsed
};

class Resolver {
 public:
  // `home`: the database where names without one are looked for (the body of a view or trigger), or -1.
  Resolver(Engine& engine, Arena& arena, Fault& fault, Program& program, int32_t home = -1) : engine_(engine), arena_(arena), fault_(fault), program_(program), home_(home) {}

  [[nodiscard]] bool resolve(Expr* e, Scope& scope);
  // The same for an expression that has to be one value.
  [[nodiscard]] bool resolve_scalar(Expr* e, Scope& scope) { return resolve(e, scope) && scalar(e); }
  [[nodiscard]] bool resolve_select(Select* s, Scope* outer, WithScope* with, CommonInstance* common = nullptr);
  [[nodiscard]] bool resolve_with(With* with, WithScope* outer, WithScope* out);
  // What a FROM item is. `outer`: the scope for subqueries.
  [[nodiscard]] bool resolve_item(SourceItem* item, Scope* outer, WithScope* with, Scope* before);
  // FROM with its joins; scope->items receives the items.
  [[nodiscard]] bool resolve_from(Vec<SourceItem*>& from, Scope* scope, Scope* outer, WithScope* with);
  // * and table.* are replaced by the columns.
  [[nodiscard]] bool expand_result(Vec<ResultColumn>* result, Scope& scope, bool group);
  // Gives the columns of a subquery their names: those of `names`, or made from the expressions.
  [[nodiscard]] bool name_shape(Select* s, const Vec<Name>* names);
  // What the columns of the result are called, and their affinities.
  [[nodiscard]] bool name_results(Select* s);
  // The table of a name, which must exist.
  [[nodiscard]] bool find_table(const Name& schema, const Name& name, Table** out);
  int32_t new_cursor(SourceItem* item);
  Program& program() { return program_; }
  Arena& arena() { return arena_; }
  bool scalar(const Expr* e);
  uint32_t home_database() const { return static_cast<uint32_t>(home_); }
  // Whether the statement reads `table` somewhere.
  bool reads(const Table* table) const;
  void watch(NameWatch* watch) { watch_ = watch; }

 private:
  bool resolve_name(Expr* e, Scope& scope);
  bool resolve_function(Expr* e, Scope& scope);
  bool resolve_core(Select* s, Scope* outer, WithScope* with, bool compound);
  bool resolve_order(Select* s, Scope& scope);
  bool resolve_compound_order(Select* last, const Vec<Select*>& parts);
  bool resolve_window(WindowSpec* w, Scope& scope, const char* function);
  bool match_result_number(const Expr* e, uint32_t columns, const char* clause, uint32_t number, int32_t* out);
  bool capture(Select* s);
  bool resolve_common(CommonInstance* instance, WithScope* scope, Scope* outer, SourceItem* item);
  bool resolve_view(const Table* view, SourceItem* item);
  bool resolve_builtin(SourceItem* item, bool* found);
  bool add_using(const Vec<SourceItem*>& from, uint32_t at, Scope* scope);
  // Looks for a column in one scope: *matches says how many fit, and `e` becomes it when there is one.
  bool look_up(Scope& scope, Expr* e, uint32_t* matches);
  int32_t find_in_item(const SourceItem* item, StringView table, StringView column, uint32_t* matches) const;
  bool set_column(Expr* e, SourceItem* item, int32_t column);
  bool note_table(const Table* table);

  Engine& engine_;
  Arena& arena_;
  Fault& fault_;
  Program& program_;
  int32_t home_;
  uint64_t touched_ = 0;         // scopes (by depth) that names were found in
  const Resolver* outer_view_ = nullptr;   // when this is about the body of a view: who reads that one
  const Table* view_ = nullptr;
  Vec<const Table*> tables_;     // all that were named
  NameWatch* watch_ = nullptr;
  bool saw_table(const Name& name, const Table* table) {
    return !watch_ || !watch_->whole_table || table != watch_->table || name.token.empty() || watch_->found.push(arena_, name.token);
  }
  friend bool resolve_schema_expression(const SchemaContext&, Table*, Expr*, SelfUse, StringView);
};

template <class Visit>
void walk_deep(Expr* e, Visit&& visit) {
  walk(e, [&](Expr* x) {
    if (!visit(x)) return false;
    if (x->select) walk_select(x->select, visit);
    return true;
  });
}

template <class Visit>
void walk_select(Select* s, Visit&& visit) {
  for (; s; s = s->prior) {
    for (ResultColumn& c : s->result) walk_deep(c.expr, visit);
    for (Vec<Expr*>& row : s->rows)
      for (Expr* e : row) walk_deep(e, visit);
    for (SourceItem* item : s->from) {
      for (Expr* e : item->arguments) walk_deep(e, visit);
      walk_deep(item->on, visit);
      if (item->select) walk_select(item->select, visit);
    }
    walk_deep(s->where, visit);
    for (Expr* e : s->group_by) walk_deep(e, visit);
    walk_deep(s->having, visit);
    for (OrderTerm& t : s->order_by) walk_deep(t.expr, visit);
    walk_deep(s->limit, visit);
    walk_deep(s->offset, visit);
    if (s->plan) {
      for (Expr* e : s->plan->group_columns) walk_deep(e, visit);
      for (Expr* e : s->plan->window_columns) walk_deep(e, visit);
      for (Expr* e : s->plan->aggregates) walk_deep(e, visit);
      for (Expr* e : s->plan->windows) walk_deep(e, visit);
      for (OrderKey& k : s->plan->order)
        if (k.result < 0) walk_deep(k.expr, visit);
    }
  }
}

}  // namespace database::sqlite
