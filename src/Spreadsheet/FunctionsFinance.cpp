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

// Loans, savings and investments. Money that is paid out is negative and money that comes in positive, as in every spreadsheet.
#include "Math/FloatMath.hpp"
#include "Spreadsheet/Functions.hpp"

namespace spreadsheet {

namespace {

// What grows out of 1 in `periods`, less the 1: (1 + rate) ^ periods - 1. False if there is no such number.
bool growth(double rate, double periods, double* out) {
  if (rate > -1 && magnitude(rate) < 0.01) {
    *out = exp_minus_one(periods * ln_one_plus(rate));
    return *out < 1e308;
  }
  const Scalar power = power_of(1 + rate, periods);
  *out = power.number() - 1;
  return !power.is_error();
}

// The payments, the present and the future value of an annuity hang together as pv (1+r)^n + pmt (1 + r type) ((1+r)^n - 1) / r + fv = 0.
struct Annuity {
  double power = 1;     // (1+r)^n
  double payments = 0;  // (1 + r type) ((1+r)^n - 1) / r
};
bool annuity_of(double rate, double periods, bool at_start, Annuity* out) {
  if (rate == 0) {
    out->power = 1;
    out->payments = periods;
    return true;
  }
  double grown = 0;
  if (!growth(rate, periods, &grown)) return false;
  out->power = grown + 1;
  out->payments = (at_start ? 1 + rate : 1) * grown / rate;
  return true;
}
double future_value(double rate, double periods, double payment, double present, bool at_start, bool* ok) {
  Annuity annuity;
  *ok = *ok && annuity_of(rate, periods, at_start, &annuity);
  return -(present * annuity.power + payment * annuity.payments);
}
double payment_of(double rate, double periods, double present, double future, bool at_start, bool* ok) {
  Annuity annuity;
  *ok = *ok && annuity_of(rate, periods, at_start, &annuity) && annuity.payments != 0;
  return *ok ? -(present * annuity.power + future) / annuity.payments : 0;
}

// Where f is 0, near `guess` if Newton's method gets there, else between any two rates where it changes its sign. f(x, &y) gives false where it has no value.
template <class F>
bool find_rate(FormulaEvaluator& e, double guess, F f, double* out) {
  double x = guess;
  for (int i = 0; i < 100 && !e.stopped(); ++i) {
    const double step = magnitude(x) * 1e-6 + 1e-7;
    double y = 0, above = 0, below = 0;
    if (!(x > -1) || !f(x, &y) || !f(x + step, &above) || !f(x - step > -1 ? x - step : x, &below)) break;
    const double slope = (above - below) / (x - step > -1 ? 2 * step : step);
    if (y == 0) {
      *out = x;
      return true;
    }
    if (slope == 0 || slope != slope) break;
    const double next = x - y / slope;
    if (magnitude(next - x) <= 1e-13 * (1 + magnitude(x))) {
      *out = next;
      return true;
    }
    x = next;
  }
  // The rates from -99.9% on, in steps that grow.
  double low = -0.999, low_y = 0, best_low = 0, best_high = 0;
  bool has_low = f(low, &low_y), found = false;
  for (double distance = 0.01; low < 1e6 && !e.stopped(); distance = low < 1 ? 0.01 : distance * 1.1) {
    const double high = low + distance;
    double high_y = 0;
    const bool has_high = f(high, &high_y);
    if (has_low && has_high && (low_y < 0) != (high_y < 0)) {
      const bool nearer = !found || magnitude(low - guess) < magnitude(best_low - guess);
      best_low = nearer ? low : best_low;
      best_high = nearer ? high : best_high;
      found = true;
    }
    low = high;
    low_y = high_y;
    has_low = has_high;
  }
  if (!found) return false;
  double first = 0;
  (void)f(best_low, &first);
  for (int i = 0; i < 100; ++i) {
    const double middle = (best_low + best_high) / 2;
    double y = 0;
    if (!f(middle, &y)) return false;
    ((y < 0) == (first < 0) ? best_low : best_high) = middle;
  }
  *out = (best_low + best_high) / 2;
  return true;
}

bool changes_sign(ArrayView<const double> values) {
  bool more = false, less = false;
  for (const double v : values) {
    more = more || v > 0;
    less = less || v < 0;
  }
  return more && less;
}

}  // namespace

// PMT (0: rate, periods, pv, fv, type), PV (1) and FV (2: rate, periods, payment, fv or pv, type), NPER (3: rate, payment, pv, fv, type).
Value fn_annuity(Arguments& a) {
  const double rate = a.number(0), second = a.number(1), third = a.number(2), fourth = a.number(3);
  const bool at_start = a.number(4) != 0;
  if (a.failed()) return a.failure();
  bool ok = true;
  double result = 0;
  if (a.variant == 0) {
    result = payment_of(rate, second, third, fourth, at_start, &ok);
  } else if (a.variant == 2) {
    result = future_value(rate, second, third, fourth, at_start, &ok);
  } else if (a.variant == 1) {
    Annuity annuity;
    ok = annuity_of(rate, second, at_start, &annuity);
    if (ok && annuity.power == 0) return a.e.error(ErrorKind::DivideByZero);
    result = -(fourth + third * annuity.payments) / annuity.power;
  } else if (rate == 0) {
    if (second == 0) return a.e.error(ErrorKind::DivideByZero);
    result = -(third + fourth) / second;
  } else {
    const double flow = second * (at_start ? 1 + rate : 1) / rate, ratio = (flow - fourth) / (flow + third);
    if (!(ratio > 0) || rate <= -1) return a.e.error(ErrorKind::Number);
    result = fmath::ln(ratio) / ln_one_plus(rate);
  }
  return ok ? a.e.number(result == 0 ? 0 : result) : a.e.error(ErrorKind::Number);
}

Value fn_rate(Arguments& a) {
  const double periods = a.number(0), payment = a.number(1), present = a.number(2), future = a.number(3);
  const bool at_start = a.number(4) != 0;
  const double guess = a.given(5) ? a.number(5) : 0.1;
  if (a.failed()) return a.failure();
  if (periods <= 0 || guess <= -1) return a.e.error(ErrorKind::Number);
  double rate = 0;
  const bool found = find_rate(a.e, guess, [&](double r, double* y) {
    bool ok = true;
    *y = future_value(r, periods, payment, present, at_start, &ok) - future;
    return ok;
  }, &rate);
  return found ? a.e.number(magnitude(rate) < 1e-14 ? 0 : rate) : a.e.error(ErrorKind::Number);
}

namespace {
// The value today of payments at the ends of the coming periods.
double present_value(ArrayView<const double> values, double rate) {
  double factor = 1;
  Sum sum;
  for (const double v : values) {
    factor /= 1 + rate;
    sum.add(v * factor);
  }
  return sum.value();
}
}  // namespace

Value fn_npv(Arguments& a) {
  const double rate = a.number(0);
  if (a.failed()) return a.failure();
  if (rate == -1) return a.e.error(ErrorKind::DivideByZero);
  List<double> values(a.e.allocator());
  ErrorKind wrong = ErrorKind::None;
  if (!collect_numbers(a.e, a.values.subview(1), &values, &wrong)) return a.e.error(wrong);
  return a.e.number(present_value(values.view(), rate));
}

Value fn_irr(Arguments& a) {
  List<double> values(a.e.allocator());
  ErrorKind wrong = ErrorKind::None;
  if (!collect_numbers(a.e, a.values.first(1), &values, &wrong)) return a.e.error(wrong);
  const double guess = a.given(1) ? a.number(1) : 0.1;
  if (a.failed()) return a.failure();
  if (guess <= -1 || !changes_sign(values.view())) return a.e.error(ErrorKind::Number);
  double rate = 0;
  const bool found = find_rate(a.e, guess, [&](double r, double* y) {
    a.e.spend(values.count() / 8);
    *y = present_value(values.view(), r);
    return magnitude(*y) < 1e300;
  }, &rate);
  return found ? a.e.number(magnitude(rate) < 1e-14 ? 0 : rate) : a.e.error(ErrorKind::Number);
}

// The rate when what is paid is financed at one rate and what comes in is put to work at another.
Value fn_mirr(Arguments& a) {
  List<double> values(a.e.allocator());
  ErrorKind wrong = ErrorKind::None;
  if (!collect_numbers(a.e, a.values.first(1), &values, &wrong)) return a.e.error(wrong);
  const double finance = a.number(1), reinvest = a.number(2);
  if (a.failed()) return a.failure();
  if (!changes_sign(values.view()) || finance == -1 || reinvest <= -1) return a.e.error(ErrorKind::DivideByZero);
  Sum paid, received;
  double paid_factor = 1, received_factor = 1;
  for (const double v : values.view()) {
    (v < 0 ? paid : received).add(v * (v < 0 ? paid_factor : received_factor));
    paid_factor /= 1 + finance;
    received_factor /= 1 + reinvest;
  }
  const double periods = static_cast<double>(values.count()) - 1;
  // (what came in, at the end: its value at the start times all the growth)
  const Scalar whole = power_of(-received.value() / paid.value(), 1 / periods);
  return whole.is_error() ? whole : a.e.number(whole.number() * (1 + reinvest) - 1);
}

namespace {
// Payments and their dates, as many of one as of the other.
bool read_schedule(Arguments& a, uint32_t first, List<double>* values, List<double>* dates) {
  ErrorKind wrong = ErrorKind::None;
  if (!collect_numbers(a.e, a.values.subview(first, 1), values, &wrong) || !collect_numbers(a.e, a.values.subview(first + 1, 1), dates, &wrong)) {
    a.fail(wrong);
    return false;
  }
  if (values->count() != dates->count() || values->count() == 0) a.fail(ErrorKind::Number);
  for (double& day : dates->view()) {
    day = floor_of(day);
    if (day < 0 || day > 2958465 || day < (*dates)[0]) a.fail(ErrorKind::Number);
  }
  return !a.failed();
}
double scheduled_value(ArrayView<const double> values, ArrayView<const double> dates, double rate) {
  const double log = ln_one_plus(rate);
  Sum sum;
  for (uint64_t i = 0; i < values.size(); ++i) sum.add(values[i] * (exp_minus_one(-(dates[i] - dates[0]) / 365 * log) + 1));
  return sum.value();
}
}  // namespace

Value fn_xnpv(Arguments& a) {
  const double rate = a.number(0);
  List<double> values(a.e.allocator()), dates(a.e.allocator());
  if (a.failed() || !read_schedule(a, 1, &values, &dates)) return a.failure();
  return rate <= -1 ? a.e.error(ErrorKind::Number) : a.e.number(scheduled_value(values.view(), dates.view(), rate));
}

Value fn_xirr(Arguments& a) {
  List<double> values(a.e.allocator()), dates(a.e.allocator());
  if (!read_schedule(a, 0, &values, &dates)) return a.failure();
  const double guess = a.given(2) ? a.number(2) : 0.1;
  if (a.failed()) return a.failure();
  if (guess <= -1 || !changes_sign(values.view())) return a.e.error(ErrorKind::Number);
  double rate = 0;
  const bool found = find_rate(a.e, guess, [&](double r, double* y) {
    a.e.spend(values.count());
    *y = scheduled_value(values.view(), dates.view(), r);
    return magnitude(*y) < 1e300;
  }, &rate);
  return found ? a.e.number(magnitude(rate) < 1e-14 ? 0 : rate) : a.e.error(ErrorKind::Number);
}

namespace {
// The interest in the payment at the end of `period` (its beginning with `at_start`).
double interest_part(double rate, double period, double payment, double present, bool at_start, bool* ok) {
  if (at_start && period == 1) return 0;
  const double interest = future_value(rate, period - 1, payment, present, at_start, ok) * rate;
  return at_start ? interest / (1 + rate) : interest;
}
}  // namespace

// IPMT (0), PPMT (1): rate, period, periods, pv, fv, type.
Value fn_payment_part(Arguments& a) {
  const double rate = a.number(0), period = a.number(1), periods = a.number(2), present = a.number(3), future = a.number(4);
  const bool at_start = a.number(5) != 0;
  if (a.failed()) return a.failure();
  if (!(period >= 1 && period < periods + 1)) return a.e.error(ErrorKind::Number);
  bool ok = true;
  const double payment = payment_of(rate, periods, present, future, at_start, &ok);
  const double interest = interest_part(rate, period, payment, present, at_start, &ok);
  return ok ? a.e.number(a.variant == 0 ? interest : payment - interest) : a.e.error(ErrorKind::Number);
}

// CUMIPMT (0), CUMPRINC (1): rate, periods, pv, first, last, type.
Value fn_cumulative(Arguments& a) {
  const double rate = a.number(0), periods = a.number(1), present = a.number(2);
  const int64_t first = a.whole(3), last = a.whole(4), type = a.whole(5);
  if (a.failed()) return a.failure();
  if (rate <= 0 || periods <= 0 || present <= 0 || first < 1 || last < first || static_cast<double>(last) > periods || type < 0 || type > 1) return a.e.error(ErrorKind::Number);
  bool ok = true;
  const double payment = payment_of(rate, periods, present, 0, type == 1, &ok);
  Sum sum;
  for (int64_t period = first; period <= last && !a.e.stopped(); ++period) {
    const double interest = interest_part(rate, static_cast<double>(period), payment, present, type == 1, &ok);
    sum.add(a.variant == 0 ? interest : payment - interest);
    a.e.spend(1);
  }
  return ok ? a.e.number(sum.value()) : a.e.error(ErrorKind::Number);
}

// SLN (0: cost, salvage, life), SYD (1: and the period).
Value fn_depreciation(Arguments& a) {
  const double cost = a.number(0), salvage = a.number(1), life = a.number(2), period = a.number(3);
  if (a.failed()) return a.failure();
  if (a.variant == 0) return life == 0 ? a.e.error(ErrorKind::DivideByZero) : a.e.number((cost - salvage) / life);
  if (life <= 0 || period < 1 || period > life || salvage < 0) return a.e.error(ErrorKind::Number);
  return a.e.number((cost - salvage) * (life - period + 1) * 2 / (life * (life + 1)));
}

// DB (0: cost, salvage, life, period, months in the first year), DDB (1: cost, salvage, life, period, factor).
Value fn_declining(Arguments& a) {
  const double cost = a.number(0), salvage = a.number(1), life = a.number(2), period = a.number(3), last = a.number(4, a.variant == 0 ? 12 : 2);
  if (a.failed()) return a.failure();
  const auto wrong = [] { return Value(Scalar::of_error(ErrorKind::Number)); };
  if (cost < 0 || salvage < 0 || life <= 0 || period <= 0 || last <= 0) return wrong();
  if (a.variant == 1) {
    if (period > life) return wrong();
    const double rate = last / life >= 1 ? 1 : last / life;
    const Scalar before = rate == 1 ? Scalar::of_number(period == 1 ? 1 : 0) : power_of(1 - rate, period - 1);
    const double old_value = cost * before.number(), new_value = old_value * (1 - rate), floor = new_value > salvage ? new_value : salvage;
    const double result = old_value - floor;
    return a.e.number(result < 0 ? 0 : result);
  }
  const double months = truncated(last);
  if (months < 1 || months > 12 || period > life + (months < 12)) return wrong();
  if (cost == 0) return a.e.number(0);
  const double rate = salvage == 0 ? 1 : rounded(1 - power_of(salvage / cost, 1 / life).number(), 3, Rounding::Nearest);
  const double whole_period = truncated(period);
  double total = cost * rate * months / 12, part = total;
  for (double p = 2; p <= whole_period && !a.e.stopped(); ++p) {
    part = p > life ? (cost - total) * rate * (12 - months) / 12 : (cost - total) * rate;
    total += part;
    a.e.spend(1);
  }
  return a.e.number(part);
}

// EFFECT (0), NOMINAL (1), RRI (2), PDURATION (3), ISPMT (4).
Value fn_interest(Arguments& a) {
  const double first = a.number(0), second = a.number(1), third = a.number(2), fourth = a.number(3);
  if (a.failed()) return a.failure();
  const auto wrong = [](ErrorKind kind = ErrorKind::Number) { return Value(Scalar::of_error(kind)); };
  const double periods = truncated(second);
  switch (a.variant) {
    case 0:
      if (first <= 0 || periods < 1) return wrong();
      return a.e.number(exp_minus_one(periods * ln_one_plus(first / periods)));
    case 1:
      if (first <= 0 || periods < 1) return wrong();
      return a.e.number(periods * exp_minus_one(ln_one_plus(first) / periods));
    case 2:
      if (first <= 0 || second == 0 || third / second < 0) return wrong();
      return third == 0 ? Value(a.e.number(-1)) : Value(a.e.number(exp_minus_one(fmath::ln(third / second) / first)));
    case 3:
      if (first <= 0 || second <= 0 || third <= 0) return wrong();
      return a.e.number((fmath::ln(third) - fmath::ln(second)) / ln_one_plus(first));
    default: return third == 0 ? wrong(ErrorKind::DivideByZero) : Value(a.e.number(fourth * first * (second / third - 1)));
  }
}

Value fn_fvschedule(Arguments& a) {
  double value = a.number(0);
  if (a.failed()) return a.failure();
  a.e.each(a[1], [&](const Scalar& s, uint64_t times, const Area*, uint32_t, uint32_t) {
    if (s.is_empty()) return true;
    if (!s.is_number()) a.fail(s.is_error() ? s.error() : ErrorKind::Value);
    else if (times == 1) value *= 1 + s.number();
    else value *= power_of(1 + s.number(), static_cast<double>(times)).number();
    return !a.failed();
  });
  return a.failed() ? a.failure() : a.e.number(value);
}

}  // namespace spreadsheet
