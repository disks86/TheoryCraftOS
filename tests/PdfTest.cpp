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

// Host test of the PDF writer and the TrueType subsetter (src/Document/Pdf): the syntax of names, numbers and strings, a file's objects,
// cross-reference table and trailer, the same bytes for the same input, calls out of order, every allocation failing in turn; and
// subsets of the bundled fonts (every glyph kept has its outline and metrics, composite glyphs keep their components, the checksums
// add up), the facts of the fonts, and fonts cut short and with single bits wrong, which must never make the subsetter read outside
// them. Where fc-scan (FreeType) is installed, it reads the subsets too. Run with tests/run_host_tests.sh PdfTest (ASan and UBSan).

#include <stdio.h>
#include <stdlib.h>

#include <algorithm>
#include <string>
#include <vector>

#include "Document/Pdf/PdfWriter.hpp"
#include "Document/Pdf/TrueTypeSubset.hpp"
#include "Font/FontSet.hpp"

namespace pdf = document::pdf;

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

// --- Tokens -------------------------------------------------------------------------------------------------------------------------------

template <class F>
std::string tokens_of(F&& write) {
  TestAllocator a;
  ByteBuffer out(a);
  pdf::Tokens t(out);
  write(t);
  CHECK(t.ok());
  return str(out.view());
}

void test_tokens() {
  CHECK(tokens_of([](pdf::Tokens& t) { t.name("Type"); t.name("A B#(c)/é"); }) == "/Type /A#20B#23#28c#29#2F#C3#A9");
  CHECK(tokens_of([](pdf::Tokens& t) { t.integer(0); t.integer(-42); t.integer(INT64_MIN); t.integer(INT64_MAX); }) ==
        "0 -42 -9223372036854775808 9223372036854775807");
  CHECK(tokens_of([](pdf::Tokens& t) {
          t.real(1, 3);
          t.real(2, 3);
          t.real(-1, 3);
          t.real(612, 1);
          t.real(11906, 20);
          t.real(1, 20000);      // half of the last decimal: up
          t.real(-1, 20000);     // ... and away from zero
          t.real(-1, 30000);     // too small to show: no minus sign
          t.real(99999, 100000); // rounds up to a whole number
          t.real(5, 1000000000000ll);
          t.real(INT64_MIN, 1);
          t.real(INT64_MAX, INT64_MAX);
        }) == "0.3333 0.6667 -0.3333 612 595.3 0.0001 -0.0001 0 1 0 -9223372036854775808 1");
  // A denominator that is not positive is a mistake.
  {
    TestAllocator a;
    ByteBuffer out(a);
    pdf::Tokens t(out);
    t.real(1, 0);
    CHECK(t.status() == pdf::Status::InvalidData);
    t.integer(5);   // (nothing after a failure)
    CHECK(out.size() == 0);
  }
  CHECK(tokens_of([](pdf::Tokens& t) { t.literal_string(StringView("a(b)c\\d\n\x01\xFF").bytes()); }) == "(a\\(b\\)c\\\\d\\012\\001\\377)");
  CHECK(tokens_of([](pdf::Tokens& t) { t.hex_string(StringView("\x00\xAB\x10", 3).bytes()); }) == "<00AB10>");
  CHECK(tokens_of([](pdf::Tokens& t) { t.text_string("Plain title"); }) == "(Plain title)");
  // Not ASCII: UTF-16BE with a byte order mark, surrogate pairs for the astral planes, U+FFFD for bytes that are not UTF-8.
  CHECK(tokens_of([](pdf::Tokens& t) { t.text_string("\xC3\xA9\xF0\x9D\x84\x9E\xFFz"); }) == "<FEFF00E9D834DD1EFFFD007A>");
  CHECK(tokens_of([](pdf::Tokens& t) { t.text_string("\xE2\x82"); }) == "<FEFFFFFDFFFD>");
  CHECK(tokens_of([](pdf::Tokens& t) {
          t.begin_dictionary();
          t.name("MediaBox");
          t.begin_array();
          t.integer(0);
          t.integer(0);
          t.real(612, 1);
          t.real(792, 1);
          t.end_array();
          t.name("Kids");
          t.begin_array();
          t.end_array();
          t.name("Contents");
          t.reference(4);
          t.boolean(true);
          t.null();
          t.end_dictionary();
        }) == "<< /MediaBox [0 0 612 792] /Kids [] /Contents 4 0 R true null >>");
}

// --- Files --------------------------------------------------------------------------------------------------------------------------------

// A one-page file with a line of text in Helvetica.
pdf::Status write_simple(allocators::IAllocator& a, ByteBuffer* out, StringView title) {
  pdf::Writer w(a, out);
  const uint32_t tree = w.new_object(), page = w.new_object(), content = w.new_object(), resources = w.new_object(), font = w.new_object();
  ByteBuffer drawing(a);
  pdf::Tokens d(drawing);
  d.keyword("BT");
  d.name("F1");
  d.integer(24);
  d.keyword("Tf");
  d.integer(72);
  d.integer(700);
  d.keyword("Td");
  d.literal_string(StringView("Hello, PDF (1.7)").bytes());
  d.keyword("Tj");
  d.keyword("ET");
  if (!d.ok()) return d.status();
  w.stream_object(content, drawing.view(), true);
  w.begin_object(font);
  pdf::Tokens& t = w.tokens();
  t.begin_dictionary();
  t.name("Type");
  t.name("Font");
  t.name("Subtype");
  t.name("Type1");
  t.name("BaseFont");
  t.name("Helvetica");
  t.end_dictionary();
  w.end_object();
  w.begin_object(resources);
  t.begin_dictionary();
  t.name("Font");
  t.begin_dictionary();
  t.name("F1");
  t.reference(font);
  t.end_dictionary();
  t.end_dictionary();
  w.end_object();
  w.page(page, tree, pdf::Real{612, 1}, pdf::Real{792, 1}, resources, content);
  const uint32_t pages[1] = {page};
  w.page_tree(tree, ArrayView<const uint32_t>(pages, 1));
  const uint32_t root = w.catalog(tree);
  const uint32_t info = w.info(title, "PdfTest", "TheoryCraftOS");
  return w.finish(root, info);
}

void check_xref(const std::string& file, uint32_t objects) {
  const uint64_t start = file.rfind("startxref\n");
  CHECK(start != std::string::npos);
  if (start == std::string::npos) return;
  const uint64_t xref = strtoull(file.c_str() + start + 10, nullptr, 10);
  CHECK(file.compare(xref, 7, "xref\n0 ") == 0);
  CHECK(strtoull(file.c_str() + xref + 7, nullptr, 10) == objects + 1);
  const uint64_t entries = file.find('\n', xref + 5) + 1;
  CHECK(file.compare(entries, 20, "0000000000 65535 f\r\n") == 0);
  for (uint32_t n = 1; n <= objects; ++n) {
    const uint64_t entry = entries + uint64_t{n} * 20;
    const std::string head = std::to_string(n) + " 0 obj\n";
    CHECK(file.compare(strtoull(file.c_str() + entry, nullptr, 10), head.size(), head) == 0);
    CHECK(file.compare(entry + 10, 10, " 00000 n\r\n") == 0);
  }
  CHECK(file.compare(file.size() - 6, 6, "%%EOF\n") == 0);
}

void test_writer() {
  TestAllocator a;
  ByteBuffer out(a);
  CHECK(write_simple(a, &out, "Simple") == pdf::Status::Ok);
  const std::string file = str(out.view());
  CHECK(file.compare(0, 15, "%PDF-1.7\n%\xE2\xE3\xCF\xD3\n") == 0);
  check_xref(file, 7);
  CHECK(file.find("/Type /Page /Parent 1 0 R /MediaBox [0 0 612 792] /Resources 4 0 R /Contents 3 0 R") != std::string::npos);
  CHECK(file.find("/Type /Pages /Kids [2 0 R] /Count 1") != std::string::npos);
  CHECK(file.find("/Type /Catalog /Pages 1 0 R") != std::string::npos);
  CHECK(file.find("/Title (Simple) /Creator (PdfTest) /Producer (TheoryCraftOS)") != std::string::npos);
  CHECK(file.find("/Filter /FlateDecode /Length ") != std::string::npos);
  CHECK(file.find("trailer\n<< /Size 8 /Root 6 0 R /Info 7 0 R /ID [<") != std::string::npos);
  // The same input, the same bytes; another title, another /ID.
  ByteBuffer again(a);
  CHECK(write_simple(a, &again, "Simple") == pdf::Status::Ok && str(again.view()) == file);
  CHECK(write_simple(a, &again, "Other") == pdf::Status::Ok);
  const std::string other = str(again.view());
  CHECK(other.substr(other.find("/ID [<"), 40) != file.substr(file.find("/ID [<"), 40));

  // The stream's data inflates back to what was written, and /Length is its length.
  {
    const uint64_t at = file.find("3 0 obj\n");
    const uint64_t length_at = file.find("/Length ", at);
    const uint64_t length = strtoull(file.c_str() + length_at + 8, nullptr, 10);
    const uint64_t data = file.find("stream\n", at) + 7;
    CHECK(file.compare(data + length, 10, "\nendstream") == 0);
  }

  // Out of order: an object written twice, one never written, one open at the end.
  {
    pdf::Writer w(a, &out);
    const uint32_t one = w.new_object();
    w.begin_object(one);
    w.tokens().null();
    w.end_object();
    w.begin_object(one);
    CHECK(w.status() == pdf::Status::InvalidData && w.finish(one, 0) == pdf::Status::InvalidData);
  }
  {
    pdf::Writer w(a, &out);
    const uint32_t one = w.new_object();
    (void)w.new_object();
    w.begin_object(one);
    w.tokens().null();
    w.end_object();
    CHECK(w.finish(one, 0) == pdf::Status::InvalidData);
  }
  {
    pdf::Writer w(a, &out);
    const uint32_t one = w.new_object();
    w.begin_object(one);
    CHECK(w.finish(one, 0) == pdf::Status::InvalidData);
  }
  {
    pdf::Writer w(a, &out);
    w.end_object();
    CHECK(w.status() == pdf::Status::InvalidData);
  }
  {
    pdf::Writer w(a, &out);
    w.begin_object(3);   // (never numbered)
    CHECK(w.status() == pdf::Status::InvalidData);
  }

  // Every allocation failing in turn.
  TestAllocator failing;
  ByteBuffer limited(failing);
  bool done = false;
  for (int64_t n = 0; n < 10000 && !done; ++n) {
    failing.left = n;
    const pdf::Status status = write_simple(failing, &limited, "Simple");
    CHECK(status == pdf::Status::Ok || status == pdf::Status::OutOfMemory);
    done = status == pdf::Status::Ok;
    if (done) CHECK(str(limited.view()) == file);
  }
  CHECK(done);
}

// --- Fonts --------------------------------------------------------------------------------------------------------------------------------

struct Face {
  uint32_t id;
  ConstByteView sfnt;
  const font::TrueTypeFont* font;
  std::string family;
  bool italic, bold;
};

std::vector<Face> bundled_faces(font::FontSet& fonts) {
  std::vector<Face> out;
  for (uint32_t id = 0; id < fonts.face_count(); ++id) {
    font::FaceInfo info;
    if (!fonts.face_info(id, &info)) continue;
    const ConstByteView sfnt = fonts.sfnt_of(id);
    const font::TrueTypeFont* parsed = fonts.font_of(id);
    if (sfnt.empty() || !parsed) continue;
    out.push_back(Face{id, sfnt, parsed, std::string(info.family.data(), info.family.size()), info.style != font::FontStyle::Normal, info.weight >= 700});
  }
  return out;
}

uint32_t be32(ConstByteView data, uint64_t at) { return (uint32_t{data[at]} << 24) | (uint32_t{data[at + 1]} << 16) | (uint32_t{data[at + 2]} << 8) | data[at + 3]; }
uint32_t be16(ConstByteView data, uint64_t at) { return (uint32_t{data[at]} << 8) | data[at + 1]; }

uint32_t checksum(ConstByteView data) {
  uint32_t sum = 0;
  for (uint64_t at = 0; at < data.size(); at += 4) {
    uint32_t word = 0;
    for (uint64_t i = 0; i < 4; ++i) word = (word << 8) | (at + i < data.size() ? data[at + i] : 0);
    sum += word;
  }
  return sum;
}

bool same_outline(const font::Outline& a, const font::Outline& b) {
  if (a.points.count() != b.points.count() || a.contour_ends.count() != b.contour_ends.count()) return false;
  for (uint64_t i = 0; i < a.points.count(); ++i)
    if (a.points[i].x != b.points[i].x || a.points[i].y != b.points[i].y || a.points[i].on_curve != b.points[i].on_curve) return false;
  for (uint64_t i = 0; i < a.contour_ends.count(); ++i)
    if (a.contour_ends[i] != b.contour_ends[i]) return false;
  return true;
}

// The file is well made: tables in tag order, each checksum right, the whole adding up to 0xB1B0AFBA; the tables a PDF needs are there.
void check_sfnt(ConstByteView subset) {
  CHECK(subset.size() >= 12 && be32(subset, 0) == 0x00010000);
  if (subset.size() < 12) return;
  const uint32_t count = be16(subset, 4);
  uint32_t previous = 0;
  std::string tags;
  for (uint32_t i = 0; i < count; ++i) {
    const uint64_t record = 12 + uint64_t{i} * 16;
    const uint32_t tag = be32(subset, record), sum = be32(subset, record + 4), offset = be32(subset, record + 8), length = be32(subset, record + 12);
    CHECK(tag > previous && offset % 4 == 0 && uint64_t{offset} + length <= subset.size());
    previous = tag;
    tags += std::string(reinterpret_cast<const char*>(subset.data() + record), 4) + ",";
    if (uint64_t{offset} + length > subset.size()) continue;
    ConstByteView table = subset.subview(offset, length);
    if (tag == 0x68656164) {   // head: its checksum is taken with checkSumAdjustment as zero
      std::vector<uint8_t> copy(table.begin(), table.end());
      copy[8] = copy[9] = copy[10] = copy[11] = 0;
      CHECK(sum == checksum(ConstByteView(copy.data(), copy.size())));
      CHECK(be16(table, 50) == 1);
    } else {
      CHECK(sum == checksum(table));
    }
  }
  CHECK(checksum(subset) == 0xB1B0AFBA);
  for (const char* needed : {"cmap,", "glyf,", "head,", "hhea,", "hmtx,", "loca,", "maxp,", "OS/2,"}) CHECK(tags.find(needed) != std::string::npos);
  CHECK(tags.find("name") == std::string::npos);
}

void test_facts(const std::vector<Face>& faces) {
  CHECK(faces.size() >= 13);
  for (const Face& face : faces) {
    pdf::TrueTypeFacts facts;
    CHECK(pdf::read_truetype_facts(face.sfnt, &facts) == pdf::Status::Ok);
    CHECK(facts.units_per_em == face.font->units_per_em() && facts.glyph_count == face.font->glyph_count());
    CHECK(facts.ascent > 0 && facts.descent < 0 && facts.x_min < facts.x_max && facts.y_min < 0 && facts.y_max > facts.ascent / 2);
    CHECK(facts.may_embed() && facts.may_subset());
    CHECK(facts.weight == (face.bold ? 700 : 400));
    CHECK(facts.italic == face.italic && (facts.italic_angle != 0) == face.italic);
    CHECK(facts.fixed_pitch == (face.family == "TCOS Mono"));
    if (face.family == "TCOS Serif") CHECK(facts.serif);
    if (face.family == "TCOS Sans" || face.family == "TCOS Fallback") CHECK(!facts.serif);
    if (face.italic) CHECK(facts.italic_angle < -5 * 65536 && facts.italic_angle > -20 * 65536);
    CHECK((facts.cap_height > 0 || face.font->glyph_for_codepoint(0x48) == 0) && facts.cap_height < facts.ascent);      // (the symbols font has no capitals)
  }
  // The licence bits.
  pdf::TrueTypeFacts facts;
  facts.fs_type = 0x0002;
  CHECK(!facts.may_embed());
  facts.fs_type = 0x0004;
  CHECK(facts.may_embed() && facts.may_subset());
  facts.fs_type = 0x0008 | 0x0100;
  CHECK(facts.may_embed() && !facts.may_subset());
  facts.fs_type = 0x0200;
  CHECK(!facts.may_embed());
}

void test_subset(font::FontSet& fonts, const std::vector<Face>& faces) {
  TestAllocator a;
  for (const Face& face : faces) {
    // The glyphs of some text.
    std::vector<uint32_t> glyphs;
    for (const uint32_t c : {uint32_t{'H'}, uint32_t{'e'}, uint32_t{'l'}, uint32_t{'o'}, uint32_t{' '}, uint32_t{0xE9}, uint32_t{0x0250}, uint32_t{0x20AC}}) {
      const uint32_t g = face.font->glyph_for_codepoint(c);
      if (g != 0) glyphs.push_back(g);
    }
    for (uint32_t g = 1; glyphs.size() < 2; ++g) glyphs.push_back(g);      // (the symbols font has none of them)
    glyphs.push_back(glyphs[0]);   // (repeats do not matter)
    ByteBuffer subset(a);
    CHECK(pdf::subset_truetype(face.sfnt, ArrayView<const uint32_t>(glyphs.data(), glyphs.size()), a, &subset) == pdf::Status::Ok);
    check_sfnt(subset.view());
    font::TrueTypeFont parsed(a);
    CHECK(parsed.parse(subset.view()));
    uint32_t last = 0;
    for (const uint32_t g : glyphs) last = g > last ? g : last;
    CHECK(parsed.glyph_count() >= last + 1 && parsed.glyph_count() <= face.font->glyph_count());
    CHECK(parsed.units_per_em() == face.font->units_per_em());
    font::Outline want(a), got(a);
    for (uint32_t g = 0; g < parsed.glyph_count(); ++g) {
      const bool kept = g == 0 || std::find(glyphs.begin(), glyphs.end(), g) != glyphs.end();
      CHECK(parsed.load_outline(g, &got));
      if (kept) {
        CHECK(face.font->load_outline(g, &want) && same_outline(want, got));
        CHECK(parsed.advance_units(g) == face.font->advance_units(g));
      } else if (got.points.count() != 0) {
        // (only a component of a kept composite glyph keeps its outline)
        bool component = false;
        for (const uint32_t k : glyphs) {
          font::Outline whole(a);
          CHECK(face.font->load_outline(k, &whole));
          component |= whole.points.count() >= got.points.count() && k != g;
        }
        CHECK(component);
      }
    }
  }

  // Every glyph of the sans face alone: the outline comes back whole (so composites keep their components), and FreeType reads them.
  const Face& sans = faces[0];
  uint32_t composites = 0;
  font::Outline want(a), got(a);
  ByteBuffer subset(a);
  for (uint32_t g = 0; g < sans.font->glyph_count(); ++g) {
    const uint32_t one[1] = {g};
    CHECK(pdf::subset_truetype(sans.sfnt, ArrayView<const uint32_t>(one, 1), a, &subset) == pdf::Status::Ok);
    font::TrueTypeFont parsed(a);
    CHECK(parsed.parse(subset.view()) && parsed.glyph_count() >= g + 1);   // (more when a component's number is higher)
    CHECK(sans.font->load_outline(g, &want) && parsed.load_outline(g, &got) && same_outline(want, got));
    // A composite: some glyph other than .notdef and g has an outline in the subset.
    for (uint32_t other = 1; other < g; ++other) {
      if (parsed.load_outline(other, &got) && got.points.count() != 0) {
        ++composites;
        break;
      }
    }
  }
  printf("  %u glyphs of %s subset one at a time; %u of them composite\n", sans.font->glyph_count(), sans.family.c_str(), composites);
  CHECK(composites > 0);

  // A glyph that is not in the font.
  const uint32_t beyond[1] = {sans.font->glyph_count()};
  CHECK(pdf::subset_truetype(sans.sfnt, ArrayView<const uint32_t>(beyond, 1), a, &subset) == pdf::Status::InvalidData && subset.size() == 0);
  // Not a TrueType font.
  CHECK(pdf::subset_truetype(StringView("OTTO\0\0\0\0\0\0\0\0", 12).bytes(), ArrayView<const uint32_t>(), a, &subset) == pdf::Status::InvalidData);
  CHECK(pdf::subset_truetype(ConstByteView(), ArrayView<const uint32_t>(), a, &subset) == pdf::Status::InvalidData);

  // FreeType (through fc-scan) reads a subset as a font.
  if (system("command -v fc-scan >/dev/null 2>&1") == 0) {
    std::vector<uint32_t> glyphs;
    for (uint32_t c = 'A'; c <= 'z'; ++c) glyphs.push_back(sans.font->glyph_for_codepoint(c));
    CHECK(pdf::subset_truetype(sans.sfnt, ArrayView<const uint32_t>(glyphs.data(), glyphs.size()), a, &subset) == pdf::Status::Ok);
    const char* tmp = getenv("TMPDIR");
    const std::string path = std::string(tmp ? tmp : "/tmp") + "/pdftest-subset.ttf";
    FILE* f = fopen(path.c_str(), "wb");
    CHECK(f && fwrite(subset.view().data(), 1, subset.size(), f) == subset.size());
    if (f) fclose(f);
    FILE* pipe = popen(("fc-scan --format '%{fontformat} %{outline}' " + path + " 2>&1").c_str(), "r");
    char line[256] = {};
    CHECK(pipe && fgets(line, sizeof(line), pipe));
    if (pipe) pclose(pipe);
    CHECK(std::string(line) == "TrueType True");
    if (std::string(line) != "TrueType True") printf("  fc-scan: %s\n", line);
    remove(path.c_str());
  } else {
    printf("  (fc-scan is not installed: FreeType's reading of a subset is skipped)\n");
  }
  (void)fonts;
}

// Fonts cut short at every length and with single bits wrong: InvalidData or a subset, never a read outside the font.
void test_damage(const std::vector<Face>& faces) {
  TestAllocator a;
  const Face& face = faces.back();   // (the smallest bundled face is the fallback; any will do)
  const std::vector<uint8_t> original(face.sfnt.begin(), face.sfnt.end());
  std::vector<uint32_t> glyphs;
  for (uint32_t c = 'a'; c <= 'z'; ++c) glyphs.push_back(face.font->glyph_for_codepoint(c));
  for (const uint32_t c : {0xE9u, 0x0250u, 0x01FAu, 0x1EA0u}) glyphs.push_back(face.font->glyph_for_codepoint(c));
  const ArrayView<const uint32_t> wanted(glyphs.data(), glyphs.size());
  ByteBuffer subset(a);
  uint32_t ok = 0, refused = 0;
  auto attempt = [&](ConstByteView data) {
    const pdf::Status status = pdf::subset_truetype(data, wanted, a, &subset);
    pdf::TrueTypeFacts facts;
    (void)pdf::read_truetype_facts(data, &facts);
    if (status == pdf::Status::Ok) {
      ++ok;
      font::TrueTypeFont parsed(a);
      font::Outline outline(a);
      if (parsed.parse(subset.view()))
        for (uint32_t g = 0; g < parsed.glyph_count() && g < 64; ++g) (void)parsed.load_outline(g, &outline);
    } else {
      CHECK(status == pdf::Status::InvalidData && subset.size() == 0);
      ++refused;
    }
  };
  // Every length up to the end of the table directory, then a dense set of the rest.
  const uint64_t size = original.size();
  for (uint64_t length = 0; length < size; length += length < 512 ? 1 : 1 + length / 97) attempt(ConstByteView(original.data(), length));
  CHECK(ok == 0);   // (any cut takes some table's end with it)
  // Single bits: every bit of the header and directory, then bits spread over the tables.
  std::vector<uint8_t> flipped = original;
  for (uint64_t bit = 0; bit < size * 8; bit += bit < 512 * 8 ? 1 : 1 + bit / 211) {
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    attempt(ConstByteView(flipped.data(), flipped.size()));
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
  }
  printf("  damaged fonts: %u subset, %u refused\n", ok, refused);
}

void test_subset_failures(const std::vector<Face>& faces) {
  TestAllocator failing;
  const Face& face = faces[0];
  std::vector<uint32_t> glyphs;
  for (uint32_t c = 'A'; c <= 'z'; ++c) glyphs.push_back(face.font->glyph_for_codepoint(c));
  ByteBuffer subset(failing);
  bool done = false;
  for (int64_t n = 0; n < 10000 && !done; ++n) {
    failing.left = n;
    const pdf::Status status = pdf::subset_truetype(face.sfnt, ArrayView<const uint32_t>(glyphs.data(), glyphs.size()), failing, &subset);
    CHECK(status == pdf::Status::Ok || (status == pdf::Status::OutOfMemory && subset.size() == 0));
    done = status == pdf::Status::Ok;
  }
  failing.left = -1;
  CHECK(done);
}

}  // namespace

int main() {
  test_tokens();
  test_writer();
  TestAllocator a;
  font::FontSet fonts(a);
  CHECK(fonts.add_bundled_fonts());
  // (faces are loaded when first used: shaping a character of each family loads them)
  const std::vector<Face> faces = [&] {
    for (uint32_t id = 0; id < fonts.face_count(); ++id) (void)fonts.font_of(id);
    return bundled_faces(fonts);
  }();
  test_facts(faces);
  test_subset(fonts, faces);
  test_damage(faces);
  test_subset_failures(faces);
  if (g_failed) printf("PdfTest: %d FAILED\n", g_failed);
  else printf("PdfTest: all passed\n");
  return g_failed ? 1 : 0;
}
