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
#include "Font/CffOutlines.hpp"
#include <initializer_list>

namespace font {

namespace {

// Newton's method from above: every step is smaller until it is there. (There is no math library in the kernel.)
double square_root(double x) {
  double at = x > 1 ? x : 1;
  for (double next = 0.5 * (at + x / at); next < at; next = 0.5 * (at + x / at)) at = next;
  return at;
}

constexpr uint32_t kMaxSteps = 200000;   // operators of one glyph
constexpr uint32_t kMaxSubrDepth = 10;
constexpr uint32_t kMaxStack = 513;      // (version 1 allows 48)
constexpr uint32_t kMaxFontDicts = 256, kMaxFontDicts2 = 65535;

uint32_t be(ConstByteView v, uint64_t at, uint32_t bytes) {
  uint32_t r = 0;
  for (uint32_t i = 0; i < bytes; ++i) r = r << 8 | (at + i < v.size() ? v[at + i] : 0);
  return r;
}

// A real number of a DICT: nibbles.
double dict_real(ConstByteView data, uint64_t* at) {
  double value = 0, place = 1;
  int32_t exponent = 0;
  bool negative = false, fraction = false, in_exponent = false, exponent_negative = false;
  while (*at < data.size()) {
    const uint8_t b = data[(*at)++];
    for (const uint32_t nibble : {uint32_t{b} >> 4, uint32_t{b} & 15}) {
      if (nibble == 15) {
        const int32_t steps = exponent < 60 ? exponent : 60;
        for (int32_t i = 0; i < steps; ++i) value = exponent_negative ? value / 10 : value * 10;
        return negative ? -value : value;
      }
      if (nibble < 10) {
        if (in_exponent) {
          exponent = exponent < 1000 ? exponent * 10 + static_cast<int32_t>(nibble) : exponent;
        } else if (fraction) {
          place /= 10;
          value += nibble * place;
        } else if (value < 1e30) {
          value = value * 10 + nibble;
        }
      }
      fraction = fraction || nibble == 10;
      in_exponent = in_exponent || nibble == 11 || nibble == 12;
      exponent_negative = exponent_negative || nibble == 12;
      negative = negative || nibble == 14;
    }
  }
  return 0;   // (cut off)
}

}  // namespace

ConstByteView CffOutlines::Index::operator[](uint32_t i) const {
  if (i >= count) return {};
  const uint32_t from = be(offsets, uint64_t{i} * offset_size, offset_size), to = be(offsets, (uint64_t{i} + 1) * offset_size, offset_size);
  ConstByteView v;
  if (from == 0 || to < from) return {};
  (void)data.try_subview(from, to - from, &v);
  return v;
}

bool CffOutlines::read_index(ConstByteView data, uint64_t* at, Index* out) const {
  const uint32_t width = version2_ ? 4 : 2;
  *out = Index();
  if (*at > data.size() || data.size() - *at < width) return false;
  out->count = be(data, *at, width);
  *at += width;
  if (out->count == 0) return true;
  if (*at >= data.size()) return false;
  out->offset_size = data[(*at)++];
  if (out->offset_size < 1 || out->offset_size > 4) return false;
  const uint64_t table = (uint64_t{out->count} + 1) * out->offset_size;
  if (!data.try_subview(*at, table, &out->offsets)) return false;
  *at += table - 1;
  out->data = data.dropped(*at);
  *at += be(out->offsets, uint64_t{out->count} * out->offset_size, out->offset_size);
  return true;
}

void CffOutlines::read_dict(ConstByteView dict, TopDict* top, Private* priv, uint32_t* subrs) {
  double stack[48];
  uint32_t n = 0;
  uint64_t at = 0;
  while (at < dict.size()) {
    const uint8_t b = dict[at++];
    if (b >= 28) {
      double v = 0;
      if (b == 28) {
        v = static_cast<int16_t>(be(dict, at, 2));
        at += 2;
      } else if (b == 29) {
        v = static_cast<int32_t>(be(dict, at, 4));
        at += 4;
      } else if (b == 30) {
        v = dict_real(dict, &at);
      } else if (b >= 32 && b <= 246) {
        v = b - 139;
      } else if (b >= 247 && b <= 250) {
        v = (b - 247) * 256 + static_cast<int32_t>(be(dict, at++, 1)) + 108;
      } else if (b >= 251 && b <= 254) {
        v = -(b - 251) * 256 - static_cast<int32_t>(be(dict, at++, 1)) - 108;
      }
      if (n < 48) stack[n++] = v;
      continue;
    }
    const uint32_t op = b == 12 ? 1200 + be(dict, at++, 1) : b;
    const double last = n ? stack[n - 1] : 0;
    const uint32_t offset = last > 0 && last < 4.0e9 ? static_cast<uint32_t>(last) : 0;
    if (top) {
      switch (op) {
        case 15: top->charset = offset; break;
        case 16: top->encoding = offset; break;
        case 17: top->charstrings = offset; break;
        case 18:
          top->private_offset = offset;
          top->private_size = n >= 2 && stack[n - 2] > 0 && stack[n - 2] < 4.0e9 ? static_cast<uint32_t>(stack[n - 2]) : 0;
          break;
        case 24: top->variations = offset; break;
        case 1206: top->charstring_type = static_cast<int32_t>(offset); break;
        case 1207:
          if (n >= 6) {
            for (uint32_t i = 0; i < 6; ++i) top->matrix[i] = stack[n - 6 + i];
            top->has_matrix = true;
          }
          break;
        case 1230: top->cid = true; break;
        case 1236: top->fd_array = offset; break;
        case 1237: top->fd_select = offset; break;
        default: break;
      }
    }
    if (priv) {
      if (op == 19) *subrs = offset;
      if (op == 20) priv->default_width = last;
      if (op == 21) priv->nominal_width = last;
      if (op == 22) priv->variation = offset;
    }
    n = 0;
  }
}

bool CffOutlines::read_private(const TopDict& top, Private* out) const {
  ConstByteView dict;
  *out = Private();
  if (top.private_size == 0 || !data_.try_subview(top.private_offset, top.private_size, &dict)) return false;
  uint32_t subrs = 0;
  read_dict(dict, nullptr, out, &subrs);
  if (subrs != 0) {
    uint64_t at = uint64_t{top.private_offset} + subrs;
    (void)read_index(data_, &at, &out->subrs);
  }
  return true;
}

bool CffOutlines::parse(ConstByteView data, uint32_t units_per_em) {
  data_ = data;
  charset_.clear();
  dicts_.clear();
  strings_ = Index();
  fd_select_ = ConstByteView();
  variations_ = ItemVariationStore();
  if (data.size() < 5 || (data[0] != 1 && data[0] != 2) || units_per_em == 0) return false;
  version2_ = data[0] == 2;
  uint64_t at = data[2];
  TopDict top;
  if (version2_) {
    ConstByteView dict;
    if (!data.try_subview(at, be(data, 3, 2), &dict)) return false;
    read_dict(dict, &top, nullptr, nullptr);
    at += dict.size();
  } else {
    Index names, tops;
    if (!read_index(data, &at, &names) || !read_index(data, &at, &tops) || !read_index(data, &at, &strings_)) return false;
    read_dict(tops[0], &top, nullptr, nullptr);
  }
  if (!read_index(data, &at, &global_subrs_) || top.charstrings == 0 || top.charstring_type != 2) return false;
  at = top.charstrings;
  if (!read_index(data, &at, &charstrings_) || charstrings_.count == 0 || charstrings_.count > 0xFFFF) return false;
  cid_ = top.cid && !version2_;
  charset_offset_ = top.charset;
  encoding_offset_ = top.encoding;
  if (!version2_ && !read_charset(top.charset)) [[unlikely]] return false;
  if (!top.has_matrix) top.matrix[0] = top.matrix[3] = 1.0 / units_per_em;
  if (!cid_ && !version2_) {
    FontDict dict;
    (void)read_private(top, &dict.priv);
    for (uint32_t i = 0; i < 6; ++i) dict.matrix[i] = top.matrix[i];
    return dicts_.push_back(dict);
  }
  Index fonts;
  at = top.fd_array;
  if (top.fd_array == 0 || !read_index(data, &at, &fonts) || fonts.count == 0) return false;
  const uint32_t most = version2_ ? kMaxFontDicts2 : kMaxFontDicts;
  for (uint32_t i = 0; i < fonts.count && i < most; ++i) {
    TopDict sub;
    FontDict dict;
    read_dict(fonts[i], &sub, nullptr, nullptr);
    (void)read_private(sub, &dict.priv);
    // The two matrices are multiplied; usually only one of them is there.
    const double* a = sub.matrix;
    const double* b = top.matrix;
    double* m = dict.matrix;
    if (!sub.has_matrix || !top.has_matrix) {
      for (uint32_t k = 0; k < 6; ++k) m[k] = sub.has_matrix ? a[k] : b[k];
    } else {
      m[0] = a[0] * b[0] + a[1] * b[2];
      m[1] = a[0] * b[1] + a[1] * b[3];
      m[2] = a[2] * b[0] + a[3] * b[2];
      m[3] = a[2] * b[1] + a[3] * b[3];
      m[4] = a[4] * b[0] + a[5] * b[2] + b[4];
      m[5] = a[4] * b[1] + a[5] * b[3] + b[5];
    }
    if (!dicts_.push_back(dict)) [[unlikely]] return false;
  }
  if (top.fd_select != 0 && top.fd_select < data.size()) fd_select_ = data.dropped(top.fd_select);
  if (version2_ && top.variations != 0 && top.variations < data.size() && data.size() - top.variations > 2) variations_ = ItemVariationStore(data.dropped(uint64_t{top.variations} + 2));   // (its length first)
  return true;
}

bool CffOutlines::read_charset(uint32_t offset) {
  const uint32_t count = charstrings_.count;
  if (!charset_.reserve(count) || !charset_.push_back(0)) [[unlikely]] return false;
  if (offset <= 2 || offset >= data_.size()) {
    // A font of CIDs without one: glyphs are CIDs. The first of the standard's charsets is the same up to its end; the other two the caller sets.
    for (uint32_t g = 1; g < count; ++g)
      if (!charset_.push_back(static_cast<uint16_t>(cid_ || g <= 228 ? g : 0))) [[unlikely]] return false;
    return true;
  }
  uint64_t at = offset;
  const uint32_t format = be(data_, at++, 1);
  while (charset_.count() < count && at < data_.size()) {
    uint32_t first = be(data_, at, 2), left = 0;
    at += 2;
    if (format == 1) left = be(data_, at++, 1);
    if (format == 2) left = be(data_, at, 2), at += 2;
    for (uint32_t i = 0; i <= left && charset_.count() < count; ++i)
      if (!charset_.push_back(static_cast<uint16_t>(first + i))) [[unlikely]] return false;
  }
  const uint64_t had = charset_.count();
  if (!charset_.resize(count)) [[unlikely]] return false;
  for (uint64_t g = had; g < count; ++g) charset_[g] = 0;
  return true;
}

uint32_t CffOutlines::font_dict_of(uint32_t glyph) const {
  if (fd_select_.empty()) return 0;
  uint32_t dict = 0;
  if (fd_select_[0] == 0) {
    dict = be(fd_select_, 1 + uint64_t{glyph}, 1);
  } else if (fd_select_[0] == 3 || fd_select_[0] == 4) {
    const uint32_t wide = fd_select_[0] == 4 ? 2 : 1, entry = wide * 3;   // (format 4 has everything twice as wide)
    uint32_t low = 0, high = be(fd_select_, 1, wide * 2);   // the last range that starts at or before the glyph
    while (low < high) {
      const uint32_t middle = low + (high - low) / 2;
      if (be(fd_select_, 1 + wide * 2 + uint64_t{middle} * entry, wide * 2) <= glyph) low = middle + 1;
      else high = middle;
    }
    if (low != 0) dict = be(fd_select_, 1 + wide * 2 + uint64_t{low - 1} * entry + wide * 2, wide);
  }
  return dict < dicts_.count() ? dict : 0;
}

struct CffOutlines::Run {
  ICurveSink* path;   // (null: only the width is asked for)
  const Private* priv;
  double matrix[6];
  double x = 0, y = 0;
  double stack[kMaxStack] = {};
  uint32_t count = 0;
  double transient[32] = {};
  uint32_t hints = 0, steps = 0;
  double width = 0;
  uint32_t variation = 0;
  bool has_width = false, open = false, ended = false;
  double seac[4] = {};
  bool accent = false;

  double across(double px, double py) const { return matrix[0] * px + matrix[2] * py + matrix[4]; }
  double up(double px, double py) const { return matrix[1] * px + matrix[3] * py + matrix[5]; }
  bool close() {
    const bool was = open;
    open = false;
    return !was || !path || path->close();
  }
  bool move(double dx, double dy) {
    x += dx;
    y += dy;
    if (!close()) [[unlikely]] return false;
    open = true;
    return !path || path->move_to(across(x, y), up(x, y));
  }
  bool line(double dx, double dy) {
    if (!open && !move(0, 0)) [[unlikely]] return false;
    x += dx;
    y += dy;
    return !path || path->line_to(across(x, y), up(x, y));
  }
  bool curve(double ax, double ay, double bx, double by, double cx, double cy) {
    if (!open && !move(0, 0)) [[unlikely]] return false;
    const double x1 = x + ax, y1 = y + ay, x2 = x1 + bx, y2 = y1 + by;
    x = x2 + cx;
    y = y2 + cy;
    return !path || path->cubic_to(across(x1, y1), up(x1, y1), across(x2, y2), up(x2, y2), across(x, y), up(x, y));
  }
  // An operator that clears the stack: an argument more than it takes is the width, if it is the first.
  void take_width(bool extra) {
    if (has_width) return;
    has_width = true;
    if (!extra || count == 0) return;
    width = priv->nominal_width + stack[0];
    for (uint32_t i = 1; i < count; ++i) stack[i - 1] = stack[i];
    --count;
  }
};

bool CffOutlines::run(ConstByteView p, Run* r, uint32_t depth) const {
  if (depth > kMaxSubrDepth) return false;
  double* s = r->stack;
  uint64_t at = 0;
  while (at < p.size() && !r->ended) {
    const uint8_t b = p[at++];
    if (++r->steps > kMaxSteps) return false;
    if (b >= 32 || b == 28) {
      double v;
      if (b == 28) v = static_cast<int16_t>(be(p, at, 2)), at += 2;
      else if (b <= 246) v = b - 139;
      else if (b <= 250) v = (b - 247) * 256 + static_cast<int32_t>(be(p, at++, 1)) + 108;
      else if (b <= 254) v = -(b - 251) * 256 - static_cast<int32_t>(be(p, at++, 1)) - 108;
      else v = static_cast<int32_t>(be(p, at, 4)) / 65536.0, at += 4;
      if (r->count >= kMaxStack) return false;
      s[r->count++] = v;
      continue;
    }
    uint32_t& n = r->count;
    bool ok = true, clears = true;
    switch (b) {
      case 1: case 3: case 18: case 23:   // hstem, vstem, hstemhm, vstemhm
        r->take_width(n % 2 != 0);
        r->hints += n / 2;
        break;
      case 19: case 20:   // hintmask, cntrmask: vertical stems may come right before
        r->take_width(n % 2 != 0);
        r->hints += n / 2;
        at += (r->hints + 7) / 8;
        break;
      case 21:
        r->take_width(n > 2);
        ok = n >= 2 && r->move(s[n - 2], s[n - 1]);
        break;
      case 22:
        r->take_width(n > 1);
        ok = n >= 1 && r->move(s[n - 1], 0);
        break;
      case 4:
        r->take_width(n > 1);
        ok = n >= 1 && r->move(0, s[n - 1]);
        break;
      case 5:
        for (uint32_t i = 0; i + 1 < n && ok; i += 2) ok = r->line(s[i], s[i + 1]);
        break;
      case 6: case 7:
        for (uint32_t i = 0; i < n && ok; ++i) ok = (b == 6) == (i % 2 == 0) ? r->line(s[i], 0) : r->line(0, s[i]);
        break;
      case 8:
        for (uint32_t i = 0; i + 5 < n && ok; i += 6) ok = r->curve(s[i], s[i + 1], s[i + 2], s[i + 3], s[i + 4], s[i + 5]);
        break;
      case 24: {
        uint32_t i = 0;
        for (; i + 7 < n && ok; i += 6) ok = r->curve(s[i], s[i + 1], s[i + 2], s[i + 3], s[i + 4], s[i + 5]);
        if (ok && i + 1 < n) ok = r->line(s[i], s[i + 1]);
        break;
      }
      case 25: {
        uint32_t i = 0;
        for (; i + 7 < n && ok; i += 2) ok = r->line(s[i], s[i + 1]);
        if (ok && i + 5 < n) ok = r->curve(s[i], s[i + 1], s[i + 2], s[i + 3], s[i + 4], s[i + 5]);
        break;
      }
      case 26: case 27: {   // vvcurveto, hhcurveto
        uint32_t i = n % 4 != 0;
        double side = i ? s[0] : 0;
        for (; i + 3 < n && ok; i += 4) {
          ok = b == 26 ? r->curve(side, s[i], s[i + 1], s[i + 2], 0, s[i + 3]) : r->curve(s[i], side, s[i + 1], s[i + 2], s[i + 3], 0);
          side = 0;
        }
        break;
      }
      case 30: case 31: {   // vhcurveto, hvcurveto
        bool across = b == 31;
        for (uint32_t i = 0; i + 3 < n && ok; i += 4) {
          const double last = n - i == 5 ? s[i + 4] : 0;
          ok = across ? r->curve(s[i], 0, s[i + 1], s[i + 2], last, s[i + 3]) : r->curve(0, s[i], s[i + 1], s[i + 2], s[i + 3], last);
          across = !across;
        }
        break;
      }
      case 10: case 29: {
        if (n == 0) return false;
        const Index& subrs = b == 10 ? r->priv->subrs : global_subrs_;
        const int32_t bias = subrs.count < 1240 ? 107 : subrs.count < 33900 ? 1131 : 32768;
        const double which = s[--n] + bias;
        if (!(which >= 0 && which < subrs.count) || !run(subrs[static_cast<uint32_t>(which)], r, depth + 1)) return false;
        clears = false;
        break;
      }
      case 11: return true;
      case 15:   // vsindex
        if (!version2_ || n == 0 || s[n - 1] < 0 || s[n - 1] > 0xFFFF) return false;
        r->variation = static_cast<uint32_t>(s[n - 1]);
        break;
      case 16: {   // blend: values, then for each of them what each region of the design space adds to it
        if (!version2_ || n == 0 || s[n - 1] < 0 || s[n - 1] > kMaxStack) return false;
        const uint32_t values = static_cast<uint32_t>(s[--n]), regions = variations_.region_count(r->variation), all = values * (regions + 1);
        if (all > n) return false;
        n -= all - values;
        const uint32_t first = n - values;
        for (uint32_t region = 0; region < regions && !place_.empty(); ++region) {
          const double scalar = static_cast<double>(variations_.scalar(r->variation, region, place_));
          for (uint32_t i = 0; i < values; ++i) s[first + i] += scalar * s[n + i * regions + region];
        }
        clears = false;
        break;
      }
      case 14:
        if (version2_) break;
        r->take_width(n == 1 || n == 5);
        if (n >= 4) {
          r->accent = true;
          for (uint32_t i = 0; i < 4; ++i) r->seac[i] = s[n - 4 + i];
        }
        r->ended = true;
        ok = r->close();
        break;
      case 12: {
        const uint32_t op = be(p, at++, 1);
        const auto f = [&](uint32_t i) { return i < n ? s[i] : 0; };
        switch (op) {
          case 34:   // hflex
            ok = r->curve(f(0), 0, f(1), f(2), f(3), 0) && r->curve(f(4), 0, f(5), -f(2), f(6), 0);
            break;
          case 35:   // flex
            ok = r->curve(f(0), f(1), f(2), f(3), f(4), f(5)) && r->curve(f(6), f(7), f(8), f(9), f(10), f(11));
            break;
          case 36:   // hflex1
            ok = r->curve(f(0), f(1), f(2), f(3), f(4), 0) && r->curve(f(5), 0, f(6), f(7), f(8), -(f(1) + f(3) + f(7)));
            break;
          case 37: {   // flex1
            const double dx = f(0) + f(2) + f(4) + f(6) + f(8), dy = f(1) + f(3) + f(5) + f(7) + f(9);
            const bool across = (dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy);
            ok = r->curve(f(0), f(1), f(2), f(3), f(4), f(5)) && r->curve(f(6), f(7), f(8), f(9), across ? f(10) : -dx, across ? -dy : f(10));
            break;
          }
          default: {   // arithmetic
            clears = false;
            const auto pop = [&]() { return n ? s[--n] : 0.0; };
            const auto push = [&](double v) {
              if (n < kMaxStack) s[n++] = v;
            };
            switch (op) {
              case 3: { const double y = pop(), x = pop(); push(x != 0 && y != 0); break; }
              case 4: { const double y = pop(), x = pop(); push(x != 0 || y != 0); break; }
              case 5: push(pop() == 0); break;
              case 9: { const double x = pop(); push(x < 0 ? -x : x); break; }
              case 10: { const double y = pop(), x = pop(); push(x + y); break; }
              case 11: { const double y = pop(), x = pop(); push(x - y); break; }
              case 12: { const double y = pop(), x = pop(); push(y != 0 ? x / y : 0); break; }
              case 14: push(-pop()); break;
              case 15: { const double y = pop(), x = pop(); push(x == y); break; }
              case 18: pop(); break;
              case 20: { const double i = pop(), v = pop(); if (i >= 0 && i < 32) r->transient[static_cast<uint32_t>(i)] = v; break; }
              case 21: { const double i = pop(); push(i >= 0 && i < 32 ? r->transient[static_cast<uint32_t>(i)] : 0); break; }
              case 22: { const double v2 = pop(), v1 = pop(), s2 = pop(), s1 = pop(); push(v1 <= v2 ? s1 : s2); break; }
              case 23: push(0.5); break;   // random: a page must look the same every time
              case 24: { const double y = pop(), x = pop(); push(x * y); break; }
              case 26: { const double x = pop(); push(x > 0 ? square_root(x) : 0); break; }
              case 27: { const double x = pop(); push(x); push(x); break; }
              case 28: { const double y = pop(), x = pop(); push(y); push(x); break; }
              case 29: {
                const double i = pop();
                const uint32_t k = i > 0 && i < kMaxStack ? static_cast<uint32_t>(i) : 0;
                push(k < n ? s[n - 1 - k] : 0);
                break;
              }
              case 30: {
                const double j = pop(), c = pop();
                if (!(c >= 1 && c <= n) || !(j > -1000 && j < 1000)) break;
                const int32_t size = static_cast<int32_t>(c), by = ((static_cast<int32_t>(j) % size) + size) % size;
                // (turning a row: each part back to front, then all of it)
                const auto reverse = [&](uint32_t from, uint32_t to) {
                  for (; from + 1 < to; ++from, --to) {
                    const double swapped = s[from];
                    s[from] = s[to - 1];
                    s[to - 1] = swapped;
                  }
                };
                const uint32_t base = n - static_cast<uint32_t>(size), cut = n - static_cast<uint32_t>(by);
                reverse(base, cut);
                reverse(cut, n);
                reverse(base, n);
                break;
              }
              default: clears = true; break;   // (dotsection and what does not exist)
            }
          }
        }
        break;
      }
      default: break;   // reserved
    }
    if (!ok) return false;
    if (clears) n = 0;
  }
  return true;
}

bool CffOutlines::run_glyph(uint32_t glyph, ICurveSink* sink, double* width, double x, double y, uint32_t depth) const {
  if (glyph >= charstrings_.count) return false;
  const FontDict& dict = dicts_[font_dict_of(glyph)];
  Run r;
  r.path = sink;
  r.priv = &dict.priv;
  r.width = dict.priv.default_width;
  r.has_width = version2_;   // (there are none to take)
  r.variation = dict.priv.variation;
  for (uint32_t i = 0; i < 6; ++i) r.matrix[i] = dict.matrix[i];
  r.x = x;
  r.y = y;
  const bool ok = run(charstrings_[glyph], &r, 0) && r.close();
  if (width) *width = r.width * dict.matrix[0];
  if (!ok || !r.accent || depth != 0) return ok;
  // An accented letter out of two others, by their codes in the standard encoding.
  const uint32_t base = standard_glyph(r.seac[2]), accent = standard_glyph(r.seac[3]);
  return (base == kNoGlyph || run_glyph(base, sink, nullptr, 0, 0, 1)) && (accent == kNoGlyph || run_glyph(accent, sink, nullptr, r.seac[0], r.seac[1], 1));
}

// The glyph of a code of the standard encoding, whose names are the first strings of the standard, in the order of their codes.
uint32_t CffOutlines::standard_glyph(double code) const {
  struct Codes {
    uint8_t first, last, string;
  };
  static constexpr Codes kCodes[] = {{32, 126, 1}, {161, 175, 96}, {177, 180, 111}, {182, 189, 115}, {191, 191, 123}, {193, 200, 124}, {202, 203, 132}, {205, 208, 134},
                                     {225, 225, 138}, {227, 227, 139}, {232, 235, 140}, {241, 241, 144}, {245, 245, 145}, {248, 251, 146}};
  for (const Codes& c : kCodes) {
    if (!(code >= c.first && code <= c.last)) continue;
    const uint32_t string = static_cast<uint32_t>(code) - c.first + c.string;
    for (uint32_t g = 0; !cid_ && g < charset_.count(); ++g)
      if (charset_[g] == string) return g;
  }
  return kNoGlyph;
}

bool CffOutlines::outline(uint32_t glyph, ICurveSink& sink) const { return run_glyph(glyph, &sink, nullptr, 0, 0, 0); }
double CffOutlines::advance(uint32_t glyph) const {
  double width = -1;
  return run_glyph(glyph, nullptr, &width, 0, 0, 1) ? width : -1;
}

}  // namespace font
