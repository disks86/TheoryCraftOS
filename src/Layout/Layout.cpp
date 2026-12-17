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

#include "Layout/Layout.hpp"
#include "Layout/LayoutInternal.hpp"

namespace layout {

using browser::BorderStyle;
using browser::BoxSizing;
using browser::Length;
using browser::Overflow;
using browser::Style;

bool layout_tree(BoxTree& tree, const LayoutOptions& options) {
  if (!options.measurer || tree.empty()) return false;
  LayoutContext context(tree, options);
  return context.run();
}

bool LayoutContext::run() {
  for (uint64_t i = 0; i < tree_.count(); ++i) {   // (a box laid out before starts over)
    Box& b = tree_.box(static_cast<BoxId>(i));
    b.lines.clear();
    b.fragments.clear();
    b.intrinsic_known = false;
  }
  const BoxId root = tree_.root();
  WidthRequest request;
  request.forced = true;
  request.content_width = options_.viewport_width;
  layout_block(root, options_.viewport_width, request);
  Box& r = tree_.box(root);
  r.x = LayoutUnit();
  r.y = LayoutUnit();
  place_drawn();
  return !failed_;
}

bool LayoutContext::resolve_with(const Length& l, const Style& style, LayoutUnit base, bool known, LayoutUnit* out) const {
  if (l.has_percent()) {
    if (!known) return false;   // a percentage of something not known acts as auto
    int32_t px100 = 0;
    if (l.expr && options_.sheet && options_.sheet->resolve_length_in(l, style, static_cast<int32_t>(base.to_px100()), &px100)) {
      *out = LayoutUnit::from_px100(px100);
      return true;
    }
    *out = LayoutUnit::from_px100(l.resolve(static_cast<int32_t>(base.to_px100())));
    return true;
  }
  if (!l.is_px()) return false;
  *out = LayoutUnit::from_px100(l.px100);
  return true;
}

LayoutContext::AutoMargins LayoutContext::resolve_edges(Box& b, LayoutUnit cb_width, bool cb_known) {
  b.cb_width = cb_width;
  b.cb_width_known = cb_known;
  const Style& s = b.style;
  AutoMargins autos;
  auto border = [&](int i) {
    const bool shown = s.border_style[i] != BorderStyle::None && s.border_style[i] != BorderStyle::Hidden;
    return shown ? max(LayoutUnit::from_px100(s.border_px100[i]), LayoutUnit()) : LayoutUnit();
  };
  b.border.top = border(0);
  b.border.right = border(1);
  b.border.bottom = border(2);
  b.border.left = border(3);
  // (the percentages of paddings and margins, vertical ones too, are of the containing block's width)
  b.padding.top = max(resolve_or(s.padding[0], b, false, LayoutUnit()), LayoutUnit());
  b.padding.right = max(resolve_or(s.padding[1], b, false, LayoutUnit()), LayoutUnit());
  b.padding.bottom = max(resolve_or(s.padding[2], b, false, LayoutUnit()), LayoutUnit());
  b.padding.left = max(resolve_or(s.padding[3], b, false, LayoutUnit()), LayoutUnit());
  autos.top = s.margin[0].is_auto();
  autos.right = s.margin[1].is_auto();
  autos.bottom = s.margin[2].is_auto();
  autos.left = s.margin[3].is_auto();
  b.margin.top = resolve_or(s.margin[0], b, false, LayoutUnit());
  b.margin.right = resolve_or(s.margin[1], b, false, LayoutUnit());
  b.margin.bottom = resolve_or(s.margin[2], b, false, LayoutUnit());
  b.margin.left = resolve_or(s.margin[3], b, false, LayoutUnit());
  return autos;
}

LayoutUnit LayoutContext::clamp_content_width(const Box& b, LayoutUnit width) const {
  const Style& s = b.style;
  const LayoutUnit edges = s.sizing == BoxSizing::BorderBox ? b.border.horizontal() + b.padding.horizontal() : LayoutUnit();
  LayoutUnit limit;
  if (resolve_in(s.max_width, b, false, &limit)) width = min(width, max(limit - edges, LayoutUnit()));
  if (resolve_in(s.min_width, b, false, &limit)) width = max(width, max(limit - edges, LayoutUnit()));
  return max(width, LayoutUnit());
}

LayoutUnit LayoutContext::clamp_content_height(const Box& b, LayoutUnit height) const {
  const Style& s = b.style;
  const LayoutUnit edges = s.sizing == BoxSizing::BorderBox ? b.border.vertical() + b.padding.vertical() : LayoutUnit();
  LayoutUnit limit;
  if (resolve_in(s.max_height, b, true, &limit)) height = min(height, max(limit - edges, LayoutUnit()));
  if (resolve_in(s.min_height, b, true, &limit)) height = max(height, max(limit - edges, LayoutUnit()));
  return max(height, LayoutUnit());
}

// The content size of a replaced element (CSS 2.1 section 10.3.2, 10.4 and 10.6.2): what the style says, else what follows from the other side and the shape, else
// the natural size; a picture that has no natural size and is given none is empty. Its shape is that of `aspect-ratio`, or its own where that is `auto`. The side that
// follows from the other one does so after min-width, max-width ... have had their say.
void LayoutContext::size_replaced(const Box& b, LayoutUnit* width, LayoutUnit* height) const {
  const Style& s = b.style;
  const LayoutUnit h_edges = s.sizing == BoxSizing::BorderBox ? b.border.horizontal() + b.padding.horizontal() : LayoutUnit();
  const LayoutUnit v_edges = s.sizing == BoxSizing::BorderBox ? b.border.vertical() + b.padding.vertical() : LayoutUnit();
  LayoutUnit w, h;
  const bool has_w = resolve_in(s.width, b, false, &w), has_h = resolve_in(s.height, b, true, &h);
  // (a form control or an iframe has a size of its own but no aspect ratio: an input given only a width keeps its height)
  const bool natural_shape = b.object_kind != 0 && b.has_natural_width && b.has_natural_height && b.natural_width > LayoutUnit() && b.natural_height > LayoutUnit();
  const bool styled_shape = s.aspect_ratio_x1000 > 0 && !(s.aspect_auto && natural_shape);
  const bool ratio = natural_shape || styled_shape;
  int32_t shape_w = b.natural_width.raw(), shape_h = b.natural_height.raw();
  if (styled_shape) {
    constexpr uint32_t kMost = INT32_MAX;
    const bool written = s.aspect_w_x1000 > 0 && s.aspect_h_x1000 > 0 && s.aspect_w_x1000 <= kMost && s.aspect_h_x1000 <= kMost;
    shape_w = static_cast<int32_t>(written ? s.aspect_w_x1000 : (s.aspect_ratio_x1000 < kMost ? s.aspect_ratio_x1000 : kMost));
    shape_h = written ? static_cast<int32_t>(s.aspect_h_x1000) : 1000;
  }
  // (the shape of `aspect-ratio` is that of the box that `width` is the width of; a natural one that of the content)
  const bool of_box = styled_shape && !s.aspect_auto;
  const LayoutUnit across = of_box ? h_edges : LayoutUnit(), down = of_box ? v_edges : LayoutUnit();
  const auto height_for = [&](LayoutUnit v) { return max((v + across).scaled(shape_h, shape_w) - down, LayoutUnit()); };
  const auto width_for = [&](LayoutUnit v) { return max((v + down).scaled(shape_w, shape_h) - across, LayoutUnit()); };
  w = has_w ? max(w - h_edges, LayoutUnit()) : LayoutUnit();
  h = has_h ? max(h - v_edges, LayoutUnit()) : LayoutUnit();
  const bool filled = !has_w && !has_h && b.fill_width && ratio && b.cb_width_known;   // (only a shape, no size: as wide as the containing block, as tall as the shape says)
  if (filled) w = max(b.cb_width - b.margin.horizontal() - b.border.horizontal() - b.padding.horizontal(), LayoutUnit());
  if (has_w || filled) {
    w = clamp_content_width(b, w);
    if (!has_h) h = ratio ? height_for(w) : b.has_natural_height ? b.natural_height : LayoutUnit();
    h = clamp_content_height(b, h);
  } else if (has_h) {
    h = clamp_content_height(b, h);
    w = clamp_content_width(b, ratio ? width_for(h) : b.has_natural_width ? b.natural_width : LayoutUnit());
  } else {
    w = b.has_natural_width ? b.natural_width : LayoutUnit();
    h = styled_shape && b.has_natural_width ? height_for(w) : b.has_natural_height ? b.natural_height : LayoutUnit();
    const LayoutUnit fit_w = clamp_content_width(b, w), fit_h = clamp_content_height(b, h);
    if (!ratio || (fit_w == w && fit_h == h) || w <= LayoutUnit() || h <= LayoutUnit()) {
      w = fit_w, h = fit_h;
    } else {   // (the table in 10.4: what is too large or too small on one side keeps its shape; on both, the side that is further off leads)
      const bool wide = fit_w < w, narrow = fit_w > w, tall = fit_h < h, low = fit_h > h;
      bool by_width = fit_w != w;
      const int64_t lead_w = int64_t{fit_w.raw()} * h.raw(), lead_h = int64_t{fit_h.raw()} * w.raw();   // (fit_w / w against fit_h / h)
      if (wide && tall) by_width = lead_w <= lead_h;
      else if (narrow && low) by_width = lead_w > lead_h;
      if ((narrow && tall) || (wide && low)) w = fit_w, h = fit_h;
      else if (by_width) w = fit_w, h = clamp_content_height(b, height_for(w));
      else h = fit_h, w = clamp_content_width(b, width_for(h));
    }
  }
  *width = w;
  *height = h;
}

BlockOutcome LayoutContext::layout_block(BoxId id, LayoutUnit cb_width, const WidthRequest& request) {
  BlockOutcome outcome;
  Box& b = tree_.box(id);
  const Style& s = b.style;
  b.cb_height = request.cb_height;
  b.cb_height_known = request.cb_height_known;
  const AutoMargins autos = resolve_edges(b, cb_width);
  const LayoutUnit bp_h = b.border.horizontal() + b.padding.horizontal();
  const LayoutUnit bp_v = b.border.vertical() + b.padding.vertical();
  const bool replaced = b.kind == BoxKind::Replaced;

  // --- the width (CSS 2.1 sections 10.3.3 and 10.3.5)
  LayoutUnit content_width;
  LayoutUnit replaced_height, specified_width;
  const bool keyword_width = s.width.kind == Length::MinContent || s.width.kind == Length::MaxContent || s.width.kind == Length::FitContent;
  if (replaced) {
    size_replaced(b, &content_width, &replaced_height);
    if (request.forced) content_width = request.content_width;
  } else if (request.forced) {
    content_width = request.content_width;
  } else if (resolve_in(s.width, b, false, &specified_width)) {
    content_width = clamp_content_width(b, s.sizing == BoxSizing::BorderBox ? max(specified_width - bp_h, LayoutUnit()) : specified_width);
  } else if (request.shrink || keyword_width || s.layout == browser::Layout::Table) {   // (a table is as wide as its columns, up to the room there is)
    LayoutUnit mn, mx;
    intrinsic_widths(id, &mn, &mx);
    const LayoutUnit available = (request.shrink ? request.available : cb_width) - b.margin.horizontal() - bp_h;
    LayoutUnit w = min(max(mn, available), mx);
    if (s.width.kind == Length::MinContent) w = mn;
    else if (s.width.kind == Length::MaxContent) w = mx;
    content_width = clamp_content_width(b, w);
  } else {
    const LayoutUnit ml = autos.left ? LayoutUnit() : b.margin.left, mr = autos.right ? LayoutUnit() : b.margin.right;
    content_width = clamp_content_width(b, max(cb_width - ml - mr - bp_h, LayoutUnit()));
  }
  // the horizontal margins that were auto take what is left over (they are 0 for boxes that sit in a line or are sized to fit)
  const bool in_flow_block = !request.forced && !request.shrink && b.is_block_level() && !b.floated && !b.out_of_flow;
  if (in_flow_block) {
    const LayoutUnit used = content_width + bp_h;
    if (autos.left && autos.right) {
      const LayoutUnit spare = max(cb_width - used, LayoutUnit());
      b.margin.left = spare / 2;
      b.margin.right = spare - b.margin.left;
    } else if (autos.left) {
      b.margin.left = max(cb_width - used - b.margin.right, LayoutUnit());
    } else if (autos.right) {
      b.margin.right = max(cb_width - used - b.margin.left, LayoutUnit());
    } else if (tree_.box(b.parent == kNoBox ? id : b.parent).style.direction == browser::Direction::Rtl) {
      b.margin.left = cb_width - used - b.margin.right;   // (over-constrained: the margin at the line's end gives way, the left one in a right-to-left block)
    } else {
      b.margin.right = cb_width - used - b.margin.left;
    }
  } else {
    if (autos.left) b.margin.left = LayoutUnit();
    if (autos.right) b.margin.right = LayoutUnit();
  }
  b.width = content_width + bp_h;

  // --- the formatting context: a box that starts one keeps its own floats; any other box shares its parent's
  FloatContext local_floats(tree_.allocator());
  FloatContext* const saved_floats = floats_;
  const LayoutUnit saved_x = origin_x_, saved_y = origin_y_;
  if (b.establishes_bfc || !floats_) {
    floats_ = &local_floats;
    origin_x_ = LayoutUnit();
    origin_y_ = LayoutUnit();
  } else {
    origin_x_ = request.bfc_x + b.margin.left;
    origin_y_ = request.bfc_y;
  }

  // --- the content
  LayoutUnit specified_height;
  const bool height_auto = !resolve_in(s.height, b, true, &specified_height);
  const LayoutUnit min_height = resolve_or(s.min_height, b, true, LayoutUnit());
  const bool can_collapse_top = !b.establishes_bfc && !replaced && b.border.top.is_zero() && b.padding.top.is_zero();
  const bool can_collapse_bottom = !b.establishes_bfc && !replaced && b.border.bottom.is_zero() && b.padding.bottom.is_zero() && height_auto && min_height.is_zero();
  LayoutUnit content_height;
  ChildrenResult children;
  // what the children's percentage heights are of: this box's height when it is given (the initial containing block for the root)
  const bool saved_cb_known = child_cb_height_known_;
  const LayoutUnit saved_cb_height = child_cb_height_;
  if (b.kind == BoxKind::Root) {
    child_cb_height_known_ = true;
    child_cb_height_ = options_.viewport_height;
  } else if (!height_auto && !replaced) {
    child_cb_height_known_ = true;
    child_cb_height_ = s.sizing == BoxSizing::BorderBox ? max(specified_height - bp_v, LayoutUnit()) : specified_height;
  } else if (request.has_forced_height) {
    child_cb_height_known_ = true;
    child_cb_height_ = request.forced_height;
  } else {
    child_cb_height_known_ = false;
  }
  b.baseline = LayoutUnit();
  b.has_baseline = false;
  if (replaced) {
    content_height = replaced_height;
    for (uint64_t i = 0; i < tree_.box(id).children.count(); ++i) layout_drawn(tree_.box(id).children[i]);
  } else if (b.inline_content) {
    content_height = layout_inline_content(id, content_width);
    children.empty = b.lines.count() == 0;
    if (b.lines.count() > 0 && ((s.overflow_x == Overflow::Visible && s.overflow_y == Overflow::Visible) || b.look == ControlLook::Field || b.look == ControlLook::Menu || b.look == ControlLook::File)) {
      const LineInfo& last = b.lines[b.lines.count() - 1];
      b.baseline = last.y + last.baseline;   // (LineInfo::y is already relative to the border box)
      b.has_baseline = true;
    }
  } else if (s.layout == browser::Layout::Flex || s.layout == browser::Layout::Grid || s.layout == browser::Layout::Table || s.column_count > 0 || s.column_width.is_px()) {
    const bool known = child_cb_height_known_ && (!height_auto || request.has_forced_height);
    const LayoutUnit given = known ? child_cb_height_ : LayoutUnit();
    if (s.layout == browser::Layout::Flex) children = layout_flex(id, content_width, known, given);
    else if (s.layout == browser::Layout::Grid) children = layout_grid(id, content_width, known, given);
    else if (s.layout == browser::Layout::Table) children = layout_table(id, content_width, known, given);
    else children = layout_columns(id, content_width, known, given);
    content_height = children.height;
  } else {
    children = layout_block_children(id, content_width, can_collapse_top, can_collapse_bottom);
    content_height = children.height;
    // the baseline of the last in-flow block that has one
    for (uint64_t i = b.children.count(); i > 0 && s.overflow_x == Overflow::Visible && s.overflow_y == Overflow::Visible; --i) {
      const Box& c = tree_.box(b.children[i - 1]);
      if (c.kind != BoxKind::Marker && c.has_baseline) {
        b.baseline = c.y + c.baseline;
        b.has_baseline = true;
        break;
      }
    }
  }
  // a box that starts a formatting context contains its floats: it is as high as the lowest of them
  if (b.establishes_bfc && !replaced && height_auto && !local_floats.empty()) content_height = max(content_height, local_floats.lowest_bottom() - b.content_top());
  const LayoutUnit laid_out_height = content_height;
  floats_ = saved_floats;
  origin_x_ = saved_x;
  origin_y_ = saved_y;
  child_cb_height_known_ = saved_cb_known;
  child_cb_height_ = saved_cb_height;
  if (!replaced) {
    if (height_auto && s.aspect_ratio_x1000 > 0 && !request.has_forced_height) {   // (a box with a preferred ratio and no height takes it from the width, at least as tall as its content)
      const LayoutUnit box_width = s.sizing == BoxSizing::BorderBox ? content_width + bp_h : content_width;
      const LayoutUnit from_ratio = box_width.scaled(1000, static_cast<int32_t>(s.aspect_ratio_x1000 > 2000000000u ? 2000000000u : s.aspect_ratio_x1000));
      content_height = max(content_height, s.sizing == BoxSizing::BorderBox ? max(from_ratio - bp_v, LayoutUnit()) : from_ratio);
    }
    if (!height_auto) {
      const LayoutUnit given = s.sizing == BoxSizing::BorderBox ? max(specified_height - bp_v, LayoutUnit()) : specified_height;
      // (the height of a table or a table cell is the least it has: they grow with their rows and content)
      content_height = s.layout == browser::Layout::Table || s.layout == browser::Layout::TableCell ? max(content_height, given) : given;
    }
    if (request.has_forced_height && height_auto) content_height = request.forced_height;
    content_height = clamp_content_height(b, content_height);
    const bool flow = s.layout != browser::Layout::Flex && s.layout != browser::Layout::Grid && s.layout != browser::Layout::Table;
    if (b.center_content && flow && content_height > laid_out_height) center_content(id, (content_height - laid_out_height) / 2);
  }
  b.height = content_height + bp_v;
  if (in_flow_block && b.width > content_width + bp_h && b.parent != kNoBox && tree_.box(b.parent).style.direction == browser::Direction::Rtl)
    b.margin.left -= b.width - (content_width + bp_h);   // (a table that became wider than its room: it grows towards the line's end)

  // --- its margins as its parent will collapse them (CSS 2.1 section 8.3.1)
  outcome.top.add(b.margin.top);
  outcome.bottom.add(b.margin.bottom);
  if (can_collapse_top) outcome.top.add(children.top_escape);
  if (can_collapse_bottom) outcome.bottom.add(children.bottom_escape);
  outcome.self_collapsing = !replaced && can_collapse_top && can_collapse_bottom && children.empty && content_height.is_zero() && b.kind != BoxKind::Root;
  if (b.kind == BoxKind::Block && b.style.display == browser::Display::ListItem) place_marker(id);
  // the boxes positioned against this one can be placed now that its size is known
  if (b.holds_absolutes) layout_absolutes(id);
  return outcome;
}

// A <foreignObject>: as large as the drawing says, whatever the size of the svg.
void LayoutContext::layout_drawn(BoxId id) {
  const Box& b = tree_.box(id);
  if (!b.drawn) return;
  WidthRequest request;
  request.forced = true;
  request.content_width = b.drawn->width;
  request.has_forced_height = request.cb_height_known = true;
  request.forced_height = request.cb_height = b.drawn->height;
  layout_block(id, b.drawn->width, request);
}

// The size of an svg is certain when all is laid out: that is when the pieces of the page in it find their places.
void LayoutContext::place_drawn() {
  for (uint64_t i = 0; i < tree_.count(); ++i) {
    Box& b = tree_.box(static_cast<BoxId>(i));
    if (!b.drawn || b.parent == kNoBox) continue;
    const Box& svg = tree_.box(b.parent);
    b.x = svg.content_left(), b.y = svg.content_top();
    const auto stretch = [](LayoutUnit size, LayoutUnit natural) { return natural > LayoutUnit() ? static_cast<double>(size.to_px100()) / static_cast<double>(natural.to_px100()) : 1.0; };
    const double across = stretch(svg.content_width(), svg.natural_width), down = stretch(svg.content_height(), svg.natural_height);
    for (int part = 0; part < 6; ++part) b.drawn->matrix[part] = b.drawn->natural[part] * (part % 2 == 0 ? across : down);
  }
}

// Moves the laid-out content of a box down by `shift`: its lines and their fragments, and its in-flow children (atomic inlines sit where
// their fragment is; block children where block layout put them).
void LayoutContext::center_content(BoxId id, LayoutUnit shift) {
  Box& b = tree_.box(id);
  for (LineInfo& line : b.lines) line.y += shift;
  for (Fragment& f : b.fragments) f.y += shift;
  for (const BoxId child : b.children) {
    Box& c = tree_.box(child);
    if (!c.out_of_flow) c.y += shift;
  }
  if (b.has_baseline) b.baseline += shift;
}

MarginPair LayoutContext::estimate_top_margin(BoxId id, LayoutUnit cb_width) {
  MarginPair m;
  const Box& b = tree_.box(id);
  const Style& s = b.style;
  LayoutUnit v;
  if (resolve_with(s.margin[0], s, cb_width, true, &v)) m.add(v);
  if (b.establishes_bfc || b.kind == BoxKind::Replaced || b.inline_content) return m;
  const bool border = s.border_style[0] != BorderStyle::None && s.border_style[0] != BorderStyle::Hidden && s.border_px100[0] > 0;
  LayoutUnit padding;
  if (border || (resolve_with(s.padding[0], s, cb_width, true, &padding) && padding != LayoutUnit())) return m;
  for (uint64_t i = 0; i < b.children.count(); ++i) {
    const Box& c = tree_.box(b.children[i]);
    if (c.kind == BoxKind::Marker || c.floated || c.out_of_flow) continue;
    if (c.is_block_level()) m.add(estimate_top_margin(b.children[i], b.content_width()));
    break;
  }
  return m;
}

void LayoutContext::place_float(BoxId float_id, BoxId container, LayoutUnit y) {
  const LayoutUnit width = tree_.box(container).content_width();
  WidthRequest request;
  request.shrink = true;
  request.available = width;
  request.cb_height_known = child_cb_height_known_;
  request.cb_height = child_cb_height_;
  layout_block(float_id, width, request);
  Box& f = tree_.box(float_id);
  const Box& cont = tree_.box(container);
  const LayoutUnit outer_w = f.margin.left + f.width + f.margin.right, outer_h = f.margin.top + f.height + f.margin.bottom;
  const LayoutUnit cb_left = origin_x_ + cont.content_left();
  LayoutUnit min_y = y;
  if (f.style.clear != browser::Clear::None) {
    const bool l = f.style.clear == browser::Clear::Left || f.style.clear == browser::Clear::Both;
    const bool r = f.style.clear == browser::Clear::Right || f.style.clear == browser::Clear::Both;
    min_y = max(min_y, floats_->clear_y(l, r));
  }
  FloatRect placed;
  failed_ |= !floats_->place(outer_w, outer_h, f.style.float_side == browser::Float::Left, cb_left, cb_left + width, min_y, &placed);
  f.x = placed.x + f.margin.left - origin_x_;
  f.y = placed.y + f.margin.top - origin_y_;
  apply_relative(f);
}

ChildrenResult LayoutContext::layout_block_children(BoxId id, LayoutUnit content_width, bool collapse_top, bool collapse_bottom) {
  ChildrenResult result;
  LayoutUnit cursor;
  MarginPair pending;
  bool first = true;
  const uint64_t count = tree_.box(id).children.count();
  for (uint64_t i = 0; i < count && !failed_; ++i) {
    const BoxId child_id = tree_.box(id).children[i];
    Box& child = tree_.box(child_id);
    if (child.kind == BoxKind::Marker) continue;
    const LayoutUnit content_left = origin_x_ + tree_.box(id).content_left();
    const LayoutUnit content_top = origin_y_ + tree_.box(id).content_top();
    if (child.floated) {   // a float goes where the next block would, beside what is already there
      place_float(child_id, id, content_top + cursor + ((first && collapse_top) ? LayoutUnit() : pending.sum()));
      continue;
    }
    if (child.out_of_flow) {   // it leaves the flow: placed against its containing block later; this is where it would have been
      const bool rtl = tree_.box(id).style.direction == browser::Direction::Rtl;
      register_absolute(child_id, id, tree_.box(id).content_left() + (rtl ? content_width : LayoutUnit()), tree_.box(id).content_top() + cursor + ((first && collapse_top) ? LayoutUnit() : pending.sum()), rtl);
      continue;
    }
    // where the box will be, as far as can be told before it is laid out: its top edge after the margins that collapse into it
    MarginPair margin = pending;
    margin.add(estimate_top_margin(child_id, content_width));
    LayoutUnit y_local = (first && collapse_top) ? cursor : cursor + margin.sum();
    bool cleared = false;
    if (child.style.clear != browser::Clear::None) {   // clearance: the top edge goes below the floats it clears
      const bool l = child.style.clear == browser::Clear::Left || child.style.clear == browser::Clear::Both;
      const bool r = child.style.clear == browser::Clear::Right || child.style.clear == browser::Clear::Both;
      const LayoutUnit below = floats_->clear_y(l, r);
      if (below > content_top + y_local) {
        cursor = below - content_top;
        y_local = cursor;
        pending = MarginPair();
        cleared = true;
      }
    }
    // a box with a formatting context of its own does not overlap the floats beside it: it takes the room between them, or goes lower
    LayoutUnit width_for_child = content_width, shift = LayoutUnit();
    if (child.establishes_bfc && !floats_->empty()) {
      for (uint64_t attempt = 0; attempt <= 64; ++attempt) {
        LayoutUnit l, r;
        floats_->band(content_top + y_local, LayoutUnit::from_raw(1), content_left, content_left + content_width, &l, &r);
        if (r - l >= content_width) break;
        LayoutUnit given;
        if (!resolve_with(child.style.width, child.style, content_width, true, &given) || atomic_outer_width(child_id, true) <= r - l) {
          width_for_child = r - l;
          shift = l - content_left;
          break;
        }
        const LayoutUnit next = floats_->next_edge_below(content_top + y_local);
        if (next.is_max()) break;
        cursor = next - content_top;
        y_local = cursor;
        pending = MarginPair();
        cleared = true;
      }
    }
    WidthRequest request;
    request.cb_height_known = child_cb_height_known_;
    request.cb_height = child_cb_height_;
    request.bfc_x = content_left + shift;
    request.bfc_y = content_top + y_local;
    const BlockOutcome o = layout_block(child_id, width_for_child, request);
    Box& parent = tree_.box(id);
    Box& c = tree_.box(child_id);
    c.x = parent.content_left() + shift + c.margin.left;
    c.y = parent.content_top() + cursor;   // (relative offsets below are applied once the place in the flow is known)
    if (o.self_collapsing) {
      MarginPair m = o.top;
      m.add(o.bottom);
      if (first && collapse_top) {
        result.top_escape.add(m);
        c.y = parent.content_top() + cursor;
      } else {
        pending.add(m);
        c.y = parent.content_top() + cursor + pending.sum();
      }
      continue;
    }
    if (cleared) {
      // (the clearance took the place of the margin above)
    } else if (first && collapse_top) {
      result.top_escape.add(o.top);
    } else {
      pending.add(o.top);
      cursor += pending.sum();
      pending = MarginPair();
    }
    first = false;
    result.empty = false;
    c.y = parent.content_top() + cursor;
    cursor += c.height;
    pending = o.bottom;
    apply_relative(c);
  }
  if (collapse_bottom) result.bottom_escape = pending;
  else cursor += pending.sum();
  result.height = cursor;
  return result;
}

// The marker of a list item sits outside its first line, to the left of the content, or to its right in a right-to-left item (inside markers are ordinary text and not here).
void LayoutContext::place_marker(BoxId item) {
  Box& li = tree_.box(item);
  for (uint64_t i = 0; i < li.children.count(); ++i) {
    Box& m = tree_.box(li.children[i]);
    if (m.kind != BoxKind::Marker) continue;
    const TextMetrics metrics = measurer_.metrics(m.style);
    m.width = measurer_.width(m.style, m.text.view());
    m.height = line_height_of(m.style, metrics);
    m.x = li.style.direction == browser::Direction::Rtl ? li.content_left() + li.content_width() : li.content_left() - m.width;
    m.y = li.content_top() + (li.lines.count() > 0 ? li.lines[0].y : LayoutUnit());
    return;
  }
}

}  // namespace layout
