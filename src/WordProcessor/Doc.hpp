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

// Word 97-2003 documents (.doc and the template .dot: [MS-DOC], the binary format of Word 8 to 11, which every word processor still reads).
// The file is a compound file (Media/CompoundFile.hpp) holding the WordDocument stream (the File Information Block, the text and the
// formatting pages) and a table stream (0Table or 1Table: the piece table, the bin tables, the style sheet, the font table, lists).
//
// Writing produces a Word 97 file (nFib 0xC1, the table stream 1Table) that Word, LibreOffice and AbiWord open: the text in Unicode in one
// piece, a style sheet with the built-in styles, a font table of the three families' fonts, character formatting (font, size, bold, italic,
// underline, strikethrough, colour) and paragraph formatting (alignment, indents, line spacing, space after, page break before) as sprms in
// formatted disk pages, and bulleted and numbered paragraphs through a list table and its overrides (one list for the bullets, and one for
// each run of numbered paragraphs, so their numbers start again where the layout's do). A .dot is the same with the template bit of the FIB
// set.
//
// Reading takes any Word 97-2003 file (and those later Words save in that format): the piece table (compressed cp1252 pieces and Unicode
// ones), character and paragraph properties from the bin tables' pages resolved through the style sheet, the font table, and lists
// (sprmPIlvl/sprmPIlfo with the list table's level formats). Fields keep their result, tables' cell marks end paragraphs, pictures and other
// special characters are passed over, and so is everything after the main document (footnotes, headers, comments, text boxes). Encrypted
// files (fEncrypted) are InvalidData, and so are the files of Word 6 and 95 (nFib below 0xC0): their FIB, style sheet, font table and
// one-byte sprms are of another format, which [MS-DOC] does not describe. The file is untrusted: sizes and counts are limited (below), and a
// file damaged inside opens with what could be read.
#pragma once
#include <stdint.h>

#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "WordProcessor/Document.hpp"

namespace wordprocessor {

inline constexpr uint64_t kDocMaxStreamBytes = 128ull << 20;   // WordDocument, the table stream, Data
inline constexpr uint32_t kDocMaxPieces = 1u << 16;
inline constexpr uint32_t kDocMaxStyles = 4096;
inline constexpr uint32_t kDocMaxLists = 4096;

// True if the bytes begin as a compound file does and it has a WordDocument stream.
bool looks_like_doc(ConstByteView data);

// Replaces `out` with the file's content. InvalidData if it is not a Word document (not a compound file, no WordDocument stream, a FIB this
// reader does not know, or encrypted); OutOfMemory; TooLarge. On failure `out` is an empty document.
[[nodiscard]] Status read_doc(ConstByteView data, Document* out);

// Replaces `*out` with the document as a Word 97-2003 file; `is_template` sets the FIB's fDot (a .dot). The same document gives the same
// bytes. OutOfMemory; TooLarge. On failure `*out` is empty.
[[nodiscard]] Status write_doc(const Document& document, bool is_template, ByteBuffer* out);

}  // namespace wordprocessor
