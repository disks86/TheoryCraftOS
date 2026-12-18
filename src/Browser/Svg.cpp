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

#include "Browser/Svg.hpp"
#include "Browser/SvgMotion.hpp"
#include "Browser/CanvasText.hpp"
#include "Browser/Css.hpp"
#include "Browser/Objects.hpp"
#include "Browser/SvgFilter.hpp"
#include "Dom/HtmlBuilder.hpp"
#include "Dom/Form.hpp"
#include "Font/Utf8Decode.hpp"
#include "Math/FloatMath.hpp"
#include "Media/ImageCodecs.hpp"
#include "Paint/Gradients.hpp"
#include "Paint/Raster.hpp"

namespace browser {

Style derive_style(const Style& parent, const dom::Node* n, const StyleSheet& sheet);   // (RendererInternal.hpp has more names than fit here)

namespace {

constexpr double kPi = 3.14159265358979323846;

StringView attr(const dom::Node* n, const char* name) {
  StringView v;
  return dom::get_attribute(n, name, &v) ? v : StringView();
}

bool is_sep(char c) { return c == ' ' || c == ',' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

// The next whole number at or below one (of those that have such a thing).
double whole_below(double v) {
  if (!(v > -1e15 && v < 1e15)) return v;
  const double cut = static_cast<double>(static_cast<int64_t>(v));
  return cut > v ? cut - 1 : cut;
}

// Reads the number at the start of `s` from `*i` (a sign, digits, a point, an exponent); false if there is none.
bool read_number(StringView s, uint64_t* i, double* out) {
  uint64_t p = *i;
  while (p < s.size() && is_sep(s[p])) ++p;
  const uint64_t start = p;
  if (p < s.size() && (s[p] == '-' || s[p] == '+')) ++p;
  bool digits = false;
  while (p < s.size() && s[p] >= '0' && s[p] <= '9') ++p, digits = true;
  if (p < s.size() && s[p] == '.') {
    ++p;
    while (p < s.size() && s[p] >= '0' && s[p] <= '9') ++p, digits = true;
  }
  if (!digits) return false;
  if (p < s.size() && (s[p] == 'e' || s[p] == 'E') && p + 1 < s.size() && ((s[p + 1] >= '0' && s[p + 1] <= '9') || s[p + 1] == '-' || s[p + 1] == '+')) {
    ++p;
    if (s[p] == '-' || s[p] == '+') ++p;
    while (p < s.size() && s[p] >= '0' && s[p] <= '9') ++p;
  }
  StringView t = s.substr(start, p - start);
  if (t.starts_with('+')) t = t.substr(1);
  if (t.ends_with('.')) t = t.first(t.size() - 1);
  *i = p;
  return dom::parse_number(t, out);
}

// A length: a number with an optional unit (px, pt, em ... all taken as pixels, a percentage of `percent_of`).
bool read_length(StringView s, double percent_of, double* out) {
  s = s.trimmed();
  uint64_t i = 0;
  double v;
  if (!read_number(s, &i, &v)) return false;
  const StringView unit = s.substr(i).trimmed();
  if (unit.equals("%")) v = v * percent_of / 100;
  else if (unit.equals("pt")) v *= 4.0 / 3.0;
  else if (unit.equals("pc")) v *= 16;
  else if (unit.equals("in")) v *= 96;
  else if (unit.equals("cm")) v *= 96 / 2.54;
  else if (unit.equals("mm")) v *= 96 / 25.4;
  else if (unit.equals("em")) v *= 16;
  *out = v;
  return true;
}

// The id in url(#id), with or without quotes; empty if it is something else. `*rest`: what follows.
StringView reference_id(StringView v, StringView* rest = nullptr) {
  v = v.trimmed();
  if (v.size() < 5 || !v.first(4).equals_ignore_case("url(")) return StringView();
  const uint64_t close = v.find(')');
  if (close == StringView::npos) return StringView();
  StringView inner = v.substr(4, close - 4).trimmed();
  if (inner.size() >= 2 && (inner[0] == '\'' || inner[0] == '"')) inner = inner.substr(1, inner.size() - 2).trimmed();
  if (rest) *rest = v.substr(close + 1).trimmed();
  return inner.starts_with('#') ? inner.substr(1) : StringView();
}

StringView href_of(const dom::Node* n) {
  const StringView href = attr(n, "href").trimmed();
  return href.empty() ? attr(n, "xlink:href").trimmed() : href;
}

bool is_structure(StringView tag) { return tag.equals("g") || tag.equals("svg") || tag.equals("a") || tag.equals("switch"); }
// The elements that clip what goes out of them.
bool is_viewport(const dom::Node* n) { return n->is_tag("svg") || n->is_tag("symbol") || n->is_tag("marker") || n->is_tag("pattern"); }

bool read_view_box(const dom::Node* n, double (&v)[4]) {
  const StringView text = attr(n, "viewbox");
  uint64_t i = 0;
  for (double& part : v)
    if (!read_number(text, &i, &part)) return false;
  return v[2] > 0 && v[3] > 0;
}

// Where a viewBox goes in a viewport of w by h.
struct ViewMap {
  double sx = 1, sy = 1, tx = 0, ty = 0;
};
ViewMap fit_view(const double (&vb)[4], StringView aspect, double w, double h) {
  ViewMap m;
  m.sx = w / vb[2], m.sy = h / vb[3];
  if (aspect.starts_with("defer")) aspect = aspect.substr(5).trimmed();
  if (aspect.starts_with("none")) {
    m.tx = -vb[0] * m.sx, m.ty = -vb[1] * m.sy;
    return m;
  }
  m.sx = m.sy = aspect.contains("slice") ? (m.sx > m.sy ? m.sx : m.sy) : (m.sx < m.sy ? m.sx : m.sy);
  const double room_x = w - vb[2] * m.sx, room_y = h - vb[3] * m.sx;
  m.tx = -vb[0] * m.sx + (aspect.contains("xMin") ? 0 : aspect.contains("xMax") ? room_x : room_x / 2);
  m.ty = -vb[1] * m.sx + (aspect.contains("YMin") ? 0 : aspect.contains("YMax") ? room_y : room_y / 2);
  return m;
}

struct Paint {
  enum class Kind : uint8_t { None, Color, Url, Current };
  Kind kind = Kind::Color;
  uint32_t color = 0xFF000000u;   // (of Url: what is used where the address leads nowhere; 0: nothing is)
  String url;
  explicit Paint(allocators::IAllocator& a) : url(a) {}
  [[nodiscard]] bool assign(const Paint& p) {
    kind = p.kind, color = p.color;
    return url.assign(p.url.view());
  }
};

struct Look {
  explicit Look(allocators::IAllocator& a) : fill(a), stroke(a), families(a), features(a), variations(a), filter(a), clip_path(a), mask(a), marker_start(a), marker_mid(a), marker_end(a) { stroke.kind = Paint::Kind::None; }
  Paint fill, stroke;
  uint32_t color = 0xFF000000u;
  uint32_t stop_color = 0xFF000000u;   // (of a gradient's <stop>; not inherited)
  double stop_opacity = 1;
  double stroke_width = 1, opacity = 1, fill_opacity = 1, stroke_opacity = 1, miter = 4, dash_offset = 0, font_size = 16;
  uint8_t cap = 0, join = 0, anchor = 0;
  bool even_odd = false, italic = false, hidden = false;
  uint16_t weight = 400;
  String families;                     // font-family; "": the default
  String features, variations;         // font-feature-settings and font-variation-settings
  uint32_t variant = 0;                // font-variant (variant::k* bits)
  uint16_t stretch = 100;
  font::FontKerning kerning = font::FontKerning::Auto;
  // Of filters. (filter, flood-... and lighting-color are not inherited.)
  String filter;                       // "": none
  uint32_t flood_color = 0xFF000000u, lighting_color = 0xFFFFFFFFu;
  double flood_opacity = 1;
  bool linear_filters = true;          // color-interpolation-filters
  // Of clips, masks and markers. (clip-path, mask, mask-type and overflow are not inherited.)
  String clip_path, mask;              // "": none
  String marker_start, marker_mid, marker_end;   // ids
  bool clip_even_odd = false, linear_mask = false, alpha_mask = false, overflow_shows = false, pixelated = false;
  uint8_t paint_order[3] = {0, 1, 2};  // 0 the fill, 1 the stroke, 2 the markers
  // Of text.
  enum class Baseline : uint8_t { Alphabetic, Top, Hanging, Middle, Central, Bottom };
  Baseline baseline = Baseline::Alphabetic;
  bool keep_space = false;             // white-space: pre, or xml:space="preserve"
  double letter_spacing = 0, word_spacing = 0;
  double raised = 0;                   // baseline-shift of the element and the ones around it, in pixels ...
  double own_shift = 0;                // ... and of itself: pixels, or (shift_lines) lines of its font
  bool shift_lines = false;
  double dash[8];
  uint32_t dash_count = 0;
  // pointer-events: what of it the pointer meets, and whether it has to be painted for that.
  enum class Meets : uint8_t { Nothing, Painted, Fill, Stroke, All };
  Meets meets = Meets::Painted;
  bool meets_hidden = false;
  // Of itself alone: what the CSS properties say of its place.
  bool moves = false;                  // one of transform, translate, rotate and scale does something ...
  bool transform_said = false;         // ... and transform takes the place of the attribute, even when it is none
  enum class TransformBox : uint8_t { View, Fill, Stroke };
  TransformBox transform_box = TransformBox::View;
  AxisPos origin_x, origin_y;          // (the corner of the box, where nothing is said)
};

class BoxEffect;

class SvgDrawer final : private ISvgFilterHost {
 public:
  // Fills `out` with what these values of an HTML element's style do. False if memory ran out.
  [[nodiscard]] bool box_effect(const dom::Node* element, const Style& style, const StyleSheet& sheet, const paint::EffectBoxes& boxes, const paint::IRect& drawn, BoxEffect* out);

  SvgDrawer(CanvasBitmap& bitmap, const dom::Node* root, ISvgStyles* styles, ICanvasFonts* fonts)
      : bitmap_(&bitmap), root_(root), styles_(styles), glyphs_(fonts), fonts_(fonts ? fonts->canvas_fonts() : nullptr), a_(root->owner->allocator()), pattern_cache_(a_) {}

  void set_pictures(ISvgPictures* pictures) { pictures_ = pictures; }
  void set_parts(ISvgParts* parts) { part_pictures_ = parts; }
  void set_nesting(uint32_t nesting) { nesting_ = nesting; }

  bool outline(const dom::Node* shape, StringView d, List<CanvasPoint>* points, List<uint32_t>* corners) {
    Path path(a_);
    Box box;
    Knots knots(a_);
    if (!d.empty()) path_data(d, &path, &box, &knots);
    else if (!shape_path(shape, shape->name.view(), &path, &box, &knots)) return ok_;
    List<Path::Sub> subs(a_);
    if (!knots.ok || path.failed() || !path.flatten(Transform::Identity(), points, &subs)) [[unlikely]] return false;
    // (each corner is one of the points, in their order)
    uint64_t at = 0;
    for (const Knot& k : knots.list) {
      uint64_t found = at;
      const auto off = [&](const CanvasPoint& p) { return (p.x - k.x) * (p.x - k.x) + (p.y - k.y) * (p.y - k.y) > 1e-9; };
      while (found < points->count() && off((*points)[found])) ++found;
      if (found == points->count()) continue;
      if (!corners->push_back(static_cast<uint32_t>(found))) [[unlikely]] return false;
      at = found + 1;
    }
    return true;
  }

  // Draws nothing: looks for the elements that are at the first pixel of the bitmap, those further back first.
  [[nodiscard]] bool look(const dom::Node* svg, List<uint32_t>* found) {
    probed_ = found;
    (void)draw(svg);
    probed_ = nullptr;
    return ok_;
  }

  // Draws nothing: finds out where an element is.
  [[nodiscard]] bool locate(const dom::Node* svg, const dom::Node* element, SvgPlace* place) {
    place_ = place;
    sought_ = element;
    while (sought_->parent && (sought_->is_tag("tspan") || sought_->is_tag("textpath"))) sought_ = sought_->parent;   // (a part of a text has no user space of its own)
    part_ = sought_ == element ? 0 : element->serial;
    located_ = false;
    keep_matrix(Transform::Identity(), place->viewport);
    if (sought_ == svg) {
      Look outside(a_);
      bool none;
      const Look s = style_of(svg, outside, &none);
      if (!none) take_place(svg, "g", s, 0);   // (it is measured like a group: its own viewport is there already)
    } else {
      (void)draw(svg);
    }
    sought_ = nullptr;
    return ok_ && located_;
  }

  // Draws nothing: finds the pieces of the page in the drawing.
  [[nodiscard]] bool gather(const dom::Node* svg, List<DrawingPart>* found) {
    parts_ = found;
    Look outside(a_);
    bool none;
    const bool shows = style_of(svg, outside, &none).overflow_shows;
    (void)draw(svg);
    parts_ = nullptr;
    for (DrawingPart& p : *found) p.drawing_clips = !shows;
    return ok_;
  }

  bool draw(const dom::Node* svg) {
    Look outside(a_);
    if (styles_) inherit(svg, &outside);
    bool none;
    const Look s = style_of(svg, outside, &none);   // (whether it shows, and its opacity, are up to the box it is in)
    for (const dom::Node* c = svg->first_child; c && ok_; c = c->next) node(c, s, 0);
    return ok_;
  }

 private:
  struct Box {
    double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
    void add(double x, double y) {
      if (x < x0) x0 = x;
      if (y < y0) y0 = y;
      if (x > x1) x1 = x;
      if (y > y1) y1 = y;
    }
    bool empty() const { return x1 < x0; }
  };

  [[nodiscard]] bool copy_filter(const dom::Node* filter, const FilterBox& region, BoxEffect* out, const dom::Node** copied);

  // --- Look
  // A length in text, where em is the size of its font.
  static bool text_length(StringView s, double percent_of, double font_size, double* out) {
    s = s.trimmed();
    if (!read_length(s, percent_of, out)) return false;
    if (s.ends_with("em") && !s.ends_with("rem")) *out *= font_size / 16;
    else if (s.ends_with("ex") || s.ends_with("ch")) *out *= font_size / 2;
    return true;
  }

  bool paint_value(StringView v, Paint* p, const Look& base) {
    v = v.trimmed();
    if (v.empty() || v.equals_ignore_case("inherit")) return false;
    if (v.equals_ignore_case("none")) {
      p->kind = Paint::Kind::None;
      return true;
    }
    if (v.equals_ignore_case("currentcolor")) {
      p->kind = Paint::Kind::Color;
      p->color = base.color;
      return true;
    }
    if (v.equals_ignore_case("context-fill") || v.equals_ignore_case("context-stroke")) {   // (in a marker: how the shape it is on is painted)
      p->kind = Paint::Kind::None;
      if (context_) ok_ &= p->assign(v.equals_ignore_case("context-fill") ? context_->fill : context_->stroke);
      return true;
    }
    if (v.size() >= 4 && v.first(4).equals_ignore_case("url(")) {
      StringView rest;
      const StringView id = reference_id(v, &rest);
      uint32_t fallback = 0;
      if (rest.equals_ignore_case("currentcolor")) fallback = base.color;
      else if (!rest.empty() && !parse_css_color_alpha(rest, &fallback)) fallback = 0;
      p->kind = Paint::Kind::Url;
      p->color = fallback;
      ok_ &= p->url.assign(id);
      return true;
    }
    uint32_t c;
    if (parse_css_color_alpha(v, &c)) {
      p->kind = Paint::Kind::Color;
      p->color = c;
      return true;
    }
    return false;
  }

  static bool number_value(StringView v, double* out) {
    v = v.trimmed();
    uint64_t i = 0;
    double d;
    if (!read_number(v, &i, &d)) return false;
    if (v.substr(i).trimmed().equals("%")) d /= 100;
    *out = d;
    return true;
  }

  void property(Look* s, StringView name, StringView v) {
    v = v.trimmed();
    if (name.equals("fill")) paint_value(v, &s->fill, *s);
    else if (name.equals("stroke")) paint_value(v, &s->stroke, *s);
    else if (name.equals("color")) {
      uint32_t c;
      if (parse_css_color_alpha(v, &c)) s->color = c;
    } else if (name.equals("stop-color")) {
      uint32_t c;
      if (v.equals_ignore_case("currentcolor")) s->stop_color = s->color;
      else if (parse_css_color_alpha(v, &c)) s->stop_color = c;
    } else if (name.equals("stop-opacity")) {
      number_value(v, &s->stop_opacity);
    } else if (name.equals("filter")) {
      if (v.equals_ignore_case("none")) s->filter.clear();
      else (void)s->filter.assign(v);
    } else if (name.equals("clip-path") || name.equals("mask")) {
      String& to = name.equals("mask") ? s->mask : s->clip_path;
      if (v.equals_ignore_case("none")) to.clear();
      else (void)to.assign(v);
    } else if (name.equals("transform")) {
      s->transform_said = true;
    } else if (name.equals("transform-origin")) {
      AxisPos x, y;
      uint64_t last = v.size();   // (a third length is how far away it is: nothing for a drawing)
      uint64_t at = 0;
      double numbers[2];
      if (read_number(v, &at, &numbers[0]) && read_number(v, &at, &numbers[1]) && at == v.size()) {   // (an attribute has no need of units)
        s->origin_x = {0, static_cast<int32_t>((numbers[0] > 1e6 ? 1e6 : numbers[0] > -1e6 ? numbers[0] : -1e6) * 100)}, s->origin_y = {0, static_cast<int32_t>((numbers[1] > 1e6 ? 1e6 : numbers[1] > -1e6 ? numbers[1] : -1e6) * 100)};
        return;
      }
      while (last > 0 && v[last - 1] != ' ') --last;
      if (StyleSheet::parse_transform_origin(v, &x, &y) || (last > 0 && StyleSheet::parse_transform_origin(v.first(last), &x, &y))) s->origin_x = x, s->origin_y = y;
    } else if (name.equals("transform-box")) {
      using TransformBox = Look::TransformBox;
      s->transform_box = v.equals("fill-box") || v.equals("content-box") ? TransformBox::Fill : v.equals("stroke-box") || v.equals("border-box") ? TransformBox::Stroke : TransformBox::View;
    } else if (name.equals("clip-rule")) {
      s->clip_even_odd = v.equals("evenodd");
    } else if (name.equals("mask-type")) {
      s->alpha_mask = v.equals("alpha");
    } else if (name.equals("color-interpolation")) {
      s->linear_mask = v.equals_ignore_case("linearrgb");
    } else if (name.equals("overflow")) {
      s->overflow_shows = v.equals("visible") || v.equals("auto");
    } else if (name.equals("image-rendering")) {
      s->pixelated = v.equals("pixelated") || v.equals("crisp-edges") || v.equals("optimizeSpeed");
    } else if (name.equals("marker") || name.equals("marker-start") || name.equals("marker-mid") || name.equals("marker-end")) {
      const StringView id = reference_id(v);   // (none, or anything else: no marker)
      if (!name.equals("marker-mid") && !name.equals("marker-end")) (void)s->marker_start.assign(id);
      if (!name.equals("marker-start") && !name.equals("marker-end")) (void)s->marker_mid.assign(id);
      if (!name.equals("marker-start") && !name.equals("marker-mid")) (void)s->marker_end.assign(id);
    } else if (name.equals("paint-order")) {
      // the ones it names, then the others as they always come
      uint8_t order[6];
      uint32_t count = 0;
      static constexpr StringView kOrder[] = {"fill", "stroke", "markers"};
      for (uint64_t i = 0; i < v.size() && count < 3;) {
        while (i < v.size() && is_sep(v[i])) ++i;
        const uint64_t start = i;
        while (i < v.size() && !is_sep(v[i])) ++i;
        for (uint8_t k = 0; k < 3; ++k)
          if (v.substr(start, i - start).equals(kOrder[k])) order[count++] = k;
      }
      for (uint8_t k = 0; k < 3; ++k) order[count++] = k;
      uint32_t kept = 0;
      for (uint32_t i = 0; i < count && kept < 3; ++i) {
        bool had = false;
        for (uint32_t k = 0; k < kept; ++k) had = had || s->paint_order[k] == order[i];
        if (!had) s->paint_order[kept++] = order[i];
      }
    } else if (name.equals("flood-color") || name.equals("lighting-color")) {
      uint32_t c = s->color;
      if (v.equals_ignore_case("currentcolor") || parse_css_color_alpha(v, &c)) (name.equals("flood-color") ? s->flood_color : s->lighting_color) = c;
    } else if (name.equals("flood-opacity")) {
      number_value(v, &s->flood_opacity);
    } else if (name.equals("color-interpolation-filters")) {
      s->linear_filters = !v.equals_ignore_case("srgb");
    } else if (name.equals("dominant-baseline") || name.equals("alignment-baseline")) {
      using Baseline = Look::Baseline;
      static constexpr struct {
        StringView name;
        Baseline baseline;
      } kBaselines[] = {{"auto", Baseline::Alphabetic}, {"alphabetic", Baseline::Alphabetic}, {"baseline", Baseline::Alphabetic}, {"middle", Baseline::Middle}, {"central", Baseline::Central},
                        {"mathematical", Baseline::Central}, {"hanging", Baseline::Hanging}, {"text-before-edge", Baseline::Top}, {"before-edge", Baseline::Top}, {"text-top", Baseline::Top},
                        {"top", Baseline::Top}, {"text-after-edge", Baseline::Bottom}, {"after-edge", Baseline::Bottom}, {"text-bottom", Baseline::Bottom}, {"bottom", Baseline::Bottom},
                        {"ideographic", Baseline::Bottom}};
      for (const auto& b : kBaselines)
        if (v.equals_ignore_case(b.name)) s->baseline = b.baseline;
    } else if (name.equals("baseline-shift")) {
      double d = 0;
      s->shift_lines = v.equals("sub") || v.equals("super");
      if (s->shift_lines) s->own_shift = v.equals("super") ? 0.5 : -0.5;
      else s->own_shift = text_length(v, s->font_size, s->font_size, &d) ? d : 0;
    } else if (name.equals("letter-spacing") || name.equals("word-spacing")) {
      double d = 0;
      if (!v.equals("normal") && !text_length(v, s->font_size, s->font_size, &d)) return;
      (name.equals("letter-spacing") ? s->letter_spacing : s->word_spacing) = d;
    } else if (name.equals("white-space")) {
      s->keep_space = v.starts_with("pre") && !v.equals("pre-line");
    } else if (name.equals("xml:space")) {
      s->keep_space = v.equals("preserve");
    } else if (name.equals("stroke-width")) {
      double d;
      if (read_length(v, 100, &d) && d >= 0) s->stroke_width = d;
    } else if (name.equals("opacity")) {
      number_value(v, &s->opacity);
    } else if (name.equals("fill-opacity")) {
      number_value(v, &s->fill_opacity);
    } else if (name.equals("stroke-opacity")) {
      number_value(v, &s->stroke_opacity);
    } else if (name.equals("stroke-miterlimit")) {
      number_value(v, &s->miter);
    } else if (name.equals("stroke-dashoffset")) {
      read_length(v, 100, &s->dash_offset);
    } else if (name.equals("stroke-linecap")) {
      s->cap = v.equals("round") ? 1 : v.equals("square") ? 2 : 0;
    } else if (name.equals("stroke-linejoin")) {
      s->join = v.equals("round") ? 1 : v.equals("bevel") ? 2 : 0;
    } else if (name.equals("fill-rule")) {
      s->even_odd = v.equals("evenodd");
    } else if (name.equals("stroke-dasharray")) {
      s->dash_count = 0;
      uint64_t i = 0;
      double d;
      while (s->dash_count < 8 && read_number(v, &i, &d)) s->dash[s->dash_count++] = d < 0 ? 0 : d;
      if (s->dash_count & 1) {   // (an odd list is repeated)
        for (uint32_t k = 0; k < s->dash_count && s->dash_count + k < 8; ++k) s->dash[s->dash_count + k] = s->dash[k];
        s->dash_count = s->dash_count * 2 > 8 ? 8 : s->dash_count * 2;
      }
    } else if (name.equals("font-size")) {
      double d;
      if (read_length(v, 16, &d) && d > 0) s->font_size = d;
    } else if (name.equals("font-weight")) {
      uint64_t number = 0;
      if (v.equals("bold") || v.equals("bolder")) s->weight = 700;
      else if (v.equals("normal")) s->weight = 400;
      else if (v.equals("lighter")) s->weight = 300;
      else if (v.parse_uint(&number) && number >= 1 && number <= 1000) s->weight = static_cast<uint16_t>(number);
    } else if (name.equals("font-family")) {
      (void)s->families.assign(v);
    } else if (name.equals("font")) {
      CanvasFontSpec font;
      if (!parse_canvas_font(v, s->font_size, &font)) return;
      s->font_size = font.size, s->weight = font.weight, s->italic = font.italic;
      (void)s->families.assign(font.families);
    } else if (name.equals("font-feature-settings")) {
      List<font::FontFeature> read(a_);
      if (font::parse_feature_settings(v, &read)) (void)s->features.assign(read.empty() ? StringView() : v);
    } else if (name.equals("font-variation-settings")) {
      List<font::FontVariation> read(a_);
      if (font::parse_variation_settings(v, &read)) (void)s->variations.assign(read.empty() ? StringView() : v);
    } else if (name.equals("font-kerning")) {
      s->kerning = v.equals("none") ? font::FontKerning::None : v.equals("normal") ? font::FontKerning::Normal : font::FontKerning::Auto;
    } else if (name.equals("font-variant")) {
      (void)StyleSheet::font_variant_of(v, &s->variant);
    } else if (name.equals("font-stretch")) {
      (void)StyleSheet::font_stretch_of(v, &s->stretch);
    } else if (name.equals("font-style")) {
      s->italic = v.starts_with("italic") || v.starts_with("oblique");
    } else if (name.equals("text-anchor")) {
      s->anchor = v.equals("middle") ? 1 : v.equals("end") ? 2 : 0;
    } else if (name.equals("pointer-events")) {
      using Meets = Look::Meets;
      s->meets_hidden = v.equals_ignore_case("painted") || v.equals_ignore_case("fill") || v.equals_ignore_case("stroke") || v.equals_ignore_case("all");
      s->meets = v.equals_ignore_case("none") ? Meets::Nothing
                 : v.equals_ignore_case("fill") || v.equals_ignore_case("visiblefill") ? Meets::Fill
                 : v.equals_ignore_case("stroke") || v.equals_ignore_case("visiblestroke") ? Meets::Stroke
                 : v.equals_ignore_case("all") || v.equals_ignore_case("visible") ? Meets::All : Meets::Painted;
    } else if (name.equals("display")) {
      if (v.equals("none")) s->hidden = true;
    } else if (name.equals("visibility")) {
      s->hidden = v.equals("hidden") || v.equals("collapse");
    }
  }

  // Takes the declarations that apply to an element, `color` in a round of its own.
  struct Styling {
    SvgDrawer& drawer;
    Look& look;
    const Look& parent;
    bool& display_none;
    bool color;
    static void declared(void* context, StringView name, StringView value) {
      Styling& t = *static_cast<Styling*>(context);
      if (t.color != name.equals("color")) return;
      if (value.equals_ignore_case("inherit")) t.drawer.copy_property(&t.look, name, t.parent);
      else if (name.equals("display")) t.display_none = value.equals_ignore_case("none");
      else t.drawer.property(&t.look, name, value);
    }
  };

  static void copy_property(Look* s, StringView name, const Look& from) {
    const auto paint = [](Paint* to, const Paint& p) { (void)to->assign(p); };
    if (name.equals("fill")) paint(&s->fill, from.fill);
    else if (name.equals("stroke")) paint(&s->stroke, from.stroke);
    else if (name.equals("color")) s->color = from.color;
    else if (name.equals("stroke-width")) s->stroke_width = from.stroke_width;
    else if (name.equals("opacity")) s->opacity = from.opacity;
    else if (name.equals("fill-opacity")) s->fill_opacity = from.fill_opacity;
    else if (name.equals("stroke-opacity")) s->stroke_opacity = from.stroke_opacity;
    else if (name.equals("font-size")) s->font_size = from.font_size;
    else if (name.equals("font-family")) (void)s->families.assign(from.families);
    else if (name.equals("font-weight")) s->weight = from.weight;
    else if (name.equals("font-style")) s->italic = from.italic;
    else if (name.equals("font-feature-settings")) (void)s->features.assign(from.features);
    else if (name.equals("font-variation-settings")) (void)s->variations.assign(from.variations);
    else if (name.equals("font-kerning")) s->kerning = from.kerning;
    else if (name.equals("font-variant")) s->variant = from.variant;
    else if (name.equals("font-stretch")) s->stretch = from.stretch;
    else if (name.equals("font")) s->font_size = from.font_size, s->weight = from.weight, s->italic = from.italic, (void)s->families.assign(from.families);
    else if (name.equals("visibility")) s->hidden = from.hidden;
    else if (name.equals("pointer-events")) s->meets = from.meets, s->meets_hidden = from.meets_hidden;
    else if (name.equals("filter")) (void)s->filter.assign(from.filter);
    else if (name.equals("clip-path")) (void)s->clip_path.assign(from.clip_path);
    else if (name.equals("mask")) (void)s->mask.assign(from.mask);
    else if (name.equals("mask-type")) s->alpha_mask = from.alpha_mask;
    else if (name.equals("clip-rule")) s->clip_even_odd = from.clip_even_odd;
    else if (name.equals("transform")) s->transform_said = true;
    else if (name.equals("transform-origin")) s->origin_x = from.origin_x, s->origin_y = from.origin_y;
    else if (name.equals("transform-box")) s->transform_box = from.transform_box;
    else if (name.equals("color-interpolation")) s->linear_mask = from.linear_mask;
    else if (name.equals("overflow")) s->overflow_shows = from.overflow_shows;
    else if (name.equals("image-rendering")) s->pixelated = from.pixelated;
    else if (name.equals("paint-order")) for (uint32_t i = 0; i < 3; ++i) s->paint_order[i] = from.paint_order[i];
    else if (name.equals("marker")) (void)s->marker_start.assign(from.marker_start), (void)s->marker_mid.assign(from.marker_mid), (void)s->marker_end.assign(from.marker_end);
    else if (name.equals("marker-start")) (void)s->marker_start.assign(from.marker_start);
    else if (name.equals("marker-mid")) (void)s->marker_mid.assign(from.marker_mid);
    else if (name.equals("marker-end")) (void)s->marker_end.assign(from.marker_end);
    else if (name.equals("flood-color")) s->flood_color = from.flood_color;
    else if (name.equals("flood-opacity")) s->flood_opacity = from.flood_opacity;
    else if (name.equals("lighting-color")) s->lighting_color = from.lighting_color;
    else if (name.equals("color-interpolation-filters")) s->linear_filters = from.linear_filters;
    else if (name.equals("dominant-baseline")) s->baseline = from.baseline;
    else if (name.equals("letter-spacing")) s->letter_spacing = from.letter_spacing;
    else if (name.equals("word-spacing")) s->word_spacing = from.word_spacing;
    else if (name.equals("white-space")) s->keep_space = from.keep_space;
  }

  // What the <svg> takes from the page it is in: the colour and font of its box, and fill and the like where a rule gives them to an element around it.
  void inherit(const dom::Node* svg, Look* s) {
    browser::Style own;
    if (styles_->svg_style(svg, &own)) {
      s->color = own.color_argb_set ? own.color_argb : own.color ? own.color : 0xFF000000u;
      if (own.font_px > 0) s->font_size = own.font_px;
      s->weight = own.font_weight ? own.font_weight : own.bold ? 700 : 400;
      s->italic = own.italic;
      (void)s->families.assign(styles_->svg_sheet().text(own.font_family));
      (void)s->features.assign(styles_->svg_sheet().text(own.font_features));
      (void)s->variations.assign(styles_->svg_sheet().text(own.font_variations));
      s->variant = own.font_variant, s->kerning = own.font_kerning;
      if (own.font_stretch_x10 >= 10) s->stretch = static_cast<uint16_t>(own.font_stretch_x10 / 10);
    }
    constexpr uint32_t kDeepest = 64;
    const dom::Node* around[kDeepest];
    uint32_t count = 0;
    for (const dom::Node* n = svg->parent; n && n->is_element() && count < kDeepest; n = n->parent) around[count++] = n;
    struct Outer {
      SvgDrawer& drawer;
      Look& look;
    } outer{*this, *s};
    while (count > 0) {
      const dom::Node* n = around[--count];
      browser::Style style;
      if (!styles_->svg_style(n, &style)) continue;
      styles_->svg_sheet().each_svg_declaration(n, attr(n, "style"), style, &outer, [](void* context, StringView name, StringView value) {
        Outer& o = *static_cast<Outer*>(context);
        if (name.starts_with("fill") || name.starts_with("stroke") || name.equals("text-anchor")) o.drawer.property(&o.look, name, value);
      });
    }
  }

  // The style of an element: the parent's, then the presentation attributes, then the style sheets and the style attribute.
  Look style_of(const dom::Node* n, const Look& parent, bool* display_none) {
    Look s = copy(parent);
    s.opacity = 1;   // (opacity is not inherited: it is applied where it is set)
    static const char* const kNames[] = {"fill", "stroke", "color", "stroke-width", "opacity", "fill-opacity", "stroke-opacity", "stroke-miterlimit", "stroke-dashoffset",
                                         "stroke-linecap", "stroke-linejoin", "fill-rule", "stroke-dasharray", "font-size", "font-weight", "font-style", "font-family", "text-anchor", "visibility", "stop-color", "stop-opacity",
                                         "filter", "flood-color", "flood-opacity", "lighting-color", "color-interpolation-filters", "dominant-baseline", "alignment-baseline", "baseline-shift",
                                         "letter-spacing", "word-spacing", "xml:space", "clip-path", "clip-rule", "mask", "mask-type", "color-interpolation", "overflow", "image-rendering", "marker-start", "marker-mid",
                                         "marker-end", "paint-order", "font-kerning", "font-variant", "font-stretch", "font-feature-settings", "font-variation-settings", "transform-origin", "transform-box", "pointer-events"};
    // (color first: currentColor is read through it)
    StringView v;
    if (dom::get_attribute(n, "color", &v)) property(&s, "color", v);
    for (const char* name : kNames)
      if (dom::get_attribute(n, name, &v)) property(&s, name, v);
    *display_none = false;
    if (dom::get_attribute(n, "display", &v) && v.trimmed().equals("none")) *display_none = true;
    Styling styling{*this, s, parent, *display_none, false};
    StringView css;
    const bool has_css = dom::get_attribute(n, "style", &css);
    for (const bool color : {true, false}) {   // (color first again)
      styling.color = color;
      browser::Style computed;
      if (styles_ && styles_->svg_style(n, &computed)) {
        styles_->svg_sheet().each_svg_declaration(n, css, computed, &styling, &Styling::declared);
        s.moves = !computed.transform_value.empty() || !computed.translate.empty() || !computed.rotate.empty() || !computed.scale.empty();
        continue;
      }
      for (const StringView text : {has_css ? css : StringView(), n->animated.view()}) {
      uint64_t i = 0;
      while (i < text.size()) {
        uint64_t end = text.find(';', i);
        if (end == StringView::npos) end = text.size();
        const StringView decl = text.substr(i, end - i);
        const uint64_t colon = decl.find(':');
        if (colon != StringView::npos) {
          StringView value = decl.substr(colon + 1).trimmed();
          const uint64_t important = value.find('!');
          if (important != StringView::npos) value = value.first(important).trimmed();
          Styling::declared(&styling, decl.first(colon).trimmed(), value);
        }
        i = end + 1;
      }
      }
    }
    double line = s.font_size;
    if (s.shift_lines && fonts_) {
      const font::ScaledMetrics m = fonts_->metrics(font_of(s));
      line = static_cast<double>(m.ascent + m.descent) / font::kFixedOne;
    }
    s.raised = parent.raised + s.own_shift * (s.shift_lines ? line : 1);
    return s;
  }

  Look copy(const Look& p) {
    Look s(a_);
    ok_ &= s.fill.assign(p.fill) && s.stroke.assign(p.stroke);
    s.color = p.color;
    s.stroke_width = p.stroke_width;
    s.opacity = p.opacity;
    s.fill_opacity = p.fill_opacity;
    s.stroke_opacity = p.stroke_opacity;
    s.miter = p.miter;
    s.dash_offset = p.dash_offset;
    s.font_size = p.font_size;
    s.cap = p.cap;
    s.join = p.join;
    s.anchor = p.anchor;
    s.even_odd = p.even_odd;
    s.weight = p.weight;
    s.italic = p.italic;
    (void)s.families.assign(p.families);
    (void)s.features.assign(p.features);
    (void)s.variations.assign(p.variations);
    s.variant = p.variant;
    s.stretch = p.stretch;
    s.kerning = p.kerning;
    s.hidden = p.hidden;
    s.meets = p.meets;
    s.meets_hidden = p.meets_hidden;
    s.linear_filters = p.linear_filters;
    (void)s.marker_start.assign(p.marker_start);
    (void)s.marker_mid.assign(p.marker_mid);
    (void)s.marker_end.assign(p.marker_end);
    s.clip_even_odd = p.clip_even_odd;
    s.linear_mask = p.linear_mask;
    s.pixelated = p.pixelated;
    for (uint32_t i = 0; i < 3; ++i) s.paint_order[i] = p.paint_order[i];
    s.baseline = p.baseline;
    s.keep_space = p.keep_space;
    s.letter_spacing = p.letter_spacing;
    s.word_spacing = p.word_spacing;
    s.raised = p.raised;
    s.dash_count = p.dash_count;
    for (uint32_t i = 0; i < 8; ++i) s.dash[i] = p.dash[i];
    return s;
  }

  // --- Paint (colours and gradients)
  const dom::Node* by_id(StringView id) const { return root_->owner->element_by_id(id); }

  static uint32_t with_alpha(uint32_t color, double alpha) {
    double a = ((color >> 24) & 255) * (alpha < 0 ? 0 : alpha > 1 ? 1 : alpha);
    return (static_cast<uint32_t>(a + 0.5) << 24) | (color & 0x00FFFFFFu);
  }

  // The attribute of a gradient or pattern, its own or that of the one its address leads to.
  StringView inherited_attr(const dom::Node* n, const char* name) const {
    const bool pattern = n->is_tag("pattern");
    for (int hops = 0; hops < 8 && n; ++hops) {
      StringView v;
      if (dom::get_attribute(n, name, &v)) return v.trimmed();
      n = next_template(n, pattern);
    }
    return StringView();
  }
  const dom::Node* next_template(const dom::Node* n, bool pattern) const {
    const StringView href = href_of(n);
    const dom::Node* next = href.starts_with('#') ? by_id(href.substr(1)) : nullptr;
    return next && (pattern ? next->is_tag("pattern") : next->is_tag("lineargradient") || next->is_tag("radialgradient")) ? next : nullptr;
  }
  // `m` and what comes after it: from the space of a paint to the user space. The paint then is in a space of its own. False if that is squashed flat.
  [[nodiscard]] static bool place_paint(const Transform& m, CanvasPaint* out) {
    out->placed = true;
    return transform_invert(m, &out->to_own);
  }

  // Fills `out` for a gradient element, for a shape with that `box`. False if nothing is to be drawn.
  bool gradient(const dom::Node* g, const Box& box, CanvasPaint* out, double opacity, const Look& style) {
    const bool user = inherited_attr(g, "gradientunits").equals("userSpaceOnUse");
    const double bw = box.empty() ? 0 : box.x1 - box.x0, bh = box.empty() ? 0 : box.y1 - box.y0;
    if (!user && (!(bw > 0) || !(bh > 0))) return false;
    const double diagonal = fmath::sqrt((view_w_ * view_w_ + view_h_ * view_h_) / 2);
    // a place or length: of the view (its units, or a percentage of it), or a fraction of the box
    const auto number = [&](const char* name, double fallback, double whole) {
      const StringView v = inherited_attr(g, name);
      double d;
      if (user) return read_length(v, whole, &d) ? d : fallback * whole;
      return number_value(v, &d) ? d : fallback;
    };
    const Transform own = read_transform(inherited_attr(g, "gradienttransform"));
    if (!place_paint(user ? own : transform_times(make_transform(bw, 0, 0, bh, box.x0, box.y0), own), out)) return false;
    const StringView spread = inherited_attr(g, "spreadmethod");
    out->spread = spread.equals("reflect") ? CanvasPaint::Spread::Reflect : spread.equals("repeat") ? CanvasPaint::Spread::Repeat : CanvasPaint::Spread::Pad;
    // the stops: its own, else those of the gradient it points to
    const dom::Node* source = g;
    for (int hops = 0; hops < 8 && source; ++hops) {
      bool any = false;
      for (const dom::Node* c = source->first_child; c; c = c->next) any = any || c->is_tag("stop");
      if (any) break;
      source = next_template(source, false);
    }
    if (!source) return false;
    double last = 0;
    uint32_t last_color = 0;
    for (const dom::Node* c = source->first_child; c; c = c->next) {
      if (!c->is_tag("stop")) continue;
      bool none;
      const Look ss = style_of(c, style, &none);
      double offset = 0;
      number_value(attr(c, "offset"), &offset);
      offset = offset < last ? last : offset > 1 ? 1 : offset;
      last = offset;
      last_color = with_alpha(ss.stop_color, ss.stop_opacity * opacity);
      out->add_stop(offset, last_color);
    }
    if (out->stop_count == 0) return false;
    bool flat;   // (no way from the first stop to the last: the last colour is everywhere)
    if (g->is_tag("lineargradient")) {
      out->kind = CanvasPaint::Kind::Linear;
      out->x0 = number("x1", 0, view_w_), out->y0 = number("y1", 0, view_h_);
      out->x1 = number("x2", 1, view_w_), out->y1 = number("y2", 0, view_h_);
      flat = out->x0 == out->x1 && out->y0 == out->y1;
    } else {
      out->kind = CanvasPaint::Kind::Radial;
      out->x1 = number("cx", 0.5, view_w_), out->y1 = number("cy", 0.5, view_h_), out->r1 = number("r", 0.5, diagonal);
      const double r0 = number("fr", 0, diagonal);
      out->x0 = inherited_attr(g, "fx").empty() ? out->x1 : number("fx", 0.5, view_w_);
      out->y0 = inherited_attr(g, "fy").empty() ? out->y1 : number("fy", 0.5, view_h_);
      out->r0 = r0 > 0 ? r0 : 0;
      flat = !(out->r1 > 0);
      // a focus outside of the circle is moved to its edge
      const double dx = out->x0 - out->x1, dy = out->y0 - out->y1, away = fmath::sqrt(dx * dx + dy * dy), most = out->r1 * 0.999;
      if (!flat && away > most) out->x0 = out->x1 + dx / away * most, out->y0 = out->y1 + dy / away * most;
    }
    if (flat) {
      out->kind = CanvasPaint::Kind::Solid;
      out->color = last_color;
      return (last_color >> 24) != 0;
    }
    return true;
  }

  // A pattern: one tile is drawn as large as it shows, and repeated.
  struct PatternTile {
    const dom::Node* element = nullptr;
    uint32_t layer = 0, width = 0, height = 0, id = 0;   // (of the bitmap with that number)
    double opacity = 1;
    Box box;
  };
  bool pattern(const dom::Node* p, const Box& box, CanvasPaint* out, double opacity) {
    const bool user = inherited_attr(p, "patternunits").equals("userSpaceOnUse"), by_box = inherited_attr(p, "patterncontentunits").equals("objectBoundingBox");
    const double bw = box.empty() ? 0 : box.x1 - box.x0, bh = box.empty() ? 0 : box.y1 - box.y0;
    if (!user && (!(bw > 0) || !(bh > 0))) return false;
    const auto number = [&](const char* name, double view, double size) {
      double d;
      const StringView v = inherited_attr(p, name);
      if (user) return read_length(v, view, &d) ? d : 0;
      return number_value(v, &d) ? d * size : 0;
    };
    const double x = number("x", view_w_, bw) + (user ? 0 : box.x0), y = number("y", view_h_, bh) + (user ? 0 : box.y0), w = number("width", view_w_, bw), h = number("height", view_h_, bh);
    if (!(w > 0) || !(h > 0)) return false;
    const dom::Node* source = p;   // (its content: its own, else that of the pattern it points to)
    for (int hops = 0; hops < 8 && source; ++hops) {
      bool any = false;
      for (const dom::Node* c = source->first_child; c; c = c->next) any = any || c->is_element();
      if (any) break;
      source = next_template(source, true);
    }
    if (!source) return false;
    const Transform placed = transform_times(read_transform(inherited_attr(p, "patterntransform")), make_transform(1, 0, 0, 1, x, y)), seen = transform_times(bitmap_->state().ctm, placed);
    // as many pixels as it covers on the picture
    constexpr double kMost = 2048;
    const auto pixels = [](double length) {
      const double whole = static_cast<double>(static_cast<int64_t>(length + 0.5)), up = static_cast<double>(static_cast<int64_t>(length)) + 1;
      const double count = length - whole < 0.02 && whole - length < 0.02 ? whole : up;
      return static_cast<uint32_t>(count < 1 ? 1 : count > kMost ? kMost : count);
    };
    const double across = w * fmath::sqrt(tr_a(seen) * tr_a(seen) + tr_b(seen) * tr_b(seen)), down = h * fmath::sqrt(tr_c(seen) * tr_c(seen) + tr_d(seen) * tr_d(seen));
    if (!(across < 1e6) || !(down < 1e6)) return false;
    const uint32_t width = pixels(across), height = pixels(down);
    if (!place_paint(transform_times(placed, make_transform(w / width, 0, 0, h / height, 0, 0)), out)) return false;
    out->kind = CanvasPaint::Kind::Pattern;
    out->smooth = !(transform_axis_aligned(seen) && tr_a(seen) > 0 && tr_d(seen) > 0 && width == across && height == down && tr_e(seen) == static_cast<int64_t>(tr_e(seen)) &&
                    tr_f(seen) == static_cast<int64_t>(tr_f(seen)));
    for (const PatternTile& t : pattern_cache_)
      if (t.element == p && t.layer == layer_ && t.width == width && t.height == height && t.opacity == opacity && t.box.x0 == box.x0 && t.box.y0 == box.y0 && t.box.x1 == box.x1 &&
          t.box.y1 == box.y1) {
        out->pattern = t.id;
        return true;
      }
    if (!enter(p)) return false;
    bool good = false;
    {
      CanvasBitmap tile(a_, width, height);
      const Look look = resolved_style(source);
      if (tile.valid()) {
        double vb[4];
        Transform content = make_transform(width / w, 0, 0, height / h, 0, 0);
        const double before_w = view_w_, before_h = view_h_;
        StringView view;
        const dom::Node* boxed = p;
        for (int hops = 0; hops < 8 && boxed && !dom::get_attribute(boxed, "viewbox", &view); ++hops) boxed = next_template(boxed, true);
        if (boxed && read_view_box(boxed, vb)) {
          const ViewMap m = fit_view(vb, inherited_attr(p, "preserveaspectratio"), w, h);
          content = transform_times(content, make_transform(m.sx, 0, 0, m.sy, m.tx, m.ty));
          view_w_ = vb[2], view_h_ = vb[3];
        } else if (by_box) {
          content = transform_times(content, make_transform(bw, 0, 0, bh, 0, 0));
        }
        {
          const OnLayer on(*this, tile);
          // (overflow: visible shows what goes out of a tile in the ones around it)
          const int32_t round = look.overflow_shows ? 1 : 0;
          for (int32_t row = -round; row <= round; ++row)
            for (int32_t column = -round; column <= round; ++column) {
              tile.set_transform(transform_times(make_transform(1, 0, 0, 1, column * static_cast<double>(width), row * static_cast<double>(height)), content));
              children(source, look, 0);
            }
        }
        view_w_ = before_w, view_h_ = before_h;
        const ImageSource drawn = tile.snapshot();
        good = ok_ && drawn.valid() && add_tile(drawn, opacity, &out->pattern);
      } else {
        ok_ = false;
      }
    }
    leave();
    if (good) (void)pattern_cache_.push_back({p, layer_, width, height, out->pattern, opacity, box});   // (without memory for it, it is only drawn again)
    return good;
  }
  // Hands a tile to the bitmap, with the opacity in it.
  bool add_tile(const ImageSource& drawn, double opacity, uint32_t* id) {
    if (opacity >= 1) return (*id = bitmap_->add_pattern(drawn)) != 0;
    ArrayView<uint32_t> faded = allocate_view<uint32_t>(a_, uint64_t{drawn.width} * drawn.height);
    if (faded.empty()) [[unlikely]] return ok_ = false;
    for (uint32_t y = 0; y < drawn.height; ++y) {
      const ArrayView<const uint32_t> from = drawn.pixels.subview(uint64_t{y} * drawn.pitch, drawn.width);
      const ArrayView<uint32_t> to = faded.subview(uint64_t{y} * drawn.width, drawn.width);
      for (uint32_t x = 0; x < drawn.width; ++x) to[x] = with_alpha(from[x], opacity);
    }
    ImageSource source = drawn;
    source.pixels = faded;
    source.pitch = drawn.width;
    *id = bitmap_->add_pattern(source);
    release_view(a_, faded);
    return *id != 0;
  }

  // The CanvasPaint for a fill or stroke; false if nothing is to be drawn.
  bool make_paint(const Paint& p, const Look& style, const Box& box, double opacity, CanvasPaint* out) {
    if (clipping_) {   // (only the shape counts in a clip path)
      out->kind = CanvasPaint::Kind::Solid;
      out->color = 0xFF000000u;
      return &p == &style.fill;
    }
    if (p.kind == Paint::Kind::None) return false;
    if (p.kind == Paint::Kind::Url) {
      const dom::Node* g = by_id(p.url.view());
      if (g && (g->is_tag("lineargradient") || g->is_tag("radialgradient"))) return gradient(g, box, out, opacity, style);
      if (g && g->is_tag("pattern")) return pattern(g, box, out, opacity);
    }
    out->kind = CanvasPaint::Kind::Solid;
    out->color = with_alpha(p.color, opacity);
    return (out->color >> 24) != 0;
  }

  // --- References
  // Elements that are being drawn because something refers to them: one that leads back to itself is not drawn again, and what is inside each other has an end.
  bool enter(const dom::Node* n) {
    if (active_count_ >= kMostActive) return false;
    for (uint32_t i = 0; i < active_count_; ++i)
      if (active_[i] == n) return false;
    active_[active_count_++] = n;
    return true;
  }
  void leave() { --active_count_; }

  // Drawing goes to another bitmap while this is there.
  class OnLayer {
   public:
    OnLayer(SvgDrawer& drawer, CanvasBitmap& to) : drawer_(drawer), before_(drawer.bitmap_), layer_(drawer.layer_) {
      drawer.bitmap_ = &to;
      drawer.layer_ = ++drawer.layers_;
    }
    ~OnLayer() { drawer_.bitmap_ = before_, drawer_.layer_ = layer_; }
    OnLayer(const OnLayer&) = delete;
    OnLayer& operator=(const OnLayer&) = delete;

   private:
    SvgDrawer& drawer_;
    CanvasBitmap* before_;
    uint32_t layer_;
  };

  // The style of an element where it stands in the document, whatever refers to it.
  Look resolved_style(const dom::Node* element) {
    constexpr uint32_t kDeepest = 32;
    const dom::Node* chain[kDeepest];
    uint32_t count = 0;
    const dom::Node* top = nullptr;   // (the outermost <svg> around it: the one that is drawn, or another of the page)
    for (const dom::Node* n = element; n && n->is_element(); n = n->parent)
      if (n->is_tag("svg")) top = n;
    for (const dom::Node* n = element; n && n->is_element() && n != top && count < kDeepest; n = n->parent) chain[count++] = n;
    Look s(a_);
    bool none;
    if (top) {
      if (styles_) inherit(top, &s);
      s = style_of(top, s, &none);
    }
    while (count > 0) s = style_of(chain[--count], s, &none);
    return s;
  }

  // Makes the w by h at (x, y) the viewport: what goes out of it is cut off, and the viewBox of the element (`aspect`: how) is fitted in it.
  // The caller saves the state before, and puts view_w_ and view_h_ back.
  void enter_view(const dom::Node* n, const Look& s, double x, double y, double w, double h) {
    bitmap_->transform_by(make_transform(1, 0, 0, 1, x, y));
    if (!s.overflow_shows && !measuring_) {
      Path& edge = bitmap_->path();
      edge.clear();
      edge.rect(0, 0, w, h);
      ok_ &= bitmap_->clip_path(nullptr, false);
      edge.clear();
    }
    view_w_ = w, view_h_ = h;
    double vb[4];
    if (!read_view_box(n, vb)) return;
    const ViewMap m = fit_view(vb, attr(n, "preserveaspectratio").trimmed(), w, h);
    bitmap_->transform_by(make_transform(m.sx, 0, 0, m.sy, m.tx, m.ty));
    view_w_ = vb[2], view_h_ = vb[3];
  }

  // --- Shapes
  // The places where the parts of a shape meet, for its markers, with the directions it comes and goes in.
  struct Knot {
    double x = 0, y = 0, in_x = 0, in_y = 0, out_x = 0, out_y = 0;
  };
  struct Knots {
    explicit Knots(allocators::IAllocator& a) : list(a) {}
    List<Knot> list;
    uint64_t start = 0;   // (the first of this part of the path)
    bool ok = true;
    void move(double x, double y) {
      start = list.count();
      add({x, y, 0, 0, 0, 0});
    }
    // A line or curve to (x, y) that starts in one direction and ends in another.
    void segment(double x, double y, double out_x, double out_y, double in_x, double in_y) {
      if (!list.count()) return;
      Knot& from = list[list.count() - 1];
      from.out_x = out_x, from.out_y = out_y;
      add({x, y, in_x, in_y, 0, 0});
    }
    void line(double x, double y) {
      if (!list.count()) return;
      const Knot& from = list[list.count() - 1];
      segment(x, y, x - from.x, y - from.y, x - from.x, y - from.y);
    }
    void curve(double c1x, double c1y, double c2x, double c2y, double x, double y) {
      if (!list.count()) return;
      const Knot from = list[list.count() - 1];
      // (a control point that lies on the end says nothing: the next one does)
      const double points[4][2] = {{from.x, from.y}, {c1x, c1y}, {c2x, c2y}, {x, y}};
      const auto direction = [&](int at, int step, double* dx, double* dy) {
        *dx = *dy = 0;
        for (int i = at + step; i >= 0 && i < 4 && *dx == 0 && *dy == 0; i += step) *dx = (points[i][0] - points[at][0]) * step, *dy = (points[i][1] - points[at][1]) * step;
      };
      double ox, oy, ix, iy;
      direction(0, 1, &ox, &oy);
      direction(3, -1, &ix, &iy);
      segment(x, y, ox, oy, ix, iy);
    }
    void close() {
      if (!list.count()) return;
      const Knot first = list[start], from = list[list.count() - 1];
      if (from.x != first.x || from.y != first.y) line(first.x, first.y);
      else segment(first.x, first.y, from.in_x, from.in_y, from.in_x, from.in_y);
      Knot& end = list[list.count() - 1];
      end.out_x = list[start].out_x, end.out_y = list[start].out_y;
      list[start].in_x = end.in_x, list[start].in_y = end.in_y;
      start = list.count() - 1;
    }

   private:
    void add(const Knot& k) { ok = list.push_back(k) && ok; }
  };

  static bool has_markers(const Look& s) { return !s.marker_start.empty() || !s.marker_mid.empty() || !s.marker_end.empty(); }

  // Draws (or measures) the markers of a shape.
  void markers(const Knots& knots, const Look& s) {
    const uint64_t count = knots.list.count();
    if (!count || clipping_ || in_marker_) return;
    const struct {
      StringView id;
      uint64_t first, end;
    } kinds[3] = {{s.marker_start, 0, 1}, {s.marker_mid, 1, count - 1}, {s.marker_end, count - 1, count}};
    for (const auto& kind : kinds) {
      const dom::Node* m = kind.id.empty() || kind.first >= kind.end ? nullptr : by_id(kind.id);
      if (!m || !m->is_tag("marker") || !enter(m)) continue;
      double w = 3, h = 3, vb[4];
      (void)read_length(attr(m, "markerwidth"), view_w_, &w);
      (void)read_length(attr(m, "markerheight"), view_h_, &h);
      const bool boxed = read_view_box(m, vb), scaled = !attr(m, "markerunits").trimmed().equals("userSpaceOnUse");
      const ViewMap map = boxed ? fit_view(vb, attr(m, "preserveaspectratio").trimmed(), w, h) : ViewMap();
      const auto reference = [&](const char* name, double from, double size, StringView low, StringView high) {
        const StringView v = attr(m, name).trimmed();
        double d;
        if (v.equals(low)) return from;
        if (v.equals("center")) return from + size / 2;
        if (v.equals(high)) return from + size;
        return read_length(v, size, &d) ? d : 0;
      };
      const double ref_x = reference("refx", boxed ? vb[0] : 0, boxed ? vb[2] : w, "left", "right") * map.sx + map.tx;
      const double ref_y = reference("refy", boxed ? vb[1] : 0, boxed ? vb[3] : h, "top", "bottom") * map.sy + map.ty;
      const StringView orient = attr(m, "orient").trimmed();
      const bool automatic = orient.starts_with("auto"), reversed = orient.equals("auto-start-reverse") && &kind == &kinds[0];
      double fixed = 0;
      uint64_t at = 0;
      if (!automatic && read_number(orient, &at, &fixed)) {
        const StringView unit = orient.substr(at).trimmed();
        fixed *= unit.equals("rad") ? 180 / kPi : unit.equals("grad") ? 0.9 : unit.equals("turn") ? 360 : 1;
      }
      const double by = scaled ? s.stroke_width : 1, before_w = view_w_, before_h = view_h_;
      if (w > 0 && h > 0 && by > 0) {
        in_marker_ = true;   // (a marker's shapes have no markers)
        const Look* const around = context_;
        context_ = &s;
        const Look look = resolved_style(m);
        for (uint64_t i = kind.first; i < kind.end && ok_; ++i) {
          const Knot& k = knots.list[i];
          double angle = fixed * kPi / 180;
          if (automatic) {
            const auto unit = [](double x, double y, double* ux, double* uy) {
              const double length = fmath::sqrt(x * x + y * y);
              *ux = length > 0 ? x / length : 0, *uy = length > 0 ? y / length : 0;
            };
            double ix, iy, ox, oy;
            unit(k.in_x, k.in_y, &ix, &iy);
            unit(k.out_x, k.out_y, &ox, &oy);
            double dx = ix + ox, dy = iy + oy;
            if (dx * dx + dy * dy < 1e-12) dx = ix, dy = iy;   // (it turns right round)
            angle = dx == 0 && dy == 0 ? 0 : canvas_atan2(dy, dx);
            if (reversed) angle += kPi;
          }
          const double c = fmath::cos(angle), d = fmath::sin(angle);
          bitmap_->save();
          bitmap_->transform_by(make_transform(c * by, d * by, -d * by, c * by, k.x, k.y));
          enter_view(m, look, -ref_x, -ref_y, w, h);
          children(m, look, 0);
          view_w_ = before_w, view_h_ = before_h;
          bitmap_->restore();
        }
        context_ = around;
        in_marker_ = false;
      }
      leave();
    }
  }

  void set_stroke(const Look& s, const CanvasPaint& paint) {
    CanvasState& st = bitmap_->state();
    st.stroke = paint;
    st.line_width = s.stroke_width;
    st.line_cap = s.cap;
    st.line_join = s.join;
    st.miter_limit = s.miter;
    st.dash_count = s.dash_count;
    for (uint32_t i = 0; i < s.dash_count; ++i) st.dash[i] = s.dash[i];
    st.dash_offset = s.dash_offset;
  }

  void paint_path(Path& path, const Look& s, const Box& box, const Knots& knots) {
    if (measuring_) {
      measure_path(path, s);   // (hidden or not)
      if (!s.hidden && has_markers(s)) {   // (they are drawn, but do not count for the box of the shape)
        const Box kept = measuring_->box;
        markers(knots, s);
        measuring_->box = kept;
      }
      return;
    }
    if (probed_ && !clipping_) {
      probe_path(s);
      return;
    }
    if (s.hidden) return;
    CanvasState& st = bitmap_->state();
    for (const uint8_t part : s.paint_order) {
      CanvasPaint paint;
      if (part == 0 && make_paint(s.fill, s, box, s.fill_opacity * s.opacity, &paint)) {
        st.fill = paint;
        ok_ &= bitmap_->fill_path(nullptr, clipping_ ? s.clip_even_odd : s.even_odd);   // (its points went through the transform when they were added)
      } else if (part == 1 && s.stroke_width > 0 && make_paint(s.stroke, s, box, s.stroke_opacity * s.opacity, &paint)) {
        set_stroke(s, paint);
        ok_ &= bitmap_->stroke_path(nullptr);
        st.dash_count = 0;
      } else if (part == 2 && has_markers(s)) {
        Path kept(a_);   // (the shapes of the markers are made in the path of the bitmap too)
        kept.add_path(path, Transform::Identity());
        markers(knots, s);
        path.clear();
        path.add_path(kept, Transform::Identity());
        ok_ &= !kept.failed() && !path.failed();
      }
    }
  }

  // Path data: the commands of the d attribute.
  void path_data(StringView d, Path* path, Box* box, Knots* knots) {
    uint64_t i = 0;
    char cmd = 0;
    double cx = 0, cy = 0, sx = 0, sy = 0, last_cx = 0, last_cy = 0;   // current point, subpath start, last control point
    char prev = 0;
    auto num = [&](double* v) { return read_number(d, &i, v); };
    while (true) {
      while (i < d.size() && is_sep(d[i])) ++i;
      if (i >= d.size()) break;
      const char c = d[i];
      if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
        cmd = c;
        ++i;
        if (cmd == 'z' || cmd == 'Z') {
          path->close();
          if (knots) knots->close();
          cx = sx;
          cy = sy;
          prev = 'z';
          continue;
        }
      } else if (cmd == 0 || cmd == 'z' || cmd == 'Z') {
        break;
      }
      const bool rel = cmd >= 'a';
      const char up = static_cast<char>(rel ? cmd - 32 : cmd);
      double v[7];
      const int need = up == 'M' || up == 'L' || up == 'T' ? 2 : up == 'H' || up == 'V' ? 1 : up == 'C' ? 6 : up == 'S' || up == 'Q' ? 4 : up == 'A' ? 7 : 0;
      if (need == 0) break;
      bool good = true;
      for (int k = 0; k < need && good; ++k) {
        if (up == 'A' && (k == 3 || k == 4)) {   // (the flags may be written without a separator)
          while (i < d.size() && is_sep(d[i])) ++i;
          if (i < d.size() && (d[i] == '0' || d[i] == '1')) v[k] = d[i++] - '0';
          else good = false;
        } else {
          good = num(&v[k]);
        }
      }
      if (!good) break;
      const double ox = rel ? cx : 0, oy = rel ? cy : 0, from_x = cx, from_y = cy;
      switch (up) {
        case 'M':
          cx = v[0] + ox;
          cy = v[1] + oy;
          path->move_to(cx, cy);
          if (knots) knots->move(cx, cy);
          sx = cx;
          sy = cy;
          box->add(cx, cy);
          cmd = rel ? 'l' : 'L';   // (more pairs are lines)
          break;
        case 'L':
          cx = v[0] + ox;
          cy = v[1] + oy;
          path->line_to(cx, cy);
          if (knots) knots->line(cx, cy);
          box->add(cx, cy);
          break;
        case 'H':
          cx = v[0] + ox;
          path->line_to(cx, cy);
          if (knots) knots->line(cx, cy);
          box->add(cx, cy);
          break;
        case 'V':
          cy = v[0] + oy;
          path->line_to(cx, cy);
          if (knots) knots->line(cx, cy);
          box->add(cx, cy);
          break;
        case 'C': {
          path->bezier_to(v[0] + ox, v[1] + oy, v[2] + ox, v[3] + oy, v[4] + ox, v[5] + oy);
          box->add(v[0] + ox, v[1] + oy);
          box->add(v[2] + ox, v[3] + oy);
          last_cx = v[2] + ox;
          last_cy = v[3] + oy;
          cx = v[4] + ox;
          cy = v[5] + oy;
          if (knots) knots->curve(v[0] + ox, v[1] + oy, last_cx, last_cy, cx, cy);
          box->add(cx, cy);
          break;
        }
        case 'S': {
          const bool smooth = prev == 'C' || prev == 'S';
          const double c1x = smooth ? 2 * cx - last_cx : cx, c1y = smooth ? 2 * cy - last_cy : cy;
          path->bezier_to(c1x, c1y, v[0] + ox, v[1] + oy, v[2] + ox, v[3] + oy);
          box->add(c1x, c1y);
          box->add(v[0] + ox, v[1] + oy);
          last_cx = v[0] + ox;
          last_cy = v[1] + oy;
          cx = v[2] + ox;
          cy = v[3] + oy;
          if (knots) knots->curve(c1x, c1y, last_cx, last_cy, cx, cy);
          box->add(cx, cy);
          break;
        }
        case 'Q': {
          path->quad_to(v[0] + ox, v[1] + oy, v[2] + ox, v[3] + oy);
          box->add(v[0] + ox, v[1] + oy);
          last_cx = v[0] + ox;
          last_cy = v[1] + oy;
          cx = v[2] + ox;
          cy = v[3] + oy;
          if (knots) knots->curve(last_cx, last_cy, last_cx, last_cy, cx, cy);
          box->add(cx, cy);
          break;
        }
        case 'T': {
          const bool smooth = prev == 'Q' || prev == 'T';
          const double qx = smooth ? 2 * cx - last_cx : cx, qy = smooth ? 2 * cy - last_cy : cy;
          path->quad_to(qx, qy, v[0] + ox, v[1] + oy);
          box->add(qx, qy);
          last_cx = qx;
          last_cy = qy;
          cx = v[0] + ox;
          cy = v[1] + oy;
          if (knots) knots->curve(qx, qy, qx, qy, cx, cy);
          box->add(cx, cy);
          break;
        }
        case 'A': {
          arc(path, box, knots, from_x, from_y, v[0], v[1], v[2], v[3] != 0, v[4] != 0, v[5] + ox, v[6] + oy);
          cx = v[5] + ox;
          cy = v[6] + oy;
          break;
        }
        default: break;
      }
      prev = up;
    }
  }

  static double angle_between(double ux, double uy, double vx, double vy) {
    const double dot = ux * vx + uy * vy, cross = ux * vy - uy * vx;
    return canvas_atan2(cross, dot);
  }

  // An elliptical arc from (x1, y1) to (x2, y2) as the path data says it (the endpoint form; SVG 1.1 appendix F.6).
  void arc(Path* path, Box* box, Knots* knots, double x1, double y1, double rx, double ry, double rotation, bool large, bool sweep, double x2, double y2) {
    if (rx < 0) rx = -rx;
    if (ry < 0) ry = -ry;
    box->add(x2, y2);
    if ((x1 == x2 && y1 == y2)) return;
    if (rx == 0 || ry == 0) {
      path->line_to(x2, y2);
      if (knots) knots->line(x2, y2);
      return;
    }
    const double phi = rotation * kPi / 180, cp = fmath::cos(phi), sp = fmath::sin(phi);
    const double dx = (x1 - x2) / 2, dy = (y1 - y2) / 2;
    const double x1p = cp * dx + sp * dy, y1p = -sp * dx + cp * dy;
    const double lambda = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry);
    if (lambda > 1) {
      const double s = fmath::sqrt(lambda);
      rx *= s;
      ry *= s;
    }
    const double num = rx * rx * ry * ry - rx * rx * y1p * y1p - ry * ry * x1p * x1p;
    const double den = rx * rx * y1p * y1p + ry * ry * x1p * x1p;
    double coef = den == 0 ? 0 : fmath::sqrt(num / den > 0 ? num / den : 0);
    if (large == sweep) coef = -coef;
    const double cxp = coef * (rx * y1p / ry), cyp = coef * -(ry * x1p / rx);
    const double ccx = cp * cxp - sp * cyp + (x1 + x2) / 2, ccy = sp * cxp + cp * cyp + (y1 + y2) / 2;
    const double theta1 = angle_between(1, 0, (x1p - cxp) / rx, (y1p - cyp) / ry);
    double delta = angle_between((x1p - cxp) / rx, (y1p - cyp) / ry, (-x1p - cxp) / rx, (-y1p - cyp) / ry);
    if (!sweep && delta > 0) delta -= 2 * kPi;
    if (sweep && delta < 0) delta += 2 * kPi;
    path->ellipse(ccx, ccy, rx, ry, phi, theta1, theta1 + delta, delta < 0);
    if (knots) {
      const auto along = [&](double angle, double* dx, double* dy) {   // (the way the arc goes there)
        const double turn = delta < 0 ? -1 : 1, ex = -rx * fmath::sin(angle) * turn, ey = ry * fmath::cos(angle) * turn;
        *dx = cp * ex - sp * ey, *dy = sp * ex + cp * ey;
      };
      double out_x, out_y, in_x, in_y;
      along(theta1, &out_x, &out_y);
      along(theta1 + delta, &in_x, &in_y);
      knots->segment(x2, y2, out_x, out_y, in_x, in_y);
    }
    box->add(ccx - rx, ccy - ry);
    box->add(ccx + rx, ccy + ry);
  }

  // transform="rotate(30 10 10) translate(5)"
  static Transform read_transform(StringView t) {
    Transform out = Transform::Identity();
    const auto then = [&](const Transform& m) { out = transform_times(out, m); };
    uint64_t i = 0;
    while (i < t.size()) {
      while (i < t.size() && (is_sep(t[i]))) ++i;
      uint64_t name_end = i;
      while (name_end < t.size() && t[name_end] != '(' && !is_sep(t[name_end])) ++name_end;
      const StringView name = t.substr(i, name_end - i);
      if (name.empty()) break;
      i = name_end;
      while (i < t.size() && t[i] != '(') ++i;
      if (i >= t.size()) break;
      ++i;
      double v[6] = {0, 0, 0, 0, 0, 0};
      int n = 0;
      double d;
      while (n < 6 && read_number(t, &i, &d)) v[n++] = d;
      while (i < t.size() && t[i] != ')') ++i;
      ++i;
      if (name.equals("matrix") && n == 6) then(make_transform(v[0], v[1], v[2], v[3], v[4], v[5]));
      else if (name.equals("translate")) then(make_transform(1, 0, 0, 1, v[0], n > 1 ? v[1] : 0));
      else if (name.equals("scale")) then(make_transform(v[0], 0, 0, n > 1 ? v[1] : v[0], 0, 0));
      else if (name.equals("rotate")) {
        const double r = v[0] * kPi / 180, c = fmath::cos(r), s = fmath::sin(r);
        if (n >= 3) then(make_transform(1, 0, 0, 1, v[1], v[2]));
        then(make_transform(c, s, -s, c, 0, 0));
        if (n >= 3) then(make_transform(1, 0, 0, 1, -v[1], -v[2]));
      } else if (name.equals("skewX")) then(make_transform(1, 0, fmath::tan(v[0] * kPi / 180), 1, 0, 0));
      else if (name.equals("skewY")) then(make_transform(1, fmath::tan(v[0] * kPi / 180), 0, 1, 0, 0));
    }
    return out;
  }

  double length_attr(const dom::Node* n, const char* name, double percent_of, double fallback = 0) {
    double d;
    return read_length(attr(n, name), percent_of, &d) ? d : fallback;
  }

  // --- Text
  font::FontHandle font_of(const Look& s) {
    font::FontQuery query;
    query.families = s.families;
    query.weight = s.weight;
    query.style = s.italic ? font::FontStyle::Italic : font::FontStyle::Normal;
    query.size = canvas_font_size(s.font_size);
    query.stretch = s.stretch;
    query.variant = s.variant;
    query.kerning = s.kerning;
    query.features = s.features;
    query.variations = s.variations;
    return fonts_->match(query);
  }
  CanvasFont canvas_font_of(const Look& s) { return {fonts_, font_of(s), s.font_size < kMostFontSize ? s.font_size : kMostFontSize}; }

  // Characters that are drawn in one go: they follow each other on the line, in one style.
  struct TextRun {
    uint32_t start = 0, length = 0;   // in TextLayout::text
    uint32_t look = 0;                // in TextLayout::looks
    bool has_x = false, has_y = false;
    double x = 0, y = 0, dx = 0, dy = 0, rotate = 0;   // what the attributes say, and then where it is
    double width = 0, stretch = 1;
    uint32_t path = 0;                // the line it runs along (TextLayout::paths), from 1; 0: a straight one
    bool off = false;                 // (its line is too short for it: it does not show)
  };
  // The line of a <textPath>.
  struct TextLine {
    explicit TextLine(allocators::IAllocator& a) : points(a), lengths(a) {}
    List<CanvasPoint> points;
    List<double> lengths;             // of the line up to each point
    double start = 0;                 // where the text begins
    double length() const { return lengths.count() ? lengths[lengths.count() - 1] : 0; }
    // The place at a distance from its start, and the direction there.
    void at(double distance, CanvasPoint* place, double* angle) const {
      uint64_t low = 1, high = points.count() - 1;
      while (low < high) {
        const uint64_t middle = (low + high) / 2;
        if (lengths[middle] < distance) low = middle + 1;
        else high = middle;
      }
      const CanvasPoint &a = points[low - 1], &b = points[low];
      const double part = lengths[low] - lengths[low - 1], f = part > 0 ? (distance - lengths[low - 1]) / part : 0;
      *place = {a.x + (b.x - a.x) * f, a.y + (b.y - a.y) * f};
      *angle = canvas_atan2(b.y - a.y, b.x - a.x);
    }
  };
  struct TextLayout {
    explicit TextLayout(allocators::IAllocator& a) : text(a), runs(a), looks(a), owners(a), paths(a) {}
    String text;
    List<TextRun> runs;
    List<UniquePointer<Look>> looks;
    List<uint32_t> owners;    // (the elements they are of)
    bool space = true;        // the last character was white space (or there is none yet)
    List<UniquePointer<TextLine>> paths;
    uint32_t path = 0;        // of the characters that are added
    bool every = false;       // each character is a run of its own (textLength, or a line that bends)
  };
  // An element whose x, y, dx, dy and rotate attributes give places to its characters, the ones of the elements in it included.
  struct TextPlaces {
    explicit TextPlaces(allocators::IAllocator& a) : x(a), y(a), dx(a), dy(a), rotate(a) {}
    List<double> x, y, dx, dy, rotate;
    uint64_t index = 0;       // of the next character
    TextPlaces* around = nullptr;
  };

  bool length_list(const dom::Node* n, const char* name, double percent_of, double font_size, List<double>* out) {
    const StringView v = attr(n, name);
    uint64_t i = 0;
    while (i < v.size()) {
      while (i < v.size() && is_sep(v[i])) ++i;
      const uint64_t start = i;
      while (i < v.size() && !is_sep(v[i])) ++i;
      double d;
      if (start == i || !text_length(v.substr(start, i - start), percent_of, font_size, &d)) break;
      if (!out->push_back(d)) [[unlikely]] return false;
    }
    return true;
  }

  // One character of the text: its place, and the run it goes to. False if memory ran out.
  bool add_character(StringView c, uint32_t look, TextPlaces& places, TextLayout* t) {
    TextRun run;
    const auto given = [&](List<double> TextPlaces::*list, double* out) {
      for (TextPlaces* p = &places; p; p = p->around)
        if (p->index < (p->*list).count()) return *out = (p->*list)[p->index], true;
      return false;
    };
    run.has_x = given(&TextPlaces::x, &run.x);
    run.has_y = given(&TextPlaces::y, &run.y);
    given(&TextPlaces::dx, &run.dx);
    given(&TextPlaces::dy, &run.dy);
    for (TextPlaces* p = &places; p; p = p->around)
      if (p->rotate.count()) {   // (the last one goes on)
        run.rotate = p->rotate[p->index < p->rotate.count() ? p->index : p->rotate.count() - 1];
        break;
      }
    for (TextPlaces* p = &places; p; p = p->around) ++p->index;
    const Look& s = *t->looks[look];
    run.path = t->path;
    uint64_t at = 0;
    const uint32_t codepoint = font::decode_utf8(c, &at);
    const bool joined = t->runs.count() && t->runs[t->runs.count() - 1].look == look && (font::combining_class(codepoint) != 0 || codepoint == 0x200D || (codepoint >= 0xFE00 && codepoint <= 0xFE0F));
    if (joined) {   // (a mark stays on its letter)
      t->runs[t->runs.count() - 1].length += static_cast<uint32_t>(c.size());
      return t->text.append(c);
    }
    const bool own = t->every || t->runs.count() == 0 || t->runs[t->runs.count() - 1].path != run.path || t->runs.count() == 0 || t->runs[t->runs.count() - 1].look != look || run.has_x || run.has_y || run.dx != 0 || run.dy != 0 || run.rotate != 0 ||
                     t->runs[t->runs.count() - 1].rotate != 0 || s.letter_spacing != 0 || (s.word_spacing != 0 && (c.equals(" ") || t->space));
    if (own) {
      run.start = static_cast<uint32_t>(t->text.size());
      run.look = look;
      if (!t->runs.push_back(run)) [[unlikely]] return false;
    }
    t->runs[t->runs.count() - 1].length += static_cast<uint32_t>(c.size());
    return t->text.append(c);
  }

  // The characters in an element of a text, with the styles of the spans in it.
  bool gather_text(const dom::Node* n, const Look& s, TextPlaces* around, TextLayout* t, int depth) {
    constexpr uint64_t kMostText = 65536;
    TextPlaces places(a_);
    places.around = around;
    if (!length_list(n, "x", view_w_, s.font_size, &places.x) || !length_list(n, "y", view_h_, s.font_size, &places.y) || !length_list(n, "dx", view_w_, s.font_size, &places.dx) ||
        !length_list(n, "dy", view_h_, s.font_size, &places.dy) || !length_list(n, "rotate", 1, 1, &places.rotate)) [[unlikely]] return false;
    UniquePointer<Look> kept = UniquePointer<Look>::make(a_, copy(s));
    if (!kept) [[unlikely]] return false;
    const uint32_t look = static_cast<uint32_t>(t->looks.count());
    if (!t->looks.push_back(util::move(kept)) || !t->owners.push_back(n->serial)) [[unlikely]] return false;
    for (const dom::Node* c = n->first_child; c; c = c->next) {
      if (c->type == dom::NodeType::Text) {
        const StringView text = c->data.view();
        for (uint64_t i = 0; i < text.size() && t->text.size() < kMostText;) {
          uint64_t size = 1;
          while (i + size < text.size() && (static_cast<uint8_t>(text[i + size]) & 0xC0) == 0x80) ++size;
          const bool blank = text[i] == ' ' || text[i] == '\n' || text[i] == '\t' || text[i] == '\r';
          const StringView character = blank ? StringView(" ") : text.substr(i, size);
          i += size;
          if (blank && t->space && !s.keep_space) continue;
          if (!add_character(character, look, places, t)) [[unlikely]] return false;
          t->space = blank;
        }
        continue;
      }
      if (!c->is_element() || depth > 24 || !(c->is_tag("tspan") || c->is_tag("a") || c->is_tag("textpath"))) continue;
      bool none;
      Look inner = style_of(c, s, &none);
      inner.opacity *= s.opacity;
      if (none) continue;
      if (c->is_tag("textpath")) {
        if (t->path) continue;   // (one does not go in another)
        const bool every = t->every;
        if (!text_line(c, t)) {
          if (!ok_) return false;
          continue;   // (no line: its text is not there)
        }
        t->path = static_cast<uint32_t>(t->paths.count()), t->every = true;
        const bool good = gather_text(c, inner, nullptr, t, depth + 1);
        t->path = 0, t->every = every;
        if (!good) [[unlikely]] return false;
        continue;
      }
      if (!gather_text(c, inner, &places, t, depth + 1)) [[unlikely]] return false;
    }
    return true;
  }

  // Reads the line of a <textPath> into the layout. False if there is none.
  bool text_line(const dom::Node* n, TextLayout* t) {
    UniquePointer<TextLine> line = UniquePointer<TextLine>::make(a_, a_);
    Path path(a_);
    Box box;
    // (made in pixels, so that its bends are as fine as they show, and taken back)
    const Transform m = bitmap_->state().ctm;
    const double scale = fmath::sqrt((tr_a(m) * tr_a(m) + tr_b(m) * tr_b(m) + tr_c(m) * tr_c(m) + tr_d(m) * tr_d(m)) / 2);
    if (!line) [[unlikely]] return ok_ = false;
    if (!(scale > 0) || !(scale < 1e6)) return false;
    const Transform fine = make_transform(scale, 0, 0, scale, 0, 0);
    path.set_transform(fine);
    const StringView data = attr(n, "path"), href = href_of(n);
    double declared = 0;
    if (!data.trimmed().empty()) {
      path_data(data, &path, &box, nullptr);
    } else {
      const dom::Node* target = href.starts_with('#') ? by_id(href.substr(1)) : nullptr;
      if (!target) return false;
      path.set_transform(transform_times(fine, read_transform(attr(target, "transform"))));
      if (!shape_path(target, target->name.view(), &path, &box, nullptr)) return false;
      (void)read_length(attr(target, "pathlength"), 1, &declared);
    }
    List<CanvasPoint> points(a_);
    List<Path::Sub> subs(a_);
    if (!path.flatten(Transform::Identity(), &points, &subs)) [[unlikely]] return ok_ = false;
    double length = 0;
    const auto add = [&](const CanvasPoint& p, bool jump) {
      const CanvasPoint here{p.x / scale, p.y / scale};
      if (line->points.count() && !jump) {
        const CanvasPoint& before = line->points[line->points.count() - 1];
        const double dx = here.x - before.x, dy = here.y - before.y, part = fmath::sqrt(dx * dx + dy * dy);
        if (part == 0) return true;
        length += part;
      }
      return line->points.push_back(here) && line->lengths.push_back(length);
    };
    bool good = true;
    for (const Path::Sub& sub : subs) {
      for (uint32_t i = 0; i < sub.count; ++i) good = good && add(points[sub.first + i], i == 0);
      if (sub.closed && sub.count) good = good && add(points[sub.first], false);
    }
    if (!good) [[unlikely]] return ok_ = false;
    if (line->points.count() < 2 || !(length > 0)) return false;
    if (attr(n, "side").trimmed().equals("right")) {   // (the other side: the line the other way round)
      const uint64_t count = line->points.count();
      for (uint64_t i = 0; i < count / 2; ++i) {
        const CanvasPoint p = line->points[i];
        line->points[i] = line->points[count - 1 - i], line->points[count - 1 - i] = p;
        const double d = line->lengths[i];
        line->lengths[i] = line->lengths[count - 1 - i], line->lengths[count - 1 - i] = d;
      }
      for (double& d : line->lengths) d = length - d;
    }
    double start = 0;
    const StringView offset = attr(n, "startoffset");
    if (read_length(offset, length, &start)) line->start = declared > 0 && !offset.trimmed().ends_with('%') ? start * length / declared : start;
    if (!t->paths.push_back(util::move(line))) [[unlikely]] return ok_ = false;
    return true;
  }

  double run_width(const TextRun& run, const TextLayout& t) {
    const Look& s = *t.looks[run.look];
    const StringView text = t.text.view().substr(run.start, run.length);
    double width;
    CanvasTextMetrics m;
    if (fonts_) {
      if (!measure_canvas_text(a_, canvas_font_of(s), text, 2, 0, &m)) [[unlikely]] ok_ = false;
      width = m.width;
    } else {
      bitmap_->state().font_size = s.font_size;
      width = bitmap_->measure_text(text);
    }
    return width + s.letter_spacing + (text.equals(" ") ? s.word_spacing : 0);
  }

  // How far below the place of a run its alphabetic baseline is, and how far its letters go up and down from there.
  double baseline_of(const Look& s, double* ascent, double* descent) {
    *ascent = s.font_size * 0.75, *descent = s.font_size * 0.25;
    if (fonts_) {
      const font::ScaledMetrics m = fonts_->metrics(font_of(s));
      *ascent = static_cast<double>(m.ascent) / font::kFixedOne;
      *descent = static_cast<double>(m.descent) / font::kFixedOne;
    }
    using Baseline = Look::Baseline;
    switch (s.baseline) {
      case Baseline::Top: return *ascent - s.raised;
      case Baseline::Hanging: return *ascent * 0.8 - s.raised;
      case Baseline::Middle: return s.font_size * 0.26 - s.raised;   // (half the height of an x)
      case Baseline::Central: return (*ascent - *descent) / 2 - s.raised;
      case Baseline::Bottom: return -*descent - s.raised;
      default: return -s.raised;
    }
  }

  void text_element(const dom::Node* n, const Look& s) {
    TextLayout t(a_);
    double wanted = 0;
    const bool fitted = text_length(attr(n, "textlength"), view_w_, s.font_size, &wanted) && wanted > 0, with_glyphs = attr(n, "lengthadjust").equals("spacingAndGlyphs");
    t.every = fitted && !with_glyphs;
    if (!gather_text(n, s, nullptr, &t, 0)) [[unlikely]] {
      ok_ = false;
      return;
    }
    if (t.runs.count() && t.space && !t.looks[t.runs[t.runs.count() - 1].look]->keep_space) --t.runs[t.runs.count() - 1].length;   // (a space at the end is not there)
    while (t.runs.count() && t.runs[t.runs.count() - 1].length == 0) t.runs.remove_at(t.runs.count() - 1);
    if (t.runs.count() == 0) return;
    // where each run is: after the one before it, but for what the attributes say
    double x = 0, y = 0;
    uint32_t on = 0;   // (the line the last run was on)
    for (TextRun& run : t.runs) {
      if (run.path != on) {   // along a line: x is how far, and y how far beside it. What comes after goes on from the end of the line.
        if (run.path) {
          run.x = t.paths[run.path - 1]->start + (run.has_x ? run.x : 0), run.y = 0;
          run.has_x = run.has_y = true;
        } else {
          const TextLine& line = *t.paths[on - 1];
          const CanvasPoint end = line.points[line.points.count() - 1];
          if (!run.has_x) run.x = end.x;
          if (!run.has_y) run.y = end.y;
          run.has_x = run.has_y = true;
        }
        on = run.path;
      } else if (run.path) {
        run.has_y = false;
      }
      x = (run.has_x ? run.x : x) + run.dx;
      y = (run.has_y ? run.y : y) + run.dy;
      run.x = x, run.y = y;
      run.width = run_width(run, t);
      x += run.width;
    }
    if (fitted) {   // (spread over, or stretched to, the length the text should have)
      const double start = t.runs[0].x, length = x - start, by = length > 0 ? wanted / length : 1, gap = t.runs.count() > 1 ? (wanted - length) / static_cast<double>(t.runs.count() - 1) : 0;
      double index = 0;
      for (TextRun& run : t.runs) {
        run.x = with_glyphs ? start + (run.x - start) * by : run.x + index * gap;
        run.stretch = with_glyphs ? by : 1;
        run.width *= run.stretch;
        index += 1;
      }
    }
    // a place of its own starts a part of the text that text-anchor is for
    for (uint64_t first = 0; first < t.runs.count();) {
      uint64_t end = first + 1;
      while (end < t.runs.count() && !t.runs[end].has_x && !t.runs[end].has_y) ++end;
      const uint8_t anchor = t.looks[t.runs[first].look]->anchor;
      const double width = t.runs[end - 1].x + t.runs[end - 1].width - t.runs[first].x;
      for (uint64_t i = first; i < end && anchor; ++i) t.runs[i].x -= anchor == 1 ? width / 2 : width;
      first = end;
    }
    Box box;
    for (TextRun& run : t.runs) {
      double ascent, descent;
      const double below = baseline_of(*t.looks[run.look], &ascent, &descent);
      if (run.path) {   // (the middle of the character is on the line, and it stands upright there)
        const TextLine& line = *t.paths[run.path - 1];
        const double middle = run.x + run.width / 2, beside = run.y + below;
        run.off = !(middle >= 0) || middle > line.length();
        if (run.off) continue;
        CanvasPoint place;
        double angle;
        line.at(middle, &place, &angle);
        const double c = fmath::cos(angle), d = fmath::sin(angle);
        run.x = place.x - c * run.width / 2 - d * beside;
        run.y = place.y - d * run.width / 2 + c * beside;
        run.rotate += angle * 180 / kPi;
        for (const double across : {0.0, run.width})
          for (const double up : {-ascent, descent}) box.add(run.x + c * across - d * up, run.y + d * across + c * up);
      } else {
        run.y += below;
        box.add(run.x, run.y - ascent);
        box.add(run.x + run.width, run.y + descent);
      }
      if (measuring_ && sought_ && part_ != 0 && t.owners[run.look] != part_) continue;
      if (measuring_) measure_run(run, *t.looks[run.look], ascent, descent);
      else if (probed_ && !clipping_ && meets_box(*t.looks[run.look])) {   // (a text is met in its cells, not only on the ink)
        const double turn = run.rotate * kPi / 180, c = fmath::cos(turn), d = fmath::sin(turn);
        double x, y;
        if (!probe_place(&x, &y)) continue;
        x -= run.x, y -= run.y;
        const double along = c * x + d * y, down = c * y - d * x;
        if (along >= 0 && along < run.width && down >= -ascent && down < descent) probe_found(t.owners[run.look]);
      }
    }
    if (measuring_ || (probed_ && !clipping_)) return;
    for (const TextRun& run : t.runs) draw_run(run, *t.looks[run.look], t.text.view().substr(run.start, run.length), box);
  }

  void draw_run(const TextRun& run, const Look& s, StringView text, const Box& box) {
    if (s.hidden || run.off) return;
    CanvasState& st = bitmap_->state();
    st.font_size = s.font_size;
    st.font_bold = s.weight >= 600;
    st.font_text_length = 0;
    st.text_align = 2;
    st.text_baseline = 0;
    if (fonts_ && glyphs_) glyphs_->want_glyphs(font_of(s), text);
    double x = run.x, y = run.y;
    const Transform before = bitmap_->state().ctm;
    const bool moved = run.rotate != 0 || run.stretch != 1;
    if (moved) {
      const double angle = run.rotate * kPi / 180, c = fmath::cos(angle), d = fmath::sin(angle);
      bitmap_->save();
      bitmap_->transform_by(make_transform(c * run.stretch, d * run.stretch, -d, c, x, y));
      x = y = 0;
    }
    const auto draw = [&](bool stroke) {
      constexpr double kMost = 1e9;
      if (!fonts_) return stroke ? bitmap_->stroke_text(text, x, y, kMost) : bitmap_->fill_text(text, x, y, kMost);
      return draw_canvas_text(*bitmap_, a_, canvas_font_of(s), text, x, y, kMost, stroke);
    };
    // (patterns and gradients are where they are for the text as a whole)
    const auto painted = [&](const Paint& with, double opacity, CanvasPaint* paint) {
      if (!moved) return make_paint(with, s, box, opacity, paint);
      const Transform turned = bitmap_->state().ctm;
      bitmap_->state().ctm = before;
      const bool shows = make_paint(with, s, box, opacity, paint);
      bitmap_->state().ctm = turned;
      if (!shows || paint->kind == CanvasPaint::Kind::Solid) return shows;
      Transform back;
      if (!transform_invert(before, &back)) return false;
      const Transform local = transform_times(back, turned);   // (from the space of the run to the one of the text)
      paint->to_own = paint->placed ? transform_times(paint->to_own, local) : local;
      paint->placed = true;
      return true;
    };
    for (const uint8_t part : s.paint_order) {
      CanvasPaint paint;
      if (part == 0 && painted(s.fill, s.fill_opacity * s.opacity, &paint)) {
        bitmap_->state().fill = paint;
        ok_ &= draw(false);
      } else if (part == 1 && s.stroke.kind != Paint::Kind::None && s.stroke_width > 0 && painted(s.stroke, s.stroke_opacity * s.opacity, &paint)) {
        bitmap_->state().stroke = paint;
        bitmap_->state().line_width = s.stroke_width;
        ok_ &= draw(true);
      }
    }
    if (moved) bitmap_->restore();
  }

  // --- Layers: what is filtered, or see-through as a whole, is drawn on a picture of its own first
  // Goes through an element without drawing it, for the box around its shapes (as filters mean it: no strokes) and the one around its ink, in its own user space.
  struct Measure {
    Transform inverse = Transform::Identity();   // from pixels to the user space of the element
    Box box, ink;
  };

  // What clip-path or mask says: an element, or (clip-path) a shape of the style sheets.
  struct Reference {
    const dom::Node* element = nullptr;
    StringView shape;
    bool layers = false;   // mask: gradients and pictures (mask-image)
    explicit operator bool() const { return element || !shape.empty() || layers; }
  };

  // --- Looking for what is at a place: at the middle of the first pixel
  static bool meets_box(const Look& s) { return s.meets != Look::Meets::Nothing && (!s.hidden || s.meets_hidden); }
  void probe_found(uint32_t serial) {   // (0: the element that is being gone through)
    if (serial == 0 || in_use_) serial = probe_node_;
    for (uint64_t i = probed_->count(); i > 0; --i)
      if ((*probed_)[i - 1] == serial) (void)probed_->remove_at(i - 1);   // (it counts where it is furthest in front)
    ok_ &= probed_->push_back(serial);
  }
  bool probe_place(double* x, double* y) const {
    Transform inverse;
    if (!transform_invert(bitmap_->state().ctm, &inverse)) return false;
    transform_point(inverse, 0.5, 0.5, x, y);
    return true;
  }
  // Is the middle of the pixel covered by what is on the bitmap? It is empty again after that.
  bool probe_pixel() {
    const ImageSource drawn = bitmap_->snapshot();
    const bool covered = drawn.valid() && (drawn.pixels[0] >> 24) >= 128;
    bitmap_->save();
    bitmap_->set_transform(Transform::Identity());
    bitmap_->clear_rect(0, 0, 1, 1);
    bitmap_->restore();
    return covered;
  }
  void probe_path(const Look& s) {
    using Meets = Look::Meets;
    if (!meets_box(s)) return;
    const bool fill = s.meets == Meets::Fill || s.meets == Meets::All || (s.meets == Meets::Painted && s.fill.kind != Paint::Kind::None);
    const bool stroke = s.stroke_width > 0 && (s.meets == Meets::Stroke || s.meets == Meets::All || (s.meets == Meets::Painted && s.stroke.kind != Paint::Kind::None));
    CanvasState& st = bitmap_->state();
    const CanvasPaint black;
    bool met = false;
    if (fill) {
      st.fill = black;
      ok_ &= bitmap_->fill_path(nullptr, s.even_odd);
      met = probe_pixel();
    }
    if (stroke && !met) {
      set_stroke(s, black);
      ok_ &= bitmap_->stroke_path(nullptr);
      st.dash_count = 0;
      met = probe_pixel();
    }
    if (met) probe_found(0);
  }
  // Does a clip path let the place through?
  bool probe_clip(const Reference& clip, const dom::Node* n, StringView tag, const Look& s, int depth) {
    const Transform ctm = bitmap_->state().ctm;
    Measure measure;
    double x, y;
    if (!transform_invert(ctm, &measure.inverse) || !probe_place(&x, &y)) return false;
    List<uint32_t>* const found = probed_;
    probed_ = nullptr;
    measuring_ = &measure;
    bitmap_->save();
    shape(n, tag, s, depth);
    bitmap_->restore();
    measuring_ = nullptr;
    SvgFilterFrame frame;
    const double area = tr_a(ctm) * tr_d(ctm) - tr_b(ctm) * tr_c(ctm), scale = fmath::sqrt(area < 0 ? -area : area);
    frame.scale_x = frame.scale_y = scale > 0 ? scale : 1;
    frame.width = frame.height = 1;
    frame.origin_x = x - 0.5 / frame.scale_x, frame.origin_y = y - 0.5 / frame.scale_y;
    frame.view_width = view_w_, frame.view_height = view_h_;
    uint32_t pixel = 0xFF000000u;
    const bool shows = clip_pixels(clip, measure.box, frame, ArrayView<uint32_t>(&pixel, 1));
    probed_ = found;
    return shows && (pixel >> 24) >= 128;
  }

  void measure_point(double device_x, double device_y, double reach) {
    double x, y;
    transform_point(measuring_->inverse, device_x, device_y, &x, &y);
    measuring_->box.add(x, y);
    measuring_->ink.add(x - reach, y - reach);
    measuring_->ink.add(x + reach, y + reach);
  }
  void measure_box(double x, double y, double w, double h) {
    for (const double px : {x, x + w})
      for (const double py : {y, y + h}) {
        double dx, dy;
        transform_point(bitmap_->state().ctm, px, py, &dx, &dy);
        measure_point(dx, dy, 0);
      }
  }
  // How far the stroke of a shape in the current user space goes out, in the one of the element.
  double stroke_reach(const Look& s) const {
    if (s.stroke.kind == Paint::Kind::None || !(s.stroke_width > 0)) return 0;
    const Transform m = transform_times(measuring_->inverse, bitmap_->state().ctm);
    const double area = tr_a(m) * tr_d(m) - tr_b(m) * tr_c(m);
    return s.stroke_width / 2 * (s.join == 0 && s.miter > 1.5 ? s.miter : 1.5) * fmath::sqrt(area < 0 ? -area : area);
  }
  void measure_path(const Path& path, const Look& s) {
    List<CanvasPoint> points(a_);
    List<Path::Sub> subs(a_);
    if (!path.flatten(Transform::Identity(), &points, &subs)) [[unlikely]] {
      ok_ = false;
      return;
    }
    const double reach = stroke_reach(s);
    for (const CanvasPoint& p : points) measure_point(p.x, p.y, reach);
  }
  void measure_run(const TextRun& run, const Look& s, double ascent, double descent) {
    const double angle = run.rotate * kPi / 180, c = fmath::cos(angle), d = fmath::sin(angle), reach = stroke_reach(s) + s.font_size * 0.3;   // (letters that lean out of their box)
    for (const double dx : {0.0, run.width})
      for (const double dy : {-ascent, descent}) {
        double x, y;
        transform_point(bitmap_->state().ctm, run.x + c * dx - d * dy, run.y + d * dx + c * dy, &x, &y);
        measure_point(x, y, reach);
      }
  }

  // The steps of a filter property.
  struct FilterStep {
    const dom::Node* element = nullptr;   // url(): a <filter> ...
    FilterBox region;                     // ... and where it works, in user space
    SvgFilterStep function;
  };
  // Reads the property. False if it is to be left alone as a whole (a mistake, an address that is none of a filter); `*nothing`: the element is not shown.
  bool filter_steps(const Look& s, const Box& bounds, List<FilterStep>* out, bool* nothing) {
    const StringView v = s.filter.view();
    for (uint64_t i = 0; i < v.size();) {
      while (i < v.size() && is_sep(v[i])) ++i;
      if (i >= v.size()) break;
      const uint64_t open = v.find('(', i);
      if (open == StringView::npos) return false;
      uint64_t close = open;
      for (uint32_t depth = 0; close < v.size(); ++close) {
        depth += v[close] == '(';
        if (v[close] == ')' && --depth == 0) break;
      }
      if (close >= v.size()) return false;
      const StringView name = v.substr(i, open - i).trimmed();
      StringView inside = v.substr(open + 1, close - open - 1).trimmed();
      i = close + 1;
      FilterStep step;
      if (name.equals_ignore_case("url")) {
        if (inside.size() >= 2 && (inside[0] == '"' || inside[0] == '\'')) inside = inside.substr(1, inside.size() - 2);
        step.element = inside.starts_with('#') ? by_id(inside.substr(1)) : nullptr;
        if (!step.element || !step.element->is_tag("filter")) return false;
        const bool user = attr(step.element, "filterunits").trimmed().equals("userSpaceOnUse");
        const double w = bounds.empty() ? 0 : bounds.x1 - bounds.x0, h = bounds.empty() ? 0 : bounds.y1 - bounds.y0;
        if (!user && (w <= 0 || h <= 0)) *nothing = true;
        const auto part = [&](const char* attribute, double fallback, double whole) {
          double d;
          const StringView text = attr(step.element, attribute);
          if (user) return read_length(text, whole, &d) ? d : fallback * whole;
          return (number_value(text, &d) ? d : fallback) * whole;   // (a fraction of the box)
        };
        step.region = {part("x", -0.1, user ? view_w_ : w), part("y", -0.1, user ? view_h_ : h), part("width", 1.2, user ? view_w_ : w), part("height", 1.2, user ? view_h_ : h)};
        if (!user) step.region.x += bounds.x0, step.region.y += bounds.y0;
        if (!(step.region.width > 0) || !(step.region.height > 0)) *nothing = true;
      } else if (!parse_filter_function(name, inside, s.color, s.font_size, &step.function)) {
        return false;
      }
      if (!out->push_back(step)) [[unlikely]] return ok_ = false;
    }
    return true;
  }

  // Draws the element on a layer, has the filter work on that, and puts it on the picture with the opacity of the element.
  void layered(const dom::Node* n, StringView tag, const Look& s, int depth) {
    Look inner = copy(s);
    inner.opacity = 1;
    const Transform ctm = bitmap_->state().ctm;
    Measure measure;
    if (!transform_invert(ctm, &measure.inverse)) return;
    measuring_ = &measure;
    bitmap_->save();
    shape(n, tag, inner, depth);
    bitmap_->restore();
    measuring_ = nullptr;
    List<FilterStep> steps(a_);
    bool nothing = false;
    if (!clipping_ && !filter_steps(s, measure.box, &steps, &nothing)) steps.clear(), nothing = false;
    if (nothing || !ok_) return;
    // the part of the user space that the layer is for: the ink, the regions of the filters, and what blurs and shadows add
    Box cover, reach = measure.ink;
    const auto join = [&](const Box& b) {
      if (b.empty()) return;
      cover.add(b.x0, b.y0);
      cover.add(b.x1, b.y1);
    };
    if (steps.count() == 0 || !steps[0].element) join(reach);
    for (const FilterStep& step : steps) {
      if (step.element) {
        reach = Box();
        reach.add(step.region.x, step.region.y);
        reach.add(step.region.x + step.region.width, step.region.y + step.region.height);
      } else if (!reach.empty() && (step.function.kind == SvgFilterStep::Kind::Blur || step.function.kind == SvgFilterStep::Kind::DropShadow)) {
        const double soft = 3 * step.function.amount + 1, dx = step.function.dx, dy = step.function.dy;
        reach = {reach.x0 - soft + (dx < 0 ? dx : 0), reach.y0 - soft + (dy < 0 ? dy : 0), reach.x1 + soft + (dx > 0 ? dx : 0), reach.y1 + soft + (dy > 0 ? dy : 0)};
      }
      join(reach);
    }
    if (cover.empty()) return;
    const double scale_x = fmath::sqrt(tr_a(ctm) * tr_a(ctm) + tr_b(ctm) * tr_b(ctm)), scale_y = fmath::sqrt(tr_c(ctm) * tr_c(ctm) + tr_d(ctm) * tr_d(ctm));
    if (!(scale_x > 0) || !(scale_y > 0)) return;
    // what is far outside of the picture is left out (a little of it may be blurred into it)
    const double margin = steps.count() ? 256 : 2, right = bitmap_->width() + margin, bottom = bitmap_->height() + margin;
    Box seen;
    for (const double cx : {-margin, right})
      for (const double cy : {-margin, bottom}) {
        double x, y;
        transform_point(measure.inverse, cx, cy, &x, &y);
        seen.add(x, y);
      }
    cover = {cover.x0 > seen.x0 ? cover.x0 : seen.x0, cover.y0 > seen.y0 ? cover.y0 : seen.y0, cover.x1 < seen.x1 ? cover.x1 : seen.x1, cover.y1 < seen.y1 ? cover.y1 : seen.y1};
    if (!(cover.x1 > cover.x0) || !(cover.y1 > cover.y0)) return;
    SvgFilterFrame frame;
    frame.bounds = measure.box.empty() ? FilterBox() : FilterBox{measure.box.x0, measure.box.y0, measure.box.x1 - measure.box.x0, measure.box.y1 - measure.box.y0};
    frame.view_width = view_w_;
    frame.view_height = view_h_;
    frame.scale_x = scale_x;
    frame.scale_y = scale_y;
    const double most = static_cast<double>(steps.count() ? SvgFilterFrame::kMaxPixels : CanvasBitmap::kMaxPixels / 4);
    const double pixels = (cover.x1 - cover.x0) * scale_x * ((cover.y1 - cover.y0) * scale_y);
    // pixel for pixel where the drawing is not turned: the layer then starts at a whole pixel of the picture
    const bool exact = transform_axis_aligned(ctm) && tr_a(ctm) > 0 && tr_d(ctm) > 0 && pixels <= most;
    int32_t left = 0, top = 0;
    const auto floor_of = [](double v) { return static_cast<int32_t>(v) - (v < static_cast<int32_t>(v)); };
    if (exact) {
      left = floor_of(cover.x0 * tr_a(ctm) + tr_e(ctm));
      top = floor_of(cover.y0 * tr_d(ctm) + tr_f(ctm));
      frame.width = static_cast<uint32_t>(floor_of(cover.x1 * tr_a(ctm) + tr_e(ctm)) + 1 - left);
      frame.height = static_cast<uint32_t>(floor_of(cover.y1 * tr_d(ctm) + tr_f(ctm)) + 1 - top);
      frame.origin_x = (left - tr_e(ctm)) / tr_a(ctm);
      frame.origin_y = (top - tr_f(ctm)) / tr_d(ctm);
    } else {
      const double by = pixels > most ? fmath::sqrt(most / pixels) : 1;
      frame.scale_x = scale_x * by;
      frame.scale_y = scale_y * by;
      // where the drawing is mirrored, or turned by a quarter, the pixels of the layer still fall on those of the picture
      const auto start = [&](double from, double scale, double along, double across, double e, double f) {
        const double move = along != 0 ? (along > 0 ? e : -e) : (across > 0 ? f : -f), whole = from * scale + move;
        return (whole - (along == 0 || across == 0 ? whole - floor_of(whole) : 0) - move) / scale;
      };
      frame.origin_x = start(cover.x0, frame.scale_x, tr_a(ctm), tr_b(ctm), tr_e(ctm), tr_f(ctm));
      frame.origin_y = start(cover.y0, frame.scale_y, tr_c(ctm), tr_d(ctm), tr_e(ctm), tr_f(ctm));
      const auto size = [](double length) {
        const double pixels_needed = length + 1;
        return static_cast<uint32_t>(pixels_needed < CanvasBitmap::kMaxDimension ? pixels_needed : CanvasBitmap::kMaxDimension);
      };
      frame.width = size((cover.x1 - frame.origin_x) * frame.scale_x);
      frame.height = size((cover.y1 - frame.origin_y) * frame.scale_y);
    }
    // (a clip or mask that shows nothing: the element is not drawn)
    const Reference clip = clip_of(s), mask = clipping_ ? Reference() : mask_of(s);
    UniquePointer<CanvasBitmap> layer = UniquePointer<CanvasBitmap>::make(a_, a_, frame.width, frame.height);
    if (!layer || !layer->valid()) [[unlikely]] {
      ok_ = false;
      return;
    }
    layer->set_transform(make_transform(frame.scale_x, 0, 0, frame.scale_y, -frame.origin_x * frame.scale_x, -frame.origin_y * frame.scale_y));
    {
      const OnLayer on(*this, *layer);
      shape(n, tag, inner, depth);
    }
    ImageSource drawn = layer->snapshot();
    ArrayView<uint32_t> filtered;
    if (steps.count() && ok_) {
      SvgFilterRun run(a_, frame, *this);
      bool good = run.begin(drawn);
      for (uint64_t i = 0; i < steps.count() && good; ++i) good = steps[i].element ? run.run_element(steps[i].element, steps[i].region) : run.run_function(steps[i].function);
      layer.reset();
      filtered = allocate_view<uint32_t>(a_, uint64_t{frame.width} * frame.height);
      ok_ = ok_ && good && run.finish(filtered);
      drawn.pixels = filtered;
      drawn.width = drawn.pitch = frame.width;
      drawn.height = frame.height;
    }
    if ((clip || mask) && ok_ && drawn.valid()) {
      if (filtered.empty()) {
        filtered = allocate_view<uint32_t>(a_, uint64_t{frame.width} * frame.height);
        if (!filtered.empty())
          for (uint32_t y = 0; y < frame.height; ++y)
            (void)filtered.subview(uint64_t{y} * frame.width, frame.width).copy_from(drawn.pixels.subview(uint64_t{y} * drawn.pitch, frame.width));
        drawn.pixels = filtered;
        drawn.pitch = frame.width;
      }
      if (filtered.empty()) [[unlikely]] ok_ = false;
      else {
        Style own;
        LayerMask layers;
        const bool layered = mask.layers && layer_mask(n, s, measure.box, &own, &layers);
        if (!cut_out(clip, mask, measure.box, frame, filtered, layered ? &layers : nullptr)) filtered.fill(0);
      }
    }
    if (ok_ && drawn.valid()) {
      bitmap_->state().global_alpha = s.opacity < 0 ? 0 : s.opacity > 1 ? 1 : s.opacity;
      if (exact) {
        bitmap_->set_transform(Transform::Identity());
        ok_ &= bitmap_->draw_image(drawn, 0, 0, frame.width, frame.height, left, top, frame.width, frame.height);
      } else {
        ok_ &= bitmap_->draw_image(drawn, 0, 0, frame.width, frame.height, frame.origin_x, frame.origin_y, frame.width / frame.scale_x, frame.height / frame.scale_y);
      }
      bitmap_->state().global_alpha = 1;
    }
    release_view(a_, filtered);
  }

  // --- Clips and masks
  Reference clip_of(const Look& s) const {
    Reference out;
    const StringView v = s.clip_path.view();
    if (v.empty()) return out;
    const StringView id = reference_id(v);
    if (!id.empty()) {
      out.element = by_id(id);
      if (out.element && !out.element->is_tag("clippath")) out.element = nullptr;   // (an address that leads nowhere: not clipped)
    } else {
      ClipPath parsed;
      if (StyleSheet::parse_clip_path(v, s.font_size, &parsed) && parsed.kind != ClipPath::None && parsed.kind != ClipPath::Url && parsed.kind != ClipPath::Box) out.shape = v;
    }
    return out;
  }
  static bool is_one_layer(StringView v) {
    int depth = 0;
    for (const char c : v) {
      depth += (c == '(') - (c == ')');
      if (c == ',' && depth == 0) return false;
    }
    return true;
  }
  Reference mask_of(const Look& s) const {
    Reference out;
    const StringView v = s.mask.view(), id = reference_id(v);
    out.element = id.empty() || !is_one_layer(v) ? nullptr : by_id(id);
    if (out.element && !out.element->is_tag("mask")) out.element = nullptr;
    out.layers = styles_ && (id.empty() || !is_one_layer(v)) && v.contains("(");
    return out;
  }

  // An element with the layers of its mask-image.
  struct LayerMask {
    const dom::Node* element = nullptr;
    const Style* style = nullptr;
    const StyleSheet* sheet = nullptr;
    Box border, padding, content;   // (of a drawing: with its stroke, without, and its view)
    bool drawing = false;
    graphics::CornerRadii radii;    // (of the border box of a box of a page)
  };

  // Takes what the clip and the mask leave of the pixels of a layer. False if that is nothing at all.
  bool cut_out(const Reference& clip, const Reference& mask, const Box& box, const SvgFilterFrame& frame, ArrayView<uint32_t> pixels, const LayerMask* layers) {
    if (clip && !clip_pixels(clip, box, frame, pixels)) return false;
    if (mask.layers) return layers && mask_layers(*layers, frame, pixels);
    return !mask || mask_pixels(mask.element, box, frame, pixels);
  }

  // --- The layers of mask-image
  // The same for an element of the drawing, whose box is `box`. False if there is nothing to read them from.
  bool layer_mask(const dom::Node* n, const Look& s, const Box& box, Style* own, LayerMask* out) const {
    if (!styles_ || !styles_->svg_style(n, own)) return false;
    const double half = s.stroke.kind == Paint::Kind::None || !(s.stroke_width > 0) ? 0 : s.stroke_width / 2;
    *out = {n, own, &styles_->svg_sheet(), box, box, {0, 0, view_w_, view_h_}, true, {}};
    if (!box.empty()) out->border = {box.x0 - half, box.y0 - half, box.x1 + half, box.y1 + half};
    return true;
  }

  // How the tiles of a layer lie along one axis of the user space: from `start`, each `size` long.
  struct TileRow {
    double start = 0, size = 0, pitch = 0;
    bool repeats = false;
    // Where in its tile a place is; below 0 between them.
    double within(double at) const {
      at -= start;
      if (repeats) at -= whole_below(at / pitch) * pitch;
      return at < size ? at : -1;
    }
  };
  static TileRow tile_row(double from, double length, double size, const AxisPos& position, RepeatMode repeat) {
    TileRow row;
    if (!(size > 0) || !(length > 0)) return row;
    const double fits = length / size;
    if (repeat == RepeatMode::Round) size = length / (fits < 1.5 ? 1 : whole_below(fits + 0.5));
    row.size = row.pitch = size;
    row.repeats = repeat != RepeatMode::NoRepeat;
    row.start = from + (length - size) * position.percent_x100 / 10000.0 + position.px100 / 100.0;
    if (repeat == RepeatMode::Space) {
      const double whole = whole_below(fits + 1e-6);
      row.repeats = whole >= 2;   // (one that fits only once lies where its position says)
      if (row.repeats) row.start = from, row.pitch = size + (length - whole * size) / (whole - 1);
    }
    return row;
  }

  // Draws one layer: how much it lets through of each pixel, of 255.
  void layer_coverage(const LayerMask& of, const BackgroundLayer& layer, const SvgFilterFrame& frame, ArrayView<uint8_t> out) {
    out.fill(0);
    const auto boxed = [&of](BackgroundBox box, BackgroundLayer::DrawingBox drawing) -> const Box& {
      if (of.drawing) return drawing == BackgroundLayer::Fill ? of.padding : drawing == BackgroundLayer::View ? of.content : of.border;
      return box == BackgroundBox::PaddingBox ? of.padding : box == BackgroundBox::ContentBox ? of.content : of.border;
    };
    const Box& origin = boxed(layer.origin, layer.drawing_origin);
    const double w = origin.x1 - origin.x0, h = origin.y1 - origin.y0;
    if (origin.empty() || !(w > 0) || !(h > 0)) return;
    if (layer.image == BackgroundLayer::Url && layer.url.starts_with('#')) {   // a <mask>
      const dom::Node* mask = by_id(layer.url.substr(1));
      if (!mask || !mask->is_tag("mask")) return;
      ArrayView<uint32_t> full = allocate_view<uint32_t>(a_, out.size());
      if (full.empty()) [[unlikely]] {
        ok_ = false;
        return;
      }
      full.fill(0xFF000000u);
      if (mask_pixels(mask, of.drawing ? of.padding : of.border, frame, full))
        for (uint64_t i = 0; i < out.size(); ++i) out[i] = static_cast<uint8_t>(full[i] >> 24);
      release_view(a_, full);
      return;
    }
    const bool gradient = layer.image == BackgroundLayer::GradientImage;
    media::Image own(a_);
    ImageSource picture;
    if (!gradient && (layer.image != BackgroundLayer::Url || !read_picture(of.element, layer.url, &own, &picture) || !picture.valid())) return;   // (none, or not there: nothing gets through)
    // the size of a tile
    double tw = gradient ? w : picture.width, th = gradient ? h : picture.height;
    const double natural_w = tw, natural_h = th;
    if (layer.size_mode == BackgroundLayer::Explicit) {
      const bool free_w = layer.size_w.is_auto(), free_h = layer.size_h.is_auto();
      if (!free_w) tw = paint::dimension_px(layer.size_w, static_cast<float>(w));
      if (!free_h) th = paint::dimension_px(layer.size_h, static_cast<float>(h));
      if (free_w && !free_h && !gradient) tw = natural_w * th / natural_h;
      if (free_h && !free_w && !gradient) th = natural_h * tw / natural_w;
    } else if (layer.size_mode != BackgroundLayer::Auto) {
      const double across = w / natural_w, down = h / natural_h, by = (across > down) == (layer.size_mode == BackgroundLayer::Cover) ? across : down;
      tw = natural_w * by, th = natural_h * by;
    }
    const TileRow columns = tile_row(origin.x0, w, tw, layer.position_x, layer.repeat_x), rows = tile_row(origin.y0, h, th, layer.position_y, layer.repeat_y);
    if (!(columns.size > 0) || !(rows.size > 0)) return;
    // how much of a pixel is in the box that cuts the layer off
    const Box& clip = boxed(layer.clip, layer.drawing_clip);
    const double px = 1 / frame.scale_x, py = 1 / frame.scale_y;
    const auto part = [&layer](double from, double size, double lo, double hi) {
      if (layer.unclipped) return 1.0;
      const double inside = (from + size < hi ? from + size : hi) - (from > lo ? from : lo);
      return inside > 0 ? inside / size : 0.0;
    };
    const auto seen = [&layer](uint32_t c) {
      const uint32_t bright = layer.luminance ? (2126u * ((c >> 16) & 255) + 7152u * ((c >> 8) & 255) + 722u * (c & 255) + 5000) / 10000 : 255;
      return static_cast<double>(bright * (c >> 24)) / 255;
    };
    if (gradient) {
      paint::GradientData data;
      const uint32_t ink = of.style->color_argb_set ? of.style->color_argb : of.style->color ? of.style->color : 0xFF000000u;
      if (!paint::place_gradient(layer.gradient, ink, 0, 0, static_cast<float>(columns.size), static_cast<float>(rows.size), static_cast<float>(px < py ? px : py), &data)) return;
      for (uint32_t y = 0; y < frame.height; ++y) {
        const double uy = frame.origin_y + y * py, in_y = part(uy, py, clip.y0, clip.y1), ty = rows.within(uy + py / 2);
        if (in_y <= 0 || ty < 0) continue;
        const ArrayView<uint8_t> line = out.subview(uint64_t{y} * frame.width, frame.width);
        for (uint32_t x = 0; x < frame.width; ++x) {
          const double ux = frame.origin_x + x * px, in = part(ux, px, clip.x0, clip.x1) * in_y, tx = columns.within(ux + px / 2);
          if (in <= 0 || tx < 0) continue;
          line[x] = static_cast<uint8_t>(seen(paint::gradient_color(data, paint::gradient_at(data, static_cast<float>(tx), static_cast<float>(ty)))) * in + 0.5);
        }
      }
      return;
    }
    CanvasBitmap tiles(a_, frame.width, frame.height);
    if (!tiles.valid()) [[unlikely]] {
      ok_ = false;
      return;
    }
    tiles.set_transform(frame_transform(frame));
    // the tiles that can be seen: in the layer's pixels, and in the box that cuts them off
    const auto range = [&layer](const TileRow& row, double from, double to, double lo, double hi, int32_t* first, int32_t* count) {
      if (!layer.unclipped) from = from > lo ? from : lo, to = to < hi ? to : hi;
      *first = 0, *count = to > from;
      if (!row.repeats || !*count) return;
      const double start = whole_below((from - row.start) / row.pitch), end = whole_below((to - row.start) / row.pitch) + 1;
      constexpr double kMost = 1000;
      *first = static_cast<int32_t>(start < -1e9 ? -1e9 : start > 1e9 ? 1e9 : start), *count = static_cast<int32_t>(end - start < kMost ? end - start : kMost);
    };
    int32_t first_x, count_x, first_y, count_y;
    range(columns, frame.origin_x, frame.origin_x + frame.width * px, clip.x0, clip.x1, &first_x, &count_x);
    range(rows, frame.origin_y, frame.origin_y + frame.height * py, clip.y0, clip.y1, &first_y, &count_y);
    for (int32_t j = 0; j < count_y && ok_; ++j)
      for (int32_t i = 0; i < count_x && ok_; ++i)
        ok_ &= tiles.draw_image(picture, 0, 0, natural_w, natural_h, columns.start + (first_x + i) * columns.pitch, rows.start + (first_y + j) * rows.pitch, columns.size, rows.size);
    const ImageSource drawn = tiles.snapshot();
    if (!ok_ || !drawn.valid()) return;
    for (uint32_t y = 0; y < frame.height; ++y) {
      const double in_y = part(frame.origin_y + y * py, py, clip.y0, clip.y1);
      const ArrayView<const uint32_t> from = drawn.pixels.subview(uint64_t{y} * drawn.pitch, frame.width);
      const ArrayView<uint8_t> line = out.subview(uint64_t{y} * frame.width, frame.width);
      for (uint32_t x = 0; x < frame.width; ++x) line[x] = static_cast<uint8_t>(seen(from[x]) * in_y * part(frame.origin_x + x * px, px, clip.x0, clip.x1) + 0.5);
    }
  }

  // The corners of a box of a page that are rounded cut a layer off too, as those of its border box with what lies between taken away.
  static void round_off(const LayerMask& of, BackgroundBox box, const SvgFilterFrame& frame, ArrayView<uint8_t> coverage) {
    const graphics::CornerRadii& r = of.radii;
    if (!(r.tl_x > 0 || r.tr_x > 0 || r.br_x > 0 || r.bl_x > 0)) return;
    const Box& b = box == BackgroundBox::PaddingBox ? of.padding : box == BackgroundBox::ContentBox ? of.content : of.border;
    const float left = static_cast<float>(b.x0 - of.border.x0), top = static_cast<float>(b.y0 - of.border.y0), right = static_cast<float>(of.border.x1 - b.x1), bottom = static_cast<float>(of.border.y1 - b.y1);
    const auto less = [](float radius, float by) { return radius > by ? radius - by : 0.0f; };
    const graphics::CornerRadii inner{less(r.tl_x, left), less(r.tl_y, top), less(r.tr_x, right), less(r.tr_y, top), less(r.br_x, right), less(r.br_y, bottom), less(r.bl_x, left), less(r.bl_y, bottom)};
    const paint::RRect shape = paint::RRect::make(static_cast<float>(b.x0 - frame.origin_x), static_cast<float>(b.y0 - frame.origin_y), static_cast<float>(b.x1 - b.x0), static_cast<float>(b.y1 - b.y0), inner);
    for (uint32_t y = 0; y < frame.height; ++y) {
      const ArrayView<uint8_t> line = coverage.subview(uint64_t{y} * frame.width, frame.width);
      for (uint32_t x = 0; x < frame.width; ++x) line[x] = static_cast<uint8_t>(line[x] * shape.coverage(static_cast<int32_t>(x), static_cast<int32_t>(y)) + 0.5f);
    }
  }

  // Leaves of the pixels what the layers of a mask let through together.
  bool mask_layers(const LayerMask& of, const SvgFilterFrame& frame, ArrayView<uint32_t> pixels) {
    List<BackgroundLayer> layers(a_);
    if (!of.sheet->mask_layers(*of.style, &layers) || layers.empty()) return true;   // (a mistake: it is not masked)
    const uint64_t count = uint64_t{frame.width} * frame.height;
    ArrayView<uint8_t> all = allocate_view<uint8_t>(a_, count), one = allocate_view<uint8_t>(a_, count);
    if (all.empty() || one.empty()) [[unlikely]] ok_ = false;
    for (uint64_t i = layers.count(); i > 0 && ok_; --i) {   // (the last one is at the bottom)
      const BackgroundLayer& layer = layers[i - 1];
      layer_coverage(of, layer, frame, one);
      if (!of.drawing && !layer.unclipped) round_off(of, layer.clip, frame, one);
      if (i == layers.count()) {
        (void)all.copy_from(one);
        continue;
      }
      // how much is left of the layer where the ones below let something through, and how much of those where it does
      const bool upper_under = layer.composite == BackgroundLayer::Intersect, upper_free = !upper_under, lower_free = layer.composite == BackgroundLayer::Exclude, lower_whole = layer.composite == BackgroundLayer::Add;
      for (uint64_t k = 0; k < count; ++k) {
        const uint32_t up = one[k], low = all[k];
        const uint32_t sum = upper_free * up * (255 - low) + upper_under * up * low + lower_free * low * (255 - up) + lower_whole * low * 255;
        all[k] = static_cast<uint8_t>((sum + 127) / 255);
      }
    }
    if (ok_)
      for (uint64_t k = 0; k < count; ++k) pixels[k] = ((pixels[k] >> 24) * all[k] + 127) / 255 << 24 | (pixels[k] & 0x00FFFFFFu);
    release_view(a_, all);
    release_view(a_, one);
    return ok_;
  }
  static Transform frame_transform(const SvgFilterFrame& f) { return make_transform(f.scale_x, 0, 0, f.scale_y, -f.origin_x * f.scale_x, -f.origin_y * f.scale_y); }

  // Multiplies the alpha of the pixels with a number of 0 to 255 for each pixel of the layer.
  template <typename Coverage>
  static void fade(ArrayView<uint32_t> pixels, const ImageSource& by, const Coverage& coverage) {
    for (uint32_t y = 0; y < by.height; ++y) {
      const ArrayView<const uint32_t> from = by.pixels.subview(uint64_t{y} * by.pitch, by.width);
      const ArrayView<uint32_t> to = pixels.subview(uint64_t{y} * by.width, by.width);
      for (uint32_t x = 0; x < by.width; ++x) to[x] = (((to[x] >> 24) * coverage(from[x]) + 127) / 255) << 24 | (to[x] & 0x00FFFFFFu);
    }
  }

  bool clip_pixels(const Reference& clip, const Box& box, const SvgFilterFrame& frame, ArrayView<uint32_t> pixels) {
    CanvasBitmap layer(a_, frame.width, frame.height);
    if (!layer.valid()) [[unlikely]] return ok_ = false;
    layer.set_transform(frame_transform(frame));
    if (!clip.element) {
      const OnLayer on(*this, layer);
      if (!css_shape(clip.shape, box)) return false;
    } else {
      const dom::Node* n = clip.element;
      if (!enter(n)) return false;
      const bool by_box = attr(n, "clippathunits").trimmed().equals("objectBoundingBox"), before = clipping_;
      const bool flat = by_box && (box.empty() || box.x1 == box.x0 || box.y1 == box.y0);
      const Look look = resolved_style(n);
      if (!flat) {
        const OnLayer on(*this, layer);
        Transform moved = Transform::Identity();
        if (transform_of(n, "clippath", look, 0, &moved)) layer.transform_by(moved);
        if (by_box) layer.transform_by(make_transform(box.x1 - box.x0, 0, 0, box.y1 - box.y0, box.x0, box.y0));
        clipping_ = true;
        for (const dom::Node* c = n->first_child; c && ok_; c = c->next)
          if (c->is_element() && !is_structure(c->name.view())) node(c, look, 0);   // (groups do not count here)
        clipping_ = before;
      }
      // the clip path may be clipped itself
      const Reference outer = clip_of(look);
      bool shows = !flat;
      if (shows && outer) shows = clip_pixels(outer, box, frame, pixels);
      leave();
      if (!shows) return false;
    }
    const ImageSource drawn = layer.snapshot();
    if (!drawn.valid()) return false;
    fade(pixels, drawn, [](uint32_t c) { return c >> 24; });
    return true;
  }

  // Fills a shape of the style sheets, for an element with that box.
  bool css_shape(StringView text, const Box& box) {
    ClipPath shape;
    if (!StyleSheet::parse_clip_path(text, 16, &shape) || box.empty()) return false;
    Box area = box;
    if (text.contains("view-box")) area.x0 = area.y0 = 0, area.x1 = view_w_, area.y1 = view_h_;
    const double w = area.x1 - area.x0, h = area.y1 - area.y0;
    const auto place = [](const Dimension& d, double whole) { return d.kind == Dimension::Percent ? whole * d.x100 / 10000.0 : d.kind == Dimension::Px ? d.x100 / 100.0 : 0.0; };
    Path& path = bitmap_->path();
    path.clear();
    switch (shape.kind) {
      case ClipPath::Inset: {
        const double top = place(shape.inset[0], h), right = place(shape.inset[1], w), bottom = place(shape.inset[2], h), left = place(shape.inset[3], w);
        if (!(left + right < w) || !(top + bottom < h)) return false;
        double rx[4], ry[4], by = 1;
        const double iw = w - left - right, ih = h - top - bottom;
        for (int i = 0; i < 4; ++i) rx[i] = place(shape.round[i].h, w), ry[i] = place(shape.round[i].v, h);
        const auto fit = [&by](double sum, double room) { by = sum > 0 && room / sum < by ? room / sum : by; };   // (corners that would meet are made smaller together)
        fit(rx[0] + rx[1], iw), fit(rx[3] + rx[2], iw), fit(ry[0] + ry[3], ih), fit(ry[1] + ry[2], ih);
        for (int i = 0; i < 4; ++i) rx[i] *= by, ry[i] *= by;
        rounded(&path, area.x0 + left, area.y0 + top, iw, ih, rx, ry);
        break;
      }
      case ClipPath::Circle:
      case ClipPath::Ellipse: {
        const double cx = area.x0 + shape.center_x.percent_x100 / 10000.0 * w + shape.center_x.px100 / 100.0, cy = area.y0 + shape.center_y.percent_x100 / 10000.0 * h + shape.center_y.px100 / 100.0;
        const auto side = [&](double near, double far) {
          near = near < 0 ? -near : near, far = far < 0 ? -far : far;
          return shape.radius_far ? (near > far ? near : far) : (near < far ? near : far);
        };
        const double across = side(cx - area.x0, area.x1 - cx), down = side(cy - area.y0, area.y1 - cy);
        double rx, ry;
        if (shape.kind == ClipPath::Circle) {
          rx = ry = shape.radius_x.is_auto() ? (shape.radius_far ? (across > down ? across : down) : (across < down ? across : down)) : place(shape.radius_x, fmath::sqrt((w * w + h * h) / 2));
        } else {
          rx = shape.radius_x.is_auto() ? across : place(shape.radius_x, w);
          ry = shape.radius_y.is_auto() ? down : place(shape.radius_y, h);
        }
        if (!(rx > 0) || !(ry > 0)) return false;
        path.ellipse(cx, cy, rx, ry, 0, 0, 2 * kPi, false);
        path.close();
        break;
      }
      case ClipPath::Polygon:
        for (uint32_t i = 0; i < shape.point_count; ++i) {
          const double x = area.x0 + place(shape.points_x[i], w), y = area.y0 + place(shape.points_y[i], h);
          if (i) path.line_to(x, y);
          else path.move_to(x, y);
        }
        path.close();
        break;
      case ClipPath::Path: {
        Box ignored;
        bitmap_->transform_by(make_transform(1, 0, 0, 1, area.x0, area.y0));
        path_data(shape.path_data, &bitmap_->path(), &ignored, nullptr);
        break;
      }
      default: return false;
    }
    bitmap_->state().fill = CanvasPaint();
    ok_ &= bitmap_->fill_path(nullptr, shape.evenodd);
    return true;
  }

  // Draws a <mask> on a layer of its own, and leaves of the pixels what it lets through: by its brightness and alpha, or (mask-type: alpha) by its alpha.
  bool mask_pixels(const dom::Node* n, const Box& box, const SvgFilterFrame& frame, ArrayView<uint32_t> pixels) {
    if (!enter(n)) return false;
    const Look look = resolved_style(n);
    const bool user = attr(n, "maskunits").trimmed().equals("userSpaceOnUse"), by_box = attr(n, "maskcontentunits").trimmed().equals("objectBoundingBox");
    const double bw = box.empty() ? 0 : box.x1 - box.x0, bh = box.empty() ? 0 : box.y1 - box.y0;
    const bool flat = !(bw > 0) || !(bh > 0);
    const auto part = [&](const char* name, double fallback, double view, double size) {
      double d;
      const StringView v = attr(n, name);
      if (user) return read_length(v, view, &d) ? d : fallback * view;
      return (number_value(v, &d) ? d : fallback) * size;
    };
    const double x = part("x", -0.1, view_w_, bw) + (user ? 0 : box.x0), y = part("y", -0.1, view_h_, bh) + (user ? 0 : box.y0);
    const double w = part("width", 1.2, view_w_, bw), h = part("height", 1.2, view_h_, bh);
    bool shows = w > 0 && h > 0 && !(flat && (by_box || !user));
    if (shows) {
      CanvasBitmap layer(a_, frame.width, frame.height);
      if (!layer.valid()) [[unlikely]] ok_ = false;
      else {
        const bool before = clipping_;
        clipping_ = false;
        {
          const OnLayer on(*this, layer);
          layer.set_transform(frame_transform(frame));
          Path& edge = layer.path();
          edge.clear();
          edge.rect(x, y, w, h);
          ok_ &= layer.clip_path(nullptr, false);
          edge.clear();
          if (by_box) layer.transform_by(make_transform(bw, 0, 0, bh, box.x0, box.y0));
          children(n, look, 0);
        }
        clipping_ = before;
        const ImageSource drawn = layer.snapshot();
        shows = ok_ && drawn.valid();
        if (shows) {
          uint8_t bright[256];   // (color-interpolation: linearRGB)
          for (uint32_t i = 0; i < 256; ++i) {
            const double v = i / 255.0, linear = v <= 0.04045 ? v / 12.92 : fmath::pow((v + 0.055) / 1.055, 2.4);
            bright[i] = static_cast<uint8_t>((look.linear_mask ? linear : v) * 255 + 0.5);
          }
          if (look.alpha_mask) fade(pixels, drawn, [](uint32_t c) { return c >> 24; });
          else
            fade(pixels, drawn, [&bright](uint32_t c) {
              const uint32_t luminance = 2126u * bright[(c >> 16) & 255] + 7152u * bright[(c >> 8) & 255] + 722u * bright[c & 255];
              return ((luminance + 5000) / 10000 * (c >> 24) + 127) / 255;
            });
        }
      }
    }
    // the mask may be clipped and masked itself
    if (shows) {
      const Reference clip = clip_of(look), mask = mask_of(look);
      Style own;
      LayerMask layers;
      const bool layered = mask.layers && layer_mask(n, look, box, &own, &layers);
      shows = cut_out(clip, mask, box, frame, pixels, layered ? &layers : nullptr);
    }
    leave();
    return shows;
  }

  // Does the opacity of the element have to be put on all of it at once (its parts may lie on each other)?
  static bool needs_layer(StringView tag, const Look& s) {
    if (s.opacity >= 1) return false;
    return is_structure(tag) || tag.equals("use") || tag.equals("text") || has_markers(s) || (s.fill.kind != Paint::Kind::None && s.stroke.kind != Paint::Kind::None);
  }

  // ISvgFilterHost
  SvgFilterLook filter_look(const dom::Node* primitive) override {
    const Look s = resolved_style(primitive);
    return {with_alpha(s.flood_color, s.flood_opacity), s.lighting_color, s.linear_filters};
  }
  bool draw_referenced(StringView id, CanvasBitmap* onto) override {
    const dom::Node* target = by_id(id);
    if (!target || !enter(target)) return false;
    {
      const OnLayer on(*this, *onto);
      const Look around = target->parent && target->parent->is_element() ? resolved_style(target->parent) : Look(a_);
      node(target, around, 0);
    }
    leave();
    return true;
  }
  bool read_picture(const dom::Node* element, StringView address, media::Image* own, ImageSource* out) override {
    if (pictures_) return pictures_->svg_picture(element, address, out);
    ByteBuffer bytes(a_);
    String type(a_);
    if (!address.starts_with("data:") || !decode_data_url(a_, address, &bytes, &type)) return false;   // (a drawing in a file of its own does not load anything from elsewhere)
    if (!media::decode_image(bytes.view(), own) && !rasterize_nested_svg(a_, StringView(bytes.view()), own, fonts_, nesting_ + 1)) return false;
    if (own->width() == 0 || own->height() == 0) return false;
    *out = {own->frame(0), own->width(), own->height(), own->width()};
    return true;
  }

  // What the transform attribute and the CSS properties do to the place of an element. False: nothing.
  bool transform_of(const dom::Node* n, StringView tag, const Look& s, int depth, Transform* out) {
    Transform along = Transform::Identity();   // (what <animateMotion> does comes on top of all the rest)
    const StringView motion = attr(n, "-motion"), moving = attr(n, "-transform");
    if (!motion.empty()) {
      along = read_transform(motion);
      if (written_transform_of(n, tag, s, depth, moving, out)) *out = transform_times(along, *out);
      else *out = along;
      return true;
    }
    return written_transform_of(n, tag, s, depth, moving, out);
  }
  // `moving`: what <animateTransform> has made of it, which goes before the attribute and the style.
  bool written_transform_of(const dom::Node* n, StringView tag, const Look& look, int depth, StringView moving, Transform* out) {
    Look s = copy(look);
    s.origin_x = look.origin_x, s.origin_y = look.origin_y, s.transform_box = look.transform_box;
    s.moves = look.moves && moving.empty(), s.transform_said = look.transform_said;
    const StringView written = !moving.empty() ? moving : s.transform_said ? StringView() : attr(n, "transform");
    if (written.empty() && !s.moves) return false;
    Transform m = written.empty() ? Transform::Identity() : read_transform(written);
    const bool at_corner = s.origin_x.percent_x100 == 0 && s.origin_x.px100 == 0 && s.origin_y.percent_x100 == 0 && s.origin_y.px100 == 0;
    if (!s.moves && at_corner && s.transform_box == Look::TransformBox::View) {
      *out = m;
      return true;
    }
    Box box{0, 0, view_w_, view_h_};
    if (s.transform_box != Look::TransformBox::View) {
      const Transform ctm = bitmap_->state().ctm;
      Measure measure;
      if (!transform_invert(ctm, &measure.inverse)) return false;
      Measure* const before = measuring_;
      measuring_ = &measure;
      bitmap_->save();
      shape(n, tag, s, depth);
      bitmap_->restore();
      measuring_ = before;
      if (measure.box.empty()) return false;   // (nothing to move)
      box = measure.box;
      const bool stroked = s.transform_box == Look::TransformBox::Stroke && s.stroke.kind != Paint::Kind::None && s.stroke_width > 0;
      const double half = stroked ? s.stroke_width / 2 : 0;
      box = {box.x0 - half, box.y0 - half, box.x1 + half, box.y1 + half};
    }
    const double w = box.x1 - box.x0, h = box.y1 - box.y0;
    Style own;
    double flat[16];
    if (s.moves && styles_->svg_style(n, &own) && styles_->svg_sheet().transform_matrix(own, w, h, flat, false))
      m = transform_times(make_transform(flat[0], flat[1], flat[4], flat[5], flat[12], flat[13]), m);   // (seen from the front)
    const double x = box.x0 + w * s.origin_x.percent_x100 / 10000 + s.origin_x.px100 / 100.0, y = box.y0 + h * s.origin_y.percent_x100 / 10000 + s.origin_y.px100 / 100.0;
    *out = transform_times(make_transform(1, 0, 0, 1, x, y), transform_times(m, make_transform(1, 0, 0, 1, -x, -y)));
    return true;
  }

  void node(const dom::Node* n, const Look& parent, int depth) {
    if (!ok_ || !n->is_element() || depth > 24) return;
    const bool seeking = sought_ && !measuring_;
    if (seeking && (located_ || !dom::contains(n, sought_))) return;
    const StringView tag = n->name.view();
    if (tag.equals("defs") || tag.equals("title") || tag.equals("desc") || tag.equals("metadata") || tag.equals("style") || tag.equals("script") || tag.equals("lineargradient") ||
        tag.equals("radialgradient") || tag.equals("clippath") || tag.equals("mask") || tag.equals("marker") || tag.equals("pattern") || tag.equals("symbol") ||
        tag.equals("filter") || tag.equals("stop") || tag.equals("animate") || tag.equals("set") || tag.equals("animatetransform") || tag.equals("animatemotion"))
      return;
    bool none;
    Look s = style_of(n, parent, &none);
    if (none) return;
    bitmap_->save();
    Transform moved = Transform::Identity();
    if (transform_of(n, tag, s, depth, &moved)) bitmap_->transform_by(moved);
    // (what only may be hidden in part: the elements in it, and markers, say so themselves)
    if (seeking) {
      if (n == sought_) take_place(n, tag, s, depth);
      else if (is_structure(tag)) shape(n, tag, s, depth);
    } else if (parts_) {   // (also through <use>: a <foreignObject> that only one shows is laid out where the first one shows it)
      if (tag.equals("foreignobject")) add_part(n, s);
      else if (is_structure(tag) || tag.equals("use")) shape(n, tag, s, depth);
    } else if (probed_ && !clipping_) {
      const uint64_t before = probed_->count();
      const uint32_t held = probe_node_;
      if (probe_node_ == 0 || !in_use_) probe_node_ = n->serial;
      shape(n, tag, s, depth);
      probe_node_ = held;
      if (const Reference clip = clip_of(s); clip && probed_->count() > before && !probe_clip(clip, n, tag, s, depth))
        while (probed_->count() > before) (void)probed_->remove_at(probed_->count() - 1);
    } else if (!s.hidden || measuring_ || is_structure(tag) || tag.equals("text") || tag.equals("use")) {
      const bool cut = clip_of(s) || (!clipping_ && mask_of(s));
      if (!measuring_ && (cut || (!clipping_ && (!s.filter.empty() || needs_layer(tag, s))))) layered(n, tag, s, depth);
      else shape(n, tag, s, depth);
    }
    bitmap_->restore();
  }

  static void keep_matrix(const Transform& m, double (&out)[6]) { out[0] = tr_a(m), out[1] = tr_b(m), out[2] = tr_c(m), out[3] = tr_d(m), out[4] = tr_e(m), out[5] = tr_f(m); }
  // The current transform is that of the element looked for.
  void take_place(const dom::Node* n, StringView tag, const Look& s, int depth) {
    located_ = true;
    const bool view = tag.equals("svg");
    const double before_w = view_w_, before_h = view_h_;
    if (view) enter_view(n, s, length_attr(n, "x", view_w_), length_attr(n, "y", view_h_), length_attr(n, "width", view_w_, view_w_), length_attr(n, "height", view_h_, view_h_));   // (its user space is the one in its viewport)
    Measure measure;
    if (transform_invert(bitmap_->state().ctm, &measure.inverse)) {
      measuring_ = &measure;
      bitmap_->save();
      if (view) children(n, s, depth);
      else shape(n, tag, s, depth);
      bitmap_->restore();
      measuring_ = nullptr;
    }
    view_w_ = before_w, view_h_ = before_h;
    keep_matrix(bitmap_->state().ctm, place_->matrix);
    place_->has_box = !measure.box.empty();
    if (!place_->has_box) return;
    place_->x = measure.box.x0, place_->y = measure.box.y0;
    place_->box_width = measure.box.x1 - measure.box.x0, place_->box_height = measure.box.y1 - measure.box.y0;
  }

  void add_part(const dom::Node* n, const Look& s) {
    const Transform m = transform_times(bitmap_->state().ctm, make_transform(1, 0, 0, 1, length_attr(n, "x", view_w_), length_attr(n, "y", view_h_)));
    DrawingPart part;
    part.element = n->serial;
    part.matrix[0] = tr_a(m), part.matrix[1] = tr_b(m), part.matrix[2] = tr_c(m), part.matrix[3] = tr_d(m), part.matrix[4] = tr_e(m), part.matrix[5] = tr_f(m);
    part.width = length_attr(n, "width", view_w_), part.height = length_attr(n, "height", view_h_);
    part.clips = !s.overflow_shows;
    for (const DrawingPart& seen : *parts_)
      if (seen.element == part.element) return;
    if (part.width > 0 && part.height > 0) ok_ &= parts_->push_back(part);
  }

  void children(const dom::Node* n, const Look& s, int depth) {
    for (const dom::Node* c = n->first_child; c && ok_; c = c->next) node(c, s, depth + 1);
  }

  void shape(const dom::Node* n, StringView tag, const Look& s, int depth) {
    const double before_w = view_w_, before_h = view_h_;
    if (tag.equals("g") || tag.equals("a") || tag.equals("switch")) {
      children(n, s, depth);
      return;
    }
    if (tag.equals("foreignobject")) {
      foreign_object(n, s);
      return;
    }
    if (tag.equals("svg")) {   // (one in the drawing: a viewport of its own)
      const double w = length_attr(n, "width", view_w_, view_w_), h = length_attr(n, "height", view_h_, view_h_);
      if (w <= 0 || h <= 0) return;
      if (sought_ && !measuring_) keep_matrix(bitmap_->state().ctm, place_->viewport);
      enter_view(n, s, length_attr(n, "x", view_w_), length_attr(n, "y", view_h_), w, h);
      children(n, s, depth);
      view_w_ = before_w, view_h_ = before_h;
      return;
    }
    if (tag.equals("use")) {
      const StringView href = href_of(n);
      const dom::Node* target = href.starts_with('#') ? by_id(href.substr(1)) : nullptr;
      if (!target || !enter(target)) return;
      const bool in_use = in_use_;
      in_use_ = true;
      bitmap_->transform_by(make_transform(1, 0, 0, 1, length_attr(n, "x", view_w_), length_attr(n, "y", view_h_)));
      if (target->is_tag("symbol") || target->is_tag("svg")) {   // (as large as the <use> says)
        bool none;
        const Look own = style_of(target, s, &none);
        const bool symbol = target->is_tag("symbol");
        const auto size = [&](const char* name, double view) { return length_attr(n, name, view, symbol ? length_attr(target, name, view, view) : length_attr(target, name, view, view)); };
        const double w = size("width", view_w_), h = size("height", view_h_);
        if (!none && w > 0 && h > 0) {
          enter_view(target, own, symbol ? 0 : length_attr(target, "x", before_w), symbol ? 0 : length_attr(target, "y", before_h), w, h);
          children(target, own, depth);
        }
        view_w_ = before_w, view_h_ = before_h;
      } else if (!clipping_ || !is_structure(target->name.view())) {
        node(target, s, depth + 1);
      }
      in_use_ = in_use;
      leave();
      return;
    }
    if (tag.equals("image")) {
      image(n, s);
      return;
    }
    if (tag.equals("text")) {
      text_element(n, s);
      return;
    }
    Path& path = bitmap_->path();
    path.clear();
    Box box;
    Knots knots(a_);
    if (shape_path(n, tag, &path, &box, has_markers(s) ? &knots : nullptr)) paint_path(path, s, box, knots);
    ok_ &= knots.ok;
  }

  // A rectangle with a radius for each corner: from the top left one, clockwise.
  static void rounded(Path* path, double x, double y, double w, double h, const double (&rx)[4], const double (&ry)[4]) {
    path->move_to(x + rx[0], y);
    const auto corner = [&](int i, double cx, double cy, double from) {
      if (rx[i] > 0 && ry[i] > 0) path->ellipse(cx, cy, rx[i], ry[i], 0, from, from + kPi / 2, false);
    };
    path->line_to(x + w - rx[1], y);
    corner(1, x + w - rx[1], y + ry[1], -kPi / 2);
    path->line_to(x + w, y + h - ry[2]);
    corner(2, x + w - rx[2], y + h - ry[2], 0);
    path->line_to(x + rx[3], y + h);
    corner(3, x + rx[3], y + h - ry[3], kPi / 2);
    path->line_to(x, y + ry[0]);
    corner(0, x + rx[0], y + ry[0], kPi);
    path->close();
  }

  // <foreignObject>: what is in it is laid out by the page (svg_parts finds where), which hands back a picture of it to draw here.
  void foreign_object(const dom::Node* n, const Look& s) {
    const double x = length_attr(n, "x", view_w_), y = length_attr(n, "y", view_h_), w = length_attr(n, "width", view_w_), h = length_attr(n, "height", view_h_);
    if (!(w > 0) || !(h > 0)) return;
    if (measuring_) {
      measure_box(x, y, w, h);
      return;
    }
    if (clipping_ || probed_ || s.hidden || !part_pictures_) return;   // (the pointer finds what is in it on the page's boxes)
    SvgPartPicture picture;
    if (!part_pictures_->svg_part(n, &picture) || !picture.image.valid() || !(picture.width > 0) || !(picture.height > 0)) return;
    bitmap_->save();
    if (!s.overflow_shows) {   // (what goes past its box is cut off, as it is on the page)
      Path& edge = bitmap_->path();
      edge.clear();
      edge.rect(x, y, w, h);
      ok_ &= bitmap_->clip_path(nullptr, false);
    }
    CanvasState& st = bitmap_->state();
    st.global_alpha *= s.opacity < 0 ? 0 : s.opacity > 1 ? 1 : s.opacity;
    ok_ &= bitmap_->draw_image(picture.image, 0, 0, picture.image.width, picture.image.height, x + picture.x, y + picture.y, picture.width, picture.height);
    bitmap_->restore();
  }

  // <image>
  void image(const dom::Node* n, const Look& s) {
    const bool probes = probed_ && !clipping_;
    if (clipping_ || (s.hidden && !probes && !measuring_) || (probes && !meets_box(s))) return;   // (a picture is nothing to clip with)
    double w = length_attr(n, "width", view_w_, -1), h = length_attr(n, "height", view_h_, -1);
    const double x = length_attr(n, "x", view_w_), y = length_attr(n, "y", view_h_);
    if (measuring_ && w >= 0 && h >= 0) {   // (there or not, it is that large)
      if (w > 0 && h > 0) measure_box(x, y, w, h);
      return;
    }
    const StringView address = href_of(n);
    if (address.empty()) return;
    media::Image own(a_);
    ImageSource picture;
    if (!read_picture(n, address, &own, &picture) || !picture.valid()) return;
    const double nw = picture.width, nh = picture.height;
    if (w < 0 && h < 0) w = nw, h = nh;   // (auto: its own size, or in proportion to the side that is given)
    else if (w < 0) w = h * nw / nh;
    else if (h < 0) h = w * nh / nw;
    if (w == 0 || h == 0) return;
    const double whole[4] = {0, 0, nw, nh};
    const ViewMap m = fit_view(whole, attr(n, "preserveaspectratio").trimmed(), w, h);
    // the part of the picture that is in the box, and where it goes
    double left = m.tx, top = m.ty, right = m.tx + nw * m.sx, bottom = m.ty + nh * m.sy;
    if (measuring_) {
      measure_box(x, y, w, h);
      return;
    }
    if (probes) {
      double px, py;
      if (probe_place(&px, &py) && px >= x && px < x + w && py >= y && py < y + h) probe_found(0);
      return;
    }
    left = left < 0 ? 0 : left, top = top < 0 ? 0 : top, right = right > w ? w : right, bottom = bottom > h ? h : bottom;
    if (!(right > left) || !(bottom > top)) return;
    CanvasState& st = bitmap_->state();
    const double alpha = st.global_alpha;
    st.global_alpha = alpha * (s.opacity < 0 ? 0 : s.opacity > 1 ? 1 : s.opacity);
    st.smoothing = !s.pixelated;
    ok_ &= bitmap_->draw_image(picture, (left - m.tx) / m.sx, (top - m.ty) / m.sy, (right - left) / m.sx, (bottom - top) / m.sy, x + left, y + top, right - left, bottom - top);
    st.global_alpha = alpha;
    st.smoothing = true;
  }

  // Puts the outline of a basic shape or path in `path`, with its box. False if the element is none, or has nothing to draw.
  bool shape_path(const dom::Node* n, StringView tag, Path* to, Box* around, Knots* knots) {
    Path& path = *to;
    Box& box = *around;
    if (tag.equals("rect")) {
      const double x = length_attr(n, "x", view_w_), y = length_attr(n, "y", view_h_), w = length_attr(n, "width", view_w_), h = length_attr(n, "height", view_h_);
      if (w <= 0 || h <= 0) return false;
      double rx = length_attr(n, "rx", view_w_, -1), ry = length_attr(n, "ry", view_h_, -1);
      if (rx < 0 && ry < 0) rx = ry = 0;
      else if (rx < 0) rx = ry;
      else if (ry < 0) ry = rx;
      if (rx > w / 2) rx = w / 2;
      if (ry > h / 2) ry = h / 2;
      if (rx > 0 && ry > 0) {
        rounded(&path, x, y, w, h, {rx, rx, rx, rx}, {ry, ry, ry, ry});
      } else {
        path.rect(x, y, w, h);
      }
      box.add(x, y);
      box.add(x + w, y + h);
    } else if (tag.equals("circle") || tag.equals("ellipse")) {
      const double cx = length_attr(n, "cx", view_w_), cy = length_attr(n, "cy", view_h_);
      double rx, ry;
      if (tag.equals("circle")) rx = ry = length_attr(n, "r", (view_w_ + view_h_) / 2);
      else {
        rx = length_attr(n, "rx", view_w_, -1);
        ry = length_attr(n, "ry", view_h_, -1);
        if (rx < 0) rx = ry;
        if (ry < 0) ry = rx;
      }
      if (rx <= 0 || ry <= 0) return false;
      path.ellipse(cx, cy, rx, ry, 0, 0, 2 * kPi, false);
      path.close();
      box.add(cx - rx, cy - ry);
      box.add(cx + rx, cy + ry);
    } else if (tag.equals("line")) {
      const double x1 = length_attr(n, "x1", view_w_), y1 = length_attr(n, "y1", view_h_), x2 = length_attr(n, "x2", view_w_), y2 = length_attr(n, "y2", view_h_);
      path.move_to(x1, y1);
      path.line_to(x2, y2);
      if (knots) knots->move(x1, y1), knots->line(x2, y2);
      box.add(x1, y1);
      box.add(x2, y2);
    } else if (tag.equals("polyline") || tag.equals("polygon")) {
      StringView pts = attr(n, "points");
      uint64_t i = 0;
      double x, y;
      bool first = true;
      while (read_number(pts, &i, &x) && read_number(pts, &i, &y)) {
        if (first) path.move_to(x, y);
        else path.line_to(x, y);
        if (knots && first) knots->move(x, y);
        else if (knots) knots->line(x, y);
        box.add(x, y);
        first = false;
      }
      if (first) return false;
      if (tag.equals("polygon")) {
        path.close();
        if (knots) knots->close();
      }
    } else if (tag.equals("path")) {
      path_data(attr(n, "d"), &path, &box, knots);
    } else {
      return false;
    }
    return !box.empty() && !path.failed();
  }

 public:
  void set_view(double w, double h) {
    view_w_ = w;
    view_h_ = h;
  }

 private:
  CanvasBitmap* bitmap_;   // (the picture itself, or the layer that is being drawn)
  const dom::Node* root_;
  ISvgStyles* styles_;
  ICanvasFonts* glyphs_;
  font::FontSet* fonts_;
  allocators::IAllocator& a_;
  double view_w_ = 300, view_h_ = 150;
  ISvgPictures* pictures_ = nullptr;
  ISvgParts* part_pictures_ = nullptr;
  uint32_t nesting_ = 0;   // (how deep in other pictures this drawing is)
  bool ok_ = true;
  bool clipping_ = false;          // the shapes of a clip path are drawn: all of them black
  bool in_marker_ = false;
  SvgPlace* place_ = nullptr;         // locate(): nothing is drawn, but this is filled in for ...
  const dom::Node* sought_ = nullptr; // ... this element (of a text only the part of the element part_, if it is not 0)
  uint32_t part_ = 0;
  bool located_ = false;
  List<DrawingPart>* parts_ = nullptr; // not drawing: looking for pieces of the page
  List<uint32_t>* probed_ = nullptr;   // not drawing: looking for what is at the first pixel
  uint32_t probe_node_ = 0;            // the element that is gone through
  bool in_use_ = false;                // (one that a <use> shows: it counts as the <use>)
  const Look* context_ = nullptr;  // of the shape a marker is on
  static constexpr uint32_t kMostActive = 12;
  const dom::Node* active_[kMostActive];
  uint32_t active_count_ = 0;
  uint32_t layer_ = 0, layers_ = 0;   // the number of the bitmap that is drawn on, and the last number given
  List<PatternTile> pattern_cache_;
  Measure* measuring_ = nullptr;   // an element is gone through for its size: nothing is drawn
};

using paint::IRect;

// What an HTML element's filter: url(), clip-path: url() and mask: url(#...) do. The <filter> elements are copied, what <feImage> shows is drawn, and clips and
// masks are turned into pixels when it is made, on the thread of the page; the painter then only reads it.
class BoxEffect final : public paint::IGroupEffect {
 public:
  explicit BoxEffect(allocators::IAllocator& a) : allocator_(a), filters_(a), steps_(a), looks_(a), pictures_(a) {}
  ~BoxEffect() { release_view(allocator_, cut_); }

  struct Step {
    const dom::Node* element = nullptr;   // (in filters_)
    FilterBox region;                     // in user space
    SvgFilterStep function;
  };
  struct PrimitiveLook {
    const dom::Node* primitive = nullptr;
    SvgFilterLook look;
  };
  struct Shown {   // what an <feImage> shows
    explicit Shown(allocators::IAllocator& a) : image(a) {}
    const dom::Node* primitive = nullptr;
    media::Image image;
    double x = 0, y = 0;                  // (of an element: where its picture is in its user space)
  };

  static IRect around(const FilterBox& b, const IRect& box) {
    const auto floor_of = [](double v) { return static_cast<int32_t>(v) - (v < static_cast<int32_t>(v)); };
    const double x0 = limited(box.x + b.x), y0 = limited(box.y + b.y), x1 = limited(box.x + b.x + b.width), y1 = limited(box.y + b.y + b.height);
    const int32_t left = floor_of(x0), top = floor_of(y0);
    return {left, top, -floor_of(-x1) - left, -floor_of(-y1) - top};
  }
  static IRect joined(const IRect& a, const IRect& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    const int32_t x = a.x < b.x ? a.x : b.x, y = a.y < b.y ? a.y : b.y, right = a.right() > b.right() ? a.right() : b.right(), bottom = a.bottom() > b.bottom() ? a.bottom() : b.bottom();
    return {x, y, right - x, bottom - y};
  }
  // Where the filter puts something for an element that draws in `content`.
  IRect filtered(const IRect& content) const {
    IRect out = content;
    for (const Step& step : steps_) {
      if (step.element) {
        out = around(step.region, box_);
      } else if (step.function.kind == SvgFilterStep::Kind::Blur || step.function.kind == SvgFilterStep::Kind::DropShadow) {
        const double soft = limited(3 * step.function.amount + 1), dx = limited(step.function.dx), dy = limited(step.function.dy);
        const FilterBox moved{out.x - box_.x - soft + dx, out.y - box_.y - soft + dy, out.width + 2 * soft, out.height + 2 * soft};
        out = joined(out, around(moved, box_));
      }
    }
    return out;
  }

  bool does_something() const { return cuts_ || steps_.count() != 0; }
  IRect bounds(const IRect& content) const override {
    const IRect shown = filtered(content);
    return cuts_ ? shown.intersection(cut_area_) : shown;
  }

  bool run(allocators::IAllocator& allocator, ArrayView<uint32_t> pixels, const IRect& area) const override {
    if (area.empty() || pixels.size() < static_cast<uint64_t>(area.width) * static_cast<uint32_t>(area.height)) return true;
    const uint32_t w = static_cast<uint32_t>(area.width), h = static_cast<uint32_t>(area.height);
    if (steps_.count()) {
      SvgFilterFrame frame;
      frame.width = w, frame.height = h;
      frame.origin_x = static_cast<double>(area.x) - box_.x, frame.origin_y = static_cast<double>(area.y) - box_.y;
      frame.bounds = {0, 0, static_cast<double>(box_.width), static_cast<double>(box_.height)};
      frame.view_width = box_.width, frame.view_height = box_.height;
      Host host(*this);
      SvgFilterRun filter(allocator, frame, host);
      bool good = filter.begin({pixels, w, h, w});
      for (const Step& step : steps_) good = good && (step.element ? filter.run_element(step.element, step.region) : filter.run_function(step.function));
      if (!good || !filter.finish(pixels)) [[unlikely]] return false;
    }
    if (!cuts_) return true;
    for (uint32_t y = 0; y < h; ++y) {
      const ArrayView<uint32_t> row = pixels.subview(uint64_t{y} * w, w);
      const int64_t cy = int64_t{area.y} + y - cut_area_.y;
      for (uint32_t x = 0; x < w; ++x) {
        const int64_t cx = int64_t{area.x} + x - cut_area_.x;
        const bool inside = cx >= 0 && cy >= 0 && cx < cut_area_.width && cy < cut_area_.height;
        const uint32_t by = inside ? cut_[static_cast<uint64_t>(cy) * static_cast<uint32_t>(cut_area_.width) + static_cast<uint64_t>(cx)] : 0;
        row[x] = ((row[x] >> 24) * by + 127) / 255 << 24 | (row[x] & 0x00FFFFFFu);
      }
    }
    return true;
  }

 private:
  friend class SvgDrawer;
  static double limited(double v) { return v > 1e6 ? 1e6 : v > -1e6 ? v : -1e6; }

  class Host final : public ISvgFilterHost {
   public:
    explicit Host(const BoxEffect& effect) : effect_(effect) {}
    SvgFilterLook filter_look(const dom::Node* primitive) override {
      primitive_ = primitive;
      for (const PrimitiveLook& l : effect_.looks_)
        if (l.primitive == primitive) return l.look;
      return SvgFilterLook();
    }
    bool draw_referenced(StringView, CanvasBitmap* onto) override {
      const Shown* s = shown(primitive_);
      if (!s) return false;
      const ImageSource from = source(*s);
      return onto->draw_image(from, 0, 0, from.width, from.height, s->x, s->y, from.width, from.height);
    }
    bool read_picture(const dom::Node* element, StringView, media::Image*, ImageSource* out) override {
      const Shown* s = shown(element);
      if (s) *out = source(*s);
      return s != nullptr;
    }

   private:
    static ImageSource source(const Shown& s) { return {s.image.frame(0), s.image.width(), s.image.height(), s.image.width()}; }
    const Shown* shown(const dom::Node* primitive) const {
      for (const auto& s : effect_.pictures_)
        if (s->primitive == primitive) return s->image.empty() ? nullptr : s.get();
      return nullptr;
    }
    const BoxEffect& effect_;
    const dom::Node* primitive_ = nullptr;   // the one that runs
  };

  allocators::IAllocator& allocator_;
  dom::Document filters_;
  List<Step> steps_;
  List<PrimitiveLook> looks_;
  List<UniquePointer<Shown>> pictures_;
  IRect box_;
  bool cuts_ = false;             // there is a clip or mask ...
  IRect cut_area_;                // ... that leaves nothing outside of this, and inside of it
  ArrayView<uint8_t> cut_;        // ... so much of 255
};

bool SvgDrawer::box_effect(const dom::Node* element, const Style& style, const StyleSheet& sheet, const paint::EffectBoxes& boxes, const IRect& drawn, BoxEffect* out) {
  const StringView given = sheet.text(style.filter), clip_path = sheet.text(style.clip_path), mask = sheet.text(style.mask_image);
  const StringView filter = given.find("url(") != StringView::npos ? given : StringView();
  const IRect& box = boxes.border;
  out->box_ = box;
  Box bounds;
  bounds.add(0, 0);
  bounds.add(box.width, box.height);
  view_w_ = box.width, view_h_ = box.height;
  Look s(a_);
  s.color = style.color ? style.color : 0xFF000000u;
  if (style.font_px > 0) s.font_size = style.font_px;
  if (!s.filter.assign(filter) || !s.clip_path.assign(clip_path) || !s.mask.assign(mask)) [[unlikely]] return false;
  List<FilterStep> steps(a_);
  bool nothing = false;
  if (!filter.empty() && !filter_steps(s, bounds, &steps, &nothing)) steps.clear(), nothing = false;
  for (const FilterStep& step : steps) {
    BoxEffect::Step kept;
    kept.region = step.region;
    kept.function = step.function;
    if (step.element && !copy_filter(step.element, step.region, out, &kept.element)) [[unlikely]] return false;
    if (!out->steps_.push_back(kept)) [[unlikely]] return false;
  }
  const Reference clip = clip_path.find("url(") != StringView::npos || clip_path.find("path(") != StringView::npos ? clip_of(s) : Reference(), masked = mask_of(s);
  out->cuts_ = clip || masked || nothing;
  if (nothing || !(clip || masked)) return ok_;
  const IRect area = out->filtered(drawn);
  if (area.empty() || uint64_t{static_cast<uint32_t>(area.width)} * static_cast<uint32_t>(area.height) > CanvasBitmap::kMaxPixels) return ok_;   // (it is not shown)
  SvgFilterFrame frame;
  frame.width = static_cast<uint32_t>(area.width), frame.height = static_cast<uint32_t>(area.height);
  frame.origin_x = static_cast<double>(area.x) - box.x, frame.origin_y = static_cast<double>(area.y) - box.y;
  const uint64_t count = uint64_t{frame.width} * frame.height;
  ArrayView<uint32_t> full = allocate_view<uint32_t>(a_, count);
  out->cut_ = allocate_view<uint8_t>(out->allocator_, count);
  if (!full.empty() && !out->cut_.empty()) {
    full.fill(0xFF000000u);
    const auto of = [&box](const IRect& r) { return Box{static_cast<double>(r.x) - box.x, static_cast<double>(r.y) - box.y, static_cast<double>(r.right()) - box.x, static_cast<double>(r.bottom()) - box.y}; };
    const LayerMask layers{element, &style, &sheet, of(box), of(boxes.padding), of(boxes.content), false, boxes.radii};
    if (!cut_out(clip, masked, bounds, frame, full, &layers)) full.fill(0);
    for (uint64_t i = 0; i < count; ++i) out->cut_[i] = static_cast<uint8_t>(full[i] >> 24);
    out->cut_area_ = area;
  } else {
    ok_ = false;
  }
  release_view(a_, full);
  return ok_;
}

// Copies a <filter>, with what its primitives take from the page: their style, and the pictures of <feImage>.
bool SvgDrawer::copy_filter(const dom::Node* filter, const FilterBox& region, BoxEffect* out, const dom::Node** copied) {
  dom::Node* own = filter->owner->by_serial(filter->serial);   // (the same, as a node that can be copied)
  dom::Node* copy = own ? dom::clone_into(out->filters_, own, true) : nullptr;
  if (!copy) [[unlikely]] return false;
  *copied = copy;
  const dom::Node* to = copy->first_child;
  for (const dom::Node* from = filter->first_child; from && to; from = from->next, to = to->next) {
    if (!from->is_element()) continue;
    if (!out->looks_.push_back({to, filter_look(from)})) [[unlikely]] return false;
    if (!from->is_tag("feimage")) continue;
    const StringView address = href_of(from);
    UniquePointer<BoxEffect::Shown> shown = UniquePointer<BoxEffect::Shown>::make(out->allocator_, out->allocator_);
    if (!shown) [[unlikely]] return false;
    shown->primitive = to;
    ImageSource source;
    media::Image own_picture(a_);
    UniquePointer<CanvasBitmap> drawn;
    if (address.starts_with('#')) {
      const double w = region.width < 2048 ? region.width : 2048, h = region.height < 2048 ? region.height : 2048;
      if (!(w >= 1) || !(h >= 1)) continue;
      drawn = UniquePointer<CanvasBitmap>::make(a_, a_, static_cast<uint32_t>(w) + 1, static_cast<uint32_t>(h) + 1);
      if (!drawn || !drawn->valid()) [[unlikely]] return false;
      if (!draw_referenced(address.substr(1), drawn.get())) continue;
      source = drawn->snapshot();
    } else if (address.empty() || !read_picture(from, address, &own_picture, &source)) {
      continue;
    }
    if (!source.valid() || !shown->image.create(source.width, source.height)) continue;
    const ArrayView<uint32_t> pixels = shown->image.frame(0);
    for (uint32_t y = 0; y < source.height; ++y) (void)pixels.subview(uint64_t{y} * source.width, source.width).copy_from(source.pixels.subview(uint64_t{y} * source.pitch, source.width));
    if (!out->pictures_.push_back(util::move(shown))) [[unlikely]] return false;
  }
  return ok_;
}

}  // namespace

bool svg_outline(allocators::IAllocator& allocator, const dom::Node* shape, StringView d, List<CanvasPoint>* points, List<uint32_t>* corners) {
  CanvasBitmap nothing(allocator, 1, 1);   // (the drawer always has a picture)
  if (!nothing.valid()) [[unlikely]] return false;
  return SvgDrawer(nothing, shape, nullptr, nullptr).outline(shape, d, points, corners);
}

SharedPointer<const paint::IGroupEffect> make_group_effect(allocators::IAllocator& allocator, const dom::Node* element, const Style& style, const StyleSheet& sheet, const paint::EffectBoxes& boxes,
                                                           const IRect& drawn, ISvgStyles* styles, ICanvasFonts* fonts, ISvgPictures* pictures) {
  SharedPointer<const paint::IGroupEffect> none;
  SharedPointer<BoxEffect> effect = SharedPointer<BoxEffect>::make(allocator, allocator);
  CanvasBitmap nothing(allocator, 1, 1);   // (the drawer always has a picture)
  if (!effect || !nothing.valid()) [[unlikely]] return none;
  SvgDrawer drawer(nothing, element, styles, fonts);
  drawer.set_pictures(pictures);
  if (!drawer.box_effect(element, style, sheet, boxes, drawn, effect.get()) || !effect->does_something()) return none;
  return SharedPointer<const paint::IGroupEffect>(util::move(effect));
}

void svg_natural_size(const dom::Node* svg, uint32_t* width, uint32_t* height, bool* shape_only) {
  double w = 0, h = 0, vb[4];
  const bool has_w = read_length(attr(svg, "width"), 300, &w) && !attr(svg, "width").trimmed().ends_with('%') && w > 0;
  const bool has_h = read_length(attr(svg, "height"), 150, &h) && !attr(svg, "height").trimmed().ends_with('%') && h > 0;
  const bool box = read_view_box(svg, vb);
  if (shape_only) *shape_only = !has_w && !has_h && box && vb[2] > 0;
  if (!has_w && !has_h) {
    w = box ? vb[2] : 300;
    h = box ? vb[3] : 150;
    if (box && w > 0) {   // (without a size, the picture is as wide as the default and as tall as its shape says)
      const double scale = 300 / vb[2];
      w = 300;
      h = vb[3] * scale;
    }
  } else if (has_w && !has_h) {
    h = box ? w * vb[3] / vb[2] : 150;
  } else if (!has_w && has_h) {
    w = box ? h * vb[2] / vb[3] : 300;
  }
  *width = static_cast<uint32_t>(w < 1 ? 1 : w > 4096 ? 4096 : w);
  *height = static_cast<uint32_t>(h < 1 ? 1 : h > 4096 ? 4096 : h);
}

bool draw_svg(const dom::Node* svg, CanvasBitmap* bitmap, ISvgStyles* styles, ICanvasFonts* fonts, ISvgPictures* pictures, ISvgParts* parts, uint32_t nesting) {
  const double W = bitmap->width(), H = bitmap->height();
  double vb[4], vw = W, vh = H;
  ViewMap m;
  if (read_view_box(svg, vb)) {
    m = fit_view(vb, attr(svg, "preserveaspectratio").trimmed(), W, H);
    vw = vb[2], vh = vb[3];
  }
  bitmap->set_transform(make_transform(m.sx, 0, 0, m.sy, m.tx, m.ty));
  SvgDrawer drawer(*bitmap, svg, styles, fonts);
  drawer.set_view(vw, vh);
  drawer.set_pictures(pictures);
  drawer.set_parts(parts);
  drawer.set_nesting(nesting);
  return drawer.draw(svg);
}

bool svg_place(allocators::IAllocator& allocator, const dom::Node* svg, const dom::Node* element, SvgPlace* out, ISvgStyles* styles, ICanvasFonts* fonts) {
  svg_natural_size(svg, &out->width, &out->height);
  CanvasBitmap bitmap(allocator, 1, 1);
  if (!bitmap.valid()) [[unlikely]] return false;
  double vb[4], vw = out->width, vh = out->height;
  ViewMap m;
  if (read_view_box(svg, vb)) {
    m = fit_view(vb, attr(svg, "preserveaspectratio").trimmed(), vw, vh);
    vw = vb[2], vh = vb[3];
  }
  bitmap.set_transform(make_transform(m.sx, 0, 0, m.sy, m.tx, m.ty));
  SvgDrawer drawer(bitmap, svg, styles, fonts);
  drawer.set_view(vw, vh);
  return drawer.locate(svg, element, out);
}

bool svg_parts(allocators::IAllocator& allocator, const dom::Node* svg, List<DrawingPart>* out, ISvgStyles* styles, ICanvasFonts* fonts) {
  out->clear();
  bool any = false;
  for (const dom::Node* n = svg; n && !any; n = dom::next_in_tree(n, svg)) any = n->is_tag("foreignobject");
  if (!any) return true;
  uint32_t W, H;
  svg_natural_size(svg, &W, &H);
  CanvasBitmap bitmap(allocator, 1, 1);
  if (!bitmap.valid()) [[unlikely]] return false;
  double vb[4], vw = W, vh = H;
  ViewMap m;
  if (read_view_box(svg, vb)) {
    m = fit_view(vb, attr(svg, "preserveaspectratio").trimmed(), W, H);
    vw = vb[2], vh = vb[3];
  }
  bitmap.set_transform(make_transform(m.sx, 0, 0, m.sy, m.tx, m.ty));
  SvgDrawer drawer(bitmap, svg, styles, fonts);
  drawer.set_view(vw, vh);
  return drawer.gather(svg, out);
}

bool svg_elements_at(allocators::IAllocator& allocator, const dom::Node* svg, double fx, double fy, List<uint32_t>* serials, ISvgStyles* styles, ICanvasFonts* fonts, ISvgPictures* pictures) {
  serials->clear();
  if (!(fx >= 0 && fx < 1 && fy >= 0 && fy < 1)) return true;
  uint32_t W, H;
  svg_natural_size(svg, &W, &H);
  CanvasBitmap bitmap(allocator, 1, 1);
  if (!bitmap.valid()) [[unlikely]] return false;
  double vb[4], vw = W, vh = H;
  ViewMap m;
  if (read_view_box(svg, vb)) {
    m = fit_view(vb, attr(svg, "preserveaspectratio").trimmed(), W, H);
    vw = vb[2], vh = vb[3];
  }
  bitmap.set_transform(make_transform(m.sx, 0, 0, m.sy, m.tx - fx * W + 0.5, m.ty - fy * H + 0.5));
  SvgDrawer drawer(bitmap, svg, styles, fonts);
  drawer.set_view(vw, vh);
  drawer.set_pictures(pictures);
  if (!drawer.look(svg, serials)) return false;
  for (uint64_t i = 0, n = serials->count(); i < n / 2; ++i) {
    const uint32_t front = (*serials)[n - 1 - i];
    (*serials)[n - 1 - i] = (*serials)[i];
    (*serials)[i] = front;
  }
  return true;
}

bool looks_like_svg(StringView text) {
  const uint64_t head = text.size() < 1024 ? text.size() : 1024;
  for (uint64_t i = 0; i + 4 <= head; ++i)
    if (text[i] == '<' && text.substr(i + 1, 3).equals_ignore_case("svg") && (i + 4 >= text.size() || text[i + 4] == ' ' || text[i + 4] == '>' || text[i + 4] == '\n' || text[i + 4] == '\t')) return true;
  return false;
}

namespace {

// The fonts for the text of an SVG file, which has none of its own.
class FileFonts final : public ICanvasFonts {
 public:
  explicit FileFonts(font::FontSet* fonts) : fonts_(fonts) {}
  font::FontSet* canvas_fonts() override { return fonts_; }
  void want_glyphs(font::FontHandle, StringView) override {}

 private:
  font::FontSet* fonts_;
};

// The style sheets in an SVG file (its <style> elements).
class FileStyles final : public ISvgStyles {
 public:
  FileStyles(allocators::IAllocator& allocator, const dom::Document& doc) : sheet_(allocator) {
    String text(allocator);
    for (const dom::Node* n = doc.root(); n; n = dom::next_in_tree(n, doc.root())) {
      if (!n->is_tag("style")) continue;
      text.clear();
      dom::text_content(n, &text);
      StringView css = text.view().trimmed();
      if (css.starts_with("<![CDATA[")) css = css.substr(9);
      if (css.ends_with("]]>")) css = css.first(css.size() - 3);
      any_ = sheet_.parse(css) || any_;
    }
    // (what only the style sheet's reader understands, in a style attribute)
    static constexpr const char* kRead[] = {"transform", "translate", "rotate", "scale", "mask"};
    for (const dom::Node* n = doc.root(); n && !any_; n = dom::next_in_tree(n, doc.root())) {
      const StringView css = attr(n, "style");
      for (const char* what : kRead) any_ = any_ || css.contains(what);
    }
  }
  bool any() const { return any_; }
  const StyleSheet& svg_sheet() override { return sheet_; }
  bool svg_style(const dom::Node* element, Style* out) override {
    constexpr uint32_t kDeepest = 64;
    const dom::Node* chain[kDeepest];
    uint32_t count = 0;
    for (const dom::Node* n = element; n && n->is_element() && count < kDeepest; n = n->parent) chain[count++] = n;
    if (sheet_.derived_nearly_full()) sheet_.reset_derived();
    Style s;
    while (count > 0) s = derive_style(s, chain[--count], sheet_);
    *out = s;
    return true;
  }

 private:
  StyleSheet sheet_;
  bool any_ = false;
};

}  // namespace

struct SvgFile::Parts {
  Parts(allocators::IAllocator& allocator, font::FontSet* set) : doc(allocator), motion(allocator), fonts(set) {}
  dom::Document doc;
  UniquePointer<FileStyles> styles;
  SvgMotion motion;
  FileFonts fonts;
  dom::Node* svg = nullptr;
  uint32_t width = 0, height = 0;
  double due = 0;
  ISvgParts* pictures = nullptr;   // of its <foreignObject>s
};

SvgFile::SvgFile(allocators::IAllocator& allocator) : allocator_(allocator) {}
SvgFile::~SvgFile() = default;

dom::Document* SvgFile::document() { return parts_ ? &parts_->doc : nullptr; }
const dom::Node* SvgFile::root() const { return parts_ ? parts_->svg : nullptr; }
void SvgFile::set_parts(ISvgParts* parts) {
  if (parts_) parts_->pictures = parts;
}
ISvgStyles* SvgFile::styles() { return parts_ && parts_->styles && parts_->styles->any() ? parts_->styles.get() : nullptr; }
ICanvasFonts* SvgFile::canvas_fonts() { return parts_ ? &parts_->fonts : nullptr; }

bool SvgFile::open(StringView text, font::FontSet* fonts) {
  if (!looks_like_svg(text)) return false;
  parts_ = UniquePointer<Parts>::make(allocator_, allocator_, fonts);
  if (!parts_ || !dom::build_document(parts_->doc, text, nullptr)) return false;
  for (dom::Node* n = parts_->doc.root(); n && !parts_->svg; n = dom::next_in_tree(n, parts_->doc.root()))
    if (n->is_tag("svg")) parts_->svg = n;
  if (!parts_->svg) return false;
  svg_natural_size(parts_->svg, &parts_->width, &parts_->height);
  parts_->width = parts_->width < 2048 ? parts_->width : 2048;
  parts_->height = parts_->height < 2048 ? parts_->height : 2048;
  parts_->styles = UniquePointer<FileStyles>::make(allocator_, allocator_, parts_->doc);
  if (!parts_->styles || !parts_->motion.read(parts_->svg)) [[unlikely]] return false;
  parts_->motion.advance(0);
  return true;
}

bool SvgFile::moves() const { return parts_ && !parts_->motion.empty(); }
double SvgFile::due() const { return parts_ ? parts_->due : SvgMotion::kNever; }

bool SvgFile::draw(double seconds, media::Image* out) {
  if (!parts_ || !parts_->svg) return false;
  Parts& p = *parts_;
  p.motion.advance(seconds);
  SvgMotion::News news;
  while (p.motion.take_news(&news)) {}   // (there is nobody in a picture to hear of it)
  p.due = p.motion.next_change();
  CanvasBitmap bitmap(allocator_, p.width, p.height);
  if (!bitmap.valid()) return false;
  ISvgStyles* const styles = p.styles->any() ? p.styles.get() : nullptr;
  {
    const SvgMoment moment(allocator_, &p.motion, styles);
    if (!draw_svg(p.svg, &bitmap, styles, &p.fonts, nullptr, p.pictures, nesting_)) return false;
  }
  const ImageSource pixels = bitmap.snapshot();
  if (!pixels.valid() || ((out->width() != p.width || out->height() != p.height) && !out->create(p.width, p.height))) return false;
  for (uint32_t y = 0; y < p.height; ++y) (void)out->frame(0).subview(uint64_t{y} * p.width, p.width).copy_from(pixels.pixels.subview(uint64_t{y} * pixels.pitch, p.width));
  return true;
}

}  // namespace browser
