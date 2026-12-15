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

// Sums, counts and averages, with and without conditions, and statistics.
#include "Math/FloatMath.hpp"
#include "Script/Number.hpp"
#include "Spreadsheet/Functions.hpp"

namespace spreadsheet {

// ----------------------------------------------------------------------------------------------------------------------------------------------------
// The numbers among the arguments

void Totals::add(double x, uint64_t times) {
  const double n = static_cast<double>(times);
  sum.add(times == 1 ? x : x * n);
  squares.add(x * x * n);
  if (times == 1) {
    product *= x;
  } else if (x != 1) {
    const Scalar power = power_of(x, n);
    product *= power.is_error() ? __builtin_inf() : power.number();
  }
  least = count == 0 || x < least ? x : least;
  most = count == 0 || x > most ? x : most;
  count += times;
}

namespace {

// Calls f(number, times) for each number of the value; false from f stops. Errors go to *wrong, the first one stays.
template <class F>
void each_number(FormulaEvaluator& e, const Value& value, ErrorKind* wrong, F f) {
  if (value.is_one()) {
    double x = 0;
    const ErrorKind bad = e.to_number(value.one, &x);
    if (bad == ErrorKind::None) (void)f(x, uint64_t{1});
    else if (*wrong == ErrorKind::None) *wrong = bad;
    return;
  }
  e.each(value, [&](const Scalar& s, uint64_t times, const Area*, uint32_t, uint32_t) {
    if (s.is_number()) return f(s.number(), times);
    if (s.is_error() && *wrong == ErrorKind::None) *wrong = s.error();
    return *wrong == ErrorKind::None;
  });
}

// Is there a SUBTOTAL in the cell's formula? Another SUBTOTAL then leaves the cell out.
bool has_subtotal(const Area* area, uint32_t column, uint32_t row) {
  if (!area) return false;
  StringView formula;
  bool array;
  if (!formula_of(FormulaEvaluator::typed(*area, column, row), &formula, &array)) return false;
  for (uint64_t at = 0;;) {
    const FormulaPiece piece = next_piece_of(formula, &at);
    if (piece.kind == FormulaPiece::End) return false;
    if (piece.kind == FormulaPiece::Function && (piece.text.equals_ignore_case("SUBTOTAL") || without_prefix(piece.text).equals_ignore_case("AGGREGATE"))) return true;
  }
}

double square(double x) { return x * x; }

}  // namespace

void total(FormulaEvaluator& e, const Value& value, Totals* t, bool skip_subtotals) {
  if (!skip_subtotals) {
    each_number(e, value, &t->error, [&](double x, uint64_t times) {
      t->add(x, times);
      return true;
    });
    return;
  }
  e.each(value, [&](const Scalar& s, uint64_t times, const Area* area, uint32_t c, uint32_t r) {
    if ((!s.is_number() && !s.is_error()) || has_subtotal(area, c, r)) return true;
    if (s.is_error() && t->error == ErrorKind::None) t->error = s.error();
    else if (s.is_number()) t->add(s.number(), times);
    return true;
  });
}

bool collect_numbers(FormulaEvaluator& e, ArrayView<const Value> values, List<double>* out, ErrorKind* wrong) {
  *wrong = ErrorKind::None;
  for (const Value& value : values) {
    each_number(e, value, wrong, [&](double x, uint64_t times) {
      if (times > FormulaEvaluator::kMaxCells || out->count() > FormulaEvaluator::kMaxCells - times) [[unlikely]] {
        *wrong = ErrorKind::Number;
        return false;
      }
      for (uint64_t i = 0; i < times; ++i) {
        if (out->push_back(x)) continue;
        e.memory().set_failed();
        *wrong = ErrorKind::Number;
        return false;
      }
      return true;
    });
  }
  return *wrong == ErrorKind::None;
}

// Heap sort: no more memory, no bad cases.
void sort_numbers(ArrayView<double> v) {
  const uint64_t n = v.size();
  auto sink = [&](uint64_t at, uint64_t end) {
    const double x = v[at];
    for (uint64_t child = 2 * at + 1; child < end; child = 2 * at + 1) {
      child += child + 1 < end && v[child + 1] > v[child];
      if (v[child] <= x) break;
      v[at] = v[child];
      at = child;
    }
    v[at] = x;
  };
  for (uint64_t i = n / 2; i > 0; --i) sink(i - 1, n);
  for (uint64_t end = n; end > 1; --end) {
    const double largest = v[0];
    v[0] = v[end - 1];
    v[end - 1] = largest;
    sink(0, end - 1);
  }
}

namespace {

enum : uint8_t { kSum, kCount, kAverage, kMin, kMax, kProduct, kSumSquares };

Value result_of(FormulaEvaluator& e, const Totals& t, uint8_t which) {
  if (t.error != ErrorKind::None) return e.error(t.error);
  switch (which) {
    case kSum: return e.number(t.sum.value());
    case kCount: return e.number(static_cast<double>(t.count));
    case kAverage: return t.count ? e.number(t.sum.value() / static_cast<double>(t.count)) : e.error(ErrorKind::DivideByZero);
    case kMin: return e.number(t.least);
    case kMax: return e.number(t.most);
    case kProduct: return e.number(t.count ? t.product : 0);
    default: return e.number(t.squares.value());
  }
}

}  // namespace

Value fn_totals(Arguments& a) {
  Totals t;
  if (a.variant == kCount) {   // errors and text are just no numbers
    for (const Value& value : a.values) {
      ErrorKind ignored = ErrorKind::None;
      if (value.is_one()) each_number(a.e, value, &ignored, [&](double, uint64_t times) { t.count += times; return true; });
      else a.e.each(value, [&](const Scalar& s, uint64_t times, const Area*, uint32_t, uint32_t) { t.count += s.is_number() ? times : 0; return true; });
    }
    return result_of(a.e, t, kCount);
  }
  for (const Value& value : a.values) total(a.e, value, &t);
  return result_of(a.e, t, a.variant);
}

Value fn_counta(Arguments& a) {
  uint64_t count = 0;
  for (const Value& value : a.values) {
    if (value.missing) ++count;
    else a.e.each(value, [&](const Scalar& s, uint64_t times, const Area*, uint32_t, uint32_t) { count += s.is_empty() ? 0 : times; return true; });
  }
  return a.e.number(static_cast<double>(count));
}

Value fn_countblank(Arguments& a) {
  if (a[0].is_error()) return a[0];
  if (a[0].is_areas() && a[0].areas.size() != 1) return a.e.error(ErrorKind::Value);
  uint64_t filled = 0;
  a.e.each(a[0], [&](const Scalar& s, uint64_t times, const Area*, uint32_t, uint32_t) { filled += s.is_empty() || (s.is_text() && s.text().empty()) ? 0 : times; return true; });
  return a.e.number(static_cast<double>(uint64_t{a.e.columns(a[0])} * a.e.rows(a[0]) - filled));
}

namespace {

// How far apart the numbers are, as statistics measure it.
enum : uint8_t { kStdevS, kStdevP, kVarS, kVarP, kMedian, kMode, kSkew, kSkewP, kAveDev, kDevSq, kGeoMean, kHarMean, kKurt };

double mean_of(ArrayView<const double> v) {
  Sum sum;
  for (const double x : v) sum.add(x);
  return sum.value() / static_cast<double>(v.size());
}
double squared_deviations(ArrayView<const double> v, double mean) {
  Sum sum;
  for (const double x : v) sum.add(square(x - mean));
  return sum.value();
}

Value sample_result(FormulaEvaluator& e, ArrayView<double> v, uint8_t which) {
  const uint64_t count = v.size();
  const double n = static_cast<double>(count);
  const auto none = [](ErrorKind kind) { return Value(Scalar::of_error(kind)); };
  switch (which) {
    case kMedian:
      if (count == 0) return none(ErrorKind::Number);
      sort_numbers(v);
      return e.number(count % 2 ? v[count / 2] : (v[count / 2 - 1] + v[count / 2]) / 2);
    case kMode: {
      const ArrayView<double> sorted = e.memory().make<double>(count);
      if (sorted.empty()) return none(ErrorKind::NotAvailable);
      (void)sorted.copy_from(v);
      sort_numbers(sorted);
      uint64_t best = 1, run = 1;
      for (uint64_t i = 1; i < count; ++i) {
        run = sorted[i] == sorted[i - 1] ? run + 1 : 1;
        best = run > best ? run : best;
      }
      if (best < 2) return none(ErrorKind::NotAvailable);
      for (const double x : v) {   // of those that are there equally often, the one that comes first
        uint64_t low = 0, high = count;
        while (low < high) {
          const uint64_t middle = (low + high) / 2;
          if (sorted[middle] < x) low = middle + 1;
          else high = middle;
        }
        if (best <= count - low && sorted[low + best - 1] == x) return e.number(x);
      }
      return none(ErrorKind::NotAvailable);
    }
    case kGeoMean:
    case kHarMean: {
      if (count == 0) return none(ErrorKind::Number);
      Sum sum;
      for (const double x : v) {
        if (x <= 0) return none(ErrorKind::Number);
        sum.add(which == kGeoMean ? fmath::ln(x) : 1 / x);
      }
      return which == kHarMean ? Value(e.number(n / sum.value())) : Value(power_of(2.718281828459045235, sum.value() / n));
    }
    default: break;
  }
  const uint64_t least = which == kStdevS || which == kVarS ? 2 : which == kSkew || which == kSkewP ? 3 : which == kKurt ? 4 : 1;
  if (count < least) return none(which == kAveDev || which == kDevSq ? ErrorKind::Number : ErrorKind::DivideByZero);
  const double mean = mean_of(v), squares = squared_deviations(v, mean);
  switch (which) {
    case kStdevS: return e.number(fmath::sqrt(squares / (n - 1)));
    case kStdevP: return e.number(fmath::sqrt(squares / n));
    case kVarS: return e.number(squares / (n - 1));
    case kVarP: return e.number(squares / n);
    case kDevSq: return e.number(squares);
    case kAveDev: {
      Sum sum;
      for (const double x : v) sum.add(magnitude(x - mean));
      return e.number(sum.value() / n);
    }
    default: break;
  }
  const double deviation = fmath::sqrt(squares / (which == kSkewP ? n : n - 1));
  if (deviation == 0) return none(ErrorKind::DivideByZero);
  Sum sum;
  for (const double x : v) {
    const double z = (x - mean) / deviation;
    sum.add(which == kKurt ? square(z * z) : z * z * z);
  }
  if (which == kSkewP) return e.number(sum.value() / n);
  if (which == kSkew) return e.number(sum.value() * n / ((n - 1) * (n - 2)));
  return e.number(sum.value() * n * (n + 1) / ((n - 1) * (n - 2) * (n - 3)) - 3 * square(n - 1) / ((n - 2) * (n - 3)));
}

}  // namespace

Value fn_sample(Arguments& a) {
  List<double> numbers(a.e.allocator());
  ErrorKind wrong = ErrorKind::None;
  if (!collect_numbers(a.e, a.values, &numbers, &wrong)) return a.e.error(wrong);
  return sample_result(a.e, numbers.view(), a.variant);
}

// The functions whose name ends in A: in areas and arrays text counts as 0 and truth values as 0 and 1. AVERAGEA (0), MAXA (1), MINA (2), STDEVA (3),
// STDEVPA (4), VARA (5), VARPA (6).
Value fn_totals_a(Arguments& a) {
  List<double> numbers(a.e.allocator());
  for (const Value& value : a.values) {
    if (value.is_one()) {
      double x = 0;
      const ErrorKind wrong = a.e.to_number(value.one, &x);
      if (wrong != ErrorKind::None) return a.e.error(wrong);
      if (!numbers.push_back(x)) [[unlikely]] a.e.memory().set_failed();
      continue;
    }
    a.e.each(value, [&](const Scalar& s, uint64_t times, const Area*, uint32_t, uint32_t) {
      if (s.is_error()) a.fail(s.error());
      if (times > FormulaEvaluator::kMaxCells || numbers.count() > FormulaEvaluator::kMaxCells) a.fail(ErrorKind::Number);
      if (a.failed()) return false;
      for (uint64_t i = 0; !s.is_empty() && i < times; ++i)
        if (!numbers.push_back(s.number())) [[unlikely]] a.e.memory().set_failed();
      return !a.e.stopped();
    });
  }
  if (a.failed()) return a.failure();
  if (a.variant >= 3) return sample_result(a.e, numbers.view(), static_cast<uint8_t>(a.variant - 3 + kStdevS));
  Totals t;
  for (const double x : numbers.view()) t.add(x, 1);
  return result_of(a.e, t, a.variant == 0 ? kAverage : a.variant == 1 ? kMax : kMin);
}

// The numbers 101 to 111 are for leaving out rows hidden by hand, which sheets do not have here.
Value fn_subtotal(Arguments& a) {
  const int64_t which = a.whole(0);
  if (a.failed()) return a.failure();
  const int64_t kind = which > 100 ? which - 100 : which;
  if (kind < 1 || kind > 11) return a.e.error(ErrorKind::Value);
  for (uint32_t i = 1; i < a.count(); ++i) {
    if (a[i].is_error()) return a[i];
    if (!a[i].is_areas()) return a.e.error(ErrorKind::Value);
  }
  const ArrayView<const Value> areas = a.values.subview(1);
  if (kind == 2 || kind == 3) {
    uint64_t count = 0;
    for (const Value& value : areas) {
      a.e.each(value, [&](const Scalar& s, uint64_t, const Area* area, uint32_t c, uint32_t r) {
        count += (kind == 2 ? s.is_number() : !s.is_empty()) && !has_subtotal(area, c, r);
        return true;
      });
    }
    return a.e.number(static_cast<double>(count));
  }
  if (kind == 7 || kind == 8 || kind == 10 || kind == 11) {
    List<double> numbers(a.e.allocator());
    for (const Value& value : areas) {
      a.e.each(value, [&](const Scalar& s, uint64_t, const Area* area, uint32_t c, uint32_t r) {
        if ((!s.is_number() && !s.is_error()) || has_subtotal(area, c, r)) return true;
        if (s.is_error()) a.fail(s.error());
        else if (!numbers.push_back(s.number())) [[unlikely]] a.e.memory().set_failed();
        return !a.e.stopped();
      });
    }
    if (a.failed()) return a.failure();
    return sample_result(a.e, numbers.view(), kind == 7 ? kStdevS : kind == 8 ? kStdevP : kind == 10 ? kVarS : kVarP);
  }
  static constexpr uint8_t kKinds[] = {0, kAverage, 0, 0, kMax, kMin, kProduct, 0, 0, kSum};
  Totals t;
  for (const Value& value : areas) total(a.e, value, &t, true);
  return result_of(a.e, t, kKinds[kind]);
}

// ----------------------------------------------------------------------------------------------------------------------------------------------------
// Conditions

Criterion::Criterion(const Scalar& wanted) : wanted_(wanted) {
  if (wanted.is_empty()) wanted_ = Scalar::of_number(0);   // (a reference to an empty cell)
  if (!wanted.is_text()) return;
  StringView rest = wanted.text();
  bool written = true;
  if (rest.starts_with("<>")) compare_ = Compare::NotEqual, rest = rest.substr(2);
  else if (rest.starts_with("<=")) compare_ = Compare::NotMore, rest = rest.substr(2);
  else if (rest.starts_with(">=")) compare_ = Compare::NotLess, rest = rest.substr(2);
  else if (rest.starts_with('<')) compare_ = Compare::Less, rest = rest.substr(1);
  else if (rest.starts_with('>')) compare_ = Compare::More, rest = rest.substr(1);
  else if (rest.starts_with('=')) rest = rest.substr(1);
  else written = false;
  if (rest.empty() && (compare_ == Compare::Equal || compare_ == Compare::NotEqual)) {
    blank_ = true;
    exact_blank_ = written;
    return;
  }
  double number = 0;
  ErrorKind error = ErrorKind::None;
  if (number_of_text(rest, &number)) wanted_ = Scalar::of_number(number);
  else if (rest.equals_ignore_case("TRUE") || rest.equals_ignore_case("FALSE")) wanted_ = Scalar::of_truth(rest.equals_ignore_case("TRUE"));
  else if (error_from_text(rest, &error)) wanted_ = Scalar::of_error(error);
  else wanted_ = Scalar::of_text(rest);
  wildcards_ = wanted_.is_text() && has_wildcards(rest) && (compare_ == Compare::Equal || compare_ == Compare::NotEqual);
}

bool Criterion::matches(FormulaEvaluator& e, const Scalar& value) const {
  if (blank_) {
    const bool empty = value.is_empty() || (!exact_blank_ && value.is_text() && value.text().empty());
    return empty == (compare_ == Compare::Equal);
  }
  if (compare_ == Compare::Equal || compare_ == Compare::NotEqual) {
    bool equal = false;
    double number = 0;
    if (wanted_.is_error()) {
      equal = value.is_error() && value.error() == wanted_.error();
    } else if (wildcards_) {
      uint64_t steps = 0;
      equal = value.is_text() && fits_pattern(wanted_.text(), value.text(), true, &steps);
      e.spend(steps / 8);
    } else if (wanted_.is_number() && value.is_text()) {   // (text that reads as the number is equal to it)
      equal = number_of_text(value.text(), &number) && FormulaEvaluator::same(wanted_, Scalar::of_number(number));
    } else {
      equal = !value.is_empty() && FormulaEvaluator::same(wanted_, value);
    }
    return equal == (compare_ == Compare::Equal);
  }
  if (value.kind() != wanted_.kind() || value.is_error()) return false;
  const int order = FormulaEvaluator::compare(value, wanted_);
  return compare_ == Compare::Less ? order < 0 : compare_ == Compare::More ? order > 0 : compare_ == Compare::NotMore ? order <= 0 : order >= 0;
}

namespace {

enum : uint8_t { kIfSum, kIfAverage, kIfMax, kIfMin, kIfCount };

struct Condition {
  Value range;
  Criterion criterion;
};

// What the cells of `values` beside those that meet every condition add up to. (For kIfCount, `values` is not looked at.)
Value conditional(Arguments& a, const Value& values, ArrayView<const uint32_t> ranges, ArrayView<const uint32_t> criteria, uint8_t which) {
  const Value& shape = a[ranges[0]];
  const uint32_t columns = a.e.columns(shape), rows = a.e.rows(shape);
  uint32_t live = which == kIfCount ? 0 : a.e.live_rows(values);
  for (const uint32_t i : ranges) {
    const uint32_t l = a.e.live_rows(a[i]);
    live = l > live ? l : live;
  }
  live = live < rows ? live : rows;
  // (criteria are few: the list of them is as long as the arguments)
  List<Criterion> wanted(a.e.allocator());
  for (const uint32_t i : criteria)
    if (!wanted.push_back(Criterion(a[i].one))) [[unlikely]] {
      a.e.memory().set_failed();
      return a.e.no_room();
    }
  Totals t;
  for (uint32_t r = 0; r < live + (live < rows) && !a.e.stopped(); ++r) {
    const uint64_t times = r < live ? 1 : rows - live;   // (the last time: all the empty rows below)
    for (uint32_t c = 0; c < columns; ++c) {
      bool all = true;
      for (uint64_t i = 0; i < ranges.size() && (all || a.e.waiting()); ++i) {
        const Scalar s = a.e.at(a[ranges[i]], c, r);
        all = all && wanted[i].matches(a.e, s);
      }
      if (!all && !a.e.waiting()) continue;
      if (which == kIfCount) {
        t.count += times;
        continue;
      }
      const Scalar s = a.e.at(values, c, r);
      if (s.is_error() && t.error == ErrorKind::None) t.error = s.error();
      if (s.is_number()) t.add(s.number(), 1);
    }
  }
  static constexpr uint8_t kKinds[] = {kSum, kAverage, kMax, kMin, kCount};
  return result_of(a.e, t, kKinds[which]);
}

// Conditions look at cells, not at arrays.
bool is_area(Arguments& a, uint32_t i) {
  if (a[i].is_areas() && a[i].areas.size() == 1) return true;
  a.fail(a[i].is_error() ? a[i].one.error() : ErrorKind::Value);
  return false;
}

}  // namespace

// SUMIF (0), AVERAGEIF (1), COUNTIF (2). The cells to add up start where the third argument says, but are as many as the first one has.
Value fn_sumif(Arguments& a) {
  if (!is_area(a, 0) || (a.given(2) && !is_area(a, 2))) return a.failure();
  Value values = a.given(2) ? a[2] : a[0];
  if (a.given(2)) {
    Area area = a[2].areas[0];
    const Area& shape = a[0].areas[0];
    area.c1 = area.c0 + shape.columns() - 1;
    area.r1 = area.r0 + shape.rows() - 1;
    area.c1 = area.c1 < kColumns ? area.c1 : kColumns - 1;
    area.r1 = area.r1 < kRows ? area.r1 : kRows - 1;   // (cells beyond the sheet's end are empty: read() finds nothing there)
    values = a.e.area(area);
    if (!values.is_areas()) [[unlikely]] return values;
  }
  static constexpr uint32_t kRange[1] = {0}, kWanted[1] = {1};
  static constexpr uint8_t kKinds[] = {kIfSum, kIfAverage, kIfCount};
  return conditional(a, values, ArrayView<const uint32_t>(kRange), ArrayView<const uint32_t>(kWanted), kKinds[a.variant]);
}

// SUMIFS (0), AVERAGEIFS (1), MAXIFS (2), MINIFS (3), COUNTIFS (4: no cells to add up in front).
Value fn_sumifs(Arguments& a) {
  const uint32_t from = a.variant == kIfCount ? 0 : 1, pairs = (a.count() - from) / 2;
  if ((a.count() - from) % 2 != 0) return a.e.error(ErrorKind::Value);
  uint32_t ranges[128], criteria[128];
  if (from == 1 && !is_area(a, 0)) return a.failure();
  for (uint32_t i = 0; i < pairs; ++i) {
    ranges[i] = from + 2 * i;
    criteria[i] = from + 2 * i + 1;
    if (!is_area(a, ranges[i])) return a.failure();
    if (a.e.columns(a[ranges[i]]) != a.e.columns(a[0]) || a.e.rows(a[ranges[i]]) != a.e.rows(a[0])) return a.e.error(ErrorKind::Value);
  }
  return conditional(a, a[0], ArrayView<const uint32_t>(ranges).first(pairs), ArrayView<const uint32_t>(criteria).first(pairs), a.variant);
}

// ----------------------------------------------------------------------------------------------------------------------------------------------------
// Places in an order

namespace {
// The number `place` (from 0, between two of them if it has a fraction) places after the first.
double between(ArrayView<const double> sorted, double place) {
  const double whole = floor_of(place);
  const uint64_t at = static_cast<uint64_t>(whole);
  if (at + 1 >= sorted.size()) return sorted[sorted.size() - 1];
  return sorted[at] + (place - whole) * (sorted[at + 1] - sorted[at]);
}
}  // namespace

// LARGE (0), SMALL (1), PERCENTILE.INC (2) and .EXC (3), QUARTILE.INC (4) and .EXC (5), TRIMMEAN (6).
Value fn_nth(Arguments& a) {
  List<double> numbers(a.e.allocator());
  ErrorKind wrong = ErrorKind::None;
  if (!collect_numbers(a.e, a.values.first(1), &numbers, &wrong)) return a.e.error(wrong);
  double k = a.number(1);
  if (a.failed()) return a.failure();
  const double n = static_cast<double>(numbers.count());
  sort_numbers(numbers.view());
  const ArrayView<const double> sorted = numbers.view();
  if (sorted.empty()) return a.e.error(ErrorKind::Number);
  switch (a.variant) {
    case 0:
    case 1:
      k = ceil_of(k);
      if (!(k >= 1 && k <= n)) return a.e.error(ErrorKind::Number);
      return a.e.number(sorted[static_cast<uint64_t>(a.variant == 0 ? n - k : k - 1)]);
    case 6: {
      if (!(k >= 0 && k < 1)) return a.e.error(ErrorKind::Number);
      const uint64_t cut = static_cast<uint64_t>(n * k / 2);
      return a.e.number(mean_of(sorted.subview(cut, sorted.size() - 2 * cut)));
    }
    case 4:
    case 5: k = truncated(k) / 4; break;
    default: break;
  }
  const bool exclusive = a.variant == 3 || a.variant == 5;
  if (!(k >= 0 && k <= 1)) return a.e.error(ErrorKind::Number);
  const double place = exclusive ? k * (n + 1) - 1 : k * (n - 1);
  if (place < 0 || place > n - 1) return a.e.error(ErrorKind::Number);
  return a.e.number(between(sorted, place));
}

// RANK and RANK.EQ (0), RANK.AVG (1).
Value fn_rank(Arguments& a) {
  const double x = a.number(0);
  const bool ascending = a.number(2) != 0;
  if (a.failed()) return a.failure();
  uint64_t before = 0, equal = 0;
  ErrorKind wrong = ErrorKind::None;
  each_number(a.e, a[1], &wrong, [&](double y, uint64_t times) {
    before += (ascending ? y < x : y > x) ? times : 0;
    equal += y == x ? times : 0;
    return true;
  });
  if (wrong != ErrorKind::None) return a.e.error(wrong);
  if (equal == 0) return a.e.error(ErrorKind::NotAvailable);
  const double place = static_cast<double>(before) + 1;
  return a.e.number(a.variant == 1 ? place + static_cast<double>(equal - 1) / 2 : place);
}

// PERCENTRANK.INC (0) and .EXC (1): cut, not rounded, to the digits asked for.
Value fn_percent_rank(Arguments& a) {
  List<double> numbers(a.e.allocator());
  ErrorKind wrong = ErrorKind::None;
  if (!collect_numbers(a.e, a.values.first(1), &numbers, &wrong)) return a.e.error(wrong);
  const double x = a.number(1);
  const int64_t digits = a.whole(2, 3);
  if (a.failed()) return a.failure();
  if (numbers.count() == 0 || digits < 1) return a.e.error(ErrorKind::Number);
  sort_numbers(numbers.view());
  const ArrayView<const double> sorted = numbers.view();
  const double n = static_cast<double>(sorted.size());
  if (x < sorted.front() || x > sorted.back()) return a.e.error(ErrorKind::NotAvailable);
  uint64_t at = 0;
  while (sorted[at] < x) ++at;
  double place = static_cast<double>(at);
  if (sorted[at] != x) place = place - 1 + (x - sorted[at - 1]) / (sorted[at] - sorted[at - 1]);
  const double rank = a.variant == 1 ? (place + 1) / (n + 1) : sorted.size() == 1 ? 1 : place / (n - 1);
  return a.e.number(rounded(rank, digits, Rounding::Down));
}

Value fn_standardize(Arguments& a) {
  const double x = a.number(0), mean = a.number(1), deviation = a.number(2);
  if (a.failed()) return a.failure();
  return deviation <= 0 ? a.e.error(ErrorKind::Number) : a.e.number((x - mean) / deviation);
}

// ----------------------------------------------------------------------------------------------------------------------------------------------------
// Pairs of numbers

namespace {
struct Pairs {
  double count = 0, mean_x = 0, mean_y = 0;
  double xx = 0, yy = 0, xy = 0;   // sums of the products of the distances from the means
};
bool measure(Arguments& a, const Value& xs, const Value& ys, Pairs* out) {
  if (xs.is_error()) a.fail(xs.one.error());
  if (ys.is_error()) a.fail(ys.one.error());
  const uint64_t columns = a.e.columns(xs), count = columns * a.e.rows(xs), other = a.e.columns(ys);
  if (!a.failed() && count != other * a.e.rows(ys)) a.fail(ErrorKind::NotAvailable);
  if (a.failed()) return false;
  // (the two may lie differently: A1:A5 against B1:F1)
  const uint64_t live_x = columns * a.e.live_rows(xs), live_y = other * a.e.live_rows(ys), live = live_x < live_y ? live_x : live_y;
  Sum sum_x, sum_y, xx, yy, xy;
  for (uint32_t pass = 0; pass < 2; ++pass) {
    for (uint64_t i = 0; i < live && !a.e.stopped(); ++i) {
      const Scalar x = a.e.at(xs, static_cast<uint32_t>(i % columns), static_cast<uint32_t>(i / columns));
      const Scalar y = a.e.at(ys, static_cast<uint32_t>(i % other), static_cast<uint32_t>(i / other));
      if (x.is_error()) a.fail(x.error());
      if (y.is_error()) a.fail(y.error());
      if (!x.is_number() || !y.is_number()) continue;
      if (pass == 0) {
        sum_x.add(x.number());
        sum_y.add(y.number());
        ++out->count;
        continue;
      }
      const double dx = x.number() - out->mean_x, dy = y.number() - out->mean_y;
      xx.add(dx * dx);
      yy.add(dy * dy);
      xy.add(dx * dy);
    }
    if (out->count == 0) a.fail(ErrorKind::DivideByZero);
    if (a.failed()) return false;
    out->mean_x = sum_x.value() / out->count;
    out->mean_y = sum_y.value() / out->count;
  }
  out->xx = xx.value();
  out->yy = yy.value();
  out->xy = xy.value();
  return true;
}
}  // namespace

// CORREL (0), COVARIANCE.P (1) and .S (2); RSQ (3), STEYX (4), SLOPE (5), INTERCEPT (6) (these are given the y values first).
Value fn_pairs(Arguments& a) {
  Pairs p;
  if (!measure(a, a[1], a[0], &p)) return a.failure();
  const auto ratio = [&](double x, double y) { return y == 0 ? a.e.error(ErrorKind::DivideByZero) : a.e.number(x / y); };
  switch (a.variant) {
    case 0: return ratio(p.xy, fmath::sqrt(p.xx) * fmath::sqrt(p.yy));
    case 1: return ratio(p.xy, p.count);
    case 2: return ratio(p.xy, p.count - 1);
    case 3: return ratio(p.xy * p.xy, p.xx * p.yy);
    case 4: return p.count < 3 || p.xx == 0 ? a.e.error(ErrorKind::DivideByZero) : a.e.number(fmath::sqrt((p.yy - p.xy * p.xy / p.xx) / (p.count - 2)));
    case 5: return ratio(p.xy, p.xx);
    default: return p.xx == 0 ? a.e.error(ErrorKind::DivideByZero) : a.e.number(p.mean_y - p.xy / p.xx * p.mean_x);
  }
}

Value fn_forecast(Arguments& a) {
  const double x = a.number(0);
  Pairs p;
  if (a.failed() || !measure(a, a[2], a[1], &p)) return a.failure();
  return p.xx == 0 ? a.e.error(ErrorKind::DivideByZero) : a.e.number(p.mean_y + p.xy / p.xx * (x - p.mean_x));
}

// How many numbers are up to the first limit, between it and the second ... and above the last.
Value fn_frequency(Arguments& a) {
  List<double> numbers(a.e.allocator()), limits(a.e.allocator());
  ErrorKind wrong = ErrorKind::None;
  if (!collect_numbers(a.e, a.values.first(1), &numbers, &wrong) || !collect_numbers(a.e, a.values.subview(1), &limits, &wrong)) return a.e.error(wrong);
  const uint32_t count = static_cast<uint32_t>(limits.count());
  Matrix* made = a.e.matrix(1, count + 1);
  if (!made) [[unlikely]] return a.e.no_room();
  sort_numbers(numbers.view());
  const ArrayView<const double> sorted = numbers.view();
  auto up_to = [&](double limit) {   // how many are not more
    uint64_t low = 0, high = sorted.size();
    while (low < high) {
      const uint64_t middle = (low + high) / 2;
      if (sorted[middle] <= limit) low = middle + 1;
      else high = middle;
    }
    return low;
  };
  double largest = 0;
  for (uint32_t i = 0; i < count; ++i) {
    // (the limits need not be in order; one that is there twice gets the numbers the first time)
    bool has_lower = false, repeated = false;
    double lower = 0;
    for (uint32_t k = 0; k < count; ++k) {
      repeated = repeated || (k < i && limits[k] == limits[i]);
      if (limits[k] >= limits[i]) continue;
      lower = !has_lower || limits[k] > lower ? limits[k] : lower;
      has_lower = true;
    }
    a.e.spend(count);
    if (a.e.stopped()) [[unlikely]] return a.e.no_room();
    largest = i == 0 || limits[i] > largest ? limits[i] : largest;
    made->cells[i] = a.e.number(repeated ? 0 : static_cast<double>(up_to(limits[i]) - (has_lower ? up_to(lower) : 0)));
  }
  made->cells[count] = a.e.number(static_cast<double>(sorted.size() - (count ? up_to(largest) : 0)));
  return a.e.array(made);
}

}  // namespace spreadsheet
