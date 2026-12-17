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
#include "Browser/SvgMotion.hpp"
#include "Math/FloatMath.hpp"

namespace browser {

namespace {

constexpr double kNever = SvgMotion::kNever;
constexpr uint32_t kMostAnimations = 4096, kMostValues = 4096, kMostInstances = 256, kMostCalls = 256;
constexpr uint32_t kMostSteps = 4000;   // starts and ends gone through in one call: those beyond that wait for the next

bool is_blank(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
bool is_digit(char c) { return static_cast<uint8_t>(c - '0') < 10; }
bool is_letter(char c) { return static_cast<uint8_t>((c | 32) - 'a') < 26; }

StringView attr(const dom::Node* n, StringView name) {
  StringView v;
  return dom::get_attribute(n, name, &v) ? v.trimmed() : StringView();
}

// Reads the number that starts at `*i`. False if there is none.
bool read_number(StringView s, uint64_t* i, double* out) {
  uint64_t p = *i;
  const bool negative = p < s.size() && s[p] == '-';
  if (p < s.size() && (s[p] == '-' || s[p] == '+')) ++p;
  double v = 0, place = 1;
  bool any = false;
  for (; p < s.size() && is_digit(s[p]); ++p, any = true) v = v * 10 + (s[p] - '0');
  if (p + 1 < s.size() && s[p] == '.' && is_digit(s[p + 1]))
    for (++p; p < s.size() && is_digit(s[p]); ++p, any = true) place /= 10, v += (s[p] - '0') * place;
  else if (any && p < s.size() && s[p] == '.') ++p;
  if (!any) return false;
  if (p + 1 < s.size() && (s[p] | 32) == 'e') {
    uint64_t q = p + 1;
    const bool down = s[q] == '-';
    if (s[q] == '-' || s[q] == '+') ++q;
    if (q < s.size() && is_digit(s[q])) {
      int exponent = 0;
      for (; q < s.size() && is_digit(s[q]); ++q) exponent = exponent < 400 ? exponent * 10 + (s[q] - '0') : exponent;
      for (; exponent > 0 && v != 0 && v < 1e300; --exponent) v = down ? v / 10 : v * 10;
      p = q;
    }
  }
  if (!(v < 1e300)) v = 1e300;
  *out = negative ? -v : v;
  *i = p;
  return true;
}

// The next part of a list between semicolons, without the blanks around it. False at the end.
bool next_item(StringView list, uint64_t* at, StringView* out) {
  if (*at > list.size() || list.empty()) return false;
  uint64_t end = *at;
  while (end < list.size() && list[end] != ';') ++end;
  *out = list.substr(*at, end - *at).trimmed();
  const bool last = end >= list.size();
  *at = end + 1;
  return !(last && out->empty());
}

// A time: "2s", "150ms", "1.5min", "1h", "01:30", "00:01:30.5", "3". False for anything else.
bool read_clock(StringView s, double* out) {
  s = s.trimmed();
  uint64_t i = 0;
  double v;
  if (s.empty() || s[0] == '-' || s[0] == '+' || !read_number(s, &i, &v)) return false;
  if (i < s.size() && s[i] == ':') {
    double total = v;
    uint32_t parts = 1;
    while (i < s.size() && s[i] == ':') {
      ++i;
      if (i >= s.size() || !is_digit(s[i]) || !read_number(s, &i, &v) || ++parts > 3 || v >= 60) return false;
      total = total * 60 + v;
    }
    *out = total;
    return i == s.size();
  }
  const StringView unit = s.substr(i);
  const double scale = unit.empty() || unit.equals("s") ? 1 : unit.equals("ms") ? 0.001 : unit.equals("min") ? 60 : unit.equals("h") ? 3600 : 0;
  *out = v * scale;
  return scale > 0;
}

// The next whole number at or below one that is not beyond all bounds.
double whole_below(double v) {
  if (!(v > -1e15 && v < 1e15)) return v;
  const double cut = static_cast<double>(static_cast<int64_t>(v));
  return cut > v ? cut - 1 : cut;
}

bool append_number(String* out, double v) {
  if (v != v) v = 0;
  if (v < 0) {
    if (v > -5e-7) v = 0;
    else if (!out->push_back('-')) return false;
    v = -v;
  }
  if (v > 1e15) v = 1e15;
  uint64_t whole = static_cast<uint64_t>(v), part = static_cast<uint64_t>((v - static_cast<double>(whole)) * 1000000 + 0.5);
  if (part >= 1000000) ++whole, part -= 1000000;
  if (!out->append_uint(whole)) return false;
  if (part == 0) return true;
  char digits[7] = {'.', 0, 0, 0, 0, 0, 0};
  for (uint32_t k = 6; k > 0; --k, part /= 10) digits[k] = static_cast<char>('0' + part % 10);
  uint64_t length = 7;
  while (digits[length - 1] == '0') --length;
  return out->append(StringView(digits, length));
}

// A value as numbers and what stands between them: "10px", "M 0 0 L 5,5", "1 2 3". Two that differ only in their numbers can be mixed.
struct Token {
  bool number = false;
  double value = 0;
  StringView text;
};
class Value {
 public:
  explicit Value(allocators::IAllocator& a) : tokens_(a) {}
  bool read(StringView s) {
    tokens_.clear();
    uint64_t i = 0;
    while (i < s.size()) {
      if (is_blank(s[i]) || s[i] == ',') {
        ++i;
        continue;
      }
      Token t;
      if (read_number(s, &i, &t.value)) {
        t.number = true;
        numbers_ = true;
        if (s.substr(i).starts_with("px")) i += 2;   // (what a number without a unit is)
      } else {
        const uint64_t from = i;
        if (s[i] == '#' || is_letter(s[i])) {
          ++i;
          // a word, but the commands of a path are letters of their own
          while (i < s.size() && (is_letter(s[i]) || s[i] == '-') && !(i + 1 < s.size() && s[i] == '-' && is_digit(s[i + 1]))) ++i;
        } else {
          ++i;
        }
        t.text = s.substr(from, i - from);
      }
      if (!tokens_.push_back(t)) return false;
    }
    return true;
  }
  bool has_numbers() const { return numbers_; }
  // Can it be mixed with the other? (A bare 0 takes the unit of the other one.)
  bool fits(Value* other) {
    if (tokens_.count() == 1 && other->tokens_.count() == 2 && is_zero()) (void)tokens_.push_back(other->tokens_[1]);
    if (other->tokens_.count() == 1 && tokens_.count() == 2 && other->is_zero()) (void)other->tokens_.push_back(tokens_[1]);
    if (tokens_.count() != other->tokens_.count()) return false;
    for (uint64_t i = 0; i < tokens_.count(); ++i) {
      const Token &a = tokens_[i], &b = other->tokens_[i];
      if (a.number != b.number || (!a.number && !a.text.equals(b.text))) return false;
    }
    return numbers_;
  }
  // this * a + other * b
  void mix(const Value& other, double a, double b) {
    for (uint64_t i = 0; i < tokens_.count() && i < other.tokens_.count(); ++i)
      if (tokens_[i].number) tokens_[i].value = tokens_[i].value * a + other.tokens_[i].value * b;
  }
  double distance(const Value& other) const {
    double sum = 0;
    for (uint64_t i = 0; i < tokens_.count() && i < other.tokens_.count(); ++i)
      if (tokens_[i].number) sum += (tokens_[i].value - other.tokens_[i].value) * (tokens_[i].value - other.tokens_[i].value);
    return fmath::sqrt(sum);
  }
  bool write(String* out) const {
    bool ok = true, after_number = false;
    for (const Token& t : tokens_) {
      if (t.number) {
        if (after_number) ok = ok && out->push_back(' ');
        ok = ok && append_number(out, t.value);
      } else {
        ok = ok && out->append(t.text);
      }
      after_number = t.number || t.text.equals("%");
    }
    return ok;
  }

 private:
  bool is_zero() const { return tokens_[0].number && tokens_[0].value == 0; }
  List<Token> tokens_;
  bool numbers_ = false;
};

struct Color {
  double part[4] = {0, 0, 0, 0};   // red, green, blue, alpha: 0 to 255
  bool read(StringView s) {
    uint32_t c;
    if (!parse_css_color_alpha(s, &c)) return false;
    part[0] = (c >> 16) & 255, part[1] = (c >> 8) & 255, part[2] = c & 255, part[3] = c >> 24;
    return true;
  }
  void mix(const Color& other, double a, double b) {
    for (int i = 0; i < 4; ++i) part[i] = part[i] * a + other.part[i] * b;
  }
  bool write(String* out) const {
    static constexpr char kHex[] = "0123456789abcdef";
    char text[9] = {'#'};
    for (int i = 0; i < 4; ++i) {
      const uint32_t v = part[i] <= 0 ? 0 : part[i] >= 255 ? 255 : static_cast<uint32_t>(part[i] + 0.5);
      text[1 + 2 * i] = kHex[v >> 4], text[2 + 2 * i] = kHex[v & 15];
    }
    return out->append(StringView(text, 9));
  }
};

bool is_color(StringView name) {
  return name.equals("fill") || name.equals("stroke") || name.equals("color") || name.equals("stop-color") || name.equals("flood-color") || name.equals("lighting-color");
}

// The attributes that are properties of the style too: an animation of one goes before what the style sheets say.
bool is_property(StringView name) {
  static constexpr const char* kNames[] = {
      "fill", "stroke", "color", "stroke-width", "opacity", "fill-opacity", "stroke-opacity", "stroke-miterlimit", "stroke-dashoffset", "stroke-linecap", "stroke-linejoin", "fill-rule", "stroke-dasharray",
      "font-size", "font-weight", "font-style", "font-family", "font-stretch", "font-variant", "text-anchor", "visibility", "display", "stop-color", "stop-opacity", "filter", "flood-color", "flood-opacity", "lighting-color",
      "color-interpolation", "color-interpolation-filters", "dominant-baseline", "alignment-baseline", "baseline-shift", "letter-spacing", "word-spacing", "clip-path", "clip-rule", "mask", "mask-type", "overflow",
      "image-rendering", "marker-start", "marker-mid", "marker-end", "paint-order"};
  for (const char* n : kNames)
    if (name.equals(n)) return true;
  return false;
}

// What an element has where nobody says anything, of the properties that are often animated from there.
StringView initial_value(StringView name) {
  if (name.equals("opacity") || name.equals("fill-opacity") || name.equals("stroke-opacity") || name.equals("stop-opacity") || name.equals("flood-opacity") || name.equals("stroke-width")) return "1";
  if (name.equals("fill") || name.equals("stop-color") || name.equals("flood-color") || name.equals("color")) return "#000";
  if (name.equals("lighting-color")) return "#fff";
  if (name.equals("font-size")) return "16";
  if (name.equals("stroke-miterlimit")) return "4";
  return is_property(name) && !name.equals("stroke-dashoffset") && !name.equals("letter-spacing") && !name.equals("word-spacing") ? StringView() : StringView("0");
}

// The numbers of one value of a transform; those that may be left out are filled in.
struct Moves {
  double v[3] = {0, 0, 0};
  bool read(StringView type, StringView s) {
    uint64_t i = 0;
    uint32_t n = 0;
    while (i < s.size() && n < 3) {
      if (is_blank(s[i]) || s[i] == ',') {
        ++i;
        continue;
      }
      if (!read_number(s, &i, &v[n])) return false;
      ++n;
    }
    if (type.equals("scale") && n == 1) v[1] = v[0];
    return n > 0;
  }
  void mix(const Moves& other, double a, double b) {
    for (int i = 0; i < 3; ++i) v[i] = v[i] * a + other.v[i] * b;
  }
};

uint64_t mix_hash(uint64_t h, StringView s) {
  for (const char c : s) h = (h ^ static_cast<uint8_t>(c)) * 1099511628211ull;
  return (h ^ 0xFF) * 1099511628211ull;
}

// The share of the way a curve from (0, 0) to (1, 1) with these control points has gone up where it has gone `x` across.
double spline_at(double x1, double y1, double x2, double y2, double x) {
  const auto curve = [](double a, double b, double t) { return ((1 - 3 * b + 3 * a) * t + (3 * b - 6 * a)) * t * t + 3 * a * t; };
  double low = 0, high = 1;
  for (int i = 0; i < 40; ++i) {
    const double middle = (low + high) / 2;
    (curve(x1, x2, middle) < x ? low : high) = middle;
  }
  return curve(y1, y2, (low + high) / 2);
}

dom::Node* find_by_id(dom::Node* svg, StringView id) {
  dom::Node* found = id.empty() ? nullptr : svg->owner->element_by_id(id);
  return found;
}

}  // namespace

// --- Reading ------------------------------------------------------------------------------------------------------------------------

void SvgMotion::read_numbers(StringView text, List<double>* out) {
  out->clear();
  uint64_t i = 0;
  double v;
  while (i < text.size() && out->count() < kMostValues) {
    if (is_blank(text[i]) || text[i] == ';' || text[i] == ',') {
      ++i;
    } else if (!read_number(text, &i, &v) || !out->push_back(v)) {
      out->clear();
      return;
    }
  }
}

bool SvgMotion::read_conditions(StringView text, bool begins, Animation* out) {
  uint64_t at = 0;
  StringView item;
  while (next_item(text, &at, &item) && out->conditions.count() < 64) {
    auto c = UniquePointer<Condition>::make(allocator_, allocator_);
    if (!c) [[unlikely]] return false;
    c->begins = begins;
    // the offset at its end, or all of it
    uint64_t sign = StringView::npos;
    for (uint64_t i = item.size(); i > 0 && sign == StringView::npos; --i)
      if ((item[i - 1] == '+' || item[i - 1] == '-') && (i == 1 || is_blank(item[i - 2]) || (i < item.size() && (is_digit(item[i]) || is_blank(item[i]))))) sign = i - 1;
    StringView name = item;
    if (read_clock(item, &c->offset)) {
      name = StringView();
    } else if (sign != StringView::npos && read_clock(item.substr(sign + 1), &c->offset)) {
      if (item[sign] == '-') c->offset = -c->offset;
      name = item.first(sign).trimmed();
    }
    if (name.empty() && item.empty()) continue;
    if (!name.empty()) {
      if (name.equals("indefinite")) {
        c->when = When::Never;
      } else {
        // id.begin, id.end, id.repeat(2), id.click, click (a point in an id is written \.)
        uint64_t point = StringView::npos;
        for (uint64_t i = 1; i < name.size(); ++i)
          if (name[i] == '.' && name[i - 1] != '\\') point = i;
        StringView what = point == StringView::npos ? name : name.substr(point + 1), id = point == StringView::npos ? StringView() : name.first(point);
        for (uint64_t i = 0; i < id.size(); ++i)
          if (id[i] != '\\' && !c->id.push_back(id[i])) [[unlikely]] return false;
        if (!id.empty() && what.equals("begin")) c->when = When::Begin;
        else if (!id.empty() && what.equals("end")) c->when = When::End;
        else if (what.starts_with("repeat(")) {
          uint64_t i = 7;
          double n;
          if (!read_number(what, &i, &n) || i >= what.size() || what[i] != ')' || !(n >= 0 && n < 1e9)) continue;
          c->when = When::Repeat, c->repeat = static_cast<uint32_t>(n);
        } else if (what.starts_with("accesskey(") || what.starts_with("accessKey(") || what.starts_with("wallclock(")) {
          c->when = When::Never;   // (a key or a time of day: nothing here tells of them)
        } else {
          c->when = When::Event;
          if (!c->event.assign(what)) [[unlikely]] return false;
        }
      }
    }
    out->end_waits = out->end_waits || (!begins && c->when != When::Offset);
    hears_ = hears_ || c->when == When::Event;
    if (!out->conditions.push_back(util::move(c))) [[unlikely]] return false;
  }
  return true;
}

// The line an element moves along, and how far along it each point is.
bool SvgMotion::read_track(Animation* a) {
  a->track.clear(), a->reached.clear(), a->corners.clear();
  const dom::Node* shape = nullptr;
  for (const dom::Node* c = a->element->first_child; c && !shape; c = c->next)
    if (c->is_tag("mpath")) {
      StringView href = attr(c, "href");
      if (href.empty()) href = attr(c, "xlink:href");
      shape = href.starts_with('#') ? find_by_id(a->element, href.substr(1)) : nullptr;
      if (!shape) return true;   // (it leads nowhere)
    }
  const StringView path = attr(a->element, "path");
  if (shape || !path.empty()) {
    if (!svg_outline(allocator_, shape ? shape : a->element, shape ? StringView() : path, &a->track, &a->corners)) return false;
  } else {
    const bool by_point = a->by || a->to_only;
    if (by_point && (!a->track.push_back({0, 0}) || !a->corners.push_back(0))) [[unlikely]] return false;
    for (const StringView text : a->texts.view()) {
      Moves m;
      if (!m.read("translate", text)) continue;
      if (!a->corners.push_back(static_cast<uint32_t>(a->track.count())) || !a->track.push_back({m.v[0], m.v[1]})) [[unlikely]] return false;
    }
  }
  double total = 0;
  for (uint64_t i = 0; i < a->track.count(); ++i) {
    if (i > 0) {
      const double dx = a->track[i].x - a->track[i - 1].x, dy = a->track[i].y - a->track[i - 1].y;
      total += fmath::sqrt(dx * dx + dy * dy);
    }
    if (!a->reached.push_back(total)) [[unlikely]] return false;
  }
  return true;
}

bool SvgMotion::read_one(dom::Node* element, dom::Node* svg, Animation* a) {
  a->element = element;
  a->serial = element->serial;
  a->kind = element->is_tag("set") ? Kind::Set : element->is_tag("animatetransform") ? Kind::Transform : element->is_tag("animatemotion") ? Kind::Motion : Kind::Animate;
  StringView href = attr(element, "href");
  if (href.empty()) href = attr(element, "xlink:href");
  a->target = href.empty() ? element->parent : href.starts_with('#') ? find_by_id(svg, href.substr(1)) : nullptr;
  if (a->target && (!a->target->is_element() || a->target->is_tag("animate") || a->target->is_tag("set") || a->target->is_tag("animatetransform") || a->target->is_tag("animatemotion"))) a->target = nullptr;
  StringView name = attr(element, "attributename");
  if (name.starts_with("xlink:")) name = name.substr(6);
  for (const char c : name)
    if (!a->name.push_back(static_cast<uint8_t>(c - 'A') < 26 ? static_cast<char>(c + 32) : c)) [[unlikely]] return false;
  if (a->kind == Kind::Transform && a->name.empty() && !a->name.assign("transform")) [[unlikely]] return false;
  a->property = is_property(a->name.view());
  a->color = is_color(a->name.view());
  StringView type = attr(element, "type");
  if (!type.equals("scale") && !type.equals("rotate") && !type.equals("skewX") && !type.equals("skewY")) type = "translate";
  if (!a->type.assign(type)) [[unlikely]] return false;

  // times
  const StringView begin = attr(element, "begin"), end = attr(element, "end");
  if (!read_conditions(begin.empty() ? StringView("0") : begin, true, a) || !read_conditions(end, false, a)) [[unlikely]] return false;
  a->ends_given = !end.empty();
  double v;
  if (read_clock(attr(element, "dur"), &v) && v > 0) a->duration = v;
  const StringView count = attr(element, "repeatcount"), lasting = attr(element, "repeatdur");
  uint64_t i = 0;
  if (count.equals("indefinite")) a->repeat_count = kNever;
  else if (read_number(count, &i, &v) && v > 0) a->repeat_count = v;
  if (lasting.equals("indefinite")) a->repeat_duration = kNever;
  else if (read_clock(lasting, &v) && v > 0) a->repeat_duration = v;
  if (read_clock(attr(element, "min"), &v)) a->least = v;
  if (read_clock(attr(element, "max"), &v) && v > 0) a->most = v;
  if (a->least > a->most) a->least = 0, a->most = kNever;
  const StringView restart = attr(element, "restart");
  a->restart = restart.equals("whenNotActive") ? 1 : restart.equals("never") ? 2 : 0;
  a->freeze = attr(element, "fill").equals("freeze");

  // values
  const StringView mode = attr(element, "calcmode");
  a->mode = mode.equals("discrete") ? Mode::Discrete : mode.equals("paced") ? Mode::Paced : mode.equals("spline") ? Mode::Spline : mode.equals("linear") || a->kind != Kind::Motion ? Mode::Linear : Mode::Paced;
  a->additive = attr(element, "additive").equals("sum");
  a->accumulate = attr(element, "accumulate").equals("sum");
  StringView from, to, by, values;
  const bool has_from = dom::get_attribute(element, "from", &from), has_to = dom::get_attribute(element, "to", &to), has_by = dom::get_attribute(element, "by", &by);
  bool ok = true;
  if (a->kind == Kind::Set) {
    if (has_to) ok = a->texts.push_back(to.trimmed());
  } else if (dom::get_attribute(element, "values", &values)) {
    uint64_t at = 0;
    StringView item;
    while (ok && next_item(values, &at, &item) && a->texts.count() < kMostValues) ok = a->texts.push_back(item);
  } else if (has_to) {
    a->to_only = !has_from;
    if (has_from) ok = a->texts.push_back(from.trimmed());
    ok = ok && a->texts.push_back(to.trimmed());
  } else if (has_by) {
    a->by = true;
    a->additive = a->additive || !has_from;
    if (has_from) ok = a->texts.push_back(from.trimmed());
    ok = ok && a->texts.push_back(by.trimmed());
  }
  if (!ok) [[unlikely]] return false;
  if (a->to_only) a->additive = a->accumulate = false;   // (it goes from what is there)
  read_numbers(attr(element, "keytimes"), &a->key_times);
  read_numbers(attr(element, "keysplines"), &a->key_splines);
  read_numbers(attr(element, "keypoints"), &a->key_points);
  for (uint64_t k = 0; k < a->key_times.count(); ++k)   // (they go up, from 0)
    if (a->key_times[k] > 1 || (k == 0 ? a->key_times[k] != 0 : a->key_times[k] < a->key_times[k - 1])) {
      a->key_times.clear();
      break;
    }
  if (a->kind == Kind::Motion) {
    const StringView turn = attr(element, "rotate");
    a->turn = turn.equals("auto") ? 1 : turn.equals("auto-reverse") ? 2 : 0;
    i = 0;
    if (a->turn == 0 && read_number(turn, &i, &v)) a->angle = v;
    return read_track(a);
  }
  return true;
}

bool SvgMotion::read(dom::Node* svg) {
  List<UniquePointer<Animation>> found(allocator_);
  const bool heard_before = hears_;
  hears_ = false;
  bool same = true;
  for (dom::Node* n = svg; n; n = dom::next_in_tree(n, svg)) {
    if (!n->is_element() || !(n->is_tag("animate") || n->is_tag("set") || n->is_tag("animatetransform") || n->is_tag("animatemotion"))) continue;
    if (found.count() >= kMostAnimations) break;
    auto a = UniquePointer<Animation>::make(allocator_, allocator_);
    if (!a || !read_one(n, svg, a.get())) [[unlikely]] return false;
    uint64_t h = 1469598103934665603ull ^ n->serial;
    for (const dom::Attribute& at : n->attrs) h = mix_hash(mix_hash(h, at.name.view()), at.value.view());
    a->signature = h;
    // (the same as before: it goes on from where it is)
    const uint64_t index = found.count();
    if (same && index < animations_.count() && animations_[index]->signature == h) {
      Animation& was = *animations_[index];
      if (!a->begins.swap(was.begins) || !a->ends.swap(was.ends)) [[unlikely]] return false;
      a->active = was.active, a->ran = was.ran, a->shown = was.shown, a->begin = was.begin, a->end = was.end, a->after = was.after, a->interval = was.interval, a->repeats = was.repeats;
    } else {
      same = false;
    }
    if (!found.push_back(util::move(a))) [[unlikely]] return false;
  }
  same = same && found.count() == animations_.count();
  if (!animations_.swap(found)) [[unlikely]] return false;
  hears_ = hears_ || (same && heard_before);
  results_.clear();
  if (same) return !failed_;
  restart_all();
  // (the time so far is gone through quietly, but nobody has heard yet of those that were not there before)
  for (const auto& a : animations_) {
    bool known = false;
    for (const auto& was : found) known = known || was->serial == a->element->serial;
    if (!known && a->active) failed_ |= !news_.push_back({a->element->serial, "beginEvent"});
  }
  return !failed_;
}

// --- Time ---------------------------------------------------------------------------------------------------------------------------

// Goes through the time so far again: with other animations, or to come back to an earlier time.
void SvgMotion::restart_all() {
  for (const auto& a : animations_) {
    a->begins.clear(), a->ends.clear();
    a->active = a->ran = a->shown = false;
    a->after = -kNever;
    a->interval = a->repeats = 0;
    for (const auto& c : a->conditions)
      if (c->when == When::Offset) failed_ |= !(c->begins ? a->begins : a->ends).push_back({c->offset, 0, 0});
    for (const Call& call : calls_)
      if (call.serial == a->element->serial) failed_ |= !(call.begins ? a->begins : a->ends).push_back({call.time, 0, 0});
  }
  run_to(now_, true);
}

double SvgMotion::active_duration(const Animation& a) const {
  double all = a.kind == Kind::Set && a.duration >= kNever ? kNever : a.duration;
  if (a.repeat_count >= 0 || a.repeat_duration >= 0) {
    const double counted = a.repeat_count < 0 || a.repeat_count >= kNever || all >= kNever ? kNever : all * a.repeat_count, lasting = a.repeat_duration < 0 ? kNever : a.repeat_duration;
    all = counted < lasting ? counted : lasting;
  }
  all = all < a.least ? a.least : all;
  return all < a.most ? all : a.most;
}

double SvgMotion::next_start(const Animation& a) const {
  if (a.ran && a.restart == 2) return kNever;
  double best = kNever;
  for (const Instance& i : a.begins) {
    const bool later = a.active ? i.time > a.begin && a.restart == 0 : a.ran && a.end == a.begin ? i.time > a.after : i.time >= a.after;
    if (later && i.time < best) best = i.time;
  }
  return best;
}

// Tells those that wait for something of this animation when it is.
void SvgMotion::tell(uint32_t index, When what, double time, uint32_t interval) {
  const StringView id = attr(animations_[index]->element, "id");
  if (id.empty()) return;
  for (const auto& other : animations_)
    for (const auto& c : other->conditions) {
      if (c->when != what || !c->id.view().equals(id)) continue;
      List<Instance>& list = c->begins ? other->begins : other->ends;
      if (what == When::End) {   // (one that was foreseen moves)
        bool moved = false;
        for (Instance& i : list)
          if (i.from == index + 1 && i.interval == interval) i.time = time + c->offset, moved = true;
        if (moved) continue;
      }
      double at = time + c->offset;
      if (what == When::Repeat) {
        const Animation& a = *animations_[index];
        if (c->repeat == 0 || a.duration >= kNever) continue;
        at = time + c->repeat * a.duration;
        if (at >= a.end) continue;
        at += c->offset;
      }
      if (list.count() >= kMostInstances) (void)list.remove_at(0);
      failed_ |= !list.push_back({at, index + 1, what == When::End ? interval : 0});
      // (an end for one that runs)
      if (!c->begins && other->active && at > other->begin && at < other->end) other->end = at;
    }
}

bool SvgMotion::start(uint32_t index, double time, bool quiet) {
  Animation& a = *animations_[index];
  double ends = kNever;
  bool any = false;
  for (const Instance& i : a.ends) {
    any = true;
    if ((i.time > time || (i.time == time && !(a.ran && a.end == time))) && i.time < ends) ends = i.time;
  }
  a.after = time;
  if (a.ends_given && any && ends >= kNever && !a.end_waits) {   // (all its ends are over: it does not start any more)
    a.after = kNever;
    return false;
  }
  const double lasting = active_duration(a);
  double end = lasting >= kNever ? kNever : time + lasting;
  if (ends < end) end = ends - time < a.least ? (time + a.least < end ? time + a.least : end) : ends;
  a.after = end < kNever ? end : time;
  if (end <= 0 && time < 0) {   // (over before the drawing was there)
    a.begin = time, a.end = end;
    return false;
  }
  a.begin = time, a.end = end;
  a.active = a.shown = true;
  a.repeats = 0;
  ++a.interval;
  const bool seen = !quiet && news_.count() < 1024;
  a.ran = true;
  if (seen) failed_ |= !news_.push_back({a.element->serial, "beginEvent"});
  const uint32_t interval = a.interval;
  tell(index, When::Begin, time, interval);
  tell(index, When::Repeat, time, interval);
  if (end < kNever) tell(index, When::End, end, interval);
  return true;
}

void SvgMotion::finish(uint32_t index, double time, bool quiet) {
  Animation& a = *animations_[index];
  a.active = false;
  const bool foreseen = a.end == time;
  a.end = time;
  a.after = time;
  a.shown = a.freeze;
  if (!quiet && news_.count() < 1024) failed_ |= !news_.push_back({a.element->serial, "endEvent"});
  if (!foreseen) tell(index, When::End, time, a.interval);
  // what lies behind is of no use any more
  if (a.begins.count() > 32)
    for (uint64_t i = a.begins.count(); i > 0; --i)
      if (a.begins[i - 1].time < time) (void)a.begins.remove_at(i - 1);
  if (a.ends.count() > 32)
    for (uint64_t i = a.ends.count() - 1; i > 0; --i)
      if (a.ends[i - 1].time < time) (void)a.ends.remove_at(i - 1);
}

void SvgMotion::run_to(double now, bool quiet) {
  for (uint32_t step = 0; step < kMostSteps && !failed_; ++step) {
    uint32_t which = 0;
    double at = kNever;
    bool ends = false;
    for (uint32_t i = 0; i < animations_.count(); ++i) {
      const Animation& a = *animations_[i];
      const double begin = next_start(a);
      const bool first_ends = a.active && a.end <= begin;
      const double next = first_ends ? a.end : begin;
      if (next < at || (next == at && first_ends && !ends && next < kNever)) at = next, which = i, ends = first_ends;
    }
    if (at > now || at >= kNever) break;
    if (ends) {
      finish(which, at, quiet);
      continue;
    }
    if (animations_[which]->active) finish(which, at, quiet);
    (void)start(which, at, quiet);
  }
  for (const auto& a : animations_) {
    if (!a->active || a->duration >= kNever) continue;
    const double gone = whole_below((now - a->begin) / a->duration);
    const uint32_t rounds = gone > 0 && gone < 4e9 ? static_cast<uint32_t>(gone) : 0;
    if (rounds > a->repeats && !quiet && news_.count() < 1024) failed_ |= !news_.push_back({a->element->serial, "repeatEvent"});
    a->repeats = rounds;
  }
  ran_to_ = now;
}

void SvgMotion::advance(double now) {
  if (paused_ || now <= now_) now = now_;
  now_ = now;
  run_to(now_, false);
}

void SvgMotion::seek(double to) {
  if (!(to >= 0)) to = 0;
  const bool back = to < now_;
  now_ = to;
  if (back) restart_all();
  else run_to(now_, true);
}

double SvgMotion::next_change() const {
  if (paused_) return kNever;
  double next = kNever;
  for (const auto& a : animations_) {
    const double begin = next_start(*a);
    next = begin < next ? begin : next;
    if (!a->active) continue;
    const bool moves = a->kind != Kind::Set && a->target && a->duration < kNever && (a->texts.count() > 1 || a->by || a->to_only || a->track.count() > 1);
    if (moves) return now_;
    next = a->end < next ? a->end : next;
  }
  return next;
}

bool SvgMotion::call(uint32_t serial, bool begins, double time) {
  for (uint32_t i = 0; i < animations_.count(); ++i) {
    Animation& a = *animations_[i];
    if (a.element->serial != serial) continue;
    if (calls_.count() >= kMostCalls) (void)calls_.remove_at(0);
    List<Instance>& list = begins ? a.begins : a.ends;
    if (list.count() >= kMostInstances) (void)list.remove_at(0);
    if (!calls_.push_back({serial, begins, time}) || !list.push_back({time, 0, 0})) [[unlikely]] return false;
    if (!begins && a.active && time >= a.begin && time < a.end) {
      const double least = a.begin + a.least;
      a.end = time < least ? least : time;
      tell(i, When::End, a.end, a.interval);
    }
    run_to(now_, false);
    return true;
  }
  return false;
}

void SvgMotion::heard(const dom::Node* target, StringView event, bool bubbles) {
  if (!hears_ || !target) return;
  const double now = now_;
  for (uint64_t i = 0; i < animations_.count(); ++i) {
    const Animation& a = *animations_[i];
    for (uint64_t k = 0; k < a.conditions.count(); ++k) {
      const Condition& c = *a.conditions[k];
      if (c.when != When::Event || !(c.event.view().equals(event) || (c.event.view().equals("activate") && event.equals("click")))) continue;
      const dom::Node* waits_for = c.id.empty() ? a.target : find_by_id(a.element, c.id.view());
      bool inside = false;   // (an event goes up from where it happens)
      for (const dom::Node* n = target; n && waits_for && !inside; n = bubbles ? n->parent : nullptr) inside = n == waits_for;
      if (inside) (void)call(a.element->serial, c.begins, now + c.offset);
    }
  }
}

SvgMotion::State SvgMotion::state_of(uint32_t serial) const {
  State s;
  for (const auto& a : animations_) {
    if (a->element->serial != serial) continue;
    s.known = true;
    s.active = a->active;
    s.begin = a->active ? a->begin : next_start(*a);
    s.simple_duration = a->duration;
    s.target = a->target;
  }
  return s;
}

bool SvgMotion::take_news(News* out) {
  if (news_.empty()) return false;
  *out = news_[0];
  return news_.remove_at(0);
}

// --- Values -------------------------------------------------------------------------------------------------------------------------

// How far it is in its simple duration, and how often that was gone through before. False: it does nothing now.
bool SvgMotion::progress(const Animation& a, double* fraction, uint32_t* iteration) const {
  *fraction = 0, *iteration = 0;
  if (!a.active && !(a.freeze && a.shown)) return false;
  if (a.duration >= kNever) return true;
  const double gone = (a.active ? now_ : a.end) - a.begin, rounds = gone > 0 ? gone / a.duration : 0, whole = whole_below(rounds + 1e-9);
  *iteration = whole < 4e9 ? static_cast<uint32_t>(whole) : 0;
  *fraction = rounds - whole > 0 ? rounds - whole : 0;
  if (!a.active && *fraction < 1e-9 && *iteration > 0) *fraction = 1, --*iteration;   // (frozen at the end of a round, not at the start of the next)
  return true;
}

// Between which of `count` values it is (`*at` and the next one), and how far. `distances`: of each from the first, for a steady pace.
void SvgMotion::segment(const Animation& a, double fraction, uint32_t count, const List<double>* distances, uint32_t* at, double* part) const {
  *at = 0, *part = 0;
  if (count < 2) return;
  const bool timed = a.key_times.count() == count && a.mode != Mode::Paced;
  if (a.mode == Mode::Discrete) {
    if (timed) {
      while (*at + 1 < count && a.key_times[*at + 1] <= fraction) ++*at;
    } else {
      const double step = fraction * count;
      *at = step >= count ? count - 1 : static_cast<uint32_t>(step);
    }
    return;
  }
  double from, to;
  if (a.mode == Mode::Paced && distances) {
    const double whole = (*distances)[count - 1], gone = fraction * whole;
    while (*at + 2 < count && (*distances)[*at + 1] <= gone) ++*at;
    from = (*distances)[*at], to = (*distances)[*at + 1];
    *part = to > from ? (gone - from) / (to - from) : 1;
  } else if (timed) {
    while (*at + 2 < count && a.key_times[*at + 1] <= fraction) ++*at;
    from = a.key_times[*at], to = a.key_times[*at + 1];
    *part = to > from ? (fraction - from) / (to - from) : 1;
  } else {
    const double step = fraction * (count - 1);
    *at = step >= count - 1 ? count - 2 : static_cast<uint32_t>(step);
    *part = step - *at;
  }
  *part = *part < 0 ? 0 : *part > 1 ? 1 : *part;
  if (a.mode == Mode::Spline && a.key_splines.count() >= uint64_t{4} * (*at + 1)) {
    const auto k = [&](uint32_t i) {
      const double v = a.key_splines[uint64_t{4} * *at + i];
      return v < 0 ? 0.0 : v > 1 ? 1.0 : v;
    };
    *part = spline_at(k(0), k(1), k(2), k(3), *part);
  }
}

// What the element has without this animation: what one before it made of it, else what the document says.
bool SvgMotion::base_value(const Animation& a, ISvgStyles* styles, String* out) const {
  for (uint64_t i = results_.count(); i > 0; --i) {
    const Result& r = results_[i - 1];
    if (r.node == a.target && r.name.view().equals(a.name.view()) && r.place != Place::Motion) return out->assign(r.value.view());
  }
  StringView v;
  bool ok = true, said = dom::get_attribute(a.target, a.name.view(), &v);
  if (said) ok = out->assign(v.trimmed());
  if (!a.property) return said ? ok : out->assign(a.kind == Kind::Transform ? StringView() : initial_value(a.name.view()));
  struct Found {
    StringView name;
    String* out;
    bool said, ok;
  } found{a.name.view(), out, said, ok};
  const StringView css = attr(a.target, "style");
  Style computed;
  if (styles && styles->svg_style(a.target, &computed)) {
    styles->svg_sheet().each_svg_declaration(a.target, css, computed, &found, [](void* context, StringView name, StringView value) {
      Found& f = *static_cast<Found*>(context);
      if (name.equals(f.name)) f.said = true, f.ok = f.out->assign(value);
    });
  } else {
    uint64_t at = 0;
    StringView item;
    while (at < css.size() && next_item(css, &at, &item)) {
      const uint64_t colon = item.find(':');
      if (colon != StringView::npos && item.first(colon).trimmed().equals(found.name)) found.said = true, found.ok = out->assign(item.substr(colon + 1).trimmed());
    }
  }
  return found.said ? found.ok : out->assign(initial_value(a.name.view()));
}

void SvgMotion::place_on_track(const Animation& a, double distance, double* x, double* y, double* angle) const {
  const uint64_t n = a.track.count();
  uint64_t low = 0, high = n - 1;   // (the last point that is not beyond the distance)
  while (low + 1 < high) {
    const uint64_t middle = (low + high) / 2;
    (a.reached[middle] <= distance ? low : high) = middle;
  }
  const uint64_t next = low + 1 < n ? low + 1 : low;
  const double from = a.reached[low], to = a.reached[next], part = to > from ? (distance - from) / (to - from) : 0, share = part < 0 ? 0 : part > 1 ? 1 : part;
  *x = a.track[low].x + (a.track[next].x - a.track[low].x) * share;
  *y = a.track[low].y + (a.track[next].y - a.track[low].y) * share;
  // the direction: of the first piece from here that has a length, else of the last one before
  uint64_t at = low;
  while (at + 2 < n && a.reached[at + 1] == a.reached[at]) ++at;
  while (at > 0 && at + 1 < n && a.reached[at + 1] == a.reached[at]) --at;
  *angle = at + 1 < n ? canvas_atan2(a.track[at + 1].y - a.track[at].y, a.track[at + 1].x - a.track[at].x) : 0;
}

bool SvgMotion::motion_value(const Animation& a, double fraction, uint32_t iteration, String* out) const {
  if (a.track.empty()) return false;
  const double whole = a.reached[a.reached.count() - 1];
  double distance = fraction * whole;
  uint32_t at;
  double part;
  if (a.key_points.count() > 0 && a.key_points.count() == a.key_times.count() && a.mode != Mode::Paced) {
    const uint32_t count = static_cast<uint32_t>(a.key_points.count());
    segment(a, fraction, count, nullptr, &at, &part);
    distance = (a.key_points[at] + (at + 1 < count ? (a.key_points[at + 1] - a.key_points[at]) * part : 0)) * whole;
  } else if (a.mode != Mode::Paced && a.corners.count() > 1) {   // (as long for each part of the path)
    const uint32_t count = static_cast<uint32_t>(a.corners.count());
    segment(a, fraction, count, nullptr, &at, &part);
    const double from = a.reached[a.corners[at]], to = at + 1 < count ? a.reached[a.corners[at + 1]] : from;
    distance = from + (to - from) * part;
  }
  distance = distance < 0 ? 0 : distance > whole ? whole : distance;
  double x, y, angle;
  place_on_track(a, distance, &x, &y, &angle);
  if (a.accumulate && iteration > 0) {
    const CanvasPoint& last = a.track[a.track.count() - 1];
    x += last.x * iteration, y += last.y * iteration;
  }
  bool ok = out->append("translate(") && append_number(out, x) && out->push_back(' ') && append_number(out, y) && out->push_back(')');
  const double degrees = a.turn == 0 ? a.angle : angle * 180 / 3.14159265358979323846 + (a.turn == 2 ? 180 : 0);
  if (degrees != 0) ok = ok && out->append("rotate(") && append_number(out, degrees) && out->push_back(')');
  return ok;
}

void SvgMotion::sample_one(const Animation& a, ISvgStyles* styles) {
  double fraction;
  uint32_t iteration;
  if (!a.target || !progress(a, &fraction, &iteration)) return;
  Result out(allocator_);
  out.node = a.target;
  out.begun = a.begin;
  const auto keep = [&](Place place, StringView name) {
    out.place = place;
    failed_ |= !out.name.assign(name);
    for (uint64_t i = 0; i < results_.count(); ++i)
      if (results_[i].node == a.target && results_[i].name.view().equals(name)) {
        results_[i] = util::move(out);
        return;
      }
    failed_ |= !results_.push_back(util::move(out));
  };
  if (a.kind == Kind::Motion) {
    if (!motion_value(a, fraction, iteration, &out.value)) return;
    if (a.additive)
      for (const Result& r : results_)
        if (r.node == a.target && r.place == Place::Motion) {
          String both(allocator_);
          failed_ |= !both.assign(r.value.view()) || !both.append(out.value.view());
          out.value = util::move(both);
          break;
        }
    keep(Place::Motion, "-motion");
    return;
  }
  const uint32_t given = static_cast<uint32_t>(a.texts.count());
  if (given == 0 || a.name.empty()) return;
  if (a.kind == Kind::Set) {
    failed_ |= !out.value.assign(a.texts[0]);
    keep(a.property ? Place::Property : Place::Attribute, a.name.view());
    return;
  }
  // the values: those that are given, with what `to` goes from and what `by` adds to
  const bool from_zero = a.by && given == 1, from_base = a.to_only;
  const uint32_t count = given + (from_zero || from_base);
  const uint32_t shift = count - given;
  if (a.kind == Kind::Transform) {
    const StringView type = a.type.view();
    const auto value = [&](uint32_t i, Moves* m) {
      if (i < shift) return true;   // (nothing: for a scale that is 0 as well, it is added to)
      if (!m->read(type, a.texts[i - shift])) return false;
      Moves first;
      if (a.by && given == 2 && i == 1 && first.read(type, a.texts[0])) m->mix(first, 1, 1);
      return true;
    };
    List<double> distances(allocator_);
    if (a.mode == Mode::Paced) {
      double sum = 0;
      for (uint32_t i = 0; i < count; ++i) {
        Moves m, before;
        if (!value(i, &m) || (i > 0 && !value(i - 1, &before))) return;
        if (i > 0) m.mix(before, 1, -1), sum += fmath::sqrt(m.v[0] * m.v[0] + (type.equals("rotate") ? 0 : m.v[1] * m.v[1]));
        failed_ |= !distances.push_back(sum);
      }
      if (failed_) return;
    }
    uint32_t at;
    double part;
    segment(a, fraction, count, a.mode == Mode::Paced ? &distances : nullptr, &at, &part);
    Moves m, next, last;
    if (!value(at, &m)) return;
    if (at + 1 < count && part > 0 && value(at + 1, &next)) m.mix(next, 1 - part, part);
    if (a.accumulate && iteration > 0 && value(count - 1, &last)) m.mix(last, 1, iteration);
    if (from_zero && type.equals("scale")) m.v[0] += 1, m.v[1] += 1;
    bool ok = true;
    if (a.additive) ok = base_value(a, styles, &out.value) && out.value.push_back(' ');
    ok = ok && out.value.append(type) && out.value.push_back('(') && append_number(&out.value, m.v[0]);
    if (type.equals("translate") || type.equals("scale")) ok = ok && out.value.push_back(' ') && append_number(&out.value, m.v[1]);
    if (type.equals("rotate") && (m.v[1] != 0 || m.v[2] != 0)) ok = ok && out.value.push_back(' ') && append_number(&out.value, m.v[1]) && out.value.push_back(' ') && append_number(&out.value, m.v[2]);
    failed_ |= !ok || !out.value.push_back(')');
    keep(a.name.view().equals("transform") ? Place::Transform : Place::Attribute, a.name.view());
    return;
  }
  String base(allocator_);
  if (from_base || a.additive) failed_ |= !base_value(a, styles, &base);
  if (failed_) [[unlikely]] return;
  const auto text = [&](uint32_t i) { return i < shift ? base.view() : a.texts[i - shift]; };
  const Place place = a.property ? Place::Property : Place::Attribute;
  // colours, then whatever has numbers in it, then one after the other
  const auto mixed = [&](auto make) {
    using Kindly = decltype(make());
    Kindly first = make(), second = make();
    constexpr bool colors = __is_same(Kindly, Color);
    const auto read = [&](uint32_t i, Kindly* v) {
      if (i < shift && from_zero) {   // (nothing, in the shape of what is added)
        if (!v->read(text(shift))) return false;
        v->mix(*v, 0, 0);
        return true;
      }
      if (!v->read(text(i))) return false;
      if (a.by && given == 2 && i == 1) {
        Kindly start = make();
        if (!start.read(a.texts[0])) return false;
        if constexpr (!colors)
          if (!v->fits(&start)) return false;
        v->mix(start, 1, 1);
      }
      return true;
    };
    List<double> distances(allocator_);
    if (a.mode == Mode::Paced) {
      double sum = 0;
      for (uint32_t i = 0; i < count; ++i) {
        if (i > 0) {
          Kindly x = make(), y = make();
          if (!read(i - 1, &x) || !read(i, &y)) return false;
          if constexpr (colors) {
            x.mix(y, 1, -1);
            sum += fmath::sqrt(x.part[0] * x.part[0] + x.part[1] * x.part[1] + x.part[2] * x.part[2]);
          } else {
            if (!x.fits(&y)) return false;
            sum += x.distance(y);
          }
        }
        if (!distances.push_back(sum)) return false;
      }
    }
    uint32_t at;
    double part;
    segment(a, fraction, count, a.mode == Mode::Paced ? &distances : nullptr, &at, &part);
    if (!read(at, &first)) return false;
    if (at + 1 < count) {
      if (!read(at + 1, &second)) return false;
      if constexpr (!colors)
        if (!first.fits(&second)) return false;
      first.mix(second, 1 - part, part);
    }
    if (a.accumulate && iteration > 0) {
      Kindly last = make();
      if (!read(count - 1, &last)) return false;
      if constexpr (!colors)
        if (!first.fits(&last)) return false;
      first.mix(last, 1, iteration);
    }
    if (a.additive) {
      Kindly below = make();
      if (below.read(base.view())) {
        bool fits = true;
        if constexpr (!colors) fits = first.fits(&below);
        if (fits) first.mix(below, 1, 1);
      }
    }
    if constexpr (!colors)
      if (!first.has_numbers()) return false;
    return first.write(&out.value);
  };
  bool done = false;
  if (a.mode != Mode::Discrete || a.additive || a.accumulate) done = a.color ? mixed([] { return Color(); }) : mixed([this] { return Value(allocator_); });
  if (!done) {   // (nothing to mix: each has its turn)
    out.value.clear();
    uint32_t at = 0;
    if (a.mode == Mode::Discrete) {
      double part;
      segment(a, fraction, count, nullptr, &at, &part);
    } else if (a.key_times.count() == count && a.mode != Mode::Paced) {
      while (at + 1 < count && a.key_times[at + 1] <= fraction) ++at;
    } else {
      const double step = fraction * count;
      at = step >= count ? count - 1 : static_cast<uint32_t>(step);
    }
    if (from_zero) return;
    failed_ |= !out.value.assign(text(at));
  }
  keep(place, a.name.view());
}

const List<SvgMotion::Result>& SvgMotion::sample(ISvgStyles* styles) {
  results_.clear();
  // those that began later go before the others
  List<uint32_t> order(allocator_);
  for (uint32_t i = 0; i < animations_.count(); ++i) {
    if (!animations_[i]->shown) continue;
    uint64_t at = order.count();
    while (at > 0 && animations_[order[at - 1]]->begin > animations_[i]->begin) --at;
    failed_ |= !order.insert(at, i);
  }
  for (const uint32_t i : order.view())
    if (!failed_) sample_one(*animations_[i], styles);
  return results_;
}

// --- In the document ----------------------------------------------------------------------------------------------------------------

SvgMoment::SvgMoment(allocators::IAllocator& allocator, SvgMotion* motion, ISvgStyles* styles) : kept_(allocator) {
  if (!motion || motion->empty()) return;
  const List<SvgMotion::Result>& results = motion->sample(styles);
  if (styles)   // (their styles are worked out as they are, before anything is changed)
    for (const SvgMotion::Result& r : results) {
      Style ignored;
      (void)styles->svg_style(r.node, &ignored);
    }
  for (const SvgMotion::Result& r : results) {
    Kept k(allocator);
    k.node = r.node;
    if (r.place == SvgMotion::Place::Property) {
      k.property = k.was_there = true;
      if (!kept_.reserve(kept_.count() + 1)) [[unlikely]] return;
      String to(allocator);
      if (!to.assign(r.node->animated.view())) [[unlikely]] return;
      k.value = util::move(r.node->animated);   // (the text itself is kept, not a copy: others may look at it)
      r.node->animated = String(allocator);
      (void)kept_.push_back(util::move(k));
      (void)(to.push_back(';') && to.append(r.name.view()) && to.push_back(':') && to.append(r.value.view()));
      r.node->animated = util::move(to);
      continue;
    }
    const StringView name = r.place == SvgMotion::Place::Transform ? StringView("-transform") : r.name.view();
    if (!k.name.assign(name)) [[unlikely]] return;
    dom::Attribute* have = nullptr;
    for (dom::Attribute& at : r.node->attrs)
      if (at.name.view().equals(name)) have = &at;
    k.was_there = have != nullptr;
    String fresh_value(allocator);
    if (!fresh_value.assign(r.value.view()) || !kept_.reserve(kept_.count() + 1)) [[unlikely]] return;
    if (have) {
      k.value = util::move(have->value);
      have->value = util::move(fresh_value);
    } else {
      dom::Attribute fresh(allocator);
      fresh.value = util::move(fresh_value);
      if (fresh.name.assign(name)) (void)r.node->attrs.push_back(util::move(fresh));
    }
    (void)kept_.push_back(util::move(k));
  }
}

SvgMoment::~SvgMoment() {
  for (uint64_t i = kept_.count(); i > 0; --i) {
    Kept& k = kept_[i - 1];
    if (k.property) {
      k.node->animated = util::move(k.value);
      continue;
    }
    for (uint64_t at = k.node->attrs.count(); at > 0; --at) {
      dom::Attribute& a = k.node->attrs[at - 1];
      if (!a.name.view().equals(k.name.view())) continue;
      if (k.was_there) a.value = util::move(k.value);
      else (void)k.node->attrs.remove_at(at - 1);
      break;
    }
  }
}

}  // namespace browser
