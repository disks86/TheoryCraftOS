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

// OpenDocument text (ISO/IEC 26300, ODF 1.3: .odt, LibreOffice's and OpenOffice's own format, which Word and Google Docs read and write too),
// its template (.ott), and the flat form that holds the whole document in one XML file (.fodt).
//
// Writing produces a package (a zip archive whose first member is the uncompressed "mimetype", then content.xml, styles.xml, meta.xml,
// settings.xml and META-INF/manifest.xml) or a flat document that says everything the model holds: fonts, sizes, bold, italic, underline,
// strikethrough, colours, alignment, indents, line spacing, space after, page breaks, soft line breaks, tabs, and bulleted and numbered
// lists (text:list with a list style). Each distinct character and paragraph look is one automatic style.
//
// Reading takes content.xml (or the flat document's office:body) and resolves text properties and paragraph properties through the
// automatic styles, the common styles of styles.xml with their parent-style-name chains, and the default styles. Headings (text:h) become
// bold text of heading_size() (FormatCommon.hpp) where their style gives no size. text:list nesting gives a list item's level and its list
// style says bullet or number; text:s, text:tab, text:line-break and soft page breaks are honoured; spans, links, fields and table cells keep
// their text; tracked deletions, annotations, notes' bodies, frames' pictures and the like are passed over. The file is untrusted: sizes are
// limited (below), and a file damaged inside opens with what could be read.
#pragma once
#include <stdint.h>

#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"
#include "WordProcessor/Document.hpp"

namespace wordprocessor {

inline constexpr uint64_t kOdtMaxPartBytes = 64ull << 20;   // content.xml or styles.xml, inflated; a flat file is limited the same way
inline constexpr uint32_t kOdtMaxStyles = 8192;              // automatic and common styles together; the rest are not seen
inline constexpr uint32_t kOdtMaxStyleDepth = 32;            // parent-style-name links followed from one style

// True if the bytes are a zip archive whose "mimetype" member names an OpenDocument text or text template, or that has no stored mimetype but
// a content.xml (nothing is unpacked here: read_odt() then finds out whether that content has an office:text body, InvalidData if not).
bool looks_like_odt(ConstByteView data);
// True if the bytes are an XML document whose root is office:document with office:mimetype of a text document or template.
bool looks_like_fodt(ConstByteView data);

// Replaces `out` with the file's content (.odt or .ott). InvalidData if it is not one; OutOfMemory; TooLarge. On failure `out` is an empty
// document.
[[nodiscard]] Status read_odt(ConstByteView data, Document* out);
[[nodiscard]] Status read_fodt(ConstByteView data, Document* out);

// Replaces `*out` with the document as a package; `is_template` writes a text template (.ott). The same document gives the same bytes.
[[nodiscard]] Status write_odt(const Document& document, bool is_template, ByteBuffer* out);
// Replaces `*out` with the document as one flat XML file (.fodt).
[[nodiscard]] Status write_fodt(const Document& document, String* out);

}  // namespace wordprocessor
