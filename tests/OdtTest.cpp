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

// Host test of the word processor's OpenDocument text files (src/WordProcessor/Odt.hpp): the package and the flat document written and
// read back to the same document and the same bytes, files AbiWord wrote (tests/data/wordprocessor), hand-made parts that exercise style
// inheritance, default styles, list styles, white space, headings, tables, notes, tracked changes and frames, files cut short and with
// single bits wrong, and every allocation failing in turn. Run with tests/run_host_tests.sh OdtTest (ASan and UBSan).

#include <stdio.h>
#include <stdlib.h>

#include <string>
#include <vector>

#include "Media/Zip.hpp"
#include "Proofing/TextScanner.hpp"
#include "WordProcessor/Document.hpp"
#include "WordProcessor/FormatCommon.hpp"
#include "WordProcessor/Odt.hpp"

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
ConstByteView file_bytes(const std::string& s) { return ConstByteView(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

std::string read_file(const char* path) {
  FILE* file = fopen(path, "rb");
  if (!file) return std::string();
  std::string out;
  char buffer[4096];
  size_t n;
  while ((n = fread(buffer, 1, sizeof buffer, file)) > 0) out.append(buffer, n);
  fclose(file);
  return out;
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
      char hex[16];
      snprintf(hex, sizeof hex, "c%06X", run.style.color & 0xFFFFFF);
      out += hex;
    }
    start = run.end;
  }
  return out;
}

// "L|C|R|J li fi ls sa B/N/- P" - a paragraph's style.
std::string style_of(const Paragraph& paragraph) {
  const ParagraphStyle& s = paragraph.style();
  const char align[] = "LCRJ";
  const char list[] = "-BN";
  char out[96];
  snprintf(out, sizeof out, "%c %u %d %u %u %c%s", align[static_cast<int>(s.alignment) & 3], s.left_indent, s.first_indent, s.line_spacing, s.space_after,
           list[static_cast<int>(s.list) % 3], s.page_break_before ? " P" : "");
  return out;
}

std::string describe(const Document& document) {
  std::string out;
  for (uint32_t p = 0; p < document.paragraph_count(); ++p) {
    const Paragraph& paragraph = document.paragraph(p);
    out += "[" + style_of(paragraph) + "] " + str(paragraph.text()) + " {" + runs_of(paragraph) + "}\n";
  }
  return out;
}

// What must hold of every document, whatever was read into it.
void check_document(const Document& document) {
  CHECK(document.paragraph_count() >= 1);
  uint64_t bytes = 0;
  for (uint32_t p = 0; p < document.paragraph_count(); ++p) {
    const Paragraph& paragraph = document.paragraph(p);
    const StringView text = paragraph.text();
    bytes += text.size();
    const ArrayView<const Run> runs = paragraph.runs();
    CHECK(runs.size() >= 1 && runs[runs.size() - 1].end == text.size());
    for (const Run& run : runs) {
      CHECK(run.style.size >= TextStyle::kMinSize && run.style.size <= TextStyle::kMaxSize && run.style.family < FontFamily::Count);
      CHECK((run.style.color >> 24) == 0xFF);
    }
    for (uint64_t at = 0; at < text.size();) {
      const proofing::CodePoint c = proofing::decode_utf8(text, at);
      CHECK(c.valid && (c.value >= 0x20 || c.value == '\t') && c.value != 0x7F);
      at += c.length;
    }
    const ParagraphStyle& style = paragraph.style();
    CHECK(style.left_indent <= ParagraphStyle::kMaxIndent && style.line_spacing >= ParagraphStyle::kMinLineSpacing &&
          style.line_spacing <= ParagraphStyle::kMaxLineSpacing && style.space_after <= ParagraphStyle::kMaxSpace);
  }
  CHECK(bytes == document.byte_count());
}

bool empty_document(const Document& document) { return document.paragraph_count() <= 1 && document.byte_count() == 0; }

TextStyle text_style(FontFamily family = FontFamily::Sans, uint16_t size = TextStyle::kDefaultSize, uint8_t flags = 0, uint32_t color = 0xFF000000) {
  TextStyle style;
  style.family = family;
  style.size = size;
  style.flags = flags;
  style.color = color;
  return style;
}

ParagraphStyle para(Alignment alignment = Alignment::Left, ListKind list = ListKind::None, uint16_t left = 0, int16_t first = 0, uint16_t spacing = 100,
                    uint16_t after = 0, bool page_break = false) {
  ParagraphStyle style;
  style.alignment = alignment;
  style.list = list;
  style.left_indent = left;
  style.first_indent = first;
  style.line_spacing = spacing;
  style.space_after = after;
  style.page_break_before = page_break;
  return style;
}

// A document with everything the model holds.
void build_sample(Document* d) {
  CHECK(d->reset(text_style(FontFamily::Serif, 32, TextStyle::kBold), para(Alignment::Center)) == Status::Ok);
  CHECK(d->append_text("Quarterly Report", text_style(FontFamily::Serif, 32, TextStyle::kBold)) == Status::Ok);

  CHECK(d->append_paragraph(TextStyle(), para(Alignment::Left, ListKind::None, 0, 0, 100, 120)) == Status::Ok);
  CHECK(d->append_text("Plain ", TextStyle()) == Status::Ok);
  CHECK(d->append_text("bold", text_style(FontFamily::Sans, 22, TextStyle::kBold)) == Status::Ok);
  CHECK(d->append_text(" and ", TextStyle()) == Status::Ok);
  CHECK(d->append_text("italic", text_style(FontFamily::Sans, 22, TextStyle::kItalic)) == Status::Ok);
  CHECK(d->append_text(", ", TextStyle()) == Status::Ok);
  CHECK(d->append_text("underlined", text_style(FontFamily::Sans, 22, TextStyle::kUnderline)) == Status::Ok);
  CHECK(d->append_text(", ", TextStyle()) == Status::Ok);
  CHECK(d->append_text("struck", text_style(FontFamily::Sans, 22, TextStyle::kStrike)) == Status::Ok);
  CHECK(d->append_text(", ", TextStyle()) == Status::Ok);
  CHECK(d->append_text("red", text_style(FontFamily::Sans, 22, 0, 0xFFC00000)) == Status::Ok);
  CHECK(d->append_text(" and ", TextStyle()) == Status::Ok);
  CHECK(d->append_text("mono 10.5", text_style(FontFamily::Mono, 21, TextStyle::kBold | TextStyle::kItalic, 0xFF0000FF)) == Status::Ok);
  CHECK(d->append_text(" text.", TextStyle()) == Status::Ok);

  CHECK(d->append_paragraph(TextStyle(), para(Alignment::Right, ListKind::None, 1440, -360, 150, 240)) == Status::Ok);
  CHECK(d->append_text("Right, indented: two  spaces,\ttab, then a line break", text_style(FontFamily::Serif, 24)) == Status::Ok);
  CHECK(d->append_text(kLineBreak, text_style(FontFamily::Serif, 24)) == Status::Ok);
  CHECK(d->append_text("and the line after it.", text_style(FontFamily::Serif, 24)) == Status::Ok);

  CHECK(d->append_paragraph(TextStyle(), para(Alignment::Justify, ListKind::None, 0, 720, 200, 0, true)) == Status::Ok);
  CHECK(d->append_text("   Leading spaces, Gr\xC3\xBC\xC3\x9F" "e \xE2\x80\x93 caf\xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC, astral \xF0\x9D\x84\x9E\xF0\x9F\x98\x80 & <xml> \"q\"  ",
                       TextStyle()) == Status::Ok);
  CHECK(d->append_text("trailing  ", text_style(FontFamily::Sans, 40, TextStyle::kUnderline | TextStyle::kStrike, 0xFF00A000)) == Status::Ok);

  // Lists: bullets at two levels, numbers at two levels, a restart after a deeper level, a kind change, and a numbered list after text.
  const ListKind B = ListKind::Bullet, N = ListKind::Number;
  const struct {
    ListKind kind;
    uint16_t left;
    const char* text;
  } items[] = {{B, 0, "First bullet"},  {B, 0, "Second bullet"}, {B, 720, "Nested bullet"}, {N, 720, "Nested number one"},
               {N, 720, "Nested number two"}, {N, 0, "Top number"}, {N, 0, "Top number two"}, {N, 720, "Deeper number"},
               {N, 0, "Top number restarted"}, {B, 1440, "Third level bullet"}, {B, 100, "Odd indent bullet"}};
  for (const auto& item : items) {
    CHECK(d->append_paragraph(TextStyle(), para(Alignment::Left, item.kind, item.left)) == Status::Ok);
    CHECK(d->append_text(item.text, TextStyle()) == Status::Ok);
  }
  CHECK(d->append_paragraph(TextStyle(), para()) == Status::Ok);
  CHECK(d->append_text("Between the lists.", TextStyle()) == Status::Ok);
  CHECK(d->append_paragraph(TextStyle(), para(Alignment::Center, N, 0, 0, 120, 60)) == Status::Ok);
  CHECK(d->append_text("New list, centred", text_style(FontFamily::Serif, 28)) == Status::Ok);
  // An empty paragraph keeps its look; the last one is plain.
  CHECK(d->append_paragraph(text_style(FontFamily::Mono, 30, TextStyle::kBold), para()) == Status::Ok);
  CHECK(d->append_paragraph(TextStyle(), para()) == Status::Ok);
  CHECK(d->append_text("The end.", TextStyle()) == Status::Ok);
}

bool same_document(const Document& a, const Document& b) {
  if (a.paragraph_count() != b.paragraph_count()) return false;
  for (uint32_t p = 0; p < a.paragraph_count(); ++p) {
    const Paragraph& x = a.paragraph(p);
    const Paragraph& y = b.paragraph(p);
    if (!x.text().equals(y.text()) || !(x.style() == y.style()) || x.runs().size() != y.runs().size()) return false;
    for (uint64_t r = 0; r < x.runs().size(); ++r)
      if (x.runs()[r].end != y.runs()[r].end || !(x.runs()[r].style == y.runs()[r].style)) return false;
  }
  return true;
}

std::string member_of(TestAllocator& a, const std::string& package, const char* name) {
  media::MemoryZipSource source(file_bytes(package));
  media::ZipReader zip(a, source);
  if (!zip.open()) return std::string();
  const media::ZipEntry* entry = zip.find(name);
  ByteBuffer out(a);
  if (!entry || !zip.extract(*entry, 1 << 26, &out)) return std::string();
  return str(out.view());
}

using Members = std::vector<std::pair<std::string, std::string>>;

std::string zip_of(TestAllocator& a, const Members& members) {
  ByteBuffer out(a);
  media::ZipWriter zip(a, &out);
  for (const auto& member : members) CHECK(zip.add(sv(member.first), file_bytes(member.second), member.first == "mimetype"));
  CHECK(zip.finish());
  return str(out.view());
}

size_t count_of(const std::string& text, const std::string& needle) {
  size_t count = 0;
  for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) ++count;
  return count;
}

// --- writing and reading back ---------------------------------------------------------------------------------------------------------

void test_round_trip(TestAllocator& a) {
  Document sample(a);
  build_sample(&sample);
  check_document(sample);

  for (const bool is_template : {false, true}) {
    ByteBuffer file(a);
    CHECK(write_odt(sample, is_template, &file) == Status::Ok);
    const std::string package = str(file.view());
    CHECK(looks_like_odt(file.view()) && !looks_like_fodt(file.view()));
    // The mimetype comes first, stored, without an extra field.
    const std::string mime = is_template ? "application/vnd.oasis.opendocument.text-template" : "application/vnd.oasis.opendocument.text";
    CHECK(package.compare(0, 4, "PK\x03\x04") == 0 && package[8] == 0 && package[9] == 0 && package[26] == 8 && package[27] == 0 && package[28] == 0 &&
          package[29] == 0 && package.compare(30, 8, "mimetype") == 0 && package.compare(38, mime.size(), mime) == 0);
    const std::string manifest = member_of(a, package, "META-INF/manifest.xml");
    CHECK(manifest.find("manifest:version=\"1.3\"") != std::string::npos && manifest.find(mime) != std::string::npos);
    for (const char* part : {"content.xml", "styles.xml", "meta.xml", "settings.xml"})
      CHECK(manifest.find(std::string("manifest:full-path=\"") + part + "\"") != std::string::npos && !member_of(a, package, part).empty());

    Document read(a);
    CHECK(read_odt(file.view(), &read) == Status::Ok);
    check_document(read);
    CHECK(same_document(sample, read));
    if (!same_document(sample, read)) printf("written:\n%s\nread:\n%s\n", describe(sample).c_str(), describe(read).c_str());
    ByteBuffer again(a);
    CHECK(write_odt(read, is_template, &again) == Status::Ok && str(again.view()) == package);
  }

  // What the content says, checked against the specification's words.
  ByteBuffer file(a);
  CHECK(write_odt(sample, false, &file) == Status::Ok);
  const std::string content = member_of(a, str(file.view()), "content.xml");
  const std::string styles = member_of(a, str(file.view()), "styles.xml");
  CHECK(content.find("office:version=\"1.3\"") != std::string::npos);
  CHECK(content.find("<text:p text:style-name=\"P4\"><text:s text:c=\"3\"/>Leading spaces") != std::string::npos);
  CHECK(content.find("two <text:s/>spaces,<text:tab/>tab, then a line break<text:line-break/>and") != std::string::npos);
  CHECK(content.find("trailing <text:s/></text:span></text:p>") != std::string::npos);
  CHECK(content.find("&amp; &lt;xml&gt;") != std::string::npos);
  CHECK(content.find("fo:break-before=\"page\"") != std::string::npos && content.find("fo:line-height=\"150%\"") != std::string::npos);
  CHECK(content.find("fo:margin-left=\"72pt\" fo:text-indent=\"-18pt\"") != std::string::npos);
  CHECK(content.find("fo:font-size=\"10.5pt\"") != std::string::npos && content.find("fo:color=\"#C00000\"") != std::string::npos);
  CHECK(content.find("style:text-underline-style=\"solid\" style:text-underline-width=\"auto\" style:text-underline-color=\"font-color\"") != std::string::npos);
  CHECK(content.find("style:text-line-through-style=\"solid\"") != std::string::npos);
  CHECK(content.find("text:list-level-position-and-space-mode=\"label-alignment\"") != std::string::npos);
  CHECK(content.find("<text:list-level-style-number text:level=\"10\"") != std::string::npos);
  // Restarts where the layout restarts: the nested numbers, the top numbers, the deeper one, the top one after it, the new list.
  CHECK(count_of(content, "text:start-value=\"1\"") == 5);
  CHECK(count_of(content, "<text:list ") == count_of(content, "</text:list>"));
  CHECK(count_of(content, "<text:list-item") == count_of(content, "</text:list-item>"));
  CHECK(styles.find("fo:page-width=\"8.5in\" fo:page-height=\"11in\"") != std::string::npos && styles.find("style:name=\"Standard\"") != std::string::npos);
  CHECK(styles.find("style:font-family-generic=\"roman\"") != std::string::npos);
  CHECK(member_of(a, str(file.view()), "meta.xml").find("<meta:generator>") != std::string::npos);

  // The flat document.
  String flat(a);
  CHECK(write_fodt(sample, &flat) == Status::Ok);
  CHECK(looks_like_fodt(flat.view().bytes()) && !looks_like_odt(flat.view().bytes()));
  CHECK(flat.view().find("office:mimetype=\"application/vnd.oasis.opendocument.text\"") != StringView::npos);
  Document read(a);
  CHECK(read_fodt(flat.view().bytes(), &read) == Status::Ok);
  check_document(read);
  CHECK(same_document(sample, read));
  String flat_again(a);
  CHECK(write_fodt(read, &flat_again) == Status::Ok && flat_again.view().equals(flat.view()));

  // An empty document.
  Document empty(a);
  CHECK(empty.reset() == Status::Ok);
  CHECK(write_odt(empty, false, &file) == Status::Ok);
  CHECK(read_odt(file.view(), &read) == Status::Ok && same_document(empty, read));
  CHECK(write_fodt(empty, &flat) == Status::Ok);
  CHECK(read_fodt(flat.view().bytes(), &read) == Status::Ok && same_document(empty, read));

  // Not ours.
  CHECK(read_odt(ConstByteView(), &read) == Status::InvalidData && empty_document(read));
  CHECK(read_fodt(ConstByteView(), &read) == Status::InvalidData && empty_document(read));
  const std::string spreadsheet = zip_of(a, {{"mimetype", "application/vnd.oasis.opendocument.spreadsheet"}, {"content.xml", "<office:document-content/>"}});
  CHECK(!looks_like_odt(file_bytes(spreadsheet)) && read_odt(file_bytes(spreadsheet), &read) == Status::InvalidData);
  const std::string other_flat = "<?xml version=\"1.0\"?><office:document office:mimetype=\"application/vnd.oasis.opendocument.spreadsheet\"/>";
  CHECK(!looks_like_fodt(file_bytes(other_flat)) && read_fodt(file_bytes(other_flat), &read) == Status::InvalidData);
}

// --- hand-made parts ----------------------------------------------------------------------------------------------------------------------

const char kNs[] =
    " xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\" xmlns:style=\"urn:oasis:names:tc:opendocument:xmlns:style:1.0\""
    " xmlns:text=\"urn:oasis:names:tc:opendocument:xmlns:text:1.0\" xmlns:table=\"urn:oasis:names:tc:opendocument:xmlns:table:1.0\""
    " xmlns:draw=\"urn:oasis:names:tc:opendocument:xmlns:drawing:1.0\" xmlns:fo=\"urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0\""
    " xmlns:svg=\"urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\""
    " xmlns:xlink=\"http://www.w3.org/1999/xlink\"";

const std::string kStyles = std::string("<?xml version=\"1.0\" encoding=\"UTF-8\"?><office:document-styles") + kNs + " office:version=\"1.3\">" +
    "<office:font-face-decls>"
    "<style:font-face style:name=\"Body Face\" svg:font-family=\"&apos;Liberation Serif&apos;\" style:font-family-generic=\"roman\"/>"
    "<style:font-face style:name=\"Code\" svg:font-family=\"Fira Code\" style:font-pitch=\"fixed\"/>"
    "<style:font-face style:name=\"Fancy\" svg:font-family=\"Chalkduster\" style:font-family-generic=\"roman\"/>"
    "</office:font-face-decls><office:styles>"
    "<style:default-style style:family=\"paragraph\"><style:paragraph-properties fo:line-height=\"115%\"/>"
    "<style:text-properties fo:font-size=\"10pt\" fo:color=\"#112233\"/></style:default-style>"
    "<style:default-style style:family=\"table\"><style:table-properties/></style:default-style>"
    "<style:style style:name=\"Standard\" style:family=\"paragraph\"/>"
    "<style:style style:name=\"Base\" style:family=\"paragraph\" style:parent-style-name=\"Standard\">"
    "<style:paragraph-properties fo:margin-left=\"2.54cm\" fo:margin-bottom=\"6pt\"/>"
    "<style:text-properties style:font-name=\"Body Face\" fo:font-size=\"14pt\" fo:font-style=\"italic\"/></style:style>"
    "<style:style style:name=\"Child\" style:family=\"paragraph\" style:parent-style-name=\"Base\">"
    "<style:text-properties fo:font-size=\"150%\" fo:font-weight=\"700\"/></style:style>"
    "<style:style style:name=\"Heading\" style:family=\"paragraph\" style:parent-style-name=\"Standard\">"
    "<style:text-properties fo:font-size=\"20pt\"/></style:style>"
    "<style:style style:name=\"Loop\" style:family=\"paragraph\" style:parent-style-name=\"Loop2\"><style:text-properties fo:font-size=\"9pt\"/></style:style>"
    "<style:style style:name=\"Loop2\" style:family=\"paragraph\" style:parent-style-name=\"Loop\"/>"
    "<style:style style:name=\"Numbered\" style:family=\"paragraph\" style:list-style-name=\"Numbers\"/>"
    "<style:style style:name=\"Emph\" style:family=\"text\"><style:text-properties style:text-underline-type=\"single\" fo:font-family=\"&apos;Courier New&apos;, monospace\"/></style:style>"
    "<text:list-style style:name=\"Numbers\"><text:list-level-style-number text:level=\"1\" style:num-format=\"1\"/>"
    "<text:list-level-style-number text:level=\"2\" style:num-format=\"\"/></text:list-style>"
    "</office:styles><office:automatic-styles><style:page-layout style:name=\"pm1\"/>"
    "<style:style style:name=\"P1\" style:family=\"paragraph\"><style:text-properties fo:font-size=\"40pt\"/></style:style>"
    "</office:automatic-styles></office:document-styles>";

std::string content_of(const std::string& automatic, const std::string& body) {
  return std::string("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<office:document-content") + kNs + " office:version=\"1.3\">" +
         "<office:font-face-decls><style:font-face style:name=\"Mono Face\" svg:font-family=\"&apos;DejaVu Sans Mono&apos;\" style:font-family-generic=\"swiss\"/>"
         "</office:font-face-decls><office:automatic-styles>" + automatic + "</office:automatic-styles><office:body><office:text>"
         "<text:sequence-decls><text:sequence-decl text:display-outline-level=\"0\" text:name=\"Figure\"/></text:sequence-decls>" + body +
         "</office:text></office:body></office:document-content>";
}

std::string package_of(TestAllocator& a, const std::string& content, bool with_styles = true) {
  Members members = {{"mimetype", "application/vnd.oasis.opendocument.text"}, {"content.xml", content}};
  if (with_styles) members.push_back({"styles.xml", kStyles});
  members.push_back({"META-INF/manifest.xml", "<manifest:manifest xmlns:manifest=\"urn:oasis:names:tc:opendocument:xmlns:manifest:1.0\"/>"});
  return zip_of(a, members);
}

const std::string kAutomatic =
    "<style:style style:name=\"P1\" style:family=\"paragraph\" style:parent-style-name=\"Child\"><style:paragraph-properties fo:text-align=\"center\"/></style:style>"
    "<style:style style:name=\"P2\" style:family=\"paragraph\" style:parent-style-name=\"Standard\">"
    "<style:paragraph-properties fo:text-align=\"end\" fo:margin-left=\"25.4mm\" fo:text-indent=\"-6pc\" fo:margin-bottom=\"96px\" fo:line-height=\"0.5in\"/></style:style>"
    "<style:style style:name=\"P3\" style:family=\"paragraph\"><style:paragraph-properties fo:break-after=\"page\" fo:text-align=\"justify\"/></style:style>"
    "<style:style style:name=\"P4\" style:family=\"paragraph\"><style:paragraph-properties fo:margin=\"1in\" fo:margin-bottom=\"0in\"/>"
    "<style:text-properties style:font-name=\"Mono Face\"/></style:style>"
    "<style:style style:name=\"P5\" style:family=\"paragraph\" style:parent-style-name=\"Loop\"/>"
    "<style:style style:name=\"P6\" style:family=\"paragraph\" style:list-style-name=\"Numbers\"/>"
    "<style:style style:name=\"T1\" style:family=\"text\" style:parent-style-name=\"Emph\"><style:text-properties fo:color=\"#FF8000\" fo:font-size=\"50%\"/></style:style>"
    "<style:style style:name=\"T2\" style:family=\"text\"><style:text-properties fo:font-weight=\"bold\" style:text-line-through-style=\"solid\" style:font-name=\"Fancy\"/></style:style>"
    "<style:style style:name=\"T3\" style:family=\"text\"><style:text-properties text:display=\"none\"/></style:style>"
    "<style:style style:name=\"H1\" style:family=\"paragraph\" style:parent-style-name=\"Heading\"/>"
    "<text:list-style style:name=\"L1\"><text:list-level-style-bullet text:level=\"1\" text:bullet-char=\"*\"/>"
    "<text:list-level-style-number text:level=\"2\" style:num-format=\"a\"/><text:list-level-style-bullet text:level=\"3\" text:bullet-char=\"-\"/></text:list-style>"
    "<text:list-style style:name=\"L2\"><text:list-level-style-number text:level=\"1\" style:num-format=\"1\"/></text:list-style>";

Document* read_package_of(TestAllocator& a, const std::string& body, Document* out, bool with_styles = true) {
  const std::string package = package_of(a, content_of(kAutomatic, body), with_styles);
  CHECK(looks_like_odt(file_bytes(package)));
  const Status status = read_odt(file_bytes(package), out);
  CHECK(status == Status::Ok);
  check_document(*out);
  return out;
}

void test_styles(TestAllocator& a) {
  Document d(a);
  // Inheritance: default style (10pt, #112233, 115%) <- Standard <- Base (serif 14pt italic, 1in, 6pt after) <- Child (150%, bold) <- P1 (centre).
  read_package_of(a, "<text:p text:style-name=\"P1\">Inherited <text:span text:style-name=\"T1\">spanned <text:span text:style-name=\"T2\">deeper</text:span></text:span></text:p>"
                     "<text:p>Default</text:p><text:p text:style-name=\"P2\">Units</text:p><text:p text:style-name=\"P3\">Break after</text:p>"
                     "<text:p text:style-name=\"P4\">Shorthand<text:span text:style-name=\"T3\">hidden</text:span></text:p><text:p text:style-name=\"P5\">Loop</text:p>",
                  &d);
  CHECK(d.paragraph_count() == 6);
  if (d.paragraph_count() == 6) {
    CHECK(str(d.paragraph(0).text()) == "Inherited spanned deeper");
    CHECK(style_of(d.paragraph(0)) == "C 1440 0 115 120 -");
    // 14pt * 150% = 21pt bold italic serif; the span: monospace, underlined, half the size, orange; deeper: bold, struck, Chalkduster (a roman face).
    CHECK(runs_of(d.paragraph(0)) == "0-10:BIs42f1c112233 10-18:BIUs21f2cFF8000 18-24:BIUSs21f1cFF8000");
    CHECK(runs_of(d.paragraph(1)) == "0-7:s20c112233" && style_of(d.paragraph(1)) == "L 0 0 115 0 -");
    // 25.4mm, -6pc, 96px, a fixed 0.5in line against a 10pt font (720 twips / 234 twips of a 10pt line).
    CHECK(style_of(d.paragraph(2)) == "R 1440 -1440 307 1440 -");
    if (style_of(d.paragraph(2)) != "R 1440 -1440 307 1440 -") printf("  P2: %s\n", style_of(d.paragraph(2)).c_str());
    CHECK(style_of(d.paragraph(3)) == "J 0 0 115 0 -" && style_of(d.paragraph(4)) == "L 1440 0 115 0 - P");
    CHECK(str(d.paragraph(4).text()) == "Shorthand" && runs_of(d.paragraph(4)) == "0-9:s20f2c112233");
    // A loop of parents ends where it closes.
    CHECK(runs_of(d.paragraph(5)) == "0-4:s18c112233");
  }

  // Without styles.xml: the defaults of the model.
  read_package_of(a, "<text:p text:style-name=\"P1\">No sheet</text:p>", &d, false);
  CHECK(d.paragraph_count() == 1 && runs_of(d.paragraph(0)) == "0-8:" && style_of(d.paragraph(0)) == "C 0 0 100 0 -");
}

void test_lists(TestAllocator& a) {
  Document d(a);
  read_package_of(a,
                  "<text:list text:style-name=\"L1\">"
                  "<text:list-item><text:p>one</text:p><text:p>one, second paragraph</text:p>"
                  "<text:list><text:list-item><text:p>one.a</text:p></text:list-item>"
                  "<text:list-item><text:list><text:list-item><text:p>level three</text:p></text:list-item></text:list></text:list-item></text:list></text:list-item>"
                  "<text:list-header><text:p>header</text:p></text:list-header>"
                  "<text:list-item><text:p text:style-name=\"P6\">numbered by its paragraph style</text:p></text:list-item>"
                  "<text:list-item><text:p text:style-name=\"Numbered\">by its common style</text:p>"
                  "<text:list><text:list-item><text:p text:style-name=\"Numbered\">no label (num-format empty)</text:p></text:list-item></text:list></text:list-item>"
                  "</text:list>"
                  "<text:list text:style-name=\"L2\"><text:list-item><text:p>numbered</text:p>"
                  "<text:list text:style-name=\"L1\"><text:list-item><text:p>own style deeper</text:p></text:list-item></text:list></text:list-item></text:list>"
                  "<text:list><text:list-item><text:p>no style at all</text:p></text:list-item></text:list>"
                  "<text:list text:style-name=\"L1\"><text:list-item text:style-override=\"L2\"><text:p>overridden</text:p></text:list-item></text:list>"
                  "<text:numbered-paragraph text:level=\"2\" text:style-name=\"L1\"><text:p>numbered paragraph</text:p></text:numbered-paragraph>"
                  "<text:list text:style-name=\"L1\"><text:list-item><text:h text:outline-level=\"2\">heading in a list</text:h></text:list-item></text:list>",
                  &d);
  const char* expected[][2] = {{"one", "L 0 0 115 0 B"},
                               {"one, second paragraph", "L 360 0 115 0 -"},
                               {"one.a", "L 720 0 115 0 N"},
                               {"level three", "L 1440 0 115 0 B"},
                               {"header", "L 360 0 115 0 -"},
                               {"numbered by its paragraph style", "L 0 0 115 0 N"},
                               {"by its common style", "L 0 0 115 0 N"},
                               {"no label (num-format empty)", "L 1080 0 115 0 -"},
                               {"numbered", "L 0 0 115 0 N"},
                               {"own style deeper", "L 720 0 115 0 N"},
                               {"no style at all", "L 0 0 115 0 B"},
                               {"overridden", "L 0 0 115 0 N"},
                               {"numbered paragraph", "L 720 0 115 0 N"},
                               {"heading in a list", "L 0 0 115 0 B"}};
  CHECK(d.paragraph_count() == sizeof expected / sizeof expected[0]);
  for (uint32_t p = 0; p < d.paragraph_count() && p < sizeof expected / sizeof expected[0]; ++p) {
    if (str(d.paragraph(p).text()) != expected[p][0] || style_of(d.paragraph(p)) != expected[p][1])
      printf("  list paragraph %u: '%s' [%s], expected '%s' [%s]\n", p, str(d.paragraph(p).text()).c_str(), style_of(d.paragraph(p)).c_str(), expected[p][0],
             expected[p][1]);
    CHECK(str(d.paragraph(p).text()) == expected[p][0] && style_of(d.paragraph(p)) == expected[p][1]);
  }
  if (d.paragraph_count() == 14) CHECK(runs_of(d.paragraph(13)) == "0-17:Bs28c112233");
}

void test_text(TestAllocator& a) {
  Document d(a);
  read_package_of(a,
                  "<text:p>  a   b\n c <text:s text:c=\"3\"/>d<text:tab/> e<text:line-break/> f <text:span> g</text:span> </text:p>"
                  "<text:p><text:s/>x<text:soft-page-break/>y\t\tz&#x9;&#10;w&amp;&#x1D11E;</text:p>"
                  "<text:h text:outline-level=\"2\">Heading <text:span text:style-name=\"T1\">two</text:span></text:h>"
                  "<text:h text:style-name=\"H1\" text:outline-level=\"1\">Sized heading</text:h><text:h>Level one</text:h>"
                  "<table:table table:name=\"T\"><table:table-column/><table:table-row><table:table-cell><text:p>cell 1</text:p></table:table-cell>"
                  "<table:table-cell><text:p>cell 2</text:p><text:p>cell 2b</text:p></table:table-cell></table:table-row>"
                  "<table:table-row><table:covered-table-cell/></table:table-row></table:table>"
                  "<text:p>before<text:note text:note-class=\"footnote\"><text:note-citation>1</text:note-citation><text:note-body><text:p>the note</text:p></text:note-body></text:note> after</text:p>"
                  "<text:tracked-changes><text:changed-region text:id=\"c1\"><text:deletion><office:change-info><dc:creator>A</dc:creator></office:change-info>"
                  "<text:p>deleted</text:p></text:deletion></text:changed-region></text:tracked-changes>"
                  "<text:p>kept<text:change text:change-id=\"c1\"/> <text:change-start text:change-id=\"c2\"/>inserted<text:change-end text:change-id=\"c2\"/></text:p>"
                  "<text:p>note<office:annotation><dc:creator>B</dc:creator><text:p>comment</text:p></office:annotation>d</text:p>"
                  "<text:p>A<draw:frame draw:name=\"f\"><draw:text-box><text:p>in a box</text:p></draw:text-box></draw:frame>B</text:p>"
                  "<text:p><draw:frame><draw:image xlink:href=\"Pictures/x.png\"><text:p>alt</text:p></draw:image><svg:title>title</svg:title></draw:frame></text:p>"
                  "<text:p>Date <text:date text:date-value=\"2026-12-14\">14/12/2026</text:date>, page <text:page-number>3</text:page-number>, "
                  "<text:a xlink:href=\"https://example.org\">link</text:a><text:bookmark text:name=\"m\"/>.</text:p>"
                  "<text:table-of-content><text:table-of-content-source><text:index-title-template>Contents</text:index-title-template></text:table-of-content-source>"
                  "<text:index-body><text:p>Entry<text:tab/>1</text:p></text:index-body></text:table-of-content>"
                  "<text:section text:name=\"S\"><text:p>in a section</text:p></text:section>"
                  "<text:p text:style-name=\"P3\">break after</text:p><text:p>on a new page</text:p><text:p/>",
                  &d);
  // (a space after a tab, a line break or text:s stands, as LibreOffice reads it)
  const char* expected[] = {"a b c    d\t e\xE2\x80\xA8 f g ", " xy z w&\xF0\x9D\x84\x9E", "Heading two", "Sized heading", "Level one", "cell 1", "cell 2",
                            "cell 2b", "before after", "kept inserted", "noted", "A", "in a box", "B", "", "Date 14/12/2026, page 3, link.", "Entry\t1",
                            "in a section", "break after", "on a new page", ""};
  CHECK(d.paragraph_count() == sizeof expected / sizeof expected[0]);
  for (uint32_t p = 0; p < d.paragraph_count() && p < sizeof expected / sizeof expected[0]; ++p) {
    if (str(d.paragraph(p).text()) != expected[p]) printf("  paragraph %u: '%s', expected '%s'\n", p, str(d.paragraph(p).text()).c_str(), expected[p]);
    CHECK(str(d.paragraph(p).text()) == expected[p]);
  }
  if (d.paragraph_count() == sizeof expected / sizeof expected[0]) {
    CHECK(runs_of(d.paragraph(2)) == "0-8:Bs28c112233 8-11:BUs14f2cFF8000");   // heading_size(2) = 14pt; the span halves it
    CHECK(runs_of(d.paragraph(3)) == "0-13:s40c112233");                     // the style gives a size: as the style says
    CHECK(runs_of(d.paragraph(4)) == "0-9:Bs32c112233");                     // no outline level: 1
    CHECK(d.paragraph(19).style().page_break_before && !d.paragraph(18).style().page_break_before);
  }
}

void test_flat(TestAllocator& a) {
  const std::string flat = std::string("\xEF\xBB\xBF<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!-- made by hand -->\n<office:document") + kNs +
                           " office:version=\"1.3\" office:mimetype=\"application/vnd.oasis.opendocument.text-template\">"
                           "<office:meta/><office:font-face-decls><style:font-face style:name=\"T\" svg:font-family=\"Times\"/></office:font-face-decls>"
                           "<office:styles><style:default-style style:family=\"paragraph\"><style:text-properties fo:font-size=\"12pt\"/></style:default-style>"
                           "<style:style style:name=\"Quote\" style:family=\"paragraph\"><style:paragraph-properties fo:margin-left=\"0.5in\"/></style:style></office:styles>"
                           "<office:automatic-styles><style:style style:name=\"P1\" style:family=\"paragraph\" style:parent-style-name=\"Quote\">"
                           "<style:text-properties style:font-name=\"T\" fo:font-style=\"italic\"/></style:style></office:automatic-styles>"
                           "<office:master-styles><style:master-page style:name=\"Standard\"><style:header><text:p>header text</text:p></style:header></style:master-page></office:master-styles>"
                           "<office:body><office:text><text:p text:style-name=\"P1\">Flat <text:span>text</text:span></text:p>"
                           "<text:list><text:list-item><text:p>item</text:p></text:list-item></text:list></office:text></office:body></office:document>";
  CHECK(looks_like_fodt(file_bytes(flat)) && !looks_like_odt(file_bytes(flat)));
  Document d(a);
  CHECK(read_fodt(file_bytes(flat), &d) == Status::Ok);
  check_document(d);
  CHECK(d.paragraph_count() == 2 && describe(d) == "[L 720 0 100 0 -] Flat text {0-9:Is24f1}\n[L 0 0 100 0 B] item {0-4:s24}\n");
}

// --- files from a reference program -------------------------------------------------------------------------------------------------------

// Files AbiWord wrote (abiword --to=odt), from our own content: abiword-sample.odt of the package write_odt() makes of build_sample(), and
// abiword-lists.odt of a small HTML page with headings, runs, nested bulleted and numbered lists and a table.
void test_abiword(TestAllocator& a) {
  const std::string sample = read_file("tests/data/wordprocessor/abiword-sample.odt");
  const std::string lists = read_file("tests/data/wordprocessor/abiword-lists.odt");
  CHECK(!sample.empty() && !lists.empty());
  CHECK(looks_like_odt(file_bytes(sample)) && looks_like_odt(file_bytes(lists)));
  Document read(a);
  // AbiWord keeps every run's font, size, flags and colour and every paragraph's look. What it changes: the page break becomes an empty
  // paragraph of its own; it writes the three leading spaces as " <text:s text:c="2"/>", whose first space ODF collapses away; a nested
  // list takes its outer list's style (the nested numbers become bullets, the third-level bullet a number).
  CHECK(read_odt(file_bytes(sample), &read) == Status::Ok);
  check_document(read);
  const std::string expected_sample =
      "[C 0 0 100 0 -] Quarterly Report {0-16:Bs32f1}\n"
      "[L 0 0 100 120 -] Plain bold and italic, underlined, struck, red and mono 10.5 text. {0-6: 6-10:B 10-15: 15-21:I 21-23: 23-33:U 33-35: 35-41:S 41-43: 43-46:cC00000 46-51: 51-60:BIs21f2c0000FF 60-66:}\n"
      "[R 1440 -360 150 240 -] Right, indented: two  spaces,\ttab, then a line break\xE2\x80\xA8" "and the line after it. {0-77:s24f1}\n"
      "[L 0 0 100 0 - P]  {0-0:}\n"
      "[J 0 720 200 0 -]   Leading spaces, Gr\xC3\xBC\xC3\x9F" "e \xE2\x80\x93 caf\xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC, astral \xF0\x9D\x84\x9E\xF0\x9F\x98\x80 & <xml> \"q\"  trailing   {0-73: 73-83:USs40c00A000}\n"
      "[L 0 0 100 0 B] First bullet {0-12:}\n"
      "[L 0 0 100 0 B] Second bullet {0-13:}\n"
      "[L 720 0 100 0 B] Nested bullet {0-13:}\n"
      "[L 720 0 100 0 B] Nested number one {0-17:}\n"
      "[L 720 0 100 0 B] Nested number two {0-17:}\n"
      "[L 0 0 100 0 N] Top number {0-10:}\n"
      "[L 0 0 100 0 N] Top number two {0-14:}\n"
      "[L 720 0 100 0 N] Deeper number {0-13:}\n"
      "[L 0 0 100 0 N] Top number restarted {0-20:}\n"
      "[L 1440 0 100 0 N] Third level bullet {0-18:}\n"
      "[L 100 0 100 0 B] Odd indent bullet {0-17:}\n"
      "[L 0 0 100 0 -] Between the lists. {0-18:}\n"
      "[C 0 0 120 60 N] New list, centred {0-17:s28f1}\n"
      "[L 0 0 100 0 -]  {0-0:Bs30f2}\n"
      "[L 0 0 100 0 -] The end. {0-8:}\n";
  if (describe(read) != expected_sample) printf("abiword-sample.odt read as:\n%s", describe(read).c_str());
  CHECK(describe(read) == expected_sample);

  // Headings in AbiWord's heading styles (17 and 14 pt bold, 3 pt after), runs, lists whose paragraphs carry the label's place as their
  // margin (the ODF 1.1 label-width-and-position mode), a table (written as <text:p>...</text:h>), and the empty paragraphs it ends with.
  CHECK(read_odt(file_bytes(lists), &read) == Status::Ok);
  check_document(read);
  const std::string expected_lists =
      "[L 0 0 100 60 -] Heading One {0-11:Bs34}\n"
      "[L 0 0 100 60 -] Heading Two {0-11:Bs28}\n"
      "[L 0 0 100 0 -] Some bold, italic, underlined and green text. {0-5:s24f1 5-9:Bs24f1 9-11:s24f1 11-17:Is24f1 17-19:s24f1 19-29:Us24f1 29-34:s24f1 34-39:s24f1c008000 39-45:s24f1}\n"
      "[C 0 0 100 0 -] Centred {0-7:s24f1}\n"
      "[L 288 0 100 0 B] Apple {0-5:s24f1}\n"
      "[L 288 0 100 0 B] Banana {0-6:s24f1}\n"
      "[L 1008 0 100 0 B] Small {0-5:s24f1}\n"
      "[L 1008 0 100 0 B] Large {0-5:s24f1}\n"
      "[L 288 0 100 0 B] Cherry {0-6:s24f1}\n"
      "[L 288 0 100 0 N] One {0-3:s24f1}\n"
      "[L 288 0 100 0 N] Two {0-3:s24f1}\n"
      "[L 1008 0 100 0 N] Two A {0-5:s24f1}\n"
      "[L 288 0 100 0 N] Three {0-5:s24f1}\n"
      "[L 0 0 100 0 -] Cell A {0-6:}\n"
      "[L 0 0 100 0 -] Cell B {0-6:}\n"
      "[L 0 0 100 0 -] The end. {0-8:s24f1}\n"
      "[L 0 0 100 0 -]  {0-0:s24f1}\n"
      "[L 0 0 100 0 -]  {0-0:s24f1}\n"
      "[L 0 0 100 0 -]  {0-0:s24f1}\n";
  if (describe(read) != expected_lists) printf("abiword-lists.odt read as:\n%s", describe(read).c_str());
  CHECK(describe(read) == expected_lists);

  // Cut short and with bits wrong, as damaged files of another program's making.
  for (const std::string* file : {&sample, &lists}) {
    for (size_t n = 0; n < file->size(); n += 3) {
      const Status status = read_odt(file_bytes(file->substr(0, n)), &read);
      CHECK(status == Status::Ok || status == Status::InvalidData);
      check_document(read);
    }
  }
}

// --- damaged files -------------------------------------------------------------------------------------------------------------------------

void test_damage(TestAllocator& a) {
  Document sample(a);
  build_sample(&sample);
  ByteBuffer file(a);
  CHECK(write_odt(sample, false, &file) == Status::Ok);
  const std::string package = str(file.view());
  String flat_text(a);
  CHECK(write_fodt(sample, &flat_text) == Status::Ok);
  const std::string flat = str(flat_text.view());
  const std::string content = member_of(a, package, "content.xml");
  const std::string styles = member_of(a, package, "styles.xml");
  const int64_t live = a.live;
  Document read(a);

  // The package cut short at every length: never a crash; with the directory gone, not a package.
  for (size_t n = 0; n < package.size(); ++n) {
    const Status status = read_odt(file_bytes(package.substr(0, n)), &read);
    CHECK(status == Status::InvalidData || status == Status::Ok);
    check_document(read);
  }
  // The parts cut short inside a sound package: what was read stays.
  for (size_t n = 0; n < content.size(); n += n < 4000 ? 1 : 7) {
    const std::string cut = package_of(a, content.substr(0, n));
    const Status status = read_odt(file_bytes(cut), &read);
    CHECK(status == Status::Ok || status == Status::InvalidData);
    check_document(read);
  }
  for (size_t n = 0; n < styles.size(); n += 3) {
    Members members = {{"mimetype", "application/vnd.oasis.opendocument.text"}, {"content.xml", content}, {"styles.xml", styles.substr(0, n)}};
    CHECK(read_odt(file_bytes(zip_of(a, members)), &read) == Status::Ok);
    check_document(read);
    CHECK(read.paragraph_count() == sample.paragraph_count());
  }
  for (size_t n = 0; n < flat.size(); n += n < 3000 ? 1 : 5) {
    const Status status = read_fodt(file_bytes(flat.substr(0, n)), &read);
    CHECK(status == Status::Ok || status == Status::InvalidData);
    check_document(read);
  }
  // Single bits wrong: in the package (a CRC catches most), in the parts, in the flat document.
  uint32_t seed = 12345;
  const auto next = [&]() { return seed = seed * 1103515245u + 12345u; };
  for (uint32_t round = 0; round < 3000; ++round) {
    std::string damaged = package;
    const size_t index = next() % damaged.size();
    damaged[index] = static_cast<char>(damaged[index] ^ (1 << (next() % 8)));
    const Status status = read_odt(file_bytes(damaged), &read);
    CHECK(status == Status::Ok || status == Status::InvalidData);
    check_document(read);
  }
  for (uint32_t round = 0; round < 3000; ++round) {
    std::string damaged_content = content, damaged_styles = styles;
    std::string& target = round % 3 == 0 ? damaged_styles : damaged_content;
    const size_t index = next() % target.size();
    target[index] = static_cast<char>(target[index] ^ (1 << (next() % 8)));
    if (round % 5 == 0) target[next() % target.size()] = "<>\"/& =:"[next() % 8];
    Members members = {{"mimetype", "application/vnd.oasis.opendocument.text"}, {"content.xml", damaged_content}, {"styles.xml", damaged_styles}};
    const Status status = read_odt(file_bytes(zip_of(a, members)), &read);
    CHECK(status == Status::Ok || status == Status::InvalidData);
    check_document(read);
    std::string damaged_flat = flat;
    const size_t at = next() % damaged_flat.size();
    damaged_flat[at] = static_cast<char>(damaged_flat[at] ^ (1 << (next() % 8)));
    const Status flat_status = read_fodt(file_bytes(damaged_flat), &read);
    CHECK(flat_status == Status::Ok || flat_status == Status::InvalidData);
    check_document(read);
  }
  // Silly numbers: a huge text:c, deep nesting, a huge style chain, lengths without units.
  {
    std::string body = "<text:p><text:s text:c=\"99999999999\"/>x</text:p><text:p text:style-name=\"P2\">";
    for (int i = 0; i < 100; ++i) body += "<text:span text:style-name=\"T1\">";
    body += "deep";
    for (int i = 0; i < 100; ++i) body += "</text:span>";
    body += "</text:p><text:p>";
    // (deeper than the XML reader goes: the document ends there)
    for (int i = 0; i < 300; ++i) body += "<text:span>";
    body += "too deep</text:p>";
    std::string automatic = "<style:style style:name=\"P2\" style:family=\"paragraph\" style:parent-style-name=\"C0\"><style:paragraph-properties fo:margin-left=\"99999999in\" fo:text-indent=\"-1e9pt\" fo:line-height=\"100000%\" fo:margin-bottom=\"12\"/></style:style>"
                            "<style:style style:name=\"T1\" style:family=\"text\"><style:text-properties fo:font-size=\"200%\"/></style:style>";
    for (int i = 0; i < 100; ++i)
      automatic += "<style:style style:name=\"C" + std::to_string(i) + "\" style:family=\"paragraph\" style:parent-style-name=\"C" + std::to_string(i + 1) +
                   "\"><style:text-properties fo:font-size=\"" + std::to_string(i + 6) + "pt\"/></style:style>";
    CHECK(read_odt(file_bytes(package_of(a, content_of(automatic, body))), &read) == Status::Ok);
    check_document(read);
    CHECK(read.paragraph_count() == 2 && read.paragraph(0).size() == 65537 && str(read.paragraph(1).text()) == "deep" &&
          read.paragraph(1).runs()[0].style.size == TextStyle::kMaxSize && read.paragraph(1).style().left_indent == ParagraphStyle::kMaxIndent &&
          read.paragraph(1).style().line_spacing == ParagraphStyle::kMaxLineSpacing);
  }
  (void)read.reset();
  CHECK(a.live >= live);
}

// --- running out of memory ------------------------------------------------------------------------------------------------------------

template <class Work>
void starve(TestAllocator& a, const char* what, int64_t step, Work&& work) {
  bool finished = false, refused = false;
  for (int64_t n = 0; n < 2000000 && !finished; n += n < 400 ? 1 : step) {
    a.left = n;
    const Status status = work();
    a.left = -1;
    if (status != Status::Ok && status != Status::OutOfMemory) printf("  %s: status %d with %lld allocations\n", what, static_cast<int>(status), static_cast<long long>(n));
    CHECK(status == Status::Ok || status == Status::OutOfMemory);
    finished = status == Status::Ok;
    refused |= status == Status::OutOfMemory;
  }
  CHECK(finished && refused);
}

void test_out_of_memory(TestAllocator& a) {
  Document sample(a);
  build_sample(&sample);
  ByteBuffer file(a);
  CHECK(write_odt(sample, false, &file) == Status::Ok);
  const std::string package = str(file.view());
  String flat_text(a);
  CHECK(write_fodt(sample, &flat_text) == Status::Ok);
  const std::string flat = str(flat_text.view());
  const int64_t live = a.live;
  {
    ByteBuffer out(a);
    starve(a, "write_odt", 3, [&] {
      const Status status = write_odt(sample, false, &out);
      a.left = -1;
      CHECK(status == Status::Ok ? str(out.view()) == package : out.size() == 0);
      return status;
    });
    String text(a);
    starve(a, "write_fodt", 3, [&] {
      const Status status = write_fodt(sample, &text);
      a.left = -1;
      CHECK(status == Status::Ok ? str(text.view()) == flat : text.empty());
      return status;
    });
    Document read(a);
    starve(a, "read_odt", 3, [&] {
      const Status status = read_odt(file_bytes(package), &read);
      a.left = -1;
      CHECK(status == Status::Ok ? same_document(read, sample) : empty_document(read));
      return status;
    });
    starve(a, "read_fodt", 3, [&] {
      const Status status = read_fodt(file_bytes(flat), &read);
      a.left = -1;
      CHECK(status == Status::Ok ? same_document(read, sample) : empty_document(read));
      return status;
    });
  }
  CHECK(a.live == live);
}

}  // namespace

#ifndef ODT_TEST_NO_MAIN
int main() {
  TestAllocator a;
  test_round_trip(a);
  test_styles(a);
  test_lists(a);
  test_text(a);
  test_flat(a);
  test_abiword(a);
  test_damage(a);
  test_out_of_memory(a);
  if (g_failed == 0) printf("OdtTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
#endif
