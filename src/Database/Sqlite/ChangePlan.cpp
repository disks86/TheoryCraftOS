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

// Getting INSERT, UPDATE, DELETE and triggers ready to run: what their names mean, and how the rows they are about are found.
#include "Database/Sqlite/Change.hpp"
#include "Database/Sqlite/Parser.hpp"

namespace database::sqlite {

namespace {

// "main.t" or "t", as it was written.
bool written_name(const SourceItem& item, String* out) {
  return (item.schema.empty() || (out->append(item.schema.text) && out->push_back('.'))) && out->append(item.name.text);
}

}  // namespace

bool Changer::check_target(const Table* table, TriggerEvent event) {
  if (table->virtual_table) return fault_.set(Code::Error, "no such module: ", table->module);
  if (table->builtin != Builtin::None && !(table->builtin == Builtin::Schema && engine_.settings().writable_schema))
    return fault_.set(Code::Error, "table ", same_name(table->name, "sqlite_schema") ? StringView("sqlite_master") : table->name, " may not be modified");
  if (table->view && !has_trigger(*table, event, TriggerTime::InsteadOf, nullptr)) return fault_.set(Code::Error, "cannot modify ", table->name, " because it is a view");
  return true;
}

bool Changer::describe_view(const Table* view, Resolver& resolver, const Table** out) {
  Arena& arena = resolver.arena();
  SourceItem* item = arena.make<SourceItem>();
  Table* t = arena.make<Table>();
  if (!item || !t) [[unlikely]] return false;
  item->name = Name{view->name, view->name};
  const StringView db = engine_.database(view->database).name.view();
  item->schema = Name{db, db};
  Scope none;
  if (!resolver.resolve_item(item, nullptr, nullptr, &none)) return false;
  t->name = view->name;
  t->database = view->database;
  t->view = true;
  for (const ResultColumn& r : item->shape->result) {
    Column c;
    c.name = r.name;
    c.affinity = r.affinity == Affinity::None ? Affinity::Blob : r.affinity;
    c.collation = r.collation;
    c.type = r.declared;
    c.position = static_cast<int32_t>(t->columns.count());
    if (!t->columns.push(arena, c)) [[unlikely]] return false;
  }
  *out = t;
  return true;
}

bool Changer::prepare(Statement* s, Resolver& resolver, Scope* outer, WithScope* with, Conflict from_outside, ChangePlan** out) {
  Arena& arena = resolver.arena();
  ChangePlan* p = arena.make<ChangePlan>();
  if (!p) [[unlikely]] return false;
  *out = p;
  p->kind = s->kind;
  p->on_conflict = from_outside != Conflict::Default ? from_outside : s->on_conflict;
  WithScope own;
  if (s->with) {
    if (!resolver.resolve_with(s->with, with, &own)) return false;
    with = &own;
  }
  switch (s->kind) {
    case StatementKind::Select:
      p->select = s->select;
      return resolver.resolve_select(s->select, outer, with);
    case StatementKind::Insert: return prepare_insert(s, resolver, outer, with, p);
    case StatementKind::Update: case StatementKind::Delete: return prepare_rows(s, resolver, outer, with, p);
    default: return fault_.set(Code::Error, "not a statement for a trigger");
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

bool Changer::prepare_insert(Statement* s, Resolver& resolver, Scope* outer, WithScope* with, ChangePlan* p) {
  Arena& arena = resolver.arena();
  Table* table;
  if (!resolver.find_table(s->target->schema, s->target->name, &table) || !check_target(table, TriggerEvent::Insert)) return false;
  p->table = table;
  if (table->view && !describe_view(table, resolver, &p->table)) return false;
  const Table& t = *p->table;
  p->fields = arena.make_array<int32_t>(t.columns.count());
  if (p->fields.size() != t.columns.count()) [[unlikely]] return false;
  for (int32_t& f : p->fields) f = -1;
  uint32_t wanted = 0;
  if (s->has_columns) {
    for (const Name& n : s->columns) {
      const int32_t at = t.find_column(n.text);
      const int32_t field = static_cast<int32_t>(wanted++);
      if (at >= 0) {
        if (t.columns[at].generated) return fault_.set(Code::Error, "cannot INSERT into generated column \"", t.columns[at].name, "\"");
        if (p->fields[at] < 0) p->fields[at] = field;
      } else if (is_rowid_name(n.text) && !t.without_rowid) {
        if (t.rowid_column < 0) p->rowid_field = field;
        else if (p->fields[t.rowid_column] < 0) p->fields[t.rowid_column] = field;
      } else if (!examining_) {
        String name(allocator_);
        if (!written_name(*s->target, &name)) [[unlikely]] return false;
        return fault_.set(Code::Error, "table ", name, " has no column named ", n.text);
      }
    }
  } else {
    for (uint32_t c = 0; c < t.columns.count(); ++c)
      if (!t.columns[c].generated) p->fields[c] = static_cast<int32_t>(wanted++);
  }
  if (t.rowid_column >= 0) p->rowid_field = p->fields[t.rowid_column];
  if (s->default_values) {
    p->defaults = true;
    for (int32_t& f : p->fields) f = -1;
    p->rowid_field = -1;
  } else {
    if (!resolver.resolve_select(s->select, outer, with)) return false;
    p->select = s->select;
    const uint32_t given = s->select->plan->parts[0]->result.count();
    if (given != wanted) {
      if (s->has_columns) return fault_.set(Code::Error, given, " values for ", wanted, " columns");
      String name(allocator_);
      if (!written_name(*s->target, &name)) [[unlikely]] return false;
      return fault_.set(Code::Error, "table ", name, " has ", wanted, " columns but ", given, " values were supplied");
    }
  }
  p->gather = p->select && (resolver.reads(table) || has_triggers(t, TriggerEvent::Insert));

  if (s->upserts.count()) {
    if (t.view) return fault_.set(Code::Error, "cannot UPSERT a view");
    SourceItem* excluded = arena.make<SourceItem>();
    if (!excluded) [[unlikely]] return false;
    s->target->table = p->table;
    excluded->alias = Name{"excluded", "excluded"};
    excluded->table = p->table;
    excluded->only_qualified = true;
    if ((s->target->cursor = resolver.new_cursor(s->target)) < 0 || (excluded->cursor = resolver.new_cursor(excluded)) < 0) [[unlikely]] return false;
    p->target = s->target;
    p->excluded_cursor = excluded->cursor;
    Scope scope;
    scope.outer = outer;
    scope.with = with;
    scope.depth = outer ? outer->depth + 1 : 0;
    if (!scope.items.push(arena, s->target) || !scope.items.push(arena, excluded)) [[unlikely]] return false;
    for (uint32_t i = 0; i < s->upserts.count(); ++i) {
      UpsertPlan* u = arena.make<UpsertPlan>();
      if (!u || !p->upserts.push(arena, u)) [[unlikely]] return false;
      if (!resolve_upsert(s->upserts[i], i + 1, s->upserts.count(), t, resolver, &scope, u)) return false;
    }
    if (p->select) p->gather = true;   // (its rows may come from what the UPDATE changes)
  }
  return prepare_returning(s, resolver, p);
}

bool Changer::resolve_upsert(Upsert* u, uint32_t number, uint32_t count, const Table& table, Resolver& resolver, Scope* scope, UpsertPlan* out) {
  Arena& arena = resolver.arena();
  out->nothing = u->nothing;
  if (u->target.empty()) {
    out->any = true;
  } else {
    Scope own;   // only the table itself
    if (!own.items.push(arena, scope->items[0])) [[unlikely]] return false;
    for (IndexedColumn& c : u->target)
      if (!resolver.resolve_scalar(c.expr, own)) return false;
    if (u->target_where && !resolver.resolve_scalar(u->target_where, own)) return false;
    const int32_t cursor = scope->items[0]->cursor;
    const auto plain = [](const Expr* e) {
      while (e->op == Op::Collate) e = e->left;
      return e;
    };
    const Expr* first = plain(u->target[0].expr);
    if (!table.without_rowid && u->target.count() == 1 && first->op == Op::Column && (first->column == kRowid || first->column == table.rowid_column)) out->rowid = true;
    for (const Index* i : table.indexes) {
      if (out->rowid || out->index || !i->unique || i->key_columns != u->target.count()) continue;
      if (i->where && (!u->target_where || !same_expression(i->where, u->target_where, kSelfCursor, cursor))) continue;
      bool all = true;
      for (uint32_t k = 0; k < i->key_columns && all; ++k) {
        bool found = false;
        for (const IndexedColumn& c : u->target) {
          const Expr* e = plain(c.expr);
          const Expr* own_expr = i->columns[k].expr;
          while (own_expr && own_expr->op == Op::Collate) own_expr = own_expr->left;
          found |= own_expr ? same_expression(own_expr, e, kSelfCursor, cursor) : e->op == Op::Column && e->column == i->columns[k].column;
        }
        all = found;
      }
      if (all) out->index = i;
    }
    if (!out->rowid && !out->index) {
      const char* suffix = number % 100 / 10 == 1 ? "th" : number % 10 == 1 ? "st" : number % 10 == 2 ? "nd" : number % 10 == 3 ? "rd" : "th";
      if (count == 1) return fault_.set(Code::Error, "ON CONFLICT clause does not match any PRIMARY KEY or UNIQUE constraint");
      return fault_.set(Code::Error, number, suffix, " ON CONFLICT clause does not match any PRIMARY KEY or UNIQUE constraint");
    }
  }
  if (u->nothing) return true;
  if (!prepare_set(u->set, table, resolver, scope, &out->set)) return false;
  if (u->where) {
    if (!resolver.resolve_scalar(u->where, *scope)) return false;
    out->where = u->where;
  }
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

// `scope`: where the values are resolved, or nullptr when that has been done.
bool Changer::prepare_set(const Vec<Assignment>& set, const Table& table, Resolver& resolver, Scope* scope, SetPlan* out) {
  Arena& arena = resolver.arena();
  out->changed = arena.make_array<bool>(table.columns.count());
  if (out->changed.size() != table.columns.count()) [[unlikely]] return false;
  for (const Assignment& a : set) {
    SetGroup g;
    g.value = a.value;
    g.width = a.columns.count();
    if (scope && !resolver.resolve(g.value, *scope)) return false;
    for (const Name& n : a.columns) {
      int32_t at = table.find_column(n.text);
      if (at < 0 && !examining_ && (!is_rowid_name(n.text) || table.without_rowid)) return fault_.set(Code::Error, "no such column: ", n.text);
      if (at >= 0 && table.columns[at].generated) return fault_.set(Code::Error, "cannot UPDATE generated column \"", table.columns[at].name, "\"");
      if (at < 0) at = kRowid;
      if (at == table.rowid_column) at = kRowid;
      if (at == kRowid) out->rowid = true;
      if (at >= 0) out->changed[at] = true;
      if (!g.columns.push(arena, at)) [[unlikely]] return false;
    }
    if (scope) {
      const uint32_t width = expression_width(g.value);
      if (width != g.width) {
        if (g.width == 1) return resolver.scalar(g.value);
        return fault_.set(Code::Error, g.width, " columns assigned ", width, " values");
      }
    }
    if (!out->groups.push(arena, g)) [[unlikely]] return false;
  }
  if (out->rowid && table.rowid_column >= 0) out->changed[table.rowid_column] = true;
  for (uint32_t c = 0; c < table.columns.count(); ++c) {
    out->changed[c] = out->changed[c] || table.columns[c].generated;
    out->key |= table.without_rowid && table.columns[c].primary && out->changed[c];
  }
  return true;
}

bool Changer::prepare_rows(Statement* s, Resolver& resolver, Scope* outer, WithScope* with, ChangePlan* p) {
  Arena& arena = resolver.arena();
  const bool update = s->kind == StatementKind::Update;
  Table* table;
  if (!resolver.find_table(s->target->schema, s->target->name, &table) || !check_target(table, update ? TriggerEvent::Update : TriggerEvent::Delete)) return false;
  p->table = table;
  if (table->view && !describe_view(table, resolver, &p->table)) return false;
  const Table& t = *p->table;
  p->target = s->target;
  p->from = s->from.count() > 0;
  // (a common table expression of the same name is not meant)
  if (s->target->schema.empty()) {
    const StringView db = engine_.database(table->database).name.view();
    s->target->schema = Name{db, db};
  }

  // A SELECT that finds the rows.
  Select* q = arena.make<Select>();
  if (!q || !q->from.push(arena, s->target)) [[unlikely]] return false;
  for (SourceItem* i : s->from)
    if (!q->from.push(arena, i)) [[unlikely]] return false;
  q->where = s->where;
  q->changing = true;
  q->order_by = s->order_by;
  q->limit = s->limit;
  q->offset = s->offset;
  const auto add = [&](Expr* e) {
    ResultColumn r;
    r.expr = e;
    return e && q->result.push(arena, r);
  };
  const auto key_column = [&](int32_t column) {
    Expr* e = make_expr(arena, Op::Column);
    if (!e) [[unlikely]] return false;
    e->cursor = kFirstItemCursor;
    e->column = column;
    return add(e);
  };
  if (t.view) {
    for (uint32_t c = 0; c < t.columns.count(); ++c)
      if (!key_column(static_cast<int32_t>(c))) [[unlikely]] return false;
  } else if (t.without_rowid) {
    for (uint32_t k = 0; k < t.primary->key_columns; ++k)
      if (!key_column(t.primary->columns[k].column)) [[unlikely]] return false;
  } else if (!key_column(kRowid)) {
    return false;
  }
  p->keys = q->result.count();
  if (update && p->from) {
    for (const Assignment& a : s->set) {
      const uint32_t width = a.columns.count();
      Expr* value = a.value;
      for (uint32_t k = 0; k < width; ++k) {
        if (width == 1) {
          if (!add(value)) [[unlikely]] return false;
        } else if (value->op == Op::Vector) {
          if (value->list.count() != width) return fault_.set(Code::Error, width, " columns assigned ", value->list.count(), " values");
          if (!add(value->list[k])) [[unlikely]] return false;
        } else if (value->op == Op::Subquery) {
          Expr* field = make_expr(arena, Op::Field, value);
          if (!field) [[unlikely]] return false;
          field->column = static_cast<int32_t>(k);
          if (!add(field)) [[unlikely]] return false;
        } else {
          return fault_.set(Code::Error, width, " columns assigned 1 values");
        }
      }
    }
  }
  if (!resolver.resolve_select(q, outer, with)) return false;
  p->select = q;
  if (update) {
    Scope scope;
    scope.outer = outer;
    scope.with = with;
    scope.depth = outer ? outer->depth + 1 : 0;
    scope.items = q->from;
    if (!prepare_set(s->set, t, resolver, p->from ? nullptr : &scope, &p->set)) return false;
    uint32_t field = p->keys;
    for (SetGroup& g : p->set.groups) {
      if (p->from && g.width > 1 && expression_width(g.value) != g.width) return fault_.set(Code::Error, g.width, " columns assigned ", expression_width(g.value), " values");
      g.field = field;
      field += g.width;
    }
  }
  if (!prepare_returning(s, resolver, p)) return false;
  p->everything = !update && !s->where && !s->limit && !s->has_returning && !t.view && !has_triggers(t, TriggerEvent::Delete) && !keys_matter(t, nullptr);
  return true;
}

bool Changer::prepare_returning(Statement* s, Resolver& resolver, ChangePlan* p) {
  if (!s->has_returning) return true;
  Arena& arena = resolver.arena();
  SourceItem* item = arena.make<SourceItem>();
  Scope scope;
  if (!item) [[unlikely]] return false;
  item->name = s->target->name;
  item->schema = s->target->schema;
  item->table = p->table;
  if ((item->cursor = resolver.new_cursor(item)) < 0 || !scope.items.push(arena, item)) [[unlikely]] return false;
  for (const ResultColumn& r : s->returning)
    if (r.star && !r.star_table.empty()) return fault_.set(Code::Error, "RETURNING may not use \"TABLE.*\" wildcards");
  if (!resolver.expand_result(&s->returning, scope, false)) return false;
  for (ResultColumn& r : s->returning)
    if (!resolver.resolve_scalar(r.expr, scope)) return false;
  Select named;
  named.result = s->returning;
  if (!resolver.name_results(&named)) [[unlikely]] return false;
  p->returning = named.result;
  p->has_returning = true;
  p->returning_cursor = item->cursor;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Triggers

bool Changer::resolve_trigger(Statement* s, Resolver& resolver, const Table* table, Conflict on_conflict, int32_t* new_cursor, int32_t* old_cursor, Vec<ChangePlan*>* steps) {
  Arena& arena = resolver.arena();
  Scope scope;
  const auto add = [&](const char* name, int32_t* cursor) {
    SourceItem* item = arena.make<SourceItem>();
    if (!item) [[unlikely]] return false;
    item->alias = Name{name, name};
    item->table = table;
    item->only_qualified = true;
    *cursor = item->cursor = resolver.new_cursor(item);
    return *cursor >= 0 && scope.items.push(arena, item);
  };
  if (s->event != TriggerEvent::Delete && !add("new", new_cursor)) [[unlikely]] return false;
  if (s->event != TriggerEvent::Insert && !add("old", old_cursor)) [[unlikely]] return false;
  ++engine_.trigger_depth_;
  bool ok = !s->when || resolver.resolve_scalar(s->when, scope);
  for (Statement* step : s->steps) {
    ChangePlan* p = nullptr;
    ok = ok && prepare(step, resolver, &scope, nullptr, on_conflict, &p) && steps->push(arena, p);
  }
  --engine_.trigger_depth_;
  return ok;
}

bool Changer::examine_trigger(const Trigger* trigger, const Table* table, Arena& arena, NameWatch* watch, Statement** out) {
  Parser parser(arena, fault_, engine_.stack(), trigger->sql);
  if (!parser.parse_statement(out)) return false;
  if (!*out || (*out)->kind != StatementKind::CreateTrigger) [[unlikely]] return fault_.corrupt();
  Program program;
  Resolver resolver(engine_, arena, fault_, program, trigger->database == 1 ? -1 : static_cast<int32_t>(trigger->database));
  const Table* t = table;
  if (table->view && !describe_view(table, resolver, &t)) return false;
  resolver.watch(watch);
  int32_t fresh, old;
  Vec<ChangePlan*> steps;
  examining_ = true;
  const bool ok = resolve_trigger(*out, resolver, t, Conflict::Default, &fresh, &old, &steps);
  examining_ = false;
  return ok;
}

bool Changer::compile_trigger(const Trigger* trigger, const Table* table, Conflict on_conflict, CompiledTrigger** out) {
  for (UniquePointer<CompiledTrigger>& t : engine_.triggers_)
    if (t->trigger == trigger && t->on_conflict == on_conflict) {
      *out = t.get();
      return true;
    }
  if (!engine_.stack().enough()) [[unlikely]] return fault_.set(Code::Error, "too many levels of trigger recursion");
  UniquePointer<CompiledTrigger> made = UniquePointer<CompiledTrigger>::make(allocator_, allocator_);
  if (!made) [[unlikely]] return false;
  CompiledTrigger& c = *made;
  c.trigger = trigger;
  c.table = table;
  c.on_conflict = on_conflict;
  if (table->view) {   // (what describes the view may go before the trigger does)
    Table* copy = c.arena.make<Table>(*table);
    Vec<Column> columns;
    if (!copy) [[unlikely]] return false;
    for (const Column& column : table->columns)
      if (!columns.push(c.arena, column)) [[unlikely]] return false;
    copy->columns = columns;
    c.table = copy;
  }
  Parser parser(c.arena, fault_, engine_.stack(), trigger->sql);
  Statement* s = nullptr;
  if (!parser.parse_statement(&s)) return false;
  if (!s || s->kind != StatementKind::CreateTrigger) [[unlikely]] return fault_.corrupt();
  Resolver resolver(engine_, c.arena, fault_, c.program, trigger->database == 1 ? -1 : static_cast<int32_t>(trigger->database));
  if (!resolve_trigger(s, resolver, c.table, on_conflict, &c.new_cursor, &c.old_cursor, &c.steps)) return false;
  c.when = s->when;
  *out = made.get();
  return engine_.triggers_.push_back(util::move(made));
}

bool Changer::compile_search(const ForeignKey* key, const ParentKey& parent, ChildSearch** out) {
  for (UniquePointer<ChildSearch>& s : searches_)
    if (s->key == key) {
      *out = s.get();
      return true;
    }
  UniquePointer<ChildSearch> made = UniquePointer<ChildSearch>::make(allocator_, allocator_);
  if (!made) [[unlikely]] return false;
  ChildSearch& c = *made;
  c.key = key;
  Resolver resolver(engine_, c.arena, fault_, c.program);
  SourceItem* row = c.arena.make<SourceItem>();
  SourceItem* child = c.arena.make<SourceItem>();
  Select* q = c.arena.make<Select>();
  if (!row || !child || !q) [[unlikely]] return false;
  row->alias = Name{"parent", "parent"};
  row->table = parent.table;
  row->only_qualified = true;
  if ((row->cursor = c.parent_cursor = resolver.new_cursor(row)) < 0) [[unlikely]] return false;
  Scope scope;
  if (!scope.items.push(c.arena, row)) [[unlikely]] return false;
  child->name = Name{key->table->name, key->table->name};
  const StringView db = engine_.database(key->table->database).name.view();
  child->schema = Name{db, db};
  if (!q->from.push(c.arena, child)) [[unlikely]] return false;
  for (uint32_t i = 0; i < key->columns.count(); ++i) {
    int32_t column = kRowid;
    for (uint32_t k = 0; parent.index && k < parent.order.count(); ++k)
      if (parent.order[k] == static_cast<int32_t>(i)) column = parent.index->columns[k].column;
    if (!c.parent_columns.push(c.arena, column)) [[unlikely]] return false;
    Expr* of_parent = make_expr(c.arena, Op::Column);
    Expr* of_child = make_expr(c.arena, Op::Column);
    if (!of_parent || !of_child) [[unlikely]] return false;
    of_parent->cursor = row->cursor;
    of_parent->column = column;
    of_parent->of_table = parent.table;
    of_parent->affinity = column < 0 ? Affinity::Integer : parent.table->columns[column].affinity;
    of_parent->collation = column < 0 ? Collation::Binary : parent.table->columns[column].collation;
    of_child->cursor = kFirstItemCursor;
    of_child->column = key->columns[i];
    Expr* equal = make_expr(c.arena, Op::Equal, of_parent, of_child);
    q->where = q->where ? make_expr(c.arena, Op::And, q->where, equal) : equal;
    if (!equal || !q->where) [[unlikely]] return false;
  }
  const auto add = [&](int32_t column) {
    ResultColumn r;
    r.expr = make_expr(c.arena, Op::Column);
    if (!r.expr) [[unlikely]] return false;
    r.expr->cursor = kFirstItemCursor;
    r.expr->column = column;
    return q->result.push(c.arena, r);
  };
  if (!key->table->without_rowid) {
    if (!add(kRowid)) [[unlikely]] return false;
  } else {
    for (uint32_t k = 0; k < key->table->primary->key_columns; ++k)
      if (!add(key->table->primary->columns[k].column)) [[unlikely]] return false;
  }
  if (!resolver.resolve_select(q, &scope, nullptr)) return false;
  c.select = q;
  *out = made.get();
  return searches_.push_back(util::move(made));
}

}  // namespace database::sqlite
