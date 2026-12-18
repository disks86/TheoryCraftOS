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


// The pictures of what <foreignObject>s hold: the page's layout and painter make them, the drawing draws them where the elements are (DrawingParts.hpp).
#include "Browser/DrawingParts.hpp"
#include "Browser/Canvas.hpp"
#include "Browser/Css.hpp"
#include "Browser/ObjectTypes.hpp"
#include "Browser/Objects.hpp"
#include "Browser/Renderer.hpp"
#include "Dom/FrameSerial.hpp"
#include "Font/FontSet.hpp"
#include "Graphics/Graphics2D/Software/SoftwareRenderer2D.hpp"
#include "Layout/Box.hpp"
#include "Layout/BoxBuilder.hpp"
#include "Layout/FontMeasurer.hpp"
#include "Layout/Layout.hpp"
#include "Math/FloatMath.hpp"
#include "Media/ImageCodecs.hpp"
#include "Paint/DisplayPainter.hpp"
#include "Paint/PaintBuilder.hpp"
#include "Utility/Move.hpp"

namespace browser {

namespace {

// (only told apart from the one before: FNV-1a over the pixels and the place)
uint64_t picture_hash(ArrayView<uint32_t> pixels, int32_t x, int32_t y, int32_t width, int32_t height) {
  uint64_t h = 1469598103934665603ull;
  const auto mix = [&](uint64_t v) {
    h ^= v;
    h *= 1099511628211ull;
  };
  mix(static_cast<uint32_t>(x)), mix(static_cast<uint32_t>(y)), mix(static_cast<uint32_t>(width)), mix(static_cast<uint32_t>(height));
  for (const uint32_t p : pixels) mix(p);
  return h;
}

// (to whole units, within what an int32_t holds; the kernel has no libm)
int32_t to_unit(double v) { return v < -1e9 ? -1000000000 : v > 1e9 ? 1000000000 : static_cast<int32_t>(v); }
int32_t floor_unit(double v) {
  const int32_t t = to_unit(v);
  return static_cast<double>(t) > v ? t - 1 : t;
}
int32_t ceil_unit(double v) {
  const int32_t t = to_unit(v);
  return static_cast<double>(t) < v ? t + 1 : t;
}

// The part of `area` (page units) that the drawing can show: what the part's matrix takes into the drawing's rectangle (a drawing draws nothing past it).
paint::IRect seen_in_drawing(const paint::DrawingPartPlace& place, const paint::IRect& area) {
  if (place.view_width <= 0 || place.view_height <= 0) return area;
  const double* const m = place.natural;   // (x' = a x + c y + e, y' = b x + d y + f)
  const double det = m[0] * m[3] - m[1] * m[2];
  if (det > -1e-12 && det < 1e-12) return {};   // (flattened to a line: it covers nothing)
  double left = 1e300, top = 1e300, right = -1e300, bottom = -1e300;
  for (int corner = 0; corner < 4; ++corner) {
    const double px = (corner & 1 ? place.view_width : 0) - m[4], py = (corner & 2 ? place.view_height : 0) - m[5];
    const double x = (m[3] * px - m[2] * py) / det, y = (m[0] * py - m[1] * px) / det;
    left = x < left ? x : left, right = x > right ? x : right, top = y < top ? y : top, bottom = y > bottom ? y : bottom;
  }
  // (in page units, a pixel more on each side for the filtering where it is drawn)
  const int32_t x0 = floor_unit(left) - 1 + place.box.x, y0 = floor_unit(top) - 1 + place.box.y;
  const int32_t x1 = ceil_unit(right) + 1 + place.box.x, y1 = ceil_unit(bottom) + 1 + place.box.y;
  const int32_t l = x0 > area.x ? x0 : area.x, t = y0 > area.y ? y0 : area.y, r = x1 < area.right() ? x1 : area.right(), b = y1 < area.bottom() ? y1 : area.bottom();
  if (r <= l || b <= t) return {};
  return {l, t, r - l, b - t};
}

// Averages the pixels of `from` (ARGB, premultiplied: the channels average alike) under each pixel of `to` in (x0, y0, w, h), where a pixel of `to` covers
// 1 / scale of `from`, which starts at (fx, fy) in `to`'s source units.
void shrink_into(const paint::Pixmap& from, int32_t fx, int32_t fy, double scale, paint::Pixmap& to, int32_t x0, int32_t y0, int32_t w, int32_t h) {
  const ArrayView<uint32_t> src = from.pixels(), dst = to.pixels();
  const int32_t fw = from.width(), fh = from.height();
  for (int32_t y = y0; y < y0 + h; ++y) {
    const int32_t sy0 = floor_unit(y / scale) - fy, sy1 = ceil_unit((y + 1) / scale) - fy;
    const int32_t ry0 = sy0 < 0 ? 0 : sy0, ry1 = sy1 > fh ? fh : sy1;
    for (int32_t x = x0; x < x0 + w; ++x) {
      const int32_t sx0 = floor_unit(x / scale) - fx, sx1 = ceil_unit((x + 1) / scale) - fx;
      const int32_t rx0 = sx0 < 0 ? 0 : sx0, rx1 = sx1 > fw ? fw : sx1;
      uint64_t sum[4] = {0, 0, 0, 0}, count = 0;
      for (int32_t sy = ry0; sy < ry1; ++sy) {
        for (const uint32_t p : src.subview(uint64_t(sy) * uint32_t(fw) + uint32_t(rx0), uint32_t(rx1 - rx0))) {
          sum[0] += p >> 24, sum[1] += (p >> 16) & 0xFF, sum[2] += (p >> 8) & 0xFF, sum[3] += p & 0xFF;
        }
        count += uint32_t(rx1 - rx0);
      }
      if (count == 0) continue;
      const uint64_t half = count / 2;
      dst[uint64_t(y) * uint32_t(to.width()) + uint32_t(x)] = uint32_t((sum[0] + half) / count) << 24 | uint32_t((sum[1] + half) / count) << 16 |
                                                                uint32_t((sum[2] + half) / count) << 8 | uint32_t((sum[3] + half) / count);
    }
  }
}

}  // namespace

bool PartPictures::paint(const paint::DisplayList& list, font::FontSet& fonts, IObjectPainter* objects, const dom::Document& doc) {
  pictures_.clear();
  doc_ = &doc;
  const ArrayView<const paint::DrawingPartPlace> places = list.parts();
  if (places.empty()) return true;
  paint::DisplayPainter painter(allocator_, fonts, objects);
  for (uint64_t i = 0; i < list.count(); ++i) {
    const paint::Op& op = list.op(i);
    if (op.kind != paint::OpKind::PushTransform || op.part == 0) continue;
    paint::DrawingPartPlace found;
    if (!places.try_get(op.part - 1, &found) || dom::frame_tag_of(found.node) != 0) continue;
    const paint::DrawingPartPlace* const place = &found;   // (a part of the page of a frame: that page paints it)
    // the picture: the box, and what overflows it when that is shown
    paint::IRect area = place->box;
    if (!place->clips && !op.rect.empty()) {
      const int32_t left = area.x < op.rect.x ? area.x : op.rect.x, top = area.y < op.rect.y ? area.y : op.rect.y;
      const int32_t right = area.right() > op.rect.right() ? area.right() : op.rect.right(), bottom = area.bottom() > op.rect.bottom() ? area.bottom() : op.rect.bottom();
      area = {left, top, right - left, bottom - top};
    }
    area = seen_in_drawing(*place, area);   // (what the drawing cannot show is not painted)
    if (area.width <= 0 || area.height <= 0) continue;
    Picture picture;
    picture.element = place->node;
    picture.pixels = UniquePointer<paint::Pixmap>::make(allocator_, allocator_);
    if (!picture.pixels || !paint_area(painter, list, i, area, *picture.pixels)) [[unlikely]] return false;
    picture.x = area.x - place->box.x;
    picture.y = area.y - place->box.y;
    picture.width = area.width;
    picture.height = area.height;
    picture.hash = picture_hash(picture.pixels->pixels(), area.x - place->box.x, area.y - place->box.y, area.width, area.height);
    for (uint64_t k = 0; k < pictures_.count(); ++k)   // (one element has one group; a second is the same content)
      if (pictures_[k].element == picture.element) picture.element = 0;
    if (picture.element != 0 && !pictures_.push_back(util::move(picture))) [[unlikely]] return false;
  }
  return true;
}

bool PartPictures::paint_area(paint::DisplayPainter& painter, const paint::DisplayList& list, uint64_t push, const paint::IRect& area, paint::Pixmap& out) {
  const uint32_t w = static_cast<uint32_t>(area.width), h = static_cast<uint32_t>(area.height);
  if (w <= kMaxSide && h <= kMaxSide && uint64_t{w} * h <= kMaxPixels) {   // (at its own size)
    if (!out.create(area.width, area.height)) [[unlikely]] return false;
    graphics::SoftwareRenderer2D renderer(out.surface(), nullptr, &allocator_);
    (void)painter.paint_part(renderer, list, push, -area.x, -area.y, {0, 0, w, h});   // (inexact clips still draw)
    return true;
  }
  // Too large for one picture: painted a tile at a time, each made smaller into a picture of the largest size allowed (it is drawn stretched over the whole
  // area, so nothing is cut off; it is only less sharp). One tile is held at a time, whatever the size of the area.
  const double aw = area.width, ah = area.height;
  double scale = kMaxSide / aw;
  scale = kMaxSide / ah < scale ? kMaxSide / ah : scale;
  const double by_pixels = fmath::sqrt(static_cast<double>(kMaxPixels) / (aw * ah));
  scale = by_pixels < scale ? by_pixels : scale;
  const int32_t pw = to_unit(aw * scale) > 0 ? to_unit(aw * scale) : 1, ph = to_unit(ah * scale) > 0 ? to_unit(ah * scale) : 1;
  if (!out.create(pw, ph)) [[unlikely]] return false;
  // (a tile covers whole pixels of the picture, so that each of those is made from one tile)
  const int32_t step = to_unit((kTile - 2) * scale) > 0 ? to_unit((kTile - 2) * scale) : 1;
  paint::Pixmap tile(allocator_);
  for (int32_t ty = 0; ty < ph; ty += step) {
    for (int32_t tx = 0; tx < pw; tx += step) {
      const int32_t cw = pw - tx < step ? pw - tx : step, ch = ph - ty < step ? ph - ty : step;
      const int32_t sx = floor_unit(tx / scale), sy = floor_unit(ty / scale);
      const int32_t sw = ceil_unit((tx + cw) / scale) - sx, sh = ceil_unit((ty + ch) / scale) - sy;
      if ((tile.width() != sw || tile.height() != sh) && !tile.create(sw, sh)) [[unlikely]] return false;
      tile.pixels().fill(0);
      {
        graphics::SoftwareRenderer2D renderer(tile.surface(), nullptr, &allocator_);
        (void)painter.paint_part(renderer, list, push, -(area.x + sx), -(area.y + sy), {0, 0, static_cast<uint32_t>(sw), static_cast<uint32_t>(sh)});
      }
      shrink_into(tile, sx, sy, scale, out, tx, ty, cw, ch);
    }
  }
  return true;
}

uint64_t PartPictures::fingerprint() const {
  uint64_t h = 0;
  for (const Picture& p : pictures_) h = (h ^ p.hash) * 1099511628211ull + p.element;
  return h;
}

uint32_t PartPictures::nesting(const paint::DisplayList& list, const dom::Document& doc) {
  uint32_t most = 0;
  for (const paint::DrawingPartPlace& place : list.parts()) {
    uint32_t levels = 0;
    for (const dom::Node* n = doc.by_serial(place.node); n; n = n->parent) levels += n->is_tag("foreignobject");
    most = levels > most ? levels : most;
  }
  return most;
}

uint64_t PartPictures::fingerprint(const dom::Node* svg) const {
  uint64_t h = 0;
  for (const Picture& p : pictures_) {
    const dom::Node* n = doc_ ? doc_->by_serial(p.element) : nullptr;
    if (n && dom::contains(svg, n)) h = (h ^ p.hash) * 1099511628211ull + p.element;
  }
  return h;
}

bool PartPictures::svg_part(const dom::Node* foreign_object, SvgPartPicture* out) {
  if (!doc_ || foreign_object->owner != doc_) return false;
  for (const Picture& p : pictures_) {
    if (p.element != foreign_object->serial || !p.pixels) continue;
    const paint::Pixmap& px = *p.pixels;
    out->image.pixels = px.pixels();
    out->image.width = static_cast<uint32_t>(px.width());
    out->image.height = static_cast<uint32_t>(px.height());
    out->image.pitch = static_cast<uint32_t>(px.width());
    out->x = p.x, out->y = p.y, out->width = p.width, out->height = p.height;
    return true;
  }
  return false;
}

// --- A drawing in a file of its own --------------------------------------------------------------------------------------------------------------------

namespace {

// What the layout and the painter of a drawing's file ask about its objects. A picture in a file loads nothing from elsewhere, so an object is shown only
// from what the file holds: the drawing itself and the <svg>s in the HTML of its <foreignObject>s, and pictures in data: addresses (<img src>, CSS url()).
class FileObjects final : public IObjectSource, public IObjectPainter {
 public:
  FileObjects(allocators::IAllocator& allocator, SvgFile& file, font::FontSet* fonts) : allocator_(allocator), file_(file), fonts_(fonts), loaded_(allocator) {}
  // The pictures of the <foreignObject>s of the drawings in the HTML (null: left empty).
  void set_parts(ISvgParts* parts) { parts_ = parts; }
  // Did it draw one of those drawings that has <foreignObject>s of its own?
  bool drew_parts() const { return drew_parts_; }

  bool object_info(const dom::Node* element, ObjectInfo* out) override {
    *out = ObjectInfo();
    if (element->is_tag("svg")) {
      out->kind = ObjectKind::Svg;
      out->ready = true;
      svg_natural_size(element, &out->width, &out->height, &out->shape_only);
      return true;
    }
    if (!element->is_tag("img")) return false;
    out->kind = ObjectKind::Image;
    StringView src;
    const Loaded* p = dom::get_attribute(element, "src", &src) ? load(src.trimmed()) : nullptr;
    if (!p) return true;   // (not in the file: its alternative text)
    out->ready = true;
    out->width = p->image.width();
    out->height = p->image.height();
    return true;
  }
  bool drawing_parts(const dom::Node* svg, List<DrawingPart>* out) override { return svg_parts(allocator_, svg, out, file_.styles(), file_.canvas_fonts()); }

  void paint_object(graphics::IRenderer2D& r, uint32_t node, ObjectKind kind, int32_t x, int32_t y, uint32_t w, uint32_t h, const Rect2D& clip) override {
    dom::Document* doc = file_.document();
    const dom::Node* n = doc ? doc->by_serial(node) : nullptr;
    if (!n || w == 0 || h == 0) return;
    if (kind == ObjectKind::Svg && n->is_tag("svg")) {
      draw_drawing(r, n, x, y, w, h, clip);
      return;
    }
    StringView src;
    Loaded* p = kind == ObjectKind::Image && dom::get_attribute(n, "src", &src) ? load(src.trimmed()) : nullptr;
    if (p) draw(r, p->image, x, y, w, h, clip);
  }
  bool background_image_size(uint32_t node, StringView url, int32_t* width, int32_t* height) override {
    (void)node;
    Loaded* p = load(url.trimmed());
    if (!p) return false;
    *width = static_cast<int32_t>(p->image.width());
    *height = static_cast<int32_t>(p->image.height());
    return true;
  }
  void paint_background_image(graphics::IRenderer2D& r, uint32_t node, StringView url, int32_t x, int32_t y, uint32_t w, uint32_t h, const Rect2D& clip) override {
    (void)node;
    if (Loaded* p = load(url.trimmed())) draw(r, p->image, x, y, w, h, clip);
  }

  // The most pixels the pictures of one file may hold together; those past it are not shown.
  static constexpr uint64_t kMaxPixels = uint64_t{16} << 20;

 private:
  struct Loaded {
    explicit Loaded(allocators::IAllocator& a) : address(a), image(a) {}
    String address;
    media::Image image;
    bool ok = false;
  };

  // The picture at a data: address, decoded once (null: not one, not a picture, or past the budget).
  Loaded* load(StringView address) {
    if (!address.starts_with("data:")) return nullptr;   // (anything else would be loaded from elsewhere)
    for (const UniquePointer<Loaded>& had : loaded_)
      if (had->address.view() == address) return had->ok ? had.get() : nullptr;
    auto fresh = UniquePointer<Loaded>::make(allocator_, allocator_);
    if (!fresh || !fresh->address.assign(address)) [[unlikely]] return nullptr;
    ByteBuffer bytes(allocator_);
    String type(allocator_);
    if (decode_data_url(allocator_, address, &bytes, &type)) {
      fresh->ok = media::decode_image(bytes.view(), &fresh->image) || rasterize_nested_svg(allocator_, StringView(bytes.view()), &fresh->image, fonts_, file_.nesting() + 1);
      fresh->ok = fresh->ok && fresh->image.width() != 0 && fresh->image.height() != 0;
      const uint64_t pixels = fresh->ok ? uint64_t{fresh->image.width()} * fresh->image.height() * fresh->image.frame_count() : 0;
      fresh->ok = fresh->ok && pixels <= kMaxPixels - held_;
      held_ += fresh->ok ? pixels : 0;
      if (!fresh->ok) fresh->image.clear();
    }
    Loaded* const got = fresh->ok ? fresh.get() : nullptr;
    if (!loaded_.push_back(util::move(fresh))) [[unlikely]] return nullptr;
    return got;
  }

  // Draws a picture (its first frame: a picture in a picture does not move) over (x, y, w, h), within `clip`.
  static void draw(graphics::IRenderer2D& r, media::Image& image, int32_t x, int32_t y, uint32_t w, uint32_t h, const Rect2D& clip) {
    graphics::Surface s;
    s.pixels = image.frame(0);
    s.width = s.pitch = image.width();
    s.height = image.height();
    if (!s.valid() || !r.push_clip_rect(clip)) [[unlikely]] return;
    r.set_blend(graphics::BlendMode::Alpha);
    r.draw_image_scaled(s, {0, 0, static_cast<float>(s.width), static_cast<float>(s.height)}, {x, y, w, h}, graphics::ImageFilter::Bilinear);
    r.pop_clip();
  }

  // A drawing in the HTML, drawn at the size of its box (at most PartPictures' largest picture).
  void draw_drawing(graphics::IRenderer2D& r, const dom::Node* svg, int32_t x, int32_t y, uint32_t w, uint32_t h, const Rect2D& clip) {
    uint32_t bw = w < PartPictures::kMaxSide ? w : PartPictures::kMaxSide, bh = h < PartPictures::kMaxSide ? h : PartPictures::kMaxSide;
    bh = uint64_t{bw} * bh > PartPictures::kMaxPixels ? static_cast<uint32_t>(PartPictures::kMaxPixels / bw) : bh;
    CanvasBitmap bitmap(allocator_, bw, bh);
    if (!bitmap.valid()) [[unlikely]] return;
    for (const dom::Node* n = svg; n && !drew_parts_; n = dom::next_in_tree(n, svg)) drew_parts_ = n->is_tag("foreignobject");
    if (!draw_svg(svg, &bitmap, file_.styles(), file_.canvas_fonts(), nullptr, parts_, file_.nesting())) [[unlikely]] return;
    const ImageSource shown = bitmap.snapshot();
    media::Image copy(allocator_);
    if (!shown.valid() || !copy.create(bw, bh)) [[unlikely]] return;
    for (uint32_t row = 0; row < bh; ++row) (void)copy.frame(0).subview(uint64_t{row} * bw, bw).copy_from(shown.pixels.subview(uint64_t{row} * shown.pitch, bw));
    draw(r, copy, x, y, w, h, clip);
  }

  allocators::IAllocator& allocator_;
  SvgFile& file_;
  font::FontSet* fonts_;
  List<UniquePointer<Loaded>> loaded_;
  uint64_t held_ = 0;
  ISvgParts* parts_ = nullptr;
  bool drew_parts_ = false;
};

}  // namespace

bool SvgFileParts::lay_out() {
  dom::Document* doc = file_.document();
  const dom::Node* svg = file_.root();
  if (!doc || !svg || !fonts_) return true;   // (no fonts: no text to lay out with, so nothing is shown in them)
  bool any = false;
  for (const dom::Node* n = svg; n && !any; n = dom::next_in_tree(n, svg)) any = n->is_tag("foreignobject");
  if (!any) return true;
  uint32_t width = 0, height = 0;
  svg_natural_size(svg, &width, &height);
  RenderOptions options;
  options.media.width = static_cast<int32_t>(width);
  options.media.height = static_cast<int32_t>(height);
  options.media.scripting = false;   // (a picture runs no scripts)
  StyleSheet sheet(allocator_);
  if (!collect_style_sheets(*doc, options, &sheet)) [[unlikely]] return false;
  sheet.set_viewport(options.media.width, options.media.height);
  FileObjects objects(allocator_, file_, fonts_);
  layout::BuildOptions build;
  build.objects = &objects;
  layout::BoxTree tree(allocator_);
  if (!layout::build_box_tree(*doc, sheet, build, &tree)) [[unlikely]] return false;
  layout::FontMeasurer measurer(*fonts_, &sheet);
  layout::LayoutOptions layout_options;
  layout_options.viewport_width = layout::LayoutUnit::from_px(static_cast<int32_t>(width));
  layout_options.viewport_height = layout::LayoutUnit::from_px(static_cast<int32_t>(height));
  layout_options.measurer = &measurer;
  layout_options.sheet = &sheet;
  if (!layout::layout_tree(tree, layout_options)) [[unlikely]] return false;
  paint::PaintOptions paint_options;
  paint_options.measurer = &measurer;
  paint_options.sheet = &sheet;
  paint_options.doc = doc;
  paint_options.window_width = options.media.width;
  paint_options.window_height = options.media.height;
  paint::DisplayList list(allocator_);
  if (!paint::build_display_list(tree, paint_options, &list)) [[unlikely]] return false;
  if (!pictures_.paint(list, *fonts_, &objects, *doc)) [[unlikely]] return false;
  shown_ = &pictures_;
  if (!objects.drew_parts()) return true;
  // A drawing in the HTML has <foreignObject>s of its own: painted again, with the pictures of those from the painting before (one level deeper each
  // time), until no picture changes. At most once per level of nesting in the file, as the page does (Page::render): a file that shows itself through
  // <use> cannot keep it going. The two sets of pictures take turns: one is read while the other is painted.
  const uint32_t rounds = PartPictures::nesting(list, *doc) + 1;
  PartPictures* before = &pictures_;
  PartPictures* next = &again_;
  uint64_t was = pictures_.fingerprint();
  for (uint32_t round = 1; round < rounds; ++round) {
    objects.set_parts(before);
    if (!next->paint(list, *fonts_, &objects, *doc)) [[unlikely]] return false;
    shown_ = next;
    const uint64_t now = next->fingerprint();
    if (now == was) break;
    was = now;
    PartPictures* const spare = before;
    before = next;
    next = spare;
  }
  return true;
}

bool rasterize_nested_svg(allocators::IAllocator& allocator, StringView text, media::Image* out, font::FontSet* fonts, uint32_t nesting) {
  if (nesting > kMaxSvgNesting) return false;
  SvgFile file(allocator);
  if (!file.open(text, fonts)) return false;
  file.set_nesting(nesting);
  SvgFileParts parts(allocator, file, fonts);
  file.set_parts(&parts);
  return file.draw(0, out);
}

bool rasterize_svg(allocators::IAllocator& allocator, StringView text, media::Image* out, font::FontSet* fonts) { return rasterize_nested_svg(allocator, text, out, fonts, 0); }

bool SvgFileParts::svg_part(const dom::Node* foreign_object, SvgPartPicture* out) {
  if (!tried_) {
    tried_ = true;
    if (!lay_out()) [[unlikely]] {
      pictures_.clear();
      shown_ = &pictures_;
    }
  }
  return shown_->svg_part(foreign_object, out);
}

}  // namespace browser
