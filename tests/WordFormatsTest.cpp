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

// Host test of the word processor's formats as one (src/WordProcessor/Formats.hpp): what a name says, what content says, and a document with
// everything the model holds written and read back through every format, which must give the same document (what Markdown and plain text
// can say of it, for those two) and, written again, the same bytes. Each format has its own test of its reader and writer (DocxTest, DocTest,
// OdtTest, HtmlMarkdownTest, WordProcessorTest for RTF). Run with tests/run_host_tests.sh WordFormatsTest (ASan and UBSan).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>

#include "WordProcessor/Document.hpp"
#include "WordProcessor/FormatCommon.hpp"
#include "WordProcessor/Formats.hpp"

using namespace wordprocessor;

static int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAILED line %d: %s\n", __LINE__, #cond); ++g_failed; } } while (0)

namespace {

struct TestAllocator final : allocators::IAllocator {
  int64_t left = -1;   // allocations that still succeed; -1: all of them
  bool take() {
    if (left < 0) return true;
    if (left == 0) return false;
    --left;
    return true;
  }
  void* allocate(uint64_t n) override { return n && take() ? malloc(n) : nullptr; }
  void* allocate_aligned(uint64_t n, uint64_t a) override {
    const uint64_t align = a < 16 ? 16 : a;
    return n && take() ? aligned_alloc(align, (n + align - 1) / align * align) : nullptr;
  }
  void deallocate(void* p) override { free(p); }
};

std::string str(StringView v) { return std::string(v.data(), v.size()); }
StringView sv_of(const std::string& s) { return StringView(s.data(), s.size()); }
ConstByteView bytes_of(const char* s) { return ConstByteView(reinterpret_cast<const uint8_t*>(s), strlen(s)); }
Range range(uint32_t p0, uint32_t o0, uint32_t p1, uint32_t o1) { return Range{Position{p0, o0}, Position{p1, o1}}; }

TextStyle with(uint8_t flags) {
  TextStyle style;
  style.flags = flags;
  return style;
}

std::string text_of(const Document& document) {
  String out(document.allocator());
  CHECK(document.text(&out));
  return str(out.view());
}

// The runs as "start-end:what"; without `styles` only what Markdown can say (the flags and monospace), runs that differ in nothing else
// being one.
std::string runs_of(const Paragraph& paragraph, bool styles) {
  std::string out, last_what;
  uint32_t start = 0, last_start = 0;
  for (const Run& run : paragraph.runs()) {
    std::string what;
    if (run.style.bold()) what += 'B';
    if (run.style.italic()) what += 'I';
    if (run.style.underline()) what += 'U';
    if (run.style.strike()) what += 'S';
    if (run.style.family == FontFamily::Mono) what += "m";
    if (!styles) {
      if (start != 0 && what == last_what) {
        out.erase(out.rfind(' ') == std::string::npos ? 0 : out.rfind(' ') + 1);
        start = last_start;
      }
      if (!out.empty()) out += ' ';
      out += std::to_string(start) + "-" + std::to_string(run.end) + ":" + what;
      last_what = what;
      last_start = start;
      start = run.end;
      continue;
    }
    if (!out.empty()) out += ' ';
    out += std::to_string(start) + "-" + std::to_string(run.end) + ":";
    if (run.style.bold()) out += 'B';
    if (run.style.italic()) out += 'I';
    if (run.style.underline()) out += 'U';
    if (run.style.strike()) out += 'S';
    if (run.style.family == FontFamily::Mono) out += "m";
    if (styles) {
      if (run.style.size != TextStyle::kDefaultSize) out += "s" + std::to_string(run.style.size);
      if (run.style.family == FontFamily::Serif) out += "serif";
      if (run.style.color != 0xFF000000u) out += "c" + std::to_string(run.style.color & 0xFFFFFF);
    }
    start = run.end;
  }
  return out;
}

std::string paragraph_of(const ParagraphStyle& s) {
  return "a" + std::to_string(static_cast<int>(s.alignment)) + " l" + std::to_string(s.left_indent) + " f" + std::to_string(s.first_indent) + " ls" +
         std::to_string(s.line_spacing) + " sa" + std::to_string(s.space_after) + " list" + std::to_string(static_cast<int>(s.list)) +
         (s.page_break_before ? " pb" : "");
}

// The document as text, one line per paragraph: its paragraph style (when `paragraphs`), runs and text. Empty paragraphs say nothing of the
// style of their (absent) characters: not every format keeps it.
std::string describe(const Document& d, bool styles, bool paragraphs) {
  std::string out;
  for (uint32_t i = 0; i < d.paragraph_count(); ++i) {
    const Paragraph& p = d.paragraph(i);
    if (paragraphs) out += paragraph_of(p.style()) + " | ";
    else out += std::string("list") + std::to_string(static_cast<int>(p.style().list)) + " l" + std::to_string(p.style().list != ListKind::None ? p.style().left_indent : 0) + " | ";
    if (p.size() != 0) out += runs_of(p, styles) + " | ";
    out += str(p.text()) + "\n";
  }
  return out;
}

void build_sample(Document* d) {
  Position end;
  CHECK(d->replace(Range(), "Title of the Document\nA paragraph with bold, italic, underlined and struck text in three fonts. Braces {like these} and a back\\slash.\n"
                            "caf\xC3\xA9 \xE2\x82\xAC 100 \xE2\x80\x9Cquoted\xE2\x80\x9D \xF0\x9F\x98\x80 \xE6\x97\xA5\xE6\x9C\xAC <tag> & *stars* _under_ #hash\n"
                            "first item\nsecond item\none\ntwo\ndeeper\nthree\nplain after the list\ntab\there, and a soft\xE2\x80\xA8line break\nlast",
                   nullptr, EditKind::Other, &end) == Status::Ok);
  TextStyle title = with(TextStyle::kBold);
  title.size = 48;
  title.family = FontFamily::Serif;
  title.color = 0xFF1F4E79;
  CHECK(d->set_text_style(range(0, 0, 0, 21), text_mask::kAll, title) == Status::Ok);
  CHECK(d->set_text_style(range(1, 17, 1, 21), text_mask::kBold, with(TextStyle::kBold)) == Status::Ok);
  CHECK(d->set_text_style(range(1, 23, 1, 29), text_mask::kItalic, with(TextStyle::kItalic)) == Status::Ok);
  CHECK(d->set_text_style(range(1, 31, 1, 41), text_mask::kUnderline, with(TextStyle::kUnderline)) == Status::Ok);
  CHECK(d->set_text_style(range(1, 46, 1, 52), text_mask::kStrike, with(TextStyle::kStrike)) == Status::Ok);
  TextStyle mono;
  mono.family = FontFamily::Mono;
  mono.size = 18;
  CHECK(d->set_text_style(range(1, 76, 1, 88), text_mask::kFamily | text_mask::kSize, mono) == Status::Ok);
  TextStyle red;
  red.color = 0xFFC00000;
  CHECK(d->set_text_style(range(2, 0, 2, 5), text_mask::kColor, red) == Status::Ok);
  ParagraphStyle style;
  style.alignment = Alignment::Center;
  style.space_after = 240;
  CHECK(d->set_paragraph_style(range(0, 0, 0, 0), paragraph_mask::kAlignment | paragraph_mask::kSpaceAfter, style) == Status::Ok);
  style = ParagraphStyle();
  style.alignment = Alignment::Justify;
  style.first_indent = 360;
  style.line_spacing = 150;
  CHECK(d->set_paragraph_style(range(1, 0, 1, 0), paragraph_mask::kAll, style) == Status::Ok);
  style = ParagraphStyle();
  style.alignment = Alignment::Right;
  CHECK(d->set_paragraph_style(range(2, 0, 2, 0), paragraph_mask::kAll, style) == Status::Ok);
  style = ParagraphStyle();
  style.list = ListKind::Bullet;
  CHECK(d->set_paragraph_style(range(3, 0, 3, 0), paragraph_mask::kAll, style) == Status::Ok);
  style.left_indent = ParagraphStyle::kIndentStep;
  CHECK(d->set_paragraph_style(range(4, 0, 4, 0), paragraph_mask::kAll, style) == Status::Ok);
  style.list = ListKind::Number;
  style.left_indent = 0;
  CHECK(d->set_paragraph_style(range(5, 0, 6, 0), paragraph_mask::kAll, style) == Status::Ok);
  style.left_indent = ParagraphStyle::kIndentStep;
  CHECK(d->set_paragraph_style(range(7, 0, 7, 0), paragraph_mask::kAll, style) == Status::Ok);
  style.left_indent = 0;
  CHECK(d->set_paragraph_style(range(8, 0, 8, 0), paragraph_mask::kAll, style) == Status::Ok);
  style = ParagraphStyle();
  style.page_break_before = true;
  style.left_indent = 1440;
  style.first_indent = -720;
  CHECK(d->set_paragraph_style(range(10, 0, 10, 0), paragraph_mask::kAll, style) == Status::Ok);
}

void test_names() {
  struct Case {
    const char* path;
    bool known;
    FileFormat format;
  };
  const Case cases[] = {
      {"/Desktop/Documents/Letter.DOCX", true, FileFormat::Docx}, {"a.docm", true, FileFormat::Docm}, {"a.dotx", true, FileFormat::Dotx},
      {"a.dotm", true, FileFormat::Dotm}, {"a.doc", true, FileFormat::Doc}, {"a.Dot", true, FileFormat::Dot}, {"a.odt", true, FileFormat::Odt},
      {"a.ott", true, FileFormat::Ott}, {"a.WPS", true, FileFormat::Wps}, {"a.fodt", true, FileFormat::Fodt}, {"a.rtf", true, FileFormat::Rtf}, {"a.htm", true, FileFormat::Html},
      {"a.html", true, FileFormat::Html}, {"a.xhtml", true, FileFormat::Html}, {"README.md", true, FileFormat::Markdown},
      {"a.markdown", true, FileFormat::Markdown}, {"a.txt", true, FileFormat::Text}, {"a.tar.gz", false, FileFormat::Text},
      {"noextension", false, FileFormat::Text}, {"/folder.docx/name", false, FileFormat::Text}, {"trailing.", false, FileFormat::Text}, {"", false, FileFormat::Text},
  };
  for (const Case& c : cases) {
    FileFormat format = FileFormat::Text;
    const bool known = format_for_name(c.path, &format);
    CHECK(known == c.known && format == c.format);
    if (known != c.known || format != c.format) printf("  (%s)\n", c.path);
  }
  for (uint32_t i = 0; i < static_cast<uint32_t>(FileFormat::Count); ++i) {
    const FormatInfo& info = format_info(static_cast<FileFormat>(i));
    std::string name = "x." + str(info.extension);
    FileFormat back = FileFormat::Count;
    CHECK(!info.name.empty() && format_for_name(sv_of(name), &back) && back == static_cast<FileFormat>(i));
  }
}

void test_round_trips(TestAllocator& a) {
  Document sample(a);
  build_sample(&sample);
  const std::string full = describe(sample, true, true);
  const std::string emphasis = describe(sample, false, false);
  for (uint32_t i = 0; i < static_cast<uint32_t>(FileFormat::Count); ++i) {
    const FileFormat format = static_cast<FileFormat>(i);
    const FormatInfo& info = format_info(format);
    ByteBuffer bytes(a), again(a);
    CHECK(write_document(sample, format, &bytes) == Status::Ok && bytes.size() != 0);
    // What the content says it is (the name only for the formats with no mark of their own, and for templates).
    CHECK(detect_format(bytes.view(), format) == format);
    if (format != FileFormat::Markdown && format != FileFormat::Text && format != FileFormat::Html)
      CHECK(detect_format(bytes.view(), FileFormat::Text) == (format == FileFormat::Dot ? FileFormat::Doc : format == FileFormat::Ott ? FileFormat::Odt
                                                                  : format == FileFormat::Docm || format == FileFormat::Dotx || format == FileFormat::Dotm ? FileFormat::Docx : format));
    Document back(a);
    CHECK(read_document(bytes.view(), format, &back) == Status::Ok);
    if (format == FileFormat::Text) {
      CHECK(text_of(back) == text_of(sample));
    } else {
      const std::string got = info.keeps_styles ? describe(back, true, true) : describe(back, false, false);
      const std::string want = info.keeps_styles ? full : emphasis;
      CHECK(got == want);
      if (got != want) printf("  %s:\n--- wanted\n%s--- got\n%s", str(info.name).c_str(), want.c_str(), got.c_str());
    }
    // Written again, the same bytes (each writer is deterministic, and what it reads back is what it wrote).
    CHECK(write_document(back, format, &again) == Status::Ok && again.size() == bytes.size() && memcmp(again.view().data(), bytes.view().data(), bytes.size()) == 0);
  }
}

void test_detection(TestAllocator& a) {
  CHECK(detect_format(bytes_of("{\\rtf1 x}"), FileFormat::Docx) == FileFormat::Rtf);   // the content decides
  CHECK(detect_format(bytes_of("<!DOCTYPE html><p>x"), FileFormat::Text) == FileFormat::Html);
  CHECK(detect_format(bytes_of("  <html><body>x"), FileFormat::Text) == FileFormat::Html);
  CHECK(detect_format(bytes_of("Hello <b>x</b>"), FileFormat::Html) == FileFormat::Html);    // a page with no mark of its own, believed by its name
  CHECK(detect_format(bytes_of("<html> in a note"), FileFormat::Markdown) == FileFormat::Markdown);
  CHECK(detect_format(bytes_of("# Title"), FileFormat::Markdown) == FileFormat::Markdown);
  CHECK(detect_format(bytes_of("# Title"), FileFormat::Text) == FileFormat::Text);
  CHECK(detect_format(bytes_of("plain"), FileFormat::Docx) == FileFormat::Text);              // text called .docx is text
  CHECK(detect_format(bytes_of(""), FileFormat::Doc) == FileFormat::Text);
  // A container that holds no document, named as a format that is one: that format, so that its reader refuses it.
  CHECK(detect_format(bytes_of("PK\x03\x04garbage"), FileFormat::Docx) == FileFormat::Docx);
  CHECK(detect_format(bytes_of("PK\x03\x04garbage"), FileFormat::Odt) == FileFormat::Odt);
  CHECK(detect_format(bytes_of("PK\x03\x04garbage"), FileFormat::Text) == FileFormat::Text);
  CHECK(detect_format(bytes_of("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1garbage"), FileFormat::Doc) == FileFormat::Doc);
  Document d(a);
  CHECK(detect_format(bytes_of("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1garbage"), FileFormat::Wps) == FileFormat::Wps);
  for (FileFormat f : {FileFormat::Docx, FileFormat::Odt, FileFormat::Doc, FileFormat::Ott, FileFormat::Dotx, FileFormat::Wps}) {
    const char* bad = f == FileFormat::Doc || f == FileFormat::Wps ? "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1garbage" : "PK\x03\x04garbage";
    CHECK(read_document(bytes_of(bad), f, &d) == Status::InvalidData && d.paragraph_count() == 1 && d.byte_count() == 0);
  }
  // One format's file read as another's: refused, or read as what it says (never a crash).
  Document sample(a);
  build_sample(&sample);
  for (uint32_t i = 0; i < static_cast<uint32_t>(FileFormat::Count); ++i) {
    ByteBuffer bytes(a);
    CHECK(write_document(sample, static_cast<FileFormat>(i), &bytes) == Status::Ok);
    for (uint32_t j = 0; j < static_cast<uint32_t>(FileFormat::Count); ++j) {
      const Status status = read_document(bytes.view(), static_cast<FileFormat>(j), &d);
      CHECK(status == Status::Ok || status == Status::InvalidData);
      if (status != Status::Ok) CHECK(d.paragraph_count() == 1 && d.byte_count() == 0);
    }
  }
}

void test_out_of_memory(TestAllocator& a) {
  Document sample(a);
  build_sample(&sample);
  for (uint32_t i = 0; i < static_cast<uint32_t>(FileFormat::Count); ++i) {
    const FileFormat format = static_cast<FileFormat>(i);
    ByteBuffer bytes(a);
    CHECK(write_document(sample, format, &bytes) == Status::Ok);
    // Every allocation of the writer, then of the reader, failing in turn.
    for (int64_t n = 0;; ++n) {
      ByteBuffer out(a);
      a.left = n;
      const Status status = write_document(sample, format, &out);
      a.left = -1;
      if (status == Status::Ok) break;
      CHECK(status == Status::OutOfMemory && out.size() == 0);
      if (n > 100000) { CHECK(false); break; }
    }
    for (int64_t n = 0;; ++n) {
      Document d(a);
      a.left = n;
      const Status status = read_document(bytes.view(), format, &d);
      a.left = -1;
      if (status == Status::Ok) break;
      CHECK(status == Status::OutOfMemory);
      if (n > 100000) { CHECK(false); break; }
    }
  }
}

}  // namespace

int main() {
  TestAllocator a;
  test_names();
  test_detection(a);
  test_round_trips(a);
  test_out_of_memory(a);
  if (g_failed) {
    printf("WordFormatsTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("WordFormatsTest: all passed\n");
  return 0;
}
