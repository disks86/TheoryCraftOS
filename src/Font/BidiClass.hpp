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

// What a character is to text that runs from right to left and to letters that join: look-ups in the Unicode tables of Font/BidiData.hpp.
// Header only, so that code without the font system (the document tree, the style sheets) can ask too. The algorithm is in Font/Bidi.hpp.
#pragma once
#include "Font/BidiData.hpp"
#include "Font/Utf8Decode.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace font::bidi {

namespace detail {

template <typename T>
constexpr T property_of(ArrayView<const PropertyRange<T>> table, uint32_t code_point, T otherwise) {
  uint64_t low = 0, high = table.size();
  while (low < high) {   // the first range that does not end before it
    const uint64_t middle = low + (high - low) / 2;
    const bool before = table[middle].first + table[middle].more < code_point;
    low = before ? middle + 1 : low;
    high = before ? high : middle;
  }
  return low < table.size() && code_point >= table[low].first ? table[low].value : otherwise;
}

// The entry of a sorted table whose `field` is the code point; nullptr if there is none.
template <typename T, typename Key>
constexpr const T* entry_of(ArrayView<const T> table, uint32_t code_point, Key T::*field) {
  uint64_t low = 0, high = table.size();
  while (low < high) {
    const uint64_t middle = low + (high - low) / 2;
    const bool before = table[middle].*field < code_point;
    low = before ? middle + 1 : low;
    high = before ? high : middle;
  }
  return low < table.size() && table[low].*field == code_point ? &table[low] : nullptr;
}

template <typename T, uint64_t N>
constexpr bool in_order(const PropertyRange<T> (&table)[N]) {
  for (uint64_t i = 1; i < N; ++i)
    if (table[i].first <= table[i - 1].first + table[i - 1].more) return false;
  return true;
}
static_assert(in_order(kClasses) && in_order(kJoining), "the searches halve the tables");

}  // namespace detail

constexpr Class class_of(uint32_t code_point) { return detail::property_of(ArrayView<const PropertyRange<Class>>(kClasses), code_point, Class::L); }
constexpr Joining joining_of(uint32_t code_point) { return detail::property_of(ArrayView<const PropertyRange<Joining>>(kJoining), code_point, Joining::None); }

// The character a right-to-left run shows instead of this one (L4): the same one if it has no mirror.
constexpr uint32_t mirrored(uint32_t code_point) {
  const Mirror* m = detail::entry_of(ArrayView<const Mirror>(kMirrors), code_point, &Mirror::from);
  return m ? m->to : code_point;
}
// The bracket this is (rule N0); nullptr if it is none.
constexpr const Bracket* bracket_of(uint32_t code_point) { return detail::entry_of(ArrayView<const Bracket>(kBrackets), code_point, &Bracket::character); }
constexpr const PresentationForms* presentation_forms(uint32_t letter) {
  return detail::entry_of(ArrayView<const PresentationForms>(kPresentationForms), letter, &PresentationForms::letter);
}

constexpr bool is_strong(Class c) { return c == Class::L || c == Class::R || c == Class::AL; }
constexpr bool is_isolate_start(Class c) { return c == Class::LRI || c == Class::RLI || c == Class::FSI; }

// The direction of the first strong character of a UTF-8 text: 0 left to right, 1 right to left, -1 if there is none.
inline int32_t first_strong_direction(StringView text) {
  for (uint64_t at = 0; at < text.size();) {
    const Class c = class_of(decode_utf8(text, &at));
    if (is_strong(c)) return c != Class::L;
  }
  return -1;
}

// Could this UTF-8 text have a character that runs from right to left, an Arabic digit or a control that turns text round? Only the bytes are looked
// at, so it is cheap; text it says no to is shown from left to right in the order it is written (in a left-to-right paragraph).
inline bool may_run_right_to_left(StringView text) {
  // No such character starts with a byte below 0xD6: that settles the text of most pages, many bytes at a time.
  bool any = false;
  for (const char c : text) any |= static_cast<uint8_t>(c) >= 0xD6;
  if (!any) return false;
  const uint64_t size = text.size();
  for (uint64_t i = 0; i < size; ++i) {
    const uint8_t lead = static_cast<uint8_t>(text[i]);
    if (lead < 0xD6) continue;
    const uint32_t b1 = i + 1 < size ? static_cast<uint8_t>(text[i + 1]) : 0, b2 = i + 2 < size ? static_cast<uint8_t>(text[i + 2]) : 0;
    if (lead <= 0xDF) {
      if (lead != 0xD6 || b1 >= 0x90) return true;                                                       // U+0590 to 07FF
    } else if (lead == 0xE0) {
      if (b1 >= 0xA0 && b1 <= 0xA3) return true;                                                         // U+0800 to 08FF
    } else if (lead == 0xE2) {
      if (b1 == 0x80 && (b2 == 0x8F || (b2 >= 0xAA && b2 <= 0xAE))) return true;                         // the right-to-left mark, embeddings, overrides
      if (b1 == 0x81 && b2 >= 0xA6 && b2 <= 0xA9) return true;                                           // isolates
    } else if (lead == 0xEF) {
      if ((b1 == 0xAC && b2 >= 0x9D) || (b1 >= 0xAD && b1 <= 0xB7) || (b1 == 0xB9 && b2 >= 0xB0) || b1 == 0xBA || (b1 == 0xBB && b2 < 0xBF)) return true;   // U+FB1D to FDFF, FE70 to FEFE
    } else if (lead == 0xF0) {
      if ((b1 == 0x90 && b2 >= 0xA0) || (b1 == 0x9E && b2 >= 0xA0)) return true;                         // U+10800 to 10FFF, 1E800 to 1EFFF
    }
  }
  return false;
}

}  // namespace font::bidi
