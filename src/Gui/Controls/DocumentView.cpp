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

#include "Gui/Controls/DocumentView.hpp"

#include "Gui/ClipboardText.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Proofing/ProofingService.hpp"
#include "WordProcessor/PdfExport.hpp"

namespace gui {

using wordprocessor::EditKind;
using wordprocessor::ListKind;
namespace text_mask = wordprocessor::text_mask;
namespace paragraph_mask = wordprocessor::paragraph_mask;

namespace {

constexpr int32_t kWheelStep = 48, kCaretMargin = 4;

// The parts of `from` that `mask` names, put into `to`.
void merge_style(wordprocessor::TextStyle* to, uint32_t mask, const wordprocessor::TextStyle& from) {
  using wordprocessor::TextStyle;
  if (mask & text_mask::kFamily) to->family = from.family;
  if (mask & text_mask::kSize) to->size = from.size < TextStyle::kMinSize ? TextStyle::kMinSize : from.size > TextStyle::kMaxSize ? TextStyle::kMaxSize : from.size;
  if (mask & text_mask::kColor) to->color = from.color;
  constexpr struct {
    uint32_t mask;
    uint8_t flag;
  } flags[] = {{text_mask::kBold, TextStyle::kBold}, {text_mask::kItalic, TextStyle::kItalic}, {text_mask::kUnderline, TextStyle::kUnderline}, {text_mask::kStrike, TextStyle::kStrike}};
  for (const auto& entry : flags)
    if (mask & entry.mask) to->flags = static_cast<uint8_t>((to->flags & ~entry.flag) | (from.flags & entry.flag));
}

const proofing::Proofreader* proofreader() {
  proofing::ProofingService* service = proofing::service();
  return service ? service->default_proofreader() : nullptr;
}

}  // namespace

DocumentView::DocumentView(allocators::IAllocator& allocator, font::FontSet& fonts)
    : Control(allocator),
      document_(allocator),
      measurer_(allocator, fonts),
      layout_(allocator),
      print_layout_(allocator),
      painter_(allocator, measurer_),
      vscroll_(allocator, Orientation::Vertical),
      hscroll_(allocator, Orientation::Horizontal),
      clip_(allocator),
      clip_text_(allocator),
      clipboard_fallback_(allocator),
      proofs_(allocator),
      issues_(allocator),
      ignored_(allocator),
      context_(allocator),
      offered_(allocator),
      suggestions_(allocator) {
  vscroll_.on_value_changed(Handler::immediate(&DocumentView::scrolled, this));
  hscroll_.on_value_changed(Handler::immediate(&DocumentView::scrolled, this));
  vscroll_.set_step(kWheelStep);
  hscroll_.set_step(kWheelStep);
  add(&vscroll_);
  add(&hscroll_);
  hscroll_.set_visible(false);
  context_.on_opening(Handler::immediate(&DocumentView::opening, this));
  set_context_menu(&context_);
}

// --- The document -----------------------------------------------------------------------------------------------------------------------

bool DocumentView::sync() {
  // (a document that could not even be made empty when memory ran out is made now)
  if (document_.paragraph_count() == 0 && document_.reset() != Status::Ok) [[unlikely]] return false;
  return layout_.update(document_, measurer_);
}

void DocumentView::loaded() {
  caret_ = anchor_ = Position();
  wanted_x_ = -1;
  has_pending_ = false;
  scroll_x_ = scroll_y_ = 0;
  layout_.forget();
  print_layout_.forget();
  forget_proofs();
  (void)ignored_.clear();
  (void)sync();
  update_scroll_bars();
  invalidate();
  fire(moved_);
}

DocumentView::Status DocumentView::new_document() {
  UiGuard lock(this);
  const Status status = document_.reset();
  loaded();
  return status;
}

DocumentView::Status DocumentView::load(ConstByteView data, wordprocessor::FileFormat format) {
  UiGuard lock(this);
  const Status status = wordprocessor::read_document(data, format, &document_);
  loaded();
  return status;
}

DocumentView::Status DocumentView::load(bool (*fill)(void* context, wordprocessor::Document* document), void* context) {
  UiGuard lock(this);
  Status status = document_.reset();
  if (status == Status::Ok && !fill(context, &document_)) [[unlikely]] {
    (void)document_.reset();
    status = Status::OutOfMemory;
  }
  document_.mark_saved();
  loaded();
  return status;
}

DocumentView::Status DocumentView::save(wordprocessor::FileFormat format, ByteBuffer* out) const {
  UiGuard lock(this);
  return wordprocessor::write_document(document_, format, out);
}

void DocumentView::mark_saved() {
  UiGuard lock(this);
  document_.mark_saved();
  document_.break_typing();
}

void DocumentView::fail(Status status) {
  last_failure_ = status;
  fire(failed_);
}

void DocumentView::after_change() {
  caret_ = document_.clamp(caret_);
  anchor_ = document_.clamp(anchor_);
  wanted_x_ = -1;
  has_pending_ = false;
  (void)sync();
  ensure_caret_visible();
  invalidate();
  fire(changed_);
  fire(moved_);
}

bool DocumentView::edit(Range range, StringView text, EditKind kind) {
  if (!sync()) [[unlikely]] {
    fail(Status::OutOfMemory);
    return false;
  }
  Position end;
  const Status status = document_.replace(range, text, has_pending_ ? &pending_style_ : nullptr, kind, &end);
  if (status != Status::Ok) [[unlikely]] {
    fail(status);
    return false;
  }
  caret_ = anchor_ = end;
  after_change();
  return true;
}

// --- The caret ----------------------------------------------------------------------------------------------------------------------------

void DocumentView::move_caret(Position position, bool extend, bool keep_column) {
  caret_ = document_.clamp(position);
  if (!extend) anchor_ = caret_;
  if (!keep_column) wanted_x_ = -1;
  has_pending_ = false;
  document_.break_typing();
  ensure_caret_visible();
  invalidate();
  fire(moved_);
}

void DocumentView::select(Range range) {
  UiGuard lock(this);
  if (!sync()) return;
  anchor_ = document_.clamp(range.start);
  move_caret(range.end, true);
}

void DocumentView::select_all() {
  UiGuard lock(this);
  if (!sync()) return;
  anchor_ = document_.start();
  move_caret(document_.end(), true);
}

uint32_t DocumentView::caret_page() const {
  UiGuard lock(this);
  return layout_.line_count() ? layout_.placed(layout_.line_of(caret_)).page : 0;
}

void DocumentView::move_vertically(int32_t lines, bool extend) {
  if (layout_.line_count() == 0) return;
  const uint32_t index = layout_.line_of(caret_);
  const int32_t x = wanted_x_ >= 0 ? wanted_x_ : layout_.x_of(layout_.placed(index), caret_.offset);
  const int64_t target = int64_t{index} + lines;
  if (target < 0) move_caret(document_.start(), extend, true);
  else if (target >= layout_.line_count()) move_caret(document_.end(), extend, true);
  else move_caret(layout_.position_on_line(static_cast<uint32_t>(target), x), extend, true);
  wanted_x_ = x;
}

DocumentView::Position DocumentView::position_in_document(int32_t x_in_page, int32_t y) const {
  if (layout_.line_count() == 0) return Position();
  const int32_t stride = layout_.page_height() + kPageGap;
  int64_t page = y <= kPageGap ? 0 : (int64_t{y} - kPageGap) / stride;
  const int64_t last = int64_t{layout_.page_count()} - 1;
  page = page > last ? last : page;
  return layout_.hit(static_cast<uint32_t>(page), x_in_page, y - page_top(static_cast<uint32_t>(page)));
}

void DocumentView::move_by_page(int32_t direction, bool extend) {
  if (layout_.line_count() == 0) return;
  const wordprocessor::DocumentLayout::Caret at = layout_.caret(caret_);
  const uint32_t index = layout_.line_of(caret_);
  const int32_t x = wanted_x_ >= 0 ? wanted_x_ : layout_.x_of(layout_.placed(index), caret_.offset);
  const int32_t screen = static_cast<int32_t>(body_rect().height) - at.height;
  const int64_t y = int64_t{page_top(at.page)} + at.y + int64_t{direction} * (screen > at.height ? screen : at.height);
  const int32_t clamped = static_cast<int32_t>(y < 0 ? 0 : y > total_height() ? total_height() : y);
  // (the line there, then the place on it nearest to where the caret was aimed)
  const Position near = position_in_document(layout_.content_left(), clamped + 1);
  Position target = layout_.position_on_line(layout_.line_of(near), x);
  if (y < 0) target = document_.start();
  if (y > total_height()) target = document_.end();
  move_caret(target, extend, true);
  wanted_x_ = x;
}

// --- Geometry ----------------------------------------------------------------------------------------------------------------------------

Rect2D DocumentView::body_rect() const {
  const int32_t w = static_cast<int32_t>(bounds_.width) - 2 * kBorder - ScrollBar::kThickness;
  const int32_t h = static_cast<int32_t>(bounds_.height) - 2 * kBorder - (show_h_ ? ScrollBar::kThickness : 0);
  return {kBorder, kBorder, static_cast<uint32_t>(w > 0 ? w : 0), static_cast<uint32_t>(h > 0 ? h : 0)};
}

int32_t DocumentView::total_height() const { return kPageGap + static_cast<int32_t>(layout_.page_count() ? layout_.page_count() : 1) * (layout_.page_height() + kPageGap); }
int32_t DocumentView::total_width() const { return layout_.page_width() + 2 * kPageGap; }
int32_t DocumentView::page_top(uint32_t page) const { return kPageGap + static_cast<int32_t>(page) * (layout_.page_height() + kPageGap); }

int32_t DocumentView::page_x() const {
  const int32_t width = static_cast<int32_t>(body_rect().width);
  return width > total_width() ? (width - layout_.page_width()) / 2 : kPageGap - scroll_x_;
}

DocumentView::Position DocumentView::position_at(int32_t x, int32_t y) const {
  const Rect2D body = body_rect();
  return position_in_document(x - body.x - page_x(), y - body.y + scroll_y_);
}

Rect2D DocumentView::caret_rect() const {
  if (layout_.line_count() == 0) return Rect2D();
  const Rect2D body = body_rect();
  const wordprocessor::DocumentLayout::Caret at = layout_.caret(caret_);
  return {body.x + page_x() + at.x, body.y + page_top(at.page) - scroll_y_ + at.y, layout_.zoom() >= 150 ? 2u : 1u, static_cast<uint32_t>(at.height)};
}

void DocumentView::update_scroll_bars() {
  const int32_t full_w = static_cast<int32_t>(bounds_.width) - 2 * kBorder - ScrollBar::kThickness;
  show_h_ = total_width() > full_w && full_w > 0;
  const Rect2D body = body_rect();
  const int32_t page_h = static_cast<int32_t>(body.height) > 0 ? static_cast<int32_t>(body.height) : 1;
  const int32_t page_w = static_cast<int32_t>(body.width) > 0 ? static_cast<int32_t>(body.width) : 1;
  const int32_t max_y = total_height() > page_h ? total_height() - page_h : 0;
  const int32_t max_x = show_h_ && total_width() > page_w ? total_width() - page_w : 0;
  scroll_y_ = scroll_y_ < 0 ? 0 : scroll_y_ > max_y ? max_y : scroll_y_;
  scroll_x_ = scroll_x_ < 0 ? 0 : scroll_x_ > max_x ? max_x : scroll_x_;
  syncing_ = true;
  vscroll_.set_metrics(total_height(), page_h);
  vscroll_.set_value(scroll_y_);
  hscroll_.set_metrics(total_width(), page_w);
  hscroll_.set_value(scroll_x_);
  syncing_ = false;
  if (hscroll_.visible() != show_h_) hscroll_.set_visible(show_h_);
}

void DocumentView::ensure_caret_visible() {
  update_scroll_bars();
  if (layout_.line_count() == 0) return;
  const Rect2D body = body_rect();
  const wordprocessor::DocumentLayout::Caret at = layout_.caret(caret_);
  const int32_t top = page_top(at.page) + at.y, bottom = top + at.height;
  if (top - kCaretMargin < scroll_y_) scroll_y_ = top - kCaretMargin;
  else if (bottom + kCaretMargin > scroll_y_ + static_cast<int32_t>(body.height)) scroll_y_ = bottom + kCaretMargin - static_cast<int32_t>(body.height);
  if (show_h_) {
    const int32_t x = kPageGap + at.x;
    if (x - 2 * kCaretMargin < scroll_x_) scroll_x_ = x - 2 * kCaretMargin;
    else if (x + 2 * kCaretMargin > scroll_x_ + static_cast<int32_t>(body.width)) scroll_x_ = x + 2 * kCaretMargin - static_cast<int32_t>(body.width);
  }
  update_scroll_bars();
}

void DocumentView::scrolled(void* self, Control&) {
  auto* view = static_cast<DocumentView*>(self);
  if (view->syncing_) return;
  view->scroll_y_ = view->vscroll_.value();
  view->scroll_x_ = view->hscroll_.value();
  view->invalidate();
}

void DocumentView::fit_sheet() {
  constexpr int32_t kSheetMargin = 8;
  const int32_t w = static_cast<int32_t>(bounds_.width) - 2 * kBorder - ScrollBar::kThickness - 2 * kPageGap;
  const int32_t h = static_cast<int32_t>(bounds_.height) - 2 * kBorder - 2 * kPageGap;
  const auto twips = [&](int32_t pixels) { return static_cast<uint32_t>(uint64_t{static_cast<uint32_t>(pixels > 1 ? pixels : 1)} * 1500 / layout_.zoom()); };
  wordprocessor::PageSetup page;
  page.width = twips(w);
  page.height = twips(h);
  page.margin_left = page.margin_right = page.margin_top = page.margin_bottom = twips(kSheetMargin);
  layout_.set_page(page);   // (which keeps it within what a sheet can be)
}

void DocumentView::layout() {
  if (fit_sheet_) fit_sheet();
  (void)sync();
  update_scroll_bars();
  const int32_t w = static_cast<int32_t>(bounds_.width), h = static_cast<int32_t>(bounds_.height);
  const int32_t thick = ScrollBar::kThickness;
  const int32_t vh = h - 2 * kBorder - (show_h_ ? thick : 0), hw = w - 2 * kBorder - thick;
  vscroll_.set_bounds({w - kBorder - thick, kBorder, static_cast<uint32_t>(thick), static_cast<uint32_t>(vh > 0 ? vh : 0)});
  hscroll_.set_bounds({kBorder, h - kBorder - thick, static_cast<uint32_t>(hw > 0 ? hw : 0), static_cast<uint32_t>(thick)});
  Control::layout();
}

void DocumentView::set_zoom(uint32_t percent) {
  UiGuard lock(this);
  layout_.set_zoom(percent);
  (void)sync();
  ensure_caret_visible();
  invalidate();
  fire(moved_);
}

// --- Painting ---------------------------------------------------------------------------------------------------------------------------

void DocumentView::paint(Painter& painter) {
  const Theme& t = painter.theme();
  const Rect2D all{0, 0, bounds_.width, bounds_.height};
  painter.fill(all, t.shadow);   // the desk the pages lie on
  painter.bevel(all, true);
  if (show_h_)
    painter.fill({static_cast<int32_t>(bounds_.width) - kBorder - ScrollBar::kThickness, static_cast<int32_t>(bounds_.height) - kBorder - ScrollBar::kThickness,
                  static_cast<uint32_t>(ScrollBar::kThickness), static_cast<uint32_t>(ScrollBar::kThickness)}, t.face);
  if (!sync()) [[unlikely]] return;
  const Rect2D body = body_rect();
  painter.push_frame(body);
  if (!painter.clip_empty()) {
    const Rect2D clip = painter.clip_rect();
    const int32_t clip_top = clip.y, clip_bottom = clip.y + static_cast<int32_t>(clip.height);
    const int32_t origin_x = painter.origin_x(), origin_y = painter.origin_y();
    const int32_t left = page_x(), page_w = layout_.page_width(), page_h = layout_.page_height();
    const int32_t stride = page_h + kPageGap, height = static_cast<int32_t>(body.height);
    wordprocessor::PagePainter::Selection selection;
    selection.range = this->selection();
    selection.color = focused() ? t.selection : t.dark;
    selection.text_color = t.selection_text;
    const uint32_t first_page = scroll_y_ > kPageGap ? static_cast<uint32_t>((scroll_y_ - kPageGap) / stride) : 0;
    for (uint32_t page = first_page; page < layout_.page_count(); ++page) {
      const int32_t top = page_top(page) - scroll_y_;
      if (top >= height) break;
      painter.fill({left, top, static_cast<uint32_t>(page_w), static_cast<uint32_t>(page_h)}, kPaper);
      painter.outline({left - 1, top - 1, static_cast<uint32_t>(page_w + 2), static_cast<uint32_t>(page_h + 2)}, t.dark);
      painter_.paint(painter.renderer(), document_, layout_, page, origin_x + left, origin_y + top, clip_top, clip_bottom, selection);

      // What the proofreader found, under the lines on screen.
      if (!spelling_ && !grammar_) continue;
      const int32_t text_left = left + layout_.content_left(), text_top = top + layout_.content_top();
      const uint32_t end = layout_.first_line_of_page(page + 1);
      for (uint32_t index = layout_.first_line_of_page(page); index < end; ++index) {
        const wordprocessor::PlacedLine& placed = layout_.placed(index);
        const wordprocessor::Line& line = layout_.line(placed);
        const int32_t line_top = text_top + placed.y;
        if (line_top + line.height <= 0 || line_top >= height) continue;
        const Proof* proof = proof_of(placed.paragraph);
        if (!proof) continue;
        for (const Mark& mark : proof->marks.view()) {
          if (mark.end <= line.start || mark.start >= line.end) continue;
          // (the word still being typed is not called wrong until the caret leaves it)
          const bool being_typed = mark.kind == proofing::IssueKind::Spelling && !has_selection() && caret_.paragraph == placed.paragraph && caret_.offset == mark.end;
          if (being_typed) continue;
          const int32_t x0 = text_left + layout_.x_of(placed, mark.start > line.start ? mark.start : line.start) / 64;
          const int32_t x1 = text_left + layout_.x_of(placed, mark.end < line.end ? mark.end : line.end) / 64;
          const uint32_t color = mark.kind == proofing::IssueKind::Spelling ? t.error : t.information;
          const int32_t base = line_top + line.baseline + 2;
          // Spelling gets a wavy line and grammar a dashed one: the two differ in shape, not only in colour.
          if (mark.kind == proofing::IssueKind::Spelling) {
            for (int32_t x = x0; x < x1; x += 2) painter.fill({x, base + ((x >> 1) & 1), 2, 1}, color);
          } else {
            for (int32_t x = x0; x < x1; x += 6) painter.fill({x, base, static_cast<uint32_t>(x1 - x < 4 ? x1 - x : 4), 2}, color);
          }
        }
      }
    }
    if (focused() && enabled() && caret_visible()) {
      Rect2D caret = caret_rect();
      caret.x -= body.x;
      caret.y -= body.y;
      painter.fill(caret, kInk);
    }
  }
  painter.pop_frame();
}

// --- Proofing ---------------------------------------------------------------------------------------------------------------------------

const DocumentView::Proof* DocumentView::proof_of(uint32_t paragraph) {
  if ((!spelling_ && !grammar_) || paragraph >= document_.paragraph_count()) return nullptr;
  const wordprocessor::Paragraph& para = document_.paragraph(paragraph);
  if (para.size() == 0 || para.size() > kMaxProofedBytes) return nullptr;
  for (const UniquePointer<Proof>& proof : proofs_.view())
    if (proof->revision == para.revision()) return proof.get();
  const proofing::Proofreader* reader = proofreader();
  if (!reader) return nullptr;
  proofing::ProofOptions options;
  options.spelling = spelling_;
  options.grammar = grammar_;
  options.spell.also_accept = &ignored_;
  if (reader->check(para.text(), options, &issues_) != proofing::Status::Ok) [[unlikely]] return nullptr;
  UniquePointer<Proof> made = UniquePointer<Proof>::make(allocator(), allocator());
  if (!made || !made->marks.reserve(issues_.count())) [[unlikely]] return nullptr;
  made->revision = para.revision();
  for (const proofing::Issue& issue : issues_) {
    if (issue.range.end() > para.size()) continue;
    (void)made->marks.push_back(Mark{issue.range.start, issue.range.end(), issue.kind});
  }
  const Proof* result = made.get();
  if (proofs_.count() < kMaxProofs) {
    if (!proofs_.push_back(static_cast<UniquePointer<Proof>&&>(made))) [[unlikely]] return nullptr;
  } else {
    // (the oldest goes: a paragraph scrolled back to is checked again)
    proofs_[next_proof_] = static_cast<UniquePointer<Proof>&&>(made);
    next_proof_ = (next_proof_ + 1) % kMaxProofs;
  }
  return result;
}

bool DocumentView::mark_at(Position position, Mark* out) {
  const Proof* proof = proof_of(position.paragraph);
  if (!proof) return false;
  for (const Mark& mark : proof->marks.view()) {
    if (position.offset < mark.start || position.offset > mark.end) continue;
    *out = mark;
    return true;
  }
  return false;
}

void DocumentView::set_proofing(bool spelling, bool grammar) {
  UiGuard lock(this);
  spelling_ = spelling;
  grammar_ = grammar;
  forget_proofs();
  invalidate();
}

uint32_t DocumentView::issue_count(uint32_t paragraph) {
  UiGuard lock(this);
  if (!sync()) return 0;
  const Proof* proof = proof_of(paragraph);
  return proof ? static_cast<uint32_t>(proof->marks.count()) : 0;
}

// --- The context menu -------------------------------------------------------------------------------------------------------------------

// A right click outside the selection moves the caret there first, as a click does.
void DocumentView::prepare_context_menu(int32_t x, int32_t y) {
  if (x < 0 || y < 0 || !sync()) return;
  const Position at = position_at(x, y);
  const Range selected = selection();
  if (!has_selection() || at < selected.start || selected.end < at) move_caret(at, false);
}

void DocumentView::opening(void* self, Control&) { static_cast<DocumentView*>(self)->build_context_menu(); }

void DocumentView::build_context_menu() {
  Menu& menu = context_.menu();
  for (MenuItem* item : offered_.view()) (void)menu.remove_item(item);
  offered_.clear();
  suggestions_.clear();
  if (!cut_item_) {
    cut_item_ = context_.add_item("Cut", {&DocumentView::run_cut, this}, "Ctrl+X");
    copy_item_ = context_.add_item("Copy", {&DocumentView::run_copy, this}, "Ctrl+C");
    paste_item_ = context_.add_item("Paste", {&DocumentView::run_paste, this}, "Ctrl+V");
    context_.add_separator();
    select_item_ = context_.add_item("Select All", {&DocumentView::run_select_all, this}, "Ctrl+A");
  }
  if (cut_item_) cut_item_->set_enabled(has_selection());
  if (copy_item_) copy_item_->set_enabled(has_selection());
  if (paste_item_) paste_item_->set_enabled(can_paste());
  if (select_item_) select_item_->set_enabled(document_.byte_count() != 0 || document_.paragraph_count() > 1);

  // The corrections for the underlined place the menu was opened on.
  const proofing::Proofreader* reader = proofreader();
  const Range selected = selection();
  Mark mark;
  if (!reader || !sync() || !mark_at(selected.start, &mark)) return;
  if (selected.end.paragraph != selected.start.paragraph || selected.end.offset > mark.end) return;
  const wordprocessor::Paragraph& para = document_.paragraph(selected.start.paragraph);
  const StringView wrong = para.text().substr(mark.start, mark.end - mark.start);
  menu_mark_ = mark;
  menu_paragraph_ = selected.start.paragraph;
  uint32_t at = 0;
  auto offer = [&](StringView text, Handler handler, bool enabled) {
    MenuItem* item = text.empty() ? menu.insert_separator(at) : menu.insert_item(at, text, handler);
    if (!item) [[unlikely]] return;
    ++at;
    item->set_enabled(enabled);
    if (!offered_.push_back(item)) [[unlikely]] {
      (void)menu.remove_item(item);
      --at;
    }
  };
  static constexpr void (*kRun[kMaxSuggestions])(void*, Control&) = {&DocumentView::run_suggestion<0>, &DocumentView::run_suggestion<1>, &DocumentView::run_suggestion<2>,
                                                                     &DocumentView::run_suggestion<3>, &DocumentView::run_suggestion<4>};
  if (mark.kind == proofing::IssueKind::Spelling) {
    if (reader->suggest(wrong, kMaxSuggestions, &suggestions_) != proofing::Status::Ok) suggestions_.clear();
  } else {
    // What the rule says, and what it would put there.
    proofing::ProofOptions options;
    options.spelling = false;
    if (reader->check(para.text(), options, &issues_) == proofing::Status::Ok) {
      for (const proofing::Issue& issue : issues_) {
        if (issue.range.start != mark.start || issue.range.end() != mark.end) continue;
        offer(issue.message, Handler(), false);
        for (uint32_t i = 0; i < issue.replacement_count && i < kMaxSuggestions; ++i)
          if (!suggestions_.add(issues_.replacement(issue, i))) [[unlikely]] break;
        break;
      }
    }
  }
  for (uint32_t i = 0; i < suggestions_.count() && i < kMaxSuggestions; ++i) {
    // (a correction that takes the words out has nothing to show: it is named)
    offer(suggestions_[i].empty() ? StringView("Remove") : suggestions_[i], Handler{kRun[i], this}, true);
  }
  if (mark.kind == proofing::IssueKind::Spelling) {
    if (suggestions_.count() == 0) offer("No Suggestions", Handler(), false);
    offer(StringView(), Handler(), true);
    offer("Add to Dictionary", Handler{&DocumentView::run_add_word, this}, true);
    offer("Ignore All", Handler{&DocumentView::run_ignore, this}, true);
  }
  offer(StringView(), Handler(), true);
}

void DocumentView::apply_suggestion(uint32_t index) {
  UiGuard lock(this);
  if (index >= suggestions_.count() || !sync() || menu_paragraph_ >= document_.paragraph_count()) return;
  const wordprocessor::Paragraph& para = document_.paragraph(menu_paragraph_);
  if (menu_mark_.end > para.size() || menu_mark_.start > menu_mark_.end) return;
  // (in the style of the text it corrects)
  const TextStyle style = para.style_at(menu_mark_.start);
  Position end;
  const Status status = document_.replace(Range{Position{menu_paragraph_, menu_mark_.start}, Position{menu_paragraph_, menu_mark_.end}}, suggestions_[index], &style,
                                          EditKind::Other, &end);
  if (status != Status::Ok) [[unlikely]] {
    fail(status);
    return;
  }
  caret_ = anchor_ = end;
  after_change();
}

void DocumentView::run_add_word(void* self, Control&) {
  auto* view = static_cast<DocumentView*>(self);
  String word(view->allocator());
  filesystem::IFileSystem* files = nullptr;
  {
    UiGuard lock(view);
    if (view->menu_paragraph_ >= view->document_.paragraph_count()) return;
    const StringView text = view->document_.paragraph(view->menu_paragraph_).text();
    if (view->menu_mark_.end > text.size() || view->menu_mark_.start > view->menu_mark_.end) return;
    if (!word.assign(text.substr(view->menu_mark_.start, view->menu_mark_.end - view->menu_mark_.start))) [[unlikely]] return;
    files = view->files_;
  }
  // (the dictionary is saved without the window's lock held: the disk may be slow)
  proofing::ProofingService* service = proofing::service();
  if (!service) return;
  const proofing::Status status = service->add_word(word.view(), files);
  UiGuard lock(view);
  if (status == proofing::Status::OutOfMemory) view->fail(Status::OutOfMemory);
  view->forget_proofs();
  view->invalidate();
}

void DocumentView::run_ignore(void* self, Control&) {
  auto* view = static_cast<DocumentView*>(self);
  UiGuard lock(view);
  if (view->menu_paragraph_ >= view->document_.paragraph_count()) return;
  const StringView text = view->document_.paragraph(view->menu_paragraph_).text();
  if (view->menu_mark_.end > text.size() || view->menu_mark_.start > view->menu_mark_.end) return;
  if (view->ignored_.add(text.substr(view->menu_mark_.start, view->menu_mark_.end - view->menu_mark_.start)) == proofing::Status::OutOfMemory) view->fail(Status::OutOfMemory);
  view->forget_proofs();
  view->invalidate();
}

// --- Editing ----------------------------------------------------------------------------------------------------------------------------

bool DocumentView::insert_text(StringView text) {
  UiGuard lock(this);
  return edit(selection(), text, EditKind::Other);
}

void DocumentView::delete_selection() {
  UiGuard lock(this);
  if (has_selection()) (void)edit(selection(), StringView(), EditKind::Other);
}

bool DocumentView::copy_selection() {
  UiGuard lock(this);
  if (!has_selection()) return false;
  String text(allocator());
  if (!document_.text_of(selection(), &text) || !clipboard_put_text(clipboard(), &clipboard_fallback_, text.view())) return false;
  // The same with its formatting, for a paste back into this view.
  if (document_.copy_range(selection(), &clip_) != Status::Ok || !clip_text_.assign(text.view())) clip_text_.clear();
  return true;
}

bool DocumentView::cut_selection() {
  UiGuard lock(this);
  return copy_selection() && edit(selection(), StringView(), EditKind::Other);
}

bool DocumentView::can_paste() const {
  kernel::Clipboard* shared = clipboard();
  return shared ? shared->has_text() : !clipboard_fallback_.empty();
}

void DocumentView::paste() {
  UiGuard lock(this);
  String text(allocator());
  if (!clipboard_get_text(clipboard(), clipboard_fallback_, &text) || text.empty() || !sync()) return;
  if (!clip_text_.empty() && clip_text_.view() == text.view() && clip_.paragraph_count() != 0) {
    Position end;
    const Status status = document_.replace_with(selection(), clip_, &end);
    if (status != Status::Ok) [[unlikely]] {
      fail(status);
      return;
    }
    caret_ = anchor_ = end;
    after_change();
    return;
  }
  (void)edit(selection(), text.view(), EditKind::Other);
}

void DocumentView::undo() {
  UiGuard lock(this);
  Range selected;
  if (!document_.undo(&selected)) return;
  anchor_ = selected.start;
  caret_ = selected.end;
  after_change();
}

void DocumentView::redo() {
  UiGuard lock(this);
  Range selected;
  if (!document_.redo(&selected)) return;
  anchor_ = selected.start;
  caret_ = selected.end;
  after_change();
}

void DocumentView::insert_page_break() {
  UiGuard lock(this);
  if (!edit(selection(), "\n", EditKind::Other)) return;
  ParagraphStyle style;
  style.page_break_before = true;
  const Status status = document_.set_paragraph_style(Range{caret_, caret_}, paragraph_mask::kPageBreak, style);
  if (status != Status::Ok) [[unlikely]] fail(status);
  after_change();
}

void DocumentView::erase_backwards(bool word) {
  if (has_selection()) {
    (void)edit(selection(), StringView(), EditKind::Other);
    return;
  }
  if (caret_.offset == 0) {
    // At the start of a paragraph: first its bullet goes, then its indent, and only then is it joined to the one before.
    const ParagraphStyle& style = document_.paragraph(caret_.paragraph).style();
    ParagraphStyle plain;
    const uint32_t mask = style.list != ListKind::None ? paragraph_mask::kList : (style.left_indent != 0 || style.first_indent != 0) ? paragraph_mask::kLeftIndent | paragraph_mask::kFirstIndent : 0;
    if (mask != 0) {
      set_paragraph_style(mask, plain);
      return;
    }
  }
  const Position from = word ? document_.previous_word(caret_) : document_.previous_character(caret_);
  if (!(from == caret_)) (void)edit(Range{from, caret_}, StringView(), word ? EditKind::Other : EditKind::Erasing);
}

// --- Formatting -------------------------------------------------------------------------------------------------------------------------

DocumentView::TextStyle DocumentView::text_style(uint32_t* same) const {
  UiGuard lock(this);
  uint32_t all = text_mask::kAll;
  TextStyle style = pending_style_;
  if (document_.paragraph_count() == 0) style = TextStyle();
  else if (has_selection() || !has_pending_) style = document_.common_style(selection(), &all);
  if (same) *same = all;
  return style;
}

void DocumentView::set_text_style(uint32_t mask, const TextStyle& style) {
  UiGuard lock(this);
  if (!sync()) return;
  if (!has_selection()) {
    // Nothing selected: what is typed next.
    TextStyle next = has_pending_ ? pending_style_ : document_.typing_style(caret_);
    merge_style(&next, mask, style);
    pending_style_ = next;
    has_pending_ = true;
    fire(moved_);
    return;
  }
  const Status status = document_.set_text_style(selection(), mask, style);
  if (status != Status::Ok) [[unlikely]] {
    fail(status);
    return;
  }
  const Position caret = caret_, anchor = anchor_;
  after_change();
  caret_ = caret;
  anchor_ = anchor;
}

void DocumentView::toggle(uint8_t flag) {
  UiGuard lock(this);
  const uint32_t mask = flag == TextStyle::kBold ? text_mask::kBold : flag == TextStyle::kItalic ? text_mask::kItalic : flag == TextStyle::kUnderline ? text_mask::kUnderline
                        : flag == TextStyle::kStrike ? text_mask::kStrike : 0;
  if (mask == 0) return;
  uint32_t same = 0;
  const TextStyle now = text_style(&same);
  TextStyle wanted;
  wanted.flags = ((same & mask) && (now.flags & flag)) ? 0 : flag;
  set_text_style(mask, wanted);
}

DocumentView::ParagraphStyle DocumentView::paragraph_style(uint32_t* same) const {
  UiGuard lock(this);
  uint32_t all = paragraph_mask::kAll;
  const ParagraphStyle style = document_.paragraph_count() ? document_.common_paragraph_style(selection(), &all) : ParagraphStyle();
  if (same) *same = all;
  return style;
}

void DocumentView::set_paragraph_style(uint32_t mask, const ParagraphStyle& style) {
  UiGuard lock(this);
  if (!sync()) return;
  const Status status = document_.set_paragraph_style(selection(), mask, style);
  if (status != Status::Ok) [[unlikely]] {
    fail(status);
    return;
  }
  const bool pending = has_pending_;
  after_change();
  has_pending_ = pending;   // (the paragraph changed, not what is typed next)
}

void DocumentView::change_indent(int32_t steps) {
  UiGuard lock(this);
  ParagraphStyle style = paragraph_style();
  const int32_t wanted = int32_t{style.left_indent} + steps * ParagraphStyle::kIndentStep;
  const int32_t clamped = wanted < 0 ? 0 : wanted > ParagraphStyle::kMaxIndent ? ParagraphStyle::kMaxIndent : wanted;
  if (clamped == style.left_indent) return;
  style.left_indent = static_cast<uint16_t>(clamped);
  set_paragraph_style(paragraph_mask::kLeftIndent, style);
}

// --- Finding ----------------------------------------------------------------------------------------------------------------------------

bool DocumentView::find(StringView needle, bool forward, bool match_case) {
  UiGuard lock(this);
  if (!sync()) return false;
  const Range selected = selection();
  Range found;
  if (!document_.find(needle, forward ? selected.end : selected.start, forward, match_case, &found)) return false;
  anchor_ = found.start;
  move_caret(found.end, true);
  return true;
}

bool DocumentView::replace_selected(StringView needle, StringView with, bool match_case) {
  UiGuard lock(this);
  if (!sync()) return false;
  const Range selected = selection();
  Range found;
  // (the selection is an occurrence if the search from its start finds exactly it)
  const bool is_match = has_selection() && document_.find(needle, selected.start, true, match_case, &found) && found.start == selected.start && found.end == selected.end;
  if (is_match) {
    const TextStyle style = document_.paragraph(selected.start.paragraph).style_at(selected.start.offset);
    Position end;
    const Status status = document_.replace(selected, with, &style, EditKind::Other, &end);
    if (status != Status::Ok) [[unlikely]] {
      fail(status);
      return false;
    }
    caret_ = anchor_ = end;
    after_change();
  }
  (void)find(needle, true, match_case);
  return is_match;
}

uint32_t DocumentView::replace_all(StringView needle, StringView with, bool match_case) {
  UiGuard lock(this);
  if (!sync()) return 0;
  uint32_t count = 0;
  Position end;
  const Status status = document_.replace_all(needle, with, match_case, &count, &end);
  if (status != Status::Ok) [[unlikely]] {
    fail(status);
    return 0;
  }
  if (count != 0) {
    caret_ = anchor_ = end;
    after_change();
  }
  return count;
}

// --- Printing ---------------------------------------------------------------------------------------------------------------------------

DocumentView::PageSize DocumentView::page_size(uint32_t zoom_percent) const {
  const wordprocessor::PageSetup& page = layout_.page();
  return {static_cast<uint32_t>(uint64_t{page.width} * zoom_percent / 1500), static_cast<uint32_t>(uint64_t{page.height} * zoom_percent / 1500)};
}

bool DocumentView::render_page(graphics::IRenderer2D& renderer, uint32_t page, uint32_t zoom_percent) {
  UiGuard lock(this);
  if (document_.paragraph_count() == 0) return false;
  print_layout_.set_page(layout_.page());
  print_layout_.set_zoom(zoom_percent);
  if (!print_layout_.update(document_, measurer_) || page >= print_layout_.page_count()) return false;
  const int32_t width = print_layout_.page_width(), height = print_layout_.page_height();
  renderer.fill_rect(graphics::Rect2D{0, 0, static_cast<uint32_t>(width), static_cast<uint32_t>(height)}, kPaper);
  painter_.paint(renderer, document_, print_layout_, page, 0, 0, 0, height, wordprocessor::PagePainter::Selection());
  return true;
}

DocumentView::Status DocumentView::export_pdf(StringView title, ByteBuffer* out) {
  UiGuard lock(this);
  return wordprocessor::export_pdf(document_, measurer_, layout_.page(), title, out);
}

// --- Input ------------------------------------------------------------------------------------------------------------------------------

void DocumentView::on_mouse_down(const MouseArgs& args) {
  if (args.button != MouseButton::Left || !contains(body_rect(), args.x, args.y) || !sync()) return;
  const Position at = position_at(args.x, args.y);
  const uint64_t now = clock_ ? *clock_ : 0;
  click_count_ = clock_ && at == last_click_ && now - last_click_us_ <= kDoubleClickUs ? click_count_ + 1 : 1;
  last_click_ = at;
  last_click_us_ = now;
  if (click_count_ == 2) {
    const Range word = document_.word_at(at);
    if (!word.empty()) {
      anchor_ = word.start;
      move_caret(word.end, true);
      return;
    }
  } else if (click_count_ >= 3) {
    anchor_ = Position{at.paragraph, 0};
    move_caret(Position{at.paragraph, document_.paragraph(at.paragraph).size()}, true);
    click_count_ = 0;
    return;
  }
  dragging_ = true;
  move_caret(at, false);
}

void DocumentView::on_mouse_move(const MouseArgs& args) {
  if (!dragging_ || !sync()) return;
  const Position at = position_at(args.x, args.y);
  if (!(at == caret_)) {
    move_caret(at, true);
    click_count_ = 0;   // (a drag is not the first half of a double click)
  }
}

void DocumentView::on_mouse_up(const MouseArgs&) { dragging_ = false; }

void DocumentView::on_mouse_wheel(const MouseArgs& args) {
  scroll_y_ += args.wheel > 0 ? -kWheelStep : args.wheel < 0 ? kWheelStep : 0;
  update_scroll_bars();
  invalidate();
}

bool DocumentView::on_key(const KeyArgs& args) {
  using namespace hardware;
  if (!sync()) [[unlikely]] return false;
  const bool shift = (args.modifiers & modifier::kShift) != 0, ctrl = (args.modifiers & modifier::kControl) != 0;
  const bool alt = (args.modifiers & (modifier::kLeftAlt | modifier::kRightAlt)) != 0;
  if (ctrl && !alt) {
    switch (args.usage) {
      case key::kA: select_all(); return true;
      case key::kA + 1: toggle(TextStyle::kBold); return true;        // B
      case key::kA + 2:                                               // C
        if (args.modifiers & modifier::kShift) break;                 // (the application's)
        copy_selection();
        return true;
      case key::kA + 8: toggle(TextStyle::kItalic); return true;      // I
      case key::kA + 20: toggle(TextStyle::kUnderline); return true;  // U
      case key::kA + 21: paste(); return true;                        // V
      case key::kA + 23: cut_selection(); return true;                // X
      case key::kA + 24: redo(); return true;                         // Y
      case key::kA + 25:                                              // Z (with Shift: redo)
        if (shift) redo();
        else undo();
        return true;
      case 0x49: copy_selection(); return true;                       // Ctrl+Insert
      case key::kEnter: insert_page_break(); return true;
      default: break;
    }
  }
  const Range selected = selection();
  switch (args.usage) {
    case key::kLeft:
      if (ctrl) move_caret(document_.previous_word(caret_), shift);
      else if (has_selection() && !shift) move_caret(selected.start, false);
      else move_caret(document_.previous_character(caret_), shift);
      return true;
    case key::kRight:
      if (ctrl) move_caret(document_.next_word(caret_), shift);
      else if (has_selection() && !shift) move_caret(selected.end, false);
      else move_caret(document_.next_character(caret_), shift);
      return true;
    case key::kUp:
      // (with Ctrl: to the start of the paragraph, then of the one before)
      if (ctrl) move_caret(Position{caret_.offset == 0 && caret_.paragraph > 0 ? caret_.paragraph - 1 : caret_.paragraph, 0}, shift);
      else move_vertically(-1, shift);
      return true;
    case key::kDown:
      if (ctrl) move_caret(caret_.paragraph + 1 < document_.paragraph_count() ? Position{caret_.paragraph + 1, 0} : document_.end(), shift);
      else move_vertically(1, shift);
      return true;
    case 0x4B: move_by_page(-1, shift); return true;   // Page Up
    case 0x4E: move_by_page(1, shift); return true;    // Page Down
    case 0x4A:                                         // Home
      if (ctrl) move_caret(document_.start(), shift);
      else if (layout_.line_count()) move_caret(Position{caret_.paragraph, layout_.line(layout_.placed(layout_.line_of(caret_))).start}, shift);
      return true;
    case 0x4D:                                         // End
      if (ctrl) move_caret(document_.end(), shift);
      else if (layout_.line_count()) move_caret(layout_.position_on_line(layout_.line_of(caret_), INT32_MAX / 2), shift);
      return true;
    case key::kBackspace: erase_backwards(ctrl); return true;
    case 0x49:                                         // Shift+Insert
      if (shift) paste();
      return true;
    case key::kDelete:                                 // (with Shift: cut)
      if (shift) {
        cut_selection();
      } else if (has_selection()) {
        (void)edit(selected, StringView(), EditKind::Other);
      } else {
        const Position to = ctrl ? document_.next_word(caret_) : document_.next_character(caret_);
        if (!(to == caret_)) (void)edit(Range{caret_, to}, StringView(), ctrl ? EditKind::Other : EditKind::Erasing);
      }
      return true;
    case key::kEnter: {
      if (shift) {
        (void)edit(selected, wordprocessor::kLineBreak, EditKind::Typing);
        return true;
      }
      // Enter on an empty list item ends the list instead of adding another empty item.
      const wordprocessor::Paragraph& para = document_.paragraph(caret_.paragraph);
      if (!has_selection() && para.size() == 0 && para.style().list != ListKind::None) set_paragraph_style(paragraph_mask::kList, ParagraphStyle());
      else (void)edit(selected, "\n", EditKind::Typing);
      return true;
    }
    case key::kTab: {
      // At the start of a list item Tab moves the item in; Shift+Tab moves a paragraph out. Elsewhere Tab types a tab.
      const bool at_start = !has_selection() && caret_.offset == 0;
      if (shift) {
        if (at_start) change_indent(-1);
      } else if (at_start && document_.paragraph(caret_.paragraph).style().list != ListKind::None) {
        change_indent(1);
      } else {
        (void)edit(selected, "\t", EditKind::Typing);
      }
      return true;
    }
    default: break;
  }
  const char c = args.character;
  if (c >= 32 && c < 127 && !ctrl && !alt) {   // (Alt+letter is an access key, not typing)
    (void)edit(selected, StringView(&c, 1), EditKind::Typing);
    return true;
  }
  return false;
}

void DocumentView::describe(ControlDescription* out) const {
  out->is("document");
  String text(allocator());
  if (document_.text(&text)) out->holds(text);
}

}  // namespace gui
