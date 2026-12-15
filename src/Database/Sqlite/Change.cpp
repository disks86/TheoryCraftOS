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

#include "Database/Sqlite/Change.hpp"
#include "Database/Sqlite/Numeric.hpp"
#include "Database/Sqlite/Sort.hpp"

namespace database::sqlite {

namespace {

// A writer stays with whoever took it until that one is done.
struct InUse {
  explicit InUse(TableWriter& writer) : writer(writer) { ++writer.busy; }
  ~InUse() { --writer.busy; }
  InUse(const InUse&) = delete;
  InUse& operator=(const InUse&) = delete;
  TableWriter& writer;
};

// Exactly the same, not only equal.
bool identical(const Value& a, const Value& b) {
  if (a.type() != b.type()) return false;
  switch (a.type()) {
    case ValueType::Null: return true;
    case ValueType::Integer: return a.integer() == b.integer();
    case ValueType::Real: return real_bits(a.real()) == real_bits(b.real());
    default: return a.text().equals(b.text());
  }
}

struct Gather final : RowSink {
  explicit Gather(allocators::IAllocator& allocator) : store(allocator), rows(allocator) {}
  RowStore store;
  List<ArrayView<Packed>> rows;
  Flow row(ArrayView<const Value> values) override {
    ArrayView<Packed> kept;
    return store.add(values, 0, &kept) && rows.push_back(kept) ? Flow::Go : Flow::Fail;
  }
};

}  // namespace

Changer::Changer(Engine& engine, Arena& arena, Program& program)
    : engine_(engine), allocator_(engine.allocator()), arena_(arena), program_(program), fault_(engine.fault()), plain_(engine, arena, no_program_), writers_(allocator_), searches_(allocator_),
      answer_rows_(allocator_) {}

bool Changer::run_top(Statement* s, AnswerSink& sink) {
  Resolver resolver(engine_, arena_, fault_, program_);
  ChangePlan* plan = nullptr;
  if (!prepare(s, resolver, nullptr, nullptr, Conflict::Default, &plan)) return false;
  if (plan->has_returning && !(answers_ = UniquePointer<RowStore>::make(allocator_, allocator_))) [[unlikely]] return false;
  Frame frame(engine_, arena_, program_);
  if (!run(*plan, frame) || !write_sequences()) return false;
  if (!plan->has_returning) return true;
  List<AnswerColumn> columns(allocator_);
  List<Value> values(allocator_);
  for (const ResultColumn& r : plan->returning) {
    AnswerColumn c;
    c.name = r.name;
    c.affinity = r.affinity;
    if (r.expr->op == Op::Column && r.expr->of_table) c.type = r.expr->column >= 0 ? r.expr->of_table->columns[r.expr->column].type : StringView("INTEGER");
    if (!columns.push_back(c)) [[unlikely]] return false;
  }
  if (!sink.columns(columns.view()) || !values.resize(columns.count())) [[unlikely]] return false;
  for (const ArrayView<Packed>& row : answer_rows_) {
    for (uint64_t i = 0; i < values.count(); ++i) row[i].load(&values[i]);
    const Flow flow = sink.row(values.view());
    if (flow != Flow::Go) return flow == Flow::Stop;
  }
  return true;
}

void Changer::count(bool counts) {
  if (!counts) return;
  ++engine_.total_changes_;
  engine_.statement_changes_ += engine_.trigger_depth_ == 0;
}

// What has to be right before the first row, even if there will be none: the foreign keys, and the triggers with everything they do in turn. (SQLite also makes an
// entry in sqlite_sequence for every table that could get a row.)
bool Changer::get_ready(ChangePlan& plan) {
  plan.ready = true;
  if (!check_key_shapes(plan)) return false;
  if (!plan.table || keys_only_) return true;
  if (!engine_.stack().enough()) [[unlikely]] return fault_.set(Code::Error, "too many levels of trigger recursion");
  const Table& t = *plan.table;
  if (plan.kind == StatementKind::Insert && t.autoincrement) {
    Engine::Sequence* s;
    if (!engine_.start_writing(t.database) || !sequence_of(t, &s)) return false;
  }
  const auto triggers = [&](TriggerEvent event, const SetPlan* set, Conflict how) {
    for (uint32_t round = 0; round < 2; ++round) {
      if (round && (t.database == 1 || !engine_.has_database(1))) break;
      for (const Trigger* trigger : engine_.database(round ? 1 : t.database).schema.triggers) {
        if (!fires(*trigger, t, event, trigger->time, set)) continue;
        CompiledTrigger* compiled;
        if (!compile_trigger(trigger, &t, how, &compiled)) return false;
        for (ChangePlan* step : compiled->steps)
          if (!step->ready && !get_ready(*step)) return false;
      }
    }
    return true;
  };
  switch (plan.kind) {
    case StatementKind::Insert:
      for (const UpsertPlan* u : plan.upserts)
        if (!u->nothing && !triggers(TriggerEvent::Update, &u->set, Conflict::Abort)) return false;
      return triggers(TriggerEvent::Insert, nullptr, plan.on_conflict);
    case StatementKind::Update: return triggers(TriggerEvent::Update, &plan.set, plan.on_conflict);
    default: return triggers(TriggerEvent::Delete, nullptr, t.view ? plan.on_conflict : Conflict::Default);
  }
}

bool Changer::run(ChangePlan& plan, Frame& frame) {
  if (plan.kind == StatementKind::Select) {
    struct Nothing final : RowSink {
      Flow row(ArrayView<const Value>) override { return Flow::Go; }
    } nothing;
    return frame.run(plan.select, nothing) != Flow::Fail;
  }
  if (!plan.ready && !get_ready(plan)) return false;
  return plan.kind == StatementKind::Insert ? run_insert(plan, frame) : run_rows(plan, frame);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Rows outside of their table

bool Changer::writer_for(const Table& table, TableWriter** out) {
  for (UniquePointer<TableWriter>& w : writers_)
    if (w->table == &table && w->busy == 0) {
      *out = w.get();
      return true;
    }
  AttachedDatabase& db = engine_.database(table.database);
  UniquePointer<TableWriter> w = UniquePointer<TableWriter>::make(allocator_, allocator_, db);
  if (!w) [[unlikely]] return false;
  w->table = &table;
  uint32_t format;
  if (!db.tree.get_meta(Meta::SchemaFormat, &format)) return false;
  w->format4 = format >= 4;
  if (table.without_rowid) w->key = table.primary->key_info(db.tree.encoding());
  w->cursor.open(table.root, table.without_rowid ? &w->key : nullptr);
  for (const Index* index : table.indexes) {
    if (!index->unknown_collation.empty()) return fault_.set(Code::Error, "no such collation sequence: ", index->unknown_collation);
    UniquePointer<TableWriter::Entry> e = UniquePointer<TableWriter::Entry>::make(allocator_, allocator_, db.tree);
    if (!e) [[unlikely]] return false;
    e->index = index;
    e->key = index->key_info(db.tree.encoding());
    e->cursor.open(index->root, &e->key);
    if (!w->entries.push_back(util::move(e))) [[unlikely]] return false;
  }
  *out = w.get();
  return writers_.push_back(util::move(w));
}

bool Changer::seek(const Table& table, Cursor& cursor, const RowKey& key, bool* found) {
  if (!table.without_rowid) return cursor.find_rowid(key.rowid, found);
  int c = 1;
  if (!cursor.seek_key(key.values.view()) || (cursor.valid() && !cursor.compare(key.values.view(), &c))) return false;
  *found = c == 0;
  return true;
}

bool Changer::copy_key(const Table& table, const RowImage& row, RowKey* out) {
  out->rowid = row.rowid;
  out->values.clear();
  if (!table.without_rowid) return true;
  for (uint32_t k = 0; k < table.primary->key_columns; ++k) {
    Value v = row.values[static_cast<uint64_t>(table.primary->columns[k].column)];
    if (!v.own(allocator_) || !out->values.push_back(util::move(v))) [[unlikely]] return false;
  }
  return true;
}

bool Changer::same_key(const Table& table, const RowKey& a, const RowKey& b) const {
  if (!table.without_rowid) return a.rowid == b.rowid;
  for (uint32_t k = 0; k < table.primary->key_columns; ++k)
    if (compare_values(a.values[k], b.values[k], table.primary->columns[k].collation, engine_.encoding()) != 0) return false;
  return true;
}

bool Changer::read_row(const Table& table, Cursor& cursor, RowImage* out) {
  if (!table.without_rowid && !cursor.rowid(&out->rowid)) return false;
  if (!out->values.resize(table.columns.count())) [[unlikely]] return false;
  for (uint32_t c = 0; c < table.columns.count(); ++c) {
    const Column& column = table.columns[c];
    Value& v = out->values[c];
    if (static_cast<int32_t>(c) == table.rowid_column) {
      v.set_integer(out->rowid);
      continue;
    }
    if (column.is_virtual()) {
      v.set_null();
      continue;
    }
    bool present;
    if (!cursor.field(static_cast<uint32_t>(column.position), true, &v, &present)) return false;
    if (!present) {
      v.set_null();
      if (column.default_expr && (!plain_.eval(column.default_expr, &v) || !apply_affinity(allocator_, &v, column.affinity))) return false;
    }
    if (column.affinity == Affinity::Real && v.type() == ValueType::Integer) v.set_real(static_cast<double>(v.integer()));
    if (!v.own(allocator_)) [[unlikely]] return false;
  }
  out->show(table);
  // (the stored ones are as they were; those that are computed come from them)
  bool computed = false;
  for (const Column& c : table.columns) computed |= c.is_virtual();
  return !computed || generate(table, *out);
}

bool Changer::generate(const Table& table, RowImage& row) {
  if (!table.has_generated) return true;
  // One that another one needs is computed first.
  const uint32_t n = table.columns.count();
  List<uint8_t> done(allocator_);
  if (!done.resize(n)) [[unlikely]] return false;
  uint32_t left = 0;
  for (uint32_t c = 0; c < n; ++c) {
    done[c] = table.columns[c].generated == nullptr;
    left += !done[c];
  }
  row.show(table);
  Source* const outer = plain_.self;
  bool ok = true;
  while (left && ok) {
    const uint32_t before = left;
    for (uint32_t c = 0; c < n && ok; ++c) {
      if (done[c]) continue;
      bool ready = true;
      walk(table.columns[c].generated, [&](Expr* e) {
        if (e->op == Op::Column && e->column >= 0) ready = ready && done[static_cast<uint64_t>(e->column)];
        return true;
      });
      if (!ready) continue;
      plain_.self = &row.source;
      Value v;
      const PureUse pure(engine_, "a generated column");
      ok = plain_.eval(table.columns[c].generated, &v) && apply_affinity(allocator_, &v, table.columns[c].affinity) && v.own(allocator_);
      plain_.self = outer;
      row.values[c] = util::move(v);
      done[c] = 1;
      --left;
    }
    if (ok && left == before) return fault_.set(Code::Error, "generated column loop on \"", table.name, "\"");
  }
  return ok;
}

bool Changer::adapt(const Table& table, RowImage& row) {
  for (uint32_t c = 0; c < table.columns.count(); ++c) {
    if (static_cast<int32_t>(c) == table.rowid_column) row.values[c].set_integer(row.rowid);
    else if (!table.columns[c].generated && !apply_affinity(allocator_, &row.values[c], table.columns[c].affinity)) [[unlikely]] return false;
  }
  row.show(table);
  return true;
}

bool Changer::check_types(const Table& table, const RowImage& row) {
  if (!table.strict) return true;
  static constexpr const char* kColumns[] = {"", "INT", "INTEGER", "REAL", "TEXT", "BLOB", "ANY"};
  static constexpr const char* kValues[] = {"NULL", "INT", "REAL", "TEXT", "BLOB"};
  for (uint32_t c = 0; c < table.columns.count(); ++c) {
    const ValueType type = row.values[c].type();
    if (type == ValueType::Null) continue;
    bool fits = true;
    switch (table.columns[c].strict) {
      case Column::Strict::Int: case Column::Strict::Integer: fits = type == ValueType::Integer; break;
      case Column::Strict::Real: fits = type == ValueType::Real || type == ValueType::Integer; break;
      case Column::Strict::Text: fits = type == ValueType::Text; break;
      case Column::Strict::Blob: fits = type == ValueType::Blob; break;
      default: break;
    }
    if (!fits)
      return violated(Conflict::Abort, Code::ConstraintDatatype, "cannot store ", kValues[static_cast<uint8_t>(type)], " value in ", kColumns[static_cast<uint8_t>(table.columns[c].strict)], " column ",
                      table.name, ".", table.columns[c].name);
  }
  return true;
}

bool Changer::to_rowid(Value& v, int64_t* out) {
  if (!apply_affinity(allocator_, &v, Affinity::Numeric)) [[unlikely]] return false;
  if (v.type() != ValueType::Integer) return fault_.set(Code::Mismatch);
  *out = v.integer();
  return true;
}

bool Changer::entry_values(const Index& index, RowImage& row, List<Value>* out, bool* included) {
  *included = true;
  if (out->count() != index.columns.count() && !out->resize(index.columns.count())) [[unlikely]] return false;
  Source* const outer = plain_.self;
  plain_.self = &row.source;
  const PureUse pure(engine_, "an index");
  bool ok = !index.where || plain_.holds(index.where, included);
  for (uint32_t i = 0; ok && *included && i < index.columns.count(); ++i) {
    const IndexColumn& c = index.columns[i];
    if (c.column == kRowid) (*out)[i].set_integer(row.rowid);
    else if (c.column >= 0) (*out)[i] = row.values[static_cast<uint64_t>(c.column)];
    else ok = plain_.eval(c.expr, &(*out)[i]) && (*out)[i].own(allocator_);
    (*out)[i].mark_json(false);
  }
  plain_.self = outer;
  return ok;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The trees

bool Changer::prepare_entries(TableWriter& w, RowImage& row) {
  for (UniquePointer<TableWriter::Entry>& e : w.entries) {
    e->needed = false;
    if (e->index->primary_tree) continue;
    if (!entry_values(*e->index, row, &e->values, &e->included)) return false;
    e->needed = e->included;
  }
  return true;
}

bool Changer::store(TableWriter& w, RowImage& row) {
  const Table& t = *w.table;
  List<Value> fields(allocator_);
  List<bool> reals(allocator_);
  if (!fields.resize(t.stored_columns) || !reals.resize(t.stored_columns)) [[unlikely]] return false;
  for (uint32_t c = 0; c < t.columns.count(); ++c) {
    const Column& column = t.columns[c];
    if (column.position < 0) continue;
    const uint64_t at = static_cast<uint64_t>(column.position);
    if (static_cast<int32_t>(c) != t.rowid_column) fields[at] = row.values[c];
    reals[at] = column.affinity == Affinity::Real;
  }
  const TextEncoding encoding = w.db.tree.encoding();
  ++engine_.mutations_;
  if (!encode_record(fields.view(), encoding, w.format4, reals.view(), &w.record)) return false;
  if (w.record.size() > kMaxValueBytes) [[unlikely]] return fault_.set(Code::TooBig);
  if (t.without_rowid) {
    if (!w.db.tree.insert_key(w.cursor, ArrayView<const Value>(fields.view().data(), t.primary->key_columns), w.record.view())) return false;
  } else if (!w.db.tree.insert_row(w.cursor, row.rowid, w.record.view())) {
    return false;
  }
  for (UniquePointer<TableWriter::Entry>& e : w.entries) {
    if (!e->needed) continue;
    if (!reals.resize(e->values.count())) [[unlikely]] return false;
    for (uint64_t i = 0; i < reals.count(); ++i) {
      const int32_t c = e->index->columns[i].column;
      reals[i] = c >= 0 && t.columns[c].affinity == Affinity::Real;
    }
    if (!encode_record(e->values.view(), encoding, w.format4, reals.view(), &w.record) || !w.db.tree.insert_key(e->cursor, e->values.view(), w.record.view())) return false;
  }
  return true;
}

bool Changer::remove_entries(TableWriter& w, RowImage& old, bool fresh) {
  List<Value> values(allocator_);
  for (UniquePointer<TableWriter::Entry>& e : w.entries) {
    if (e->index->primary_tree) continue;
    bool included;
    if (!entry_values(*e->index, old, &values, &included)) return false;
    if (!included) continue;
    if (fresh && e->included) {
      bool same = true;
      for (uint64_t i = 0; i < values.count() && same; ++i) same = identical(values[i], e->values[i]);
      if (same) {
        e->needed = false;
        continue;
      }
    }
    int c = 1;
    if (!e->cursor.seek_key(values.view()) || (e->cursor.valid() && !e->cursor.compare(values.view(), &c))) return false;
    if (c != 0) [[unlikely]] return fault_.corrupt();   // the index does not fit the table
    if (!w.db.tree.remove(e->cursor)) return false;
  }
  return true;
}

bool Changer::remove_tree_row(TableWriter& w, const RowKey& key) {
  bool found;
  ++engine_.mutations_;
  if (!seek(*w.table, w.cursor, key, &found)) return false;
  return !found || w.db.tree.remove(w.cursor);
}

bool Changer::store_plain(const Table* table, RowImage& row) {
  TableWriter* w;
  if (!writer_for(*table, &w)) return false;
  row.show(*table);
  return prepare_entries(*w, row) && store(*w, row);
}

bool Changer::build_index(const Table* table, const Index* index) {
  AttachedDatabase& db = engine_.database(table->database);
  if (!index->unknown_collation.empty()) return fault_.set(Code::Error, "no such collation sequence: ", index->unknown_collation);
  const KeyInfo key = index->key_info(db.tree.encoding());
  KeyInfo primary;
  if (table->without_rowid) primary = table->primary->key_info(db.tree.encoding());
  uint32_t format;
  if (!db.tree.get_meta(Meta::SchemaFormat, &format)) return false;
  // Sorted first: entries that come in order fill the pages best, and one that comes twice is next to its double.
  List<OrderKey> order(allocator_);
  if (!order.resize(index->columns.count())) [[unlikely]] return false;
  for (uint32_t i = 0; i < index->columns.count(); ++i) {
    order[i].collation = index->columns[i].collation;
    order[i].descending = index->columns[i].descending;
    order[i].nulls_first = !order[i].descending;
  }
  Sorter sorter(allocator_, order.view(), engine_.encoding(), UINT64_MAX);
  {
    Cursor cursor(db.tree);
    cursor.open(table->root, table->without_rowid ? &primary : nullptr);
    if (!cursor.first()) return false;
    RowImage row(allocator_);
    List<Value> values(allocator_);
    while (cursor.valid()) {
      if (engine_.cancelled()) [[unlikely]] return fault_.set(Code::Interrupt, "interrupted");
      bool included;
      if (!read_row(*table, cursor, &row) || !entry_values(*index, row, &values, &included)) return false;
      if (included && !sorter.add(values.view())) [[unlikely]] return false;
      if (!cursor.next()) return false;
    }
  }
  if (!sorter.sort()) [[unlikely]] return false;
  Cursor target(db.tree);
  target.open(index->root, &key);
  ByteBuffer record(allocator_);
  List<Value> values(allocator_);
  List<bool> reals(allocator_);
  if (!values.resize(index->columns.count()) || !reals.resize(index->columns.count())) [[unlikely]] return false;
  for (uint64_t i = 0; i < reals.count(); ++i) {
    const int32_t c = index->columns[i].column;
    reals[i] = c >= 0 && table->columns[c].affinity == Affinity::Real;
  }
  const ArrayView<const OrderKey> unique_keys = ArrayView<const OrderKey>(order.view().data(), index->key_columns);
  const ArrayView<Packed>* before = nullptr;
  for (const ArrayView<Packed>& row : sorter.rows()) {
    bool null = false;
    for (uint32_t i = 0; i < index->columns.count(); ++i) {
      row[i].load(&values[i]);
      null |= i < index->key_columns && values[i].is_null();
    }
    if (index->unique && before && !null &&
        compare_packed(ArrayView<const Packed>(before->data(), before->size()), ArrayView<const Packed>(row.data(), row.size()), unique_keys, engine_.encoding()) == 0)
      return unique_violated(Conflict::Abort, *table, index);
    before = &row;
    if (!encode_record(values.view(), db.tree.encoding(), format >= 4, reals.view(), &record) || !db.tree.insert_key(target, values.view(), record.view())) return false;
  }
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// New rowids

bool Changer::sequence_of(const Table& table, Engine::Sequence** out) {
  for (Engine::Sequence& s : engine_.sequences_)
    if (s.table == &table) {
      *out = &s;
      return true;
    }
  Engine::Sequence s{&table, 0, 0, true};
  AttachedDatabase& db = engine_.database(table.database);
  const Table* names = db.schema.find_table("sqlite_sequence");
  if (!names || names->without_rowid || names->view || names->virtual_table || names->columns.count() != 2) [[unlikely]] return fault_.corrupt();
  Cursor cursor(db.tree);
  cursor.open(names->root, nullptr);
  if (!cursor.first()) return false;
  while (cursor.valid()) {
    Value name, value;
    bool present;
    if (!cursor.field(0, false, &name, &present) || !cursor.field(1, false, &value, &present)) return false;
    if (name.is_text() && name.text().equals(table.name)) {
      s.value = value_integer(value);
      if (!cursor.rowid(&s.rowid)) return false;
      break;
    }
    if (!cursor.next()) return false;
  }
  if (!engine_.sequences_.push_back(s)) [[unlikely]] return false;
  *out = &engine_.sequences_[engine_.sequences_.count() - 1];
  return true;
}

bool Changer::write_sequences() {
  for (const Engine::Sequence& s : engine_.sequences_) {
    if (!s.dirty) continue;
    AttachedDatabase& db = engine_.database(s.table->database);
    const Table* names = db.schema.find_table("sqlite_sequence");
    if (!names) [[unlikely]] return fault_.corrupt();
    RowImage row(allocator_);
    if (!row.values.resize(2)) [[unlikely]] return false;
    row.values[0].borrow(ValueType::Text, s.table->name);
    row.values[1].set_integer(s.value);
    row.rowid = s.rowid;
    TableWriter* w;
    if (!writer_for(*names, &w) || (row.rowid == 0 && !next_rowid(*w, &row.rowid))) return false;
    if (!store_plain(names, row)) return false;
  }
  engine_.sequences_.clear();
  return true;
}

bool Changer::next_rowid(TableWriter& w, int64_t* out) {
  int64_t last = 0;
  if (!w.cursor.last()) return false;
  if (w.cursor.valid() && !w.cursor.rowid(&last)) return false;
  if (w.table->autoincrement) {
    Engine::Sequence* s;
    if (!sequence_of(*w.table, &s)) return false;
    if (s->value > last) last = s->value;
    if (last == INT64_MAX) return fault_.set(Code::Full);
    *out = last + 1;
    return true;
  }
  if (last < INT64_MAX) {
    *out = last + 1;
    return true;
  }
  // The last number is taken: any that is free will do.
  for (uint32_t i = 0; i < 100; ++i) {
    const int64_t id = static_cast<int64_t>(random_number() & (static_cast<uint64_t>(INT64_MAX) >> 1)) + 1;
    bool found;
    if (!w.cursor.find_rowid(id, &found)) return false;
    if (!found) {
      *out = id;
      return true;
    }
  }
  return fault_.set(Code::Full);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Constraints

bool Changer::unique_violated(Conflict how, const Table& t, const Index* index) {
  if (!index) {
    const bool named = t.rowid_column >= 0;
    return violated(how, named ? Code::ConstraintPrimaryKey : Code::ConstraintRowid, "UNIQUE constraint failed: ", t.name, ".", named ? t.columns[t.rowid_column].name : StringView("rowid"));
  }
  String what(allocator_);
  bool expressions = false;
  for (uint32_t i = 0; i < index->key_columns; ++i) expressions |= index->columns[i].column == kExpression;
  if (expressions) {
    if (!what.append("index '") || !what.append(index->name) || !what.push_back('\'')) [[unlikely]] return false;
  } else {
    for (uint32_t i = 0; i < index->key_columns; ++i) {
      const int32_t c = index->columns[i].column;
      if ((i && !what.append(", ")) || !what.append(t.name) || !what.push_back('.') || !what.append(c < 0 ? StringView("rowid") : t.columns[c].name)) [[unlikely]] return false;
    }
  }
  return violated(how, index->origin == 'p' ? Code::ConstraintPrimaryKey : Code::ConstraintUnique, "UNIQUE constraint failed: ", what);
}

bool Changer::check_row(TableWriter& w, RowImage& row, const RowKey* old, const SetPlan* set, Conflict how, const ChangePlan* plan, Outcome* outcome, Hit* hit) {
  const Table& t = *w.table;
  *outcome = Outcome::Done;
  // NOT NULL: generated columns come last.
  for (uint32_t pass = 0; pass < 1u + t.has_generated; ++pass) {
    bool filled = false;
    for (uint32_t c = 0; c < t.columns.count(); ++c) {
      const Column& column = t.columns[c];
      if (!column.not_null || static_cast<int32_t>(c) == t.rowid_column || (column.generated != nullptr) != (pass == 1) || (set && !set->changed[c]) || !row.values[c].is_null()) continue;
      Conflict on = how != Conflict::Default ? how : column.not_null_conflict;
      if (on == Conflict::Default) on = Conflict::Abort;
      if (on == Conflict::Replace) {
        if (column.default_expr && (!plain_.eval(column.default_expr, &row.values[c]) || !apply_affinity(allocator_, &row.values[c], column.affinity))) return false;
        filled = true;
        if (!row.values[c].is_null()) continue;
        on = Conflict::Abort;
      }
      if (on == Conflict::Ignore) {
        *outcome = Outcome::Skip;
        return true;
      }
      return violated(on, Code::ConstraintNotNull, "NOT NULL constraint failed: ", t.name, ".", column.name);
    }
    if (filled && t.has_generated && !generate(t, row)) return false;
  }
  if (!check_types(t, row)) return false;
  if (!engine_.settings().ignore_checks) {
    for (const Check& check : t.checks) {
      if (set) {
        bool touched = false;
        walk(check.expr, [&](Expr* e) {
          if (e->op == Op::Column) touched |= e->column < 0 ? set->rowid : set->changed[static_cast<uint64_t>(e->column)];
          return true;
        });
        if (!touched) continue;
      }
      Source* const outer = plain_.self;
      plain_.self = &row.source;
      Value v;
      bool ok;
      {
        const PureUse pure(engine_, "a CHECK constraint");
        ok = plain_.eval(check.expr, &v);
      }
      plain_.self = outer;
      if (!ok) return false;
      if (value_truth(v, true)) continue;
      if (how == Conflict::Ignore) {
        *outcome = Outcome::Skip;
        return true;
      }
      return violated(how == Conflict::Default || how == Conflict::Replace ? Conflict::Abort : how, Code::ConstraintCheck, "CHECK constraint failed: ", check.name.empty() ? check.text : check.name);
    }
  }
  if (!prepare_entries(w, row)) return false;
  bool replaced = false;
  if (!check_unique(w, row, old, how, plan, outcome, hit, &replaced)) return false;
  // Triggers that ran when rows were replaced may have put others in their place.
  if (replaced && *outcome == Outcome::Done && has_triggers(t, TriggerEvent::Delete)) return check_unique(w, row, old, Conflict::Abort, nullptr, outcome, hit, &replaced);
  return true;
}

bool Changer::check_unique(TableWriter& w, RowImage& row, const RowKey* old, Conflict how, const ChangePlan* plan, Outcome* outcome, Hit* hit, bool* replaced) {
  const Table& t = *w.table;
  struct Step {
    TableWriter::Entry* entry;     // nullptr: the rowid
    const UpsertPlan* upsert;
  };
  List<Step> steps(allocator_);
  const auto have = [&](const TableWriter::Entry* e) {
    for (const Step& s : steps)
      if (s.entry == e) return true;
    return false;
  };
  const UpsertPlan* any = nullptr;
  bool by_rowid = !t.without_rowid;
  // What ON CONFLICT names comes first, in that order.
  if (plan)
    for (const UpsertPlan* u : plan->upserts) {
      if (u->any) any = u;
      if (u->rowid && by_rowid) {
        if (!have(nullptr) && !steps.push_back(Step{nullptr, u})) [[unlikely]] return false;
      }
      for (UniquePointer<TableWriter::Entry>& e : w.entries)
        if (u->index && e->index == u->index && !have(e.get()) && !steps.push_back(Step{e.get(), u})) [[unlikely]] return false;
    }
  // A rowid that replaces waits for those that may refuse the row.
  const bool later = how == Conflict::Default && t.rowid_conflict == Conflict::Replace && !any;
  if (by_rowid && !later && !have(nullptr) && !steps.push_back(Step{nullptr, any})) [[unlikely]] return false;
  for (UniquePointer<TableWriter::Entry>& e : w.entries)
    if (e->index->unique && !have(e.get()) && !steps.push_back(Step{e.get(), any})) [[unlikely]] return false;
  if (by_rowid && later && !have(nullptr) && !steps.push_back(Step{nullptr, any})) [[unlikely]] return false;

  RowKey own(allocator_), other(allocator_);
  if (!copy_key(t, row, &own)) [[unlikely]] return false;
  const bool moved = !old || !same_key(t, own, *old);
  for (const Step& step : steps) {
    bool conflict = false;
    Conflict on = how;
    const Index* index = step.entry ? step.entry->index : nullptr;
    if (!index || index->primary_tree) {
      if (!moved) continue;
      if (!seek(t, w.cursor, own, &conflict)) return false;
      if (conflict) {
        other.rowid = own.rowid;
        other.values.clear();
        for (const Value& v : own.values)
          if (!other.values.push_back(v)) [[unlikely]] return false;
      }
      if (on == Conflict::Default) on = index ? index->on_conflict : t.rowid_conflict;
    } else {
      TableWriter::Entry& e = *step.entry;
      if (!e.included) continue;
      const ArrayView<const Value> key(e.values.view().data(), index->key_columns);
      bool null = false;
      for (const Value& v : key) null |= v.is_null();
      if (null) continue;
      int c = 1;
      if (!e.cursor.seek_key(key) || (e.cursor.valid() && !e.cursor.compare(key, &c))) return false;
      if (c == 0) {
        conflict = true;
        bool present;
        Value v;
        if (!t.without_rowid) {
          if (!e.cursor.field(index->columns.count() - 1, true, &v, &present)) return false;
          if (v.type() != ValueType::Integer) [[unlikely]] return fault_.corrupt();
          other.rowid = v.integer();
        } else {
          other.values.clear();
          for (uint32_t k = 0; k < t.primary->key_columns; ++k) {
            uint32_t field = 0;
            while (field < index->columns.count() && !(index->columns[field].column == t.primary->columns[k].column &&
                                                       (field >= index->key_columns || index->columns[field].collation == t.primary->columns[k].collation)))
              ++field;
            if (!e.cursor.field(field, true, &v, &present) || !v.own(allocator_) || !other.values.push_back(v)) return false;
          }
        }
        if (old && same_key(t, other, *old)) conflict = false;
      }
      if (on == Conflict::Default) on = index->on_conflict;
    }
    if (!conflict) continue;
    if (on == Conflict::Default) on = Conflict::Abort;
    if (step.upsert) {
      if (!step.upsert->nothing) {
        *outcome = Outcome::Update;
        hit->upsert = step.upsert;
        hit->key.rowid = other.rowid;
        hit->key.values.clear();
        for (const Value& v : other.values)
          if (!hit->key.values.push_back(v)) [[unlikely]] return false;
        return true;
      }
      on = Conflict::Ignore;
    }
    if (on == Conflict::Ignore) {
      *outcome = Outcome::Skip;
      return true;
    }
    if (on != Conflict::Replace) return unique_violated(on, t, index);
    *replaced = true;
    if (!delete_row(t, other, Conflict::Replace, nullptr, nullptr, engine_.settings().recursive_triggers, false)) return false;
  }
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// INSERT

bool Changer::run_insert(ChangePlan& plan, Frame& frame) {
  const Table& t = *plan.table;
  if (!t.view && !engine_.start_writing(t.database)) return false;
  if (t.autoincrement) {
    Engine::Sequence* s;
    if (!sequence_of(t, &s)) return false;
  }
  RowImage row(allocator_);
  if (plan.defaults) return insert_values(plan, frame, ArrayView<const Value>(), row);
  if (plan.gather) {
    Gather rows(allocator_);
    if (frame.run(plan.select, rows) == Flow::Fail) return false;
    List<Value> values(allocator_);
    for (const ArrayView<Packed>& r : rows.rows) {
      if (!values.resize(r.size())) [[unlikely]] return false;
      for (uint64_t i = 0; i < r.size(); ++i) r[i].load(&values[i]);
      if (!insert_values(plan, frame, values.view(), row)) return false;
    }
    return true;
  }
  struct Each final : RowSink {
    Each(Changer& changer, ChangePlan& plan, Frame& frame, RowImage& row) : changer(changer), plan(plan), frame(frame), image(row) {}
    Changer& changer;
    ChangePlan& plan;
    Frame& frame;
    RowImage& image;
    Flow row(ArrayView<const Value> values) override { return changer.insert_values(plan, frame, values, image) ? Flow::Go : Flow::Fail; }
  } each(*this, plan, frame, row);
  return frame.run(plan.select, each) != Flow::Fail;
}

bool Changer::insert_values(ChangePlan& plan, Frame& frame, ArrayView<const Value> values, RowImage& row) {
  const Table& t = *plan.table;
  if (engine_.cancelled()) [[unlikely]] return fault_.set(Code::Interrupt, "interrupted");
  if (t.view) return change_view_row(plan, frame, values);
  if (row.values.count() != t.columns.count() && !row.values.resize(t.columns.count())) [[unlikely]] return false;
  for (uint32_t c = 0; c < t.columns.count(); ++c) {
    Value& v = row.values[c];
    const int32_t field = plan.fields[c];
    if (field >= 0) {
      v = values[static_cast<uint64_t>(field)];
      v.mark_json(false);
    } else {
      v.set_null();
      if (t.columns[c].default_expr && !plain_.eval(t.columns[c].default_expr, &v)) return false;
    }
  }
  Value id;
  if (plan.rowid_field >= 0) id = values[static_cast<uint64_t>(plan.rowid_field)];
  return insert_row(t, row, &id, plan.on_conflict, &plan, &frame);
}

// `id`: the rowid that was given, or NULL.
bool Changer::insert_row(const Table& t, RowImage& row, Value* id, Conflict how, ChangePlan* plan, Frame* frame) {
  TableWriter* w;
  if (!writer_for(t, &w)) return false;
  const InUse use(*w);
  const bool given = !id->is_null();
  if (given && !to_rowid(*id, &row.rowid)) return false;
  bool skip = false;
  if (has_trigger(t, TriggerEvent::Insert, TriggerTime::Before, nullptr)) {
    if (!given) row.rowid = -1;
    if (!adapt(t, row) || !generate(t, row) || !fire(t, TriggerTime::Before, TriggerEvent::Insert, nullptr, nullptr, &row, how, &skip)) return false;
    if (skip) return true;
  }
  if (!given && !t.without_rowid && !next_rowid(*w, &row.rowid)) return false;
  if (t.autoincrement) {         // (a number counts as used even if the row does not get in)
    Engine::Sequence* s;
    if (!sequence_of(t, &s)) return false;
    if (row.rowid > s->value) s->value = row.rowid;
  }
  if (!adapt(t, row) || !generate(t, row)) return false;
  Outcome outcome;
  Hit hit(allocator_);
  if (!check_row(*w, row, nullptr, nullptr, how, plan, &outcome, &hit)) return false;
  if (outcome == Outcome::Skip) return true;
  if (outcome == Outcome::Update) {
    Source* excluded = frame->source(plan->excluded_cursor);
    if (!excluded) [[unlikely]] return false;
    excluded->set_table(&t);
    excluded->set_values(row.values.view());
    if (!t.without_rowid) excluded->set_rowid(row.rowid);
    return update_planned(*plan, *frame, hit.upsert->set, hit.upsert->where, ArrayView<const Value>(), hit.key, Conflict::Abort);
  }
  if (keys_matter(t, nullptr) && !check_keys(t, nullptr, &row, nullptr)) return false;
  if (!store(*w, row)) return false;
  if (!t.without_rowid) engine_.last_rowid_ = row.rowid;
  count(true);
  if (plan && plan->has_returning && !give_returning(*plan, *frame, row)) return false;
  return !has_trigger(t, TriggerEvent::Insert, TriggerTime::After, nullptr) || fire(t, TriggerTime::After, TriggerEvent::Insert, nullptr, nullptr, &row, how, &skip);
}

bool Changer::give_returning(const ChangePlan& plan, Frame& frame, RowImage& row) {
  Source* source = frame.source(plan.returning_cursor);
  if (!source) [[unlikely]] return false;
  source->reset();
  source->set_table(plan.table);
  source->set_values(row.values.view());
  if (!plan.table->without_rowid) source->set_rowid(row.rowid);
  List<Value> values(allocator_);
  if (!values.resize(plan.returning.count())) [[unlikely]] return false;
  for (uint32_t i = 0; i < plan.returning.count(); ++i)
    if (!frame.eval(plan.returning[i].expr, &values[i])) return false;
  ArrayView<Packed> kept;
  return answers_->add(values.view(), 0, &kept) && answer_rows_.push_back(kept);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// UPDATE and DELETE

bool Changer::delete_everything(const Table& t) {
  AttachedDatabase& db = engine_.database(t.database);
  if (!engine_.start_writing(t.database)) return false;
  uint64_t rows = 0, ignored;
  if (!db.tree.clear_tree(t.root, &rows)) return false;
  for (const Index* i : t.indexes)
    if (!i->primary_tree && !db.tree.clear_tree(i->root, &ignored)) return false;
  ++engine_.mutations_;
  engine_.total_changes_ += static_cast<int64_t>(rows);
  if (engine_.trigger_depth_ == 0) engine_.statement_changes_ += static_cast<int64_t>(rows);
  return true;
}

bool Changer::run_rows(ChangePlan& plan, Frame& frame) {
  const Table& t = *plan.table;
  if (plan.everything) return delete_everything(t);
  if (!t.view && !engine_.start_writing(t.database)) return false;
  Gather rows(allocator_);
  if (frame.run(plan.select, rows) == Flow::Fail) return false;
  if (plan.from && !t.view) {
    // A row that several others fit to is changed once, by the last of them.
    RowSet last(allocator_, plan.keys, engine_.encoding());
    List<Value> values(allocator_);
    if (t.without_rowid)
      for (uint32_t k = 0; k < plan.keys; ++k)
        if (!last.set_collations(ArrayView<const Collation>(&t.primary->columns[k].collation, 1))) [[unlikely]] return false;
    for (const ArrayView<Packed>& r : rows.rows) {
      if (!values.resize(r.size())) [[unlikely]] return false;
      for (uint64_t i = 0; i < r.size(); ++i) r[i].load(&values[i]);
      if (values[0].is_null()) continue;
      RowSet::Entry* entry;
      bool added;
      if (!last.add(values.view(), &entry, &added) || (!added && !last.replace(entry, values.view()))) [[unlikely]] return false;
    }
    Gather unique(allocator_);
    for (const RowSet::Entry& e : last.entries()) {
      for (uint64_t i = 0; i < e.row.size(); ++i) e.row[i].load(&values[i]);
      if (unique.row(values.view()) == Flow::Fail) [[unlikely]] return false;
    }
    if (!t.without_rowid) sort(unique.rows.view(), [](const ArrayView<Packed>& a, const ArrayView<Packed>& b) { return a[0].integer < b[0].integer; });
    rows.rows.clear();
    rows.store.clear();
    for (const ArrayView<Packed>& r : unique.rows) {
      for (uint64_t i = 0; i < r.size(); ++i) r[i].load(&values[i]);
      if (rows.row(values.view()) == Flow::Fail) [[unlikely]] return false;
    }
  }
  List<Value> values(allocator_);
  RowKey key(allocator_);
  for (const ArrayView<Packed>& r : rows.rows) {
    if (engine_.cancelled()) [[unlikely]] return fault_.set(Code::Interrupt, "interrupted");
    if (!values.resize(r.size())) [[unlikely]] return false;
    for (uint64_t i = 0; i < r.size(); ++i) r[i].load(&values[i]);
    if (t.view) {
      if (!change_view_row(plan, frame, values.view())) return false;
      continue;
    }
    if (!t.without_rowid) {
      key.rowid = values[0].integer();
    } else {
      key.values.clear();
      for (uint32_t k = 0; k < plan.keys; ++k)
        if (!key.values.push_back(values[k])) [[unlikely]] return false;
    }
    if (plan.kind == StatementKind::Delete) {
      if (!delete_row(t, key, Conflict::Default, &plan, &frame, true, true)) return false;
    } else if (!update_planned(plan, frame, plan.set, nullptr, plan.from ? values.view() : ArrayView<const Value>(), key, plan.on_conflict)) {
      return false;
    }
  }
  return true;
}

// Puts the values of SET in a row. `rowid` receives a new rowid.
bool Changer::set_values(const SetPlan& set, Frame& frame, ArrayView<const Value> gathered, RowImage& row, Value* rowid) {
  List<Value> several(allocator_);
  for (const SetGroup& g : set.groups) {
    if (gathered.size()) {
      if (!several.resize(g.width)) [[unlikely]] return false;
      for (uint32_t i = 0; i < g.width; ++i) several[i] = gathered[g.field + i];
    } else if (g.width == 1) {
      if (!several.resize(1) || !frame.eval(g.value, &several[0])) return false;
    } else if (!frame.eval_row(g.value, &several)) {
      return false;
    }
    for (uint32_t i = 0; i < g.width; ++i) {
      Value& v = several[i];
      v.mark_json(false);
      if (!v.own(allocator_)) [[unlikely]] return false;
      if (g.columns[i] == kRowid) *rowid = v;
      else row.values[static_cast<uint64_t>(g.columns[i])] = v;
    }
  }
  return true;
}

bool Changer::update_planned(ChangePlan& plan, Frame& frame, const SetPlan& set, const Expr* where, ArrayView<const Value> gathered, const RowKey& key, Conflict how) {
  struct Planned final : IFill {
    Planned(Changer& changer, ChangePlan& plan, Frame& frame, const SetPlan& set, const Expr* where, ArrayView<const Value> gathered)
        : changer(changer), plan(plan), frame(frame), set(set), where(where), gathered(gathered) {}
    Changer& changer;
    ChangePlan& plan;
    Frame& frame;
    const SetPlan& set;
    const Expr* where;
    ArrayView<const Value> gathered;
    bool fill(RowImage& old, RowImage& fresh, Value* rowid, bool* go) override {
      Source* source = frame.source(plan.target->cursor);
      if (!source) [[unlikely]] return false;
      source->reset();
      source->set_table(plan.table);
      source->set_values(old.values.view());
      if (!plan.table->without_rowid) source->set_rowid(old.rowid);
      const bool ok = (!where || frame.holds(where, go)) && (!*go || changer.set_values(set, frame, gathered, fresh, rowid));
      source->reset();
      return ok;
    }
  } fill(*this, plan, frame, set, where, gathered);
  return update_row(*plan.table, key, set, how, fill, &plan, &frame);
}

bool Changer::update_row(const Table& t, const RowKey& key, const SetPlan& set, Conflict how, IFill& fill, ChangePlan* plan, Frame* frame) {
  TableWriter* w;
  if (!writer_for(t, &w)) return false;
  const InUse use(*w);
  bool found, go = true, skip = false;
  if (!seek(t, w->cursor, key, &found)) return false;
  if (!found) return true;
  RowImage old(allocator_), fresh(allocator_);
  if (!read_row(t, w->cursor, &old) || !fresh.values.resize(old.values.count())) return false;
  for (uint64_t c = 0; c < old.values.count(); ++c) fresh.values[c] = old.values[c];
  fresh.rowid = old.rowid;
  Value id;
  if (!fill.fill(old, fresh, &id, &go)) return false;
  if (!go) return true;
  if (set.rowid && !to_rowid(id, &fresh.rowid)) return false;
  if (!adapt(t, fresh) || !generate(t, fresh)) return false;
  RowImage current(allocator_);
  RowImage* stored = &old;   // what is in the table now
  if (has_trigger(t, TriggerEvent::Update, TriggerTime::Before, &set)) {
    if (!fire(t, TriggerTime::Before, TriggerEvent::Update, &set, &old, &fresh, how, &skip)) return false;
    if (skip) return true;
    if (!seek(t, w->cursor, key, &found)) return false;
    if (!found) return true;
    if (!read_row(t, w->cursor, &current)) return false;
    stored = &current;
    for (uint32_t c = 0; c < t.columns.count(); ++c)
      if (!set.changed[c]) fresh.values[c] = current.values[c];
    if (!adapt(t, fresh) || !generate(t, fresh)) return false;
  }
  Outcome outcome;
  Hit hit(allocator_);
  if (!check_row(*w, fresh, &key, &set, how, nullptr, &outcome, &hit)) return false;
  if (outcome == Outcome::Skip) return true;
  const bool keys = keys_matter(t, &set);
  if (keys && !check_keys(t, &old, nullptr, &set)) return false;
  if (!remove_entries(*w, *stored, true)) return false;
  RowKey now(allocator_);
  if (!copy_key(t, fresh, &now)) [[unlikely]] return false;
  if ((keys || !same_key(t, key, now)) && !remove_tree_row(*w, key)) return false;
  if (keys && !check_keys(t, nullptr, &fresh, &set)) return false;
  if (!store(*w, fresh)) return false;
  if (keys && !act_on_children(t, old, &fresh, &set)) return false;
  count(true);
  if (plan && plan->has_returning && !give_returning(*plan, *frame, fresh)) return false;
  return !has_trigger(t, TriggerEvent::Update, TriggerTime::After, &set) || fire(t, TriggerTime::After, TriggerEvent::Update, &set, &old, &fresh, how, &skip);
}

bool Changer::delete_row(const Table& t, const RowKey& key, Conflict how, ChangePlan* plan, Frame* frame, bool triggers, bool counts) {
  TableWriter* w;
  if (!writer_for(t, &w)) return false;
  const InUse use(*w);
  bool found, skip = false;
  if (!seek(t, w->cursor, key, &found)) return false;
  if (!found) return true;
  const bool keys = keys_matter(t, nullptr);
  RowImage old(allocator_);
  const bool simple = !keys && w->entries.count() == (t.without_rowid ? 1 : 0) && !has_triggers(t, TriggerEvent::Delete) && !(plan && plan->has_returning);
  if (simple) {
    ++engine_.mutations_;
    if (!w->db.tree.remove(w->cursor)) return false;
    count(counts);
    return true;
  }
  if (!read_row(t, w->cursor, &old)) return false;
  RowImage current(allocator_);
  RowImage* stored = &old;
  if (triggers && has_trigger(t, TriggerEvent::Delete, TriggerTime::Before, nullptr)) {
    if (!fire(t, TriggerTime::Before, TriggerEvent::Delete, nullptr, &old, nullptr, how, &skip)) return false;
    if (skip) return true;
    if (!seek(t, w->cursor, key, &found)) return false;
    if (!found) return true;
    if (!read_row(t, w->cursor, &current)) return false;
    stored = &current;
  }
  if (keys && !check_keys(t, &old, nullptr, nullptr)) return false;
  if (!remove_entries(*w, *stored, false) || !remove_tree_row(*w, key)) return false;
  if (keys && !act_on_children(t, old, nullptr, nullptr)) return false;
  count(counts);
  if (plan && plan->has_returning && !give_returning(*plan, *frame, old)) return false;
  return !triggers || !has_trigger(t, TriggerEvent::Delete, TriggerTime::After, nullptr) || fire(t, TriggerTime::After, TriggerEvent::Delete, nullptr, &old, nullptr, how, &skip);
}

// INSTEAD OF triggers do all the work for a view.
bool Changer::change_view_row(ChangePlan& plan, Frame& frame, ArrayView<const Value> values) {
  const Table& t = *plan.table;
  RowImage old(allocator_), fresh(allocator_);
  bool skip = false;
  old.rowid = fresh.rowid = -1;
  const uint32_t n = t.columns.count();
  if (!old.values.resize(n) || !fresh.values.resize(n)) [[unlikely]] return false;
  if (plan.kind == StatementKind::Insert) {
    for (uint32_t c = 0; c < n; ++c)
      if (plan.fields[c] >= 0) fresh.values[c] = values[static_cast<uint64_t>(plan.fields[c])];
    fresh.show(t);
    if (!fire(t, TriggerTime::InsteadOf, TriggerEvent::Insert, nullptr, nullptr, &fresh, plan.on_conflict, &skip)) return false;
    return skip || !plan.has_returning || give_returning(plan, frame, fresh);
  }
  for (uint32_t c = 0; c < n; ++c) old.values[c] = fresh.values[c] = values[c];
  old.show(t);
  if (plan.kind == StatementKind::Delete) {
    if (!fire(t, TriggerTime::InsteadOf, TriggerEvent::Delete, nullptr, &old, nullptr, plan.on_conflict, &skip)) return false;
    return skip || !plan.has_returning || give_returning(plan, frame, old);
  }
  Source* source = frame.source(plan.target->cursor);
  if (!source) [[unlikely]] return false;
  source->reset();
  source->set_values(old.values.view());
  Value unused;
  const bool ok = set_values(plan.set, frame, plan.from ? values : ArrayView<const Value>(), fresh, &unused);
  source->reset();
  if (!ok) return false;
  fresh.show(t);
  if (!fire(t, TriggerTime::InsteadOf, TriggerEvent::Update, &plan.set, &old, &fresh, plan.on_conflict, &skip)) return false;
  return skip || !plan.has_returning || give_returning(plan, frame, fresh);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Triggers

bool Changer::fires(const Trigger& trigger, const Table& t, TriggerEvent event, TriggerTime time, const SetPlan* set) const {
  if (trigger.event != event || trigger.time != time || !same_name(trigger.table, t.name)) return false;
  if (!set || trigger.update_of.empty()) return true;
  for (const Name& n : trigger.update_of) {
    int32_t c = t.find_column(n.text);
    if (c == t.rowid_column) c = kRowid;
    if (set->sets(c)) return true;
  }
  return false;
}

bool Changer::has_trigger(const Table& t, TriggerEvent event, TriggerTime time, const SetPlan* set) {
  if (keys_only_) return false;
  for (const Trigger* x : engine_.database(t.database).schema.triggers)
    if (fires(*x, t, event, time, set)) return true;
  if (t.database != 1 && engine_.has_database(1))
    for (const Trigger* x : engine_.database(1).schema.triggers)
      if (fires(*x, t, event, time, set)) return true;
  return false;
}

bool Changer::has_triggers(const Table& t, TriggerEvent event) {
  return has_trigger(t, event, TriggerTime::Before, nullptr) || has_trigger(t, event, TriggerTime::After, nullptr) || has_trigger(t, event, TriggerTime::InsteadOf, nullptr);
}

bool Changer::fire(const Table& t, TriggerTime time, TriggerEvent event, const SetPlan* set, RowImage* old, RowImage* fresh, Conflict how, bool* skip) {
  *skip = false;
  if (keys_only_) return true;
  // Those in the temporary database first; the newest before the others.
  for (uint32_t round = 0; round < 2; ++round) {
    const uint32_t db = round ? t.database : 1;
    if (round ? false : t.database == 1 || !engine_.has_database(1)) continue;
    const Vec<Trigger*>& all = engine_.database(db).schema.triggers;
    for (uint32_t i = all.count(); i-- > 0;) {
      const Trigger* trigger = all[i];
      if (!fires(*trigger, t, event, time, set)) continue;
      if (!engine_.settings().recursive_triggers) {
        bool running = false;
        for (const UniquePointer<CompiledTrigger>& c : engine_.triggers_) running |= c->trigger == trigger && c->running;
        if (running) continue;
      }
      CompiledTrigger* compiled;
      if (!compile_trigger(trigger, &t, how, &compiled) || !run_trigger(*compiled, old, fresh, skip)) return false;
      if (*skip) return true;
    }
  }
  return true;
}

bool Changer::run_trigger(CompiledTrigger& trigger, RowImage* old, RowImage* fresh, bool* skip) {
  if (engine_.trigger_depth_ >= 1000 || !engine_.stack().enough()) return fault_.set(Code::Error, "too many levels of trigger recursion");
  Frame frame(engine_, trigger.arena, trigger.program);
  const auto show = [&](int32_t cursor, RowImage* row) {
    if (cursor < 0 || !row) return true;
    Source* s = frame.source(cursor);
    if (!s) [[unlikely]] return false;
    s->set_table(trigger.table);
    s->set_values(row->values.view());
    if (!trigger.table->without_rowid) s->set_rowid(row->rowid);
    return true;
  };
  if (!show(trigger.new_cursor, fresh) || !show(trigger.old_cursor, old)) [[unlikely]] return false;
  const int64_t last_rowid = engine_.last_rowid_;
  ++engine_.trigger_depth_;
  ++trigger.running;
  bool yes = true;
  bool ok = !trigger.when || frame.holds(trigger.when, &yes);
  if (ok && yes)
    for (ChangePlan* step : trigger.steps)
      if (!(ok = run(*step, frame))) break;
  --trigger.running;
  --engine_.trigger_depth_;
  engine_.last_rowid_ = last_rowid;
  if (!ok && engine_.raised_ == Conflict::Ignore && fault_.code() == Code::Abort) {   // RAISE(IGNORE)
    fault_.clear();
    engine_.raised_ = Conflict::Default;
    *skip = true;
    return true;
  }
  return ok;
}

}  // namespace database::sqlite
