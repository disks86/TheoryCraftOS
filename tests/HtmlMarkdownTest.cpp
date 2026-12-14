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

// Host test of the word processor's web page and Markdown files (src/WordProcessor/Html.cpp, Markdown.cpp): writing and reading back gives
// the same bytes and the same document; pages and Markdown written by others read into the right text and styles (AbiWord's HTML from
// tests/data/wordprocessor, Word's list paragraphs, CommonMark specification examples); our HTML as AbiWord reads it (its RTF of our page,
// kept in tests/data/wordprocessor); files cut short and with single bits wrong; every allocation failing in turn. Run with
// tests/run_host_tests.sh HtmlMarkdownTest (ASan and UBSan). `HtmlMarkdownTest dump <dir>` writes the sample as RTF, HTML and Markdown, for
// making the fixtures with AbiWord.

#include <stdio.h>
#include <stdlib.h>

#include <string>
#include <vector>

#include "WordProcessor/Document.hpp"
#include "WordProcessor/FormatCommon.hpp"
#include "WordProcessor/Html.hpp"
#include "WordProcessor/Markdown.hpp"
#include "WordProcessor/Rtf.hpp"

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
ConstByteView bytes_of(const std::string& s) { return ConstByteView(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

std::string read_file(const std::string& path) {
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return std::string();
  std::string s;
  char buffer[4096];
  size_t n;
  while ((n = fread(buffer, 1, sizeof buffer, f)) > 0) s.append(buffer, n);
  fclose(f);
  return s;
}

bool write_file(const std::string& path, const std::string& data) {
  FILE* f = fopen(path.c_str(), "wb");
  if (!f) return false;
  const bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
  fclose(f);
  return ok;
}

std::string data_dir() { return "tests/data"; }

const char* const kBreak = "\xE2\x80\xA8";

// The document as text, paragraphs on lines of their own: a paragraph's style first ("[pb ]" page break, "- " / "1. " list, "@<left>"
// left indent, "~<first>", "^<alignment>" for centre/right/justify, "ls<n>", "sa<n>"), then its runs with tags for what is set:
// <b> <i> <u> <s> <code> (Mono) <serif>, size as <sN> when not 22, colour as <#RRGGBB> when not black. A line break is shown as "|".
std::string describe(const Document& d) {
  std::string out;
  for (uint32_t p = 0; p < d.paragraph_count(); ++p) {
    const Paragraph& para = d.paragraph(p);
    const ParagraphStyle& s = para.style();
    if (p) out += '\n';
    if (s.page_break_before) out += "[pb] ";
    if (s.list == ListKind::Bullet) out += "- ";
    if (s.list == ListKind::Number) out += "1. ";
    if (s.left_indent) out += "@" + std::to_string(s.left_indent) + " ";
    if (s.first_indent) out += "~" + std::to_string(s.first_indent) + " ";
    if (s.alignment != Alignment::Left) out += "^" + std::to_string(static_cast<int>(s.alignment)) + " ";
    if (s.line_spacing != 100) out += "ls" + std::to_string(s.line_spacing) + " ";
    if (s.space_after) out += "sa" + std::to_string(s.space_after) + " ";
    uint32_t start = 0;
    for (const Run& run : para.runs()) {
      std::string open, close;
      auto tag = [&](const std::string& name, const std::string& end) {
        open += "<" + name + ">";
        close = "</" + end + ">" + close;
      };
      if (run.style.bold()) tag("b", "b");
      if (run.style.italic()) tag("i", "i");
      if (run.style.underline()) tag("u", "u");
      if (run.style.strike()) tag("s", "s");
      if (run.style.family == FontFamily::Mono) tag("code", "code");
      if (run.style.family == FontFamily::Serif) tag("serif", "serif");
      if (run.style.size != TextStyle::kDefaultSize) tag("s" + std::to_string(run.style.size), "s");
      if (run.style.color != 0xFF000000u) {
        char hex[16];
        snprintf(hex, sizeof hex, "#%06X", run.style.color & 0xFFFFFF);
        tag(hex, "#");
      }
      std::string text = str(para.text().substr(start, run.end - start));
      for (size_t at; (at = text.find(kBreak)) != std::string::npos;) text.replace(at, 3, "|");
      if (!text.empty()) out += open + text + close;
      start = run.end;
    }
  }
  return out;
}

bool same_document(const Document& a, const Document& b) {
  if (a.paragraph_count() != b.paragraph_count()) return false;
  for (uint32_t p = 0; p < a.paragraph_count(); ++p) {
    const Paragraph& x = a.paragraph(p);
    const Paragraph& y = b.paragraph(p);
    if (!(x.style() == y.style()) || x.text() != y.text() || x.runs().size() != y.runs().size()) return false;
    for (uint64_t r = 0; r < x.runs().size(); ++r)
      if (x.runs()[r].end != y.runs()[r].end || !(x.runs()[r].style == y.runs()[r].style)) return false;
  }
  return true;
}

TextStyle style_of(FontFamily family, uint16_t size, uint8_t flags = 0, uint32_t color = 0xFF000000u) {
  TextStyle style;
  style.family = family;
  style.size = size;
  style.flags = flags;
  style.color = color;
  return style;
}

ParagraphStyle paragraph_of(Alignment alignment = Alignment::Left, uint16_t left = 0, int16_t first = 0, ListKind list = ListKind::None) {
  ParagraphStyle style;
  style.alignment = alignment;
  style.left_indent = left;
  style.first_indent = first;
  style.list = list;
  return style;
}

// A paragraph made of (text, style) pieces.
void add(Document* d, bool first, const ParagraphStyle& paragraph, std::vector<std::pair<std::string, TextStyle>> pieces,
         const TextStyle& empty = TextStyle()) {
  if (!first) CHECK(d->append_paragraph(empty, paragraph) == Status::Ok);
  for (const auto& piece : pieces) CHECK(d->append_text(StringView(piece.first.data(), piece.first.size()), piece.second) == Status::Ok);
  d->set_last_paragraph_style(paragraph);
  d->set_last_empty_style(empty);
}

// Every property the model holds.
void build_rich(Document* d) {
  CHECK(d->reset() == Status::Ok);
  const TextStyle plain;
  // A heading (bold in a heading's size, centred).
  add(d, true, paragraph_of(Alignment::Center), {{"Sample <Title> & more", style_of(FontFamily::Sans, heading_size(1), TextStyle::kBold)}});
  {
    ParagraphStyle s = paragraph_of();
    s.line_spacing = 150;
    s.space_after = 120;
    add(d, false, s,
        {{"Plain ", plain},
         {"bold", style_of(FontFamily::Sans, 22, TextStyle::kBold)},
         {" italic", style_of(FontFamily::Sans, 22, TextStyle::kItalic)},
         {" under", style_of(FontFamily::Sans, 22, TextStyle::kUnderline)},
         {" strike", style_of(FontFamily::Sans, 22, TextStyle::kStrike)},
         {" serif 14", style_of(FontFamily::Serif, 28, 0, 0xFFC00000u)},
         {" mono 10.5", style_of(FontFamily::Mono, 21, 0, 0xFF0000FFu)},
         {" all of them", style_of(FontFamily::Serif, 24, TextStyle::kBold | TextStyle::kItalic | TextStyle::kUnderline | TextStyle::kStrike, 0xFF008000u)}});
  }
  add(d, false, paragraph_of(Alignment::Right, 1440, 360),
      {{std::string("Tab\there") + kBreak + "next line  two spaces \xC3\xA9 \xC3\xBC \xE4\xB8\xAD\xE6\x96\x87 \xF0\x9D\x84\x9E \xF0\x9F\x98\x80", plain}});
  {
    ParagraphStyle s = paragraph_of(Alignment::Justify, 720, -360);
    s.page_break_before = true;
    s.line_spacing = 50;
    s.space_after = 1440;
    add(d, false, s, {{"Justified after a page break, hanging", style_of(FontFamily::Serif, 12)}});
  }
  add(d, false, paragraph_of(Alignment::Left, 0, 0, ListKind::Bullet), {{"Bullet one", plain}});
  add(d, false, paragraph_of(Alignment::Left, 720, 0, ListKind::Bullet), {{"Bullet nested", style_of(FontFamily::Sans, 22, TextStyle::kItalic)}});
  add(d, false, paragraph_of(Alignment::Left, 0, 0, ListKind::Number), {{"Number one", plain}});
  add(d, false, paragraph_of(Alignment::Center, 0, 0, ListKind::Number), {{"Number two", plain}});
  add(d, false, paragraph_of(Alignment::Left, 720, 0, ListKind::Number), {{"Number nested", plain}});
  add(d, false, paragraph_of(Alignment::Left, 720, 0, ListKind::Number), {{"Number nested two", plain}});
  add(d, false, paragraph_of(Alignment::Left, 0, 0, ListKind::Number), {{"Number again (restarts)", plain}});
  add(d, false, paragraph_of(Alignment::Left, 1540, 0, ListKind::Bullet), {{"Deep bullet past a level", plain}});
  add(d, false, paragraph_of(), {}, style_of(FontFamily::Serif, 24, TextStyle::kBold));   // an empty paragraph
  {
    ParagraphStyle s = paragraph_of();
    s.line_spacing = 400;
    add(d, false, s, {{std::string("  lead and break") + kBreak, plain}});
  }
  add(d, false, paragraph_of(), {{std::string(kBreak) + kBreak, style_of(FontFamily::Mono, 20)}});
  add(d, false, paragraph_of(), {{"<b>not bold</b> & \"quotes\" 'single' \xC2\xA0nbsp", plain}});
  add(d, false, paragraph_of(), {{"Second heading", style_of(FontFamily::Serif, heading_size(2), TextStyle::kBold | TextStyle::kItalic)}});
  add(d, false, paragraph_of(), {{"Third heading", style_of(FontFamily::Sans, heading_size(3), TextStyle::kBold)}});
  add(d, false, paragraph_of(), {{"Big", style_of(FontFamily::Sans, 192)}, {"small", style_of(FontFamily::Sans, 12)}});
}

// What Markdown can say: the default font, bold, italic, underline, strikethrough and fixed pitch, headings, lists, block quotes, line
// breaks, page breaks, code blocks, empty paragraphs and items.
void build_markdown_sample(Document* d) {
  CHECK(d->reset() == Status::Ok);
  const TextStyle plain;
  const TextStyle mono = style_of(FontFamily::Mono, 22);
  add(d, true, paragraph_of(), {{"A heading with *stars*", style_of(FontFamily::Sans, heading_size(1), TextStyle::kBold)},
                                {" and italic", style_of(FontFamily::Sans, heading_size(1), TextStyle::kBold | TextStyle::kItalic)}});
  add(d, false, paragraph_of(),
      {{"Plain ", plain},
       {"bold", style_of(FontFamily::Sans, 22, TextStyle::kBold)},
       {" and ", plain},
       {"italic", style_of(FontFamily::Sans, 22, TextStyle::kItalic)},
       {", ", plain},
       {"both", style_of(FontFamily::Sans, 22, TextStyle::kBold | TextStyle::kItalic)},
       {" ", plain},
       {"struck", style_of(FontFamily::Sans, 22, TextStyle::kStrike)},
       {" ", plain},
       {"under", style_of(FontFamily::Sans, 22, TextStyle::kUnderline)},
       {" ", plain},
       {"code `x`", mono},
       {" adjacent", style_of(FontFamily::Sans, 22, TextStyle::kBold)},
       {"runs", style_of(FontFamily::Sans, 22, TextStyle::kItalic)},
       {" .punct.", style_of(FontFamily::Sans, 22, TextStyle::kBold)},
       {"after", plain},
       {" sp ", style_of(FontFamily::Sans, 22, TextStyle::kItalic | TextStyle::kStrike | TextStyle::kUnderline)},
       {"end", plain}});
  add(d, false, paragraph_of(),
      {{std::string("Markup: * _ ` ~ [x](y) <b> &amp; # \\ ! 1. - + > = |") + kBreak + "# not a heading" + kBreak + "- not a list" + kBreak +
            "1. not numbered" + kBreak + "  leading spaces\tand a tab " + kBreak + "===" + kBreak + "> quote? \xC3\xA9 \xF0\x9F\x98\x80 trailing  ",
        plain}});
  add(d, false, paragraph_of(Alignment::Left, 0, 0, ListKind::Bullet), {{"Bullet one", plain}});
  add(d, false, paragraph_of(Alignment::Left, 720, 0, ListKind::Bullet), {{"Bullet nested", plain}});
  add(d, false, paragraph_of(Alignment::Left, 720, 0, ListKind::Number), {{"Number in bullet", plain}});
  add(d, false, paragraph_of(Alignment::Left, 0, 0, ListKind::Bullet), {}, plain);   // an empty item
  add(d, false, paragraph_of(Alignment::Left, 360), {{std::string("More of the item") + kBreak + "on two lines", plain}});
  add(d, false, paragraph_of(Alignment::Left, 0, 0, ListKind::Number), {{"One", plain}});
  add(d, false, paragraph_of(Alignment::Left, 0, 0, ListKind::Number), {{"Two", plain}});
  add(d, false, paragraph_of(Alignment::Left, 720, 0, ListKind::Bullet), {{"Nested", plain}});
  add(d, false, paragraph_of(Alignment::Left, 0, 0, ListKind::Number), {{"One again", plain}});
  add(d, false, paragraph_of(Alignment::Left, 720), {{"Quoted", plain}});
  add(d, false, paragraph_of(Alignment::Left, 1440), {{std::string("Quoted twice") + kBreak + "- still text", plain}});
  add(d, false, paragraph_of(), {}, plain);   // an empty paragraph
  {
    ParagraphStyle s = paragraph_of();
    s.page_break_before = true;
    add(d, false, s, {{"After a page break", plain}});
  }
  add(d, false, paragraph_of(), {{"int main() {", mono}});
  add(d, false, paragraph_of(), {{"\treturn 0;   ```", mono}});
  add(d, false, paragraph_of(), {}, mono);
  add(d, false, paragraph_of(), {{"}", mono}});
  add(d, false, paragraph_of(), {{"Last ", plain}, {"line", style_of(FontFamily::Sans, 22, TextStyle::kBold)}, {kBreak, plain}});
}

std::string html_of(const Document& d) {
  String out(d.allocator());
  CHECK(write_html(d, &out) == Status::Ok);
  return str(out.view());
}

std::string markdown_of(const Document& d) {
  String out(d.allocator());
  CHECK(write_markdown(d, &out) == Status::Ok);
  return str(out.view());
}

std::string read_html_described(TestAllocator& a, const std::string& html) {
  Document d(a);
  const Status status = read_html(bytes_of(html), &d);
  CHECK(status == Status::Ok);
  return describe(d);
}

std::string md(TestAllocator& a, const std::string& markdown) {
  Document d(a);
  const Status status = read_markdown(bytes_of(markdown), &d);
  CHECK(status == Status::Ok);
  return describe(d);
}

#define EXPECT_EQ(actual, expected)                                                                   \
  do {                                                                                                \
    const std::string got_ = (actual), want_ = (expected);                                            \
    if (got_ != want_) {                                                                              \
      printf("FAILED line %d:\n  got:  [%s]\n  want: [%s]\n", __LINE__, got_.c_str(), want_.c_str()); \
      ++g_failed;                                                                                     \
    }                                                                                                 \
  } while (0)

// --- HTML ----------------------------------------------------------------------------------------------------------------------------

void test_html_round_trip(TestAllocator& a) {
  Document d(a);
  build_rich(&d);
  const std::string first = html_of(d);
  Document back(a);
  CHECK(read_html(bytes_of(first), &back) == Status::Ok);
  if (!same_document(d, back)) printf("  wrote:\n%s\n  read:\n%s\n", describe(d).c_str(), describe(back).c_str());
  CHECK(same_document(d, back));
  const std::string second = html_of(back);
  CHECK(first == second);
  CHECK(looks_like_html(bytes_of(first)));
  CHECK(first.find("<title>Sample &lt;Title&gt; &amp; more</title>") != std::string::npos);
  CHECK(first.find("<h1") != std::string::npos && first.find("<h2") != std::string::npos && first.find("<h3") != std::string::npos);
  CHECK(first.find("<ol>") != std::string::npos && first.find("<ul>") != std::string::npos);

  // An empty document.
  Document empty(a);
  CHECK(empty.reset() == Status::Ok);
  const std::string blank = html_of(empty);
  CHECK(blank.find("<title>Document</title>") != std::string::npos);
  Document blank_back(a);
  CHECK(read_html(bytes_of(blank), &blank_back) == Status::Ok && same_document(empty, blank_back));
}

void test_html_reading(TestAllocator& a) {
  // White space collapses as CSS says; <br> at the end of a block makes no line of its own.
  EXPECT_EQ(read_html_described(a, "<p>  a \n  b\t c  </p><p>x <b> y </b> z</p>"), "sa240 <serif><s24>a b c</s></serif>\n"
                                                                                   "sa240 <serif><s24>x </s></serif><b><serif><s24>y </s></serif></b><serif><s24>z</s></serif>");
  EXPECT_EQ(read_html_described(a, "<body style='font-family:Arial;font-size:11pt'><div>a<br></div><div>b<br><br></div><div><br></div><div></div><div>c</div>"),
            "a\nb|\n\nc");
  EXPECT_EQ(read_html_described(a, "<body style='font:11pt Arial'><pre>line1\n  line2\n\nline4\n</pre><p style='margin:0'>x</p>"),
            "<code>line1</code>\n<code>  line2</code>\n\n<code>line4</code>\nx");
  EXPECT_EQ(read_html_described(a, "<body style='font-size:11pt;font-family:sans-serif'><p style='white-space:pre-wrap;margin:0'>  two  spaces\tand\nline</p>"),
            "  two  spaces\tand|line");
  // Lists: kinds, nesting, an item's second paragraph, list-style-type.
  EXPECT_EQ(read_html_described(a, "<body style='font:11pt Arial'><ul><li>a<ul><li>b<ol><li>c</li></ol></li></ul></li><li><p style='margin:0'>d</p>"
                                   "<p style='margin:0'>more</p></li></ul><ol style='list-style-type:none'><li>none</li></ol>"
                                   "<ol type=a><li>alpha</li></ol><ul style='list-style:decimal'><li>dec</li></ul>"),
            "- a\n- @720 b\n1. @1440 c\n- d\n@360 more\nnone\n1. alpha\n1. dec");
  EXPECT_EQ(read_html_described(a, "<body style='font:11pt Arial'><blockquote style='margin-bottom:0'>q<blockquote>qq</blockquote></blockquote>"
                                   "<dl><dt>term</dt><dd>def</dd></dl>"),
            "@720 q\n@1440 qq\nterm\n@720 def");
  // Character styles from tags, <font> and the style attribute.
  EXPECT_EQ(read_html_described(a, "<body style='font:11pt Arial'><div><font face='Courier New' size=5 color=red>f</font><font size='-1'>s</font>"
                                   "<code>c</code><small>m</small><big>B</big><sub>u</sub><strike>x</strike><del>d</del><ins>i</ins><em>e</em>"
                                   "<strong>s</strong><tt>t</tt><kbd>k</kbd></div>"),
            "<code><s36><#FF0000>f</#></s></code><s20>s</s><code>c</code><s18>m</s><s26>B</s><s18>u</s><s>xd</s><u>i</u><i>e</i><b>s</b>"
            "<code>tk</code>");
  EXPECT_EQ(read_html_described(a, "<div style=\"font: italic bold 12pt/1.5 Georgia, serif\">g</div>"
                                   "<div style='font-family:\"Courier New\", monospace;font-size:x-large;color:rgb(255, 0, 0)'>r</div>"
                                   "<div style='font-size:150%;color:hsl(120, 100%, 25%) ; font-weight : 700'>h</div>"
                                   "<div style='font-size:2em;color:#abc;text-decoration:underline line-through'>e</div>"
                                   "<div style='font-size:smaller;color:REBECCAPURPLE;font-style:oblique 10deg'>p</div>"
                                   "<div style='color:red !important;COLOR:transparent;font-weight:bold'><span style='font-weight:normal'>n</span></div>"
                                   "<div style='font-size:10.5pt;color:#ff000080'>a</div><div style='font-size:12px'>x</div>"),
            "ls150 <b><i><serif><s24>g</s></serif></i></b>\n<code><s36><#FF0000>r</#></s></code>\n<b><serif><s36><#008000>h</#></s></serif></b>\n"
            "<u><s><serif><s48><#AABBCC>e</#></s></serif></s></u>\n<i><serif><s20><#663399>p</#></s></serif></i>\n<serif><s24><#FF0000>n</#></s></serif>\n"
            "<serif><s21><#FF0000>a</#></s></serif>\n<serif><s18>x</s></serif>");
  // Paragraph styles.
  EXPECT_EQ(read_html_described(a, "<body style='font:11pt Arial'><p style='text-align:center;margin:0 0 12pt 1in;text-indent:-0.25in;line-height:2'>c</p>"
                                   "<p align=right style='margin:0;line-height:22pt'>r</p><p style='text-align:justify;margin:0 0 0 50%;line-height:normal'>j</p>"
                                   "<center>ce</center><p style='page-break-before:always;margin:0'>pb</p><div style='page-break-after:always'>pa</div>"
                                   "<div>after</div><h2>head</h2><table><tr><th>t1</th><td>t2</td></tr></table>"),
            "@1440 ~-360 ^1 ls200 sa240 c\n^2 ls200 r\n@4680 ^3 j\n^1 ce\n[pb] pb\npa\n[pb] after\n<b><s28>head</s></b>\n^1 <b>t1</b>\nt2");
  // What is not shown is passed over.
  EXPECT_EQ(read_html_described(a, "<html><head><title>T</title><style>p{color:blue}</style><script>x=1</script></head><body style='font:11pt Arial'>"
                                   "<p style='margin:0'>a<script>no</script><span style='display:none'>no</span><span hidden>no</span><img alt=no>"
                                   "<input value=no><!-- no -->b</p><template><p>no</p></template><noscript>ns</noscript></body></html>"),
            "<#0000FF>ab</#>\nns");
  // A style sheet's simple rules (tag, .class, tag.class) apply; others are passed over.
  EXPECT_EQ(read_html_described(a, "<style><!-- @font-face{font-family:x} @media print{p{color:red}} body{font-family:Arial;font-size:11pt}"
                                   "p{margin:0} p.x{color:#00f} .y{font-weight:bold} div p{color:red} a:link{color:red} #id{color:red}"
                                   "/* comment */ P.Z , .w {font-style:italic} --></style><p class=x>x</p><p class='q y'>y</p><p class=Z>z</p><p class=w>w</p>"),
            "<#0000FF>x</#>\n<b>y</b>\n<i>z</i>\n<i>w</i>");
  // Character references and encodings.
  EXPECT_EQ(read_html_described(a, "<body style='font:11pt Arial'>&amp; &lt; &eacute; &#x1F600; &notin; &copy"), "& < \xC3\xA9 \xF0\x9F\x98\x80 \xE2\x88\x89 \xC2\xA9");
  EXPECT_EQ(read_html_described(a, "<meta charset=windows-1252><body style='font:11pt Arial'>caf\xE9 \x93q\x94"), "caf\xC3\xA9 \xE2\x80\x9Cq\xE2\x80\x9D");
  {
    const std::string page = "<body style='font:11pt Arial'>\xC3\xA9";
    std::string utf16 = "\xFF\xFE";
    for (size_t i = 0; i < page.size(); ++i) {
      if (static_cast<uint8_t>(page[i]) < 0x80) {
        utf16 += page[i];
        utf16 += '\0';
      }
    }
    utf16 += "\xE9";
    utf16 += '\0';
    EXPECT_EQ(read_html_described(a, utf16), "\xC3\xA9");
    CHECK(!looks_like_html(bytes_of(utf16)));
    CHECK(looks_like_html(bytes_of(std::string("\xFF\xFE<\0h\0t\0m\0l\0>\0", 14))));
  }
  // Word's list paragraphs (mso-list): the level from the style, the kind from the marker Word wrote out; Word's empty paragraph.
  EXPECT_EQ(read_html_described(a, "<style>p.MsoNormal, li.MsoNormal {margin:0in; font-size:11.0pt; font-family:\"Calibri\",sans-serif;}"
                                   "p.MsoListParagraph {margin:0in; margin-left:.5in; font-size:11.0pt; font-family:\"Calibri\",sans-serif;}</style>"
                                   "<p class=MsoListParagraph style='text-indent:-.25in;mso-list:l0 level1 lfo1'><![if !supportLists]>"
                                   "<span style='font-family:Symbol'><span style='mso-list:Ignore'>\xC2\xB7<span style='font:7.0pt \"Times New Roman\"'>"
                                   "&nbsp;&nbsp;&nbsp; </span></span></span><![endif]>Bullet</p>"
                                   "<p class=MsoListParagraph style='margin-left:1.0in;text-indent:-.25in;mso-list:l1 level2 lfo2'><![if !supportLists]>"
                                   "<span><span style='mso-list:Ignore'>a.<span style='font:7.0pt \"Times New Roman\"'>&nbsp;&nbsp; </span></span></span>"
                                   "<![endif]>Lettered</p><p class=MsoNormal><o:p>&nbsp;</o:p></p><p class=MsoNormal>After<o:p></o:p></p>"),
            "- Bullet\n1. @720 Lettered\n\nAfter");
  // Detection.
  CHECK(looks_like_html(bytes_of("<!DOCTYPE html><p>")));
  CHECK(looks_like_html(bytes_of("\xEF\xBB\xBF  \n<!doctype HTML PUBLIC>")));
  CHECK(looks_like_html(bytes_of("<html>")));
  CHECK(looks_like_html(bytes_of("<HTML lang=en>")));
  CHECK(looks_like_html(bytes_of("<?xml version=\"1.0\"?>\n<!DOCTYPE html PUBLIC \"-//W3C//DTD XHTML 1.0 Strict//EN\">")));
  CHECK(looks_like_html(bytes_of("<!-- saved -->\n<html>")));
  CHECK(!looks_like_html(bytes_of("<htmlx>")));
  CHECK(!looks_like_html(bytes_of("{\\rtf1")));
  CHECK(!looks_like_html(bytes_of("")));
  CHECK(!looks_like_html(bytes_of("# Markdown")));
  // Pages with no body text, and deep nesting.
  EXPECT_EQ(read_html_described(a, ""), "");
  EXPECT_EQ(read_html_described(a, "<html><head><title>only</title></head></html>"), "");
  {
    std::string deep = "<body style='font:11pt Arial'>";
    for (int i = 0; i < 3000; ++i) deep += "<div><b>";
    deep += "x";
    EXPECT_EQ(read_html_described(a, deep), "<b>x</b>");
  }
}

// AbiWord's HTML of the rich sample (abiword --to=html of write_rtf's file), and AbiWord's RTF of our HTML of it (abiword --to=rtf).
void test_html_abiword(TestAllocator& a) {
  const std::string dir = data_dir() + "/wordprocessor/";
  const std::string abi_html = read_file(dir + "abiword.html");
  CHECK(!abi_html.empty());
  if (!abi_html.empty()) {
    // What AbiWord's page says, as it says it: its HTML export marks every run bold, drops the space before a run and the tab, the
    // line break, the page break, the line spacing and the list markers (lists are paragraphs with a hanging indent), and writes
    // empty paragraphs as empty blocks, which show nothing.
    Document d(a);
    CHECK(read_html(bytes_of(abi_html), &d) == Status::Ok);
    EXPECT_EQ(describe(d),
            "^1 <b><s32>Sample <Title> & more</s></b>\n"
            "sa120 <b>Plainbold</b><b><i> italic</i></b><b><u> under</u></b><b><s> strike</s></b><b><serif><s28><#C00000> serif 14</#></s></serif></b><b><code><s21><#0000FF> mono 10.5</#></s></code></b><b><i><u><s><serif><s24><#008000> all of them</#></s></serif></s></u></i></b>\n"
            "@1440 ~360 ^2 <b>Tabnext line  two spaces é ü 中文 𝄞 😀</b>\n"
            "@720 ~-360 ^3 sa1440 <b><serif><s12>Justified after a page break, hanging</s></serif></b>\n"
            "@360 ~-360 <b>Bullet one</b>\n"
            "@1080 ~-360 <b><i>Bullet nested</i></b>\n"
            "@360 ~-360 <b>Number one</b>\n"
            "@360 ~-360 ^1 <b>Number two</b>\n"
            "@1080 ~-360 <b>Number nested</b>\n"
            "@1080 ~-360 <b>Number nested two</b>\n"
            "@360 ~-360 <b>Number again (restarts)</b>\n"
            "@1900 ~-360 <b>Deep bullet past a level</b>\n"
            "<b><b>not bold</b> & \"quotes\" 'single'  nbsp</b>\n"
            "<b><i><serif><s28>Second heading</s></serif></i></b>\n"
            "<b><s26>Third heading</s></b>\n"
            "<b><s192>Big</s></b><b><s12>small</s></b>");
  }
  const std::string abi_rtf = read_file(dir + "abiword-from-html.rtf");
  CHECK(!abi_rtf.empty());
  if (!abi_rtf.empty()) {
    // What AbiWord made of our page: it takes the text, fonts, sizes, colours, the four styles, alignment, indents, spacing, line
    // breaks, headings and the nested lists. It does not read style sheets (it collapses the spaces and tab that pre-wrap keeps) nor
    // page breaks, gives headings its own space after them, sets lists at its own indents, and makes the bulletless item that holds
    // a deeper list an item of its own.
    Document d(a);
    CHECK(read_rtf(bytes_of(abi_rtf), &d) == Status::Ok);
    EXPECT_EQ(describe(d),
            "^1 sa60 <b><s32>Sample <Title> & more</s></b>\n"
            "ls150 sa120 Plain <b>bold</b><i> italic</i><u> under</u><s> strike</s><serif><s28><#C00000> serif 14</#></s></serif><code><s21><#0000FF> mono 10.5</#></s></code><b><i><u><s><serif><s24><#008000> all of them</#></s></serif></s></u></i></b>\n"
            "@1440 ~360 ^2 Tab here|next line two spaces é ü 中文𝄞😀  \n"
            "@720 ~-360 ^3 ls50 sa1440 <serif><s12>Justified after a page break, hanging</s></serif>\n"
            "- @289 Bullet one\n"
            "- @1009 <i>Bullet nested</i>\n"
            "1. @289 Number one\n"
            "1. @289 Number two\n"
            "1. @1009 Number nested\n"
            "1. @1009 Number nested two\n"
            "1. @289 Number again (restarts)\n"
            "1. @1009 \n"
            "1. @1729 Deep bullet past a level\n"
            "<b><serif><s24>|</s></serif></b>\n"
            "ls400 lead and break||\n"
            "<code><s20>|||</s></code>\n"
            "<b>not bold</b> & \"quotes\" 'single' nbsp\n"
            "sa60 <b><i><serif><s28>Second heading</s></serif></i></b>\n"
            "sa60 <b><s26>Third heading</s></b>\n"
            "<s192>Big</s><s12>small</s>\n"
            "\n"
            "");
  }
}

// --- Markdown --------------------------------------------------------------------------------------------------------------------------

void test_markdown_round_trip(TestAllocator& a) {
  Document d(a);
  build_markdown_sample(&d);
  const std::string first = markdown_of(d);
  Document back(a);
  CHECK(read_markdown(bytes_of(first), &back) == Status::Ok);
  if (!same_document(d, back)) printf("  markdown:\n%s\n  wrote:\n%s\n  read:\n%s\n", first.c_str(), describe(d).c_str(), describe(back).c_str());
  CHECK(same_document(d, back));
  const std::string second = markdown_of(back);
  CHECK(first == second);
  CHECK(first.find("**bold**") != std::string::npos && first.find("*italic*") != std::string::npos && first.find("~~struck~~") != std::string::npos);
  CHECK(first.find("<u>under</u>") != std::string::npos && first.find("`` code `x` ``") != std::string::npos);
  CHECK(first.find("# A heading with \\*stars\\*<i> and italic</i>") != std::string::npos);
  CHECK(first.find("- Bullet one\n  - Bullet nested\n") != std::string::npos);

  // The rich sample loses what Markdown has not, and keeps the rest; written again it is the same.
  Document rich(a);
  build_rich(&rich);
  const std::string rich_md = markdown_of(rich);
  Document rich_back(a);
  CHECK(read_markdown(bytes_of(rich_md), &rich_back) == Status::Ok);
  CHECK(markdown_of(rich_back) == rich_md);
  String expected(a), got(a);
  CHECK(rich.text(&expected) && rich_back.text(&got));
  EXPECT_EQ(str(got.view()), str(expected.view()));
}

// Examples from the CommonMark 0.31.2 specification and the GFM strikethrough extension, as the document holds what they say.
void test_markdown_spec(TestAllocator& a) {
  // Tabs.
  EXPECT_EQ(md(a, "\tfoo\tbaz\t\tbim"), "<code>foo\tbaz\t\tbim</code>");
  EXPECT_EQ(md(a, "  - foo\n\n\tbar"), "- foo\n@360 bar");
  EXPECT_EQ(md(a, ">\t\tfoo"), "@720 <code>  foo</code>");
  EXPECT_EQ(md(a, "-\t\tfoo"), "- <code>  foo</code>");
  // Backslash escapes and entities.
  EXPECT_EQ(md(a, "\\!\\\"\\#\\$\\%\\&\\'\\(\\)\\*\\+\\,\\-\\.\\/\\:\\;\\<\\=\\>\\?\\@\\[\\\\\\]\\^\\_\\`\\{\\|\\}\\~"), "!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~");
  EXPECT_EQ(md(a, "\\\t\\A\\a\\ \\3\\\xCF\x86\\\xC2\xAB"), "\\\t\\A\\a\\ \\3\\\xCF\x86\\\xC2\xAB");
  EXPECT_EQ(md(a, "\\*not emphasized*\n\\<br/> not a tag\n\\[not a link](/foo)\n\\`not code`"), "*not emphasized* <br/> not a tag [not a link](/foo) `not code`");
  EXPECT_EQ(md(a, "&nbsp; &amp; &copy; &AElig; &Dcaron;"), "\xC2\xA0 & \xC2\xA9 \xC3\x86 \xC4\x8E");
  EXPECT_EQ(md(a, "&#35; &#1234; &#992; &#0;"), "# \xD3\x92 \xCF\xA0 \xEF\xBF\xBD");
  EXPECT_EQ(md(a, "&nbsp &x; &#; &#x;\n&#87654321;\n&abcdef0;\n&ThisIsNotDefined; &hi?;"), "&nbsp &x; &#; &#x; &#87654321; &abcdef0; &ThisIsNotDefined; &hi?;");
  EXPECT_EQ(md(a, "`f&ouml;&ouml;`"), "<code>f&ouml;&ouml;</code>");
  // Thematic breaks (the next paragraph starts a page), ATX and setext headings.
  EXPECT_EQ(md(a, "a\n\n***\n---\n___\n\nb"), "a\n[pb] b");
  EXPECT_EQ(md(a, "+++"), "+++");
  EXPECT_EQ(md(a, "Foo\n***\nbar"), "Foo\n[pb] bar");
  EXPECT_EQ(md(a, "# foo\n## foo\n### foo\n#### foo\n##### foo\n###### foo\n####### foo"),
            "<b><s32>foo</s></b>\n<b><s28>foo</s></b>\n<b><s26>foo</s></b>\n<b><s24>foo</s></b>\n<b>foo</b>\n<b>foo</b>\n####### foo");
  EXPECT_EQ(md(a, "#5 bolt\n\n#hashtag"), "#5 bolt\n#hashtag");
  EXPECT_EQ(md(a, "# foo *bar* \\*baz\\*"), "<b><s32>foo </s></b><b><i><s32>bar</s></i></b><b><s32> *baz*</s></b>");
  EXPECT_EQ(md(a, "## foo ##\n  ###   bar    ###\n# foo # b\n### foo \\###\n#"), "<b><s28>foo</s></b>\n<b><s26>bar</s></b>\n<b><s32>foo # b</s></b>\n<b><s26>foo ###</s></b>\n");
  EXPECT_EQ(md(a, "Foo *bar*\n=========\n\nFoo *bar*\n---------"), "<b><s32>Foo </s></b><b><i><s32>bar</s></i></b>\n<b><s28>Foo </s></b><b><i><s28>bar</s></i></b>");
  EXPECT_EQ(md(a, "Foo\nBar\n---"), "<b><s28>Foo Bar</s></b>");
  EXPECT_EQ(md(a, "- Foo\n---"), "- Foo");   // (a thematic break at the end has no paragraph to start a page)
  // Indented and fenced code.
  EXPECT_EQ(md(a, "    a simple\n      indented code block\n\n\n    more\n    \n"), "<code>a simple</code>\n<code>  indented code block</code>\n\n\n<code>more</code>");
  EXPECT_EQ(md(a, "Foo\n    bar"), "Foo bar");
  EXPECT_EQ(md(a, "```\n<\n >\n```"), "<code><</code>\n<code> ></code>");
  EXPECT_EQ(md(a, "~~~~\naaa\n~~~\n~~~~"), "<code>aaa</code>\n<code>~~~</code>");
  EXPECT_EQ(md(a, "  ```\n aaa\n  aaa\naaa\n  ```"), "<code>aaa</code>\n<code>aaa</code>\n<code>aaa</code>");
  EXPECT_EQ(md(a, "``` ```\naaa"), "<code> </code> aaa");
  EXPECT_EQ(md(a, "```ruby\ndef foo(x)\n```\n\n```\n```"), "<code>def foo(x)</code>");
  // HTML blocks: kept as text, their tags read; comments show nothing; an empty <p></p> is an empty paragraph.
  EXPECT_EQ(md(a, "<div>\n*hello*\n<b>bold</b>\n</div>"), "<div>|*hello*|<b>bold</b>|</div>");
  EXPECT_EQ(md(a, "<!-- comment\n\nstill -->\n\nafter"), "after");
  EXPECT_EQ(md(a, "a\n\n<p></p>\n\nb"), "a\n\nb");
  // Link reference definitions.
  EXPECT_EQ(md(a, "[foo]: /url \"title\"\n\n[foo]"), "foo");
  EXPECT_EQ(md(a, "[Foo bar]:\n<my url>\n'title'\n\n[Foo   BAR] and [baz] and [foo bar][] and [x][foo bar]"), "Foo   BAR and [baz] and foo bar and x");
  EXPECT_EQ(md(a, "[foo]: /url 'title\n\nwith blank line'\n\n[foo]"), "[foo]: /url 'title\nwith blank line'\n[foo]");
  EXPECT_EQ(md(a, "[foo]: /url \"title\" ok\n\n[foo]"), "[foo]: /url \"title\" ok\n[foo]");
  EXPECT_EQ(md(a, "[\xC3\x84\xC3\x9C]: /u\n\n[\xC3\xA4\xC3\xBC]"), "\xC3\xA4\xC3\xBC");
  // Paragraphs and line breaks.
  EXPECT_EQ(md(a, "aaa\n\nbbb\n  ccc\n\n   ddd   "), "aaa\nbbb ccc\nddd");
  EXPECT_EQ(md(a, "foo  \nbaz\nfoo\\\nbaz\nfoo       \n     bar\nfoo\\"), "foo|baz foo|baz foo|bar foo\\");
  EXPECT_EQ(md(a, "*foo  \nbar*"), "<i>foo|bar</i>");
  // Block quotes and laziness.
  EXPECT_EQ(md(a, "> # Foo\n> bar\nbaz"), "@720 <b><s32>Foo</s></b>\n@720 bar baz");
  EXPECT_EQ(md(a, "> - foo\n- bar"), "- @720 foo\n- bar");
  EXPECT_EQ(md(a, "> foo\n\n> bar"), "@720 foo\n@720 bar");
  EXPECT_EQ(md(a, ">>> deep\n> > > lazy"), "@2160 deep lazy");
  // List items and lists.
  EXPECT_EQ(md(a, "1.  A paragraph\n    with two lines.\n\n        indented code\n\n    > A block quote."),
            "1. A paragraph with two lines.\n@360 <code>indented code</code>\n@1080 A block quote.");
  EXPECT_EQ(md(a, "- one\n\n two"), "- one\ntwo");
  EXPECT_EQ(md(a, "-one\n\n2.two"), "-one\n2.two");
  EXPECT_EQ(md(a, "123456789. ok\n\n1234567890. not ok"), "1. ok\n1234567890. not ok");
  EXPECT_EQ(md(a, "- foo\n\n\n  bar"), "- foo\n@360 bar");
  EXPECT_EQ(md(a, "-\n  foo\n-\n  ```\n  bar\n  ```\n-\n      baz"), "- foo\n- <code>bar</code>\n- <code>baz</code>");
  EXPECT_EQ(md(a, "- foo\n-\n- bar"), "- foo\n- \n- bar");
  EXPECT_EQ(md(a, "-\n\n  foo"), "- \nfoo");
  EXPECT_EQ(md(a, "- foo\n  - bar\n    - baz\n      - boo"), "- foo\n- @720 bar\n- @1440 baz\n- @2160 boo");
  EXPECT_EQ(md(a, "- - foo"), "- \n- @720 foo");
  EXPECT_EQ(md(a, "1. - 2. foo"), "1. \n- @720 \n1. @1440 foo");
  EXPECT_EQ(md(a, "- foo\n- bar\n+ baz\n1. a\n2) b"), "- foo\n- bar\n- baz\n1. a\n1. b");
  EXPECT_EQ(md(a, "The number of windows in my house is\n14.  The number of doors is 6."), "The number of windows in my house is 14.  The number of doors is 6.");
  EXPECT_EQ(md(a, "The number of windows in my house is\n1.  The number of doors is 6."), "The number of windows in my house is\n1. The number of doors is 6.");
  // Code spans.
  EXPECT_EQ(md(a, "`` foo ` bar ``\n` `` `\n`  ``  `\n` a`\n`\xC2\xA0" "b\xC2\xA0`\n` `\n`  `"),
            "<code>foo ` bar</code> <code>``</code> <code> `` </code> <code> a</code> <code>\xC2\xA0" "b\xC2\xA0</code> <code> </code> <code>  </code>");
  EXPECT_EQ(md(a, "``\nfoo\nbar  \nbaz\n``"), "<code>foo bar   baz</code>");
  EXPECT_EQ(md(a, "`foo\\`bar`"), "<code>foo\\</code>bar`");
  EXPECT_EQ(md(a, "```foo``\n`foo"), "```foo`` `foo");
  // Emphasis.
  EXPECT_EQ(md(a, "*foo bar*"), "<i>foo bar</i>");
  EXPECT_EQ(md(a, "a * foo bar*"), "a * foo bar*");
  EXPECT_EQ(md(a, "a*\"foo\"*"), "a*\"foo\"*");
  EXPECT_EQ(md(a, "foo*bar*"), "foo<i>bar</i>");
  EXPECT_EQ(md(a, "_foo_bar"), "_foo_bar");
  EXPECT_EQ(md(a, "_foo_bar_baz_"), "<i>foo_bar_baz</i>");
  EXPECT_EQ(md(a, "_(bar)_."), "<i>(bar)</i>.");
  EXPECT_EQ(md(a, "**foo bar**"), "<b>foo bar</b>");
  EXPECT_EQ(md(a, "**foo \"*bar*\" foo**"), "<b>foo \"</b><b><i>bar</i></b><b>\" foo</b>");
  EXPECT_EQ(md(a, "*foo**bar**baz*"), "<i>foo</i><b><i>bar</i></b><i>baz</i>");
  EXPECT_EQ(md(a, "*foo**bar*"), "<i>foo**bar</i>");
  EXPECT_EQ(md(a, "foo***bar***baz"), "foo<b><i>bar</i></b>baz");
  EXPECT_EQ(md(a, "foo******bar*********baz"), "foo<b>bar</b>***baz");
  EXPECT_EQ(md(a, "***strong emph***"), "<b><i>strong emph</i></b>");
  EXPECT_EQ(md(a, "*(*foo*)*"), "<i>(foo)</i>");
  EXPECT_EQ(md(a, "**foo*"), "*<i>foo</i>");
  EXPECT_EQ(md(a, "*foo**"), "<i>foo</i>*");
  EXPECT_EQ(md(a, "__foo, __bar__, baz__"), "<b>foo, bar, baz</b>");
  EXPECT_EQ(md(a, "*foo _bar* baz_"), "<i>foo _bar</i> baz_");
  EXPECT_EQ(md(a, "**a<http://foo.bar/?q=**>"), "**a" "http://foo.bar/?q=**");
  EXPECT_EQ(md(a, "*a `*`*"), "<i>a </i><i><code>*</code></i>");
  // Strikethrough (GFM).
  EXPECT_EQ(md(a, "~~Hi~~ Hello, ~there~ world!"), "<s>Hi</s> Hello, <s>there</s> world!");
  EXPECT_EQ(md(a, "This ~~has a\n\nnew paragraph~~."), "This ~~has a\nnew paragraph~~.");
  EXPECT_EQ(md(a, "This will ~~~not~~~ strike."), "This will ~~~not~~~ strike.");
  // Links and images keep their text.
  EXPECT_EQ(md(a, "[link](/uri \"title\") [link](</my uri>) [a](<b)c>) [link](foo(and(bar)))"), "link link a link");
  EXPECT_EQ(md(a, "[link *foo **bar** `#`*](/uri)"), "link <i>foo </i><b><i>bar</i></b><i> </i><i><code>#</code></i>");
  EXPECT_EQ(md(a, "[foo [bar](/uri)](/uri)"), "[foo bar](/uri)");
  EXPECT_EQ(md(a, "![foo *bar*](/url)"), "foo <i>bar</i>");
  EXPECT_EQ(md(a, "*[foo*](/uri)"), "*foo*");
  EXPECT_EQ(md(a, "[link](/my uri)"), "[link](/my uri)");
  EXPECT_EQ(md(a, "[]()"), "");
  // Autolinks and raw HTML.
  EXPECT_EQ(md(a, "<http://foo.bar.baz> <MAILTO:FOO@BAR.BAZ> <foo@bar.example.com> <http://foo.bar/baz bim> <m:abc>"),
            "http://foo.bar.baz MAILTO:FOO@BAR.BAZ foo@bar.example.com <http://foo.bar/baz bim> <m:abc>");
  EXPECT_EQ(md(a, "<b>bold</b> <I>it</I> <u>u</u> <s>s</s> <del>d</del> <code>c</code> <span a=\"1\">x</span> a<br/>b <br > c"),
            "<b>bold</b> <i>it</i> <u>u</u> <s>s</s> <s>d</s> <code>c</code> <span a=\"1\">x</span> a|b | c");
  EXPECT_EQ(md(a, "foo <!-- this is a --\ncomment - with hyphens --> bar <?php echo $a; ?> <a href=\"\\*\">"),
            "foo  bar <?php echo $a; ?> <a href=\"\\*\">");
  EXPECT_EQ(md(a, "<a href='bar'title=title> <33> <__> <a h*#ref=\"hi\">"), "<a href='bar'title=title> <33> <__> <a h*#ref=\"hi\">");
  // Line endings: CR, CRLF; a byte order mark.
  EXPECT_EQ(md(a, "\xEF\xBB\xBF" "a\r\nb\rc\r\n\r\nd"), "a b c\nd");
}

// --- damaged files and running out of memory -------------------------------------------------------------------------------------------

void test_damage(TestAllocator& a) {
  Document rich(a);
  build_rich(&rich);
  const std::string html = html_of(rich);
  Document md_doc(a);
  build_markdown_sample(&md_doc);
  const std::string markdown = markdown_of(md_doc);
  const std::string abi_html = read_file(data_dir() + "/wordprocessor/abiword.html");
  std::vector<std::pair<std::string, bool>> inputs = {{html, true}, {markdown, false}, {abi_html, true}};
  for (const auto& input : inputs) {
    const std::string& file = input.first;
    const bool is_html = input.second;
    auto read = [&](const std::string& bytes) {
      Document d(a);
      const Status status = is_html ? read_html(bytes_of(bytes), &d) : read_markdown(bytes_of(bytes), &d);
      CHECK(status == Status::Ok);
      // What was read can be written.
      String out(a);
      CHECK((is_html ? write_html(d, &out) : write_markdown(d, &out)) == Status::Ok);
    };
    const size_t step = file.size() > 4000 ? 7 : 1;
    for (size_t length = 0; length <= file.size(); length += step) read(file.substr(0, length));
    for (size_t at = 0; at < file.size(); at += (file.size() > 4000 ? 5 : 1)) {
      std::string flipped = file;
      flipped[at] = static_cast<char>(flipped[at] ^ (1 << (at % 8)));
      read(flipped);
    }
  }
  // Pathological Markdown: deep nesting, many delimiters, many brackets, many backticks.
  std::string deep;
  for (int i = 0; i < 5000; ++i) deep += "> ";
  deep += "x\n";
  for (int i = 0; i < 2000; ++i) deep += "- ";
  deep += "y\n\n";
  for (int i = 0; i < 20000; ++i) deep += "*a ";
  deep += "\n\n";
  for (int i = 0; i < 20000; ++i) deep += "[";
  for (int i = 0; i < 20000; ++i) deep += "]";
  deep += "\n\n";
  for (int i = 0; i < 5000; ++i) deep += "` `` ";
  Document d(a);
  CHECK(read_markdown(bytes_of(deep), &d) == Status::Ok);
  std::string noise;
  srand(7);
  static constexpr char kNoise[] = "*_~`[]()<>!&#\\\n -1.>\t\"'aZ \xC3\xA9|=+";
  for (int i = 0; i < 20000; ++i) noise += kNoise[rand() % (sizeof kNoise - 1)];
  CHECK(read_markdown(bytes_of(noise), &d) == Status::Ok);
  CHECK(read_html(bytes_of(noise), &d) == Status::Ok);
}

template <class Work>
void starve(TestAllocator& a, const char* what, Work&& work) {
  bool finished = false, refused = false;
  for (int64_t n = 0; n < 200000 && !finished; ++n) {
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
  Document rich(a);
  build_rich(&rich);
  const std::string html = html_of(rich);
  Document md_doc(a);
  build_markdown_sample(&md_doc);
  const std::string markdown = markdown_of(md_doc);
  auto reading = [&](bool is_html, const std::string& file, const Document& expected) {
    return [&a, is_html, &file, &expected] {
      Document d(a);
      const Status status = is_html ? read_html(bytes_of(file), &d) : read_markdown(bytes_of(file), &d);
      if (status == Status::OutOfMemory) {
        // (an empty document: the reset after the failure may itself have found no memory, which leaves no paragraph at all)
        CHECK(d.byte_count() == 0 && d.paragraph_count() <= 1);
      } else if (status == Status::Ok) {
        a.left = -1;
        CHECK(same_document(d, expected));
      }
      return status;
    };
  };
  starve(a, "read html", reading(true, html, rich));
  starve(a, "read markdown", reading(false, markdown, md_doc));
  starve(a, "write html", [&] {
    String out(a);
    const Status status = write_html(rich, &out);
    if (status == Status::Ok) CHECK(str(out.view()) == html);
    else CHECK(out.empty());
    return status;
  });
  starve(a, "write markdown", [&] {
    String out(a);
    const Status status = write_markdown(md_doc, &out);
    if (status == Status::Ok) CHECK(str(out.view()) == markdown);
    else CHECK(out.empty());
    return status;
  });
}

}  // namespace

int main(int argc, char** argv) {
  TestAllocator a;
  if (argc == 3 && std::string(argv[1]) == "dump") {
    Document d(a);
    build_rich(&d);
    String rtf(a);
    CHECK(write_rtf(d, &rtf) == Status::Ok);
    const std::string dir = argv[2];
    CHECK(write_file(dir + "/sample.rtf", str(rtf.view())));
    CHECK(write_file(dir + "/sample.html", html_of(d)));
    CHECK(write_file(dir + "/sample.md", markdown_of(d)));
    Document m(a);
    build_markdown_sample(&m);
    CHECK(write_file(dir + "/markdown-sample.md", markdown_of(m)));
    return g_failed ? 1 : 0;
  }
  test_html_round_trip(a);
  test_html_reading(a);
  test_html_abiword(a);
  test_markdown_round_trip(a);
  test_markdown_spec(a);
  test_damage(a);
  test_out_of_memory(a);
  printf(g_failed ? "HtmlMarkdownTest: %d FAILED\n" : "HtmlMarkdownTest: all passed\n", g_failed);
  return g_failed ? 1 : 0;
}
