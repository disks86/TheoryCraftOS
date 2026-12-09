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

#include "Presentation/SlidePainter.hpp"

#include "Graphics/Graphics2D/Software/SoftwareRenderer2D.hpp"

namespace presentation {

using graphics::Rect2D;
using wordprocessor::DocumentLayout;

namespace {

constexpr uint32_t kPageHeight = 69120;   // twips: the tallest page the layout takes; a text never comes to its end on a slide

constexpr bool shown(uint32_t color) { return (color >> 24) != 0; }

Rect2D rect_of(int32_t x, int32_t y, const SlidePainter::PixelBox& box) {
  return Rect2D{x + box.x, y + box.y, static_cast<uint32_t>(box.width > 0 ? box.width : 0), static_cast<uint32_t>(box.height > 0 ? box.height : 0)};
}

// A line of some width from a to b: a one pixel line as the renderer draws it, a wider one as the rectangle around it.
void stroke_line(graphics::IRenderer2D& renderer, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t width, uint32_t color) {
  if (width <= 1) {
    renderer.draw_line(x0, y0, x1, y1, color);
    return;
  }
  if (y0 == y1 || x0 == x1) {   // (straight along an axis: exact)
    const int32_t left = x0 < x1 ? x0 : x1, top = y0 < y1 ? y0 : y1;
    const uint32_t along = static_cast<uint32_t>(x0 == x1 ? (y0 < y1 ? y1 - y0 : y0 - y1) : (x0 < x1 ? x1 - x0 : x0 - x1));
    if (y0 == y1) renderer.fill_rect(Rect2D{left, top - width / 2, along, static_cast<uint32_t>(width)}, color);
    else renderer.fill_rect(Rect2D{left - width / 2, top, static_cast<uint32_t>(width), along}, color);
    return;
  }
  // The normal of the line, half the width long. (An integer square root: the kernel has no libm.)
  const float dx = static_cast<float>(x1 - x0), dy = static_cast<float>(y1 - y0);
  const uint64_t square = static_cast<uint64_t>(dx * dx + dy * dy);
  uint64_t root = 1;
  while (root * root < square) ++root;
  const float length = static_cast<float>(root);
  const float nx = -dy / length * (static_cast<float>(width) / 2), ny = dx / length * (static_cast<float>(width) / 2);
  const graphics::Vec2 a{static_cast<float>(x0) + nx, static_cast<float>(y0) + ny}, b{static_cast<float>(x1) + nx, static_cast<float>(y1) + ny};
  const graphics::Vec2 c{static_cast<float>(x1) - nx, static_cast<float>(y1) - ny}, d{static_cast<float>(x0) - nx, static_cast<float>(y0) - ny};
  renderer.fill_triangle(a, b, c, color);
  renderer.fill_triangle(a, c, d, color);
}

}  // namespace

uint32_t SlidePainter::fit_zoom(const Deck& deck, int32_t width, int32_t height) {
  if (width <= 0 || height <= 0) return kMinZoom;
  const uint64_t by_width = uint64_t{static_cast<uint32_t>(width)} * 1500 / deck.width(), by_height = uint64_t{static_cast<uint32_t>(height)} * 1500 / deck.height();
  return clamp_zoom(static_cast<uint32_t>(by_width < by_height ? by_width : by_height));
}

SlidePainter::PixelBox SlidePainter::pixel_box(const Box& box, uint32_t zoom) {
  // (the far edges are placed, not the sizes scaled: shapes that touch on the slide touch on the screen)
  const int32_t left = to_pixels(box.x, zoom), top = to_pixels(box.y, zoom);
  const int32_t right = to_pixels(int64_t{box.x} + box.width, zoom), bottom = to_pixels(int64_t{box.y} + box.height, zoom);
  return PixelBox{left, top, right - left, bottom - top};
}

SlidePainter::Kept* SlidePainter::layout_for(const Shape& shape, uint32_t zoom) {
  ++clock_;
  Kept* found = nullptr;
  Kept* oldest = nullptr;
  for (const UniquePointer<Kept>& kept : layouts_.view()) {
    if (kept->serial == shape.text_serial && kept->zoom == zoom && kept->width == shape.box.width) found = kept.get();
    if (!oldest || kept->used < oldest->used) oldest = kept.get();
  }
  if (!found) {
    if (layouts_.count() < kMaxLayouts) {
      UniquePointer<Kept> made = UniquePointer<Kept>::make(allocator_, allocator_);
      Kept* raw = made.get();
      if (made && layouts_.push_back(static_cast<UniquePointer<Kept>&&>(made))) found = raw;
    }
    if (!found) found = oldest;   // (the cache is full, or memory is short: the least recently used one is set anew)
    if (!found) [[unlikely]] return nullptr;
    found->serial = shape.text_serial;
    found->zoom = zoom;
    found->width = shape.box.width;
    wordprocessor::PageSetup page;
    page.width = shape.box.width;
    page.height = kPageHeight;
    page.margin_left = page.margin_right = Shape::kTextInsetX;
    page.margin_top = page.margin_bottom = Shape::kTextInsetY;
    found->layout.set_page(page);
    found->layout.set_zoom(zoom);
    found->layout.forget();
  }
  found->used = clock_;
  if (!found->layout.update(shape.text, measurer_)) [[unlikely]] {
    found->serial = 0;   // (nothing is kept of a layout that could not be made)
    return nullptr;
  }
  return found;
}

SlidePainter::TextFrame SlidePainter::text_frame(const Shape& shape, uint32_t zoom) {
  TextFrame frame;
  zoom = clamp_zoom(zoom);
  if (!shape.has_text_body() || shape.text.paragraph_count() == 0) return frame;
  Kept* kept = layout_for(shape, zoom);
  if (!kept) [[unlikely]] return frame;
  const DocumentLayout& layout = kept->layout;
  const PixelBox box = pixel_box(shape.box, zoom);
  // How tall the text is: its lines on the (one) page.
  int32_t text_height = 0;
  const uint32_t end = layout.first_line_of_page(1);
  if (end != 0) {
    const wordprocessor::PlacedLine& last = layout.placed(end - 1);
    text_height = last.y + layout.line(last).height;
  }
  const int32_t room = box.height - 2 * layout.content_top();
  const int32_t spare = room - text_height;
  // (a text taller than its shape reaches out of it both ways when it is anchored in the middle, and upwards from the bottom)
  const int32_t down = shape.anchor == Anchor::Top ? 0 : shape.anchor == Anchor::Middle ? (spare >= 0 ? spare / 2 : -((-spare) / 2)) : spare;
  frame.layout = &layout;
  frame.x = box.x;
  frame.y = box.y + down;
  return frame;
}

void SlidePainter::paint_shape(graphics::IRenderer2D& renderer, const Shape& shape, int32_t x, int32_t y, uint32_t zoom, const Selection* selection) {
  const PixelBox box = pixel_box(shape.box, zoom);
  const Rect2D rect = rect_of(x, y, box);
  const int32_t scaled_line = to_pixels(shape.line_width, zoom);
  const int32_t stroke = shown(shape.line) && shape.line_width != 0 ? (scaled_line > 1 ? scaled_line : 1) : 0;
  switch (shape.kind) {
    case ShapeKind::TextBox:
    case ShapeKind::Rectangle: {
      if (shown(shape.fill)) renderer.fill_rect(rect, shape.fill);
      // The outline, inside the box: four bars (none of them longer or thicker than the box).
      const uint32_t w = static_cast<uint32_t>(stroke) * 2 > rect.width ? rect.width / 2 : static_cast<uint32_t>(stroke);
      const uint32_t h = static_cast<uint32_t>(stroke) * 2 > rect.height ? rect.height / 2 : static_cast<uint32_t>(stroke);
      if (stroke != 0 && rect.width != 0 && rect.height != 0) {
        const uint32_t tall = h ? h : 1, wide = w ? w : 1;
        renderer.fill_rect(Rect2D{rect.x, rect.y, rect.width, tall}, shape.line);
        renderer.fill_rect(Rect2D{rect.x, rect.y + static_cast<int32_t>(rect.height - tall), rect.width, tall}, shape.line);
        if (rect.height > 2 * tall) {
          renderer.fill_rect(Rect2D{rect.x, rect.y + static_cast<int32_t>(tall), wide, rect.height - 2 * tall}, shape.line);
          renderer.fill_rect(Rect2D{rect.x + static_cast<int32_t>(rect.width - wide), rect.y + static_cast<int32_t>(tall), wide, rect.height - 2 * tall}, shape.line);
        }
      }
      break;
    }
    case ShapeKind::Ellipse: {
      if (rect.width == 0 || rect.height == 0) break;
      graphics::CornerRadii radii;
      radii.tl_x = radii.tr_x = radii.br_x = radii.bl_x = static_cast<float>(rect.width) / 2;
      radii.tl_y = radii.tr_y = radii.br_y = radii.bl_y = static_cast<float>(rect.height) / 2;
      if (shown(shape.fill)) renderer.fill_rounded_rect(rect, radii, shape.fill);
      if (stroke != 0) renderer.stroke_rounded_rect(rect, radii, graphics::EdgeWidths::uniform(static_cast<uint32_t>(stroke)), shape.line);
      break;
    }
    case ShapeKind::Line: {
      if (stroke == 0) break;
      const int32_t left = rect.x, right = rect.x + box.width, top = rect.y, bottom = rect.y + box.height;
      stroke_line(renderer, shape.flip_h ? right : left, shape.flip_v ? bottom : top, shape.flip_h ? left : right, shape.flip_v ? top : bottom, stroke, shape.line);
      break;
    }
    case ShapeKind::Picture: {
      if (!shape.picture || shape.picture->image.empty() || rect.width == 0 || rect.height == 0) break;
      const media::Image& image = shape.picture->image;
      renderer.draw_image_scaled(image.surface(0), graphics::RectF{0, 0, static_cast<float>(image.width()), static_cast<float>(image.height())}, rect,
                                 graphics::ImageFilter::Bilinear);
      break;
    }
  }
  if (!shape.has_text_body()) return;
  const bool selected = selection && selection->shape == shape.id;
  if (shape.text_empty() && !selected) return;
  const TextFrame frame = text_frame(shape, zoom);
  if (!frame.layout) return;
  wordprocessor::PagePainter::Selection chosen;
  if (selected) {
    chosen.range = selection->range;
    chosen.color = selection->color;
    chosen.text_color = selection->text_color;
  }
  const graphics::Extent2D extent = renderer.extent();
  painter_.paint(renderer, shape.text, *frame.layout, 0, x + frame.x, y + frame.y, 0, static_cast<int32_t>(extent.height), chosen);
}

void SlidePainter::paint(graphics::IRenderer2D& renderer, const Deck& deck, const Slide& slide, int32_t x, int32_t y, uint32_t zoom, const Selection* selection) {
  zoom = clamp_zoom(zoom);
  const PixelBox all = pixel_box(Box{0, 0, deck.width(), deck.height()}, zoom);
  renderer.fill_rect(rect_of(x, y, all), slide.background | 0xFF000000u);
  for (uint32_t i = 0; i < slide.shape_count(); ++i) paint_shape(renderer, slide.shape(i), x, y, zoom, selection);
}

bool SlidePainter::render(const graphics::Surface& target, const Deck& deck, const Slide& slide) {
  if (!target.valid()) [[unlikely]] return false;
  const uint32_t zoom = fit_zoom(deck, static_cast<int32_t>(target.width), static_cast<int32_t>(target.height));
  const PixelBox all = pixel_box(Box{0, 0, deck.width(), deck.height()}, zoom);
  if (all.width > static_cast<int32_t>(target.width) || all.height > static_cast<int32_t>(target.height)) return false;
  graphics::SoftwareRenderer2D renderer(target);
  renderer.clear(slide.background | 0xFF000000u);
  renderer.set_clip(Rect2D{0, 0, static_cast<uint32_t>(all.width), static_cast<uint32_t>(all.height)});
  paint(renderer, deck, slide, 0, 0, zoom);
  renderer.reset_clip();
  return true;
}

}  // namespace presentation
