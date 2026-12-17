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

constexpr uint32_t kMaxSteps = 200000, kMaxDepth = 10, kMaxGlyphs = 1u << 16;

uint64_t name_hash(ConstByteView name) {
  uint64_t h = 0xCBF29CE484222325ull;
  for (const uint8_t b : name) h = (h ^ b) * 0x100000001B3ull;
  return h;
}

// The cipher of Type 1 fonts (chapter 7); the first `skip` bytes are noise.
[[nodiscard]] bool decrypt(ConstByteView in, uint16_t key, uint64_t skip, ByteBuffer* out) {
  uint64_t i = 0;
  for (const uint8_t c : in) {
    const uint8_t plain = static_cast<uint8_t>(c ^ key >> 8);
    key = static_cast<uint16_t>((uint32_t{c} + key) * 52845u + 22719u);
    if (i++ >= skip && !out->put8(plain)) [[unlikely]] return false;
  }
  return true;
}

uint64_t find(ConstByteView data, StringView word, uint64_t from = 0) {
  return from > data.size() ? StringView::npos : StringView(data).find(word, from);
}

void skip_space(ConstByteView d, uint64_t* at) {
  while (*at < d.size() && is_space(d[*at])) ++*at;
}
ConstByteView token(ConstByteView d, uint64_t* at) {
  skip_space(d, at);
  const uint64_t from = *at;
  if (*at < d.size()) ++*at;
  while (*at < d.size() && is_regular(d[*at])) ++*at;
  return d.subview(from, *at - from);
}
bool whole(ConstByteView t, int64_t* out) {
  StringView s(t);
  const bool negative = s.starts_with('-');
  uint64_t v = 0;
  if (!(negative ? s.without_prefix(1) : s).parse_uint(&v) || v > INT32_MAX) return false;
  *out = negative ? -static_cast<int64_t>(v) : static_cast<int64_t>(v);
  return true;
}

}  // namespace

// Where the encrypted part is: after "eexec", as bytes or as hexadecimal digits, with or without the segment headers of a .pfb.
bool Type1Font::split(ConstByteView data) {
  ByteBuffer joined(allocator_);
  if (data.size() > 6 && data[0] == 0x80) {
    uint64_t at = 0;
    while (data.size() - at >= 6 && data[at] == 0x80 && (data[at + 1] == 1 || data[at + 1] == 2)) {
      const uint64_t length = data[at + 2] | uint64_t{data[at + 3]} << 8 | uint64_t{data[at + 4]} << 16 | uint64_t{data[at + 5]} << 24;
      const ConstByteView part = data.dropped(at + 6).at_most(length);
      if (!joined.append(part)) [[unlikely]] return false;
      at += 6 + part.size();
    }
    data = joined.view();
  }
  const uint64_t mark = find(data, "eexec");
  if (mark == StringView::npos) return false;
  if (!clear_.append(data.first(mark))) [[unlikely]] return false;
  uint64_t at = mark + 5;
  while (at < data.size() && (data[at] == ' ' || data[at] == '\t' || data[at] == '\r' || data[at] == '\n')) ++at;
  const ConstByteView secret = data.dropped(at);
  bool hex = secret.size() >= 4;
  for (const uint8_t b : secret.at_most(4)) hex &= hex_digit(b) >= 0;
  if (!hex) return decrypt(secret, 55665, 4, &private_);
  ByteBuffer bytes(allocator_);
  int32_t high = -1;
  for (const uint8_t b : secret) {
    const int32_t d = hex_digit(b);
    if (d < 0) {
      if (is_space(b)) continue;
      break;
    }
    if (high >= 0 && !bytes.put8(static_cast<uint8_t>(high << 4 | d))) [[unlikely]] return false;
    high = high >= 0 ? -1 : d;
  }
  return decrypt(bytes.view(), 55665, 4, &private_);
}

bool Type1Font::read_clear() {
  const ConstByteView d = clear_.view();
  uint64_t at = find(d, "/FontMatrix");
  if (at != StringView::npos) {
    at += 11;
    while (at < d.size() && d[at] != '[' && d[at] != '{') ++at;
    double m[6];
    StringView rest(d.dropped(at < d.size() ? at + 1 : at));
    bool good = true;
    for (double& v : m) {
      rest = rest.trimmed();
      good &= xps::parse_number(&rest, &v);
    }
    if (good && (m[0] != 0 || m[1] != 0))
      for (uint32_t i = 0; i < 6; ++i) matrix_[i] = m[i];
  }
  at = find(d, "/Encoding");
  if (at == StringView::npos) {
    standard_encoding_ = true;
    return true;
  }
  at += 9;
  uint64_t probe = at;
  if (StringView(token(d, &probe)).equals("StandardEncoding")) {
    standard_encoding_ = true;
    return true;
  }
  // "dup 65 /A put" until "def"
  while (at < d.size()) {
    const ConstByteView t = token(d, &at);
    if (t.empty() || StringView(t).equals("readonly") || StringView(t).equals("def")) break;
    if (!StringView(t).equals("dup")) continue;
    int64_t code = -1;
    const StringView number(token(d, &at));
    if (number.starts_with("8#")) {
      code = 0;
      for (const char c : number.without_prefix(2)) code = code * 8 + (c - '0');
    } else if (!whole(number.bytes(), &code)) {
      continue;
    }
    const ConstByteView name = token(d, &at);
    if (code < 0 || code > 255 || name.size() < 2 || name[0] != '/') continue;
    codes_[code] = {static_cast<uint32_t>(at - name.size() + 1), static_cast<uint32_t>(name.size() - 1)};
  }
  return true;
}

bool Type1Font::read_private() {
  const ConstByteView d = private_.view();
  if (d.size() > UINT32_MAX) return false;
  uint64_t at = find(d, "/lenIV");
  if (at != StringView::npos) {
    at += 6;
    int64_t v = 4;
    if (whole(token(d, &at), &v) && v >= -1 && v < 64) len_iv_ = static_cast<int32_t>(v);
  }
  // A program: its length, a word (RD or -|), one blank, and that many bytes.
  const auto program = [&](int64_t length, Piece* out) {
    (void)token(d, &at);
    ++at;
    if (length < 0 || at > d.size() || static_cast<uint64_t>(length) > d.size() - at) return false;
    *out = {static_cast<uint32_t>(at), static_cast<uint32_t>(length)};
    at += static_cast<uint64_t>(length);
    return true;
  };
  const uint64_t glyphs_at = find(d, "/CharStrings");
  at = find(d, "/Subrs");
  if (at != StringView::npos && (glyphs_at == StringView::npos || at < glyphs_at)) {
    at += 6;
    int64_t count = 0;
    if (whole(token(d, &at), &count) && count >= 0 && count <= kMaxGlyphs) {
      if (!subrs_.resize(static_cast<uint64_t>(count))) [[unlikely]] return false;
      while (at < d.size()) {
        const uint64_t before = at;
        const StringView t(token(d, &at));
        if (t.starts_with("/")) {
          at = before;
          break;
        }
        if (!t.equals("dup")) continue;
        int64_t index = 0, length = 0;
        Piece p;
        if (!whole(token(d, &at), &index) || !whole(token(d, &at), &length) || !program(length, &p)) break;
        if (index >= 0 && index < count) subrs_[static_cast<uint64_t>(index)] = p;
      }
    }
  }
  if (glyphs_at == StringView::npos) return false;
  at = glyphs_at + 12;
  while (at < d.size() && glyphs_.count() < kMaxGlyphs) {
    const ConstByteView t = token(d, &at);
    if (t.empty() || (StringView(t).equals("end") && glyphs_.count() != 0)) break;
    if (t[0] != '/') continue;
    Glyph g;
    g.name = {static_cast<uint32_t>(at - t.size() + 1), static_cast<uint32_t>(t.size() - 1)};
    int64_t length = 0;
    if (!whole(token(d, &at), &length) || !program(length, &g.program)) continue;
    if (!names_.put(name_hash(t.dropped(1)), static_cast<uint32_t>(glyphs_.count())) || !glyphs_.push_back(g)) [[unlikely]] return false;
  }
  return glyphs_.count() != 0;
}

bool Type1Font::parse(ConstByteView data) { return split(data) && read_clear() && read_private(); }

uint32_t Type1Font::glyph_named(StringView name) const {
  const uint32_t* g = names_.find(name_hash(name.bytes()));
  return g && StringView(piece(glyphs_[*g].name)).equals(name) ? *g : kNoGlyph;
}
StringView Type1Font::name_encoded(uint8_t code) const {
  if (standard_encoding_) return font_names::kStandard[code] ? StringView(font_names::kStandard[code]) : StringView();
  return StringView(clear_.view().subview(codes_[code].offset, codes_[code].size));
}
uint32_t Type1Font::glyph_encoded(uint8_t code) const {
  const StringView name = name_encoded(code);
  return name.empty() ? kNoGlyph : glyph_named(name);
}

struct Type1Font::Run {
  xps::PathData* path;
  const double* matrix;
  double x = 0, y = 0, start_x = 0, start_y = 0;   // start: where an accent is put
  double stack[48] = {};
  uint32_t count = 0;
  double ps[24] = {};                              // what othersubrs leave for pop
  uint32_t ps_count = 0, steps = 0;
  double flex[14] = {};
  uint32_t flex_count = 0;
  bool in_flex = false, open = false, ended = false, accent = false;
  double width = 0, side = 0;
  double seac[5] = {};

  xps::Point at(double px, double py) const { return {matrix[0] * px + matrix[2] * py + matrix[4], matrix[1] * px + matrix[3] * py + matrix[5]}; }
  bool close() {
    const bool was = open;
    open = false;
    return !was || path->close();
  }
  bool move(double dx, double dy) {
    x += dx;
    y += dy;
    if (in_flex) {   // the points of a flex are given as moves
      if (flex_count < 7) {
        flex[2 * flex_count] = x;
        flex[2 * flex_count + 1] = y;
        ++flex_count;
      }
      return true;
    }
    if (!close()) [[unlikely]] return false;
    open = true;
    return path->move_to(at(x, y));
  }
  bool ready() {
    if (open) return true;
    open = true;
    return path->move_to(at(x, y));
  }
  bool line(double dx, double dy) {
    if (!ready()) [[unlikely]] return false;
    x += dx;
    y += dy;
    return path->line_to(at(x, y));
  }
  bool curve(double ax, double ay, double bx, double by, double cx, double cy) {
    if (!ready()) [[unlikely]] return false;
    const double x1 = x + ax, y1 = y + ay, x2 = x1 + bx, y2 = y1 + by;
    x = x2 + cx;
    y = y2 + cy;
    return path->cubic_to(at(x1, y1), at(x2, y2), at(x, y));
  }
};

bool Type1Font::run(ConstByteView secret, Run* r, uint32_t depth) const {
  if (depth > kMaxDepth) return false;
  ByteBuffer plain(allocator_);
  if (len_iv_ >= 0 && !decrypt(secret, 4330, static_cast<uint64_t>(len_iv_), &plain)) [[unlikely]] return false;
  const ConstByteView p = len_iv_ >= 0 ? plain.view() : secret;
  const auto byte = [&](uint64_t i) -> int32_t { return i < p.size() ? p[i] : 0; };
  double* s = r->stack;
  uint32_t& n = r->count;
  uint64_t at = 0;
  while (at < p.size() && !r->ended) {
    const uint8_t b = p[at++];
    if (++r->steps > kMaxSteps) return false;
    if (b >= 32) {
      double v;
      if (b <= 246) v = b - 139;
      else if (b <= 250) v = (b - 247) * 256 + byte(at++) + 108;
      else if (b <= 254) v = -(b - 251) * 256 - byte(at++) - 108;
      else {
        v = static_cast<int32_t>(static_cast<uint32_t>(byte(at)) << 24 | static_cast<uint32_t>(byte(at + 1)) << 16 | static_cast<uint32_t>(byte(at + 2)) << 8 | static_cast<uint32_t>(byte(at + 3)));
        at += 4;
      }
      if (n >= 48) return false;
      s[n++] = v;
      continue;
    }
    const auto f = [&](uint32_t i) { return i < n ? s[i] : 0.0; };
    bool ok = true, clears = true;
    switch (b) {
      case 4: ok = r->move(0, f(0)); break;
      case 5: ok = r->line(f(0), f(1)); break;
      case 6: ok = r->line(f(0), 0); break;
      case 7: ok = r->line(0, f(0)); break;
      case 8: ok = r->curve(f(0), f(1), f(2), f(3), f(4), f(5)); break;
      case 9: ok = r->close(); break;
      case 10: {
        if (n == 0) return false;
        const double which = s[--n];
        if (!(which >= 0 && which < static_cast<double>(subrs_.count())) || !run(piece(subrs_[static_cast<uint64_t>(which)]), r, depth + 1)) return false;
        clears = false;
        break;
      }
      case 11: return true;
      case 13:
        r->side = f(0);
        r->width = f(1);
        r->x = r->start_x + f(0);
        r->y = r->start_y;
        break;
      case 14:
        r->ended = true;
        ok = r->close();
        break;
      case 21: ok = r->move(f(0), f(1)); break;
      case 22: ok = r->move(f(0), 0); break;
      case 30: ok = r->curve(0, f(0), f(1), f(2), f(3), 0); break;
      case 31: ok = r->curve(f(0), 0, f(1), f(2), 0, f(3)); break;
      case 12: {
        const int32_t op = byte(at++);
        switch (op) {
          case 6:   // seac
            r->accent = true;
            for (uint32_t i = 0; i < 5; ++i) r->seac[i] = f(i);
            r->ended = true;
            break;
          case 7:
            r->side = f(0);
            r->width = f(2);
            r->x = r->start_x + f(0);
            r->y = r->start_y + f(1);
            break;
          case 12:
            if (n >= 2) {
              s[n - 2] = s[n - 1] != 0 ? s[n - 2] / s[n - 1] : 0;
              --n;
            }
            clears = false;
            break;
          case 16: {   // callothersubr: arg1 ... argn n subr#
            if (n < 2) return false;
            const double subr = s[--n], said = s[--n];
            const uint32_t args = said >= 0 && said <= n ? static_cast<uint32_t>(said) : n;
            r->ps_count = 0;
            if (subr == 1) {
              r->in_flex = true;
              r->flex_count = 0;
            } else if (subr == 0 && r->in_flex) {
              r->in_flex = false;
              if (r->flex_count == 7) {   // the first point is only the reference
                const double* q = r->flex;
                ok = r->ready() && r->path->cubic_to(r->at(q[2], q[3]), r->at(q[4], q[5]), r->at(q[6], q[7])) && r->path->cubic_to(r->at(q[8], q[9]), r->at(q[10], q[11]), r->at(q[12], q[13]));
              }
              // (x and y are popped for setcurrentpoint)
              r->ps[0] = args >= 1 ? s[n - 1] : r->y;
              r->ps[1] = args >= 2 ? s[n - 2] : r->x;
              r->ps_count = 2;
            } else if (subr == 3) {   // hint replacement: the subroutine to call is the one that does nothing, number 3
              r->ps[0] = 3;
              r->ps_count = 1;
            } else if (subr != 2) {
              for (uint32_t i = 0; i < args && i < 24; ++i) r->ps[i] = s[n - args + i];
              r->ps_count = args < 24 ? args : 24;
            }
            n -= args;
            clears = false;
            break;
          }
          case 17:   // pop
            if (n < 48) s[n++] = r->ps_count ? r->ps[--r->ps_count] : 0;
            clears = false;
            break;
          case 33: break;   // setcurrentpoint: it is there already
          default: break;   // dotsection, hstem3, vstem3
        }
        break;
      }
      default: break;   // hstem, vstem
    }
    if (!ok) return false;
    if (clears) n = 0;
  }
  return true;
}

bool Type1Font::run_glyph(uint32_t glyph, xps::PathData* path, double* width, double x, double y, uint32_t depth) const {
  if (glyph >= glyphs_.count()) return false;
  Run r;
  r.path = path;
  r.matrix = matrix_;
  r.start_x = x;
  r.start_y = y;
  const bool ok = run(piece(glyphs_[glyph].program), &r, 0) && r.close();
  if (width) *width = r.width * matrix_[0];
  if (!ok || !r.accent || depth != 0) return ok;
  const auto part = [&](double code) {
    const char* name = code >= 0 && code < 256 ? font_names::kStandard[static_cast<uint32_t>(code)] : nullptr;
    return name ? glyph_named(name) : kNoGlyph;
  };
  const uint32_t base = part(r.seac[3]), accent = part(r.seac[4]);
  // The accent's own side bearing is added when it runs: its origin goes to (side + adx - asb, ady).
  return (base == kNoGlyph || run_glyph(base, path, nullptr, 0, 0, 1)) && (accent == kNoGlyph || run_glyph(accent, path, nullptr, r.side + r.seac[1] - r.seac[0], r.seac[2], 1));
}

bool Type1Font::outline(uint32_t glyph, xps::PathData* out) const {
  out->clear();
  out->nonzero = true;
  return run_glyph(glyph, out, nullptr, 0, 0, 0);
}
double Type1Font::advance(uint32_t glyph) const {
  xps::PathData path(allocator_);
  double width = -1;
  return run_glyph(glyph, &path, &width, 0, 0, 1) ? width : -1;
}

}  // namespace document::pdf
