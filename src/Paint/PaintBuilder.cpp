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

#include "Paint/PaintBuilder.hpp"
#include "Dom/Form.hpp"
#include "Font/BidiClass.hpp"
#include "Browser/ColorPanel.hpp"
#include "Browser/DatePicker.hpp"
#include "Paint/ControlText.hpp"
#include "Paint/Raster.hpp"
#include "Paint/Tiling.hpp"

namespace paint {

using layout::Box;
using layout::BoxId;
using layout::BoxKind;
using layout::BoxTree;
using layout::Fragment;
using layout::kNoBox;
using layout::LayoutUnit;
using browser::Style;

namespace {

constexpr uint32_t kDefaultInk = 0xFF000000u;
constexpr uint32_t kLinkInk = 0xFF0000EEu;

IRect snap(LayoutUnit x, LayoutUnit y, LayoutUnit w, LayoutUnit h) {
  IRect r;
  r.x = x.round();
  r.y = y.round();
  r.width = (x + w).round() - r.x;
  r.height = (y + h).round() - r.y;
  return r;
}

uint32_t with_alpha(uint32_t color, uint32_t alpha_scale_255) {
  const uint32_t a = ((color >> 24) * alpha_scale_255 + 127) / 255;
  return (color & 0x00FFFFFFu) | (a << 24);
}

// An ancestor between a stacking context and a context inside it that clips (overflow other than visible) but is no context itself: what it clips is painted
// by the context above, so the clip has to be put around it again.
struct ClipRef {
  BoxId id = kNoBox;
  LayoutUnit ax, ay;
};
constexpr uint32_t kMaxClipRefs = 6;
struct ClipChain {
  ClipRef refs[kMaxClipRefs];
  uint32_t count = 0;
};

struct Entry {
  BoxId id = kNoBox;
  LayoutUnit ax, ay;
  int32_t z = 0;
  uint32_t order = 0;
  bool bars = false;   // only the scroll bars of the box: what is in it is painted elsewhere
  ClipChain clips;
};

class Builder {
 public:
  Builder(const BoxTree& tree, const PaintOptions& options, DisplayList* out) : tree_(tree), options_(options), out_(*out), measurer_(*options.measurer) {}

  bool run() {
    out_.clear();
    const BoxId root = tree_.root();
    if (root == kNoBox) return false;
    find_page_background(root);
    paint_context(root, LayoutUnit(), LayoutUnit());
    const uint64_t popup_op = popup_in_window_ ? push_window() : kNoOp;
    paint_popup();
    if (popup_op != kNoOp) {
      pop_window(popup_op);
      popup_bottom_ = 0;   // (the page cannot be scrolled to it)
    }
    const Box& r = tree_.box(root);
    out_.set_extent(r.width.ceil(), r.height.ceil() > popup_bottom_ ? r.height.ceil() : popup_bottom_);
    return !failed_;
  }

 private:
  allocators::IAllocator& allocator() const { return tree_.allocator(); }

  void add(const Op& op) { failed_ |= !out_.add(op); }

  // --- the page's canvas: the background of <html>, else of <body>, covers everything and is not painted again by the box that gave it
  void find_page_background(BoxId root) {
    if (!options_.doc) return;
    const Box& r = tree_.box(root);
    for (uint64_t i = 0; i < r.children.count() && html_ == kNoBox; ++i) {
      const dom::Node* n = options_.doc->by_serial(tree_.box(r.children[i]).node);
      if (n && n->is_tag("html")) html_ = r.children[i];
    }
    if (html_ == kNoBox) return;
    const Box& h = tree_.box(html_);
    if (h.style.own_background && (h.style.background_argb >> 24) != 0) {
      out_.set_background(h.style.background_argb);
      skip_background_of_ = html_;
      return;
    }
    for (uint64_t i = 0; i < h.children.count(); ++i) {
      const BoxId c = h.children[i];
      const dom::Node* n = options_.doc->by_serial(tree_.box(c).node);
      if (n && n->is_tag("body")) {
        const Box& bb = tree_.box(c);
        if (bb.style.own_background && (bb.style.background_argb >> 24) != 0) {
          out_.set_background(bb.style.background_argb);
          skip_background_of_ = c;
        }
        return;
      }
    }
  }

  // --- stacking contexts
  // Does the box make a stacking context? An integer z-index on a positioned box does; opacity below 1 and transforms do, and fixed and sticky boxes always.
  static bool makes_context(const Box& b) {
    const Style& s = b.style;
    return (s.position != browser::Position::Static && !s.z_index_auto) || s.position == browser::Position::Fixed || s.position == browser::Position::Sticky || b.holds_fixed || s.opacity_x1000 < 1000 || !s.transform_value.empty() || !s.translate.empty() || !s.rotate.empty() ||
           !s.scale.empty() || !s.filter.empty() || !s.clip_path.empty() || !s.mask_image.empty();
  }
  // Is it painted in the positioned layer of its stacking context (as a unit)? Every positioned box is, and so is every context.
  static bool is_context(const Box& b) { return makes_context(b) || b.style.position != browser::Position::Static; }

  static bool clips(const Box& b) { return b.style.overflow_x != browser::Overflow::Visible || b.style.overflow_y != browser::Overflow::Visible; }

  // Finds the stacking contexts below `id` that are not inside a float or an inline-block or another context: they are painted by this context.
  void gather(BoxId id, LayoutUnit ax, LayoutUnit ay, List<Entry>* out, const ClipChain& chain) {
    const Box& b = tree_.box(id);
    for (uint64_t i = 0; i < b.children.count(); ++i) {
      const BoxId cid = b.children[i];
      const Box& c = tree_.box(cid);
      const uint64_t from = out->count();
      if (c.kind == BoxKind::Text || c.kind == BoxKind::LineBreak || c.kind == BoxKind::Marker) continue;
      if (c.kind == BoxKind::Inline) {
        gather(cid, ax, ay, out, chain);
        continue;
      }
      const LayoutUnit cx = ax + c.x, cy = ay + c.y;
      // what a clip of this box holds, for the boxes inside it
      ClipChain inside = chain;
      if (clips(c) && inside.count < kMaxClipRefs) {
        inside.refs[inside.count].id = cid;
        inside.refs[inside.count].ax = cx;
        inside.refs[inside.count].ay = cy;
        ++inside.count;
      }
      if (is_context(c)) {
        Entry e;
        e.id = cid;
        e.ax = cx;
        e.ay = cy;
        e.z = c.style.z_index;
        e.order = order_++;
        // the clips of the boxes between: they hold everything but a box out of the flow whose containing block is outside the clipping box
        for (uint32_t k = 0; k < chain.count; ++k)
          if (tree_.holds(chain.refs[k].id, cid)) e.clips.refs[e.clips.count++] = chain.refs[k];
        failed_ |= !out->push_back(e);
        // a positioned box without a z-index does not make a stacking context: the positioned boxes inside it belong to this one, too. They are held by what holds
        // it and by its own clip, not by the clips it escapes (an absolute box in a body of height 0 with overflow: auto).
        if (!makes_context(c)) {
          ClipChain below = e.clips;
          if (inside.count > chain.count && below.count < kMaxClipRefs) below.refs[below.count++] = inside.refs[inside.count - 1];
          gather(cid, cx, cy, out, below);
          add_bars(cid, cx, cy, from, e.clips, out);
        }
        continue;
      }
      if (c.floated || c.kind == BoxKind::InlineBlock || (c.kind == BoxKind::Replaced && c.is_inline_level())) continue;   // (painted as units, with what is in them)
      gather(cid, cx, cy, out, inside);
      add_bars(cid, cx, cy, from, chain, out);
    }
  }

  // The scroll bars of `id` come after the contexts from `from` on that are inside it, whatever their z-index, and so below what comes over those.
  void add_bars(BoxId id, LayoutUnit ax, LayoutUnit ay, uint64_t from, const ClipChain& clips, List<Entry>* out) {
    if (!area_of(id) && !has_handle(tree_.box(id))) return;
    Entry e;
    e.id = id;
    e.ax = ax, e.ay = ay;
    e.bars = true;
    e.order = order_++;
    e.clips = clips;
    for (uint64_t i = from; i < out->count(); ++i) {
      const Entry& other = (*out)[i];
      for (uint32_t k = 0; k < other.clips.count; ++k) e.z = other.clips.refs[k].id == id && other.z > e.z ? other.z : e.z;
    }
    failed_ |= !out->push_back(e);
  }
  const ScrollArea* area_of(BoxId id) const {
    for (const ScrollArea& a : options_.scroll_areas)
      if (a.box == id) return &a;
    return nullptr;
  }

  // A context found below `clips`: painted inside them.
  void paint_entry(const Entry& e) {
    for (uint32_t k = 0; k < e.clips.count; ++k) push_clip(tree_.box(e.clips.refs[k].id), e.clips.refs[k].ax, e.clips.refs[k].ay);
    if (e.bars) {
      paint_scroll_bars(e.id, e.ax, e.ay);
    } else {
      const uint64_t window_op = open_window(e.id);
      paint_context(e.id, e.ax, e.ay);
      close_window(window_op);
    }
    for (uint32_t k = 0; k < e.clips.count; ++k) pop_clip();
  }

  void paint_context(BoxId id, LayoutUnit ax, LayoutUnit ay) {
    const Box& b = tree_.box(id);
    if (b.style.opaque_zero || depth_ > 120) return;
    ++depth_;
    const Effects effects = open_effects(b, ax, ay);   // transform, clip-path and filter: the groups around the box and what is in it
    const bool layer = b.style.opacity_x1000 < 1000 && b.kind != BoxKind::Root;
    const uint64_t layer_op = out_.count();
    if (layer) {
      Op op;
      op.kind = OpKind::PushLayer;
      op.rect = snap(ax - LayoutUnit::from_px(64), ay - LayoutUnit::from_px(64), b.width + LayoutUnit::from_px(128), b.height + LayoutUnit::from_px(128));
      op.opacity = static_cast<uint8_t>((b.style.opacity_x1000 * 255 + 500) / 1000);
      add(op);
    }
    paint_box(id, ax, ay);
    const bool clipped = b.kind != BoxKind::Root && push_clip(b, ax, ay);

    List<Entry> contexts(allocator());
    const bool whole = b.kind == BoxKind::Root || makes_context(b) || (!is_context(b) && (b.floated || b.kind == BoxKind::InlineBlock || b.kind == BoxKind::Replaced));
    if (whole) gather(id, ax, ay, &contexts, ClipChain());   // (otherwise the context above paints them)
    // order: z-index (stable, so tree order among equals)
    for (uint64_t i = 1; i < contexts.count(); ++i) {
      for (uint64_t j = i; j > 0 && contexts[j - 1].z > contexts[j].z; --j) {
        Entry t = contexts[j];
        contexts[j] = contexts[j - 1];
        contexts[j - 1] = t;
      }
    }
    // (a box out of the flow that is placed against something further out is not clipped by this one)
    const auto paint_in_clip = [&](const Entry& e) {
      const bool escapes = clipped && !tree_.holds(id, e.id);
      if (escapes) pop_clip();
      paint_entry(e);
      if (escapes) push_clip(b, ax, ay);
    };
    for (const Entry& e : contexts)
      if (e.z < 0) paint_in_clip(e);
    walk(id, ax, ay, 0);   // the backgrounds and borders of blocks
    walk(id, ax, ay, 1);   // floats
    if (b.look == layout::ControlLook::Field || b.look == layout::ControlLook::Area) paint_selected(id, ax, ay);
    walk(id, ax, ay, 2);   // inline content
    for (const Entry& e : contexts)
      if (e.z >= 0) paint_in_clip(e);

    if (b.look == layout::ControlLook::Field || b.look == layout::ControlLook::Area) paint_caret(id, ax, ay);
    if (clipped && whole) paint_scroll_bars(id, ax, ay);   // (the context around a box that only is positioned paints them: add_bars)
    if (clipped) pop_clip();
    paint_outline(id, ax, ay);
    if (layer && !failed_) {
      Op& open = out_.mutable_op(layer_op);   // (what is in it can reach further than the box)
      open.rect = union_of(open.rect, content_bounds(layer_op + 1));
      Op op;
      op.kind = OpKind::PopLayer;
      add(op);
    }
    close_effects(effects);
    --depth_;
  }

  // --- what is fixed to the window: a group whose place follows the scrolling (kWindowTransform)
  static constexpr uint64_t kNoOp = ~uint64_t{0};
  uint64_t open_window(BoxId id) {
    if (!tree_.box(id).fixed_to_window || in_window_) return kNoOp;
    in_window_ = true;
    return push_window();
  }
  void close_window(uint64_t at) {
    if (at == kNoOp) return;
    pop_window(at);
    in_window_ = false;
  }
  uint64_t push_window() {
    Op op;
    op.kind = OpKind::PushTransform;
    op.data = kWindowTransform;
    add(op);
    return out_.count() - 1;
  }
  void pop_window(uint64_t at) {
    if (failed_) [[unlikely]] return;
    out_.mutable_op(at).rect = content_bounds(at + 1);
    Op op;
    op.kind = OpKind::PopTransform;
    add(op);
  }
  static constexpr IRect kEverywhere{-(1 << 28), -(1 << 28), 1 << 29, 1 << 29};

  // --- transforms, filters and clip-path: groups around a stacking context
  struct Effects {
    uint64_t transform_op = kNoOp, filter_op = kNoOp, effect_op = kNoOp;
    const Box* box = nullptr;        // (of the effect)
    IRect border;
    bool own_filter = false;         // the whole filter property is the effect's
    bool clip_path = false, mask = false;
    int32_t filter_grow = 0;
  };

  static IRect union_of(const IRect& a, const IRect& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    IRect r;
    r.x = a.x < b.x ? a.x : b.x;
    r.y = a.y < b.y ? a.y : b.y;
    r.width = (a.right() > b.right() ? a.right() : b.right()) - r.x;
    r.height = (a.bottom() > b.bottom() ? a.bottom() : b.bottom()) - r.y;
    return r;
  }

  // What the operations from `begin` on can draw (a transform inside counts as its transformed bounds).
  IRect content_bounds(uint64_t begin) const {
    IRect bounds;
    const uint64_t end = out_.count();
    for (uint64_t i = begin; i < end; ++i) {
      const Op& op = out_.op(i);
      switch (op.kind) {
        case OpKind::PushTransform: {
          // (what is fixed to the window can be anywhere on the page)
          bounds = union_of(bounds, op.data == kWindowTransform ? kEverywhere : transformed_bounds(out_.transform(op.data, ScrollOffset()), op.rect));
          const uint64_t close = out_.group_end(i);
          i = close < end ? close : end;
          break;
        }
        case OpKind::PushFilter:
        case OpKind::FillRect:
        case OpKind::Border:
        case OpKind::Gradient:
        case OpKind::Text:
        case OpKind::Object:
        case OpKind::Shadow:
        case OpKind::Image: bounds = union_of(bounds, op.rect); break;
        default: break;
      }
    }
    return bounds;
  }

  static IRect grow_rect(const IRect& r, int32_t by) {
    IRect out = r;
    out.x -= by;
    out.y -= by;
    out.width += 2 * by;
    out.height += 2 * by;
    return out;
  }

  Effects open_effects(const Box& b, LayoutUnit ax, LayoutUnit ay) {
    Effects e;
    if (b.kind == BoxKind::Root || !options_.sheet) return e;
    const Style& s = b.style;
    const double w = static_cast<double>(b.width.to_px100()) / 100.0, h = static_cast<double>(b.height.to_px100()) / 100.0;
    const double px = static_cast<double>(ax.to_px100()) / 100.0, py = static_cast<double>(ay.to_px100()) / 100.0;
    if (Affine page; box_transform(b, ax, ay, *options_.sheet, &page)) {
      Op op;
      op.kind = OpKind::PushTransform;
      failed_ |= !out_.add_transform(page, &op.data);
      e.transform_op = out_.count();
      add(op);
    }
    if (!s.clip_path.empty()) {
      browser::ClipPath cp;
      ClipShape shape;
      if (options_.sheet->clip_path(s, &cp) && build_shape(b, cp, px, py, w, h, &shape)) {
        Op op;
        op.kind = OpKind::PushClipPath;
        op.rect = shape_bounds(shape);
        failed_ |= !out_.add_shape(shape, &op.data);
        add(op);
        e.clip_path = true;
      }
    }
    if (!s.mask_image.empty()) e.mask = open_mask(b, ax, ay);
    const auto names = [&](const browser::TextRef& value, StringView what) { return !value.empty() && options_.sheet->text(value).find(what) != StringView::npos; };
    e.own_filter = names(s.filter, "url(");
    if (options_.effects && b.node && (e.own_filter || names(s.clip_path, "url(") || names(s.clip_path, "path(") || names(s.mask_image, "#"))) {
      // (what it is is made when what is in the box is known: close_effects)
      Op op;
      op.kind = OpKind::PushFilter;
      failed_ |= !out_.add_filter(FilterData(), &op.data);
      e.effect_op = out_.count();
      e.box = &b;
      e.border = snap(ax, ay, b.width, b.height);
      add(op);
    }
    if (!s.filter.empty() && !(e.own_filter && options_.effects)) {
      List<browser::FilterFunction> fns(allocator());
      FilterData data;
      if (options_.sheet->filters(s.filter, s, &fns)) {
        for (uint64_t i = 0; i < fns.count() && data.count < kMaxFilterSteps; ++i) {
          const browser::FilterFunction& f = fns[i];
          if (f.kind == browser::FilterFunction::Url) continue;
          FilterStep step;
          step.kind = static_cast<FilterStep::Kind>(f.kind);
          step.amount = static_cast<float>(f.amount);
          if (f.kind == browser::FilterFunction::Blur) {
            if (step.amount <= 0.0f) continue;
            e.filter_grow += blur_reach(step.amount) + 1;
          } else if (f.kind == browser::FilterFunction::DropShadow) {
            step.dx = static_cast<float>(f.shadow.x_px100) / 100.0f;
            step.dy = static_cast<float>(f.shadow.y_px100) / 100.0f;
            step.blur = static_cast<float>(f.shadow.blur_px100 > 0 ? f.shadow.blur_px100 : 0) / 100.0f;
            step.color = f.shadow.current_color ? ink_of(s) : f.shadow.color;
            const float ox = step.dx < 0 ? -step.dx : step.dx, oy = step.dy < 0 ? -step.dy : step.dy;
            e.filter_grow += static_cast<int32_t>(ox > oy ? ox : oy) + blur_reach(step.blur / 2.0f) + 2;
          }
          data.steps[data.count++] = step;
        }
      }
      if (data.count > 0) {
        Op op;
        op.kind = OpKind::PushFilter;
        failed_ |= !out_.add_filter(data, &op.data);
        e.filter_op = out_.count();
        add(op);
      }
    }
    return e;
  }

  // mask-image: the first url() layer (positioned in and clipped to the border box) masks the box and what is in it. Other kinds of mask layer (gradients)
  // and the layers below the first are not drawn: the box is shown unmasked then.
  bool open_mask(const Box& b, LayoutUnit ax, LayoutUnit ay) {
    List<browser::BackgroundLayer> layers(allocator());
    if (!options_.sheet->mask_layers(b.style, &layers)) return false;
    for (const browser::BackgroundLayer& layer : layers) {
      if (layer.image != browser::BackgroundLayer::Url || layer.url.empty()) continue;
      if (layer.url.starts_with('#')) return false;   // (a <mask>: open_effects)
      const IRect border_rect = snap(ax, ay, b.width, b.height);
      ImageLayerData d;
      d.origin = d.clip = border_rect;
      d.size_mode = static_cast<ImageLayerData::SizeMode>(layer.size_mode);
      if (layer.size_mode == browser::BackgroundLayer::Explicit) {
        d.size_w = layer.size_w.is_auto() ? -1.0f : dim_px(layer.size_w, static_cast<float>(border_rect.width));
        d.size_h = layer.size_h.is_auto() ? -1.0f : dim_px(layer.size_h, static_cast<float>(border_rect.height));
      }
      d.pos_x_percent_x100 = layer.position_x.percent_x100;
      d.pos_x_px100 = layer.position_x.px100;
      d.pos_y_percent_x100 = layer.position_y.percent_x100;
      d.pos_y_px100 = layer.position_y.px100;
      d.repeat_x = static_cast<uint8_t>(layer.repeat_x);
      d.repeat_y = static_cast<uint8_t>(layer.repeat_y);
      Op op;
      op.kind = OpKind::PushMask;
      op.rect = border_rect;
      failed_ |= !out_.add_image(d, &op.data);
      failed_ |= !out_.add_text(layer.url, &op.text_offset);
      op.text_length = static_cast<uint32_t>(layer.url.size());
      add(op);
      return true;
    }
    return false;
  }

  void close_effects(const Effects& e) {
    if (e.filter_op != kNoOp) {
      out_.mutable_op(e.filter_op).rect = grow_rect(content_bounds(e.filter_op + 1), e.filter_grow);
      Op op;
      op.kind = OpKind::PopFilter;
      add(op);
    }
    if (e.effect_op != kNoOp) {
      const IRect content = content_bounds(e.effect_op + 1);
      SharedPointer<const IGroupEffect> effect = options_.effects->group_effect(e.box->node, e.box->style, e.border, content);
      out_.mutable_op(e.effect_op).rect = effect ? effect->bounds(content) : content;
      out_.mutable_filter(out_.op(e.effect_op).data).effect = effect;
      Op op;
      op.kind = OpKind::PopFilter;
      add(op);
    }
    if (e.mask) pop_clip();
    if (e.clip_path) pop_clip();
    if (e.transform_op != kNoOp) {
      out_.mutable_op(e.transform_op).rect = content_bounds(e.transform_op + 1);
      Op op;
      op.kind = OpKind::PopTransform;
      add(op);
    }
  }

  // The clip-path shape in page coordinates (the reference box defaults to the border box). False for the shapes that are not supported (path(), url()).
  bool build_shape(const Box& b, const browser::ClipPath& cp, double px, double py, double w, double h, ClipShape* out) const {
    using browser::ClipPath;
    if (cp.kind == ClipPath::None || cp.kind == ClipPath::Path || cp.kind == ClipPath::Url) return false;
    double rx = px, ry = py, rw = w, rh = h;   // the reference box
    if (cp.reference_box == browser::BackgroundBox::PaddingBox || cp.reference_box == browser::BackgroundBox::ContentBox) {
      rx += static_cast<double>(b.border.left.to_px100()) / 100.0;
      ry += static_cast<double>(b.border.top.to_px100()) / 100.0;
      rw -= static_cast<double>(b.border.horizontal().to_px100()) / 100.0;
      rh -= static_cast<double>(b.border.vertical().to_px100()) / 100.0;
      if (cp.reference_box == browser::BackgroundBox::ContentBox) {
        rx = px + static_cast<double>(b.content_left().to_px100()) / 100.0;
        ry = py + static_cast<double>(b.content_top().to_px100()) / 100.0;
        rw = static_cast<double>(b.content_width().to_px100()) / 100.0;
        rh = static_cast<double>(b.content_height().to_px100()) / 100.0;
      }
    }
    if (rw < 0) rw = 0;
    if (rh < 0) rh = 0;
    const int32_t w100 = static_cast<int32_t>(rw * 100), h100 = static_cast<int32_t>(rh * 100);
    auto fx = [&](const browser::Dimension& d) { return static_cast<float>(d.resolve(w100)) / 100.0f; };
    auto fy = [&](const browser::Dimension& d) { return static_cast<float>(d.resolve(h100)) / 100.0f; };
    *out = ClipShape();
    const float frx = static_cast<float>(rx), fry = static_cast<float>(ry), frw = static_cast<float>(rw), frh = static_cast<float>(rh);
    switch (cp.kind) {
      case ClipPath::Box:
        out->x = frx; out->y = fry; out->width = frw; out->height = frh;
        out->radii = radii_of(b);
        return true;
      case ClipPath::Inset: {
        const float top = fy(cp.inset[0]), right = fx(cp.inset[1]), bottom = fy(cp.inset[2]), left = fx(cp.inset[3]);
        out->x = frx + left;
        out->y = fry + top;
        out->width = frw - left - right;
        out->height = frh - top - bottom;
        if (out->width < 0) out->width = 0;
        if (out->height < 0) out->height = 0;
        graphics::CornerRadii& r = out->radii;
        r.tl_x = fx(cp.round[0].h); r.tl_y = fy(cp.round[0].v);
        r.tr_x = fx(cp.round[1].h); r.tr_y = fy(cp.round[1].v);
        r.br_x = fx(cp.round[2].h); r.br_y = fy(cp.round[2].v);
        r.bl_x = fx(cp.round[3].h); r.bl_y = fy(cp.round[3].v);
        return true;
      }
      case ClipPath::Circle:
      case ClipPath::Ellipse: {
        const float cx = frx + static_cast<float>(cp.center_x.resolve(w100)) / 100.0f, cy = fry + static_cast<float>(cp.center_y.resolve(h100)) / 100.0f;
        const float to_left = cx - frx, to_right = frx + frw - cx, to_top = cy - fry, to_bottom = fry + frh - cy;
        const float near_x = to_left < to_right ? to_left : to_right, near_y = to_top < to_bottom ? to_top : to_bottom;
        const float far_x = to_left > to_right ? to_left : to_right, far_y = to_top > to_bottom ? to_top : to_bottom;
        float radius_x, radius_y;
        if (cp.kind == ClipPath::Circle) {
          float r;
          if (cp.radius_x.is_auto()) {
            r = cp.radius_far ? (far_x > far_y ? far_x : far_y) : (near_x < near_y ? near_x : near_y);
          } else if (cp.radius_x.kind == browser::Dimension::Percent) {   // (a percentage of sqrt((w^2 + h^2) / 2))
            const float norm = static_cast<float>(fmath::sqrt(static_cast<double>(frw * frw + frh * frh) / 2.0));
            r = norm * static_cast<float>(cp.radius_x.x100) / 10000.0f;
          } else {
            r = static_cast<float>(cp.radius_x.x100) / 100.0f;
          }
          radius_x = radius_y = r;
        } else {
          radius_x = cp.radius_x.is_auto() ? (cp.radius_far ? far_x : near_x) : fx(cp.radius_x);
          radius_y = cp.radius_y.is_auto() ? (cp.radius_far ? far_y : near_y) : fy(cp.radius_y);
        }
        if (radius_x < 0) radius_x = 0;
        if (radius_y < 0) radius_y = 0;
        out->x = cx - radius_x;
        out->y = cy - radius_y;
        out->width = 2 * radius_x;
        out->height = 2 * radius_y;
        out->radii = graphics::CornerRadii{radius_x, radius_y, radius_x, radius_y, radius_x, radius_y, radius_x, radius_y};
        return true;
      }
      case ClipPath::Polygon:
        if (cp.point_count < 3) return false;
        out->polygon = true;
        out->evenodd = cp.evenodd;
        out->point_count = cp.point_count < kMaxClipPoints ? cp.point_count : kMaxClipPoints;
        for (uint32_t i = 0; i < out->point_count; ++i) {
          out->points[i].x = frx + fx(cp.points_x[i]);
          out->points[i].y = fry + fy(cp.points_y[i]);
        }
        return true;
      default: return false;
    }
  }

  // phase 0: block backgrounds, 1: floats, 2: inline content
  void walk(BoxId id, LayoutUnit ax, LayoutUnit ay, int phase) {
    const Box& b = tree_.box(id);
    if (phase == 2 && b.inline_content) paint_lines(id, ax, ay);
    for (uint64_t i = 0; i < b.children.count(); ++i) {
      const BoxId cid = b.children[i];
      const Box& c = tree_.box(cid);
      switch (c.kind) {
        case BoxKind::Text:
        case BoxKind::LineBreak: continue;
        case BoxKind::Marker:
          if (phase == 2) paint_marker(id, cid, ax, ay);
          continue;
        case BoxKind::Inline:
          if (phase == 1) walk(cid, ax, ay, phase);   // (floats can sit inside inline boxes)
          continue;
        default: break;
      }
      if (is_context(c)) continue;   // (painted by the context)
      const LayoutUnit cx = ax + c.x, cy = ay + c.y;
      if (c.floated) {
        if (phase == 1) paint_context(cid, cx, cy);
        continue;
      }
      if (c.kind == BoxKind::InlineBlock || (c.kind == BoxKind::Replaced && c.is_inline_level())) continue;   // (in a line: painted with it)
      if (phase == 0) paint_box(cid, cx, cy);
      const bool clipped = push_clip(c, cx, cy);
      walk(cid, cx, cy, phase);
      if (clipped) pop_clip();
      if (phase == 2) paint_outline(cid, cx, cy);   // (a box that is no stacking context has its outline over its content)
    }
  }

  // --- clipping
  graphics::CornerRadii radii_of(const Box& b) const {
    graphics::CornerRadii r;
    const Style& s = b.style;
    const int32_t w100 = static_cast<int32_t>(b.width.to_px100()), h100 = static_cast<int32_t>(b.height.to_px100());
    auto h = [&](int i) { return static_cast<float>(s.radius[i].h.resolve(w100)) / 100.0f; };
    auto v = [&](int i) { return static_cast<float>(s.radius[i].v.resolve(h100)) / 100.0f; };
    r.tl_x = h(0); r.tl_y = v(0);
    r.tr_x = h(1); r.tr_y = v(1);
    r.br_x = h(2); r.br_y = v(2);
    r.bl_x = h(3); r.bl_y = v(3);
    return r;
  }

  // The corners of what is inside of the border (or the border and the padding), that much of each side.
  graphics::CornerRadii inner_radii(const Box& b, LayoutUnit top, LayoutUnit right, LayoutUnit bottom, LayoutUnit left) const {
    graphics::CornerRadii r = radii_of(b);
    const auto px = [](LayoutUnit u) { return static_cast<float>(u.to_px100()) / 100.0f; };
    const auto less = [](float v, float d) { return v > d ? v - d : 0.0f; };
    const float t = px(top), rr = px(right), bb = px(bottom), l = px(left);
    r.tl_x = less(r.tl_x, l); r.tl_y = less(r.tl_y, t);
    r.tr_x = less(r.tr_x, rr); r.tr_y = less(r.tr_y, t);
    r.br_x = less(r.br_x, rr); r.br_y = less(r.br_y, bb);
    r.bl_x = less(r.bl_x, l); r.bl_y = less(r.bl_y, bb);
    return r;
  }

  static bool has_radius(const graphics::CornerRadii& r) {
    return r.tl_x > 0 || r.tl_y > 0 || r.tr_x > 0 || r.tr_y > 0 || r.br_x > 0 || r.br_y > 0 || r.bl_x > 0 || r.bl_y > 0;
  }

  bool push_clip(const Box& b, LayoutUnit ax, LayoutUnit ay) {
    if (!clips(b)) return false;
    Op op;
    op.kind = OpKind::PushClip;
    op.rect = snap(ax + b.border.left, ay + b.border.top, b.width - b.border.horizontal(), b.height - b.border.vertical());
    op.radii = inner_radii(b, b.border.top, b.border.right, b.border.bottom, b.border.left);
    if (b.look == layout::ControlLook::Menu || b.look == layout::ControlLook::Field) {   // (the text in it stays off the arrow, and off the edge)
      const IRect inner = snap(ax + b.content_left(), ay, b.content_width(), b.height);
      op.rect.x = inner.x;
      op.rect.width = inner.width;
      if (has_picker(b)) {   // (and off the button)
        const IRect outer = snap(ax, ay, b.width, b.height);
        const bool rtl = b.style.direction == browser::Direction::Rtl;
        int32_t over = rtl ? outer.x + browser::DatePicker::kButton - inner.x : inner.right() - (outer.right() - browser::DatePicker::kButton);
        over = over < 0 ? 0 : over < op.rect.width ? over : op.rect.width;
        op.rect.width -= over;
        op.rect.x += rtl ? over : 0;
      }
      op.radii = graphics::CornerRadii();
    }
    add(op);
    return true;
  }

  // The scroll bars lie over the content at the right and the bottom: the strip, and the part that shows where the box is (grey on grey: seen on light and dark).
  void paint_scroll_bars(BoxId id, LayoutUnit ax, LayoutUnit ay) {
    if (const ScrollArea* area = area_of(id)) paint_scroll_bars(*area);
    const Box& b = tree_.box(id);
    if (!has_handle(b)) return;
    // the handle that changes the size of the box: two slanted lines in the corner
    const bool rtl = b.style.direction == browser::Direction::Rtl;
    const IRect inner = snap(ax + b.border.left, ay + b.border.top, b.width - b.border.horizontal(), b.height - b.border.vertical());
    if (inner.width < kResizeHandle || inner.height < kResizeHandle) return;
    const IRect handle{rtl ? inner.x : inner.right() - kResizeHandle, inner.bottom() - kResizeHandle, kResizeHandle, kResizeHandle};
    const int32_t corner = rtl ? handle.x + 2 : handle.right() - 2, way = rtl ? 1 : -1, bottom = handle.bottom() - 2;
    constexpr int32_t kLines[] = {10, 5};
    for (const int32_t far : kLines) stroke(corner + way * far, bottom, corner, bottom - far, 1, 0xFF767676u);
    Op op;
    op.kind = OpKind::Hit;
    op.node = b.node;
    op.rect = handle;
    using browser::Cursor;
    using browser::Resize;
    op.cursor = static_cast<uint8_t>(b.style.resize == Resize::Horizontal ? Cursor::EwResize : b.style.resize == Resize::Vertical ? Cursor::NsResize : rtl ? Cursor::NeswResize : Cursor::NwseResize);
    add(op);
  }
  static bool has_handle(const Box& b) { return b.style.resize != browser::Resize::None && clips(b) && b.kind != BoxKind::Inline && b.kind != BoxKind::Root && b.node != 0; }
  void paint_scroll_bars(const ScrollArea& area) {
    for (const bool vertical : kBothWays) {
      if (vertical ? !area.has_bar_y() : !area.has_bar_x()) continue;
      Op op;
      op.kind = OpKind::FillRect;
      op.rect = area.track(vertical, kScrollBarThickness);
      op.color = 0x30808080u;
      add(op);
      op.rect = area.thumb(vertical, kScrollBarThickness);
      op.rect.x += 2, op.rect.y += 2, op.rect.width -= 4, op.rect.height -= 4;
      op.color = 0xE0707070u;
      const float round = static_cast<float>(kScrollBarThickness - 4) / 2.0f;
      op.radii.tl_x = op.radii.tl_y = op.radii.tr_x = op.radii.tr_y = op.radii.br_x = op.radii.br_y = op.radii.bl_x = op.radii.bl_y = round;
      add(op);
    }
  }
  static constexpr bool kBothWays[] = {true, false};

  void pop_clip() {
    Op op;
    op.kind = OpKind::PopClip;
    add(op);
  }

  // --- what the pointer finds
  void add_hit(const Box& b, const IRect& rect) {
    if (!b.node || rect.empty() || b.style.pointer_events == browser::PointerEvents::None) return;
    Op op;
    op.kind = OpKind::Hit;
    op.rect = rect;
    op.node = b.node;
    op.cursor = static_cast<uint8_t>(b.style.cursor);
    add(op);
  }

  // --- a box's own decoration: shadows, background, border
  static uint32_t ink_of(const Style& s) { return s.color_argb_set ? s.color_argb : s.color ? s.color : kDefaultInk; }   // (with its alpha: transparent is a colour too)

  void paint_box(BoxId id, LayoutUnit ax, LayoutUnit ay) {
    const Box& b = tree_.box(id);
    if (b.kind == BoxKind::Root || b.style.visibility != browser::Visibility::Visible) return;
    const Style& s = b.style;
    const IRect rect = snap(ax, ay, b.width, b.height);
    const graphics::CornerRadii radii = radii_of(b);
    if (rect.empty() && b.kind != BoxKind::Replaced) return;
    add_hit(b, rect);
    if (!s.box_shadow.empty() && options_.sheet) paint_shadows(b, ax, ay, rect, radii, false);
    const bool skip_bg = id == skip_background_of_, native = has_native_frame(b);
    if (native) paint_control_frame(b, rect);
    if (!skip_bg && !native) {
      if (s.own_background && (s.background_argb >> 24) != 0) {
        Op op;
        op.kind = OpKind::FillRect;
        op.rect = rect;
        op.color = s.background_argb;
        op.radii = radii;
        add(op);
      }
      if (!s.background_image.empty() && options_.sheet) paint_background_layers(b, ax, ay, rect, radii);
    }
    if (!s.box_shadow.empty() && options_.sheet) paint_shadows(b, ax, ay, rect, radii, true);
    if (!native && !(b.look == layout::ControlLook::Fieldset && paint_fieldset_border(b, rect, radii))) paint_border(b, rect, radii);
    if (b.look == layout::ControlLook::Menu) paint_menu(id, ax, ay);
    if (b.look == layout::ControlLook::Field) paint_picker_button(id, ax, ay);
    if (options_.colors && options_.colors->open_for() == b.node && b.look == layout::ControlLook::Color) popup_of_ = id, popup_x_ = ax, popup_y_ = ay, popup_in_window_ = in_window_;
    if (b.kind == BoxKind::Replaced) paint_replaced(id, ax, ay);
  }

  // The radii of the padding edge: the outer radii less the border widths.
  graphics::CornerRadii padding_radii(const Box& b) const {
    graphics::CornerRadii r = radii_of(b);
    const float bl = static_cast<float>(b.border.left.to_px100()) / 100.0f, br = static_cast<float>(b.border.right.to_px100()) / 100.0f;
    const float bt = static_cast<float>(b.border.top.to_px100()) / 100.0f, bb = static_cast<float>(b.border.bottom.to_px100()) / 100.0f;
    auto less = [](float v, float d) { return v > d ? v - d : 0.0f; };
    r.tl_x = less(r.tl_x, bl); r.tl_y = less(r.tl_y, bt);
    r.tr_x = less(r.tr_x, br); r.tr_y = less(r.tr_y, bt);
    r.br_x = less(r.br_x, br); r.br_y = less(r.br_y, bb);
    r.bl_x = less(r.bl_x, bl); r.bl_y = less(r.bl_y, bb);
    return r;
  }

  static int32_t px100_to_int(int32_t v) { return (v + (v >= 0 ? 50 : -50)) / 100; }

  // box-shadow: the outer shadows go under the background, the inset ones over it. The first shadow of the list is on top.
  void paint_shadows(const Box& b, LayoutUnit ax, LayoutUnit ay, const IRect& rect, const graphics::CornerRadii& radii, bool inset) {
    List<browser::Shadow> shadows(allocator());
    if (!options_.sheet->shadows(b.style.box_shadow, b.style, &shadows)) return;
    for (uint64_t i = shadows.count(); i > 0; --i) {
      const browser::Shadow& sh = shadows[i - 1];
      if (sh.inset != inset) continue;
      ShadowData d;
      d.color = sh.current_color ? ink_of(b.style) : sh.color;
      if ((d.color >> 24) == 0) continue;
      d.inset = inset;
      d.dx = px100_to_int(sh.x_px100);
      d.dy = px100_to_int(sh.y_px100);
      d.spread = px100_to_int(sh.spread_px100);
      d.blur = sh.blur_px100 > 0 ? static_cast<float>(sh.blur_px100) / 100.0f : 0.0f;
      Op op;
      op.kind = OpKind::Shadow;
      const int32_t reach = blur_reach(d.blur / 2.0f) + 1;
      if (inset) {
        d.box = snap(ax + b.border.left, ay + b.border.top, b.width - b.border.horizontal(), b.height - b.border.vertical());
        d.radii = padding_radii(b);
        op.rect = d.box;
      } else {
        d.box = rect;
        d.radii = radii;
        const int32_t grow = (d.spread > 0 ? d.spread : 0) + reach;
        op.rect = IRect{rect.x + d.dx - grow, rect.y + d.dy - grow, rect.width + 2 * grow, rect.height + 2 * grow};
      }
      if (op.rect.empty()) continue;
      failed_ |= !out_.add_shadow(d, &op.data);
      add(op);
    }
  }

  void paint_border(const Box& b, const IRect& rect, const graphics::CornerRadii& radii) {
    const Style& s = b.style;
    Op op;
    op.kind = OpKind::Border;
    op.rect = rect;
    op.radii = radii;
    bool any = false;
    for (int i = 0; i < 4; ++i) {
      const bool shown = s.border_style[i] != browser::BorderStyle::None && s.border_style[i] != browser::BorderStyle::Hidden && s.border_px100[i] > 0;
      if (!shown) continue;
      int32_t w = (s.border_px100[i] + 50) / 100;
      if (w < 1) w = 1;
      op.border_widths[i] = static_cast<uint16_t>(w > 65535 ? 65535 : w);
      op.border_styles[i] = static_cast<LineStyle>(s.border_style[i]);
      op.border_colors[i] = s.border_color[i] == browser::kTransparentBorder ? 0u : (s.border_color[i] ? s.border_color[i] : ink_of(s));
      any = any || (op.border_colors[i] >> 24) != 0;
    }
    if (any) add(op);
  }

  void paint_outline(BoxId id, LayoutUnit ax, LayoutUnit ay) {
    const Box& b = tree_.box(id);
    if (b.kind == BoxKind::Root) return;
    outline_around(b, snap(ax, ay, b.width, b.height));
  }

  void outline_around(const Box& b, const IRect& base) {
    const Style& s = b.style;
    if (s.outline_style == browser::BorderStyle::None || s.outline_style == browser::BorderStyle::Hidden) return;
    if (s.visibility != browser::Visibility::Visible) return;
    int32_t w = (s.outline_width_px100 + 50) / 100;
    if (w < 1) w = 1;
    const int32_t offset = (s.outline_offset_px100 + (s.outline_offset_px100 >= 0 ? 50 : -50)) / 100;
    Op op;
    op.kind = OpKind::Border;
    op.rect.x = base.x - offset - w;
    op.rect.y = base.y - offset - w;
    op.rect.width = base.width + 2 * (offset + w);
    op.rect.height = base.height + 2 * (offset + w);
    const uint32_t color = s.outline_color == browser::kTransparentBorder ? 0u : (s.outline_color ? s.outline_color : (s.outline_auto ? 0xFF005FCCu : ink_of(s)));
    if ((color >> 24) == 0) return;
    for (int i = 0; i < 4; ++i) {
      op.border_widths[i] = static_cast<uint16_t>(w);
      op.border_styles[i] = s.outline_auto ? LineStyle::Solid : static_cast<LineStyle>(s.outline_style);
      op.border_colors[i] = color;
    }
    op.radii = radii_of(b);
    add(op);
  }

  // --- gradients
  static float dim_px(const browser::Dimension& d, float base) {
    if (d.kind == browser::Dimension::Px) return static_cast<float>(d.x100) / 100.0f;
    if (d.kind == browser::Dimension::Percent) return base * static_cast<float>(d.x100) / 10000.0f;
    return 0.0f;
  }

  bool build_gradient(const browser::Gradient& g, const Style& style, const IRect& area, GradientData* out) {
    const float w = static_cast<float>(area.width), h = static_cast<float>(area.height);
    out->stop_count = 0;
    out->repeating = g.repeating;
    // the positions of the stops along the line, in pixels once the line is known: work out `length` first
    float length = 1.0f;
    if (g.kind == browser::Gradient::Linear) {
      float dx, dy;
      if (g.to_sides) {
        const bool top = g.to_sides & 1, right = g.to_sides & 2, bottom = g.to_sides & 4, left = g.to_sides & 8;
        if ((top || bottom) && (left || right)) {   // a corner: the 50% line passes through the other two corners
          const float norm = fmath::sqrt(static_cast<double>(w * w + h * h));
          const float n = norm > 0 ? norm : 1.0f;
          dx = (right ? h : -h) / n;
          dy = (bottom ? w : -w) / n;
        } else {
          dx = right ? 1.0f : left ? -1.0f : 0.0f;
          dy = bottom ? 1.0f : top ? -1.0f : 0.0f;
        }
      } else {
        const double a = static_cast<double>(g.angle_x100) / 100.0 * 3.14159265358979323846 / 180.0;
        dx = static_cast<float>(fmath::sin(a));
        dy = static_cast<float>(-fmath::cos(a));
      }
      length = (dx < 0 ? -dx : dx) * w + (dy < 0 ? -dy : dy) * h;
      if (length < 1.0f) length = 1.0f;
      const float cx = static_cast<float>(area.x) + w / 2, cy = static_cast<float>(area.y) + h / 2;
      out->kind = GradientData::Linear;
      out->from = {cx - dx * length / 2, cy - dy * length / 2};
      out->to = {cx + dx * length / 2, cy + dy * length / 2};
    } else if (g.kind == browser::Gradient::Radial) {
      const float cx = static_cast<float>(area.x) + static_cast<float>(g.center_x.resolve(static_cast<int32_t>(w * 100))) / 100.0f;
      const float cy = static_cast<float>(area.y) + static_cast<float>(g.center_y.resolve(static_cast<int32_t>(h * 100))) / 100.0f;
      const float rel_x = cx - static_cast<float>(area.x), rel_y = cy - static_cast<float>(area.y);
      const float near_x = rel_x < w - rel_x ? rel_x : w - rel_x, near_y = rel_y < h - rel_y ? rel_y : h - rel_y;
      const float far_x = rel_x > w - rel_x ? rel_x : w - rel_x, far_y = rel_y > h - rel_y ? rel_y : h - rel_y;
      float rx, ry;
      const float k = 1.41421356f;
      switch (g.extent) {
        case browser::Gradient::ClosestSide: rx = near_x; ry = near_y; break;
        case browser::Gradient::FarthestSide: rx = far_x; ry = far_y; break;
        case browser::Gradient::ClosestCorner: rx = near_x * k; ry = near_y * k; break;
        case browser::Gradient::Explicit: rx = dim_px(g.radius_x, w); ry = g.circle ? rx : dim_px(g.radius_y, h); break;
        default: rx = far_x * k; ry = far_y * k; break;   // farthest-corner
      }
      if (g.circle && g.extent != browser::Gradient::Explicit) {
        const float r = g.extent == browser::Gradient::ClosestSide ? (near_x < near_y ? near_x : near_y)
                        : g.extent == browser::Gradient::FarthestSide ? (far_x > far_y ? far_x : far_y)
                        : g.extent == browser::Gradient::ClosestCorner ? fmath::sqrt(static_cast<double>(near_x * near_x + near_y * near_y))
                                                                       : fmath::sqrt(static_cast<double>(far_x * far_x + far_y * far_y));
        rx = ry = static_cast<float>(r);
      }
      if (rx < 0.5f) rx = 0.5f;
      if (ry < 0.5f) ry = 0.5f;
      out->kind = GradientData::Radial;
      out->center = {cx, cy};
      out->radii = {rx, ry};
      length = rx;   // (stop positions in pixels are along the horizontal radius)
    } else {
      // conic: the stops are in turns, the sweep starts at the angle (clockwise from the top) around the centre
      out->kind = GradientData::Conic;
      out->center = {static_cast<float>(area.x) + static_cast<float>(g.center_x.resolve(static_cast<int32_t>(w * 100))) / 100.0f,
                     static_cast<float>(area.y) + static_cast<float>(g.center_y.resolve(static_cast<int32_t>(h * 100))) / 100.0f};
      // (the style's default angle is 180 for every gradient kind: a conic gradient without `from` starts at the top)
      const int32_t angle_x100 = g.angle_x100 == 18000 ? 0 : g.angle_x100;
      out->start_angle = static_cast<float>(static_cast<double>(angle_x100) / 100.0 * 3.14159265358979323846 / 180.0);
      length = 1.0f;
    }
    // the stops: positions in pixels (or percent of the length), the missing ones spread evenly, never going back
    float pos[browser::kMaxGradientStops];
    float hint_pos[browser::kMaxGradientStops];   // the colour hint after a stop, in the same unit as pos (NaN-free: has_hint says whether)
    bool given[browser::kMaxGradientStops], has_hint[browser::kMaxGradientStops];
    uint32_t n = 0;
    for (uint32_t i = 0; i < g.stop_count && n < browser::kMaxGradientStops && n < graphics::kMaxGradientStops; ++i) {
      if (g.stops[i].hint) {
        if (n > 0 && !g.stops[i].position.is_auto()) {
          has_hint[n - 1] = true;
          hint_pos[n - 1] = dim_px(g.stops[i].position, length);
        }
        continue;
      }
      has_hint[n] = false;
      hint_pos[n] = 0.0f;
      given[n] = !g.stops[i].position.is_auto();
      pos[n] = given[n] ? dim_px(g.stops[i].position, length) : 0.0f;
      out->stops[n].color = g.stops[i].current_color ? ink_of(style) : g.stops[i].color;
      ++n;
    }
    if (n == 0) return false;
    if (!given[0]) { pos[0] = 0.0f; given[0] = true; }
    if (!given[n - 1]) { pos[n - 1] = length; given[n - 1] = true; }
    for (uint32_t i = 1; i < n; ++i) {
      if (given[i] && pos[i] < pos[i - 1]) pos[i] = pos[i - 1];
    }
    for (uint32_t i = 1; i + 1 < n; ++i) {
      if (given[i]) continue;
      uint32_t j = i;
      while (j < n && !given[j]) ++j;
      const float a = pos[i - 1], c = pos[j];
      for (uint32_t k = i; k < j; ++k) pos[k] = a + (c - a) * static_cast<float>(k - i + 1) / static_cast<float>(j - i + 1);
      i = j - 1;
    }
    for (uint32_t i = 0; i < n; ++i) out->stops[i].offset = length > 0 ? pos[i] / length : 0.0f;
    for (uint32_t i = 0; i < graphics::kMaxGradientStops; ++i) out->hints[i] = -1.0f;
    for (uint32_t i = 0; i + 1 < n; ++i) {
      if (!has_hint[i] || pos[i + 1] <= pos[i]) continue;
      float u = (hint_pos[i] - pos[i]) / (pos[i + 1] - pos[i]);
      out->hints[i] = u < 0.0f ? 0.0f : u > 1.0f ? 1.0f : u;   // (0 and 1 are a hard transition: the painter treats them as none)
    }
    out->stop_count = n;
    return true;
  }

  void paint_background_layers(const Box& b, LayoutUnit ax, LayoutUnit ay, const IRect& border_rect, const graphics::CornerRadii& radii) {
    List<browser::BackgroundLayer> layers(allocator());
    if (!options_.sheet->background_layers(b.style, &layers)) return;
    // the first layer is on top, so paint from the last
    for (uint64_t li = layers.count(); li > 0; --li) {
      const browser::BackgroundLayer& layer = layers[li - 1];
      if (layer.image != browser::BackgroundLayer::GradientImage && layer.image != browser::BackgroundLayer::Url) continue;   // (image-set() and the like are not drawn)
      // the positioning area (padding box by default) and the clip (border box by default)
      IRect origin = border_rect;
      auto inset_by = [&](browser::BackgroundBox box) {
        IRect r = border_rect;
        if (box == browser::BackgroundBox::PaddingBox || box == browser::BackgroundBox::ContentBox) {
          r = snap(ax + b.border.left, ay + b.border.top, b.width - b.border.horizontal(), b.height - b.border.vertical());
          if (box == browser::BackgroundBox::ContentBox) r = snap(ax + b.content_left(), ay + b.content_top(), b.content_width(), b.content_height());
        }
        return r;
      };
      origin = inset_by(layer.origin);
      const IRect clip = inset_by(layer.clip == browser::BackgroundBox::Text ? browser::BackgroundBox::BorderBox : layer.clip);
      if (clip.empty() || origin.empty()) continue;
      const bool same_as_border = clip.x == border_rect.x && clip.y == border_rect.y && clip.width == border_rect.width && clip.height == border_rect.height;
      if (layer.image == browser::BackgroundLayer::Url) {   // a picture: the painter asks the object painter for its size and draws the tiles
        if (layer.url.empty()) continue;
        ImageLayerData d;
        d.origin = origin;
        d.clip = clip;
        d.size_mode = static_cast<ImageLayerData::SizeMode>(layer.size_mode);
        if (layer.size_mode == browser::BackgroundLayer::Explicit) {
          d.size_w = layer.size_w.is_auto() ? -1.0f : dim_px(layer.size_w, static_cast<float>(origin.width));
          d.size_h = layer.size_h.is_auto() ? -1.0f : dim_px(layer.size_h, static_cast<float>(origin.height));
        }
        d.pos_x_percent_x100 = layer.position_x.percent_x100;
        d.pos_x_px100 = layer.position_x.px100;
        d.pos_y_percent_x100 = layer.position_y.percent_x100;
        d.pos_y_px100 = layer.position_y.px100;
        d.repeat_x = static_cast<uint8_t>(layer.repeat_x);
        d.repeat_y = static_cast<uint8_t>(layer.repeat_y);
        Op op;
        op.kind = OpKind::Image;
        op.rect = clip;
        op.radii = same_as_border ? radii : graphics::CornerRadii();
        failed_ |= !out_.add_image(d, &op.data);
        failed_ |= !out_.add_text(layer.url, &op.text_offset);
        op.text_length = static_cast<uint32_t>(layer.url.size());
        add(op);
        continue;
      }
      // the size of one tile
      int32_t tw = origin.width, th = origin.height;
      if (layer.size_mode == browser::BackgroundLayer::Explicit) {
        if (!layer.size_w.is_auto()) tw = static_cast<int32_t>(dim_px(layer.size_w, static_cast<float>(origin.width)) + 0.5f);
        if (!layer.size_h.is_auto()) th = static_cast<int32_t>(dim_px(layer.size_h, static_cast<float>(origin.height)) + 0.5f);
      }
      if (tw <= 0 || th <= 0) continue;
      const TileAxis ax_tiles = lay_out_tiles(origin.x, origin.width, clip.x, clip.right(), tw, layer.position_x.percent_x100, layer.position_x.px100, static_cast<uint8_t>(layer.repeat_x));
      const TileAxis ay_tiles = lay_out_tiles(origin.y, origin.height, clip.y, clip.bottom(), th, layer.position_y.percent_x100, layer.position_y.px100, static_cast<uint8_t>(layer.repeat_y));
      uint32_t tiles = 0;
      for (int32_t j = 0; j < ay_tiles.count && tiles < 400; ++j) {
        for (int32_t i = 0; i < ax_tiles.count && tiles < 400; ++i) {
          IRect tile;
          tile.x = ax_tiles.first + i * ax_tiles.pitch;
          tile.y = ay_tiles.first + j * ay_tiles.pitch;
          tile.width = ax_tiles.size;
          tile.height = ay_tiles.size;
          const IRect visible = tile.intersection(clip);
          if (visible.empty()) continue;
          GradientData data;
          if (build_gradient(layer.gradient, b.style, tile, &data)) {
            uint32_t index = 0;
            failed_ |= !out_.add_gradient(data, &index);
            Op op;
            op.kind = OpKind::Gradient;
            op.rect = visible;
            op.gradient = index;
            op.radii = (visible.x == border_rect.x && visible.y == border_rect.y && visible.width == border_rect.width && visible.height == border_rect.height) ? radii : graphics::CornerRadii();
            add(op);
          }
          ++tiles;
        }
      }
    }
  }

  // --- text
  bool in_link(const Box& text) const {
    if (!options_.doc || !text.node) return false;
    const dom::Node* n = options_.doc->by_serial(text.node);
    for (n = n ? n->parent : nullptr; n; n = n->parent)
      if (n->is_tag("a") && dom::has_attribute(n, "href")) return true;
    return false;
  }

  uint32_t text_color(const Box& text) const {
    if (text.style.color || text.style.color_argb_set) return ink_of(text.style);
    return in_link(text) ? kLinkInk : kDefaultInk;
  }

  void emit_text(const Box& text_box, StringView text, LayoutUnit x, LayoutUnit y, LayoutUnit width, LayoutUnit height, uint32_t node, uint32_t color, TextJoint joint, font::TextOrder order,
                 bool join_before = false, bool join_after = false) {
    const Style& s = text_box.style;
    if (s.visibility != browser::Visibility::Visible || text.empty()) return;
    const layout::TextMetrics m = measurer_.metrics(s);
    const uint8_t decorations = static_cast<uint8_t>((s.underline ? kDecorationUnderline : 0) | (s.strike ? kDecorationStrike : 0));
    bool blank = true;
    for (uint64_t i = 0; i < text.size() && blank; ++i) blank = text[i] == ' ';
    if (blank && !decorations) return;
    Op op;
    op.kind = OpKind::Text;
    op.rect = snap(x, y, width, height);
    op.color = color;
    op.node = node;
    op.joint = joint;
    op.order = order;
    op.join_before = join_before;
    op.join_after = join_after;
    failed_ |= !out_.add_font(measurer_.query_for(s), &op.font);
    op.text_x64 = x.raw();
    op.baseline = (y + m.ascent).round();
    const font::ShapeOptions so = measurer_.shape_options(s);
    op.letter_spacing64 = so.letter_spacing;
    op.word_spacing64 = so.word_spacing;
    op.decorations = decorations;
    int32_t thickness = (s.font_px + 7) / 14;
    if (thickness < 1) thickness = 1;
    op.decoration_thickness = thickness;
    op.decoration_offset = (s.font_px + 7) / 8 + 1;
    op.strike_offset = (s.font_px * 3 + 5) / 10;
    failed_ |= !out_.add_text(text, &op.text_offset);
    op.text_length = static_cast<uint32_t>(text.size());
    if (!s.text_shadow.empty() && options_.sheet) emit_text_shadows(s, op);
    add(op);
  }

  // text-shadow: the run again, shifted, in the shadow's colour and blurred; the first shadow of the list is on top so the last one goes first.
  void emit_text_shadows(const Style& s, const Op& text_op) {
    List<browser::Shadow> shadows(allocator());
    if (!options_.sheet->shadows(s.text_shadow, s, &shadows)) return;
    for (uint64_t i = shadows.count(); i > 0; --i) {
      const browser::Shadow& sh = shadows[i - 1];
      Op op = text_op;
      op.color = sh.current_color ? text_op.color : sh.color;
      if ((op.color >> 24) == 0) continue;
      op.node = 0;   // (a shadow is not something the pointer finds)
      const int32_t dx = px100_to_int(sh.x_px100), dy = px100_to_int(sh.y_px100);
      op.blur = sh.blur_px100 > 0 ? static_cast<float>(sh.blur_px100) / 100.0f : 0.0f;
      op.text_x64 += dx * 64;
      op.baseline += dy;
      op.decoration_color = 0;
      const int32_t reach = op.blur > 0.0f ? blur_reach(op.blur / 2.0f) + 2 : 0;   // (the painter takes this growth off again to place the decorations)
      op.rect.x += dx - reach;
      op.rect.y += dy - reach;
      op.rect.width += 2 * reach;
      op.rect.height += 2 * reach;
      add(op);
    }
  }

  void paint_lines(BoxId id, LayoutUnit ax, LayoutUnit ay) {
    const Box& c = tree_.box(id);
    // the backgrounds and borders of inline boxes first, then what is on them
    for (uint64_t k = 0; k < c.fragments.count(); ++k) {
      const Fragment& f = c.fragments[k];
      const Box& fb = tree_.box(f.box);
      if (fb.kind != BoxKind::Inline || fb.style.visibility != browser::Visibility::Visible) continue;
      paint_inline_fragment(fb, f, ax, ay);
    }
    TextJoint joint = TextJoint::Break;
    const Fragment* before = nullptr;      // the text in front of it
    for (uint64_t k = 0, line = 0; k < c.fragments.count(); ++k) {
      const Fragment& f = c.fragments[k];
      const Box& fb = tree_.box(f.box);
      for (; line + 1 < c.lines.count() && k >= c.lines[line + 1].first_fragment; ++line) {
        // (a word that was too long for the line goes on in the next one without a space)
        const bool cut = before && before->box == f.box && before->text_offset + before->text_length == f.text_offset;
        if (c.lines[line].broken) joint = TextJoint::Break;
        else if (joint == TextJoint::Same && !cut) joint = TextJoint::Space;
      }
      if (fb.kind == BoxKind::Text) {
        const StringView words = fb.text.view().substr(f.text_offset, f.text_length);
        emit_text(fb, words, ax + f.x, ay + f.y, f.width, f.height, fb.node, text_color(fb), joint, f.right_to_left ? font::TextOrder::RightToLeft : font::TextOrder::LeftToRight, f.join_before,
                  f.join_after);
        if (!words.trimmed().empty()) joint = TextJoint::Same;
        else if (joint == TextJoint::Same) joint = TextJoint::Space;
        before = &f;
      } else if (fb.kind != BoxKind::Inline) {
        joint = joint == TextJoint::Same ? TextJoint::Space : joint;
        if (is_context(fb)) continue;   // (painted by the context it is in, like every positioned box)
        paint_context(f.box, ax + f.x, ay + f.y);   // an atomic inline (its box already has its place in x, y: the fragment says the same)
      }
    }
    for (const Fragment& f : c.fragments.view())   // (the outlines of inline boxes lie over all of it, each piece on its own)
      if (tree_.box(f.box).kind == BoxKind::Inline) outline_around(tree_.box(f.box), snap(ax + f.x, ay + f.y, f.width, f.height));
  }

  void paint_inline_fragment(const Box& fb, const Fragment& f, LayoutUnit ax, LayoutUnit ay) {
    const Style& s = fb.style;
    const IRect rect = snap(ax + f.x, ay + f.y, f.width, f.height);
    if (rect.empty()) return;
    add_hit(fb, rect);
    if (s.own_background && (s.background_argb >> 24) != 0) {
      Op op;
      op.kind = OpKind::FillRect;
      op.rect = rect;
      op.color = s.background_argb;
      if (f.starts_box && f.ends_box) op.radii = radii_of(fb);
      add(op);
    }
    Op op;
    op.kind = OpKind::Border;
    op.rect = rect;
    bool any = false;
    for (int i = 0; i < 4; ++i) {
      if (i == 1 && !f.ends_box) continue;     // (no right edge where the box goes on in the next line)
      if (i == 3 && !f.starts_box) continue;   // (and no left edge where it came from the last)
      const bool shown = s.border_style[i] != browser::BorderStyle::None && s.border_style[i] != browser::BorderStyle::Hidden && s.border_px100[i] > 0;
      if (!shown) continue;
      int32_t w = (s.border_px100[i] + 50) / 100;
      if (w < 1) w = 1;
      op.border_widths[i] = static_cast<uint16_t>(w);
      op.border_styles[i] = static_cast<LineStyle>(s.border_style[i]);
      op.border_colors[i] = s.border_color[i] == browser::kTransparentBorder ? 0u : (s.border_color[i] ? s.border_color[i] : ink_of(s));
      any = any || (op.border_colors[i] >> 24) != 0;
    }
    if (any) add(op);
  }

  void paint_marker(BoxId container, BoxId marker, LayoutUnit ax, LayoutUnit ay) {
    const Box& li = tree_.box(container);
    const Box& m = tree_.box(marker);
    LayoutUnit baseline_y;
    const layout::TextMetrics tm = measurer_.metrics(m.style);
    if (li.inline_content && li.lines.count() > 0) baseline_y = ay + li.lines[0].y + li.lines[0].baseline - tm.ascent;
    else baseline_y = ay + m.y;
    if (options_.sheet && !m.style.list_style_image.empty()) {   // list-style-image: url(): the picture stands in the marker's box, at the edge beside the item, centred on the line
      const StringView url = url_in(options_.sheet->text(m.style.list_style_image));
      if (!url.empty()) {
        ImageLayerData d;
        d.origin = d.clip = snap(ax + m.x, baseline_y, m.width, tm.height());
        d.pos_x_percent_x100 = m.style.direction == browser::Direction::Rtl ? 0 : 10000;
        d.pos_y_percent_x100 = 5000;
        d.repeat_x = d.repeat_y = kNoRepeat;
        Op op;
        op.kind = OpKind::Image;
        op.rect = d.clip;
        failed_ |= !out_.add_image(d, &op.data);
        failed_ |= !out_.add_text(url, &op.text_offset);
        op.text_length = static_cast<uint32_t>(url.size());
        add(op);
        return;
      }
    }
    emit_text(m, m.text.view(), ax + m.x, baseline_y, m.width, tm.height(), 0, ink_of(m.style), TextJoint::Break, layout::FontMeasurer::line_order(m.style));
  }

  // The address in `url(...)` (unquoted); empty if the text is not a url() (a gradient marker is not drawn).
  static StringView url_in(StringView value) {
    const uint64_t at = value.find("url(");
    if (at == StringView::npos) return StringView();
    StringView inner = value.substr(at + 4);
    const uint64_t close = inner.find(')');
    if (close == StringView::npos) return StringView();
    inner = inner.first(close).trimmed();
    if (inner.size() >= 2 && (inner[0] == '"' || inner[0] == '\'') && inner[inner.size() - 1] == inner[0]) inner = inner.substr(1, inner.size() - 2);
    return inner;
  }

  // --- pictures, controls and frames
  void paint_replaced(BoxId id, LayoutUnit ax, LayoutUnit ay) {
    const Box& b = tree_.box(id);
    const IRect content = snap(ax + b.content_left(), ay + b.content_top(), b.content_width(), b.content_height());
    if (content.empty()) return;
    if (b.object_kind != 0) {
      Op op;
      op.kind = OpKind::Object;
      op.node = b.node;
      op.object_kind = b.object_kind;
      op.rect = content;
      // object-fit: where the picture goes inside the box
      const browser::ObjectFit fit = b.style.object_fit;
      if (fit != browser::ObjectFit::Fill && b.has_natural_width && b.has_natural_height && b.natural_width > LayoutUnit() && b.natural_height > LayoutUnit()) {
        const float nw = static_cast<float>(b.natural_width.to_px100()) / 100.0f, nh = static_cast<float>(b.natural_height.to_px100()) / 100.0f;
        const float cw = static_cast<float>(content.width), ch = static_cast<float>(content.height);
        float scale = 1.0f;
        const float sx = cw / nw, sy = ch / nh;
        if (fit == browser::ObjectFit::Contain) scale = sx < sy ? sx : sy;
        else if (fit == browser::ObjectFit::Cover) scale = sx > sy ? sx : sy;
        else if (fit == browser::ObjectFit::ScaleDown) scale = (sx < sy ? sx : sy) < 1.0f ? (sx < sy ? sx : sy) : 1.0f;
        const int32_t pw = static_cast<int32_t>(nw * scale + 0.5f), ph = static_cast<int32_t>(nh * scale + 0.5f);
        const int32_t px = content.x + b.style.object_position_x.resolve((content.width - pw) * 100) / 100;
        const int32_t py = content.y + b.style.object_position_y.resolve((content.height - ph) * 100) / 100;
        op.rect.x = px;
        op.rect.y = py;
        op.rect.width = pw;
        op.rect.height = ph;
        Op clip;
        clip.kind = OpKind::PushClip;
        clip.rect = content;
        add(clip);
        add(op);
        pop_clip();
        return;
      }
      add(op);
      return;
    }
    if (options_.doc) paint_control(b, content);
  }

  // --- form controls
  static constexpr uint32_t kControlLine = 0xFF767676u, kAccent = 0xFF0075FFu, kTrack = 0xFFEFEFEFu, kTrackLine = 0xFFB2B2B2u;
  // The same colour for a control that is disabled: most of it gone.
  static uint32_t faded(uint32_t color, bool disabled) { return disabled ? (color & 0x00FFFFFFu) | 0x4C000000u : color; }
  const dom::Node* control_of(const Box& b) const { return options_.doc && b.node ? options_.doc->by_serial(b.node) : nullptr; }

  void fill(const IRect& rect, uint32_t color, float radius = 0) {
    if (rect.empty()) return;
    Op op;
    op.kind = OpKind::FillRect;
    op.rect = rect;
    op.color = color;
    op.radii = graphics::CornerRadii::uniform(radius);
    add(op);
  }
  void frame(const IRect& rect, uint32_t color, float radius, uint16_t width = 1) {
    if (rect.empty()) return;
    Op op;
    op.kind = OpKind::Border;
    op.rect = rect;
    op.radii = graphics::CornerRadii::uniform(radius);
    for (int i = 0; i < 4; ++i) {
      op.border_widths[i] = width;
      op.border_styles[i] = LineStyle::Solid;
      op.border_colors[i] = color;
    }
    add(op);
  }
  // A line from one point to the other, `width` thick (tick marks and arrows).
  void stroke(int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t width, uint32_t color) {
    const int32_t dx = x1 - x0, dy = y1 - y0, across = dx < 0 ? -dx : dx, down = dy < 0 ? -dy : dy, steps = across > down ? across : down;
    for (int32_t i = 0; i <= steps; ++i) fill({steps ? x0 + dx * i / steps : x0, steps ? y0 + dy * i / steps : y0, 1, width}, color);
  }

  // Is the box one that draws its own frame, in place of the background and border of its style?
  static bool has_native_frame(const Box& b) {
    using layout::ControlLook;
    return b.native && (b.look == ControlLook::Button || b.look == ControlLook::Field || b.look == ControlLook::Area || b.look == ControlLook::Menu || b.look == ControlLook::Options ||
                        b.look == ControlLook::Color);
  }
  void paint_control_frame(const Box& b, const IRect& rect) {
    const dom::Node* n = control_of(b);
    const bool disabled = n && dom::is_disabled(n), button = b.look == layout::ControlLook::Button || b.look == layout::ControlLook::Color;
    const float radius = button ? 3.0f : 2.0f;
    fill(rect, b.style.background_argb ? b.style.background_argb : 0xFFFFFFFFu, radius);
    frame(rect, faded(kControlLine, disabled), radius);
  }

  // The page of an <iframe>, as its own list has it: moved to the box and cut to it. Where the page has no background, what is behind the frame shows.
  void paint_frame(const Box& b, uint32_t iframe, const IRect& content) {
    FramePicture page;
    if (!options_.frames || content.empty() || !options_.frames->frame_picture(iframe, &page) || !page.list) return;
    Op clip;
    clip.kind = OpKind::PushClip;
    clip.rect = content;
    clip.radii = inner_radii(b, b.border.top + b.padding.top, b.border.right + b.padding.right, b.border.bottom + b.padding.bottom, b.border.left + b.padding.left);
    add(clip);
    if (page.list->background()) fill(content, page.list->background());
    Op under;
    under.kind = OpKind::Hit;
    under.rect = content;
    under.node = options_.frames->frame_node(iframe, page.root);
    add(under);
    Op move;
    move.kind = OpKind::PushTransform;
    move.node = iframe;
    move.rect = {page.scroll.x, page.scroll.y, content.width, content.height};
    failed_ |= !out_.add_transform(Affine::translation(content.x - page.scroll.x, content.y - page.scroll.y), &move.data);
    add(move);
    failed_ |= !out_.append(*page.list, page.scroll, [&](uint32_t node) { return options_.frames->frame_node(iframe, node); });
    Op back;
    back.kind = OpKind::PopTransform;
    add(back);
    paint_scroll_bars(frame_scroll_area(iframe, content, page));
    pop_clip();
  }

  // The controls that are drawn as a whole (and frames).
  void paint_control(const Box& b, const IRect& content) {
    using layout::ControlLook;
    const dom::Node* n = control_of(b);
    if (!n) return;
    if (n->is_tag("iframe")) return paint_frame(b, n->serial, content);
    const bool disabled = dom::is_disabled(n);
    const uint32_t accent = faded(b.style.accent_color_argb ? b.style.accent_color_argb : kAccent, disabled);
    const uint32_t line = faded(kControlLine, disabled);
    const bool rtl = b.style.direction == browser::Direction::Rtl;
    switch (b.look) {
      case ControlLook::Check: {
        if (!b.native) return;
        const bool mixed = n->form_state & dom::kFormIndeterminate, on = mixed || dom::is_checked(n);
        const float radius = static_cast<float>(content.width) * 2.5f / 13.0f;
        fill(content, on ? accent : 0xFFFFFFFFu, radius);
        if (!on) return frame(content, line, radius);
        const int32_t w = content.width, h = content.height, thick = h / 6 > 2 ? h / 6 : 2;
        if (mixed) return fill({content.x + w / 5, content.y + (h - thick) / 2, w - 2 * (w / 5), thick}, 0xFFFFFFFFu);
        const int32_t bend_x = content.x + w * 5 / 13, bend_y = content.y + h * 8 / 13;
        stroke(content.x + w * 3 / 13, content.y + h * 6 / 13, bend_x, bend_y, thick, 0xFFFFFFFFu);
        return stroke(bend_x, bend_y, content.x + w * 9 / 13, content.y + h * 3 / 13 + h / 13, thick, 0xFFFFFFFFu);
      }
      case ControlLook::Radio: {
        if (!b.native) return;
        const bool on = dom::is_checked(n);
        const float radius = static_cast<float>(content.width) / 2.0f;
        fill(content, 0xFFFFFFFFu, radius);
        frame(content, on ? accent : line, radius);
        const int32_t inset = content.width * 3 / 13;
        if (on) fill({content.x + inset, content.y + inset, content.width - 2 * inset, content.height - 2 * inset}, accent, radius - static_cast<float>(inset));
        return;
      }
      case ControlLook::Range: {
        if (!b.native) return;
        double lo = 0, hi = 100, value = 0;
        String text(allocator());
        dom::get_value(n, &text);
        StringView v;
        if (dom::get_attribute(n, "min", &v)) (void)dom::parse_number(v.trimmed(), &lo);
        if (dom::get_attribute(n, "max", &v)) (void)dom::parse_number(v.trimmed(), &hi);
        (void)dom::parse_number(text.view(), &value);
        const int32_t knob = content.height < 16 ? content.height : 16, way = content.width - knob, middle = content.y + content.height / 2;
        double part = hi > lo ? (value - lo) / (hi - lo) : 0;
        part = part < 0 ? 0 : part > 1 ? 1 : part;
        const int32_t along = way > 0 ? static_cast<int32_t>(static_cast<double>(way) * part + 0.5) : 0, knob_x = content.x + (rtl ? way - along : along);
        const IRect track{content.x, middle - 4, content.width, 8};
        fill(track, kTrack, 4);
        frame(track, faded(kTrackLine, disabled), 4);
        fill({rtl ? knob_x : content.x, track.y, along + knob / 2, 8}, accent, 4);
        return fill({knob_x, middle - knob / 2, knob, knob}, disabled ? 0xFFCCCCCCu : accent, static_cast<float>(knob) / 2.0f);
      }
      case ControlLook::Color: {
        String text(allocator());
        dom::get_value(n, &text);
        uint32_t color = 0;
        (void)browser::parse_css_color(text.view(), &color);
        IRect inner = content;
        if (b.native) inner.x += 2, inner.y += 2, inner.width -= 4, inner.height -= 4;
        fill(inner, color | 0xFF000000u);
        return frame(inner, line, 0);
      }
      case ControlLook::Progress:
      case ControlLook::Meter: {
        if (!b.native) return;
        const auto number = [&](const char* name, double fallback) {
          StringView v;
          double d;
          return dom::get_attribute(n, name, &v) && dom::parse_number(v.trimmed(), &d) ? d : fallback;
        };
        const bool meter = b.look == ControlLook::Meter;
        const double lo = meter ? number("min", 0) : 0, most = number("max", 1), hi = most > lo ? most : lo + 1, value = number("value", 0);
        double part = (value - lo) / (hi - lo);
        part = part < 0 ? 0 : part > 1 ? 1 : part;
        uint32_t color = b.style.accent_color_argb ? b.style.accent_color_argb : kAccent;
        int32_t from = 0;
        if (meter) {   // green in the good part, yellow beside it, red on the far side
          const double low = number("low", lo), high = number("high", hi), best = number("optimum", lo + (hi - lo) / 2);
          const int at = value < low ? 0 : value > high ? 2 : 1, good = best < low ? 0 : best > high ? 2 : 1, away = at > good ? at - good : good - at;
          color = away == 0 ? 0xFF107C10u : away == 1 ? 0xFFFFB900u : 0xFFD83B01u;
        } else if (!dom::has_attribute(n, "value")) {   // (it is not known how far it is)
          part = 0.25;
          from = content.width * 3 / 8;
        }
        const int32_t high_px = content.height > 8 ? content.height / 2 : content.height;
        const float radius = static_cast<float>(high_px) / 2.0f;
        const IRect track{content.x, content.y + (content.height - high_px) / 2, content.width, high_px};
        fill(track, kTrack, radius);
        Op clip;
        clip.kind = OpKind::PushClip;
        clip.rect = track;
        clip.radii = graphics::CornerRadii::uniform(radius);
        add(clip);
        const int32_t length = static_cast<int32_t>(static_cast<double>(content.width) * part + 0.5);
        fill({rtl ? track.right() - length - from : track.x + from, track.y, length, high_px}, color);
        pop_clip();
        return frame(track, kTrackLine, radius);
      }
      default: return;
    }
  }

  // The arrow of a list that opens, and the place of the list itself.
  void paint_menu(BoxId id, LayoutUnit ax, LayoutUnit ay) {
    const Box& b = tree_.box(id);
    if (b.node == options_.open_select) popup_of_ = id, popup_x_ = ax, popup_y_ = ay, popup_in_window_ = in_window_;
    if (options_.sheet && options_.sheet->text(b.style.appearance).equals_ignore_case("none")) return;
    const IRect rect = snap(ax, ay, b.width, b.height);
    const bool rtl = b.style.direction == browser::Direction::Rtl;
    const int32_t size = 4, x = rtl ? rect.x + b.border.left.round() + 5 : rect.right() - b.border.right.round() - 5 - 2 * size, y = rect.y + (rect.height - size) / 2;
    const uint32_t ink = ink_of(b.style);
    stroke(x, y, x + size, y + size, 2, ink);
    stroke(x + size, y + size, x + 2 * size, y, 2, ink);
  }

  // Does the field open a calendar or a clock?
  bool has_picker(const Box& b) const {
    const dom::Node* n = b.look == layout::ControlLook::Field ? control_of(b) : nullptr;
    return n && n->is_tag("input") && dom::is_date_type(dom::input_type(n));
  }
  // The button at the end of such a field: a small calendar, or a clock.
  void paint_picker_button(BoxId id, LayoutUnit ax, LayoutUnit ay) {
    const Box& b = tree_.box(id);
    if (!has_picker(b)) return;
    const dom::Node* n = control_of(b);
    if (options_.picker && options_.picker->open_for() == b.node) popup_of_ = id, popup_x_ = ax, popup_y_ = ay, popup_in_window_ = in_window_;
    const IRect rect = snap(ax, ay, b.width, b.height);
    if (rect.width < 2 * browser::DatePicker::kButton || rect.height < 14) return;
    const bool rtl = b.style.direction == browser::Direction::Rtl;
    const int32_t size = 12, x = rtl ? rect.x + (browser::DatePicker::kButton - size) / 2 : rect.right() - (browser::DatePicker::kButton + size) / 2, y = rect.y + (rect.height - size) / 2;
    const uint32_t ink = faded(ink_of(b.style), dom::is_disabled(n) || dom::is_read_only(n));
    if (dom::input_type(n) == dom::InputType::Time) {
      frame({x, y, size, size}, ink, size / 2.0f);
      fill({x + size / 2, y + 3, 1, 4}, ink);
      fill({x + size / 2, y + 6, 3, 1}, ink);
      return;
    }
    frame({x, y + 1, size, size - 1}, ink, 1);
    fill({x, y + 1, size, 3}, ink);
    fill({x + 2, y - 1, 1, 2}, ink);
    fill({x + size - 3, y - 1, 1, 2}, ink);
    for (int32_t k = 0; k < 6; ++k) fill({x + 2 + k % 3 * 3, y + 6 + k / 3 * 3, 2, 2}, ink);
  }

  // Where the open list or panel has to end at the right: at the window's edge, or the page's where the window is not known.
  int32_t popup_right() const {
    if (options_.window_width <= 0) return tree_.box(tree_.root()).width.ceil();
    return (popup_in_window_ ? 0 : options_.window.x) + options_.window_width;
  }

  // The panels that open from fields: the letters in them, their ground, and words in the middle of a rectangle.
  static Style panel_text(const Box& b) {
    Style text = b.style;
    text.code = text.bold = text.italic = false;
    text.font_weight = 400;
    text.font_px = 13;
    text.font_family = browser::TextRef();
    text.control_font = true;
    text.letter_spacing_px100 = text.word_spacing_px100 = 0;
    return text;
  }
  void open_panel(const IRect& panel, uint32_t node) {
    fill({panel.x + 2, panel.y + 2, panel.width, panel.height}, 0x30000000u, 4);
    Op hit;
    hit.kind = OpKind::Hit;
    hit.node = node;
    hit.rect = panel;
    hit.cursor = static_cast<uint8_t>(browser::Cursor::Default);
    add(hit);
    fill(panel, 0xFFFFFFFFu, 3);
    frame(panel, kControlLine, 3);
  }
  void panel_words(const Style& text, StringView words, const IRect& r, uint32_t node, uint32_t ink) {
    const layout::TextMetrics m = measurer_.metrics(text);
    const LayoutUnit wide = measurer_.width(text, words);
    Box line(allocator());
    line.style = text;
    emit_text(line, words, LayoutUnit::from_px(r.x) + (LayoutUnit::from_px(r.width) - wide) / 2, LayoutUnit::from_px(r.y + (r.height - m.height().ceil()) / 2), wide, m.height(), node, ink, TextJoint::Break,
              font::TextOrder::LeftToRight);
  }

  // The open calendar or clock, over everything else on the page.
  void paint_picker(const Box& b, const dom::Node* field) {
    constexpr uint32_t kChosen = 0xFF1967D2u, kQuiet = 0xFF6B6B6Bu, kOff = 0xFFB4B4B4u, kInk = 0xFF000000u;
    browser::DatePicker& picker = *options_.picker;
    Style text = panel_text(b);
    const layout::TextMetrics m = measurer_.metrics(text);
    const int32_t from = popup_in_window_ ? 0 : options_.window.y;
    picker.place(snap(popup_x_, popup_y_, b.width, b.height), m.height().ceil() + 8, popup_right(), from, options_.window_height > 0 ? from + options_.window_height : INT32_MAX, popup_in_window_);
    List<browser::DatePicker::Item> items(allocator());
    if (!picker.items(&items)) [[unlikely]] {
      failed_ = true;
      return;
    }
    const IRect panel = picker.panel();
    open_panel(panel, field->serial);
    using Role = browser::DatePicker::Role;
    for (const browser::DatePicker::Item& item : items) {
      const IRect& r = item.rect;
      const bool button = item.role == Role::Title || item.role == Role::Clear || item.role == Role::Now || item.role == Role::Done;
      const uint32_t ink = !item.enabled ? kOff : item.chosen ? 0xFFFFFFFFu : item.quiet ? kQuiet : button && item.role != Role::Title ? kChosen : kInk;
      const IRect inner{r.x + 1, r.y + 1, r.width - 2, r.height - 2};
      if (item.chosen) fill(inner, item.enabled ? kChosen : 0xFFE3E3E3u, 3);
      else if (item.today) frame(inner, kQuiet, 3);
      if (item.focused) frame(inner, kInk, 3), frame({inner.x + 1, inner.y + 1, inner.width - 2, inner.height - 2}, item.chosen ? 0xFFFFFFFFu : kInk, 2);
      if (item.role == Role::Previous || item.role == Role::Next) {
        const int32_t cx = r.x + r.width / 2, cy = r.y + r.height / 2, way = item.role == Role::Next ? 1 : -1;
        stroke(cx - 2 * way, cy - 4, cx + 2 * way, cy, 2, ink);
        stroke(cx + 2 * way, cy, cx - 2 * way, cy + 4, 2, ink);
        continue;
      }
      const StringView words(item.text);
      text.bold = item.role == Role::Title;
      text.font_weight = text.bold ? 700 : 400;
      panel_words(text, words, r, field->serial, ink);
    }
    popup_bottom_ = panel.bottom() + 4;
  }

  // The open panel of a colour field.
  void paint_colors(const Box& b, const dom::Node* field) {
    constexpr uint32_t kInk = 0xFF000000u, kWhite = 0xFFFFFFFFu, kBlue = 0xFF1967D2u;
    using Part = browser::ColorPanel::Part;
    browser::ColorPanel& colors = *options_.colors;
    Style text = panel_text(b);
    const layout::TextMetrics m = measurer_.metrics(text);
    const int32_t from = popup_in_window_ ? 0 : options_.window.y;
    colors.place(snap(popup_x_, popup_y_, b.width, b.height), m.height().ceil() + 8, popup_right(), from, options_.window_height > 0 ? from + options_.window_height : INT32_MAX, popup_in_window_);
    const IRect panel = colors.panel();
    open_panel(panel, field->serial);
    const auto marked = [&](const IRect& r) { frame(r, kInk, 2), frame({r.x + 1, r.y + 1, r.width - 2, r.height - 2}, kWhite, 1); };   // (seen on any colour)
    for (uint32_t i = 0; i < colors.swatches(); ++i) {
      const IRect r = colors.swatch(i), inner{r.x + 2, r.y + 2, r.width - 4, r.height - 4};
      fill(inner, 0xFF000000u | colors.swatch_color(i), 2);
      frame(inner, 0x40000000u, 2);
      if (i == colors.marked()) marked(colors.part() == Part::Swatches ? r : inner);
    }
    if (colors.part() == Part::Swatches && colors.marked() == browser::ColorPanel::kNoSwatch) marked(colors.swatch(0));
    for (uint32_t c = 0; c < 3; ++c) {
      const IRect r = colors.bar(c), track{r.x, r.y + r.height / 2 - 4, r.width, 8};
      GradientData ramp;
      ramp.from = {static_cast<float>(track.x), 0};
      ramp.to = {static_cast<float>(track.right()), 0};
      ramp.stop_count = 2;
      ramp.stops[0] = {0, 0xFF000000u | colors.color_at(c, 0)};
      ramp.stops[1] = {1, 0xFF000000u | colors.color_at(c, 255)};
      Op op;
      op.kind = OpKind::Gradient;
      op.rect = track;
      failed_ |= !out_.add_gradient(ramp, &op.gradient);
      add(op);
      frame(track, kControlLine, 0);
      const int32_t x = r.x + colors.level(c) * (r.width - 1) / 255;
      const IRect knob{x - 4, track.y - 4, 9, 16};
      const bool on = colors.part() == static_cast<Part>(static_cast<uint32_t>(Part::Red) + c);
      fill(knob, on ? kBlue : kWhite, 3);
      frame(knob, on ? kInk : kControlLine, 3);
      panel_words(text, "R\0G\0B" + 2 * c, {r.x - 18, r.y, 14, r.height}, field->serial, kInk);
      char number[4] = {};
      const int32_t level = colors.level(c);
      uint32_t n = 0;
      if (level >= 100) number[n++] = static_cast<char>('0' + level / 100);
      if (level >= 10) number[n++] = static_cast<char>('0' + level / 10 % 10);
      number[n] = static_cast<char>('0' + level % 10);
      panel_words(text, number, {r.right() + 4, r.y, 28, r.height}, field->serial, kInk);
    }
    fill(colors.sample(), 0xFF000000u | colors.color(), 3);
    frame(colors.sample(), kControlLine, 3);
    char code[8];
    colors.code_text(code);
    const IRect typed = colors.code(), done = colors.done();
    frame(typed, colors.part() == Part::Code ? kInk : kControlLine, 3);
    if (colors.part() == Part::Code) frame({typed.x + 1, typed.y + 1, typed.width - 2, typed.height - 2}, kInk, 2);
    panel_words(text, code, typed, field->serial, kInk);
    if (colors.part() == Part::Done) frame(done, kInk, 3);
    panel_words(text, "Done", done, field->serial, kBlue);
    popup_bottom_ = panel.bottom() + 4;
  }

  // The list of an open select, over everything else on the page: below it, as wide as it is at least. The page gets longer if it has to.
  void paint_popup() {
    if (popup_of_ == kNoBox) return;
    const Box& b = tree_.box(popup_of_);
    const dom::Node* select = control_of(b);
    if (!select) return;
    if (select->is_tag("input")) return options_.colors && options_.colors->open_for() == b.node ? paint_colors(b, select) : paint_picker(b, select);
    Style text = b.style;
    text.color_argb = 0xFF000000u;
    text.color_argb_set = true;
    const layout::TextMetrics m = measurer_.metrics(text);
    const int32_t row = m.height().ceil() + 4, pad = 4, indent = 16;
    const IRect anchor = snap(popup_x_, popup_y_, b.width, b.height);
    List<dom::Node*> options(allocator());
    dom::select_options(select, &options);
    int32_t width = anchor.width, rows = 0;
    String label(allocator());
    const dom::Node* group = nullptr;
    const auto group_of = [&](const dom::Node* o) { return o->parent && o->parent->is_tag("optgroup") ? o->parent : nullptr; };
    for (const dom::Node* o : options.view()) {
      label.clear();
      dom::option_text(o, &label);
      const dom::Node* in = group_of(o);
      const int32_t wide = measurer_.width(text, label.view()).ceil() + 2 * pad + 2 + (in ? indent : 0);
      width = wide > width ? wide : width;
      rows += in != group && in ? 2 : 1;
      group = in;
    }
    if (rows == 0) rows = 1;
    const int32_t right = popup_right();
    IRect list{anchor.x, anchor.bottom(), width, rows * row + 2};
    if (list.right() > right) list.x = right > width ? right - width : 0;
    fill({list.x + 2, list.y + 2, list.width, list.height}, 0x30000000u, 2);
    Op hit;
    hit.kind = OpKind::Hit;
    hit.node = select->serial;
    hit.rect = list;
    hit.cursor = static_cast<uint8_t>(browser::Cursor::Default);
    add(hit);
    fill(list, 0xFFFFFFFFu);
    frame(list, kControlLine, 0);
    const int32_t chosen = dom::selected_index(select);
    int32_t y = list.y + 1;
    group = nullptr;
    const auto write = [&](StringView words, bool bold, int32_t x, uint32_t color, uint32_t node) {
      text.bold = bold;
      text.font_weight = bold ? 700 : b.style.font_weight;
      const LayoutUnit wide = measurer_.width(text, words);
      Box line(allocator());
      line.style = text;
      emit_text(line, words, LayoutUnit::from_px(x), LayoutUnit::from_px(y + 2), wide, m.height(), node, color, TextJoint::Break, layout::FontMeasurer::line_order(text));
    };
    for (uint64_t i = 0; i < options.count(); ++i) {
      const dom::Node* o = options[i];
      const dom::Node* in = group_of(o);
      if (in && in != group) {
        StringView name;
        if (dom::get_attribute(in, "label", &name)) write(name, true, list.x + 1 + pad, 0xFF000000u, select->serial);
        y += row;
      }
      group = in;
      const bool current = chosen >= 0 && i == static_cast<uint64_t>(chosen);
      const IRect place{list.x + 1, y, list.width - 2, row};
      hit.node = o->serial;
      hit.rect = place;
      add(hit);
      if (current) fill(place, 0xFF1967D2u);
      label.clear();
      dom::option_text(o, &label);
      write(label.view(), false, place.x + pad + (in ? indent : 0), dom::is_disabled(o) ? 0xFF8A8A8Au : current ? 0xFFFFFFFFu : 0xFF000000u, o->serial);
      y += row;
    }
    popup_bottom_ = list.bottom() + 4;
  }

  // The caret of the focused text field: a one pixel bar between two characters (none while text is selected or in the hidden half of its blink).
  void paint_caret(BoxId id, LayoutUnit ax, LayoutUnit ay) {
    const Box& b = tree_.box(id);
    if (b.node != options_.focus || options_.caret_hidden) return;
    const dom::Node* n = control_of(b);
    if (!n || dom::is_disabled(n)) return;
    uint32_t start = 0, end = 0, caret = 0;
    dom::get_selection(n, &start, &end, &caret);
    CaretPlace place;
    if (start != end || !caret_place(tree_, id, n, measurer_, &place)) return;
    fill({(ax + place.x).round(), (ay + place.y).round(), 1, place.height.round()}, ink_of(b.style));
  }

  // What is selected in the focused text field, under its text.
  void paint_selected(BoxId id, LayoutUnit ax, LayoutUnit ay) {
    const Box& b = tree_.box(id);
    const dom::Node* n = b.node == options_.focus ? control_of(b) : nullptr;
    if (!n || dom::is_disabled(n)) return;
    List<SelectedPlace> places(allocator());
    failed_ |= !selected_places(tree_, id, n, measurer_, &places);
    constexpr uint32_t kSelected = 0x663390FFu;   // (over any background, with the text as it is)
    for (const SelectedPlace& p : places) fill(snap(ax + p.x, ay + p.y, p.width, p.height), kSelected);
  }

  // The border of a <fieldset> runs through the middle of its <legend>, and is left out behind it.
  bool paint_fieldset_border(const Box& b, const IRect& rect, const graphics::CornerRadii& radii) {
    if (b.children.count() == 0) return false;
    const Box& legend = tree_.box(b.children[0]);
    if (legend.look != layout::ControlLook::Legend) return false;
    const IRect gap = snap(LayoutUnit::from_px(rect.x) + legend.x, LayoutUnit::from_px(rect.y) + legend.y, legend.width, legend.height);
    const int32_t down = (gap.height - b.border.top.round()) / 2;
    IRect line = rect;
    if (down > 0) line.y += down, line.height -= down;
    const int32_t below = gap.bottom();
    const IRect parts[] = {{rect.x, rect.y, gap.x - rect.x, rect.height}, {gap.right(), rect.y, rect.right() - gap.right(), rect.height}, {gap.x, below, gap.width, rect.bottom() - below}};
    for (const IRect& part : parts) {
      if (part.empty()) continue;
      Op clip;
      clip.kind = OpKind::PushClip;
      clip.rect = part;
      add(clip);
      paint_border(b, line, radii);
      pop_clip();
    }
    return true;
  }

  BoxId popup_of_ = kNoBox;
  LayoutUnit popup_x_, popup_y_;
  int32_t popup_bottom_ = 0;
  bool popup_in_window_ = false;   // (the list of a select in a box that is fixed to the window)
  bool in_window_ = false;         // inside of a box that is fixed to the window

  const BoxTree& tree_;
  const PaintOptions& options_;
  DisplayList& out_;
  layout::FontMeasurer& measurer_;
  BoxId html_ = kNoBox, skip_background_of_ = kNoBox;
  uint32_t order_ = 0;
  uint32_t depth_ = 0;
  bool failed_ = false;
};

}  // namespace

bool box_transform(const layout::Box& box, layout::LayoutUnit x, layout::LayoutUnit y, const browser::StyleSheet& sheet, Affine* out) {
  const browser::Style& s = box.style;
  if (s.transform_value.empty() && s.translate.empty() && s.rotate.empty() && s.scale.empty()) return false;
  using layout::BoxKind;
  if (box.kind == BoxKind::Root || box.kind == BoxKind::Inline || box.kind == BoxKind::Text || box.kind == BoxKind::LineBreak || box.kind == BoxKind::Marker) return false;
  double m[16];
  if (!sheet.transform_matrix(s, static_cast<double>(box.width.to_px100()) / 100.0, static_cast<double>(box.height.to_px100()) / 100.0, m, true)) return false;
  Affine local;   // (flattened: the matrix's x and y columns and its translation)
  local.a = m[0];
  local.b = m[1];
  local.c = m[4];
  local.d = m[5];
  local.e = m[12];
  local.f = m[13];
  const double px = static_cast<double>(x.to_px100()) / 100.0, py = static_cast<double>(y.to_px100()) / 100.0;
  *out = Affine::translation(px, py) * local * Affine::translation(-px, -py);
  return true;
}

bool build_display_list(const BoxTree& tree, const PaintOptions& options, DisplayList* out) {
  if (!options.measurer) return false;
  Builder builder(tree, options, out);
  return builder.run();
}

}  // namespace paint
