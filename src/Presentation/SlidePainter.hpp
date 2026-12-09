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

// Draws a slide (Presentation/Deck.hpp) onto an IRenderer2D: the background, then the shapes from the bottom one up, each with its fill,
// its outline, its picture and its text. The slide editor, the thumbnails, the slide show and printing all draw with it, so a slide looks
// the same wherever it is shown. The text of a shape is set with the word processor's layout (WordProcessor/DocumentLayout.hpp) in a
// page as wide as the shape, and drawn with its page painter.
//
// Lengths on the target are pixels at 96 to the inch times the zoom, as the word processor's are: a twip is zoom / 1500 pixels.
//
// The layouts of the texts are kept (a few dozen of them, the least recently used goes first), under the name of the shape's text
// (Shape::text_serial), the zoom and the width, so a slide that is drawn again and again is not set again and again.
#pragma once
#include "Graphics/Graphics2D/IRenderer2D.hpp"
#include "Presentation/Deck.hpp"
#include "WordProcessor/DocumentLayout.hpp"
#include "WordProcessor/FontMeasurer.hpp"
#include "WordProcessor/PagePainter.hpp"

namespace presentation {

class SlidePainter {
 public:
  static constexpr uint32_t kMinZoom = wordprocessor::DocumentLayout::kMinZoom, kMaxZoom = wordprocessor::DocumentLayout::kMaxZoom;
  static constexpr uint32_t kMaxLayouts = 96;

  SlidePainter(allocators::IAllocator& allocator, font::FontSet& fonts) : allocator_(allocator), measurer_(allocator, fonts), painter_(allocator, measurer_), layouts_(allocator) {}

  static constexpr uint32_t clamp_zoom(uint32_t percent) { return percent < kMinZoom ? kMinZoom : percent > kMaxZoom ? kMaxZoom : percent; }
  // Twips to pixels (rounded down, also left of and above the slide) and back.
  static constexpr int32_t to_pixels(int64_t twips, uint32_t zoom) {
    const int64_t scaled = twips * zoom;
    return static_cast<int32_t>(scaled >= 0 ? scaled / 1500 : -((-scaled + 1499) / 1500));
  }
  static constexpr int32_t to_twips(int64_t pixels, uint32_t zoom) { return static_cast<int32_t>(pixels * 1500 / (zoom ? zoom : 1)); }
  // The largest zoom at which a slide of the deck fits into width x height pixels.
  static uint32_t fit_zoom(const Deck& deck, int32_t width, int32_t height);

  // A shape's rectangle in pixels, from the slide's top left corner.
  struct PixelBox {
    int32_t x = 0, y = 0, width = 0, height = 0;
  };
  static PixelBox pixel_box(const Box& box, uint32_t zoom);

  // The text of a shape as it is set at a zoom: its layout, and where the layout's page stands (pixels from the slide's top left corner).
  // `layout` is null for a shape without text, and when memory ran out. Valid until the next call that sets another text.
  struct TextFrame {
    const wordprocessor::DocumentLayout* layout = nullptr;
    int32_t x = 0, y = 0;
  };
  TextFrame text_frame(const Shape& shape, uint32_t zoom);

  // The text selection to show while a shape's text is edited.
  struct Selection {
    uint32_t shape = 0;                // (0: none)
    wordprocessor::Range range;        // ordered
    uint32_t color = 0xFF000080, text_color = 0xFFFFFFFF;
  };
  // Draws the slide with its top left corner at (x, y). The slide's own rectangle is filled; nothing outside it is cleared, and shapes
  // that reach over the edge are not cut off (the caller clips).
  void paint(graphics::IRenderer2D& renderer, const Deck& deck, const Slide& slide, int32_t x, int32_t y, uint32_t zoom, const Selection* selection = nullptr);
  // The slide as a picture: `target` gets all of it, at the zoom that makes it target.width pixels wide or less.
  // False if the target is too small for the smallest zoom.
  [[nodiscard]] bool render(const graphics::Surface& target, const Deck& deck, const Slide& slide);

  wordprocessor::FontMeasurer& measurer() { return measurer_; }
  // Drops every kept layout (the fonts changed, memory is short).
  void forget() { layouts_.clear(); }

 private:
  struct Kept {
    explicit Kept(allocators::IAllocator& allocator) : layout(allocator) {}
    wordprocessor::DocumentLayout layout;
    uint64_t serial = 0, used = 0;
    uint32_t zoom = 0, width = 0;
  };
  Kept* layout_for(const Shape& shape, uint32_t zoom);
  void paint_shape(graphics::IRenderer2D& renderer, const Shape& shape, int32_t x, int32_t y, uint32_t zoom, const Selection* selection);

  allocators::IAllocator& allocator_;
  wordprocessor::FontMeasurer measurer_;
  wordprocessor::PagePainter painter_;
  List<UniquePointer<Kept>> layouts_;
  uint64_t clock_ = 0;
};

}  // namespace presentation
