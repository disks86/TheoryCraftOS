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

// TrueType fonts for embedding in a PDF file (ISO 32000-1, 9.9): the facts a font descriptor gives about a font, and a subset of the
// font holding only the glyphs a document uses.
//
// The subset keeps every glyph its number (a CIDFontType2 font with /CIDToGIDMap /Identity shows glyph n for code n), keeps the outlines
// of the glyphs asked for, of .notdef and of every component of a composite glyph among them, and leaves the other glyphs empty. Glyphs
// past the last one kept are dropped, so the subset's glyph count is the highest kept number plus one. It holds the tables a PDF
// consumer reads: head, hhea, maxp, hmtx, loca (long offsets), glyf, the hinting programs cvt, fpgm and prep when the font has them,
// OS/2, post (as version 3, without glyph names), and a cmap that maps no character (a PDF finds the glyphs by number, but some font
// readers will not take a font without the table). It has no name table: a PDF names the font in its dictionary. Table checksums and head.checkSumAdjustment are right, and the tables are in tag order.
//
// Everything is read through bounds checks; a damaged font gives InvalidData, never a read outside it.
#pragma once
#include <stdint.h>

#include "Allocators/IAllocator.hpp"
#include "Document/Pdf/PdfWriter.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace document::pdf {

// What a font descriptor says about a font (9.8), in the font's units unless said otherwise.
struct TrueTypeFacts {
  uint32_t units_per_em = 1000;
  uint32_t glyph_count = 0;
  int32_t x_min = 0, y_min = 0, x_max = 0, y_max = 0;   // head: the box around every glyph
  int32_t ascent = 0, descent = 0;                       // hhea (descent negative, below the baseline)
  int32_t cap_height = 0;                                // OS/2 version 2 and later; else 0
  int32_t italic_angle = 0;                              // post: degrees counter-clockwise from the vertical, 16.16 fixed point
  uint16_t weight = 400;                                 // OS/2 usWeightClass (400 without OS/2)
  uint16_t fs_type = 0;                                  // OS/2: the embedding permissions
  bool fixed_pitch = false;                              // post.isFixedPitch
  bool serif = false;                                    // OS/2 sFamilyClass or PANOSE says it has serifs
  bool italic = false;                                   // head.macStyle
  bool bold = false;

  // OS/2 fsType (OpenType 1.9): bit 1 alone forbids embedding ("restricted licence"); bit 9 allows only bitmaps, which a glyf font has
  // none of. Preview & Print, Editable and Installable fonts may be embedded.
  bool may_embed() const { return (fs_type & 0x000F) != 0x0002 && !(fs_type & 0x0200); }
  // Bit 8: the font may be embedded only whole.
  bool may_subset() const { return !(fs_type & 0x0100); }
};

// Reads the facts of a TrueType font (an sfnt with glyf outlines; a collection or CFF outlines are InvalidData).
[[nodiscard]] Status read_truetype_facts(ConstByteView sfnt, TrueTypeFacts* out);

// The subset of `sfnt` keeping the glyphs `glyphs` names (in any order; repeats do not matter) into `out` (cleared first). InvalidData if
// the font is damaged or a glyph number is not in it; on failure `out` is empty.
[[nodiscard]] Status subset_truetype(ConstByteView sfnt, ArrayView<const uint32_t> glyphs, allocators::IAllocator& allocator, ByteBuffer* out);

}  // namespace document::pdf
