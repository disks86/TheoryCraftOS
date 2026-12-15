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

// Arithmetic, rounding, trigonometry and matrices.
#include "Math/FloatMath.hpp"
#include "Script/Number.hpp"
#include "Spreadsheet/Functions.hpp"

namespace spreadsheet {

// ----------------------------------------------------------------------------------------------------------------------------------------------------
// Numbers

double floor_of(double x) {
  if (!(magnitude(x) < 9e15)) return x;   // (too large to have a fraction)
  const double t = static_cast<double>(static_cast<int64_t>(x));
  return t > x ? t - 1 : t;
}
double ceil_of(double x) { return -floor_of(-x); }
double truncated(double x) { return x < 0 ? ceil_of(x) : floor_of(x); }

namespace {
constexpr double kHalfUnit = 2.3e-16;   // a bit more than one unit in the last place of a double, relative to it
constexpr double kLn10 = 2.302585092994045684;

// The whole number below or above, for a quotient that may have come out a hair beside one.
double floor_near(double x) { return floor_of(x + magnitude(x) * kHalfUnit); }
double ceil_near(double x) { return ceil_of(x - magnitude(x) * kHalfUnit); }

// A result that is a whole number but for the last digits of the calculation is that number.
double settled(double x) {
  const double near = floor_of(x + 0.5);
  return magnitude(x) < 1e15 && magnitude(x - near) <= magnitude(x) * 5e-15 ? near : x;
}

// e^x over the whole range of a double.
double exponential(double x) {
  if (x > 709.79) return __builtin_inf();
  if (x < -745.2) return 0;
  const double half = fmath::exp(x / 2);
  return magnitude(x) < 600 ? fmath::exp(x) : half * half;
}
}  // namespace

double rounded(double value, int64_t digits, Rounding how) {
  if (digits > 307 || value == 0) return value;
  if (digits < -307) return 0;
  const double power = script::power_of_ten(static_cast<int>(digits < 0 ? -digits : digits));
  const double scaled = magnitude(digits < 0 ? value / power : value * power);
  if (!(scaled < 1e15)) return value;   // (no digits beyond that place)
  const double whole = how == Rounding::Up ? ceil_near(scaled) : how == Rounding::Down ? floor_near(scaled) : floor_near(scaled + 0.5);
  const double result = digits < 0 ? whole * power : whole / power;
  return value < 0 && result != 0 ? -result : result;
}

double exp_minus_one(double x) {
  if (magnitude(x) > 0.5) return exponential(x) - 1;
  double term = x, sum = x;
  for (int n = 2; n < 20; ++n) sum += term *= x / n;
  return sum;
}

double ln_one_plus(double x) {
  if (magnitude(x) > 0.3) return fmath::ln(1 + x);
  const double t = x / (2 + x), square = t * t;   // ln(1 + x) = 2 atanh(x / (2 + x))
  double term = t, sum = 0;
  for (int k = 1; k < 40; k += 2, term *= square) sum += term / k;
  return 2 * sum;
}

Scalar power_of(double base, double exponent) {
  const bool integer = exponent == floor_of(exponent);
  if (base == 0) {
    if (exponent == 0) return Scalar::of_error(ErrorKind::Number);
    return exponent < 0 ? Scalar::of_error(ErrorKind::DivideByZero) : Scalar::of_number(0);
  }
  if (integer && magnitude(exponent) <= 1024) {   // by repeated squaring: exact for the usual cases
    uint32_t k = static_cast<uint32_t>(magnitude(exponent));
    double result = 1;
    for (double square = base; k != 0; k >>= 1, square *= square) result *= k & 1 ? square : 1;
    return FormulaEvaluator::number(exponent < 0 ? 1 / result : result);
  }
  if (base < 0 && !integer) [[unlikely]] return Scalar::of_error(ErrorKind::Number);
  const double size = settled(exponential(exponent * fmath::ln(magnitude(base))));
  const bool odd = integer && exponent / 2 != floor_of(exponent / 2);
  return FormulaEvaluator::number(base < 0 && odd ? -size : size);
}

namespace {

double arc_sine(double x) { return magnitude(x) == 1 ? x * (kPi / 2) : fmath::atan(x / fmath::sqrt((1 - x) * (1 + x))); }
double hyperbolic_sine(double x) {
  const double m = exp_minus_one(x);
  return magnitude(x) > 20 ? (exponential(x) - exponential(-x)) / 2 : (m + m / (m + 1)) / 2;
}
double inverse_hyperbolic_sine(double x) {
  const double m = magnitude(x), result = m > 1e8 ? fmath::ln(m) + 0.693147180559945309417 : ln_one_plus(m + m * m / (1 + fmath::sqrt(m * m + 1)));
  return x < 0 ? -result : result;
}
double factorial(double n, double step) {
  double result = 1;
  for (double k = n; k > 1; k -= step) result *= k;
  return result;
}
// n (n-1) ... (n-k+1), over k! if `choose`.
double falling(double n, double k, bool choose) {
  if (choose && k > n - k) k = n - k;
  double result = 1;
  for (double i = 1; i <= k && result < 1e308; ++i) result = choose ? result * (n - k + i) / i : result * (n - k + i);
  return choose ? settled(result) : result;
}

}  // namespace

Value fn_numeric(Arguments& a) {
  const double x = a.number(0);
  if (a.failed()) return a.failure();
  const auto wrong = [] { return Value(Scalar::of_error(ErrorKind::Number)); };
  double y = 0;
  switch (a.variant) {
    case 0: y = magnitude(x); break;
    case 1:
      if (magnitude(x) > 1) return wrong();
      y = kPi / 2 - arc_sine(x);
      break;
    case 2:
      if (x < 1) return wrong();
      y = x > 1e8 ? fmath::ln(x) + 0.693147180559945309417 : ln_one_plus(x - 1 + fmath::sqrt((x - 1) * (x + 1)));
      break;
    case 3:
      if (magnitude(x) > 1) return wrong();
      y = arc_sine(x);
      break;
    case 4: y = inverse_hyperbolic_sine(x); break;
    case 5: y = fmath::atan(x); break;
    case 6:
      if (magnitude(x) >= 1) return wrong();
      y = magnitude(x) < 0.3 ? (ln_one_plus(x) - ln_one_plus(-x)) / 2 : fmath::ln((1 + x) / (1 - x)) / 2;
      break;
    case 7:
    case 20:
    case 24:
      if (magnitude(x) >= 134217728) return wrong();   // (2^27, as Excel: beyond it nothing is left of the angle)
      y = a.variant == 7 ? fmath::cos(x) : a.variant == 20 ? fmath::sin(x) : fmath::tan(x);
      break;
    case 8: y = (exponential(x) + exponential(-x)) / 2; break;
    case 9: y = x * (180 / kPi); break;
    case 10:
      y = 2 * ceil_near(magnitude(x) / 2);
      y = x < 0 ? -y : y;
      break;
    case 11: y = exponential(x); break;
    case 12:
    case 13: {
      const double n = truncated(x);
      if (n < (a.variant == 13 ? -1 : 0) || n > (a.variant == 13 ? 300 : 170)) return wrong();
      y = factorial(n, a.variant == 13 ? 2 : 1);
      break;
    }
    case 14: y = floor_of(x); break;
    case 15:
    case 16:
      if (x <= 0) return wrong();
      y = a.variant == 15 ? fmath::ln(x) : settled(fmath::ln(x) / kLn10);
      break;
    case 17:
      y = 2 * ceil_near((magnitude(x) - 1) / 2) + 1;
      y = y < 1 ? 1 : y;
      y = x < 0 ? -y : y;
      break;
    case 18: y = x * (kPi / 180); break;
    case 19: y = (x > 0) - (x < 0); break;
    case 21: y = hyperbolic_sine(x); break;
    case 22:
    case 23:
      if (x < 0) return wrong();
      y = fmath::sqrt(a.variant == 23 ? x * kPi : x);
      break;
    default: {
      const double twice = exp_minus_one(2 * (magnitude(x) > 20 ? 20 : magnitude(x)));
      y = twice / (twice + 2);
      y = x < 0 ? -y : y;
      break;
    }
  }
  return a.e.number(y);
}

Value fn_round(Arguments& a) {
  const double x = a.number(0);
  const int64_t digits = a.whole(1);
  if (a.failed()) return a.failure();
  return a.e.number(rounded(x, digits, a.variant == 0 ? Rounding::Nearest : a.variant == 1 ? Rounding::Up : Rounding::Down));
}

// CEILING (0), FLOOR (1), CEILING.MATH and its kin (2), FLOOR.MATH (3).
Value fn_multiple(Arguments& a) {
  const double x = a.number(0);
  double step = a.given(1) || a.variant < 2 ? a.number(1) : 1;
  const bool away = a.number(2) != 0;   // negative numbers the other way round
  if (a.failed()) return a.failure();
  const bool up = a.variant == 0 || a.variant == 2;
  if (a.variant >= 2) {
    step = magnitude(step);
    if (step == 0 || x == 0) return a.e.number(0);
    const double steps = magnitude(x) / step;
    const bool grow = x > 0 ? up : away == up;
    const double size = step * (grow ? ceil_near(steps) : floor_near(steps));
    return a.e.number(x < 0 && size != 0 ? -size : size);
  }
  if (x == 0) return a.e.number(0);
  if (step == 0) return up ? a.e.number(0) : a.e.error(ErrorKind::DivideByZero);
  if (x > 0 && step < 0) return a.e.error(ErrorKind::Number);
  const double result = step * (up ? ceil_near(x / step) : floor_near(x / step));
  return a.e.number(result == 0 ? 0 : result);
}

Value fn_two_numbers(Arguments& a) {
  double x = a.number(0), y = a.number(1);
  if (a.failed()) return a.failure();
  const auto wrong = [](ErrorKind kind) { return Value(Scalar::of_error(kind)); };
  switch (a.variant) {
    case 0:   // ATAN2(x, y)
      if (x == 0 && y == 0) return wrong(ErrorKind::DivideByZero);
      if (x == 0) return a.e.number(y > 0 ? kPi / 2 : -kPi / 2);
      return a.e.number(fmath::atan(y / x) + (x > 0 ? 0 : y < 0 ? -kPi : kPi));
    case 1:
    case 2:
    case 5:
    case 6: {
      x = truncated(x);
      y = truncated(y);
      if (x < 0 || y < 0 || x > 1e15 || (y > x && (a.variant == 1 || a.variant == 5))) return wrong(ErrorKind::Number);
      if (a.variant == 1) return a.e.number(falling(x, y, true));
      if (a.variant == 5) return a.e.number(falling(x, y, false));
      if (a.variant == 6) return y == 0 ? Value(a.e.number(1)) : Value(power_of(x, y));
      if (x == 0) return y == 0 ? Value(a.e.number(1)) : wrong(ErrorKind::Number);
      return a.e.number(falling(x + y - 1, y, true));
    }
    case 3: {
      if (y == 0) return wrong(ErrorKind::DivideByZero);
      const double steps = floor_of(x / y);
      if (magnitude(steps) >= 1.125899906842624e15) return wrong(ErrorKind::Number);   // (2^50, as Excel)
      const double rest = x - y * steps;
      return a.e.number(rest == 0 || (rest < 0) != (y < 0) ? 0 : rest);
    }
    case 4:
      if (x == 0 || y == 0) return a.e.number(0);
      if ((x < 0) != (y < 0)) return wrong(ErrorKind::Number);
      return a.e.number(y * floor_near(x / y + 0.5));
    case 7: return power_of(x, y);
    default: return y == 0 ? wrong(ErrorKind::DivideByZero) : Value(a.e.number(truncated(x / y)));
  }
}

Value fn_log(Arguments& a) {
  const double x = a.number(0), base = a.number(1, 10);
  if (a.failed()) return a.failure();
  if (x <= 0 || base <= 0) return a.e.error(ErrorKind::Number);
  if (base == 1) return a.e.error(ErrorKind::DivideByZero);
  return a.e.number(settled(fmath::ln(x) / fmath::ln(base)));
}

// GCD (0), LCM (1).
Value fn_divisors(Arguments& a) {
  List<double> numbers(a.e.allocator());
  ErrorKind wrong = ErrorKind::None;
  if (!collect_numbers(a.e, a.values, &numbers, &wrong)) return a.e.error(wrong);
  uint64_t result = 0;
  bool any = false;
  for (const double x : numbers.view()) {
    if (x < 0 || x > 9007199254740992.0) return a.e.error(ErrorKind::Number);
    const uint64_t n = static_cast<uint64_t>(x);
    uint64_t p = any ? result : n, q = n;
    const uint64_t before = result;
    while (q != 0) {
      const uint64_t rest = p % q;
      p = q;
      q = rest;
    }
    if (a.variant == 1 && any) {
      if (__builtin_mul_overflow(p == 0 ? 0 : before / p, n, &result) || result > 9007199254740992ull) return a.e.error(ErrorKind::Number);
    } else {
      result = a.variant == 1 ? n : p;
    }
    any = true;
  }
  return any ? a.e.number(static_cast<double>(result)) : a.e.error(ErrorKind::Value);
}

// ----------------------------------------------------------------------------------------------------------------------------------------------------
// Arrays

Value fn_sumproduct(Arguments& a) {
  const uint32_t columns = a.e.columns(a[0]), rows = a.e.rows(a[0]);
  uint32_t live = 0;
  for (const Value& v : a.values) {
    if (v.is_error()) return v;
    if (a.e.columns(v) != columns || a.e.rows(v) != rows || (v.is_areas() && v.areas.size() != 1)) return a.e.error(ErrorKind::Value);
    const uint32_t l = a.e.live_rows(v);
    live = l > live ? l : live;
  }
  Sum sum;
  ErrorKind wrong = ErrorKind::None;
  for (uint32_t r = 0; r < live + (live < rows) && !a.e.stopped(); ++r) {
    for (uint32_t c = 0; c < columns; ++c) {
      double product = 1;
      for (const Value& v : a.values) {
        const Scalar s = a.e.at(v, c, r);
        if (s.is_error() && wrong == ErrorKind::None) wrong = s.error();
        product *= s.is_number() ? s.number() : 0;   // (text and truth values count as 0)
      }
      sum.add(r < live ? product : product * (rows - live));
    }
  }
  return wrong != ErrorKind::None ? a.e.error(wrong) : a.e.number(sum.value());
}

// SUMX2MY2 (0), SUMX2PY2 (1), SUMXMY2 (2): over the pairs in which both are numbers.
Value fn_paired_sums(Arguments& a) {
  for (const Value& v : a.values)
    if (v.is_error()) return v;
  const uint32_t columns = a.e.columns(a[0]), rows = a.e.rows(a[0]);
  if (a.e.columns(a[1]) != columns || a.e.rows(a[1]) != rows) return a.e.error(ErrorKind::NotAvailable);
  const uint32_t first = a.e.live_rows(a[0]), second = a.e.live_rows(a[1]), live = first > second ? first : second;
  Sum sum;
  for (uint32_t r = 0; r < live + (live < rows) && !a.e.stopped(); ++r) {
    for (uint32_t c = 0; c < columns; ++c) {
      const Scalar s = a.e.at(a[0], c, r), t = a.e.at(a[1], c, r);
      if (s.is_error()) a.fail(s.error());
      if (t.is_error()) a.fail(t.error());
      if (!s.is_number() || !t.is_number()) continue;
      const double x = s.number(), y = t.number(), times = r < live ? 1 : rows - live;
      sum.add(times * (a.variant == 0 ? x * x - y * y : a.variant == 1 ? x * x + y * y : (x - y) * (x - y)));
    }
  }
  return a.failed() ? a.failure() : a.e.number(sum.value());
}

namespace {
// The numbers of a matrix, row by row. Every element has to be one.
bool load_matrix(Arguments& a, const Value& from, ArrayView<double>* out) {
  if (from.is_error()) {
    a.fail(from.one.error());
    return false;
  }
  const uint64_t columns = a.e.columns(from), rows = a.e.rows(from);
  if (columns * rows > (uint64_t{1} << 20)) {
    a.fail(ErrorKind::Value);
    return false;
  }
  *out = a.e.memory().make<double>(columns * rows);
  if (out->empty()) [[unlikely]] return false;
  for (uint32_t r = 0; r < rows; ++r) {
    for (uint32_t c = 0; c < columns; ++c) {
      const Scalar s = a.e.at(from, c, r);
      if (!s.is_number()) a.fail(s.is_error() ? s.error() : ErrorKind::Value);
      (*out)[r * columns + c] = s.number();
    }
  }
  return !a.failed();
}
}  // namespace

Value fn_mmult(Arguments& a) {
  ArrayView<double> x, y;
  if (!load_matrix(a, a[0], &x) || !load_matrix(a, a[1], &y)) return a.failure();
  const uint32_t columns = a.e.columns(a[1]), rows = a.e.rows(a[0]), shared = a.e.columns(a[0]);
  if (a.e.rows(a[1]) != shared) return a.e.error(ErrorKind::Value);
  a.e.spend(uint64_t{columns} * rows * shared);
  Matrix* made = a.e.matrix(columns, rows);
  if (!made || a.e.stopped()) [[unlikely]] return a.e.no_room();
  for (uint32_t r = 0; r < rows; ++r) {
    for (uint32_t c = 0; c < columns; ++c) {
      Sum sum;
      for (uint32_t k = 0; k < shared; ++k) sum.add(x[uint64_t{r} * shared + k] * y[uint64_t{k} * columns + c]);
      made->at(c, r) = a.e.number(sum.value());
    }
  }
  return a.e.array(made);
}

// MDETERM (0), MINVERSE (1), both by Gauss' elimination with the largest element of each column as the pivot.
Value fn_matrix(Arguments& a) {
  ArrayView<double> m;
  if (!load_matrix(a, a[0], &m)) return a.failure();
  const uint32_t n = a.e.columns(a[0]);
  if (a.e.rows(a[0]) != n) return a.e.error(ErrorKind::Value);
  const bool invert = a.variant == 1;
  a.e.spend(uint64_t{n} * n * n);
  const ArrayView<double> inverse = a.e.memory().make<double>(invert ? uint64_t{n} * n : 1);
  if (inverse.empty() || a.e.stopped()) [[unlikely]] return a.e.no_room();
  auto cell = [n](ArrayView<double> of, uint32_t r, uint32_t c) -> double& { return of[uint64_t{r} * n + c]; };
  double largest = 0, determinant = 1;
  for (const double x : m) largest = magnitude(x) > largest ? magnitude(x) : largest;
  for (uint32_t i = 0; invert && i < n; ++i) cell(inverse, i, i) = 1;
  for (uint32_t k = 0; k < n; ++k) {
    uint32_t pivot = k;
    for (uint32_t r = k + 1; r < n; ++r) pivot = magnitude(cell(m, r, k)) > magnitude(cell(m, pivot, k)) ? r : pivot;
    const double head = cell(m, pivot, k);
    if (magnitude(head) <= largest * n * 1e-16) return invert ? a.e.error(ErrorKind::Number) : a.e.number(0);
    determinant *= pivot == k ? head : -head;
    for (uint32_t c = 0; pivot != k && c < n; ++c) {
      const double t = cell(m, k, c);
      cell(m, k, c) = cell(m, pivot, c);
      cell(m, pivot, c) = t;
      if (!invert) continue;
      const double u = cell(inverse, k, c);
      cell(inverse, k, c) = cell(inverse, pivot, c);
      cell(inverse, pivot, c) = u;
    }
    for (uint32_t r = invert ? 0 : k + 1; r < n; ++r) {
      const double factor = cell(m, r, k) / head;
      if (r == k || factor == 0) continue;
      for (uint32_t c = k; c < n; ++c) cell(m, r, c) -= factor * cell(m, k, c);
      for (uint32_t c = 0; invert && c < n; ++c) cell(inverse, r, c) -= factor * cell(inverse, k, c);
    }
    for (uint32_t c = 0; invert && c < n; ++c) {
      cell(m, k, c) /= head;
      cell(inverse, k, c) /= head;
    }
  }
  if (!invert) return a.e.number(determinant);
  Matrix* made = a.e.matrix(n, n);
  if (!made) [[unlikely]] return a.e.no_room();
  for (uint64_t i = 0; i < inverse.size(); ++i) made->cells[i] = a.e.number(inverse[i]);
  return a.e.array(made);
}

// RAND (0), RANDBETWEEN (1).
Value fn_random(Arguments& a) {
  const double low = ceil_of(a.number(0)), high = floor_of(a.number(1));
  if (a.failed()) return a.failure();
  const double x = a.e.random();
  if (a.variant == 0) return a.e.number(x);
  return low > high ? a.e.error(ErrorKind::Number) : a.e.number(low + floor_of(x * (high - low + 1)));
}

}  // namespace spreadsheet
