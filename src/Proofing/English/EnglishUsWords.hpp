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

// The US English word list built into the kernel (the data is generated: scripts/gen_spelling_dictionary.py).
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace proofing::english {

// Two spellings of one sound ("f" and "ph"): see us_sound_alikes().
struct SoundAlike {
  StringView written;
  StringView meant;   // (may hold a space: "alot" is "a lot")
};

// The word list, in the form WordGraph::open takes.
ArrayView<const uint32_t> us_word_graph();
// Spellings that stand for the same sound, for suggestions.
ArrayView<const SoundAlike> us_sound_alikes();

}  // namespace proofing::english
