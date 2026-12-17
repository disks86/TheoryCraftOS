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
#include "Font/FontSet.hpp"
#include "Font/WoffDecode.hpp"
#include "Hardware/GraphicsProcessingUnit/Font8x16.hpp"

namespace font {

namespace {

constexpr StringView kSansName = "TCOS Sans";
constexpr StringView kSerifName = "TCOS Serif";
constexpr StringView kMonoName = "TCOS Mono";
constexpr StringView kFallbackName = "TCOS Fallback";
constexpr StringView kScriptureName = "TCOS Scripture";
constexpr StringView kSymbolsName = "TCOS Symbols";
constexpr StringView kArabicName = "TCOS Arabic";
constexpr uint32_t kFallbackInstance = 0xFFFFFFFFu;
constexpr uint32_t kSpecialFaceKey = 0x3FFFFE;  // glyph cache face ids of the console font (+1: the tofu box)
constexpr uint32_t kMaxFamilies = 16;

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

bool equals_ignore_case(StringView a, StringView b) {
  if (a.size() != b.size()) return false;
  for (uint64_t i = 0; i < a.size(); ++i)
    if (lower(a[i]) != lower(b[i])) return false;
  return true;
}

StringView generic_family_name(GenericFamily g) {
  switch (g) {
    case GenericFamily::SansSerif: return kSansName;
    case GenericFamily::Monospace: return kMonoName;
    default: return kSerifName;
  }
}

// CSS generic family keywords (and the system-ui style ones) -> the bundled family that stands in for them.
bool generic_keyword(StringView name, StringView* bundled) {
  struct Entry { const char* keyword; int which; };
  static const Entry kEntries[] = {
      {"serif", 0}, {"ui-serif", 0}, {"fangsong", 0},
      {"sans-serif", 1}, {"system-ui", 1}, {"ui-sans-serif", 1}, {"ui-rounded", 1}, {"cursive", 1}, {"fantasy", 1}, {"emoji", 3}, {"math", 0},
      {"monospace", 2}, {"ui-monospace", 2},
  };
  for (const Entry& e : kEntries) {
    if (equals_ignore_case(name, e.keyword)) {
      *bundled = e.which == 0 ? kSerifName : e.which == 1 ? kSansName : e.which == 2 ? kMonoName : kFallbackName;
      return true;
    }
  }
  return false;
}

// Names of common fonts that a page asks for by name and that the bundled faces stand in for (the Liberation
// faces are metric compatible with Arial, Times New Roman and Courier New).
bool alias_family(StringView name, StringView* bundled) {
  static const char* const kSans[] = {"arial", "helvetica", "helvetica neue", "verdana", "tahoma", "segoe ui", "roboto", "open sans", "-apple-system",
                                      "blinkmacsystemfont", "liberation sans", "noto sans", "inter", "san francisco", "lucida grande", "trebuchet ms",
                                      "dejavu sans", "ubuntu", "cantarell", "oxygen", "fira sans", "droid sans", "arimo", "sans"};
  static const char* const kSerif[] = {"times new roman", "times", "georgia", "liberation serif", "noto serif", "palatino", "palatino linotype",
                                       "book antiqua", "garamond", "cambria", "dejavu serif", "tinos", "droid serif"};
  static const char* const kMono[] = {"courier new", "courier", "consolas", "menlo", "monaco", "sf mono", "liberation mono", "lucida console",
                                      "dejavu sans mono", "noto sans mono", "fira code", "fira mono", "source code pro", "ubuntu mono", "cousine",
                                      "jetbrains mono", "droid sans mono"};
  for (const char* n : kSans)
    if (equals_ignore_case(name, n)) { *bundled = kSansName; return true; }
  for (const char* n : kSerif)
    if (equals_ignore_case(name, n)) { *bundled = kSerifName; return true; }
  for (const char* n : kMono)
    if (equals_ignore_case(name, n)) { *bundled = kMonoName; return true; }
  return false;
}

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

// Reads the next family name of a comma separated list into `name`: quotes removed, unquoted whitespace runs
// collapsed to one space. False at the end of the list.
bool next_family(StringView list, uint64_t* pos, String* name) {
  name->clear();
  uint64_t i = *pos;
  while (i < list.size() && (is_space(list[i]) || list[i] == ',')) ++i;
  if (i >= list.size()) {
    *pos = i;
    return false;
  }
  if (list[i] == '"' || list[i] == '\'') {
    const char quote = list[i++];
    while (i < list.size() && list[i] != quote) {
      if (list[i] == '\\' && i + 1 < list.size()) ++i;
      name->push_back(list[i++]);
    }
    if (i < list.size()) ++i;
    while (i < list.size() && list[i] != ',') ++i;  // junk after the closing quote
  } else {
    bool pending_space = false;
    while (i < list.size() && list[i] != ',') {
      if (is_space(list[i])) {
        pending_space = !name->empty();
      } else {
        if (pending_space) name->push_back(' ');
        pending_space = false;
        name->push_back(list[i]);
      }
      ++i;
    }
  }
  *pos = i;
  return true;
}

uint64_t fnv(uint64_t h, uint8_t byte) { return (h ^ byte) * 1099511628211ull; }

uint64_t hash_query(const FontQuery& q, uint32_t weight, uint32_t stretch) {
  uint64_t h = 1469598103934665603ull;
  const StringView texts[3] = {q.families, q.features, q.variations};
  for (const StringView text : texts) {
    for (const char c : text) h = fnv(h, static_cast<uint8_t>(c));
    h = fnv(h, 0);
  }
  const uint32_t values[7] = {weight, static_cast<uint32_t>(q.style) | static_cast<uint32_t>(q.kerning) << 4 | uint32_t{q.optical_sizing} << 8 | uint32_t{static_cast<uint16_t>(q.slant)} << 16, stretch, static_cast<uint32_t>(q.default_generic), q.scope,
                              q.variant & 0xFFFF, q.variant >> 16};
  for (const uint32_t v : values) {
    h = fnv(h, static_cast<uint8_t>(v));
    h = fnv(h, static_cast<uint8_t>(v >> 8));
  }
  return h;
}

int hex_value(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// The console font scaled to the requested size with area averaging.
bool render_console_glyph(uint32_t codepoint, Fixed size, allocators::IAllocator& allocator, GlyphBitmap* out) {
  const int32_t h = fixed_round(size) < 1 ? 1 : fixed_round(size);
  const int32_t w = fixed_round(size / 2) < 1 ? 1 : fixed_round(size / 2);
  if (h > static_cast<int32_t>(kMaxGlyphDimension) || w > static_cast<int32_t>(kMaxGlyphDimension)) return out->allocate(0, 0);
  if (!out->allocate(static_cast<uint32_t>(w), static_cast<uint32_t>(h))) [[unlikely]] return false;
  ArrayView<uint32_t> acc = allocate_view<uint32_t>(allocator, uint64_t{static_cast<uint32_t>(w)} * static_cast<uint32_t>(h));
  if (acc.empty()) [[unlikely]] return false;
  acc.fill(0);
  const ConstByteView rows = hardware::Font8x16::glyph(static_cast<char>(codepoint < 0x80 ? codepoint : '?'));
  for (int32_t sy = 0; sy < 16 && static_cast<uint64_t>(sy) < rows.size(); ++sy) {
    for (int32_t sx = 0; sx < 8; ++sx) {
      if (!(rows[static_cast<uint64_t>(sy)] & (0x80 >> sx))) continue;
      const int32_t x_lo = sx * w / 8, x_hi = ((sx + 1) * w + 7) / 8 - 1;
      const int32_t y_lo = sy * h / 16, y_hi = ((sy + 1) * h + 15) / 16 - 1;
      for (int32_t y = y_lo; y <= y_hi && y < h; ++y) {
        const int32_t oy_hi = (y + 1) * 16 < (sy + 1) * h ? (y + 1) * 16 : (sy + 1) * h, oy_lo = y * 16 > sy * h ? y * 16 : sy * h;
        if (oy_hi <= oy_lo) continue;
        for (int32_t x = x_lo; x <= x_hi && x < w; ++x) {
          const int32_t ox_hi = (x + 1) * 8 < (sx + 1) * w ? (x + 1) * 8 : (sx + 1) * w, ox_lo = x * 8 > sx * w ? x * 8 : sx * w;
          if (ox_hi <= ox_lo) continue;
          acc[uint64_t{static_cast<uint32_t>(y)} * static_cast<uint32_t>(w) + static_cast<uint32_t>(x)] +=
              static_cast<uint32_t>(ox_hi - ox_lo) * static_cast<uint32_t>(oy_hi - oy_lo);
        }
      }
    }
  }
  const ByteView pixels = out->writable_pixels();
  for (uint64_t i = 0; i < pixels.size(); ++i) {
    const uint32_t v = acc[i] * 255 / (8 * 16);
    pixels[i] = static_cast<uint8_t>(v > 255 ? 255 : v);
  }
  release_view(allocator, acc);
  out->left = 0;
  out->top = (h * 3 + 2) / 4;  // the console font's baseline sits 12 rows down a 16 row cell
  return true;
}

// A hollow box: the glyph shown for characters no font has.
bool render_tofu(Fixed size, GlyphBitmap* out) {
  int32_t w = fixed_round(size / 2), h = fixed_round(size * 7 / 10);
  if (w < 3) w = 3;
  if (h < 5) h = 5;
  const int32_t t = fixed_round(size / 16) < 1 ? 1 : fixed_round(size / 16);
  if (w > static_cast<int32_t>(kMaxGlyphDimension) || h > static_cast<int32_t>(kMaxGlyphDimension)) return out->allocate(0, 0);
  if (!out->allocate(static_cast<uint32_t>(w), static_cast<uint32_t>(h))) [[unlikely]] return false;
  const ByteView pixels = out->writable_pixels();
  for (int32_t y = 0; y < h; ++y)
    for (int32_t x = 0; x < w; ++x)
      if (x < t || y < t || x >= w - t || y >= h - t) pixels[uint64_t{static_cast<uint32_t>(y)} * static_cast<uint32_t>(w) + static_cast<uint32_t>(x)] = 255;
  out->left = fixed_round(size / 20);
  out->top = h;
  return true;
}

}  // namespace

bool parse_unicode_range(StringView css, List<CodepointRange>* out) {
  uint64_t i = 0;
  while (true) {
    while (i < css.size() && (is_space(css[i]) || css[i] == ',')) ++i;
    if (i >= css.size()) return true;
    if (i + 1 >= css.size() || lower(css[i]) != 'u' || css[i + 1] != '+') return false;
    i += 2;
    uint32_t first = 0, last = 0, digits = 0, wildcards = 0;
    while (i < css.size() && digits < 6) {
      const char c = css[i];
      if (c == '?') {
        first = first * 16;
        last = last * 16 + 15;
        ++wildcards;
      } else if (hex_value(c) >= 0 && wildcards == 0) {
        first = first * 16 + static_cast<uint32_t>(hex_value(c));
        last = first;
      } else {
        break;
      }
      ++digits;
      ++i;
    }
    if (digits == 0) return false;
    if (wildcards == 0 && i < css.size() && css[i] == '-') {
      ++i;
      uint32_t end = 0, end_digits = 0;
      while (i < css.size() && end_digits < 6 && hex_value(css[i]) >= 0) {
        end = end * 16 + static_cast<uint32_t>(hex_value(css[i]));
        ++end_digits;
        ++i;
      }
      if (end_digits == 0) return false;
      last = end;
    }
    if (i < css.size() && css[i] != ',' && !is_space(css[i])) return false;
    if (last < first || last > 0x10FFFF) continue;  // an invalid range is ignored, as CSS says
    CodepointRange range;
    range.first = first;
    range.last = last;
    if (!out->push_back(range)) [[unlikely]] return false;
  }
}

namespace {
uint64_t g_next_serial = 0;
}

FontSet::FontSet(allocators::IAllocator& allocator, GlyphCacheLimits cache_limits)
    : allocator_(allocator), serial_(__atomic_add_fetch(&g_next_serial, 1, __ATOMIC_RELAXED)), faces_(allocator), varied_(allocator), instances_(allocator), instance_index_(allocator), cache_(allocator, cache_limits), fallback_(allocator), complex_(allocator), asked_(allocator) {}

bool FontSet::add_face(UniquePointer<Face>&& face) {
  if (!face || faces_.count() >= kMaxFaces) return false;
  if (!faces_.push_back(static_cast<UniquePointer<Face>&&>(face))) [[unlikely]] return false;
  ++generation_;
  return true;
}

void FontSet::add_bundled_family(ArrayView<const BundledFontInfo> infos) {
  for (const BundledFontInfo& info : infos) {
    UniquePointer<Face> face = UniquePointer<Face>::make(allocator_, allocator_);
    if (!face) return;
    face->family.assign(info.family);
    face->weight = face->weight_max = info.weight;
    face->style = info.italic ? FontStyle::Italic : FontStyle::Normal;
    face->stretch = 100;
    face->bundled = true;
    face->bundled_data = info.woff;
    add_face(static_cast<UniquePointer<Face>&&>(face));
  }
}

bool FontSet::add_bundled_fonts() {
  if (bundled_added_) return true;
  bundled_added_ = true;
  add_bundled_family(bundled_sans_faces());
  add_bundled_family(bundled_serif_faces());
  add_bundled_family(bundled_mono_faces());
  add_bundled_family(bundled_fallback_faces());
  add_bundled_family(bundled_scripture_faces());
  add_bundled_family(bundled_symbols_faces());
  add_bundled_family(bundled_arabic_faces());
  return faces_.count() != 0;
}

bool FontSet::add_web_font(const WebFontDescriptor& d, ConstByteView data, uint32_t* face_id) {
  if (d.family.empty() || faces_.count() >= kMaxFaces || web_font_bytes_ >= kMaxWebFontBytes) return false;
  UniquePointer<LoadedFont> loaded = UniquePointer<LoadedFont>::make(allocator_, allocator_);
  if (!loaded) [[unlikely]] return false;
  const uint64_t room = kMaxWebFontBytes - web_font_bytes_;
  if (!font_to_sfnt(data, &loaded->storage, room < kMaxSingleFontBytes ? room : kMaxSingleFontBytes)) return false;
  if (!loaded->font.parse(loaded->storage.view())) return false;
  loaded->read_layout();
  UniquePointer<Face> face = UniquePointer<Face>::make(allocator_, allocator_);
  if (!face || !face->family.assign(d.family)) [[unlikely]] return false;
  const FaceMetrics& fm = loaded->font.metrics();
  face->weight = face->weight_max = d.weight ? d.weight : fm.weight;
  face->style = d.style_from_file ? (fm.italic ? FontStyle::Italic : FontStyle::Normal) : d.style;
  face->stretch = face->stretch_max = d.stretch ? d.stretch : fm.stretch;
  for (const CodepointRange& r : d.ranges)
    if (!face->ranges.push_back(r)) [[unlikely]] return false;
  web_font_bytes_ += loaded->storage.size();
  face->loaded = static_cast<UniquePointer<LoadedFont>&&>(loaded);
  const uint32_t id = static_cast<uint32_t>(faces_.count());
  if (!add_face(static_cast<UniquePointer<Face>&&>(face))) return false;
  if (face_id) *face_id = id;
  return true;
}

void FontSet::LoadedFont::read_layout() {
  layout.parse(font.table(ot::tag('G', 'S', 'U', 'B')), font.table(ot::tag('G', 'P', 'O', 'S')), font.table(ot::tag('G', 'D', 'E', 'F')), font.glyph_count());
  layout.set_place(font.place());
}

TrueTypeFont* FontSet::load(uint32_t face_id) {
  LoadedFont* const loaded = loaded_font(face_id);
  return loaded ? &loaded->font : nullptr;
}

FontSet::LoadedFont* FontSet::loaded_font(uint32_t face_id) {
  if (face_id >= first_varied_ && face_id - first_varied_ < varied_.count()) return &varied_[face_id - first_varied_]->loaded;
  if (face_id >= faces_.count()) return nullptr;
  Face& f = *faces_[face_id];
  if (f.broken) return nullptr;
  if (f.pending) return nullptr;
  if (!f.loaded) {
    UniquePointer<LoadedFont> loaded = UniquePointer<LoadedFont>::make(allocator_, allocator_);
    if (!loaded || !f.bundled || !font_to_sfnt(f.bundled_data, &loaded->storage, kMaxSingleFontBytes) || !loaded->font.parse(loaded->storage.view())) {
      f.broken = true;
      return nullptr;
    }
    loaded->read_layout();
    f.loaded = static_cast<UniquePointer<LoadedFont>&&>(loaded);
  }
  return f.loaded.get();
}

void FontSet::forget_varied() {
  first_varied_ = first_varied_ + varied_.count() < (1u << 21) ? first_varied_ + static_cast<uint32_t>(varied_.count()) : kMaxFaces;   // (the glyph cache has 22 bits for a face)
  if (first_varied_ == kMaxFaces) cache_.clear();
  varied_.clear();
  ++generation_;   // (instances remember them)
}

uint32_t FontSet::varied_face(Instance& instance, uint32_t face_id, Fixed size) {
  if (face_id >= faces_.count()) return face_id;
  const TrueTypeFont* base = load(face_id);
  if (!base || base->axes().empty()) return face_id;
  for (const VariedUse& use : instance.varied.view())
    if (use.face == face_id && use.size == size) return use.varied;
  const Face& face = *faces_[face_id];
  List<FontVariation> settings(allocator_);
  const auto within = [](float v, float low, float high) { return v < low ? low : v > high ? high : v; };
  bool ok = settings.push_back({ot::tag('w', 'g', 'h', 't'), within(instance.weight, face.weight, face.weight_max)}) &&
            settings.push_back({ot::tag('w', 'd', 't', 'h'), within(instance.stretch, face.stretch, face.stretch_max)});
  if (face.style == FontStyle::Italic) ok = ok && settings.push_back({ot::tag('i', 't', 'a', 'l'), 1});
  if (face.style == FontStyle::Oblique) {
    const float slant = within(instance.style == FontStyle::Normal ? 0 : instance.slant, face.slant_min, face.slant_max);
    ok = ok && settings.push_back({ot::tag('s', 'l', 'n', 't'), -slant});   // (the axis counts the other way round)
  }
  if (instance.optical_sizing) ok = ok && settings.push_back({ot::tag('o', 'p', 's', 'z'), static_cast<float>(size) / kFixedOne});
  List<int16_t> place(allocator_);
  if (!ok || !settings.append(face.variations.view()) || !settings.append(instance.variations.view()) || !base->place_for(settings.view(), &place)) [[unlikely]] return face_id;
  uint32_t found = kNone;
  bool moved = false;
  for (const int16_t c : place.view()) moved = moved || c != 0;
  if (!moved) found = face_id;
  for (uint32_t i = 0; i < varied_.count() && found == kNone; ++i) {
    const Coordinates has = varied_[i]->loaded.font.place();
    bool same = varied_[i]->face == face_id && has.size() == place.count();
    for (uint64_t k = 0; k < place.count() && same; ++k) same = has[k] == place[k];
    if (same) found = first_varied_ + i;
  }
  if (found == kNone) {
    UniquePointer<VariedFace> varied = UniquePointer<VariedFace>::make(allocator_, allocator_);
    if (!varied) [[unlikely]] return face_id;
    const LoadedFont& from = *face.loaded;
    varied->face = face_id;
    varied->loaded.file = from.file;   // (the bytes stay where they are: with the face, which is there as long as this)
    if (!varied->loaded.font.parse(from.sfnt()) || !varied->loaded.font.set_place(place.view())) [[unlikely]] return face_id;
    varied->loaded.font.adjust(face.adjustment);
    varied->loaded.read_layout();
    found = first_varied_ + static_cast<uint32_t>(varied_.count());
    if (!varied_.push_back(util::move(varied))) [[unlikely]] return face_id;
  }
  (void)instance.varied.push_back({face_id, size, found});   // (without it, it is looked for again)
  return found;
}

const OpenTypeLayout::Plan* FontSet::plan_for(LoadedFont& loaded, const Face& face, const Instance& instance, bool spaced, ArrayView<const uint32_t> scripts, bool right_to_left) {
  List<FontFeature> features(allocator_);
  if (!features.append(face.features.view()) || !features.append((spaced ? instance.spaced_features : instance.features).view())) [[unlikely]] return nullptr;
  const uint32_t script = scripts.empty() ? 0 : scripts[0];
  for (const UniquePointer<LoadedFont::CachedPlan>& known : loaded.plans.view()) {
    bool same = known->script == script && known->right_to_left == right_to_left && known->features.count() == features.count();
    for (uint64_t i = 0; i < features.count() && same; ++i) same = known->features[i] == features[i];
    if (same) return &known->plan;
  }
  constexpr uint64_t kMostPlans = 32;
  if (loaded.plans.count() >= kMostPlans) loaded.plans.clear();
  UniquePointer<LoadedFont::CachedPlan> made = UniquePointer<LoadedFont::CachedPlan>::make(allocator_, allocator_);
  if (!made || !made->features.append(features.view()) || !loaded.layout.make_plan(scripts, right_to_left, features.view(), &made->plan)) [[unlikely]] return nullptr;
  made->script = script;
  made->right_to_left = right_to_left;
  const OpenTypeLayout::Plan* const plan = &made->plan;
  return loaded.plans.push_back(util::move(made)) ? plan : nullptr;
}

const TrueTypeFont* FontSet::font_of(uint32_t face) { return load(face); }

ConstByteView FontSet::sfnt_of(uint32_t face) {
  if (face >= first_varied_ && face - first_varied_ < varied_.count()) face = varied_[face - first_varied_]->face;
  return load(face) ? faces_[face]->loaded->sfnt() : ConstByteView();
}

bool FontSet::face_info(uint32_t face, FaceInfo* out) const {
  if (face >= first_varied_ && face - first_varied_ < varied_.count()) face = varied_[face - first_varied_]->face;
  if (face >= faces_.count()) return false;
  const Face& f = *faces_[face];
  out->family = f.family.view();
  out->weight = f.weight;
  out->style = f.style;
  out->stretch = f.stretch;
  out->bundled = f.bundled;
  return true;
}

bool FontSet::covers(const Face& face, uint32_t codepoint) const {
  if (face.ranges.count() == 0) return true;
  for (const CodepointRange& r : face.ranges.view())
    if (codepoint >= r.first && codepoint <= r.last) return true;
  return false;
}

// CSS Fonts 4 section 5.2 as a sort key (smaller is better): stretch distance first, then style, then weight.
uint64_t FontSet::rank(const Face& face, const Instance& instance) const {
  // (a face with a range has the value that is asked for if it lies in it, or the nearest end)
  const auto nearest = [](uint32_t want, uint32_t low, uint32_t high) { return want < low ? low : want > high ? high : want; };
  const uint32_t d = instance.stretch, s = nearest(d, face.stretch, face.stretch_max);
  const uint32_t stretch_key = d <= 100 ? (s <= d ? d - s : 1000 + (s - d)) : (s >= d ? s - d : 1000 + (d - s));
  uint32_t style_key;
  switch (instance.style) {
    case FontStyle::Italic: style_key = face.style == FontStyle::Italic ? 0 : face.style == FontStyle::Oblique ? 1 : 2; break;
    case FontStyle::Oblique: style_key = face.style == FontStyle::Oblique ? 0 : face.style == FontStyle::Italic ? 1 : 2; break;
    default: style_key = face.style == FontStyle::Normal ? 0 : face.style == FontStyle::Oblique ? 1 : 2; break;
  }
  const uint32_t wd = instance.weight, w = nearest(wd, face.weight, face.weight_max);
  uint32_t weight_key;
  if (wd >= 400 && wd <= 500) {
    if (w >= wd && w <= 500) weight_key = w - wd;
    else if (w < wd) weight_key = 1000 + (wd - w);
    else weight_key = 2000 + (w - 500);
  } else if (wd < 400) {
    weight_key = w <= wd ? wd - w : 1000 + (w - wd);
  } else {
    weight_key = w >= wd ? w - wd : 1000 + (wd - w);
  }
  return (uint64_t{stretch_key} << 40) | (uint64_t{style_key} << 32) | weight_key;
}

FontSet::Instance* FontSet::instance_at(uint32_t index) {
  Instance* instance = index < instances_.count() ? instances_[index].get() : &fallback_;
  if (instance->generation != generation_) rebuild_groups(*instance);
  return instance;
}

void FontSet::append_family_faces(Instance& instance, StringView family) {
  const uint32_t before = static_cast<uint32_t>(instance.group_faces.count());
  for (uint32_t i = 0; i < faces_.count(); ++i)
    if ((faces_[i]->web_index == kNone || faces_[i]->scope == instance.scope) && equals_ignore_case(faces_[i]->family.view(), family)) instance.group_faces.push_back(i);
  if (instance.group_faces.count() != before) instance.group_starts.push_back(before);
}

void FontSet::append_group(Instance& instance, StringView name) {
  StringView bundled;
  if (generic_keyword(name, &bundled)) {
    append_family_faces(instance, bundled);
    return;
  }
  const uint64_t before = instance.group_faces.count();
  append_family_faces(instance, name);  // a web font (or bundled family name) of exactly that name wins ...
  if (instance.group_faces.count() == before && alias_family(name, &bundled)) append_family_faces(instance, bundled);  // ... then the stand-ins
}

void FontSet::rebuild_groups(Instance& instance) {
  instance.group_faces.clear();
  instance.group_starts.clear();
  String name(allocator_);
  uint64_t pos = 0, count = 0;
  const StringView list = instance.families.view();
  while (count < kMaxFamilies && next_family(list, &pos, &name)) {
    ++count;
    append_group(instance, name.view());
  }
  append_family_faces(instance, generic_family_name(instance.default_generic));
  append_family_faces(instance, kSansName);
  append_family_faces(instance, kFallbackName);
  append_family_faces(instance, kScriptureName);
  append_family_faces(instance, kSymbolsName);
  append_family_faces(instance, kArabicName);
  instance.ascii_face.clear();
  instance.ascii_glyph.clear();
  for (uint32_t i = 0; i < 128; ++i) {
    instance.ascii_face.push_back(kUnresolved);
    instance.ascii_glyph.push_back(0);
  }
  instance.varied.clear();
  instance.generation = generation_;
}

bool FontSet::use_web_fonts(const SharedPointer<const WebFontList>& list) {
  if (list.get() == web_fonts_.get()) return true;
  while (faces_.count() != 0 && faces_[faces_.count() - 1]->web_index != kNone) faces_.remove_at(faces_.count() - 1);   // (they were added last)
  forget_varied();
  web_fonts_ = list;
  pending_faces_ = 0;
  asked_.clear();
  ++generation_;
  // (face numbers are given out anew: glyphs kept under the old ones, here and wherever the serial tells sets apart, are not theirs)
  cache_.clear();
  serial_ = __atomic_add_fetch(&g_next_serial, 1, __ATOMIC_RELAXED);
  if (!list) return true;
  bool ok = true;
  for (uint32_t i = 0; i < list->faces.count(); ++i) {
    const WebFontFace& web = *list->faces[i];
    if (web.failed) continue;
    UniquePointer<Face> face = UniquePointer<Face>::make(allocator_, allocator_);
    if (!face || !face->family.assign(web.family.view())) [[unlikely]] return false;
    face->weight = web.weight_min;
    face->weight_max = web.weight_max;
    face->style = web.style;
    face->stretch = web.stretch_min;
    face->stretch_max = web.stretch_max;
    face->web_index = i;
    face->scope = i < list->scopes.count() ? list->scopes[i] : uint16_t{0};
    for (const CodepointRange& r : web.ranges.view()) ok = face->ranges.push_back(r) && ok;
    ok = face->features.append(web.features.view()) && face->variations.append(web.variations.view()) && ok;
    face->adjustment = web.adjustment;
    face->slant_min = web.slant_min;
    face->slant_max = web.slant_max;
    if (web.file) {
      face->loaded = UniquePointer<LoadedFont>::make(allocator_, allocator_);
      if (!face->loaded) [[unlikely]] return false;
      face->loaded->file = web.file;
      if (!face->loaded->font.parse(web.file->sfnt.view())) [[unlikely]] continue;
      for (const FontAxis& axis : face->loaded->font.axes()) {
        const auto whole = [](float v, float most) { return static_cast<uint16_t>(v < 1 ? 1 : v > most ? most : v + 0.5f); };
        if (web.weight_auto && axis.tag == ot::tag('w', 'g', 'h', 't')) face->weight = whole(axis.min, 1000), face->weight_max = whole(axis.max, 1000);
        if (web.stretch_auto && axis.tag == ot::tag('w', 'd', 't', 'h')) face->stretch = whole(axis.min, 1000), face->stretch_max = whole(axis.max, 1000);
        if (web.style_auto && axis.tag == ot::tag('s', 'l', 'n', 't') && axis.min < axis.max) face->style = FontStyle::Oblique, face->slant_min = -axis.max, face->slant_max = -axis.min;
      }
      face->loaded->font.adjust(face->adjustment);
      face->loaded->read_layout();
    } else {
      face->pending = true;
      ++pending_faces_;
    }
    ok = add_face(static_cast<UniquePointer<Face>&&>(face)) && ok;
  }
  return ok;
}

bool FontSet::find_wanted(FontHandle font, StringView utf8, List<uint32_t>* wanted) {
  if (pending_faces_ == 0) return true;
  Instance& instance = *instance_at(font.instance);
  const uint32_t groups = static_cast<uint32_t>(instance.group_starts.count());
  uint64_t at = 0;
  while (at < utf8.size()) {
    const uint32_t cp = decode_utf8(utf8, &at);
    const uint64_t key = uint64_t{font.instance} << 32 | cp;
    if (asked_.contains(key)) continue;
    if (!asked_.put(key, 1)) [[unlikely]] return false;
    // Family after family, as when a glyph is looked for; in a family the faces from the best match on, until one is not loaded or has the character.
    bool settled = false;
    for (uint32_t g = 0; g < groups && !settled; ++g) {
      const uint32_t begin = instance.group_starts[g];
      const uint32_t end = g + 1 < groups ? instance.group_starts[g + 1] : static_cast<uint32_t>(instance.group_faces.count());
      uint32_t glyph = 0;
      const uint32_t real = pick(instance, begin, end, cp, &glyph);
      const uint64_t real_rank = real == kUnresolved ? UINT64_MAX : rank(*faces_[real], instance);
      uint32_t best = kUnresolved;
      uint64_t best_rank = real_rank;
      for (uint32_t i = begin; i < end; ++i) {
        const Face& f = *faces_[instance.group_faces[i]];
        if (!f.pending || !covers(f, cp)) continue;
        const uint64_t r = rank(f, instance);
        if (r > best_rank || (r == best_rank && best == kUnresolved && instance.group_faces[i] < real)) continue;   // (of faces that match as well, the last rule wins)
        best = f.web_index;
        best_rank = r;
      }
      if (best != kUnresolved) {
        bool known = false;
        for (const uint32_t w : wanted->view()) known = known || w == best;
        if (!known && !wanted->push_back(best)) [[unlikely]] return false;
      }
      settled = best != kUnresolved || real != kUnresolved;
    }
  }
  return true;
}

FontHandle FontSet::match(const FontQuery& q) {
  FontHandle handle;
  Fixed size = q.size;
  if (size < 0) size = 0;
  if (size > 16384 * kFixedOne) size = 16384 * kFixedOne;
  handle.size = size;
  const uint16_t weight = q.weight < 1 ? 1 : q.weight > 1000 ? 1000 : q.weight;
  const uint16_t stretch = q.stretch < 50 ? 50 : q.stretch > 200 ? 200 : q.stretch;
  const uint64_t h = hash_query(q, weight, stretch);
  auto same = [&](const Instance& i) {
    return i.weight == weight && i.style == q.style && i.stretch == stretch && i.default_generic == q.default_generic && i.scope == q.scope && i.kerning == q.kerning && i.optical_sizing == q.optical_sizing && i.slant == q.slant &&
           i.variant == q.variant && i.families.view().equals(q.families) && i.features_css.view().equals(q.features) && i.variations_css.view().equals(q.variations);
  };
  if (const uint32_t* found = instance_index_.find(h)) {
    if (same(*instances_[*found])) {
      handle.instance = *found;
      return handle;
    }
  }
  for (uint32_t i = 0; i < instances_.count(); ++i) {  // only reached for a hash collision or a new request
    if (same(*instances_[i])) {
      handle.instance = i;
      return handle;
    }
  }
  handle.instance = kFallbackInstance;
  if (instances_.count() >= kMaxInstances) return handle;
  UniquePointer<Instance> instance = UniquePointer<Instance>::make(allocator_, allocator_);
  if (!instance || !instance->families.assign(q.families)) return handle;
  instance->weight = weight;
  instance->style = q.style;
  instance->stretch = stretch;
  instance->default_generic = q.default_generic;
  instance->scope = q.scope;
  instance->kerning = q.kerning;
  instance->optical_sizing = q.optical_sizing;
  instance->slant = q.slant;
  instance->variant = q.variant;
  if (!instance->features_css.assign(q.features) || !instance->variations_css.assign(q.variations)) [[unlikely]] return handle;
  // What is on and off, in the order that counts: font-variant, what letter-spacing turns off, and last font-feature-settings. (A list that is none says nothing.)
  List<FontFeature>&plain = instance->features, &spaced = instance->spaced_features;
  bool ok = add_variant_features(q.variant, &plain) && (q.kerning == FontKerning::Auto || plain.push_back({ot::tag('k', 'e', 'r', 'n'), q.kerning == FontKerning::Normal}));
  ok = ok && spaced.append(plain.view());
  if (!(q.variant & variant::kCommonLigatures)) ok = ok && spaced.push_back({ot::tag('l', 'i', 'g', 'a'), 0}) && spaced.push_back({ot::tag('c', 'l', 'i', 'g'), 0});
  if (!ok) [[unlikely]] return handle;
  (void)parse_feature_settings(q.features, &plain);
  (void)parse_feature_settings(q.features, &spaced);
  (void)parse_variation_settings(q.variations, &instance->variations);
  const uint32_t index = static_cast<uint32_t>(instances_.count());
  if (!instances_.push_back(static_cast<UniquePointer<Instance>&&>(instance))) return handle;
  instance_index_.put(h, index);
  handle.instance = index;
  return handle;
}

uint32_t FontSet::pick(const Instance& instance, uint32_t begin, uint32_t end, uint32_t codepoint, uint32_t* glyph) {
  uint32_t best = kUnresolved;
  uint64_t best_rank = 0;
  for (uint32_t i = begin; i < end; ++i) {
    const uint32_t id = instance.group_faces[i];
    const Face& f = *faces_[id];
    if (f.broken || !covers(f, codepoint)) continue;
    const uint64_t r = rank(f, instance);
    if (best != kUnresolved && (f.web_index == kNone ? r >= best_rank : r > best_rank)) continue;   // (of web fonts that match as well, the last rule wins)
    const TrueTypeFont* tt = load(id);
    if (!tt) continue;
    const uint32_t g = tt->glyph_for_codepoint(codepoint);
    if (!g) continue;
    best = id;
    best_rank = r;
    *glyph = g;
  }
  return best;
}

uint32_t FontSet::resolve(Instance& instance, uint32_t codepoint, uint32_t* glyph) {
  const bool ascii = codepoint < 128 && instance.ascii_face.count() == 128 && instance.ascii_glyph.count() == 128;
  if (ascii && instance.ascii_face[codepoint] != kUnresolved) {
    *glyph = instance.ascii_glyph[codepoint];
    return instance.ascii_face[codepoint];
  }
  uint32_t face = kUnresolved;
  const uint32_t groups = static_cast<uint32_t>(instance.group_starts.count());
  for (uint32_t g = 0; g < groups && face == kUnresolved; ++g) {
    const uint32_t begin = instance.group_starts[g];
    const uint32_t end = g + 1 < groups ? instance.group_starts[g + 1] : static_cast<uint32_t>(instance.group_faces.count());
    face = pick(instance, begin, end, codepoint, glyph);
  }
  if (face == kUnresolved) {
    if (codepoint >= 0x20 && codepoint < 0x7F) {
      face = kFaceBitmap;
      *glyph = codepoint;
    } else {
      face = kFaceTofu;
      *glyph = codepoint;
    }
  }
  if (ascii) {
    instance.ascii_face[codepoint] = face;
    instance.ascii_glyph[codepoint] = *glyph;
  }
  return face;
}

uint32_t FontSet::primary_face(Instance& instance) {
  const uint32_t groups = static_cast<uint32_t>(instance.group_starts.count());
  for (uint32_t g = 0; g < groups; ++g) {
    const uint32_t begin = instance.group_starts[g];
    const uint32_t end = g + 1 < groups ? instance.group_starts[g + 1] : static_cast<uint32_t>(instance.group_faces.count());
    uint32_t best = kUnresolved;
    uint64_t best_rank = 0;
    for (uint32_t i = begin; i < end; ++i) {
      const uint32_t id = instance.group_faces[i];
      const Face& f = *faces_[id];
      if (f.broken || !covers(f, ' ')) continue;
      const uint64_t r = rank(f, instance);
      if (best != kUnresolved && (f.web_index == kNone ? r >= best_rank : r > best_rank)) continue;   // (of web fonts that match as well, the last rule wins)
      if (!load(id)) continue;
      best = id;
      best_rank = r;
    }
    if (best != kUnresolved) return best;
  }
  return kUnresolved;
}

ScaledMetrics FontSet::metrics(FontHandle font) {
  if (varied_.count() >= kMaxVariedFaces) forget_varied();
  Instance* instance = instance_at(font.instance);
  const uint32_t face = primary_face(*instance);
  if (face != kUnresolved) {
    const TrueTypeFont* varied = load(varied_face(*instance, face, font.size));
    return (varied ? varied : load(face))->scaled_metrics(font.size);
  }
  ScaledMetrics m;  // the console font: 12 rows above the baseline, 4 below, 8x16 cell
  m.ascent = font.size * 3 / 4;
  m.descent = font.size / 4;
  m.x_height = font.size / 2;
  m.cap_height = font.size * 11 / 16;
  m.zero_advance = font.size / 2;
  return m;
}

const GlyphBitmap* FontSet::special_bitmap(const GlyphKey& key, uint32_t codepoint, Fixed size) {
  GlyphBitmap bitmap(allocator_);
  const bool ok = key.face == kSpecialFaceKey ? render_console_glyph(codepoint, size, allocator_, &bitmap) : render_tofu(size, &bitmap);
  if (!ok) return nullptr;
  return cache_.insert(key, static_cast<GlyphBitmap&&>(bitmap));
}

const GlyphBitmap* FontSet::glyph_bitmap(FontHandle font, uint32_t face, uint32_t glyph, uint32_t subpixel) {
  if (font.size <= 0) return nullptr;
  GlyphKey key;
  key.size = font.size;
  if (face == kFaceBitmap || face == kFaceTofu) {
    key.face = face == kFaceBitmap ? kSpecialFaceKey : kSpecialFaceKey + 1;
    key.glyph = face == kFaceBitmap ? (glyph & 0x7F) : 0;
    key.subpixel = 0;
    if (const GlyphBitmap* hit = cache_.find(key)) return hit;
    return special_bitmap(key, glyph, font.size);
  }
  key.face = face;
  key.glyph = glyph;
  key.subpixel = subpixel & 3;
  if (const GlyphBitmap* hit = cache_.find(key)) return hit;
  const TrueTypeFont* tt = load(face);
  if (!tt) return nullptr;
  GlyphBitmap bitmap(allocator_);
  if (!rasterize_glyph(*tt, glyph, font.size, key.subpixel, allocator_, &bitmap)) return nullptr;
  return cache_.insert(key, static_cast<GlyphBitmap&&>(bitmap));
}

}  // namespace font
