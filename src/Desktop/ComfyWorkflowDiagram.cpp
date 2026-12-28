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

#include "Desktop/ComfyWorkflowDiagram.hpp"
#include "Graphics/Graphics2D/IRenderer2D.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace desktop {

using namespace gui;

namespace {

constexpr uint32_t kCanvas = 0xFF1E1E1E;
constexpr uint32_t kNodeBody = 0xFF2D2D2D;
constexpr uint32_t kNodeEdge = 0xFF151515;
constexpr uint32_t kField = 0xFF1B1B1B;
constexpr uint32_t kNoteBody = 0xFF3D3726;
constexpr uint32_t kNoteEdge = 0xFF6A6040;
constexpr uint32_t kNoteText = 0xFFE6D9A8;
constexpr uint32_t kNodeText = 0xFFEDEDED;
constexpr uint32_t kSelected = 0xFFFFD54F;
constexpr int32_t kGroupHeader = 24, kNodeHeader = 26, kRowHeight = 18;

uint32_t mix(uint32_t a, uint32_t b, uint32_t b_part_of_256) {
  const uint32_t a_part = 256 - b_part_of_256;
  uint32_t out = 0xFF000000u;
  out |= ((((a >> 16) & 0xFF) * a_part + ((b >> 16) & 0xFF) * b_part_of_256) >> 8) << 16;
  out |= ((((a >> 8) & 0xFF) * a_part + ((b >> 8) & 0xFF) * b_part_of_256) >> 8) << 8;
  out |= (((a & 0xFF) * a_part + (b & 0xFF) * b_part_of_256) >> 8);
  return out;
}

// The first `max` characters (not bytes) of text.
StringView first_chars(StringView text, uint64_t max) {
  uint64_t chars = 0, at = 0;
  while (at < text.size() && chars < max) {
    ++at;
    while (at < text.size() && (static_cast<uint8_t>(text[at]) & 0xC0) == 0x80) ++at;
    ++chars;
  }
  return text.first(at);
}

int32_t clamp_i32(int32_t v, int32_t low, int32_t high) { return v < low ? low : v > high ? high : v; }

}  // namespace

ComfyWorkflowDiagram::ComfyWorkflowDiagram(allocators::IAllocator& allocator)
    : Control(allocator), vscroll_(allocator, Orientation::Vertical), hscroll_(allocator, Orientation::Horizontal), inline_(allocator), inline_original_(allocator), changed_value_(allocator) {
  set_context_menu(nullptr);
  vscroll_.set_step(24);
  hscroll_.set_step(24);
  vscroll_.on_value_changed(Handler::immediate(&ComfyWorkflowDiagram::vertical_changed, this));
  hscroll_.on_value_changed(Handler::immediate(&ComfyWorkflowDiagram::horizontal_changed, this));
  inline_.on_changed(Handler::immediate(&ComfyWorkflowDiagram::inline_changed, this));
  inline_.lost_focus = &ComfyWorkflowDiagram::inline_lost;
  inline_.lost_self = this;
  inline_.set_max_length(65536);
  add(&vscroll_);
  add(&hscroll_);
  add(&inline_);
  vscroll_.set_visible(false);
  hscroll_.set_visible(false);
  inline_.set_visible(false);
}

void ComfyWorkflowDiagram::set_diagram(ai::ComfyDiagram* diagram) {
  UiGuard lock(this);
  finish_edit(true);
  diagram_ = diagram;
  selected_ = -1;
  scroll_x_ = scroll_y_ = 0;
  dragging_ = false;
  syncing_ = true;
  vscroll_.set_value(0);
  hscroll_.set_value(0);
  syncing_ = false;
  update_scroll_bars();
  invalidate();
}

int32_t ComfyWorkflowDiagram::max_scroll_x() const {
  const int32_t content = diagram_ ? diagram_->width : 0;
  return content > view_w_ ? content - view_w_ : 0;
}
int32_t ComfyWorkflowDiagram::max_scroll_y() const {
  const int32_t content = diagram_ ? diagram_->height : 0;
  return content > view_h_ ? content - view_h_ : 0;
}

void ComfyWorkflowDiagram::clamp_scroll() {
  scroll_x_ = clamp_i32(scroll_x_, 0, max_scroll_x());
  scroll_y_ = clamp_i32(scroll_y_, 0, max_scroll_y());
}

void ComfyWorkflowDiagram::sync_scroll_bars() {
  syncing_ = true;
  vscroll_.set_value(scroll_y_);
  hscroll_.set_value(scroll_x_);
  syncing_ = false;
}

void ComfyWorkflowDiagram::vertical_changed(void* self, Control&) {
  auto* d = static_cast<ComfyWorkflowDiagram*>(self);
  if (d->syncing_) return;
  d->finish_edit(true);
  d->scroll_y_ = d->vscroll_.value();
  d->clamp_scroll();
  d->invalidate();
}

void ComfyWorkflowDiagram::horizontal_changed(void* self, Control&) {
  auto* d = static_cast<ComfyWorkflowDiagram*>(self);
  if (d->syncing_) return;
  d->finish_edit(true);
  d->scroll_x_ = d->hscroll_.value();
  d->clamp_scroll();
  d->invalidate();
}

void ComfyWorkflowDiagram::update_scroll_bars() {
  const int32_t content_w = diagram_ ? diagram_->width : 0, content_h = diagram_ ? diagram_->height : 0;
  const int32_t w = static_cast<int32_t>(bounds_.width), h = static_cast<int32_t>(bounds_.height);
  const int32_t thick = ScrollBar::kThickness;
  bool v = false, hbar = false;
  int32_t vw = 0, vh = 0;
  for (int pass = 0; pass < 3; ++pass) {
    vw = w - 2 * kBorder - (v ? thick : 0);
    vh = h - 2 * kBorder - (hbar ? thick : 0);
    if (vw < 1) vw = 1;
    if (vh < 1) vh = 1;
    const bool need_v = content_h > vh, need_h = content_w > vw;
    if (need_v == v && need_h == hbar) break;
    v = need_v;
    hbar = need_h;
  }
  show_v_ = v, show_h_ = hbar;
  view_w_ = vw, view_h_ = vh;
  clamp_scroll();
  syncing_ = true;
  vscroll_.set_metrics(content_h, vh);
  vscroll_.set_value(scroll_y_);
  vscroll_.set_visible(show_v_);
  hscroll_.set_metrics(content_w, vw);
  hscroll_.set_value(scroll_x_);
  hscroll_.set_visible(show_h_);
  syncing_ = false;
}

void ComfyWorkflowDiagram::layout() {
  update_scroll_bars();
  const int32_t w = static_cast<int32_t>(bounds_.width), h = static_cast<int32_t>(bounds_.height);
  const int32_t thick = ScrollBar::kThickness;
  const int32_t vw = w - 2 * kBorder - (show_v_ ? thick : 0), vh = h - 2 * kBorder - (show_h_ ? thick : 0);
  place(vscroll_, {w - kBorder - thick, kBorder, static_cast<uint32_t>(thick), static_cast<uint32_t>(vh > 0 ? vh : 0)});
  place(hscroll_, {kBorder, h - kBorder - thick, static_cast<uint32_t>(vw > 0 ? vw : 0), static_cast<uint32_t>(thick)});
  if (editing()) place_inline();
  Control::layout();
}

Rect2D ComfyWorkflowDiagram::node_rect(uint32_t index) const {
  if (!diagram_ || index >= diagram_->nodes.count()) return Rect2D{};
  const ai::ComfyDiagramNode& n = diagram_->nodes[index];
  return {n.x - scroll_x_ + kBorder, n.y - scroll_y_ + kBorder, static_cast<uint32_t>(n.w), static_cast<uint32_t>(n.h)};
}

Rect2D ComfyWorkflowDiagram::row_rect(uint32_t node_index, uint32_t row_index) const {
  if (!diagram_ || node_index >= diagram_->nodes.count()) return Rect2D{};
  const ai::ComfyDiagramNode& n = diagram_->nodes[node_index];
  if (n.note || row_index >= n.row_count) return Rect2D{};
  const int32_t y = n.y - scroll_y_ + kBorder + kNodeHeader + 6 + static_cast<int32_t>(row_index) * kRowHeight;
  return {n.x - scroll_x_ + kBorder + 8, y, static_cast<uint32_t>(n.w - 16), 16};
}

int32_t ComfyWorkflowDiagram::node_at(int32_t x, int32_t y) const {
  if (!diagram_) return -1;
  const int32_t cx = x - kBorder + scroll_x_, cy = y - kBorder + scroll_y_;
  for (uint64_t i = diagram_->nodes.count(); i > 0; --i) {
    const ai::ComfyDiagramNode& n = diagram_->nodes[i - 1];
    if (cx >= n.x && cy >= n.y && cx < n.x + n.w && cy < n.y + n.h) return static_cast<int32_t>(i - 1);
  }
  return -1;
}

bool ComfyWorkflowDiagram::row_at(int32_t x, int32_t y, int32_t* node_index, uint32_t* row_index) const {
  if (!diagram_) return false;
  const int32_t cx = x - kBorder + scroll_x_, cy = y - kBorder + scroll_y_;
  for (uint64_t i = diagram_->nodes.count(); i > 0; --i) {
    const ai::ComfyDiagramNode& n = diagram_->nodes[i - 1];
    if (n.note || cx < n.x + 8 || cx >= n.x + n.w - 8 || cy < n.y || cy >= n.y + n.h) continue;
    const int32_t rel = cy - (n.y + kNodeHeader + 6);
    if (rel < 0) continue;
    const uint32_t row = static_cast<uint32_t>(rel / kRowHeight);
    if (row >= n.row_count || rel - static_cast<int32_t>(row) * kRowHeight > 16) continue;
    if (n.y + kNodeHeader + 6 + static_cast<int32_t>(row + 1) * kRowHeight > n.y + n.h - 2) continue;
    *node_index = static_cast<int32_t>(i - 1);
    *row_index = row;
    return true;
  }
  return false;
}

// ---- Editing a value in place ----------------------------------------------------------------------------------------

void ComfyWorkflowDiagram::place_inline() {
  if (!editing()) return;
  const Rect2D field = row_rect(static_cast<uint32_t>(edit_node_), edit_row_);
  place(inline_, {field.x, field.y - 2, field.width, 20});
}

void ComfyWorkflowDiagram::inline_changed(void* self, Control&) {
  auto* d = static_cast<ComfyWorkflowDiagram*>(self);
  if (d->setting_inline_ || !d->diagram_ || !d->editing()) return;
  const ai::ComfyDiagramNode& node = d->diagram_->nodes[static_cast<uint64_t>(d->edit_node_)];
  ai::ComfyDiagramRow& row = d->diagram_->rows[node.row_first + d->edit_row_];
  if (!row.value.assign(d->inline_.text())) return;
  d->changed_parameter_ = d->edit_parameter_;
  if (!d->changed_value_.assign(d->inline_.text())) return;
  d->invalidate();
  d->fire(d->edit_changed_handler_);
}

void ComfyWorkflowDiagram::inline_lost(void* self) {
  auto* d = static_cast<ComfyWorkflowDiagram*>(self);
  d->finish_edit(true);
}

bool ComfyWorkflowDiagram::begin_edit(uint32_t node_index, uint32_t row_index) {
  UiGuard lock(this);
  if (!diagram_ || node_index >= diagram_->nodes.count()) return false;
  if (editing()) finish_edit(true);
  if (selected_ != static_cast<int32_t>(node_index)) select_node(static_cast<int32_t>(node_index));
  const ai::ComfyDiagramNode& node = diagram_->nodes[node_index];
  if (node.note || row_index >= node.row_count) return false;
  const ai::ComfyDiagramRow& row = diagram_->rows[node.row_first + row_index];
  if (row.parameter < 0) return false;
  if (!inline_original_.assign(row.value)) return false;
  edit_node_ = static_cast<int32_t>(node_index), edit_row_ = row_index, edit_parameter_ = row.parameter;
  ensure_visible(edit_node_);
  setting_inline_ = true;
  (void)inline_.set_text(row.value.view());
  setting_inline_ = false;
  place_inline();
  inline_.set_visible(true);
  if (Window* win = window()) win->set_focus(&inline_);
  invalidate();
  fire(edit_started_handler_);
  return true;
}

void ComfyWorkflowDiagram::finish_edit(bool keep) {
  if (!editing()) return;
  ai::ComfyDiagramRow* row = nullptr;
  if (diagram_) {
    const ai::ComfyDiagramNode& node = diagram_->nodes[static_cast<uint64_t>(edit_node_)];
    if (edit_row_ < node.row_count) row = &diagram_->rows[node.row_first + edit_row_];
  }
  const int32_t parameter = edit_parameter_;
  edit_node_ = -1, edit_parameter_ = -1, edit_row_ = 0;
  inline_.set_visible(false);
  invalidate();
  if (!keep && row) {
    (void)row->value.assign(inline_original_.view());
    changed_parameter_ = parameter;
    if (changed_value_.assign(row->value.view())) fire(edit_changed_handler_);
  }
}

void ComfyWorkflowDiagram::ensure_visible(int32_t index) {
  if (!diagram_ || index < 0 || static_cast<uint64_t>(index) >= diagram_->nodes.count()) return;
  const ai::ComfyDiagramNode& n = diagram_->nodes[static_cast<uint64_t>(index)];
  const int32_t margin = 16;
  if (n.x - margin < scroll_x_) scroll_x_ = n.x - margin;
  else if (n.x + n.w + margin > scroll_x_ + view_w_) scroll_x_ = n.x + n.w + margin - view_w_;
  if (n.y - margin < scroll_y_) scroll_y_ = n.y - margin;
  else if (n.y + n.h + margin > scroll_y_ + view_h_) scroll_y_ = n.y + n.h + margin - view_h_;
  clamp_scroll();
  sync_scroll_bars();
}

bool ComfyWorkflowDiagram::select_node(int32_t index) {
  UiGuard lock(this);
  if (index < 0 || !diagram_ || static_cast<uint64_t>(index) >= diagram_->nodes.count()) index = -1;
  if (selected_ == index) return true;
  selected_ = index;
  ensure_visible(index);
  invalidate();
  fire(selection_handler_);
  return true;
}

bool ComfyWorkflowDiagram::move_selection(int32_t dx, int32_t dy) {
  if (!diagram_ || diagram_->nodes.count() == 0) return false;
  if (selected_ < 0 || static_cast<uint64_t>(selected_) >= diagram_->nodes.count()) return select_node(0);
  const ai::ComfyDiagramNode& from = diagram_->nodes[static_cast<uint64_t>(selected_)];
  const double fx = from.x + from.w / 2.0, fy = from.y + from.h / 2.0;
  int32_t best = -1;
  double best_score = 0;
  for (uint64_t i = 0; i < diagram_->nodes.count(); ++i) {
    if (static_cast<int32_t>(i) == selected_) continue;
    const ai::ComfyDiagramNode& n = diagram_->nodes[i];
    const double nx = n.x + n.w / 2.0, ny = n.y + n.h / 2.0;
    const double along = dx != 0 ? (nx - fx) * dx : (ny - fy) * dy;
    const double across = dx != 0 ? ny - fy : nx - fx;
    if (along <= 1) continue;
    const double score = along + (across < 0 ? -across : across) * 2.5;
    if (best < 0 || score < best_score) best = static_cast<int32_t>(i), best_score = score;
  }
  if (best < 0) return false;
  return select_node(best);
}

// ---- Painting -------------------------------------------------------------------------------------------------------

void ComfyWorkflowDiagram::paint(Painter& painter) {
  const Rect2D all{0, 0, bounds_.width, bounds_.height};
  painter.fill(all, kCanvas);
  painter.bevel(all, true);
  if (!diagram_) return;
  const Rect2D view{kBorder, kBorder, static_cast<uint32_t>(view_w_), static_cast<uint32_t>(view_h_)};
  if (view.width == 0 || view.height == 0) return;
  painter.push_frame(view);
  const int32_t ox = painter.origin_x(), oy = painter.origin_y();
  graphics::IRenderer2D& g = painter.renderer();
  const auto round_fill = [&](int32_t x, int32_t y, int32_t w, int32_t h, float radius, uint32_t color) {
    g.fill_rounded_rect({x + ox, y + oy, static_cast<uint32_t>(w > 0 ? w : 0), static_cast<uint32_t>(h > 0 ? h : 0)}, graphics::CornerRadii::uniform(radius), color);
  };
  const auto round_outline = [&](int32_t x, int32_t y, int32_t w, int32_t h, float radius, uint32_t color, uint32_t width) {
    g.stroke_rounded_rect({x + ox, y + oy, static_cast<uint32_t>(w > 0 ? w : 0), static_cast<uint32_t>(h > 0 ? h : 0)}, graphics::CornerRadii::uniform(radius),
                          graphics::EdgeWidths::uniform(width), color);
  };
  const auto top_round_fill = [&](int32_t x, int32_t y, int32_t w, int32_t h, float radius, uint32_t color) {
    graphics::CornerRadii r;
    r.tl_x = r.tl_y = r.tr_x = r.tr_y = radius;
    g.fill_rounded_rect({x + ox, y + oy, static_cast<uint32_t>(w > 0 ? w : 0), static_cast<uint32_t>(h > 0 ? h : 0)}, r, color);
  };

  // Groups are behind everything else.
  for (const ai::ComfyDiagramGroup& group : diagram_->groups) {
    const int32_t x = group.x - scroll_x_, y = group.y - scroll_y_;
    if (x + group.w < 0 || y + group.h < 0 || x > view_w_ || y > view_h_) continue;
    round_fill(x, y, group.w, group.h, 6, mix(group.color, kCanvas, 170));
    top_round_fill(x, y, group.w, kGroupHeader, 6, group.color);
    painter.fill({x, y + kGroupHeader - 1, static_cast<uint32_t>(group.w), 1}, mix(group.color, 0xFFFFFFFF, 50));
    painter.outline({x, y, static_cast<uint32_t>(group.w), static_cast<uint32_t>(group.h)}, mix(group.color, kCanvas, 64));
    const int32_t max_chars = (group.w - 16) / Painter::kGlyphWidth;
    if (max_chars > 0) painter.text(x + 8, y + 4, first_chars(group.title.view(), static_cast<uint64_t>(max_chars)), 0xFFFFFFFF);
  }

  // Wires: a curve that leaves and enters each node sideways.
  for (const ai::ComfyDiagramLink& link : diagram_->links) {
    const int32_t x1 = link.x1 - scroll_x_, y1 = link.y1 - scroll_y_, x2 = link.x2 - scroll_x_, y2 = link.y2 - scroll_y_;
    const int32_t dx = x2 - x1;
    const double bend = (dx < 0 ? -dx : dx) / 2.0 > 40 ? (dx < 0 ? -dx : dx) / 2.0 : 40;
    const double c1x = x1 + bend, c2x = x2 - bend;
    int32_t px = x1, py = y1;
    constexpr int32_t kSteps = 24;
    for (int32_t step = 1; step <= kSteps; ++step) {
      const double t = step / static_cast<double>(kSteps), u = 1 - t;
      const double x = u * u * u * x1 + 3 * u * u * t * c1x + 3 * u * t * t * c2x + t * t * t * x2;
      const double y = u * u * u * y1 + 3 * u * u * t * y1 + 3 * u * t * t * y2 + t * t * t * y2;
      const int32_t ix = static_cast<int32_t>(x + (x < 0 ? -0.5 : 0.5)), iy = static_cast<int32_t>(y + (y < 0 ? -0.5 : 0.5));
      painter.line(px, py, ix, iy, link.color);
      painter.line(px, py + 1, ix, iy + 1, mix(link.color, kCanvas, 110));
      px = ix, py = iy;
    }
    g.fill_circle(x1 + ox, y1 + oy, 3, link.color);
    g.fill_circle(x2 + ox, y2 + oy, 3, link.color);
  }

  // Nodes.
  for (uint64_t i = 0; i < diagram_->nodes.count(); ++i) {
    const ai::ComfyDiagramNode& node = diagram_->nodes[i];
    const int32_t x = node.x - scroll_x_, y = node.y - scroll_y_;
    if (x + node.w < 0 || y + node.h < 0 || x > view_w_ || y > view_h_) continue;
    if (node.note) {
      round_fill(x, y, node.w, node.h, 6, kNoteBody);
      round_outline(x, y, node.w, node.h, 6, kNoteEdge, 1);
      const StringView text = node.row_count > 0 ? diagram_->rows[node.row_first].value.view() : StringView();
      const int32_t per_line = (node.w - 16) / Painter::kGlyphWidth;
      if (per_line > 0) {
        int32_t line = 0;
        StringView rest = text;
        while (!rest.empty() && line < 5 && 8 + line * 16 + 16 <= node.h) {
          const uint64_t cut = rest.find('\n');
          const StringView part = cut == StringView::npos ? rest : rest.first(cut);
          painter.text(x + 8, y + 8 + line * 16, first_chars(part.trimmed(), static_cast<uint64_t>(per_line)), kNoteText);
          if (cut == StringView::npos) break;
          rest = rest.without_prefix(cut + 1);
          ++line;
        }
      }
    } else {
      round_fill(x, y, node.w, node.h, 6, kNodeBody);
      top_round_fill(x, y, node.w, kNodeHeader, 6, node.color);
      round_outline(x, y, node.w, node.h, 6, kNodeEdge, 1);
      const int32_t title_chars = (node.w - 16) / Painter::kGlyphWidth;
      if (title_chars > 0) painter.text(x + 8, y + 5, first_chars(node.title.view(), static_cast<uint64_t>(title_chars)), kNodeText);
      int32_t row_y = y + kNodeHeader + 6;
      for (uint32_t r = 0; r < node.row_count; ++r) {
        const ai::ComfyDiagramRow& row = diagram_->rows[node.row_first + r];
        if (row_y + kRowHeight > y + node.h - 2) break;
        const int32_t field_x = x + 8, field_w = node.w - 16;
        round_fill(field_x, row_y, field_w, 16, 3, kField);
        const int32_t chars = (field_w - 8) / Painter::kGlyphWidth;
        if (chars > 0) {
          if (row.name.empty()) {
            painter.text(field_x + 4, row_y, first_chars(row.value.view(), static_cast<uint64_t>(chars)), kNodeText);
          } else {
            const int32_t name_chars = chars / 2;
            const int32_t value_chars = chars - name_chars;
            painter.text(field_x + 4, row_y, first_chars(row.name.view(), static_cast<uint64_t>(name_chars)), 0xFFB8B8C0);
            const StringView value = first_chars(row.value.view(), static_cast<uint64_t>(value_chars));
            painter.text(field_x + field_w - 4 - Painter::text_width(value), row_y, value, kNodeText);
          }
        }
        row_y += kRowHeight;
      }
    }
    if (static_cast<int32_t>(i) == selected_) round_outline(x - 1, y - 1, node.w + 2, node.h + 2, 7, kSelected, 2);
  }

  if (diagram_->nodes.count() == 0) painter.text(14, 14, "This workflow has no nodes to show.", 0xFFBDBDBD);
  painter.pop_frame();
}

// ---- Input ---------------------------------------------------------------------------------------------------------

void ComfyWorkflowDiagram::on_mouse_down(const MouseArgs& args) {
  if (args.button != MouseButton::Left) return;
  UiGuard lock(this);
  int32_t row_node = -1;
  uint32_t row_index = 0;
  if (row_at(args.x, args.y, &row_node, &row_index)) {
    (void)select_node(row_node);
    (void)begin_edit(static_cast<uint32_t>(row_node), row_index);
    return;
  }
  const int32_t hit = node_at(args.x, args.y);
  if (hit >= 0) {
    (void)select_node(hit);
    return;
  }
  if (selected_ >= 0) (void)select_node(-1);
  dragging_ = true;
  drag_x_ = args.x, drag_y_ = args.y;
  drag_scroll_x_ = scroll_x_, drag_scroll_y_ = scroll_y_;
}

void ComfyWorkflowDiagram::on_mouse_move(const MouseArgs& args) {
  if (!dragging_) return;
  UiGuard lock(this);
  scroll_x_ = drag_scroll_x_ - (args.x - drag_x_);
  scroll_y_ = drag_scroll_y_ - (args.y - drag_y_);
  clamp_scroll();
  sync_scroll_bars();
  invalidate();
}

void ComfyWorkflowDiagram::on_mouse_up(const MouseArgs& args) {
  if (!dragging_ || args.button != MouseButton::Left) return;
  dragging_ = false;
  invalidate();
}

void ComfyWorkflowDiagram::on_mouse_wheel(const MouseArgs& args) {
  if (args.wheel == 0) return;
  UiGuard lock(this);
  finish_edit(true);
  scroll_y_ -= args.wheel > 0 ? kWheelStep : -kWheelStep;
  clamp_scroll();
  sync_scroll_bars();
  invalidate();
}

void ComfyWorkflowDiagram::on_mouse_wheel_x(const MouseArgs& args) {
  if (args.wheel_x == 0) return;
  UiGuard lock(this);
  finish_edit(true);
  scroll_x_ += args.wheel_x > 0 ? kWheelStep : -kWheelStep;
  clamp_scroll();
  sync_scroll_bars();
  invalidate();
}

bool ComfyWorkflowDiagram::on_key(const KeyArgs& args) {
  using namespace hardware;
  if ((args.modifiers & (modifier::kControl | modifier::kLeftAlt | modifier::kRightAlt)) != 0) return false;
  if (editing() && (args.usage == key::kEnter || args.usage == key::kEscape)) {
    const bool keep = args.usage == key::kEnter;
    finish_edit(keep);
    if (Window* win = window()) win->set_focus(this);
    return true;
  }
  switch (args.usage) {
    case key::kEnter: {
      if (!diagram_ || selected_ < 0 || static_cast<uint64_t>(selected_) >= diagram_->nodes.count()) return false;
      const ai::ComfyDiagramNode& node = diagram_->nodes[static_cast<uint64_t>(selected_)];
      for (uint32_t r = 0; r < node.row_count; ++r)
        if (diagram_->rows[node.row_first + r].parameter >= 0) return begin_edit(static_cast<uint32_t>(selected_), r);
      return false;
    }
    case key::kLeft: return move_selection(-1, 0);
    case key::kRight: return move_selection(1, 0);
    case key::kUp: return move_selection(0, -1);
    case key::kDown: return move_selection(0, 1);
    case key::kPageUp: {
      UiGuard lock(this);
      scroll_y_ -= view_h_ > kWheelStep ? view_h_ - kWheelStep : kWheelStep;
      clamp_scroll();
      sync_scroll_bars();
      invalidate();
      return true;
    }
    case key::kPageDown: {
      UiGuard lock(this);
      scroll_y_ += view_h_ > kWheelStep ? view_h_ - kWheelStep : kWheelStep;
      clamp_scroll();
      sync_scroll_bars();
      invalidate();
      return true;
    }
    default: return false;
  }
}

CursorShape ComfyWorkflowDiagram::cursor_shape(int32_t x, int32_t y) const {
  if (dragging_) return CursorShape::Move;
  int32_t node = -1;
  uint32_t row = 0;
  if (row_at(x, y, &node, &row)) return CursorShape::IBeam;
  return node_at(x, y) >= 0 ? CursorShape::Arrow : CursorShape::Move;
}

void ComfyWorkflowDiagram::describe(ControlDescription* out) const {
  out->is("workflow diagram");
  if (diagram_ && selected_ >= 0 && static_cast<uint64_t>(selected_) < diagram_->nodes.count()) out->holds(diagram_->nodes[static_cast<uint64_t>(selected_)].label.view());
}

}  // namespace desktop
