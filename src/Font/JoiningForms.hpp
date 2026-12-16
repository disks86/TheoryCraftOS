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

// The part of an OpenType GSUB table that writing Arabic needs: which glyph stands for a letter at the start, in the middle and at the end of a word,
// and which one for lam with an alef behind it. Single and ligature substitutions (also behind extension lookups) of the features isol, init, medi, fina,
// rlig and liga of the script "arab" (or the default script) are read; contextual ones are not. Every read is bounds-checked: a truncated or corrupt
// table has fewer forms, nothing else. Nothing is copied: the table must outlive this object.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace font {

enum class JoiningForm : uint8_t { Isolated, Final, Initial, Medial };

class JoiningForms {
 public:
  void parse(ConstByteView gsub);
  // The glyph for `glyph` in that form; 0 if the font has none of its own.
  uint32_t form(JoiningForm form, uint32_t glyph) const;
  // The glyph that stands for the two together; 0 if there is none.
  uint32_t ligature(uint32_t first, uint32_t second) const;

 private:
  static constexpr uint32_t kMaxSubtables = 48;   // of all the features together
  static constexpr uint8_t kLigatures = 4;
  struct Subtable {
    ConstByteView data;
    uint8_t use = 0;   // a JoiningForm, or kLigatures
  };
  void add_lookup(ConstByteView lookup, uint8_t use);

  Subtable subtables_[kMaxSubtables];
  uint32_t count_ = 0;
};

}  // namespace font
