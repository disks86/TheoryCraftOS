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

// Host test of the word processor's PDF export (src/WordProcessor/PdfExport): a document with every property the model holds, several
// pages, lists, non-ASCII text, a character only the fallback font has and one no font has, written as PDF; the file's structure (the
// cross-reference table, the pages, the fonts), the same bytes every time, the export without embedded fonts, and every allocation
// failing in turn. Where the reference readers are installed (poppler's pdfinfo, pdffonts, pdftotext and pdftoppm, and Ghostscript), the
// files are checked with them too: no errors or warnings, the page count and size, the embedded subset fonts with their Unicode maps,
// the text read back in order, and every line of every page standing where the word processor's own drawing (PagePainter at 96 dots to
// the inch) puts it, within two pixels. Run with tests/run_host_tests.sh PdfExportTest (ASan and UBSan).

#include <stdio.h>
#include <stdlib.h>

#include <string>
#include <vector>

#include "Font/FontSet.hpp"
#include "Graphics/Graphics2D/Software/SoftwareRenderer2D.hpp"
#include "WordProcessor/Document.hpp"
#include "WordProcessor/DocumentLayout.hpp"
#include "WordProcessor/FontMeasurer.hpp"
#include "WordProcessor/PagePainter.hpp"
#include "WordProcessor/PdfExport.hpp"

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

std::string str(ConstByteView v) { return std::string(reinterpret_cast<const char*>(v.data()), v.size()); }

// A character of the fallback face (in no other bundled face) and one of no face at all, as the font set resolves them.
const char kFallbackOnly[] = "\xC9\x90";       // U+0250 LATIN SMALL LETTER TURNED A
const char kNoFont[] = "\xE4\xB8\xAD";         // U+4E2D (CJK): the box

// The sample: every property of the model, lists at two levels, three pages and more.
void build_sample(Document& d) {
  TextStyle plain;
  ParagraphStyle body;
  CHECK(d.reset(plain, body) == Status::Ok);
  TextStyle title = plain;
  title.family = FontFamily::Serif;
  title.size = 48;
  title.flags = TextStyle::kBold;
  title.color = 0xFF1F3864;
  ParagraphStyle centered = body;
  centered.alignment = Alignment::Center;
  centered.space_after = 240;
  CHECK(d.append_text("Quarterly Report", title) == Status::Ok);
  d.set_last_paragraph_style(centered);

  CHECK(d.append_paragraph(plain, body) == Status::Ok);
  TextStyle s = plain;
  CHECK(d.append_text("Plain text, ", s) == Status::Ok);
  s.flags = TextStyle::kBold;
  CHECK(d.append_text("bold, ", s) == Status::Ok);
  s.flags = TextStyle::kItalic;
  CHECK(d.append_text("italic, ", s) == Status::Ok);
  s.flags = TextStyle::kUnderline;
  CHECK(d.append_text("underlined", s) == Status::Ok);
  s.flags = 0;
  CHECK(d.append_text(", ", s) == Status::Ok);
  s.flags = TextStyle::kStrike;
  CHECK(d.append_text("struck out", s) == Status::Ok);
  s.flags = TextStyle::kBold | TextStyle::kItalic | TextStyle::kUnderline;
  s.color = 0xFFC00000;
  CHECK(d.append_text(" and red bold italic underlined", s) == Status::Ok);
  s = plain;
  CHECK(d.append_text(".", s) == Status::Ok);

  ParagraphStyle justified = body;
  justified.alignment = Alignment::Justify;
  justified.left_indent = 720;
  justified.first_indent = 360;
  justified.line_spacing = 150;
  justified.space_after = 240;
  TextStyle serif = plain;
  serif.family = FontFamily::Serif;
  serif.size = 24;
  CHECK(d.append_paragraph(serif, justified) == Status::Ok);
  CHECK(d.append_text("Grüße aus Köln: the café served crème brûlée, naïve “quotes” and €12 prices. Greek αβγδ, Cyrillic Привет мир. "
                      "This paragraph is justified, indented by half an inch with a hanging first line a quarter inch in, set one and a half lines "
                      "apart, so that the blanks between its words stretch to fill every line but the last of it.",
                      serif) == Status::Ok);

  ParagraphStyle right = body;
  right.alignment = Alignment::Right;
  TextStyle mono = plain;
  mono.family = FontFamily::Mono;
  mono.size = 20;
  mono.color = 0xFF006100;
  CHECK(d.append_paragraph(mono, right) == Status::Ok);
  CHECK(d.append_text("Name\tValue\t42", mono) == Status::Ok);

  CHECK(d.append_paragraph(plain, body) == Status::Ok);
  CHECK(d.append_text("First line", plain) == Status::Ok);
  CHECK(d.append_text(kLineBreak, plain) == Status::Ok);
  std::string arrows = std::string("second line ") + kFallbackOnly + " and a box " + kNoFont + " end";
  CHECK(d.append_text(StringView(arrows.data(), arrows.size()), plain) == Status::Ok);

  ParagraphStyle bullet = body;
  bullet.list = ListKind::Bullet;
  ParagraphStyle bullet2 = bullet;
  bullet2.left_indent = ParagraphStyle::kIndentStep;
  CHECK(d.append_paragraph(plain, bullet) == Status::Ok);
  CHECK(d.append_text("Apples", plain) == Status::Ok);
  CHECK(d.append_paragraph(plain, bullet2) == Status::Ok);
  CHECK(d.append_text("Green apples", plain) == Status::Ok);
  CHECK(d.append_paragraph(plain, bullet) == Status::Ok);
  CHECK(d.append_text("Pears", plain) == Status::Ok);
  ParagraphStyle number = body;
  number.list = ListKind::Number;
  ParagraphStyle number2 = number;
  number2.left_indent = ParagraphStyle::kIndentStep;
  const char* steps[] = {"Open the file", "Read it", "Close it"};
  for (const char* step : steps) {
    CHECK(d.append_paragraph(plain, number) == Status::Ok);
    CHECK(d.append_text(step, plain) == Status::Ok);
  }
  CHECK(d.append_paragraph(plain, number2) == Status::Ok);
  CHECK(d.append_text("Nested step one", plain) == Status::Ok);
  CHECK(d.append_paragraph(plain, number2) == Status::Ok);
  CHECK(d.append_text("Nested step two", plain) == Status::Ok);

  // A page break, then enough text for more pages; small and large sizes, double spacing.
  ParagraphStyle broken = body;
  broken.page_break_before = true;
  TextStyle big = plain;
  big.size = 64;
  CHECK(d.append_paragraph(big, broken) == Status::Ok);
  CHECK(d.append_text("Second page", big) == Status::Ok);
  ParagraphStyle spaced = body;
  spaced.line_spacing = 200;
  TextStyle small = plain;
  small.size = 16;
  for (int i = 0; i < 70; ++i) {
    CHECK(d.append_paragraph(i % 2 ? small : plain, i % 3 ? body : spaced) == Status::Ok);
    std::string line = "Line " + std::to_string(i + 1) + " of the filler text that runs on to further pages of the sample document.";
    CHECK(d.append_text(StringView(line.data(), line.size()), i % 2 ? small : plain) == Status::Ok);
  }
}

// The text a reader should give back: every paragraph's text and list label, with no white space (readers lay text out their own way).
std::string expected_text(const Document& d, const DocumentLayout& layout) {
  std::string out;
  for (uint32_t p = 0; p < d.paragraph_count(); ++p) {
    const Paragraph& paragraph = d.paragraph(p);
    if (paragraph.style().list == ListKind::Bullet) out += "\xE2\x80\xA2";
    if (paragraph.style().list == ListKind::Number) out += std::to_string(layout.number_of(p)) + ".";
    const StringView text = paragraph.text();
    for (uint64_t i = 0; i < text.size(); ++i) {
      if (text.size() - i >= 3 && text.substr(i, 3).equals(kLineBreak)) {
        i += 2;
        continue;
      }
      const char c = text[i];
      if (c != ' ' && c != '\t') out += c;
    }
  }
  return out;
}

std::string without_space(const std::string& text) {
  std::string out;
  for (const char c : text)
    if (c != ' ' && c != '\n' && c != '\t' && c != '\f' && c != '\r') out += c;
  return out;
}

// --- Structure ----------------------------------------------------------------------------------------------------------------------------

uint64_t count_of(const std::string& haystack, const std::string& needle) {
  uint64_t count = 0;
  for (uint64_t at = haystack.find(needle); at != std::string::npos; at = haystack.find(needle, at + 1)) ++count;
  return count;
}

// The cross-reference table points at every object, and startxref at the table.
void check_structure(const std::string& file, uint32_t pages) {
  CHECK(file.compare(0, 9, "%PDF-1.7\n") == 0);
  CHECK(file.size() > 6 && file.compare(file.size() - 6, 6, "%%EOF\n") == 0);
  const uint64_t start = file.rfind("startxref\n");
  CHECK(start != std::string::npos);
  if (start == std::string::npos) return;
  const uint64_t xref = strtoull(file.c_str() + start + 10, nullptr, 10);
  CHECK(file.compare(xref, 5, "xref\n") == 0);
  const uint64_t count = strtoull(file.c_str() + xref + 7, nullptr, 10);
  const uint64_t entries = file.find('\n', xref + 5) + 1;
  CHECK(file.compare(entries, 20, "0000000000 65535 f\r\n") == 0);
  for (uint64_t n = 1; n < count; ++n) {
    const uint64_t entry = entries + n * 20;
    const uint64_t offset = strtoull(file.c_str() + entry, nullptr, 10);
    CHECK(file.compare(entry + 10, 10, " 00000 n\r\n") == 0);
    const std::string head = std::to_string(n) + " 0 obj\n";
    CHECK(file.compare(offset, head.size(), head) == 0);
  }
  CHECK(count_of(file, "/Type /Page /") == pages);
  CHECK(file.find("/Count " + std::to_string(pages) + " ") != std::string::npos);
  CHECK(file.find("/ID [<") != std::string::npos && file.find("/Root ") != std::string::npos && file.find("/Info ") != std::string::npos);
}

// --- The reference readers ----------------------------------------------------------------------------------------------------------------

std::string g_dir;   // where the files for the readers go

bool have(const char* tool) {
  const std::string command = std::string("command -v ") + tool + " >/dev/null 2>&1";
  return system(command.c_str()) == 0;
}

// Runs a command; its standard output and error together.
std::string run(const std::string& command, int* status = nullptr) {
  std::string out;
  FILE* pipe = popen((command + " 2>&1").c_str(), "r");
  if (!pipe) return out;
  char buffer[4096];
  size_t got;
  while ((got = fread(buffer, 1, sizeof(buffer), pipe)) != 0) out.append(buffer, got);
  const int code = pclose(pipe);
  if (status) *status = code;
  return out;
}

bool write_file(const std::string& path, const std::string& data) {
  FILE* f = fopen(path.c_str(), "wb");
  if (!f) return false;
  const bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
  return fclose(f) == 0 && ok;
}

std::string read_file(const std::string& path) {
  std::string out;
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return out;
  char buffer[65536];
  size_t got;
  while ((got = fread(buffer, 1, sizeof(buffer), f)) != 0) out.append(buffer, got);
  fclose(f);
  return out;
}

// A grey picture: 0 black .. 255 white.
struct Gray {
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> pixels;
  bool ink(uint32_t x, uint32_t y) const { return pixels[uint64_t{y} * width + x] < 160; }
};

bool read_pgm(const std::string& path, Gray* out) {
  const std::string data = read_file(path);
  unsigned width = 0, height = 0, maximum = 0;
  int consumed = 0;
  if (sscanf(data.c_str(), "P5 %u %u %u%n", &width, &height, &maximum, &consumed) != 3 || maximum != 255) return false;
  const uint64_t at = static_cast<uint64_t>(consumed) + 1;
  if (data.size() < at + uint64_t{width} * height) return false;
  out->width = width;
  out->height = height;
  out->pixels.assign(data.begin() + static_cast<long>(at), data.begin() + static_cast<long>(at + uint64_t{width} * height));
  return true;
}

// The page as the word processor draws it at 96 dots to the inch (zoom 100), in grey.
Gray render_page(const Document& d, FontMeasurer& measurer, DocumentLayout& layout, uint32_t page) {
  Gray out;
  out.width = static_cast<uint32_t>(layout.page_width());
  out.height = static_cast<uint32_t>(layout.page_height());
  std::vector<uint32_t> pixels(uint64_t{out.width} * out.height, 0xFFFFFFFF);
  graphics::Surface surface;
  surface.pixels = ArrayView<uint32_t>(pixels.data(), pixels.size());
  surface.width = surface.pitch = out.width;
  surface.height = out.height;
  {
    graphics::SoftwareRenderer2D renderer(surface);
    PagePainter painter(d.allocator(), measurer);
    painter.paint(renderer, d, layout, page, 0, 0, 0, layout.page_height(), PagePainter::Selection());
  }
  out.pixels.resize(pixels.size());
  for (uint64_t i = 0; i < pixels.size(); ++i) {
    const uint32_t p = pixels[i];
    out.pixels[i] = static_cast<uint8_t>((((p >> 16) & 0xFF) * 30 + ((p >> 8) & 0xFF) * 59 + (p & 0xFF) * 11) / 100);
  }
  return out;
}

// The ink of a band of rows: its first and last row and column (false when there is none).
bool ink_box(const Gray& g, int32_t top, int32_t bottom, int32_t box[4]) {
  box[0] = INT32_MAX;
  box[1] = INT32_MAX;
  box[2] = -1;
  box[3] = -1;
  for (int32_t y = top < 0 ? 0 : top; y < bottom && y < static_cast<int32_t>(g.height); ++y)
    for (uint32_t x = 0; x < g.width; ++x)
      if (g.ink(x, static_cast<uint32_t>(y))) {
        box[0] = static_cast<int32_t>(x) < box[0] ? static_cast<int32_t>(x) : box[0];
        box[1] = y < box[1] ? y : box[1];
        box[2] = static_cast<int32_t>(x) > box[2] ? static_cast<int32_t>(x) : box[2];
        box[3] = y > box[3] ? y : box[3];
      }
  return box[2] >= 0;
}

// Every line of every page stands where the word processor draws it: the box around each line's ink, in the PDF rasterized by poppler at
// 96 dots to the inch and in PagePainter's drawing, agrees within two pixels.
void compare_rendering(const Document& d, FontMeasurer& measurer, const std::string& pdf_path, const char* label) {
  TestAllocator a;
  DocumentLayout layout(a);
  layout.set_page(PageSetup());
  layout.set_zoom(100);
  CHECK(layout.update(d, measurer));
  const std::string prefix = g_dir + "/" + label + "-page";
  int status = 0;
  const std::string output = run("pdftoppm -r 96 -gray " + pdf_path + " " + prefix, &status);
  CHECK(status == 0 && output.empty());
  uint32_t worst = 0, lines = 0;
  for (uint32_t page = 0; page < layout.page_count(); ++page) {
    char name[64];
    snprintf(name, sizeof(name), "-%d.pgm", page + 1);
    Gray poppler;
    CHECK(read_pgm(prefix + name, &poppler));
    if (poppler.width == 0) {
      // (pdftoppm numbers pages with as many digits as the last page has)
      snprintf(name, sizeof(name), "-%02d.pgm", page + 1);
      CHECK(read_pgm(prefix + name, &poppler));
    }
    const Gray ours = render_page(d, measurer, layout, page);
    CHECK(poppler.width == ours.width && poppler.height == ours.height);
    if (poppler.width != ours.width || poppler.height != ours.height) continue;
    for (uint32_t index = layout.first_line_of_page(page); index < layout.first_line_of_page(page + 1); ++index) {
      const PlacedLine& placed = layout.placed(index);
      const int32_t top = layout.content_top() + placed.y, bottom = top + layout.line(placed).height;
      int32_t a_box[4], b_box[4];
      const bool a_ink = ink_box(poppler, top, bottom, a_box), b_ink = ink_box(ours, top, bottom, b_box);
      CHECK(a_ink == b_ink);
      if (!a_ink || !b_ink) continue;
      ++lines;
      for (int i = 0; i < 4; ++i) {
        const uint32_t off = static_cast<uint32_t>(a_box[i] > b_box[i] ? a_box[i] - b_box[i] : b_box[i] - a_box[i]);
        worst = off > worst ? off : worst;
        if (off > 2) {
          printf("  %s page %u line %u: poppler [%d %d %d %d], ours [%d %d %d %d]\n", label, page + 1, index, a_box[0], a_box[1], a_box[2], a_box[3], b_box[0], b_box[1],
                 b_box[2], b_box[3]);
          ++g_failed;
          break;
        }
      }
    }
  }
  printf("  %s: %u lines compared on %u pages, the farthest %u px apart\n", label, lines, layout.page_count(), worst);
}

void check_with_readers(const Document& d, FontMeasurer& measurer, const std::string& file, uint32_t pages, bool embedded, const char* label) {
  if (!have("pdfinfo") || !have("pdffonts") || !have("pdftotext") || !have("pdftoppm")) {
    printf("  (poppler is not installed: the reference checks of %s are skipped)\n", label);
    return;
  }
  const std::string path = g_dir + "/" + label + ".pdf";
  CHECK(write_file(path, file));
  int status = 0;
  // pdfinfo: the page count and size, and nothing on standard error.
  const std::string info = run("pdfinfo " + path, &status);
  CHECK(status == 0);
  CHECK(info.find("Pages:           " + std::to_string(pages) + "\n") != std::string::npos);
  CHECK(info.find("Page size:       612 x 792 pts (letter)") != std::string::npos);
  CHECK(info.find("Title:           Quarterly report") != std::string::npos);
  CHECK(info.find("Error") == std::string::npos && info.find("Warning") == std::string::npos && info.find("Syntax") == std::string::npos);
  if (info.find("Pages:") == std::string::npos) printf("%s\n", info.c_str());
  // pdffonts: subsets embedded with their Unicode maps.
  const std::string fonts = run("pdffonts " + path, &status);
  CHECK(status == 0 && fonts.find("Error") == std::string::npos && fonts.find("Syntax") == std::string::npos);
  uint32_t subsets = 0, type3 = 0;
  for (uint64_t at = fonts.find('\n', fonts.find("----")); at != std::string::npos && at + 1 < fonts.size(); at = fonts.find('\n', at + 1)) {
    const std::string line = fonts.substr(at + 1, fonts.find('\n', at + 1) - at - 1);
    if (line.empty()) continue;
    if (line.find("CID TrueType") != std::string::npos) {
      ++subsets;
      CHECK(line[6] == '+' && line.find("Identity-H") != std::string::npos && line.find(" yes yes yes ") != std::string::npos);
    } else if (line.find("Type 3") != std::string::npos) {
      ++type3;
      CHECK(line.find(" yes no  yes ") != std::string::npos);
    } else {
      printf("  unexpected font line: %s\n", line.c_str());
      ++g_failed;
    }
  }
  CHECK(embedded ? subsets >= 6 && type3 >= 1 : subsets == 0 && type3 >= 1);
  // pdftotext: the text, in order.
  const std::string text = run("pdftotext -layout -enc UTF-8 " + path + " -", &status);
  CHECK(status == 0);
  TestAllocator a;
  DocumentLayout layout(a);
  layout.set_zoom(kPdfZoom);
  CHECK(layout.update(d, measurer));
  const std::string want = expected_text(d, layout), got = without_space(text);
  CHECK(want == got);
  if (want != got) {
    uint64_t i = 0;
    while (i < want.size() && i < got.size() && want[i] == got[i]) ++i;
    printf("  text differs at %lu:\n  want ...%s\n  got  ...%s\n", static_cast<unsigned long>(i), want.substr(i > 20 ? i - 20 : 0, 80).c_str(),
           got.substr(i > 20 ? i - 20 : 0, 80).c_str());
  }
  // Ghostscript: no errors or warnings.
  if (have("gs")) {
    const std::string gs = run("gs -q -dNOPAUSE -dBATCH -dSAFER -sDEVICE=nullpage -dPDFSTOPONERROR " + path, &status);
    CHECK(status == 0 && gs.empty());
    if (!gs.empty()) printf("  gs: %s\n", gs.c_str());
  } else {
    printf("  (Ghostscript is not installed: skipped)\n");
  }
  if (have("qpdf")) {
    const std::string check = run("qpdf --check " + path, &status);
    CHECK(status == 0 && check.find("No syntax or stream encoding errors") != std::string::npos);
  }
  compare_rendering(d, measurer, path, label);
}

// --- The tests ----------------------------------------------------------------------------------------------------------------------------

void test_sample(font::FontSet& fonts) {
  TestAllocator a;
  FontMeasurer measurer(a, fonts);
  Document d(a);
  build_sample(d);

  // The fallback-only and no-font characters really go where the test means them to.
  {
    font::GlyphRun run(a);
    font::FontHandle handle = measurer.font(TextStyle(), 100);
    CHECK(fonts.shape(handle, kFallbackOnly, FontMeasurer::shape_options(), &run) && run.glyphs.count() == 1);
    font::FaceInfo info;
    CHECK(run.glyphs.count() == 1 && fonts.face_info(run.glyphs[0].face, &info) && StringView(info.family).equals("TCOS Fallback"));
    CHECK(fonts.shape(handle, kNoFont, FontMeasurer::shape_options(), &run) && run.glyphs.count() == 1 && run.glyphs[0].face == font::FontSet::kFaceTofu);
  }

  DocumentLayout layout(a);
  layout.set_zoom(kPdfZoom);
  CHECK(layout.update(d, measurer));
  const uint32_t pages = layout.page_count();
  CHECK(pages >= 3);

  ByteBuffer out(a);
  CHECK(export_pdf(d, measurer, PageSetup(), "Quarterly report", &out) == Status::Ok);
  const std::string file = str(out.view());
  check_structure(file, pages);
  CHECK(file.find("/FontFile2") != std::string::npos && file.find("/Identity-H") != std::string::npos && file.find("/CIDToGIDMap /Identity") != std::string::npos);
  CHECK(file.find("/Subtype /Type3") != std::string::npos);   // (the box of the character no font has)
  CHECK(file.find("/Title (Quarterly report)") != std::string::npos && file.find("/Producer (TheoryCraftOS)") != std::string::npos &&
        file.find("/Creator (Word Processor)") != std::string::npos);

  // The same document gives the same bytes, with another font set too.
  ByteBuffer again(a);
  CHECK(export_pdf(d, measurer, PageSetup(), "Quarterly report", &again) == Status::Ok && str(again.view()) == file);
  {
    font::FontSet other(a);
    FontMeasurer other_measurer(a, other);
    CHECK(export_pdf(d, other_measurer, PageSetup(), "Quarterly report", &again) == Status::Ok && str(again.view()) == file);
  }
  // A title that is not ASCII is UTF-16 with a byte order mark.
  CHECK(export_pdf(d, measurer, PageSetup(), "Bericht \xC3\xBC", &again) == Status::Ok);
  CHECK(str(again.view()).find("/Title <FEFF0042006500720069006300680074002000FC>") != std::string::npos);

  printf("  sample: %u pages, %lu bytes\n", pages, static_cast<unsigned long>(file.size()));
  if (!g_dir.empty()) check_with_readers(d, measurer, file, pages, true, "sample");

  // Without embedded fonts: every glyph a Type 3 outline, the text still there.
  ByteBuffer outlines(a);
  PdfExportOptions options;
  options.embed_fonts = false;
  CHECK(export_pdf(d, measurer, PageSetup(), "Quarterly report", &outlines, options) == Status::Ok);
  const std::string outline_file = str(outlines.view());
  check_structure(outline_file, pages);
  CHECK(outline_file.find("/FontFile2") == std::string::npos && outline_file.find("/Subtype /Type3") != std::string::npos);
  if (!g_dir.empty()) check_with_readers(d, measurer, outline_file, pages, false, "outlines");
}

void test_small(font::FontSet& fonts) {
  TestAllocator a;
  FontMeasurer measurer(a, fonts);
  // An empty document is one empty page.
  Document empty(a);
  ByteBuffer out(a);
  CHECK(export_pdf(empty, measurer, PageSetup(), "", &out) == Status::Ok);
  check_structure(str(out.view()), 1);
  CHECK(str(out.view()).find("/Title") == std::string::npos);

  // Another sheet: A4 with narrow margins.
  Document d(a);
  CHECK(d.reset() == Status::Ok);
  CHECK(d.append_text("A4 page", TextStyle()) == Status::Ok);
  PageSetup a4;
  a4.width = 11906;
  a4.height = 16838;
  a4.margin_left = a4.margin_right = 720;
  CHECK(export_pdf(d, measurer, a4, "A4", &out) == Status::Ok);
  CHECK(str(out.view()).find("/MediaBox [0 0 595.3 841.9]") != std::string::npos);

  // Every allocation failing in turn: OutOfMemory and nothing written, never a crash or a leak.
  TestAllocator failing;
  ByteBuffer limited(failing);
  bool succeeded = false;
  for (int64_t n = 0; n < 100000 && !succeeded; ++n) {
    failing.left = n;
    const Status status = export_pdf(d, measurer, PageSetup(), "A4", &limited);
    CHECK(status == Status::Ok || (status == Status::OutOfMemory && limited.size() == 0));
    succeeded = status == Status::Ok;
    if (succeeded) printf("  every allocation failing in turn: %ld allocations\n", static_cast<long>(n));
  }
  CHECK(succeeded);
  failing.left = -1;
}

// The sample with sparse allocation failures (all of them would take too long): the same answer.
void test_sample_failures(font::FontSet& fonts) {
  TestAllocator a;
  FontMeasurer measurer(a, fonts);
  Document d(a);
  build_sample(d);
  TestAllocator failing;
  ByteBuffer out(failing);
  int64_t total = 0;
  for (int64_t n = 0;; n += 1 + n / 8) {
    failing.left = n;
    const Status status = export_pdf(d, measurer, PageSetup(), "Quarterly report", &out);
    CHECK(status == Status::Ok || (status == Status::OutOfMemory && out.size() == 0));
    if (status == Status::Ok) {
      total = n;
      break;
    }
  }
  failing.left = -1;
  printf("  the sample with allocations failing: succeeded from %ld\n", static_cast<long>(total));
}

}  // namespace

int main(int argc, char** argv) {
  // The files for the reference readers go to $PDF_TEST_DIR (and stay there), else to a folder of $TMPDIR (or /tmp) removed at the end.
  bool keep = false;
  if (const char* dir = getenv("PDF_TEST_DIR")) {
    g_dir = dir;
    keep = true;
  } else {
    const char* tmp = getenv("TMPDIR");
    g_dir = std::string(tmp ? tmp : "/tmp") + "/pdf-export-test";
  }
  if (system(("mkdir -p " + g_dir).c_str()) != 0) g_dir.clear();
  (void)argc;
  (void)argv;
  TestAllocator a;
  font::FontSet fonts(a);
  CHECK(fonts.add_bundled_fonts());
  test_small(fonts);
  test_sample(fonts);
  test_sample_failures(fonts);
  if (!g_dir.empty() && !keep) (void)system(("rm -rf " + g_dir).c_str());
  if (g_failed) printf("PdfExportTest: %d FAILED\n", g_failed);
  else printf("PdfExportTest: all passed\n");
  return g_failed ? 1 : 0;
}
