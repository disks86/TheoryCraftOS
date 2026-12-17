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

// A page as pixels: the display list painted from the box tree, which was laid out for a viewport (the page keeps that). Page::render_picture() (Page.hpp) makes one; the page view
// draws it, scrolls it and finds what is under the pointer in it.
#pragma once
#include "Dom/Dom.hpp"
#include "Font/WebFonts.hpp"
#include "Layout/Box.hpp"
#include "ObjectContainer/List.hpp"
#include "Paint/DisplayList.hpp"
#include "Paint/HitTest.hpp"
#include "Paint/Scrolling.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"

namespace browser {

// Knows which shape of a drawing (<svg>) is at a place of it.
class IShapeFinder {
 public:
  // (fx, fy): how far across and down the drawing, from 0 to 1. 0: none is there. `serial` may be of an element in a frame; so is the answer then.
  virtual uint32_t element_in_svg(uint32_t serial, double fx, double fy) = 0;

 protected:
  ~IShapeFinder() = default;
};

// What a page and the pictures of it share: the page takes itself out when it goes, so a picture that is still on show then asks nobody.
struct ShapeLink {
  IShapeFinder* page = nullptr;
};

class PagePicture {
 public:
  explicit PagePicture(allocators::IAllocator& allocator) : list(allocator), scroll_areas(allocator), frames(allocator) {}
  PagePicture(const PagePicture&) = delete;
  PagePicture& operator=(const PagePicture&) = delete;

  paint::DisplayList list;
  SharedPointer<const font::WebFontList> fonts;   // the fonts the page brings: who measures or paints the list has its font set use them (FontSet::use_web_fonts)
  List<paint::ScrollArea> scroll_areas;      // the boxes on the page that scroll by themselves, one inside another after it
  SharedPointer<const ShapeLink> shapes;
  SharedPointer<const dom::Document> document;   // the page's tree (finds the element a text belongs to, and links): it stays for as long as the picture does
  // The pages shown in its <iframe>s, and in theirs. The serials of their elements in `list` and `scroll_areas` have the number of the page above their own (Dom/FrameSerial.hpp).
  struct Frame {
    explicit Frame(allocators::IAllocator& allocator) : address(allocator) {}
    uint32_t tag = 0;       // that number (from 1)
    uint32_t iframe = 0;    // the <iframe> it is in: the serial in the page around it, with that one's number
    SharedPointer<const dom::Document> document;   // (kept for as long as the picture is: the page may go to another one before that)
    String address;         // what its links are relative to
  };
  List<Frame> frames;
  int32_t viewport_width = 0;                // the width the page was laid out for, in CSS pixels
  uint32_t zoom = 100;                       // how large the list is, in percent of CSS pixels

  // Makes the list `percent` large (once, when the page has been laid out).
  void set_zoom(uint32_t percent) {
    list.zoom(percent);
    for (paint::ScrollArea& a : scroll_areas) a.zoom(percent);
    zoom = percent;
  }

  const Frame* frame_of(uint32_t serial) const {
    for (const Frame& f : frames)
      if (f.tag == dom::frame_tag_of(serial)) return &f;
    return nullptr;
  }
  // The tree an element is in, the element, and whether it is inside of another one (or that one itself), also through the frames around it.
  const dom::Document* document_of(uint32_t serial) const {
    if (dom::frame_tag_of(serial) == 0) return document.get();
    const Frame* f = frame_of(serial);
    return f ? f->document.get() : nullptr;
  }
  const dom::Node* node(uint32_t serial) const {
    const dom::Document* d = document_of(serial);
    return d ? d->by_serial(dom::serial_in_frame(serial)) : nullptr;
  }
  bool inside(uint32_t serial, uint32_t ancestor) const {
    for (uint64_t depth = 0; serial != 0 && depth <= frames.count(); ++depth) {
      if (dom::frame_tag_of(serial) == dom::frame_tag_of(ancestor)) {
        for (const dom::Node* n = node(serial); n; n = n->parent)
          if (n->serial == dom::serial_in_frame(ancestor)) return true;
      }
      const Frame* f = dom::frame_tag_of(serial) ? frame_of(serial) : nullptr;
      serial = f ? f->iframe : 0;
    }
    return false;
  }
  // What is at a place of the list while the page is scrolled to `window`: an element of the page or of one in a frame.
  bool hit(int32_t x, int32_t y, paint::ScrollOffset window, paint::HitResult* out) const {
    if (!paint::hit_test(list, nullptr, x, y, out, window)) return false;
    if (shapes && shapes->page && out->object && out->rect.width > 0 && out->rect.height > 0) {
      const dom::Node* n = node(out->node);
      if (n && n->is_tag("svg"))
        if (const uint32_t shape = shapes->page->element_in_svg(out->node, (out->local_x + 0.5) / out->rect.width, (out->local_y + 0.5) / out->rect.height)) out->node = shape;
    }
    paint::find_element(document_of(out->node), out);
    return true;
  }

  int32_t width() const { return list.width(); }
  int32_t left() const { return list.left(); }   // where it starts: 0, or less for a page from right to left with something past its left edge
  int32_t height() const { return list.height(); }
};

}  // namespace browser
