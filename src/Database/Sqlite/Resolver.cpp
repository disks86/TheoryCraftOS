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

#include "Database/Sqlite/Resolver.hpp"
#include "Database/Sqlite/Engine.hpp"
#include "Database/Sqlite/Parser.hpp"

namespace database::sqlite {

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The rules for comparing

Affinity expression_affinity(const Expr* e) {
  for (;;) {
    switch (e->op) {
      case Op::Collate: e = e->left; continue;
      case Op::Shared:
        if (e->affinity != Affinity::None) return e->affinity;
        return Affinity::None;
      case Op::Column: case Op::Cast: case Op::Function: return e->affinity;
      case Op::Subquery: e = e->select->result[0].expr; continue;
      case Op::Vector: e = e->list[0]; continue;
      default: return Affinity::None;
    }
  }
}

Collation expression_collation(const Expr* e, bool* found) {
  bool ignored;
  if (!found) found = &ignored;
  *found = false;
  while (e) {
    switch (e->op) {
      case Op::Column:
        if (e->computed) return *found = e->has_collation, e->collation;
        *found = e->column != kRowid && !(e->of_table && !e->of_table->view && e->column == e->of_table->rowid_column);
        return e->collation;
      case Op::Collate: case Op::Shared:
        *found = true;
        return e->collation;
      case Op::Cast: case Op::Plus: e = e->left; continue;
      case Op::Vector: e = e->list[0]; continue;
      default: break;
    }
    if (!e->has_collation) return Collation::Binary;
    // A COLLATE further down counts for the whole expression.
    const Expr* next = nullptr;
    if (e->left && e->left->has_collation) next = e->left;
    for (const Expr* x : e->list)
      if (!next && x->has_collation) next = x;
    if (!next && e->right && e->right->has_collation) next = e->right;
    e = next;
  }
  return Collation::Binary;
}

Affinity comparison_affinity(Affinity a, Affinity b) {
  if (a != Affinity::None && b != Affinity::None) return is_numeric(a) || is_numeric(b) ? Affinity::Numeric : Affinity::Blob;
  const Affinity one = a == Affinity::None ? b : a;
  return is_numeric(one) ? Affinity::Numeric : one;
}
Affinity comparison_affinity(const Expr* a, const Expr* b) { return comparison_affinity(expression_affinity(a), expression_affinity(b)); }

Collation comparison_collation(const Expr* a, const Expr* b) {
  if (a->has_collation) return expression_collation(a);
  if (b->has_collation) return expression_collation(b);
  bool found;
  const Collation left = expression_collation(a, &found);
  return found ? left : expression_collation(b);
}

uint32_t expression_width(const Expr* e) {
  while (e->op == Op::Shared || e->op == Op::Collate) e = e->left;
  if (e->op == Op::Vector) return e->list.count();
  if (e->op == Op::Subquery) return e->select->result.count();
  return 1;
}

bool same_expression(const Expr* a, const Expr* b, int32_t cursor_a, int32_t cursor_b) {
  while (a && a->op == Op::Shared) a = a->left;
  while (b && b->op == Op::Shared) b = b->left;
  if (!a || !b) return a == b;
  if (a->op != b->op || a->negated != b->negated || a->distinct != b->distinct || a->star != b->star || a->list.count() != b->list.count()) return false;
  if (a->select || b->select || a->window || b->window) return a == b;
  switch (a->op) {
    case Op::Integer: case Op::IsTrue:
      if (a->integer != b->integer) return false;
      break;
    case Op::Real:
      if (a->real != b->real) return false;
      break;
    case Op::String: case Op::Blob: return a->text.equals(b->text);
    case Op::Variable: return a->slot == b->slot;
    case Op::Column: {
      const int32_t x = a->cursor == cursor_a ? cursor_b : a->cursor;
      return x == b->cursor && a->column == b->column;
    }
    case Op::Name: return same_name(a->name.text, b->name.text) && same_name(a->table.text, b->table.text) && same_name(a->schema.text, b->schema.text);
    case Op::Cast:
      if (a->affinity != b->affinity) return false;
      break;
    case Op::Collate:
      if (a->collation != b->collation || !same_name(a->name.text, b->name.text)) return false;
      break;
    case Op::Function:
      if (a->function != b->function || !same_name(a->name.text, b->name.text) || a->order.count() != b->order.count()) return false;
      if (!same_expression(a->filter, b->filter, cursor_a, cursor_b)) return false;
      for (uint32_t i = 0; i < a->order.count(); ++i)
        if (a->order[i].descending != b->order[i].descending || !same_expression(a->order[i].expr, b->order[i].expr, cursor_a, cursor_b)) return false;
      break;
    case Op::Raise: return false;
    default: break;
  }
  if (!same_expression(a->left, b->left, cursor_a, cursor_b) || !same_expression(a->right, b->right, cursor_a, cursor_b)) return false;
  for (uint32_t i = 0; i < a->list.count(); ++i)
    if (!same_expression(a->list[i], b->list[i], cursor_a, cursor_b)) return false;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Copies

namespace {

// (an Arena that has no memory left gives nullptr, which the caller passes on)
struct Copier {
  Arena& arena;
  bool ok = true;

  Expr* expr(const Expr* e) {
    if (!e || !ok) return nullptr;
    Expr* c = arena.make<Expr>(*e);
    if (!c) [[unlikely]] {
      ok = false;
      return nullptr;
    }
    c->left = expr(e->left);
    c->right = expr(e->right);
    c->list = list(e->list);
    c->filter = expr(e->filter);
    c->order = terms(e->order);
    c->select = select(e->select);
    c->window = window(e->window);
    return c;
  }
  Vec<Expr*> list(const Vec<Expr*>& from) {
    Vec<Expr*> out;
    for (const Expr* e : from) ok = ok && out.push(arena, expr(e));
    return out;
  }
  Vec<OrderTerm> terms(const Vec<OrderTerm>& from) {
    Vec<OrderTerm> out;
    for (OrderTerm t : from) {
      t.expr = expr(t.expr);
      ok = ok && out.push(arena, t);
    }
    return out;
  }
  WindowSpec* window(const WindowSpec* w) {
    if (!w || !ok) return nullptr;
    WindowSpec* c = arena.make<WindowSpec>(*w);
    if (!c) [[unlikely]] {
      ok = false;
      return nullptr;
    }
    c->partition = list(w->partition);
    c->order = terms(w->order);
    c->start_offset = expr(w->start_offset);
    c->end_offset = expr(w->end_offset);
    return c;
  }
  Select* select(const Select* s) {
    Select* first = nullptr;
    Select** link = &first;
    for (; s && ok; s = s->prior) {   // (a compound is a long chain)
      Select* c = arena.make<Select>(*s);
      if (!c) [[unlikely]] {
        ok = false;
        return nullptr;
      }
      *link = c;
      link = &c->prior;
      c->result = Vec<ResultColumn>();
      for (ResultColumn r : s->result) {
        r.expr = expr(r.expr);
        ok = ok && c->result.push(arena, r);
      }
      c->rows = Vec<Vec<Expr*>>();
      for (const Vec<Expr*>& row : s->rows) ok = ok && c->rows.push(arena, list(row));
      if (c->rows.count())
        for (uint32_t i = 0; ok && i < c->result.count(); ++i) c->result[i].expr = c->rows[0][i];
      c->from = Vec<SourceItem*>();
      for (const SourceItem* item : s->from) {
        SourceItem* i = arena.make<SourceItem>(*item);
        if (!i) [[unlikely]] {
          ok = false;
          return nullptr;
        }
        i->select = select(item->select);
        i->arguments = list(item->arguments);
        i->on = expr(item->on);
        ok = ok && c->from.push(arena, i);
      }
      c->where = expr(s->where);
      c->group_by = list(s->group_by);
      c->having = expr(s->having);
      c->windows = Vec<WindowSpec*>();
      for (const WindowSpec* w : s->windows) ok = ok && c->windows.push(arena, window(w));
      c->order_by = terms(s->order_by);
      c->limit = expr(s->limit);
      c->offset = expr(s->offset);
    }
    return first;
  }
};

bool has_name(const Vec<Name>& names, StringView name) {
  for (const Name& n : names)
    if (same_name(n.text, name)) return true;
  return false;
}

Select* first_part(Select* s) {
  while (s->prior) s = s->prior;
  return s;
}

// What kinds of value an expression can give: 1 numbers, 2 text, 4 blobs.
uint32_t value_kinds(const Expr* e) {
  for (;;) {
    switch (e->op) {
      case Op::Collate: case Op::Plus: case Op::Shared: e = e->left; continue;
      case Op::Null: return 0;
      case Op::String: return 2;
      case Op::Blob: return 4;
      case Op::Concat: return 6;
      case Op::Variable: case Op::Function: return 7;
      case Op::Column: case Op::Cast: case Op::Subquery: case Op::Vector: {
        const Affinity a = expression_affinity(e);
        return is_numeric(a) ? 5 : a == Affinity::Text ? 6 : 7;
      }
      case Op::Case: {
        uint32_t kinds = e->right ? value_kinds(e->right) : 0;
        for (uint32_t i = 1; i < e->list.count(); i += 2) kinds |= value_kinds(e->list[i]);
        return kinds;
      }
      default: return 1;
    }
  }
}

// "1st", "2nd"
void append_ordinal(String* out, uint32_t n) {
  const char* suffix = "th";
  if (n % 100 / 10 != 1) suffix = n % 10 == 1 ? "st" : n % 10 == 2 ? "nd" : n % 10 == 3 ? "rd" : "th";
  (void)(out->append_uint(n) && out->append(suffix));
}

Expr* strip_collate(Expr* e) {
  while (e->op == Op::Collate) e = e->left;
  return e;
}

}  // namespace

Expr* copy_expression(Arena& arena, const Expr* e) {
  Copier copier{arena};
  Expr* c = copier.expr(e);
  return copier.ok ? c : nullptr;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Names

int32_t Resolver::new_cursor(SourceItem* item) {
  if (!program_.items.push(arena_, item)) [[unlikely]] return -1;
  return static_cast<int32_t>(program_.cursors++);
}

bool Resolver::note_table(const Table* table) { return reads(table) || tables_.push(arena_, table); }
bool Resolver::reads(const Table* table) const {
  for (const Table* t : tables_)
    if (t == table) return true;
  return false;
}

bool Resolver::find_table(const Name& schema, const Name& name, Table** out) {
  *out = nullptr;
  if (!schema.empty()) {
    const int32_t db = engine_.find_database(schema.text);
    if (db >= 0 && !engine_.find_table(static_cast<uint32_t>(db), name.text, out)) return false;
    if (!*out) return fault_.set(Code::Error, "no such table: ", schema.text, ".", name.text);
    return saw_table(name, *out);
  }
  if (!engine_.find_table_anywhere(name.text, home_, out)) return false;
  if (*out && !saw_table(name, *out)) [[unlikely]] return false;
  if (!*out) {
    if (home_ >= 0) return fault_.set(Code::Error, "no such table: ", engine_.database(static_cast<uint32_t>(home_)).name.view(), ".", name.text);
    return fault_.set(Code::Error, "no such table: ", name.text);
  }
  return true;
}

// The column of an item with a name: its number, kRowid, or -3 for none. *matches: how many there are (in joins in parentheses there can be several).
int32_t Resolver::find_in_item(const SourceItem* item, StringView table, StringView column, uint32_t* matches) const {
  *matches = 0;
  int32_t found = -3;
  if (item->is_group) {
    for (uint32_t i = 0; i < item->shape->result.count(); ++i) {
      const ResultColumn& r = item->shape->result[i];
      if (table.empty() ? r.only_qualified : !same_name(r.origin, table)) continue;
      if (!same_name(r.name, column)) continue;
      if (++*matches == 1) found = static_cast<int32_t>(i);
    }
    return found;
  }
  if (!table.empty() && !same_name(item->exposed_name(), table)) return -3;
  if (item->shape) {
    for (uint32_t i = 0; i < item->shape->result.count(); ++i)
      if (same_name(item->shape->result[i].name, column)) {
        *matches = 1;
        return static_cast<int32_t>(i);
      }
  } else if (item->table) {
    found = item->table->find_column(column);
    if (found >= 0) {
      *matches = 1;
      return found;
    }
  }
  return -3;
}

bool Resolver::set_column(Expr* e, SourceItem* item, int32_t column) {
  if (watch_ && item->table == watch_->table && !item->only_qualified && watch_->whole_table && !e->table.token.empty() && item->alias.empty()) {
    if (!saw_table(e->table, item->table)) [[unlikely]] return false;
  }
  if (watch_ && !watch_->whole_table && item->table && item->table == watch_->table && column == watch_->column && !e->name.token.empty()) {
    if (!watch_->found.push(arena_, e->name.token)) [[unlikely]] return false;
  }
  e->op = Op::Column;
  e->cursor = item->cursor;
  e->column = column;
  e->of_table = item->table;
  e->height = 1;
  e->left = e->right = nullptr;
  e->has_collation = false;
  if (column == kRowid) {
    e->affinity = item->table && !item->table->view ? Affinity::Integer : Affinity::None;
    e->collation = Collation::Binary;
    return true;
  }
  item->used |= uint64_t{1} << (column < 63 ? column : 63);
  if (item->shape) {
    e->affinity = item->shape->result[column].affinity;
    e->collation = item->shape->result[column].collation;
  } else {
    const Column& c = item->table->columns[column];
    e->affinity = !item->only_qualified ? c.affinity : column == item->table->rowid_column ? Affinity::Integer : Affinity::None;   // (those of new, old and excluded are plain values)
    e->collation = c.collation;
  }
  return true;
}

bool Resolver::look_up(Scope& scope, Expr* e, uint32_t* matches) {
  const StringView table = e->table.text, column = e->name.text;
  *matches = 0;
  if (scope.self) {
    if (!table.empty() && !same_name(table, scope.self->name)) return true;
    int32_t at = scope.self->find_column(column);
    if (at < 0 && is_rowid_name(column) && !scope.self->without_rowid && scope.use != SelfUse::Index && scope.use != SelfUse::Generated && scope.use != SelfUse::Constraint && scope.use != SelfUse::Default)
      at = kRowid;
    else if (at < 0) return true;
    *matches = 1;
    e->op = Op::Column;
    e->cursor = kSelfCursor;
    e->column = at;
    e->of_table = scope.self;
    e->affinity = at < 0 ? Affinity::Integer : scope.self->columns[at].affinity;
    e->collation = at < 0 ? Collation::Binary : scope.self->columns[at].collation;
    return true;
  }
  SourceItem* item = nullptr;
  int32_t at = -3;
  struct Found {
    SourceItem* item;
    int32_t column;
  };
  Vec<Found> full;   // what FULL JOIN ... USING makes one column of
  uint32_t tables = 0;
  SourceItem* only = nullptr;
  for (SourceItem* i : scope.items) {
    if (!e->schema.empty()) {
      if (i->is_group || !i->table) continue;
      const int32_t db = engine_.find_database(e->schema.text);
      if (db < 0 || i->table->database != static_cast<uint32_t>(db)) continue;
    }
    if (i->only_qualified && table.empty()) continue;
    uint32_t n;
    const int32_t c = find_in_item(i, table, column, &n);
    if (table.empty() || i->is_group || same_name(i->exposed_name(), table)) {
      ++tables;
      only = i;
    }
    if (n == 0) continue;
    if (n > 1) {
      *matches = n;
      return true;
    }
    if (*matches > 0) {
      if (!has_name(i->using_columns, column) || !table.empty()) {
        ++*matches;
        continue;
      }
      if (!(i->join & kJoinRight)) continue;            // the value of the one to the left will do
      if (!(i->join & kJoinLeft)) {                     // ... of the one to the right
        full = Vec<Found>();
        *matches = 0;
      } else {
        if (full.empty() && !full.push(arena_, Found{item, at})) [[unlikely]] return false;
        if (!full.push(arena_, Found{i, c})) [[unlikely]] return false;
        continue;
      }
    }
    *matches = 1;
    item = i;
    at = c;
  }
  if (*matches == 0 && tables >= 1 && is_rowid_name(column)) {
    uint32_t with_rowid = 0;
    for (SourceItem* i : scope.items) {
      if (table.empty() ? i->only_qualified : !i->is_group && !same_name(i->exposed_name(), table)) continue;
      if (i->table && i->table->without_rowid) continue;
      if (i->is_group) continue;
      ++with_rowid;
      only = i;
    }
    if (with_rowid) {
      *matches = with_rowid;
      item = only;
      at = kRowid;
    }
  }
  if (*matches != 1) return true;
  if (full.count() > 1) {
    Vec<Expr*> parts;
    for (const Found& f : full) {
      Expr* c = make_expr(arena_, Op::Column);
      if (!c || !set_column(c, f.item, f.column) || !parts.push(arena_, c)) [[unlikely]] return false;
    }
    e->op = Op::Function;
    bool wrong;
    e->function = find_function("coalesce", parts.count(), &wrong);
    e->name.text = "coalesce";
    e->list = parts;
    e->affinity = parts[0]->affinity;
    e->height = 2;
    return true;
  }
  return set_column(e, item, at);
}

bool Resolver::resolve_name(Expr* e, Scope& scope) {
  const Name column = e->name, table = e->table, schema = e->schema;
  for (Scope* s = &scope; s; s = s->outer) {
    uint32_t matches;
    if (!look_up(*s, e, &matches)) [[unlikely]] return false;
    if (matches == 0 && s->aliases && table.empty()) {
      for (const ResultColumn& r : *s->aliases) {
        if (r.alias.empty() || !r.unresolved || !same_name(r.alias.text, column.text)) continue;
        // The alias stands for its expression, which is looked at anew from here.
        Expr* copy = copy_expression(arena_, r.unresolved);
        if (!copy) [[unlikely]] return false;
        Scope inner = *s;
        inner.aliases = nullptr;
        const uint64_t before = touched_;
        if (!resolve(copy, inner)) return false;
        touched_ = before | touched_;
        if (expression_width(copy) != 1) return fault_.set(Code::Error, "row value misused");
        const StringView span = e->span;
        *e = *copy;
        e->span = span;
        matches = 1;
        break;
      }
    }
    if (matches > 1) {
      if (!schema.empty()) return fault_.set(Code::Error, "ambiguous column name: ", schema.text, ".", table.text, ".", column.text);
      if (!table.empty()) return fault_.set(Code::Error, "ambiguous column name: ", table.text, ".", column.text);
      return fault_.set(Code::Error, "ambiguous column name: ", column.text);
    }
    if (matches == 1) {
      touched_ |= uint64_t{1} << (s->depth < 63 ? s->depth : 63);
      for (Scope* between = &scope; between != s; between = between->outer)
        if (between->select) between->select->plan->correlated = true;
      return true;
    }
  }
  if (table.empty()) {
    if (e->quoted) {   // "text" that names nothing is a text
      if (!engine_.quoted_text) return fault_.set(Code::Error, "no such column: \"", column.text, "\" - should this be a string literal in single-quotes?");
      if (watch_ && watch_->quoted && !column.token.empty() && !watch_->found.push(arena_, column.token)) [[unlikely]] return false;
      e->op = Op::String;
      e->text = column.text;
      return true;
    }
    const bool yes = same_name(column.text, "true");
    if (yes || same_name(column.text, "false")) {
      e->op = Op::Integer;
      e->integer = yes;
      e->star = true;   // (written as a word)
      return true;
    }
  }
  if (!schema.empty()) return fault_.set(Code::Error, "no such column: ", schema.text, ".", table.text, ".", column.text);
  if (!table.empty()) return fault_.set(Code::Error, "no such column: ", table.text, ".", column.text);
  return fault_.set(Code::Error, "no such column: ", column.text);
}

bool Resolver::scalar(const Expr* e) {
  const uint32_t width = expression_width(e);
  if (width == 1) return true;
  const Expr* x = e;
  while (x->op == Op::Shared || x->op == Op::Collate) x = x->left;
  if (x->op == Op::Subquery) return fault_.set(Code::Error, "sub-select returns ", width, " columns - expected 1");
  return fault_.set(Code::Error, "row value misused");
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Expressions

namespace {
const char* use_name(SelfUse use) {
  switch (use) {
    case SelfUse::Index: return "index expressions";
    case SelfUse::PartialIndex: return "partial index WHERE clauses";
    case SelfUse::Check: return "CHECK constraints";
    case SelfUse::Generated: return "generated columns";
    default: return "PRIMARY KEY and UNIQUE constraints";
  }
}
}  // namespace

bool Resolver::resolve(Expr* e, Scope& scope) {
  if (!engine_.stack().enough()) [[unlikely]] return fault_.set(Code::Error, "Expression tree is too large (maximum depth 1000)");
  switch (e->op) {
    case Op::Name: return resolve_name(e, scope);
    case Op::Function: return resolve_function(e, scope);
    case Op::Column: {   // resolved already (from a "*", or shared)
      if (e->cursor == kFirstItemCursor) return set_column(e, scope.items[0], e->column);
      if (e->cursor >= 0)
        for (Scope* s = &scope; s; s = s->outer) {
          bool here = false;
          for (const SourceItem* i : s->items) here |= i->cursor == e->cursor;
          if (!here) continue;
          touched_ |= uint64_t{1} << (s->depth < 63 ? s->depth : 63);
          for (Scope* between = &scope; between != s; between = between->outer)
            if (between->select) between->select->plan->correlated = true;
          break;
        }
      return true;
    }
    case Op::Variable:
      if (scope.schema) return fault_.set(Code::Error, "parameters prohibited in ", use_name(scope.use));
      return true;
    case Op::Raise:
      if (!engine_.in_trigger()) return fault_.set(Code::Error, "RAISE() may only be used within a trigger-program");
      return true;
    case Op::Subquery: case Op::Exists:
      if (scope.schema) return fault_.set(Code::Error, "subqueries prohibited in ", use_name(scope.use));
      if (e->select->plan && e->select->plan->resolved) return true;
      return resolve_select(e->select, &scope, scope.with);
    default: break;
  }
  if (e->left && !resolve(e->left, scope)) return false;
  if (Expr* truth = e->op == Op::Is || e->op == Op::IsNot ? strip_collate(e->right) : nullptr; truth && (truth->op == Op::Name || truth->op == Op::Integer)) {
    if (!resolve(e->right, scope)) return false;
    if (truth->op == Op::Integer && truth->star) {   // IS [NOT] TRUE
      e->integer = truth->integer | (e->op == Op::IsNot ? 2 : 0);
      e->op = Op::IsTrue;
      e->right = nullptr;
      return scalar(e->left);
    }
  } else if (e->right && !resolve(e->right, scope)) {
    return false;
  }
  for (Expr* x : e->list)
    if (!resolve(x, scope)) return false;
  if (e->select && (e->op == Op::In)) {
    if (scope.schema) return fault_.set(Code::Error, "subqueries prohibited in ", use_name(scope.use));
    if (!(e->select->plan && e->select->plan->resolved) && !resolve_select(e->select, &scope, scope.with)) return false;
  }
  e->has_collation = (e->left && e->left->has_collation) || (e->right && e->right->has_collation);
  for (const Expr* x : e->list) e->has_collation |= x->has_collation;

  switch (e->op) {
    case Op::Equal: case Op::NotEqual: case Op::Less: case Op::LessEqual: case Op::Greater: case Op::GreaterEqual: case Op::Is: case Op::IsNot: {
      const uint32_t a = expression_width(e->left), b = expression_width(e->right);
      if (a != b) {
        if (a == 1 && strip_collate(e->right)->op == Op::Subquery) return scalar(e->right);
        if (b == 1 && strip_collate(e->left)->op == Op::Subquery) return scalar(e->left);
        return fault_.set(Code::Error, "row value misused");
      }
      e->affinity = comparison_affinity(e->left, e->right);
      e->collation = comparison_collation(e->left, e->right);
      return true;
    }
    case Op::And: case Op::Or:
      // A number on the right that decides alone is looked at first: what is on the left could fail, and SQLite does not look at it either.
      if (e->right->op == Op::Integer && (e->right->integer != 0) == (e->op == Op::Or)) {
        Expr* const decisive = e->right;
        e->right = e->left;
        e->left = decisive;
      }
      return true;
    case Op::Between: {
      const uint32_t a = expression_width(e->left);
      if (a != expression_width(e->list[0]) || a != expression_width(e->list[1])) return fault_.set(Code::Error, "row value misused");
      return true;
    }
    case Op::In: {
      const uint32_t a = expression_width(e->left);
      if (e->select) {
        const uint32_t b = e->select->result.count();
        if (a != b) return fault_.set(Code::Error, "sub-select returns ", b, " columns - expected ", a);
        return true;
      }
      for (const Expr* x : e->list) {
        const uint32_t b = expression_width(x);
        if (a != b) {
          if (a == 1) return scalar(x);
          return fault_.set(Code::Error, "IN(...) element has ", b, b == 1 ? " term - expected " : " terms - expected ", a);
        }
      }
      // A longer list of constants is put in a set once.
      if (a == 1 && e->list.count() > 3) {
        bool constant = true;
        for (const Expr* x : e->list) constant = constant && (x->op <= Op::Variable);
        if (constant && !scope.self) e->slot = ++program_.selects;
      }
      return true;
    }
    case Op::Collate:
      e->has_collation = true;
      if (!find_collation(e->name.text, &e->collation)) {
        if (scope.loading) return true;
        return fault_.set(Code::Error, "no such collation sequence: ", e->name.text);
      }
      return true;
    case Op::Vector:
      for (const Expr* x : e->list)
        if (!scalar(x)) return false;
      return true;
    case Op::Case:
      for (uint32_t i = 0; i < e->list.count(); ++i) {
        if (i % 2 == 0 && e->left) {
          if (expression_width(e->list[i]) != expression_width(e->left)) return fault_.set(Code::Error, "row value misused");
        } else if (!scalar(e->list[i])) {
          return false;
        }
      }
      return !e->right || scalar(e->right);
    default:
      return (!e->left || scalar(e->left)) && (!e->right || scalar(e->right));
  }
}

bool Resolver::resolve_window(WindowSpec* w, Scope& scope, const char* function) {
  const auto find = [&](const Name& name) -> const WindowSpec* {
    if (scope.select)
      for (const WindowSpec* d : scope.select->windows)
        if (same_name(d->name.text, name.text)) return d;
    return nullptr;
  };
  if (w->reference || !w->base.empty()) {
    // Windows are built on each other; a chain is as long as there are definitions at most.
    const Name wanted = w->reference ? w->name : w->base;
    const WindowSpec* base = find(wanted);
    if (!base) return fault_.set(Code::Error, "no such window: ", wanted.text);
    WindowSpec merged = *base;
    for (uint32_t links = 0; !merged.base.empty(); ++links) {
      const WindowSpec* below = find(merged.base);
      if (!below || links > scope.select->windows.count()) return fault_.set(Code::Error, "no such window: ", merged.base.text);
      if (merged.partition.count()) return fault_.set(Code::Error, "cannot override PARTITION clause of window: ", merged.base.text);
      if (below->order.count() && merged.order.count()) return fault_.set(Code::Error, "cannot override ORDER BY clause of window: ", merged.base.text);
      if (below->has_frame) return fault_.set(Code::Error, "cannot override frame specification of window: ", merged.base.text);
      merged.partition = below->partition;
      if (below->order.count()) merged.order = below->order;
      merged.base = below->base;
    }
    if (!w->reference) {
      if (w->partition.count()) return fault_.set(Code::Error, "cannot override PARTITION clause of window: ", wanted.text);
      if (merged.order.count() && w->order.count()) return fault_.set(Code::Error, "cannot override ORDER BY clause of window: ", wanted.text);
      if (merged.has_frame) return fault_.set(Code::Error, "cannot override frame specification of window: ", wanted.text);
      if (w->order.count()) merged.order = w->order;
      if (w->has_frame) {
        merged.has_frame = true;
        merged.type = w->type;
        merged.start = w->start;
        merged.end = w->end;
        merged.start_offset = w->start_offset;
        merged.end_offset = w->end_offset;
        merged.exclude = w->exclude;
      }
    }
    Copier copier{arena_};
    const WindowSpec* copy = copier.window(&merged);
    if (!copier.ok) [[unlikely]] return false;
    *w = *copy;
  }
  Scope inner = scope;
  inner.windows = false;
  for (Expr* e : w->partition)
    if (!resolve_scalar(e, inner)) return false;
  for (OrderTerm& t : w->order)
    if (!resolve_scalar(t.expr, inner)) return false;
  const bool offsets = w->start_offset || w->end_offset;
  if (w->type == FrameType::Range && offsets && w->order.count() != 1)
    return fault_.set(Code::Error, "RANGE with offset PRECEDING/FOLLOWING requires one ORDER BY expression");
  if (w->type == FrameType::Groups && w->order.empty() && w->has_frame) return fault_.set(Code::Error, "GROUPS mode requires an ORDER BY clause");
  (void)function;
  Scope none;
  none.depth = scope.depth + 1;
  return (!w->start_offset || resolve_scalar(w->start_offset, none)) && (!w->end_offset || resolve_scalar(w->end_offset, none));
}

bool Resolver::resolve_function(Expr* e, Scope& scope) {
  const uint32_t count = e->list.count();
  bool wrong_count = false;
  const FunctionInfo* info = find_function(e->name.text, count, &wrong_count);
  const StringView name = e->name.text;
  if (!info) {
    if (scope.loading) {   // (an error when it is used)
      for (Expr* x : e->list)
        if (!resolve_scalar(x, scope)) return false;
      return true;
    }
    if (wrong_count) return fault_.set(Code::Error, "wrong number of arguments to function ", name, "()");
    return fault_.set(Code::Error, "no such function: ", name);
  }
  e->function = info;
  const bool aggregate = info->aggregate != Aggregate::None;
  const bool window_only = info->aggregate >= Aggregate::RowNumber;
  if (scope.schema && (info->flags & kVaries) && scope.use != SelfUse::Check && scope.use != SelfUse::Default)
    return fault_.set(Code::Error, "non-deterministic functions prohibited in ", use_name(scope.use));
  if (!aggregate) {
    if (e->window) return fault_.set(Code::Error, name, "() may not be used as a window function");
    if (e->filter) return fault_.set(Code::Error, "FILTER may not be used with non-aggregate ", name, "()");
    if (e->order.count()) return fault_.set(Code::Error, "ORDER BY may not be used with non-aggregate ", name, "()");
    if (StringView(info->name).equals("likelihood")) {
      const Expr* p = e->list[1];
      const bool fine = p->op == Op::Real && p->real >= 0 && p->real <= 1;
      if (!fine) return fault_.set(Code::Error, "second argument to likelihood() must be a constant between 0.0 and 1.0");
    }
    for (Expr* x : e->list) {
      if (!resolve_scalar(x, scope)) return false;
      e->has_collation |= x->has_collation;
    }
    return true;
  }
  if (e->window) {
    if (!scope.windows || !scope.select) return fault_.set(Code::Error, "misuse of window function ", name, "()");
    if (e->distinct) return fault_.set(Code::Error, "DISTINCT is not supported for window functions");
    if (e->filter && window_only) return fault_.set(Code::Error, "FILTER clause may only be used with aggregate window functions");
    Scope inner = scope;
    inner.windows = false;
    for (Expr* x : e->list)
      if (!resolve_scalar(x, inner)) return false;
    for (OrderTerm& t : e->order)
      if (!resolve_scalar(t.expr, inner)) return false;
    if (e->filter && !resolve_scalar(e->filter, inner)) return false;
    if (!resolve_window(e->window, scope, info->name)) return false;
    SelectPlan* plan = scope.select->plan;
    if (plan->window_cursor < 0 && (plan->window_cursor = new_cursor(nullptr)) < 0) [[unlikely]] return false;
    Expr* call = arena_.make<Expr>(*e);
    if (!call || !plan->windows.push(arena_, call)) [[unlikely]] return false;
    for (const Expr* x : e->list) e->has_collation |= x->has_collation;
    Expr result;
    result.op = Op::Column;
    result.cursor = plan->window_cursor;
    result.column = static_cast<int32_t>(plan->windows.count() - 1);
    result.computed = true;
    result.has_collation = e->has_collation;   // (a COLLATE in an argument counts for the result too)
    result.collation = expression_collation(e);
    result.span = e->span;
    *e = result;
    return true;
  }
  if (window_only) return fault_.set(Code::Error, "misuse of window function ", name, "()");
  if (scope.schema) return fault_.set(Code::Error, "misuse of aggregate function ", name, "()");
  if (e->distinct && count != 1) return fault_.set(Code::Error, "DISTINCT aggregates must have exactly one argument");

  // The arguments are looked at by the rows; which SELECT's rows these are is seen from the columns in them.
  Scope inner = scope;
  inner.aggregates = inner.windows = false;
  inner.misuse = Misuse::Function;
  const uint64_t before = touched_;
  touched_ = 0;
  for (Expr* x : e->list)
    if (!resolve_scalar(x, inner)) return false;
  for (OrderTerm& t : e->order)
    if (!resolve_scalar(t.expr, inner)) return false;
  if (e->filter && !resolve_scalar(e->filter, inner)) return false;
  const uint64_t own = touched_;
  touched_ |= before;
  Scope* owner = &scope;
  while (owner->outer) {
    const uint64_t bit = uint64_t{1} << (owner->depth < 63 ? owner->depth : 63);
    if ((own & bit) || (own & (bit - 1)) == 0) break;
    owner = owner->outer;
  }
  if (!owner->aggregates || !owner->select) {
    if (owner->misuse == Misuse::GroupBy) return fault_.set(Code::Error, "aggregate functions are not allowed in the GROUP BY clause");
    return fault_.set(Code::Error, owner->misuse == Misuse::Where ? "misuse of aggregate: " : "misuse of aggregate function ", name, "()");
  }
  SelectPlan* plan = owner->select->plan;
  plan->aggregate = true;
  if (plan->group_cursor < 0 && (plan->group_cursor = new_cursor(nullptr)) < 0) [[unlikely]] return false;
  uint32_t slot = 0;
  while (slot < plan->aggregates.count() && !same_expression(plan->aggregates[slot], e)) ++slot;
  if (slot == plan->aggregates.count()) {
    Expr* call = arena_.make<Expr>(*e);
    if (!call || !plan->aggregates.push(arena_, call)) [[unlikely]] return false;
  }
  for (Scope* between = &scope; between != owner; between = between->outer)
    if (between->select) between->select->plan->correlated = true;
  for (const Expr* x : e->list) e->has_collation |= x->has_collation;
  Expr result;
  result.op = Op::Column;
  result.cursor = plan->group_cursor;
  result.column = static_cast<int32_t>(slot);
  result.computed = true;
  result.has_collation = e->has_collation;   // (a COLLATE in an argument counts for the result too)
  result.collation = expression_collation(e);
  result.span = e->span;
  *e = result;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// FROM

bool Resolver::resolve_with(With* with, WithScope* outer, WithScope* out) {
  out->outer = outer;
  for (CommonTable* t : with->tables) {
    CommonInstance* instance = arena_.make<CommonInstance>();
    if (!instance) [[unlikely]] return false;
    instance->table = t;
    if (!out->tables.push(arena_, instance)) [[unlikely]] return false;
  }
  return true;
}

bool Resolver::name_shape(Select* s, const Vec<Name>* names) {
  while (s->prior) s = s->prior;
  Vec<ResultColumn>& columns = s->result;
  for (uint32_t i = 0; i < columns.count(); ++i) {
    ResultColumn& c = columns[i];
    if (names && names->count()) {
      if (i < names->count()) c.name = (*names)[i].text;
      continue;
    }
    // Names that are there already get a number.
    const StringView base = c.name;
    uint64_t length = base.size();
    uint64_t digits = length;
    while (digits > 1 && is_digit(base[digits - 1])) --digits;
    if (digits < length && digits > 0 && base[digits - 1] == ':') length = digits - 1;
    for (uint32_t number = 0;; ++number) {
      if (number) {
        String name(arena_.allocator());
        if (!name.append(base.first(length)) || !name.push_back(':') || !name.append_uint(number) || !arena_.copy(name.view(), &c.name)) [[unlikely]] return false;
      }
      bool taken = false;
      for (uint32_t k = 0; k < i && !taken; ++k) taken = same_name(columns[k].name, c.name);
      if (!taken) break;
    }
  }
  return true;
}

bool Resolver::resolve_view(const Table* view, SourceItem* item) {
  for (const Resolver* r = this; r; r = r->outer_view_)
    if (r->view_ == view) return fault_.set(Code::Error, "view ", view->name, " is circularly defined");
  Parser parser(arena_, fault_, engine_.stack(), view->sql);
  Statement* s = nullptr;
  if (!parser.parse_statement(&s)) return false;
  if (!s || s->kind != StatementKind::CreateView) [[unlikely]] return fault_.corrupt();
  Resolver inner(engine_, arena_, fault_, program_, view->database == 1 ? -1 : static_cast<int32_t>(view->database));
  inner.outer_view_ = this;
  inner.view_ = view;
  if (!inner.resolve_select(s->select, nullptr, nullptr)) return false;
  for (const Table* t : inner.tables_)
    if (!note_table(t)) [[unlikely]] return false;
  if (s->has_columns && s->columns.count() != s->select->result.count())
    return fault_.set(Code::Error, "expected ", s->columns.count(), " columns for '", view->name, "' but got ", s->select->result.count());
  item->select = s->select;
  return name_shape(s->select, &s->columns);
}

bool Resolver::resolve_common(CommonInstance* instance, WithScope* scope, Scope* outer, SourceItem* item) {
  const CommonTable* t = instance->table;
  if (instance->busy) {
    if (!instance->leftmost) return fault_.set(Code::Error, "circular reference: ", t->name.text);
    item->recursion = instance->running;
    item->shape = instance->leftmost;
    return true;
  }
  if (instance->select && t->materialized != 2) {
    item->select = instance->select;
    ++item->select->plan->uses;
    return true;
  }
  Parser parser(arena_, fault_, engine_.stack(), t->body, 0, t->first_variable);
  Select* s = nullptr;
  if (!parser.parse_select_text(&s)) return false;
  instance->busy = true;
  instance->leftmost = nullptr;
  instance->running = s;
  // (with the tables of the WITH it is in, also those behind it)
  const bool ok = resolve_select(s, outer, scope, instance);
  instance->busy = false;
  instance->leftmost = nullptr;
  if (!ok) return false;
  if (t->columns.count() && t->columns.count() != s->result.count())
    return fault_.set(Code::Error, "table ", t->name.text, " has ", s->result.count(), " values for ", t->columns.count(), " columns");
  if (!name_shape(s, &t->columns)) [[unlikely]] return false;
  if (!s->plan->correlated) instance->select = s;
  if (t->materialized == 1) ++s->plan->uses;
  item->select = s;
  return true;
}

bool Resolver::resolve_builtin(SourceItem* item, bool* found) {
  *found = false;
  if (!item->schema.empty() && !same_name(item->schema.text, "main")) return true;
  const StringView name = item->name.text;
  const bool each = same_name(name, "json_each"), tree = same_name(name, "json_tree");
  const bool pragma = name.size() > 7 && same_name(name.first(7), "pragma_");
  if (!each && !tree && !pragma) return true;
  Table* t = arena_.make<Table>();
  if (!t) [[unlikely]] return false;
  t->name = name;
  const auto add = [&](StringView column, const char* type, bool hidden) {
    Column c;
    c.name = column;
    c.type = type;
    c.affinity = c.type.empty() ? Affinity::Blob : affinity_of_type(c.type);
    c.hidden = hidden;
    c.position = static_cast<int32_t>(t->columns.count());
    return t->columns.push(arena_, c);
  };
  if (pragma) {
    t->builtin = Builtin::Pragma;
    bool argument = false;
    Vec<StringView> names;
    if (!engine_.pragma_table(name.substr(7), arena_, &t->builtin_id, &names, &argument)) return true;
    for (StringView c : names)
      if (!add(c, "", false)) [[unlikely]] return false;
    if ((argument && !add("arg", "", true)) || !add("schema", "", true)) [[unlikely]] return false;
  } else {
    t->builtin = each ? Builtin::JsonEach : Builtin::JsonTree;
    static constexpr const char* kNames[8] = {"key", "value", "type", "atom", "id", "parent", "fullkey", "path"};
    for (const char* c : kNames)
      if (!add(c, "", false)) [[unlikely]] return false;
    if (!add("json", "", true) || !add("root", "", true)) [[unlikely]] return false;
  }
  uint32_t hidden = 0;
  for (const Column& c : t->columns) hidden += c.hidden;
  if (item->arguments.count() > hidden) return fault_.set(Code::Error, "too many arguments on ", name, "() - max ", hidden);
  item->table = t;
  *found = true;
  return true;
}

bool Resolver::resolve_item(SourceItem* item, Scope* outer, WithScope* with, Scope* before) {
  if (!engine_.stack().enough()) [[unlikely]] return fault_.set(Code::Error, "parser stack overflow");
  if ((item->cursor = new_cursor(item)) < 0) [[unlikely]] return false;
  if (item->select) {
    if (!resolve_select(item->select, outer, with)) return false;
    if (!item->is_group && !name_shape(item->select, nullptr)) [[unlikely]] return false;
  } else {
    CommonInstance* common = nullptr;
    WithScope* where = with;
    if (item->schema.empty())
      for (; where; where = where->outer) {
        for (CommonInstance* i : where->tables)
          if (same_name(i->table->name.text, item->name.text)) common = i;
        if (common) break;
      }
    if (common) {
      if (item->has_arguments) return fault_.set(Code::Error, "'", item->name.text, "' is not a function");
      if (!resolve_common(common, where, outer, item)) return false;
    } else {
      Table* table = nullptr;
      bool builtin = false;
      if (item->schema.empty() && !engine_.find_table_anywhere(item->name.text, home_, &table)) return false;
      if (!table && !resolve_builtin(item, &builtin)) return false;
      if (builtin) {
        for (Expr* e : item->arguments)
          if (!resolve_scalar(e, *before)) return false;
      } else {
        if (!table && item->has_arguments && !engine_.find_database(item->schema.text)) return fault_.set(Code::Error, "no such table: ", item->name.text);
        if (!table && !find_table(item->schema, item->name, &table)) return false;
        if (item->has_arguments) return fault_.set(Code::Error, "'", item->name.text, "' is not a function");
        if (table->virtual_table) return fault_.set(Code::Error, "no such module: ", table->module);
        if (!note_table(table)) [[unlikely]] return false;
        if (table->view) {
          if (!resolve_view(table, item)) return false;
        } else {
          item->table = table;
          if (item->schema.empty() && !saw_table(item->name, table)) [[unlikely]] return false;
        }
      }
    }
  }
  if (item->select) item->shape = first_part(item->select);
  if (!item->indexed_by.empty()) {
    bool there = false;
    if (item->table)
      for (const Index* i : item->table->indexes) there |= same_name(i->name, item->indexed_by.text);
    if (!there) return fault_.set(Code::Error, "no such index: ", item->indexed_by.text);
  }
  return true;
}

bool Resolver::add_using(const Vec<SourceItem*>& from, uint32_t at, Scope* scope) {
  SourceItem* item = from[at];
  const auto visible = [&](const SourceItem* i, uint32_t column) {
    if (i->shape) return !i->shape->result[column].only_qualified;
    return !i->table->columns[column].hidden;
  };
  const auto columns = [](const SourceItem* i) { return i->shape ? i->shape->result.count() : i->table->columns.count(); };
  const auto column_name = [](const SourceItem* i, uint32_t c) { return i->shape ? i->shape->result[c].name : i->table->columns[c].name; };
  if (item->join & kJoinNatural) {
    for (uint32_t c = 0; c < columns(item); ++c) {
      if (!visible(item, c)) continue;
      const StringView name = column_name(item, c);
      bool shared = false;
      for (uint32_t k = 0; k < at && !shared; ++k) {
        uint32_t n;
        shared = find_in_item(from[k], StringView(), name, &n) >= 0;
      }
      if (shared && !has_name(item->using_columns, name) && !item->using_columns.push(arena_, Name{name, name})) [[unlikely]] return false;
    }
  }
  for (const Name& name : item->using_columns) {
    uint32_t n;
    const int32_t right = find_in_item(item, StringView(), name.text, &n);
    Expr* left_side = make_expr(arena_, Op::Name);
    Expr* right_side = make_expr(arena_, Op::Column);
    if (!left_side || !right_side) [[unlikely]] return false;
    left_side->name = name;
    Scope before = *scope;
    before.items = Vec<SourceItem*>();
    for (uint32_t k = 0; k < at; ++k)
      if (!before.items.push(arena_, from[k])) [[unlikely]] return false;
    uint32_t matches = 0;
    if (!look_up(before, left_side, &matches)) return false;
    if (matches == 0 || right < 0) return fault_.set(Code::Error, "cannot join using column ", name.text, " - column not present in both tables");
    if (matches > 1) {
      bool right_joined = false;
      for (uint32_t k = 0; k <= at; ++k) right_joined |= (from[k]->join & kJoinRight) != 0;
      if (right_joined) return fault_.set(Code::Error, "ambiguous reference to ", name.text, " in USING()");
      for (uint32_t k = 0; k < at; ++k) {   // the first one
        const int32_t c = find_in_item(from[k], StringView(), name.text, &n);
        if (c < 0) continue;
        if (!set_column(left_side, from[k], c)) [[unlikely]] return false;
        break;
      }
    }
    if (!set_column(right_side, item, right)) [[unlikely]] return false;
    Expr* equal = make_expr(arena_, Op::Equal, left_side, right_side);
    if (!equal) [[unlikely]] return false;
    equal->affinity = comparison_affinity(left_side, right_side);
    equal->collation = comparison_collation(left_side, right_side);
    item->on = item->on ? make_expr(arena_, Op::And, item->on, equal) : equal;
    if (!item->on) [[unlikely]] return false;
  }
  return true;
}

bool Resolver::resolve_from(Vec<SourceItem*>& from, Scope* scope, Scope* outer, WithScope* with) {
  // Joins in parentheses are put in directly where that means the same.
  for (uint32_t i = 0; i < from.count();) {
    SourceItem* item = from[i];
    if (!item->is_group) {
      ++i;
      continue;
    }
    const Vec<SourceItem*> inner = item->select->from;
    bool simple = !(item->join & (kJoinLeft | kJoinRight | kJoinNatural)) && item->using_columns.empty();
    for (const SourceItem* x : inner) simple = simple && !(x->join & (kJoinLeft | kJoinRight | kJoinNatural)) && x->using_columns.empty();
    if (i > 0 && !simple) {
      ++i;
      continue;
    }
    if (from.count() + inner.count() > 65) return fault_.set(Code::Error, "at most 64 tables in a join");
    Vec<SourceItem*> all;
    for (uint32_t k = 0; k < i; ++k)
      if (!all.push(arena_, from[k])) [[unlikely]] return false;
    for (SourceItem* x : inner)
      if (!all.push(arena_, x)) [[unlikely]] return false;
    if (i > 0) inner[0]->join = item->join;
    if (item->on) {
      SourceItem* last = inner.back();
      last->on = last->on ? make_expr(arena_, Op::And, last->on, item->on) : item->on;
      if (!last->on) [[unlikely]] return false;
    }
    for (uint32_t k = i + 1; k < from.count(); ++k)
      if (!all.push(arena_, from[k])) [[unlikely]] return false;
    from = all;   // (what came in may be a group again)
  }
  for (uint32_t i = 0; i < from.count(); ++i) {
    if (!resolve_item(from[i], outer, with, scope) || !scope->items.push(arena_, from[i])) return false;
    if (i > 0 && !add_using(from, i, scope)) return false;
  }
  return true;
}

bool Resolver::expand_result(Vec<ResultColumn>* result, Scope& scope, bool group) {
  Vec<ResultColumn> out;
  for (const ResultColumn& r : *result) {
    if (!r.star) {
      if (!out.push(arena_, r)) [[unlikely]] return false;
      continue;
    }
    if (scope.items.empty()) return fault_.set(Code::Error, "no tables specified");
    const bool qualified = !r.star_table.empty();
    bool table_seen = !qualified;
    for (uint32_t i = 0; i < scope.items.count(); ++i) {
      SourceItem* item = scope.items[i];
      if (qualified && !item->is_group && !same_name(item->exposed_name(), r.star_table.text)) continue;
      if (!item->is_group) table_seen = true;
      if (qualified && item->alias.empty() && !saw_table(r.star_table, item->table)) [[unlikely]] return false;
      const uint32_t columns = item->shape ? item->shape->result.count() : item->table->columns.count();
      for (uint32_t c = 0; c < columns; ++c) {
        ResultColumn added;
        if (item->shape) {
          const ResultColumn& from = item->shape->result[c];
          added.name = from.name;
          added.origin = item->is_group ? from.origin : item->exposed_name();
          if (item->is_group) {
            if (qualified && !same_name(from.origin, r.star_table.text)) continue;
            table_seen = true;
            if (!qualified && from.only_qualified && !group) continue;
            added.only_qualified = from.only_qualified;
          }
        } else {
          if (item->table->columns[c].hidden) continue;
          added.name = item->table->columns[c].name;
          added.origin = item->exposed_name();
        }
        bool by_name = false;
        if (!qualified) {
          if (i > 0 && has_name(item->using_columns, added.name)) {   // it is there from the left already
            if (!group) continue;
            added.only_qualified = true;
          } else if (!added.only_qualified) {
            for (uint32_t k = i + 1; k < scope.items.count(); ++k) by_name |= has_name(scope.items[k]->using_columns, added.name);
          }
        }
        added.expr = make_expr(arena_, by_name ? Op::Name : Op::Column);
        if (!added.expr) [[unlikely]] return false;
        if (by_name) added.expr->name = Name{added.name, added.name};
        else if (!set_column(added.expr, item, static_cast<int32_t>(c))) [[unlikely]] return false;
        added.span = added.name;
        added.expr->span = added.name;
        if (!out.push(arena_, added)) [[unlikely]] return false;
      }
    }
    if (!table_seen) return fault_.set(Code::Error, "no such table: ", r.star_table.text);
  }
  if (out.count() > 2000) return fault_.set(Code::Error, "too many columns in result set");
  *result = out;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// SELECT

bool Resolver::name_results(Select* s) {
  for (ResultColumn& r : s->result) {
    if (!r.alias.empty() || r.alias.token.size()) {
      r.name = r.alias.text;
    } else if (r.name.empty()) {
      if (r.expr->op == Op::Column && r.expr->cursor >= 0 && program_.items[r.expr->cursor]) {
        const SourceItem* item = program_.items[r.expr->cursor];
        int32_t c = r.expr->column;
        if (c < 0 && item->table) c = item->table->rowid_column;
        r.name = c < 0 ? StringView("rowid") : item->shape ? item->shape->result[c].name : item->table->columns[c].name;
      } else {
        r.name = r.span;
      }
    }
    r.affinity = expression_affinity(r.expr);
    r.collation = expression_collation(r.expr);
    if (r.expr->op == Op::Column && r.expr->cursor >= 0 && program_.items[r.expr->cursor]) {
      const SourceItem* item = program_.items[r.expr->cursor];
      const int32_t c = r.expr->column;
      if (item->shape) r.declared = c >= 0 ? item->shape->result[c].declared : StringView();
      else if (item->table) r.declared = c >= 0 ? item->table->columns[c].type : StringView("INTEGER");
    }
  }
  return true;
}

bool Resolver::match_result_number(const Expr* e, uint32_t columns, const char* clause, uint32_t number, int32_t* out) {
  if (e->op != Op::Integer || e->star || e->integer > INT32_MAX || e->integer < -INT32_MAX) return true;
  if (e->integer < 1 || e->integer > static_cast<int64_t>(columns)) {
    String ordinal(arena_.allocator());
    append_ordinal(&ordinal, number);
    return fault_.set(Code::Error, ordinal.view(), " ", clause, " BY term out of range - should be between 1 and ", columns);
  }
  *out = static_cast<int32_t>(e->integer) - 1;
  return true;
}

bool Resolver::resolve_order(Select* s, Scope& scope) {
  uint32_t number = 0;
  for (OrderTerm& t : s->order_by) {
    ++number;
    OrderKey key;
    key.descending = t.descending;
    key.nulls_first = t.nulls_first();
    Expr* inner = strip_collate(t.expr);
    if (inner->op == Op::Name && inner->table.empty())
      for (uint32_t i = 0; i < s->result.count() && key.result < 0; ++i)
        if (!s->result[i].alias.empty() && same_name(s->result[i].alias.text, inner->name.text)) key.result = static_cast<int32_t>(i);
    if (key.result < 0 && !match_result_number(inner, s->result.count(), "ORDER", number, &key.result)) return false;
    if (key.result < 0) {
      if (!resolve_scalar(t.expr, scope)) return false;
      for (uint32_t i = 0; i < s->result.count() && key.result < 0; ++i)
        if (same_expression(strip_collate(t.expr), strip_collate(s->result[i].expr))) key.result = static_cast<int32_t>(i);
      key.collation = expression_collation(t.expr);
      if (key.result < 0) key.expr = t.expr;
      else if (t.expr->op != Op::Collate) key.collation = expression_collation(s->result[key.result].expr);
    } else {
      if (!scalar(s->result[key.result].expr)) return false;
      key.collation = expression_collation(s->result[key.result].expr);
      if (t.expr->op == Op::Collate && !find_collation(t.expr->name.text, &key.collation)) return fault_.set(Code::Error, "no such collation sequence: ", t.expr->name.text);
    }
    if (!s->plan->order.push(arena_, key)) [[unlikely]] return false;
  }
  return true;
}

// ORDER BY of a compound: its terms are columns of the result, named by any of the parts.
bool Resolver::resolve_compound_order(Select* last, const Vec<Select*>& parts) {
  uint32_t number = 0;
  for (OrderTerm& t : last->order_by) {
    ++number;
    OrderKey key;
    key.descending = t.descending;
    key.nulls_first = t.nulls_first();
    Expr* inner = strip_collate(t.expr);
    if (!match_result_number(inner, last->result.count(), "ORDER", number, &key.result)) return false;
    // (from the last part to the first, like SQLite)
    for (uint32_t p = parts.count(); p-- > 0 && key.result < 0;) {
      const Select* part = parts[p];
      if (inner->op == Op::Name && inner->table.empty())
        for (uint32_t i = 0; i < part->result.count() && key.result < 0; ++i)
          if (!part->result[i].alias.empty() && same_name(part->result[i].alias.text, inner->name.text)) key.result = static_cast<int32_t>(i);
      if (key.result >= 0) break;
      Expr* copy = copy_expression(arena_, inner);
      if (!copy) [[unlikely]] return false;
      Fault quiet(arena_.allocator());
      Resolver trial(engine_, arena_, quiet, program_, home_);
      trial.watch(watch_);
      Scope scope;
      scope.items = part->from;
      scope.depth = 62;
      if (!trial.resolve(copy, scope)) continue;
      for (uint32_t i = 0; i < part->result.count() && key.result < 0; ++i)
        if (same_expression(copy, strip_collate(part->result[i].expr))) key.result = static_cast<int32_t>(i);
    }
    if (key.result < 0) {
      String ordinal(arena_.allocator());
      append_ordinal(&ordinal, number);
      return fault_.set(Code::Error, ordinal.view(), " ORDER BY term does not match any column in the result set");
    }
    // The collation is that of the first part that has one.
    bool found = false;
    for (const Select* part : parts)
      if (!found) key.collation = expression_collation(part->result[key.result].expr, &found);
    if (t.expr->op == Op::Collate && !find_collation(t.expr->name.text, &key.collation)) return fault_.set(Code::Error, "no such collation sequence: ", t.expr->name.text);
    if (!last->plan->order.push(arena_, key)) [[unlikely]] return false;
  }
  return true;
}

// Makes what comes after a stage that gathers rows refer to the columns the stage keeps.
bool Resolver::capture(Select* s) {
  SelectPlan* plan = s->plan;
  bool ok = true;
  const auto own = [&](int32_t cursor) {
    for (const SourceItem* i : s->from)
      if (i->cursor == cursor) return true;
    return false;
  };
  const auto move_to = [&](Expr* root, int32_t stage, uint32_t behind, Vec<Expr*>& kept, int32_t also) {
    walk_deep(root, [&](Expr* e) {
      if (e->op != Op::Column || e->cursor < 0 || (!own(e->cursor) && e->cursor != also)) return true;
      uint32_t at = 0;
      while (at < kept.count() && !(kept[at]->cursor == e->cursor && kept[at]->column == e->column)) ++at;
      if (at == kept.count()) {
        Expr* copy = arena_.make<Expr>(*e);
        ok = ok && copy && kept.push(arena_, copy);
        if (!ok) return false;
      }
      e->cursor = stage;
      e->column = static_cast<int32_t>(behind + at);
      return true;
    });
  };
  if (plan->aggregate) {
    const uint32_t behind = plan->aggregates.count();
    for (ResultColumn& r : s->result) move_to(r.expr, plan->group_cursor, behind, plan->group_columns, -1);
    move_to(s->having, plan->group_cursor, behind, plan->group_columns, -1);
    for (OrderKey& k : plan->order)
      if (k.result < 0) move_to(k.expr, plan->group_cursor, behind, plan->group_columns, -1);
    for (Expr* w : plan->windows) move_to(w, plan->group_cursor, behind, plan->group_columns, -1);
  }
  if (plan->windows.count()) {
    const int32_t also = plan->aggregate ? plan->group_cursor : -1;
    const uint32_t behind = plan->windows.count();
    for (ResultColumn& r : s->result) move_to(r.expr, plan->window_cursor, behind, plan->window_columns, also);
    for (OrderKey& k : plan->order)
      if (k.result < 0) move_to(k.expr, plan->window_cursor, behind, plan->window_columns, also);
  }
  return ok;
}

bool Resolver::resolve_core(Select* s, Scope* outer, WithScope* with, bool compound) {
  s->plan->id = program_.selects++;
  Scope scope;
  scope.outer = outer;
  scope.with = with;
  scope.select = s;
  scope.depth = outer ? outer->depth + 1 : 0;
  if (s->values) {
    for (Vec<Expr*>& row : s->rows)
      for (Expr* e : row)
        if (!resolve_scalar(e, scope)) return false;
    for (uint32_t i = 0; i < s->result.count(); ++i) {
      s->result[i].expr = s->rows[0][i];
      String name(arena_.allocator());
      if (!name.append("column") || !name.append_uint(i + 1) || !arena_.copy(name.view(), &s->result[i].name)) [[unlikely]] return false;
    }
    return name_results(s);
  }
  // (subqueries in FROM see what is around this SELECT, not each other)
  if (!resolve_from(s->from, &scope, outer, with)) return false;
  bool outer_joins = false;
  for (const SourceItem* item : s->from) {
    outer_joins |= (item->join & (kJoinLeft | kJoinRight)) != 0;
    s->plan->correlated |= item->select && item->select->plan->correlated;
  }
  if (!expand_result(&s->result, scope, s->group)) return false;
  for (ResultColumn& r : s->result)
    if ((!r.alias.empty() || s->group_by.count()) && !(r.unresolved = copy_expression(arena_, r.expr))) [[unlikely]] return false;

  scope.aggregates = scope.windows = true;
  scope.misuse = Misuse::Function;
  for (ResultColumn& r : s->result)
    if (!resolve_scalar(r.expr, scope)) return false;
  scope.aliases = &s->result;
  if (s->having) {
    scope.windows = false;
    if (!resolve_scalar(s->having, scope)) return false;
  }
  if (s->where) {
    scope.aggregates = scope.windows = false;
    scope.misuse = Misuse::Where;
    if (!resolve_scalar(s->where, scope)) return false;
  }
  scope.aggregates = scope.windows = false;
  scope.misuse = Misuse::Where;
  for (uint32_t i = 0; i < s->from.count(); ++i) {
    Expr* on = s->from[i]->on;
    if (!on) continue;
    if (!resolve_scalar(on, scope)) return false;
    if (!outer_joins) continue;
    bool to_the_right = false;
    walk_deep(on, [&](Expr* e) {
      if (e->op == Op::Column)
        for (uint32_t k = i + 1; k < s->from.count(); ++k) to_the_right |= s->from[k]->cursor == e->cursor;
      return true;
    });
    if (to_the_right) return fault_.set(Code::Error, "ON clause references tables to its right");
  }
  scope.misuse = Misuse::GroupBy;
  scope.aggregates = scope.windows = false;
  uint32_t number = 0;
  for (Expr*& e : s->group_by) {
    int32_t at = -1;
    Expr* inner = strip_collate(e);
    if (!match_result_number(inner, s->result.count(), "GROUP", ++number, &at)) return false;
    if (at >= 0) {
      Expr* copy = copy_expression(arena_, s->result[at].unresolved);
      if (!copy) [[unlikely]] return false;
      *inner = *copy;
    }
    scope.misuse = at >= 0 && inner != e ? Misuse::Function : Misuse::GroupBy;   // (only the message is different)
    if (!resolve_scalar(e, scope) || !s->plan->group_collations.push(arena_, expression_collation(e))) return false;
  }
  if (s->group_by.count()) {
    s->plan->aggregate = true;
    if (s->plan->group_cursor < 0 && (s->plan->group_cursor = new_cursor(nullptr)) < 0) [[unlikely]] return false;
  }
  scope.misuse = Misuse::Function;
  if (!compound) {
    scope.aggregates = scope.windows = true;
    if (!resolve_order(s, scope)) return false;
  }
  if (s->having && !s->plan->aggregate) return fault_.set(Code::Error, "HAVING clause on a non-aggregate query");
  return name_results(s) && capture(s);
}

bool Resolver::resolve_select(Select* s, Scope* outer, WithScope* with, CommonInstance* common) {
  if (!engine_.stack().enough()) [[unlikely]] return fault_.set(Code::Error, "parser stack overflow");
  Vec<Select*> parts;
  for (Select* p = s; p; p = p->prior) {
    p->plan = arena_.make<SelectPlan>();
    if (!p->plan || !parts.push(arena_, p)) [[unlikely]] return false;
  }
  for (uint32_t i = 0; i < parts.count() / 2; ++i) {
    Select* t = parts[i];
    parts[i] = parts[parts.count() - 1 - i];
    parts[parts.count() - 1 - i] = t;
  }
  WithScope own;
  if (s->with) {
    if (!resolve_with(s->with, with, &own)) return false;
    with = &own;
  }
  const bool compound = parts.count() > 1;
  uint32_t first_recursive = parts.count();
  if (common && compound) {
    // The parts at the end that read the table they are the definition of.
    const Compound how = parts.back()->compound;
    while (first_recursive > 1 && (how == Compound::Union || how == Compound::UnionAll) && parts[first_recursive - 1]->compound == how) {
      uint32_t references = 0;
      for (const SourceItem* i : parts[first_recursive - 1]->from)
        references += !i->select && i->schema.empty() && !i->has_arguments && same_name(i->name.text, common->table->name.text);
      if (references == 0) break;
      if (references > 1) return fault_.set(Code::Error, "multiple references to recursive table: ", common->table->name.text);
      --first_recursive;
    }
  }
  bool correlated = false;
  const bool recursive = first_recursive < parts.count();
  for (uint32_t n = 0; n < parts.count(); ++n) {
    const uint32_t i = recursive ? n : parts.count() - 1 - n;   // (SQLite begins with the last one, which shows when several are wrong)
    Select* p = parts[i];
    if (i == first_recursive) {
      if (common->table->columns.count() && common->table->columns.count() != parts[0]->result.count())
        return fault_.set(Code::Error, "table ", common->table->name.text, " has ", parts[0]->result.count(), " values for ", common->table->columns.count(), " columns");
      if (!name_shape(parts[i - 1], &common->table->columns)) [[unlikely]] return false;
      common->leftmost = parts[0];
    }
    if (!resolve_core(p, outer, with, compound)) return false;
    const Select* other = recursive ? parts[0] : i + 1 < parts.count() ? parts[i + 1] : p;
    if (p->result.count() != other->result.count()) {
      if (!recursive) p = parts[i + 1];
      if (p->values && other->values) return fault_.set(Code::Error, "all VALUES must have the same number of terms");
      const char* how = p->compound == Compound::UnionAll ? "UNION ALL" : p->compound == Compound::Union ? "UNION" : p->compound == Compound::Intersect ? "INTERSECT" : "EXCEPT";
      return fault_.set(Code::Error, "SELECTs to the left and right of ", how, " do not have the same number of result columns");
    }
    correlated |= p->plan->correlated;
  }
  s->plan->correlated = correlated;
  s->plan->parts = parts;
  s->plan->compound = compound;
  if (first_recursive < parts.count()) s->plan->first_recursive = first_recursive;
  if (compound) {
    // The affinity of a column is that of the first part that has one, unless the other parts can give something that does not fit.
    for (uint32_t c = 0; c < parts[0]->result.count(); ++c) {
      Affinity a = Affinity::None;
      uint32_t kinds = 0, p = 0;
      for (; p < parts.count(); ++p) {
        a = expression_affinity(parts[p]->result[c].expr);
        if (a > Affinity::Blob || (a != Affinity::None) || p + 1 == parts.count()) break;
        kinds |= value_kinds(parts[p]->result[c].expr);
      }
      if (a >= Affinity::Text) {
        for (uint32_t k = p + 1; k < parts.count(); ++k) kinds |= value_kinds(parts[k]->result[c].expr);
        if (a == Affinity::Text ? (kinds & 1) != 0 : (kinds & 2) != 0) a = Affinity::Blob;
      }
      parts[0]->result[c].affinity = a;
      bool found = false;
      for (const Select* part : parts)
        if (!found) parts[0]->result[c].collation = expression_collation(part->result[c].expr, &found);
    }
    if (!resolve_compound_order(s, parts)) return false;
  }
  if (s->limit) {
    Scope none;
    if (!resolve_scalar(s->limit, none) || (s->offset && !resolve_scalar(s->offset, none))) return false;
  }
  s->plan->resolved = true;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

bool resolve_schema_expression(const SchemaContext& context, Table* table, Expr* e, SelfUse use, StringView name) {
  (void)name;
  Program program;
  Resolver resolver(context.engine, context.arena, context.fault, program, static_cast<int32_t>(context.database));
  Scope scope;
  scope.self = table;
  scope.use = use;
  scope.schema = use != SelfUse::Default;
  scope.loading = context.loading;
  return resolver.resolve_scalar(e, scope);
}

}  // namespace database::sqlite
