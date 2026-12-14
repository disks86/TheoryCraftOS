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

// Word documents (.docx, ECMA-376 / ISO 29500 WordprocessingML), the format Word, LibreOffice, Google Docs and Pages exchange documents in, with
// its macro-enabled (.docm) and template (.dotx, .dotm) kinds, which differ only in the content type of the main part. The file is a zip archive
// (Media/Zip.hpp) of XML parts (Presentation/Xml.hpp).
//
// Writing produces a package that says everything the model holds: fonts, sizes, bold, italic, underline, strikethrough, colours, alignment,
// indents, line spacing, space after, page breaks, soft line breaks, tabs, and bulleted and numbered paragraphs (through a numbering part with
// one bulleted and one numbered list definition). Every property is written on the paragraph or run itself, so nothing depends on what a
// reader inherits from the style part.
//
// Reading follows the package's relationships to the main document part (word/document.xml when there are none) and its style and numbering
// parts, and resolves a run's and a paragraph's properties through the document defaults, the paragraph style and its basedOn chain, the
// character style, and direct formatting; theme fonts are mapped through the theme part. Headings ("Heading 1" ..) become bold text of
// heading_size() (FormatCommon.hpp) where the style gives no size. A table's cells become paragraphs; text boxes, the results of fields,
// hyperlinks, smart tags, content controls and inserted revisions keep their text; deleted revisions, field instructions, pictures,
// headers, footers, footnotes and comments are passed over. The file is untrusted: sizes are limited (below), and a file damaged inside opens
// with what could be read.
#pragma once
#include <stdint.h>

#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "WordProcessor/Document.hpp"

namespace wordprocessor {

// One XML part, inflated. A larger part is as if it were missing (TooLarge if it is the main document part).
inline constexpr uint64_t kDocxMaxPartBytes = 64ull << 20;
// Styles in the style part, numbering definitions and their instances: the rest are not seen.
inline constexpr uint32_t kDocxMaxStyles = 4096;
inline constexpr uint32_t kDocxMaxNumberings = 4096;
// basedOn links followed from one style.
inline constexpr uint32_t kDocxMaxStyleDepth = 32;

enum class DocxKind : uint8_t {
  Document,        // .docx
  MacroDocument,   // .docm (the model has no macros: the package has none)
  Template,        // .dotx
  MacroTemplate,   // .dotm
};

// True if the bytes are a zip archive that holds a WordprocessingML package (a [Content_Types].xml naming a wordprocessingml main part, or a
// word/document.xml). It reads the zip directory in place and allocates nothing, so the content types are looked into only where they are
// stored: a package whose main part has another name and whose content types are deflated is not recognized (read_docx still reads it).
bool looks_like_docx(ConstByteView data);

// Replaces `out` with the file's content (any of the four kinds). InvalidData if it is not a Word document (not a zip archive, or no main
// part); OutOfMemory; TooLarge past the model's limits or kDocxMaxPartBytes for the main part. On failure `out` is an empty document.
[[nodiscard]] Status read_docx(ConstByteView data, Document* out);

// Replaces `*out` with the document as a package of that kind. The same document always gives the same bytes. OutOfMemory; TooLarge if the
// package would pass what media::ZipWriter writes. On failure `*out` is empty.
[[nodiscard]] Status write_docx(const Document& document, DocxKind kind, ByteBuffer* out);

}  // namespace wordprocessor
