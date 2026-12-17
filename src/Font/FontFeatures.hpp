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

// What a style sheet says about the features and the axes of a font: the keywords of font-variant as bits, and the lists of font-feature-settings and
// font-variation-settings as they are written there.
#pragma once
#include <stdint.h>
#include "Font/FontTypes.hpp"
#include "Font/OpenTypeLayout.hpp"
#include "Font/Variations.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/StringView.hpp"

namespace font {

enum class FontKerning : uint8_t { Auto, Normal, None };

// What a style sheet says about the size and the height of a font (@font-face size-adjust, ascent-override ...), as fractions; negative: nothing.
struct FontAdjustment {
  float size = 1;
  float ascent = -1, descent = -1, line_gap = -1;   // of the font size
  bool operator==(const FontAdjustment&) const = default;
};

namespace variant {
// caps
constexpr uint32_t kSmallCaps = 1u << 0, kAllSmallCaps = 1u << 1, kPetiteCaps = 1u << 2, kAllPetiteCaps = 1u << 3, kUnicase = 1u << 4, kTitlingCaps = 1u << 5;
// numeric
constexpr uint32_t kTabularNums = 1u << 6, kProportionalNums = 1u << 7, kLiningNums = 1u << 8, kOldstyleNums = 1u << 9, kSlashedZero = 1u << 10, kOrdinal = 1u << 11,
                   kDiagonalFractions = 1u << 12, kStackedFractions = 1u << 13;
// ligatures (of common ligatures and contextual forms, which are on by default, both what turns them off and what says so explicitly)
constexpr uint32_t kCommonLigatures = 1u << 14, kNoCommonLigatures = 1u << 15, kDiscretionaryLigatures = 1u << 16, kNoDiscretionaryLigatures = 1u << 17, kHistoricalLigatures = 1u << 18,
                   kNoHistoricalLigatures = 1u << 19, kContextual = 1u << 20, kNoContextual = 1u << 21;
// position, and the one keyword of font-variant-alternates that needs no @font-feature-values
constexpr uint32_t kSub = 1u << 22, kSuper = 1u << 23, kHistoricalForms = 1u << 24;
// East Asian: one of the sets of character shapes (3 bits), one of two widths, ruby
constexpr uint32_t kEastAsianFormShift = 25, kEastAsianForm = 7u << kEastAsianFormShift, kFullWidth = 1u << 28, kProportionalWidth = 1u << 29, kRuby = 1u << 30;
constexpr uint32_t kJis78 = 1u << kEastAsianFormShift, kJis83 = 2u << kEastAsianFormShift, kJis90 = 3u << kEastAsianFormShift, kJis04 = 4u << kEastAsianFormShift,
                   kSimplified = 5u << kEastAsianFormShift, kTraditional = 6u << kEastAsianFormShift;

constexpr uint32_t kCapsMask = 0x3F, kNumericMask = 0xFFu << 6, kLigaturesMask = 0xFFu << 14, kPositionMask = 3u << 22, kAlternatesMask = kHistoricalForms,
                   kEastAsianMask = kEastAsianForm | kFullWidth | kProportionalWidth | kRuby;
constexpr uint32_t kNoLigatures = kNoCommonLigatures | kNoDiscretionaryLigatures | kNoHistoricalLigatures | kNoContextual;   // font-variant-ligatures: none
}  // namespace variant

// Adds the features the bits stand for.
[[nodiscard]] bool add_variant_features(uint32_t bits, List<FontFeature>* features);

// Reads font-feature-settings ("smcp", "liga" off, "salt" 2) and font-variation-settings ("wght" 650); "normal" and nothing at all are empty lists. False if the
// value is not one (then nothing is added).
[[nodiscard]] bool parse_feature_settings(StringView css, List<FontFeature>* features);
[[nodiscard]] bool parse_variation_settings(StringView css, List<FontVariation>* variations);

}  // namespace font
