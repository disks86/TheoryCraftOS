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

// What an OpenType font says about its glyphs in a row: which ones take the place of others (GSUB: ligatures, joining forms, alternates, what depends on the
// neighbours) and where they stand (GPOS: kerning, marks on their letters, letters that are written in one stroke), with the classes of glyphs both go by (GDEF).
// All lookup types and flags of the specification are there, and do what they do in HarfBuzz, which browsers shape text with.
//
// A Plan says which lookups a script and a set of features ask for; it is made once and used for every piece of text. The text is a GlyphBuffer in reading order.
// The tables are untrusted: every read is checked, nesting is bounded, and so is the work for one piece of text.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Font/OpenTypeTable.hpp"
#include "Font/Variations.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace font {

// A feature turned on or off ("smcp" 1), or the number of the alternate it is to choose.
struct FontFeature {
  uint32_t tag = 0;
  uint32_t value = 0;
  bool operator==(const FontFeature&) const = default;
};

struct LayoutGlyph {
  uint32_t glyph = 0;
  uint32_t item = 0;          // the character it comes from, and
  uint32_t cluster = 0;       // ... the first one of those that cannot be told apart from it any more
  uint32_t mask = 0;          // the features that are on for it (OpenTypeLayout::kMask*)
  // Which class it is of, as lookups ask for it: GDEF's, in the bits of the flags that pass a glyph over, and above them the class of the mark.
  uint16_t properties = 0;
  uint8_t marks = 0;          // kSubstituted ...
  uint8_t ignorable = 0;      // a character that is not shown: kJoiner, kNonJoiner
  uint32_t ligature = 0;      // the ligature (or the split character) it is, or that it stands on; 0: none
  uint8_t component = 0;      // ... and which part of it. 0: it is the ligature itself.
  uint8_t components = 1;     // a ligature: how many parts it has
  uint8_t attachment = 0;     // kAttachedMark, kAttachedCursive
  int32_t advance = 0, x = 0, y = 0;   // in font units: how far it is to the next one, and where it is drawn
  int32_t parent = 0;         // the glyph it is attached to, counted from itself

  static constexpr uint16_t kBase = 2, kLigature = 4, kMark = 8;
  static constexpr uint8_t kSubstituted = 1, kLigated = 2, kMultiplied = 4;
  static constexpr uint8_t kNonJoiner = 1, kJoiner = 2;
  static constexpr uint8_t kAttachedMark = 1, kAttachedCursive = 2;
  bool is_mark() const { return (properties & kMark) != 0; }
};

using GlyphBuffer = List<LayoutGlyph>;

class OpenTypeLayout {
 public:
  // Features that count for some glyphs only; everything else is on for all.
  static constexpr uint32_t kMaskAll = 1, kMaskIsolated = 2, kMaskFinal = 4, kMaskMedial = 8, kMaskInitial = 16, kMaskFraction = 32, kMaskNumerator = 64, kMaskDenominator = 128;

  struct Lookup {
    uint32_t index = 0, mask = 0, value = 1;
    uint16_t stage = 0;
    bool skips_nonjoiners = true, skips_joiners = true;   // when it looks for the next glyph
    uint64_t digest[3] = {};   // glyphs it cannot begin with are passed over without a look at its tables
  };
  struct Plan {
    explicit Plan(allocators::IAllocator& allocator) : substitutions(allocator), positions(allocator) {}
    List<Lookup> substitutions, positions;   // in the order they are applied in
    bool kerns = false;             // GPOS does the kerning, or it is not wanted (else the kern table may)
    bool places_marks = false;      // ... and puts marks on their letters
    bool right_to_left = false;
    bool joins = false;             // it has joining forms of its own
    bool fractions = false;         // digits around U+2044 become fractions
  };

  explicit OpenTypeLayout(allocators::IAllocator& allocator) : allocator_(allocator) {}
  void parse(ConstByteView gsub, ConstByteView gpos, ConstByteView gdef, uint32_t glyph_count);
  // Where in the design space of a variable font its numbers are read. The coordinates must outlive this.
  void set_place(Coordinates at) { at_ = at; }
  bool empty() const { return gsub_.empty() && gpos_.empty(); }
  bool has_positions() const { return !gpos_.empty(); }

  // `scripts`: the OpenType tags of the script, the best one first. `features`: on top of the ones that are on by default; the later ones win.
  [[nodiscard]] bool make_plan(ArrayView<const uint32_t> scripts, bool right_to_left, ArrayView<const FontFeature> features, Plan* plan) const;

  // Puts the class of a glyph that comes from a character in it. `mark`: whether the character is one (if the font does not say).
  void classify(LayoutGlyph* glyph, bool mark) const;
  [[nodiscard]] bool substitute(const Plan& plan, GlyphBuffer* buffer) const;
  // The advances must be there already.
  [[nodiscard]] bool position(const Plan& plan, GlyphBuffer* buffer) const;
  bool has_classes() const { return !classes_.empty(); }

 private:
  struct Apply;
  struct Features;
  void add_feature(ConstByteView table, uint32_t feature_index, uint32_t lookup_mask, uint32_t value, uint16_t stage, bool skips_nonjoiners, bool skips_joiners, List<Lookup>* out, bool* ok) const;
  [[nodiscard]] bool collect(ConstByteView table, bool positions, ArrayView<const uint32_t> scripts, const Features& features, List<Lookup>* out) const;
  ConstByteView language_system(ConstByteView table, ArrayView<const uint32_t> scripts) const;
  ConstByteView feature_table(ConstByteView table, uint32_t index) const;
  uint32_t find_feature(ConstByteView table, ConstByteView language, uint32_t tag) const;
  void make_digest(ConstByteView table, bool positions, Lookup* lookup) const;

  allocators::IAllocator& allocator_;
  ConstByteView gsub_, gpos_, classes_, mark_classes_, mark_sets_;
  ItemVariationStore variations_;
  Coordinates at_;
  uint32_t glyph_count_ = 0;
};

// The OpenType tags for the script a character is of, the best one first; empty for characters that all scripts use (digits, punctuation, marks).
ArrayView<const uint32_t> script_tags_of(uint32_t codepoint);

}  // namespace font
