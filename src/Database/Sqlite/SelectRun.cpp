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

#include "Database/Sqlite/SelectRun.hpp"
#include "Database/Sqlite/Engine.hpp"
#include "Database/Sqlite/Numeric.hpp"
#include "Database/Sqlite/Resolver.hpp"
#include "Database/Sqlite/Sort.hpp"

namespace database::sqlite {

SelectRun::SelectRun(Frame& frame, Select* s, RowSink& sink)
    : frame_(frame), allocator_(frame.allocator()), engine_(frame.engine()), fault_(frame.fault()), s_(s), plan_(s->plan), sink_(sink), levels_(allocator_), probe_(allocator_),
      groups_(allocator_), group_values_(allocator_), window_rows_(allocator_), result_(allocator_) {}

bool SelectRun::all_hold(const Vec<Expr*>& conditions, bool* out) {
  *out = true;
  for (const Expr* e : conditions) {
    if (!frame_.holds(e, out)) return false;
    if (!*out) return true;
  }
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The loops over the tables

Flow SelectRun::next_level(uint32_t n) { return n + 1 == plan_->levels.count() ? joined_row() : loop(n + 1); }

bool SelectRun::row_key(uint32_t n, List<Value>* key) {
  const Level& level = plan_->levels[n];
  Source& source = *frame_.source(level.item->cursor);
  if (level.item->table && level.item->table->without_rowid) {
    const Index& primary = *level.item->table->primary;
    if (!key->resize(primary.key_columns)) [[unlikely]] return false;
    for (uint32_t i = 0; i < primary.key_columns; ++i)
      if (!source.column(frame_, primary.columns[i].column, &(*key)[i])) return false;
    return true;
  }
  int64_t id;
  if (!key->resize(1) || !source.rowid(engine_, &id)) return false;
  (*key)[0].set_integer(id);
  return true;
}

// A row of table n is there: goes on with the tables further in if it fits.
Flow SelectRun::visit(uint32_t n, bool* matched) {
  if (engine_.cancelled()) [[unlikely]] return fault_.set(Code::Interrupt, "interrupted"), Flow::Fail;
  const Level& level = plan_->levels[n];
  bool yes;
  if (level.match.count()) {
    if (!all_hold(level.match, &yes)) return Flow::Fail;
    if (!yes) return Flow::Go;
  }
  *matched = true;
  if (level.right) {
    List<Value> key(allocator_);
    bool added;
    if (!row_key(n, &key) || !levels_[n]->matched->add(key.view(), nullptr, &added)) [[unlikely]] return Flow::Fail;
  }
  if (level.filter.count()) {
    if (!all_hold(level.filter, &yes)) return Flow::Fail;
    if (!yes) return Flow::Go;
  }
  return next_level(n);
}

Flow SelectRun::loop(uint32_t n) {
  if (!engine_.stack().enough()) [[unlikely]] return fault_.set(Code::Error, "parser stack overflow"), Flow::Fail;
  const Level& level = plan_->levels[n];
  Source* source = frame_.source(level.item->cursor);
  if (!source) [[unlikely]] return Flow::Fail;
  source->null_row = false;
  bool matched = false;
  Flow flow = Flow::Go;
  switch (level.path) {
    case Path::Scan: flow = read_table(n, &matched); break;
    case Path::Rowid: flow = read_rowids(n, &matched); break;
    case Path::Index:
      if (!source->open_table(engine_, level.item->table, level.index)) return Flow::Fail;
      if (!probe_.resize(0)) return Flow::Fail;
      flow = read_index(n, 0, &matched);
      break;
    case Path::Stream: {
      struct Pass final : RowSink {
        Pass(SelectRun& run, uint32_t n, Source& source, bool* matched) : run(run), n(n), source(source), matched(matched) {}
        SelectRun& run;
        uint32_t n;
        Source& source;
        bool* matched;
        Flow row(ArrayView<const Value> values) override {
          source.set_values(values);
          return run.visit(n, matched);
        }
      } pass(*this, n, *source, &matched);
      source->reset();
      flow = frame_.run(level.item->select, pass);
      break;
    }
    case Path::Rows: flow = read_rows(n, &matched); break;
    case Path::Hash: flow = read_hash(n, &matched); break;
    case Path::Recursive: {
      const SelectState* state = frame_.select_state(level.item->recursion->plan->id);
      if (!state) [[unlikely]] return Flow::Fail;
      source->reset();
      source->set_packed(state->current);
      flow = visit(n, &matched);
      break;
    }
    case Path::Function: flow = read_function(n, &matched); break;
  }
  if (flow != Flow::Go) return flow;
  if (level.left && !matched) {
    source->null_row = true;
    bool yes;
    if (!all_hold(level.filter, &yes)) return Flow::Fail;
    if (yes) flow = next_level(n);
    source->null_row = false;
  }
  return flow;
}

Flow SelectRun::read_table(uint32_t n, bool* matched) {
  const Level& level = plan_->levels[n];
  Source& source = *frame_.source(level.item->cursor);
  if (!source.open_table(engine_, level.item->table, nullptr)) return Flow::Fail;
  Cursor& cursor = source.cursor();
  if (level.item->table->builtin == Builtin::Schema && engine_.database(level.item->table->database).pager.page_count() == 0) return Flow::Go;
  if (level.backwards ? !cursor.last() : !cursor.first()) return Flow::Fail;
  while (cursor.valid()) {
    const Flow flow = visit(n, matched);
    if (flow != Flow::Go) return flow;
    if (level.backwards ? !cursor.previous() : !cursor.next()) return Flow::Fail;
  }
  return Flow::Go;
}

Flow SelectRun::read_rowids(uint32_t n, bool* matched) {
  const Level& level = plan_->levels[n];
  Source& source = *frame_.source(level.item->cursor);
  if (!source.open_table(engine_, level.item->table, nullptr)) return Flow::Fail;
  Cursor& cursor = source.cursor();
  const auto as_rowid = [](const Value& v, int64_t* id) {
    if (v.type() == ValueType::Integer) *id = v.integer();
    else if (v.type() == ValueType::Real && real_is_integer(v.real(), real_to_integer(v.real()))) *id = real_to_integer(v.real());
    else return false;
    return true;
  };
  if (level.equal.count()) {
    const KeyPart& part = level.equal[0];
    const auto look = [&](Value& v) -> Flow {
      int64_t id;
      bool found;
      if (!prepare_comparison(allocator_, part.affinity, &v, &v)) [[unlikely]] return Flow::Fail;
      if (!as_rowid(v, &id)) return Flow::Go;
      if (!cursor.find_rowid(id, &found)) return Flow::Fail;
      return found ? visit(n, matched) : Flow::Go;
    };
    Value v;
    if (!part.in) return frame_.eval(part.value, &v) ? look(v) : Flow::Fail;
    RowSet* set;
    UniquePointer<RowSet> keep;
    if (!frame_.in_values(part.in, &set, &keep)) return Flow::Fail;
    for (uint64_t i = 0; i < set->entries().count(); ++i) {
      set->entries()[i].row[0].load(&v);
      const Flow flow = look(v);
      if (flow != Flow::Go) return flow;
    }
    return Flow::Go;
  }
  // A range: its ends are made whole numbers.
  int64_t low = INT64_MIN, high = INT64_MAX;
  for (uint32_t end = 0; end < 2; ++end) {
    const Expr* e = end ? level.high : level.low;
    if (!e) continue;
    Value v;
    if (!frame_.eval(e, &v) || !prepare_comparison(allocator_, end ? level.high_affinity : level.low_affinity, &v, &v)) return Flow::Fail;
    if (v.is_null()) return Flow::Go;
    const bool inclusive = end ? level.high_inclusive : level.low_inclusive;
    if (v.has_bytes()) {   // all texts and blobs come after all numbers
      if (!end) return Flow::Go;
      continue;
    }
    int64_t id;
    if (v.type() == ValueType::Integer) {
      id = v.integer();
      if (!inclusive) {
        if (id == (end ? INT64_MIN : INT64_MAX)) return Flow::Go;
        id += end ? -1 : 1;
      }
    } else {
      const double r = v.real();
      id = real_to_integer(r);
      if (compare_integer_real(INT64_MAX, r) < 0) {
        if (!end) return Flow::Go;
        continue;
      }
      if (compare_integer_real(INT64_MIN, r) > 0) {
        if (end) return Flow::Go;
        continue;
      }
      const int c = compare_integer_real(id, r);   // (id is r without its fraction)
      if (end ? c > 0 || (c == 0 && !inclusive) : c < 0 || (c == 0 && !inclusive)) {
        if (id == (end ? INT64_MIN : INT64_MAX)) return Flow::Go;
        id += end ? -1 : 1;
      }
    }
    (end ? high : low) = id;
  }
  if (low > high) return Flow::Go;
  if (level.backwards) {
    if (!cursor.seek_rowid(high, true) || !cursor.step_back()) return Flow::Fail;
  } else if (!cursor.seek_rowid(low)) {
    return Flow::Fail;
  }
  while (cursor.valid()) {
    int64_t id;
    if (!cursor.rowid(&id)) return Flow::Fail;
    if (level.backwards ? id < low : id > high) break;
    const Flow flow = visit(n, matched);
    if (flow != Flow::Go) return flow;
    if (level.backwards ? !cursor.previous() : !cursor.next()) return Flow::Fail;
  }
  return Flow::Go;
}

Flow SelectRun::read_index(uint32_t n, uint32_t part, bool* matched) {
  const Level& level = plan_->levels[n];
  Source& source = *frame_.source(level.item->cursor);
  // (probe_ is used by the loops further in too: what this one needs is put back after each row)
  if (part < level.equal.count()) {
    const KeyPart& key = level.equal[part];
    Value v;
    if (!key.in) {
      if (!frame_.eval(key.value, &v) || !prepare_comparison(allocator_, key.affinity, &v, &v) || !v.own(allocator_)) return Flow::Fail;
      if (v.is_null() && !key.matches_null) return Flow::Go;
      if (!probe_.push_back(v)) [[unlikely]] return Flow::Fail;
      const Flow flow = read_index(n, part + 1, matched);
      if (flow == Flow::Go) (void)probe_.resize(part);
      return flow;
    }
    RowSet* set;
    UniquePointer<RowSet> keep;
    if (!frame_.in_values(key.in, &set, &keep)) return Flow::Fail;
    for (uint64_t i = 0; i < set->entries().count(); ++i) {
      set->entries()[i].row[0].load(&v);
      if (!v.own(allocator_) || !probe_.push_back(v)) [[unlikely]] return Flow::Fail;
      const Flow flow = read_index(n, part + 1, matched);
      if (flow != Flow::Go) return flow;
      if (!probe_.resize(part)) [[unlikely]] return Flow::Fail;
    }
    return Flow::Go;
  }

  // The ends of the range in the order of the index: `near_end` is where its entries begin.
  struct End {
    List<Value> key;
    bool given = false, inclusive = true;
    explicit End(allocators::IAllocator& allocator) : key(allocator) {}
  } ends[2] = {End(allocator_), End(allocator_)};
  const uint32_t fields = level.equal.count();
  const bool ranged = level.low || level.high;
  const bool descending = ranged && level.index->columns[fields].descending;
  for (uint32_t i = 0; i < 2; ++i) {
    End& end = ends[descending ? 1 - i : i];
    for (const Value& v : probe_)
      if (!end.key.push_back(v)) [[unlikely]] return Flow::Fail;
    end.given = fields > 0;
    const Expr* e = i ? level.high : level.low;
    if (!ranged || (i == 1 && !e)) continue;
    Value v;
    if (e) {
      if (!frame_.eval(e, &v) || !prepare_comparison(allocator_, i ? level.high_affinity : level.low_affinity, &v, &v) || !v.own(allocator_)) return Flow::Fail;
      if (v.is_null()) return Flow::Go;
      end.inclusive = i ? level.high_inclusive : level.low_inclusive;
    } else {
      end.inclusive = false;   // NULLs are in no range
    }
    end.given = true;
    if (!end.key.push_back(v)) [[unlikely]] return Flow::Fail;
  }
  const bool in_index = !level.index->primary_tree;
  Cursor& cursor = in_index ? source.index_cursor() : source.cursor();
  const End& from = ends[level.backwards ? 1 : 0];
  const End& to = ends[level.backwards ? 0 : 1];
  if (level.backwards) {
    if (from.given ? !cursor.seek_key(from.key.view(), from.inclusive) || !cursor.step_back() : !cursor.last()) return Flow::Fail;
  } else if (from.given ? !cursor.seek_key(from.key.view(), !from.inclusive) : !cursor.first()) {
    return Flow::Fail;
  }
  while (cursor.valid()) {
    if (to.given) {
      int c;
      if (!cursor.compare(to.key.view(), &c)) return Flow::Fail;
      if (level.backwards ? c < 0 || (c == 0 && !to.inclusive) : c > 0 || (c == 0 && !to.inclusive)) break;
    }
    source.moved();
    const Flow flow = visit(n, matched);
    if (flow != Flow::Go) return flow;
    if (level.backwards ? !cursor.previous() : !cursor.next()) return Flow::Fail;
  }
  if (!probe_.resize(0)) return Flow::Fail;
  for (uint32_t i = 0; i < fields; ++i)
    if (!probe_.push_back(ends[0].key[i])) [[unlikely]] return Flow::Fail;
  return Flow::Go;
}

Flow SelectRun::read_rows(uint32_t n, bool* matched) {
  const Level& level = plan_->levels[n];
  Source& source = *frame_.source(level.item->cursor);
  Select* select = level.item->select;
  SelectState* state = frame_.select_state(select->plan->id);
  if (!state) [[unlikely]] return Flow::Fail;
  if ((!state->rows_ready || select->plan->correlated) && !frame_.keep_rows(select, state)) return Flow::Fail;
  source.reset();
  for (uint64_t i = 0; i < state->rows.count(); ++i) {
    source.set_packed(ArrayView<const Packed>(state->rows[i].data(), state->rows[i].size()));
    if (level.right) source.set_rowid(static_cast<int64_t>(i));
    const Flow flow = visit(n, matched);
    if (flow != Flow::Go) return flow;
  }
  source.reset();
  return Flow::Go;
}

// Gathers the rows of one item under the hash of what they are looked for by. For a table it is the rowid that is kept.
bool SelectRun::build_hash(const Level& level, HashState* state) {
  state->ready = false;
  const uint32_t keys = level.equal.count();
  state->set = UniquePointer<RowSet>::make(allocator_, allocator_, keys, frame_.encoding());
  if (!state->set) [[unlikely]] return false;
  for (const KeyPart& k : level.equal)
    if (!state->set->set_collations(ArrayView<const Collation>(&k.collation, 1))) [[unlikely]] return false;
  Source& source = *frame_.source(level.item->cursor);
  List<Value> row(allocator_);
  const auto add = [&](const Value& last) {
    if (!row.resize(keys + 1)) [[unlikely]] return false;
    for (uint32_t k = 0; k < keys; ++k) {
      if (!frame_.eval(level.equal[k].own, &row[k]) || !prepare_comparison(allocator_, level.equal[k].affinity, &row[k], &row[k])) return false;
      if (row[k].is_null()) return true;   // equal to nothing
    }
    row[keys] = last;
    return state->set->add_more(row.view());
  };
  if (level.item->table) {
    if (!source.open_table(engine_, level.item->table, nullptr)) return false;
    Cursor& cursor = source.cursor();
    if (!cursor.first()) return false;
    while (cursor.valid()) {
      if (engine_.cancelled()) [[unlikely]] return fault_.set(Code::Interrupt, "interrupted");
      int64_t id;
      if (!cursor.rowid(&id) || !add(Value::of(id)) || !cursor.next()) return false;
    }
  } else {
    Select* select = level.item->select;
    SelectState* rows = frame_.select_state(select->plan->id);
    if (!rows || ((!rows->rows_ready || select->plan->correlated) && !frame_.keep_rows(select, rows))) return false;
    source.reset();
    for (uint64_t i = 0; i < rows->rows.count(); ++i) {
      source.set_packed(ArrayView<const Packed>(rows->rows[i].data(), rows->rows[i].size()));
      if (!add(Value::of(static_cast<int64_t>(i)))) return false;
    }
  }
  state->changes = engine_.change_count();
  state->ready = true;
  return true;
}

Flow SelectRun::read_hash(uint32_t n, bool* matched) {
  const Level& level = plan_->levels[n];
  Source& source = *frame_.source(level.item->cursor);
  HashState* state = frame_.hash_state(level.item->cursor);
  if (!state) [[unlikely]] return Flow::Fail;
  if (!state->ready || state->changes != engine_.change_count()) {
    if (!build_hash(level, state)) return Flow::Fail;
  }
  const uint32_t keys = level.equal.count();
  List<Value> key(allocator_);
  if (!key.resize(keys)) [[unlikely]] return Flow::Fail;
  for (uint32_t k = 0; k < keys; ++k) {
    if (!frame_.eval(level.equal[k].value, &key[k]) || !prepare_comparison(allocator_, level.equal[k].affinity, &key[k], &key[k])) return Flow::Fail;
    if (key[k].is_null()) return Flow::Go;
  }
  const SelectState* rows = nullptr;
  if (level.item->table) {
    if (!source.open_table(engine_, level.item->table, nullptr)) return Flow::Fail;
  } else {
    rows = frame_.select_state(level.item->select->plan->id);
    source.reset();
  }
  for (const RowSet::Entry* e = state->set->find(key.view()); e; e = state->set->next_equal(e)) {
    const int64_t id = e->row[keys].integer;
    if (rows) {
      const ArrayView<Packed> row = rows->rows[static_cast<uint64_t>(id)];
      source.set_packed(ArrayView<const Packed>(row.data(), row.size()));
      source.set_rowid(id);
    } else {
      bool found;
      if (!source.cursor().find_rowid(id, &found)) return Flow::Fail;
      if (!found) continue;
    }
    const Flow flow = visit(n, matched);
    if (flow != Flow::Go) return flow;
  }
  return Flow::Go;
}

Flow SelectRun::read_function(uint32_t n, bool* matched) {
  const Level& level = plan_->levels[n];
  Source& source = *frame_.source(level.item->cursor);
  const Vec<Expr*>& given = level.item->arguments;
  List<Value> arguments(allocator_);
  if (!arguments.resize(level.equal.count())) [[unlikely]] return Flow::Fail;
  uint32_t supplied = 0;         // (what is left out at the end is not NULL but missing)
  for (uint32_t i = 0; i < level.equal.count(); ++i) {
    const Expr* e = i < given.count() ? given[i] : level.equal[i].value;
    if (e) supplied = i + 1;
    if (e && (!frame_.eval(e, &arguments[i]) || !arguments[i].own(allocator_))) return Flow::Fail;
  }
  struct Pass final : RowSink {
    Pass(SelectRun& run, uint32_t n, Source& source, bool* matched) : run(run), n(n), source(source), matched(matched) {}
    SelectRun& run;
    uint32_t n;
    Source& source;
    bool* matched;
    int64_t rowid = 0;
    Flow row(ArrayView<const Value> values) override {
      source.set_values(values);
      source.set_rowid(rowid++);
      return run.visit(n, matched);
    }
  } pass(*this, n, source, matched);
  source.reset();
  return builtin_rows(frame_, level.item->table, level.item->table->builtin == Builtin::Pragma ? arguments.view() : arguments.view().first(supplied), pass);
}

// The rows of the right side of a RIGHT JOIN that have had no match; all that is to their left is NULL.
Flow SelectRun::unmatched_right(uint32_t n) {
  const Level& level = plan_->levels[n];
  Source& source = *frame_.source(level.item->cursor);
  for (uint32_t k = 0; k < n; ++k) frame_.source(plan_->levels[k].item->cursor)->null_row = true;
  source.null_row = false;
  List<Value> key(allocator_);
  const auto one = [&]() -> Flow {
    if (engine_.cancelled()) [[unlikely]] return fault_.set(Code::Interrupt, "interrupted"), Flow::Fail;
    if (!row_key(n, &key)) return Flow::Fail;
    if (levels_[n]->matched->find(key.view())) return Flow::Go;
    bool yes;
    if (!all_hold(level.filter, &yes)) return Flow::Fail;
    if (!yes) return Flow::Go;
    const Flow flow = next_level(n);
    for (uint32_t k = 0; k < n; ++k) frame_.source(plan_->levels[k].item->cursor)->null_row = true;
    return flow;
  };
  Flow flow = Flow::Go;
  if (level.item->table && level.item->table->builtin <= Builtin::Schema) {
    if (!source.open_table(engine_, level.item->table, nullptr)) return Flow::Fail;
    Cursor& cursor = source.cursor();
    if (!cursor.first()) return Flow::Fail;
    while (flow == Flow::Go && cursor.valid()) {
      flow = one();
      if (flow == Flow::Go && !cursor.next()) return Flow::Fail;
    }
  } else if (level.item->select) {
    Select* select = level.item->select;
    SelectState* state = frame_.select_state(select->plan->id);
    if (!state || (!state->rows_ready && !frame_.keep_rows(select, state))) return Flow::Fail;
    source.reset();
    for (uint64_t i = 0; flow == Flow::Go && i < state->rows.count(); ++i) {
      source.set_packed(ArrayView<const Packed>(state->rows[i].data(), state->rows[i].size()));
      source.set_rowid(static_cast<int64_t>(i));
      flow = one();
    }
  }
  for (uint32_t k = 0; k < n; ++k) frame_.source(plan_->levels[k].item->cursor)->null_row = false;
  return flow;
}

Flow SelectRun::loops() {
  bool yes;
  if (!all_hold(plan_->first, &yes)) return Flow::Fail;
  if (!yes) return Flow::Go;
  if (s_->values) {
    for (const Vec<Expr*>& row : s_->rows) {
      for (uint32_t i = 0; i < row.count(); ++i)
        if (!frame_.eval(row[i], &result_[i])) return Flow::Fail;
      const Flow flow = give(result_.view());
      if (flow != Flow::Go) return flow;
    }
    return Flow::Go;
  }
  const uint32_t n = plan_->levels.count();
  if (n == 0) return joined_row();
  bool right = false;
  if (!levels_.resize(n)) [[unlikely]] return Flow::Fail;
  for (uint32_t i = 0; i < n; ++i) {
    if (!(levels_[i] = UniquePointer<LevelState>::make(allocator_))) [[unlikely]] return Flow::Fail;
    const Level& level = plan_->levels[i];
    if (!level.right) continue;
    right = true;
    const Table* t = level.item->table;
    levels_[i]->matched = UniquePointer<RowSet>::make(allocator_, allocator_, t && t->without_rowid ? t->primary->key_columns : 1, frame_.encoding());
    if (!levels_[i]->matched) [[unlikely]] return Flow::Fail;
  }
  Flow flow = loop(0);
  for (uint32_t i = 0; right && flow == Flow::Go && i < n; ++i)
    if (plan_->levels[i].right) flow = unmatched_right(i);
  return flow;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Groups

Flow SelectRun::joined_row() {
  if (plan_->aggregate) return add_to_group();
  if (plan_->windows.count()) return keep_window_row() ? Flow::Go : Flow::Fail;
  return result_row();
}

bool SelectRun::start_groups() {
  group_store_ = UniquePointer<RowStore>::make(allocator_, allocator_);
  if (!group_store_) [[unlikely]] return false;
  if (s_->group_by.empty()) {
    UniquePointer<Group> all;
    return new_group(&all) && groups_.push_back(util::move(all));
  }
  group_keys_ = UniquePointer<RowSet>::make(allocator_, allocator_, s_->group_by.count(), frame_.encoding());
  return group_keys_ && group_keys_->set_collations(ArrayView<const Collation>(plan_->group_collations.begin(), plan_->group_collations.count()));
}

bool SelectRun::new_group(UniquePointer<Group>* out) {
  *out = UniquePointer<Group>::make(allocator_, allocator_);
  if (!*out) [[unlikely]] return false;
  const uint32_t n = plan_->aggregates.count();
  Group& g = **out;
  if (!g.states.resize(n)) [[unlikely]] return false;
  for (uint32_t i = 0; i < n; ++i) {
    if (!(g.states[i] = UniquePointer<AggregateState>::make(allocator_, allocator_))) [[unlikely]] return false;
    const Expr* call = plan_->aggregates[i];
    if (call->distinct) {
      if (g.distinct.count() == 0 && !g.distinct.resize(n)) [[unlikely]] return false;
      const Collation c = expression_collation(call->list[0]);
      g.distinct[i] = UniquePointer<RowSet>::make(allocator_, allocator_, 1, frame_.encoding());
      if (!g.distinct[i] || !g.distinct[i]->set_collations(ArrayView<const Collation>(&c, 1))) [[unlikely]] return false;
    }
    if (call->order.count() && g.sorters.count() == 0 && !g.sorters.resize(n)) [[unlikely]] return false;
  }
  return true;
}

bool SelectRun::step(Group& group, uint32_t i, ArrayView<const Value> arguments, bool* skip) {
  const Expr* call = plan_->aggregates[i];
  Value unused;
  Call c{engine_, allocator_, fault_, arguments, unused, call->list.count() ? expression_collation(call->list[0]) : Collation::Binary, *call->function};
  return aggregate_step(call->function->aggregate, *group.states[i], c, skip);
}

bool SelectRun::keep_group_columns(Group& group) {
  const uint32_t n = plan_->group_columns.count();
  List<Value> values(allocator_);
  if (n == 0) return true;
  if (!values.resize(n)) [[unlikely]] return false;
  for (uint32_t i = 0; i < n; ++i)
    if (!frame_.eval(plan_->group_columns[i], &values[i])) return false;
  return group_store_->add(values.view(), 0, &group.columns);
}

Flow SelectRun::add_to_group() {
  Group* group = nullptr;
  if (!group_keys_) {
    group = groups_[0].get();
  } else {
    const uint32_t n = s_->group_by.count();
    if (group_values_.count() != n && !group_values_.resize(n)) [[unlikely]] return Flow::Fail;
    for (uint32_t i = 0; i < n; ++i)
      if (!frame_.eval(s_->group_by[i], &group_values_[i])) return Flow::Fail;
    RowSet::Entry* entry;
    bool added;
    if (!group_keys_->add(group_values_.view(), &entry, &added)) [[unlikely]] return Flow::Fail;
    const uint64_t at = static_cast<uint64_t>(entry - &group_keys_->entries()[0]);
    if (added) {
      UniquePointer<Group> g;
      if (!new_group(&g)) [[unlikely]] return Flow::Fail;
      g->keys = entry->row;
      if (!groups_.push_back(util::move(g))) [[unlikely]] return Flow::Fail;
    }
    group = groups_[at].get();
  }
  // Columns that are not in an aggregate come from the first row of the group; with min() or max() from the row that has it.
  bool take = !group->has_columns;
  List<Value> arguments(allocator_);
  for (uint32_t i = 0; i < plan_->aggregates.count(); ++i) {
    const Expr* call = plan_->aggregates[i];
    const bool extreme = call->function->aggregate == Aggregate::Min || call->function->aggregate == Aggregate::Max;
    if (call->filter) {
      bool yes;
      if (!frame_.holds(call->filter, &yes)) return Flow::Fail;
      if (!yes) continue;
    }
    const uint32_t keys = call->order.count(), n = call->list.count();
    if (arguments.count() != keys + n && !arguments.resize(keys + n)) [[unlikely]] return Flow::Fail;
    for (uint32_t k = 0; k < keys; ++k)
      if (!frame_.eval(call->order[k].expr, &arguments[k])) return Flow::Fail;
    for (uint32_t k = 0; k < n; ++k)
      if (!frame_.eval(call->list[k], &arguments[keys + k])) return Flow::Fail;
    if (call->distinct) {
      bool added;
      if (!group->distinct[i]->add(ArrayView<const Value>(arguments.view().data() + keys, 1), nullptr, &added)) [[unlikely]] return Flow::Fail;
      if (!added) continue;
    }
    if (keys) {
      if (!group->sorters[i]) {
        const ArrayView<OrderKey> order = frame_.arena().make_array<OrderKey>(keys);
        if (order.size() != keys) [[unlikely]] return Flow::Fail;
        for (uint32_t k = 0; k < keys; ++k) {
          order[k].descending = call->order[k].descending;
          order[k].nulls_first = call->order[k].nulls_first();
          order[k].collation = expression_collation(call->order[k].expr);
        }
        group->sorters[i] = UniquePointer<Sorter>::make(allocator_, allocator_, ArrayView<const OrderKey>(order.data(), keys), frame_.encoding(), UINT64_MAX);
        if (!group->sorters[i]) [[unlikely]] return Flow::Fail;
      }
      if (!group->sorters[i]->add(arguments.view())) [[unlikely]] return Flow::Fail;
      continue;
    }
    bool skip = false;
    if (!step(*group, i, arguments.view(), &skip)) return Flow::Fail;
    if (extreme) take = !skip;
  }
  if (take) {
    if (!keep_group_columns(*group)) return Flow::Fail;
    group->has_columns = true;
  }
  // min() or max() over rows in that order: the first one with a value is it.
  if (plan_->extreme && group->states[0]->any) return Flow::Stop;
  return Flow::Go;
}

Flow SelectRun::finish_group(Group& group) {
  const uint32_t a = plan_->aggregates.count(), n = a + plan_->group_columns.count();
  List<Value> values(allocator_);
  if (!values.resize(n)) [[unlikely]] return Flow::Fail;
  for (uint32_t i = 0; i < a; ++i) {
    const Expr* call = plan_->aggregates[i];
    if (group.sorters.count() && group.sorters[i]) {
      Sorter& sorter = *group.sorters[i];
      if (!sorter.sort()) [[unlikely]] return Flow::Fail;
      const uint32_t keys = call->order.count(), count = call->list.count();
      List<Value> arguments(allocator_);
      if (!arguments.resize(count)) [[unlikely]] return Flow::Fail;
      for (const ArrayView<Packed>& row : sorter.rows()) {
        for (uint32_t k = 0; k < count; ++k) row[keys + k].load(&arguments[k]);
        bool skip;
        if (!step(group, i, arguments.view(), &skip)) return Flow::Fail;
      }
    }
    Call c{engine_, allocator_, fault_, ArrayView<const Value>(), values[i], Collation::Binary, *call->function};
    if (!aggregate_value(call->function->aggregate, *group.states[i], c)) return Flow::Fail;
  }
  for (uint32_t i = a; i < n; ++i)
    if (group.has_columns) group.columns[i - a].load(&values[i]);
  Source* source = frame_.source(plan_->group_cursor);
  if (!source) [[unlikely]] return Flow::Fail;
  source->set_values(ArrayView<const Value>(values.view().data(), values.count()));
  bool yes = true;
  if (s_->having && !frame_.holds(s_->having, &yes)) return Flow::Fail;
  if (!yes) return Flow::Go;
  return plan_->windows.count() ? (keep_window_row() ? Flow::Go : Flow::Fail) : result_row();
}

Flow SelectRun::finish_groups() {
  if (!group_keys_) return finish_group(*groups_[0]);
  // In the order of what they are grouped by.
  const uint32_t n = s_->group_by.count();
  const ArrayView<OrderKey> order = frame_.arena().make_array<OrderKey>(n);
  List<uint32_t> numbers(allocator_), spare(allocator_);
  if (order.size() != n || !numbers.resize(groups_.count()) || !spare.resize(groups_.count())) [[unlikely]] return Flow::Fail;
  for (uint32_t i = 0; i < n; ++i) order[i].collation = plan_->group_collations[i];
  for (uint64_t i = 0; i < numbers.count(); ++i) numbers[i] = static_cast<uint32_t>(i);
  stable_sort(numbers.view(), spare.view(), [&](uint32_t a, uint32_t b) {
    const ArrayView<Packed> x = group_keys_->entries()[a].row, y = group_keys_->entries()[b].row;
    return compare_packed(ArrayView<const Packed>(x.data(), x.size()), ArrayView<const Packed>(y.data(), y.size()), ArrayView<const OrderKey>(order.data(), n), frame_.encoding()) < 0;
  });
  for (uint32_t i : numbers) {
    const Flow flow = finish_group(*groups_[i]);
    if (flow != Flow::Go) return flow;
    groups_[i].reset();
  }
  return Flow::Go;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Windows

bool SelectRun::keep_window_row() {
  List<Value> row(allocator_);
  const uint32_t w = plan_->windows.count();
  if (!row.resize(w + plan_->window_columns.count())) [[unlikely]] return false;
  for (uint32_t i = 0; i < plan_->window_columns.count(); ++i)
    if (!frame_.eval(plan_->window_columns[i], &row[w + i])) return false;
  if (!WindowRun::gather(frame_, *plan_, &row)) return false;
  ArrayView<Packed> kept;
  return window_store_->add(row.view(), 0, &kept) && window_rows_.push_back(kept);
}

Flow SelectRun::finish_windows() {
  WindowRun windows(frame_, *plan_, window_rows_, *window_store_);
  if (!windows.run()) return Flow::Fail;
  Source* source = frame_.source(plan_->window_cursor);
  if (!source) [[unlikely]] return Flow::Fail;
  for (const ArrayView<Packed>& row : window_rows_) {
    source->set_packed(ArrayView<const Packed>(row.data(), row.size()));
    const Flow flow = result_row();
    if (flow != Flow::Go) return flow;
  }
  return Flow::Go;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The result

Flow SelectRun::result_row() {
  const uint32_t n = s_->result.count();
  if (!distinct_ && !sorting_ && offset_ > 0) {   // not even looked at
    --offset_;
    return Flow::Go;
  }
  for (uint32_t i = 0; i < n; ++i)
    if (!frame_.eval(s_->result[i].expr, &result_[i])) return Flow::Fail;
  if (distinct_) {
    bool added;
    if (!distinct_->add(result_.view(), nullptr, &added)) [[unlikely]] return Flow::Fail;
    if (!added) return Flow::Go;
  }
  if (!sorting_) return give(result_.view());
  const uint32_t keys = plan_->order.count();
  List<Value> row(allocator_);
  if (!row.resize(keys + n)) [[unlikely]] return Flow::Fail;
  for (uint32_t i = 0; i < keys; ++i) {
    const OrderKey& k = plan_->order[i];
    if (k.result >= 0) row[i] = result_[k.result];
    else if (!frame_.eval(k.expr, &row[i])) return Flow::Fail;
  }
  for (uint32_t i = 0; i < n; ++i) row[keys + i] = result_[i];
  return sorter_->add(row.view()) ? Flow::Go : Flow::Fail;
}

Flow SelectRun::give(ArrayView<const Value> values) {
  if (offset_ > 0) {
    --offset_;
    return Flow::Go;
  }
  if (limit_ == 0) return Flow::Stop;
  if (limit_ > 0) --limit_;
  const Flow flow = sink_.row(values);
  if (flow != Flow::Go) {
    sink_stopped_ = flow == Flow::Stop;
    return flow;
  }
  return limit_ == 0 ? Flow::Stop : Flow::Go;
}

Flow SelectRun::finish_order() {
  if (!sorter_->sort()) [[unlikely]] return Flow::Fail;
  const uint32_t keys = plan_->order.count();
  for (const ArrayView<Packed>& row : sorter_->rows()) {
    if (engine_.cancelled()) [[unlikely]] return fault_.set(Code::Interrupt, "interrupted"), Flow::Fail;
    if (offset_ > 0) {
      --offset_;
      continue;
    }
    for (uint64_t i = 0; i < result_.count(); ++i) row[keys + i].load(&result_[i]);
    const Flow flow = give(result_.view());
    if (flow != Flow::Go) return flow;
  }
  return Flow::Go;
}

Flow SelectRun::run() {
  if (!plan_select(frame_, s_)) return Flow::Fail;
  if (s_->limit && !plan_->compound) {
    if (!frame_.whole_number(s_->limit, &limit_) || (s_->offset && !frame_.whole_number(s_->offset, &offset_))) return Flow::Fail;
    if (offset_ < 0) offset_ = 0;
    if (limit_ == 0) return Flow::Go;
  }
  if (!result_.resize(s_->result.count())) [[unlikely]] return Flow::Fail;
  sorting_ = plan_->order.count() && !plan_->in_order;
  if (sorting_) {
    const uint64_t keep = limit_ < 0 || offset_ > INT64_MAX - limit_ ? UINT64_MAX : static_cast<uint64_t>(limit_) + static_cast<uint64_t>(offset_);
    sorter_ = UniquePointer<Sorter>::make(allocator_, allocator_, ArrayView<const OrderKey>(plan_->order.begin(), plan_->order.count()), frame_.encoding(), keep);
    if (!sorter_) [[unlikely]] return Flow::Fail;
  }
  if (s_->distinct) {
    distinct_ = UniquePointer<RowSet>::make(allocator_, allocator_, s_->result.count(), frame_.encoding());
    if (!distinct_) [[unlikely]] return Flow::Fail;
    for (const ResultColumn& r : s_->result) {
      const Collation c = expression_collation(r.expr);
      if (!distinct_->set_collations(ArrayView<const Collation>(&c, 1))) [[unlikely]] return Flow::Fail;
    }
  }
  if (plan_->windows.count() && !(window_store_ = UniquePointer<RowStore>::make(allocator_, allocator_))) [[unlikely]] return Flow::Fail;
  if (plan_->aggregate && !start_groups()) [[unlikely]] return Flow::Fail;
  Flow flow;
  if (plan_->count_only) {
    const Table* table = s_->from[0]->table;
    uint32_t root = table->root;
    for (const Index* i : table->indexes)   // (an index has fewer pages than its table)
      if (!i->where && !i->primary_tree) root = i->root;
    uint64_t rows = 0;
    AttachedDatabase& db = engine_.database(table->database);
    if (db.pager.page_count() && !db.tree.count_entries(root, &rows)) return Flow::Fail;
    groups_[0]->states[0]->count = static_cast<int64_t>(rows);
    flow = Flow::Go;
  } else {
    flow = loops();
  }
  if (plan_->aggregate && (flow == Flow::Go || (flow == Flow::Stop && plan_->extreme))) flow = finish_groups();
  if (plan_->windows.count() && flow == Flow::Go) flow = finish_windows();
  if (sorting_ && flow == Flow::Go) flow = finish_order();
  if (flow == Flow::Stop && !sink_stopped_) return Flow::Go;   // it was this SELECT's own LIMIT
  return flow;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Compounds and recursive ones

namespace {

// Passes rows on until LIMIT is reached.
struct Limited final : RowSink {
  Limited(RowSink& sink, int64_t limit, int64_t offset) : sink(sink), limit(limit), offset(offset) {}
  RowSink& sink;
  int64_t limit, offset;
  bool stopped = false;   // by the sink
  Flow row(ArrayView<const Value> values) override {
    if (offset > 0) {
      --offset;
      return Flow::Go;
    }
    if (limit == 0) return Flow::Stop;
    if (limit > 0) --limit;
    const Flow flow = sink.row(values);
    stopped = flow == Flow::Stop;
    return flow == Flow::Go && limit == 0 ? Flow::Stop : flow;
  }
};

struct IntoSorter final : RowSink {
  IntoSorter(allocators::IAllocator& allocator, ArrayView<const OrderKey> keys, Sorter& sorter) : keys(keys), sorter(sorter), row_(allocator) {}
  ArrayView<const OrderKey> keys;
  Sorter& sorter;
  List<Value> row_;
  Flow row(ArrayView<const Value> values) override {
    if (!row_.resize(keys.size() + values.size())) [[unlikely]] return Flow::Fail;
    for (uint64_t i = 0; i < keys.size(); ++i) row_[i] = values[static_cast<uint64_t>(keys[i].result)];
    for (uint64_t i = 0; i < values.size(); ++i) row_[keys.size() + i] = values[i];
    return sorter.add(row_.view()) ? Flow::Go : Flow::Fail;
  }
};

struct Collected {
  explicit Collected(allocators::IAllocator& allocator) : store(allocator), rows(allocator) {}
  RowStore store;
  List<ArrayView<Packed>> rows;
};
struct Collect final : RowSink {
  explicit Collect(Collected& into) : into(into) {}
  Collected& into;
  Flow row(ArrayView<const Value> values) override {
    ArrayView<Packed> kept;
    return into.store.add(values, 0, &kept) && into.rows.push_back(kept) ? Flow::Go : Flow::Fail;
  }
};

// The rows of the first part, or of those before it.
struct StartSet final : RowSink {
  StartSet(RowSet& set, bool merged) : set(set), merged(merged) {}
  RowSet& set;
  bool merged;
  Flow row(ArrayView<const Value> values) override {
    RowSet::Entry* entry;
    bool added;
    return set.add(values, &entry, &added) && (added || merged || set.replace(entry, values)) ? Flow::Go : Flow::Fail;
  }
};

// Takes the rows of one part of a compound into the set of those before it, or looks them up there. Without ORDER BY the last of equal rows stands for them
// (1 and 1.0, 'a' and 'A'); with it SQLite merges sorted parts, where the first one of the right part does.
struct IntoSet final : RowSink {
  IntoSet(RowSet& set, Compound how, bool merged) : set(set), how(how), merged(merged) {}
  RowSet& set;
  Compound how;
  bool merged;
  Flow row(ArrayView<const Value> values) override {
    if (how != Compound::Union) {
      if (RowSet::Entry* found = set.find(values)) found->removed = how == Compound::Except;
      return Flow::Go;
    }
    RowSet::Entry* entry;
    bool added;
    if (!set.add(values, &entry, &added)) [[unlikely]] return Flow::Fail;
    if (added) entry->removed = merged;   // (in a merge this says that the row is from this part)
    if (added || (merged && entry->removed)) return Flow::Go;
    entry->removed = merged;
    return set.replace(entry, values) ? Flow::Go : Flow::Fail;
  }
};

}  // namespace

Flow Frame::run_compound(Select* s, RowSink& sink) {
  const Vec<Select*>& parts = s->plan->parts;
  int64_t limit = -1, offset = 0;
  if (s->limit) {
    if (!whole_number(s->limit, &limit) || (s->offset && !whole_number(s->offset, &offset))) return Flow::Fail;
    if (limit == 0) return Flow::Go;
  }
  Limited out(sink, limit, offset);
  const ArrayView<const OrderKey> order(s->plan->order.begin(), s->plan->order.count());
  const uint64_t keep = limit < 0 || offset > INT64_MAX - limit ? UINT64_MAX : static_cast<uint64_t>(limit) + static_cast<uint64_t>(offset < 0 ? 0 : offset);
  Sorter sorter(allocator_, order, encoding(), keep);
  IntoSorter into_sorter(allocator_, order, sorter);
  RowSink& target = order.size() ? static_cast<RowSink&>(into_sorter) : out;
  const uint32_t columns = s->result.count();
  const bool merged = order.size() > 0;

  // Everything up to the last part that is not just added has to be gathered.
  uint32_t last = 0;
  for (uint32_t i = 1; i < parts.count(); ++i)
    if (parts[i]->compound != Compound::UnionAll) last = i;
  Flow flow = Flow::Go;
  if (last > 0) {
    List<Collation> collations(allocator_);
    for (uint32_t c = 0; c < columns; ++c)
      if (!collations.push_back(parts[0]->result[c].collation)) [[unlikely]] return Flow::Fail;
    UniquePointer<Collected> rows = UniquePointer<Collected>::make(allocator_, allocator_);
    if (!rows) [[unlikely]] return Flow::Fail;
    const bool gathered = parts[1]->compound == Compound::UnionAll;   // (otherwise its rows go into the set at once)
    if (gathered) {
      Collect first(*rows);
      SelectRun run(*this, parts[0], first);
      if (run.run() == Flow::Fail) return Flow::Fail;
    }
    List<Value> values(allocator_);
    if (!values.resize(columns)) [[unlikely]] return Flow::Fail;
    const auto load = [&](const ArrayView<Packed>& row) {
      for (uint32_t c = 0; c < columns; ++c) row[c].load(&values[c]);
    };
    for (uint32_t i = 1; i <= last; ++i) {
      if (parts[i]->compound == Compound::UnionAll) {
        Collect more(*rows);
        SelectRun run(*this, parts[i], more);
        if (run.run() == Flow::Fail) return Flow::Fail;
        continue;
      }
      RowSet set(allocator_, columns, encoding());
      if (!set.set_collations(collations.view())) [[unlikely]] return Flow::Fail;
      StartSet start(set, merged);
      if (i == 1 && !gathered) {
        SelectRun run(*this, parts[0], start);
        if (run.run() == Flow::Fail) return Flow::Fail;
      }
      for (const ArrayView<Packed>& row : rows->rows) {
        load(row);
        if (start.row(values.view()) == Flow::Fail) [[unlikely]] return Flow::Fail;
      }
      rows = UniquePointer<Collected>::make(allocator_, allocator_);
      if (!rows) [[unlikely]] return Flow::Fail;
      const Compound how = parts[i]->compound;
      if (merged && how != Compound::Union && set.entries().count() == 0) continue;   // (nothing left to look for)
      if (how == Compound::Intersect)
        for (RowSet::Entry& e : set.entries()) e.removed = true;
      {
        IntoSet into(set, how, merged);
        SelectRun run(*this, parts[i], into);
        if (run.run() == Flow::Fail) return Flow::Fail;
      }
      if (how == Compound::Union)
        for (RowSet::Entry& e : set.entries()) e.removed = false;
      for (const RowSet::Entry& e : set.entries()) {
        if (e.removed) continue;
        load(e.row);
        ArrayView<Packed> kept;
        if (!rows->store.add(values.view(), 0, &kept) || !rows->rows.push_back(kept)) [[unlikely]] return Flow::Fail;
      }
      // SQLite gives them sorted by all columns.
      List<OrderKey> all(allocator_);
      List<ArrayView<Packed>> spare(allocator_);
      if (!all.resize(columns) || !spare.resize(rows->rows.count())) [[unlikely]] return Flow::Fail;
      for (uint32_t c = 0; c < columns; ++c) all[c].collation = collations[c];
      stable_sort(rows->rows.view(), spare.view(), [&](const ArrayView<Packed>& a, const ArrayView<Packed>& b) {
        return compare_packed(ArrayView<const Packed>(a.data(), a.size()), ArrayView<const Packed>(b.data(), b.size()), all.view(), encoding()) < 0;
      });
    }
    for (const ArrayView<Packed>& row : rows->rows) {
      load(row);
      flow = target.row(values.view());
      if (flow != Flow::Go) break;
    }
  } else {
    SelectRun run(*this, parts[0], target);
    flow = run.run();
  }
  for (uint32_t i = last + 1; i < parts.count() && flow == Flow::Go; ++i) {
    SelectRun run(*this, parts[i], target);
    flow = run.run();
  }
  if (flow == Flow::Go && order.size()) {
    if (!sorter.sort()) [[unlikely]] return Flow::Fail;
    List<Value> values(allocator_);
    if (!values.resize(columns)) [[unlikely]] return Flow::Fail;
    for (const ArrayView<Packed>& row : sorter.rows()) {
      for (uint32_t c = 0; c < columns; ++c) row[order.size() + c].load(&values[c]);
      flow = out.row(values.view());
      if (flow != Flow::Go) break;
    }
  }
  return flow == Flow::Stop && !out.stopped ? Flow::Go : flow;
}

// A recursive CTE: the rows of the first parts are put in a queue; each row taken from it is given out and worked on by the recursive parts, which add more.
Flow Frame::run_recursive(Select* s, RowSink& sink) {
  const Vec<Select*>& parts = s->plan->parts;
  const uint32_t first = s->plan->first_recursive, columns = s->result.count();
  int64_t limit = -1, offset = 0;
  if (s->limit) {
    if (!whole_number(s->limit, &limit) || (s->offset && !whole_number(s->offset, &offset))) return Flow::Fail;
    if (limit == 0) return Flow::Go;
  }
  Limited out(sink, limit, offset);
  SelectState* state = select_state(s->plan->id);
  if (!state) [[unlikely]] return Flow::Fail;
  const ArrayView<const OrderKey> order(s->plan->order.begin(), s->plan->order.count());

  // Without ORDER BY the rows are worked on in the order they were found: one generation after the other. With it the queue is a heap.
  struct Queue final : RowSink {
    Queue(allocators::IAllocator& allocator, ArrayView<const OrderKey> order, TextEncoding encoding)
        : order(order), encoding(encoding), store(allocator), rows(allocator), row_(allocator) {}
    ArrayView<const OrderKey> order;
    TextEncoding encoding;
    RowStore store;
    List<ArrayView<Packed>> rows;
    uint64_t number = 0;
    List<Value> row_;
    bool before(const ArrayView<Packed>& a, const ArrayView<Packed>& b) const {
      const int c = compare_packed(ArrayView<const Packed>(a.data(), a.size()), ArrayView<const Packed>(b.data(), b.size()), order, encoding);
      return c ? c < 0 : a[order.size()].integer < b[order.size()].integer;
    }
    Flow row(ArrayView<const Value> values) override {
      ArrayView<Packed> kept;
      if (order.empty()) return store.add(values, 0, &kept) && rows.push_back(kept) ? Flow::Go : Flow::Fail;
      const uint64_t k = order.size();
      if (!row_.resize(k + 1 + values.size())) [[unlikely]] return Flow::Fail;
      for (uint64_t i = 0; i < k; ++i) row_[i] = values[static_cast<uint64_t>(order[i].result)];
      row_[k].set_integer(static_cast<int64_t>(number++));
      for (uint64_t i = 0; i < values.size(); ++i) row_[k + 1 + i] = values[i];
      if (!store.add(row_.view(), 0, &kept) || !rows.push_back(kept)) [[unlikely]] return Flow::Fail;
      for (uint64_t i = rows.count() - 1; i > 0;) {
        const uint64_t parent = (i - 1) / 2;
        if (!before(rows[i], rows[parent])) break;
        const ArrayView<Packed> t = rows[i];
        rows[i] = rows[parent];
        rows[parent] = t;
        i = parent;
      }
      return Flow::Go;
    }
    ArrayView<Packed> take() {
      const ArrayView<Packed> top = rows[0];
      rows[0] = rows[rows.count() - 1];
      (void)rows.remove_at(rows.count() - 1);
      for (uint64_t i = 0;;) {
        uint64_t child = 2 * i + 1;
        if (child >= rows.count()) break;
        if (child + 1 < rows.count() && before(rows[child + 1], rows[child])) ++child;
        if (!before(rows[child], rows[i])) break;
        const ArrayView<Packed> t = rows[i];
        rows[i] = rows[child];
        rows[child] = t;
        i = child;
      }
      return top;
    }
  };
  UniquePointer<Queue> queue = UniquePointer<Queue>::make(allocator_, allocator_, order, encoding());
  UniquePointer<Queue> next = UniquePointer<Queue>::make(allocator_, allocator_, order, encoding());
  if (!queue || !next) [[unlikely]] return Flow::Fail;
  // UNION keeps rows from coming twice.
  RowSet seen(allocator_, columns, encoding());
  struct Unseen final : RowSink {
    Unseen(RowSet& seen, bool distinct) : seen(seen), distinct(distinct) {}
    RowSet& seen;
    bool distinct;
    Queue* queue = nullptr;
    Flow row(ArrayView<const Value> values) override {
      if (distinct) {
        bool added;
        if (!seen.add(values, nullptr, &added)) [[unlikely]] return Flow::Fail;
        if (!added) return Flow::Go;
      }
      return queue->row(values);
    }
  } unseen(seen, parts.back()->compound == Compound::Union);
  for (uint32_t c = 0; c < columns; ++c)
    if (!seen.set_collations(ArrayView<const Collation>(&parts[0]->result[c].collation, 1))) [[unlikely]] return Flow::Fail;
  unseen.queue = queue.get();
  if (first == 1) {
    SelectRun run(*this, parts[0], unseen);
    if (run.run() == Flow::Fail) return Flow::Fail;
  } else {
    // (the parts in front of the recursive ones are a compound of their own)
    Select* head = arena_.make<Select>(*parts[first - 1]);
    SelectPlan* plan = head ? arena_.make<SelectPlan>(*parts[first - 1]->plan) : nullptr;
    if (!plan) [[unlikely]] return Flow::Fail;
    head->plan = plan;
    plan->compound = true;
    plan->order = Vec<OrderKey>();
    plan->parts = Vec<Select*>();
    for (uint32_t i = 0; i < first; ++i)
      if (!plan->parts.push(arena_, parts[i])) [[unlikely]] return Flow::Fail;
    if (run_compound(head, unseen) == Flow::Fail) return Flow::Fail;
  }
  List<Value> values(allocator_);
  if (!values.resize(columns)) [[unlikely]] return Flow::Fail;
  const ArrayView<const Packed> outer = state->current;
  Flow flow = Flow::Go;
  const auto work_on = [&](ArrayView<Packed> row) {
    for (uint32_t c = 0; c < columns; ++c) row[c].load(&values[c]);
    flow = out.row(values.view());
    if (flow != Flow::Go) return;
    select_state(s->plan->id)->current = ArrayView<const Packed>(row.data(), row.size());
    for (uint32_t p = first; p < parts.count() && flow == Flow::Go; ++p) {
      SelectRun run(*this, parts[p], unseen);
      flow = run.run();
    }
  };
  if (order.size()) {
    while (flow == Flow::Go && queue->rows.count()) {
      if (engine_.cancelled()) [[unlikely]] return fault_.set(Code::Interrupt, "interrupted"), Flow::Fail;
      work_on(queue->take().dropped(order.size() + 1));
    }
  } else {
    while (flow == Flow::Go && queue->rows.count()) {
      next->rows.clear();
      next->store.clear();
      unseen.queue = next.get();
      for (uint64_t i = 0; flow == Flow::Go && i < queue->rows.count(); ++i) {
        if (engine_.cancelled()) [[unlikely]] return fault_.set(Code::Interrupt, "interrupted"), Flow::Fail;
        work_on(queue->rows[i]);
      }
      queue.swap(next);
    }
  }
  select_state(s->plan->id)->current = outer;
  return flow == Flow::Stop && !out.stopped ? Flow::Go : flow;
}

Flow Frame::run(Select* s, RowSink& sink) {
  if (!engine_.stack().enough()) [[unlikely]] return fault_.set(Code::Error, "parser stack overflow"), Flow::Fail;
  if (s->plan->first_recursive) return run_recursive(s, sink);
  if (s->plan->compound) return run_compound(s, sink);
  SelectRun run(*this, s, sink);
  return run.run();
}

}  // namespace database::sqlite
