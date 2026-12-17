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

// Host-side tests for the box tree and the layout engine (src/Layout). Text is measured with FixedWidthMeasurer: every character is 8px wide
// at the default 16px font and a line is 16px high, so the expected numbers can be worked out by hand from the CSS 2.1 rules.
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include "Browser/Renderer.hpp"
#include "Dom/HtmlBuilder.hpp"
#include "Layout/BoxBuilder.hpp"
#include "Layout/FontMeasurer.hpp"
#include "Layout/Layout.hpp"

using namespace layout;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static TestAllocator g_alloc;
static font::FontSet* g_fonts = nullptr;   // the bundled fonts (made in main)

// Every <img> is 100x50 and ready.
struct FakeObjects final : browser::IObjectSource {
  bool object_info(const dom::Node* element, browser::ObjectInfo* out) override {
    if (element->is_tag("img") && dom::has_attribute(element, "data-lazy")) {   // (one that waits until it is near the window)
      out->kind = browser::ObjectKind::Image;
      out->pending = true;
      return true;
    }
    if (!element->is_tag("img") || dom::has_attribute(element, "data-missing")) return false;   // (data-missing: a picture not there yet)
    out->kind = browser::ObjectKind::Image;
    out->width = 100;
    out->height = 50;
    out->ready = true;
    return true;
  }
};

// A page laid out: `html` is the markup, `width` the viewport's width in pixels.
struct Laid {
  dom::Document doc;
  browser::StyleSheet sheet;
  BoxTree tree;
  FixedWidthMeasurer fixed_measurer;
  UniquePointer<FontMeasurer> font_measurer;
  FakeObjects objects;
  bool ok = false;

  explicit Laid(const char* html, int width = 800, bool real_fonts = false) : doc(g_alloc), sheet(g_alloc), tree(g_alloc) {
    dom::build_document(doc, html, nullptr);
    browser::RenderOptions render;
    render.media.width = width;
    render.media.height = 600;
    browser::collect_style_sheets(doc, render, &sheet);
    sheet.set_viewport(width, 600);
    BuildOptions build;
    build.objects = &objects;
    LayoutOptions options;
    options.viewport_width = LayoutUnit::from_px(width);
    options.viewport_height = LayoutUnit::from_px(600);
    if (real_fonts) font_measurer = UniquePointer<FontMeasurer>::make(g_alloc, *g_fonts, &sheet);
    options.measurer = real_fonts ? static_cast<ITextMeasurer*>(font_measurer.get()) : &fixed_measurer;
    options.sheet = &sheet;
    ok = build_box_tree(doc, sheet, build, &tree) && layout_tree(tree, options);
  }
  // The box of the element with this id (kNoBox if there is none).
  BoxId box(const char* id) const {
    const dom::Node* n = doc.element_by_id(id);
    if (!n) return kNoBox;
    for (uint64_t i = 0; i < tree.count(); ++i)
      if (tree.box(static_cast<BoxId>(i)).node == n->serial && tree.box(static_cast<BoxId>(i)).kind != BoxKind::Text) return static_cast<BoxId>(i);
    return kNoBox;
  }
  const Box& at(const char* id) const { return tree.box(box(id)); }
  // Absolute position of a box's border box: the offsets of the boxes that contain it added up.
  int abs_x(const char* id) const { return abs(box(id), true); }
  int abs_y(const char* id) const { return abs(box(id), false); }
  int abs(BoxId b, bool x) const {
    int sum = 0;
    for (BoxId cur = b; cur != kNoBox; cur = tree.box(cur).parent) {
      const Box& bx = tree.box(cur);
      if (bx.kind == BoxKind::Inline) continue;   // (an inline box has no place of its own)
      sum += (x ? bx.x : bx.y).round();
    }
    return sum;
  }
};

static const char* kReset = "<style>html,body,p,div,ul,li,h1{margin:0;padding:0}</style>";

static std::string page(const char* body, const char* css = "") { return std::string(kReset) + "<style>" + css + "</style>" + body; }

static int px(LayoutUnit u) { return u.round(); }

static void test_block_stacking_and_sizes() {
  Laid p(page("<div id=a style='height:20px'></div><div id=b style='height:30px'></div>").c_str());
  CHECK(p.ok);
  CHECK(px(p.at("a").width) == 800 && px(p.at("a").height) == 20 && p.abs_y("a") == 0);
  CHECK(px(p.at("b").height) == 30 && p.abs_y("b") == 20);
  CHECK(px(p.tree.box(p.tree.root()).height) == 50);   // the root is as high as the page

  Laid q(page("<div id=a style='width:200px;margin:0 auto;height:10px'></div><div id=b style='width:200px;margin-left:30px;height:10px'></div>"
              "<div id=c style='width:100px;margin-left:auto;height:10px'></div>").c_str());
  CHECK(q.abs_x("a") == 300 && q.abs_x("b") == 30 && q.abs_x("c") == 700);   // centred, left margin, auto margin takes the rest

  // padding, border and box-sizing
  Laid r(page("<div id=a style='width:100px;padding:10px;border:2px solid #000;height:20px'></div>"
              "<div id=b style='box-sizing:border-box;width:100px;padding:10px;border:2px solid #000;height:50px'></div>").c_str());
  CHECK(px(r.at("a").width) == 124 && px(r.at("a").height) == 44);
  CHECK(px(r.at("b").width) == 100 && px(r.at("b").height) == 50 && px(r.at("b").content_width()) == 76);
  CHECK(r.abs_y("b") == 44);

  // min and max width/height; a block's width fills its container minus margins
  Laid s(page("<div id=a style='max-width:300px;height:5px'></div><div id=b style='min-width:900px;height:5px'></div>"
              "<div id=c style='margin:0 20px;height:5px'></div><div id=d style='min-height:40px'></div>").c_str());
  CHECK(px(s.at("a").width) == 300 && px(s.at("b").width) == 900);
  CHECK(px(s.at("c").width) == 760 && s.abs_x("c") == 20);
  CHECK(px(s.at("d").height) == 40);

  // nested blocks sit inside their parent's padding
  Laid t(page("<div id=a style='padding:10px 20px'><div id=b style='height:30px'></div></div>").c_str());
  CHECK(t.abs_x("b") == 20 && t.abs_y("b") == 10 && px(t.at("b").width) == 760 && px(t.at("a").height) == 50);
}

static void test_margin_collapsing() {
  // adjoining sibling margins collapse to the larger
  Laid a(page("<div id=a style='height:10px;margin-bottom:20px'></div><div id=b style='height:10px;margin-top:30px'></div>").c_str());
  CHECK(a.abs_y("b") == 40);   // 10 + max(20, 30)
  // a positive and a negative margin add
  Laid b(page("<div id=a style='height:10px;margin-bottom:20px'></div><div id=b style='height:10px;margin-top:-8px'></div>").c_str());
  CHECK(b.abs_y("b") == 22);   // 10 + (20 - 8)
  // a parent's top margin collapses with its first child's; with padding it does not
  Laid c(page("<div id=p style='margin-top:10px'><div id=k style='margin-top:25px;height:10px'></div></div>").c_str());
  CHECK(c.abs_y("p") == 25 && c.abs_y("k") == 25);
  Laid d(page("<div id=p style='margin-top:10px;padding-top:1px'><div id=k style='margin-top:25px;height:10px'></div></div>").c_str());
  CHECK(d.abs_y("p") == 10 && d.abs_y("k") == 36);
  // an empty block's margins collapse through it
  Laid e(page("<div id=a style='height:10px'></div><div style='margin-top:15px;margin-bottom:40px'></div><div id=b style='height:10px;margin-top:5px'></div>").c_str());
  CHECK(e.abs_y("b") == 50);   // 10 + max(15, 40, 5)
  // the last child's bottom margin collapses with the parent's
  Laid f(page("<div id=p style='margin-bottom:10px'><div style='height:10px;margin-bottom:30px'></div></div><div id=n style='height:5px'></div>").c_str());
  CHECK(px(f.at("p").height) == 10 && f.abs_y("n") == 40);
  // overflow:hidden starts a new formatting context: margins stay inside
  Laid g(page("<div id=p style='overflow:hidden'><div style='margin-top:25px;height:10px'></div></div>").c_str());
  CHECK(px(g.at("p").height) == 35);
}

static void test_inline_layout() {
  // text is 8px per character on 16px lines
  Laid a(page("<div id=a>hello world</div>").c_str());
  const Box& da = a.at("a");
  CHECK(da.lines.count() == 1 && px(da.lines[0].height) == 16 && px(da.height) == 16 && px(da.lines[0].width) == 88);
  CHECK(da.fragments.count() == 1 && da.fragments[0].text_length == 11);

  // a line breaks at a space when the next word does not fit
  Laid b(page("<div id=a style='width:80px'>aaa bbb ccc</div>").c_str());
  CHECK(b.at("a").lines.count() == 2 && px(b.at("a").height) == 32);
  CHECK(px(b.at("a").lines[0].width) == 56 && px(b.at("a").lines[1].width) == 24);   // "aaa bbb" and "ccc": spaces at the end hang

  // a word wider than the line overflows it instead of being cut; later words go to the next line
  Laid c(page("<div id=a style='width:40px'>abcdefghij kl</div>").c_str());
  CHECK(c.at("a").lines.count() == 2 && px(c.at("a").lines[0].width) == 80);

  // white space collapses: runs of spaces and newlines become one space, none at the ends
  Laid d(page("<div id=a>  a   b \n\n c  </div>").c_str());
  CHECK(d.at("a").lines.count() == 1 && px(d.at("a").lines[0].width) == 40);   // "a b c"

  // <br> ends a line, also an empty one
  Laid e(page("<div id=a>one<br>two<br><br>three</div>").c_str());
  CHECK(e.at("a").lines.count() == 4 && px(e.at("a").height) == 64);

  // white-space:pre keeps spaces and newlines and does not wrap
  Laid f(page("<div id=a style='white-space:pre;width:40px'>ab  cd\n  e</div>").c_str());
  CHECK(f.at("a").lines.count() == 2 && px(f.at("a").lines[0].width) == 48 && px(f.at("a").lines[1].width) == 24);

  // nowrap keeps the words on one line
  Laid g(page("<div id=a style='white-space:nowrap;width:40px'>aaa bbb ccc</div>").c_str());
  CHECK(g.at("a").lines.count() == 1);

  // text-align and text-indent
  Laid h(page("<div id=a style='text-align:center;width:200px'>abcd</div><div id=b style='text-align:right;width:200px'>abcd</div>"
              "<div id=c style='text-indent:16px'>ab</div>").c_str());
  CHECK(px(h.at("a").fragments[0].x) == 84 && px(h.at("b").fragments[0].x) == 168 && px(h.at("c").fragments[0].x) == 16);

  // a hyphen is a place to break
  Laid i(page("<div id=a style='width:48px'>ab-cdefg</div>").c_str());
  CHECK(i.at("a").lines.count() == 2 && px(i.at("a").lines[0].width) == 24);

  // text-transform
  Laid j(page("<div id=a style='text-transform:uppercase'>ab</div>").c_str());
  CHECK(j.at("a").children.count() == 1 && std::string(j.tree.box(j.at("a").children[0]).text.c_str()) == "AB");
}

static void test_inline_boxes_and_atomics() {
  // an inline box's padding and border take room in the line; its fragment covers them
  Laid a(page("<div id=a>x<span id=s style='padding:0 8px;border:1px solid #000'>yy</span>z</div>").c_str());
  CHECK(px(a.at("a").lines[0].width) == 8 + 9 + 16 + 9 + 8);   // x, [edge yy edge], z
  bool found = false;
  for (uint64_t i = 0; i < a.at("a").fragments.count(); ++i) {
    const Fragment& f = a.at("a").fragments[i];
    if (f.box == a.box("s")) {
      found = true;
      CHECK(px(f.x) == 8 && px(f.width) == 34 && f.starts_box && f.ends_box);
    }
  }
  CHECK(found);

  // an inline-block is as wide as its content and sits in the line; the line grows to fit it
  Laid b(page("<div id=a>ab<span id=ib style='display:inline-block;height:40px'>cdef</span>gh</div>").c_str());
  CHECK(px(b.at("ib").width) == 32 && px(b.at("ib").height) == 40);
  CHECK(b.at("a").lines.count() == 1 && b.abs_x("ib") == 16);
  CHECK(px(b.at("a").lines[0].width) == 16 + 32 + 16);
  CHECK(px(b.at("a").height) >= 40);

  // the baseline of an inline-block is that of its last line: its text lines up with the text beside it
  Laid c(page("<div id=a>x<span id=ib style='display:inline-block'>y</span></div>").c_str());
  CHECK(c.abs_y("ib") == 0 && px(c.at("a").height) == 16);

  // a picture takes its natural size, or keeps its shape when one side is given; it sits on the baseline
  Laid d(page("<div id=a><img id=i></div><div id=b><img id=j style='width:50px'></div><div id=c><img id=k style='height:10px;width:30px'></div>").c_str());
  CHECK(px(d.at("i").width) == 100 && px(d.at("i").height) == 50);
  CHECK(px(d.at("j").width) == 50 && px(d.at("j").height) == 25);
  CHECK(px(d.at("k").width) == 30 && px(d.at("k").height) == 10);
  CHECK(px(d.at("a").height) >= 50 && px(d.at("a").lines[0].baseline) == 50);   // the bottom of the picture is on the baseline

  // a block-level picture is centred by auto margins
  Laid e(page("<img id=i style='display:block;margin:0 auto'>").c_str());
  CHECK(e.abs_x("i") == 350);

  // two pictures can be split across lines
  Laid f(page("<div id=a style='width:150px'><img style='width:100px'><img style='width:100px'></div>").c_str());
  CHECK(f.at("a").lines.count() == 2);
}

static void test_box_generation() {
  // inline content beside blocks is wrapped in anonymous blocks; white space between blocks makes no box
  Laid a(page("<div id=a>one <p id=p>two</p> three</div>").c_str());
  const Box& da = a.at("a");
  CHECK(da.children.count() == 3);
  CHECK(a.tree.box(da.children[0]).kind == BoxKind::Anonymous && a.tree.box(da.children[1]).kind == BoxKind::Block && a.tree.box(da.children[2]).kind == BoxKind::Anonymous);
  CHECK(!da.inline_content && a.tree.box(da.children[0]).inline_content);
  Laid b(page("<div id=a>\n  <p>x</p>\n  <p>y</p>\n</div>").c_str());
  CHECK(b.at("a").children.count() == 2);
  // display:none and display:contents
  Laid c(page("<div id=a><span style='display:none'>hidden</span><span style='display:contents'><b>shown</b></span></div>").c_str());
  CHECK(c.at("a").lines.count() == 1 && px(c.at("a").lines[0].width) == 40);
  // an inline element with a block inside becomes a block
  Laid d(page("<a id=l href=#><div id=k style='height:10px'></div></a>").c_str());
  CHECK(d.at("l").kind == BoxKind::Block && px(d.at("k").height) == 10);
  // script, style and head make no boxes; hr is a box with a border
  Laid e(page("<div id=a>x<script>1</script></div><hr id=h>").c_str());
  CHECK(e.at("a").children.count() == 1 && px(e.at("h").height) >= 2);
}

static void test_lists() {
  Laid a(page("<ul id=u><li id=i1>one</li><li id=i2>two</li></ul><ol id=o><li id=j1>a</li><li id=j2>b</li></ol>").c_str());
  CHECK(px(a.at("i1").height) == 16 && px(a.at("i2").height) == 16 && a.abs_y("i2") == 16);
  bool marker = false;
  for (uint64_t i = 0; i < a.at("i1").children.count(); ++i) marker = marker || a.tree.box(a.at("i1").children[i]).kind == BoxKind::Marker;
  CHECK(marker);
  // ordered markers count
  for (uint64_t i = 0; i < a.at("j2").children.count(); ++i) {
    const Box& m = a.tree.box(a.at("j2").children[i]);
    if (m.kind == BoxKind::Marker) CHECK(std::string(m.text.c_str()) == "2. ");
  }
}

static void test_intrinsic_sizes() {
  // a float-like shrink-to-fit: an inline-block with a long text is as wide as the text when it fits, and as wide as the room when it does not
  Laid a(page("<div style='width:200px'><span id=s style='display:inline-block'>aaaa bbbb cccc dddd eeee ffff</span></div>").c_str());
  CHECK(px(a.at("s").width) == 200);   // 29 characters = 232px does not fit: as wide as the container
  Laid b(page("<div style='width:300px'><span id=s style='display:inline-block'>aaaa bbbb</span></div>").c_str());
  CHECK(px(b.at("s").width) == 72);
  // the narrowest a box can be is its longest word
  Laid c(page("<div style='width:10px'><span id=s style='display:inline-block'>aaaa bb</span></div>").c_str());
  CHECK(px(c.at("s").width) == 32);
  // blocks inside an inline-block: the widest child decides
  Laid d(page("<div style='width:500px'><span id=s style='display:inline-block'><div>aa</div><div>bbbbbb</div></span></div>").c_str());
  CHECK(px(d.at("s").width) == 48);
}

static void test_floats() {
  // a float takes its size from its content and sits at the left (or right) edge; text flows beside it and under it
  Laid a(page("<div id=c style='width:200px'><div id=f style='float:left;width:50px;height:32px'></div>"
              "<span id=t>aaaa bbbb cccc dddd eeee ffff gggg hhhh iiii jjjj kkkk</span></div>").c_str());
  CHECK(a.abs_x("f") == 0 && a.abs_y("f") == 0 && px(a.at("f").width) == 50);
  const Box& c = a.at("c");
  // beside the float there are 150px: "aaaa bbbb cccc" (112px) fits, "dddd" (to 152px) does not; the second line is still beside the float (it ends at 32px)
  CHECK(c.lines.count() == 3);
  CHECK(px(c.lines[0].x) == 50 && px(c.lines[0].y) == 0 && px(c.lines[0].width) == 112);
  CHECK(px(c.lines[1].x) == 50 && px(c.lines[1].y) == 16);
  // below the float the lines use the whole width again
  CHECK(px(c.lines[2].x) == 0 && px(c.lines[2].y) == 32);

  Laid b(page("<div id=c style='width:200px'><div id=f style='float:right;width:50px;height:10px'></div>x</div>").c_str());
  CHECK(b.abs_x("f") == 150);

  // two left floats sit side by side; a third that does not fit goes below
  Laid d(page("<div style='width:100px'><div id=a style='float:left;width:40px;height:10px'></div><div id=b style='float:left;width:40px;height:10px'></div>"
              "<div id=c style='float:left;width:40px;height:10px'></div></div>").c_str());
  CHECK(d.abs_x("a") == 0 && d.abs_x("b") == 40 && d.abs_x("c") == 0 && d.abs_y("c") == 10);

  // clear puts a block below the floats; without it the block's text still flows around them
  Laid e(page("<div style='width:200px'><div style='float:left;width:50px;height:40px'></div><div id=n style='clear:left;height:5px'></div></div>").c_str());
  CHECK(e.abs_y("n") == 40);
  Laid f(page("<div style='width:200px'><div style='float:left;width:50px;height:40px'></div><div id=n style='height:5px'></div></div>").c_str());
  CHECK(f.abs_y("n") == 0);   // the block ignores the float; only its text would flow around it

  // a box that starts a formatting context contains its floats; one that does not lets them hang out
  Laid g(page("<div id=a style='overflow:hidden'><div style='float:left;width:10px;height:30px'></div></div><div id=b><div style='float:left;width:10px;height:30px'></div></div>").c_str());
  CHECK(px(g.at("a").height) == 30 && px(g.at("b").height) == 0);

  // a box that starts a formatting context sits beside a float instead of under it
  Laid h(page("<div style='width:200px'><div style='float:left;width:50px;height:40px'></div><div id=n style='overflow:hidden;height:20px'></div></div>").c_str());
  CHECK(h.abs_x("n") == 50 && px(h.at("n").width) == 150);

  // a float inside inline content after some text starts on the next line
  Laid i(page("<div id=c style='width:200px'>ab<span id=f style='float:left;width:30px;height:16px'></span> cd ef gh ij kl</div>").c_str());
  CHECK(i.abs_y("f") == 16);   // the line "ab cd ef gh ij kl" fits on one line: the float goes under it

  // a box out of the flow in front of floats: each is placed once, side by side from the top
  Laid k(page("<div id=c style='width:200px'><p style='position:absolute;margin:0'>x</p><div id=f style='float:left;width:30px;height:16px'></div> <div id=g style='float:left;width:30px;height:16px'></div></div>").c_str());
  CHECK(k.abs_x("f") == 0 && k.abs_y("f") == 0 && k.abs_x("g") == 30 && k.abs_y("g") == 0);

  // floats are margin boxes: margins push neighbours away
  Laid j(page("<div style='width:200px'><div id=a style='float:left;width:20px;height:10px;margin:5px'></div><div id=b style='float:left;width:20px;height:10px'></div></div>").c_str());
  CHECK(j.abs_x("a") == 5 && j.abs_y("a") == 5 && j.abs_x("b") == 30);
}

static void test_positioning() {
  // a relatively positioned box is shifted after it is placed; its siblings do not notice
  Laid a(page("<div id=a style='position:relative;top:10px;left:5px;height:20px'></div><div id=b style='height:10px'></div>").c_str());
  CHECK(a.abs_x("a") == 5 && a.abs_y("a") == 10 && a.abs_y("b") == 20);
  Laid a2(page("<div id=a style='position:relative;bottom:4px;right:6px;height:20px'></div>").c_str());
  CHECK(a2.abs_x("a") == -6 && a2.abs_y("a") == -4);

  // an absolutely positioned box is placed in the padding box of its positioned ancestor
  Laid b(page("<div id=p style='position:relative;width:300px;height:200px;margin:10px;border:2px solid #000'>"
              "<div id=k style='position:absolute;right:10px;bottom:20px;width:50px;height:30px'></div>"
              "<div id=l style='position:absolute;left:7px;top:9px;width:5px;height:5px'></div></div>").c_str());
  CHECK(b.abs_x("k") == 10 + 2 + 300 - 10 - 50 && b.abs_y("k") == 10 + 2 + 200 - 20 - 30);
  CHECK(b.abs_x("l") == 10 + 2 + 7 && b.abs_y("l") == 10 + 2 + 9);
  CHECK(px(b.at("p").height) == 204);   // it takes no room in the flow

  // with no positioned ancestor the viewport is the containing block; fixed boxes use it too
  Laid c(page("<div style='height:50px'></div><div id=p style='position:relative;height:60px'><div id=k style='position:absolute;top:5px;left:7px;width:1px;height:1px'></div>"
              "<div id=f style='position:fixed;top:0;left:0;width:1px;height:1px'></div></div>").c_str());
  CHECK(c.abs_x("k") == 7 && c.abs_y("k") == 50 + 5 && c.abs_x("f") == 0 && c.abs_y("f") == 0);
  Laid c2(page("<div style='height:50px'></div><div id=k style='position:absolute;top:5px;left:7px;width:1px;height:1px'></div>").c_str());
  CHECK(c2.abs_x("k") == 7 && c2.abs_y("k") == 5);
  // a fixed box inside an absolute one that the viewport holds, too (YouTube's masthead): it is laid out after the absolute box finds it
  Laid c3(page("<div id=app style='position:absolute;top:0;left:0;right:0'><div id=f style='position:fixed;top:3px;left:0;right:0'><div style='height:56px'></div></div>"
               "<div style='margin-top:60px;height:10px'></div></div>").c_str());
  CHECK(px(c3.at("f").width) == px(c3.at("app").width) && px(c3.at("f").height) == 56 && c3.abs_y("f") == 3);

  // a button taller than its content centres it (YouTube's search button: a 24px icon in a 40px button), across as well as down
  Laid c4(page("<button id=b style='height:40px;width:64px;padding:0;border:0'><div id=i style='width:24px;height:24px'></div></button>"
               "<button id=b2 style='height:40px;width:64px;padding:0;border:0'><span id=j style='display:inline-block;width:24px;height:10px'></span></button>").c_str());
  CHECK(c4.abs_y("i") - c4.abs_y("b") == 8 && c4.abs_x("j") - c4.abs_x("b2") == 20 && c4.abs_y("j") > c4.abs_y("b2") + 8);

  // ::before and ::after make boxes: one with only padding gives its element a height (YouTube's thumbnails are 16:9 so), one with text holds that text
  // (strings, escapes, attr()); an inline one sits in the line
  Laid g1(page("<style>.r:before{display:block;content:'';padding-top:50%} .t:before{display:block;content:'[' attr(data-x) '\\2022]'} .i:after{content:' tail'}</style>"
               "<div style='width:200px'><div id=r class=r></div><div id=t class=t data-x=ab></div><span id=i class=i>x</span></div>").c_str());
  CHECK(g1.ok && px(g1.at("r").height) == 100 && px(g1.at("t").height) > 0);
  auto generated_text = [&](const Laid& l, const char* id) {
    std::string out;
    const BoxId owner = l.box(id);
    for (uint64_t i = 0; i < l.tree.count(); ++i) {
      const Box& b = l.tree.box(static_cast<BoxId>(i));
      if (b.kind != BoxKind::Text || b.node != 0) continue;
      for (BoxId up = b.parent; up != kNoBox; up = l.tree.box(up).parent)
        if (up == owner) {
          out.append(b.text.view().data(), b.text.size());
          break;
        }
    }
    return out;
  };
  CHECK(generated_text(g1, "t") == "[ab\xE2\x80\xA2]" && generated_text(g1, "i") == " tail");
  // height: 100% of an inline image is of the block its line is in; a picture that is not there yet keeps the size the page gives it (not its alt text)
  Laid g2(page("<div style='width:300px;height:100px'><img id=a style='display:inline-block;width:100%;height:100%'></div>"
               "<div style='width:300px;height:100px'><span><img id=m data-missing alt=x style='display:inline-block;width:100%;height:100%'></span></div>").c_str());
  CHECK(g2.ok && px(g2.at("a").width) == 300 && px(g2.at("a").height) == 100);
  CHECK(g2.at("m").kind == BoxKind::Replaced && px(g2.at("m").width) == 300 && px(g2.at("m").height) == 100);

  // auto offsets keep the place the box would have had in the flow
  Laid d(page("<div style='height:10px'></div><div id=k style='position:absolute;width:20px;height:5px'></div>").c_str());
  CHECK(d.abs_x("k") == 0 && d.abs_y("k") == 10);
  Laid d2(page("<div id=p>ab<span id=k style='position:absolute;width:3px;height:3px'></span></div>").c_str());
  CHECK(d2.abs_x("k") == 16 && d2.abs_y("k") == 0 && d2.at("p").lines.count() == 1 && px(d2.at("p").lines[0].width) == 16);

  // left and right together stretch an auto width; auto margins centre a fixed one
  Laid e(page("<div style='position:relative;width:300px;height:50px'><div id=k style='position:absolute;left:10px;right:20px;height:5px'></div>"
              "<div id=m style='position:absolute;left:0;right:0;width:100px;margin:0 auto;height:5px'></div></div>").c_str());
  CHECK(px(e.at("k").width) == 270 && e.abs_x("k") == 10 && e.abs_x("m") == 100);

  // top and bottom stretch an auto height
  Laid f(page("<div style='position:relative;height:100px'><div id=k style='position:absolute;top:10px;bottom:20px;width:5px'></div></div>").c_str());
  CHECK(px(f.at("k").height) == 70 && f.abs_y("k") == 10);

  // an auto width is shrink-to-fit
  Laid g(page("<div style='position:relative;width:300px'><div id=k style='position:absolute'>abcd</div></div>").c_str());
  CHECK(px(g.at("k").width) == 32 && px(g.at("k").height) == 16);

  // nested: the inner box is placed against the outer one
  Laid h(page("<div id=o style='position:absolute;left:100px;top:100px;width:200px;height:200px'><div id=i style='position:absolute;left:10px;top:20px;width:5px;height:5px'></div></div>").c_str());
  CHECK(h.abs_x("i") == 110 && h.abs_y("i") == 120);

  // a positioned box is not floated even if it says so
  Laid i(page("<div style='width:200px'><div id=k style='position:absolute;float:left;width:10px;height:10px'></div>x</div>").c_str());
  CHECK(i.abs_x("k") == 0 && i.at("k").out_of_flow && !i.at("k").floated);
}

static void test_percentages() {
  // widths, margins and paddings are of the containing block's width, nested ones of their own parent's
  Laid a(page("<div id=p style='width:200px'><div id=c style='width:50%;height:10px'></div></div><div id=d style='width:50%;height:10px'></div>").c_str());
  CHECK(px(a.at("c").width) == 100 && px(a.at("d").width) == 400);
  Laid b(page("<div style='width:200px'><div id=c style='padding:10%;margin-left:5%;height:10px'></div></div>").c_str());
  CHECK(px(b.at("c").width) == 190 - 0 && b.abs_x("c") == 10 && px(b.at("c").height) == 10 + 40);   // 5% margin, 10% padding on every side (of 200px)
  // percentage heights need a given height above; without one they act as auto
  Laid c(page("<div style='height:200px'><div id=k style='height:50%'></div></div><div><div id=n style='height:50%'>x</div></div>").c_str());
  CHECK(px(c.at("k").height) == 100 && px(c.at("n").height) == 16);
  // html and body at 100% fill the viewport
  Laid d(page("<div id=k style='height:100%'></div>", "html,body{height:100%}").c_str());
  CHECK(px(d.at("k").height) == 600);
  // min and max in percent
  Laid e(page("<div id=a style='width:10%;min-width:25%;height:5px'></div><div id=b style='max-width:25%;height:5px'></div>").c_str());
  CHECK(px(e.at("a").width) == 200 && px(e.at("b").width) == 200);
  // calc() with a percentage
  Laid f(page("<div id=a style='width:calc(100% - 20px);height:5px'></div><div id=b style='width:min(50%, 100px);height:5px'></div>").c_str());
  CHECK(px(f.at("a").width) == 780 && px(f.at("b").width) == 100);
  // insets of positioned boxes are percentages of the containing block
  Laid g(page("<div style='position:relative;width:400px;height:200px'><div id=k style='position:absolute;left:10%;top:50%;width:20%;height:10%'></div></div>").c_str());
  CHECK(g.abs_x("k") == 40 && g.abs_y("k") == 100 && px(g.at("k").width) == 80 && px(g.at("k").height) == 20);
  // a picture's percentage width keeps its shape
  Laid h(page("<div style='width:300px'><img id=i style='width:50%'></div>").c_str());
  CHECK(px(h.at("i").width) == 150 && px(h.at("i").height) == 75);
  // text-indent in percent
  Laid i(page("<div id=a style='width:200px;text-indent:10%'>ab</div>").c_str());
  CHECK(px(i.at("a").fragments[0].x) == 20);
  // a percentage width inside a shrink-to-fit box (a cycle) acts as auto: the box is as wide as its content
  Laid j(page("<div style='width:500px'><span id=s style='display:inline-block'><div style='width:50%'>abcd</div></span></div>").c_str());
  CHECK(px(j.at("s").width) == 32);
}

static void test_real_fonts() {
  const std::string css_sans = "div{font-family:sans-serif}";
  auto laid = [&](const char* body, int width = 800) { return std::string(kReset) + "<style>" + css_sans + "</style>" + body + std::string(width ? "" : ""); };
  // proportional text: narrow letters take less room than wide ones
  Laid a(laid("<div><span id=n>iiiiiiii</span> <span id=w>mmmmmmmm</span></div><div id=m style='width:400px;font-family:monospace'>iiiiiiii mmmmmmmm</div>").c_str(), 800, true);
  CHECK(a.ok);
  const Box& d0 = a.tree.box(a.tree.box(a.box("n")).parent);
  CHECK(d0.lines.count() == 1 && d0.fragments.count() >= 3);
  CHECK(d0.fragments[0].width < d0.fragments[d0.fragments.count() - 1].width);   // "iiiiiiii" is narrower than "mmmmmmmm"
  // a monospaced font gives every letter the same width
  const Box& mono = a.at("m");
  CHECK(mono.fragments.count() == 1 && px(mono.lines[0].width) % 17 >= 0);
  // the height of a line is the font's: about 1.15 em for the sans, so a 16px line is 18 or 19px and a 32px line twice that
  Laid b(laid("<div id=a>x</div><div id=b style='font-size:32px'>x</div>").c_str(), 800, true);
  CHECK(px(b.at("a").height) >= 17 && px(b.at("a").height) <= 19);
  CHECK(px(b.at("b").height) >= 36 && px(b.at("b").height) <= 38);
  // bold is wider than regular, and wrapping follows the real widths
  Laid c(laid("<div><span id=r>Hamburgefonstiv</span></div><div><b id=bd>Hamburgefonstiv</b></div>").c_str(), 800, true);
  CHECK(c.at("r").children.count() == 1);
  Laid w1(laid("<div id=a style='display:inline-block'>Hamburgefonstiv</div>").c_str(), 800, true);
  Laid w2(laid("<div id=a style='display:inline-block;font-weight:700'>Hamburgefonstiv</div>").c_str(), 800, true);
  CHECK(w2.at("a").width > w1.at("a").width);
  Laid w3(laid("<div id=a style='width:60px'>aa bb cc dd ee ff gg hh</div>").c_str(), 800, true);
  CHECK(w3.at("a").lines.count() >= 4 && px(w3.at("a").lines[0].width) <= 60);
  // non-ASCII text keeps its characters (the fallback fonts have them)
  Laid x(laid("<div id=a style='display:inline-block'>caf\xC3\xA9 \xCE\xB1\xCE\xB2</div>").c_str(), 800, true);
  CHECK(x.at("a").width > LayoutUnit());
}

// --- text from right to left. Capitals stand for Hebrew letters in the markup and in what is expected (A is alef), so that the cases can be read here.
static std::string hebrew(const char* text) {
  std::string out;
  bool tag = false;
  for (const char* c = text; *c; ++c) {
    if (*c == '<') tag = true;
    if (!tag && *c >= 'A' && *c <= 'Z') {
      out += '\xD7';
      out += static_cast<char>(0x90 + (*c - 'A'));
    } else {
      out += *c;
    }
    if (*c == '>') tag = false;
  }
  return out;
}
// What line `n` of a block shows, from left to right, a character per 8px ('.': nothing there).
static std::string shown(const Laid& p, const char* id, uint64_t n = 0) {
  const Box& b = p.at(id);
  std::string out(static_cast<size_t>(px(b.width) / 8), '.');
  if (n >= b.lines.count()) return "no line";
  const LineInfo& line = b.lines[n];
  for (uint64_t i = line.first_fragment; i < line.first_fragment + line.fragment_count; ++i) {
    const Fragment& f = b.fragments[i];
    const Box& t = p.tree.box(f.box);
    int x = px(f.x) / 8;
    if (t.kind == BoxKind::Replaced || t.kind == BoxKind::InlineBlock) {
      for (int k = 0; k < px(f.width) / 8; ++k) if (x + k >= 0 && x + k < static_cast<int>(out.size())) out[static_cast<size_t>(x + k)] = '#';
    }
    if (t.kind != BoxKind::Text) continue;
    std::string letters;
    for (uint64_t k = f.text_offset; k < f.text_offset + f.text_length; ++k) {
      const uint8_t c = static_cast<uint8_t>(t.text.view()[k]);
      if (c == 0xD7) letters += static_cast<char>('A' + static_cast<uint8_t>(t.text.view()[++k]) - 0x90);
      else letters += static_cast<char>(c);
    }
    if (f.right_to_left) letters = std::string(letters.rbegin(), letters.rend());
    for (const char c : letters) {
      if (x >= 0 && x < static_cast<int>(out.size())) out[static_cast<size_t>(x)] = c;
      ++x;
    }
  }
  return out;
}
static bool shows(const char* markup, const char* expected, uint64_t line = 0, const char* css = "") {
  Laid p(page(hebrew(markup).c_str(), (std::string("#a{width:160px}") + css).c_str()).c_str());
  std::string want(expected), got = p.ok ? shown(p, "a", line) : "failed";
  if (want.size() < 20) want += std::string(20 - want.size(), '.');
  if (got == want) return true;
  printf("%s\n  expected %s\n  got      %s\n", markup, want.c_str(), got.c_str());
  return false;
}

static void test_right_to_left_lines() {
  // the order of the words, and where the line stands
  CHECK(shows("<div id=a>ABC DEF</div>", "FED CBA"));
  CHECK(shows("<div id=a dir=rtl>ABC DEF</div>", ".............FED CBA"));
  CHECK(shows("<div id=a dir=rtl>ABC def GHI</div>", ".........IHG def CBA"));
  CHECK(shows("<div id=a>abc DEF GHI jkl</div>", "abc IHG FED jkl"));
  CHECK(shows("<div id=a dir=rtl>abc, DEF!</div>", "...........!FED ,abc"));   // (what ends the sentence is at its left)
  // numbers keep their order, with what belongs to them
  CHECK(shows("<div id=a dir=rtl>ABC 123 DEF</div>", ".........FED 123 CBA"));
  CHECK(shows("<div id=a dir=rtl>A 1,234.50 B</div>", "........B 1,234.50 A"));
  CHECK(shows("<div id=a dir=rtl>A 10:30 B</div>", "...........B 10:30 A"));
  CHECK(shows("<div id=a dir=rtl>12 A</div>", "................A 12"));
  // brackets go with what is in them
  CHECK(shows("<div id=a dir=rtl>A (bc) D</div>", "............D )bc( A"));   // (the glyphs are mirrored when they are drawn)
  CHECK(shows("<div id=a>ab (CD) e</div>", "ab (DC) e"));
  // lines are broken in reading order, then each is put in order; the space at a line's end takes no room
  CHECK(shows("<div id=a dir=rtl>ABCDEFGH IJKLMNOP QRST</div>", "...PONMLKJI HGFEDCBA"));
  CHECK(shows("<div id=a dir=rtl>ABCDEFGH IJKLMNOP QRST</div>", "................TSRQ", 1));
  CHECK(shows("<div id=a dir=rtl>AB<br>cd<br>EF</div>", "..................cd", 1));
  // text next to a block is in a box of its own, which has the unicode-bidi of the one around
  Laid beside(page("<bdo id=a dir=rtl style='display:block'>abc<div id=b>def</div></bdo>").c_str());
  uint32_t turned = 0, straight = 0;
  for (uint64_t i = 0; i < beside.tree.count(); ++i) {
    for (const Fragment& f : beside.tree.box(static_cast<BoxId>(i)).fragments) turned += f.right_to_left, straight += !f.right_to_left;
  }
  CHECK(turned == 1 && straight == 1);   // (the inner block's text is not overridden: unicode-bidi is not inherited)
  // a word that is too wide sticks out at the left
  Laid wide(page(hebrew("<div id=a dir=rtl style='width:24px'>ABCDE</div>").c_str()).c_str());
  CHECK(px(wide.at("a").fragments[0].x) == -16 && px(wide.at("a").fragments[0].width) == 40);
  // a word of both directions is in several pieces, but no line ends between them
  CHECK(shows("<div id=a>abcDEFghi</div>", "abcFEDghi"));
  Laid glued(page(hebrew("<div id=a style='width:40px'>x abcDEFghi</div>").c_str()).c_str());
  CHECK(glued.at("a").lines.count() == 2);
  // preserved space at the end of a line goes to the line's end, and a tab parts the text on its sides
  CHECK(shows("<div id=a dir=rtl style='white-space:pre'>ab  </div>", "................  ab"));
  Laid pre(page(hebrew("<div id=a style='white-space:pre'>A\tB</div>").c_str()).c_str());
  CHECK(pre.at("a").fragments.count() == 3 && px(pre.at("a").fragments[0].x) == 0 && px(pre.at("a").fragments[2].x) == 56);   // (a tab counts bytes: six columns are left after a Hebrew letter)
}

static void test_direction_of_boxes() {
  // dir=auto: the first strong letter, or that of the paragraph with unicode-bidi: plaintext
  CHECK(shows("<div id=a dir=auto>12 ABC def</div>", "..........def CBA 12"));
  CHECK(shows("<div id=a dir=auto>12 abc DEF</div>", "12 abc FED"));
  CHECK(shows("<div id=a dir=auto><bdi>ABC</bdi> <script>x</script>def G</div>", "CBA def G"));   // (neither the <bdi> nor the script counts)
  CHECK(shows("<div id=a dir=auto>...</div>", "..."));
  CHECK(shows("<pre id=a dir=auto style='margin:0'>abc\nDEF g</pre>", "...............g FED", 1));
  // text-align follows the direction, the sides by name do not
  CHECK(shows("<div id=a dir=rtl style='text-align:end'>ABC</div>", "CBA"));
  CHECK(shows("<div id=a dir=rtl style='text-align:start'>ABC</div>", ".................CBA"));
  CHECK(shows("<div id=a dir=rtl style='text-align:left'>ABC</div>", "CBA"));
  CHECK(shows("<div id=a dir=rtl style='text-align:right'>ABC</div>", ".................CBA"));
  CHECK(shows("<div id=a dir=rtl style='text-align:center'>ABCD</div>", "........DCBA"));
  CHECK(shows("<div id=a dir=rtl style='text-align:justify'>ABCD</div>", "................DCBA"));
  CHECK(shows("<div style='text-align:left' dir=ltr><div id=a dir=rtl>ABC</div></div>", "CBA"));
  CHECK(shows("<div dir=rtl><div id=a dir=ltr style='text-align:match-parent'>abc</div></div>", ".................abc"));
  CHECK(shows("<div dir=rtl><div id=a dir=ltr>abc</div></div>", "abc"));
  CHECK(shows("<div id=a align=right dir=rtl>ABC</div>", ".................CBA"));
  CHECK(shows("<div id=a dir=rtl style='text-indent:16px'>ABC</div>", "...............CBA"));
  // embeddings, isolates and overrides of inline boxes
  CHECK(shows("<div id=a>ab <span dir=rtl>CD 12</span>, ef</div>", "ab 12 DC, ef"));
  CHECK(shows("<div id=a dir=rtl>AB <span dir=ltr>cd EF 1</span> GH</div>", ".......HG cd 1 FE BA"));
  CHECK(shows("<div id=a><bdo dir=rtl>abc 12</bdo></div>", "21 cba"));
  CHECK(shows("<div id=a><bdo dir=ltr>ABC</bdo> x</div>", "ABC x"));
  CHECK(shows("<div id=a><bdi>AB</bdi>: 3 x</div>", "BA: 3 x"));
  CHECK(shows("<div id=a><span>AB</span>: 3 x</div>", "3 :BA x"));
  CHECK(shows("<div id=a style='direction:rtl;unicode-bidi:bidi-override'>abc</div>", ".................cba"));
  CHECK(shows("<div id=a><span style='direction:rtl;unicode-bidi:embed'>a B</span></div>", "B a"));
  CHECK(shows("<div id=a dir=rtl>AB<br><span dir=ltr>C 1<br>D 2</span></div>", ".................2 D", 2));   // (the span's direction starts again in each paragraph)
  // controls in the text itself
  CHECK(shows("<div id=a dir=rtl>AB <img style='width:24px;height:8px'> CD</div>", "...........DC ### BA"));
  // the edges of inline boxes: a box's start is at the right when it runs from right to left
  const char* css = "span{padding-left:8px;padding-right:24px}";
  CHECK(shows("<div id=a dir=rtl>A<span>BC</span>D</div>", "............D.CB...A", 0, css));
  Laid e(page(hebrew("<div id=a dir=rtl>A<span id=s>BC</span>D</div>").c_str(), (std::string("#a{width:160px}") + css).c_str()).c_str());
  const Box& a = e.at("a");
  CHECK(px(a.lines[0].width) == 64);
  for (const Fragment& f : a.fragments)
    if (e.tree.box(f.box).kind == BoxKind::Inline) CHECK(px(f.x) == 104 && px(f.width) == 48 && f.starts_box && f.ends_box);   // D 8, the span 8+16+24, A 8
  // an inline box whose text is seen in two places comes in two pieces, with its left edge on the first and its right edge on the second
  Laid two(page(hebrew("<div id=a>ab <span style='padding:0 8px'>cd EF</span> GH ij</div>").c_str()).c_str());
  int pieces = 0;
  for (const Fragment& f : two.at("a").fragments) {
    if (two.tree.box(f.box).kind != BoxKind::Inline) continue;
    ++pieces;
    if (f.starts_box) CHECK(px(f.x) == 24 && px(f.width) == 32 && !f.ends_box);   // [ cd_
    else CHECK(f.ends_box && px(f.x) == 80 && px(f.width) == 24);                 // HG_ then FE ]
  }
  CHECK(pieces == 2);
}

static void test_right_to_left_blocks() {
  // a block narrower than its container stands at the right, floats and lists start there
  Laid a(page(hebrew("<div dir=rtl id=o><div id=b style='width:100px;height:10px'></div><div id=l style='width:100px;height:10px;margin-left:auto;margin-right:0'></div>"
              "<div id=f style='float:inline-start;width:50px;height:10px'></div><ul id=u><li id=i>ABC</li></ul></div>").c_str()).c_str());
  CHECK(a.abs_x("b") == 700 && a.abs_x("l") == 700 && a.abs_x("f") == 750);
  Laid u(hebrew("<body style='margin:0'><ul dir=rtl id=u><li id=i>ABC</li></ul><ol id=o style='direction:rtl'><li id=j>ABC</li></ol><blockquote dir=rtl id=q>A</blockquote>").c_str());
  CHECK(u.abs_x("i") == 0 && px(u.at("i").width) > 700 && px(u.at("i").width) < 790);   // (the room for the marker is at the right)
  CHECK(px(u.at("j").width) == px(u.at("i").width) && u.abs_x("j") == 0);
  CHECK(u.abs_x("q") == 0 && px(u.at("q").width) < 790);
  for (const char* id : {"i", "j"}) {
    const Box& li = u.at(id);
    bool found = false;
    for (const BoxId c : li.children)
      if (u.tree.box(c).kind == BoxKind::Marker) found = u.tree.box(c).x == li.width;
    CHECK(found);
  }
  // the page as a whole runs as <html> does
  Laid h(hebrew("<html dir=rtl><body style='margin:0;width:200px'><p id=p style='margin:0'>A</p>").c_str());
  CHECK(h.abs_x("p") == 600);
  // a positioned box without left or right stays where it would have been: its right edge at the line's start
  Laid s(page("<div dir=rtl style='position:relative;width:400px'><div id=p style='position:absolute;width:50px;height:5px'></div></div>"
              "<div dir=rtl style='position:relative;width:400px'><div id=q style='position:absolute;width:50px;height:5px;left:10px;right:20px'></div></div>").c_str());
  CHECK(s.abs_x("p") == 350 && s.abs_x("q") == 330);
  // flex and grid: a row starts at the right, so do the lines of a column; left and right stay what they are
  Laid f(page("<div dir=rtl id=r style='display:flex'><div id=x style='width:50px;height:9px'></div><div id=y style='width:60px'></div></div>"
              "<div dir=rtl style='display:flex;flex-direction:column;align-items:flex-start'><div id=z style='width:50px;height:9px'></div></div>"
              "<div dir=rtl style='display:grid;grid-template-columns:100px 200px'><div id=g style='height:5px'></div><div id=k style='width:30px;justify-self:start'></div>"
              "<div id=m style='width:30px;justify-self:left'></div></div>").c_str());
  CHECK(f.abs_x("x") == 750 && f.abs_x("y") == 690 && f.abs_x("z") == 750);
  CHECK(f.abs_x("g") == 700 && f.abs_x("k") == 670 && f.abs_x("m") == 700);
}

static void test_arabic_joins_in_lines() {
  // (with the bundled fonts) letters join across tokens and boxes: a word is as wide in pieces as it is in one
  const char* word = "\xD8\xA8\xD9\x8A\xD8\xAA";   // beh yeh teh
  auto width = [](const std::string& body) {
    Laid p(page(body.c_str()).c_str(), 800, true);
    return p.at("a").width;
  };
  const std::string open = "<div id=a style='display:inline-block'>", w(word);
  const LayoutUnit whole = width(open + w + "</div>");
  CHECK(whole == width(open + w.substr(0, 2) + "<b style='font-weight:400'>" + w.substr(2, 2) + "</b>" + w.substr(4) + "</div>"));
  CHECK(whole != width(open + w.substr(0, 2) + "<bdi>" + w.substr(2, 2) + "</bdi>" + w.substr(4) + "</div>"));   // (but not across an isolate)
  // text that may be broken anywhere is not cut between a letter and its mark, nor in a lam-alef
  const std::string marked = "\xD8\xA8\xD9\x8E\xD9\x84\xD8\xA7\xD8\xA8\xD9\x8E\xD9\x84\xD8\xA7";   // beh fatha lam alef, twice
  Laid cut(page(("<div id=a style='width:6px;word-break:break-all'>" + marked + "</div>").c_str()).c_str(), 800, true);
  CHECK(cut.at("a").lines.count() == 4);
  for (const Fragment& f : cut.at("a").fragments) CHECK(f.text_length == 4 && f.right_to_left);
  CHECK(cut.at("a").fragments.count() == 4 && cut.at("a").fragments[0].join_after && !cut.at("a").fragments[0].join_before && cut.at("a").fragments[1].join_before);
}

// Random content: every fragment stays inside its line, text is in reading order without a gap, and the pieces of a line do not overlap.
static void test_random_directions() {
  uint32_t seed = 12345;
  auto next = [&](uint32_t n) { seed = seed * 1103515245u + 12345u; return (seed >> 16) % n; };
  const char* parts[] = {"A", "BC ", "d", "ef ", "12", "3.5", " ", "(", ")", "<span dir=rtl>", "<span dir=ltr>", "<bdi>", "<bdo dir=rtl>", "</span>", "</bdi>", "</bdo>", "<br>", "<b style='padding:0 8px'>", "</b>",
                         "\xE2\x80\x8F", "\xE2\x81\xA7", "\xE2\x81\xA9", "\xD8", "\xF0\x90", "<img style='width:16px;height:8px'>", "<i style='position:absolute'>x</i>", "\xE2\x80\xAE", "\xE2\x80\xAC", "<b></b>"};
  for (int round = 0; round < 1500; ++round) {
    std::string body = next(2) ? "<div id=a dir=rtl style='width:80px'>" : next(3) ? "<div id=a style='width:80px'>" : "<div id=a dir=auto style='width:80px;white-space:pre-wrap;unicode-bidi:plaintext'>";
    const uint32_t n = 1 + next(30);
    for (uint32_t i = 0; i < n; ++i) body += parts[next(sizeof parts / sizeof *parts)];
    Laid p(page(hebrew(body.c_str()).c_str()).c_str());
    CHECK(p.ok);
    if (!p.ok) break;
    if (p.box("a") == kNoBox) continue;
    const Box& b = p.at("a");
    for (const LineInfo& line : b.lines) {
      LayoutUnit sum;
      int64_t boxes_left = 0;
      for (uint64_t i = line.first_fragment; i < line.first_fragment + line.fragment_count; ++i) {
        const Fragment& f = b.fragments[i];
        const Box& t = p.tree.box(f.box);
        CHECK(f.x >= line.x && f.x + f.width <= line.x + line.width);
        CHECK(f.width >= LayoutUnit());
        if (t.kind == BoxKind::Inline) { ++boxes_left; continue; }
        sum += f.width;
        for (uint64_t k = i + 1; k < line.first_fragment + line.fragment_count; ++k) {
          const Fragment& g = b.fragments[k];
          if (p.tree.box(g.box).kind == BoxKind::Inline) continue;
          CHECK(f.width.is_zero() || g.width.is_zero() || f.x + f.width <= g.x || g.x + g.width <= f.x);
          if (g.box == f.box) CHECK(g.text_offset >= f.text_offset + f.text_length);
        }
      }
      CHECK(sum <= line.width);
    }
    if (g_failed) { printf("in: %s\n", body.c_str()); break; }
  }
}

static void test_robustness() {
  // deep nesting and empty pages do not crash; a page with no body still lays out
  std::string deep;
  for (int i = 0; i < 300; ++i) deep += "<div>";
  deep += "x";
  Laid a(page(deep.c_str()).c_str());
  CHECK(a.ok);
  Laid b("");
  CHECK(!b.ok || b.tree.count() >= 1);
  Laid c(page("<div id=a style='width:99999999px;margin-left:99999999px;height:99999999px'>x</div>").c_str());
  CHECK(c.ok && c.at("a").width.raw() > 0);
}

// layout::collapse_text has to make the same text out of a text node as the layout did: ranges and carets are measured with it.
static void test_collapsed_text() {
  static const char* const kSpaces[] = {"normal", "nowrap", "pre", "pre-wrap", "pre-line", "break-spaces"};
  static const char* const kCases[] = {"none", "uppercase", "lowercase", "capitalize"};
  static const char* const kBits[] = {" ", "  ", "\n", "\t", "a", "Bc", "d\xC3\xA9", "\xE2\x80\x8B", "\xC2\xAD", "\xC2\xA0", "x-y", ".", " \n "};
  uint32_t seed = 12345, checked = 0;
  const auto random = [&seed](uint32_t n) { seed = seed * 1103515245 + 12345; return (seed >> 16) % n; };
  for (int round = 0; round < 1500; ++round) {
    const auto words = [&] {
      std::string w;
      for (uint32_t i = random(9); i > 0; --i) w += kBits[random(sizeof(kBits) / sizeof(kBits[0]))];
      return w;
    };
    const std::string html = std::string("<!doctype html><p style='white-space:") + kSpaces[random(6)] + ";text-transform:" + kCases[random(4)] + "'>" + words() + "<b>" + words() + "</b>" + words() + "<br>" + words() + "</p>";
    Laid p(html.c_str(), 60);
    CHECK(p.ok);
    for (uint64_t i = 0; i < p.tree.count(); ++i) {
      const Box& b = p.tree.box(static_cast<BoxId>(i));
      const dom::Node* n = b.kind == BoxKind::Text && b.node ? p.doc.by_serial(b.node) : nullptr;
      if (!n || !n->is_text()) continue;
      uint32_t ends[3] = {0, static_cast<uint32_t>(n->data.size() / 2), static_cast<uint32_t>(n->data.size())};
      String text(g_alloc);
      CHECK(layout::collapse_text(b.style, n->data.view(), b.text.size() > 0 && b.text[0] == ' ', ArrayView<uint32_t>(ends, 3), &text));
      const bool same = text.view().equals(b.text.view());
      CHECK(same && ends[0] == 0 && ends[1] <= ends[2] && ends[2] == text.size());
      if (!same) {
        printf("  %s\n  laid out [%.*s] collapsed [%.*s]\n", html.c_str(), static_cast<int>(b.text.size()), b.text.data(), static_cast<int>(text.size()), text.data());
        return;
      }
      ++checked;
    }
  }
  CHECK(checked > 3000);
}

// The sizes of pictures from styles, attributes, limits and shapes; those of pictures that are not there yet are the same where the page says enough.
static void test_picture_shapes() {
  const auto is = [](const char* img, int w, int h, const char* css = "") {
    const Laid p(page((std::string("<div style='width:400px'>") + img + "</div>").c_str(), css).c_str());
    const bool same = p.ok && p.box("i") != kNoBox && px(p.at("i").width) == w && px(p.at("i").height) == h;
    if (!same && p.box("i") != kNoBox) printf("  %s {%s}: %d x %d\n", img, css, px(p.at("i").width), px(p.at("i").height));
    return same;
  };
  for (const std::string kind : {"<img id=i ", "<img id=i data-lazy alt=x ", "<img id=i data-missing "}) {
    const auto img = [&](const char* attributes) { return kind + attributes + ">"; };
    const bool there = kind == "<img id=i ";
    CHECK(is(img("width=200 height=80").c_str(), 200, 80));
    // `auto` in a style sheet takes the place of an attribute: what is there has its own shape, what is not that of the attributes
    CHECK(is(img("width=800 height=400").c_str(), 400, 200, "img{max-width:100%;height:auto}"));
    CHECK(is(img("width=800 height=200").c_str(), 400, there ? 200 : 100, "img{max-width:100%;height:auto}"));
    CHECK(is(img("width=800 height=400").c_str(), 300, 150, "img{width:300px;height:auto}"));
    CHECK(is(img("width=800 height=400").c_str(), 120, 60, "img{height:60px;width:auto}"));
    CHECK(is(img("width=800 height=400").c_str(), 400, 400, "img{max-width:100%}"));
    CHECK(is(img("width=800 height=400").c_str(), there ? 100 : 0, there ? 50 : 0, "img{width:auto;height:auto}"));
    CHECK(is(img("").c_str(), 160, 90, "img{width:160px;aspect-ratio:16/9}"));
    CHECK(is(img("").c_str(), 160, 100, "img{width:160px;aspect-ratio:1.6;box-sizing:border-box;padding:10px}"));
    CHECK(is(img("").c_str(), 160, there ? 80 : 90, "img{width:160px;aspect-ratio:auto 16/9}"));
    CHECK(is(img("width=100 height=0").c_str(), 100, 0));
  }
  // limits keep the shape (CSS 2.1, 10.4): the picture is 100 x 50
  CHECK(is("<img id=i>", 100, 50));
  CHECK(is("<img id=i>", 40, 20, "img{max-width:40px}"));
  CHECK(is("<img id=i>", 20, 10, "img{max-height:10px}"));
  CHECK(is("<img id=i>", 20, 10, "img{max-width:40px;max-height:10px}"));
  CHECK(is("<img id=i>", 40, 20, "img{max-width:40px;max-height:30px}"));
  CHECK(is("<img id=i>", 300, 150, "img{min-width:300px}"));
  CHECK(is("<img id=i>", 300, 150, "img{min-width:200px;min-height:150px}"));
  CHECK(is("<img id=i>", 40, 70, "img{max-width:40px;min-height:70px}"));
  CHECK(is("<img id=i>", 300, 20, "img{min-width:300px;max-height:20px}"));
  CHECK(is("<img id=i>", 40, 30, "img{max-width:40px;min-height:30px}"));
  CHECK(is("<img id=i style='width:300px'>", 80, 40, "img{max-width:80px}"));
  // the alternative text is for a picture that does not come, not for one that waits
  const Laid alt(page("<img id=a data-missing alt=text><img id=b data-lazy alt=text>").c_str());
  CHECK(alt.at("a").kind == BoxKind::Inline && alt.at("b").kind == BoxKind::Replaced && px(alt.at("b").width) == 0);
}

int main() {
  {
  font::FontSet fonts(g_alloc);
  fonts.add_bundled_fonts();
  g_fonts = &fonts;
  test_block_stacking_and_sizes();
  test_margin_collapsing();
  test_inline_layout();
  test_inline_boxes_and_atomics();
  test_box_generation();
  test_lists();
  test_intrinsic_sizes();
  test_floats();
  test_positioning();
  test_percentages();
  test_real_fonts();
  test_right_to_left_lines();
  test_direction_of_boxes();
  test_right_to_left_blocks();
  test_arabic_joins_in_lines();
  test_random_directions();
  test_collapsed_text();
  test_picture_shapes();
  test_robustness();
  g_fonts = nullptr;
  }
  CHECK(g_alloc.live == 0);
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("layout tests passed\n");
  return 0;
}
