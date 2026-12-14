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

// Markdown (.md, .markdown: CommonMark 0.31 with the GitHub extensions for strikethrough), the plain-text format of notes, README files
// and wikis.
//
// Writing produces CommonMark that says what Markdown can: paragraphs separated by a blank line, headings (# .. ###) for the paragraphs
// heading_level_of() (FormatCommon.hpp) names, **bold**, *italic*, ~~strikethrough~~, <u>underline</u> (inline HTML, which CommonMark
// passes through), `code` for monospace runs and a fenced code block for monospace paragraphs in a row, "- " bullet and "1. " numbered list
// items nested by indent (a paragraph indented under an item's text continues the item), block quotes for other indented paragraphs, a
// backslash hard break for a soft line break, <p></p> for an empty paragraph and <!-- --> for an empty item, and a thematic break (***)
// before a paragraph that starts a page. Characters that Markdown would read as markup are escaped with backslashes (entities for spaces
// at the ends of lines). Fonts other than monospace, sizes, colours, alignment and spacing are not in the format: they are lost.
//
// Reading takes CommonMark: ATX and setext headings (bold, heading_size()), paragraphs, block quotes (indented), bullet and ordered lists
// with nesting, indented and fenced code blocks (monospace, lines kept), thematic breaks (the next paragraph starts a page), emphasis and
// strong emphasis with * and _, ~~strikethrough~~, code spans, backslash escapes, entity references, hard line breaks, links and images
// (their text is kept), autolinks, and the inline HTML <b> <strong> <i> <em> <u> <s> <del> <code> <br> tags; other HTML is kept as text,
// comments show nothing. Reading never fails on content.
#pragma once
#include "Utility/ArrayView.hpp"
#include "Utility/String.hpp"
#include "WordProcessor/Document.hpp"

namespace wordprocessor {

// Replaces `out` with the file's content. OutOfMemory; TooLarge. On failure `out` is an empty document.
[[nodiscard]] Status read_markdown(ConstByteView data, Document* out);
[[nodiscard]] Status write_markdown(const Document& document, String* out);

}  // namespace wordprocessor
