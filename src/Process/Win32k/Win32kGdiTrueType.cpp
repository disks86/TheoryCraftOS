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

// The TrueType font provider of GDI: matches Windows face names to the system's font faces (src/Font through windowsabi::IFontService), scales metrics,
// rasterises coverage bitmaps and gives GetGlyphOutline its TrueType outlines and GetFontData its sfnt tables. Without a font service (the host unit tests
// of the GDI module) match() answers false and GDI keeps the built-in 8x16 bitmap font.
#include "Process/Win32k/Win32kGdiInternal.hpp"
#include "Process/WindowsFonts.hpp"
#include "Utility/String.hpp"

namespace process::win32k::gdi {

namespace {

using namespace process::windowsabi;

constexpr uint32_t kMaxFaceName = 64;

char lower_ascii(char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; }

bool text_equals(const char* a, const char* b) {
  while (*a && *b) {
    if (lower_ascii(*a) != lower_ascii(*b)) return false;
    ++a;
    ++b;
  }
  return *a == *b;
}

bool name_in(const char* name, const char* const* list, uint32_t count) {
  for (uint32_t i = 0; i < count; ++i) if (text_equals(name, list[i])) return true;
  return false;
}

// The Windows face names that the bundled fonts stand in for (the same families as src/Font/FontSet.cpp's CSS aliases, with the GDI stock and system names).
const char* bundled_family_for(const char* requested, uint8_t charset) {
  static const char* const kSans[] = {"system", "default gui font", "ms sans serif", "ms shell dlg", "ms shell dlg 2", "microsoft sans serif", "arial",
                                      "helvetica", "helvetica neue", "verdana", "tahoma", "segoe ui", "roboto", "open sans", "liberation sans", "noto sans",
                                      "inter", "lucida grande", "trebuchet ms", "dejavu sans", "ubuntu", "cantarell", "oxygen", "fira sans", "droid sans",
                                      "arimo", "sans", "sans-serif", "system-ui", "ui-sans-serif", "ui-rounded", "cursive", "fantasy"};
  static const char* const kSerif[] = {"times new roman", "times", "georgia", "liberation serif", "noto serif", "palatino", "palatino linotype",
                                       "book antiqua", "garamond", "cambria", "dejavu serif", "tinos", "droid serif", "serif", "ui-serif", "fangsong", "math"};
  static const char* const kMono[] = {"terminal", "fixedsys", "courier", "courier new", "consolas", "lucida console", "monospace", "mono",
                                      "liberation mono", "dejavu sans mono", "noto sans mono", "fira code", "fira mono", "source code pro",
                                      "ubuntu mono", "cousine", "jetbrains mono", "droid sans mono", "menlo", "monaco", "sf mono", "ui-monospace"};
  if (name_in(requested, kSans, sizeof(kSans) / sizeof(kSans[0]))) return "TCOS Sans";
  if (name_in(requested, kSerif, sizeof(kSerif) / sizeof(kSerif[0]))) return "TCOS Serif";
  if (name_in(requested, kMono, sizeof(kMono) / sizeof(kMono[0]))) return "TCOS Mono";
  if (charset == 2) return "TCOS Symbols";       // SYMBOL_CHARSET
  if (charset == 178) return "TCOS Arabic";       // ARABIC_CHARSET
  return "TCOS Sans";      // the Windows default when no named family exists
}

bool invisible_character(char32_t ch) {
  return ch < 0x20 || (ch >= 0x7F && ch <= 0x9F) || ch == 0xAD || (ch >= 0x200B && ch <= 0x200F) || (ch >= 0x2028 && ch <= 0x202E) ||
         (ch >= 0x2060 && ch <= 0x2064) || ch == 0xFEFF;
}

uint32_t le32_at(ConstByteView bytes, uint64_t at) {
  return uint32_t(bytes[at]) | uint32_t(bytes[at + 1]) << 8 | uint32_t(bytes[at + 2]) << 16 | uint32_t(bytes[at + 3]) << 24;
}
uint32_t be16_at(const uint8_t* bytes, uint64_t at) { return uint32_t(bytes[at]) << 8 | uint32_t(bytes[at + 1]); }
uint32_t be32_at(const uint8_t* bytes, uint64_t at) {
  return uint32_t(bytes[at]) << 24 | uint32_t(bytes[at + 1]) << 16 | uint32_t(bytes[at + 2]) << 8 | uint32_t(bytes[at + 3]);
}

// A face as the provider keeps it (the system's faces change only when a program adds one, when face_count() grows).
struct FaceEntry {
  uint32_t face = 0;
  char family[kMaxFaceName] = {};
  uint32_t units_per_em = 1000;
  int32_t ascent = 0, descent = 0, line_gap = 0;
  uint16_t weight = 400;
  bool italic = false, mono = false;
};

int32_t scale_px(int32_t units, int32_t em, uint32_t units_per_em) {
  if (units_per_em == 0) units_per_em = 1000;
  const int64_t n = int64_t{units} * em;
  const int64_t half = units_per_em / 2;
  const int64_t r = n >= 0 ? (n + half) / units_per_em : -((-n + half) / units_per_em);
  return clamp_i32(r);
}

int32_t em_size(const FaceEntry& e, int32_t pixel_height) {
  const int32_t line = e.ascent + e.descent > 0 ? e.ascent + e.descent : 1000;
  const uint32_t upem = e.units_per_em ? e.units_per_em : 1000;
  int64_t em = (int64_t{pixel_height} * upem + line / 2) / line;
  if (em < 1) em = 1;
  if (em > 4096) em = 4096;
  return int32_t(em);
}

class TrueTypeFontProvider final : public IGdiFontProvider {
 public:
  explicit TrueTypeFontProvider(allocators::IAllocator& allocator)
      : a_(allocator), faces_(allocator), bitmap_(allocator), contour_ends_(allocator), points_(allocator) {}

  bool match(const GdiFontRequest& request, uint32_t* face) override {
    if (!face) return false;
    IFontService* svc = font_service();
    if (!svc || !ensure_cache(svc) || faces_.count() == 0) return false;
    char requested[kMaxFaceName] = {};
    uint64_t n = 0;
    for (char16_t ch : request.face) {
      if (ch == 0 || n + 1 >= kMaxFaceName) break;
      requested[n++] = ch < 128 ? lower_ascii(char(uint8_t(ch))) : '?';
    }
    while (n > 0 && requested[n - 1] == ' ') requested[--n] = 0;
    uint64_t start = 0;
    while (start < n && requested[start] == ' ') ++start;
    if (start > 0) {
      for (uint64_t i = start; i <= n; ++i) requested[i - start] = requested[i];
      n -= start;
    }
    const char* family = nullptr;
    if (requested[0] && find_family(requested)) family = requested;
    if (!family) {
      const char* alias = bundled_family_for(requested, request.charset);
      if (find_family(alias)) family = alias;
    }
    if (!family && find_family("TCOS Sans")) family = "TCOS Sans";
    if (!family) {
      // (a face list with no bundled family: use the first face)
      *face = faces_[0].face;
      return true;
    }
    int64_t best_score = 0;
    bool found = false;
    uint32_t best = 0;
    const uint32_t want_weight = request.weight <= 0 ? 400 : uint32_t(request.weight);
    const bool want_fixed = (request.pitch_family & 3) == 1;
    for (const FaceEntry& e : faces_.view()) {
      if (!text_equals(e.family, family)) continue;
      int64_t score = 0;
      if (e.italic != request.italic) score += 10000;
      const int64_t weight = int64_t(e.weight) - int64_t(want_weight);
      score += weight < 0 ? -weight : weight;
      if (want_fixed && !e.mono) score += 3000;
      if (!found || score < best_score) {
        found = true;
        best_score = score;
        best = e.face;
      }
    }
    if (!found) return false;
    *face = best;
    return true;
  }

  bool metrics(uint32_t face, int32_t pixel_height, GdiFontMetrics* out) override {
    if (!out || pixel_height <= 0) return false;
    IFontService* svc = font_service();
    if (!svc || !ensure_cache(svc)) return false;
    const FaceEntry* e = entry(face);
    if (!e) return false;
    const uint32_t upem = e->units_per_em ? e->units_per_em : 1000;
    const int32_t em = em_size(*e, pixel_height);
    int32_t ascent = scale_px(e->ascent, em, upem);
    if (ascent < 1) ascent = 1;
    if (ascent >= pixel_height) ascent = pixel_height - 1;
    out->ascent = ascent;
    out->descent = pixel_height - ascent;
    int32_t leading = scale_px(e->line_gap, em, upem);
    out->internal_leading = leading > 0 ? leading : 0;
    out->external_leading = 0;
    out->fixed_pitch = e->mono;
    uint32_t glyph = 0;
    svc->map_codepoint(face, e->mono ? '0' : 'x', &glyph);
    FontGlyphBox box;
    int32_t ave = 0, max_width = 0;
    if (glyph && svc->glyph_box(face, glyph, &box)) ave = scale_px(box.advance, em, upem);
    if (ave <= 0) {
      glyph = 0;
      if (svc->map_codepoint(face, e->mono ? 'M' : 'A', &glyph) && glyph && svc->glyph_box(face, glyph, &box)) ave = scale_px(box.advance, em, upem);
    }
    max_width = ave;
    if (!e->mono) {
      uint32_t wide = 0;
      if (svc->map_codepoint(face, 'W', &wide) && wide && svc->glyph_box(face, wide, &box)) {
        const int32_t w = scale_px(box.advance, em, upem);
        if (w > max_width) max_width = w;
      }
    }
    if (ave <= 0) ave = pixel_height / 2;
    if (ave < 1) ave = 1;
    out->ave_width = ave;
    out->max_width = max_width > 0 ? max_width : ave;
    return true;
  }

  bool glyph(uint32_t face, int32_t pixel_height, char32_t character, GdiGlyph* out) override {
    if (!out) return false;
    out->advance = 0;
    out->left = out->top = out->width = out->height = 0;
    out->coverage = ConstByteView();
    if (pixel_height <= 0) return false;
    IFontService* svc = font_service();
    if (!svc || !ensure_cache(svc)) return false;
    const FaceEntry* e = entry(face);
    if (!e) return false;
    if (invisible_character(character)) return true;
    uint32_t glyph = 0;
    if (!svc->map_codepoint(face, uint32_t(character), &glyph)) return false;
    const uint32_t upem = e->units_per_em ? e->units_per_em : 1000;
    const int32_t em = em_size(*e, pixel_height);
    FontGlyphBox box;
    if (svc->glyph_box(face, glyph, &box)) out->advance = scale_px(box.advance, em, upem);
    if (character == ' ' || character == 0xA0) return true;      // (no ink; the glyph advances)
    bitmap_.pixels.clear();
    if (!svc->rasterize(face, glyph, em * 64, 0, &bitmap_)) return false;
    out->left = bitmap_.left;
    out->top = bitmap_.top;
    out->width = int32_t(bitmap_.width);
    out->height = int32_t(bitmap_.height);
    out->coverage = bitmap_.pixels.view();
    return true;
  }

  bool outline(uint32_t face, int32_t pixel_height, char32_t character, IGdiOutlineSink* sink) override {
    if (!sink || pixel_height <= 0) return false;
    IFontService* svc = font_service();
    if (!svc || !ensure_cache(svc)) return false;
    const FaceEntry* e = entry(face);
    if (!e) return false;
    if (invisible_character(character)) return true;
    uint32_t glyph = 0;
    if (!svc->map_codepoint(face, uint32_t(character), &glyph)) return false;
    contour_ends_.clear();
    points_.clear();
    if (!svc->outline(face, glyph, &contour_ends_, &points_)) return false;
    const ConstByteView ends = contour_ends_.view();
    const ConstByteView pts = points_.view();
    const uint64_t point_count = pts.size() / 12;
    const uint32_t upem = e->units_per_em ? e->units_per_em : 1000;
    const int32_t em = em_size(*e, pixel_height);
    uint64_t end_index = 0;
    uint32_t next_end = ends.size() >= 4 ? le32_at(ends, 0) : 0xFFFFFFFFu;
    for (uint64_t i = 0; i < point_count; ++i) {
      const int32_t px = scale_px(int32_t(le32_at(pts, i * 12)), em, upem);
      const int32_t py = scale_px(int32_t(le32_at(pts, i * 12 + 4)), em, upem);
      const bool on_curve = le32_at(pts, i * 12 + 8) != 0;
      if (!sink->point(px, py, on_curve)) return false;
      if (i == next_end) {
        if (!sink->contour_end()) return false;
        ++end_index;
        const uint64_t at = end_index * 4;
        next_end = at + 4 <= ends.size() ? le32_at(ends, at) : 0xFFFFFFFFu;
      }
    }
    return true;
  }

  int64_t font_data(uint32_t face, uint32_t table, uint32_t offset, ByteView out) override {
    IFontService* svc = font_service();
    if (!svc || !ensure_cache(svc) || !entry(face)) return -1;
    uint64_t total = 0, copied = 0;
    if (table == 0) {
      if (!svc->font_data(face, offset, out, &total, &copied)) return -1;
      if (out.empty()) return offset < total ? int64_t(total - offset) : 0;
      return int64_t(copied);
    }
    uint8_t header[12] = {};
    if (!svc->font_data(face, 0, ByteView(header, 12), &total, &copied) || copied < 12 || total < 12) return -1;
    const uint32_t tables = be16_at(header, 4);
    if (tables > 4096 || 12ull + uint64_t{tables} * 16 > total) return -1;
    uint64_t table_offset = 0, table_length = 0;
    bool found = false;
    for (uint32_t i = 0; i < tables; ++i) {
      uint8_t record[16] = {};
      uint64_t record_copied = 0;
      if (!svc->font_data(face, 12 + uint64_t{i} * 16, ByteView(record, 16), &total, &record_copied) || record_copied < 16) return -1;
      if (be32_at(record, 0) != table) continue;
      table_offset = be32_at(record, 8);
      table_length = be32_at(record, 12);
      found = true;
      break;
    }
    if (!found || table_offset > total || table_length > total - table_offset) return -1;
    if (offset >= table_length) return 0;
    const uint64_t available = table_length - offset;
    if (out.empty()) return int64_t(available);
    const uint64_t n = out.size() < available ? out.size() : available;
    uint64_t table_copied = 0;
    if (!svc->font_data(face, table_offset + offset, out.first(n), &total, &table_copied)) return -1;
    return int64_t(table_copied);
  }

 private:
  bool ensure_cache(IFontService* svc) {
    const uint32_t count = svc->face_count();
    if (service_ == svc && cached_count_ == count && faces_.count() == count) return true;
    service_ = svc;
    cached_count_ = count;
    faces_.clear();
    if (!faces_.reserve(count)) return false;
    for (uint32_t i = 0; i < count; ++i) {
      FaceEntry e;
      e.face = i;
      FontFaceInfo info;
      if (svc->face_info(i, &info)) {
        e.units_per_em = info.units_per_em ? info.units_per_em : 1000;
        e.ascent = info.ascent;
        e.descent = info.descent;
        e.line_gap = info.line_gap;
        e.weight = info.weight;
        e.italic = info.italic;
        e.mono = info.monospaced;
      }
      String family(a_);
      if (svc->face_string(i, 0, &family)) {
        const StringView text = family.view();
        const uint64_t n = text.size() < kMaxFaceName - 1 ? text.size() : kMaxFaceName - 1;
        for (uint64_t k = 0; k < n; ++k) e.family[k] = lower_ascii(text[k]);
        e.family[n] = 0;
      }
      if (!faces_.push_back(e)) return false;
    }
    return true;
  }
  bool find_family(const char* family) const {
    for (const FaceEntry& e : faces_.view()) if (text_equals(e.family, family)) return true;
    return false;
  }
  const FaceEntry* entry(uint32_t face) const {
    if (face < faces_.count() && faces_[face].face == face) return &faces_[face];
    for (const FaceEntry& e : faces_.view()) if (e.face == face) return &e;
    return nullptr;
  }

  allocators::IAllocator& a_;
  IFontService* service_ = nullptr;
  uint32_t cached_count_ = 0xFFFFFFFFu;
  List<FaceEntry> faces_;
  FontBitmap bitmap_;
  ByteBuffer contour_ends_, points_;
};

}  // namespace

namespace {

alignas(TrueTypeFontProvider) unsigned char g_font_provider_storage[sizeof(TrueTypeFontProvider)];
TrueTypeFontProvider* g_font_provider_instance = nullptr;

}  // namespace

void install_font_provider() {
  if (g_font_provider_instance) return;
  allocators::IAllocator* a = alloc();
  if (!a) return;
  g_font_provider_instance = new (g_font_provider_storage) TrueTypeFontProvider(*a);
  set_font_provider(g_font_provider_instance);
}

void shutdown_font_provider() {
  if (!g_font_provider_instance) return;
  set_font_provider(nullptr);
  g_font_provider_instance->~TrueTypeFontProvider();
  g_font_provider_instance = nullptr;
}

}  // namespace process::win32k::gdi
