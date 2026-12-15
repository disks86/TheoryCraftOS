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

// Every file format of the word processor in one place: which formats there are, what a file's name says it is, what its content says it
// is, and reading and writing any of them. The application and the view go through here; each format has its own header (Rtf.hpp,
// Docx.hpp, Doc.hpp, Odt.hpp, Html.hpp, Markdown.hpp).
#pragma once
#include <stdint.h>

#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/StringView.hpp"
#include "WordProcessor/Document.hpp"

namespace wordprocessor {

enum class FileFormat : uint8_t {
  Docx,       // Word document (.docx)
  Docm,       // Word macro-enabled document (.docm)
  Dotx,       // Word template (.dotx)
  Dotm,       // Word macro-enabled template (.dotm)
  Doc,        // Word 97-2003 document (.doc)
  Dot,        // Word 97-2003 template (.dot)
  Odt,        // OpenDocument text (.odt)
  Ott,        // OpenDocument text template (.ott)
  Wps,        // Microsoft Works document (.wps)
  Fodt,       // Flat OpenDocument text (.fodt)
  Rtf,        // Rich Text Format (.rtf)
  Html,       // Web page (.html, .htm)
  Markdown,   // Markdown (.md, .markdown)
  Text,       // Plain text (.txt, and any name this table does not know)
  Count,
};

struct FormatInfo {
  StringView name;          // for people: "Word Document"
  StringView extension;     // the one a saved file gets, without the dot: "docx"
  StringView extensions;    // every extension that names it, ';' between them: "html;htm" (the form of FileDialog::Filter)
  bool keeps_styles;        // fonts, sizes and colours survive (false: only what the format can say: Markdown, plain text)
};

const FormatInfo& format_info(FileFormat format);

// The format the name's extension stands for (the case of its letters does not matter). False if the name has no extension this table
// knows; then *format is left alone.
bool format_for_name(StringView path, FileFormat* format);

// What the bytes are, whatever the file is called: an RTF file, a compound file (Doc, or Dot if the name says so), a zip archive holding a
// Word package (Docx; Docm, Dotx, Dotm if the name says so) or an OpenDocument one (Odt, or Ott if the name says so), a flat OpenDocument
// file, a Works document, or a web page. Content that has no mark of its own (Markdown, plain text) is what `named` says when that is Markdown, Text
// otherwise. A name that says one format for bytes of another loses: the content decides. A zip archive or compound file that holds no
// document, named as a Word, OpenDocument or Works file, is that format (its reader then says InvalidData) rather than text.
FileFormat detect_format(ConstByteView data, FileFormat named);

// Replaces `out` with the file's content read as `format`. The statuses are those of the format's reader. On failure `out` is an empty
// document.
[[nodiscard]] Status read_document(ConstByteView data, FileFormat format, Document* out);

// Replaces `*out` with the document written as `format`. On failure `*out` is empty.
[[nodiscard]] Status write_document(const Document& document, FileFormat format, ByteBuffer* out);

}  // namespace wordprocessor
