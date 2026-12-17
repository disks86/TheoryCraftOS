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
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Font/Bidi.hpp"
#include "Font/BundledFonts.hpp"
#include "Font/FontFeatures.hpp"
#include "Font/FontTypes.hpp"
#include "Font/GlyphCache.hpp"
#include "Font/OpenTypeLayout.hpp"
#include "Font/Shaper.hpp"
#include "Font/TrueType.hpp"
#include "Font/WebFonts.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

// The font system the layout and paint code talk to.
//
//   font::FontSet fonts(allocator);
//   fonts.add_bundled_fonts();                       // once; web fonts: fonts.add_web_font(...)
//
//   font::FontQuery q;                               // from the computed style
//   q.families = "\"Helvetica Neue\", Arial, sans-serif";
//   q.weight = 700; q.size = font::fixed_from_px(16);
//   font::FontHandle f = fonts.match(q);             // cheap: cached per distinct (families, weight, style, stretch)
//
//   font::ScaledMetrics m = fonts.metrics(f);        // ascent / descent / line gap / ex / ch
//   font::Fixed w = fonts.measure(f, "Hello");       // width in 1/64 px
//   font::GlyphRun run(allocator);
//   fonts.shape(f, text, opts, &run);                // glyphs + advances, for painting and caret mapping
//   for (auto& g : run.glyphs.view()) {
//     const font::GlyphBitmap* b = fonts.glyph_bitmap(f, g.face, g.glyph, 0);   // A8 coverage, blit at pen + (left, -top)
//     pen += g.advance;
//   }
//
// Font choice follows CSS Fonts 4: the family list is walked in order; for each family the face with the closest
// stretch, then style, then weight is chosen among those whose unicode-range includes the character and that
// really have a glyph for it ("per-codepoint fallback"). After the listed families come the generic family the
// query names, the bundled sans, the bundled wide-coverage fallback, then the 8x16 console bitmap font (printable
// ASCII only) and finally a "tofu" box, so every character gets some glyph.
//
// A variable font is one face to choose, and another one to draw with for every place in its design space that text asks for (its weight, width and slant, its size
// for an optical size axis, font-variation-settings): those get numbers of their own, which glyphs are kept under like any other face's.
//
// Thread safety: none. A FontSet belongs to the thread that lays out and paints (the browser guards it like the
// rest of the page state).
namespace font {

enum class GenericFamily : uint8_t { Serif, SansSerif, Monospace };

// Parses a CSS unicode-range value ("U+0000-00FF, U+0131, U+4??") and appends the intervals. False on a syntax
// error (what was parsed so far stays in `out`) or if memory ran out.
bool parse_unicode_range(StringView css, List<CodepointRange>* out);

struct FontQuery {
  StringView families;                                  // the CSS font-family value: comma separated, names may be quoted
  uint16_t weight = 400;                                // 1..1000
  FontStyle style = FontStyle::Normal;
  uint16_t stretch = 100;                               // percent: 50 ultra-condensed .. 100 normal .. 200 ultra-expanded
  Fixed size = 16 * kFixedOne;                          // computed font-size in px
  GenericFamily default_generic = GenericFamily::Serif; // used when no listed family exists (the UA's standard font)
  uint16_t scope = 0;                                    // whose web fonts it can be drawn with (WebFontList::scopes)
  FontKerning kerning = FontKerning::Auto;              // font-kerning
  bool optical_sizing = true;                           // font-optical-sizing: auto
  int16_t slant = 14;                                   // of an oblique style, in degrees: what a variable font that can lean leans
  uint32_t variant = 0;                                 // font-variant: the bits of font::variant
  StringView features, variations;                      // font-feature-settings, font-variation-settings as written
};

// A resolved font at a size: what layout holds per text style. Plain data, freely copied.
struct FontHandle {
  uint32_t instance = 0;
  Fixed size = 16 * kFixedOne;
};

struct WebFontDescriptor {
  StringView family;                          // the @font-face font-family name
  uint16_t weight = 0;                        // 0: take it from the file (OS/2)
  FontStyle style = FontStyle::Normal;
  bool style_from_file = false;               // true: normal/italic from the file's flags
  uint16_t stretch = 0;                       // 0: take it from the file
  ArrayView<const CodepointRange> ranges;     // empty: all of Unicode
};

struct FaceInfo {
  StringView family;
  uint16_t weight = 400;
  FontStyle style = FontStyle::Normal;
  uint16_t stretch = 100;
  bool bundled = false;
};

class FontSet {
 public:
  static constexpr uint32_t kFaceBitmap = 0xFFFFFFFEu;  // ShapedGlyph::face for the Font8x16 console font
  static constexpr uint32_t kFaceTofu = 0xFFFFFFFFu;    // ... for the "no glyph" box
  static constexpr uint32_t kFaceNone = 0xFFFFFFFCu;    // ... for a character that another glyph shows (the alef of a lam-alef): nothing to draw
  static constexpr uint32_t kMaxFaces = 4096;
  static constexpr uint64_t kMaxWebFontBytes = 32ull * 1024 * 1024;  // all web fonts together (decoded)
  static constexpr uint64_t kMaxSingleFontBytes = 8ull * 1024 * 1024;
  static constexpr uint32_t kMaxInstances = 2048;
  static constexpr uint32_t kMaxVariedFaces = 256;

  explicit FontSet(allocators::IAllocator& allocator, GlyphCacheLimits cache_limits = GlyphCacheLimits());
  // A number no other FontSet of this run has had (face numbers mean something only within one FontSet): to tell their glyphs apart where they are kept together.
  uint64_t serial() const { return serial_; }
  FontSet(const FontSet&) = delete;
  FontSet& operator=(const FontSet&) = delete;

  // Registers the embedded sans, serif, mono and fallback faces (decoded and parsed lazily on first use).
  // Calling it twice does nothing the second time.
  bool add_bundled_fonts();

  // Registers a downloaded @font-face font (TrueType or CFF outlines; in a TrueType or OpenType file, a
  // collection, WOFF or WOFF2). The bytes are decoded and validated now and copied; false if they are not a usable font
  // or limits are hit, in which case the @font-face should be treated as failed. Names and styles match
  // case-insensitively. Handles from match() stay valid and pick up the new face on their next use.
  bool add_web_font(const WebFontDescriptor& descriptor, ConstByteView data, uint32_t* face_id = nullptr);

  // The fonts of the page that is measured or painted: they take the place of the ones of the last call (null: none). The same list again costs nothing. A face whose
  // file is not loaded yet, or could not be, draws nothing: the next family of the list stands in. Handles stay valid. Not for a set that add_web_font() is used on.
  // False if memory ran out (some of the fonts are then missing).
  bool use_web_fonts(const SharedPointer<const WebFontList>& list);
  // The faces of that list which `utf8` in this font would be drawn with, and which are not loaded yet: their numbers are added to `wanted` (each once).
  // False if memory ran out.
  bool find_wanted(FontHandle font, StringView utf8, List<uint32_t>* wanted);

  // Resolves a CSS font request to a handle. Never fails; if too many distinct requests were made, the oldest
  // shared handle (plain sans-serif) is returned. Matching is cached.
  FontHandle match(const FontQuery& query);

  // Metrics of the first available font of the handle's family list (or of the console font when there is none).
  ScaledMetrics metrics(FontHandle font);

  // Width of `utf8` in 1/64 px, exactly the sum of the advances shape() yields.
  Fixed measure(FontHandle font, StringView utf8, const ShapeOptions& options = ShapeOptions());
  // Shapes `utf8` into `run` (cleared first). False only if memory ran out.
  bool shape(FontHandle font, StringView utf8, const ShapeOptions& options, GlyphRun* run);

  // The A8 coverage bitmap of a glyph from a ShapedGlyph, at the handle's size, `subpixel` (0..3) quarters of a
  // pixel to the right. Cached in a bounded LRU; the pointer is valid until the next call of this function.
  // nullptr for a missing glyph or when memory ran out.
  const GlyphBitmap* glyph_bitmap(FontHandle font, uint32_t face, uint32_t glyph, uint32_t subpixel = 0);

  // The parsed font of a face id (loads it if needed); nullptr for the special faces or a broken font.
  const TrueTypeFont* font_of(uint32_t face);
  // The sfnt file of a face (decoded if it was bundled as WOFF), valid for the life of the FontSet; empty for a special or broken face.
  ConstByteView sfnt_of(uint32_t face);
  bool face_info(uint32_t face, FaceInfo* out) const;
  uint32_t face_count() const { return static_cast<uint32_t>(faces_.count()); }

  GlyphCache& glyph_cache() { return cache_; }

 private:
  static constexpr uint32_t kUnresolved = 0xFFFFFFFDu;
  static constexpr uint32_t kNone = 0xFFFFFFFFu;
  struct LoadedFont {
    explicit LoadedFont(allocators::IAllocator& a) : storage(a), font(a), layout(a), plans(a) {}
    ByteBuffer storage;                     // the sfnt; `font` views into it ...
    SharedPointer<const WebFontFile> file;  // ... or the page's file it is in
    ConstByteView sfnt() const { return file ? file->sfnt.view() : storage.view(); }
    TrueTypeFont font;
    OpenTypeLayout layout;  // (views into `storage` too)
    struct CachedPlan {
      explicit CachedPlan(allocators::IAllocator& a) : features(a), plan(a) {}
      uint32_t script = 0;
      bool right_to_left = false;
      List<FontFeature> features;
      OpenTypeLayout::Plan plan;
    };
    List<UniquePointer<CachedPlan>> plans;   // the lookups for each script and set of features it was used with
    void read_layout();
  };
  struct Face {
    explicit Face(allocators::IAllocator& a) : family(a), ranges(a), features(a), variations(a) {}
    String family;
    uint16_t weight = 400, weight_max = 400;    // (a web font can serve a range of weights and widths; the others: both the same)
    FontStyle style = FontStyle::Normal;
    uint16_t stretch = 100, stretch_max = 100;
    bool bundled = false;
    bool pending = false;        // declared by the page, its file not loaded: passed over when a glyph is looked for
    uint32_t web_index = kNone;  // its place in the list of use_web_fonts()
    uint16_t scope = 0;           // ... and whose it is
    ConstByteView bundled_data;
    List<CodepointRange> ranges;
    List<FontFeature> features;
    List<FontVariation> variations;
    FontAdjustment adjustment;
    float slant_min = 14, slant_max = 14;
    UniquePointer<LoadedFont> loaded;
    bool broken = false;
  };
  // A variable font at a place in its design space.
  struct VariedFace {
    explicit VariedFace(allocators::IAllocator& a) : loaded(a) {}
    uint32_t face = 0;   // the one it is a variation of
    LoadedFont loaded;
  };
  struct VariedUse {
    uint32_t face = 0;
    Fixed size = 0;
    uint32_t varied = 0;
  };
  struct Instance {
    explicit Instance(allocators::IAllocator& a)
        : families(a), features_css(a), variations_css(a), features(a), spaced_features(a), variations(a), varied(a), group_faces(a), group_starts(a), ascii_face(a), ascii_glyph(a) {}
    String families;
    uint16_t weight = 400;
    FontStyle style = FontStyle::Normal;
    uint16_t stretch = 100;
    GenericFamily default_generic = GenericFamily::Serif;
    uint16_t scope = 0;
    FontKerning kerning = FontKerning::Auto;
    bool optical_sizing = true;
    int16_t slant = 14;
    uint32_t variant = 0;
    String features_css, variations_css;
    List<FontFeature> features, spaced_features;   // what they come to; with letter-spacing, letters are not drawn together
    List<FontVariation> variations;
    List<VariedUse> varied;                        // the variable fonts it was drawn with
    uint32_t generation = 0xFFFFFFFFu;  // of the face list the groups were built from
    List<uint32_t> group_faces;         // face ids, family group after family group
    List<uint32_t> group_starts;        // index into group_faces where each group begins (the last group ends at count())
    List<uint32_t> ascii_face;          // per-ASCII code point cache of the chosen face (kUnresolved when not known yet)
    List<uint32_t> ascii_glyph;
  };


  bool add_face(UniquePointer<Face>&& face);
  void add_bundled_family(ArrayView<const BundledFontInfo> faces);
  Instance* instance_at(uint32_t index);
  void rebuild_groups(Instance& instance);
  void append_group(Instance& instance, StringView name);
  void append_family_faces(Instance& instance, StringView family);
  TrueTypeFont* load(uint32_t face_id);
  LoadedFont* loaded_font(uint32_t face_id);   // load(), with what is kept beside the font
  // The face to draw with for a face that was chosen: itself, or the place in the design space of a variable font that the text asks for.
  uint32_t varied_face(Instance& instance, uint32_t face, Fixed size);
  void forget_varied();
  const OpenTypeLayout::Plan* plan_for(LoadedFont& loaded, const Face& face, const Instance& instance, bool spaced, ArrayView<const uint32_t> scripts, bool right_to_left);
  bool covers(const Face& face, uint32_t codepoint) const;
  uint64_t rank(const Face& face, const Instance& instance) const;
  uint32_t pick(const Instance& instance, uint32_t begin, uint32_t end, uint32_t codepoint, uint32_t* glyph);
  uint32_t primary_face(Instance& instance);
  uint32_t resolve(Instance& instance, uint32_t codepoint, uint32_t* glyph);
  enum class Shaped : uint8_t { Done, OutOfMemory, Complex };   // (Complex: it has text that runs from right to left, which is shape_complex()'s)
  Fixed shape_into(FontHandle font, StringView utf8, const ShapeOptions& options, GlyphRun* run, Shaped* outcome);
  Fixed advance_of(uint32_t face, uint32_t glyph, Fixed size);
  // Text that joins or runs from right to left (ComplexShaper.cpp).
  struct Item {
    uint32_t codepoint, cluster;
  };
  struct LayoutCharacter {
    uint32_t codepoint = 0, item = 0;   // (of the items it is, or is part of)
    uint8_t order = 0;                  // mark_order
    bool mark = false;
  };
  struct ComplexText {   // kept between calls, so that shaping a word does not allocate
    explicit ComplexText(allocators::IAllocator& a) : items(a), codepoints(a), characters(a), buffer(a), pens(a), links(a), levels(a), piece_starts(a), piece_levels(a), piece_order(a), paragraph(a), piece(a), scratch(a) {}
    List<Item> items;
    List<uint32_t> codepoints;
    List<LayoutCharacter> characters;
    GlyphBuffer buffer;
    List<Fixed> pens;
    List<uint8_t> links, levels;
    List<uint32_t> piece_starts;
    List<uint8_t> piece_levels;
    List<uint32_t> piece_order;
    bidi::Paragraph paragraph;
    List<ShapedGlyph> piece;
    GlyphRun scratch;
  };
  [[nodiscard]] bool shape_complex(FontHandle font, StringView utf8, const ShapeOptions& options, GlyphRun* run);
  [[nodiscard]] bool shape_piece(Instance& instance, Fixed size, uint64_t begin, uint64_t end, bool rtl, const ShapeOptions& options);
  // Adds a character to those a font shapes, in the way the font can show it best: split into letter and marks if marks follow, or if it lacks the whole.
  [[nodiscard]] bool add_character(const TrueTypeFont& font, uint32_t codepoint, uint32_t item, bool split);
  [[nodiscard]] bool split_character(const TrueTypeFont& font, uint32_t codepoint, uint32_t item, bool shortest, bool* done);
  void order_and_compose(const TrueTypeFont& font, bool arabic);
  // A piece of [begin, end) that one font shapes by its own tables: from `begin` to the place it returns; `begin` itself if the font at hand has none, `end` + 1
  // if memory ran out.
  [[nodiscard]] uint64_t shape_open_type(Instance& instance, Fixed size, uint64_t begin, uint64_t end, bool rtl, const ShapeOptions& options);
  uint32_t joined_glyph(uint32_t face, uint32_t glyph, uint32_t codepoint, uint8_t links);
  uint32_t lam_alef_glyph(uint32_t face, uint32_t alef, bool joins_previous);
  void place_marks(Fixed size, ArrayView<ShapedGlyph> cell);
  const GlyphBitmap* special_bitmap(const GlyphKey& key, uint32_t codepoint, Fixed size);

  allocators::IAllocator& allocator_;
  uint64_t serial_ = 0;
  List<UniquePointer<Face>> faces_;
  // Numbered from kMaxFaces on; a number is not used again, so that a glyph that was shaped before they were forgotten is at worst missing.
  List<UniquePointer<VariedFace>> varied_;
  uint32_t first_varied_ = kMaxFaces;
  List<UniquePointer<Instance>> instances_;
  Dictionary<uint64_t, uint32_t> instance_index_;
  GlyphCache cache_;
  Instance fallback_;  // plain sans-serif: the handle of a request that could not get an instance of its own
  ComplexText complex_;
  uint32_t generation_ = 0;
  uint64_t web_font_bytes_ = 0;
  SharedPointer<const WebFontList> web_fonts_;   // (use_web_fonts)
  uint32_t pending_faces_ = 0;
  Dictionary<uint64_t, uint8_t> asked_;          // instance << 32 | code point that find_wanted() has looked at since the faces changed
  bool bundled_added_ = false;
};

}  // namespace font
