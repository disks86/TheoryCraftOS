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

// Host test of the Bible program's engine (src/Bible): references as people and e-Sword write them, the RTF and HTML of the modules, modules
// of every kind made here with the tables e-Sword gives them (and locked, old, packed and damaged ones), searching, adding modules to the
// library, study notes, settings; modules cut short and with single bits wrong, and every allocation failing in turn. Run with
// tests/run_host_tests.sh BibleTest (ASan and UBSan).

#include <stdio.h>
#include <stdlib.h>

#include <string>
#include <vector>

#include "Bible/Download.hpp"
#include "Bible/Library.hpp"
#include "Bible/Search.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "BibleTestModules.hpp"
#include "Media/Zip.hpp"
#include "Media/Zlib.hpp"

using namespace bible;
using database::DbStatus;
using database::sqlite::FileRegistry;
using database::sqlite::SqliteConnection;
using wordprocessor::Document;
using wordprocessor::TextStyle;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct TestAllocator final : allocators::IAllocator {
  int64_t left = -1;   // allocations that still succeed; -1: all of them
  int64_t live = 0;
  bool take() { return left < 0 || (left > 0 && left-- > 0); }
  void* allocate(uint64_t n) override { return n && take() ? (++live, malloc(n)) : nullptr; }
  void* allocate_aligned(uint64_t n, uint64_t a) override {
    const uint64_t align = a < 16 ? 16 : a;
    return n && take() ? (++live, aligned_alloc(align, (n + align - 1) / align * align)) : nullptr;
  }
  void deallocate(void* p) override {
    if (p) --live;
    free(p);
  }
};

StringView sv(const std::string& s) { return StringView(s.data(), s.size()); }
ConstByteView cb(const std::string& s) { return ConstByteView(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }
std::string str(StringView v) { return std::string(v.data(), v.size()); }

// --------------------------------------------------------------------------------------------------------------------- References

void test_references(TestAllocator& a) {
  const auto read = [&](const char* text) {
    Reference r;
    String out(a);
    if (!parse_reference(text, &r)) return std::string("-");
    CHECK(format_reference(r, &out));
    return str(out.view());
  };
  CHECK(read("John 3:16") == "John 3:16" && read("jn 3.16") == "John 3:16" && read("  JOHN 3 : 16 ") == "-" && read("John 3: 16") == "John 3:16");
  CHECK(read("Gen") == "Genesis 1" && read("Genesis 50") == "Genesis 50" && read("gen1:1") == "Genesis 1:1" && read("Gen. 1:1") == "Genesis 1:1" && read("Gen_1:1") == "Genesis 1:1");
  CHECK(read("1 Cor 13:4-7") == "1 Corinthians 13:4-7" && read("I Cor 13") == "1 Corinthians 13" && read("1co13:4") == "1 Corinthians 13:4" && read("First Corinthians 13") == "1 Corinthians 13");
  CHECK(read("2nd Kings 2:1") == "2 Kings 2:1" && read("III John 4") == "3 John 1:4" && read("3 John 1:4") == "3 John 1:4");
  CHECK(read("Song of Songs 2:1") == "Song of Solomon 2:1" && read("Ps 23") == "Psalms 23" && read("Psalm 119:176") == "Psalms 119:176");
  CHECK(read("Jude 5") == "Jude 1:5" && read("Jude 1") == "Jude 1" && read("Jude 3-5") == "Jude 1:3-5" && read("Jdg 5") == "Judges 5" && read("Phil 4:13") == "Philippians 4:13" && read("Phm 1") == "Philemon 1");
  CHECK(read("Gen 1:31-2:3") == "Genesis 1:31-2:3" && read("Gen 1-3") == "Genesis 1-3" && read("Mat 5:3\xE2\x80\x93" "12") == "Matthew 5:3-12");
  CHECK(read("John 3:16,18") == "John 3:16" && read("John 3:16; 4:1") == "John 3:16" && read("Tobit 4:15") == "Tobit 4:15" && read("4Ma 1:1") == "4 Maccabees 1:1");
  for (const char* bad : {"", " ", "3:16", "Hezekiah 3:16", "John 3:16 is", "John 0", "John 3:0", "John 3:", "John 999999999999", "J 3", "John x", ":", "-", "John 3:16x"}) CHECK(read(bad) == "-");
  // (a passage that runs backwards is its first verse, with something after it that does not belong)
  CHECK(read("John 3:16-12") == "-");
  // Every book is found by its name and by e-Sword's abbreviation.
  for (uint32_t b = 1; b <= kBookCount; ++b) {
    const BookInfo* info = book_info(b);
    CHECK(info && find_book(info->name) == b && find_book(info->abbreviation) == b && info->chapters >= 1);
  }
  CHECK(!book_info(0) && !book_info(kBookCount + 1));

  uint64_t at = 0, length = 0;
  Reference r;
  const StringView text = "see Gen_1:1-3, 1Co_13:4 and snake_case_4 or Rom_8; x_1:1";
  CHECK(find_link(text, 0, &at, &length, &r) && text.substr(at, length).equals("Gen_1:1-3") && r == (Reference{1, 1, 1, 1, 3}));
  CHECK(find_link(text, at + length, &at, &length, &r) && text.substr(at, length).equals("1Co_13:4") && r == Reference::to(46, 13, 4));
  CHECK(find_link(text, at + length, &at, &length, &r) && text.substr(at, length).equals("Rom_8") && r == Reference::to(45, 8));
  CHECK(!find_link(text, at + length, &at, &length, &r));
}

// ------------------------------------------------------------------------------------------------------------------------- Markup

// What a piece of markup says, written out: text with its marks, links in brackets, / for a line break, | for a paragraph.
class Recorder final : public IMarkupSink {
 public:
  std::string out;
  static std::string marks(const MarkStyle& s) {
    std::string m;
    if (s.bold) m += "b";
    if (s.italic) m += "i";
    if (s.underline) m += "u";
    if (s.strike) m += "s";
    if (s.superscript) m += "^";
    if (s.red) m += "r";
    if (s.heading) m += "h" + std::to_string(s.heading);
    if (s.color) {
      char hex[16];
      snprintf(hex, sizeof(hex), "#%06x", s.color & 0xFFFFFF);
      m += hex;
    }
    return m;
  }
  bool text(StringView text, const MarkStyle& style) override {
    const std::string m = marks(style);
    out += m.empty() ? str(text) : "{" + m + ":" + str(text) + "}";
    return true;
  }
  bool link(StringView shown, LinkKind kind, StringView target, const Reference& reference, const MarkStyle&) override {
    const char names[] = {'V', 'S', 'M', 'N'};
    out += std::string("[") + names[static_cast<int>(kind)] + ":" + str(shown) + "=" + str(target);
    if (kind == LinkKind::Verse) out += "@" + std::to_string(reference.book) + "." + std::to_string(reference.chapter) + "." + std::to_string(reference.verse) + "-" + std::to_string(reference.end_verse);
    out += "]";
    return true;
  }
  bool line_break() override {
    out += "/";
    return true;
  }
  bool paragraph(const BlockStyle& style, bool always) override {
    out += always ? "|" : "(";
    if (style.alignment != wordprocessor::Alignment::Left) out += "a" + std::to_string(static_cast<int>(style.alignment));
    if (style.list != wordprocessor::ListKind::None) out += style.list == wordprocessor::ListKind::Bullet ? "*" : "1";
    if (style.indent) out += "+" + std::to_string(style.indent);
    if (!always) out += ")";
    return true;
  }
};

std::string read(TestAllocator& a, const std::string& markup, MarkupKind kind) {
  Recorder r;
  CHECK(read_markup(a, sv(markup), kind, r));
  return r.out;
}

void expect(TestAllocator& a, int line, MarkupKind kind, const std::string& markup, const std::string& wanted) {
  const std::string got = read(a, markup, kind);
  if (got == wanted) return;
  printf("FAILED line %d: %s\n  wanted %s\n  got    %s\n", line, markup.c_str(), wanted.c_str(), got.c_str());
  ++g_failed;
}
#define RTF(markup, wanted) expect(a, __LINE__, MarkupKind::Rtf, markup, wanted)
#define HTML(markup, wanted) expect(a, __LINE__, MarkupKind::Html, markup, wanted)

void test_rtf(TestAllocator& a) {
  RTF("In the beginning", "In the beginning");
  RTF("\\cf10\\b\\i The Creation\\cf0\\b0\\i0\\line In the beginning", "{bi#008080:The Creation}/In the beginning");
  RTF("the waters \\cf15\\i were\\cf0\\i0  there", "the waters {i#808080:were} there");
  RTF("see \\cf11\\ul Gen_1:1-3\\cf0\\ulnone .", "see [V:Gen 1:1-3=Gen_1:1-3@1.1.1-3].");
  RTF("word{\\cf2\\super [12]} next", "word{^#0000ff:[12]} next");
  RTF("God{\\super G2316} loved{\\super  H0157 H853} us", "God[S:G2316=G2316] loved{^: }[S:H0157=H0157]{^: }[S:H853=H853] us");
  RTF("{\\cf6 Come unto me}", "{r#ff0000:Come unto me}");
  RTF("a\\par b\\par\\par c", "a|b||c");
  RTF("caf\\'e9 \\'93q\\'94 \\u8212?x \\u-10179?\\u-8704? \\uc2\\u233\\'c3\\'a9z", "caf\xC3\xA9 \xE2\x80\x9Cq\xE2\x80\x9D \xE2\x80\x94x \xF0\x9F\x98\x80 \xC3\xA9z");
  RTF("a\\{b\\}\\\\c\\~d\\_e\\emdash f", "a{b}\\c\xC2\xA0" "d\xE2\x80\x91" "e\xE2\x80\x94" "f");
  RTF("\\pard\\qc Title\\par\\pard text", "()(a1)Title|a1()text");
  RTF("\\li720 in\\par", "(+720)in|+720");
  RTF("{\\pntext\\'95\\tab}{\\*\\pn\\pnlvlblt{\\pntxtb\\'95}}item", "(*)item");
  RTF("{\\*\\unknown secret}{\\stylesheet{\\s0 Normal;}}seen{\\v hidden}", "seen");
  RTF("\\b1 on\\b0 off\\unknownword12 still\\'zz", "{b:on}offstillzz");
  // A whole file, with tables of its own.
  RTF("{\\rtf1\\ansi\\ansicpg1252{\\fonttbl{\\f0\\fcharset0 Arial;}{\\f1\\fcharset177 David;}{\\f2\\fcharset161 Greek;}}{\\colortbl;\\red255\\green0\\blue0;\\red1\\green2\\blue3;}"
      "\\f0 a{\\cf1 b}{\\cf2 c}{\\cf9 d}{\\f1\\'e0\\'e1}{\\f2\\'e1}}",
      "a{r#ff0000:b}{#010203:c}d\xD7\x90\xD7\x91\xCE\xB1");
  RTF("\xD7\x90\xE1\xBC\x84 \xE9", "\xD7\x90\xE1\xBC\x84 \xC3\xA9");   // UTF-8 as it is, and a byte that is not
  RTF("a\r\nb\tc", "ab\tc");
  for (const char* odd : {"\\", "{", "}", "}}}}x{{{", "\\'", "\\'4", "\\u", "\\u-", "\\u99999999999", "\\cf", "\\cf-5 x", "\\fs999999 y", "{\\*", "{\\colortbl", "{\\fonttbl{\\f1", "\\uc9999\\u65?",
                          "\\u55357?", "{\\pn"})
    (void)read(a, odd, MarkupKind::Rtf);
  (void)read(a, std::string(100000, '{') + "x" + std::string(100000, '}'), MarkupKind::Rtf);
}

void test_html(TestAllocator& a) {
  HTML("In the  beginning\n God", "In the beginning God");
  HTML("<p>one</p><p>two</p>", "()one()()two()");
  HTML("a<br />b<br>c", "a/b/c");
  HTML("<b>x <i>y</i></b> z &amp; &#8212; &eacute;", "{b:x}{bi: y} z & \xE2\x80\x94 \xC3\xA9");
  HTML("God<num>G2316</num> so<num>G3779</num> loved<tvm>V-AAI-3S</tvm>", "God[S:G2316=G2316] so[S:G3779=G3779] loved[M:V-AAI-3S=V-AAI-3S]");
  HTML("<red>I am</red> the way<not>N1</not>.", "{r:I am} the way[N:N1=N1].");
  HTML("see <ref>Genesis 1:3</ref> and <blu>Joh_3:16</blu>", "see [V:Genesis 1:3=Genesis 1:3@1.1.3-3] and [V:Joh 3:16=Joh_3:16@43.3.16-16]");
  HTML("<sup class=\"str\">G25, G26</sup> <span class='xref'>Genesis_1:1</span>", "[S:G25=G25]{^:, }[S:G26=G26] [V:Genesis_1:1=Genesis 1:1@1.1.1-1]");
  HTML("<h2>Title</h2>text", "(){bh2:Title}()text");
  HTML("<font color=\"#FF0000\">r</font><span style=\"color:blue; font-weight:bold\">s</span><font color=green>g</font>", "{r#ff0000:r}{b#0000ff:s}{#008000:g}");
  HTML("<ul><li>a<li>b</ul><ol><li>c</li></ol>d", "()(*)a()(*)b()()()(1)c()()d");
  HTML("<p align=center>mid</p><blockquote>q</blockquote>", "(a1)mid()(+360)q()");
  HTML("<style>p{}</style><script>if (a<b) x</script><!-- no <b> -->yes", "yes");
  HTML("2 < 3 & 4 > 1", "2 < 3 & 4 > 1");
  HTML("<unknown a='>'>x</unknown></b></i>", "x");
  HTML("<ref>not a verse</ref> <ref></ref>", "not a verse");
  for (const char* odd : {"<", "</", "<b", "<!--", "<!", "&", "&#", "&#x110000;", "<b><i><u>", "<font color=", "<font color='", "<a href=\"x", "<num>G1", "<ref>", "</p></p>", "<p/>", "<td>a<td>b", "<h7>x</h7>"})
    (void)read(a, odd, MarkupKind::Html);
  std::string deep;
  for (int i = 0; i < 2000; ++i) deep += "<b><ul><num>";
  (void)read(a, deep + "x", MarkupKind::Html);
}

#define OSIS(markup, wanted) expect(a, __LINE__, MarkupKind::Osis, markup, wanted)

void test_osis(TestAllocator& a) {
  OSIS("In the  beginning\n God", "In the beginning God");
  OSIS("<w lemma=\"strong:G2316\">God</w> so <w lemma=\"strong:H0430 strong:H0853\" morph=\"strongMorph:TH8804\">created</w>",
       "God[S:G2316=G2316] so created[S:H0430=H0430]{^: }[S:H0853=H0853]{^: }[M:TH8804=TH8804]");
  OSIS("<w lemma=\"strong:G3588 lemma.TR:x\" morph=\"robinson:T-NSM robinson:N-NSM\">the</w>", "the[S:G3588=G3588]{^: }[M:T-NSM=T-NSM]{^: }[M:N-NSM=N-NSM]");
  OSIS("<q who=\"Jesus\">I am</q> the way<transChange type=\"added\">was</transChange>", "{r:I am} the way{i:was}");
  OSIS("a<note type=\"study\"><catchWord>the light</catchWord>: Heb. <rdg type=\"x-literal\">other</rdg></note>", "a{^:the light: Heb. other}");
  OSIS("<chapter chapterTitle=\"CHAPTER 1.\" osisID=\"Gen.1\" sID=\"gen30\"/> <title type=\"chapter\">CHAPTER 1.</title> <w lemma=\"strong:H07225\">In the beginning</w>",
       "(){bh3:CHAPTER 1.}()In the beginning[S:H07225=H07225]");
  OSIS("<p>one</p><p>two</p>", "()one()()two()");
  OSIS("<div sID=\"x\"/>text<div eID=\"x\"/>", "text");
  OSIS("<milestone marker=\"\xB6\" type=\"x-p\"/>next", "()next");
  OSIS("<l/>next", "/next");
  OSIS("&amp; &#8212; &eacute; < 3", "& \xE2\x80\x94 \xC3\xA9 < 3");
  OSIS("<unknown a='>'>x</unknown></b></i>", "x");
  OSIS("<q who=\"Jesus\">one<q who=\"other\">two</q>three</q>", "{r:onetwothree}");
  OSIS("<w lemma=\"strong:G1\">unclosed", "unclosed[S:G1=G1]");
  OSIS("<![CDATA[<b>raw</b>]]>next", "<b>raw</b>next");
  for (const char* odd : {"<", "</", "<w", "<!--", "<!", "<![CDATA[", "<w lemma=\"strong:\">x</w>", "<w lemma=\"strong:G1\"", "<q who=\"Jesus\">", "<note>", "<title>", "<p>", "&",
                            "&#x110000;", "<milestone type=\"x-p\"/>next", "<l/>", "<hi type=\"bold\">x</hi>", "</w></p></q>"})
    (void)read(a, odd, MarkupKind::Osis);
  std::string deep;
  for (int i = 0; i < 2000; ++i) deep += "<note><hi type='bold'>";
  (void)read(a, deep + "x", MarkupKind::Osis);
}

void test_sinks(TestAllocator& a) {
  const char* verse = "\\cf10\\b A heading\\cf0\\b0\\line For God{\\super G2316} so {\\i loved}, Gen_1:1";
  {
    String plain(a);
    PlainTextSink sink(&plain);
    CHECK(read_markup(a, verse, MarkupKind::Rtf, sink) && plain.view().equals("A heading For God so loved, Gen 1:1"));
  }
  Document d(a);
  List<Link> links(a);
  RichTextStyle style;
  RichTextSink sink(&d, &links, style);
  CHECK(read_markup(a, verse, MarkupKind::Rtf, sink) && links.count() == 2);
  String text(a);
  CHECK(d.text_of(links[0].range, &text) && text.view().equals("G2316") && links[0].kind == LinkKind::Strong && links[0].target.view().equals("G2316"));
  CHECK(d.text_of(links[1].range, &text) && text.view().equals("Gen 1:1") && links[1].kind == LinkKind::Verse && links[1].reference == Reference::to(1, 1, 1));
  // Without numbers and notes, they are not there.
  Document bare(a);
  List<Link> none(a);
  style.strongs = style.notes = false;
  RichTextSink plain(&bare, &none, style);
  CHECK(read_markup(a, "x<num>G1</num><not>N1</not>", MarkupKind::Html, plain) && none.count() == 0 && bare.text(&text) && text.view().equals("x"));
  // Colours that cannot be read on the background are not used.
  CHECK(readable_color(0xFFFFFF00, 0xFFFFFFFF, 0xFF000000) == 0xFF000000 && readable_color(0xFF000080, 0xFFFFFFFF, 0xFF000000) == 0xFF000080 &&
        readable_color(0xFF000080, 0xFF101010, 0xFFEEEEEE) == 0xFFEEEEEE);

  // A note keeps what it says when it is written and read again.
  Document note(a);
  TextStyle plain_style, bold, red;
  bold.flags = TextStyle::kBold | TextStyle::kUnderline;
  red.color = 0xFFFF0000;
  red.size = 30;
  wordprocessor::ParagraphStyle centred, bullet;
  centred.alignment = wordprocessor::Alignment::Center;
  bullet.list = wordprocessor::ListKind::Bullet;
  bullet.left_indent = 360;
  CHECK(note.append_text("Plain {braces} \\ caf\xC3\xA9 \xD7\x90 \xF0\x9F\x98\x80 ", plain_style) == wordprocessor::Status::Ok && note.append_text("bold", bold) == wordprocessor::Status::Ok &&
        note.append_paragraph(plain_style, centred) == wordprocessor::Status::Ok && note.append_text("red", red) == wordprocessor::Status::Ok &&
        note.append_paragraph(plain_style, bullet) == wordprocessor::Status::Ok && note.append_text("an item\ttabbed\xE2\x80\xA8" "broken", plain_style) == wordprocessor::Status::Ok &&
        note.append_paragraph(plain_style, wordprocessor::ParagraphStyle()) == wordprocessor::Status::Ok && note.append_text("last", plain_style) == wordprocessor::Status::Ok);
  String rtf(a), before(a), after(a);
  CHECK(write_rtf_fragment(note, &rtf));
  Document again(a);
  List<Link> note_links(a);
  RichTextStyle kept;
  kept.keep_sizes = true;
  kept.size = TextStyle::kDefaultSize;
  kept.family = wordprocessor::FontFamily::Sans;
  RichTextSink reader(&again, &note_links, kept);
  CHECK(read_markup(a, rtf.view(), MarkupKind::Rtf, reader));
  CHECK(note.text(&before) && again.text(&after) && before.view().equals(after.view()) && again.paragraph_count() == 4);
  if (again.paragraph_count() == 4) {
    CHECK(again.paragraph(1).style().alignment == wordprocessor::Alignment::Center && again.paragraph(2).style().list == wordprocessor::ListKind::Bullet &&
          again.paragraph(2).style().left_indent == 360 && again.paragraph(3).style() == wordprocessor::ParagraphStyle());
    CHECK(again.paragraph(0).runs().size() == 2 && again.paragraph(0).runs()[1].style.flags == bold.flags && again.paragraph(1).runs()[0].style.size == 30);
  }
}

// ------------------------------------------------------------------------------------------------------------------------ Modules

void execute(SqliteConnection& c, const std::string& sql) {
  if (c.execute(sv(sql)) == DbStatus::Ok) return;
  printf("FAILED: %s: %s\n", sql.c_str(), c.last_error().message.c_str());
  ++g_failed;
}

struct World {
  TestAllocator& a;
  filesystem::RamFileSystem files;
  FileRegistry registry;
  explicit World(TestAllocator& a) : a(a), files(a), registry(a) { CHECK(files.create_directory("/m") == filesystem::Status::Ok); }

  void make(const std::string& name, const std::vector<std::string>& statements) {
    SqliteConnection c(a, registry, &files, 1 << 20);
    CHECK(c.open(sv("/m/" + name), true) == DbStatus::Ok);
    for (const std::string& s : statements) execute(c, s);
  }
  std::string bytes(const std::string& path) {
    UniquePointer<filesystem::IFile> f;
    if (files.open_file(sv(path), filesystem::OpenMode::Read, &f) != filesystem::Status::Ok) return "";
    std::string out(f->size(), '\0');
    uint64_t got = 0;
    CHECK(f->read(0, ByteView(reinterpret_cast<uint8_t*>(out.data()), out.size()), &got) == filesystem::Status::Ok && got == out.size());
    return out;
  }
  void put(const std::string& path, const std::string& data) {
    UniquePointer<filesystem::IFile> f;
    uint64_t done = 0;
    CHECK(files.open_file(sv(path), filesystem::OpenMode::CreateTruncate, &f) == filesystem::Status::Ok);
    if (f && !data.empty()) CHECK(f->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(data.data()), data.size()), &done) == filesystem::Status::Ok);
  }
  ModuleStatus status_of(const std::string& name) {
    Module m(a, registry, files);
    return m.open(sv("/m/" + name));
  }
};

using bible_test::make_modules;

// --- SWORD modules of CrossWire, made here as CrossWire publishes them: a .zip with mods.d/<name>.conf and modules/...

std::string u32le(uint32_t v) {
  std::string s(4, '\0');
  for (int i = 0; i < 4; ++i) s[static_cast<size_t>(i)] = static_cast<char>(v >> (8 * i));
  return s;
}
std::string u16le(uint16_t v) {
  std::string s(2, '\0');
  s[0] = static_cast<char>(v);
  s[1] = static_cast<char>(v >> 8);
  return s;
}
std::string zlib_block(TestAllocator& a, const std::string& data) {
  ByteBuffer out(a);
  if (!media::deflate(ConstByteView(reinterpret_cast<const uint8_t*>(data.data()), data.size()), &out, 6, a)) return "";
  return std::string(reinterpret_cast<const char*>(out.view().data()), out.size());
}
std::string make_zip(TestAllocator& a, const std::vector<std::pair<std::string, std::string>>& members) {
  ByteBuffer out(a);
  media::ZipWriter zip(a, &out);
  for (const auto& m : members)
    if (!zip.add(sv(m.first), ConstByteView(reinterpret_cast<const uint8_t*>(m.second.data()), m.second.size()))) return "";
  return zip.finish() ? std::string(reinterpret_cast<const char*>(out.view().data()), out.size()) : "";
}
const char* const kSwordGen1 = "<w lemma=\"strong:H07225\">In the beginning</w> <w lemma=\"strong:H0430\">God</w> <w lemma=\"strong:H01254\" morph=\"strongMorph:TH8804\">created</w> the heaven and the earth.";
const char* const kSwordGen2 = "<w lemma=\"strong:H0776\">And the earth</w> <transChange type=\"added\">was</transChange> without form.";
const char* const kSwordJohn = "<q who=\"Jesus\"><w lemma=\"strong:G2316\">For God</w> so loved the world</q><note type=\"study\">A note</note>";
const char* const kSwordGen1Text = "In the beginning[S:H07225=H07225] God[S:H0430=H0430] created[S:H01254=H01254]{^: }[M:TH8804=TH8804] the heaven and the earth.";
const char* const kSwordGen2Text = "And the earth[S:H0776=H0776]{i: was} without form.";
const char* const kSwordJohnText = "{r:For God}[S:G2316=G2316]{r: so loved the world}{^:A note}";

std::vector<std::string> sword_slots(std::vector<std::pair<uint32_t, std::string>> slots, uint32_t last) {
  std::vector<std::string> out(last + 1);
  for (auto& slot : slots) out[slot.first] = slot.second;
  return out;
}
std::pair<std::string, std::string> raw_testament(const std::vector<std::string>& texts, bool wide) {
  std::string index, data;
  for (const std::string& text : texts) {
    if (text.empty()) {
      index += wide ? u32le(0) + u32le(0) : u32le(0) + u16le(0);
      continue;
    }
    const uint32_t offset = static_cast<uint32_t>(data.size());
    data += text;
    data.push_back('\n');
    index += u32le(offset);
    index += wide ? u32le(static_cast<uint32_t>(text.size())) : u16le(static_cast<uint16_t>(text.size()));
  }
  return {index, data};
}
struct ZFiles {
  std::string zs, zv, zz;
};
ZFiles ztext_testament(TestAllocator& a, const std::vector<std::string>& texts, bool wide) {
  std::string block;
  std::vector<std::pair<uint32_t, uint32_t>> places(texts.size(), {0, 0});
  bool any = false;
  for (size_t i = 0; i < texts.size(); ++i) {
    if (texts[i].empty()) continue;
    places[i] = {static_cast<uint32_t>(block.size()), static_cast<uint32_t>(texts[i].size())};
    block += texts[i];
    any = true;
  }
  ZFiles f;
  if (any) {
    f.zz = zlib_block(a, block);
    f.zs = u32le(0) + u32le(static_cast<uint32_t>(f.zz.size())) + u32le(static_cast<uint32_t>(block.size()));
  }
  for (size_t i = 0; i < texts.size(); ++i) {
    if (texts[i].empty()) {
      f.zv += wide ? u32le(0) + u32le(0) + u32le(0) : u32le(0) + u32le(0) + u16le(0);
      continue;
    }
    f.zv += u32le(0) + u32le(places[i].first);
    f.zv += wide ? u32le(places[i].second) : u16le(static_cast<uint16_t>(places[i].second));
  }
  return f;
}
std::string make_raw_sword_zip(TestAllocator& a, bool wide = false, bool latin1 = false) {
  std::vector<std::string> old_texts = sword_slots({{4, kSwordGen1}, {5, kSwordGen2}}, 5);
  if (latin1) {
    std::string text = "caf";
    text.push_back(static_cast<char>(0xE9));
    old_texts = sword_slots({{4, text}}, 5);
  }
  const auto old_files = raw_testament(old_texts, wide);
  const auto new_files = raw_testament(sword_slots({{3068, kSwordJohn}}, 3068), wide);
  const std::string conf = std::string("[RawTest]\nDescription=Raw SWORD Bible\nAbbreviation=RSB\nDataPath=./modules/texts/rawtext/rawtest/\nModDrv=") + (wide ? "RawText4" : "RawText") +
                           (latin1 ? "\nEncoding=Latin-1\n" : "\nSourceType=OSIS\nEncoding=UTF-8\n") +
                           "Versification=KJV\nFeature=StrongsNumbers\nAbout=First line.\\parSecond line.\n";
  return make_zip(a, {{"mods.d/rawtest.conf", conf},
                      {"modules/texts/rawtext/rawtest/ot.vss", old_files.first},
                      {"modules/texts/rawtext/rawtest/ot", old_files.second},
                      {"modules/texts/rawtext/rawtest/nt.vss", new_files.first},
                      {"modules/texts/rawtext/rawtest/nt", new_files.second}});
}
std::string make_ztext_sword_zip(TestAllocator& a) {
  const ZFiles old_files = ztext_testament(a, sword_slots({{4, kSwordGen1}, {5, kSwordGen2}}, 5), false);
  const ZFiles new_files = ztext_testament(a, sword_slots({{3068, kSwordJohn}}, 3068), false);
  const std::string conf = "[ZipTest]\nDescription=ZIP SWORD Bible\nAbbreviation=ZSB\nDataPath=./modules/texts/ztext/ziptest/\nModDrv=zText\nSourceType=OSIS\nEncoding=UTF-8\n"
                           "CompressType=ZIP\nBlockType=BOOK\nVersification=KJV\nFeature=StrongsNumbers\nAbout=Zipped.\n";
  return make_zip(a, {{"mods.d/ziptest.conf", conf},
                      {"modules/texts/ztext/ziptest/ot.bzs", old_files.zs},
                      {"modules/texts/ztext/ziptest/ot.bzv", old_files.zv},
                      {"modules/texts/ztext/ziptest/ot.bzz", old_files.zz},
                      {"modules/texts/ztext/ziptest/nt.bzs", new_files.zs},
                      {"modules/texts/ztext/ziptest/nt.bzv", new_files.zv},
                      {"modules/texts/ztext/ziptest/nt.bzz", new_files.zz}});
}

void test_sword(TestAllocator& a) {
  World w(a);
  const std::string raw_zip = make_raw_sword_zip(a), zip_zip = make_ztext_sword_zip(a);
  CHECK(!raw_zip.empty() && !zip_zip.empty());
  w.put("/m/RawSword.zip", raw_zip);
  w.put("/m/ZipSword.zip", zip_zip);
  const auto check_bible = [&](const char* name, const char* title, bool strongs) {
    Module m(a, w.registry, w.files);
    CHECK(m.open(sv(std::string("/m/") + name)) == ModuleStatus::Ok && m.kind() == ModuleKind::Bible && m.markup() == MarkupKind::Osis);
    CHECK(m.details().title.view().equals(title) && m.details().strongs == strongs && !m.details().right_to_left);
    CHECK(m.load_contents() && m.chapter_count(1) == 50 && m.chapter_count(43) == 21 && m.chapter_count(66) == 22 && m.chapter_count(67) == 0 && m.chapter_count(0) == 0);
    List<VerseText> verses(a);
    CHECK(m.chapter(1, 1, &verses) && verses.count() == 2 && verses[0].verse == 1 && verses[1].verse == 2);
    if (verses.count() == 2) {
      Recorder r;
      CHECK(read_markup(a, verses[0].text.view(), m.markup(), r) && r.out == kSwordGen1Text);
      r.out.clear();
      CHECK(read_markup(a, verses[1].text.view(), m.markup(), r) && r.out == kSwordGen2Text);
    }
    CHECK(m.chapter(43, 3, &verses) && verses.count() == 1 && verses[0].verse == 16);
    if (verses.count() == 1) {
      Recorder r;
      CHECK(read_markup(a, verses[0].text.view(), m.markup(), r) && r.out == kSwordJohnText);
    }
    CHECK(m.chapter(1, 2, &verses) && verses.count() == 0 && m.chapter(2, 1, &verses) && verses.count() == 0 && m.chapter(99, 1, &verses) && verses.count() == 0);
    String out(a);
    bool found = true;
    List<Comment> comments(a);
    List<String> topics(a);
    CHECK(m.note(1, 1, "N1", &out) && out.empty() && m.entry("x", &out, &found) && !found && m.comments(Reference::to(1, 1, 1), &comments) && comments.count() == 0 && m.topics("", &topics) && topics.count() == 0);
    // A search reads the verses through the module.
    SearchQuery q(a);
    List<SearchHit> hits(a);
    CHECK(q.set("created", SearchMode::AllWords, true) && search_bible(a, m, q, 1, 66, 100, nullptr, &hits) == SearchStatus::Ok && hits.count() == 1 && hits[0].reference == Reference::to(1, 1, 1));
    hits.clear();
    CHECK(q.set("loved", SearchMode::AllWords, true) && search_bible(a, m, q, 1, 66, 100, nullptr, &hits) == SearchStatus::Ok && hits.count() == 1 && hits[0].reference == Reference::to(43, 3, 16));
  };
  check_bible("RawSword.zip", "Raw SWORD Bible", true);
  {
    Module m(a, w.registry, w.files);
    CHECK(m.open("/m/RawSword.zip") == ModuleStatus::Ok && m.details().abbreviation.view().equals("RSB") && m.details().information.view().equals("First line. Second line."));
  }
  check_bible("ZipSword.zip", "ZIP SWORD Bible", true);
  {
    Module m(a, w.registry, w.files);
    CHECK(m.open("/m/ZipSword.zip") == ModuleStatus::Ok && m.details().abbreviation.view().equals("ZSB") && m.details().information.view().equals("Zipped."));
  }
  // RawText4, with a text in Latin-1.
  w.put("/m/WideSword.zip", make_raw_sword_zip(a, true, true));
  {
    Module m(a, w.registry, w.files);
    List<VerseText> verses(a);
    CHECK(m.open("/m/WideSword.zip") == ModuleStatus::Ok && m.details().title.view().equals("Raw SWORD Bible"));
    CHECK(m.chapter(1, 1, &verses) && verses.count() == 1 && verses[0].text.view().equals("caf\xC3\xA9"));
    CHECK(m.chapter(43, 3, &verses) && verses.count() == 1 && verses[0].verse == 16);
  }
  // --- What is refused, and why
  const auto conf_zip = [&](const std::string& conf) { return make_zip(a, {{"mods.d/x.conf", conf}}); };
  w.put("/m/SwordLocked.zip", conf_zip("[X]\nModDrv=RawText\nDataPath=./modules/x/\nCipherKey=\n"));
  CHECK(w.status_of("SwordLocked.zip") == ModuleStatus::Locked);
  w.put("/m/SwordLzss.zip", conf_zip("[X]\nModDrv=zText\nCompressType=LZSS\nDataPath=./modules/x/\n"));
  w.put("/m/SwordVulgate.zip", conf_zip("[X]\nModDrv=RawText\nVersification=Vulgate\nDataPath=./modules/x/\n"));
  w.put("/m/SwordThml.zip", conf_zip("[X]\nModDrv=RawText\nSourceType=ThML\nDataPath=./modules/x/\n"));
  w.put("/m/SwordCom.zip", conf_zip("[X]\nModDrv=RawCom\nDataPath=./modules/x/\n"));
  w.put("/m/SwordBlock.zip", conf_zip("[X]\nModDrv=zText\nCompressType=ZIP\nBlockType=Milestone\nDataPath=./modules/x/\n"));
  for (const char* name : {"SwordLzss.zip", "SwordVulgate.zip", "SwordThml.zip", "SwordCom.zip", "SwordBlock.zip"}) CHECK(w.status_of(name) == ModuleStatus::Unsupported);
  w.put("/m/SwordNoConf.zip", make_zip(a, {{"readme.txt", "no module here"}}));
  CHECK(w.status_of("SwordNoConf.zip") == ModuleStatus::NotAModule);
  w.put("/m/SwordNoFiles.zip", conf_zip("[X]\nModDrv=RawText\nDataPath=./modules/x/\n"));
  CHECK(w.status_of("SwordNoFiles.zip") == ModuleStatus::Damaged);
  CHECK(w.status_of("SwordAbsent.zip") == ModuleStatus::NotFound);
  // One that is not a module at all, with a name that says nothing.
  w.put("/m/Random.zip", "PK\x03\x04 but not a zip archive");
  CHECK(w.status_of("Random.zip") == ModuleStatus::Damaged);
  CHECK(is_module_name("KJV.zip") && is_module_name("a.ZIP") && is_module_name("x/y.zip"));
  // --- In the library, as any other module
  Library library(a, w.registry, w.files);
  ModuleStatus why = ModuleStatus::Ok;
  CHECK(library.import("/m/RawSword.zip", nullptr, &why) == ImportStatus::Ok && library.finish_import("RawSword.zip"));
  CHECK(library.refresh() && library.count() == 1 && library.entry(0).file.view().equals("RawSword.zip") && library.entry(0).kind == ModuleKind::Bible &&
        library.entry(0).title.view().equals("Raw SWORD Bible"));
  UniquePointer<Module> opened = library.open("RawSword.zip", &why);
  List<VerseText> verses(a);
  CHECK(opened && why == ModuleStatus::Ok && opened->chapter(2, 1, &verses) && verses.count() == 0);
  CHECK(library.import("/m/SwordNoConf.zip", nullptr, &why) == ImportStatus::Unreadable && why == ModuleStatus::NotAModule);
  opened.reset();
  CHECK(library.remove("RawSword.zip") && library.refresh() && library.count() == 0);
}

void test_modules(TestAllocator& a) {
  World w(a);
  make_modules(w);
  {
    Module m(a, w.registry, w.files);
    CHECK(m.open("/m/KJV.bblx") == ModuleStatus::Ok && m.kind() == ModuleKind::Bible && m.markup() == MarkupKind::Rtf);
    CHECK(m.details().title.view().equals("King James Version") && m.details().abbreviation.view().equals("KJV") && m.details().strongs && !m.details().right_to_left);
    CHECK(m.load_contents() && m.chapter_count(1) == 2 && m.chapter_count(43) == 11 && m.chapter_count(2) == 0 && m.chapter_count(0) == 0 && m.chapter_count(99) == 0);
    List<VerseText> verses(a);
    CHECK(m.chapter(1, 1, &verses) && verses.count() == 2 && verses[0].verse == 1 && verses[1].verse == 2 && verses[0].text.view().starts_with("In the"));
    CHECK(m.chapter(43, 3, &verses) && verses.count() == 1 && m.chapter(2, 1, &verses) && verses.count() == 0);
    String out(a);
    bool found = true;
    List<Comment> comments(a);
    List<String> topics(a);
    CHECK(m.note(1, 1, "N1", &out) && out.empty() && m.entry("x", &out, &found) && !found && m.comments(Reference::to(1, 1, 1), &comments) && comments.count() == 0 && m.topics("", &topics) && topics.count() == 0);
    CHECK(m.devotion(1, 1, &out) && out.empty());
  }
  {
    Module m(a, w.registry, w.files);
    String out(a);
    CHECK(m.open("/m/New.bbli") == ModuleStatus::Ok && m.kind() == ModuleKind::Bible && m.markup() == MarkupKind::Html && m.details().right_to_left && m.details().title.view().equals("A New Bible"));
    CHECK(m.note(43, 1, "N1", &out) && out.view().equals("Or <i>Logos</i>") && m.note(43, 1, "N2", &out) && out.empty());
    // The same object reads another module.
    CHECK(m.open("/m/Daily.devx") == ModuleStatus::Ok && m.kind() == ModuleKind::Devotions && m.details().title.view().equals("Daily"));
    CHECK(m.devotion(12, 25, &out) && out.view().equals("Glad tidings") && m.devotion(2, 29, &out) && out.view().equals("Morning\\par\\par Evening") && m.devotion(1, 1, &out) && out.empty());
  }
  {
    Module m(a, w.registry, w.files);
    List<Comment> c(a);
    CHECK(m.open("/m/Henry.cmtx") == ModuleStatus::Ok && m.kind() == ModuleKind::Commentary);
    CHECK(m.comments(Reference::to(1, 1, 1), &c) && c.count() == 4 && c[0].text.view().equals("On the first verses") && c[0].reference == (Reference{1, 1, 1, 1, 2}) && c[1].text.view().equals("Also the chapter") &&
          c[2].text.view().equals("On chapter one") && c[3].text.view().equals("On Genesis") && c[3].reference.chapter == 0);
    CHECK(m.comments(Reference::to(1, 1, 2), &c) && c.count() == 5 && c[1].text.view().equals("On one verse") && c[1].reference == Reference::to(1, 1, 2));
    CHECK(m.comments(Reference::to(1, 2, 2), &c) && c.count() == 2 && c[0].text.view().equals("Over the end") && c[0].reference == (Reference{1, 1, 31, 2, 3}));
    CHECK(m.comments(Reference::to(1, 2, 4), &c) && c.count() == 1 && m.comments(Reference::to(1, 1), &c) && c.count() == 3 && m.comments(Reference::to(5, 1, 1), &c) && c.count() == 0);
    CHECK(m.open("/m/New.cmti") == ModuleStatus::Ok && m.markup() == MarkupKind::Html && m.comments(Reference::to(43, 3, 16), &c) && c.count() == 2);
  }
  {
    Module m(a, w.registry, w.files);
    List<String> t(a);
    String out(a);
    bool found = false;
    CHECK(m.open("/m/Strong.dctx") == ModuleStatus::Ok && m.kind() == ModuleKind::Dictionary && m.details().strongs);
    CHECK(m.topics("", &t) && t.count() == 5 && t[0].view().equals("100%_sure") && t[1].view().equals("Aaron") && m.topics("g", &t) && t.count() == 2 && m.topics("100%_", &t) && t.count() == 1 && m.topics("10_", &t) &&
          t.count() == 0);
    CHECK(m.entry("G25", &out, &found) && found && out.view().equals("agapao") && m.entry("G00025", &out, &found) && found && m.entry("H0430", &out, &found) && found && out.view().equals("elohim"));
    CHECK(m.entry("aaron", &out, &found) && found && out.view().equals("a priest") && m.entry("Moses", &out, &found) && !found && out.empty());
    CHECK(m.open("/m/Book.topi") == ModuleStatus::Ok && m.kind() == ModuleKind::Topics && m.markup() == MarkupKind::Html && m.topics("", &t) && t.count() == 2 && t[0].view().equals("Second"));
    CHECK(m.open("/m/Odd.refi") == ModuleStatus::Ok && m.kind() == ModuleKind::Topics);   // (an unknown layout: the first column leads to the last)
    CHECK(m.topics("", &t) && t.count() == 1 && m.entry(t[0].view(), &out, &found) && found && out.view().equals("<p>p</p>"));
  }
  // --- What cannot be read, and why
  CHECK(w.status_of("none.bblx") == ModuleStatus::NotFound);
  w.make("Plain.bblx", {"CREATE TABLE Accounts (A INT, B TEXT)"});
  CHECK(w.status_of("Plain.bblx") == ModuleStatus::NotAModule);
  w.make("Licence.bblx", {"CREATE TABLE Bible (Book INT, Chapter INT, Verse INT, Scripture TEXT)", "INSERT INTO Bible VALUES (1, 1, 1, 'x')", "CREATE TABLE sqliteplus_license (x)"});
  CHECK(w.status_of("Licence.bblx") == ModuleStatus::Locked);
  w.make("Column.bblx", {"CREATE TABLE Bible (Book INT, Chapter INT, Verse INT, Scripture TEXT)", "CREATE TABLE Details (Title TEXT, Encryption INT)", "INSERT INTO Details VALUES ('t', 1)"});
  CHECK(w.status_of("Column.bblx") == ModuleStatus::Locked);
  w.make("Cipher.bblx", {"CREATE TABLE Bible (Book INT, Chapter INT, Verse INT, Scripture BLOB)", "INSERT INTO Bible VALUES (1, 1, 1, x'0001020304050607A0B0C0D00E0F10111213')"});
  CHECK(w.status_of("Cipher.bblx") == ModuleStatus::Locked);
  w.put("/m/Old.bbl", std::string("\0\1\0\0Standard Jet DB\0", 20) + std::string(100, 'x'));
  CHECK(w.status_of("Old.bbl") == ModuleStatus::OldFormat);
  w.put("/m/Packed.refx", "some bytes that are not a database at all");
  CHECK(w.status_of("Packed.refx") == ModuleStatus::Compressed);
  w.put("/m/Bytes.bblx", "some bytes that are not a database at all");
  w.put("/m/Empty.bblx", "");
  CHECK(w.status_of("Bytes.bblx") == ModuleStatus::Damaged && w.status_of("Empty.bblx") == ModuleStatus::Damaged);
  for (int s = 0; s <= static_cast<int>(ModuleStatus::OutOfMemory); ++s) CHECK(module_status_text(static_cast<ModuleStatus>(s))[0] != 0);
  CHECK(is_module_name("a.BBLX") && is_module_name("a.b.cmti") && is_module_name("x.bbl") && !is_module_name("x.top") && !is_module_name("x.txt") && !is_module_name("bblx") && !is_module_name("x.bblz"));
}

// ---------------------------------------------------------------------------------------------------------------------- Downloads

struct FakeNetwork final : maps::IMapNetwork {
  struct Page {
    std::string url, body;
    uint32_t status = 200;
  };
  std::vector<Page> pages;
  std::string file_url, file_body, error = "connection lost";
  size_t fail_at = 0, chunk = 4096;
  bool fetch(StringView url, uint64_t max_bytes, String* body, uint32_t* status) override {
    *status = 0;
    for (const Page& page : pages) {
      if (!url.equals(sv(page.url))) continue;
      *status = page.status;
      if (page.status != 200 || page.body.size() > max_bytes) return page.status == 200 ? false : body->assign(StringView());
      return body->assign(sv(page.body));
    }
    *status = 404;
    return body->assign(StringView());
  }
  bool download(StringView url, uint64_t offset, uint64_t bytes, uint64_t* start, Sink sink, void* context, const bool* cancel) override {
    if (!url.equals(sv(file_url)) || offset > file_body.size()) {
      error = "not found";
      return false;
    }
    if (start) *start = offset;
    size_t end = file_body.size();
    if (bytes && offset + bytes < end) end = static_cast<size_t>(offset + bytes);
    if (fail_at && fail_at < end) end = fail_at;
    while (offset < end) {
      if (cancel && *cancel) {
        error = "stopped";
        return false;
      }
      const size_t n = end - offset < chunk ? end - offset : chunk;
      if (!sink(context, ConstByteView(reinterpret_cast<const uint8_t*>(file_body.data() + offset), n))) return false;
      offset += n;
    }
    if (fail_at) {
      error = "the connection was lost";
      return false;
    }
    return true;
  }
  StringView last_error() const override { return sv(error); }
};

std::string tar_header(const std::string& name, const std::string& data, char type) {
  std::string h(512, '\0');
  const size_t name_len = name.size() < 99 ? name.size() : 99;
  for (size_t i = 0; i < name_len; ++i) h[i] = name[i];
  const auto octal = [&](size_t at, size_t len, uint64_t value) {
    for (size_t i = 0; i < len; ++i) h[at + i] = '0';
    h[at + len - 1] = '\0';
    for (size_t i = len - 1; i > 0 && value; --i) {
      h[at + i - 1] = static_cast<char>('0' + value % 8);
      value /= 8;
    }
  };
  octal(100, 8, 0644);
  octal(108, 8, 0);
  octal(116, 8, 0);
  octal(124, 12, data.size());
  octal(136, 12, 0);
  h[156] = type;
  const char magic[] = "ustar";
  for (size_t i = 0; i < 5; ++i) h[257 + i] = magic[i];
  h[263] = '0';
  h[264] = '0';
  for (size_t i = 148; i < 156; ++i) h[i] = ' ';
  unsigned sum = 0;
  for (unsigned char c : h) sum += c;
  for (size_t i = 0; i < 6; ++i) h[148 + 5 - i] = static_cast<char>('0' + ((sum >> (3 * i)) & 7));
  h[154] = '\0';
  h[155] = ' ';
  std::string out = h;
  out += data;
  const size_t pad = (512 - (data.size() % 512)) % 512;
  out.append(pad, '\0');
  return out;
}

std::string make_tar(const std::vector<std::pair<std::string, std::string>>& files, bool directory = true) {
  std::string out;
  if (directory) out += tar_header("mods.d/", "", '5');
  for (const auto& file : files) out += tar_header("mods.d/" + file.first + ".conf", file.second, '0');
  out.append(1024, '\0');
  return out;
}

std::string make_gzip(TestAllocator& a, const std::string& plain) {
  ByteBuffer raw(a);
  if (!media::deflate(ConstByteView(reinterpret_cast<const uint8_t*>(plain.data()), plain.size()), &raw, 6, a, true)) return "";
  std::string out("\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\x03", 10);
  const ConstByteView bytes = raw.view();
  out.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  out += u32le(media::crc32(ConstByteView(reinterpret_cast<const uint8_t*>(plain.data()), plain.size())));
  out += u32le(static_cast<uint32_t>(plain.size()));
  return out;
}

const std::string kZipIndexHtml =
    "<!DOCTYPE HTML><html><head><title>Index</title></head><body><table>\n"
    "<tr><td><img alt=\"[   ]\"></td><td><a href=\"ASV.zip\">ASV.zip</a></td><td align=\"right\">2021-03-01 12:17  </td><td align=\"right\">1.0M</td><td>&nbsp;</td></tr>\n"
    "<tr><td><img alt=\"[   ]\"></td><td><a href=\"KJV.zip\">KJV.zip</a></td><td align=\"right\">2023-07-19 04:53  </td><td align=\"right\">2.5M</td><td>&nbsp;</td></tr>\n"
    "<tr><td><a href=\"Locked.zip\">Locked.zip</a></td><td align=\"right\">2020-01-01 00:00  </td><td align=\"right\"> 20 </td><td>&nbsp;</td></tr>\n"
    "<tr><td><a href=\"LZSS.zip\">LZSS.zip</a></td><td align=\"right\">2020-01-01 00:00  </td><td align=\"right\"> 20 </td><td>&nbsp;</td></tr>\n"
    "<tr><td><a href=\"Com.zip\">Com.zip</a></td><td align=\"right\">2020-01-01 00:00  </td><td align=\"right\"> 20 </td><td>&nbsp;</td></tr>\n"
    "<tr><td><a href=\"Vulgate.zip\">Vulgate.zip</a></td><td align=\"right\">2020-01-01 00:00  </td><td align=\"right\"> 20 </td><td>&nbsp;</td></tr>\n"
    "<tr><td><a href=\"Thml.zip\">Thml.zip</a></td><td align=\"right\">2020-01-01 00:00  </td><td align=\"right\"> 20 </td><td>&nbsp;</td></tr>\n"
    "<tr><td><a href=\"Enc.zip\">Enc.zip</a></td><td align=\"right\">2020-01-01 00:00  </td><td align=\"right\"> 20 </td><td>&nbsp;</td></tr>\n"
    "<tr><td><a href=\"../\">Parent Directory</a></td></tr>\n"
    "</table></body></html>";

std::string make_conf_archive(TestAllocator& a, bool directory = true) {
  const std::vector<std::pair<std::string, std::string>> confs = {
      {"kjv", "[KJV]\nDescription=King James Version\nLang=en\nModDrv=zText\nCompressType=ZIP\nBlockType=BOOK\nSourceType=OSIS\nVersification=KJV\nVersion=3.1\nSwordVersionDate=2023-07-19\n"},
      {"asv", "[ASV]\nDescription=American Standard Version\nLang=en\nModDrv=RawText\nVersion=1.0\n"},
      {"locked", "[LOCKED]\nDescription=Locked Bible\nModDrv=RawText\nCipherKey=secret\n"},
      {"lzss", "[LZSS]\nDescription=LZSS Bible\nModDrv=zText\nCompressType=LZSS\n"},
      {"com", "[COM]\nDescription=Commentary\nModDrv=RawCom\n"},
      {"vulgate", "[VULGATE]\nDescription=Vulgate Bible\nModDrv=RawText\nVersification=Vulgate\n"},
      {"thml", "[THML]\nDescription=ThML Bible\nModDrv=RawText\nSourceType=ThML\n"},
      {"enc", "[ENC]\nDescription=Encoded Bible\nModDrv=RawText\nEncoding=GB2312\n"},
      {"missing", "[MISSING]\nDescription=No Zip Bible\nModDrv=RawText\n"},
  };
  return make_gzip(a, make_tar(confs, directory));
}

void test_downloads(TestAllocator& a) {
  World w(a);
  CHECK(is_readable_module("KJV.zip") && is_readable_module("new.ZIP") && !is_readable_module("notes.txt") && !is_readable_module("../KJV.zip") &&
        !is_readable_module("dir/KJV.zip") && !is_readable_module(".zip"));
  String url(a), bad(a);
  CHECK(repository_url("/ftpmirror/pub/sword/packages/rawzip/KJV.zip", &url) &&
        str(url.view()) == "https://www.crosswire.org/ftpmirror/pub/sword/packages/rawzip/KJV.zip" &&
        repository_url("https://example.com/a.zip", &url) && str(url.view()) == "https://example.com/a.zip" && !repository_url("files/x.zip", &bad));
  (void)str(kZipIndexUrl);

  const std::string archive = make_conf_archive(a);
  CHECK(!archive.empty());
  Offers offers(a);
  CHECK(parse_crosswire_catalog(a, sv(kZipIndexHtml), cb(archive), &offers) && offers.count() == 2);
  if (offers.count() == 2) {
    CHECK(offers[0]->title.view().equals("American Standard Version") && offers[0]->caption.view().equals("ASV") && offers[0]->language.view().equals("en") &&
          offers[0]->bytes == 1048576 && offers[0]->files.count() == 1 && offers[0]->files[0].name.view().equals("ASV.zip") &&
          offers[0]->files[0].url.view().equals("https://www.crosswire.org/ftpmirror/pub/sword/packages/rawzip/ASV.zip") && offers[0]->kind == ModuleKind::Bible);
    CHECK(offers[1]->title.view().equals("King James Version") && offers[1]->caption.view().equals("KJV") && offers[1]->bytes == 2621440 && offers[1]->version.view().equals("3.1") &&
          offers[1]->files.count() == 1 && offers[1]->files[0].name.view().equals("KJV.zip"));
  }
  // A module whose section name differs from its file name still belongs to its zip.
  {
    const std::string odd = make_gzip(a, make_tar({{"webster", "[Webster]\nDescription=Webster Bible\nModDrv=zText\nCompressType=ZIP\nBlockType=CHAPTER\nSourceType=OSIS\nEncoding=Latin-1\n"}}));
    Offers one(a);
    const std::string idx = "<tr><td><a href=\"WEBSTER.zip\">WEBSTER.zip</a></td><td align=\"right\"> 2020-01-01 00:00 </td><td align=\"right\">17K</td></tr>";
    CHECK(parse_crosswire_catalog(a, sv(idx), cb(odd), &one) && one.count() == 1 && one[0]->caption.view().equals("Webster") && one[0]->files[0].name.view().equals("WEBSTER.zip") && one[0]->bytes == 17 * 1024);
  }
  // Cut short and with bytes changed: no crash, no leak.
  for (size_t cut = 0; cut <= kZipIndexHtml.size(); cut += cut < 64 ? 1 : 13) {
    Offers out(a);
    (void)parse_crosswire_catalog(a, sv(kZipIndexHtml.substr(0, cut)), cb(archive), &out);
  }
  for (size_t cut = 0; cut <= archive.size(); cut += cut < 32 ? 1 : 7) {
    Offers out(a);
    (void)parse_crosswire_catalog(a, sv(kZipIndexHtml), cb(archive.substr(0, cut)), &out);
  }
  for (int i = 0; i < 220; ++i) {
    std::string html = kZipIndexHtml, gz = archive;
    if (i % 2) html[static_cast<size_t>(i * 37) % html.size()] ^= static_cast<char>(1u << (i % 8));
    else gz[static_cast<size_t>(i * 53) % gz.size()] ^= static_cast<char>(1u << (i % 8));
    Offers out(a);
    (void)parse_crosswire_catalog(a, sv(html), cb(gz), &out);
  }
  const std::string not_gzip("not gzip");
  CHECK(!parse_crosswire_catalog(a, sv(kZipIndexHtml), cb(not_gzip), &offers) && !parse_crosswire_catalog(a, "", cb(archive), &offers));

  // The catalog through a network.
  FakeNetwork net;
  net.pages.push_back({kZipIndexUrl, kZipIndexHtml, 200});
  net.pages.push_back({kConfigArchiveUrl, archive, 200});
  Downloader downloader(a, net, w.files);
  Offers catalog(a);
  String error(a);
  CHECK(downloader.catalog(nullptr, &catalog, &error) == DownloadStatus::Ok && error.empty() && catalog.count() == 2);
  {
    FakeNetwork bad_net;
    bad_net.pages.push_back({kZipIndexUrl, kZipIndexHtml, 403});
    bad_net.pages.push_back({kConfigArchiveUrl, archive, 200});
    Offers failed(a);
    String why(a);
    Downloader other(a, bad_net, w.files);
    CHECK(other.catalog(nullptr, &failed, &why) == DownloadStatus::Failed && str(why.view()).find("403") != std::string::npos && failed.count() == 0);
  }
  {
    bool stop = true;
    Offers stopped(a);
    String why(a);
    CHECK(downloader.catalog(&stop, &stopped, &why) == DownloadStatus::Stopped && stopped.count() == 0);
  }

  // A download: streamed into the staging file, checked as a module, and put in place.
  Library library(a, w.registry, w.files);
  const std::string body = make_raw_sword_zip(a);
  CHECK(!body.empty());
  net.file_url = std::string(kZipIndexUrl) + "RawSword.zip";
  net.file_body = body;
  ModuleFile file(a);
  CHECK(file.name.assign("RawSword.zip") && file.url.assign(sv(net.file_url)));
  file.bytes = body.size();
  struct Observed final : IDownloadObserver {
    uint32_t calls = 0;
    uint64_t last_done = 0;
    bool stop = false;
    bool on_downloaded(const DownloadProgress& progress) override {
      ++calls;
      last_done = progress.done;
      return !stop;
    }
  } observed;
  String staged(a), err(a);
  CHECK(library.staging_path("RawSword.zip", &staged) && str(staged.view()) == "/AppStore/Bible/Modules/RawSword.zip.adding");
  CHECK(downloader.fetch(file, staged.view(), 0, 1, nullptr, &observed, &err) == DownloadStatus::Ok && observed.calls > 0 && observed.last_done == body.size() && err.empty());
  CHECK(w.bytes(str(staged.view())) == body);
  ModuleStatus why = ModuleStatus::Ok;
  CHECK(library.finish_download("RawSword.zip", &why) == ImportStatus::Ok && why == ModuleStatus::Ok);
  CHECK(library.refresh() && library.count() == 1 && library.entry(0).file.view().equals("RawSword.zip") && library.entry(0).kind == ModuleKind::Bible);
  filesystem::DirectoryEntry entry;
  CHECK(w.files.stat(staged.view(), &entry) == filesystem::Status::NotFound && w.files.stat("/AppStore/Bible/Modules/RawSword.zip", &entry) == filesystem::Status::Ok);

  // A file that is not a module, cut short, stopped by the observer, and stopped before it starts.
  net.file_url = std::string(kZipIndexUrl) + "Bad.zip";
  net.file_body = "this is not a zip archive";
  CHECK(file.name.assign("Bad.zip") && file.url.assign(sv(net.file_url)) && library.staging_path("Bad.zip", &staged));
  CHECK(downloader.fetch(file, staged.view(), 0, 1, nullptr, nullptr, &err) == DownloadStatus::Ok && library.finish_download("Bad.zip", &why) == ImportStatus::Unreadable &&
        why != ModuleStatus::Ok && w.files.stat(staged.view(), &entry) == filesystem::Status::NotFound);
  net.file_url = std::string(kZipIndexUrl) + "Cut.zip";
  net.file_body = body.substr(0, body.size() / 2);
  net.fail_at = net.file_body.size() + 100;
  CHECK(file.name.assign("Cut.zip") && file.url.assign(sv(net.file_url)) && library.staging_path("Cut.zip", &staged));
  CHECK(downloader.fetch(file, staged.view(), 0, 1, nullptr, nullptr, &err) == DownloadStatus::Failed && !err.empty() &&
        w.files.stat(staged.view(), &entry) == filesystem::Status::NotFound);
  net.fail_at = 0;
  net.file_url = std::string(kZipIndexUrl) + "Stop.zip";
  net.file_body = body;
  CHECK(file.name.assign("Stop.zip") && file.url.assign(sv(net.file_url)) && library.staging_path("Stop.zip", &staged));
  observed.calls = 0;
  observed.stop = true;
  CHECK(downloader.fetch(file, staged.view(), 0, 1, nullptr, &observed, &err) == DownloadStatus::Stopped && observed.calls == 1 &&
        w.files.stat(staged.view(), &entry) == filesystem::Status::NotFound);
  bool cancelled = true;
  observed.calls = 0;
  observed.stop = false;
  CHECK(downloader.fetch(file, staged.view(), 0, 1, &cancelled, &observed, &err) == DownloadStatus::Stopped && observed.calls == 0);
  CHECK(!library.staging_path("../KJV.zip", &staged) && !library.staging_path("notes.txt", &staged));

}

// Reads everything a module can be asked for; what comes back does not matter, only that nothing breaks.
void exercise(World& w, StringView path) {
  Module m(w.a, w.registry, w.files);
  if (m.open(path) != ModuleStatus::Ok) return;
  (void)m.load_contents();
  Recorder sink;
  List<VerseText> verses(w.a);
  if (m.chapter(1, 1, &verses))
    for (const VerseText& v : verses.view()) (void)read_markup(w.a, v.text.view(), m.markup(), sink);
  List<Comment> comments(w.a);
  (void)m.comments(Reference::to(1, 1, 1), &comments);
  List<String> topics(w.a);
  String out(w.a);
  bool found = false;
  (void)m.topics("", &topics);
  (void)m.entry("G25", &out, &found);
  (void)m.devotion(2, 29, &out);
  (void)m.note(43, 1, "N1", &out);
}

void test_damage(TestAllocator& a) {
  World w(a);
  make_modules(w);
  uint32_t seed = 7;
  const auto next = [&] { return (seed = seed * 1664525u + 1013904223u) >> 8; };
  for (const char* name : {"KJV.bblx", "New.bbli", "Henry.cmtx", "Strong.dctx", "Daily.devx"}) {
    const std::string whole = w.bytes(std::string("/m/") + name);
    CHECK(whole.size() > 4096);
    const std::string path = std::string("/m/broken") + std::string(name).substr(std::string(name).rfind('.'));
    for (size_t cut = 0; cut < whole.size(); cut += cut < 200 ? 13 : 701) {
      w.put(path, whole.substr(0, cut));
      exercise(w, sv(path));
    }
    for (int i = 0; i < 400; ++i) {
      std::string bad = whole;
      const size_t at = i % 3 == 0 ? next() % 200 : next() % bad.size();
      bad[at] = static_cast<char>(bad[at] ^ (1 << (next() % 8)));
      w.put(path, bad);
      exercise(w, sv(path));
    }
  }
  // A SWORD module's zip, cut short and with single bits wrong.
  {
    const std::string whole = make_raw_sword_zip(a);
    for (size_t cut = 0; cut < whole.size(); cut += cut < 300 ? 37 : 313) {
      w.put("/m/brokensw.zip", whole.substr(0, cut));
      exercise(w, "/m/brokensw.zip");
    }
    for (int i = 0; i < 150; ++i) {
      std::string bad = whole;
      const size_t at = i % 3 == 0 ? next() % 300 : next() % bad.size();
      bad[at] = static_cast<char>(bad[at] ^ (1 << (next() % 8)));
      w.put("/m/brokensw.zip", bad);
      exercise(w, "/m/brokensw.zip");
    }
  }
  // Markup with bytes changed, dropped and doubled.
  const std::string pieces[3] = {"{\\rtf1{\\colortbl;\\red1\\green2\\blue3;}\\cf1\\b x\\'e9\\u8212?{\\super G2316} Gen_1:1-3\\par\\pard\\qc{\\*\\pn\\pnlvlblt}i}",
                                 "<p align=center><b>x</b> <num>G1</num><ref>Gen 1:1</ref><ul><li>a</ul><font color='#f00'>&amp;&#65;</font><not>N1</not></p>",
                                 "<q who='Jesus'><w lemma='strong:G2316' morph='robinson:N-NSM'>For God</w><note>a <rdg>x</rdg></note></q><milestone type='x-p'/><title>T</title>"};
  for (int kind = 0; kind < 3; ++kind) {
    for (size_t cut = 0; cut <= pieces[kind].size(); ++cut) (void)read(a, pieces[kind].substr(0, cut), static_cast<MarkupKind>(kind));
    for (int i = 0; i < 6000; ++i) {
      std::string bad = pieces[kind];
      for (uint32_t n = next() % 4 + 1; n != 0; --n) {
        const size_t at = next() % bad.size();
        if (next() % 3 == 0) bad.erase(at, next() % 5 + 1);
        else if (next() % 2 == 0) bad.insert(at, bad.substr(next() % bad.size(), next() % 12));
        else bad[at] = static_cast<char>(next());
        if (bad.empty()) bad = "x";
      }
      (void)read(a, bad, static_cast<MarkupKind>(kind));
    }
  }
}

// ------------------------------------------------------------------------------------------------------------------------- Search

void test_search(TestAllocator& a) {
  const auto folded = [&](const char* text) {
    String out(a);
    CHECK(fold_text(text, &out));
    return str(out.view());
  };
  CHECK(folded("In the  Beginning, God's \xE2\x80\x9CWord\xE2\x80\x9D") == " in the beginning gods word " && folded("") == " " && folded("--") == " ");
  CHECK(folded("\xE1\xBC\x98\xCE\xBD \xE1\xBC\x80\xCF\x81\xCF\x87\xE1\xBF\x87") == " \xCE\xB5\xCE\xBD \xCE\xB1\xCF\x81\xCF\x87\xCE\xB7 ");                      // En arche, with and without
  CHECK(folded("\xD7\x91\xD6\xBC\xD6\xB0\xD7\xA8\xD6\xB5\xD7\x90") == " \xD7\x91\xD7\xA8\xD7\x90 " && folded("\xC3\x89t\xC3\xA9") == " ete ");

  World w(a);
  make_modules(w);
  Module m(a, w.registry, w.files);
  CHECK(m.open("/m/KJV.bblx") == ModuleStatus::Ok);
  const auto found = [&](const char* text, SearchMode mode, bool whole, uint32_t first = 1, uint32_t last = 66) {
    SearchQuery q(a);
    List<SearchHit> hits(a);
    CHECK(q.set(text, mode, whole) && search_bible(a, m, q, first, last, 100, nullptr, &hits) == SearchStatus::Ok);
    std::string out;
    for (const SearchHit& h : hits.view()) out += std::to_string(h.reference.book) + "." + std::to_string(h.reference.chapter) + "." + std::to_string(h.reference.verse) + " ";
    return out;
  };
  CHECK(found("god", SearchMode::AllWords, true) == "1.1.1 43.3.16 " && found("god created", SearchMode::AllWords, true) == "1.1.1 " && found("heaven", SearchMode::AllWords, true).empty() &&
        found("heaven", SearchMode::AllWords, false) == "1.2.1 ");
  CHECK(found("wept world", SearchMode::AnyWord, true) == "43.3.16 43.11.35 " && found("the beginning", SearchMode::Phrase, true) == "1.1.1 " && found("beginning the", SearchMode::Phrase, true).empty());
  CHECK(found("G25", SearchMode::AllWords, true) == "43.3.16 " && found("g0025 God", SearchMode::AllWords, true) == "43.3.16 " && found("H430 G25", SearchMode::AnyWord, true) == "1.1.1 43.3.16 " &&
        found("G25 earth", SearchMode::AllWords, true).empty());
  CHECK(found("god", SearchMode::AllWords, true, 40, 66) == "43.3.16 " && found("", SearchMode::AllWords, true).empty() && found(" ,. ", SearchMode::Phrase, false).empty());
  {
    SearchQuery q(a);
    List<SearchHit> hits(a);
    CHECK(q.set("god", SearchMode::AllWords, true) && search_bible(a, m, q, 1, 66, 1, nullptr, &hits) == SearchStatus::TooMany && hits.count() == 1 && hits[0].text.view().equals("In the beginning God created"));
    struct Stop final : ISearchObserver {
      bool on_book(uint32_t book, uint64_t) override { return book < 3; }
    } stop;
    hits.clear();
    CHECK(search_bible(a, m, q, 1, 66, 10, &stop, &hits) == SearchStatus::Stopped && hits.count() == 1);
  }
}

// ------------------------------------------------------------------------------------------------------------------------ Library

void test_library(TestAllocator& a) {
  World w(a);
  make_modules(w);
  Library library(a, w.registry, w.files);
  CHECK(library.refresh() && library.count() == 0);
  ModuleStatus why = ModuleStatus::Ok;
  const auto add = [&](const char* name) {
    const ImportStatus s = library.import(sv(std::string("/m/") + name), nullptr, &why);
    return s == ImportStatus::Ok && library.finish_import(name);
  };
  CHECK(add("New.bbli") && add("KJV.bblx") && add("Strong.dctx") && add("Henry.cmtx") && library.refresh() && library.count() == 4);
  CHECK(library.entry(0).title.view().equals("A New Bible") && library.entry(0).right_to_left && library.entry(1).title.view().equals("King James Version") && library.entry(2).kind == ModuleKind::Commentary &&
        library.entry(3).kind == ModuleKind::Dictionary);
  CHECK(w.bytes("/AppStore/Bible/Modules/KJV.bblx") == w.bytes("/m/KJV.bblx"));
  CHECK(add("KJV.bblx") && library.refresh() && library.count() == 4);   // (over the one that is there)
  CHECK(library.find("kjv.BBLX") && !library.find("other.bblx"));
  UniquePointer<Module> m = library.open("KJV.bblx", &why);
  CHECK(m && why == ModuleStatus::Ok && m->kind() == ModuleKind::Bible);
  m = UniquePointer<Module>();
  CHECK(!library.open("other.bblx", &why) && why == ModuleStatus::NotFound);
  w.put("/m/Bytes.bblx", "not a database");
  CHECK(library.import("/m/Bytes.bblx", nullptr, &why) == ImportStatus::Unreadable && why == ModuleStatus::Damaged && library.import("/m/none.bblx", nullptr, &why) == ImportStatus::Unreadable &&
        why == ModuleStatus::NotFound);
  struct Stop final : IImportObserver {
    bool on_copied(uint64_t, uint64_t) override { return false; }
  } stop;
  CHECK(library.import("/m/Daily.devx", &stop, &why) == ImportStatus::Stopped && !library.finish_import("Daily.devx"));
  CHECK(library.import("/m/Daily.devx", nullptr, &why) == ImportStatus::Ok);
  library.abandon_import("Daily.devx");
  CHECK(library.refresh() && library.count() == 4 && !library.finish_import("Daily.devx"));
  CHECK(!library.remove("../settings.txt") && !library.remove("") && library.remove("KJV.bblx") && !library.remove("KJV.bblx") && library.refresh() && library.count() == 3);

  // --- Study notes
  {
    StudyNotes notes(a, w.registry, w.files);
    String text(a);
    List<uint16_t> noted(a);
    CHECK(!notes.read(Reference::to(1, 1, 1), &text) && notes.open() && notes.open() && notes.read(Reference::to(1, 1, 1), &text) && text.empty());
    CHECK(notes.write(Reference::to(1, 1, 3), "Let there be") && notes.write(Reference::to(1, 1, 1), "first") && notes.write(Reference::to(1, 1, 1), "second") && notes.write(Reference::to(1, 1), "chapter") &&
          notes.write(Reference::to(1, 2, 5), "elsewhere"));
    CHECK(notes.read(Reference::to(1, 1, 1), &text) && text.view().equals("second") && notes.read(Reference::to(1, 1), &text) && text.view().equals("chapter"));
    CHECK(notes.noted_verses(1, 1, &noted) && noted.count() == 3 && noted[0] == 0 && noted[1] == 1 && noted[2] == 3);
    CHECK(notes.write(Reference::to(1, 1, 1), "") && notes.noted_verses(1, 1, &noted) && noted.count() == 2);
  }
  {
    // They are a commentary like any other.
    Module m2(a, w.registry, w.files);
    List<Comment> c(a);
    CHECK(m2.open(filesystem::layout::kBibleNotes) == ModuleStatus::Ok && m2.kind() == ModuleKind::Commentary && m2.details().title.view().equals("Study Notes") && m2.comments(Reference::to(1, 1, 3), &c) &&
          c.count() == 2 && c[0].text.view().equals("Let there be"));
  }

  // --- Settings
  Settings s(a), t(a);
  s.zoom = 150;
  s.place = Reference::to(43, 3, 16);
  s.strongs = false;
  CHECK(s.bible.assign("KJV.bblx") && s.save(a, w.files));
  t.load(a, w.files);
  CHECK(t.zoom == 150 && t.place == s.place && !t.strongs && t.notes && t.bible.view().equals("KJV.bblx") && t.commentary.empty());
  String text(a);
  CHECK(s.encode(&text));
  const std::string good = str(text.view());
  for (size_t cut = 0; cut <= good.size(); ++cut) {
    Settings u(a);
    (void)u.decode(sv(good.substr(0, cut)));
  }
  Settings u(a);
  CHECK(!u.decode("something else") && !u.decode("") &&
        u.decode("TheoryCraftOS Bible settings 1\r\nzoom\t9999\nplace\t300 1 1\nplace\t1 0 1\nbible\t../../x\nstrongs\tmaybe\njunk\n\t\t\nred\toff\r\n"));
  CHECK(u.zoom == 100 && u.place == Reference::to(1, 1, 1) && u.bible.empty() && u.strongs && !u.red_letters);
}

// Every allocation fails once: the call says so (or manages without), nothing leaks, and nothing breaks.
void test_out_of_memory(TestAllocator& a) {
  World w(a);
  make_modules(w);
  w.put("/m/RawSword.zip", make_raw_sword_zip(a));
  w.put("/m/ZipSword.zip", make_ztext_sword_zip(a));
  const auto starve = [&](const char* what, auto&& work) {
    bool finished = false;
    for (int64_t n = 0; n < 200000 && !finished; n += n < 400 ? 1 : 37) {
      const int64_t before = a.live;
      a.left = n;
      const bool ok = work();
      const bool ran_out = a.left == 0;
      a.left = -1;
      if (a.live > before + 64) {   // (the file system may keep what it made)
        printf("FAILED: %s leaks with %lld allocations\n", what, static_cast<long long>(n));
        ++g_failed;
        return;
      }
      finished = ok && !ran_out;
    }
    CHECK(finished);
  };
  starve("a Bible", [&] {
    Module m(a, w.registry, w.files);
    List<VerseText> verses(a);
    return m.open("/m/KJV.bblx") == ModuleStatus::Ok && m.load_contents() && m.chapter(1, 1, &verses) && verses.count() == 2;
  });
  starve("a commentary", [&] {
    Module m(a, w.registry, w.files);
    List<Comment> c(a);
    return m.open("/m/Henry.cmtx") == ModuleStatus::Ok && m.comments(Reference::to(1, 1, 1), &c) && c.count() == 4;
  });
  starve("a SWORD Bible", [&] {
    Module m(a, w.registry, w.files);
    List<VerseText> verses(a);
    return m.open("/m/RawSword.zip") == ModuleStatus::Ok && m.load_contents() && m.chapter(1, 1, &verses) && verses.count() == 2;
  });
  starve("a compressed SWORD Bible", [&] {
    Module m(a, w.registry, w.files);
    List<VerseText> verses(a);
    return m.open("/m/ZipSword.zip") == ModuleStatus::Ok && m.load_contents() && m.chapter(43, 3, &verses) && verses.count() == 1;
  });
  {
    const std::string archive = make_conf_archive(a);
    const std::string html = kZipIndexHtml;
    starve("a CrossWire catalog", [&] {
      Offers out(a);
      return parse_crosswire_catalog(a, sv(html), cb(archive), &out) && out.count() == 2;
    });
  }
  starve("markup", [&] {
    Document d(a);
    List<Link> links(a);
    if (d.reset() != wordprocessor::Status::Ok) return false;
    RichTextSink sink(&d, &links, RichTextStyle());
    return read_markup(a, "<p>a<num>G1</num> <ref>Gen 1:1</ref></p><ul><li>b</ul>", MarkupKind::Html, sink) && read_markup(a, "\\b x\\par {\\super G25}Gen_1:1\\'e9", MarkupKind::Rtf, sink) && links.count() == 4;
  });
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  TestAllocator a;
  test_references(a);
  test_rtf(a);
  test_html(a);
  test_osis(a);
  test_sinks(a);
  test_modules(a);
  test_sword(a);
  test_search(a);
  test_library(a);
  test_downloads(a);
  test_damage(a);
  test_out_of_memory(a);
  CHECK(a.live == 0);
  if (g_failed) {
    printf("BibleTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("BibleTest: all checks passed\n");
  return 0;
}
