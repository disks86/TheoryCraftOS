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

#include "Font/FontFeatures.hpp"

namespace font {

using ot::tag;

bool add_variant_features(uint32_t bits, List<FontFeature>* features) {
  struct Use {
    uint32_t mask, bits;
    FontFeature feature;
  };
  using namespace variant;
  constexpr Use kUses[] = {
      {kSmallCaps, kSmallCaps, {tag('s', 'm', 'c', 'p'), 1}},
      {kAllSmallCaps, kAllSmallCaps, {tag('s', 'm', 'c', 'p'), 1}}, {kAllSmallCaps, kAllSmallCaps, {tag('c', '2', 's', 'c'), 1}},
      {kPetiteCaps, kPetiteCaps, {tag('p', 'c', 'a', 'p'), 1}},
      {kAllPetiteCaps, kAllPetiteCaps, {tag('p', 'c', 'a', 'p'), 1}}, {kAllPetiteCaps, kAllPetiteCaps, {tag('c', '2', 'p', 'c'), 1}},
      {kUnicase, kUnicase, {tag('u', 'n', 'i', 'c'), 1}}, {kTitlingCaps, kTitlingCaps, {tag('t', 'i', 't', 'l'), 1}},
      {kTabularNums, kTabularNums, {tag('t', 'n', 'u', 'm'), 1}}, {kProportionalNums, kProportionalNums, {tag('p', 'n', 'u', 'm'), 1}},
      {kLiningNums, kLiningNums, {tag('l', 'n', 'u', 'm'), 1}}, {kOldstyleNums, kOldstyleNums, {tag('o', 'n', 'u', 'm'), 1}},
      {kSlashedZero, kSlashedZero, {tag('z', 'e', 'r', 'o'), 1}}, {kOrdinal, kOrdinal, {tag('o', 'r', 'd', 'n'), 1}},
      {kDiagonalFractions, kDiagonalFractions, {tag('f', 'r', 'a', 'c'), 1}}, {kStackedFractions, kStackedFractions, {tag('a', 'f', 'r', 'c'), 1}},
      {kCommonLigatures, kCommonLigatures, {tag('l', 'i', 'g', 'a'), 1}}, {kCommonLigatures, kCommonLigatures, {tag('c', 'l', 'i', 'g'), 1}},
      {kNoCommonLigatures, kNoCommonLigatures, {tag('l', 'i', 'g', 'a'), 0}}, {kNoCommonLigatures, kNoCommonLigatures, {tag('c', 'l', 'i', 'g'), 0}},
      {kDiscretionaryLigatures, kDiscretionaryLigatures, {tag('d', 'l', 'i', 'g'), 1}}, {kNoDiscretionaryLigatures, kNoDiscretionaryLigatures, {tag('d', 'l', 'i', 'g'), 0}},
      {kHistoricalLigatures, kHistoricalLigatures, {tag('h', 'l', 'i', 'g'), 1}}, {kNoHistoricalLigatures, kNoHistoricalLigatures, {tag('h', 'l', 'i', 'g'), 0}},
      {kContextual, kContextual, {tag('c', 'a', 'l', 't'), 1}}, {kNoContextual, kNoContextual, {tag('c', 'a', 'l', 't'), 0}},
      {kSub, kSub, {tag('s', 'u', 'b', 's'), 1}}, {kSuper, kSuper, {tag('s', 'u', 'p', 's'), 1}}, {kHistoricalForms, kHistoricalForms, {tag('h', 'i', 's', 't'), 1}},
      {kEastAsianForm, kJis78, {tag('j', 'p', '7', '8'), 1}}, {kEastAsianForm, kJis83, {tag('j', 'p', '8', '3'), 1}}, {kEastAsianForm, kJis90, {tag('j', 'p', '9', '0'), 1}},
      {kEastAsianForm, kJis04, {tag('j', 'p', '0', '4'), 1}}, {kEastAsianForm, kSimplified, {tag('s', 'm', 'p', 'l'), 1}}, {kEastAsianForm, kTraditional, {tag('t', 'r', 'a', 'd'), 1}},
      {kFullWidth, kFullWidth, {tag('f', 'w', 'i', 'd'), 1}}, {kProportionalWidth, kProportionalWidth, {tag('p', 'w', 'i', 'd'), 1}}, {kRuby, kRuby, {tag('r', 'u', 'b', 'y'), 1}},
  };
  if (bits == 0) return true;
  for (const Use& use : kUses)
    if ((bits & use.mask) == use.bits && !features->push_back(use.feature)) [[unlikely]] return false;
  return true;
}

namespace {

constexpr bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

// Goes over a list of quoted tags, each with what stands behind it until the comma: `take(tag, rest)` says whether that is a value.
template <class Take>
bool read_settings(StringView css, Take&& take) {
  css = css.trimmed();
  if (css.empty() || css.equals_ignore_case("normal")) return true;
  uint64_t at = 0;
  while (true) {
    while (at < css.size() && is_space(css[at])) ++at;
    if (css.size() - at < 6 || (css[at] != '"' && css[at] != '\'') || css[at + 5] != css[at]) return false;
    uint32_t name = 0;
    for (uint64_t i = at + 1; i < at + 5; ++i) {
      if (css[i] < 0x20 || css[i] > 0x7E) return false;
      name = name << 8 | static_cast<uint8_t>(css[i]);
    }
    at += 6;
    uint64_t end = css.find(',', at);
    const bool last = end == StringView::npos;
    if (last) end = css.size();
    if (!take(name, css.substr(at, end - at).trimmed())) return false;
    if (last) return true;
    at = end + 1;
  }
}

bool read_decimal(StringView t, double* out) {
  uint64_t i = 0;
  const bool minus = !t.empty() && t[0] == '-';
  if (!t.empty() && (t[0] == '-' || t[0] == '+')) ++i;
  double v = 0, scale = 0.1;
  bool any = false;
  for (; i < t.size() && static_cast<uint8_t>(t[i] - '0') < 10; ++i, any = true) v = v * 10 + (t[i] - '0');
  if (i < t.size() && t[i] == '.')
    for (++i; i < t.size() && static_cast<uint8_t>(t[i] - '0') < 10; ++i, any = true, scale /= 10) v += (t[i] - '0') * scale;
  if (any && i < t.size() && (t[i] == 'e' || t[i] == 'E')) {
    const bool down = ++i < t.size() && t[i] == '-';
    if (i < t.size() && (t[i] == '-' || t[i] == '+')) ++i;
    uint32_t power = 0;
    const uint64_t digits = i;
    for (; i < t.size() && static_cast<uint8_t>(t[i] - '0') < 10; ++i) power = power < 400 ? power * 10 + static_cast<uint32_t>(t[i] - '0') : power;
    any = i > digits;
    for (; power != 0 && v != 0 && v < 1e30; --power) v = down ? v / 10 : v * 10;
  }
  *out = minus ? -v : v;
  return any && i == t.size();
}

}  // namespace

bool parse_feature_settings(StringView css, List<FontFeature>* features) {
  const uint64_t before = features->count();
  const bool ok = read_settings(css, [&](uint32_t name, StringView value) {
    double number = 1;
    if (value.equals_ignore_case("off")) number = 0;
    else if (!value.empty() && !value.equals_ignore_case("on") && (value.find('.') != StringView::npos || !read_decimal(value, &number) || number < 0 || number > 65535)) return false;
    return features->push_back({name, static_cast<uint32_t>(number)});
  });
  if (!ok) (void)features->resize(before);
  return ok;
}

bool parse_variation_settings(StringView css, List<FontVariation>* variations) {
  const uint64_t before = variations->count();
  const bool ok = read_settings(css, [&](uint32_t name, StringView value) {
    double number;
    return read_decimal(value, &number) && number >= -32768 && number <= 32767 && variations->push_back({name, static_cast<float>(number)});
  });
  if (!ok) (void)variations->resize(before);
  return ok;
}

}  // namespace font
