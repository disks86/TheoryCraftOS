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

// Draws the FixedPages of an XPS document (docs/Xps.md has what is drawn and how).
//
//   XpsDocument doc(allocator);
//   if (doc.open(bytes) != Status::Ok) ...
//   XpsPage page(doc);
//   page.load(0);
//   // the page is page.width() x page.height() in 1/96 inch; draw it at 300 dpi, rows [y0, y0 + band.height) of it:
//   page.render(Matrix::scale(300 / 96.0, 300 / 96.0).then(Matrix::translate(0, -y0)), band);
//
// A page can be drawn in bands (each call draws the whole page through a different matrix into a target that covers part of it), which is
// how a page at a printer's resolution is drawn without holding all of it. The target holds premultiplied 0xAARRGGBB pixels and is drawn
// over: fill it with white first for paper.
//
// Every element of the FixedPage markup is drawn: Canvas (RenderTransform, Clip, Opacity, OpacityMask, Resources), Path (Data in the
// abbreviated syntax or as a PathGeometry of PathFigures and their ArcSegment, PolyLineSegment, PolyBezierSegment and
// PolyQuadraticBezierSegment children, the fill rule, Fill, Stroke and every stroke attribute) and Glyphs (FontUri with embedded and
// obfuscated fonts, Indices with advances, offsets and cluster maps, UnicodeString, BidiLevel, IsSideways, StyleSimulations,
// FontRenderingEmSize, OriginX/Y); the brushes SolidColorBrush, LinearGradientBrush, RadialGradientBrush (SpreadMethod,
// ColorInterpolationMode, MappingMode), ImageBrush and VisualBrush (Viewbox, Viewport, their units, TileMode, Transform, Opacity); and
// ResourceDictionary, inline and remote, through {StaticResource} references. Images are PNG, JPEG and TIFF; a JPEG XR (HD Photo) image
// makes the page fail with UnsupportedImage, since no decoder of it exists here.
#pragma once
#include "Document/Xps/XpsColor.hpp"
#include "Document/Xps/XpsPackage.hpp"
#include "Document/Xps/XpsPrintTicket.hpp"
#include "Document/Xps/XpsRaster.hpp"
#include "Document/Xps/XpsXml.hpp"
#include "Utility/UniquePointer.hpp"

namespace font {
class TrueTypeFont;
}
namespace media {
class Image;
}

namespace document::xps {

class Painter;

struct RenderTarget {
  ArrayView<uint32_t> pixels;   // premultiplied 0xAARRGGBB
  uint32_t width = 0, height = 0, pitch = 0;   // pitch in pixels
  bool valid() const { return width && height && pitch >= width && pixels.size() >= uint64_t{pitch} * (height - 1) + width; }
};

struct RectD {
  double x = 0, y = 0, width = 0, height = 0;
};

// An XPS document opened for drawing, with what its pages share: the fonts, the images and the colour profiles, read once.
class XpsDocument {
 public:
  static constexpr uint32_t kMaxFonts = 256;
  static constexpr uint64_t kMaxCachedImageBytes = 256ull << 20;

  explicit XpsDocument(allocators::IAllocator& allocator);
  ~XpsDocument();
  XpsDocument(const XpsDocument&) = delete;
  XpsDocument& operator=(const XpsDocument&) = delete;

  // `bytes` must stay valid while the document is used.
  [[nodiscard]] Status open(ConstByteView bytes);
  const Package& package() const { return package_; }
  uint32_t page_count() const { return static_cast<uint32_t>(package_.pages().size()); }
  // The settings the job, the page's document and the page ask for, merged.
  [[nodiscard]] Status print_ticket(uint32_t page, PrintTicket* out) const;
  [[nodiscard]] Status job_ticket(PrintTicket* out) const;
  allocators::IAllocator& allocator() const { return allocator_; }

 private:
  friend class XpsPage;
  friend class Painter;
  struct Font;
  struct Picture;
  struct Profile;
  [[nodiscard]] Status font(StringView part, const font::TrueTypeFont** out);
  [[nodiscard]] Status picture(StringView part, const Picture** out);
  const IccProfile* profile(StringView part);
  void drop_pictures();

  allocators::IAllocator& allocator_;
  Package package_;
  List<UniquePointer<Font>> fonts_;
  List<UniquePointer<Picture>> pictures_;
  List<UniquePointer<Profile>> profiles_;
  uint64_t picture_bytes_ = 0;
};

class XpsPage {
 public:
  static constexpr uint32_t kMaxLayers = 16;          // groups (opacity, masks) inside each other
  static constexpr uint32_t kMaxVisualDepth = 4;      // VisualBrushes inside VisualBrushes
  static constexpr uint32_t kMaxNesting = 48;         // Canvases (and the elements in them) inside each other: bounds the stack the drawing takes
  static constexpr uint32_t kMaxTilePixels = 4u << 20;

  explicit XpsPage(XpsDocument& document);
  ~XpsPage();
  XpsPage(const XpsPage&) = delete;
  XpsPage& operator=(const XpsPage&) = delete;

  // Reads the FixedPage (and its remote resource dictionaries). Its fonts and images are read when it is drawn.
  [[nodiscard]] Status load(uint32_t page);
  double width() const { return width_; }    // 1/96 inch
  double height() const { return height_; }
  RectD content_box() const { return content_box_; }
  RectD bleed_box() const { return bleed_box_; }
  // Draws the page through `page_to_device` (page units to target pixels) onto `target`.
  [[nodiscard]] Status render(const Matrix& page_to_device, const RenderTarget& target);

 private:
  friend class Painter;
 public:
  struct Impl;   // (the page's markup; used by the drawing code)

 private:
  XpsDocument& document_;
  UniquePointer<Impl> impl_;
  double width_ = 0, height_ = 0;
  RectD content_box_, bleed_box_;
};

}  // namespace document::xps
