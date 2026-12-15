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

// The mathematical functions. They have to give the same digits as a C library does, so everything is computed with two doubles for each number (about 31 digits) and
// rounded at the end.
#include "Database/Sqlite/Functions.hpp"
#include "Database/Sqlite/Numeric.hpp"

namespace database::sqlite {

namespace {

// hi + lo, where lo is less than half a unit of hi's last place.
struct Wide {
  double hi = 0, lo = 0;
};

Wide quick_sum(double a, double b) {
  const double s = a + b;
  return Wide{s, b - (s - a)};
}
Wide exact_sum(double a, double b) {
  const double s = a + b, t = s - a;
  return Wide{s, (a - (s - t)) + (b - t)};
}
Wide exact_product(double a, double b) {
  constexpr double kSplit = 134217729.0;   // 2^27 + 1 (Dekker)
  const double p = a * b;
  const double ta = kSplit * a, ah = ta - (ta - a), al = a - ah;
  const double tb = kSplit * b, bh = tb - (tb - b), bl = b - bh;
  return Wide{p, ((ah * bh - p) + ah * bl + al * bh) + al * bl};
}
Wide operator+(Wide a, Wide b) {
  Wide s = exact_sum(a.hi, b.hi);
  const Wide t = exact_sum(a.lo, b.lo);
  s = quick_sum(s.hi, s.lo + t.hi);
  return quick_sum(s.hi, s.lo + t.lo);
}
Wide operator-(Wide a) { return Wide{-a.hi, -a.lo}; }
Wide operator-(Wide a, Wide b) { return a + -b; }
Wide operator*(Wide a, Wide b) {
  const Wide p = exact_product(a.hi, b.hi);
  return quick_sum(p.hi, p.lo + (a.hi * b.lo + a.lo * b.hi));
}
Wide operator/(Wide a, Wide b) {
  const double q1 = a.hi / b.hi;
  Wide r = a - Wide{q1, 0} * b;
  const double q2 = r.hi / b.hi;
  r = r - Wide{q2, 0} * b;
  const double q3 = r.hi / b.hi;
  return quick_sum(q1, q2) + Wide{q3, 0};
}
Wide wide(double v) { return Wide{v, 0}; }
Wide times_power(Wide a, double power) { return Wide{a.hi * power, a.lo * power}; }   // (a power of two)

constexpr Wide kPi{0x1.921fb54442d18p+1, 0x1.1a62633145c07p-53}, kHalfPi{0x1.921fb54442d18p+0, 0x1.1a62633145c07p-54};
constexpr Wide kLn2{0x1.62e42fefa39efp-1, 0x1.abc9e3b39803fp-56}, kLn10{0x1.26bb1bbb55516p+1, -0x1.f48ad494ea3e9p-53};
const double kInfinity = __builtin_inf();

double power_of_two(int32_t e) { return bits_real(static_cast<uint64_t>(e + 1023) << 52); }   // -1022 <= e <= 1023
// hi + lo times 2^e, rounded once.
double scaled(Wide v, int32_t e) {
  double r = v.hi + v.lo;
  for (; e > 1023; e -= 1023) r *= power_of_two(1023);
  if (e >= -1021) return r * power_of_two(e);
  // Into the range of the smallest numbers.
  r *= power_of_two(-1000);
  for (e += 1000; e < -1000; e += 1000) r *= power_of_two(-1000);
  return r * power_of_two(e);
}
double magnitude(double r) { return r < 0 ? -r : r; }

// e^(x) = answer * 2^*exponent, for |x| < 800.
Wide exponential(Wide x, int32_t* exponent) {
  const double turns = x.hi * 1.4426950408889634;
  const int32_t k = static_cast<int32_t>(turns + (turns < 0 ? -0.5 : 0.5));
  const Wide r = times_power(x - wide(k) * kLn2, 1.0 / 64);
  Wide sum = wide(1), term = wide(1);
  for (uint32_t n = 1; n < 14; ++n) {
    term = term * r / wide(n);
    sum = sum + term;
  }
  for (uint32_t i = 0; i < 6; ++i) sum = sum * sum;
  *exponent = k;
  return sum;
}
double exponential(Wide x) {
  if (x.hi > 710) return kInfinity;
  if (x.hi < -746) return 0;
  int32_t e;
  const Wide r = exponential(x, &e);
  return scaled(r, e);
}

// x > 0 and finite.
Wide logarithm(Wide x) {
  int32_t e = 0;
  if (x.hi < 0x1p-1000) {
    x = times_power(x, 0x1p+100);
    e = -100;
  }
  const uint64_t bits = real_bits(x.hi);
  int32_t k = static_cast<int32_t>(bits >> 52) - 1023;
  if ((bits & 0xFFFFFFFFFFFFFull) > 0x6A09E667F3BCDull) ++k;   // between sqrt(1/2) and sqrt(2)
  x = k > 1000 ? times_power(times_power(x, power_of_two(-500)), power_of_two(500 - k)) : times_power(x, power_of_two(-k));
  // A first guess from the first terms of the series, then two steps that each triple the digits.
  const double z = (x.hi - 1) / (x.hi + 1), z2 = z * z;
  Wide y = wide(2 * z * (1 + z2 * (1.0 / 3 + z2 * (1.0 / 5 + z2 * (1.0 / 7 + z2 * (1.0 / 9 + z2 / 11))))));
  for (uint32_t i = 0; i < 2; ++i) {
    int32_t shift;
    Wide p = exponential(y, &shift);
    p = times_power(p, power_of_two(shift));
    y = y + times_power((x - p) / (x + p), 2);
  }
  return y + wide(k + e) * kLn2;
}

// The first bits of 2/pi.
constexpr uint64_t kTwoOverPi[] = {
    0xA2F9836E4E441529ull, 0xFC2757D1F534DDC0ull, 0xDB6295993C439041ull, 0xFE5163ABDEBBC561ull, 0xB7246E3A424DD2E0ull, 0x06492EEA09D1921Cull, 0xFE1DEB1CB129A73Eull, 0xE88235F52EBB4484ull,
    0xE99C7026B45F7E41ull, 0x3991D639835339F4ull, 0x9C845F8BBDF9283Bull, 0x1FF897FFDE05980Full, 0xEF2F118B5A0A6D1Full, 0x6D367ECF27CB09B7ull, 0x4F463F669E5FEA2Dull, 0x7527BAC7EBE5F17Bull,
    0x3D0739F78A5292EAull, 0x6BFB5FB11F8D5D08ull, 0x56033046FC7B6BABull, 0xF0CFBC209AF4361Dull, 0xA9E391615EE61B08ull, 0x6599855F14A06840ull};

// x = quarter * pi/2 + answer, with an answer between -pi/4 and pi/4. Multiplies x, as a whole number, with as many bits of 2/pi as matter (Payne and Hanek), so that
// the biggest numbers come out right too.
Wide reduce(double x, uint32_t* quarter) {
  *quarter = 0;
  if (magnitude(x) < 0.785) return wide(x);
  const uint64_t bits = real_bits(magnitude(x));
  const uint64_t m = (bits & 0xFFFFFFFFFFFFFull) | (uint64_t{1} << 52);
  const int32_t e = static_cast<int32_t>(bits >> 52) - 1075;
  const uint32_t first = e >= 2 ? static_cast<uint32_t>(e - 2) : 0;   // bits that only add whole turns
  uint64_t window[4];                                                  // the lowest word first
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t at = first + 64 * (3 - i), word = at / 64, shift = at % 64;
    window[i] = shift ? kTwoOverPi[word] << shift | kTwoOverPi[word + 1] >> (64 - shift) : kTwoOverPi[word];
  }
  uint64_t product[5];
  uint64_t carry = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    const unsigned __int128 p = static_cast<unsigned __int128>(window[i]) * m + carry;
    product[i] = static_cast<uint64_t>(p);
    carry = static_cast<uint64_t>(p >> 64);
  }
  product[4] = carry;
  const uint32_t down = e >= 2 ? 0 : static_cast<uint32_t>(2 - e);   // at most 55
  if (down)
    for (uint32_t i = 0; i < 4; ++i) product[i] = product[i] >> down | product[i + 1] << (64 - down);
  // Two bits of quarters, and 254 of what is left of one.
  uint32_t q = static_cast<uint32_t>(product[3] >> 62);
  for (uint32_t i = 3; i > 0; --i) product[i] = product[i] << 2 | product[i - 1] >> 62;
  product[0] <<= 2;
  bool negative = false;
  if (product[3] >> 63) {   // more than a half: from the other side
    ++q;
    negative = true;
    uint64_t add = 1;
    for (uint64_t& p : product) {
      p = ~p + add;
      add = add && p == 0;
    }
  }
  Wide f;
  double scale = 0x1p-32;
  for (uint32_t i = 4; i-- > 0;)
    for (uint32_t half = 2; half-- > 0; scale *= 0x1p-32) f = f + wide(static_cast<double>(static_cast<uint32_t>(product[i] >> (32 * half))) * scale);
  f = f * kHalfPi;
  if (negative) f = -f;
  if (x < 0) {
    f = -f;
    q = 0 - q;
  }
  *quarter = q & 3;
  return f;
}

// The sine and cosine of a number between -pi/4 and pi/4 (or a little more).
void sine_cosine(Wide r, Wide* sine, Wide* cosine) {
  const Wide square = r * r;
  Wide term = r, s = r;
  for (uint32_t n = 2; n < 30; n += 2) {
    term = -(term * square) / wide(static_cast<double>(n) * (n + 1));
    s = s + term;
  }
  Wide c = wide(1);
  term = wide(1);
  for (uint32_t n = 1; n < 30; n += 2) {
    term = -(term * square) / wide(static_cast<double>(n) * (n + 1));
    c = c + term;
  }
  *sine = s;
  *cosine = c;
}
void sine_cosine(double x, Wide* sine, Wide* cosine) {
  uint32_t quarter;
  Wide s, c;
  sine_cosine(reduce(x, &quarter), &s, &c);
  *sine = quarter & 1 ? c : s;
  *cosine = quarter & 1 ? s : c;
  if (quarter & 2) *sine = -*sine;
  if (quarter == 1 || quarter == 2) *cosine = -*cosine;
}

Wide square_root(Wide x) {
  if (x.hi <= 0) return Wide();
  int32_t e = 0;
  if (x.hi < 0x1p-900) {
    x = times_power(x, 0x1p+200);
    e = -100;
  } else if (x.hi > 0x1p+900) {
    x = times_power(x, 0x1p-200);
    e = 100;
  }
  double g = bits_real((real_bits(x.hi) >> 1) + (uint64_t{1023} << 51));   // half the exponent
  for (uint32_t i = 0; i < 6; ++i) g = 0.5 * (g + x.hi / g);
  Wide s = wide(g);
  for (uint32_t i = 0; i < 2; ++i) s = times_power(s + x / s, 0.5);
  return times_power(s, power_of_two(e));
}

// The angle of the point (x, y), both finite, not both 0, and of a size that can be squared.
Wide angle(Wide y, Wide x) {
  const double ay = magnitude(y.hi), ax = magnitude(x.hi);
  // A first guess: atan(t) for t <= 1, with the angle halved twice.
  double t = ay <= ax ? ay / ax : ax / ay;
  for (uint32_t i = 0; i < 2; ++i) t = t / (1 + (square_root(wide(1 + t * t))).hi);
  const double t2 = t * t;
  double guess = 4 * t * (1 - t2 * (1.0 / 3 - t2 * (1.0 / 5 - t2 * (1.0 / 7 - t2 * (1.0 / 9 - t2 * (1.0 / 11 - t2 / 13))))));
  if (ay > ax) guess = kHalfPi.hi - guess;
  if (x.hi < 0) guess = kPi.hi - guess;
  if (y.hi < 0) guess = -guess;
  // What is left is tiny.
  Wide s, c;
  sine_cosine(guess, &s, &c);
  const Wide left = (y * c - x * s) / (x * c + y * s);
  return wide(guess) + left - left * left * left / wide(3);
}
double angle_of(double y, double x) {
  const bool minus = (real_bits(y) >> 63) != 0, left = (real_bits(x) >> 63) != 0;
  double ay = magnitude(y), ax = magnitude(x);
  if (ay == 0) return left ? (minus ? -kPi.hi : kPi.hi) : y;
  if (ax == 0) return minus ? -kHalfPi.hi : kHalfPi.hi;
  if (is_infinite(ay) || is_infinite(ax)) {
    const double a = !is_infinite(ay) ? (left ? kPi.hi : 0) : !is_infinite(ax) ? kHalfPi.hi : left ? 3 * (kPi.hi / 4) : kPi.hi / 4;
    return minus ? -a : a;
  }
  // Both near 1.
  const int32_t e = static_cast<int32_t>(real_bits(ay > ax ? ay : ax) >> 52) - 1023;
  const double scale = power_of_two(e > 1000 ? -1000 : e < -1000 ? 1000 : -e);
  ay *= scale;
  ax *= scale;
  if (!left && ay < ax * 0x1p-60) {   // (so small that the angle is the quotient)
    const double q = magnitude(y) / magnitude(x);
    return minus ? -q : q;
  }
  const Wide a = angle(wide(minus ? -ay : ay), wide(left ? -ax : ax));
  return a.hi + a.lo;
}

double remainder(double x, double y) {
  if (y == 0 || is_infinite(x)) return bits_real(0x7FF8000000000000ull);
  if (is_infinite(y) || magnitude(x) < magnitude(y)) return x;
  const auto split = [](double v, int32_t* e) {
    const uint64_t b = real_bits(v) & 0x7FFFFFFFFFFFFFFFull;
    const int32_t k = static_cast<int32_t>(b >> 52);
    uint64_t m = b & 0xFFFFFFFFFFFFFull;
    *e = k ? k : 1;
    if (k) m |= uint64_t{1} << 52;
    return m;
  };
  int32_t ex, ey;
  uint64_t mx = split(x, &ex);
  const uint64_t my = split(y, &ey);
  for (; ex > ey; --ex) mx = mx % my << 1;
  mx %= my;
  // mx * 2^(ey - 1075)
  double r = static_cast<double>(mx);
  for (int32_t e = ey - 1075; e != 0;) {
    const int32_t step = e > 1000 ? 1000 : e < -1000 ? -1000 : e;
    r *= power_of_two(step);
    e -= step;
  }
  return x < 0 ? -r : r;
}

double power(double x, double y) {
  if (y == 0 || x == 1) return 1;
  const bool whole = magnitude(y) >= 0x1p+53 || static_cast<double>(static_cast<int64_t>(y)) == y;
  const bool odd = whole && magnitude(y) < 0x1p+53 && (static_cast<int64_t>(y) & 1);
  const bool minus = (real_bits(x) >> 63) != 0 && odd;
  const double size = magnitude(x);
  double r;
  if (is_infinite(y)) {
    r = size == 1 ? 1 : (size > 1) == (y > 0) ? kInfinity : 0;
    return r;
  }
  if (size == 0 || is_infinite(size)) {
    r = (size == 0) == (y > 0) ? 0 : kInfinity;
  } else if (x < 0 && !whole) {
    return bits_real(0x7FF8000000000000ull);
  } else {
    const Wide l = logarithm(wide(size));
    const double rough = l.hi * y;
    r = rough > 720 ? kInfinity : rough < -760 ? 0 : exponential(l * wide(y));
  }
  return minus ? -r : r;
}

double hyperbolic(uint32_t which, double x) {   // sinh, cosh, tanh
  const double a = magnitude(x);
  if (which != 1 && a < 1e-9) return x;
  Wide r;
  if (a > 750) {
    if (which == 2) return x < 0 ? -1 : 1;
    return which == 0 && x < 0 ? -kInfinity : kInfinity;
  }
  int32_t e;
  const Wide p = exponential(wide(a), &e);
  Wide up = times_power(p, e > 900 ? 1 : power_of_two(e)), down = wide(1) / up;   // (beyond 2^900 the other part does not count)
  if (e > 900) {
    if (which == 2) return x < 0 ? -1 : 1;
    const double v = scaled(p, e - 1);
    return which == 0 && x < 0 ? -v : v;
  }
  if (which == 0) r = times_power(up - down, 0.5);
  else if (which == 1) r = times_power(up + down, 0.5);
  else r = (up - down) / (up + down);
  const double v = r.hi + r.lo;
  return which != 1 && x < 0 ? -v : v;
}

double inverse_hyperbolic(uint32_t which, double x) {   // asinh, acosh, atanh
  const double a = magnitude(x);
  Wide r;
  if (which == 1) {
    if (x < 1) return bits_real(0x7FF8000000000000ull);
    if (is_infinite(x)) return x;
    r = x > 1e30 ? logarithm(wide(x)) + kLn2 : logarithm(wide(x) + square_root((wide(x) - wide(1)) * (wide(x) + wide(1))));
    return r.hi + r.lo;
  }
  if (a < 1e-9 || (which == 0 && is_infinite(a))) return x;
  if (which == 0) {
    r = a > 1e30 ? logarithm(wide(a)) + kLn2 : logarithm(wide(a) + square_root(exact_product(a, a) + wide(1)));
  } else {
    if (a > 1) return bits_real(0x7FF8000000000000ull);
    if (a == 1) return x < 0 ? -kInfinity : kInfinity;
    r = times_power(logarithm((wide(1) + wide(a)) / (wide(1) - wide(a))), 0.5);
  }
  const double v = r.hi + r.lo;
  return x < 0 ? -v : v;
}

enum class Maths : uint32_t { Ceil, Floor, Trunc, Ln, Log10, Log2, Exp, Pow, Mod, Acos, Asin, Atan, Atan2, Cos, Sin, Tan, Cosh, Sinh, Tanh, Acosh, Asinh, Atanh, Sqrt, Radians, Degrees };

bool number(const Value& v, double* out) {
  Value n = v;
  if (n.is_text()) apply_comparison_numeric(&n);
  if (!n.is_number()) return false;
  *out = value_real(n);
  return true;
}

bool fn_round_to_whole(Call& c) {
  Value n = c.arg(0);
  if (n.is_text()) apply_comparison_numeric(&n);
  if (n.type() == ValueType::Integer) return c.result = n, true;
  if (!n.is_number()) return true;
  const double r = n.real();
  if (magnitude(r) >= 0x1p+52) return c.result = n, true;
  double t = static_cast<double>(static_cast<int64_t>(r));
  const Maths what = static_cast<Maths>(c.info.data);
  if (what == Maths::Ceil && t < r) t += 1;
  if (what == Maths::Floor && t > r) t -= 1;
  if (t == 0 && r < 0) t = -0.0;
  c.result.set_real(t);
  return true;
}

double round_wide(Wide w) { return w.hi + w.lo; }

double compute(Maths what, double x) {
  const bool infinite = is_infinite(x);
  const double nan = bits_real(0x7FF8000000000000ull);
  Wide s, c;
  switch (what) {
    case Maths::Exp: return infinite ? (x > 0 ? x : 0) : exponential(wide(x));
    case Maths::Cos: case Maths::Sin: case Maths::Tan:
      if (infinite) return nan;
      if (magnitude(x) < 0x1p-30) return what == Maths::Cos ? 1 : x;
      sine_cosine(x, &s, &c);
      return round_wide(what == Maths::Cos ? c : what == Maths::Sin ? s : s / c);
    case Maths::Atan: return angle_of(x, 1);
    case Maths::Asin: case Maths::Acos: {
      if (magnitude(x) > 1) return nan;
      const Wide other = square_root((wide(1) - wide(x)) * (wide(1) + wide(x)));
      if (what == Maths::Asin && magnitude(x) < 0x1p-30) return x;
      if (what == Maths::Acos && x == 1) return 0;
      return round_wide(what == Maths::Asin ? angle(wide(x), other) : angle(other, wide(x)));
    }
    case Maths::Sinh: return hyperbolic(0, x);
    case Maths::Cosh: return hyperbolic(1, x);
    case Maths::Tanh: return hyperbolic(2, x);
    case Maths::Asinh: return inverse_hyperbolic(0, x);
    case Maths::Acosh: return inverse_hyperbolic(1, x);
    case Maths::Atanh: return inverse_hyperbolic(2, x);
    case Maths::Sqrt: return x < 0 ? nan : infinite || x == 0 ? x : round_wide(square_root(wide(x)));
    case Maths::Radians: return x * (3.141592653589793 / 180.0);
    case Maths::Degrees: return x * (180.0 / 3.141592653589793);
    default: return nan;
  }
}

bool fn_one(Call& c) {
  double x;
  if (number(c.arg(0), &x)) c.result.set_real(compute(static_cast<Maths>(c.info.data), x));
  return true;
}

bool fn_two(Call& c) {
  double x, y;
  if (!number(c.arg(0), &x) || !number(c.arg(1), &y)) return true;
  switch (static_cast<Maths>(c.info.data)) {
    case Maths::Pow: c.result.set_real(power(x, y)); break;
    case Maths::Mod: c.result.set_real(remainder(x, y)); break;
    default: c.result.set_real(angle_of(x, y)); break;
  }
  return true;
}

double natural(double x) { return is_infinite(x) ? x : round_wide(logarithm(wide(x))); }
bool fn_logarithm(Call& c) {
  double x;
  if (!number(c.arg(0), &x) || x <= 0) return true;
  if (c.count() == 2) {
    const double base = natural(x);
    if (base <= 0 || !number(c.arg(1), &x) || x <= 0) return true;
    c.result.set_real(natural(x) / base);
    return true;
  }
  if (is_infinite(x)) return c.result.set_real(x), true;
  const Wide l = logarithm(wide(x));
  switch (static_cast<Maths>(c.info.data)) {
    case Maths::Log10: c.result.set_real(round_wide(l / kLn10)); break;
    case Maths::Log2: c.result.set_real(round_wide(l / kLn2)); break;
    default: c.result.set_real(round_wide(l)); break;
  }
  return true;
}

bool fn_pi(Call& c) {
  c.result.set_real(kPi.hi);
  return true;
}

constexpr FunctionInfo entry(const char* name, int8_t arguments, bool (*call)(Call&), Maths what) { return {name, arguments, arguments, 0, Aggregate::None, call, static_cast<uint32_t>(what)}; }
constexpr FunctionInfo kMath[] = {
    entry("acos", 1, fn_one, Maths::Acos),
    entry("acosh", 1, fn_one, Maths::Acosh),
    entry("asin", 1, fn_one, Maths::Asin),
    entry("asinh", 1, fn_one, Maths::Asinh),
    entry("atan", 1, fn_one, Maths::Atan),
    entry("atan2", 2, fn_two, Maths::Atan2),
    entry("atanh", 1, fn_one, Maths::Atanh),
    entry("ceil", 1, fn_round_to_whole, Maths::Ceil),
    entry("ceiling", 1, fn_round_to_whole, Maths::Ceil),
    entry("cos", 1, fn_one, Maths::Cos),
    entry("cosh", 1, fn_one, Maths::Cosh),
    entry("degrees", 1, fn_one, Maths::Degrees),
    entry("exp", 1, fn_one, Maths::Exp),
    entry("floor", 1, fn_round_to_whole, Maths::Floor),
    entry("ln", 1, fn_logarithm, Maths::Ln),
    entry("log", 1, fn_logarithm, Maths::Log10),
    entry("log", 2, fn_logarithm, Maths::Log10),
    entry("log10", 1, fn_logarithm, Maths::Log10),
    entry("log2", 1, fn_logarithm, Maths::Log2),
    entry("mod", 2, fn_two, Maths::Mod),
    {"pi", 0, 0, 0, Aggregate::None, fn_pi, 0},
    entry("pow", 2, fn_two, Maths::Pow),
    entry("power", 2, fn_two, Maths::Pow),
    entry("radians", 1, fn_one, Maths::Radians),
    entry("sin", 1, fn_one, Maths::Sin),
    entry("sinh", 1, fn_one, Maths::Sinh),
    entry("sqrt", 1, fn_one, Maths::Sqrt),
    entry("tan", 1, fn_one, Maths::Tan),
    entry("tanh", 1, fn_one, Maths::Tanh),
    entry("trunc", 1, fn_round_to_whole, Maths::Trunc),
};

}  // namespace

ArrayView<const FunctionInfo> math_functions() { return ArrayView<const FunctionInfo>(kMath); }

}  // namespace database::sqlite
