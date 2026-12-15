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

// Microsoft Works word processor documents (.wps). Works never had a published format; what is read and written here follows libwps, the
// reader LibreOffice opens Works files with. Two formats:
//
// - Works 2 to 4.5 ("WPS4"): the text in code page 1252 (or code page 437 or 850 for Works for DOS) followed by formatted disk pages of
//   character and paragraph properties, as Windows Write and Word for DOS have them. A Works for DOS (or Works 2 for Windows) file is that
//   format alone; Works 3, 4 and 4.5 for Windows put it in the MN0 stream of a compound file (Media/CompoundFile.hpp).
// - Works 5 to 9 ("WPS8"): a compound file whose CONTENTS stream holds an index of chunks (CHNKWKS / CHNKINK): TEXT (UTF-16), FDPC and
//   FDPP (character and paragraph properties in formatted disk pages), BTEC and BTEP (their bin tables), STSH (styles), FONT, SYID, and the
//   rest.
//
// Writing produces the Works 5-9 format, laid out as Works 6 lays out a new document (so that Works 5 to 9 and LibreOffice, through libwps,
// open it): everything the model holds (fonts, sizes, bold, italic, underline, strikethrough, colours, alignment, indents, line spacing,
// space after, page breaks, soft line breaks, tabs, and bulleted and numbered paragraphs).
//
// Reading takes both formats: the text, character properties (font through the font table, size, bold, italic, underline, strikethrough,
// colour) and paragraph properties (alignment, indents, line spacing, space after, page breaks, bullets and numbering). The text of
// tables and text boxes is kept, placed as libwps places it: a Works 5-9 table's cells where the table is anchored in the text, a paragraph
// (or more) for each cell, row by row; a text box's paragraphs before the first paragraph of its page; a story nothing places after the
// main text; a Works 2-4.5 DOS file link's name ("include <<NAME>>") where the link stands. Footnotes, headers and footers, pictures and
// fields are passed over. The file is untrusted: sizes and counts are limited, and a file damaged inside opens with what could be read.
#pragma once
#include <stdint.h>

#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "WordProcessor/Document.hpp"

namespace wordprocessor {

inline constexpr uint64_t kWorksMaxStreamBytes = 64ull << 20;   // the MN0 or CONTENTS stream, or a bare file
inline constexpr uint32_t kWorksMaxFonts = 1024;
inline constexpr uint32_t kWorksMaxChunks = 4096;

// True if the bytes are a Works word processor document of either format: a compound file with an MN0 or CONTENTS stream of Works, or a
// bare Works for DOS / Windows file (by its header).
bool looks_like_works(ConstByteView data);

// Replaces `out` with the file's content. InvalidData if it is not a Works word processor document (or is one of a version or kind this
// reader does not take: a spreadsheet, a database, a password-protected file); OutOfMemory; TooLarge. On failure `out` is an empty
// document.
[[nodiscard]] Status read_works(ConstByteView data, Document* out);

// Replaces `*out` with the document as a Works 5-9 file. The same document gives the same bytes. OutOfMemory; TooLarge. On failure `*out`
// is empty.
[[nodiscard]] Status write_works(const Document& document, ByteBuffer* out);

}  // namespace wordprocessor
