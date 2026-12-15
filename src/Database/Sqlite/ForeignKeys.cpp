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

// Foreign keys: violations are counted while a statement runs and have to be gone at its end (or, for deferred keys, at the end of the transaction).
#include "Database/Sqlite/Change.hpp"
#include "Database/Sqlite/Numeric.hpp"

namespace database::sqlite {

int64_t& Changer::violations_of(const ForeignKey& key) {
  return key.deferred || engine_.settings().defer_foreign_keys ? engine_.deferred_violations_ : engine_.violations_;
}

bool Changer::child_changed(const ForeignKey& key, const SetPlan& set) {
  for (int32_t c : key.columns)
    if (set.changed[static_cast<uint64_t>(c)] || (set.rowid && c == key.table->rowid_column)) return true;
  return false;
}

bool Changer::parent_changed(const ParentKey& parent, const SetPlan& set) {
  if (!parent.index) return set.rowid;
  for (uint32_t i = 0; i < parent.index->key_columns; ++i) {
    const int32_t c = parent.index->columns[i].column;
    if (c >= 0 && (set.changed[static_cast<uint64_t>(c)] || (set.rowid && c == parent.table->rowid_column))) return true;
  }
  return false;
}

// Calls each(key) for the foreign keys that point to a table.
template <class Each>
bool Changer::for_references(const Table& table, Each&& each) {
  for (const Table* t : engine_.database(table.database).schema.tables)
    for (const ForeignKey* key : t->foreign_keys)
      if (same_name(key->parent, table.name) && !each(*key)) return false;
  return true;
}

bool Changer::keys_matter(const Table& table, const SetPlan* set) {
  if (!engine_.settings().foreign_keys || table.view) return false;
  for (const ForeignKey* key : table.foreign_keys)
    if (!set || same_name(key->parent, table.name) || child_changed(*key, *set)) return true;
  return !for_references(table, [](const ForeignKey&) { return false; });
}

// The key of the parent that a foreign key means: its rowid, or a unique index of just these columns.
bool Changer::find_parent_key(const ForeignKey& key, ParentKey* out, bool* found) {
  for (const KnownParent& known : parents_) {
    if (known.key != &key) continue;
    *out = known.parent;
    *found = known.found;
    return true;
  }
  if (!search_parent_key(key, out, found)) return false;
  return parents_.push(arena_, KnownParent{&key, *out, *found});
}

// Whether an UPDATE can delete other rows, because they are in the way of a key.
bool Changer::may_replace(const Table& t, const SetPlan& set, Conflict how) {
  const auto replaces = [&](Conflict own) { return (how == Conflict::Default ? own : how) == Conflict::Replace; };
  if (set.rowid && replaces(t.rowid_conflict)) return true;
  for (const Index* i : t.indexes) {
    if (!i->unique || !replaces(i->on_conflict)) continue;
    bool touched = set.rowid;
    const auto look = [&](Expr* e) {
      touched |= e->op == Op::Column && (e->column >= 0 ? set.changed[static_cast<uint64_t>(e->column)] : set.rowid);
      return true;
    };
    for (uint32_t k = 0; k < i->key_columns; ++k) {   // (the others are there to find the row)
      const IndexColumn& c = i->columns[k];
      touched |= c.column >= 0 && set.changed[static_cast<uint64_t>(c.column)];
      walk(c.expr, look);
    }
    walk(i->where, look);
    if (touched) return true;
  }
  return false;
}

bool Changer::check_key_shapes(ChangePlan& plan) {
  if (!plan.table || keys_only_) return true;
  const Table& t = *plan.table;
  const SetPlan* set = plan.kind == StatementKind::Update ? &plan.set : nullptr;
  if (set && may_replace(t, *set, plan.on_conflict)) set = nullptr;
  if (!keys_matter(t, set)) return true;
  for (const ForeignKey* key : t.foreign_keys) {
    if (set && !same_name(key->parent, t.name) && !child_changed(*key, *set)) continue;
    ParentKey parent;
    bool found;
    if (!find_parent_key(*key, &parent, &found)) return false;
    if (!parent.table) return fault_.set(Code::Error, "no such table: ", engine_.database(t.database).name.view(), ".", key->parent);
  }
  return for_references(t, [&](const ForeignKey& key) {
    ParentKey parent;
    bool found;
    return find_parent_key(key, &parent, &found);
  });
}

bool Changer::search_parent_key(const ForeignKey& key, ParentKey* out, bool* found) {
  *out = ParentKey();
  *found = false;
  const Table* parent = engine_.database(key.table->database).schema.find_table(key.parent);
  if (!parent) return true;
  out->table = parent;
  const uint32_t n = key.columns.count();
  const auto name = [&](uint32_t i) { return key.parent_columns.empty() ? StringView() : key.parent_columns[i]; };
  if (n == 1 && parent->rowid_column >= 0 && (key.parent_columns.empty() || same_name(name(0), parent->columns[parent->rowid_column].name))) {
    *found = true;
    return true;
  }
  for (const Index* i : parent->indexes) {
    if (!i->unique || i->key_columns != n || i->where) continue;
    Vec<int32_t> order;
    if (key.parent_columns.empty()) {
      if (i->origin != 'p') continue;
      for (uint32_t k = 0; k < n; ++k)
        if (!order.push(arena_, static_cast<int32_t>(k))) [[unlikely]] return false;
    } else {
      bool all = true;
      for (uint32_t k = 0; k < n && all; ++k) {
        const int32_t c = i->columns[k].column;
        if (c < 0 || parent->columns[c].collation != i->columns[k].collation) {
          all = false;
          break;
        }
        int32_t which = -1;
        for (uint32_t x = 0; x < n && which < 0; ++x)
          if (same_name(name(x), parent->columns[c].name)) which = static_cast<int32_t>(x);
        all = which >= 0;
        if (all && !order.push(arena_, which)) [[unlikely]] return false;
      }
      if (!all) continue;
    }
    out->index = i;
    out->order = order;
    *found = true;
    return true;
  }
  if (keys_only_) return true;
  return fault_.set(Code::Error, "foreign key mismatch - \"", key.table->name, "\" referencing \"", key.parent, "\"");
}

bool Changer::has_parent(const ForeignKey& key, const ParentKey& parent, const RowImage& row, bool* applies, bool* there) {
  *applies = true;
  *there = false;
  for (int32_t c : key.columns)
    if (row.values[static_cast<uint64_t>(c)].is_null()) {
      *applies = false;
      return true;
    }
  AttachedDatabase& db = engine_.database(parent.table->database);
  Cursor cursor(db.tree);
  if (!parent.index) {
    Value v = row.values[static_cast<uint64_t>(key.columns[0])];
    if (v.is_text()) apply_comparison_numeric(&v);
    if (v.type() == ValueType::Real && real_is_integer(v.real(), real_to_integer(v.real()))) v.set_integer(real_to_integer(v.real()));
    if (v.type() != ValueType::Integer) return true;
    cursor.open(parent.table->root, nullptr);
    return cursor.find_rowid(v.integer(), there);
  }
  List<Value> probe(allocator_);
  for (uint32_t k = 0; k < parent.order.count(); ++k) {
    Value v = row.values[static_cast<uint64_t>(key.columns[parent.order[k]])];
    const int32_t c = parent.index->columns[k].column;
    if (c >= 0 && !apply_affinity(allocator_, &v, parent.table->columns[c].affinity)) [[unlikely]] return false;
    if (!probe.push_back(util::move(v))) [[unlikely]] return false;
  }
  const KeyInfo info = parent.index->key_info(db.tree.encoding());
  cursor.open(parent.index->root, &info);
  int c = 1;
  if (!cursor.seek_key(probe.view()) || (cursor.valid() && !cursor.compare(probe.view(), &c))) return false;
  *there = c == 0;
  return true;
}

// The keys of the rows that point to `row` of the parent.
bool Changer::for_children(ChildSearch& search, RowImage& row, List<UniquePointer<RowKey>>* out) {
  struct Keys final : RowSink {
    Keys(allocators::IAllocator& allocator, const Table& table, List<UniquePointer<RowKey>>* out) : allocator(allocator), table(table), out(out) {}
    allocators::IAllocator& allocator;
    const Table& table;
    List<UniquePointer<RowKey>>* out;
    Flow row(ArrayView<const Value> values) override {
      UniquePointer<RowKey> key = UniquePointer<RowKey>::make(allocator, allocator);
      if (!key) [[unlikely]] return Flow::Fail;
      if (!table.without_rowid) {
        key->rowid = values[0].integer();
      } else {
        for (const Value& v : values) {
          Value copy = v;
          if (!copy.own(allocator) || !key->values.push_back(util::move(copy))) [[unlikely]] return Flow::Fail;
        }
      }
      return out->push_back(util::move(key)) ? Flow::Go : Flow::Fail;
    }
  } keys(allocator_, *search.key->table, out);
  Frame frame(engine_, search.arena, search.program);
  Source* parent = frame.source(search.parent_cursor);
  if (!parent) [[unlikely]] return false;
  parent->set_table(row.source.table());
  parent->set_values(row.values.view());
  if (!row.source.table()->without_rowid) parent->set_rowid(row.rowid);
  return frame.run(search.select, keys) != Flow::Fail;
}

bool Changer::check_keys(const Table& t, RowImage* old, RowImage* fresh, const SetPlan* set) {
  const int64_t by = fresh ? 1 : -1;
  RowImage& row = fresh ? *fresh : *old;
  // As a child: does the parent of the row exist?
  for (const ForeignKey* key : t.foreign_keys) {
    const bool own = same_name(key->parent, t.name);
    if (set && !own && !child_changed(*key, *set)) continue;
    ParentKey parent;
    bool found;
    if (!find_parent_key(*key, &parent, &found)) return false;
    if (!parent.table) {
      if (!keys_only_) return fault_.set(Code::Error, "no such table: ", engine_.database(t.database).name.view(), ".", key->parent);
      bool applies = true;
      for (int32_t c : key->columns) applies &= !row.values[static_cast<uint64_t>(c)].is_null();
      if (applies) --violations_of(*key);
      continue;
    }
    if (!found) continue;
    if (by < 0 && violations_of(*key) == 0) continue;
    bool applies, there;
    if (!has_parent(*key, parent, row, &applies, &there)) return false;
    if (!applies || there) continue;
    if (own && by > 0) {   // is it its own parent?
      bool itself = true;
      for (uint32_t k = 0; k < key->columns.count() && itself; ++k) {
        const uint32_t which = parent.index ? static_cast<uint32_t>(parent.order[k]) : 0;
        const int32_t c = parent.index ? parent.index->columns[k].column : kRowid;
        const Value other = c < 0 ? Value::of(row.rowid) : row.values[static_cast<uint64_t>(c)];
        itself = !other.is_null() && compare_values(row.values[static_cast<uint64_t>(key->columns[which])], other, c < 0 ? Collation::Binary : t.columns[c].collation, engine_.encoding()) == 0;
      }
      if (itself) continue;
    }
    violations_of(*key) += by;
  }
  // As a parent: which rows lose it or find it?
  return for_references(t, [&](const ForeignKey& key) {
    ParentKey parent;
    bool found;
    if (!find_parent_key(key, &parent, &found)) return false;
    if (!found || (set && !parent_changed(parent, *set))) return true;
    if (by > 0 && violations_of(key) == 0) return true;
    ChildSearch* search;
    if (!compile_search(&key, parent, &search)) return false;
    List<UniquePointer<RowKey>> children(allocator_);
    if (!for_children(*search, row, &children)) return false;
    RowKey own(allocator_);
    if (key.table == &t && !copy_key(t, row, &own)) [[unlikely]] return false;
    for (const UniquePointer<RowKey>& child : children) {
      if (by < 0 && key.table == &t && same_key(t, *child, own)) continue;
      violations_of(key) -= by;
    }
    return true;
  });
}

bool Changer::act_on_children(const Table& t, RowImage& old, RowImage* fresh, const SetPlan* set) {
  using Action = ForeignKeyDef::Action;
  return for_references(t, [&](const ForeignKey& key) {
    const Action action = fresh ? key.on_update : key.on_delete;
    if (action == Action::NoAction || (action == Action::Restrict && engine_.settings().defer_foreign_keys)) return true;
    ParentKey parent;
    bool found;
    if (!find_parent_key(key, &parent, &found)) return false;
    if (!found || (set && !parent_changed(parent, *set))) return true;
    ChildSearch* search;
    if (!compile_search(&key, parent, &search)) return false;
    const auto parent_value = [](const RowImage& row, int32_t column) { return column < 0 ? Value::of(row.rowid) : row.values[static_cast<uint64_t>(column)]; };
    if (fresh) {
      bool same = true;
      for (int32_t c : search->parent_columns) {
        const Value a = parent_value(old, c), b = parent_value(*fresh, c);
        same = same && compare_values(a, b, c < 0 ? Collation::Binary : t.columns[c].collation, engine_.encoding()) == 0;
      }
      if (same) return true;
    }
    List<UniquePointer<RowKey>> children(allocator_);
    if (!for_children(*search, old, &children)) return false;
    if (children.empty()) return true;
    if (action == Action::Restrict) return violated(Conflict::Abort, Code::ConstraintTrigger, "FOREIGN KEY constraint failed");
    if (engine_.trigger_depth_ >= 1000 || !engine_.stack().enough()) return fault_.set(Code::Error, "too many levels of trigger recursion");
    const Table& child = *key.table;
    if (search->set.groups.empty()) {
      SetPlan& s = search->set;
      SetGroup g;
      s.changed = search->arena.make_array<bool>(child.columns.count());
      if (s.changed.size() != child.columns.count()) [[unlikely]] return false;
      for (int32_t c : key.columns) {
        s.changed[static_cast<uint64_t>(c)] = true;
        s.rowid |= c == child.rowid_column;
        s.key |= child.without_rowid && child.columns[c].primary;
        if (!g.columns.push(search->arena, c == child.rowid_column ? kRowid : c)) [[unlikely]] return false;
      }
      for (uint32_t c = 0; c < child.columns.count(); ++c) s.changed[c] = s.changed[c] || child.columns[c].generated;
      if (!s.groups.push(search->arena, g)) [[unlikely]] return false;
    }
    struct Acting final : IFill {
      Acting(Changer& changer, const ForeignKey& key, const ChildSearch& search, Action action, RowImage* parent) : changer(changer), key(key), search(search), action(action), parent(parent) {}
      Changer& changer;
      const ForeignKey& key;
      const ChildSearch& search;
      Action action;
      RowImage* parent;
      bool fill(RowImage&, RowImage& row, Value* rowid, bool*) override {
        for (uint32_t i = 0; i < key.columns.count(); ++i) {
          const int32_t c = key.columns[i];
          Value v;
          if (action == Action::Cascade) {
            const int32_t from = search.parent_columns[i];
            v = from < 0 ? Value::of(parent->rowid) : parent->values[static_cast<uint64_t>(from)];
          } else if (action == Action::SetDefault && key.table->columns[c].default_expr) {
            if (!changer.plain_.eval(key.table->columns[c].default_expr, &v)) return false;
          }
          if (c == key.table->rowid_column) *rowid = v;
          else row.values[static_cast<uint64_t>(c)] = v;
        }
        return true;
      }
    } acting(*this, key, *search, action, fresh);
    if (!engine_.start_writing(child.database)) return false;
    ++engine_.trigger_depth_;
    bool ok = true;
    for (const UniquePointer<RowKey>& row : children) {
      ok = !fresh && action == Action::Cascade ? delete_row(child, *row, Conflict::Default, nullptr, nullptr, true, true)
                                               : update_row(child, *row, search->set, Conflict::Abort, acting, nullptr, nullptr);
      if (!ok) break;
    }
    --engine_.trigger_depth_;
    return ok;
  });
}

bool Changer::empty_for_drop(const Table* table) {
  const Settings& settings = engine_.settings();
  if (!settings.foreign_keys || table->view || table->virtual_table) return true;
  if (for_references(*table, [](const ForeignKey&) { return false; })) {
    bool deferred = false;
    for (const ForeignKey* key : table->foreign_keys) deferred |= key->deferred || settings.defer_foreign_keys;
    if (!deferred || engine_.deferred_violations_ == 0) return true;
  }
  if (!engine_.start_writing(table->database)) return false;
  keys_only_ = true;
  bool ok = true;
  List<UniquePointer<RowKey>> rows(allocator_);
  {
    AttachedDatabase& db = engine_.database(table->database);
    KeyInfo info;
    if (table->without_rowid) info = table->primary->key_info(db.tree.encoding());
    Cursor cursor(db.tree);
    cursor.open(table->root, table->without_rowid ? &info : nullptr);
    RowImage row(allocator_);
    ok = cursor.first();
    while (ok && cursor.valid()) {
      UniquePointer<RowKey> key = UniquePointer<RowKey>::make(allocator_, allocator_);
      ok = key && read_row(*table, cursor, &row) && copy_key(*table, row, key.get()) && rows.push_back(util::move(key)) && cursor.next();
    }
  }
  for (const UniquePointer<RowKey>& row : rows) ok = ok && delete_row(*table, *row, Conflict::Abort, nullptr, nullptr, false, false);
  keys_only_ = false;
  if (!ok) return false;
  if (engine_.violations_ > 0 && !settings.defer_foreign_keys) return fault_.set(Code::ConstraintForeignKey, "FOREIGN KEY constraint failed");
  return true;
}

}  // namespace database::sqlite
