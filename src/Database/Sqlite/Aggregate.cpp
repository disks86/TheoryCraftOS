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

// The aggregate functions.
#include "Database/Sqlite/Functions.hpp"
#include "Database/Sqlite/Engine.hpp"
#include "Database/Sqlite/Numeric.hpp"

namespace database::sqlite {

namespace {

double magnitude(double r) { return r < 0 ? -r : r; }

// The sum keeps what each addition lost, in the same steps as SQLite, so that the last digits agree.
void add_real(AggregateState& s, double r) {
  const volatile double sum = s.sum;
  const volatile double total = sum + r;
  if (magnitude(sum) > magnitude(r)) {
    const volatile double lost = (sum - total) + r;
    s.error += lost;
  } else {
    const volatile double lost = (r - total) + sum;
    s.error += lost;
  }
  s.sum = total;
}
constexpr int64_t kExact = int64_t{1} << 52;
void add_integer(AggregateState& s, int64_t v) {
  if (v <= -kExact || v >= kExact) {
    const int64_t small = v % 16384;
    add_real(s, static_cast<double>(v - small));
    add_real(s, static_cast<double>(small));
  } else {
    add_real(s, static_cast<double>(v));
  }
}
void become_approximate(AggregateState& s) {
  s.approximate = true;
  const int64_t v = s.integer;
  if (v <= -kExact || v >= kExact) {
    const int64_t small = v % 16384;
    s.sum = static_cast<double>(v - small);
    s.error = static_cast<double>(small);
  } else {
    s.sum = static_cast<double>(v);
    s.error = 0;
  }
}
double approximate_sum(const AggregateState& s) {
  if (!s.approximate) return static_cast<double>(s.integer);
  return is_infinite(s.error) || is_nan(s.error) ? s.sum : s.sum + s.error;
}
// Text that is a number counts as that number, any other as what is at its start (and the sum is no longer a whole number).
bool whole(const Value& v, int64_t* out) {
  Value n = v;
  if (n.is_text()) apply_comparison_numeric(&n);
  if (n.type() != ValueType::Integer) return false;
  *out = n.integer();
  return true;
}

bool add_element(AggregateState& state, StringView separator, StringView text) {
  const bool first = state.lengths.count() == state.head;
  const uint64_t gap = first ? 0 : separator.size();
  return (first || state.text.append(separator)) && state.text.append(text) && state.lengths.push_back(gap) && state.lengths.push_back(text.size());
}
void remove_element(AggregateState& state) {
  if (state.head + 1 >= state.lengths.count()) return;
  state.start += state.lengths[state.head + 1];
  state.head += 2;
  if (state.head < state.lengths.count()) {
    state.start += state.lengths[state.head];   // the separator that is now in front
  } else {
    state.text.clear();
    state.lengths.clear();
    state.head = state.start = 0;
  }
}

}  // namespace

bool aggregate_step(Aggregate kind, AggregateState& state, Call& call, bool* skip) {
  *skip = false;
  allocators::IAllocator& allocator = call.allocator;
  if (call.count() == 0) {   // count(*)
    ++state.count;
    return true;
  }
  const Value& v = call.arg(0);
  switch (kind) {
    case Aggregate::Count: state.count += !v.is_null(); return true;
    case Aggregate::Sum: case Aggregate::Total: case Aggregate::Average: {
      if (v.is_null()) return true;
      ++state.count;
      int64_t i;
      if (!state.approximate) {
        if (!whole(v, &i)) {
          become_approximate(state);
          add_real(state, value_real(v, call.engine.encoding()));
        } else if (int64_t sum; !__builtin_add_overflow(state.integer, i, &sum)) {
          state.integer = sum;
        } else {
          state.overflow = true;
          become_approximate(state);
          add_integer(state, i);
        }
      } else if (whole(v, &i)) {
        add_integer(state, i);
      } else {
        state.overflow = false;
        add_real(state, value_real(v, call.engine.encoding()));
      }
      return true;
    }
    case Aggregate::Min: case Aggregate::Max: {
      if (v.is_null()) {
        *skip = state.any;
        return true;
      }
      if (state.any) {
        const int c = compare_values(v, state.best, call.collation, call.engine.encoding());
        if (kind == Aggregate::Min ? c >= 0 : c <= 0) {
          *skip = true;
          return true;
        }
      }
      state.any = true;
      state.best = v;
      return state.best.own(allocator);
    }
    case Aggregate::GroupConcat: {
      if (v.is_null()) return true;
      ++state.count;
      String a(allocator), b(allocator);
      StringView text, separator(",");
      if (!value_text(v, &a, &text, call.engine.encoding()) || (call.count() > 1 && !value_text(call.arg(1), &b, &separator, call.engine.encoding()))) [[unlikely]] return false;
      if (state.text.size() + text.size() + separator.size() > kMaxValueBytes) [[unlikely]] return call.fault.set(Code::TooBig);
      return add_element(state, separator, text);
    }
    case Aggregate::JsonArray: {
      ++state.count;
      String text(allocator);
      return append_json_value(call, v, &text) && add_element(state, ",", text.view());
    }
    case Aggregate::JsonObject: {
      if (v.is_null()) return true;   // (a name that is NULL is left out)
      ++state.count;
      String text(allocator), name(allocator);
      StringView key;
      if (!value_text(v, &name, &key)) [[unlikely]] return false;
      if (!append_json_value(call, Value::borrowed_text(key), &text) || !text.push_back(':') || !append_json_value(call, call.arg(1), &text)) return false;
      return add_element(state, ",", text.view());
    }
    default: return true;
  }
}

bool aggregate_inverse(Aggregate kind, AggregateState& state, Call& call) {
  if (call.count() == 0) {
    --state.count;
    return true;
  }
  const Value& v = call.arg(0);
  switch (kind) {
    case Aggregate::Count: state.count -= !v.is_null(); return true;
    case Aggregate::Sum: case Aggregate::Total: case Aggregate::Average: {
      if (v.is_null()) return true;
      --state.count;
      int64_t i;
      const bool integer = whole(v, &i);
      if (!state.approximate) {
        if (integer && __builtin_sub_overflow(state.integer, i, &state.integer)) state.overflow = state.approximate = true;
      } else if (integer) {
        if (i != INT64_MIN) {
          add_integer(state, -i);
        } else {
          add_integer(state, INT64_MAX);
          add_integer(state, 1);
        }
      } else {
        add_real(state, -value_real(v, call.engine.encoding()));
      }
      return true;
    }
    case Aggregate::GroupConcat: case Aggregate::JsonObject:
      if (v.is_null()) return true;
      [[fallthrough]];
    case Aggregate::JsonArray:
      --state.count;
      remove_element(state);
      return true;
    default: return true;
  }
}

bool aggregate_value(Aggregate kind, const AggregateState& state, Call& call) {
  Value& out = call.result;
  out.set_null();
  switch (kind) {
    case Aggregate::Count: out.set_integer(state.count); return true;
    case Aggregate::Sum:
      if (state.count == 0) return true;
      if (!state.approximate) out.set_integer(state.integer);
      else if (state.overflow) return call.fail("integer overflow");
      else out.set_real(approximate_sum(state));
      return true;
    case Aggregate::Total: out.set_real(approximate_sum(state)); return true;
    case Aggregate::Average:
      if (state.count) out.set_real(approximate_sum(state) / static_cast<double>(state.count));
      return true;
    case Aggregate::Min: case Aggregate::Max:
      if (state.any) out = state.best;
      return true;
    case Aggregate::GroupConcat:
      return state.count == 0 || call.give_text(state.text.view().substr(state.start));
    case Aggregate::JsonArray: case Aggregate::JsonObject: {
      const bool array = kind == Aggregate::JsonArray;
      String text(call.allocator);
      if (!text.push_back(array ? '[' : '{') || !text.append(state.text.view().substr(state.start)) || !text.push_back(array ? ']' : '}')) [[unlikely]] return false;
      if (call.info.flags & kBinaryJson) return give_binary_json(call, text.view());
      if (!call.give_text(text)) [[unlikely]] return false;
      out.mark_json(true);
      return true;
    }
    default: return true;
  }
}

}  // namespace database::sqlite
