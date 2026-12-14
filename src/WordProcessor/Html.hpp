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

// Web pages (.html, .htm, and the HTML that word processors save and put on the clipboard).
//
// Writing produces an HTML5 document in UTF-8 that says everything the model holds with inline CSS: <p> for a paragraph (with text-align,
// margin-left, text-indent, line-height, margin-bottom, page-break-before / break-before), <ul>/<ol> with <li> for list paragraphs (nested by
// left indent), <span style> for a run's font family, size and colour, <b>, <i>, <u>, <s> for the flags, <br> for a soft line break, and the
// text escaped. Paragraphs written as headings by heading_level_of() (FormatCommon.hpp) become <h1>..<h3>. A style sheet in the head sets
// the blocks' margins to zero and white-space: pre-wrap on them, so that spaces and tabs stay as typed (on the blocks, not the body: the
// line ends between blocks are no text). A numbered paragraph that does not follow one at its indent starts a list of its own.
//
// Reading parses the page with the browser's HTML parser (Dom/HtmlBuilder.hpp, after the encoding is found by Dom/LegacyEncodings.hpp) and
// walks the body: block elements (p, div, h1-h6, li, blockquote, pre, tr, address, ...) start paragraphs; ul/ol give bullet or number lists
// and their nesting the indent; b/strong, i/em, u/ins, s/strike/del, font (face, size, color), code/tt/kbd/samp, sub/sup, small/big, and the
// style attribute's font-family, font-size, font-weight, font-style, text-decoration, color, text-align, margin-left, text-indent,
// line-height, margin-bottom and page-break-before / break-before set the styles, and so do the rules of <style> sheets whose selectors are
// a tag, a class or both (others are passed over); <br> is a soft line break; <pre> and white-space: pre / pre-wrap keep spaces and line
// ends; white space elsewhere collapses as CSS says. Word's list paragraphs (mso-list) read as list items. Scripts, styles, head content, templates, images and form controls are passed over.
// The page is untrusted: a page the parser cannot hold (Dom::Document::kMaxNodes) is read as far as it went.
#pragma once
#include "Utility/ArrayView.hpp"
#include "Utility/String.hpp"
#include "WordProcessor/Document.hpp"

namespace wordprocessor {

// True if the bytes (after a byte order mark and white space) begin with "<!DOCTYPE html", "<html", or begin as XHTML does.
bool looks_like_html(ConstByteView data);

// Replaces `out` with the page's content. OutOfMemory; TooLarge. Reading never fails on content. On failure `out` is an empty document.
[[nodiscard]] Status read_html(ConstByteView data, Document* out);
[[nodiscard]] Status write_html(const Document& document, String* out);

}  // namespace wordprocessor
