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

#include "WordProcessor/Formats.hpp"

#include "Utility/String.hpp"
#include "WordProcessor/Doc.hpp"
#include "WordProcessor/Docx.hpp"
#include "WordProcessor/Html.hpp"
#include "WordProcessor/Markdown.hpp"
#include "WordProcessor/Odt.hpp"
#include "WordProcessor/Rtf.hpp"
#include "WordProcessor/Works.hpp"

namespace wordprocessor {

namespace {

constexpr FormatInfo kFormats[static_cast<uint32_t>(FileFormat::Count)] = {
    {"Word Document", "docx", "docx", true},
    {"Word Macro-Enabled Document", "docm", "docm", true},
    {"Word Template", "dotx", "dotx", true},
    {"Word Macro-Enabled Template", "dotm", "dotm", true},
    {"Word 97-2003 Document", "doc", "doc", true},
    {"Word 97-2003 Template", "dot", "dot", true},
    {"OpenDocument Text", "odt", "odt", true},
    {"OpenDocument Text Template", "ott", "ott", true},
    {"Works Document", "wps", "wps", true},
    {"Flat OpenDocument Text", "fodt", "fodt", true},
    {"Rich Text Format", "rtf", "rtf", true},
    {"Web Page", "html", "html;htm;xhtml", true},
    {"Markdown", "md", "md;markdown", false},
    {"Plain Text", "txt", "txt;text", false},
};

constexpr char lower(char c) { return static_cast<uint8_t>(c - 'A') < 26 ? static_cast<char>(c + 32) : c; }

bool equals_ignoring_case(StringView a, StringView b) {
  if (a.size() != b.size()) return false;
  for (uint64_t i = 0; i < a.size(); ++i)
    if (lower(a[i]) != lower(b[i])) return false;
  return true;
}

// The extension of the path's last name, without the dot ("" if it has none).
StringView extension_of(StringView path) {
  uint64_t at = path.size();
  while (at > 0 && path[at - 1] != '/' && path[at - 1] != '.') --at;
  if (at == 0 || path[at - 1] != '.') return StringView();
  return path.substr(at);
}

Status put_text(const String& text, Status status, ByteBuffer* out) {
  if (status != Status::Ok) [[unlikely]] return status;
  if (!out->append(text.view().bytes())) [[unlikely]] {
    out->clear();
    return Status::OutOfMemory;
  }
  return Status::Ok;
}

}  // namespace

const FormatInfo& format_info(FileFormat format) {
  const uint32_t index = static_cast<uint32_t>(format);
  return kFormats[index < static_cast<uint32_t>(FileFormat::Count) ? index : static_cast<uint32_t>(FileFormat::Text)];
}

bool format_for_name(StringView path, FileFormat* format) {
  const StringView extension = extension_of(path);
  if (extension.empty()) return false;
  for (uint32_t i = 0; i < static_cast<uint32_t>(FileFormat::Count); ++i) {
    const StringView list = kFormats[i].extensions;
    uint64_t from = 0;
    while (from <= list.size()) {
      uint64_t to = list.find(';', from);
      if (to == StringView::npos) to = list.size();
      if (equals_ignoring_case(list.substr(from, to - from), extension)) {
        *format = static_cast<FileFormat>(i);
        return true;
      }
      from = to + 1;
    }
  }
  return false;
}

FileFormat detect_format(ConstByteView data, FileFormat named) {
  if (looks_like_rtf(data)) return FileFormat::Rtf;
  if (looks_like_doc(data)) return named == FileFormat::Dot ? FileFormat::Dot : FileFormat::Doc;
  if (looks_like_works(data)) return FileFormat::Wps;
  if (looks_like_docx(data)) {
    const bool word = named == FileFormat::Docm || named == FileFormat::Dotx || named == FileFormat::Dotm;
    return word ? named : FileFormat::Docx;
  }
  if (looks_like_odt(data)) return named == FileFormat::Ott ? FileFormat::Ott : FileFormat::Odt;
  if (looks_like_fodt(data)) return FileFormat::Fodt;
  // A zip archive or a compound file that is none of those, named as one of the formats that are: a damaged document, which its reader
  // refuses, rather than text to show.
  const StringView head(data);
  const bool container = head.starts_with(StringView("PK\x03\x04", 4)) || head.starts_with(StringView("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8));
  static_assert(static_cast<uint32_t>(FileFormat::Wps) == static_cast<uint32_t>(FileFormat::Ott) + 1, "the container formats come first");
  if (container && static_cast<uint32_t>(named) <= static_cast<uint32_t>(FileFormat::Wps)) return named;
  // A web page says so at its start; a Markdown file may hold HTML too, so its name is believed when it says Markdown.
  if (named != FileFormat::Markdown && looks_like_html(data)) return FileFormat::Html;
  if (named == FileFormat::Html) return FileFormat::Html;
  return named == FileFormat::Markdown ? FileFormat::Markdown : FileFormat::Text;
}

Status read_document(ConstByteView data, FileFormat format, Document* out) {
  switch (format) {
    case FileFormat::Docx:
    case FileFormat::Docm:
    case FileFormat::Dotx:
    case FileFormat::Dotm: return read_docx(data, out);
    case FileFormat::Doc:
    case FileFormat::Dot: return read_doc(data, out);
    case FileFormat::Odt:
    case FileFormat::Ott: return read_odt(data, out);
    case FileFormat::Fodt: return read_fodt(data, out);
    case FileFormat::Wps: return read_works(data, out);
    case FileFormat::Rtf: return read_rtf(data, out);
    case FileFormat::Html: return read_html(data, out);
    case FileFormat::Markdown: return read_markdown(data, out);
    case FileFormat::Text:
    case FileFormat::Count: break;
  }
  return read_plain_text(data, out);
}

Status write_document(const Document& document, FileFormat format, ByteBuffer* out) {
  out->clear();
  String text(document.allocator());
  switch (format) {
    case FileFormat::Docx: return write_docx(document, DocxKind::Document, out);
    case FileFormat::Docm: return write_docx(document, DocxKind::MacroDocument, out);
    case FileFormat::Dotx: return write_docx(document, DocxKind::Template, out);
    case FileFormat::Dotm: return write_docx(document, DocxKind::MacroTemplate, out);
    case FileFormat::Doc: return write_doc(document, false, out);
    case FileFormat::Dot: return write_doc(document, true, out);
    case FileFormat::Odt: return write_odt(document, false, out);
    case FileFormat::Ott: return write_odt(document, true, out);
    case FileFormat::Wps: return write_works(document, out);
    case FileFormat::Fodt: return put_text(text, write_fodt(document, &text), out);
    case FileFormat::Rtf: return put_text(text, write_rtf(document, &text), out);
    case FileFormat::Html: return put_text(text, write_html(document, &text), out);
    case FileFormat::Markdown: return put_text(text, write_markdown(document, &text), out);
    case FileFormat::Text:
    case FileFormat::Count: break;
  }
  return put_text(text, write_plain_text(document, &text), out);
}

}  // namespace wordprocessor
