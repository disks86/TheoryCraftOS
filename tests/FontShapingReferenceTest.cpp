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

// Compares what the font system makes of text (src/Font) with HarfBuzz, the shaper of browsers: which glyphs, and where each is drawn, for the fonts and the HarfBuzz
// library of the computer the test runs on. Nothing is compared (and the test passes) where there is no HarfBuzz.
// Arguments: more font files to try.
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <algorithm>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include "Font/FontSet.hpp"

using namespace font;

static int g_failed = 0;

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

// ---- HarfBuzz, as much of it as is used -------------------------------------------------------------------------------------------

struct HbGlyphInfo {
  uint32_t codepoint, mask, cluster, var1, var2;
};
struct HbGlyphPosition {
  int32_t x_advance, y_advance, x_offset, y_offset;
  uint32_t var;
};
struct HbFeature {
  uint32_t tag, value;
  unsigned start, end;
};
struct HbVariation {
  uint32_t tag;
  float value;
};
struct HarfBuzz {
  void* library = dlopen("libharfbuzz.so.0", RTLD_NOW);
  template <class F>
  F* get(const char* name) const {
    F* const f = reinterpret_cast<F*>(dlsym(library, name));
    if (!f) printf("FAILED: HarfBuzz has no %s\n", name), ++g_failed;
    return f;
  }
#define HB(result, name, ...) using name##_t = result(__VA_ARGS__); name##_t* name = library ? get<name##_t>("hb_" #name) : nullptr
  HB(void*, blob_create, const char*, unsigned, int, void*, void (*)(void*));
  HB(void*, face_create, void*, unsigned);
  HB(void*, font_create, void*);
  HB(void, font_set_variations, void*, const HbVariation*, unsigned);
  HB(int, font_get_nominal_glyph, void*, uint32_t, uint32_t*);
  HB(int32_t, font_get_glyph_h_advance, void*, uint32_t);
  HB(void, draw_funcs_set_cubic_to_func, void*, void*, void*, void*);
  HB(int, ot_metrics_get_position, void*, uint32_t, int32_t*);
  HB(void*, draw_funcs_create, void);
  HB(void, draw_funcs_destroy, void*);
  HB(void, draw_funcs_set_move_to_func, void*, void*, void*, void*);
  HB(void, draw_funcs_set_line_to_func, void*, void*, void*, void*);
  HB(void, draw_funcs_set_quadratic_to_func, void*, void*, void*, void*);
  HB(void, font_draw_glyph, void*, uint32_t, void*, void*);
  HB(void, blob_destroy, void*);
  HB(void, face_destroy, void*);
  HB(void, font_destroy, void*);
  HB(void*, buffer_create, void);
  HB(void, buffer_destroy, void*);
  HB(void, buffer_add_utf8, void*, const char*, int, unsigned, int);
  HB(void, buffer_guess_segment_properties, void*);
  HB(void, buffer_set_direction, void*, int);
  HB(void, buffer_set_script, void*, uint32_t);
  HB(uint32_t, buffer_get_script, void*);
  HB(void, buffer_set_language, void*, const void*);
  HB(const void*, language_from_string, const char*, int);
  HB(void, buffer_set_flags, void*, int);
  HB(void, shape, void*, void*, const HbFeature*, unsigned);
  HB(HbGlyphInfo*, buffer_get_glyph_infos, void*, unsigned*);
  HB(HbGlyphPosition*, buffer_get_glyph_positions, void*, unsigned*);
#undef HB
};

struct Placed {
  int32_t x, y;
  uint32_t glyph;
  auto operator<=>(const Placed&) const = default;
};
struct Line {
  std::vector<Placed> glyphs;
  int32_t width = 0;
  bool operator==(const Line&) const = default;
};

static std::string utf8_of(uint32_t cp) {
  std::string s;
  if (cp < 0x80) s += static_cast<char>(cp);
  else if (cp < 0x800) s += static_cast<char>(0xC0 | cp >> 6), s += static_cast<char>(0x80 | (cp & 63));
  else if (cp < 0x10000) s += static_cast<char>(0xE0 | cp >> 12), s += static_cast<char>(0x80 | (cp >> 6 & 63)), s += static_cast<char>(0x80 | (cp & 63));
  else s += static_cast<char>(0xF0 | cp >> 18), s += static_cast<char>(0x80 | (cp >> 12 & 63)), s += static_cast<char>(0x80 | (cp >> 6 & 63)), s += static_cast<char>(0x80 | (cp & 63));
  return s;
}

static uint32_t g_seed = 1;
static uint32_t rnd(uint32_t below) {
  g_seed = g_seed * 1103515245 + 12345;
  return (g_seed >> 8) % below;
}

struct Script {
  const char* name;
  std::vector<uint32_t> letters, marks;
  bool right_to_left = false;
};

static void compare_font(const HarfBuzz& hb, const std::string& path, uint64_t* compared) {
  std::ifstream in(path, std::ios::binary);
  const std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (data.empty()) return;
  const bool own = path.find("layout.ttf") != std::string::npos;   // (has few letters: runs that its rules are about come up more often)
  TestAllocator a;
  FontSet fonts(a);
  WebFontDescriptor d;
  d.family = "T";
  uint32_t face = 0;
  if (!fonts.add_web_font(d, ConstByteView(reinterpret_cast<const uint8_t*>(data.data()), data.size()), &face)) return;
  const uint32_t upem = fonts.font_of(face)->units_per_em();
  void* const blob = hb.blob_create(data.data(), static_cast<unsigned>(data.size()), 1, nullptr, nullptr);
  void* const hb_face = hb.face_create(blob, 0);
  void* const hb_font = hb.font_create(hb_face);

  std::vector<Script> scripts(6);
  const auto range = [](std::vector<uint32_t>& to, uint32_t from, uint32_t last) { for (uint32_t c = from; c <= last; ++c) to.push_back(c); };
  scripts[0].name = "latin";
  for (int i = 0; i < 4; ++i) range(scripts[0].letters, 'a', 'z');
  for (const char c : std::string("fffiilltttjjAVTWYLo")) scripts[0].letters.push_back(static_cast<uint8_t>(c));
  range(scripts[0].letters, 0x21, 0x7E);
  range(scripts[0].letters, 0xA1, 0xAC);
  range(scripts[0].letters, 0xAE, 0x24F);
  range(scripts[0].letters, 0x2010, 0x2027);
  range(scripts[0].letters, 0x2030, 0x2044);
  scripts[0].letters.insert(scripts[0].letters.end(), {0x200C, 0x200D, 0x1E9E, 0x1EA4});
  range(scripts[0].marks, 0x300, 0x333);
  scripts[1].name = "digits";
  for (int i = 0; i < 3; ++i) range(scripts[1].letters, '0', '9');
  scripts[1].letters.insert(scripts[1].letters.end(), {0x2044, '/', '.', '-', 'x'});
  scripts[2].name = "greek";
  range(scripts[2].letters, 0x388, 0x3CE);
  range(scripts[2].marks, 0x300, 0x314);
  scripts[3].name = "cyrillic";
  range(scripts[3].letters, 0x400, 0x4FF);
  range(scripts[3].marks, 0x300, 0x30F);
  scripts[4].name = "hebrew";
  scripts[4].right_to_left = true;
  range(scripts[4].letters, 0x5D0, 0x5EA);
  range(scripts[4].marks, 0x5B0, 0x5BC);
  scripts[5].name = "arabic";
  scripts[5].right_to_left = true;
  for (int i = 0; i < 3; ++i) range(scripts[5].letters, 0x621, 0x64A);
  range(scripts[5].letters, 0x671, 0x6D3);
  scripts[5].letters.insert(scripts[5].letters.end(), {0x644, 0x627, 0x644, 0x622, 0x200C, 0x200D});
  range(scripts[5].marks, 0x64B, 0x655);

  const char* const kSettings[] = {"", "\"kern\" 0", "\"liga\" 0", "\"dlig\"", "\"smcp\", \"c2sc\"", "\"frac\"", "\"salt\" 2, \"hlig\" on", "\"calt\" 0, \"clig\" 0"};
  uint32_t wrong = 0;
  for (const Script& script : scripts) {
    std::vector<uint32_t> letters, marks;
    uint32_t glyph;
    for (const uint32_t c : script.letters)
      if (hb.font_get_nominal_glyph(hb_font, c, &glyph) || c == 0x200C || c == 0x200D) letters.push_back(c);
    for (const uint32_t c : script.marks)
      if (hb.font_get_nominal_glyph(hb_font, c, &glyph)) marks.push_back(c);
    if (letters.size() < 10) continue;
    for (uint32_t round = 0; round < (own ? 20000u : 2500u) && wrong < 12; ++round) {
      std::vector<uint32_t> cps;
      static const char* const kRuns[] = {"xyz", "xe", "pqr", "stu", "suu", "bced", "rqpr", "gyyj", "hxuj", "jkl", "kllkk", "ffi", "fi", "gh", "sh", "rr", "rs", "klm", "av", "wo", "w", "m"};
      const uint32_t length = 1 + rnd(8);
      for (uint32_t i = 0; i < length; ++i) {
        if (own && rnd(2)) {
          for (const char* c = kRuns[rnd(sizeof(kRuns) / sizeof(kRuns[0]))]; *c; ++c) {
            cps.push_back(static_cast<uint8_t>(*c));
            if (rnd(8) == 0) cps.push_back(rnd(2) ? 0x301 : 0x323);
          }
          continue;
        }
        cps.push_back(letters[rnd(static_cast<uint32_t>(letters.size()))]);
        if (i == 0 && (cps[0] == 0x200C || cps[0] == 0x200D)) cps[0] = letters[0];
        for (uint32_t k = 0; k < 2 && !marks.empty() && rnd(5) == 0 && cps.back() != 0x200C && cps.back() != 0x200D; ++k) cps.push_back(marks[rnd(static_cast<uint32_t>(marks.size()))]);
      }
      std::string text;
      for (const uint32_t c : cps) text += utf8_of(c);
      const char* const settings = kSettings[rnd(3) == 0 ? rnd(sizeof(kSettings) / sizeof(kSettings[0])) : 0];

      Line theirs, ours;
      void* const buffer = hb.buffer_create();
      hb.buffer_add_utf8(buffer, text.data(), static_cast<int>(text.size()), 0, -1);
      hb.buffer_guess_segment_properties(buffer);
      // (a word without letters is shaped as the Latin ones around it would be)
      if (script.right_to_left) hb.buffer_set_script(buffer, script.letters[0] < 0x600 ? ot::tag('H', 'e', 'b', 'r') : ot::tag('A', 'r', 'a', 'b'));
      else if ((hb.buffer_get_script(buffer) | 0x20202020) != ot::tag('g', 'r', 'e', 'k') && (hb.buffer_get_script(buffer) | 0x20202020) != ot::tag('c', 'y', 'r', 'l'))
        hb.buffer_set_script(buffer, ot::tag('L', 'a', 't', 'n'));
      hb.buffer_set_language(buffer, hb.language_from_string("und", -1));
      hb.buffer_set_direction(buffer, script.right_to_left ? 5 : 4);
      hb.buffer_set_flags(buffer, 8);   // (joiners are not drawn)
      List<FontFeature> features(a);
      if (!parse_feature_settings(settings, &features)) ++g_failed;
      std::vector<HbFeature> hb_features;
      for (const FontFeature& f : features.view()) hb_features.push_back({f.tag, f.value, 0, ~0u});
      hb.shape(hb_font, buffer, hb_features.data(), static_cast<unsigned>(hb_features.size()));
      unsigned count = 0;
      const HbGlyphInfo* const infos = hb.buffer_get_glyph_infos(buffer, &count);
      const HbGlyphPosition* const positions = hb.buffer_get_glyph_positions(buffer, &count);
      for (unsigned i = 0; i < count; ++i) {
        theirs.glyphs.push_back({theirs.width + positions[i].x_offset, positions[i].y_offset, infos[i].codepoint});
        theirs.width += positions[i].x_advance;
      }
      hb.buffer_destroy(buffer);

      FontQuery q;
      q.families = "T";
      q.size = static_cast<Fixed>(upem);   // (one unit is 1/64 pixel)
      q.features = settings;
      ShapeOptions options;
      options.order = script.right_to_left ? TextOrder::RightToLeft : TextOrder::LeftToRight;
      GlyphRun run(a);
      const FontHandle handle = fonts.match(q);
      if (!fonts.shape(handle, text.c_str(), options, &run)) ++g_failed;
      if (fonts.measure(handle, text.c_str(), options) != run.width) printf("FAILED: measured %d, shaped %d\n", fonts.measure(handle, text.c_str(), options), run.width), ++g_failed;
      int32_t pen = 0;
      bool other_font = false;
      for (const ShapedGlyph& g : run.glyphs.view()) {
        other_font = other_font || (g.face != face && g.face != FontSet::kFaceNone);
        if (g.face != FontSet::kFaceNone) ours.glyphs.push_back({pen + g.x_offset, g.y_offset, g.glyph});
        pen += g.advance;
      }
      ours.width = pen;
      if (other_font) continue;
      std::sort(theirs.glyphs.begin(), theirs.glyphs.end());
      std::sort(ours.glyphs.begin(), ours.glyphs.end());
      ++*compared;
      if (ours == theirs) continue;
      ++wrong;
      printf("FAILED %s %s [%s]", path.substr(path.rfind('/') + 1).c_str(), script.name, settings);
      for (const uint32_t c : cps) printf(" %04X", c);
      for (const auto& [who, line] : {std::pair{"theirs", &theirs}, std::pair{"  ours", &ours}}) {
        printf("\n   %s %5d:", who, line->width);
        for (const Placed& p : line->glyphs) printf(" %u@%d,%d", p.glyph, p.x, p.y);
      }
      printf("\n");
    }
  }
  g_failed += static_cast<int>(wrong);
  hb.font_destroy(hb_font);
  hb.face_destroy(hb_face);
  hb.blob_destroy(blob);
}

// ---- variable fonts ---------------------------------------------------------------------------------------------------------------

struct Spot {
  double x, y;
};
static void on_point(void*, void* to, void*, float x, float y, void*) { static_cast<std::vector<Spot>*>(to)->push_back({x, y}); }
static void on_curve(void*, void* to, void*, float cx, float cy, float x, float y, void*) {
  static_cast<std::vector<Spot>*>(to)->push_back({cx, cy});
  static_cast<std::vector<Spot>*>(to)->push_back({x, y});
}

static void on_cubic(void*, void* to, void*, float cx, float cy, float dx, float dy, float x, float y, void*) {   // (as many points on it)
  std::vector<Spot>& out = *static_cast<std::vector<Spot>*>(to);
  const Spot from = out.empty() ? Spot{0, 0} : out.back();
  for (int i = 1; i <= 100; ++i) {
    const double t = i / 100.0, u = 1 - t, a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;
    out.push_back({a * from.x + b * double(cx) + c * double(dx) + d * double(x), a * from.y + b * double(cy) + c * double(dy) + d * double(y)});
  }
}

// The points of an outline the way a path has them: with those that are left out, in the middle between two that are not on the curve.
static std::vector<Spot> path_points(const Outline& outline) {
  std::vector<Spot> out;
  uint32_t start = 0;
  for (const uint32_t end : outline.contour_ends.view()) {
    for (uint32_t i = start; i <= end; ++i) {
      const OutlinePoint &p = outline.points[i], &next = outline.points[i < end ? i + 1 : start];
      out.push_back({double(p.x), double(p.y)});
      if (!p.on_curve && !next.on_curve) out.push_back({(double(p.x) + next.x) / 2, (double(p.y) + next.y) / 2});
    }
    start = end + 1;
  }
  return out;
}

static void compare_variable(const HarfBuzz& hb, const std::string& path, bool points, uint64_t* compared) {
  std::ifstream in(path, std::ios::binary);
  const std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  TestAllocator a;
  const ConstByteView bytes(reinterpret_cast<const uint8_t*>(data.data()), data.size());
  TrueTypeFont base(a);
  if (!base.parse(bytes) || base.axes().empty()) {
    printf("FAILED: %s is no variable font\n", path.c_str()), ++g_failed;
    return;
  }
  FontSet fonts(a);
  WebFontDescriptor d;
  d.family = "T";
  uint32_t face = 0;
  if (!fonts.add_web_font(d, bytes, &face)) ++g_failed;
  void* const blob = hb.blob_create(data.data(), static_cast<unsigned>(data.size()), 1, nullptr, nullptr);
  void* const hb_face = hb.face_create(blob, 0);
  void* const hb_font = hb.font_create(hb_face);
  void* const draw = hb.draw_funcs_create();
  hb.draw_funcs_set_move_to_func(draw, reinterpret_cast<void*>(on_point), nullptr, nullptr);
  hb.draw_funcs_set_line_to_func(draw, reinterpret_cast<void*>(on_point), nullptr, nullptr);
  hb.draw_funcs_set_quadratic_to_func(draw, reinterpret_cast<void*>(on_curve), nullptr, nullptr);
  hb.draw_funcs_set_cubic_to_func(draw, reinterpret_cast<void*>(on_cubic), nullptr, nullptr);
  uint32_t wrong = 0;
  const auto fail = [&](const char* what, const std::string& where, uint32_t glyph, double theirs, double ours) {
    if (++wrong < 12) printf("FAILED %s %s glyph %u: %s is %g, not %g\n", path.substr(path.rfind('/') + 1).c_str(), where.c_str(), glyph, what, ours, theirs);
  };
  for (uint32_t round = 0; round < 150; ++round) {
    std::vector<FontVariation> settings;
    std::vector<HbVariation> hb_settings;
    std::string css;
    for (const FontAxis& axis : base.axes()) {
      if (round != 0 && rnd(4) == 0) continue;
      const uint32_t way = round == 0 ? 2 : rnd(6);
      const float v = way == 0 ? axis.min : way == 1 ? axis.max : way == 2 ? axis.normal : axis.min + (axis.max - axis.min) * static_cast<float>(rnd(1001)) / 1000;
      settings.push_back({axis.tag, v});
      hb_settings.push_back({axis.tag, v});
      char text[64];
      snprintf(text, sizeof(text), "%s\"%c%c%c%c\" %.5f", css.empty() ? "" : ", ", char(axis.tag >> 24), char(axis.tag >> 16), char(axis.tag >> 8), char(axis.tag), static_cast<double>(v));
      css += text;
    }
    hb.font_set_variations(hb_font, hb_settings.data(), static_cast<unsigned>(hb_settings.size()));
    TrueTypeFont f(a);
    List<int16_t> place(a);
    if (!f.parse(bytes) || !f.place_for({settings.data(), settings.size()}, &place) || !f.set_place(place.view())) ++g_failed;
    int32_t ascent = 0, descent = 0, gap = 0, x_height = 0;
    hb.ot_metrics_get_position(hb_font, ot::tag('h', 'a', 's', 'c'), &ascent);
    hb.ot_metrics_get_position(hb_font, ot::tag('h', 'd', 's', 'c'), &descent);
    hb.ot_metrics_get_position(hb_font, ot::tag('h', 'l', 'g', 'p'), &gap);
    hb.ot_metrics_get_position(hb_font, ot::tag('x', 'h', 'g', 't'), &x_height);
    const FaceMetrics& m = f.metrics();
    if (abs(m.ascent - ascent) > 1) fail("ascent", css, 0, ascent, m.ascent);
    if (abs(m.descent + descent) > 1) fail("descent", css, 0, -descent, m.descent);
    if (abs(m.line_gap - gap) > 1) fail("line gap", css, 0, gap, m.line_gap);
    if (abs(m.x_height - x_height) > 1) fail("x height", css, 0, x_height, m.x_height);
    for (uint32_t g = 0; g < f.glyph_count(); ++g) {
      ++*compared;
      const int32_t advance = hb.font_get_glyph_h_advance(hb_font, g);
      if (advance != static_cast<int32_t>(f.advance_units(g))) fail("advance", css, g, advance, f.advance_units(g));
      Outline outline(a);
      if (!f.load_outline(g, &outline)) fail("outline", css, g, 1, 0);
      if (points) {
        std::vector<Spot> theirs;
        hb.font_draw_glyph(hb_font, g, draw, &theirs);
        const std::vector<Spot> ours = path_points(outline);
        // (HarfBuzz ends each contour where it began)
        size_t k = 0, at = 0;
        uint32_t ends = 0;
        bool same = true;
        const double near = g == 5 ? 2.01 : 1.01;   // (glyph 5 is made of others: whole numbers are added up)
        while (k < ours.size() && same) {
          if (at >= theirs.size()) same = false;
          else if (abs(theirs[at].x - ours[k].x) <= near && abs(theirs[at].y - ours[k].y) <= near) ++at, ++k;
          else if (at > 0 && ends < 8) ++at, ++ends;
          else same = false;
        }
        if (!same) fail("a point", css, g, at < theirs.size() ? theirs[at].x : -1, k < ours.size() ? ours[k].x : -1);
      } else {
        std::vector<Spot> drawn;
        GlyphBox box;
        hb.font_draw_glyph(hb_font, g, draw, &drawn);
        double theirs[4] = {drawn.empty() ? 0 : 1e9, drawn.empty() ? 0 : -1e9, drawn.empty() ? 0 : -1e9, drawn.empty() ? 0 : 1e9};
        for (const Spot& p : drawn) theirs[0] = std::min(theirs[0], p.x), theirs[1] = std::max(theirs[1], p.y), theirs[2] = std::max(theirs[2], p.x), theirs[3] = std::min(theirs[3], p.y);
        const bool any = f.glyph_box(g, &box);
        const double ours[4] = {any ? double(box.left) : 0, any ? double(box.top) : 0, any ? double(box.right) : 0, any ? double(box.bottom) : 0};
        for (int i = 0; i < 4; ++i)
          if (abs(theirs[i] - ours[i]) > 2) fail("an edge", css, g, theirs[i], ours[i]);
      }
    }
    // Text: kerning that varies, and the glyph of heavy weights.
    const char* const text = "AVAOVA.\xC3\x84V";
    void* const buffer = hb.buffer_create();
    hb.buffer_add_utf8(buffer, text, -1, 0, -1);
    hb.buffer_guess_segment_properties(buffer);
    hb.shape(hb_font, buffer, nullptr, 0);
    unsigned count = 0;
    const HbGlyphInfo* const infos = hb.buffer_get_glyph_infos(buffer, &count);
    const HbGlyphPosition* const positions = hb.buffer_get_glyph_positions(buffer, &count);
    FontQuery q;
    q.families = "T";
    q.size = 1000;
    q.variations = css.c_str();
    q.optical_sizing = false;   // (HarfBuzz does not choose a size)
    GlyphRun run(a);
    if (!fonts.shape(fonts.match(q), text, {}, &run)) ++g_failed;
    if (run.glyphs.count() != count) fail("number of glyphs", css, 0, count, double(run.glyphs.count()));
    for (unsigned i = 0; i < count && i < run.glyphs.count(); ++i) {
      if (run.glyphs[i].glyph != infos[i].codepoint) fail("the glyph", css, i, infos[i].codepoint, run.glyphs[i].glyph);
      if (run.glyphs[i].advance != positions[i].x_advance) fail("advance in text", css, infos[i].codepoint, positions[i].x_advance, run.glyphs[i].advance);
    }
    hb.buffer_destroy(buffer);
  }
  g_failed += static_cast<int>(wrong);
  printf("%s: %u differ\n", path.substr(path.rfind('/') + 1).c_str(), wrong);
  hb.draw_funcs_destroy(draw);
  hb.font_destroy(hb_font);
  hb.face_destroy(hb_face);
  hb.blob_destroy(blob);
}

int main(int argc, char** argv) {
  const HarfBuzz hb;
  if (!hb.library) {
    printf("font shaping reference: no HarfBuzz here, nothing compared\n");
    return 0;
  }
  std::vector<std::string> paths;
  for (const char* name : {"dejavu/DejaVuSans", "dejavu/DejaVuSerif", "dejavu/DejaVuSansMono", "dejavu/DejaVuSans-Bold", "liberation/LiberationSans-Regular", "liberation/LiberationSerif-Italic",
                           "liberation/LiberationMono-Regular"})
    paths.push_back(std::string("/usr/share/fonts/truetype/") + name + ".ttf");
  for (const char* name : {"C059-Roman", "C059-Italic", "NimbusRoman-Regular", "NimbusSans-Regular", "P052-Roman", "URWBookman-Light", "URWGothic-Book", "Z003-MediumItalic"})
    paths.push_back(std::string("/usr/share/fonts/opentype/urw-base35/") + name + ".otf");
  paths.push_back("tests/data/webfonts/layout.ttf");
  for (int i = 1; i < argc; ++i) paths.push_back(argv[i]);
  uint64_t compared = 0;
  for (const std::string& path : paths) {
    const int before = g_failed;
    const uint64_t had = compared;
    compare_font(hb, path, &compared);
    printf("%s: %llu texts, %d differ\n", path.substr(path.rfind('/') + 1).c_str(), static_cast<unsigned long long>(compared - had), g_failed - before);
  }
  compare_variable(hb, "tests/data/webfonts/variable.ttf", true, &compared);
  compare_variable(hb, "tests/data/webfonts/variable-no-hvar.ttf", true, &compared);
  compare_variable(hb, "tests/data/webfonts/variable-cff2.otf", false, &compared);
  if (g_failed) printf("%d CHECKS FAILED\n", g_failed);
  else printf("font shaping reference: %llu texts and glyphs as HarfBuzz has them\n", static_cast<unsigned long long>(compared));
  return g_failed ? 1 : 0;
}
