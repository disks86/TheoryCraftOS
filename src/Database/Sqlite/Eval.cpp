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

// What expressions give.
#include "Database/Sqlite/Engine.hpp"
#include "Database/Sqlite/Numeric.hpp"
#include "Database/Sqlite/Resolver.hpp"
#include "Database/Sqlite/Run.hpp"

namespace database::sqlite {

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Sources

bool Source::open_table(Engine& engine, const Table* table, const Index* index) {
  BTree& tree = engine.database(table->database).tree;
  kind_ = index && !index->primary_tree ? Kind::Index : Kind::Table;
  table_ = table;
  index_ = kind_ == Kind::Index ? index : nullptr;
  null_row = found_ = has_rowid_ = false;
  allocators::IAllocator& allocator = engine.allocator();
  // (a cursor belongs to the tree of one database)
  if (!cursor_ || tree_ != &tree) {
    cursor_ = UniquePointer<Cursor>::make(allocator, tree);
    index_cursor_.reset();
    if (!cursor_) [[unlikely]] return false;
  }
  tree_ = &tree;
  if (table->without_rowid) key_ = table->primary->key_info(tree.encoding());
  cursor_->open(table->root, table->without_rowid ? &key_ : nullptr);
  if (!index_) return true;
  if (!index_cursor_ && !(index_cursor_ = UniquePointer<Cursor>::make(allocator, tree))) [[unlikely]] return false;
  index_key_ = index->key_info(tree.encoding());
  index_cursor_->open(index->root, &index_key_);
  index_fields_.clear();
  for (uint32_t c = 0; c < table->columns.count(); ++c) {
    int32_t field = -1;
    for (uint32_t i = 0; i < index->columns.count() && field < 0; ++i) {
      const int32_t column = index->columns[i].column;
      if (column == static_cast<int32_t>(c) || (column == kRowid && static_cast<int32_t>(c) == table->rowid_column)) field = static_cast<int32_t>(i);
    }
    if (!index_fields_.push_back(field)) [[unlikely]] return false;
  }
  return true;
}

bool Source::rowid(Engine& engine, int64_t* out) {
  if (has_rowid_) {
    *out = rowid_;
    return true;
  }
  if (kind_ == Kind::Table) return cursor_->rowid(out);
  if (kind_ == Kind::Index) {
    Value v;
    bool present;
    if (!index_cursor_->field(index_->columns.count() - 1, false, &v, &present)) return false;
    if (v.type() != ValueType::Integer) [[unlikely]] return engine.fault().corrupt();
    *out = v.integer();
    return true;
  }
  *out = 0;
  return true;
}

bool Source::find_row(Engine& engine) {
  if (kind_ != Kind::Index || found_) return true;
  if (!table_->without_rowid) {
    int64_t id;
    bool found;
    if (!rowid(engine, &id) || !cursor_->find_rowid(id, &found)) return false;
    if (!found) [[unlikely]] return engine.fault().corrupt();
  } else {
    const Index& primary = *table_->primary;
    if (!probe_.resize(primary.key_columns)) [[unlikely]] return false;
    for (uint32_t k = 0; k < primary.key_columns; ++k) {
      int32_t field = -1;
      for (uint32_t i = 0; i < index_->columns.count() && field < 0; ++i)
        if (index_->columns[i].column == primary.columns[k].column && (i >= index_->key_columns || index_->columns[i].collation == primary.columns[k].collation)) field = static_cast<int32_t>(i);
      bool present;
      if (field < 0) [[unlikely]] return engine.fault().corrupt();
      if (!index_cursor_->field(static_cast<uint32_t>(field), false, &probe_[k], &present)) return false;
    }
    int c = 1;
    if (!cursor_->seek_key(probe_.view()) || (cursor_->valid() && !cursor_->compare(probe_.view(), &c))) return false;
    if (c != 0) [[unlikely]] return engine.fault().corrupt();
  }
  found_ = true;
  return true;
}

// A row that is older than the column (ALTER TABLE ADD COLUMN) has the column's default.
bool Source::default_value(Frame& frame, int32_t column, Value* out) {
  const Column& c = table_->columns[column];
  if (!c.default_expr) {
    out->set_null();
    return true;
  }
  return frame.eval(c.default_expr, out) && apply_affinity(frame.allocator(), out, c.affinity);
}

bool Source::column(Frame& frame, int32_t column, Value* out) {
  if (null_row) {
    out->set_null();
    return true;
  }
  switch (kind_) {
    case Kind::Values:
      if (column < 0 || (table_ && column == table_->rowid_column && has_rowid_)) {
        if (has_rowid_) out->set_integer(rowid_);
        else out->set_null();
        return true;
      }
      if (static_cast<uint64_t>(column) >= values_.size()) {
        out->set_null();
        return true;
      }
      *out = values_[column];
      return true;
    case Kind::Packed:
      if (column < 0 || static_cast<uint64_t>(column) >= packed_.size()) {
        if (column < 0 && has_rowid_) out->set_integer(rowid_);
        else out->set_null();
        return true;
      }
      packed_[column].load(out);
      return true;
    case Kind::None: out->set_null(); return true;
    default: break;
  }
  if (column < 0 || column == table_->rowid_column) {
    int64_t id;
    if (!rowid(frame.engine(), &id)) return false;
    out->set_integer(id);
    return true;
  }
  const Column& c = table_->columns[column];
  bool present = false;
  if (kind_ == Kind::Index && index_fields_[column] >= 0) {
    if (!index_cursor_->field(static_cast<uint32_t>(index_fields_[column]), false, out, &present)) return false;
  } else if (c.is_virtual()) {
    if (generating_ > table_->columns.count()) return frame.fault().set(Code::Error, "generated column loop on \"", c.name, "\"");
    ++generating_;
    Source* const outer = frame.self;
    frame.self = this;
    Value v;
    const PureUse pure(frame.engine(), "a generated column");
    const bool ok = frame.eval(c.generated, &v) && apply_affinity(frame.allocator(), &v, c.affinity) && v.own(frame.allocator());
    *out = util::move(v);
    frame.self = outer;
    --generating_;
    return ok;
  } else {
    if (!find_row(frame.engine())) return false;
    if (!cursor_->field(static_cast<uint32_t>(c.position), false, out, &present)) return false;
    if (!present) return default_value(frame, column, out);
  }
  if (c.affinity == Affinity::Real && out->type() == ValueType::Integer) out->set_real(static_cast<double>(out->integer()));
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Frames

Frame::Frame(Engine& engine, Arena& arena, Program& program)
    : engine_(engine), allocator_(engine.allocator()), arena_(arena), fault_(engine.fault()), program_(program), sources_(allocator_), selects_(allocator_), hashes_(allocator_) {}

TextEncoding Frame::encoding() const { return engine_.encoding(); }

Source* Frame::source(int32_t cursor) {
  if (cursor == kSelfCursor) return self;
  const uint64_t i = static_cast<uint64_t>(cursor);
  if (i >= sources_.count() && !sources_.resize(program_.cursors > i ? program_.cursors : i + 1)) [[unlikely]] return nullptr;
  if (!sources_[i]) sources_[i] = UniquePointer<Source>::make(allocator_, allocator_);
  return sources_[i].get();
}

SelectState* Frame::select_state(uint32_t id) {
  if (id >= selects_.count() && !selects_.resize(program_.selects > id ? program_.selects : id + 1)) [[unlikely]] return nullptr;
  if (!selects_[id]) selects_[id] = UniquePointer<SelectState>::make(allocator_, allocator_);
  return selects_[id].get();
}

HashState* Frame::hash_state(int32_t cursor) {
  const uint64_t i = static_cast<uint64_t>(cursor);
  if (i >= hashes_.count() && !hashes_.resize(program_.cursors > i ? program_.cursors : i + 1)) [[unlikely]] return nullptr;
  if (!hashes_[i]) hashes_[i] = UniquePointer<HashState>::make(allocator_);
  return hashes_[i].get();
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Operators

bool arithmetic(Op op, const Value& left, const Value& right, TextEncoding encoding, Value* out) {
  if (op == Op::BitAnd || op == Op::BitOr || op == Op::ShiftLeft || op == Op::ShiftRight) {
    if (left.is_null() || right.is_null()) {
      out->set_null();
      return true;
    }
    const int64_t a = value_integer(left, encoding);
    int64_t b = value_integer(right, encoding);
    if (op == Op::BitAnd) {
      out->set_integer(a & b);
    } else if (op == Op::BitOr) {
      out->set_integer(a | b);
    } else {
      bool to_left = op == Op::ShiftLeft;
      if (b < 0) {
        to_left = !to_left;
        b = b > -64 ? -b : 64;
      }
      if (b >= 64) out->set_integer(a >= 0 || to_left ? 0 : -1);
      else out->set_integer(to_left ? static_cast<int64_t>(static_cast<uint64_t>(a) << b) : a >> b);
    }
    return true;
  }
  const Value a = numeric_operand(left, encoding), b = numeric_operand(right, encoding);
  if (a.is_null() || b.is_null()) {
    out->set_null();
    return true;
  }
  if (a.type() == ValueType::Integer && b.type() == ValueType::Integer) {
    const int64_t x = a.integer(), y = b.integer();
    int64_t r;
    switch (op) {
      case Op::Add:
        if (!__builtin_add_overflow(x, y, &r)) return out->set_integer(r), true;
        break;
      case Op::Subtract:
        if (!__builtin_sub_overflow(x, y, &r)) return out->set_integer(r), true;
        break;
      case Op::Multiply:
        if (!__builtin_mul_overflow(x, y, &r)) return out->set_integer(r), true;
        break;
      case Op::Divide:
        if (y == 0) return out->set_null(), true;
        if (y != -1 || x != INT64_MIN) return out->set_integer(x / y), true;
        break;
      default:
        if (y == 0) return out->set_null(), true;
        return out->set_integer(y == -1 ? 0 : x % y), true;
    }
  }
  const double x = value_real(a), y = value_real(b);
  switch (op) {
    case Op::Add: out->set_real(x + y); break;
    case Op::Subtract: out->set_real(x - y); break;
    case Op::Multiply: out->set_real(x * y); break;
    case Op::Divide:
      if (y == 0) out->set_null();
      else out->set_real(x / y);
      break;
    default: {
      const int64_t i = value_integer(left, encoding), k = value_integer(right, encoding);   // ('1e2' is 1 here)
      if (k == 0) out->set_null();
      else out->set_real(k == -1 ? 0.0 : static_cast<double>(i % k));
      break;
    }
  }
  return true;
}

bool prepare_comparison(allocators::IAllocator& allocator, Affinity affinity, Value* a, Value* b) {
  if (is_numeric(affinity)) {
    if (a->is_text()) apply_comparison_numeric(a);
    if (b->is_text()) apply_comparison_numeric(b);
  } else if (affinity == Affinity::Text) {
    if (a->is_number() && !make_text(allocator, a)) [[unlikely]] return false;
    if (b->is_number() && !make_text(allocator, b)) [[unlikely]] return false;
  }
  return true;
}

namespace {
bool comparison_result(Op op, int c) {
  switch (op) {
    case Op::Equal: case Op::Is: return c == 0;
    case Op::NotEqual: case Op::IsNot: return c != 0;
    case Op::Less: return c < 0;
    case Op::LessEqual: return c <= 0;
    case Op::Greater: return c > 0;
    default: return c >= 0;
  }
}
}  // namespace

// Compares two rows of values; NULLs make the answer unknown, unless what is in front of them decides it.
bool Frame::compare_rows(const Expr* e, const Expr* left, const Expr* right, Op op, Value* out) {
  (void)e;
  List<Value> a(allocator_), b(allocator_);
  if (!eval_row(left, &a) || !eval_row(right, &b)) return false;
  const auto part = [](const Expr* x, uint32_t i) -> const Expr* {
    while (x->op == Op::Shared || x->op == Op::Collate) x = x->left;
    return x->op == Op::Vector ? x->list[i] : x->op == Op::Subquery ? x->select->result[i].expr : x;
  };
  const bool is = op == Op::Is || op == Op::IsNot, equality = is || op == Op::Equal || op == Op::NotEqual;
  bool unknown = false;
  for (uint32_t i = 0; i < a.count() && i < b.count(); ++i) {
    const Expr *x = part(left, i), *y = part(right, i);
    if (!is && (a[i].is_null() || b[i].is_null())) {
      unknown = true;
      if (equality) continue;
      out->set_null();
      return true;
    }
    if (!prepare_comparison(allocator_, comparison_affinity(x, y), &a[i], &b[i])) [[unlikely]] return false;
    const int c = compare_values(a[i], b[i], comparison_collation(x, y), encoding());
    if (c == 0) continue;
    out->set_bool(comparison_result(op, c));
    return true;
  }
  if (unknown) out->set_null();
  else out->set_bool(comparison_result(op, 0));
  return true;
}

bool Frame::eval_comparison(const Expr* e, Value* out) {
  if (expression_width(e->left) != 1) return compare_rows(e, e->left, e->right, e->op, out);
  Value a, b;
  if (!eval(e->left, &a)) return false;
  const bool is = e->op == Op::Is || e->op == Op::IsNot;
  if (a.is_null() && !is) {
    // (the other side is looked at all the same: it may fail)
    if (e->right->op != Op::Subquery && !eval(e->right, &b)) return false;
    out->set_null();
    return true;
  }
  // Reading the other side may move what `a` points to: a table changes only between rows, so it does not.
  if (!eval(e->right, &b)) return false;
  if (!is && b.is_null()) {
    out->set_null();
    return true;
  }
  if (!prepare_comparison(allocator_, e->affinity, &a, &b)) [[unlikely]] return false;
  out->set_bool(comparison_result(e->op, compare_values(a, b, e->collation, encoding())));
  return true;
}

bool Frame::holds(const Expr* e, bool* out) {
  Value v;
  if (!eval(e, &v)) return false;
  *out = value_truth(v, false, encoding());
  return true;
}

bool Frame::eval_row(const Expr* e, List<Value>* out) {
  while (e->op == Op::Shared || e->op == Op::Collate) e = e->left;
  out->clear();
  if (e->op == Op::Subquery && e->select->result.count() > 1) return eval_subquery(e, out);
  if (e->op == Op::Vector) {
    if (!out->resize(e->list.count())) [[unlikely]] return false;
    for (uint32_t i = 0; i < e->list.count(); ++i)
      if (!eval(e->list[i], &(*out)[i])) return false;
    return true;
  }
  return out->resize(1) && eval(e, &(*out)[0]);
}

bool Frame::eval_case(const Expr* e, Value* out) {
  Value base;
  const bool wide = e->left && expression_width(e->left) != 1;
  if (e->left && !wide && !eval(e->left, &base)) return false;
  for (uint32_t i = 0; i + 1 < e->list.count(); i += 2) {
    bool match;
    if (!e->left) {
      if (!holds(e->list[i], &match)) return false;
    } else if (wide) {
      Value v;
      if (!compare_rows(e, e->left, e->list[i], Op::Equal, &v)) return false;
      match = value_truth(v, false, encoding());
    } else {
      Value a = base, b;
      if (!eval(e->list[i], &b)) return false;
      match = !a.is_null() && !b.is_null();
      if (match) {
        if (!prepare_comparison(allocator_, comparison_affinity(e->left, e->list[i]), &a, &b)) [[unlikely]] return false;
        match = compare_values(a, b, comparison_collation(e->left, e->list[i]), encoding()) == 0;
      }
    }
    if (match) return eval(e->list[i + 1], out);
  }
  if (e->right) return eval(e->right, out);
  out->set_null();
  return true;
}

bool Frame::eval_function(const Expr* e, Value* out) {
  const FunctionInfo* info = e->function;
  if (!info) return fault_.set(Code::Error, "unknown function: ", e->name.text, "()");
  const uint32_t n = e->list.count();
  if (!info->call) {   // those that look only at the arguments they need
    if (info->data == kCoalesceFunction) {
      for (uint32_t i = 0; i < n; ++i) {
        if (!eval(e->list[i], out)) return false;
        if (!out->is_null()) return true;
      }
      return true;
    }
    for (uint32_t i = 0; i + 1 < n; i += 2) {   // iif(condition, value, condition, value, ..., otherwise)
      bool yes;
      if (!holds(e->list[i], &yes)) return false;
      if (yes) return eval(e->list[i + 1], out);
    }
    if (n % 2) return eval(e->list[n - 1], out);
    out->set_null();
    return true;
  }
  constexpr uint32_t kFew = 6;
  Value few[kFew];
  List<Value> many(allocator_);
  if (n > kFew && !many.resize(n)) [[unlikely]] return false;
  const ArrayView<Value> arguments = n > kFew ? many.view() : ArrayView<Value>(few).first(n);
  for (uint32_t i = 0; i < n; ++i)
    if (!eval(e->list[i], &arguments[i])) return false;
  Collation collation = Collation::Binary;
  bool found = false;
  for (uint32_t i = 0; i < n && !found; ++i) collation = expression_collation(e->list[i], &found);
  Value result;
  Call call{engine_, allocator_, fault_, ArrayView<const Value>(arguments.data(), arguments.size()), result, found ? collation : Collation::Binary, *info};
  if (!info->call(call)) return false;
  if (result.has_bytes() && result.text().size() > kMaxValueBytes) [[unlikely]] return fault_.set(Code::TooBig);
  if (!result.own(allocator_)) [[unlikely]] return false;   // (it may be a part of an argument)
  *out = util::move(result);
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Subqueries

namespace {
struct FirstRow final : RowSink {
  FirstRow(allocators::IAllocator& allocator, List<Value>* out) : allocator(allocator), out(out) {}
  allocators::IAllocator& allocator;
  List<Value>* out;
  bool seen = false;
  Flow row(ArrayView<const Value> values) override {
    seen = true;
    if (!out) return Flow::Stop;
    for (uint64_t i = 0; i < values.size() && i < out->count(); ++i) {
      (*out)[i] = values[i];
      if (!(*out)[i].own(allocator)) [[unlikely]] return Flow::Fail;
    }
    return Flow::Stop;
  }
};
// The i-th value on the left of IN, and the collation it is compared with: that of the left side or, if it has none, of the column of the subquery.
const Expr* in_left(const Expr* e, uint64_t i) {
  const Expr* left = e->left;
  while (left->op == Op::Collate || left->op == Op::Shared) left = left->left;
  return left->op == Op::Vector ? left->list[i] : left->op == Op::Subquery ? left->select->result[i].expr : e->left;
}
Collation in_collation(const Expr* e, uint64_t i) { return e->select ? comparison_collation(in_left(e, i), e->select->result[i].expr) : expression_collation(in_left(e, i)); }

struct IntoSet final : RowSink {
  IntoSet(Frame& frame, const Expr* e, RowSet& set) : frame(frame), e(e), set(set), row_copy(frame.allocator()) {}
  Frame& frame;
  const Expr* e;
  RowSet& set;
  List<Value> row_copy;
  Flow row(ArrayView<const Value> values) override {
    if (row_copy.count() != values.size() && !row_copy.resize(values.size())) [[unlikely]] return Flow::Fail;
    bool null = false;
    for (uint64_t i = 0; i < values.size(); ++i) {
      row_copy[i] = values[i];
      if (!prepare_comparison(frame.allocator(), comparison_affinity(in_left(e, i), e->select->result[i].expr), &row_copy[i], &row_copy[i])) [[unlikely]] return Flow::Fail;
      null |= row_copy[i].is_null();
    }
    set.has_null |= null;
    if (null && values.size() == 1) return Flow::Go;
    bool added;
    return set.add(row_copy.view(), nullptr, &added) ? Flow::Go : Flow::Fail;
  }
};
struct IntoRows final : RowSink {
  explicit IntoRows(SelectState& state) : state(state) {}
  SelectState& state;
  Flow row(ArrayView<const Value> values) override {
    ArrayView<Packed> kept;
    return state.store->add(values, 0, &kept) && state.rows.push_back(kept) ? Flow::Go : Flow::Fail;
  }
};
}  // namespace

bool Frame::eval_subquery(const Expr* e, List<Value>* out) {
  SelectState* state = select_state(e->select->plan->id);
  if (!state) [[unlikely]] return false;
  if (!out->resize(e->select->result.count())) [[unlikely]] return false;
  if (state->ready) {
    for (uint64_t i = 0; i < out->count(); ++i) (*out)[i] = state->values[i];
    return true;
  }
  for (Value& v : *out) v.set_null();
  FirstRow sink(allocator_, out);
  if (run(e->select, sink) == Flow::Fail) return false;
  if (!e->select->plan->correlated) {
    state = select_state(e->select->plan->id);
    if (!state->values.resize(out->count())) [[unlikely]] return false;
    for (uint64_t i = 0; i < out->count(); ++i) state->values[i] = (*out)[i];
    state->ready = true;
  }
  return true;
}

bool Frame::eval_exists(const Expr* e, Value* out) {
  SelectState* state = select_state(e->select->plan->id);
  if (!state) [[unlikely]] return false;
  if (!state->ready) {
    FirstRow sink(allocator_, nullptr);
    if (run(e->select, sink) == Flow::Fail) return false;
    state->exists = sink.seen;
    state->ready = !e->select->plan->correlated;
  }
  out->set_bool(state->exists);
  return true;
}

bool Frame::in_values(const Expr* e, RowSet** out, UniquePointer<RowSet>* keep) {
  const bool remembered = e->select || e->slot;
  SelectState* state = remembered ? select_state(e->select ? e->select->plan->id : e->slot - 1) : nullptr;
  if (remembered && !state) [[unlikely]] return false;
  if (state && state->ready) {
    *out = state->set.get();
    return true;
  }
  const uint32_t width = expression_width(e->left);
  *keep = UniquePointer<RowSet>::make(allocator_, allocator_, width, encoding());
  if (!*keep) [[unlikely]] return false;
  for (uint32_t i = 0; i < width; ++i) {
    const Collation c = in_collation(e, i);
    if (!(*keep)->set_collations(ArrayView<const Collation>(&c, 1))) [[unlikely]] return false;
  }
  bool constant = remembered;
  if (e->select) {
    IntoSet sink(*this, e, **keep);
    if (run(e->select, sink) == Flow::Fail) return false;
    constant = !e->select->plan->correlated;
  } else {
    const Affinity affinity = comparison_affinity(expression_affinity(e->left), Affinity::None);
    List<Value> row(allocator_);
    for (const Expr* x : e->list) {
      if (!eval_row(x, &row)) return false;
      bool null = false;
      for (uint64_t i = 0; i < row.count(); ++i) {
        const Affinity a = width == 1 ? affinity : comparison_affinity(expression_affinity(in_left(e, i)), Affinity::None);
        if (!prepare_comparison(allocator_, a, &row[i], &row[i])) [[unlikely]] return false;
        null |= row[i].is_null();
      }
      (*keep)->has_null |= null;
      bool added;
      if (!(null && width == 1) && !(*keep)->add(row.view(), nullptr, &added)) [[unlikely]] return false;
    }
  }
  *out = keep->get();
  if (constant) {
    state = select_state(e->select ? e->select->plan->id : e->slot - 1);
    state->set = util::move(*keep);
    state->ready = true;
    *out = state->set.get();
  }
  return true;
}

bool Frame::eval_in(const Expr* e, Value* out) {
  const uint32_t width = expression_width(e->left);
  if (!e->select && e->list.empty()) {   // nothing is in an empty list, not even NULL
    out->set_bool(e->negated);
    return true;
  }
  List<Value> row(allocator_);
  Value one;
  if (width == 1 ? !eval(e->left, &one) : !eval_row(e->left, &row)) return false;
  if (!e->select && e->slot == 0) {
    // A short list: one after the other.
    if (width == 1 && one.is_null()) {
      out->set_null();
      return true;
    }
    const Affinity affinity = comparison_affinity(expression_affinity(e->left), Affinity::None);
    const Collation collation = expression_collation(e->left);
    bool unknown = false;
    for (const Expr* x : e->list) {
      if (width == 1) {
        Value a = one, b;
        if (!eval(x, &b)) return false;
        if (b.is_null()) {
          unknown = true;
          continue;
        }
        if (!prepare_comparison(allocator_, affinity, &a, &b)) [[unlikely]] return false;
        if (compare_values(a, b, collation, encoding()) != 0) continue;
      } else {
        Value v;
        if (!compare_rows(e, e->left, x, Op::Equal, &v)) return false;
        unknown |= v.is_null();
        if (!value_truth(v, false, encoding())) continue;
      }
      out->set_bool(!e->negated);
      return true;
    }
    if (unknown) out->set_null();
    else out->set_bool(e->negated);
    return true;
  }
  if (!one.own(allocator_)) [[unlikely]] return false;   // (the subquery may move the cursor it was read from)
  RowSet* set;
  UniquePointer<RowSet> keep;
  if (!in_values(e, &set, &keep)) return false;
  if (set->entries().count() == 0 && !set->has_null) {
    out->set_bool(e->negated);
    return true;
  }
  ArrayView<Value> key = width == 1 ? ArrayView<Value>(&one, 1) : row.view();
  bool null = false;
  for (uint32_t i = 0; i < width; ++i) {
    const Affinity own = expression_affinity(in_left(e, i));
    const Affinity a = e->select ? comparison_affinity(own, expression_affinity(e->select->result[i].expr)) : comparison_affinity(own, Affinity::None);
    if (!prepare_comparison(allocator_, a, &key[i], &key[i])) [[unlikely]] return false;
    null |= key[i].is_null();
  }
  if (!null && set->find(ArrayView<const Value>(key.data(), key.size()))) {
    out->set_bool(!e->negated);
    return true;
  }
  if (!null && !set->has_null) {
    out->set_bool(e->negated);
    return true;
  }
  if (width == 1) {
    out->set_null();
    return true;
  }
  // Several columns with a NULL somewhere: unknown only if a row fits in all the others.
  bool unknown = false;
  for (const RowSet::Entry& entry : set->entries()) {
    bool fits = true;
    for (uint32_t i = 0; i < width && fits; ++i) {
      Value v;
      entry.row[i].load(&v);
      if (v.is_null() || key[i].is_null()) continue;
      fits = compare_values(key[i], v, expression_collation(in_left(e, i)), encoding()) == 0;   // (SQLite looks at the left side alone here)
    }
    unknown |= fits;
  }
  if (unknown) out->set_null();
  else out->set_bool(e->negated);
  return true;
}

bool Frame::keep_rows(Select* s, SelectState* state) {
  state->rows_ready = false;
  state->rows.clear();
  state->store = UniquePointer<RowStore>::make(allocator_, allocator_);
  if (!state->store) [[unlikely]] return false;
  IntoRows sink(*state);
  if (run(s, sink) == Flow::Fail) return false;
  state->rows_ready = true;
  return true;
}

bool Frame::whole_number(const Expr* e, int64_t* out) {
  Value v;
  if (!eval(e, &v)) return false;
  if (v.has_bytes() || v.type() == ValueType::Real) {
    if (!apply_affinity(allocator_, &v, Affinity::Numeric)) [[unlikely]] return false;
    if (v.type() == ValueType::Real && real_is_integer(v.real(), real_to_integer(v.real()))) v.set_integer(real_to_integer(v.real()));
  }
  if (v.type() != ValueType::Integer) return fault_.set(Code::Mismatch);
  *out = v.integer();
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

bool Frame::eval(const Expr* e, Value* out) {
  if (!engine_.stack().enough()) [[unlikely]] return fault_.set(Code::Error, "Expression tree is too large (maximum depth 1000)");
  switch (e->op) {
    case Op::Null: out->set_null(); return true;
    case Op::Integer: out->set_integer(e->integer); return true;
    case Op::Real: out->set_real(e->real); return true;
    case Op::String: out->borrow(ValueType::Text, e->text); return true;
    case Op::Blob: out->borrow(ValueType::Blob, e->text); return true;
    case Op::Variable: {
      const ArrayView<const Value> parameters = engine_.parameters();
      if (e->slot - 1 < parameters.size()) *out = parameters[e->slot - 1];
      else out->set_null();
      return true;
    }
    case Op::Column: {
      Source* s = source(e->cursor);
      if (!s) [[unlikely]] return false;
      return s->column(*this, e->column, out);
    }
    case Op::Shared: case Op::Collate: return eval(e->left, out);
    case Op::Not: {
      Value v;
      if (!eval(e->left, &v)) return false;
      if (v.is_null()) out->set_null();
      else out->set_bool(!value_truth(v, false, encoding()));
      return true;
    }
    case Op::Negate: {
      Value v;
      if (!eval(e->left, &v)) return false;
      return arithmetic(Op::Subtract, Value::of(0), v, encoding(), out);
    }
    case Op::Plus: return eval(e->left, out);
    case Op::BitNot: {
      Value v;
      if (!eval(e->left, &v)) return false;
      if (v.is_null()) out->set_null();
      else out->set_integer(~value_integer(v, encoding()));
      return true;
    }
    case Op::IsNull: case Op::NotNull: {
      Value v;
      if (expression_width(e->left) != 1) return scalar_error();
      if (!eval(e->left, &v)) return false;
      out->set_bool(v.is_null() == (e->op == Op::IsNull));
      return true;
    }
    case Op::IsTrue: {
      Value v;
      if (!eval(e->left, &v)) return false;
      const bool wanted = e->integer & 1, negated = e->integer & 2;
      const bool is = !v.is_null() && value_truth(v, false, encoding()) == wanted;
      out->set_bool(is != negated);
      return true;
    }
    case Op::And: case Op::Or: {
      // false AND anything is false, true OR anything is true
      const bool decides = e->op == Op::Or;
      Value a, b;
      if (!eval(e->left, &a)) return false;
      if (!a.is_null() && value_truth(a, false, encoding()) == decides) {
        out->set_bool(decides);
        return true;
      }
      if (!eval(e->right, &b)) return false;
      if (!b.is_null() && value_truth(b, false, encoding()) == decides) out->set_bool(decides);
      else if (a.is_null() || b.is_null()) out->set_null();
      else out->set_bool(!decides);
      return true;
    }
    case Op::Equal: case Op::NotEqual: case Op::Less: case Op::LessEqual: case Op::Greater: case Op::GreaterEqual: case Op::Is: case Op::IsNot: return eval_comparison(e, out);
    case Op::Add: case Op::Subtract: case Op::Multiply: case Op::Divide: case Op::Remainder: case Op::BitAnd: case Op::BitOr: case Op::ShiftLeft: case Op::ShiftRight: {
      Value a, b;
      if (!eval(e->left, &a) || !eval(e->right, &b)) return false;
      return arithmetic(e->op, a, b, encoding(), out);
    }
    case Op::Concat: {
      Value a, b;
      if (!eval(e->left, &a) || !eval(e->right, &b)) return false;
      if (a.is_null() || b.is_null()) {
        out->set_null();
        return true;
      }
      String x(allocator_), y(allocator_);
      StringView left, right;
      if (!value_text(a, &x, &left, encoding()) || !value_text(b, &y, &right, encoding())) [[unlikely]] return false;
      if (left.size() + right.size() > kMaxValueBytes) [[unlikely]] return fault_.set(Code::TooBig);
      SharedBytes bytes;
      const uint64_t size = left.size() + right.size();
      if (!bytes.create(allocator_, size ? size : 1)) [[unlikely]] return false;
      (void)bytes.bytes().copy_from(left.bytes());
      (void)bytes.bytes().dropped(left.size()).copy_from(right.bytes());
      out->share(ValueType::Text, bytes, 0, size);
      return true;
    }
    case Op::Between: {
      Value low, high;
      if (expression_width(e->left) != 1) {
        if (!compare_rows(e, e->left, e->list[0], Op::GreaterEqual, &low) || !compare_rows(e, e->left, e->list[1], Op::LessEqual, &high)) return false;
      } else {
        Value v;
        if (!eval(e->left, &v)) return false;
        for (uint32_t i = 0; i < 2; ++i) {
          Value a = v, b;
          if (!eval(e->list[i], &b)) return false;
          Value& r = i ? high : low;
          if (a.is_null() || b.is_null()) continue;
          if (!prepare_comparison(allocator_, comparison_affinity(e->left, e->list[i]), &a, &b)) [[unlikely]] return false;
          const int c = compare_values(a, b, comparison_collation(e->left, e->list[i]), encoding());
          r.set_bool(i ? c <= 0 : c >= 0);
        }
      }
      const bool no = (!low.is_null() && !low.integer()) || (!high.is_null() && !high.integer());
      if (no) out->set_bool(e->negated);
      else if (low.is_null() || high.is_null()) out->set_null();
      else out->set_bool(!e->negated);
      return true;
    }
    case Op::In: return eval_in(e, out);
    case Op::Case: return eval_case(e, out);
    case Op::Cast: return eval(e->left, out) && cast_value(allocator_, out, e->affinity, encoding());
    case Op::Function: return eval_function(e, out);
    case Op::Exists: return eval_exists(e, out);
    case Op::Subquery: {
      List<Value> row(allocator_);
      if (!eval_subquery(e, &row)) return false;
      *out = row[0];
      return true;
    }
    case Op::Field: {
      List<Value> row(allocator_);
      if (!eval_subquery(e->left, &row)) return false;
      *out = row[static_cast<uint64_t>(e->column)];
      return true;
    }
    case Op::Raise: return engine_.raise(e->raise, e->name.text);
    default: return scalar_error();
  }
}

}  // namespace database::sqlite
