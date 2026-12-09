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

// Host test of the presentation model (src/Presentation/Deck.hpp) and its painter: the layouts of new slides, changes to a slide as undo
// steps (with typing that joins, grouped changes and changes given up), the list of slides, the limits, every allocation failing in turn,
// and slides drawn into a picture. The .pptx file has its own test (PptxTest). Run with tests/run_host_tests.sh PresentationTest (ASan
// and UBSan).

#include <stdio.h>
#include <stdlib.h>

#include <algorithm>
#include <string>
#include <vector>

#include "Font/FontSet.hpp"
#include "Graphics/Graphics2D/Software/SoftwareRenderer2D.hpp"
#include "Presentation/Deck.hpp"
#include "Presentation/SlidePainter.hpp"

using namespace presentation;
using wordprocessor::Position;
using wordprocessor::Range;

static int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAILED line %d: %s\n", __LINE__, #cond); ++g_failed; } } while (0)

namespace {

struct TestAllocator final : allocators::IAllocator {
  int64_t left = -1;   // allocations that still succeed; -1: all of them
  int64_t live = 0;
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

std::string str(StringView v) { return std::string(v.data(), v.size()); }

std::string text_of(const Shape& shape) {
  String out(shape.text.allocator());
  CHECK(shape.text.text(&out));
  return str(out.view());
}

// Types `text` at the end of a shape's text, as one change of the kind typing is.
bool type(Deck& deck, uint32_t slide, uint32_t shape_id, const char* text) {
  SlideEdit edit(deck, slide, EditKind::Typing, shape_id);
  if (!edit) return false;
  Shape* shape = edit.slide().find(shape_id);
  if (!shape) return false;
  Position end;
  if (shape->text.replace(Range{shape->text.end(), shape->text.end()}, StringView(text), nullptr, wordprocessor::EditKind::Typing, &end) != Status::Ok) {
    edit.cancel();
    return false;
  }
  return true;
}

void test_layouts() {
  TestAllocator a;
  {
    Deck deck(a);
    CHECK(deck.reset() == Status::Ok && deck.slide_count() == 1 && deck.width() == Deck::kDefaultWidth && deck.height() == Deck::kDefaultHeight);
    CHECK(!deck.modified() && !deck.can_undo() && !deck.can_redo());
    const Slide& first = deck.slide(0);
    CHECK(first.shape_count() == 2 && first.shape(0).placeholder == Placeholder::Title && first.shape(1).placeholder == Placeholder::Subtitle);
    CHECK(first.shape(0).text_empty() && first.shape(0).has_text_body() && first.shape(0).anchor == Anchor::Bottom && first.background == 0xFFFFFFFF && first.transition == Transition::None);
    CHECK(first.shape(0).text.paragraph(0).style().alignment == wordprocessor::Alignment::Center && first.shape(0).text.paragraph(0).style_at(0).size == 108);
    CHECK(first.shape(0).id != 0 && first.shape(0).id != first.shape(1).id && first.find(first.shape(1).id) == &first.shape(1) && first.index_of(first.shape(1).id) == 1 && first.index_of(999) == -1);
    // Every placeholder is inside the slide.
    CHECK(deck.insert_slide(1, SlideLayout::TitleAndContent) == Status::Ok && deck.insert_slide(2, SlideLayout::TitleOnly) == Status::Ok && deck.insert_slide(3, SlideLayout::Blank) == Status::Ok);
    CHECK(deck.slide(1).shape_count() == 2 && deck.slide(1).shape(1).placeholder == Placeholder::Body && deck.slide(2).shape_count() == 1 && deck.slide(3).shape_count() == 0);
    for (uint32_t s = 0; s < deck.slide_count(); ++s)
      for (uint32_t i = 0; i < deck.slide(s).shape_count(); ++i) {
        const Box& box = deck.slide(s).shape(i).box;
        CHECK(box.x >= 0 && box.y >= 0 && box.x + box.width <= deck.width() && box.y + box.height <= deck.height() && box.width >= 1440);
      }
    // The body's text is smaller than the title's.
    CHECK(placeholder_text_style(Placeholder::Body).size < placeholder_text_style(Placeholder::Title).size);
    // A presentation of another size has its placeholders in the same places of the slide.
    deck.start(9600, 10800);
    Slide* slide = deck.append_slide();
    CHECK(slide && deck.apply_layout(slide, SlideLayout::TitleAndContent) == Status::Ok && deck.finish() && deck.slide_count() == 1 && !deck.modified());
    CHECK(deck.slide(0).shape(0).box.x == 600 && deck.slide(0).shape(0).box.width == 8400 && deck.slide(0).shape(0).box.y == 500);
    // Sizes are kept within the limits; a presentation without slides gets one.
    deck.start(1, 1u << 30);
    CHECK(deck.width() == Deck::kMinSide && deck.height() == Deck::kMaxSide && deck.slide_count() == 0 && deck.finish() && deck.slide_count() == 1);
  }
  CHECK(a.live == 0);
}

void test_slide_shapes() {
  TestAllocator a;
  {
    Slide slide(a);
    const uint64_t r0 = slide.revision();
    Shape* box = slide.add_shape(ShapeKind::Rectangle, Box{100, 200, 3000, 2000});
    Shape* line = slide.add_shape(ShapeKind::Line, Box{0, 0, 500, 500});
    CHECK(box && line && slide.shape_count() == 2 && box->id != line->id && box->kind == ShapeKind::Rectangle && !line->has_text_body() && box->has_text_body());
    CHECK(box->text.paragraph_count() == 1 && box->text_empty() && box->text_serial != line->text_serial);
    box->fill = 0xFF336699;
    Position end;
    CHECK(box->text.replace(Range{box->text.end(), box->text.end()}, "inside", nullptr, wordprocessor::EditKind::Typing, &end) == Status::Ok);
    Shape* copy = slide.add_copy(*box);
    CHECK(copy && copy->id != box->id && copy->fill == 0xFF336699 && copy->box == box->box && text_of(*copy) == "inside" && copy->text_serial != box->text_serial && slide.shape_count() == 3);
    const uint32_t box_id = box->id, line_id = line->id, copy_id = copy->id;
    // The stack: the bottom one first.
    CHECK(slide.index_of(box_id) == 0 && !slide.send_to_back(box_id) && slide.bring_to_front(box_id) && slide.index_of(box_id) == 2 && slide.index_of(line_id) == 0);
    CHECK(!slide.bring_to_front(box_id) && slide.send_to_back(copy_id) && slide.index_of(copy_id) == 0 && !slide.bring_to_front(999) && !slide.send_to_back(999));
    CHECK(slide.remove_shape(line_id) && !slide.remove_shape(line_id) && slide.shape_count() == 2 && slide.find(line_id) == nullptr);
    // A new shape never gets the id of one that was removed (an undo step may bring that one back).
    Shape* again = slide.add_shape(ShapeKind::Ellipse, Box{0, 0, 200, 200});
    CHECK(again && again->id != line_id && again->id != box_id && again->id != copy_id);
    (void)r0;
    // The slide is full at kMaxShapes.
    while (slide.shape_count() < Slide::kMaxShapes) CHECK(slide.add_shape(ShapeKind::Rectangle, Box{0, 0, 200, 200}) != nullptr);
    CHECK(slide.add_shape(ShapeKind::Rectangle, Box{0, 0, 200, 200}) == nullptr && slide.add_copy(slide.shape(0)) == nullptr);
  }
  CHECK(a.live == 0);
}

void test_undo() {
  TestAllocator a;
  {
    Deck deck(a);
    CHECK(deck.reset() == Status::Ok);
    const uint32_t title = deck.slide(0).shape(0).id, subtitle = deck.slide(0).shape(1).id;
    const uint64_t revision = deck.slide(0).revision();
    // A change to a slide is one step; undoing it gives the saved state back.
    {
      SlideEdit edit(deck, 0);
      CHECK(static_cast<bool>(edit));
      edit.slide().background = 0xFF102030;
      edit.slide().transition = Transition::Fade;
    }
    CHECK(deck.modified() && deck.can_undo() && !deck.can_redo() && deck.slide(0).background == 0xFF102030 && deck.slide(0).revision() != revision);
    Deck::Change where;
    where.slide = 77;
    CHECK(deck.undo(&where) && where.slide == 0 && where.shape == 0 && deck.slide(0).background == 0xFFFFFFFF && deck.slide(0).transition == Transition::None && !deck.modified() && deck.can_redo());
    CHECK(!deck.undo(&where));
    CHECK(deck.redo(&where) && deck.slide(0).background == 0xFF102030 && deck.slide(0).transition == Transition::Fade && deck.modified() && !deck.redo(&where));
    // A change that is given up leaves no step, and the slide as it was.
    {
      SlideEdit edit(deck, 0);
      edit.slide().background = 0xFF000000;
      CHECK(edit.slide().remove_shape(title));
      edit.cancel();
    }
    CHECK(deck.slide(0).background == 0xFF102030 && deck.slide(0).shape_count() == 2 && deck.slide(0).find(title) != nullptr);
    CHECK(deck.undo(&where) && !deck.can_undo());
    // There is no such slide: the change cannot be made.
    {
      SlideEdit edit(deck, 5);
      CHECK(!static_cast<bool>(edit));
    }
    CHECK(!deck.can_undo());

    // Typing into one shape joins into one step; another shape, or a break, starts a new one.
    CHECK(type(deck, 0, title, "a") && type(deck, 0, title, "b") && type(deck, 0, title, "c") && text_of(*deck.slide(0).find(title)) == "abc");
    CHECK(type(deck, 0, subtitle, "x") && type(deck, 0, subtitle, "y"));
    deck.break_typing();
    CHECK(type(deck, 0, subtitle, "z") && text_of(*deck.slide(0).find(subtitle)) == "xyz");
    CHECK(deck.undo(&where) && where.shape == subtitle && text_of(*deck.slide(0).find(subtitle)) == "xy");
    CHECK(deck.undo(&where) && where.shape == subtitle && text_of(*deck.slide(0).find(subtitle)).empty() && text_of(*deck.slide(0).find(title)) == "abc");
    CHECK(deck.undo(&where) && where.shape == title && text_of(*deck.slide(0).find(title)).empty() && !deck.can_undo() && !deck.modified());
    CHECK(deck.redo(&where) && deck.redo(&where) && deck.redo(&where) && !deck.can_redo() && text_of(*deck.slide(0).find(subtitle)) == "xyz" && text_of(*deck.slide(0).find(title)) == "abc");
    // Typing does not join across a save: what was saved stays a state undo can stop at.
    deck.mark_saved();
    CHECK(!deck.modified() && type(deck, 0, subtitle, "!") && deck.modified() && deck.undo(&where) && !deck.modified() && text_of(*deck.slide(0).find(subtitle)) == "xyz");
    // A new change drops what could be redone.
    CHECK(deck.can_redo() && type(deck, 0, title, "d") && !deck.can_redo());
    // Notes join with notes, not with typing.
    for (const char* notes : {"S", "Sa", "Say"}) {
      SlideEdit edit(deck, 0, EditKind::Notes);
      CHECK(edit && edit.slide().notes.assign(notes));
    }
    CHECK(str(deck.slide(0).notes.view()) == "Say" && deck.undo(&where) && deck.slide(0).notes.empty() && text_of(*deck.slide(0).find(title)) == "abcd");

    // Changes made in a group are undone and redone together.
    CHECK(deck.insert_slide(1, SlideLayout::Blank) == Status::Ok && deck.insert_slide(2, SlideLayout::Blank) == Status::Ok);
    {
      DeckGroup group(deck);
      for (uint32_t i = 0; i < deck.slide_count(); ++i) {
        SlideEdit edit(deck, i);
        CHECK(static_cast<bool>(edit));
        edit.slide().background = 0xFF000080;
      }
    }
    CHECK(deck.slide(0).background == 0xFF000080 && deck.slide(2).background == 0xFF000080);
    CHECK(deck.undo(&where) && deck.slide(0).background == 0xFFFFFFFF && deck.slide(1).background == 0xFFFFFFFF && deck.slide(2).background == 0xFFFFFFFF && deck.slide_count() == 3);
    CHECK(deck.redo(&where) && deck.slide(0).background == 0xFF000080 && deck.slide(1).background == 0xFF000080 && deck.slide(2).background == 0xFF000080 && !deck.can_redo());

    // The history holds kMaxUndoSteps steps; the oldest go first.
    for (uint32_t i = 0; i < Deck::kMaxUndoSteps + 50; ++i) {
      SlideEdit edit(deck, 1);
      edit.slide().background = 0xFF000000 | i;
    }
    uint32_t steps = 0;
    while (deck.undo(&where)) ++steps;
    CHECK(steps == Deck::kMaxUndoSteps && deck.slide(1).background == (0xFF000000 | 49) && deck.modified());
  }
  CHECK(a.live == 0);
}

void test_slide_list() {
  TestAllocator a;
  {
    Deck deck(a);
    CHECK(deck.reset() == Status::Ok);
    auto mark = [&](uint32_t index, uint32_t color) {
      SlideEdit edit(deck, index);
      CHECK(static_cast<bool>(edit));
      edit.slide().background = color;
    };
    auto order = [&] {
      std::string out;
      for (uint32_t i = 0; i < deck.slide_count(); ++i) out += static_cast<char>('0' + (deck.slide(i).background & 0xF));
      return out;
    };
    mark(0, 0xFF000001);
    CHECK(deck.insert_slide(1, SlideLayout::TitleAndContent) == Status::Ok && deck.insert_slide(2, SlideLayout::Blank) == Status::Ok && deck.insert_slide(0, SlideLayout::Blank) == Status::Ok);
    CHECK(deck.insert_slide(9, SlideLayout::Blank) == Status::InvalidData && deck.slide_count() == 4);
    mark(0, 0xFF000000);
    mark(2, 0xFF000002);
    mark(3, 0xFF000003);
    CHECK(order() == "0123");
    deck.mark_saved();
    Deck::Change where;
    // Moving, and back.
    CHECK(deck.move_slide(0, 3) == Status::Ok && order() == "1230" && deck.move_slide(2, 0) == Status::Ok && order() == "3120" && deck.move_slide(1, 1) == Status::Ok);
    CHECK(deck.move_slide(4, 0) == Status::InvalidData && deck.move_slide(0, 4) == Status::InvalidData);
    while (deck.modified()) CHECK(deck.undo(&where));
    CHECK(order() == "0123");
    CHECK(deck.redo(&where) && order() == "1230" && where.slide == 3 && deck.undo(&where) && where.slide == 0);
    // A copy stands right after its original, with everything it has, and is a slide of its own.
    CHECK(type(deck, 1, deck.slide(1).shape(0).id, "copy me") && deck.duplicate_slide(1) == Status::Ok && deck.slide_count() == 5 && order() == "01123");
    CHECK(text_of(deck.slide(2).shape(0)) == "copy me" && deck.slide(2).revision() != deck.slide(1).revision() && deck.slide(2).shape(0).text_serial != deck.slide(1).shape(0).text_serial);
    CHECK(type(deck, 2, deck.slide(2).shape(0).id, "!") && text_of(deck.slide(1).shape(0)) == "copy me" && text_of(deck.slide(2).shape(0)) == "copy me!");
    CHECK(deck.duplicate_slide(7) == Status::InvalidData);
    // Removing: undo brings the very slide back.
    CHECK(deck.remove_slide(2) == Status::Ok && order() == "0123" && deck.undo(&where) && where.slide == 2 && order() == "01123" && text_of(deck.slide(2).shape(0)) == "copy me!");
    CHECK(deck.redo(&where) && order() == "0123" && deck.remove_slide(9) == Status::InvalidData);
    // A presentation keeps one slide at least.
    CHECK(deck.remove_slide(0) == Status::Ok && deck.remove_slide(0) == Status::Ok && deck.remove_slide(0) == Status::Ok && deck.slide_count() == 1 && deck.remove_slide(0) == Status::InvalidData);
    CHECK(deck.undo(&where) && deck.undo(&where) && deck.undo(&where) && order() == "0123");
    // reset() forgets everything.
    CHECK(deck.reset() == Status::Ok && deck.slide_count() == 1 && !deck.can_undo() && !deck.can_redo() && !deck.modified());
  }
  CHECK(a.live == 0);
  // No more than kMaxSlides.
  {
    Deck deck(a);
    deck.start(Deck::kDefaultWidth, Deck::kDefaultHeight);
    for (uint32_t i = 0; i < Deck::kMaxSlides; ++i) CHECK(deck.append_slide() != nullptr);
    CHECK(deck.append_slide() == nullptr && deck.finish() && deck.insert_slide(0, SlideLayout::Blank) == Status::TooLarge && deck.duplicate_slide(0) == Status::TooLarge &&
          deck.slide_count() == Deck::kMaxSlides && !deck.can_undo());
  }
  CHECK(a.live == 0);
}

// Every allocation of a session fails in turn: nothing leaks, nothing is half done, and the presentation stays usable.
void test_out_of_memory() {
  TestAllocator a;
  bool finished = false;
  for (int64_t budget = 0; budget < 4000 && !finished; ++budget) {
    {
      Deck deck(a);
      a.left = budget;
      bool ok = deck.reset() == Status::Ok;
      if (ok) {
        const uint32_t title = deck.slide(0).shape(0).id;
        ok = type(deck, 0, title, "Title") && deck.insert_slide(1, SlideLayout::TitleAndContent) == Status::Ok && deck.duplicate_slide(0) == Status::Ok;
        if (ok) {
          SlideEdit edit(deck, 1);
          ok = static_cast<bool>(edit);
          if (ok) {
            ok = edit.slide().add_shape(ShapeKind::Ellipse, Box{10, 10, 900, 900}) != nullptr && edit.slide().notes.assign("notes");
            if (!ok) edit.cancel();
          }
        }
        ok = ok && deck.move_slide(0, 2) == Status::Ok && deck.remove_slide(1) == Status::Ok;
        Deck::Change where;
        // (undo and redo may fail for want of memory: then nothing changes)
        const uint32_t before = deck.slide_count();
        while (deck.undo(&where)) {}
        while (deck.redo(&where)) {}
        if (ok && !deck.can_redo()) CHECK(deck.slide_count() == 2);
        (void)before;
        // What is there is whole.
        CHECK(deck.slide_count() >= 1);
        for (uint32_t s = 0; s < deck.slide_count(); ++s)
          for (uint32_t i = 0; i < deck.slide(s).shape_count(); ++i) CHECK(deck.slide(s).shape(i).text.paragraph_count() >= 1 && deck.slide(s).shape(i).id != 0);
      }
      finished = ok && a.left > 0;
      a.left = -1;
    }
    CHECK(a.live == 0);
  }
  CHECK(finished);
}

uint32_t pixel(const std::vector<uint32_t>& pixels, uint32_t width, int32_t x, int32_t y) { return pixels[static_cast<size_t>(y) * width + static_cast<size_t>(x)] | 0xFF000000; }

void test_painter() {
  // Twips and pixels: 1500 twips are 100 pixels at 100%.
  CHECK(SlidePainter::to_pixels(1500, 100) == 100 && SlidePainter::to_pixels(19200, 100) == 1280 && SlidePainter::to_pixels(19200, 25) == 320 && SlidePainter::to_pixels(-1, 100) == -1 &&
        SlidePainter::to_pixels(-1500, 100) == -100);
  CHECK(SlidePainter::to_twips(100, 100) == 1500 && SlidePainter::to_twips(320, 25) == 19200 && SlidePainter::to_twips(-10, 200) == -75 && SlidePainter::to_twips(5, 0) == 7500);
  CHECK(SlidePainter::clamp_zoom(1) == SlidePainter::kMinZoom && SlidePainter::clamp_zoom(100000) == SlidePainter::kMaxZoom && SlidePainter::clamp_zoom(130) == 130);
  const SlidePainter::PixelBox box = SlidePainter::pixel_box(Box{1500, 3000, 4500, 1500}, 200);
  CHECK(box.x == 200 && box.y == 400 && box.width == 600 && box.height == 200);
  TestAllocator a;
  {
    font::FontSet fonts(a);
    Deck deck(a);
    CHECK(deck.reset() == Status::Ok);
    CHECK(SlidePainter::fit_zoom(deck, 1280, 720) == 100 && SlidePainter::fit_zoom(deck, 640, 2000) == 50 && SlidePainter::fit_zoom(deck, 4000, 360) == 50 &&
          SlidePainter::fit_zoom(deck, 1, 1) == SlidePainter::kMinZoom && SlidePainter::fit_zoom(deck, 100000, 100000) == SlidePainter::kMaxZoom);
    const uint32_t title = deck.slide(0).shape(0).id;
    CHECK(type(deck, 0, title, "Hello"));
    {
      SlideEdit edit(deck, 0);
      edit.slide().background = 0xFF204060;
      Shape* rectangle = edit.slide().add_shape(ShapeKind::Rectangle, Box{300, 300, 3000, 1500});
      Shape* ellipse = edit.slide().add_shape(ShapeKind::Ellipse, Box{15000, 300, 3000, 3000});
      Shape* line = edit.slide().add_shape(ShapeKind::Line, Box{300, 9000, 6000, 0});
      CHECK(rectangle && ellipse && line);
      if (rectangle && ellipse && line) {
        rectangle->fill = 0xFFFF0000;
        rectangle->line = 0xFF00FF00;
        rectangle->line_width = 60;
        ellipse->fill = 0xFF0000FF;
        line->line = 0xFFFFFF00;
        line->line_width = 120;
      }
      // (white text, to tell it from the background)
      Shape* shape = edit.slide().find(title);
      wordprocessor::TextStyle style;
      style.color = 0xFFFFFFFF;
      Position end;
      CHECK(shape && shape->text.set_text_style(Range{shape->text.start(), shape->text.end()}, wordprocessor::text_mask::kColor, style) == Status::Ok);
    }
    SlidePainter painter(a, fonts);
    const uint32_t width = 640, height = 360;   // 50%
    std::vector<uint32_t> pixels(width * height, 0xFF123456);
    graphics::Surface surface;
    surface.pixels = ArrayView<uint32_t>(pixels.data(), pixels.size());
    surface.width = surface.pitch = width;
    surface.height = height;
    CHECK(painter.render(surface, deck, deck.slide(0)));
    // The background, the rectangle's inside and outline, the ellipse's middle but not its box's corner, the line.
    CHECK(pixel(pixels, width, 320, 30) == 0xFF204060 && pixel(pixels, width, 5, 355) == 0xFF204060);
    CHECK(pixel(pixels, width, 60, 35) == 0xFFFF0000 && pixel(pixels, width, 10, 35) == 0xFF00FF00);
    CHECK(pixel(pixels, width, 550, 60) == 0xFF0000FF && pixel(pixels, width, 501, 11) == 0xFF204060);
    CHECK(pixel(pixels, width, 100, 300) == 0xFFFFFF00 && pixel(pixels, width, 100, 290) == 0xFF204060);
    // The title's text is where the title is (the lower part of its box: it is anchored at the bottom), in white.
    const SlidePainter::PixelBox where = SlidePainter::pixel_box(deck.slide(0).find(title)->box, 50);
    uint32_t white = 0, above = 0;
    for (int32_t y = where.y; y < where.y + where.height; ++y)
      for (int32_t x = where.x; x < where.x + where.width; ++x) {
        const bool lit = pixel(pixels, width, x, y) == 0xFFFFFFFF;
        white += lit;
        above += lit && y < where.y + where.height / 3;
      }
    CHECK(white > 50 && above == 0);
    // The text frame the editor works with: laid out as wide as the shape, placed inside it.
    const SlidePainter::TextFrame frame = painter.text_frame(*deck.slide(0).find(title), 50);
    CHECK(frame.layout != nullptr && frame.x >= where.x && frame.y >= where.y && frame.y < where.y + where.height);
    CHECK(deck.slide(0).shape(4).kind == ShapeKind::Line && painter.text_frame(deck.slide(0).shape(4), 50).layout == nullptr);
    // A selection is drawn in its colour.
    SlidePainter::Selection selection;
    selection.shape = title;
    selection.range = Range{deck.slide(0).find(title)->text.start(), deck.slide(0).find(title)->text.end()};
    selection.color = 0xFF00FFFF;
    graphics::SoftwareRenderer2D renderer(surface);
    painter.paint(renderer, deck, deck.slide(0), 0, 0, 50, &selection);
    uint32_t marked = 0;
    for (const uint32_t p : pixels) marked += (p | 0xFF000000) == 0xFF00FFFF;
    CHECK(marked > 100);
    // A target too small for the smallest zoom is refused; a larger one than the slide needs gets the slide at the zoom that fits.
    surface.width = surface.pitch = 64;
    surface.height = 36;
    CHECK(!painter.render(surface, deck, deck.slide(0)));
    // Every allocation failing while a slide is drawn: no crash, no leak (the text may be missing).
    for (int64_t budget = 0; budget < 300; ++budget) {
      SlidePainter short_of_memory(a, fonts);
      surface.width = surface.pitch = width;
      surface.height = height;
      a.left = budget;
      const bool drawn = short_of_memory.render(surface, deck, deck.slide(0));
      const bool spare = a.left > 0;
      a.left = -1;
      if (drawn && spare) break;
    }
    // Pictures: what is not one is refused.
    const uint8_t junk[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    CHECK(!load_picture(a, ConstByteView(junk, sizeof(junk))) && !load_picture(a, ConstByteView()));
    // A two by two BMP (24 bits, bottom row first).
    const uint8_t bmp[] = {'B', 'M', 70, 0, 0, 0, 0, 0, 0, 0, 54, 0, 0, 0, 40, 0, 0, 0, 2, 0, 0, 0, 2, 0, 0, 0, 1, 0, 24, 0, 0, 0, 0, 0, 16, 0, 0, 0, 19, 11, 0, 0, 19, 11, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                           0, 0, 255, 0, 255, 0, 0, 0, 255, 0, 0, 255, 255, 255, 0, 0};
    SharedPointer<const Picture> picture = load_picture(a, ConstByteView(bmp, sizeof(bmp)));
    CHECK(picture && picture->image.width() == 2 && picture->image.height() == 2 && picture->file.size() == sizeof(bmp));
    if (picture) {
      SlideEdit edit(deck, 0);
      Shape* shape = edit.slide().add_shape(ShapeKind::Picture, Box{9000, 6000, 1500, 1500});
      CHECK(shape != nullptr);
      if (shape) shape->picture = picture;
    }
    picture.reset();
    std::fill(pixels.begin(), pixels.end(), 0xFF123456);
    CHECK(painter.render(surface, deck, deck.slide(0)));
    // (the picture's top left quarter is its top left pixel: blue in the file's bottom-up rows is the second row, so red and white here)
    const uint32_t corner = pixel(pixels, width, 302, 202);
    CHECK(corner != 0xFF204060);
    // A copy of the slide shares the picture; it lives as long as either.
    CHECK(deck.duplicate_slide(0) == Status::Ok && deck.slide(1).shape(deck.slide(1).shape_count() - 1).picture.get() == deck.slide(0).shape(deck.slide(0).shape_count() - 1).picture.get());
  }
  CHECK(a.live == 0);
}

}  // namespace

int main() {
  test_layouts();
  test_slide_shapes();
  test_undo();
  test_slide_list();
  test_out_of_memory();
  test_painter();
  if (g_failed) {
    printf("PresentationTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("PresentationTest: all checks passed\n");
  return 0;
}
