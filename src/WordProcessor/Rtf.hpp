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

// The files of the word processor: Rich Text Format (RTF 1.9, the format every word processor reads and writes) and plain text.
//
// Writing produces a file that says everything the document model holds: fonts, sizes, bold, italic, underline, strikethrough, colours,
// alignment, indents, line spacing, space after, page breaks, soft line breaks, bulleted and numbered paragraphs. Reading takes the same
// from any RTF file and passes over what the model has no place for (pictures, tables as tab-separated lines, headers, footnotes, fields'
// instructions, styles), as the format asks of a reader: unknown control words are ignored and unknown destinations skipped. A file cut
// short is read as far as it goes.
#pragma once
#include "Utility/ArrayView.hpp"
#include "WordProcessor/Document.hpp"

namespace wordprocessor {

// True if the bytes begin as an RTF file does.
bool looks_like_rtf(ConstByteView data);

// Replaces `out` with the file's content. InvalidData if it is not RTF; TooLarge past the document's limits. On failure `out` is an
// empty document.
[[nodiscard]] Status read_rtf(ConstByteView data, Document* out);
[[nodiscard]] Status write_rtf(const Document& document, String* out);

// UTF-8 text (a byte order mark is passed over, line ends may be LF or CR LF); bytes that are not UTF-8 become U+FFFD.
[[nodiscard]] Status read_plain_text(ConstByteView data, Document* out);
// One line a paragraph, ended with LF.
[[nodiscard]] Status write_plain_text(const Document& document, String* out);

}  // namespace wordprocessor
