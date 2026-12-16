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

#include "Document/Pdf/Reader/CharstringFont.hpp"
#include "Document/Pdf/Reader/FontNames.hpp"

namespace document::pdf {

namespace {

constexpr uint32_t kMaxSteps = 200000;   // operators of one glyph
constexpr uint32_t kMaxSubrDepth = 10;

uint32_t be(ConstByteView v, uint64_t at, uint32_t bytes) {
  uint32_t r = 0;
  for (uint32_t i = 0; i < bytes; ++i) r = r << 8 | (at + i < v.size() ? v[at + i] : 0);
  return r;
}

// A real number of a DICT: nibbles.
double dict_real(ConstByteView data, uint64_t* at) {
  char text[40];
  uint32_t n = 0;
  bool done = false;
  while (*at < data.size() && !done) {
    const uint8_t b = data[(*at)++];
    for (uint32_t half = 0; half < 2 && !done; ++half) {
      const uint32_t nibble = half == 0 ? b >> 4 : b & 15;
      if (nibble == 15) done = true;
      else if (n + 2 < sizeof text) {
        if (nibble < 10) text[n++] = static_cast<char>('0' + nibble);
        else if (nibble == 10) text[n++] = '.';
        else if (nibble == 11) text[n++] = 'E';
        else if (nibble == 12) text[n++] = 'E', text[n++] = '-';
        else if (nibble == 14) text[n++] = '-';
      }
    }
  }
  StringView rest(text, n);
  double v = 0;
  return xps::parse_number(&rest, &v) ? v : 0;
}

}  // namespace

ConstByteView CffFont::Index::operator[](uint32_t i) const {
  if (i >= count) return {};
  const uint32_t from = be(offsets, uint64_t{i} * offset_size, offset_size), to = be(offsets, (uint64_t{i} + 1) * offset_size, offset_size);
  ConstByteView v;
  if (from == 0 || to < from) return {};
  (void)data.try_subview(from, to - from, &v);
  return v;
}

bool CffFont::read_index(ConstByteView data, uint64_t* at, Index* out) {
  *out = Index();
  if (*at > data.size() || data.size() - *at < 2) return false;
  out->count = be(data, *at, 2);
  *at += 2;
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

bool CffFont::read_dict(ConstByteView dict, TopDict* top, Private* priv, uint32_t* subrs) {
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
    }
    n = 0;
  }
  return true;
}

bool CffFont::read_private(const TopDict& top, Private* out) const {
  ConstByteView dict;
  *out = Private();
  if (top.private_size == 0 || !data_.try_subview(top.private_offset, top.private_size, &dict)) return false;
  uint32_t subrs = 0;
  (void)read_dict(dict, nullptr, out, &subrs);
  if (subrs != 0) {
    uint64_t at = uint64_t{top.private_offset} + subrs;
    (void)read_index(data_, &at, &out->subrs);
  }
  return true;
}

bool CffFont::parse(ConstByteView data) {
  data_ = data;
  if (data.size() < 4 || data[0] != 1) return false;
  uint64_t at = data[2];
  Index names, tops;
  if (!read_index(data, &at, &names) || !read_index(data, &at, &tops) || !read_index(data, &at, &strings_) || !read_index(data, &at, &global_subrs_)) return false;
  TopDict top;
  (void)read_dict(tops[0], &top, nullptr, nullptr);
  if (top.charstrings == 0 || top.charstring_type != 2) return false;
  at = top.charstrings;
  if (!read_index(data, &at, &charstrings_) || charstrings_.count == 0) return false;
  cid_ = top.cid;
  for (uint32_t i = 0; i < 6; ++i) matrix_[i] = top.matrix[i];
  if (!read_charset(top.charset)) [[unlikely]] return false;
  if (!cid_) {
    (void)read_private(top, &dicts_[0].priv);
    for (uint32_t i = 0; i < 6; ++i) dicts_[0].matrix[i] = matrix_[i];
    return read_encoding(top.encoding);
  }
  Index fonts;
  at = top.fd_array;
  if (top.fd_array == 0 || !read_index(data, &at, &fonts) || fonts.count == 0) return false;
  dict_count_ = fonts.count < kMaxFontDicts ? fonts.count : kMaxFontDicts;
  for (uint32_t i = 0; i < dict_count_; ++i) {
    TopDict sub;
    (void)read_dict(fonts[i], &sub, nullptr, nullptr);
    (void)read_private(sub, &dicts_[i].priv);
    // The two matrices are multiplied; usually only one of them is there.
    const double* a = sub.matrix;
    const double* b = matrix_;
    double* m = dicts_[i].matrix;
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
  }
  if (top.fd_select != 0 && top.fd_select < data.size()) fd_select_ = data.dropped(top.fd_select);
  return true;
}

bool CffFont::read_charset(uint32_t offset) {
  const uint32_t count = charstrings_.count;
  if (!charset_.reserve(count) || !charset_.push_back(0)) [[unlikely]] return false;
  if (offset <= 2 && !cid_) {
    const ArrayView<const uint16_t> expert(font_names::kCffExpertCharset), subset(font_names::kCffExpertSubsetCharset);
    for (uint32_t g = 1; g < count; ++g) {
      const uint16_t sid = offset == 0 ? static_cast<uint16_t>(g <= 228 ? g : 0) : offset == 1 ? (g < expert.size() ? expert[g] : 0) : (g < subset.size() ? subset[g] : 0);
      if (!charset_.push_back(sid)) [[unlikely]] return false;
    }
    return true;
  }
  if (offset <= 2 || offset >= data_.size()) {   // a CID font without one: glyphs are CIDs
    for (uint32_t g = 1; g < count; ++g)
      if (!charset_.push_back(static_cast<uint16_t>(g))) [[unlikely]] return false;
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
  return charset_.resize(count);
}

bool CffFont::read_encoding(uint32_t offset) {
  if (offset <= 1) {
    for (uint32_t code = 0; code < 256; ++code) {
      if (offset == 1) {
        const uint16_t sid = font_names::kCffExpertEncoding[code];
        for (uint32_t g = 1; sid && g < charset_.count(); ++g)
          if (charset_[g] == sid) encoding_[code] = static_cast<uint16_t>(g);
      } else if (const char* name = font_names::kStandard[code]) {
        const uint32_t g = glyph_named(name);
        encoding_[code] = g == kNoGlyph ? 0 : static_cast<uint16_t>(g);
      }
    }
    return true;
  }
  uint64_t at = offset;
  const uint32_t format = be(data_, at++, 1), count = be(data_, at++, 1);
  uint32_t glyph = 1;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t first = be(data_, at++, 1), left = (format & 0x7F) == 1 ? be(data_, at++, 1) : 0;
    for (uint32_t k = 0; k <= left && first + k < 256; ++k, ++glyph)
      if (glyph < charstrings_.count) encoding_[first + k] = static_cast<uint16_t>(glyph);
  }
  if (format & 0x80) {
    const uint32_t extra = be(data_, at++, 1);
    for (uint32_t i = 0; i < extra; ++i, at += 3) {
      const uint32_t code = be(data_, at, 1), sid = be(data_, at + 1, 2);
      for (uint32_t g = 1; g < charset_.count(); ++g)
        if (charset_[g] == sid) encoding_[code] = static_cast<uint16_t>(g);
    }
  }
  return true;
}

StringView CffFont::string(uint32_t sid) const {
  return sid < 391 ? StringView(font_names::kCffStrings[sid]) : StringView(strings_[sid - 391]);
}

uint32_t CffFont::glyph_named(StringView name) const {
  if (cid_) return kNoGlyph;
  for (uint32_t g = 0; g < charset_.count(); ++g)
    if (string(charset_[g]).equals(name)) return g;
  return kNoGlyph;
}
uint32_t CffFont::glyph_for_cid(uint32_t cid) const {
  if (!cid_) return cid < charstrings_.count ? cid : kNoGlyph;
  if (cid < charset_.count() && charset_[cid] == cid) return cid;
  for (uint32_t g = 0; g < charset_.count(); ++g)
    if (charset_[g] == cid) return g;
  return kNoGlyph;
}
uint32_t CffFont::glyph_encoded(uint8_t code) const { return encoding_[code] ? encoding_[code] : kNoGlyph; }
StringView CffFont::name_encoded(uint8_t code) const { return encoding_[code] && encoding_[code] < charset_.count() && !cid_ ? string(charset_[encoding_[code]]) : StringView(); }

uint32_t CffFont::font_dict_of(uint32_t glyph) const {
  if (!cid_ || fd_select_.empty()) return 0;
  uint32_t dict = 0;
  if (fd_select_[0] == 0) {
    dict = be(fd_select_, 1 + uint64_t{glyph}, 1);
  } else if (fd_select_[0] == 3) {
    uint32_t low = 0, high = be(fd_select_, 1, 2);   // the last range that starts at or before the glyph
    while (low < high) {
      const uint32_t middle = low + (high - low) / 2;
      if (be(fd_select_, 3 + uint64_t{middle} * 3, 2) <= glyph) low = middle + 1;
      else high = middle;
    }
    if (low != 0) dict = be(fd_select_, 3 + uint64_t{low - 1} * 3 + 2, 1);
  }
  return dict < dict_count_ ? dict : 0;
}

struct CffFont::Run {
  xps::PathData* path;
  const Private* priv;
  double matrix[6];
  double x = 0, y = 0;
  double stack[48] = {};
  uint32_t count = 0;
  double transient[32] = {};
  uint32_t hints = 0, steps = 0;
  double width = 0;
  bool has_width = false, open = false, ended = false;
  double seac[4] = {};
  bool accent = false;

  xps::Point at(double px, double py) const { return {matrix[0] * px + matrix[2] * py + matrix[4], matrix[1] * px + matrix[3] * py + matrix[5]}; }
  bool close() {
    const bool was = open;
    open = false;
    return !was || path->close();
  }
  bool move(double dx, double dy) {
    x += dx;
    y += dy;
    if (!close()) [[unlikely]] return false;
    open = true;
    return path->move_to(at(x, y));
  }
  bool line(double dx, double dy) {
    if (!open && !move(0, 0)) [[unlikely]] return false;
    x += dx;
    y += dy;
    return path->line_to(at(x, y));
  }
  bool curve(double ax, double ay, double bx, double by, double cx, double cy) {
    if (!open && !move(0, 0)) [[unlikely]] return false;
    const double x1 = x + ax, y1 = y + ay, x2 = x1 + bx, y2 = y1 + by;
    x = x2 + cx;
    y = y2 + cy;
    return path->cubic_to(at(x1, y1), at(x2, y2), at(x, y));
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

bool CffFont::run(ConstByteView p, Run* r, uint32_t depth) const {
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
      if (r->count >= 48) return false;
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
        const int64_t which = static_cast<int64_t>(s[--n]) + bias;
        if (which < 0 || which >= subrs.count || !run(subrs[static_cast<uint32_t>(which)], r, depth + 1)) return false;
        clears = false;
        break;
      }
      case 11: return true;
      case 14:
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
              if (n < 48) s[n++] = v;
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
              case 26: { const double x = pop(); push(x > 0 ? xps::xps_sqrt(x) : 0); break; }
              case 27: { const double x = pop(); push(x); push(x); break; }
              case 28: { const double y = pop(), x = pop(); push(y); push(x); break; }
              case 29: {
                const double i = pop();
                const uint32_t k = i > 0 && i < 48 ? static_cast<uint32_t>(i) : 0;
                push(k < n ? s[n - 1 - k] : 0);
                break;
              }
              case 30: {
                const double j = pop(), c = pop();
                if (!(c >= 1 && c <= n) || !(j > -1000 && j < 1000)) break;
                const int32_t size = static_cast<int32_t>(c), by = ((static_cast<int32_t>(j) % size) + size) % size;
                double turned[48];
                for (int32_t i = 0; i < size; ++i) turned[(i + by) % size] = s[n - static_cast<uint32_t>(size) + static_cast<uint32_t>(i)];
                for (int32_t i = 0; i < size; ++i) s[n - static_cast<uint32_t>(size) + static_cast<uint32_t>(i)] = turned[i];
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

bool CffFont::run_glyph(uint32_t glyph, xps::PathData* path, double* width, double x, double y, uint32_t depth) const {
  if (glyph >= charstrings_.count) return false;
  const FontDict& dict = dicts_[font_dict_of(glyph)];
  Run r;
  r.path = path;
  r.priv = &dict.priv;
  r.width = dict.priv.default_width;
  for (uint32_t i = 0; i < 6; ++i) r.matrix[i] = dict.matrix[i];
  r.x = x;
  r.y = y;
  const bool ok = run(charstrings_[glyph], &r, 0) && r.close();
  if (width) *width = r.width * dict.matrix[0];
  if (!ok || !r.accent || depth != 0) return ok;
  // An accented letter out of two others, by their codes in the standard encoding.
  const auto part = [&](double code) {
    const char* name = code >= 0 && code < 256 ? font_names::kStandard[static_cast<uint32_t>(code)] : nullptr;
    return name ? glyph_named(name) : kNoGlyph;
  };
  const uint32_t base = part(r.seac[2]), accent = part(r.seac[3]);
  return (base == kNoGlyph || run_glyph(base, path, nullptr, 0, 0, 1)) && (accent == kNoGlyph || run_glyph(accent, path, nullptr, r.seac[0], r.seac[1], 1));
}

bool CffFont::outline(uint32_t glyph, xps::PathData* out) const {
  out->clear();
  out->nonzero = true;
  return run_glyph(glyph, out, nullptr, 0, 0, 0);
}
double CffFont::advance(uint32_t glyph) const {
  xps::PathData path(allocator_);
  double width = -1;
  return run_glyph(glyph, &path, &width, 0, 0, 1) ? width : -1;
}

}  // namespace document::pdf
