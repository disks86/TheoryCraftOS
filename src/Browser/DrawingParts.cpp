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
#include "Browser/Css.hpp"
#include "Browser/ObjectTypes.hpp"
#include "Browser/Renderer.hpp"
#include "Dom/FrameSerial.hpp"
#include "Font/FontSet.hpp"
#include "Graphics/Graphics2D/Software/SoftwareRenderer2D.hpp"
#include "Layout/Box.hpp"
#include "Layout/BoxBuilder.hpp"
#include "Layout/FontMeasurer.hpp"
#include "Layout/Layout.hpp"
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
    if (area.width <= 0 || area.height <= 0) continue;
    if (area.width > kMaxSide) area.width = kMaxSide;
    if (area.height > kMaxSide) area.height = kMaxSide;
    if (uint64_t{static_cast<uint32_t>(area.width)} * static_cast<uint32_t>(area.height) > kMaxPixels) area.height = static_cast<int32_t>(kMaxPixels / static_cast<uint32_t>(area.width));
    Picture picture;
    picture.element = place->node;
    picture.pixels = UniquePointer<paint::Pixmap>::make(allocator_, allocator_);
    if (!picture.pixels || !picture.pixels->create(area.width, area.height)) [[unlikely]] return false;
    {
      graphics::SoftwareRenderer2D renderer(picture.pixels->surface(), nullptr, &allocator_);
      (void)painter.paint_part(renderer, list, i, -area.x, -area.y, {0, 0, static_cast<uint32_t>(area.width), static_cast<uint32_t>(area.height)});   // (inexact clips still draw)
    }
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

// What the layout of a drawing's file asks about its objects: the drawing is the only one (a picture in a file loads nothing else).
class FileObjects final : public IObjectSource {
 public:
  FileObjects(allocators::IAllocator& allocator, const dom::Node* svg) : allocator_(allocator), svg_(svg) {}
  bool object_info(const dom::Node* element, ObjectInfo* out) override {
    *out = ObjectInfo();
    if (element != svg_) return false;
    out->kind = ObjectKind::Svg;
    out->ready = true;
    svg_natural_size(element, &out->width, &out->height, &out->shape_only);
    return true;
  }
  bool drawing_parts(const dom::Node* svg, List<DrawingPart>* out) override { return svg == svg_ ? svg_parts(allocator_, svg, out) : (out->clear(), true); }

 private:
  allocators::IAllocator& allocator_;
  const dom::Node* svg_;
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
  FileObjects objects(allocator_, svg);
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
  return pictures_.paint(list, *fonts_, nullptr, *doc);   // (a picture in a file shows no pictures of its own: it loads nothing)
}

bool SvgFileParts::svg_part(const dom::Node* foreign_object, SvgPartPicture* out) {
  if (!tried_) {
    tried_ = true;
    if (!lay_out()) [[unlikely]] pictures_.clear();
  }
  return pictures_.svg_part(foreign_object, out);
}

}  // namespace browser
