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

#include "Paint/Scrolling.hpp"
#include "Paint/PaintBuilder.hpp"

namespace paint {

namespace {

using browser::Overflow;
using browser::Position;
using layout::Box;
using layout::BoxId;
using layout::BoxKind;
using layout::BoxTree;
using layout::kNoBox;
using layout::LayoutUnit;

constexpr uint32_t kMaxDepth = 2000;
constexpr int32_t kShortestThumb = 24;

int32_t held(int64_t value, int64_t low, int64_t high) { return static_cast<int32_t>(value > high ? high : value < low ? low : value); }

bool clips(const Box& b) { return b.style.overflow_x != Overflow::Visible || b.style.overflow_y != Overflow::Visible; }
// (with one direction clipped, `visible` in the other one means auto)
bool user_scrolls(Overflow way) { return way == Overflow::Auto || way == Overflow::Scroll || way == Overflow::Visible; }

// Which of the boxes inside it that are out of the flow are placed against something inside the box that is looked at: the absolute, the fixed ones.
struct Held {
  bool absolutes = false, fixed = false;
  Held with(const Box& b) const { return {absolutes || b.holds_absolutes, fixed || b.holds_fixed}; }
  bool holds(const Box& c) const { return !c.out_of_flow || (c.style.position == Position::Fixed ? fixed : absolutes); }
};

// A box that has no place of its own: what is in it is placed against the box around it.
bool placeless(const Box& b) { return b.kind == BoxKind::Inline || b.kind == BoxKind::Text || b.kind == BoxKind::LineBreak; }

IRect padding_rect(const Box& b, LayoutUnit ax, LayoutUnit ay) {
  const LayoutUnit left = ax + b.border.left, top = ay + b.border.top;
  IRect r;
  r.x = left.round();
  r.y = top.round();
  r.width = (ax + b.width - b.border.right).round() - r.x;
  r.height = (ay + b.height - b.border.bottom).round() - r.y;
  return r;
}

struct Extent {
  LayoutUnit left, top, right, bottom;
  void add(LayoutUnit l, LayoutUnit t, LayoutUnit r, LayoutUnit b) {
    left = layout::min(left, l), top = layout::min(top, t);
    right = layout::max(right, r), bottom = layout::max(bottom, b);
  }
  // The box around it as `m` draws it.
  void transform(const Affine& m) {
    const double xs[2] = {px(left), px(right)}, ys[2] = {px(top), px(bottom)};
    double l = m.x_of(xs[0], ys[0]), r = l, t = m.y_of(xs[0], ys[0]), b = t;
    for (uint32_t i = 1; i < 4; ++i) {
      const double cx = m.x_of(xs[i & 1], ys[i >> 1]), cy = m.y_of(xs[i & 1], ys[i >> 1]);
      l = cx < l ? cx : l, r = cx > r ? cx : r, t = cy < t ? cy : t, b = cy > b ? cy : b;
    }
    left = unit(l), top = unit(t), right = unit(r), bottom = unit(b);
  }

 private:
  static double px(LayoutUnit v) { return static_cast<double>(v.to_px100()) / 100.0; }
  static LayoutUnit unit(double v) {
    constexpr double kMost = 1 << 24;   // (pixels: no page is longer; a NaN is the start)
    return LayoutUnit::from_px100(static_cast<int64_t>((v > -kMost ? v < kMost ? v : kMost : v <= -kMost ? -kMost : 0) * 100));
  }
};

// How far what is in `id` reaches, from the border box of the box that scrolls: `x` and `y` are where `id` is in it. Boxes out of the flow count when their
// containing block is inside (`held`). What is in a box with a transform counts where that draws it.
void extent(const BoxTree& tree, const browser::StyleSheet* sheet, BoxId id, LayoutUnit x, LayoutUnit y, Held held, uint32_t depth, Extent* out) {
  const Box& b = tree.box(id);
  if (depth > kMaxDepth) [[unlikely]] return;
  for (const layout::LineInfo& line : b.lines.view()) {
    out->add(x + line.x, y + line.y, x + line.x + line.width, y + line.y + line.height);
  }
  for (const BoxId cid : b.children.view()) {
    const Box& c = tree.box(cid);
    if (placeless(c)) {
      if (c.kind == BoxKind::Inline) extent(tree, sheet, cid, x, y, held, depth + 1, out);
      continue;
    }
    if (!held.holds(c)) continue;
    const LayoutUnit cx = x + c.x, cy = y + c.y;
    const bool flow = !c.out_of_flow;
    const LayoutUnit before = flow ? layout::max(c.margin.left, LayoutUnit()) : LayoutUnit();
    const LayoutUnit right = cx + c.width + (flow ? layout::max(c.margin.right, LayoutUnit()) : LayoutUnit());   // (below 0: a box that is too wide)
    const LayoutUnit bottom = cy + c.height + (flow && depth == 0 ? c.margin.bottom : LayoutUnit());
    if (Affine moved; sheet && box_transform(c, cx, cy, *sheet, &moved)) {
      Extent inside{cx, cy, cx + c.width, cy + c.height};
      if (!clips(c)) extent(tree, sheet, cid, cx, cy, held.with(c), depth + 1, &inside);
      inside.transform(moved);
      out->add(inside.left, inside.top, inside.right, inside.bottom);
      continue;
    }
    out->add(cx - before, cy, right, bottom);
    if (!clips(c)) extent(tree, sheet, cid, cx, cy, held.with(c), depth + 1, out);
  }
}

// How far the content of a box that clips goes beyond it. (The padding after the content scrolls with it.)
void reach_of(const BoxTree& tree, const browser::StyleSheet* sheet, BoxId id, const IRect& view, int32_t* min_x, int32_t* max_x, int32_t* max_y) {
  const Box& b = tree.box(id);
  const bool rtl = b.style.direction == browser::Direction::Rtl;
  Extent e;
  e.left = b.width;
  extent(tree, sheet, id, LayoutUnit(), LayoutUnit(), Held().with(b), 0, &e);
  const int32_t width = (e.right + b.padding.right - b.border.left).round(), height = (e.bottom + b.padding.bottom - b.border.top).round();
  const int32_t before = (b.border.left + b.padding.left - e.left).round();
  *max_x = !rtl && width > view.width && view.width > 0 ? width - view.width : 0;
  *min_x = rtl && before > 0 && view.width > 0 ? -before : 0;   // (what is past the end it starts from cannot be reached)
  *max_y = height > view.height && view.height > 0 ? height - view.height : 0;
}

bool scrolls(const Box& b) { return !placeless(b) && b.kind != BoxKind::Root && b.kind != BoxKind::Replaced && b.node != 0 && clips(b); }

constexpr IRect kEverywhere{-(1 << 28), -(1 << 28), 1 << 29, 1 << 29};

class Scroller {
 public:
  Scroller(BoxTree& tree, const browser::StyleSheet* sheet, ScrollOffsets* offsets, List<ScrollArea>* areas) : tree_(tree), sheet_(sheet), offsets_(*offsets), areas_(*areas) {}

  bool run(uint32_t html, uint32_t body, const IRect& window, bool* sticks) {
    const BoxId root = tree_.root();
    if (root == layout::kNoBox) return true;
    give_to_window(root, html, body);
    Extent all;
    extent(tree_, sheet_, root, LayoutUnit(), LayoutUnit(), {true, false}, 0, &all);   // (what is fixed to the window makes no page longer)
    Box& r = tree_.box(root);
    r.height = layout::max(r.height, all.bottom);   // (a page is as long as what is on it: <html> and <body> can be lower than their content)
    const bool rtl = runs_left(root, html, body);
    tree_.set_reach_left(rtl && all.left.round() < 0 ? all.left.round() : 0);
    if (!rtl) r.width = layout::max(r.width, LayoutUnit::from_px(all.right.round()));   // (... and as wide. Part of a pixel is nothing to scroll to)
    if (!window.empty()) {
      still_ = window_of(0, 0, window.width, window.height);
      stick(root, window_of(window.x, window.y, window.right(), window.bottom()), LayoutUnit(), LayoutUnit(), Content::Page, 0);
    }
    if (sticks) *sticks = stuck_;
    walk(root, LayoutUnit(), LayoutUnit(), kEverywhere, false, 0);
    return !failed_;
  }

 private:
  // What sticky boxes are held in.
  struct Window {
    LayoutUnit left, top, right, bottom;
  };
  static Window window_of(int32_t left, int32_t top, int32_t right, int32_t bottom) { return {LayoutUnit::from_px(left), LayoutUnit::from_px(top), LayoutUnit::from_px(right), LayoutUnit::from_px(bottom)}; }

  // The overflow of <html>, or of <body> when <html> says nothing, is the window's.
  void give_to_window(BoxId root, uint32_t html, uint32_t body) {
    const auto give = [](Box& b) {
      if (!clips(b) || b.style.overflow_x == Overflow::Hidden || b.style.overflow_y == Overflow::Hidden) return clips(b);
      b.style.overflow_x = b.style.overflow_y = Overflow::Visible;
      return true;
    };
    for (const BoxId h : tree_.box(root).children.view()) {
      if (html == 0 || tree_.box(h).node != html) continue;
      if (give(tree_.box(h))) return;
      for (const BoxId b : tree_.box(h).children.view())
        if (body != 0 && tree_.box(b).node == body) give(tree_.box(b));
      return;
    }
  }

  // Does the page run from right to left? The direction of <body> says so, or that of <html>.
  bool runs_left(BoxId root, uint32_t html, uint32_t body) const {
    for (const BoxId h : tree_.box(root).children.view()) {
      if (html == 0 || tree_.box(h).node != html) continue;
      for (const BoxId b : tree_.box(h).children.view())
        if (body != 0 && tree_.box(b).node == body) return tree_.box(b).style.direction == browser::Direction::Rtl;
      return tree_.box(h).style.direction == browser::Direction::Rtl;
    }
    return false;
  }

  // `fixed`: the box is in one that is fixed to the window.
  void walk(BoxId id, LayoutUnit ax, LayoutUnit ay, const IRect& visible, bool fixed, uint32_t depth) {
    if (depth > kMaxDepth) [[unlikely]] return;
    Box& b = tree_.box(id);
    IRect inside = visible;
    if (!placeless(b) && b.kind != BoxKind::Root && clips(b)) {
      const IRect view = padding_rect(b, ax, ay);
      inside = view.intersection(visible);
      if (scrolls(b)) scroll(id, b, view, inside, fixed);
    }
    for (uint64_t i = 0; i < tree_.box(id).children.count(); ++i) {
      const BoxId cid = tree_.box(id).children[i];
      const Box& c = tree_.box(cid);
      if (c.kind == BoxKind::Text || c.kind == BoxKind::LineBreak || c.kind == BoxKind::Marker) continue;
      const bool flat = c.kind == BoxKind::Inline;
      walk(cid, flat ? ax : ax + c.x, flat ? ay : ay + c.y, c.fixed_to_window ? kEverywhere : inside, fixed || c.fixed_to_window, depth + 1);
    }
  }

  void scroll(BoxId id, Box& b, const IRect& view, const IRect& visible, bool fixed) {
    ScrollArea area;
    area.fixed = fixed;
    area.node = b.node;
    area.box = id;
    area.view = view;
    area.visible = visible;
    reach_of(tree_, sheet_, id, view, &area.min_x, &area.max_x, &area.max_y);
    area.user_x = user_scrolls(b.style.overflow_x);
    area.user_y = user_scrolls(b.style.overflow_y);
    if (ScrollOffset* offset = offsets_.find(b.node)) {
      offset->x = area.x = held(offset->x, area.min_x, area.max_x);
      offset->y = area.y = held(offset->y, 0, area.max_y);
    }
    if (area.max_x == area.min_x && area.max_y == 0) return;
    if (!areas_.push_back(area)) [[unlikely]] failed_ = true;
    const LayoutUnit dx = LayoutUnit::from_px(area.x), dy = LayoutUnit::from_px(area.y);
    if (area.x != 0 || area.y != 0) {
      for (layout::LineInfo& line : b.lines) line.x = line.x - dx, line.y = line.y - dy;
      for (layout::Fragment& f : b.fragments) f.x = f.x - dx, f.y = f.y - dy;
      shift(id, dx, dy);
      put_back(id, dx, dy, Held().with(b), 0);
    }
    stick(id, {b.border.left, b.border.top, b.width - b.border.right, b.height - b.border.bottom}, LayoutUnit(), LayoutUnit(), Content::Area, 0);
  }

  // The boxes placed against this one, with those in its inline boxes.
  void shift(BoxId id, LayoutUnit dx, LayoutUnit dy) {
    for (const BoxId cid : tree_.box(id).children.view()) {
      Box& c = tree_.box(cid);
      if (c.kind == BoxKind::Inline) {
        shift(cid, dx, dy);
      } else if (!placeless(c)) {
        c.x = c.x - dx;
        c.y = c.y - dy;
      }
    }
  }

  // The boxes inside that are placed against something further out do not move.
  void put_back(BoxId id, LayoutUnit dx, LayoutUnit dy, Held held, uint32_t depth) {
    if (depth > kMaxDepth) [[unlikely]] return;
    for (const BoxId cid : tree_.box(id).children.view()) {
      Box& c = tree_.box(cid);
      if (!placeless(c) && !held.holds(c)) {
        c.x = c.x + dx;
        c.y = c.y + dy;
        continue;
      }
      put_back(cid, dx, dy, held.with(c), depth + 1);
    }
  }

  // position: sticky: a box that would leave the area at an edge it names is held there, as long as the box around it is in view. (x, y) is where `id` is in the
  // area's border box. What is in a box fixed to the window does not move when the page scrolls: it sticks where it would with the page at its top.
  enum class Content : uint8_t { Page, Area, FixedBox };
  void stick(BoxId id, const Window& area, LayoutUnit x, LayoutUnit y, Content in, uint32_t depth) {
    if (depth > kMaxDepth) [[unlikely]] return;
    const Box& around = tree_.box(id);
    for (const BoxId cid : around.children.view()) {
      Box& c = tree_.box(cid);
      if (c.kind == BoxKind::Inline) {
        stick(cid, area, x, y, in, depth + 1);
        continue;
      }
      if (placeless(c)) continue;
      if (c.fixed_to_window && in != Content::FixedBox) {
        if (in == Content::Page && !clips(c)) stick(cid, still_, x + c.x, y + c.y, Content::FixedBox, depth + 1);
        continue;
      }
      if (c.style.position == Position::Sticky) {
        const browser::Length* inset = c.style.inset;
        stuck_ = stuck_ || in == Content::Page;
        // (the margins it asks for: those of the layout fill up the line, and would hold a narrow box where it is)
        const int32_t line = static_cast<int32_t>(around.content_width().to_px100());
        const auto margin = [&](const browser::Length& m) { return m.is_px() || m.has_percent() ? LayoutUnit::from_px100(m.resolve(line)) : LayoutUnit(); };
        c.x = held_at(c.x, c.width, x, area.left, area.right, inset[3], inset[1], around.content_left(), around.content_left() + around.content_width(), margin(c.style.margin[3]),
                      margin(c.style.margin[1]));
        c.y = held_at(c.y, c.height, y, area.top, area.bottom, inset[0], inset[2], around.content_top(), around.content_top() + around.content_height(), c.margin.top, c.margin.bottom);
      }
      if (!clips(c)) stick(cid, area, x + c.x, y + c.y, in, depth + 1);
    }
  }

  // One direction of that: the box is at `at` (`size` long) in the box around it, which is at `around` in the area; the area shows `from` to `to`.
  static LayoutUnit held_at(LayoutUnit at, LayoutUnit size, LayoutUnit around, LayoutUnit from, LayoutUnit to, const browser::Length& start, const browser::Length& end, LayoutUnit first,
                            LayoutUnit last, LayoutUnit margin_start, LayoutUnit margin_end) {
    const int32_t shown = static_cast<int32_t>((to - from).to_px100());
    LayoutUnit place = at;
    if (end.is_px() || end.has_percent()) {
      const LayoutUnit most = to - LayoutUnit::from_px100(end.resolve(shown)) - size - around;
      if (place > most) place = layout::max(most, layout::min(first + margin_start, at));
    }
    if (start.is_px() || start.has_percent()) {
      const LayoutUnit least = from + LayoutUnit::from_px100(start.resolve(shown)) - around;
      if (place < least) place = layout::min(least, layout::max(last - margin_end - size, at));
    }
    return place;
  }

  BoxTree& tree_;
  const browser::StyleSheet* sheet_;
  ScrollOffsets& offsets_;
  List<ScrollArea>& areas_;
  Window still_;         // the window with the page at its top
  bool failed_ = false;
  bool stuck_ = false;   // a sticky box was found
};

}  // namespace

ScrollArea frame_scroll_area(uint32_t iframe, const IRect& view, const FramePicture& page) {
  ScrollArea a;
  a.node = iframe;
  a.view = a.visible = view;
  a.max_x = page.list->width() > view.width ? page.list->width() - view.width : 0;
  a.max_y = page.list->height() > view.height ? page.list->height() - view.height : 0;
  a.min_x = page.list->left();
  a.x = held(page.scroll.x, a.min_x, a.max_x);
  a.y = held(page.scroll.y, 0, a.max_y);
  a.user_x = page.user_x;
  a.user_y = page.user_y;
  return a;
}

IRect ScrollArea::track(bool vertical, int32_t thickness) const {
  IRect r = view;
  // (where both bars are, the corner belongs to neither)
  const int32_t corner = has_bar_x() && has_bar_y() ? thickness : 0;
  if (vertical) {
    r.x = view.right() - thickness;
    r.width = thickness;
    r.height -= corner;
  } else {
    r.y = view.bottom() - thickness;
    r.height = thickness;
    r.width -= corner;
  }
  return r;
}

IRect ScrollArea::thumb(bool vertical, int32_t thickness) const {
  IRect r = track(vertical, thickness);
  const int32_t length = vertical ? r.height : r.width, shown = vertical ? view.height : view.width, max = vertical ? max_y : max_x - min_x, at = vertical ? y : x - min_x;
  if (length <= 0 || max <= 0) return IRect();
  const int32_t size = held(int64_t{length} * shown / (int64_t{shown} + max), kShortestThumb < length ? kShortestThumb : length, length);
  const int32_t start = static_cast<int32_t>(int64_t{length - size} * at / max);
  if (vertical) r.y += start, r.height = size;
  else r.x += start, r.width = size;
  return r;
}

int32_t ScrollArea::offset_for_thumb(bool vertical, int32_t thickness, int32_t at) const {
  const IRect strip = track(vertical, thickness), part = thumb(vertical, thickness);
  const int32_t start = vertical ? strip.y : strip.x, room = vertical ? strip.height - part.height : strip.width - part.width, max = vertical ? max_y : max_x - min_x, least = vertical ? 0 : min_x;
  return room <= 0 ? 0 : least + held((int64_t{at} - start) * max / room, 0, max);
}

void ScrollArea::zoom(uint32_t percent) {
  const auto z = [percent](int32_t v) { return static_cast<int32_t>(int64_t{v} * percent / 100); };
  const auto scale = [z](IRect& r) {
    const int32_t right = z(r.right()), bottom = z(r.bottom());
    r.x = z(r.x);
    r.y = z(r.y);
    r.width = right - r.x;
    r.height = bottom - r.y;
  };
  scale(view);
  scale(visible);
  x = z(x);
  y = z(y);
  max_x = z(max_x);
  min_x = z(min_x);
  max_y = z(max_y);
}

bool apply_scrolling(BoxTree& tree, uint32_t html, uint32_t body, ScrollOffsets* offsets, List<ScrollArea>* areas, const IRect& window, bool* sticks, const browser::StyleSheet* sheet) {
  areas->clear();
  return Scroller(tree, sheet, offsets, areas).run(html, body, window, sticks);
}

bool scroll_into_view(const BoxTree& tree, uint32_t node, bool to_start, ScrollOffsets* offsets, const browser::StyleSheet* sheet) {
  BoxId found = layout::kNoBox;
  for (uint64_t i = 0; i < tree.count() && found == layout::kNoBox; ++i)
    if (tree.box(static_cast<BoxId>(i)).node == node) found = static_cast<BoxId>(i);
  if (found == layout::kNoBox) return true;
  const Box& target = tree.box(found);
  // (x, y) is where the target is in the border box of the box `at`, which is the next one further out at each step.
  LayoutUnit x = target.x, y = target.y, width = target.width, height = target.height;
  BoxId held_by = target.out_of_flow ? target.containing_block : kNoBox;   // (what it is in does not move it up to there)
  BoxId at = target.parent;
  if (placeless(target)) {   // an inline box is where its first piece is, in the block that has the line
    x = y = width = height = LayoutUnit();
    while (at != layout::kNoBox && placeless(tree.box(at))) at = tree.box(at).parent;
    if (at == layout::kNoBox) return true;
    for (const layout::Fragment& f : tree.box(at).fragments.view()) {
      BoxId owner = f.box;
      while (owner != layout::kNoBox && owner != found && placeless(tree.box(owner))) owner = tree.box(owner).parent;
      if (owner != found) continue;
      x = f.x, y = f.y, width = f.width, height = f.height;
      break;
    }
  }
  bool ok = true;
  for (; at != layout::kNoBox; at = tree.box(at).parent) {
    const Box& b = tree.box(at);
    if (placeless(b)) continue;
    const bool moves = held_by == kNoBox || held_by == at;   // (a box out of the flow moves only with its containing block and what that is in)
    if (moves && scrolls(b)) {
      const IRect view = padding_rect(b, LayoutUnit(), LayoutUnit());
      const int32_t left = x.round() - view.x, top = y.round() - view.y;
      const ScrollOffset* known = offsets->find(b.node);
      ScrollOffset now = known ? *known : ScrollOffset();
      const auto nearest = [](int32_t offset, int32_t from, int32_t size, int32_t shown) { return from < offset || size > shown ? from : from + size > offset + shown ? from + size - shown : offset; };
      int32_t min_x, max_x, max_y;
      reach_of(tree, sheet, at, view, &min_x, &max_x, &max_y);
      now.x = held(nearest(now.x, left, width.round(), view.width), min_x, max_x);
      now.y = held(to_start ? top : nearest(now.y, top, height.round(), view.height), 0, max_y);
      ok = offsets->put(b.node, now) && ok;
      x = x - LayoutUnit::from_px(now.x);
      y = y - LayoutUnit::from_px(now.y);
    }
    if (moves) held_by = b.out_of_flow ? b.containing_block : kNoBox;
    x = x + b.x;
    y = y + b.y;
  }
  return ok;
}

}  // namespace paint
