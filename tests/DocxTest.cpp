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

// Host test of the word processor's Word documents (src/WordProcessor/Docx.cpp). A document that uses everything the model holds is written
// in the four kinds, read back and compared, and written again to the same bytes; files AbiWord wrote (tests/data/wordprocessor/
// abiword-sample.docx, converted by AbiWord from an RTF sample, and abiword-lists.docx, from an HTML sample with lists) are read and their
// text and styles checked; hand-made packages exercise what AbiWord does not write (style inheritance and toggles, theme fonts, numbering
// definitions, tables, fields, revisions, alternate content, text boxes, strict namespaces); other zip files are told apart; and files cut
// short, with single bits wrong, or meeting an allocator that fails are read without a crash, a hang or a leak. Run with
// tests/run_host_tests.sh DocxTest (ASan and UBSan).

#include <stdio.h>
#include <stdlib.h>

#include <string>
#include <utility>
#include <vector>

#include "Media/Zip.hpp"
#include "Proofing/TextScanner.hpp"
#include "WordProcessor/Docx.hpp"
#include "WordProcessor/Document.hpp"
#include "WordProcessor/FormatCommon.hpp"

using namespace wordprocessor;

static int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAILED line %d: %s\n", __LINE__, #cond); ++g_failed; } } while (0)

namespace {

struct TestAllocator final : allocators::IAllocator {
  int64_t left = -1;   // allocations that still succeed; -1: all of them
  int64_t live = 0;    // allocations not yet given back
  bool take() {
    if (left < 0) return true;
    if (left == 0) return false;
    --left;
    return true;
  }
  void* allocate(uint64_t n) override {
    void* p = n && take() ? malloc(n) : nullptr;
    live += p != nullptr;
    return p;
  }
  void* allocate_aligned(uint64_t n, uint64_t a) override {
    const uint64_t align = a < 16 ? 16 : a;
    void* p = n && take() ? aligned_alloc(align, (n + align - 1) / align * align) : nullptr;
    live += p != nullptr;
    return p;
  }
  void deallocate(void* p) override {
    live -= p != nullptr;
    free(p);
  }
};

StringView sv(const std::string& s) { return StringView(s.data(), s.size()); }
std::string str(StringView v) { return std::string(v.data(), v.size()); }
std::string str(ConstByteView v) { return std::string(reinterpret_cast<const char*>(v.data()), v.size()); }
ConstByteView bytes_of(const std::string& s) { return ConstByteView(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

std::string read_file(const char* path) {
  std::string out;
  FILE* file = fopen(path, "rb");
  if (!file) return out;
  char buffer[4096];
  size_t got;
  while ((got = fread(buffer, 1, sizeof buffer, file)) > 0) out.append(buffer, got);
  fclose(file);
  return out;
}

std::string text_of(const Document& document) {
  String out(document.allocator());
  CHECK(document.text(&out));
  return str(out.view());
}

// "0-5:B 5-9:" - the runs of a paragraph with the letters of what is set (Bold, Italic, Underline, Strike, s<size>, f<family>, c<colour>).
std::string runs_of(const Paragraph& paragraph) {
  std::string out;
  uint32_t start = 0;
  for (const Run& run : paragraph.runs()) {
    if (!out.empty()) out += ' ';
    out += std::to_string(start) + "-" + std::to_string(run.end) + ":";
    if (run.style.bold()) out += 'B';
    if (run.style.italic()) out += 'I';
    if (run.style.underline()) out += 'U';
    if (run.style.strike()) out += 'S';
    if (run.style.size != TextStyle::kDefaultSize) out += "s" + std::to_string(run.style.size);
    if (run.style.family != FontFamily::Sans) out += "f" + std::to_string(static_cast<int>(run.style.family));
    if (run.style.color != 0xFF000000u) {
      char color[16];
      snprintf(color, sizeof color, "c%06X", run.style.color & 0xFFFFFF);
      out += color;
    }
    start = run.end;
  }
  return out;
}

// "L360 F-360 l150 a240 J1 Bullet P" - a paragraph's style, what differs from the default.
std::string style_of(const ParagraphStyle& style) {
  std::string out;
  auto add = [&](const std::string& part) { out += (out.empty() ? "" : " ") + part; };
  if (style.left_indent) add("L" + std::to_string(style.left_indent));
  if (style.first_indent) add("F" + std::to_string(style.first_indent));
  if (style.line_spacing != 100) add("l" + std::to_string(style.line_spacing));
  if (style.space_after) add("a" + std::to_string(style.space_after));
  if (style.alignment != Alignment::Left) add("J" + std::to_string(static_cast<int>(style.alignment)));
  if (style.list == ListKind::Bullet) add("Bullet");
  if (style.list == ListKind::Number) add("Number");
  if (style.page_break_before) add("P");
  return out;
}

// What must hold of every document read, whatever the file was.
void check_document(const Document& document) {
  CHECK(document.paragraph_count() >= 1);
  uint64_t bytes = 0;
  for (uint32_t p = 0; p < document.paragraph_count(); ++p) {
    const Paragraph& paragraph = document.paragraph(p);
    const StringView text = paragraph.text();
    bytes += text.size();
    const ArrayView<const Run> runs = paragraph.runs();
    CHECK(runs.size() >= 1 && runs[runs.size() - 1].end == text.size());
    uint32_t start = 0;
    for (uint64_t r = 0; r < runs.size(); ++r) {
      CHECK(text.empty() ? (runs.size() == 1 && runs[r].end == 0) : runs[r].end > start);
      if (r != 0) CHECK(!(runs[r].style == runs[r - 1].style));
      CHECK(runs[r].style.size >= TextStyle::kMinSize && runs[r].style.size <= TextStyle::kMaxSize && runs[r].style.family < FontFamily::Count);
      CHECK((runs[r].style.color >> 24) == 0xFF);
      start = runs[r].end;
    }
    for (uint64_t at = 0; at < text.size();) {
      const proofing::CodePoint c = proofing::decode_utf8(text, at);
      CHECK(c.valid && (c.value >= 0x20 || c.value == '\t') && c.value != 0x7F);
      at += c.length;
    }
    const ParagraphStyle& style = paragraph.style();
    CHECK(style.left_indent <= ParagraphStyle::kMaxIndent && style.first_indent >= -int32_t{ParagraphStyle::kMaxIndent} &&
          style.first_indent <= ParagraphStyle::kMaxIndent);
    CHECK(style.line_spacing >= ParagraphStyle::kMinLineSpacing && style.line_spacing <= ParagraphStyle::kMaxLineSpacing);
    CHECK(style.space_after <= ParagraphStyle::kMaxSpace);
  }
  CHECK(bytes == document.byte_count());
}

bool same_documents(const Document& x, const Document& y) {
  if (x.paragraph_count() != y.paragraph_count()) {
    printf("  %u paragraphs / %u\n", x.paragraph_count(), y.paragraph_count());
    return false;
  }
  for (uint32_t p = 0; p < x.paragraph_count(); ++p) {
    const Paragraph &px = x.paragraph(p), &py = y.paragraph(p);
    if (px.text() != py.text() || !(px.style() == py.style()) || runs_of(px) != runs_of(py)) {
      printf("  paragraph %u: '%s' [%s] {%s} / '%s' [%s] {%s}\n", p, str(px.text()).c_str(), runs_of(px).c_str(), style_of(px.style()).c_str(),
             str(py.text()).c_str(), runs_of(py).c_str(), style_of(py.style()).c_str());
      return false;
    }
  }
  return true;
}

Range range(uint32_t p0, uint32_t o0, uint32_t p1, uint32_t o1) { return Range{Position{p0, o0}, Position{p1, o1}}; }

TextStyle with(uint8_t flags) {
  TextStyle style;
  style.flags = flags;
  return style;
}

// A document with everything the model holds.
void build_sample(Document* d) {
  Position end;
  CHECK(d->replace(Range(),
                   "Heading of the document\n"
                   "Bold, italic, underlined & struck <text> in three fonts.  Two blanks, a tab\there and a soft\xE2\x80\xA8line break.\n"
                   "caf\xC3\xA9 \xE2\x82\xAC 100 \xE2\x80\x9Cquoted\xE2\x80\x9D \xF0\x9F\x98\x80 \xE6\x97\xA5\xE6\x9C\xAC \xE2\x80\x91\xC2\xAD\n"
                   "first bullet\nnested bullet\none\ntwo\nnested one\nnested two\nthree\n\n justified, indented, spaced \nnew page\nlast",
                   nullptr, EditKind::Other, &end) == Status::Ok);
  // 0 heading, 1 runs, 2 characters, 3-4 bullets, 5-6 numbers, 7-8 nested numbers, 9 a number again, 10 empty, 11 justified, 12 page break, 13 last
  TextStyle heading = with(TextStyle::kBold);
  heading.size = heading_size(1);
  CHECK(d->set_text_style(range(0, 0, 0, 23), text_mask::kAll, heading) == Status::Ok);
  CHECK(d->set_text_style(range(1, 0, 1, 4), text_mask::kBold, with(TextStyle::kBold)) == Status::Ok);
  CHECK(d->set_text_style(range(1, 6, 1, 12), text_mask::kItalic, with(TextStyle::kItalic)) == Status::Ok);
  CHECK(d->set_text_style(range(1, 14, 1, 24), text_mask::kUnderline, with(TextStyle::kUnderline)) == Status::Ok);
  CHECK(d->set_text_style(range(1, 27, 1, 33), text_mask::kStrike, with(TextStyle::kStrike)) == Status::Ok);
  TextStyle serif;
  serif.family = FontFamily::Serif;
  serif.size = 30;
  serif.color = 0xFF1F4E79;
  CHECK(d->set_text_style(range(1, 34, 1, 40), text_mask::kFamily | text_mask::kSize | text_mask::kColor, serif) == Status::Ok);
  TextStyle mono;
  mono.family = FontFamily::Mono;
  mono.size = 12;
  mono.color = 0xFFC00000;
  mono.flags = TextStyle::kBold | TextStyle::kItalic | TextStyle::kUnderline | TextStyle::kStrike;
  CHECK(d->set_text_style(range(1, 44, 1, 50), text_mask::kAll, mono) == Status::Ok);
  TextStyle big;
  big.size = 192;
  CHECK(d->set_text_style(range(2, 0, 2, 5), text_mask::kSize, big) == Status::Ok);
  ParagraphStyle style;
  style.alignment = Alignment::Center;
  style.space_after = 240;
  CHECK(d->set_paragraph_style(range(0, 0, 0, 0), paragraph_mask::kAll, style) == Status::Ok);
  style = ParagraphStyle();
  style.alignment = Alignment::Right;
  style.line_spacing = 51;
  style.first_indent = -360;
  style.left_indent = 1080;
  CHECK(d->set_paragraph_style(range(2, 0, 2, 0), paragraph_mask::kAll, style) == Status::Ok);
  style = ParagraphStyle();
  style.list = ListKind::Bullet;
  CHECK(d->set_paragraph_style(range(3, 0, 3, 0), paragraph_mask::kAll, style) == Status::Ok);
  style.left_indent = ParagraphStyle::kIndentStep;
  CHECK(d->set_paragraph_style(range(4, 0, 4, 0), paragraph_mask::kAll, style) == Status::Ok);
  style = ParagraphStyle();
  style.list = ListKind::Number;
  style.line_spacing = 400;
  CHECK(d->set_paragraph_style(range(5, 0, 6, 0), paragraph_mask::kAll, style) == Status::Ok);
  style.left_indent = ParagraphStyle::kIndentStep;
  CHECK(d->set_paragraph_style(range(7, 0, 8, 0), paragraph_mask::kAll, style) == Status::Ok);
  style.left_indent = 0;
  CHECK(d->set_paragraph_style(range(9, 0, 9, 0), paragraph_mask::kAll, style) == Status::Ok);
  style = ParagraphStyle();
  style.alignment = Alignment::Justify;
  style.left_indent = ParagraphStyle::kMaxIndent;
  style.first_indent = 720;
  style.line_spacing = 150;
  style.space_after = ParagraphStyle::kMaxSpace;
  CHECK(d->set_paragraph_style(range(11, 0, 11, 0), paragraph_mask::kAll, style) == Status::Ok);
  style = ParagraphStyle();
  style.page_break_before = true;
  CHECK(d->set_paragraph_style(range(12, 0, 12, 0), paragraph_mask::kAll, style) == Status::Ok);
  // (an empty paragraph has a style too: what is typed there gets it)
  CHECK(d->set_text_style(range(9, 5, 11, 0), text_mask::kItalic | text_mask::kColor, [] {
          TextStyle s = with(TextStyle::kItalic);
          s.color = 0xFF00FF00;
          return s;
        }()) == Status::Ok);
}

// The members of a package.
std::vector<std::pair<std::string, std::string>> members_of(TestAllocator& a, const std::string& file) {
  std::vector<std::pair<std::string, std::string>> out;
  media::MemoryZipSource source(bytes_of(file));
  media::ZipReader zip(a, source);
  if (!zip.open()) return out;
  for (const media::ZipEntry& entry : zip.entries()) {
    ByteBuffer bytes(a);
    CHECK(zip.extract(entry, 1 << 26, &bytes));
    out.emplace_back(str(entry.name.view()), str(bytes.view()));
  }
  return out;
}

std::string member(const std::vector<std::pair<std::string, std::string>>& members, const std::string& name) {
  for (const auto& [key, value] : members)
    if (key == name) return value;
  return "";
}

size_t count_of(const std::string& text, const std::string& needle) {
  size_t count = 0;
  for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) ++count;
  return count;
}

// A package of the given parts (deflated, or stored with level 0).
std::string package(TestAllocator& a, const std::vector<std::pair<std::string, std::string>>& parts, uint32_t level = 6) {
  ByteBuffer out(a);
  media::ZipWriter zip(a, &out, level);
  for (const auto& [name, data] : parts) CHECK(zip.add(sv(name), bytes_of(data)));
  CHECK(zip.finish());
  return str(out.view());
}

std::string write(const Document& d, DocxKind kind = DocxKind::Document) {
  ByteBuffer out(d.allocator());
  CHECK(write_docx(d, kind, &out) == Status::Ok);
  return str(out.view());
}

// --- writing and reading back ---------------------------------------------------------------------------------------------------------

void test_round_trip(TestAllocator& a) {
  Document sample(a);
  build_sample(&sample);
  check_document(sample);
  const std::string file = write(sample);
  CHECK(looks_like_docx(bytes_of(file)));
  Document back(a);
  CHECK(read_docx(bytes_of(file), &back) == Status::Ok);
  check_document(back);
  CHECK(same_documents(sample, back));
  CHECK(!back.modified() && !back.can_undo());
  // Written again it is the same file; and the same document always gives the same bytes.
  CHECK(write(back) == file);
  CHECK(write(sample) == file);

  // What the package holds.
  const auto members = members_of(a, file);
  CHECK(members.size() == 10 && members[0].first == "[Content_Types].xml");
  const std::string types = member(members, "[Content_Types].xml"), document = member(members, "word/document.xml");
  const std::string numbering = member(members, "word/numbering.xml"), styles = member(members, "word/styles.xml");
  CHECK(types.find("<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>") !=
        std::string::npos);
  for (const char* part : {"_rels/.rels", "word/_rels/document.xml.rels", "word/settings.xml", "word/fontTable.xml", "docProps/core.xml", "docProps/app.xml"})
    CHECK(!member(members, part).empty());
  CHECK(member(members, "_rels/.rels").find("relationships/officeDocument\" Target=\"word/document.xml\"") != std::string::npos);
  CHECK(document.find("<w:sectPr><w:pgSz w:w=\"12240\" w:h=\"15840\"/><w:pgMar w:top=\"1440\" w:right=\"1440\" w:bottom=\"1440\" w:left=\"1440\"") != std::string::npos);
  CHECK(document.find("<w:pStyle w:val=\"Heading1\"/>") != std::string::npos);
  CHECK(document.find("<w:t xml:space=\"preserve\">Bold") == std::string::npos && document.find("<w:t>Bold</w:t>") != std::string::npos);
  CHECK(document.find("&amp; ") != std::string::npos && document.find("&lt;text&gt;") != std::string::npos);
  CHECK(document.find("<w:tab/>") != std::string::npos && document.find("<w:br/>") != std::string::npos && document.find("<w:pageBreakBefore/>") != std::string::npos);
  CHECK(document.find("<w:t xml:space=\"preserve\"> justified, indented, spaced </w:t>") != std::string::npos);
  CHECK(document.find("<w:rFonts w:ascii=\"Courier New\" w:hAnsi=\"Courier New\" w:eastAsia=\"Courier New\" w:cs=\"Courier New\"/><w:b/><w:bCs/><w:i/><w:iCs/><w:strike/>"
                      "<w:color w:val=\"C00000\"/><w:sz w:val=\"12\"/><w:szCs w:val=\"12\"/><w:u w:val=\"single\"/>") != std::string::npos);
  CHECK(document.find("<w:jc w:val=\"both\"/>") != std::string::npos && document.find("<w:jc w:val=\"right\"/>") != std::string::npos &&
        document.find("<w:jc w:val=\"center\"/>") != std::string::npos);
  CHECK(document.find("<w:spacing w:before=\"0\" w:after=\"1440\" w:line=\"360\" w:lineRule=\"auto\"/><w:ind w:left=\"8640\" w:firstLine=\"720\"/>") != std::string::npos);
  // Lists: bullets in instance 1; each run of numbered paragraphs an instance of its own that starts at 1.
  CHECK(document.find("<w:numPr><w:ilvl w:val=\"0\"/><w:numId w:val=\"1\"/></w:numPr>") != std::string::npos);
  CHECK(document.find("<w:numPr><w:ilvl w:val=\"1\"/><w:numId w:val=\"1\"/></w:numPr>") != std::string::npos);
  CHECK(count_of(document, "<w:numId w:val=\"2\"/>") == 2 && count_of(document, "<w:numId w:val=\"3\"/>") == 2 && count_of(document, "<w:numId w:val=\"4\"/>") == 1);
  CHECK(document.find("<w:ind w:left=\"1080\" w:hanging=\"360\"/>") != std::string::npos);
  CHECK(numbering.find("<w:num w:numId=\"3\"><w:abstractNumId w:val=\"1\"/><w:lvlOverride w:ilvl=\"1\"><w:startOverride w:val=\"1\"/></w:lvlOverride></w:num>") !=
        std::string::npos);
  CHECK(numbering.find("<w:num w:numId=\"5\"") == std::string::npos && count_of(numbering, "<w:lvl ") == 18);
  CHECK(styles.find("w:styleId=\"Heading3\"") != std::string::npos && styles.find("w:styleId=\"ListParagraph\"") != std::string::npos &&
        styles.find("<w:docDefaults>") != std::string::npos);
  CHECK(document.find("\r\n") == document.find("?>") + 2);   // (one line break, after the declaration)

  // The four kinds differ in the main part's content type only.
  const char* kinds[] = {"wordprocessingml.document.main+xml", "ms-word.document.macroEnabled.main+xml", "wordprocessingml.template.main+xml",
                         "ms-word.template.macroEnabledTemplate.main+xml"};
  for (uint32_t k = 0; k < 4; ++k) {
    const std::string written = write(sample, static_cast<DocxKind>(k));
    const auto parts = members_of(a, written);
    CHECK(member(parts, "[Content_Types].xml").find(kinds[k]) != std::string::npos);
    CHECK(member(parts, "word/document.xml") == document);
    CHECK(looks_like_docx(bytes_of(written)));
    Document read(a);
    CHECK(read_docx(bytes_of(written), &read) == Status::Ok && same_documents(sample, read));
  }

  // An empty document, and one empty paragraph in a style.
  Document empty(a);
  const std::string nothing = write(empty);
  Document read(a);
  CHECK(read_docx(bytes_of(nothing), &read) == Status::Ok && same_documents(empty, read) && write(read) == nothing);
  Position end;
  CHECK(empty.replace(Range(), "\n\n", nullptr, EditKind::Other, &end) == Status::Ok);
  TextStyle style = with(TextStyle::kBold);
  style.family = FontFamily::Mono;
  CHECK(empty.set_text_style(range(0, 0, 2, 0), text_mask::kAll, style) == Status::Ok);
  CHECK(read_docx(bytes_of(write(empty)), &read) == Status::Ok && same_documents(empty, read));
}

// --- files AbiWord wrote ----------------------------------------------------------------------------------------------------------------

struct Expected {
  const char* text;
  const char* runs;
  const char* style;
};

void check_paragraphs(const Document& d, const std::vector<Expected>& expected) {
  CHECK(d.paragraph_count() == expected.size());
  for (uint32_t p = 0; p < d.paragraph_count() && p < expected.size(); ++p) {
    const Paragraph& paragraph = d.paragraph(p);
    const bool same = str(paragraph.text()) == expected[p].text && runs_of(paragraph) == expected[p].runs && style_of(paragraph.style()) == expected[p].style;
    if (!same)
      printf("  paragraph %u: '%s' [%s] {%s}, expected '%s' [%s] {%s}\n", p, str(paragraph.text()).c_str(), runs_of(paragraph).c_str(),
             style_of(paragraph.style()).c_str(), expected[p].text, expected[p].runs, expected[p].style);
    CHECK(same);
  }
}

void test_abiword(TestAllocator& a) {
  // AbiWord 3's conversion of an RTF sample: every run and paragraph property written directly, the soft line break as a line feed in the
  // text (a blank to Word), its lists' numbering instances missing from the numbering part (so no lists), the text after the page break
  // lost in AbiWord's RTF import (an empty paragraph that starts the page stands for it).
  const std::string sample = read_file("tests/data/wordprocessor/abiword-sample.docx");
  CHECK(!sample.empty() && looks_like_docx(bytes_of(sample)));
  Document d(a);
  CHECK(read_docx(bytes_of(sample), &d) == Status::Ok);
  check_document(d);
  check_paragraphs(d, {
                          {"Sample Title", "0-12:Bs36f1c1F4E79", "a240 J1"},
                          {"Plain bold italic underline strike red.", "0-6: 6-10:B 10-11: 11-17:I 17-18: 18-27:U 27-28: 28-34:S 34-35: 35-38:cFF0000 38-39:",
                           "F360 l150 J3"},
                          {"Right aligned caf\xC3\xA9 \xE2\x82\xAC \xE6\x97\xA5\xE6\x9C\xAC", "0-30:", "J2"},
                          {"\tbullet one", "0-11:", "L360 F-360"},
                          {"\tbullet nested", "0-14:", "L1080 F-360"},
                          {"\tnumber one", "0-11:", "L360 F-360"},
                          {"\tnumber two", "0-11:", "L360 F-360"},
                          {"\tnested a", "0-9:", "L1080 F-360"},
                          {"\tnested b", "0-9:", "L1080 F-360"},
                          {"tab\there and a soft line", "0-24:", "L1440 F-720"},
                          {"", "0-0:s24f1", "L1440 F-720 P"},
                          {"Courier text in 9 point", "0-23:s18f2", ""},
                      });
  // (the RTF sample said 11 point Arial for the text, Times New Roman for the title: AbiWord wrote them so, and they are read so)

  // AbiWord's conversion of an HTML sample: styles (Heading 1, Normal), real lists, characters past the BMP.
  const std::string lists = read_file("tests/data/wordprocessor/abiword-lists.docx");
  CHECK(!lists.empty() && looks_like_docx(bytes_of(lists)));
  CHECK(read_docx(bytes_of(lists), &d) == Status::Ok);
  check_document(d);
  check_paragraphs(d, {
                          {"Heading One", "0-11:Bs34", "a60"},
                          {"caf\xC3\xA9 \xE2\x82\xAC \xE6\x97\xA5\xE6\x9C\xAC \xF0\x9F\x98\x80 bold italic under",
                           "0-22:s24f1 22-26:Bs24f1 26-27:s24f1 27-33:Is24f1 33-34:s24f1 34-39:Us24f1", ""},
                          {"bullet one", "0-10:s24f1", "L288 Bullet"},
                          {"bullet two", "0-10:s24f1", "L288 Bullet"},
                          {"inner bullet", "0-12:s24f1", "L1008 Bullet"},
                          {"number one", "0-10:s24f1", "L288 Number"},
                          {"number two", "0-10:s24f1", "L288 Number"},
                          {"end", "0-3:s24f1", ""},
                          {"", "0-0:s24f1", ""},
                          {"", "0-0:s24f1", ""},
                          {"", "0-0:s24f1", ""},
                      });
}

// --- hand-made packages -------------------------------------------------------------------------------------------------------------------

const std::string kW = "http://schemas.openxmlformats.org/wordprocessingml/2006/main";
const std::string kHead = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";

std::string content_types(const std::string& main = "/word/document.xml") {
  return kHead + "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Default Extension=\"rels\" "
                 "ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/><Default Extension=\"xml\" ContentType=\"application/xml\"/>"
                 "<Override PartName=\"" + main + "\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/></Types>";
}

// A package in the way Word writes them: the main part elsewhere than word/document.xml, styles with docDefaults and basedOn chains, a
// theme, numbering definitions, and a body with tables, fields, revisions, alternate content and text boxes.
std::vector<std::pair<std::string, std::string>> word_parts() {
  const std::string rels =
      kHead + "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
              "<Relationship Id=\"rId3\" Type=\"http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties\" Target=\"docProps/core.xml\"/>"
              "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"/main/text%20part.xml\"/>"
              "</Relationships>";
  const std::string main_rels =
      kHead + "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
              "<Relationship Id=\"rId9\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/hyperlink\" Target=\"http://example.com/\" TargetMode=\"External\"/>"
              "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"../parts/s.xml\"/>"
              "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/numbering\" Target=\"../parts/n.xml\"/>"
              "<Relationship Id=\"rId3\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/theme\" Target=\"theme/theme1.xml\"/>"
              "</Relationships>";
  const std::string theme =
      kHead + "<a:theme xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" name=\"Office\"><a:themeElements><a:fontScheme name=\"x\">"
              "<a:majorFont><a:latin typeface=\"Cambria\"/><a:ea typeface=\"\"/><a:cs typeface=\"\"/></a:majorFont>"
              "<a:minorFont><a:latin typeface=\"Consolas\"/><a:ea typeface=\"\"/><a:cs typeface=\"\"/></a:minorFont></a:fontScheme></a:themeElements></a:theme>";
  const std::string styles =
      kHead + "<w:styles xmlns:w=\"" + kW + "\"><w:docDefaults><w:rPrDefault><w:rPr><w:rFonts w:asciiTheme=\"minorHAnsi\" w:hAnsiTheme=\"minorHAnsi\"/>"
              "<w:sz w:val=\"20\"/></w:rPr></w:rPrDefault><w:pPrDefault><w:pPr><w:spacing w:after=\"160\" w:line=\"259\" w:lineRule=\"auto\"/></w:pPr>"
              "</w:pPrDefault></w:docDefaults><w:latentStyles w:defQFormat=\"0\"><w:lsdException w:name=\"Normal\"/></w:latentStyles>"
              // (the default paragraph style)
              "<w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\"><w:name w:val=\"Normal\"/><w:rPr><w:color w:val=\"333333\"/></w:rPr></w:style>"
              // a basedOn chain: Quote < Base < Normal; a loop Loop1 <-> Loop2
              "<w:style w:type=\"paragraph\" w:styleId=\"Base\"><w:name w:val=\"Base\"/><w:basedOn w:val=\"Normal\"/><w:pPr><w:jc w:val=\"center\"/>"
              "<w:ind w:left=\"1in\" w:hanging=\"360\"/></w:pPr><w:rPr><w:rFonts w:ascii=\"Times New Roman\"/><w:i/><w:sz w:val=\"28\"/></w:rPr></w:style>"
              "<w:style w:type=\"paragraph\" w:styleId=\"Quote\"><w:name w:val=\"Quote\"/><w:basedOn w:val=\"Base\"/><w:pPr><w:jc w:val=\"end\"/></w:pPr>"
              "<w:rPr><w:b/><w:color w:val=\"auto\"/></w:rPr></w:style>"
              "<w:style w:type=\"paragraph\" w:styleId=\"Loop1\"><w:name w:val=\"Loop1\"/><w:basedOn w:val=\"Loop2\"/><w:rPr><w:u w:val=\"double\"/></w:rPr></w:style>"
              "<w:style w:type=\"paragraph\" w:styleId=\"Loop2\"><w:name w:val=\"Loop2\"/><w:basedOn w:val=\"Loop1\"/><w:rPr><w:strike/></w:rPr></w:style>"
              // headings: one with a size, one with none (heading_size), one that is not bold
              "<w:style w:type=\"paragraph\" w:styleId=\"Heading1\"><w:name w:val=\"heading 1\"/><w:basedOn w:val=\"Normal\"/><w:rPr>"
              "<w:rFonts w:asciiTheme=\"majorHAnsi\"/><w:sz w:val=\"40\"/></w:rPr></w:style>"
              "<w:style w:type=\"paragraph\" w:styleId=\"Heading2\"><w:name w:val=\"heading 2\"/><w:basedOn w:val=\"Normal\"/></w:style>"
              "<w:style w:type=\"paragraph\" w:styleId=\"Heading3\"><w:name w:val=\"heading 3\"/><w:rPr><w:b w:val=\"0\"/></w:rPr></w:style>"
              // a list style: its paragraphs are in list 7 (level 1)
              "<w:style w:type=\"paragraph\" w:styleId=\"ListStyle\"><w:name w:val=\"List Style\"/><w:pPr><w:numPr><w:ilvl w:val=\"1\"/><w:numId w:val=\"7\"/>"
              "</w:numPr><w:ind w:left=\"5000\"/></w:pPr></w:style>"
              // character styles: Strong is bold (a toggle), Emphasis based on it adds red
              "<w:style w:type=\"character\" w:styleId=\"Strong\"><w:name w:val=\"Strong\"/><w:rPr><w:b/></w:rPr></w:style>"
              "<w:style w:type=\"character\" w:styleId=\"Emphasis\"><w:name w:val=\"Emphasis\"/><w:basedOn w:val=\"Strong\"/><w:rPr><w:color w:val=\"FF0000\"/>"
              "<w:dstrike/></w:rPr></w:style>"
              "<w:style w:type=\"numbering\" w:styleId=\"Outline\"><w:name w:val=\"Outline\"/><w:pPr><w:numPr><w:numId w:val=\"9\"/></w:numPr></w:pPr></w:style>"
              "</w:styles>";
  const std::string numbering =
      kHead + "<w:numbering xmlns:w=\"" + kW + "\">"
              "<w:abstractNum w:abstractNumId=\"10\"><w:lvl w:ilvl=\"0\"><w:start w:val=\"1\"/><w:numFmt w:val=\"bullet\"/><w:lvlText w:val=\"o\"/>"
              "<w:pPr><w:ind w:left=\"720\" w:hanging=\"360\"/></w:pPr></w:lvl><w:lvl w:ilvl=\"1\"><w:numFmt w:val=\"lowerRoman\"/>"
              "<w:pPr><w:ind w:left=\"1440\" w:hanging=\"360\"/></w:pPr></w:lvl><w:lvl w:ilvl=\"2\"><w:numFmt w:val=\"none\"/></w:lvl></w:abstractNum>"
              "<w:abstractNum w:abstractNumId=\"3\"><w:lvl w:ilvl=\"0\"><w:pPr><w:ind w:left=\"360\" w:hanging=\"360\"/></w:pPr></w:lvl></w:abstractNum>"
              "<w:abstractNum w:abstractNumId=\"4\"><w:numStyleLink w:val=\"Outline\"/></w:abstractNum>"
              "<w:num w:numId=\"9\"><w:abstractNumId w:val=\"3\"/></w:num>"
              "<w:num w:numId=\"7\"><w:abstractNumId w:val=\"10\"/><w:lvlOverride w:ilvl=\"0\"><w:lvl w:ilvl=\"0\"><w:numFmt w:val=\"decimal\"/>"
              "<w:pPr><w:ind w:left=\"720\" w:hanging=\"720\"/></w:pPr></w:lvl></w:lvlOverride></w:num>"
              "<w:num w:numId=\"5\"><w:abstractNumId w:val=\"10\"/></w:num>"
              "<w:num w:numId=\"6\"><w:abstractNumId w:val=\"4\"/></w:num>"
              "<w:num w:numId=\"8\"><w:abstractNumId w:val=\"99\"/></w:num>"
              "</w:numbering>";
  const std::string r = "<w:r><w:t>";
  const std::string rr = "</w:t></w:r>";
  const std::string body =
      kHead + "<w:document xmlns:w=\"" + kW + "\" xmlns:mc=\"http://schemas.openxmlformats.org/markup-compatibility/2006\""
              " xmlns:wps=\"http://schemas.microsoft.com/office/word/2010/wordprocessingShape\" xmlns:v=\"urn:schemas-microsoft-com:vml\""
              " xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\""
              " xmlns:m=\"http://schemas.openxmlformats.org/officeDocument/2006/math\" mc:Ignorable=\"w14\"><w:body>\n"
              // 0: the default style: theme minor font (Consolas: Mono), 10 point, 333333; docDefaults' spacing
              "<w:p>" + r + "plain" + rr + "</w:p>\n"
              // 1: Quote: Base's font, italic and indent (1in = 1440, hanging 360), its own end alignment, bold, colour auto; a run that turns italic off
              "<w:p><w:pPr><w:pStyle w:val=\"Quote\"/></w:pPr>" + r + "quote " + rr + "<w:r><w:rPr><w:i w:val=\"false\"/></w:rPr><w:t>upright</w:t></w:r></w:p>\n"
              // 2: toggles: Strong in a bold paragraph style turns bold off; Emphasis (based on Strong) too, red and double struck; direct b="on" is bold
              "<w:p><w:pPr><w:pStyle w:val=\"Quote\"/></w:pPr><w:r><w:rPr><w:rStyle w:val=\"Strong\"/></w:rPr><w:t>a</w:t></w:r>"
              "<w:r><w:rPr><w:rStyle w:val=\"Emphasis\"/></w:rPr><w:t>b</w:t></w:r><w:r><w:rPr><w:rStyle w:val=\"Strong\"/><w:b w:val=\"on\"/></w:rPr>"
              "<w:t>c</w:t></w:r></w:p>\n"
              // 3: a style in a loop; an unknown style is the default one
              "<w:p><w:pPr><w:pStyle w:val=\"Loop1\"/></w:pPr>" + r + "loop" + rr + "</w:p>\n"
              "<w:p><w:pPr><w:pStyle w:val=\"Missing\"/><w:jc w:val=\"distribute\"/></w:pPr>" + r + "missing" + rr + "</w:p>\n"
              // 5-7: headings
              "<w:p><w:pPr><w:pStyle w:val=\"Heading1\"/></w:pPr>" + r + "Major" + rr + "</w:p>\n"
              "<w:p><w:pPr><w:pStyle w:val=\"Heading2\"/></w:pPr>" + r + "Second" + rr + "</w:p>\n"
              "<w:p><w:pPr><w:pStyle w:val=\"Heading3\"/></w:pPr>" + r + "Third" + rr + "</w:p>\n"
              // 8-14: lists: the override's level 0 (decimal, hang 720); level 1 lowerRoman; none; through the style (5000 left wins over the list);
              // numStyleLink; a numId of nothing; numId 0 takes it out of the style's list
              "<w:p><w:pPr><w:numPr><w:ilvl w:val=\"0\"/><w:numId w:val=\"7\"/></w:numPr></w:pPr>" + r + "decimal" + rr + "</w:p>\n"
              "<w:p><w:pPr><w:numPr><w:ilvl w:val=\"1\"/><w:numId w:val=\"5\"/></w:numPr><w:ind w:left=\"2160\"/></w:pPr>" + r + "roman" + rr + "</w:p>\n"
              "<w:p><w:pPr><w:numPr><w:ilvl w:val=\"2\"/><w:numId w:val=\"5\"/></w:numPr></w:pPr>" + r + "none" + rr + "</w:p>\n"
              "<w:p><w:pPr><w:pStyle w:val=\"ListStyle\"/></w:pPr>" + r + "styled" + rr + "</w:p>\n"
              "<w:p><w:pPr><w:numPr><w:numId w:val=\"6\"/></w:numPr></w:pPr>" + r + "linked" + rr + "</w:p>\n"
              "<w:p><w:pPr><w:numPr><w:ilvl w:val=\"0\"/><w:numId w:val=\"8\"/></w:numPr></w:pPr>" + r + "dangling" + rr + "</w:p>\n"
              "<w:p><w:pPr><w:pStyle w:val=\"ListStyle\"/><w:numPr><w:numId w:val=\"0\"/></w:numPr></w:pPr>" + r + "unlisted" + rr + "</w:p>\n"
              // 15-18: a table in a content control, a nested table
              "<w:sdt><w:sdtPr><w:alias w:val=\"x\"/></w:sdtPr><w:sdtContent><w:tbl><w:tblPr><w:tblW w:w=\"0\" w:type=\"auto\"/></w:tblPr><w:tblGrid><w:gridCol/></w:tblGrid>"
              "<w:tr><w:trPr/><w:tc><w:tcPr><w:tcW w:w=\"100\"/></w:tcPr><w:p>" + r + "cell 1" + rr + "</w:p></w:tc><w:tc><w:p>" + r + "cell 2" + rr + "</w:p>"
              "<w:tbl><w:tr><w:tc><w:p>" + r + "inner" + rr + "</w:p></w:tc></w:tr></w:tbl></w:tc></w:tr>"
              "<w:tr><w:tc><w:p/></w:tc></w:tr></w:tbl></w:sdtContent></w:sdt>\n"
              // 19: fields: a complex field's instruction is passed over and its result kept (also nested ones); a simple field and a hyperlink keep
              // their text; a field with no result shows nothing
              "<w:p><w:r><w:t xml:space=\"preserve\">Page </w:t></w:r><w:r><w:fldChar w:fldCharType=\"begin\"/></w:r><w:r><w:instrText> PAGE </w:instrText></w:r>"
              "<w:r><w:fldChar w:fldCharType=\"begin\"/></w:r><w:r><w:instrText>INNER</w:instrText></w:r><w:r><w:fldChar w:fldCharType=\"separate\"/></w:r>"
              "<w:r><w:t>X</w:t></w:r><w:r><w:fldChar w:fldCharType=\"end\"/></w:r><w:r><w:t>Y</w:t></w:r>"
              "<w:r><w:fldChar w:fldCharType=\"separate\"/></w:r><w:r><w:t>7</w:t></w:r><w:r><w:fldChar w:fldCharType=\"end\"/></w:r>"
              "<w:fldSimple w:instr=\" NUMPAGES \"><w:r><w:t xml:space=\"preserve\"> of 9</w:t></w:r></w:fldSimple>"
              "<w:hyperlink w:anchor=\"x\"><w:r><w:t xml:space=\"preserve\"> link</w:t></w:r></w:hyperlink>"
              "<w:r><w:fldChar w:fldCharType=\"begin\"/><w:instrText>REF</w:instrText><w:fldChar w:fldCharType=\"end\"/><w:t>!</w:t></w:r></w:p>\n"
              // 20: revisions: inserted text kept, deleted and moved-from text dropped; the mark deleted: the next paragraph joins it
              "<w:p><w:r><w:t xml:space=\"preserve\">keep </w:t></w:r><w:ins w:id=\"1\"><w:r><w:t>inserted</w:t></w:r></w:ins>"
              "<w:del w:id=\"2\"><w:r><w:delText>deleted</w:delText></w:r></w:del><w:moveFrom w:id=\"3\"><w:r><w:t>moved</w:t></w:r></w:moveFrom>"
              "<w:moveTo w:id=\"4\"><w:r><w:t xml:space=\"preserve\"> here</w:t></w:r></w:moveTo>"
              "<w:smartTag w:uri=\"u\" w:element=\"e\"><w:r><w:t>,</w:t></w:r></w:smartTag></w:p>\n"
              "<w:p><w:pPr><w:rPr><w:del w:id=\"5\"/></w:rPr></w:pPr><w:r><w:t xml:space=\"preserve\">joined </w:t></w:r></w:p>\n"
              "<w:p><w:pPr><w:jc w:val=\"center\"/></w:pPr><w:r><w:t>to this</w:t></w:r></w:p>\n"
              // 22-24: alternate content: a wps text box (Choice) beside its VML copy (Fallback): the text box's paragraphs stand apart
              "<w:p><w:r><w:t xml:space=\"preserve\">before </w:t></w:r><w:r><mc:AlternateContent><mc:Choice Requires=\"wps\"><w:drawing><wp:anchor><a:graphic>"
              "<a:graphicData><wps:wsp><wps:txbx><w:txbxContent><w:p><w:r><w:t>in the box</w:t></w:r></w:p></w:txbxContent></wps:txbx></wps:wsp></a:graphicData>"
              "</a:graphic></wp:anchor></w:drawing></mc:Choice><mc:Fallback><w:pict><v:shape><v:textbox><w:txbxContent><w:p><w:r><w:t>copy of the box</w:t></w:r>"
              "</w:p></w:txbxContent></v:textbox></v:shape></w:pict></mc:Fallback></mc:AlternateContent></w:r><w:r><w:t>after</w:t></w:r></w:p>\n"
              // 25: a picture (Choice without a text box): the Fallback is read, which has nothing; math and a footnote reference are passed over
              "<w:p><w:r><mc:AlternateContent><mc:Choice Requires=\"wpg\"><w:drawing><wp:inline><a:graphic><a:graphicData><a:t>no</a:t></a:graphicData></a:graphic>"
              "</wp:inline></w:drawing></mc:Choice><mc:Fallback><w:t>fallback</w:t></mc:Fallback></mc:AlternateContent></w:r>"
              "<m:oMath><m:r><m:t>x</m:t></m:r></m:oMath><w:r><w:footnoteReference w:id=\"1\"/><w:t>.</w:t></w:r></w:p>\n"
              // 26-27: characters: tab, ptab, line breaks, a page break inside a paragraph, no-break and soft hyphens, symbols, hidden text
              "<w:p><w:r><w:t>a</w:t><w:tab/><w:t>b</w:t><w:ptab w:relativeTo=\"margin\" w:alignment=\"right\" w:leader=\"none\"/><w:t>c</w:t><w:br/>"
              "<w:t>d</w:t><w:cr/><w:t>e</w:t><w:br w:type=\"textWrapping\"/><w:noBreakHyphen/><w:softHyphen/><w:sym w:font=\"Wingdings\" w:char=\"263A\"/>"
              "<w:lastRenderedPageBreak/><w:br w:type=\"page\"/><w:t>f</w:t></w:r><w:r><w:rPr><w:vanish/></w:rPr><w:t>hidden</w:t></w:r>"
              "<w:r><w:rPr><w:vanish w:val=\"0\"/></w:rPr><w:t>shown</w:t></w:r><w:r><w:t xml:space=\"preserve\">\nline\tend</w:t></w:r></w:p>\n"
              // 28: run properties: units, colour, underline none, toggles off, fonts by name, sizes out of range
              "<w:p><w:pPr><w:spacing w:after=\"12pt\" w:line=\"18pt\" w:lineRule=\"exact\"/><w:ind w:start=\"-500\" w:firstLine=\"0.25in\"/></w:pPr>"
              "<w:r><w:rPr><w:rFonts w:ascii=\"Courier New\"/><w:sz w:val=\"9pt\"/><w:u w:val=\"none\"/><w:color w:val=\"00FF00\"/></w:rPr><w:t>green</w:t></w:r>"
              "<w:r><w:rPr><w:rFonts w:hAnsi=\"Georgia\"/><w:sz w:val=\"9999\"/><w:u/><w:strike w:val=\"off\"/><w:color w:val=\"zz\"/></w:rPr><w:t>big</w:t></w:r>"
              "<w:r><w:rPr><w:sz w:val=\"1\"/><w:rPrChange w:id=\"9\"><w:rPr><w:b/></w:rPr></w:rPrChange></w:rPr><w:t>small</w:t></w:r></w:p>\n"
              // 29: a section break of the kind that starts a page: the next paragraph does
              "<w:p><w:pPr><w:spacing w:line=\"100\" w:lineRule=\"atLeast\" w:afterAutospacing=\"1\"/><w:sectPr><w:type w:val=\"nextPage\"/></w:sectPr></w:pPr>"
              + r + "section end" + rr + "</w:p>\n"
              "<w:p><w:pPr><w:sectPr><w:type w:val=\"continuous\"/></w:sectPr></w:pPr>" + r + "next section" + rr + "</w:p>\n"
              "<w:p><w:pPr><w:pageBreakBefore w:val=\"0\"/></w:pPr>" + r + "last" + rr + "</w:p>\n"
              "<w:sectPr><w:pgSz w:w=\"12240\" w:h=\"15840\"/></w:sectPr></w:body></w:document>";
  return {{"[Content_Types].xml", content_types("/main/text part.xml")},
          {"_rels/.rels", rels},
          {"main/text part.xml", body},
          {"main/_rels/text part.xml.rels", main_rels},
          {"main/theme/theme1.xml", theme},
          {"parts/s.xml", styles},
          {"parts/n.xml", numbering}};
}

void test_word_package(TestAllocator& a) {
  const auto parts = word_parts();
  const std::string file = package(a, parts);
  CHECK(looks_like_docx(bytes_of(file)) == false);   // (the content types are deflated and the main part is not word/document.xml)
  CHECK(looks_like_docx(bytes_of(package(a, parts, 0))));   // (stored, they are read)
  Document d(a);
  CHECK(read_docx(bytes_of(file), &d) == Status::Ok);
  check_document(d);
  check_paragraphs(d, {
                          {"plain", "0-5:s20f2c333333", "l108 a160"},
                          {"quote upright", "0-6:BIs28f1 6-13:Bs28f1", "L1440 F-360 l108 a160 J2"},
                          {"abc", "0-1:Is28f1 1-2:ISs28f1cFF0000 2-3:BIs28f1", "L1440 F-360 l108 a160 J2"},
                          {"loop", "0-4:USs20f2", "l108 a160"},
                          {"missing", "0-7:s20f2c333333", "l108 a160 J3"},
                          {"Major", "0-5:Bs40f1c333333", "l108 a160"},
                          {"Second", "0-6:Bs28f2c333333", "l108 a160"},
                          {"Third", "0-5:s26f2", "l108 a160"},
                          {"decimal", "0-7:s20f2c333333", "l108 a160 Number"},
                          {"roman", "0-5:s20f2c333333", "L1800 l108 a160 Number"},
                          {"none", "0-4:s20f2c333333", "l108 a160"},
                          {"styled", "0-6:s20f2", "L4640 l108 a160 Number"},
                          {"linked", "0-6:s20f2c333333", "l108 a160 Number"},
                          {"dangling", "0-8:s20f2c333333", "l108 a160"},
                          {"unlisted", "0-8:s20f2", "L5000 l108 a160"},
                          {"cell 1", "0-6:s20f2c333333", "l108 a160"},
                          {"cell 2", "0-6:s20f2c333333", "l108 a160"},
                          {"inner", "0-5:s20f2c333333", "l108 a160"},
                          {"", "0-0:s20f2c333333", "l108 a160"},
                          {"Page 7 of 9 link!", "0-17:s20f2c333333", "l108 a160"},
                          {"keep inserted here,", "0-19:s20f2c333333", "l108 a160"},
                          {"joined to this", "0-14:s20f2c333333", "l108 a160 J1"},
                          {"before ", "0-7:s20f2c333333", "l108 a160"},
                          {"in the box", "0-10:s20f2c333333", "l108 a160"},
                          {"after", "0-5:s20f2c333333", "l108 a160"},
                          {"fallback.", "0-9:s20f2c333333", "l108 a160"},
                          {"a\tb\tc\xE2\x80\xA8" "d\xE2\x80\xA8" "e\xE2\x80\xA8\xE2\x80\x91\xC2\xAD\xE2\x98\xBA", "0-24:s20f2c333333", "l108 a160"},
                          {"fshown line\tend", "0-15:s20f2c333333", "l108 a160 P"},
                          {"greenbigsmall", "0-5:s18f2c00FF00 5-8:Us192f1c333333 8-13:s12f2c333333", "F360 l150 a240"},
                          {"section end", "0-11:s20f2c333333", "a280"},
                          {"next section", "0-12:s20f2c333333", "l108 a160 P"},
                          {"last", "0-4:s20f2c333333", "l108 a160"},
                      });
}

// The same in ISO 29500 strict: other namespaces and prefixes; only the local names count.
void test_strict(TestAllocator& a) {
  const std::string ns = "http://purl.oclc.org/ooxml/wordprocessingml/main";
  const std::string rels =
      kHead + "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
              "<Relationship Id=\"r\" Type=\"http://purl.oclc.org/ooxml/officeDocument/relationships/officeDocument\" Target=\"word/document.xml\"/></Relationships>";
  const std::string main_rels =
      kHead + "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
              "<Relationship Id=\"s\" Type=\"http://purl.oclc.org/ooxml/officeDocument/relationships/styles\" Target=\"styles.xml\"/></Relationships>";
  const std::string styles = kHead + "<x:styles xmlns:x=\"" + ns + "\"><x:docDefaults><x:rPrDefault><x:rPr><x:rFonts x:ascii=\"Arial\"/><x:sz x:val=\"24\"/></x:rPr>"
                                     "</x:rPrDefault></x:docDefaults></x:styles>";
  const std::string body = kHead + "<doc:document xmlns:doc=\"" + ns + "\"><doc:body><doc:p><doc:pPr><doc:jc doc:val=\"start\"/><doc:ind doc:start=\"0.5in\" "
                                   "doc:end=\"1in\"/></doc:pPr><doc:r><doc:rPr><doc:b/><doc:sz doc:val=\"14pt\"/></doc:rPr><doc:t>Strict</doc:t></doc:r></doc:p>"
                                   "<p xmlns=\"" + ns + "\"><pPr><jc val=\"end\"/></pPr><r><t>default namespace</t></r></p></doc:body></doc:document>";
  const std::string file = package(a, {{"[Content_Types].xml", content_types()}, {"_rels/.rels", rels}, {"word/document.xml", body},
                                       {"word/_rels/document.xml.rels", main_rels}, {"word/styles.xml", styles}});
  CHECK(looks_like_docx(bytes_of(file)));
  Document d(a);
  CHECK(read_docx(bytes_of(file), &d) == Status::Ok);
  check_document(d);
  check_paragraphs(d, {{"Strict", "0-6:Bs28", "L720"}, {"default namespace", "0-17:s24", "J2"}});

  // No relationships at all: word/document.xml, and the styles beside it.
  const std::string bare = package(a, {{"word/document.xml", body}, {"word/styles.xml", styles}});
  CHECK(looks_like_docx(bytes_of(bare)));
  CHECK(read_docx(bytes_of(bare), &d) == Status::Ok);
  check_paragraphs(d, {{"Strict", "0-6:Bs28", "L720"}, {"default namespace", "0-17:s24", "J2"}});
}

// Other zip archives and other files are not Word documents.
void test_not_docx(TestAllocator& a) {
  Document d(a);
  const std::string odt = package(a, {{"mimetype", "application/vnd.oasis.opendocument.text"},
                                      {"content.xml", "<office:document-content xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\"/>"},
                                      {"META-INF/manifest.xml", "<manifest/>"}},
                                  0);
  const std::string pptx = package(a, {{"[Content_Types].xml", "<Types><Override PartName=\"/ppt/presentation.xml\" ContentType=\"application/"
                                                               "vnd.openxmlformats-officedocument.presentationml.presentation.main+xml\"/></Types>"},
                                       {"_rels/.rels", "<Relationships><Relationship Id=\"1\" Type=\"x/officeDocument\" Target=\"ppt/presentation.xml\"/></Relationships>"},
                                       {"ppt/presentation.xml", "<p:presentation xmlns:p=\"p\"/>"}},
                                   0);
  const std::string other_root = package(a, {{"word/document.xml", "<w:styles xmlns:w=\"w\"><w:body><w:p><w:r><w:t>x</w:t></w:r></w:p></w:body></w:styles>"}});
  for (const std::string& file : {odt, pptx, other_root, std::string(), std::string("PK"), std::string("PK\x03\x04 not really a zip"),
                                  std::string("{\\rtf1 x}"), std::string("<w:document/>")}) {
    CHECK(!looks_like_docx(bytes_of(file)) || file == other_root);
    CHECK(read_docx(bytes_of(file), &d) == Status::InvalidData && d.paragraph_count() == 1 && d.byte_count() == 0);
  }
  CHECK(looks_like_docx(bytes_of(other_root)));   // (by its name; reading finds out)
  // An empty body, and one that is not there.
  CHECK(read_docx(bytes_of(package(a, {{"word/document.xml", "<w:document xmlns:w=\"w\"/>"}})), &d) == Status::Ok && d.paragraph_count() == 1 &&
        d.byte_count() == 0);
  CHECK(read_docx(bytes_of(package(a, {{"word/document.xml", "<w:document xmlns:w=\"w\"><w:body><w:p/><w:p/></w:body></w:document>"}})), &d) == Status::Ok &&
        d.paragraph_count() == 2);
  // A comment after the end record, and a prefix before the archive (a self-extractor) are passed over.
  Document sample(a);
  build_sample(&sample);
  const std::string file = write(sample);
  std::string commented = file;
  commented[commented.size() - 2] = 5;   // the comment's length
  commented += "hello";
  CHECK(looks_like_docx(bytes_of(commented)));
  CHECK(read_docx(bytes_of(commented), &d) == Status::Ok && same_documents(sample, d));
}

// --- damaged files ----------------------------------------------------------------------------------------------------------------------

void read_damaged(TestAllocator& a, const std::string& file) {
  Document d(a);
  (void)looks_like_docx(bytes_of(file));
  const Status status = read_docx(bytes_of(file), &d);
  CHECK(status == Status::Ok || status == Status::InvalidData || status == Status::TooLarge);
  check_document(d);
  if (status != Status::Ok) CHECK(d.paragraph_count() == 1 && d.byte_count() == 0);
}

void test_damaged(TestAllocator& a) {
  Document sample(a);
  build_sample(&sample);
  const std::string written = write(sample);
  const std::string abiword = read_file("tests/data/wordprocessor/abiword-lists.docx");
  const std::string handmade = package(a, word_parts());
  // Cut short at every length.
  for (const std::string* file : {&written, &abiword, &handmade})
    for (size_t length = 0; length < file->size(); ++length) read_damaged(a, file->substr(0, length));
  // A bit wrong anywhere in the archive (most are caught by the CRC: the part is missing).
  srand(7);
  for (const std::string* file : {&written, &handmade}) {
    for (uint32_t i = 0; i < 3000; ++i) {
      std::string flipped = *file;
      const size_t bit = static_cast<size_t>(rand()) % (flipped.size() * 8);
      flipped[bit / 8] = static_cast<char>(flipped[bit / 8] ^ (1 << (bit % 8)));
      read_damaged(a, flipped);
    }
  }
  // A bit wrong inside the XML of every part (the archive is made again around it), and parts cut short.
  auto parts = word_parts();
  for (size_t p = 0; p < parts.size(); ++p) {
    const std::string original = parts[p].second;
    for (uint32_t i = 0; i < 600; ++i) {
      std::string flipped = original;
      const size_t bit = static_cast<size_t>(rand()) % (flipped.size() * 8);
      flipped[bit / 8] = static_cast<char>(flipped[bit / 8] ^ (1 << (bit % 8)));
      parts[p].second = flipped;
      read_damaged(a, package(a, parts, 0));
    }
    for (size_t length = 0; length < original.size(); length += 1 + original.size() / 400) {
      parts[p].second = original.substr(0, length);
      read_damaged(a, package(a, parts, 0));
    }
    parts[p].second = original;
  }
  // Deep nesting, many styles and lists, and alternate content inside alternate content.
  std::string deep = kHead + "<w:document xmlns:w=\"" + kW + "\"><w:body>";
  for (int i = 0; i < 300; ++i) deep += "<w:sdt><w:sdtContent>";
  deep += "<w:p><w:r><w:t>deep</w:t></w:r></w:p></w:body></w:document>";
  read_damaged(a, package(a, {{"word/document.xml", deep}}));
  std::string nested = kHead + "<w:document xmlns:w=\"" + kW + "\" xmlns:mc=\"m\"><w:body><w:p><w:r>";
  for (int i = 0; i < 36; ++i) nested += "<mc:AlternateContent><mc:Choice><w:pict>";
  nested += "<w:txbxContent><w:p><w:r><w:t>boxed</w:t></w:r></w:p></w:txbxContent>";
  for (int i = 0; i < 36; ++i) nested += "</w:pict></mc:Choice><mc:Fallback/></mc:AlternateContent>";
  nested += "</w:r></w:p></w:body></w:document>";
  {
    Document d(a);
    CHECK(read_docx(bytes_of(package(a, {{"word/document.xml", nested}})), &d) == Status::Ok && text_of(d) == "boxed\n");
  }
  std::string many_styles = kHead + "<w:styles xmlns:w=\"" + kW + "\">";
  for (int i = 5000; i > 0; --i)
    many_styles += "<w:style w:styleId=\"s" + std::to_string(i) + "\"><w:basedOn w:val=\"s" + std::to_string(i + 1) + "\"/><w:rPr><w:b/></w:rPr></w:style>";
  many_styles += "</w:styles>";
  std::string many_lists = kHead + "<w:numbering xmlns:w=\"" + kW + "\">";
  for (int i = 5000; i > 0; --i)
    many_lists += "<w:abstractNum w:abstractNumId=\"" + std::to_string(i) + "\"><w:lvl w:ilvl=\"0\"/></w:abstractNum><w:num w:numId=\"" + std::to_string(i) +
                  "\"><w:abstractNumId w:val=\"" + std::to_string(i) + "\"/></w:num>";
  many_lists += "</w:numbering>";
  std::string body = kHead + "<w:document xmlns:w=\"" + kW + "\"><w:body>";
  for (int i = 1; i <= 50; ++i)
    body += "<w:p><w:pPr><w:pStyle w:val=\"s" + std::to_string(i * 97) + "\"/><w:numPr><w:numId w:val=\"" + std::to_string(i * 89) +
            "\"/></w:numPr></w:pPr><w:r><w:t>x</w:t></w:r></w:p>";
  body += "</w:body></w:document>";
  {
    Document d(a);
    CHECK(read_docx(bytes_of(package(a, {{"word/document.xml", body}, {"word/styles.xml", many_styles}, {"word/numbering.xml", many_lists}})), &d) ==
          Status::Ok);
    check_document(d);
    CHECK(d.paragraph_count() == 50);
    // (only the first 4096 styles and lists are seen: those of the highest ids)
    CHECK(!d.paragraph(0).runs()[0].style.bold() && d.paragraph(0).style().list == ListKind::None);
    CHECK(d.paragraph(49).runs()[0].style.bold() && d.paragraph(49).style().list == ListKind::Number);
  }
}

// --- out of memory ----------------------------------------------------------------------------------------------------------------------

template <class Work>
void starve(TestAllocator& a, const char* what, Work&& work) {
  bool finished = false, refused = false;
  for (int64_t n = 0; n < 200000 && !finished; ++n) {
    const int64_t live = a.live;
    a.left = n;
    const Status status = work();
    a.left = -1;
    if (status != Status::Ok && status != Status::OutOfMemory) printf("  %s: status %d with %lld allocations\n", what, static_cast<int>(status), static_cast<long long>(n));
    CHECK(status == Status::Ok || status == Status::OutOfMemory);
    CHECK(a.live == live);
    finished = status == Status::Ok;
    refused |= status == Status::OutOfMemory;
  }
  CHECK(finished && refused);
}

void test_out_of_memory(TestAllocator& a) {
  Document sample(a);
  build_sample(&sample);
  const std::string file = write(sample);
  starve(a, "write", [&] {
    ByteBuffer out(a);
    const Status status = write_docx(sample, DocxKind::Document, &out);
    if (status == Status::Ok) CHECK(str(out.view()) == file);
    else CHECK(out.size() == 0);
    return status;
  });
  auto read = [&](const std::string& bytes) {
    return [&a, &sample, bytes] {
      Document d(a);
      if (d.paragraph_count() == 0) return Status::OutOfMemory;   // (not even the empty document could be made)
      const Status status = read_docx(bytes_of(bytes), &d);
      if (status != Status::Ok) CHECK(d.paragraph_count() <= 1 && d.byte_count() == 0);
      else check_document(d);
      (void)sample;
      return status;
    };
  };
  starve(a, "read", read(file));
  starve(a, "read word package", read(package(a, word_parts())));
  starve(a, "read abiword", read(read_file("tests/data/wordprocessor/abiword-lists.docx")));
}

}  // namespace

int main() {
  TestAllocator a;
  test_round_trip(a);
  test_abiword(a);
  test_word_package(a);
  test_strict(a);
  test_not_docx(a);
  test_damaged(a);
  test_out_of_memory(a);
  CHECK(a.live == 0);
  if (g_failed) {
    printf("DocxTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("DocxTest: all checks passed\n");
  return 0;
}
