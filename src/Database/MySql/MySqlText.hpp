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

// MySQL's own ways of writing SQL text, as far as the driver must know them.
#pragma once
#include "Utility/String.hpp"

namespace database::mysql {

// Counts the "?" markers of `sql` and writes it to `out` with every "??" made a single "?" (what translate_placeholders() in Database/SqlText.hpp does for the
// other databases). MySQL's quoting is its own: backslashes escape in '...' and "..." unless the server runs with NO_BACKSLASH_ESCAPES, `...` quotes names,
// "--" is a comment only before a blank, # always, and comments do not nest. Nothing inside any of them, or inside the $tag$ body of a JavaScript function
// (MySQL 9), is touched. False only when memory ran out.
[[nodiscard]] bool translate_markers(StringView sql, bool backslash_escapes, String* out, uint32_t* count);

// The first word of a statement in capitals ("SELECT"), behind blanks, comments and opening brackets. "" if there is none. False only when memory ran out.
[[nodiscard]] bool first_word(StringView statement, String* out);

}  // namespace database::mysql
