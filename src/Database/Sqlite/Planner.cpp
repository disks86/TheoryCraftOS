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

// Chooses how the tables of a SELECT are read: in which order, and through which index.
#include "Database/Sqlite/Engine.hpp"
#include "Database/Sqlite/Resolver.hpp"
#include "Database/Sqlite/Run.hpp"

namespace database::sqlite {

namespace {

const Expr* plain(const Expr* e) {
  while (e->op == Op::Collate || e->op == Op::Shared) e = e->left;
  return e;
}

struct Constraint {
  uint32_t term = 0;
  Expr* own = nullptr;           // this table's side, without COLLATE
  Op op = Op::Equal;             // Equal, Is, In, Less, LessEqual, Greater, GreaterEqual
  Expr* value = nullptr;         // the other side, or the IN
  Affinity affinity = Affinity::None;
  Collation collation = Collation::Binary;
  uint64_t needs = 0;
  bool exact = false;            // it says all that the term says
};

struct Candidate {
  bool possible = false;
  double cost = 0, rows = 0;     // of going through it once
  double setup = 0;              // once for the whole statement
  bool ordered = false;
  Level level;
  Vec<uint32_t> used;            // the terms it takes care of
};

class Planner {
 public:
  Planner(Frame& frame, Select* s) : frame_(frame), engine_(frame.engine()), arena_(frame.arena()), fault_(frame.fault()), s_(s), plan_(s->plan) {}
  bool run();

 private:
  bool flatten();
  bool flatten_item(uint32_t at, bool* done);
  bool find_used();
  bool add_terms(Expr* e, int32_t on_item);
  uint64_t needs_of(Expr* e) const;
  bool reduce_outer_joins();
  bool collect_constraints(uint32_t item);
  bool add_constraint(uint32_t term, Expr* own, Op op, Expr* value, Expr* compared, bool exact, uint32_t item);
  bool consider(uint32_t item, uint64_t placed, bool first, Candidate* best);
  bool consider_index(uint32_t item, uint64_t placed, bool first, const Index* index, Candidate* best);
  void offer(Candidate& c, bool first, Candidate* best);
  bool order_of(uint32_t item, const Level& level, bool* backwards) const;
  bool partial_index_fits(uint32_t item, const Index* index) const;
  bool usable(const Constraint& c, uint64_t placed) const { return (c.needs & ~placed) == 0; }
  double rows_of(const SourceItem* item);
  double filtered(const Candidate& c, uint64_t placed) const;
  bool arrange(int32_t start, Vec<Candidate>* out, double* total);
  bool finish(Vec<Candidate>& chosen);

  Frame& frame_;
  Engine& engine_;
  Arena& arena_;
  Fault& fault_;
  Select* s_;
  SelectPlan* plan_;
  Vec<ConstraintTerm> terms_;
  ArrayView<Vec<Constraint>> constraints_;   // by item
  ArrayView<uint64_t> before_;               // by item: what has to be read before it
  bool right_joins_ = false;
  ArrayView<const OrderKey> wanted_;         // the order that would save sorting
  double limit_ = 0;                         // 0: none that is known
  Candidate alternative_;                    // a Hash for the item that consider() looked at last
};

uint64_t Planner::needs_of(Expr* e) const {
  uint64_t needs = 0;
  walk_deep(e, [&](Expr* x) {
    if (x->op == Op::Column)
      for (uint32_t i = 0; i < s_->from.count(); ++i) needs |= uint64_t{s_->from[i]->cursor == x->cursor} << i;
    return true;
  });
  return needs;
}

bool varies(Expr* e) {
  bool varying = false;
  walk_deep(e, [&](Expr* x) {
    varying |= x->op == Op::Function && x->function && (x->function->flags & kVaries);
    return true;
  });
  return varying;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// A subquery in FROM that only picks rows and columns becomes a part of the SELECT around it, so that its tables' indexes can be used.

bool Planner::flatten_item(uint32_t at, bool* done) {
  SourceItem* item = s_->from[at];
  Select* sub = item->select;
  *done = false;
  if (!sub || item->recursion || sub->prior || sub->values || sub->distinct || sub->limit || sub->from.empty()) return true;
  const SelectPlan* inner = sub->plan;
  if (inner->uses != 1 || inner->planned || inner->aggregate || inner->windows.count() || inner->first_recursive) return true;
  if (item->join & (kJoinLeft | kJoinRight)) return true;
  if (s_->from.count() + sub->from.count() > 65) return true;
  for (const SourceItem* i : s_->from)
    if (i->join & kJoinRight) return true;
  for (const SourceItem* i : sub->from)
    if (i->join & kJoinRight) return true;
  // Its order only matters (and can only be kept) when there is nothing else.
  if (sub->plan->order.count() &&
      (s_->from.count() > 1 || plan_->order.count() || plan_->aggregate || plan_->windows.count() || s_->distinct || s_->compound != Compound::None || s_->prior)) return true;
  for (const ResultColumn& r : sub->result) {
    bool fit = !varies(r.expr);
    walk(r.expr, [&](Expr* x) {
      fit = fit && !x->select;
      return true;
    });
    if (!fit) return true;
  }

  bool ok = true;
  const auto replace = [&](Expr* x) {
    if (x->op != Op::Column || x->cursor != item->cursor) return true;
    const StringView span = x->span;
    if (x->column < 0) {
      *x = Expr();
      x->span = span;
      return true;
    }
    const ResultColumn& r = sub->result[x->column];
    Expr* copy = copy_expression(arena_, r.expr);
    if (!copy) [[unlikely]] {
      ok = false;
      return false;
    }
    if (copy->op == Op::Column) {
      *x = *copy;
    } else {
      Expr shared;
      shared.op = Op::Shared;
      shared.left = copy;
      shared.height = copy->height + 1;
      *x = shared;
    }
    x->affinity = r.affinity;
    x->collation = r.collation;
    x->span = span;
    return false;
  };
  Select* const prior = s_->prior;   // (the other parts of a compound have nothing to do with it)
  s_->prior = nullptr;
  walk_select(s_, replace);
  s_->prior = prior;
  if (!ok) [[unlikely]] return false;
  for (OrderKey k : sub->plan->order) {
    if (k.result >= 0) {
      k.expr = copy_expression(arena_, sub->result[k.result].expr);
      if (!k.expr) [[unlikely]] return false;
      k.result = -1;
    }
    if (!plan_->order.push(arena_, k)) [[unlikely]] return false;
  }
  const auto add_condition = [&](Expr* e) {
    if (e) s_->where = s_->where ? make_expr(arena_, Op::And, s_->where, e) : e;
    return !e || s_->where;
  };
  if (!add_condition(item->on) || !add_condition(sub->where)) [[unlikely]] return false;
  Vec<SourceItem*> all;
  for (uint32_t i = 0; i < s_->from.count(); ++i) {
    if (i != at) {
      if (!all.push(arena_, s_->from[i])) [[unlikely]] return false;
      continue;
    }
    for (SourceItem* x : sub->from)
      if (!all.push(arena_, x)) [[unlikely]] return false;
    sub->from[0]->join = item->join;
  }
  s_->from = all;
  *done = true;
  return true;
}

bool Planner::flatten() {
  for (uint32_t i = 0; i < s_->from.count();) {
    bool done;
    if (!flatten_item(i, &done)) return false;
    if (!done) ++i;
  }
  return true;
}

bool Planner::find_used() {
  for (SourceItem* i : s_->from) i->used = 0;
  Select* const prior = s_->prior;
  s_->prior = nullptr;
  walk_select(s_, [&](Expr* x) {
    if (x->op != Op::Column || x->cursor < 0) return true;
    for (SourceItem* i : s_->from) {
      if (i->cursor != x->cursor || x->column < 0) continue;
      i->used |= uint64_t{1} << (x->column < 63 ? x->column : 63);
      if (i->table && i->table->columns[x->column].is_virtual()) i->used = ~uint64_t{0};
    }
    return true;
  });
  s_->prior = prior;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Conditions

bool Planner::add_terms(Expr* e, int32_t on_item) {
  while (e->op == Op::And) {
    if (!engine_.stack().enough()) [[unlikely]] return fault_.set(Code::Error, "Expression tree is too large (maximum depth 1000)");
    if (!add_terms(e->left, on_item)) return false;
    e = e->right;
  }
  ConstraintTerm t;
  t.expr = e;
  t.needs = needs_of(e);
  t.on_item = on_item;
  return terms_.push(arena_, t);
}

// A LEFT JOIN whose rows without a match are thrown out by the WHERE is an ordinary join.
bool Planner::reduce_outer_joins() {
  for (uint32_t i = 0; i < s_->from.count(); ++i) {
    SourceItem* item = s_->from[i];
    if ((item->join & (kJoinLeft | kJoinRight)) != kJoinLeft || right_joins_) continue;
    bool rejects = false;
    const auto is_own = [&](const Expr* e) {
      e = plain(e);
      return e->op == Op::Column && e->cursor == item->cursor;
    };
    for (const ConstraintTerm& t : terms_) {
      if (t.on_item >= 0) continue;
      const Expr* e = t.expr;
      if (e->op >= Op::Equal && e->op <= Op::GreaterEqual) rejects |= is_own(e->left) || is_own(e->right);
      else if (e->op == Op::NotNull || e->op == Op::Between || (e->op == Op::In && (e->select || e->list.count()) && !e->negated)) rejects |= is_own(e->left);
    }
    if (!rejects) continue;
    item->join &= static_cast<uint8_t>(~kJoinLeft);
    for (ConstraintTerm& t : terms_)
      if (t.on_item == static_cast<int32_t>(i)) t.on_item = -1;
  }
  return true;
}

bool Planner::add_constraint(uint32_t term, Expr* own, Op op, Expr* value, Expr* compared, bool exact, uint32_t item) {
  Constraint c;
  c.term = term;
  c.op = op;
  c.value = value;
  c.needs = value ? needs_of(op == Op::In ? compared : value) : 0;
  const uint64_t bit = uint64_t{1} << item;
  if (op == Op::In) {
    c.needs = 0;
    for (Expr* x : value->list) c.needs |= needs_of(x);
    if (value->select) {
      Expr holder;
      holder.op = Op::Exists;
      holder.select = value->select;
      c.needs |= needs_of(&holder);
    }
  }
  if (needs_of(own) != bit || (c.needs & bit)) return true;
  if (varies(own) || (op != Op::In && value && varies(value))) return true;
  if (op == Op::In) {
    c.affinity = value->select ? comparison_affinity(own, value->select->result[0].expr) : comparison_affinity(expression_affinity(own), Affinity::None);
    c.collation = expression_collation(own);
  } else if (compared) {
    c.affinity = comparison_affinity(own, compared);
    c.collation = value ? comparison_collation(own, compared) : expression_collation(own);
  }
  c.own = own;
  c.exact = exact;
  return constraints_[item].push(arena_, c);
}

bool Planner::collect_constraints(uint32_t i) {
  const SourceItem* item = s_->from[i];
  const auto mirrored = [](Op op) { return op == Op::Less ? Op::Greater : op == Op::LessEqual ? Op::GreaterEqual : op == Op::Greater ? Op::Less : op == Op::GreaterEqual ? Op::LessEqual : op; };
  for (uint32_t t = 0; t < terms_.count(); ++t) {
    const ConstraintTerm& term = terms_[t];
    if (!(term.needs >> i & 1)) continue;
    // Only the ON of an outer join says which of its rows match.
    if ((item->join & kJoinLeft) || right_joins_ ? term.on_item != static_cast<int32_t>(i) : term.on_item >= 0) continue;
    Expr* e = term.expr;
    if ((e->op >= Op::Equal && e->op <= Op::GreaterEqual && e->op != Op::NotEqual) || e->op == Op::Is) {
      const Expr *a = plain(e->left), *b = plain(e->right);
      if (a->op == Op::Vector && b->op == Op::Vector) {
        // (a, b) = (c, d) says something about each column, (a, b) < (c, d) about the first one.
        const uint32_t n = e->op == Op::Equal || e->op == Op::Is ? a->list.count() : 1;
        const Op op = e->op == Op::Less ? Op::LessEqual : e->op == Op::Greater ? Op::GreaterEqual : e->op;
        for (uint32_t k = 0; k < n; ++k)
          if (!add_constraint(t, a->list[k], op, b->list[k], b->list[k], false, i) || !add_constraint(t, b->list[k], mirrored(op), a->list[k], a->list[k], false, i)) return false;
        continue;
      }
      if (expression_width(e->left) != 1) continue;
      for (uint32_t side = 0; side < 2; ++side) {
        const uint32_t count = constraints_[i].count();
        if (!add_constraint(t, side ? e->right : e->left, side ? mirrored(e->op) : e->op, side ? e->left : e->right, side ? e->left : e->right, true, i)) return false;
        if (constraints_[i].count() > count) {
          constraints_[i].back().affinity = e->affinity;
          constraints_[i].back().collation = e->collation;
        }
      }
    } else if (e->op == Op::Between && !e->negated && expression_width(e->left) == 1) {
      if (!add_constraint(t, e->left, Op::GreaterEqual, e->list[0], e->list[0], false, i) || !add_constraint(t, e->left, Op::LessEqual, e->list[1], e->list[1], false, i)) return false;
    } else if (e->op == Op::In && !e->negated && expression_width(e->left) == 1 && (e->select || e->list.count())) {
      if (!add_constraint(t, e->left, Op::In, e, e->left, true, i)) return false;
    } else if (e->op == Op::IsNull) {
      Expr* null = make_expr(arena_, Op::Null);
      if (!null || !add_constraint(t, e->left, Op::Is, null, null, true, i)) [[unlikely]] return false;
    } else if (e->op == Op::Or) {
      // x = 1 OR x = 2 is x IN (1, 2)
      Vec<Expr*> todo;
      Vec<Expr*> values;
      const Expr* own = nullptr;
      const Expr* model = nullptr;
      bool fits = todo.push(arena_, e);
      for (uint32_t k = 0; fits && k < todo.count() && k < 2000; ++k) {
        Expr* x = todo[k];
        if (x->op == Op::Or) {
          fits = todo.push(arena_, x->left) && todo.push(arena_, x->right);
          continue;
        }
        if (x->op != Op::Equal || expression_width(x->left) != 1) {
          fits = false;
          break;
        }
        const uint64_t bit = uint64_t{1} << i;
        const bool left = needs_of(x->left) == bit && (needs_of(x->right) & bit) == 0, right = needs_of(x->right) == bit && (needs_of(x->left) & bit) == 0;
        Expr* mine = left ? x->left : x->right;
        if (!left && !right) fits = false;
        else if (!own) own = mine, model = x;
        else fits = same_expression(own, mine) && x->affinity == model->affinity && x->collation == model->collation;
        fits = fits && values.push(arena_, left ? x->right : x->left);
      }
      if (fits && own && todo.count() < 2000) {
        Expr* in = make_expr(arena_, Op::In, const_cast<Expr*>(own));
        if (!in) [[unlikely]] return false;
        in->list = values;
        const uint32_t count = constraints_[i].count();
        if (!add_constraint(t, in->left, Op::In, in, in->left, false, i)) return false;
        if (constraints_[i].count() > count) {
          Constraint& c = constraints_[i].back();
          // (the list is compared by the rules of IN; they have to be the same here)
          if (c.affinity != model->affinity || c.collation != model->collation) constraints_[i].remove_at(count);
        }
      }
    } else if (e->op == Op::Function && e->function && e->list.count() == 2 && (same_name(e->name.text, "like") || same_name(e->name.text, "glob")) && e->list[0]->op == Op::String) {
      // x LIKE 'abc%': between 'ABC' and 'abd', if the index does not look at the case either.
      const bool like = same_name(e->name.text, "like");
      const StringView pattern = e->list[0]->text;
      uint64_t n = 0;
      while (n < pattern.size() && pattern[n] != '%' && pattern[n] != '_' && pattern[n] != '*' && pattern[n] != '?' && pattern[n] != '[') ++n;
      const bool sensitive = !like || engine_.settings().case_sensitive_like;
      const Expr* own = plain(e->list[1]);
      if (n == 0 || own->op != Op::Column || own->affinity != Affinity::Text || static_cast<uint8_t>(pattern[n - 1]) >= 0x7F || is_digit(pattern[0]) || pattern[0] == '-') continue;
      if (frame_.encoding() != TextEncoding::Utf8) continue;
      Expr* low = make_expr(arena_, Op::String);
      Expr* high = make_expr(arena_, Op::String);
      const ByteView a = arena_.allocate(n), b = arena_.allocate(n);
      if (!low || !high || a.size() != n || b.size() != n) [[unlikely]] return false;
      for (uint64_t k = 0; k < n; ++k) {
        a[k] = static_cast<uint8_t>(sensitive ? pattern[k] : upper(pattern[k]));
        b[k] = static_cast<uint8_t>(sensitive ? pattern[k] : lower(pattern[k]));
      }
      ++b[n - 1];
      if (b[n - 1] == 'A' && !sensitive) continue;   // ('@' + 1 would be a letter)
      low->text = StringView(ConstByteView(a));
      high->text = StringView(ConstByteView(b));
      const uint32_t count = constraints_[i].count();
      if (!add_constraint(t, e->list[1], Op::GreaterEqual, low, low, false, i) || !add_constraint(t, e->list[1], Op::Less, high, high, false, i)) return false;
      for (uint32_t k = count; k < constraints_[i].count(); ++k) constraints_[i][k].collation = sensitive ? Collation::Binary : Collation::NoCase;
    }
  }
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Ways to read a table

double Planner::rows_of(const SourceItem* item) {
  if (item->table && item->table->builtin <= Builtin::Schema) return engine_.estimated_rows(item->table);
  if (item->recursion) return 1;
  return item->table ? 25 : 200;
}

// Whether the rows come in the order that is wanted, or the other way around.
bool Planner::order_of(uint32_t i, const Level& level, bool* backwards) const {
  const SourceItem* item = s_->from[i];
  if (!item->table || item->table->builtin > Builtin::Schema || wanted_.empty()) return false;
  const Table* table = item->table;
  const Index* index = level.path == Path::Index ? level.index : table->without_rowid ? table->primary : nullptr;
  if (level.path != Path::Scan && level.path != Path::Index && level.path != Path::Rowid) return false;
  for (const KeyPart& k : level.equal)
    if (k.in) return false;
  const bool alone = s_->from.count() == 1;
  if (level.path == Path::Rowid && level.equal.count()) return alone;   // one row at most
  bool decided = false;
  *backwards = false;
  uint32_t at = level.path == Path::Index ? level.equal.count() : 0;
  for (const OrderKey& key : wanted_) {
    const Expr* e = plain(key.result >= 0 ? s_->result[key.result].expr : key.expr);
    // What is the same in all rows orders nothing.
    if (level.path == Path::Index) {
      bool fixed = false;
      for (uint32_t k = 0; k < level.equal.count(); ++k)
        fixed |= e->op == Op::Column && e->cursor == item->cursor && e->column == index->columns[k].column && e->column != kRowid && index->columns[k].collation == key.collation;
      if (fixed) continue;
    }
    if (key.nulls_first == key.descending) return false;
    bool descending = key.descending, rowid = false;
    if (!index || (at < index->columns.count() && index->columns[at].column == kRowid)) {
      if (e->op != Op::Column || e->cursor != item->cursor || (e->column != kRowid && e->column != table->rowid_column)) return false;
      rowid = true;
    } else {
      if (at >= index->columns.count()) return false;
      const IndexColumn& c = index->columns[at];
      if (c.column == kExpression ? !same_expression(c.expr, e, kSelfCursor, item->cursor)
                                  : e->op != Op::Column || e->cursor != item->cursor || (e->column != c.column && !(e->column == kRowid && c.column == table->rowid_column))) return false;
      if (c.collation != key.collation) return false;
      descending = key.descending != c.descending;
      ++at;
    }
    if (decided && descending != *backwards) return false;
    *backwards = descending;
    decided = true;
    if (rowid) return alone || &key == &wanted_[wanted_.size() - 1];   // (no two rows of this table have the same one)
  }
  return true;
}

bool Planner::partial_index_fits(uint32_t i, const Index* index) const {
  if (!index->where) return true;
  const int32_t cursor = s_->from[i]->cursor;
  const bool outer = (s_->from[i]->join & kJoinLeft) || right_joins_;
  Vec<const Expr*> conditions;
  if (!conditions.push(arena_, index->where)) return false;
  for (uint32_t k = 0; k < conditions.count(); ++k) {
    const Expr* c = conditions[k];
    if (c->op == Op::And) {
      if (!conditions.push(arena_, c->left) || !conditions.push(arena_, c->right)) return false;
      continue;
    }
    bool implied = false;
    for (const ConstraintTerm& t : terms_) {
      if (outer ? t.on_item != static_cast<int32_t>(i) : t.on_item >= 0) continue;
      implied |= same_expression(c, t.expr, kSelfCursor, cursor);
      if (c->op != Op::NotNull) continue;
      // x IS NOT NULL follows from any comparison with x.
      const Expr* e = t.expr;
      if (e->op >= Op::Equal && e->op <= Op::GreaterEqual) implied |= same_expression(c->left, plain(e->left), kSelfCursor, cursor) || same_expression(c->left, plain(e->right), kSelfCursor, cursor);
      if (e->op == Op::Between || (e->op == Op::In && !e->negated)) implied |= same_expression(c->left, plain(e->left), kSelfCursor, cursor);
    }
    if (!implied) return false;
  }
  return true;
}

void Planner::offer(Candidate& c, bool first, Candidate* best) {
  if (first && wanted_.size()) {
    bool backwards = false;
    c.ordered = order_of(c.level.place, c.level, &backwards);
    if (c.ordered) {
      c.level.backwards = backwards;
      if (limit_ > 0 && limit_ < c.rows && s_->from.count() == 1) {   // it can stop early
        double share = limit_ / c.rows;
        for (const ConstraintTerm& t : terms_) {
          bool used = false;
          for (uint32_t u : c.used) used |= &terms_[u] == &t;
          if (!used) share = share * 4 < 1 ? share * 4 : 1;
        }
        c.cost *= share;
      }
    } else {
      double log = 1;
      for (double n = c.rows; n > 2; n /= 2) ++log;
      c.cost += c.rows * log * 0.4;
    }
  }
  if (best->possible && best->cost <= c.cost) return;
  *best = c;
  best->possible = true;
}

bool Planner::consider_index(uint32_t i, uint64_t placed, bool first, const Index* index, Candidate* best) {
  SourceItem* item = s_->from[i];
  const Table* table = item->table;
  if (!index->unknown_collation.empty() || !partial_index_fits(i, index)) return true;
  const double total = rows_of(item);
  Candidate c;
  Level& level = c.level;
  level.item = item;
  level.place = i;
  level.path = Path::Index;
  level.index = index;
  const auto fits = [&](const Constraint& x, const IndexColumn& column) {
    if (!usable(x, placed) || x.collation != column.collation) return false;
    const Expr* own = plain(x.own);
    Affinity affinity;
    if (column.column == kExpression) {
      if (!same_expression(column.expr, own, kSelfCursor, item->cursor)) return false;
      affinity = expression_affinity(column.expr);
    } else {
      if (own->op != Op::Column || own->column != (column.column == kRowid && table->rowid_column >= 0 ? table->rowid_column : column.column)) {
        if (!(own->op == Op::Column && own->column == kRowid && (column.column == kRowid || column.column == table->rowid_column))) return false;
      }
      affinity = column.column == kRowid ? Affinity::Integer : table->columns[column.column].affinity;
    }
    if (x.affinity == Affinity::Text) return affinity == Affinity::Text;
    return !is_numeric(x.affinity) || is_numeric(affinity);
  };
  c.rows = total;
  double lookups = 1;
  uint32_t at = 0;
  bool unique = false;
  const uint32_t searchable = index->primary_tree ? index->key_columns : index->columns.count();
  for (; at < searchable; ++at) {
    const Constraint* found = nullptr;
    for (const Constraint& x : constraints_[i])
      if ((x.op == Op::Equal || x.op == Op::Is || x.op == Op::In) && fits(x, index->columns[at]) && (!found || (found->op == Op::In && x.op != Op::In))) found = &x;
    if (!found) break;
    KeyPart part;
    part.value = found->op == Op::In ? nullptr : found->value;
    part.in = found->op == Op::In ? found->value : nullptr;
    part.affinity = found->affinity;
    part.matches_null = found->op == Op::Is;
    if (!level.equal.push(arena_, part) || (found->exact && !c.used.push(arena_, found->term))) [[unlikely]] return false;
    if (part.in) lookups *= part.in->select ? 25 : part.in->list.count();
    if (at < index->rows_per_key.size()) c.rows = static_cast<double>(index->rows_per_key[at]);
    else if (at < index->key_columns) c.rows = at == 0 ? (total < 20 ? total / 2 : 10) : c.rows > 2 ? c.rows * 0.8 : c.rows;
    unique = index->unique && at + 1 == index->key_columns;
    if (unique) c.rows = 1;
  }
  if (at < searchable && !unique) {
    for (const Constraint& x : constraints_[i]) {
      if (x.op == Op::Equal || x.op == Op::Is || x.op == Op::In || !fits(x, index->columns[at])) continue;
      const bool low = x.op == Op::Greater || x.op == Op::GreaterEqual;
      Expr*& end = low ? level.low : level.high;
      if (end) continue;
      end = x.value;
      (low ? level.low_inclusive : level.high_inclusive) = x.op == Op::GreaterEqual || x.op == Op::LessEqual;
      (low ? level.low_affinity : level.high_affinity) = x.affinity;
      if (x.exact && !c.used.push(arena_, x.term)) [[unlikely]] return false;
      c.rows *= 0.25;
    }
  }
  // Does the index have all that is needed?
  uint64_t missing = item->used;
  if (index->primary_tree) {
    missing = 0;
  } else {
    for (const IndexColumn& x : index->columns)
      if (x.column >= 0 && x.column < 63) missing &= ~(uint64_t{1} << x.column);
    if (table->rowid_column >= 0 && table->rowid_column < 63) missing &= ~(uint64_t{1} << table->rowid_column);
  }
  level.covering = missing == 0;
  const bool searching = level.equal.count() || level.low || level.high;
  const bool forced = !item->indexed_by.empty();
  if (!searching && (!level.covering || s_->changing) && !(first && wanted_.size()) && !forced && !index->where) return true;
  c.rows = c.rows * lookups < 1 ? 1 : c.rows * lookups;
  c.cost = lookups * 3 + c.rows * (index->primary_tree ? 1.0 : level.covering ? 0.7 : searching ? 2.2 : 3.0);
  offer(c, first, best);
  return true;
}

bool Planner::consider(uint32_t i, uint64_t placed, bool first, Candidate* best) {
  SourceItem* item = s_->from[i];
  Candidate c;
  c.level.item = item;
  c.level.place = i;
  const double total = rows_of(item);
  if (item->recursion || (item->table && item->table->builtin > Builtin::Schema)) {
    c.level.path = item->recursion ? Path::Recursive : Path::Function;
    c.rows = c.cost = total;
    if (c.level.path == Path::Function) {
      // Conditions on the arguments: WHERE json = '...'
      for (uint32_t k = 0; k < item->table->columns.count(); ++k) {
        if (!item->table->columns[k].hidden) continue;
        KeyPart part;
        for (const Constraint& x : constraints_[i])
          if (x.op == Op::Equal && usable(x, placed) && plain(x.own)->op == Op::Column && plain(x.own)->column == static_cast<int32_t>(k)) part.value = x.value;
        if (!c.level.equal.push(arena_, part)) [[unlikely]] return false;
      }
    }
    offer(c, false, best);
    if (first && wanted_.size()) best->cost += total;
    return true;
  }
  if (item->select) {
    c.level.path = first && !right_joins_ ? Path::Stream : Path::Rows;
    c.rows = total;
    c.cost = total;
    c.setup = first ? 0 : total * 2;
    offer(c, first, best);
  } else {
    const Table* table = item->table;
    if (item->indexed_by.empty()) {
      c.level.path = Path::Scan;
      c.rows = c.cost = total;
      offer(c, first, best);
      if (!table->without_rowid && table->builtin != Builtin::Schema) {
        Candidate r;
        r.level = Level();
        r.level.item = item;
        r.level.place = i;
        r.level.path = Path::Rowid;
        const auto is_rowid = [&](const Constraint& x) {
          const Expr* own = plain(x.own);
          return usable(x, placed) && is_numeric(x.affinity) && own->op == Op::Column && (own->column == kRowid || own->column == table->rowid_column);
        };
        const Constraint* found = nullptr;
        for (const Constraint& x : constraints_[i])
          if ((x.op == Op::Equal || x.op == Op::In) && is_rowid(x) && (!found || found->op == Op::In)) found = &x;
        if (found) {
          KeyPart part;
          part.value = found->op == Op::In ? nullptr : found->value;
          part.in = found->op == Op::In ? found->value : nullptr;
          part.affinity = found->affinity;
          if (!r.level.equal.push(arena_, part) || (found->exact && !r.used.push(arena_, found->term))) [[unlikely]] return false;
          r.rows = part.in ? (part.in->select ? 25 : part.in->list.count()) : 1;
          r.cost = r.rows * 2;
          offer(r, first, best);
        } else {
          r.rows = total;
          for (const Constraint& x : constraints_[i]) {
            if (x.op == Op::Equal || x.op == Op::Is || x.op == Op::In || !is_rowid(x)) continue;
            const bool low = x.op == Op::Greater || x.op == Op::GreaterEqual;
            Expr*& end = low ? r.level.low : r.level.high;
            if (end) continue;
            end = x.value;
            (low ? r.level.low_inclusive : r.level.high_inclusive) = x.op == Op::GreaterEqual || x.op == Op::LessEqual;
            (low ? r.level.low_affinity : r.level.high_affinity) = x.affinity;
            if (x.exact && !r.used.push(arena_, x.term)) [[unlikely]] return false;
            r.rows *= 0.25;
          }
          if (r.level.low || r.level.high) {
            r.cost = r.rows + 1;
            offer(r, first, best);
          }
        }
      }
    }
    if (!item->not_indexed || table->without_rowid)
      for (const Index* index : table->indexes) {
        if (!item->indexed_by.empty() && !same_name(index->name, item->indexed_by.text)) continue;
        if (item->not_indexed && !index->primary_tree) continue;
        if (!consider_index(i, placed, first, index, best)) return false;
      }
    if (!best->possible) return fault_.set(Code::Error, "no query solution");
  }
  // For tables further in: gather the rows once, and find them by what has to be equal.
  if (!first && total > 8 && !(item->table && item->table->without_rowid) && item->indexed_by.empty() && !item->not_indexed) {
    Candidate h;
    h.level.item = item;
    h.level.place = i;
    h.level.path = Path::Hash;
    for (const Constraint& x : constraints_[i]) {
      if (x.op != Op::Equal || !x.exact || !usable(x, placed) || x.needs == 0) continue;
      KeyPart part;
      part.value = x.value;
      part.own = x.own;
      part.affinity = x.affinity;
      part.collation = x.collation;
      if (!h.level.equal.push(arena_, part) || !h.used.push(arena_, x.term)) [[unlikely]] return false;
    }
    if (h.level.equal.count()) {
      h.rows = total < 100 ? total / 10 : 10;
      if (h.rows < 1) h.rows = 1;
      h.cost = 1.5 + h.rows;
      h.setup = total * 2.5;
      if (!best->possible || best->cost > h.cost) {
        // (worth it only if it is asked often enough: arrange() knows how often)
        h.possible = true;
        alternative_ = h;
      }
    }
  }
  return true;
}

// The part of the rows that is left after the conditions that can be looked at once `item` is there, but that are not what finds its rows.
double Planner::filtered(const Candidate& c, uint64_t placed) const {
  const uint64_t bit = uint64_t{1} << c.level.place;
  double share = 1;
  for (uint32_t k = 0; k < terms_.count(); ++k) {
    const ConstraintTerm& t = terms_[k];
    if (!(t.needs & bit) || (t.needs & ~(placed | bit)) || t.on_item >= 0) continue;
    bool used = false;
    for (uint32_t u : c.used) used |= u == k;
    if (!used) share *= t.expr->op == Op::Equal || t.expr->op == Op::Is ? 0.1 : 0.5;
  }
  return share < 0.001 ? 0.001 : share;
}

// Puts the items in an order, beginning with `start` (-1: the one that looks best).
bool Planner::arrange(int32_t start, Vec<Candidate>* out, double* total) {
  const uint32_t n = s_->from.count();
  uint64_t placed = 0;
  double rows = 1;
  *total = 0;
  *out = Vec<Candidate>();
  for (uint32_t step = 0; step < n; ++step) {
    Candidate best;
    double best_cost = 0, best_rows = 0;
    for (uint32_t i = 0; i < n; ++i) {
      if ((placed >> i & 1) || (before_[i] & ~placed)) continue;
      if (step == 0 && start >= 0 && i != static_cast<uint32_t>(start)) continue;
      if (right_joins_ && i != step) continue;
      Candidate c;
      alternative_ = Candidate();
      if (!consider(i, placed, step == 0, &c)) return false;
      double cost = c.setup + rows * c.cost;
      if (alternative_.possible && alternative_.setup + rows * alternative_.cost < cost) {
        c = alternative_;
        cost = c.setup + rows * c.cost;
      }
      // What comes after it depends on how many rows there are then.
      const double left = c.rows * filtered(c, placed), weighed = cost + rows * left;
      if (best.possible && weighed >= best_cost) continue;
      best = c;
      best_cost = weighed;
      best_rows = left;
    }
    if (!best.possible) {
      *total = -1;
      return true;
    }
    *total += best.setup + rows * best.cost;
    rows *= best_rows;
    if (rows < 1) rows = 1;
    if (rows > 1e15) rows = 1e15;
    placed |= uint64_t{1} << best.level.place;
    if (!out->push(arena_, best)) [[unlikely]] return false;
  }
  return true;
}

bool Planner::finish(Vec<Candidate>& chosen) {
  uint64_t placed = 0;
  for (ConstraintTerm& t : terms_) t.used = false;
  for (Candidate& c : chosen)
    for (uint32_t u : c.used) terms_[u].used = true;
  const uint32_t n = chosen.count();
  for (ConstraintTerm& t : terms_) {
    if (t.needs != 0 || t.on_item >= 0 || varies(t.expr)) continue;
    t.used = true;
    if (!plan_->first.push(arena_, t.expr)) [[unlikely]] return false;
  }
  for (uint32_t k = 0; k < n; ++k) {
    Level level = chosen[k].level;
    const uint32_t i = level.place;
    level.left = level.item->join & kJoinLeft;
    level.right = level.item->join & kJoinRight;
    placed |= uint64_t{1} << i;
    for (ConstraintTerm& t : terms_) {
      if (t.used) continue;
      if (t.on_item >= 0) {
        if (t.on_item != static_cast<int32_t>(i)) continue;
        if (!level.match.push(arena_, t.expr)) [[unlikely]] return false;
      } else {
        if (right_joins_ || varies(t.expr) ? k + 1 < n : (t.needs & ~placed) != 0) continue;
        if (!level.filter.push(arena_, t.expr)) [[unlikely]] return false;
      }
      t.used = true;
    }
    // A RIGHT JOIN has to know which rows had no match.
    if (level.right && level.path == Path::Stream) level.path = Path::Rows;
    if (!plan_->levels.push(arena_, level)) [[unlikely]] return false;
  }
  return true;
}

bool Planner::run() {
  if (plan_->planned) return true;
  plan_->planned = true;
  if (!flatten() || !find_used()) return false;
  const uint32_t n = s_->from.count();
  for (const SourceItem* i : s_->from) right_joins_ |= (i->join & kJoinRight) != 0;
  if (s_->where && !add_terms(s_->where, -1)) return false;
  for (uint32_t i = 0; i < n; ++i) {
    const SourceItem* item = s_->from[i];
    if (item->on && !add_terms(item->on, right_joins_ || (item->join & kJoinLeft) ? static_cast<int32_t>(i) : -1)) return false;
  }
  if (n == 0) {
    for (const ConstraintTerm& t : terms_)
      if (!plan_->first.push(arena_, t.expr)) [[unlikely]] return false;
    return true;
  }
  if (!reduce_outer_joins()) return false;
  constraints_ = arena_.make_array<Vec<Constraint>>(n);
  before_ = arena_.make_array<uint64_t>(n);
  if (constraints_.size() != n || before_.size() != n) [[unlikely]] return false;
  for (uint32_t i = 0; i < n; ++i) {
    if (!collect_constraints(i)) return false;
    const SourceItem* item = s_->from[i];
    if (item->join & (kJoinLeft | kJoinCross)) before_[i] = (uint64_t{1} << i) - 1;
    for (Expr* e : item->arguments) before_[i] |= needs_of(e);
  }

  // Is there an order that would save work?
  OrderKey extreme_key;
  const bool one_table = n == 1 && s_->from[0]->table && s_->from[0]->table->builtin <= Builtin::Schema;
  if (plan_->aggregate) {
    if (s_->group_by.empty() && plan_->aggregates.count() == 1 && one_table) {
      const Expr* call = plan_->aggregates[0];
      const Aggregate kind = call->function->aggregate;
      if (kind == Aggregate::Count && call->list.empty() && !call->filter && terms_.empty() && plan_->group_columns.empty()) plan_->count_only = true;
      if ((kind == Aggregate::Min || kind == Aggregate::Max) && !call->filter) {
        extreme_key.expr = call->list[0];
        extreme_key.descending = kind == Aggregate::Max;
        extreme_key.nulls_first = !extreme_key.descending;
        extreme_key.collation = expression_collation(call->list[0]);
        wanted_ = ArrayView<const OrderKey>(&extreme_key, 1);
        limit_ = 1;
      }
    }
  } else if (plan_->windows.empty() && plan_->order.count() && !right_joins_) {
    wanted_ = ArrayView<const OrderKey>(plan_->order.begin(), plan_->order.count());
    if (s_->limit && s_->limit->op == Op::Integer && s_->limit->integer >= 0 && !s_->distinct) {
      limit_ = static_cast<double>(s_->limit->integer) + 1;
      if (s_->offset && s_->offset->op == Op::Integer && s_->offset->integer > 0) limit_ += static_cast<double>(s_->offset->integer);
      else if (s_->offset) limit_ = 0;
    }
  }

  Vec<Candidate> best, trial;
  double best_cost = -1, cost;
  if (!arrange(-1, &best, &best_cost)) return false;
  if (n > 1 && n <= 12 && !right_joins_)
    for (uint32_t i = 0; i < n; ++i) {
      if (before_[i]) continue;
      if (!arrange(static_cast<int32_t>(i), &trial, &cost)) return false;
      if (cost < 0 || (best_cost >= 0 && cost >= best_cost * 0.999)) continue;
      best = trial;
      best_cost = cost;
    }
  if (best_cost < 0) return fault_.set(Code::Error, "no query solution");
  if (best[0].ordered) {
    if (extreme_key.expr) plan_->extreme = extreme_key.descending ? 2 : 1;
    else plan_->in_order = true;
  }
  return finish(best);
}

}  // namespace

bool plan_select(Frame& frame, Select* s) {
  Planner planner(frame, s);
  return planner.run();
}

}  // namespace database::sqlite
