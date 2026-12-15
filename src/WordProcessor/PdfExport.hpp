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

// Writes a document as a PDF file (Document/Pdf/PdfWriter.hpp): one PDF page for each page the layout makes, drawn by the same walk the
// view and the printer draw with (PagePainter), so the PDF shows the pages as the word processor shows them.
//
// The text is real text, in the fonts it is set in: each face of the font set the document uses is embedded as a subset (a Type 0 font
// with a CIDFontType2 descendant, Identity-H, the glyph numbers of the font, and a ToUnicode map from the characters the glyphs were
// shaped from), so the text can be searched and copied. Each line's glyphs stand exactly where the layout put them (TJ adjustments correct
// the reader's pen where it would drift from the layout's: blanks of justified lines, tabs, rounding). Underlines and strikethroughs are
// filled rectangles; bullets and numbers are text. Tabs and soft line breaks draw nothing.
//
// Glyphs no font file can give - the console font's and the box of a character no font has (font::FontSet::kFaceBitmap, kFaceTofu) -
// and the glyphs of a font whose licence forbids embedding (OS/2 fsType) are drawn by a Type 3 font whose glyphs are their shapes:
// the console font's pixels as filled squares, the box as a frame, a TrueType glyph as its outline. Their characters are in the Type 3
// font's ToUnicode map too.
//
// The layout is made at kPdfZoom, 100 percent: the zoom the view shows a document at first, so the PDF has the view's pages, line for line
// and page for page, and every glyph and line stands where the view draws it at 96 dots to the inch. (A layout at a higher zoom would
// be finer but is not the same layout: DocumentLayout rounds each line's height up to a whole pixel of its zoom, so at 375 percent, where
// a pixel is exactly a fifth of a point, the lines drifted up to eight pixels of 96 dpi from the view's by the foot of a page, and a line
// could go to another page.) Horizontally the layout's positions are 1/64 pixel, 1/85 point, and are kept exactly; vertically they are
// whole pixels, 0.75 point, as on the screen.
#pragma once
#include "Utility/ByteBuffer.hpp"
#include "Utility/StringView.hpp"
#include "WordProcessor/Document.hpp"
#include "WordProcessor/DocumentLayout.hpp"
#include "WordProcessor/FontMeasurer.hpp"

namespace wordprocessor {

inline constexpr uint32_t kPdfZoom = 100;   // percent: 96 pixels to the inch, 0.75 point to the pixel
static_assert(kPdfZoom >= DocumentLayout::kMinZoom && kPdfZoom <= DocumentLayout::kMaxZoom);

struct PdfExportOptions {
  // False: no font is embedded; every glyph is drawn as its outline by Type 3 fonts (what a font that may not be embedded gets).
  bool embed_fonts = true;
};

// Replaces `*out` with the document as a PDF file whose pages are `page` (the sheet and margins the view lays it out on) and whose title
// is `title` (shown by readers in place of the file's name; may be empty). The fonts are those of `measurer`. The same document gives the
// same bytes. OutOfMemory, TooLarge (past the PDF writer's limits) or InvalidData (a font of the font set is damaged); on failure `*out`
// is empty.
[[nodiscard]] Status export_pdf(const Document& document, FontMeasurer& measurer, const PageSetup& page, StringView title, ByteBuffer* out,
                                const PdfExportOptions& options = PdfExportOptions());

}  // namespace wordprocessor
