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
#include "Browser/CanvasText.hpp"
#include "Browser/Css.hpp"
#include "Browser/Objects.hpp"
#include "Browser/SvgFilter.hpp"
#include "Dom/HtmlBuilder.hpp"
#include "Dom/Form.hpp"
#include "Math/FloatMath.hpp"
#include "Media/ImageCodecs.hpp"

namespace browser {

Style derive_style(const Style& parent, const dom::Node* n, const StyleSheet& sheet);   // (RendererInternal.hpp has more names than fit here)

namespace {

constexpr double kPi = 3.14159265358979323846;

StringView attr(const dom::Node* n, const char* name) {
  StringView v;
  return dom::get_attribute(n, name, &v) ? v : StringView();
}

bool is_sep(char c) { return c == ' ' || c == ',' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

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

struct Paint {
  enum class Kind : uint8_t { None, Color, Url, Current };
  Kind kind = Kind::Color;
  uint32_t color = 0xFF000000u;
  String url;
  explicit Paint(allocators::IAllocator& a) : url(a) {}
};

struct Look {
  explicit Look(allocators::IAllocator& a) : fill(a), stroke(a), families(a), features(a), variations(a), filter(a) { stroke.kind = Paint::Kind::None; }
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
};

class SvgDrawer final : private ISvgFilterHost {
 public:
  SvgDrawer(CanvasBitmap& bitmap, const dom::Node* root, ISvgStyles* styles, ICanvasFonts* fonts)
      : bitmap_(&bitmap), root_(root), styles_(styles), glyphs_(fonts), fonts_(fonts ? fonts->canvas_fonts() : nullptr), a_(root->owner->allocator()) {}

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
    if (v.starts_with("url(")) {
      uint64_t close = v.find(')');
      StringView inner = v.substr(4, (close == StringView::npos ? v.size() : close) - 4).trimmed();
      if (inner.size() >= 2 && (inner[0] == '\'' || inner[0] == '"')) inner = inner.substr(1, inner.size() - 2);
      if (inner.starts_with('#')) inner = inner.substr(1);
      p->kind = Paint::Kind::Url;
      p->url.assign(inner);
      // (a colour after the address is what is used if the address is not there)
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
    const auto paint = [](Paint* to, const Paint& p) { to->kind = p.kind, to->color = p.color, to->url.assign(p.url.view()); };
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
    else if (name.equals("filter")) (void)s->filter.assign(from.filter);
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
                                         "letter-spacing", "word-spacing", "xml:space"};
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
        continue;
      }
      uint64_t i = 0;
      while (has_css && i < css.size()) {
        uint64_t end = css.find(';', i);
        if (end == StringView::npos) end = css.size();
        const StringView decl = css.substr(i, end - i);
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
    s.fill.kind = p.fill.kind;
    s.fill.color = p.fill.color;
    s.fill.url.assign(p.fill.url.view());
    s.stroke.kind = p.stroke.kind;
    s.stroke.color = p.stroke.color;
    s.stroke.url.assign(p.stroke.url.view());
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
    s.linear_filters = p.linear_filters;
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

  // Fills `out` for a gradient element, in the space of `box` (objectBoundingBox) or the user space. False if the address is not a gradient.
  bool gradient(const dom::Node* g, const Box& box, CanvasPaint* out, double opacity, const Look& style, int depth = 0) {
    const bool linear = g->is_tag("lineargradient"), radial = g->is_tag("radialgradient");
    if (!linear && !radial) return false;
    const bool user = attr(g, "gradientunits").trimmed().equals("userSpaceOnUse");
    const double bw = box.empty() ? 1 : box.x1 - box.x0, bh = box.empty() ? 1 : box.y1 - box.y0;
    auto coordinate = [&](const char* name, double fallback_fraction, bool horizontal) {
      StringView v = attr(g, name).trimmed();
      double d;
      if (v.empty() || !number_value(v, &d)) return user ? fallback_fraction * (horizontal ? view_w_ : view_h_) : fallback_fraction;
      if (!user) {
        if (!v.ends_with('%') && false) d /= 1;
        return d;   // (a fraction of the box: percentages were turned into fractions)
      }
      return v.ends_with('%') ? d * (horizontal ? view_w_ : view_h_) : d;
    };
    auto place_x = [&](double f) { return user ? f : box.x0 + f * bw; };
    auto place_y = [&](double f) { return user ? f : box.y0 + f * bh; };
    if (linear) {
      out->kind = CanvasPaint::Kind::Linear;
      out->x0 = place_x(coordinate("x1", 0, true));
      out->y0 = place_y(coordinate("y1", 0, false));
      out->x1 = place_x(coordinate("x2", 1, true));
      out->y1 = place_y(coordinate("y2", 0, false));
    } else {
      out->kind = CanvasPaint::Kind::Radial;
      const double cx = coordinate("cx", 0.5, true), cy = coordinate("cy", 0.5, false), r = coordinate("r", 0.5, true);
      out->x0 = out->x1 = place_x(cx);
      out->y0 = out->y1 = place_y(cy);
      out->r0 = 0;
      out->r1 = user ? r : r * (bw < bh ? bw : bh);
      StringView fx = attr(g, "fx");
      if (!fx.empty() && false) out->x0 = place_x(coordinate("fx", cx, true));
    }
    // the stops: its own, else those of the gradient it points to
    const dom::Node* source = g;
    for (int hops = 0; hops < 4 && source; ++hops) {
      bool any = false;
      for (const dom::Node* c = source->first_child; c; c = c->next) any = any || c->is_tag("stop");
      if (any) break;
      StringView href = attr(source, "href");
      if (href.empty()) href = attr(source, "xlink:href");
      source = href.starts_with('#') ? by_id(href.substr(1)) : nullptr;
    }
    double last = 0;
    if (source) {
      for (const dom::Node* c = source->first_child; c; c = c->next) {
        if (!c->is_tag("stop")) continue;
        bool none;
        Look ss = style_of(c, style, &none);
        double offset = 0;
        number_value(attr(c, "offset"), &offset);
        if (offset < last) offset = last;
        if (offset > 1) offset = 1;
        last = offset;
        const uint32_t color = ss.stop_color;
        const double stop_opacity = ss.stop_opacity;
        out->add_stop(offset, with_alpha(color, stop_opacity * opacity));
      }
    }
    if (out->stop_count == 0) return false;
    return true;
  }

  // The CanvasPaint for a fill or stroke; false if nothing is to be drawn.
  bool make_paint(const Paint& p, const Look& style, const Box& box, double opacity, CanvasPaint* out) {
    if (p.kind == Paint::Kind::None) return false;
    if (p.kind == Paint::Kind::Url) {
      const dom::Node* g = by_id(p.url.view());
      if (g && gradient(g, box, out, opacity, style)) return true;
      return false;
    }
    out->kind = CanvasPaint::Kind::Solid;
    out->color = with_alpha(p.color, opacity);
    return (out->color >> 24) != 0;
  }

  // --- Shapes
  void paint_path(Path& path, const Look& s, const Box& box) {
    if (measuring_) {
      measure_path(path, s);
      return;
    }
    CanvasState& st = bitmap_->state();
    CanvasPaint paint;
    if (make_paint(s.fill, s, box, s.fill_opacity * s.opacity, &paint)) {
      st.fill = paint;
      (void)path;
      ok_ &= bitmap_->fill_path(nullptr, s.even_odd);   // (the current path: its points went through the transform when they were added)
    }
    CanvasPaint line;
    if (s.stroke_width > 0 && make_paint(s.stroke, s, box, s.stroke_opacity * s.opacity, &line)) {
      st.stroke = line;
      st.line_width = s.stroke_width;
      st.line_cap = s.cap;
      st.line_join = s.join;
      st.miter_limit = s.miter;
      st.dash_count = s.dash_count;
      for (uint32_t i = 0; i < s.dash_count; ++i) st.dash[i] = s.dash[i];
      st.dash_offset = s.dash_offset;
      ok_ &= bitmap_->stroke_path(nullptr);
      st.dash_count = 0;
    }
  }

  static void quad_to_cubic_box(Box* box, double x, double y) { box->add(x, y); }

  // Path data: the commands of the d attribute.
  void path_data(StringView d, Path* path, Box* box) {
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
      const double ox = rel ? cx : 0, oy = rel ? cy : 0;
      switch (up) {
        case 'M':
          cx = v[0] + ox;
          cy = v[1] + oy;
          path->move_to(cx, cy);
          sx = cx;
          sy = cy;
          box->add(cx, cy);
          cmd = rel ? 'l' : 'L';   // (more pairs are lines)
          break;
        case 'L':
          cx = v[0] + ox;
          cy = v[1] + oy;
          path->line_to(cx, cy);
          box->add(cx, cy);
          break;
        case 'H':
          cx = v[0] + ox;
          path->line_to(cx, cy);
          box->add(cx, cy);
          break;
        case 'V':
          cy = v[0] + oy;
          path->line_to(cx, cy);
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
          box->add(cx, cy);
          break;
        }
        case 'A': {
          arc(path, box, cx, cy, v[0], v[1], v[2], v[3] != 0, v[4] != 0, v[5] + ox, v[6] + oy);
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
  void arc(Path* path, Box* box, double x1, double y1, double rx, double ry, double rotation, bool large, bool sweep, double x2, double y2) {
    if (rx < 0) rx = -rx;
    if (ry < 0) ry = -ry;
    box->add(x2, y2);
    if ((x1 == x2 && y1 == y2)) return;
    if (rx == 0 || ry == 0) {
      path->line_to(x2, y2);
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
    box->add(ccx - rx, ccy - ry);
    box->add(ccx + rx, ccy + ry);
  }

  // transform="rotate(30 10 10) translate(5)": applied to the bitmap's transform.
  void apply_transform(StringView t) {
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
      if (name.equals("matrix") && n == 6) bitmap_->transform_by(make_transform(v[0], v[1], v[2], v[3], v[4], v[5]));
      else if (name.equals("translate")) bitmap_->transform_by(make_transform(1, 0, 0, 1, v[0], n > 1 ? v[1] : 0));
      else if (name.equals("scale")) bitmap_->transform_by(make_transform(v[0], 0, 0, n > 1 ? v[1] : v[0], 0, 0));
      else if (name.equals("rotate")) {
        const double r = v[0] * kPi / 180, c = fmath::cos(r), s = fmath::sin(r);
        if (n >= 3) bitmap_->transform_by(make_transform(1, 0, 0, 1, v[1], v[2]));
        bitmap_->transform_by(make_transform(c, s, -s, c, 0, 0));
        if (n >= 3) bitmap_->transform_by(make_transform(1, 0, 0, 1, -v[1], -v[2]));
      } else if (name.equals("skewX")) bitmap_->transform_by(make_transform(1, 0, fmath::tan(v[0] * kPi / 180), 1, 0, 0));
      else if (name.equals("skewY")) bitmap_->transform_by(make_transform(1, fmath::tan(v[0] * kPi / 180), 0, 1, 0, 0));
    }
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
  };
  struct TextLayout {
    explicit TextLayout(allocators::IAllocator& a) : text(a), runs(a), looks(a) {}
    String text;
    List<TextRun> runs;
    List<UniquePointer<Look>> looks;
    bool space = true;        // the last character was white space (or there is none yet)
    bool every = false;       // each character is a run of its own (textLength)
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
    const bool own = t->every || t->runs.count() == 0 || t->runs[t->runs.count() - 1].look != look || run.has_x || run.has_y || run.dx != 0 || run.dy != 0 || run.rotate != 0 ||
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
    if (!t->looks.push_back(util::move(kept))) [[unlikely]] return false;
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
      if (!none && !gather_text(c, inner, &places, t, depth + 1)) [[unlikely]] return false;
    }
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
    for (TextRun& run : t.runs) {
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
      run.y += baseline_of(*t.looks[run.look], &ascent, &descent);
      box.add(run.x, run.y - ascent);
      box.add(run.x + run.width, run.y + descent);
      if (measuring_) measure_run(run, *t.looks[run.look], ascent, descent);
    }
    if (measuring_) return;
    for (const TextRun& run : t.runs) draw_run(run, *t.looks[run.look], t.text.view().substr(run.start, run.length), box);
  }

  void draw_run(const TextRun& run, const Look& s, StringView text, const Box& box) {
    if (s.hidden) return;
    CanvasState& st = bitmap_->state();
    st.font_size = s.font_size;
    st.font_bold = s.weight >= 600;
    st.font_text_length = 0;
    st.text_align = 2;
    st.text_baseline = 0;
    if (fonts_ && glyphs_) glyphs_->want_glyphs(font_of(s), text);
    double x = run.x, y = run.y;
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
    CanvasPaint paint;
    if (make_paint(s.fill, s, box, s.fill_opacity * s.opacity, &paint)) {
      bitmap_->state().fill = paint;
      ok_ &= draw(false);
    }
    CanvasPaint outline;
    if (s.stroke.kind != Paint::Kind::None && s.stroke_width > 0 && make_paint(s.stroke, s, box, s.stroke_opacity * s.opacity, &outline)) {
      bitmap_->state().stroke = outline;
      bitmap_->state().line_width = s.stroke_width;
      ok_ &= draw(true);
    }
    if (moved) bitmap_->restore();
  }

  // --- Layers: what is filtered, or see-through as a whole, is drawn on a picture of its own first
  // Goes through an element without drawing it, for the box around its shapes (as filters mean it: no strokes) and the one around its ink, in its own user space.
  struct Measure {
    Transform inverse = Transform::Identity();   // from pixels to the user space of the element
    Box box, ink;
  };

  void measure_point(double device_x, double device_y, double reach) {
    double x, y;
    transform_point(measuring_->inverse, device_x, device_y, &x, &y);
    measuring_->box.add(x, y);
    measuring_->ink.add(x - reach, y - reach);
    measuring_->ink.add(x + reach, y + reach);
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
    if (!filter_steps(s, measure.box, &steps, &nothing)) steps.clear(), nothing = false;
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
    UniquePointer<CanvasBitmap> layer = UniquePointer<CanvasBitmap>::make(a_, a_, frame.width, frame.height);
    if (!layer || !layer->valid()) [[unlikely]] {
      ok_ = false;
      return;
    }
    layer->set_transform(make_transform(frame.scale_x, 0, 0, frame.scale_y, -frame.origin_x * frame.scale_x, -frame.origin_y * frame.scale_y));
    CanvasBitmap* const picture = bitmap_;
    bitmap_ = layer.get();
    shape(n, tag, inner, depth);
    bitmap_ = picture;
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

  // Does the opacity of the element have to be put on all of it at once (its parts may lie on each other)?
  static bool needs_layer(StringView tag, const Look& s) {
    if (s.opacity >= 1) return false;
    const bool group = tag.equals("g") || tag.equals("svg") || tag.equals("a") || tag.equals("switch") || tag.equals("use") || tag.equals("text");
    return group || (s.fill.kind != Paint::Kind::None && s.stroke.kind != Paint::Kind::None);
  }

  // ISvgFilterHost
  SvgFilterLook filter_look(const dom::Node* primitive) override {
    constexpr uint32_t kDeepest = 16;
    const dom::Node* chain[kDeepest];
    uint32_t count = 0;
    for (const dom::Node* n = primitive; n && n->is_element() && n != root_ && count < kDeepest; n = n->parent) chain[count++] = n;
    Look s(a_);
    if (styles_) inherit(root_, &s);
    bool none;
    s = style_of(root_, s, &none);
    while (count > 0) s = style_of(chain[--count], s, &none);
    return {with_alpha(s.flood_color, s.flood_opacity), s.lighting_color, s.linear_filters};
  }
  bool draw_referenced(StringView id, CanvasBitmap* onto) override {
    const dom::Node* target = by_id(id);
    if (!target || use_depth_ > 6) return false;
    CanvasBitmap* const picture = bitmap_;
    bitmap_ = onto;
    ++use_depth_;
    node(target, Look(a_), 0);
    --use_depth_;
    bitmap_ = picture;
    return true;
  }
  bool read_picture(StringView address, media::Image* out) override {
    ByteBuffer bytes(a_);
    String type(a_);
    if (!address.starts_with("data:") || !decode_data_url(a_, address, &bytes, &type)) return false;   // (a drawing does not load anything from elsewhere)
    return media::decode_image(bytes.view(), out) || rasterize_svg(a_, StringView(bytes.view()), out);
  }

  void node(const dom::Node* n, const Look& parent, int depth) {
    if (!ok_ || !n->is_element() || depth > 24) return;
    const StringView tag = n->name.view();
    if (tag.equals("defs") || tag.equals("title") || tag.equals("desc") || tag.equals("metadata") || tag.equals("style") || tag.equals("script") || tag.equals("lineargradient") ||
        tag.equals("radialgradient") || tag.equals("clippath") || tag.equals("mask") || tag.equals("marker") || tag.equals("pattern") || tag.equals("symbol") ||
        tag.equals("filter") || tag.equals("stop"))
      return;
    bool none;
    Look s = style_of(n, parent, &none);
    if (none) return;
    bitmap_->save();
    StringView transform = attr(n, "transform");
    if (!transform.empty()) apply_transform(transform);
    if (!s.hidden || tag.equals("g") || tag.equals("svg") || tag.equals("a") || tag.equals("switch") || tag.equals("text")) {
      if (!measuring_ && (!s.filter.empty() || needs_layer(tag, s))) layered(n, tag, s, depth);
      else shape(n, tag, s, depth);
    }
    bitmap_->restore();
  }

  void children(const dom::Node* n, const Look& s, int depth) {
    for (const dom::Node* c = n->first_child; c && ok_; c = c->next) node(c, s, depth + 1);
  }

  void shape(const dom::Node* n, StringView tag, const Look& s, int depth) {
    Path& path = bitmap_->path();
    path.clear();
    Box box;
    if (tag.equals("g") || tag.equals("a") || tag.equals("switch")) {
      children(n, s, depth);
      return;
    }
    if (tag.equals("svg")) {   // (nested: placed at x, y; its own viewBox is not applied)
      bitmap_->transform_by(make_transform(1, 0, 0, 1, length_attr(n, "x", view_w_), length_attr(n, "y", view_h_)));
      children(n, s, depth);
      return;
    }
    if (tag.equals("use")) {
      StringView href = attr(n, "href");
      if (href.empty()) href = attr(n, "xlink:href");
      if (!href.starts_with('#')) return;
      const dom::Node* target = by_id(href.substr(1));
      if (!target || target == n || use_depth_ > 6) return;
      bitmap_->transform_by(make_transform(1, 0, 0, 1, length_attr(n, "x", view_w_), length_attr(n, "y", view_h_)));
      ++use_depth_;
      if (target->is_tag("symbol")) children(target, s, depth);
      else node(target, s, depth + 1);
      --use_depth_;
      return;
    }
    if (tag.equals("text")) {
      text_element(n, s);
      return;
    }
    if (tag.equals("rect")) {
      const double x = length_attr(n, "x", view_w_), y = length_attr(n, "y", view_h_), w = length_attr(n, "width", view_w_), h = length_attr(n, "height", view_h_);
      if (w <= 0 || h <= 0) return;
      double rx = length_attr(n, "rx", view_w_, -1), ry = length_attr(n, "ry", view_h_, -1);
      if (rx < 0 && ry < 0) rx = ry = 0;
      else if (rx < 0) rx = ry;
      else if (ry < 0) ry = rx;
      if (rx > w / 2) rx = w / 2;
      if (ry > h / 2) ry = h / 2;
      if (rx > 0 && ry > 0) {   // (rounded corners: four elliptical arcs)
        path.move_to(x + rx, y);
        path.line_to(x + w - rx, y);
        path.ellipse(x + w - rx, y + ry, rx, ry, 0, -kPi / 2, 0, false);
        path.line_to(x + w, y + h - ry);
        path.ellipse(x + w - rx, y + h - ry, rx, ry, 0, 0, kPi / 2, false);
        path.line_to(x + rx, y + h);
        path.ellipse(x + rx, y + h - ry, rx, ry, 0, kPi / 2, kPi, false);
        path.line_to(x, y + ry);
        path.ellipse(x + rx, y + ry, rx, ry, 0, kPi, 1.5 * kPi, false);
        path.close();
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
      if (rx <= 0 || ry <= 0) return;
      path.ellipse(cx, cy, rx, ry, 0, 0, 2 * kPi, false);
      path.close();
      box.add(cx - rx, cy - ry);
      box.add(cx + rx, cy + ry);
    } else if (tag.equals("line")) {
      const double x1 = length_attr(n, "x1", view_w_), y1 = length_attr(n, "y1", view_h_), x2 = length_attr(n, "x2", view_w_), y2 = length_attr(n, "y2", view_h_);
      path.move_to(x1, y1);
      path.line_to(x2, y2);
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
        box.add(x, y);
        first = false;
      }
      if (first) return;
      if (tag.equals("polygon")) path.close();
    } else if (tag.equals("path")) {
      path_data(attr(n, "d"), &path, &box);
    } else {
      return;
    }
    if (box.empty()) return;
    paint_path(path, s, box);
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
  int use_depth_ = 0;
  bool ok_ = true;
  Measure* measuring_ = nullptr;   // an element is gone through for its size: nothing is drawn
};

bool parse_view_box(const dom::Node* svg, double* v) {
  StringView s = attr(svg, "viewbox");
  uint64_t i = 0;
  for (int k = 0; k < 4; ++k)
    if (!read_number(s, &i, &v[k])) return false;
  return v[2] > 0 && v[3] > 0;
}

}  // namespace

void svg_natural_size(const dom::Node* svg, uint32_t* width, uint32_t* height, bool* shape_only) {
  double w = 0, h = 0, vb[4];
  const bool has_w = read_length(attr(svg, "width"), 300, &w) && !attr(svg, "width").trimmed().ends_with('%') && w > 0;
  const bool has_h = read_length(attr(svg, "height"), 150, &h) && !attr(svg, "height").trimmed().ends_with('%') && h > 0;
  const bool box = parse_view_box(svg, vb);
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

bool draw_svg(const dom::Node* svg, CanvasBitmap* bitmap, ISvgStyles* styles, ICanvasFonts* fonts) {
  const double W = bitmap->width(), H = bitmap->height();
  double vb[4];
  double minx = 0, miny = 0, vw = W, vh = H;
  if (parse_view_box(svg, vb)) {
    minx = vb[0];
    miny = vb[1];
    vw = vb[2];
    vh = vb[3];
  }
  double sx = W / vw, sy = H / vh, tx, ty;
  const StringView aspect = attr(svg, "preserveaspectratio").trimmed();
  if (aspect.starts_with("none")) {
    tx = -minx * sx;
    ty = -miny * sy;
  } else {
    const bool slice = aspect.contains("slice");
    const double s = slice ? (sx > sy ? sx : sy) : (sx < sy ? sx : sy);
    sx = sy = s;
    const double room_x = W - vw * s, room_y = H - vh * s;
    tx = -minx * s + (aspect.contains("xMin") ? 0 : aspect.contains("xMax") ? room_x : room_x / 2);
    ty = -miny * s + (aspect.contains("YMin") ? 0 : aspect.contains("YMax") ? room_y : room_y / 2);
  }
  bitmap->set_transform(make_transform(sx, 0, 0, sy, tx, ty));
  SvgDrawer drawer(*bitmap, svg, styles, fonts);
  drawer.set_view(vw, vh);
  return drawer.draw(svg);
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

bool rasterize_svg(allocators::IAllocator& allocator, StringView text, media::Image* out, font::FontSet* fonts) {
  if (!looks_like_svg(text)) return false;
  dom::Document doc(allocator);
  if (!dom::build_document(doc, text, nullptr)) return false;
  const dom::Node* svg = nullptr;
  for (const dom::Node* n = doc.root(); n && !svg; n = dom::next_in_tree(n, doc.root()))
    if (n->is_tag("svg")) svg = n;
  if (!svg) return false;
  uint32_t w, h;
  svg_natural_size(svg, &w, &h);
  if (w > 2048) w = 2048;
  if (h > 2048) h = 2048;
  CanvasBitmap bitmap(allocator, w, h);
  FileStyles styles(allocator, doc);
  FileFonts file_fonts(fonts);
  if (!bitmap.valid() || !draw_svg(svg, &bitmap, styles.any() ? &styles : nullptr, &file_fonts)) return false;
  const ImageSource pixels = bitmap.snapshot();
  if (!pixels.valid() || !out->create(w, h)) return false;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) out->frame(0)[y * w + x] = pixels.pixels[y * pixels.pitch + x];
  return true;
}

}  // namespace browser
