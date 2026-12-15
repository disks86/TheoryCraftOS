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

// Window functions.
#include "Database/Sqlite/Engine.hpp"
#include "Database/Sqlite/Numeric.hpp"
#include "Database/Sqlite/Resolver.hpp"
#include "Database/Sqlite/SelectRun.hpp"
#include "Database/Sqlite/Sort.hpp"

namespace database::sqlite {

uint32_t WindowRun::width(const SelectPlan& plan) { return plan.windows.count() + plan.window_columns.count(); }

WindowRun::Layout WindowRun::layout_of(uint32_t w) const {
  uint32_t at = width(plan_);
  for (uint32_t i = 0;; ++i) {
    const Expr* call = plan_.windows[i];
    Layout l;
    l.partition = at;
    l.order = l.partition + call->window->partition.count();
    l.arguments = l.order + call->window->order.count();
    l.filter = l.arguments + call->list.count();
    if (i == w) return l;
    at = l.filter + 1;
  }
}

bool WindowRun::gather(Frame& frame, const SelectPlan& plan, List<Value>* row) {
  const auto add = [&](const Expr* e) {
    Value v;
    return frame.eval(e, &v) && v.own(frame.allocator()) && row->push_back(util::move(v));
  };
  for (const Expr* call : plan.windows) {
    for (const Expr* e : call->window->partition)
      if (!add(e)) return false;
    for (const OrderTerm& t : call->window->order)
      if (!add(t.expr)) return false;
    for (const Expr* e : call->list)
      if (!add(e)) return false;
    bool counts = true;
    if (call->filter && !frame.holds(call->filter, &counts)) return false;
    if (!row->push_back(Value::of(counts))) [[unlikely]] return false;
  }
  return true;
}

bool WindowRun::same_sorting(uint32_t a, uint32_t b) const {
  const WindowSpec &x = *plan_.windows[a]->window, &y = *plan_.windows[b]->window;
  if (x.partition.count() != y.partition.count() || x.order.count() != y.order.count()) return false;
  for (uint32_t i = 0; i < x.partition.count(); ++i)
    if (!same_expression(x.partition[i], y.partition[i])) return false;
  for (uint32_t i = 0; i < x.order.count(); ++i)
    if (x.order[i].descending != y.order[i].descending || x.order[i].nulls_first() != y.order[i].nulls_first() || !same_expression(x.order[i].expr, y.order[i].expr)) return false;
  return true;
}

bool WindowRun::sort_for(uint32_t w) {
  const WindowSpec& spec = *plan_.windows[w]->window;
  const Layout l = layout_of(w);
  const uint32_t n = spec.partition.count() + spec.order.count();
  if (n == 0 || rows_.count() < 2) return true;
  List<OrderKey> keys(frame_.allocator());
  List<ArrayView<Packed>> spare(frame_.allocator());
  if (!keys.resize(n) || !spare.resize(rows_.count())) [[unlikely]] return false;
  for (uint32_t i = 0; i < spec.partition.count(); ++i) keys[i].collation = expression_collation(spec.partition[i]);
  for (uint32_t i = 0; i < spec.order.count(); ++i) {
    OrderKey& k = keys[spec.partition.count() + i];
    k.collation = expression_collation(spec.order[i].expr);
    k.descending = spec.order[i].descending;
    k.nulls_first = spec.order[i].nulls_first();
  }
  stable_sort(rows_.view(), spare.view(), [&](const ArrayView<Packed>& a, const ArrayView<Packed>& b) {
    return compare_packed(ArrayView<const Packed>(a.data() + l.partition, n), ArrayView<const Packed>(b.data() + l.partition, n), keys.view(), frame_.encoding()) < 0;
  });
  return true;
}

bool WindowRun::run() {
  // From the last function to the first: the order the first one needs is the one the rows end up in.
  const uint32_t n = plan_.windows.count();
  for (uint32_t w = n; w-- > 0;) {
    if ((w + 1 == n || !same_sorting(w, w + 1)) && !sort_for(w)) return false;
    if (!run_window(w)) return false;
  }
  return true;
}

// Whether two rows are equal in their ORDER BY.
bool WindowRun::peers(uint32_t w, uint64_t a, uint64_t b) const {
  const WindowSpec& spec = *plan_.windows[w]->window;
  const Layout l = layout_of(w);
  for (uint32_t i = 0; i < spec.order.count(); ++i) {
    Value x, y;
    rows_[a][l.order + i].load(&x);
    rows_[b][l.order + i].load(&y);
    if (compare_values(x, y, expression_collation(spec.order[i].expr), frame_.encoding()) != 0) return false;
  }
  return true;
}

bool WindowRun::load_arguments(uint32_t w, uint64_t row, List<Value>* out) const {
  const uint32_t n = plan_.windows[w]->list.count();
  if (out->count() != n && !out->resize(n)) [[unlikely]] return false;
  const uint32_t at = layout_of(w).arguments;
  for (uint32_t i = 0; i < n; ++i) rows_[row][at + i].load(&(*out)[i]);
  return true;
}

bool WindowRun::store_result(uint32_t w, uint64_t row, const Value& v) { return store_.pack(v, &rows_[row][w]); }

bool WindowRun::run_window(uint32_t w) {
  const WindowSpec& spec = *plan_.windows[w]->window;
  const Layout l = layout_of(w);
  for (uint64_t first = 0; first < rows_.count();) {
    uint64_t end = first + 1;
    for (bool same = true; end < rows_.count(); end += same) {
      for (uint32_t i = 0; same && i < spec.partition.count(); ++i) {
        Value x, y;
        rows_[first][l.partition + i].load(&x);
        rows_[end][l.partition + i].load(&y);
        same = compare_values(x, y, expression_collation(spec.partition[i]), frame_.encoding()) == 0;
      }
      if (!same) break;
    }
    if (!run_partition(w, first, end)) return false;
    first = end;
  }
  return true;
}

bool WindowRun::run_partition(uint32_t w, uint64_t first, uint64_t end) {
  switch (plan_.windows[w]->function->aggregate) {
    case Aggregate::RowNumber: case Aggregate::Rank: case Aggregate::DenseRank: case Aggregate::PercentRank: case Aggregate::CumeDist: case Aggregate::Ntile: case Aggregate::Lag:
    case Aggregate::Lead: return run_ranking(w, first, end);
    default: return run_frames(w, first, end);
  }
}

// The functions that do not look at the frame.
bool WindowRun::run_ranking(uint32_t w, uint64_t first, uint64_t end) {
  const Aggregate kind = plan_.windows[w]->function->aggregate;
  const uint64_t count = end - first;
  List<Value> arguments(frame_.allocator());
  uint64_t tiles = 0;
  if (kind == Aggregate::Ntile) {
    if (!load_arguments(w, first, &arguments)) return false;
    const int64_t n = value_integer(arguments[0]);
    if (n <= 0) return frame_.fault().set(Code::Error, "argument of ntile must be a positive integer");
    tiles = static_cast<uint64_t>(n);
  }
  uint64_t group = first, dense = 0;
  for (uint64_t i = first; i < end; ++i) {
    if (i == first || !peers(w, i - 1, i)) {
      group = i;
      ++dense;
    }
    Value v;
    switch (kind) {
      case Aggregate::RowNumber: v.set_integer(static_cast<int64_t>(i - first + 1)); break;
      case Aggregate::Rank: v.set_integer(static_cast<int64_t>(group - first + 1)); break;
      case Aggregate::DenseRank: v.set_integer(static_cast<int64_t>(dense)); break;
      case Aggregate::PercentRank: v.set_real(count > 1 ? static_cast<double>(group - first) / static_cast<double>(count - 1) : 0.0); break;
      case Aggregate::CumeDist: {
        uint64_t last = i;
        if (i == group) {
          while (last + 1 < end && peers(w, last + 1, i)) ++last;
          v.set_real(static_cast<double>(last - first + 1) / static_cast<double>(count));
        } else {
          rows_[i - 1][w].load(&v);
        }
        break;
      }
      case Aggregate::Ntile: {
        const uint64_t size = count / tiles, bigger = count % tiles, at = i - first;
        if (size == 0) v.set_integer(static_cast<int64_t>(at + 1));
        else if (at < bigger * (size + 1)) v.set_integer(static_cast<int64_t>(at / (size + 1) + 1));
        else v.set_integer(static_cast<int64_t>(bigger + (at - bigger * (size + 1)) / size + 1));
        break;
      }
      default: {   // lag and lead
        if (!load_arguments(w, i, &arguments)) return false;
        int64_t distance = arguments.count() > 1 ? value_integer(arguments[1]) : 1;
        if (arguments.count() > 1 && arguments[1].is_null()) distance = 0;
        if (kind == Aggregate::Lag) distance = distance == INT64_MIN ? INT64_MAX : -distance;
        const int64_t at = static_cast<int64_t>(i - first);
        int64_t target;
        if (!__builtin_add_overflow(at, distance, &target) && target >= 0 && target < static_cast<int64_t>(count)) {
          rows_[first + static_cast<uint64_t>(target)][layout_of(w).arguments].load(&v);
        } else if (arguments.count() > 2) {
          v = arguments[2];
        }
        break;
      }
    }
    if (!store_result(w, i, v)) [[unlikely]] return false;
  }
  return true;
}

bool WindowRun::offset_value(const WindowSpec& spec, const Expr* e, bool start, Value* out) {
  if (!frame_.eval(e, out)) return false;
  if (spec.type == FrameType::Range) {
    Value n = *out;
    if (n.is_text()) apply_comparison_numeric(&n);
    if (!n.is_number() || value_real(n) < 0) return frame_.fault().set(Code::Error, "frame ", start ? "starting" : "ending", " offset must be a non-negative number");
    *out = n;
    return true;
  }
  if (!apply_affinity(frame_.allocator(), out, Affinity::Numeric)) [[unlikely]] return false;
  if (out->type() == ValueType::Real && real_is_integer(out->real(), real_to_integer(out->real()))) out->set_integer(real_to_integer(out->real()));
  if (out->type() != ValueType::Integer || out->integer() < 0) return frame_.fault().set(Code::Error, "frame ", start ? "starting" : "ending", " offset must be a non-negative integer");
  return true;
}

// Aggregates and first_value(), last_value(), nth_value(): they look at the rows of the frame.
bool WindowRun::run_frames(uint32_t w, uint64_t first, uint64_t end) {
  const Expr* call = plan_.windows[w];
  const WindowSpec& spec = *call->window;
  const Aggregate kind = call->function->aggregate;
  const Layout l = layout_of(w);
  allocators::IAllocator& allocator = frame_.allocator();
  const TextEncoding encoding = frame_.encoding();
  Value start_offset, end_offset;
  if ((spec.start_offset && !offset_value(spec, spec.start_offset, true, &start_offset)) || (spec.end_offset && !offset_value(spec, spec.end_offset, false, &end_offset))) return false;

  // The groups of peers.
  List<uint64_t> group_starts(allocator);
  for (uint64_t i = first; i < end; ++i)
    if ((i == first || !peers(w, i - 1, i)) && !group_starts.push_back(i)) [[unlikely]] return false;
  if (!group_starts.push_back(end)) [[unlikely]] return false;
  const uint64_t groups = group_starts.count() - 1;

  const Collation collation = spec.order.count() ? expression_collation(spec.order[0].expr) : Collation::Binary;
  const bool descending = spec.order.count() && spec.order[0].descending, nulls_first = spec.order.count() && spec.order[0].nulls_first();
  // Where the value of row `i`, moved by `offset`, stands among the rows: the first one not before it, or with `behind` the first one behind it.
  const auto range_bound = [&](uint64_t i, const Value& offset, bool preceding, bool behind, uint64_t from) {
    Value v;
    rows_[i][l.order].load(&v);
    if (v.is_number()) (void)arithmetic(preceding != descending ? Op::Subtract : Op::Add, Value(v), offset, encoding, &v);
    for (; from < end; ++from) {
      Value x;
      rows_[from][l.order].load(&x);
      int c;
      if (x.is_null() || v.is_null()) c = x.is_null() && v.is_null() ? 0 : (x.is_null() == nulls_first ? -1 : 1);
      else c = compare_values(x, v, collation, encoding) * (descending ? -1 : 1);
      if (behind ? c > 0 : c >= 0) break;
    }
    return from;
  };

  UniquePointer<AggregateState> state = UniquePointer<AggregateState>::make(allocator, allocator);
  if (!state) [[unlikely]] return false;
  List<Value> arguments(allocator);
  const Collation argument_collation = call->list.count() ? expression_collation(call->list[0]) : Collation::Binary;
  const auto counts = [&](uint64_t row) { return rows_[row][l.filter].integer != 0; };
  const auto step = [&](uint64_t row, bool inverse) {
    if (!counts(row)) return true;
    if (!load_arguments(w, row, &arguments)) [[unlikely]] return false;
    Value unused;
    Call c{frame_.engine(), allocator, frame_.fault(), arguments.view(), unused, argument_collation, *call->function};
    bool skip;
    return inverse ? aggregate_inverse(kind, *state, c) : aggregate_step(kind, *state, c, &skip);
  };

  const bool by_position = kind == Aggregate::FirstValue || kind == Aggregate::LastValue || kind == Aggregate::NthValue;
  const bool extreme = kind == Aggregate::Min || kind == Aggregate::Max;
  uint64_t range_from = first, range_to = first;
  uint64_t in_from = first, in_to = first;   // the rows that `state` has
  uint64_t group = 0;
  for (uint64_t i = first; i < end; ++i) {
    if (frame_.engine().cancelled()) [[unlikely]] return frame_.fault().set(Code::Interrupt, "interrupted");
    while (group + 1 < groups && group_starts[group + 1] <= i) ++group;
    const uint64_t peers_from = group_starts[group], peers_to = group_starts[group + 1];
    uint64_t from = first, to = end;
    const auto steps = [](const Value& v) { return static_cast<uint64_t>(v.integer()); };
    switch (spec.start) {
      case FrameBound::UnboundedPreceding: break;
      case FrameBound::CurrentRow: from = spec.type == FrameType::Rows ? i : peers_from; break;
      default: {
        const bool preceding = spec.start == FrameBound::Preceding;
        if (spec.type == FrameType::Range) {
          from = range_from = range_bound(i, start_offset, preceding, false, range_from);
        } else if (spec.type == FrameType::Rows) {
          const uint64_t n = steps(start_offset);
          from = preceding ? (i - first < n ? first : i - n) : (end - i <= n ? end : i + n);
        } else {
          const uint64_t n = steps(start_offset);
          from = preceding ? group_starts[group < n ? 0 : group - n] : group_starts[groups - group <= n ? groups : group + n];
        }
        break;
      }
    }
    switch (spec.end) {
      case FrameBound::UnboundedFollowing: break;
      case FrameBound::CurrentRow: to = spec.type == FrameType::Rows ? i + 1 : peers_to; break;
      default: {
        const bool preceding = spec.end == FrameBound::Preceding;
        if (spec.type == FrameType::Range) {
          to = range_to = range_bound(i, end_offset, preceding, true, range_to);
        } else if (spec.type == FrameType::Rows) {
          const uint64_t n = steps(end_offset);
          to = preceding ? (i + 1 - first <= n ? first : i + 1 - n) : (end - i - 1 <= n ? end : i + 1 + n);
        } else {
          const uint64_t n = steps(end_offset);
          to = preceding ? (group + 1 <= n ? first : group_starts[group + 1 - n]) : group_starts[groups - group - 1 <= n ? groups : group + 1 + n];
        }
        break;
      }
    }
    if (to < from) to = from;
    const auto excluded = [&](uint64_t row) {
      switch (spec.exclude) {
        case FrameExclude::CurrentRow: return row == i;
        case FrameExclude::Group: return row >= peers_from && row < peers_to;
        case FrameExclude::Ties: return row >= peers_from && row < peers_to && row != i;
        default: return false;
      }
    };
    Value v;
    if (by_position) {
      if (!load_arguments(w, i, &arguments)) return false;
      uint64_t wanted = 1;
      if (kind == Aggregate::NthValue) {
        const Value& n = arguments[1];
        Value number = n;
        if (number.is_text()) apply_comparison_numeric(&number);
        const int64_t k = number.type() == ValueType::Integer ? number.integer() : number.type() == ValueType::Real && real_is_integer(number.real(), real_to_integer(number.real())) ? real_to_integer(number.real()) : 0;
        if (k <= 0) return frame_.fault().set(Code::Error, "second argument to nth_value must be a positive integer");
        wanted = static_cast<uint64_t>(k);
      }
      if (kind == Aggregate::LastValue) {
        uint64_t row = to;
        while (row > from && excluded(row - 1)) --row;
        if (row > from) rows_[row - 1][l.arguments].load(&v);
      } else if (spec.exclude == FrameExclude::NoOthers) {
        if (wanted <= to - from) rows_[from + wanted - 1][l.arguments].load(&v);
      } else {
        for (uint64_t row = from; row < to; ++row) {
          if (excluded(row) || --wanted) continue;
          rows_[row][l.arguments].load(&v);
          break;
        }
      }
    } else {
      if (spec.exclude != FrameExclude::NoOthers) {
        state = UniquePointer<AggregateState>::make(allocator, allocator);
        if (!state) [[unlikely]] return false;
        for (uint64_t row = from; row < to; ++row)
          if (!excluded(row) && !step(row, false)) return false;
      } else {
        // The frame only ever moves on: rows are added at its end and taken out at its start.
        bool again = from >= in_to && in_to > in_from;
        for (; !again && in_from < from && in_from < in_to; ++in_from) {
          if (extreme) {
            Value gone;
            rows_[in_from][l.arguments].load(&gone);
            again = counts(in_from) && !gone.is_null() && compare_values(gone, state->best, argument_collation, encoding) == 0;
            if (again) break;
          } else if (!step(in_from, true)) {
            return false;
          }
        }
        if (again && !extreme) {   // all of them leave
          for (; in_from < in_to; ++in_from)
            if (!step(in_from, true)) return false;
          again = false;
        }
        if (again) {
          state = UniquePointer<AggregateState>::make(allocator, allocator);
          if (!state) [[unlikely]] return false;
          in_to = from;
        }
        in_from = from;
        if (in_to < from) in_to = from;
        for (; in_to < to; ++in_to)
          if (!step(in_to, false)) return false;
      }
      Call c{frame_.engine(), allocator, frame_.fault(), ArrayView<const Value>(), v, argument_collation, *call->function};
      if (!aggregate_value(kind, *state, c)) return false;
    }
    if (!store_result(w, i, v)) [[unlikely]] return false;
  }
  return true;
}

}  // namespace database::sqlite
