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

// Conditions, errors and what a value is.
#include "Spreadsheet/Functions.hpp"

namespace spreadsheet {

namespace {
constexpr uint32_t kMost = 256;   // arguments a function can have

bool is_pending(const Value& v) { return v.is_error() && v.one.error() == ErrorKind::Pending; }

// The value for a place where one is wanted, unless it stands for several.
Value settled(FormulaEvaluator& e, const Value& v) { return e.spreads(v) ? v : Value(e.single(v)); }

// `one` for each element of the values (all worked out): for conditions that are arrays, as in IF({1,0},B1:B9,A1:A9). Areas count as arrays here.
template <class F>
Value for_each_element(FormulaEvaluator& e, ArrayView<const Value> values, F one) {
  bool spread[kMost];
  for (uint64_t i = 0; i < values.size(); ++i) spread[i] = e.columns(values[i]) > 1 || e.rows(values[i]) > 1;
  return e.lift(values, ArrayView<const bool>(spread).first(values.size()), [&](ArrayView<const Value> v) { return one(v); });
}
ArrayView<const Value> evaluate_all(Arguments& a) {
  const ArrayView<Value> all = a.e.memory().make<Value>(a.count());
  for (uint32_t i = 0; i < all.size(); ++i) all[i] = a.e.evaluate(a.nodes[i]);
  return all;
}
}  // namespace

Value fn_if(Arguments& a) {
  const bool condition = a.truth(0);
  if (a.failed()) return a.failure();
  if (!condition && a.count() < 3) return a.e.truth(false);
  const Value chosen = a.e.evaluate(a.nodes[condition ? 1 : 2]);
  return chosen.missing ? Value(a.e.number(0)) : chosen;
}

Value fn_choose(Arguments& a) {
  const int64_t index = a.whole(0);
  if (a.failed()) return a.failure();
  if (index < 1 || index >= a.count()) return a.e.error(ErrorKind::Value);
  const Value chosen = a.e.evaluate(a.nodes[static_cast<uint64_t>(index)]);
  return chosen.missing ? Value(a.e.number(0)) : chosen;
}

// IF and CHOOSE with an array of conditions: every element takes the one in its place from the branch it picks.
Value choose_each(Arguments& a, bool is_if) {
  const ArrayView<Value> all = a.e.memory().make<Value>(a.count());
  if (all.size() != a.count()) [[unlikely]] return a.e.no_room();
  all[0] = a[0];
  for (uint32_t i = 1; i < a.count(); ++i) {
    all[i] = a.e.evaluate(a.nodes[i]);
    if (all[i].missing) all[i] = a.e.number(0);
  }
  return for_each_element(a.e, all, [&](ArrayView<const Value> v) -> Value {
    if (v[0].is_error()) return v[0];
    Arguments condition{a.e, v, a.nodes};
    const int64_t index = !is_if ? condition.whole(0) : condition.truth(0) ? 1 : 2;
    if (condition.failed()) return condition.failure();
    if (index >= 1 && index < a.count()) return v[static_cast<uint64_t>(index)];
    return is_if ? a.e.truth(false) : a.e.error(ErrorKind::Value);
  });
}

// IFERROR (variant 0), IFNA (1).
Value fn_if_error(Arguments& a) {
  const bool only_missing = a.variant == 1;
  auto caught = [&](const Scalar& s) { return s.is_error() && s.error() != ErrorKind::Pending && (!only_missing || s.error() == ErrorKind::NotAvailable); };
  const Value value = settled(a.e, a.e.evaluate(a.nodes[0]));
  if (!a.e.spreads(value)) {
    if (!caught(value.one)) return value;
    const Value other = a.e.evaluate(a.nodes[1]);
    return other.missing ? Value(a.e.number(0)) : other;
  }
  bool any = false;
  a.e.each(value, [&](const Scalar& s, uint64_t, const Area*, uint32_t, uint32_t) { return !(any = any || caught(s)); });
  if (!any) return value;
  const Value both[2] = {value, a.e.evaluate(a.nodes[1])};
  return for_each_element(a.e, ArrayView<const Value>(both), [&](ArrayView<const Value> v) { return caught(a.e.first(v[0])) ? v[1] : v[0]; });
}

namespace {
// The first value whose condition is true, all worked out.
Value pick_first(FormulaEvaluator& e, ArrayView<const Value> v) {
  for (uint64_t i = 0; i + 1 < v.size(); i += 2) {
    bool condition = false;
    const ErrorKind wrong = e.to_truth(e.first(v[i]), &condition);
    if (wrong != ErrorKind::None) return e.error(wrong);
    if (condition) return v[i + 1];
  }
  return e.error(ErrorKind::NotAvailable);
}
Value pick_equal(FormulaEvaluator& e, ArrayView<const Value> v) {
  const Scalar wanted = e.first(v[0]);
  if (wanted.is_error()) return wanted;
  uint64_t i = 1;
  for (; i + 1 < v.size(); i += 2) {
    const Scalar candidate = e.first(v[i]);
    if (candidate.is_error()) return candidate;
    if (FormulaEvaluator::compare(wanted, candidate) == 0) return v[i + 1];
  }
  return i < v.size() ? v[i] : Value(e.error(ErrorKind::NotAvailable));
}
}  // namespace

Value fn_ifs(Arguments& a) {
  if (a.count() % 2 != 0) return a.e.error(ErrorKind::Value);
  for (uint32_t i = 0; i + 1 < a.count(); i += 2) {
    const Value condition = settled(a.e, a.e.evaluate(a.nodes[i]));
    if (a.e.spreads(condition)) return for_each_element(a.e, evaluate_all(a), [&](ArrayView<const Value> v) { return pick_first(a.e, v); });
    bool met = false;
    const ErrorKind wrong = a.e.to_truth(condition.one, &met);
    if (wrong != ErrorKind::None) return a.e.error(wrong);
    if (met) return a.e.evaluate(a.nodes[i + 1]);
  }
  return a.e.error(ErrorKind::NotAvailable);
}

Value fn_switch(Arguments& a) {
  const Value wanted = settled(a.e, a.e.evaluate(a.nodes[0]));
  if (a.e.spreads(wanted)) return for_each_element(a.e, evaluate_all(a), [&](ArrayView<const Value> v) { return pick_equal(a.e, v); });
  if (wanted.is_error()) return wanted;
  uint32_t i = 1;
  for (; i + 1 < a.count(); i += 2) {
    const Scalar candidate = a.e.single(a.e.evaluate(a.nodes[i]));
    if (candidate.is_error()) return candidate;
    if (FormulaEvaluator::compare(wanted.one, candidate) == 0) return a.e.evaluate(a.nodes[i + 1]);
  }
  return i < a.count() ? a.e.evaluate(a.nodes[i]) : Value(a.e.error(ErrorKind::NotAvailable));
}

// AND (0), OR (1), XOR (2). Of areas and arrays only numbers and truth values count.
Value fn_logic(Arguments& a) {
  uint64_t count = 0, met = 0;
  for (const Value& value : a.values) {
    a.e.each(value, [&](const Scalar& s, uint64_t times, const Area*, uint32_t, uint32_t) {
      bool is = false;
      if (s.is_error()) {
        a.fail(s.error());
      } else if (value.is_one() || !(s.is_text() || s.is_empty())) {
        const ErrorKind wrong = a.e.to_truth(s, &is);
        if (wrong != ErrorKind::None) a.fail(wrong);
        count += times;
        met += is ? times : 0;
      }
      return !a.failed();
    });
  }
  if (a.failed()) return a.failure();
  if (count == 0) return a.e.error(ErrorKind::Value);
  return a.e.truth(a.variant == 0 ? met == count : a.variant == 1 ? met != 0 : met % 2 != 0);
}

Value fn_not(Arguments& a) {
  const bool value = a.truth(0);
  return a.failed() ? a.failure() : a.e.truth(!value);
}

Value fn_constant(Arguments& a) {
  switch (a.variant) {
    case 0:
    case 1: return a.e.truth(a.variant == 1);
    case 2: return a.e.error(ErrorKind::NotAvailable);
    default: return a.e.number(kPi);
  }
}

Value fn_is(Arguments& a) {
  const Scalar& s = a[0].one;
  const bool missing_value = s.is_error() && s.error() == ErrorKind::NotAvailable;
  switch (a.variant) {
    case 0: return a.e.truth(s.is_empty() && !a[0].missing);
    case 1: return a.e.truth(s.is_error() && !missing_value);
    case 2: return a.e.truth(s.is_error());
    case 4: return a.e.truth(s.is_truth());
    case 5: return a.e.truth(missing_value);
    case 6: return a.e.truth(!s.is_text());
    case 7: return a.e.truth(s.is_number());
    case 9: return a.e.truth(s.is_text());
    default: break;
  }
  // ISEVEN (3), ISODD (8)
  if (s.is_truth()) return a.e.error(ErrorKind::Value);
  const double half = truncated(magnitude(a.number(0))) / 2;
  return a.failed() ? a.failure() : a.e.truth((half == floor_of(half)) == (a.variant == 3));
}

Value fn_is_reference(Arguments& a) { return is_pending(a[0]) ? a[0] : Value(a.e.truth(a[0].is_areas())); }

Value fn_error_type(Arguments& a) {
  static constexpr uint8_t kNumbers[] = {0, 2, 3, 4, 5, 6, 7, 1};   // by ErrorKind
  const Scalar& s = a[0].one;
  if (!s.is_error()) return a.e.error(ErrorKind::NotAvailable);
  const uint32_t kind = static_cast<uint32_t>(s.error());
  return kind < sizeof kNumbers ? Value(a.e.number(kNumbers[kind])) : Value(s);
}

Value fn_type(Arguments& a) {
  if (a[0].is_array() || (a.e.array_mode() && a.e.spreads(a[0]))) return a.e.number(64);
  const Scalar s = a.e.single(a[0]);
  if (s.is_error() && s.error() == ErrorKind::Pending) return s;
  return a.e.number(s.is_error() ? 16 : s.is_truth() ? 4 : s.is_text() ? 2 : 1);
}

Value fn_n(Arguments& a) {
  const Scalar s = a.e.first(a[0]);
  return s.is_error() ? s : a.e.number(s.number());
}

Value fn_t(Arguments& a) {
  const Scalar s = a.e.first(a[0]);
  return s.is_error() || s.is_text() ? s : Scalar::of_text(StringView());
}

}  // namespace spreadsheet
