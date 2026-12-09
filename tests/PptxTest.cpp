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

// Host test of the Presenter's file format (src/Presentation/Pptx.cpp) and what it stands on: the XML reader (src/Presentation/Xml.cpp)
// and the zip writer (media::ZipWriter). A presentation that uses everything the model holds is written, read back and compared field by
// field; a package in the style PowerPoint writes (placeholders that inherit their places, fonts, bullets and colours from the layout, the
// master and the theme; a group, a table, a transition in alternate content, notes) is read and its resolved values checked; and files that
// are cut short, have a bit wrong, or meet an allocator that fails are read without a crash, a hang or a leak. Run with
// tests/run_host_tests.sh PptxTest (ASan and UBSan).

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <string>
#include <utility>
#include <vector>

#include "Media/ImageCodecs.hpp"
#include "Media/Zip.hpp"
#include "Presentation/Deck.hpp"
#include "Presentation/Pptx.hpp"
#include "Presentation/Xml.hpp"

using namespace presentation;
using wordprocessor::Alignment;
using wordprocessor::FontFamily;
using wordprocessor::ListKind;
using wordprocessor::ParagraphStyle;
using wordprocessor::TextStyle;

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
ConstByteView bytes_of(const std::string& s) { return ConstByteView(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }
std::string str(ConstByteView v) { return std::string(reinterpret_cast<const char*>(v.data()), v.size()); }

bool have(const char* tool) { return access(tool, X_OK) == 0; }

// --- the XML reader -------------------------------------------------------------------------------------------------------------------

// The events of a document as one line: "<a x=1>" for a start tag with its attributes, "</a>", and text in brackets.
std::string events_of(TestAllocator& a, const std::string& document, uint32_t limit = 100000) {
  xml::Reader reader(sv(document));
  std::string out;
  uint32_t count = 0;
  uint32_t open = 0;
  for (;;) {
    const xml::Event event = reader.next();
    CHECK(++count <= document.size() * 2 + 4);   // (every event takes input: the reader cannot go on for ever)
    if (event == xml::Event::Eof || count > limit) break;
    if (event == xml::Event::Start) {
      CHECK(reader.depth() == ++open);
      out += "<" + str(reader.name());
      uint64_t cursor = 0;
      StringView name, value;
      while (reader.next_attribute(&cursor, &name, &value)) {
        String decoded(a);
        CHECK(xml::append_decoded(&decoded, value));
        out += " " + str(name) + "=" + str(decoded.view());
      }
      out += reader.self_closing() ? "/>" : ">";
    } else if (event == xml::Event::End) {
      CHECK(open != 0 && reader.depth() == open);
      --open;
      out += "</" + str(reader.name()) + ">";
    } else {
      String text(a);
      CHECK(reader.append_text(&text));
      out += "[" + str(text.view()) + "]";
    }
  }
  CHECK(reader.next() == xml::Event::Eof);
  return out;
}

void test_xml(TestAllocator& a) {
  // Tags, attributes in both kinds of quotes, empty tags, text, references, CDATA, and what is passed over.
  const std::string sample =
      "\xEF\xBB\xBF<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE doc [ <!ENTITY x \"<y>\"> ]>\n<!-- a <comment> -->"
      "<p:doc xmlns:p=\"urn:p\" a='1' b = \"two &amp; &lt;three&gt;\" c=\"it's\" d='say \"hi\"'><p:empty r:id=\"rId7\" id='9'/>"
      "text &amp; &lt;more&gt; &quot;q&quot; &apos;a&apos; &#65;&#x42;&#x20AC;&#128512; &unknown; & alone"
      "<![CDATA[raw <b> &amp; ]]><?pi data?><inner>in<deep/>side</inner><!-- end --></p:doc>\n";
  CHECK(events_of(a, sample) ==
        "[\n][\n]<p:doc xmlns:p=urn:p a=1 b=two & <three> c=it's d=say \"hi\"><p:empty r:id=rId7 id=9/></p:empty>"
        "[text & <more> \"q\" 'a' AB\xE2\x82\xAC\xF0\x9F\x98\x80 &unknown; & alone][raw <b> &amp; ]<inner>[in]<deep/></deep>[side]</inner></p:doc>[\n]");
  {
    xml::Reader reader(sv(sample));
    while (reader.next() != xml::Event::Start) {}
    StringView value;
    int64_t number = 0;
    CHECK(reader.is("doc") && reader.name().equals("p:doc") && reader.local().equals("doc") && reader.depth() == 1 && !reader.self_closing());
    CHECK(reader.attribute("a", &value) && value.equals("1") && reader.attribute_int("a", &number) && number == 1);
    CHECK(reader.attribute("b", &value) && value.equals("two &amp; &lt;three&gt;"));
    CHECK(!reader.attribute("p", &value) && !reader.attribute_local("p", &value) && !reader.attribute("zz", &value) && !reader.attribute_int("b", &number));
    CHECK(reader.attribute("xmlns:p", &value) && value.equals("urn:p"));
    CHECK(reader.next() == xml::Event::Start && reader.self_closing() && reader.depth() == 2);
    CHECK(reader.attribute("r:id", &value) && value.equals("rId7") && reader.attribute("id", &value) && value.equals("9"));
    CHECK(reader.attribute_local("id", &value) && value.equals("9"));   // (the one without a prefix first)
    CHECK(reader.next() == xml::Event::End && reader.is("empty") && reader.depth() == 2 && !reader.attribute("id", &value));
    CHECK(reader.next() == xml::Event::Text && !reader.cdata() && reader.depth() == 1);
    CHECK(reader.next() == xml::Event::Text && reader.cdata() && reader.raw_text().equals("raw <b> &amp; "));
    CHECK(reader.next() == xml::Event::Start && reader.is("inner"));
    reader.skip_element();
    CHECK(reader.event() == xml::Event::End && reader.is("inner") && reader.depth() == 2);
    CHECK(reader.next() == xml::Event::End && reader.is("doc") && reader.depth() == 1);
    CHECK(reader.next() == xml::Event::Text && reader.next() == xml::Event::Eof && reader.next() == xml::Event::Eof && !reader.too_deep());
  }
  {   // only an attribute with a prefix
    xml::Reader reader(StringView("<x r:embed=\"rId2\" n=\"-12\" big=\"99999999999999999999999\" bad=\"1x\"/>"));
    StringView value;
    int64_t number = 0;
    CHECK(reader.next() == xml::Event::Start && reader.attribute_local("embed", &value) && value.equals("rId2") && !reader.attribute("embed", &value));
    CHECK(reader.attribute_int("n", &number) && number == -12 && reader.attribute_int("big", &number) && number == (int64_t{1} << 62) && !reader.attribute_int("bad", &number));
  }
  {   // walking the children of an element, whatever a visit leaves unread
    xml::Reader reader(StringView("<r><a><x/><y>t</y></a>text<b/><c><d><e/></d></c><f>tail</f></r><after/>"));
    CHECK(reader.next() == xml::Event::Start);
    const uint32_t depth = reader.depth();
    std::string seen;
    while (reader.next_child(depth)) {
      seen += str(reader.name());
      if (reader.is("a")) {
        const uint32_t inner = reader.depth();
        while (reader.next_child(inner)) seen += "(" + str(reader.name()) + ")";
      } else if (reader.is("c")) {
        CHECK(reader.next() == xml::Event::Start && reader.next() == xml::Event::Start && reader.is("e"));   // (left deep inside)
      } else if (reader.is("f")) {
        String text(a);
        CHECK(reader.read_text(&text) && text.view().equals("tail"));
      }
    }
    CHECK(seen == "a(x)(y)bcf" && reader.event() == xml::Event::End && reader.is("r"));
    CHECK(!reader.next_child(depth));
    CHECK(reader.next() == xml::Event::Start && reader.is("after"));
    String text(a);
    xml::Reader nested(StringView("<t>a<b>b<![CDATA[<c>]]></b>&amp;d</t>"));
    CHECK(nested.next() == xml::Event::Start && nested.read_text(&text) && text.view().equals("ab<c>&d") && nested.event() == xml::Event::End);
  }
  // The depth limit: the document ends there.
  {
    std::string deep;
    for (uint32_t i = 0; i < xml::Reader::kMaxDepth + 50; ++i) deep += "<d>";
    xml::Reader reader(sv(deep));
    uint32_t starts = 0;
    while (reader.next() == xml::Event::Start) ++starts;
    CHECK(starts == xml::Reader::kMaxDepth && reader.event() == xml::Event::Eof && reader.too_deep());
    std::string wide;
    for (uint32_t i = 0; i < 1000; ++i) wide += "<w><x/></w>";
    xml::Reader other(sv(wide));
    uint32_t events = 0;
    while (other.next() != xml::Event::Eof) ++events;
    CHECK(events == 4000 && !other.too_deep());
  }
  // Damaged documents: odd pieces end the document or are passed over.
  CHECK(events_of(a, "") == "" && events_of(a, "<") == "" && events_of(a, "<a") == "" && events_of(a, "<a b=\"c") == "" && events_of(a, "<a></a") == "<a>");
  CHECK(events_of(a, "</a><b></b></c>x") == "<b></b>[x]");
  CHECK(events_of(a, "<><a =1 b c='2' d=3 e=></a>") == "<a c=2 d=3></a>");
  CHECK(events_of(a, "<a><!-- no end") == "<a>" && events_of(a, "<a><![CDATA[no end") == "<a>[no end]" && events_of(a, "<a><?pi") == "<a>" && events_of(a, "<!DOCTYPE x [") == "");
  CHECK(events_of(a, "<a b='>'>&#0;&#xD800;&#x110000;&#999999999;&#;&#x;&amp</a>") == "<a b=>>[\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD&#;&#x;&amp]</a>");
  // Every prefix, and every bit wrong in turn.
  for (size_t length = 0; length <= sample.size(); ++length) (void)events_of(a, sample.substr(0, length));
  for (size_t index = 0; index < sample.size(); ++index) {
    for (int bit = 0; bit < 8; ++bit) {
      std::string flipped = sample;
      flipped[index] = static_cast<char>(flipped[index] ^ (1 << bit));
      (void)events_of(a, flipped);
      xml::Reader reader(sv(flipped));
      if (reader.next() != xml::Event::Eof) {
        const uint32_t depth = reader.depth();
        uint32_t children = 0;
        while (reader.next_child(depth)) CHECK(++children < flipped.size());
        String text(a);
        xml::Reader again(sv(flipped));
        (void)again.next();
        CHECK(again.read_text(&text));
      }
    }
  }
  // The escaper, and back.
  String out(a);
  CHECK(xml::append_escaped(&out, "a<b>&\"c'\t\n\r\x01\x1F z") && out.view().equals("a&lt;b&gt;&amp;\"c'\t\n&#13; z"));
  out.clear();
  CHECK(xml::append_escaped(&out, "a<b>&\"c'\t\n\r\x01 z", true) && out.view().equals("a&lt;b&gt;&amp;&quot;c'&#9;&#10;&#13; z"));
  String back(a);
  CHECK(xml::append_decoded(&back, out.view()) && back.view().equals("a<b>&\"c'\t\n\r z"));
  CHECK(xml::local_name("a:b").equals("b") && xml::local_name("b").equals("b") && xml::local_name("").empty());
}

// --- the zip writer -------------------------------------------------------------------------------------------------------------------

std::string temp_dir() {
  const char* base = getenv("TMPDIR");
  std::string pattern = std::string(base && *base ? base : "/tmp") + "/tcos-pptx-XXXXXX";
  return mkdtemp(pattern.data()) ? pattern : std::string();
}

bool write_file(const std::string& path, ConstByteView bytes) {
  FILE* file = fopen(path.c_str(), "wb");
  if (!file) return false;
  const bool ok = fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
  return fclose(file) == 0 && ok;
}

using Members = std::vector<std::pair<std::string, std::string>>;

std::string zip_of(TestAllocator& a, const Members& members, uint32_t level = 6) {
  ByteBuffer out(a);
  media::ZipWriter zip(a, &out, level);
  for (const auto& member : members) CHECK(zip.add(sv(member.first), bytes_of(member.second)));
  CHECK(zip.finish());
  return str(out.view());
}

void test_zip_writer(TestAllocator& a) {
  std::string repeating, noise;
  for (int i = 0; i < 3000; ++i) repeating += "the same words again and again; ";
  uint32_t seed = 99;
  for (int i = 0; i < 5000; ++i) {
    seed = seed * 1664525u + 1013904223u;
    noise += static_cast<char>(seed >> 24);
  }
  const Members members = {{"mimetype", "application/test"}, {"folder/repeating.txt", repeating}, {"folder/noise.bin", noise}, {"empty", ""},
                           {"d\xC3\xA9j\xC3\xA0 vu.txt", "accents"}, {"[Content_Types].xml", "<Types/>"}};
  ByteBuffer file(a);
  CHECK(file.append(bytes_of("what was here before goes")));
  {
    media::ZipWriter zip(a, &file);
    CHECK(file.size() == 0 && zip.entry_count() == 0);
    // Names a member may not have: nothing is added.
    std::string long_name(70000, 'n');
    CHECK(!zip.add("", bytes_of("x")) && !zip.add("/rooted", bytes_of("x")) && !zip.add(sv(long_name), bytes_of("x")) && !zip.add("back\\slash", bytes_of("x")) &&
          !zip.add(StringView("nul\0x", 5), bytes_of("x")));
    CHECK(file.size() == 0 && zip.entry_count() == 0);
    for (const auto& member : members) CHECK(zip.add(sv(member.first), bytes_of(member.second)));
    CHECK(zip.entry_count() == members.size() && zip.finish());
    const uint64_t size = file.size();
    CHECK(!zip.add("late", bytes_of("x")) && !zip.finish() && file.size() == size);   // (the archive is complete)
  }
  {
    media::MemoryZipSource source(file.view());
    media::ZipReader reader(a, source);
    CHECK(reader.open() && reader.entries().size() == members.size());
    for (size_t i = 0; i < members.size() && i < reader.entries().size(); ++i) {
      const media::ZipEntry& entry = reader.entries()[i];
      CHECK(str(entry.name.view()) == members[i].first && entry.size == members[i].second.size() && !entry.encrypted);
      ByteBuffer data(a);
      CHECK(reader.extract(entry, 1 << 20, &data) && str(data.view()) == members[i].second);
    }
    const media::ZipEntry* packed = reader.find("folder/repeating.txt");
    const media::ZipEntry* stored = reader.find("folder/noise.bin");
    CHECK(packed && packed->method == 8 && packed->compressed_size < packed->size / 10);
    CHECK(stored && stored->method == 0 && stored->compressed_size == stored->size);   // (deflating it would not make it smaller)
  }
  CHECK(zip_of(a, members) == str(file.view()));   // (the same input gives the same bytes)
  {   // level 0 stores everything
    const std::string plain = zip_of(a, members, 0);
    media::MemoryZipSource source(bytes_of(plain));
    media::ZipReader reader(a, source);
    CHECK(reader.open() && reader.find("folder/repeating.txt") && reader.find("folder/repeating.txt")->method == 0);
    ByteBuffer data(a);
    CHECK(reader.extract(*reader.find("folder/repeating.txt"), 1 << 20, &data) && str(data.view()) == repeating);
  }
  {   // an archive without members
    const std::string none = zip_of(a, {});
    media::MemoryZipSource source(bytes_of(none));
    media::ZipReader reader(a, source);
    CHECK(none.size() == 22 && reader.open() && reader.entries().empty());
  }
  // Every allocation failing in turn: a member is added whole or not at all, and the archive stays readable.
  bool finished = false;
  for (int64_t n = 0; n < 2000 && !finished; ++n) {
    ByteBuffer out(a);
    media::ZipWriter zip(a, &out);
    CHECK(zip.add("first", bytes_of("first member")));
    const uint64_t before = out.size();
    a.left = n;
    const bool added = zip.add("second/repeating", bytes_of(repeating));
    a.left = -1;
    CHECK(added || out.size() == before);
    CHECK(zip.entry_count() == (added ? 2u : 1u));
    a.left = added ? n : -1;
    const bool done = zip.finish();
    a.left = -1;
    if (!done) CHECK(zip.finish());
    media::MemoryZipSource source(out.view());
    media::ZipReader reader(a, source);
    CHECK(reader.open() && reader.entries().size() == (added ? 2u : 1u));
    finished = added && done;
  }
  CHECK(finished);
  // What the system's own unzip says of it.
  if (have("/usr/bin/unzip")) {
    const std::string dir = temp_dir();
    if (!dir.empty() && write_file(dir + "/test.zip", file.view())) {
      CHECK(system(("/usr/bin/unzip -tqq '" + dir + "/test.zip' >/dev/null 2>&1").c_str()) == 0);
      CHECK(system(("rm -rf '" + dir + "'").c_str()) == 0);
    }
  }
}

// --- comparing presentations ----------------------------------------------------------------------------------------------------------

std::string text_of(const wordprocessor::Document& document) {
  String out(document.allocator());
  CHECK(document.text(&out));
  return str(out.view());
}

// A presentation as text: every field of every slide, shape, paragraph and run (but the names shapes and texts are known by, which are
// not the file's). Two presentations are the same if their texts are.
std::string describe(const Deck& deck) {
  std::string out = "deck " + std::to_string(deck.width()) + "x" + std::to_string(deck.height()) + "\n";
  char line[256];
  for (uint32_t s = 0; s < deck.slide_count(); ++s) {
    const Slide& slide = deck.slide(s);
    snprintf(line, sizeof(line), "slide %u bg=%08X transition=%d notes=[", s, slide.background, static_cast<int>(slide.transition));
    out += line + str(slide.notes.view()) + "]\n";
    for (uint32_t i = 0; i < slide.shape_count(); ++i) {
      const Shape& shape = slide.shape(i);
      snprintf(line, sizeof(line), " shape kind=%d ph=%d box=%d,%d,%u,%u fill=%08X line=%08X w=%u anchor=%d flip=%d%d", static_cast<int>(shape.kind),
               static_cast<int>(shape.placeholder), shape.box.x, shape.box.y, shape.box.width, shape.box.height, shape.fill, shape.line, shape.line_width,
               static_cast<int>(shape.anchor), shape.flip_h, shape.flip_v);
      out += line;
      if (shape.picture) {
        snprintf(line, sizeof(line), " picture=%ux%u format=%d file=%llu crc=%08X pixel0=%08X", shape.picture->image.width(), shape.picture->image.height(),
                 static_cast<int>(shape.picture->format), static_cast<unsigned long long>(shape.picture->file.size()), media::crc32(shape.picture->file.view()),
                 shape.picture->image.frame(0)[0]);
        out += line;
      }
      out += "\n";
      CHECK(!shape.text.modified() && shape.text.paragraph_count() >= 1);
      if (!shape.has_text_body()) continue;
      for (uint32_t p = 0; p < shape.text.paragraph_count(); ++p) {
        const wordprocessor::Paragraph& paragraph = shape.text.paragraph(p);
        const ParagraphStyle& style = paragraph.style();
        snprintf(line, sizeof(line), "  para left=%u first=%d spacing=%u after=%u align=%d list=%d [", style.left_indent, style.first_indent, style.line_spacing,
                 style.space_after, static_cast<int>(style.alignment), static_cast<int>(style.list));
        out += line + str(paragraph.text()) + "]";
        uint32_t start = 0;
        for (const wordprocessor::Run& run : paragraph.runs()) {
          snprintf(line, sizeof(line), " %u-%u:%08X/%u/%d/%X", start, run.end, run.style.color, run.style.size, static_cast<int>(run.style.family), run.style.flags);
          out += line;
          start = run.end;
        }
        out += "\n";
      }
    }
  }
  return out;
}

// Where the first difference of two descriptions is, for a failure's report.
void report_difference(const std::string& a, const std::string& b) {
  size_t at = 0;
  while (at < a.size() && at < b.size() && a[at] == b[at]) ++at;
  const size_t line = a.rfind('\n', at ? at - 1 : 0) == std::string::npos ? 0 : a.rfind('\n', at ? at - 1 : 0) + 1;
  printf("  wrote: %s\n  read:  %s\n", a.substr(line, a.find('\n', at) - line).c_str(), b.substr(line < b.size() ? line : b.size(), b.find('\n', at) - line).c_str());
}

TextStyle styled(uint16_t size, uint8_t flags = 0, uint32_t color = 0xFF000000, FontFamily family = FontFamily::Sans) {
  TextStyle style;
  style.size = size;
  style.flags = flags;
  style.color = color;
  style.family = family;
  return style;
}

ParagraphStyle para(Alignment alignment = Alignment::Left, ListKind list = ListKind::None, uint16_t left = 0, int16_t first = 0, uint16_t spacing = 100, uint16_t after = 0) {
  ParagraphStyle style;
  style.alignment = alignment;
  style.list = list;
  style.left_indent = left;
  style.first_indent = first;
  style.line_spacing = spacing;
  style.space_after = after;
  return style;
}

// The paragraphs of a shape's text: each a paragraph style and runs of text in a style. An empty list of runs with a style is an empty
// paragraph in that style.
struct RunSpec {
  std::string text;
  TextStyle style;
};
struct ParagraphSpec {
  ParagraphStyle style;
  std::vector<RunSpec> runs;
};
void set_text(Shape* shape, const std::vector<ParagraphSpec>& paragraphs) {
  wordprocessor::Document& text = shape->text;
  for (size_t p = 0; p < paragraphs.size(); ++p) {
    const ParagraphSpec& spec = paragraphs[p];
    const TextStyle first = spec.runs.empty() ? TextStyle() : spec.runs[0].style;
    if (p == 0) CHECK(text.reset(first, spec.style) == Status::Ok);
    else CHECK(text.append_paragraph(first, spec.style) == Status::Ok);
    for (const RunSpec& run : spec.runs) CHECK(text.append_text(sv(run.text), run.style) == Status::Ok);
  }
  text.mark_saved();
}

SharedPointer<const Picture> make_picture(TestAllocator& a, uint32_t width, uint32_t height, media::ImageFormat format, std::string* file) {
  media::Image image(a);
  CHECK(image.create(width, height));
  for (uint32_t y = 0; y < height; ++y)
    for (uint32_t x = 0; x < width; ++x) image.frame(0)[uint64_t{y} * width + x] = 0xFF000000u | (x * 255 / width) << 16 | (y * 255 / height) << 8 | ((x ^ y) & 0xFF);
  ByteBuffer encoded(a);
  CHECK(media::encode_image(image, format, 90, &encoded));
  if (file) *file = str(encoded.view());
  SharedPointer<const Picture> picture = load_picture(a, encoded.view());
  CHECK(picture && picture->format == format && picture->image.width() == width);
  return picture;
}

// A presentation that uses everything the model holds.
void build_everything(TestAllocator& a, Deck* deck) {
  const std::string br = wordprocessor::kLineBreak;
  deck->start(16000, 12000);
  const uint8_t B = TextStyle::kBold, I = TextStyle::kItalic, U = TextStyle::kUnderline, S = TextStyle::kStrike;

  // 1: the title slide.
  Slide* slide = deck->append_slide();
  CHECK(slide && deck->apply_layout(slide, SlideLayout::Title) == Status::Ok && slide->shape_count() == 2);
  set_text(&slide->shape(0), {{para(Alignment::Center), {{"Round <trip> & \"quotes\" 'apos' ]]> &amp;", styled(108)}}}});
  set_text(&slide->shape(1), {{para(Alignment::Center), {{"F\xC3\xBC\xC3\x9F" "e \xE2\x80\x94 \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E \xF0\x9F\x98\x80", styled(48, 0, 0xFF595959)}}}});
  slide->notes.assign("Notes with <tags> & \"quotes\" 'too'\nsecond line: \xC3\xA9\xE2\x82\xAC\n\nafter an empty line\ttab");
  slide->transition = Transition::Fade;

  // 2: a title and a body with lists, styles, fonts, sizes, colours, soft line breaks and tabs.
  slide = deck->append_slide();
  CHECK(slide && deck->apply_layout(slide, SlideLayout::TitleAndContent) == Status::Ok && slide->shape_count() == 2);
  slide->background = 0xFF203040;
  slide->transition = Transition::Push;
  set_text(&slide->shape(0), {{para(), {{"Lists and styles", styled(80, B, 0xFFFFFFFF, FontFamily::Serif)}}}});
  set_text(&slide->shape(1),
           {{para(Alignment::Left, ListKind::Bullet, 0, 0, 100, 120), {{"plain ", styled(48)}, {"bold", styled(48, B)}, {" italic", styled(48, I)}, {" under", styled(48, U)}, {" strike", styled(48, S)}, {" all", styled(48, B | I | U | S)}}},
            {para(Alignment::Left, ListKind::Bullet, 720, 0, 100, 120), {{"second level" + br + "after a soft break\tand a tab", styled(40, 0, 0xFFFF8800)}}},
            {para(Alignment::Left, ListKind::Number, 0, 0, 150, 240), {{"one", styled(36, 0, 0xFF000000, FontFamily::Serif)}}},
            {para(Alignment::Left, ListKind::Number, 0, 0, 150, 240), {{"two ", styled(36, 0, 0xFF000000, FontFamily::Serif)}, {"mono", styled(36, 0, 0xFF00AA00, FontFamily::Mono)}}},
            {para(Alignment::Left, ListKind::Number, 1440, 0, 100, 0), {{"deeper number", styled(24, I, 0xFF123456, FontFamily::Mono)}}},
            {para(Alignment::Justify, ListKind::None, 720, -360, 90, 60), {{"hanging first line without a list", styled(192)}}},
            {para(Alignment::Right, ListKind::None, 360, 360, 400, 1440), {{"first line further in", styled(12)}}},
            {para(Alignment::Center, ListKind::None), {}},
            {para(Alignment::Left, ListKind::Bullet, 8640), {{br + br + "x" + br, styled(48, B)}}},
            {para(Alignment::Right, ListKind::None, 0, 0, 50, 0), {}}});
  // (the style an empty paragraph keeps for what is typed into it)
  slide->shape(1).text.set_last_empty_style(styled(66, B | S, 0xFFABCDEF, FontFamily::Serif));
  slide->shape(1).text.mark_saved();
  slide->shape(1).fill = 0x80FF0000;   // half transparent
  slide->shape(1).line = 0xFF00FF00;
  slide->shape(1).line_width = 240;
  slide->shape(1).anchor = Anchor::Bottom;

  // 3: a title only, with every kind of shape.
  slide = deck->append_slide();
  CHECK(slide && deck->apply_layout(slide, SlideLayout::TitleOnly) == Status::Ok && slide->shape_count() == 1);
  slide->transition = Transition::Wipe;
  slide->background = 0xFF000000;
  slide->notes.assign("one line");
  set_text(&slide->shape(0), {{para(), {{"Shapes", styled(80)}}}});
  Shape* shape = slide->add_shape(ShapeKind::Rectangle, Box{1000, 3000, 4000, 2000});
  shape->fill = 0xFF4472C4;
  shape->line = 0xFF1F3864;
  shape->line_width = 40;
  shape->anchor = Anchor::Middle;
  set_text(shape, {{para(Alignment::Center), {{"in a rectangle", styled(36, 0, 0xFFFFFFFF)}}}});
  shape = slide->add_shape(ShapeKind::Ellipse, Box{6000, 3000, 3000, 3000});
  shape->line = 0xC0FF0000;   // an outline that is a little transparent, and no fill
  shape->line_width = 1;
  shape->anchor = Anchor::Bottom;
  shape = slide->add_shape(ShapeKind::Rectangle, Box{-500, -700, 120, 120});   // nothing to see: no fill, no outline; partly off the slide
  shape = slide->add_shape(ShapeKind::TextBox, Box{10000, 3000, 5000, 1500});
  set_text(shape, {{para(Alignment::Right), {{"a free text box", styled(36)}}}});
  shape = slide->add_shape(ShapeKind::TextBox, Box{10000, 5000, 5000, 1500});   // a text box with a fill and an outline is still a text box
  shape->fill = 0xFFFFFF00;
  shape->line = 0xFF000000;
  shape->anchor = Anchor::Middle;
  const bool flips[4][2] = {{false, false}, {true, false}, {false, true}, {true, true}};
  for (uint32_t i = 0; i < 4; ++i) {
    shape = slide->add_shape(ShapeKind::Line, Box{static_cast<int32_t>(1000 + 2000 * i), 7000, i == 3 ? 0u : 1500u, i == 2 ? 0u : 1000u});
    shape->line = i == 1 ? 0 : 0xFF000000u | (0x40u * i) << 8;
    shape->line_width = static_cast<uint16_t>(20 + 30 * i);
    shape->flip_h = flips[i][0];
    shape->flip_v = flips[i][1];
  }
  SharedPointer<const Picture> png = make_picture(a, 40, 30, media::ImageFormat::Png, nullptr);
  SharedPointer<const Picture> jpeg = make_picture(a, 16, 16, media::ImageFormat::Jpeg, nullptr);
  for (uint32_t i = 0; i < 3; ++i) {
    shape = slide->add_shape(ShapeKind::Picture, Box{static_cast<int32_t>(9000 + 2200 * i), 8000, 2000, 1500});
    shape->picture = i == 1 ? jpeg : png;   // (the first and the third show the same picture)
    if (i == 2) {
      shape->line = 0xFFFF00FF;
      shape->line_width = 60;
    }
  }

  // 4: a blank slide; the same picture again, a subtitle placeholder that the blank layout has no place for... and anchors.
  slide = deck->append_slide();
  CHECK(slide != nullptr);
  shape = slide->add_shape(ShapeKind::Picture, Box{0, 0, 16000, 12000});
  shape->picture = png;
  for (uint32_t i = 0; i < 3; ++i) {
    shape = slide->add_shape(ShapeKind::TextBox, Box{static_cast<int32_t>(500 + 5000 * i), 500, 4500, 3000});
    shape->anchor = static_cast<Anchor>(i);
    set_text(shape, {{para(static_cast<Alignment>(i)), {{"anchor " + std::to_string(i), styled(36)}}}, {para(Alignment::Justify), {{"justified", styled(36)}}}});
  }

  // 5: a slide with only a subtitle (it goes with the title layout), and no transition.
  slide = deck->append_slide();
  CHECK(slide != nullptr);
  shape = slide->add_shape(ShapeKind::TextBox, Box{2000, 5000, 12000, 2000}, placeholder_text_style(Placeholder::Subtitle), placeholder_paragraph_style(Placeholder::Subtitle));
  shape->placeholder = Placeholder::Subtitle;
  CHECK(deck->finish());
}

struct Unpacked {
  std::string dir;
  ~Unpacked() {
    if (!dir.empty()) CHECK(system(("rm -rf '" + dir + "'").c_str()) == 0);
  }
};

void test_round_trip(TestAllocator& a) {
  Deck deck(a);
  build_everything(a, &deck);
  const std::string written = describe(deck);
  ByteBuffer file(a), again(a);
  CHECK(write_pptx(deck, &file) == Status::Ok && looks_like_pptx(file.view()));
  CHECK(write_pptx(deck, &again) == Status::Ok && str(again.view()) == str(file.view()));   // (the same presentation, the same bytes)
  CHECK(!deck.modified());
  // (PPTX_TEST_KEEP=/some/where/everything.pptx keeps the file, to open it in another program)
  if (const char* keep = getenv("PPTX_TEST_KEEP")) CHECK(write_file(keep, file.view()));

  Deck read(a);
  CHECK(read_pptx(file.view(), &read) == Status::Ok && !read.modified() && !read.can_undo());
  const std::string got = describe(read);
  CHECK(got == written);
  if (got != written) report_difference(written, got);
  // What the description does not say: the shapes that showed one picture still share it, and it is the file it was.
  CHECK(read.slide_count() == 5 && read.slide(2).shape_count() == 13 && read.slide(3).shape_count() == 4);
  if (read.slide_count() == 5 && read.slide(2).shape_count() == 13 && read.slide(3).shape_count() == 4) {
    const Slide& shapes = read.slide(2);
    CHECK(shapes.shape(10).picture && shapes.shape(10).picture == shapes.shape(12).picture && shapes.shape(10).picture == read.slide(3).shape(0).picture);
    CHECK(shapes.shape(11).picture && !(shapes.shape(11).picture == shapes.shape(10).picture) && shapes.shape(11).picture->format == media::ImageFormat::Jpeg);
    CHECK(str(shapes.shape(10).picture->file.view()) == str(deck.slide(2).shape(10).picture->file.view()));
    for (uint32_t i = 0; i < shapes.shape_count(); ++i) CHECK(shapes.shape(i).id == i + 1 && shapes.find(i + 1) == &shapes.shape(i));
  }
  // And what was read writes the same file again.
  CHECK(write_pptx(read, &again) == Status::Ok && str(again.view()) == str(file.view()));

  // The package: one part per picture, notes only where there are some, each slide on the layout that fits it.
  {
    media::MemoryZipSource source(file.view());
    media::ZipReader zip(a, source);
    CHECK(zip.open());
    for (const char* name : {"[Content_Types].xml", "_rels/.rels", "docProps/app.xml", "docProps/core.xml", "ppt/presentation.xml", "ppt/_rels/presentation.xml.rels",
                             "ppt/theme/theme1.xml", "ppt/theme/theme2.xml", "ppt/slideMasters/slideMaster1.xml", "ppt/slideMasters/_rels/slideMaster1.xml.rels",
                             "ppt/slideLayouts/slideLayout1.xml", "ppt/slideLayouts/slideLayout4.xml", "ppt/slideLayouts/_rels/slideLayout4.xml.rels", "ppt/slides/slide1.xml",
                             "ppt/slides/slide5.xml", "ppt/slides/_rels/slide5.xml.rels", "ppt/notesMasters/notesMaster1.xml", "ppt/notesMasters/_rels/notesMaster1.xml.rels",
                             "ppt/notesSlides/notesSlide1.xml", "ppt/notesSlides/notesSlide2.xml", "ppt/notesSlides/_rels/notesSlide2.xml.rels", "ppt/media/image1.png",
                             "ppt/media/image2.jpeg"})
      CHECK(zip.find(name) != nullptr);
    CHECK(!zip.find("ppt/media/image3.png") && !zip.find("ppt/notesSlides/notesSlide3.xml") && !zip.find("ppt/slides/slide6.xml"));
    CHECK(str(zip.entries()[0].name.view()) == "[Content_Types].xml");
    const auto part = [&](const char* name) {
      ByteBuffer data(a);
      const media::ZipEntry* entry = zip.find(name);
      CHECK(entry && zip.extract(*entry, 1 << 24, &data));
      return str(data.view());
    };
    const char* const layouts[5] = {"slideLayout1.xml", "slideLayout2.xml", "slideLayout3.xml", "slideLayout4.xml", "slideLayout1.xml"};
    for (int i = 0; i < 5; ++i) CHECK(part(("ppt/slides/_rels/slide" + std::to_string(i + 1) + ".xml.rels").c_str()).find(layouts[i]) != std::string::npos);
    const std::string first = part("ppt/slides/slide1.xml"), third = part("ppt/slides/slide3.xml");
    CHECK(first.find("<p:ph type=\"ctrTitle\"/>") != std::string::npos && first.find("<p:ph type=\"subTitle\" idx=\"1\"/>") != std::string::npos);
    CHECK(first.find("Round &lt;trip&gt; &amp; \"quotes\" 'apos' ]]&gt; &amp;amp;") != std::string::npos && first.find("<p:transition spd=\"med\"><p:fade/></p:transition></p:sld>") != std::string::npos);
    CHECK(third.find("<p:cxnSp>") != std::string::npos && third.find("flipH=\"1\" flipV=\"1\"") != std::string::npos && third.find("<p:pic>") != std::string::npos);
    CHECK(part("ppt/presentation.xml").find("<p:sldSz cx=\"10160000\" cy=\"7620000\"/>") != std::string::npos);
    CHECK(part("ppt/notesSlides/notesSlide1.xml").find("Notes with &lt;tags&gt; &amp; \"quotes\" 'too'</a:t>") != std::string::npos);
    CHECK(part("[Content_Types].xml").find("Extension=\"jpeg\" ContentType=\"image/jpeg\"") != std::string::npos);
  }

  // Every part is XML, by the system's own tools.
  if (have("/usr/bin/unzip") && have("/usr/bin/xmllint")) {
    Unpacked unpacked{temp_dir()};
    if (!unpacked.dir.empty() && write_file(unpacked.dir + "/deck.pptx", file.view())) {
      CHECK(system(("/usr/bin/unzip -tqq '" + unpacked.dir + "/deck.pptx' >/dev/null 2>&1").c_str()) == 0);
      CHECK(system(("cd '" + unpacked.dir + "' && /usr/bin/unzip -qq deck.pptx -d parts >/dev/null 2>&1 && "
                    "test \"$(find parts -name '*.xml' -o -name '*.rels' | wc -l)\" -ge 30 && "
                    "find parts \\( -name '*.xml' -o -name '*.rels' \\) -print0 | xargs -0 /usr/bin/xmllint --noout >/dev/null 2>&1").c_str()) == 0);
    }
  }

  // Pictures of a kind the format's readers do not know go as PNG; a new, empty presentation round trips too.
  {
    Deck odd(a);
    odd.start(Deck::kDefaultWidth, Deck::kDefaultHeight);
    Slide* slide = odd.append_slide();
    Shape* shape = slide->add_shape(ShapeKind::Picture, Box{100, 100, 2000, 2000});
    shape->picture = make_picture(a, 12, 9, media::ImageFormat::Qoi, nullptr);
    shape = slide->add_shape(ShapeKind::Picture, Box{100, 100, 2000, 2000});   // (a picture shape without a picture is not written)
    CHECK(odd.finish() && write_pptx(odd, &file) == Status::Ok && read_pptx(file.view(), &read) == Status::Ok);
    CHECK(read.slide_count() == 1 && read.slide(0).shape_count() == 1 && read.slide(0).shape(0).picture && read.slide(0).shape(0).picture->format == media::ImageFormat::Png);
    if (read.slide(0).shape_count() == 1 && read.slide(0).shape(0).picture) {
      const media::Image& image = read.slide(0).shape(0).picture->image;
      CHECK(image.width() == 12 && image.height() == 9 && image.frame(0)[13] == odd.slide(0).shape(0).picture->image.frame(0)[13]);
    }
    Deck fresh(a);
    const std::string before = describe(fresh);
    CHECK(write_pptx(fresh, &file) == Status::Ok && read_pptx(file.view(), &read) == Status::Ok && describe(read) == before);
    if (describe(read) != before) report_difference(before, describe(read));
  }
}

// --- a package as PowerPoint writes one -----------------------------------------------------------------------------------------------

#define NS_A "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\""
#define NS_R "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\""
#define NS_P "xmlns:p=\"http://schemas.openxmlformats.org/presentationml/2006/main\""
#define XML_HEAD "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n"
#define REL "http://schemas.openxmlformats.org/officeDocument/2006/relationships/"
#define RELS_HEAD XML_HEAD "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
#define TREE_HEAD "<p:spTree><p:nvGrpSpPr><p:cNvPr id=\"1\" name=\"\"/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr><p:grpSpPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"0\" cy=\"0\"/><a:chOff x=\"0\" y=\"0\"/><a:chExt cx=\"0\" cy=\"0\"/></a:xfrm></p:grpSpPr>"

// The slides are 4:3 (9144000 x 6858000 EMU). The master is a dark one: its colour map makes the theme's dark colour the background and its
// light one the text. Lengths are multiples of 635 EMU, so that they are whole twips.
Members foreign_package(const std::string& png) {
  Members m;
  m.push_back({"[Content_Types].xml", XML_HEAD "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
                                               "<Default Extension=\"xml\" ContentType=\"application/xml\"/><Default Extension=\"png\" ContentType=\"image/png\"/>"
                                               "<Override PartName=\"/ppt/presentation.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.presentationml.presentation.main+xml\"/></Types>"});
  m.push_back({"_rels/.rels", RELS_HEAD "<Relationship Id=\"rId3\" Type=\"" REL "extended-properties\" Target=\"docProps/app.xml\"/>"
                                        "<Relationship Id=\"rId1\" Type=\"" REL "officeDocument\" Target=\"ppt/presentation.xml\"/></Relationships>"});
  m.push_back({"ppt/presentation.xml",
               XML_HEAD "<p:presentation " NS_A " " NS_R " " NS_P " saveSubsetFonts=\"1\"><p:sldMasterIdLst><p:sldMasterId id=\"2147483648\" r:id=\"rId1\"/></p:sldMasterIdLst>"
                        "<p:sldIdLst><p:sldId id=\"256\" r:id=\"rId2\"/><p:sldId id=\"257\" r:id=\"rId3\"/><p:sldId id=\"258\" r:id=\"rId4\"/><p:sldId id=\"259\" r:id=\"rId9\"/></p:sldIdLst>"
                        "<p:sldSz cx=\"9144000\" cy=\"6858000\" type=\"screen4x3\"/><p:notesSz cx=\"6858000\" cy=\"9144000\"/><p:defaultTextStyle><a:defPPr><a:defRPr lang=\"en-US\"/></a:defPPr>"
                        "<a:lvl1pPr marL=\"0\" algn=\"r\"><a:defRPr sz=\"1400\" i=\"1\"><a:solidFill><a:schemeClr val=\"tx2\"/></a:solidFill><a:latin typeface=\"+mn-lt\"/></a:defRPr></a:lvl1pPr>"
                        "</p:defaultTextStyle></p:presentation>"});
  m.push_back({"ppt/_rels/presentation.xml.rels",
               RELS_HEAD "<Relationship Id=\"rId1\" Type=\"" REL "slideMaster\" Target=\"slideMasters/slideMaster1.xml\"/><Relationship Id=\"rId2\" Type=\"" REL "slide\" Target=\"slides/slide1.xml\"/>"
                         "<Relationship Id=\"rId3\" Type=\"" REL "slide\" Target=\"slides/slide2.xml\"/><Relationship Id=\"rId4\" Type=\"" REL "slide\" Target=\"/ppt/slides/slide3.xml\"/>"
                         "<Relationship Id=\"rId5\" Type=\"" REL "theme\" Target=\"theme/theme1.xml\"/><Relationship Id=\"rId6\" Type=\"" REL "hyperlink\" Target=\"http://example.com/slides/slide1.xml\" TargetMode=\"External\"/>"
                         "</Relationships>"});
  m.push_back({"ppt/theme/theme1.xml",
               XML_HEAD "<a:theme " NS_A " name=\"Dark\"><a:themeElements><a:clrScheme name=\"Dark\"><a:dk1><a:sysClr val=\"windowText\" lastClr=\"1F1F1F\"/></a:dk1><a:lt1><a:sysClr val=\"window\" lastClr=\"FAFAFA\"/></a:lt1>"
                        "<a:dk2><a:srgbClr val=\"44546A\"/></a:dk2><a:lt2><a:srgbClr val=\"E7E6E6\"/></a:lt2><a:accent1><a:srgbClr val=\"4472C4\"/></a:accent1><a:accent2><a:srgbClr val=\"ED7D31\"/></a:accent2>"
                        "<a:accent3><a:srgbClr val=\"A5A5A5\"/></a:accent3><a:accent4><a:srgbClr val=\"FFC000\"/></a:accent4><a:accent5><a:srgbClr val=\"5B9BD5\"/></a:accent5><a:accent6><a:srgbClr val=\"70AD47\"/></a:accent6>"
                        "<a:hlink><a:srgbClr val=\"0563C1\"/></a:hlink><a:folHlink><a:srgbClr val=\"954F72\"/></a:folHlink></a:clrScheme><a:fontScheme name=\"Mixed\"><a:majorFont><a:latin typeface=\"Cambria\"/>"
                        "<a:ea typeface=\"\"/><a:cs typeface=\"\"/><a:font script=\"Jpan\" typeface=\"Courier\"/></a:majorFont><a:minorFont><a:latin typeface=\"Calibri\"/><a:ea typeface=\"\"/><a:cs typeface=\"\"/></a:minorFont></a:fontScheme>"
                        "<a:fmtScheme name=\"Office\"><a:fillStyleLst><a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill></a:fillStyleLst></a:fmtScheme></a:themeElements></a:theme>"});
  m.push_back({"ppt/slideMasters/slideMaster1.xml",
               XML_HEAD "<p:sldMaster " NS_A " " NS_R " " NS_P "><p:cSld><p:bg><p:bgRef idx=\"1001\"><a:schemeClr val=\"bg1\"/></p:bgRef></p:bg>" TREE_HEAD
                        "<p:sp><p:nvSpPr><p:cNvPr id=\"2\" name=\"Title Placeholder 1\"/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph type=\"title\"/></p:nvPr></p:nvSpPr>"
                        "<p:spPr><a:xfrm><a:off x=\"457200\" y=\"274320\"/><a:ext cx=\"8229600\" cy=\"1143000\"/></a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></p:spPr>"
                        "<p:txBody><a:bodyPr vert=\"horz\" anchor=\"ctr\"><a:normAutofit/></a:bodyPr><a:lstStyle/><a:p><a:r><a:rPr lang=\"en-US\"/><a:t>Click to edit Master title style</a:t></a:r></a:p></p:txBody></p:sp>"
                        "<p:sp><p:nvSpPr><p:cNvPr id=\"3\" name=\"Text Placeholder 2\"/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph type=\"body\" idx=\"1\"/></p:nvPr></p:nvSpPr>"
                        "<p:spPr><a:xfrm><a:off x=\"457200\" y=\"1600200\"/><a:ext cx=\"8229600\" cy=\"4526280\"/></a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></p:spPr>"
                        "<p:txBody><a:bodyPr vert=\"horz\"><a:normAutofit/></a:bodyPr><a:lstStyle/><a:p><a:pPr lvl=\"0\"/><a:r><a:rPr lang=\"en-US\"/><a:t>Click to edit Master text styles</a:t></a:r></a:p></p:txBody></p:sp>"
                        "<p:sp><p:nvSpPr><p:cNvPr id=\"4\" name=\"Slide Number Placeholder 3\"/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph type=\"sldNum\" sz=\"quarter\" idx=\"4\"/></p:nvPr></p:nvSpPr>"
                        "<p:spPr><a:xfrm><a:off x=\"6553200\" y=\"6356350\"/><a:ext cx=\"2133600\" cy=\"365125\"/></a:xfrm></p:spPr><p:txBody><a:bodyPr/><a:lstStyle/><a:p><a:fld id=\"{B6F15528-21DE-4FAA-801E-634DDDAF4B2B}\" type=\"slidenum\"><a:t>‹#›</a:t></a:fld></a:p></p:txBody></p:sp>"
                        "</p:spTree></p:cSld><p:clrMap bg1=\"dk1\" tx1=\"lt1\" bg2=\"dk2\" tx2=\"lt2\" accent1=\"accent1\" accent2=\"accent2\" accent3=\"accent3\" accent4=\"accent4\" accent5=\"accent5\" accent6=\"accent6\" hlink=\"hlink\" folHlink=\"folHlink\"/>"
                        "<p:sldLayoutIdLst><p:sldLayoutId id=\"2147483649\" r:id=\"rId1\"/></p:sldLayoutIdLst><p:txStyles>"
                        "<p:titleStyle><a:lvl1pPr algn=\"ctr\" defTabSz=\"914400\"><a:spcBef><a:spcPct val=\"0\"/></a:spcBef><a:buNone/><a:defRPr sz=\"4400\" kern=\"1200\"><a:solidFill><a:schemeClr val=\"tx1\"/></a:solidFill>"
                        "<a:latin typeface=\"+mj-lt\"/><a:ea typeface=\"+mj-ea\"/><a:cs typeface=\"+mj-cs\"/></a:defRPr></a:lvl1pPr></p:titleStyle>"
                        "<p:bodyStyle><a:lvl1pPr marL=\"342900\" indent=\"-342900\" algn=\"l\"><a:lnSpc><a:spcPct val=\"90000\"/></a:lnSpc><a:spcBef><a:spcPct val=\"20000\"/></a:spcBef><a:spcAft><a:spcPts val=\"600\"/></a:spcAft>"
                        "<a:buFont typeface=\"Arial\"/><a:buChar char=\"&#8226;\"/><a:defRPr sz=\"3200\" kern=\"1200\"><a:solidFill><a:schemeClr val=\"tx1\"/></a:solidFill><a:latin typeface=\"+mn-lt\"/></a:defRPr></a:lvl1pPr>"
                        "<a:lvl2pPr marL=\"742950\" indent=\"-285750\" algn=\"l\"><a:buFont typeface=\"Arial\"/><a:buChar char=\"&#8211;\"/><a:defRPr sz=\"2800\" kern=\"1200\"><a:solidFill><a:schemeClr val=\"tx1\"/></a:solidFill>"
                        "<a:latin typeface=\"Courier New\"/></a:defRPr></a:lvl2pPr></p:bodyStyle>"
                        "<p:otherStyle><a:lvl1pPr marL=\"0\" algn=\"l\"><a:defRPr sz=\"1800\" kern=\"1200\"><a:solidFill><a:schemeClr val=\"tx1\"/></a:solidFill><a:latin typeface=\"+mn-lt\"/></a:defRPr></a:lvl1pPr></p:otherStyle>"
                        "</p:txStyles></p:sldMaster>"});
  m.push_back({"ppt/slideMasters/_rels/slideMaster1.xml.rels", RELS_HEAD "<Relationship Id=\"rId1\" Type=\"" REL "slideLayout\" Target=\"../slideLayouts/slideLayout2.xml\"/>"
                                                                         "<Relationship Id=\"rId2\" Type=\"" REL "theme\" Target=\"../theme/theme1.xml\"/></Relationships>"});
  // The layout: the title says nothing (its place is the master's); the body has its own place, and makes its second level bold.
  m.push_back({"ppt/slideLayouts/slideLayout2.xml",
               XML_HEAD "<p:sldLayout " NS_A " " NS_R " " NS_P " type=\"obj\" preserve=\"1\"><p:cSld name=\"Title and Content\">" TREE_HEAD
                        "<p:sp><p:nvSpPr><p:cNvPr id=\"2\" name=\"Title 1\"/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph type=\"title\"/></p:nvPr></p:nvSpPr><p:spPr/>"
                        "<p:txBody><a:bodyPr/><a:lstStyle/><a:p><a:r><a:rPr lang=\"en-US\"/><a:t>Click to edit Master title style</a:t></a:r></a:p></p:txBody></p:sp>"
                        "<p:sp><p:nvSpPr><p:cNvPr id=\"3\" name=\"Content Placeholder 2\"/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph idx=\"1\"/></p:nvPr></p:nvSpPr>"
                        "<p:spPr><a:xfrm><a:off x=\"457200\" y=\"1905000\"/><a:ext cx=\"8229600\" cy=\"3810000\"/></a:xfrm></p:spPr>"
                        "<p:txBody><a:bodyPr anchor=\"b\"/><a:lstStyle><a:lvl2pPr><a:defRPr b=\"1\"/></a:lvl2pPr></a:lstStyle><a:p><a:pPr lvl=\"0\"/><a:r><a:rPr lang=\"en-US\"/><a:t>Click to edit Master text styles</a:t></a:r></a:p></p:txBody></p:sp>"
                        "</p:spTree></p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr></p:sldLayout>"});
  m.push_back({"ppt/slideLayouts/_rels/slideLayout2.xml.rels", RELS_HEAD "<Relationship Id=\"rId1\" Type=\"" REL "slideMaster\" Target=\"../slideMasters/slideMaster1.xml\"/></Relationships>"});
  m.push_back({"ppt/slides/slide1.xml",
               XML_HEAD "<p:sld " NS_A " " NS_R " " NS_P " xmlns:mc=\"http://schemas.openxmlformats.org/markup-compatibility/2006\" xmlns:p14=\"http://schemas.microsoft.com/office/powerpoint/2010/main\"><p:cSld>" TREE_HEAD
                        // 1: the title: its place and anchor from the master, its size, colour, font and alignment from the master's title style
                        "<p:sp><p:nvSpPr><p:cNvPr id=\"2\" name=\"Title 1\"/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph type=\"title\"/></p:nvPr></p:nvSpPr><p:spPr/>"
                        "<p:txBody><a:bodyPr/><a:lstStyle/><a:p><a:r><a:rPr lang=\"en-US\" dirty=\"0\"/><a:t>Hello &amp; welcome</a:t></a:r><a:endParaRPr lang=\"en-US\" dirty=\"0\"/></a:p></p:txBody></p:sp>"
                        // 2: the body: its place and anchor from the layout, bullets and sizes from the master's body style, shrunk to half by autofit
                        "<p:sp><p:nvSpPr><p:cNvPr id=\"3\" name=\"Content Placeholder 2\"/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph idx=\"1\"/></p:nvPr></p:nvSpPr><p:spPr/>"
                        "<p:txBody><a:bodyPr><a:normAutofit fontScale=\"50000\" lnSpcReduction=\"10000\"/></a:bodyPr><a:lstStyle/>"
                        "<a:p><a:r><a:rPr lang=\"en-US\"/><a:t>First</a:t></a:r></a:p>"
                        "<a:p><a:pPr lvl=\"1\"/><a:r><a:rPr lang=\"en-US\"/><a:t>Second </a:t></a:r><a:r><a:rPr lang=\"en-US\" b=\"0\" u=\"sng\"><a:solidFill><a:schemeClr val=\"accent1\"><a:lumMod val=\"75000\"/></a:schemeClr></a:solidFill></a:rPr><a:t>darker</a:t></a:r></a:p>"
                        "<a:p><a:pPr marL=\"0\" indent=\"0\" algn=\"just\"><a:lnSpc><a:spcPct val=\"150000\"/></a:lnSpc><a:buNone/></a:pPr><a:r><a:rPr lang=\"en-US\" sz=\"2000\" strike=\"sngStrike\"><a:latin typeface=\"Times New Roman\"/></a:rPr><a:t>Plain</a:t></a:r></a:p>"
                        "<a:p><a:pPr><a:buFont typeface=\"+mj-lt\"/><a:buAutoNum type=\"arabicPeriod\"/></a:pPr><a:r><a:rPr lang=\"en-US\"/><a:t>Numbered</a:t></a:r></a:p>"
                        "<a:p><a:pPr lvl=\"1\"/><a:endParaRPr lang=\"en-US\" sz=\"6000\" i=\"1\"/></a:p></p:txBody></p:sp>"
                        // a group that halves what is in it, with a group in it that halves again
                        "<p:grpSp><p:nvGrpSpPr><p:cNvPr id=\"4\" name=\"Group 3\"/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr><p:grpSpPr><a:xfrm><a:off x=\"1270000\" y=\"635000\"/><a:ext cx=\"2540000\" cy=\"1270000\"/>"
                        "<a:chOff x=\"0\" y=\"0\"/><a:chExt cx=\"5080000\" cy=\"2540000\"/></a:xfrm></p:grpSpPr>"
                        // 3: an ellipse, half transparent red, its outline from its style
                        "<p:sp><p:nvSpPr><p:cNvPr id=\"5\" name=\"Oval 4\"/><p:cNvSpPr/><p:nvPr/></p:nvSpPr><p:spPr><a:xfrm><a:off x=\"635000\" y=\"635000\"/><a:ext cx=\"1270000\" cy=\"635000\"/></a:xfrm>"
                        "<a:prstGeom prst=\"ellipse\"><a:avLst/></a:prstGeom><a:solidFill><a:srgbClr val=\"FF0000\"><a:alpha val=\"50000\"/></a:srgbClr></a:solidFill></p:spPr>"
                        "<p:style><a:lnRef idx=\"2\"><a:schemeClr val=\"accent2\"/></a:lnRef><a:fillRef idx=\"1\"><a:schemeClr val=\"accent1\"/></a:fillRef><a:effectRef idx=\"0\"><a:schemeClr val=\"accent1\"/></a:effectRef>"
                        "<a:fontRef idx=\"minor\"><a:schemeClr val=\"dk1\"/></a:fontRef></p:style><p:txBody><a:bodyPr rtlCol=\"0\" anchor=\"ctr\"/><a:lstStyle/><a:p><a:pPr algn=\"ctr\"/><a:r><a:rPr lang=\"en-US\"/><a:t>in</a:t></a:r></a:p></p:txBody></p:sp>"
                        "<p:grpSp><p:nvGrpSpPr><p:cNvPr id=\"6\" name=\"Group 5\"/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr><p:grpSpPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"5080000\" cy=\"2540000\"/>"
                        "<a:chOff x=\"0\" y=\"0\"/><a:chExt cx=\"10160000\" cy=\"5080000\"/></a:xfrm></p:grpSpPr>"
                        // 4: a line, flipped, two points wide
                        "<p:cxnSp><p:nvCxnSpPr><p:cNvPr id=\"7\" name=\"Straight Connector 6\"/><p:cNvCxnSpPr/><p:nvPr/></p:nvCxnSpPr><p:spPr><a:xfrm flipV=\"1\"><a:off x=\"2540000\" y=\"2540000\"/><a:ext cx=\"2540000\" cy=\"0\"/></a:xfrm>"
                        "<a:prstGeom prst=\"straightConnector1\"><a:avLst/></a:prstGeom><a:ln w=\"25400\"><a:solidFill><a:prstClr val=\"red\"/></a:solidFill></a:ln></p:spPr></p:cxnSp>"
                        "</p:grpSp></p:grpSp>"
                        // 5: a table: a text box with its cells' text
                        "<p:graphicFrame><p:nvGraphicFramePr><p:cNvPr id=\"8\" name=\"Table 7\"/><p:cNvGraphicFramePr><a:graphicFrameLocks noGrp=\"1\"/></p:cNvGraphicFramePr><p:nvPr/></p:nvGraphicFramePr>"
                        "<p:xfrm><a:off x=\"635000\" y=\"3810000\"/><a:ext cx=\"3810000\" cy=\"1270000\"/></p:xfrm><a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/table\"><a:tbl>"
                        "<a:tblPr firstRow=\"1\" bandRow=\"1\"/><a:tblGrid><a:gridCol w=\"1905000\"/><a:gridCol w=\"1905000\"/></a:tblGrid>"
                        "<a:tr h=\"635000\"><a:tc><a:txBody><a:bodyPr/><a:lstStyle/><a:p><a:r><a:rPr lang=\"en-US\"/><a:t>A1</a:t></a:r></a:p></a:txBody><a:tcPr/></a:tc>"
                        "<a:tc><a:txBody><a:bodyPr/><a:lstStyle/><a:p><a:r><a:t>B</a:t></a:r><a:r><a:t>1</a:t></a:r></a:p><a:p><a:r><a:t>more</a:t></a:r></a:p></a:txBody><a:tcPr/></a:tc></a:tr>"
                        "<a:tr h=\"635000\"><a:tc><a:txBody><a:bodyPr/><a:lstStyle/><a:p><a:endParaRPr lang=\"en-US\"/></a:p></a:txBody><a:tcPr/></a:tc>"
                        "<a:tc><a:txBody><a:bodyPr/><a:lstStyle/><a:p><a:r><a:t>B2 &lt;x&gt;</a:t></a:r></a:p></a:txBody><a:tcPr/></a:tc></a:tr></a:tbl></a:graphicData></a:graphic></p:graphicFrame>"
                        // a chart: passed over
                        "<p:graphicFrame><p:nvGraphicFramePr><p:cNvPr id=\"9\" name=\"Chart 8\"/><p:cNvGraphicFramePr/><p:nvPr/></p:nvGraphicFramePr><p:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"635000\" cy=\"635000\"/></p:xfrm>"
                        "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/chart\"><c:chart xmlns:c=\"http://schemas.openxmlformats.org/drawingml/2006/chart\" r:id=\"rId5\"/></a:graphicData></a:graphic></p:graphicFrame>"
                        // 6: a text box that says nothing of its text's look: the master's other style, then the presentation's default
                        "<p:sp><p:nvSpPr><p:cNvPr id=\"10\" name=\"TextBox 9\"/><p:cNvSpPr txBox=\"1\"/><p:nvPr/></p:nvSpPr><p:spPr><a:xfrm><a:off x=\"5080000\" y=\"3810000\"/><a:ext cx=\"2540000\" cy=\"635000\"/></a:xfrm>"
                        "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom><a:noFill/></p:spPr><p:txBody><a:bodyPr wrap=\"square\" rtlCol=\"0\"><a:spAutoFit/></a:bodyPr><a:lstStyle/>"
                        "<a:p><a:r><a:rPr lang=\"en-US\"/><a:t>one</a:t></a:r><a:br><a:rPr lang=\"en-US\"/></a:br><a:r><a:rPr lang=\"en-US\"><a:solidFill><a:sysClr val=\"windowText\" lastClr=\"102030\"/></a:solidFill></a:rPr><a:t>two </a:t></a:r>"
                        "<a:fld id=\"{1}\" type=\"slidenum\"><a:rPr lang=\"en-US\"><a:solidFill><a:srgbClr val=\"00FF00\"><a:shade val=\"50000\"/></a:srgbClr></a:solidFill></a:rPr><a:t>7</a:t></a:fld></a:p></p:txBody></p:sp>"
                        // the slide number: not the slide's content
                        "<p:sp><p:nvSpPr><p:cNvPr id=\"11\" name=\"Slide Number Placeholder 10\"/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph type=\"sldNum\" sz=\"quarter\" idx=\"4\"/></p:nvPr></p:nvSpPr><p:spPr/>"
                        "<p:txBody><a:bodyPr/><a:lstStyle/><a:p><a:fld id=\"{2}\" type=\"slidenum\"><a:t>1</a:t></a:fld></a:p></p:txBody></p:sp>"
                        // a shape with no place at all: left out
                        "<p:sp><p:nvSpPr><p:cNvPr id=\"12\" name=\"Nowhere\"/><p:cNvSpPr/><p:nvPr/></p:nvSpPr><p:spPr/><p:txBody><a:bodyPr/><a:p><a:r><a:t>lost</a:t></a:r></a:p></p:txBody></p:sp>"
                        "</p:spTree></p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr>"
                        "<mc:AlternateContent><mc:Choice Requires=\"p14\"><p:transition spd=\"slow\" p14:dur=\"2000\"><p:push dir=\"u\"/></p:transition></mc:Choice>"
                        "<mc:Fallback><p:transition spd=\"slow\"><p:fade/></p:transition></mc:Fallback></mc:AlternateContent><p:timing><p:tnLst/></p:timing></p:sld>"});
  m.push_back({"ppt/slides/_rels/slide1.xml.rels", RELS_HEAD "<Relationship Id=\"rId2\" Type=\"" REL "notesSlide\" Target=\"../notesSlides/notesSlide1.xml\"/>"
                                                             "<Relationship Id=\"rId1\" Type=\"" REL "slideLayout\" Target=\"../slideLayouts/slideLayout2.xml\"/></Relationships>"});
  m.push_back({"ppt/notesSlides/notesSlide1.xml",
               XML_HEAD "<p:notes " NS_A " " NS_R " " NS_P "><p:cSld>" TREE_HEAD
                        "<p:sp><p:nvSpPr><p:cNvPr id=\"2\" name=\"Slide Image Placeholder 1\"/><p:cNvSpPr/><p:nvPr><p:ph type=\"sldImg\"/></p:nvPr></p:nvSpPr><p:spPr/></p:sp>"
                        "<p:sp><p:nvSpPr><p:cNvPr id=\"4\" name=\"Slide Number Placeholder 3\"/><p:cNvSpPr/><p:nvPr><p:ph type=\"sldNum\" idx=\"10\"/></p:nvPr></p:nvSpPr><p:spPr/><p:txBody><a:bodyPr/><a:p><a:fld id=\"{3}\" type=\"slidenum\"><a:t>1</a:t></a:fld></a:p></p:txBody></p:sp>"
                        "<p:sp><p:nvSpPr><p:cNvPr id=\"3\" name=\"Notes Placeholder 2\"/><p:cNvSpPr/><p:nvPr><p:ph type=\"body\" idx=\"1\"/></p:nvPr></p:nvSpPr><p:spPr/><p:txBody><a:bodyPr/><a:lstStyle/>"
                        "<a:p><a:r><a:rPr lang=\"en-US\"/><a:t>Line </a:t></a:r><a:r><a:rPr lang=\"en-US\" b=\"1\"/><a:t>one</a:t></a:r></a:p><a:p><a:r><a:t>Line &lt;two&gt;</a:t></a:r><a:br/><a:r><a:t>and a half</a:t></a:r></a:p></p:txBody></p:sp>"
                        "</p:spTree></p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr></p:notes>"});
  m.push_back({"ppt/notesSlides/_rels/notesSlide1.xml.rels", RELS_HEAD "<Relationship Id=\"rId1\" Type=\"" REL "slide\" Target=\"../slides/slide1.xml\"/></Relationships>"});
  // (ppt/slides/slide2.xml is not there.) The third slide uses other prefixes, a colour map of its own, and absolute targets.
  m.push_back({"ppt/slides/slide3.xml",
               XML_HEAD "<pp:sld xmlns:dr=\"http://schemas.openxmlformats.org/drawingml/2006/main\" xmlns:rel=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" xmlns:pp=\"http://schemas.openxmlformats.org/presentationml/2006/main\">"
                        "<pp:cSld><pp:bg><pp:bgPr><dr:gradFill><dr:gsLst><dr:gs pos=\"0\"><dr:srgbClr val=\"112233\"/></dr:gs><dr:gs pos=\"100000\"><dr:srgbClr val=\"445566\"/></dr:gs></dr:gsLst></dr:gradFill></pp:bgPr></pp:bg>"
                        "<pp:spTree><pp:nvGrpSpPr><pp:cNvPr id=\"1\" name=\"\"/><pp:cNvGrpSpPr/><pp:nvPr/></pp:nvGrpSpPr><pp:grpSpPr/>"
                        // 1: a rectangle whose fill is its style's, under the slide's own colour map (accent1 is accent2 here)
                        "<pp:sp><pp:nvSpPr><pp:cNvPr id=\"2\" name=\"Rectangle 1\"/><pp:cNvSpPr/><pp:nvPr/></pp:nvSpPr><pp:spPr><dr:xfrm><dr:off x=\"635000\" y=\"635000\"/><dr:ext cx=\"1270000\" cy=\"1270000\"/></dr:xfrm>"
                        "<dr:custGeom><dr:avLst/></dr:custGeom></pp:spPr><pp:style><dr:lnRef idx=\"0\"><dr:schemeClr val=\"accent3\"/></dr:lnRef><dr:fillRef idx=\"1\"><dr:schemeClr val=\"accent1\"/></dr:fillRef>"
                        "<dr:effectRef idx=\"0\"><dr:schemeClr val=\"accent1\"/></dr:effectRef><dr:fontRef idx=\"minor\"><dr:schemeClr val=\"lt1\"/></dr:fontRef></pp:style>"
                        "<pp:txBody><dr:bodyPr anchor=\"b\"/><dr:p><dr:r><dr:t>styled</dr:t></dr:r></dr:p></pp:txBody></pp:sp>"
                        // a picture whose file is not there: left out; 2: one that is
                        "<pp:pic><pp:nvPicPr><pp:cNvPr id=\"3\" name=\"Picture 2\"/><pp:cNvPicPr/><pp:nvPr/></pp:nvPicPr><pp:blipFill><dr:blip rel:embed=\"rId7\"/><dr:stretch><dr:fillRect/></dr:stretch></pp:blipFill>"
                        "<pp:spPr><dr:xfrm><dr:off x=\"0\" y=\"0\"/><dr:ext cx=\"635000\" cy=\"635000\"/></dr:xfrm></pp:spPr></pp:pic>"
                        "<pp:pic><pp:nvPicPr><pp:cNvPr id=\"4\" name=\"Picture 3\"/><pp:cNvPicPr/><pp:nvPr/></pp:nvPicPr><pp:blipFill><dr:blip rel:embed=\"rId2\"/><dr:stretch><dr:fillRect/></dr:stretch></pp:blipFill>"
                        "<pp:spPr><dr:xfrm><dr:off x=\"3175000\" y=\"635000\"/><dr:ext cx=\"2540000\" cy=\"1905000\"/></dr:xfrm><dr:prstGeom prst=\"rect\"><dr:avLst/></dr:prstGeom></pp:spPr></pp:pic>"
                        // 3: a title with its own place, in alternate content whose first choice gives a shape (the fallback is then not taken)
                        "<mc:AlternateContent xmlns:mc=\"http://schemas.openxmlformats.org/markup-compatibility/2006\"><mc:Choice Requires=\"x\">"
                        "<pp:sp><pp:nvSpPr><pp:cNvPr id=\"5\" name=\"Title 4\"/><pp:cNvSpPr/><pp:nvPr><pp:ph type=\"ctrTitle\"/></pp:nvPr></pp:nvSpPr><pp:spPr><dr:xfrm><dr:off x=\"635\" y=\"1270\"/><dr:ext cx=\"6350000\" cy=\"317500\"/></dr:xfrm></pp:spPr>"
                        "<pp:txBody><dr:bodyPr anchor=\"t\"/><dr:lstStyle><dr:lvl1pPr algn=\"r\"><dr:defRPr sz=\"2000\"><dr:solidFill><dr:schemeClr val=\"bg2\"><dr:lumMod val=\"50000\"/><dr:lumOff val=\"50000\"/></dr:schemeClr></dr:solidFill></dr:defRPr></dr:lvl1pPr></dr:lstStyle>"
                        "<dr:p><dr:r><dr:t>Own</dr:t></dr:r></dr:p></pp:txBody></pp:sp></mc:Choice><mc:Fallback><pp:sp><pp:nvSpPr><pp:cNvPr id=\"6\" name=\"x\"/><pp:cNvSpPr/><pp:nvPr/></pp:nvSpPr>"
                        "<pp:spPr><dr:xfrm><dr:off x=\"0\" y=\"0\"/><dr:ext cx=\"635000\" cy=\"635000\"/></dr:xfrm></pp:spPr></pp:sp></mc:Fallback></mc:AlternateContent>"
                        "</pp:spTree></pp:cSld><pp:clrMapOvr><dr:overrideClrMapping bg1=\"lt1\" tx1=\"dk1\" bg2=\"lt2\" tx2=\"dk2\" accent1=\"accent2\" accent2=\"accent2\" accent3=\"accent3\" accent4=\"accent4\" accent5=\"accent5\" accent6=\"accent6\" hlink=\"hlink\" folHlink=\"folHlink\"/></pp:clrMapOvr>"
                        "<pp:transition spd=\"fast\" advTm=\"3000\"/></pp:sld>"});
  m.push_back({"ppt/slides/_rels/slide3.xml.rels", RELS_HEAD "<Relationship Id=\"rId1\" Type=\"http://purl.oclc.org/ooxml/officeDocument/relationships/slideLayout\" Target=\"/ppt/slideLayouts/slideLayout2.xml\"/>"
                                                             "<Relationship Id=\"rId2\" Type=\"" REL "image\" Target=\"../media/./other/../image%201.png\"/>"
                                                             "<Relationship Id=\"rId7\" Type=\"" REL "image\" Target=\"../media/missing.png\"/></Relationships>"});
  m.push_back({"ppt/media/image 1.png", png});
  return m;
}

// The runs of a paragraph: "text|size|colour|family|flags" for each.
std::string runs_of(const wordprocessor::Paragraph& paragraph) {
  std::string out;
  uint32_t start = 0;
  char line[64];
  for (const wordprocessor::Run& run : paragraph.runs()) {
    snprintf(line, sizeof(line), "|%u|%06X|%d|%X ", run.style.size, run.style.color & 0xFFFFFF, static_cast<int>(run.style.family), run.style.flags);
    out += str(paragraph.text().substr(start, run.end - start)) + line;
    start = run.end;
  }
  return out;
}

bool near(uint32_t color, uint32_t wanted) {
  for (int shift = 0; shift < 32; shift += 8) {
    const int difference = static_cast<int>((color >> shift) & 0xFF) - static_cast<int>((wanted >> shift) & 0xFF);
    if (difference < -1 || difference > 1) return false;
  }
  return true;
}

void test_foreign(TestAllocator& a) {
  std::string png;
  (void)make_picture(a, 20, 10, media::ImageFormat::Png, &png);
  const Members members = foreign_package(png);
  const std::string file = zip_of(a, members);
  Deck deck(a);
  CHECK(read_pptx(bytes_of(file), &deck) == Status::Ok && !deck.modified());
  CHECK(deck.width() == 14400 && deck.height() == 10800);
  CHECK(deck.slide_count() == 2);   // (the slide whose part is missing, and the one no relationship names, are not there)
  if (getenv("PPTX_TEST_SHOW")) printf("%s", describe(deck).c_str());
  if (deck.slide_count() != 2) return;
  const uint8_t B = TextStyle::kBold, I = TextStyle::kItalic, U = TextStyle::kUnderline, S = TextStyle::kStrike;

  const Slide& first = deck.slide(0);
  CHECK(first.background == 0xFF1F1F1F);   // the master's bg1, which its colour map makes the theme's dk1
  CHECK(first.transition == Transition::Push);
  CHECK(first.notes.view().equals("Line one\nLine <two>\nand a half"));
  CHECK(first.shape_count() == 6);
  if (first.shape_count() == 6) {
    const Shape& title = first.shape(0);
    CHECK(title.kind == ShapeKind::TextBox && title.placeholder == Placeholder::Title && title.anchor == Anchor::Middle);
    CHECK((title.box == Box{720, 432, 12960, 1800}) && title.fill == 0 && title.line == 0);
    CHECK(title.text.paragraph_count() == 1 && runs_of(title.text.paragraph(0)) == "Hello & welcome|88|FAFAFA|1|2 ");   // 44 pt, tx1 = lt1, the theme's serif heading font; italic from the presentation's default
    CHECK(title.text.paragraph(0).style() == para(Alignment::Center));

    const Shape& body = first.shape(1);
    CHECK(body.kind == ShapeKind::TextBox && body.placeholder == Placeholder::Body && body.anchor == Anchor::Bottom && (body.box == Box{720, 3000, 12960, 6000}));
    CHECK(body.text.paragraph_count() == 5);
    if (body.text.paragraph_count() == 5) {
      // (32 pt and 28 pt, at half size by the autofit; the second level is the layout's bold and the master's Courier, and the default's italic is of the first level only)
      CHECK(runs_of(body.text.paragraph(0)) == "First|32|FAFAFA|0|2 ");
      CHECK(body.text.paragraph(0).style() == para(Alignment::Left, ListKind::Bullet, 0, 0, 90, 120));
      const wordprocessor::Paragraph& second = body.text.paragraph(1);
      CHECK(second.runs().size() == 2 && second.text().equals("Second darker") && second.runs()[0].style == styled(28, B, 0xFFFAFAFA, FontFamily::Mono));
      CHECK(second.runs().size() == 2 && second.runs()[1].style.flags == U && second.runs()[1].style.size == 28 && near(second.runs()[1].style.color, 0xFF2F5597));   // accent1, 75% of its lightness
      CHECK(second.style() == para(Alignment::Left, ListKind::Bullet, 720));
      CHECK(runs_of(body.text.paragraph(2)) == "Plain|20|FAFAFA|1|A " && (S | I) == 0xA);
      CHECK(body.text.paragraph(2).style() == para(Alignment::Justify, ListKind::None, 0, 0, 150, 120));
      CHECK(runs_of(body.text.paragraph(3)) == "Numbered|32|FAFAFA|0|2 " && body.text.paragraph(3).style() == para(Alignment::Left, ListKind::Number, 0, 0, 90, 120));
      CHECK(body.text.paragraph(4).text().empty() && body.text.paragraph(4).style_at(0) == styled(60, B | I, 0xFFFAFAFA, FontFamily::Mono));   // (60 pt at half size)
    }

    const Shape& oval = first.shape(2);
    CHECK(oval.kind == ShapeKind::Ellipse && oval.placeholder == Placeholder::None && (oval.box == Box{2500, 1500, 1000, 500}) && oval.anchor == Anchor::Middle);
    CHECK(oval.fill == 0x80FF0000 && oval.line == 0xFFED7D31 && oval.line_width == 15);
    CHECK(runs_of(oval.text.paragraph(0)) == "in|36|1F1F1F|0|2 " && oval.text.paragraph(0).style().alignment == Alignment::Center);   // (the font colour of its style)

    const Shape& line = first.shape(3);
    CHECK(line.kind == ShapeKind::Line && (line.box == Box{3000, 2000, 1000, 0}) && line.flip_v && !line.flip_h && line.line == 0xFFFF0000 && line.line_width == 40 && line.fill == 0);

    const Shape& table = first.shape(4);
    CHECK(table.kind == ShapeKind::TextBox && (table.box == Box{1000, 6000, 6000, 2000}) && table.text.paragraph_count() == 2);
    CHECK(text_of(table.text) == "A1\tB1 more\n\tB2 <x>");

    const Shape& box = first.shape(5);
    CHECK(box.kind == ShapeKind::TextBox && box.placeholder == Placeholder::None && (box.box == Box{8000, 6000, 4000, 1000}) && box.fill == 0 && box.line == 0 && box.anchor == Anchor::Top);
    // (18 pt and the text colour from the master's other style, italic from the presentation's default; then a colour of its own, and a darker green)
    CHECK(runs_of(box.text.paragraph(0)) == "one\xE2\x80\xA8|36|FAFAFA|0|2 two |36|102030|0|2 7|36|008000|0|2 " && I == 2);
    CHECK(box.text.paragraph(0).style() == para(Alignment::Left));   // (the master's "l" comes before the default's "r")
  }

  const Slide& second = deck.slide(1);
  CHECK(second.background == 0xFF112233 && second.transition == Transition::None && second.notes.empty());
  CHECK(second.shape_count() == 3);
  if (second.shape_count() == 3) {
    const Shape& styled_shape = second.shape(0);
    CHECK(styled_shape.kind == ShapeKind::Rectangle && (styled_shape.box == Box{1000, 1000, 2000, 2000}) && styled_shape.anchor == Anchor::Bottom);
    CHECK(styled_shape.fill == 0xFFED7D31 && styled_shape.line == 0);   // accent1 is accent2 on this slide; the outline's reference is to nothing
    CHECK(runs_of(styled_shape.text.paragraph(0)) == "styled|36|FAFAFA|0|2 ");
    const Shape& picture = second.shape(1);
    CHECK(picture.kind == ShapeKind::Picture && (picture.box == Box{5000, 1000, 4000, 3000}) && picture.picture && picture.picture->image.width() == 20 && picture.picture->image.height() == 10);
    CHECK(picture.picture && str(picture.picture->file.view()) == png);
    const Shape& title = second.shape(2);
    CHECK(title.kind == ShapeKind::TextBox && title.placeholder == Placeholder::Title && (title.box == Box{1, 2, 10000, 500}) && title.anchor == Anchor::Top);
    CHECK(title.text.paragraph(0).style().alignment == Alignment::Right && title.text.paragraph(0).runs().size() == 1);
    // (its own size and colour: bg2 is lt2 here, E7E6E6, at half its lightness plus a half; the font still the master's heading font)
    const TextStyle own = title.text.paragraph(0).runs()[0].style;
    CHECK(own.size == 40 && own.family == FontFamily::Serif && near(own.color, 0xFFF3F3F3) && title.text.paragraph(0).text().equals("Own"));
  }

  // What is read is written and read again as the same.
  ByteBuffer again(a);
  Deck back(a);
  CHECK(write_pptx(deck, &again) == Status::Ok && read_pptx(again.view(), &back) == Status::Ok && describe(back) == describe(deck));
  if (describe(back) != describe(deck)) report_difference(describe(deck), describe(back));
}

// --- files that are not what they should be -------------------------------------------------------------------------------------------

// What must hold of a presentation, whatever file it came from.
void check_deck(const Deck& deck) {
  CHECK(deck.slide_count() >= 1 && deck.slide_count() <= Deck::kMaxSlides && !deck.modified() && !deck.can_undo());
  CHECK(deck.width() >= Deck::kMinSide && deck.width() <= Deck::kMaxSide && deck.height() >= Deck::kMinSide && deck.height() <= Deck::kMaxSide);
  for (uint32_t s = 0; s < deck.slide_count(); ++s) {
    const Slide& slide = deck.slide(s);
    CHECK(slide.shape_count() <= Slide::kMaxShapes && slide.notes.size() <= Slide::kMaxNotesBytes && (slide.background >> 24) == 0xFF && slide.transition < Transition::Count);
    for (uint32_t i = 0; i < slide.shape_count(); ++i) {
      const Shape& shape = slide.shape(i);
      CHECK(shape.text.paragraph_count() >= 1 && !shape.text.modified() && shape.line_width >= 1 && shape.line_width <= Shape::kMaxLineWidth);
      CHECK((shape.kind == ShapeKind::Picture) == static_cast<bool>(shape.picture));
      CHECK(shape.kind == ShapeKind::Line || (shape.box.width >= Shape::kMinSize && shape.box.height >= Shape::kMinSize));
      for (uint32_t p = 0; p < shape.text.paragraph_count(); ++p) {
        const wordprocessor::Paragraph& paragraph = shape.text.paragraph(p);
        CHECK(paragraph.style().left_indent <= ParagraphStyle::kMaxIndent && paragraph.style().line_spacing >= ParagraphStyle::kMinLineSpacing && paragraph.style().line_spacing <= ParagraphStyle::kMaxLineSpacing);
        for (const wordprocessor::Run& run : paragraph.runs()) CHECK(run.style.size >= TextStyle::kMinSize && run.style.size <= TextStyle::kMaxSize && run.style.family < FontFamily::Count);
      }
    }
  }
}

void test_damaged(TestAllocator& a) {
  Deck read(a);
  const std::string fresh = describe(read);
  // Not a presentation at all.
  CHECK(read_pptx(ConstByteView(), &read) == Status::InvalidData && describe(read) == fresh);
  CHECK(read_pptx(bytes_of("PK\x03\x04 but nothing more of a zip archive than that"), &read) == Status::InvalidData);
  CHECK(read_pptx(bytes_of("{\\rtf1 not this}"), &read) == Status::InvalidData && !looks_like_pptx(bytes_of("{\\rtf1 not this}")) && !looks_like_pptx(ConstByteView()));
  CHECK(read_pptx(bytes_of(zip_of(a, {})), &read) == Status::InvalidData && looks_like_pptx(bytes_of(zip_of(a, {}))));
  CHECK(read_pptx(bytes_of(zip_of(a, {{"word/document.xml", "<w:document/>"}, {"[Content_Types].xml", "<Types/>"}})), &read) == Status::InvalidData);
  // (a word processor's document is a package too: its main part is not a presentation)
  CHECK(read_pptx(bytes_of(zip_of(a, {{"_rels/.rels", RELS_HEAD "<Relationship Id=\"rId1\" Type=\"" REL "officeDocument\" Target=\"word/document.xml\"/></Relationships>"},
                                      {"word/document.xml", "<w:document/>"}})), &read) == Status::InvalidData);
  CHECK(read_pptx(bytes_of(zip_of(a, {{"ppt/presentation.xml", "not xml at all"}})), &read) == Status::InvalidData && describe(read) == fresh);
  // The least there can be: a presentation part alone (found without the package's relationships), with no slides: a new presentation of its size.
  CHECK(read_pptx(bytes_of(zip_of(a, {{"ppt/presentation.xml", "<presentation><sldSz cx=\"6350000\" cy=\"3175000\"/></presentation>"}})), &read) == Status::Ok);
  CHECK(read.width() == 10000 && read.height() == 5000 && read.slide_count() == 1 && !read.modified());
  check_deck(read);
  // Sizes that are absurd are held to the model's.
  CHECK(read_pptx(bytes_of(zip_of(a, {{"ppt/presentation.xml", "<p:presentation><p:sldSz cx=\"99999999999999999999\" cy=\"-5\"/></p:presentation>"}})), &read) == Status::Ok);
  CHECK(read.width() == Deck::kMaxSide && read.height() == Deck::kDefaultHeight);
  // More slides than the model holds; more shapes on a slide than it holds.
  {
    std::string ids, rels = RELS_HEAD;
    for (uint32_t i = 0; i <= Deck::kMaxSlides; ++i) ids += "<p:sldId id=\"" + std::to_string(256 + i) + "\" r:id=\"rId1\"/>";
    rels += "<Relationship Id=\"rId1\" Type=\"" REL "slide\" Target=\"slides/slide1.xml\"/></Relationships>";
    const std::string slide = "<p:sld><p:cSld><p:spTree><p:sp><p:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"635000\" cy=\"635000\"/></a:xfrm></p:spPr></p:sp></p:spTree></p:cSld></p:sld>";
    CHECK(read_pptx(bytes_of(zip_of(a, {{"ppt/presentation.xml", "<p:presentation><p:sldIdLst>" + ids + "</p:sldIdLst></p:presentation>"}, {"ppt/_rels/presentation.xml.rels", rels}, {"ppt/slides/slide1.xml", slide}})), &read) ==
          Status::TooLarge);
    CHECK(describe(read) == fresh);
    std::string shapes = "<p:sld><p:cSld><p:spTree>";
    for (uint32_t i = 0; i <= Slide::kMaxShapes; ++i) shapes += "<p:sp><p:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"635000\" cy=\"635000\"/></a:xfrm></p:spPr></p:sp>";
    shapes += "</p:spTree></p:cSld></p:sld>";
    const std::string one = "<p:presentation><p:sldIdLst><p:sldId id=\"256\" r:id=\"rId1\"/><p:sldId id=\"257\" r:id=\"rId1\"/></p:sldIdLst></p:presentation>";
    CHECK(read_pptx(bytes_of(zip_of(a, {{"ppt/presentation.xml", one}, {"ppt/_rels/presentation.xml.rels", rels}, {"ppt/slides/slide1.xml", shapes}})), &read) == Status::TooLarge);
    // (one slide part named twice is two slides)
    CHECK(read_pptx(bytes_of(zip_of(a, {{"ppt/presentation.xml", one}, {"ppt/_rels/presentation.xml.rels", rels}, {"ppt/slides/slide1.xml", slide}})), &read) == Status::Ok && read.slide_count() == 2 &&
          read.slide(1).shape_count() == 1 && read.slide(1).shape(0).kind == ShapeKind::Rectangle);
    // Groups inside each other past the limit, elements past the XML reader's, notes past the model's, a layout that is its own master.
    std::string groups = "<p:sld><p:cSld><p:spTree>";
    for (uint32_t i = 0; i < 40; ++i) groups += "<p:grpSp><p:sp><p:spPr><a:xfrm><a:off x=\"" + std::to_string(i * 635) + "\" y=\"0\"/><a:ext cx=\"635000\" cy=\"635000\"/></a:xfrm></p:spPr></p:sp>";
    for (uint32_t i = 0; i < 40; ++i) groups += "</p:grpSp>";
    groups += "</p:spTree></p:cSld></p:sld>";
    std::string deep = "<p:sld><p:cSld><p:spTree>" + std::string("<p:sp><p:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"635000\" cy=\"635000\"/></a:xfrm></p:spPr></p:sp>");
    for (uint32_t i = 0; i < 500; ++i) deep += "<p:AlternateContent><p:Choice>";
    std::string notes = "<p:notes><p:sp><p:nvSpPr><p:nvPr><p:ph type=\"body\"/></p:nvPr></p:nvSpPr><p:txBody>";
    for (uint32_t i = 0; i < 9000; ++i) notes += "<a:p><a:r><a:t>ten bytes\xC3\xA9</a:t></a:r></a:p>";
    const std::string slide_rels = RELS_HEAD "<Relationship Id=\"rId1\" Type=\"" REL "notesSlide\" Target=\"../n.xml\"/><Relationship Id=\"rId2\" Type=\"" REL "slideLayout\" Target=\"../l.xml\"/></Relationships>";
    const std::string layout_rels = RELS_HEAD "<Relationship Id=\"rId1\" Type=\"" REL "slideMaster\" Target=\"l.xml\"/></Relationships>";
    for (const std::string* content : {&groups, &deep}) {
      CHECK(read_pptx(bytes_of(zip_of(a, {{"ppt/presentation.xml", one}, {"ppt/_rels/presentation.xml.rels", rels}, {"ppt/slides/slide1.xml", *content}, {"ppt/slides/_rels/slide1.xml.rels", slide_rels},
                                          {"ppt/n.xml", notes}, {"ppt/l.xml", "<p:sldLayout/>"}, {"ppt/_rels/l.xml.rels", layout_rels}})), &read) == Status::Ok);
      check_deck(read);
      CHECK(read.slide_count() == 2 && read.slide(0).shape_count() == (content == &groups ? kPptxMaxGroupDepth : 1u));
      if (getenv("PPTX_TEST_SHOW")) printf("shapes %u\n", read.slide(0).shape_count());
      CHECK(read.slide(0).notes.size() <= Slide::kMaxNotesBytes && read.slide(0).notes.size() > Slide::kMaxNotesBytes - 12 && read.slide(0).notes.view().starts_with("ten bytes\xC3\xA9\nten"));
    }
  }

  // A whole file, cut short at every length near its start and its end and at steps between, and with single bits wrong.
  Deck deck(a);
  build_everything(a, &deck);
  ByteBuffer written(a);
  CHECK(write_pptx(deck, &written) == Status::Ok);
  std::string png;
  (void)make_picture(a, 20, 10, media::ImageFormat::Png, &png);
  const Members members = foreign_package(png);
  CHECK(read_pptx(ConstByteView(), &read) == Status::InvalidData);
  const int64_t live = a.live;
  for (const std::string& file : {str(written.view()), zip_of(a, members, 0)}) {
    uint32_t opened = 0;
    for (size_t length = 0; length < file.size(); length += length < 64 || length + 65 >= file.size() ? 1 : 61) {
      const Status status = read_pptx(bytes_of(file.substr(0, length)), &read);
      CHECK(status == Status::InvalidData);   // (the directory of a zip archive is at its end)
      opened += status == Status::Ok;
    }
    uint32_t seed = 12345;
    for (int round = 0; round < 3000; ++round) {
      seed = seed * 1664525u + 1013904223u;
      std::string flipped = file;
      const size_t index = round < 1000 ? flipped.size() - 1 - (seed >> 8) % 600 : (seed >> 8) % flipped.size();   // (many in the directory, where every byte means something)
      flipped[index] = static_cast<char>(flipped[index] ^ (1 << (seed & 7)));
      const Status status = read_pptx(bytes_of(flipped), &read);
      CHECK(status == Status::Ok || status == Status::InvalidData || status == Status::TooLarge);
      opened += status == Status::Ok;
      if (status == Status::Ok) check_deck(read);
      else CHECK(describe(read) == fresh);
    }
    CHECK(opened > 1000);   // (a member that fails its checksum is a part that is missing: the rest opens)
  }
  CHECK(read_pptx(ConstByteView(), &read) == Status::InvalidData && a.live == live);

  // Each part of the package cut short and with bits wrong, in an archive that is itself sound: the XML reader and the package's
  // logic meet the damage, not the checksum.
  for (size_t target = 0; target < members.size(); ++target) {
    const std::string& original = members[target].second;
    Members damaged = members;
    const size_t step = original.size() / 150 + 1;
    for (size_t length = 0; length < original.size(); length += step) {
      damaged[target].second = original.substr(0, length);
      const Status status = read_pptx(bytes_of(zip_of(a, damaged, 0)), &read);
      CHECK(status == Status::Ok || (status == Status::InvalidData && members[target].first == "ppt/presentation.xml"));
      if (status == Status::Ok) check_deck(read);
    }
    uint32_t seed = static_cast<uint32_t>(target) + 7;
    for (int round = 0; round < 400; ++round) {
      seed = seed * 1664525u + 1013904223u;
      damaged[target].second = original;
      if (original.empty()) break;
      const size_t index = (seed >> 8) % original.size();
      damaged[target].second[index] = static_cast<char>(original[index] ^ (1 << (seed & 7)));
      if (round % 3 == 0) damaged[target].second[(seed >> 5) % original.size()] = "<>\"/& =:"[(seed >> 20) % 8];   // (and something that means something to XML)
      const Status status = read_pptx(bytes_of(zip_of(a, damaged, 0)), &read);
      CHECK(status == Status::Ok || (status == Status::InvalidData && members[target].first == "ppt/presentation.xml"));
      if (status == Status::Ok) check_deck(read);
    }
  }
  CHECK(read_pptx(ConstByteView(), &read) == Status::InvalidData && a.live == live);
}

// --- running out of memory ------------------------------------------------------------------------------------------------------------

template <class Work>
void starve(TestAllocator& a, const char* what, int64_t step, Work&& work) {
  bool finished = false, refused = false;
  const int64_t live = a.live;
  for (int64_t n = 0; n < 2000000 && !finished; n += n < 300 ? 1 : step) {
    a.left = n;
    const Status status = work();
    a.left = -1;
    if (status != Status::Ok && status != Status::OutOfMemory) printf("  %s: status %d with %lld allocations\n", what, static_cast<int>(status), static_cast<long long>(n));
    CHECK(status == Status::Ok || status == Status::OutOfMemory);
    finished = status == Status::Ok;
    refused |= status == Status::OutOfMemory;
  }
  CHECK(finished && refused);
  (void)live;
}

void test_out_of_memory(TestAllocator& a) {
  Deck deck(a);
  build_everything(a, &deck);
  const std::string before = describe(deck);
  ByteBuffer file(a);
  CHECK(write_pptx(deck, &file) == Status::Ok);
  const std::string written = str(file.view());
  std::string png;
  (void)make_picture(a, 20, 10, media::ImageFormat::Png, &png);
  const std::string foreign = zip_of(a, foreign_package(png));
  const int64_t live = a.live;

  // Writing: a file or nothing; the presentation is as it was.
  {
    ByteBuffer out(a);
    starve(a, "write", 7, [&] {
      const Status status = write_pptx(deck, &out);
      const int64_t left = a.left;
      a.left = -1;
      CHECK(status == Status::Ok ? str(out.view()) == written : out.size() == 0);
      a.left = left;
      return status;
    });
    CHECK(describe(deck) == before && !deck.modified());
  }
  // Reading: the presentation or a new one. (A picture whose memory is refused is a picture that does not decode: such a read is
  // Ok without it, which is the one way a read under pressure may differ; so the comparison is of the reads that lose none.)
  for (const std::string* source : {&written, &foreign}) {
    Deck whole(a);
    CHECK(read_pptx(bytes_of(*source), &whole) == Status::Ok);
    const std::string wanted = describe(whole);
    uint32_t pictures = 0;
    for (uint32_t s = 0; s < whole.slide_count(); ++s)
      for (uint32_t i = 0; i < whole.slide(s).shape_count(); ++i) pictures += whole.slide(s).shape(i).kind == ShapeKind::Picture;
    Deck read(a);
    bool finished = false, refused = false;
    for (int64_t n = 0; n < 2000000 && !finished; n += n < 400 ? 1 : 5) {
      a.left = n;
      const Status status = read_pptx(bytes_of(*source), &read);
      a.left = -1;
      CHECK(status == Status::Ok || status == Status::OutOfMemory);
      refused |= status == Status::OutOfMemory;
      if (status != Status::Ok) {
        if (read.slide_count() == 0) CHECK(read.reset() == Status::Ok);   // (not even the new presentation could be made)
        continue;
      }
      check_deck(read);
      uint32_t got = 0;
      for (uint32_t s = 0; s < read.slide_count(); ++s)
        for (uint32_t i = 0; i < read.slide(s).shape_count(); ++i) got += read.slide(s).shape(i).kind == ShapeKind::Picture;
      CHECK(got <= pictures);
      if (got != pictures) continue;
      CHECK(describe(read) == wanted);
      finished = true;
    }
    CHECK(finished && refused);
  }
  CHECK(a.live == live);
}

}  // namespace

int main() {
  TestAllocator a;
  test_xml(a);
  test_zip_writer(a);
  test_round_trip(a);
  test_foreign(a);
  test_damaged(a);
  test_out_of_memory(a);
  CHECK(a.live == 0);
  if (g_failed) {
    printf("PptxTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("PptxTest: all checks passed\n");
  return 0;
}
