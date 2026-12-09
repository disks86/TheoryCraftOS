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

// The file of the Presenter application (docs/Presenter.md): a PowerPoint presentation (.pptx, ECMA-376 / ISO 29500 PresentationML), the
// format every presentation program reads and writes. It is a zip archive (Media/Zip.hpp) of XML parts (Xml.hpp) and pictures.
//
// Writing produces a package that says everything the model (Deck.hpp) holds: the slide size, each slide's background, transition and
// speaker notes, and its shapes - text boxes, rectangles, ellipses, lines and pictures - with their places, fills and outlines and their
// text with its fonts, sizes, styles, colours, alignment, lists, indents and spacing. Every property is written on the slide itself, so
// that nothing depends on what a reader inherits from the theme, the master and the four layouts that go with it. A picture is written
// as the file it came from (once, however many shapes show it), or as PNG when that file is of a kind Office does not read.
//
// Reading takes the same from any presentation: it follows the package's relationships from the slide to its layout, master and theme,
// and resolves from them what the slide leaves unsaid (a placeholder's place and anchor, a paragraph level's font, size, colour, bullet
// and alignment, theme colours with their transforms). Groups are flattened, a table becomes a text box with its cells' text; charts,
// SmartArt, embedded objects, sound and video are passed over. The file is untrusted: sizes are limited (below), and a file that is
// damaged inside (a slide part that is missing or cut short, a picture that does not decode) opens with what could be read.
#pragma once
#include <stdint.h>

#include "Presentation/Deck.hpp"
#include "Presentation/Xml.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace presentation {

// --- The reader's limits (the model's own are Deck::kMaxSlides, Slide::kMaxShapes, Slide::kMaxNotesBytes, kMaxPictureBytes and the
// limits of wordprocessor::Document for a shape's text).
// One XML part, inflated. A larger part is as if it were missing (TooLarge if it is the presentation part itself).
inline constexpr uint64_t kPptxMaxPartBytes = 64ull << 20;
// Everything one read inflates: all XML parts and pictures together. Past it: TooLarge.
inline constexpr uint64_t kPptxMaxTotalBytes = 512ull << 20;
// The pixels of all the different pictures of a presentation together. A picture past it is left out.
inline constexpr uint64_t kPptxMaxPicturePixels = 1ull << 27;
// Different picture files (whether they decode or not); shapes that show more are left out.
inline constexpr uint32_t kPptxMaxPictures = 2048;
// Relationships of one part; the rest are not seen.
inline constexpr uint32_t kPptxMaxRelationships = 4096;
// Different layouts, masters and themes; slides that use more get none (no inherited places or styles).
inline constexpr uint32_t kPptxMaxSheets = 512;
// Placeholders of one layout or master; the rest are not seen.
inline constexpr uint32_t kPptxMaxPlaceholders = 64;
// Groups (and alternate content) inside each other; what is deeper is left out.
inline constexpr uint32_t kPptxMaxGroupDepth = 16;
// Elements inside each other in one part; a part that is deeper is read up to there.
inline constexpr uint32_t kPptxMaxXmlDepth = xml::Reader::kMaxDepth;

// True if the bytes begin as a zip archive does (a .pptx is one).
bool looks_like_pptx(ConstByteView data);

// Replaces `out` with the file's content. InvalidData if it is not a presentation (not a zip archive, or no presentation part: the one
// the package's relationships name, or ppt/presentation.xml); OutOfMemory; TooLarge past the model's limits (slides, shapes on a slide,
// a shape's text) or the reader's own (above). On failure `out` is a new presentation (Deck::reset()). A file that is damaged inside
// opens with what could be read, and so does one that says more than the model holds.
[[nodiscard]] Status read_pptx(ConstByteView data, Deck* out);

// Replaces `*out` with the presentation as a .pptx file. The same presentation always gives the same bytes. OutOfMemory; TooLarge if the
// file would pass 4 GiB. On failure `*out` is empty.
[[nodiscard]] Status write_pptx(const Deck& deck, ByteBuffer* out);

}  // namespace presentation
