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

// The directions of a paragraph's characters: the Unicode Bidirectional Algorithm (UAX #9) for text without explicit formatting
// characters (embeddings, overrides and isolates are treated as if they were not there). It finds the paragraph's own direction from its
// first strong character (P2, P3), resolves numbers and neutrals (W1 to W7, N0 to N2) and gives each character its level: even runs left
// to right, odd runs right to left. Splitting a line by its levels (L1, L2) is DocumentLayout's.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace wordprocessor {

// Whether any character of the text runs from right to left. Text without one needs no levels.
[[nodiscard]] bool has_right_to_left(StringView text);

// Writes one level per byte of `text` (the bytes of a character carry the same one; levels are 0, 1 or 2). `base` is the paragraph's
// level, 0 or 1. False if memory ran out.
[[nodiscard]] bool resolve_levels(allocators::IAllocator& allocator, StringView text, ArrayView<uint8_t> levels, uint8_t* base);

// A mark that is drawn on the character before it (Hebrew points and accents, combining diacritics).
bool is_combining_mark(uint32_t code_point);

// Where a Hebrew mark sits on its letter.
enum class MarkPlace : uint8_t { None, Centre, Right, Left, Above, Below };
MarkPlace hebrew_mark_place(uint32_t code_point);

// The character a right-to-left run shows instead of this one: brackets open the other way round. The same one if it has no mirror.
// A mirrored character takes as many bytes of UTF-8 as the original.
uint32_t mirrored(uint32_t code_point);

}  // namespace wordprocessor
