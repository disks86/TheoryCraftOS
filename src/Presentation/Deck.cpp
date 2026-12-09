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

#include "Presentation/Deck.hpp"

#include "Media/ImageCodecs.hpp"

namespace presentation {

using wordprocessor::ParagraphStyle;
using wordprocessor::TextStyle;

namespace {

using SlidePointer = UniquePointer<Slide>;
using ShapePointer = UniquePointer<Shape>;

// Names for the texts of shapes and the states of slides: never the same twice, whichever presentation asks.
uint64_t next_serial() {
  static uint64_t counter = 0;
  return __atomic_add_fetch(&counter, 1, __ATOMIC_RELAXED);
}

// A copy of a shape under the same id. Null if memory ran out.
ShapePointer clone_shape(allocators::IAllocator& allocator, const Shape& source) {
  ShapePointer made = ShapePointer::make(allocator, allocator);
  if (!made) [[unlikely]] return ShapePointer();
  made->id = source.id;
  made->text_serial = next_serial();
  made->box = source.box;
  made->fill = source.fill;
  made->line = source.line;
  made->line_width = source.line_width;
  made->kind = source.kind;
  made->placeholder = source.placeholder;
  made->anchor = source.anchor;
  made->flip_h = source.flip_h;
  made->flip_v = source.flip_v;
  made->picture = source.picture;
  if (source.text.paragraph_count() == 0) return made;
  if (source.text.copy_range(wordprocessor::Range{source.text.start(), source.text.end()}, &made->text) != Status::Ok) [[unlikely]] return ShapePointer();
  made->text.mark_saved();
  return made;
}

// `value` of a slide `from` twips long, on one `to` twips long.
constexpr uint32_t scaled(uint32_t value, uint32_t to, uint32_t from) { return static_cast<uint32_t>(uint64_t{value} * to / from); }

}  // namespace

TextStyle placeholder_text_style(Placeholder placeholder) {
  TextStyle style;
  switch (placeholder) {
    case Placeholder::Title: style.size = 80; break;      // 40 points
    case Placeholder::Subtitle:
      style.size = 48;
      style.color = 0xFF595959;
      break;
    case Placeholder::Body: style.size = 48; break;       // 24 points
    case Placeholder::None: style.size = 36; break;       // 18 points
  }
  return style;
}

ParagraphStyle placeholder_paragraph_style(Placeholder placeholder) {
  ParagraphStyle style;
  if (placeholder == Placeholder::Subtitle) style.alignment = wordprocessor::Alignment::Center;
  if (placeholder == Placeholder::Body) {
    style.list = wordprocessor::ListKind::Bullet;
    style.space_after = 120;
  }
  return style;
}

SharedPointer<const Picture> load_picture(allocators::IAllocator& allocator, ConstByteView file) {
  if (file.empty() || file.size() > kMaxPictureBytes) [[unlikely]] return nullptr;
  SharedPointer<Picture> made = SharedPointer<Picture>::make(allocator, allocator);
  if (!made) [[unlikely]] return nullptr;
  if (!media::decode_image(file, &made->image, &made->format) || made->image.empty()) return nullptr;
  made->image.limit_frames(1);
  if (!made->file.append(file)) [[unlikely]] return nullptr;
  return made;
}

// --- Slide ------------------------------------------------------------------------------------------------------------------------------

int32_t Slide::index_of(uint32_t id) const {
  for (uint32_t i = 0; i < shapes_.count(); ++i)
    if (shapes_[i]->id == id) return static_cast<int32_t>(i);
  return -1;
}

const Shape* Slide::find(uint32_t id) const {
  const int32_t index = index_of(id);
  return index < 0 ? nullptr : shapes_[static_cast<uint32_t>(index)].get();
}

Shape* Slide::find(uint32_t id) {
  const int32_t index = index_of(id);
  return index < 0 ? nullptr : shapes_[static_cast<uint32_t>(index)].get();
}

Shape* Slide::add_shape(ShapeKind kind, const Box& box, const TextStyle& style, const ParagraphStyle& paragraph) {
  if (shapes_.count() >= kMaxShapes) [[unlikely]] return nullptr;
  ShapePointer made = ShapePointer::make(allocator_, allocator_);
  if (!made || made->text.reset(style, paragraph) != Status::Ok) [[unlikely]] return nullptr;
  made->text.mark_saved();
  made->id = next_id_;
  made->text_serial = next_serial();
  made->kind = kind;
  made->box = box;
  Shape* result = made.get();
  if (!shapes_.push_back(static_cast<ShapePointer&&>(made))) [[unlikely]] return nullptr;
  ++next_id_;
  return result;
}

Shape* Slide::add_copy(const Shape& source) {
  if (shapes_.count() >= kMaxShapes) [[unlikely]] return nullptr;
  ShapePointer made = clone_shape(allocator_, source);
  if (!made) [[unlikely]] return nullptr;
  made->id = next_id_;
  Shape* result = made.get();
  if (!shapes_.push_back(static_cast<ShapePointer&&>(made))) [[unlikely]] return nullptr;
  ++next_id_;
  return result;
}

bool Slide::remove_shape(uint32_t id) {
  const int32_t index = index_of(id);
  return index >= 0 && shapes_.remove_at(static_cast<uint32_t>(index));
}

bool Slide::bring_to_front(uint32_t id) {
  const int32_t index = index_of(id);
  if (index < 0 || static_cast<uint32_t>(index) + 1 == shapes_.count()) return false;
  // (the pointers move up one by one: nothing is allocated, so nothing can fail half way)
  for (uint64_t i = static_cast<uint32_t>(index); i + 1 < shapes_.count(); ++i) {
    ShapePointer held = static_cast<ShapePointer&&>(shapes_[i]);
    shapes_[i] = static_cast<ShapePointer&&>(shapes_[i + 1]);
    shapes_[i + 1] = static_cast<ShapePointer&&>(held);
  }
  return true;
}

bool Slide::send_to_back(uint32_t id) {
  const int32_t index = index_of(id);
  if (index <= 0) return false;
  for (uint64_t i = static_cast<uint32_t>(index); i > 0; --i) {
    ShapePointer held = static_cast<ShapePointer&&>(shapes_[i]);
    shapes_[i] = static_cast<ShapePointer&&>(shapes_[i - 1]);
    shapes_[i - 1] = static_cast<ShapePointer&&>(held);
  }
  return true;
}

// --- Deck: building ---------------------------------------------------------------------------------------------------------------------

Deck::Deck(allocators::IAllocator& allocator) : allocator_(allocator), slides_(allocator), undo_(allocator), redo_(allocator) { (void)reset(); }

void Deck::forget_history() {
  undo_.clear();
  redo_.clear();
  joinable_ = false;
}

Status Deck::reset() {
  start(kDefaultWidth, kDefaultHeight);
  SlidePointer first = make_slide(SlideLayout::Title);
  if (!first || !slides_.push_back(static_cast<SlidePointer&&>(first))) [[unlikely]] return Status::OutOfMemory;
  return Status::Ok;
}

void Deck::start(uint32_t width, uint32_t height) {
  slides_.clear();
  forget_history();
  width_ = width < kMinSide ? kMinSide : width > kMaxSide ? kMaxSide : width;
  height_ = height < kMinSide ? kMinSide : height > kMaxSide ? kMaxSide : height;
  state_ = saved_state_ = ++next_state_;
}

Slide* Deck::append_slide() {
  if (slides_.count() >= kMaxSlides) [[unlikely]] return nullptr;
  SlidePointer made = SlidePointer::make(allocator_, allocator_);
  if (!made) [[unlikely]] return nullptr;
  made->revision_ = next_serial();
  Slide* result = made.get();
  if (!slides_.push_back(static_cast<SlidePointer&&>(made))) [[unlikely]] return nullptr;
  return result;
}

bool Deck::finish() {
  if (slides_.count() == 0) {
    SlidePointer first = make_slide(SlideLayout::Title);
    if (!first || !slides_.push_back(static_cast<SlidePointer&&>(first))) [[unlikely]] return false;
  }
  forget_history();
  state_ = saved_state_ = ++next_state_;
  return true;
}

Status Deck::apply_layout(Slide* slide, SlideLayout layout) const {
  // The places are those of a 19200 x 10800 slide, moved with the slide's size.
  const auto place = [&](uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    return Box{static_cast<int32_t>(scaled(x, width_, kDefaultWidth)), static_cast<int32_t>(scaled(y, height_, kDefaultHeight)), scaled(w, width_, kDefaultWidth),
               scaled(h, height_, kDefaultHeight)};
  };
  const auto add = [&](Placeholder placeholder, const Box& box, Anchor anchor, bool centered) {
    ParagraphStyle paragraph = placeholder_paragraph_style(placeholder);
    if (centered) paragraph.alignment = wordprocessor::Alignment::Center;
    Shape* shape = slide->add_shape(ShapeKind::TextBox, box, placeholder_text_style(placeholder), paragraph);
    if (!shape) [[unlikely]] return false;
    shape->placeholder = placeholder;
    shape->anchor = anchor;
    return true;
  };
  bool ok = true;
  switch (layout) {
    case SlideLayout::Title: {
      ok = add(Placeholder::Title, place(1440, 2600, 16320, 2600), Anchor::Bottom, true) && add(Placeholder::Subtitle, place(2400, 5400, 14400, 2000), Anchor::Top, true);
      // (the title of the first slide is larger than the titles of the others)
      if (ok && slide->shape_count() != 0) {
        TextStyle style = placeholder_text_style(Placeholder::Title);
        style.size = 108;
        ParagraphStyle paragraph;
        paragraph.alignment = wordprocessor::Alignment::Center;
        ok = slide->shape(0).text.reset(style, paragraph) == Status::Ok;
        slide->shape(0).text.mark_saved();
      }
      break;
    }
    case SlideLayout::TitleAndContent:
      ok = add(Placeholder::Title, place(1200, 500, 16800, 1900), Anchor::Middle, false) && add(Placeholder::Body, place(1200, 2600, 16800, 7400), Anchor::Top, false);
      break;
    case SlideLayout::TitleOnly: ok = add(Placeholder::Title, place(1200, 500, 16800, 1900), Anchor::Middle, false); break;
    case SlideLayout::Blank: break;
  }
  return ok ? Status::Ok : Status::OutOfMemory;
}

UniquePointer<Slide> Deck::make_slide(SlideLayout layout) const {
  SlidePointer made = SlidePointer::make(allocator_, allocator_);
  if (!made || apply_layout(made.get(), layout) != Status::Ok) [[unlikely]] return SlidePointer();
  made->revision_ = next_serial();
  return made;
}

UniquePointer<Slide> Deck::clone(const Slide& slide) const {
  SlidePointer made = SlidePointer::make(allocator_, allocator_);
  if (!made || !made->shapes_.reserve(slide.shapes_.count()) || !made->notes.assign(slide.notes.view())) [[unlikely]] return SlidePointer();
  for (const ShapePointer& shape : slide.shapes_.view()) {
    ShapePointer copy = clone_shape(allocator_, *shape);
    if (!copy) [[unlikely]] return SlidePointer();
    (void)made->shapes_.push_back(static_cast<ShapePointer&&>(copy));   // (reserved)
  }
  made->background = slide.background;
  made->transition = slide.transition;
  made->next_id_ = slide.next_id_;
  made->revision_ = slide.revision_;
  return made;
}

// --- Deck: the history ------------------------------------------------------------------------------------------------------------------

bool Deck::reserve_step() { return undo_.reserve(undo_.count() + 1); }

void Deck::record(UniquePointer<Step> step) {
  step->state_before = state_;
  step->group = group_;
  state_ = step->state_after = ++next_state_;
  (void)undo_.push_back(static_cast<UniquePointer<Step>&&>(step));   // (reserve_step() made the room)
  redo_.clear();
  if (undo_.count() > kMaxUndoSteps) (void)undo_.remove_at(0);
}

Status Deck::insert_slide(uint32_t index, SlideLayout layout) {
  if (index > slides_.count()) [[unlikely]] return Status::InvalidData;
  if (slides_.count() >= kMaxSlides) [[unlikely]] return Status::TooLarge;
  UniquePointer<Step> step = UniquePointer<Step>::make(allocator_);
  SlidePointer made = make_slide(layout);
  if (!step || !made || !reserve_step() || !slides_.insert(index, static_cast<SlidePointer&&>(made))) [[unlikely]] return Status::OutOfMemory;
  step->kind = Step::Kind::Insert;
  step->index = index;
  record(static_cast<UniquePointer<Step>&&>(step));
  joinable_ = false;
  return Status::Ok;
}

Status Deck::duplicate_slide(uint32_t index) {
  if (index >= slides_.count()) [[unlikely]] return Status::InvalidData;
  if (slides_.count() >= kMaxSlides) [[unlikely]] return Status::TooLarge;
  UniquePointer<Step> step = UniquePointer<Step>::make(allocator_);
  SlidePointer made = clone(*slides_[index]);
  if (!step || !made || !reserve_step()) [[unlikely]] return Status::OutOfMemory;
  made->revision_ = next_serial();
  if (!slides_.insert(index + 1, static_cast<SlidePointer&&>(made))) [[unlikely]] return Status::OutOfMemory;
  step->kind = Step::Kind::Insert;
  step->index = index + 1;
  record(static_cast<UniquePointer<Step>&&>(step));
  joinable_ = false;
  return Status::Ok;
}

Status Deck::remove_slide(uint32_t index) {
  if (index >= slides_.count() || slides_.count() <= 1) [[unlikely]] return Status::InvalidData;
  UniquePointer<Step> step = UniquePointer<Step>::make(allocator_);
  if (!step || !reserve_step()) [[unlikely]] return Status::OutOfMemory;
  step->kind = Step::Kind::Remove;
  step->index = index;
  step->slide = static_cast<SlidePointer&&>(slides_[index]);
  (void)slides_.remove_at(index);
  record(static_cast<UniquePointer<Step>&&>(step));
  joinable_ = false;
  return Status::Ok;
}

Status Deck::move_slide(uint32_t from, uint32_t to) {
  if (from >= slides_.count() || to >= slides_.count()) [[unlikely]] return Status::InvalidData;
  if (from == to) return Status::Ok;
  UniquePointer<Step> step = UniquePointer<Step>::make(allocator_);
  if (!step || !reserve_step()) [[unlikely]] return Status::OutOfMemory;
  step->kind = Step::Kind::Move;
  step->index = to;   // (what swap_step() undoes: the slide now at `to` goes back to `from`)
  step->to = from;
  // The slides between the two places move over by one; no memory is needed.
  SlidePointer moved = static_cast<SlidePointer&&>(slides_[from]);
  if (from < to) {
    for (uint32_t i = from; i < to; ++i) slides_[i] = static_cast<SlidePointer&&>(slides_[i + 1]);
  } else {
    for (uint32_t i = from; i > to; --i) slides_[i] = static_cast<SlidePointer&&>(slides_[i - 1]);
  }
  slides_[to] = static_cast<SlidePointer&&>(moved);
  record(static_cast<UniquePointer<Step>&&>(step));
  joinable_ = false;
  return Status::Ok;
}

bool Deck::swap_step(Step& step, Change* where) {
  where->shape = step.shape;
  where->slide = step.index;
  switch (step.kind) {
    case Step::Kind::Modify: {
      if (step.index >= slides_.count() || !step.slide) [[unlikely]] return false;
      SlidePointer now = static_cast<SlidePointer&&>(slides_[step.index]);
      slides_[step.index] = static_cast<SlidePointer&&>(step.slide);
      step.slide = static_cast<SlidePointer&&>(now);
      return true;
    }
    case Step::Kind::Insert: {   // the slide at `index` was put in: it is taken out again
      if (step.index >= slides_.count()) [[unlikely]] return false;
      step.slide = static_cast<SlidePointer&&>(slides_[step.index]);
      (void)slides_.remove_at(step.index);
      step.kind = Step::Kind::Remove;
      where->slide = step.index < slides_.count() ? step.index : static_cast<uint32_t>(slides_.count()) - 1;
      return true;
    }
    case Step::Kind::Remove: {   // the slide the step holds was taken out at `index`: it goes back
      if (step.index > slides_.count() || !step.slide || !slides_.reserve(slides_.count() + 1)) [[unlikely]] return false;
      (void)slides_.insert(step.index, static_cast<SlidePointer&&>(step.slide));
      step.kind = Step::Kind::Insert;
      return true;
    }
    case Step::Kind::Move: {
      const uint32_t from = step.index, to = step.to;
      if (from >= slides_.count() || to >= slides_.count()) [[unlikely]] return false;
      SlidePointer moved = static_cast<SlidePointer&&>(slides_[from]);
      if (from < to) {
        for (uint32_t i = from; i < to; ++i) slides_[i] = static_cast<SlidePointer&&>(slides_[i + 1]);
      } else {
        for (uint32_t i = from; i > to; --i) slides_[i] = static_cast<SlidePointer&&>(slides_[i - 1]);
      }
      slides_[to] = static_cast<SlidePointer&&>(moved);
      step.index = to;
      step.to = from;
      where->slide = to;
      return true;
    }
  }
  return false;
}

bool Deck::undo(Change* where) {
  if (undo_.count() == 0) return false;
  const uint32_t group = undo_[undo_.count() - 1]->group;
  bool any = false;
  // (the steps of a group go together; one that cannot be swapped stops it there, with what was undone so far)
  while (undo_.count() != 0 && undo_[undo_.count() - 1]->group == group) {
    UniquePointer<Step>& top = undo_[undo_.count() - 1];
    if (!redo_.reserve(redo_.count() + 1) || !swap_step(*top, where)) [[unlikely]] break;
    state_ = top->state_before;
    (void)redo_.push_back(static_cast<UniquePointer<Step>&&>(top));
    (void)undo_.remove_at(undo_.count() - 1);
    any = true;
    if (group == 0) break;
  }
  joinable_ = false;
  return any;
}

bool Deck::redo(Change* where) {
  if (redo_.count() == 0) return false;
  const uint32_t group = redo_[redo_.count() - 1]->group;
  bool any = false;
  while (redo_.count() != 0 && redo_[redo_.count() - 1]->group == group) {
    UniquePointer<Step>& top = redo_[redo_.count() - 1];
    if (!undo_.reserve(undo_.count() + 1) || !swap_step(*top, where)) [[unlikely]] break;
    state_ = top->state_after;
    (void)undo_.push_back(static_cast<UniquePointer<Step>&&>(top));
    (void)redo_.remove_at(redo_.count() - 1);
    any = true;
    if (group == 0) break;
  }
  joinable_ = false;
  return any;
}

// --- SlideEdit --------------------------------------------------------------------------------------------------------------------------

SlideEdit::SlideEdit(Deck& deck, uint32_t slide, EditKind kind, uint32_t shape) : deck_(deck), index_(slide), kind_(kind) {
  if (slide >= deck.slides_.count()) [[unlikely]] return;
  // Typing that goes on where the last step typed is part of that step: the slide as it was before the first key is already kept.
  if (kind != EditKind::Other && deck.joinable_ && deck.undo_.count() != 0 && deck.redo_.count() == 0) {
    const Deck::Step& last = *deck.undo_[deck.undo_.count() - 1];
    if (last.kind == Deck::Step::Kind::Modify && last.index == slide && last.shape == shape && last.edit == kind && last.state_after == deck.state_) {
      slide_ = deck.slides_[slide].get();
      return;
    }
  }
  step_ = UniquePointer<Deck::Step>::make(deck.allocator_);
  if (!step_ || !deck.reserve_step()) [[unlikely]] {
    step_.reset();
    return;
  }
  step_->slide = deck.clone(*deck.slides_[slide]);
  if (!step_->slide) [[unlikely]] {
    step_.reset();
    return;
  }
  step_->index = slide;
  step_->shape = shape;
  step_->edit = kind;
  slide_ = deck.slides_[slide].get();
}

void SlideEdit::commit() {
  if (!slide_) return;
  slide_->revision_ = next_serial();
  if (step_) {
    deck_.record(static_cast<UniquePointer<Deck::Step>&&>(step_));
  } else {
    // (joined: the last step now ends in this state)
    deck_.state_ = deck_.undo_[deck_.undo_.count() - 1]->state_after = ++deck_.next_state_;
  }
  deck_.joinable_ = kind_ != EditKind::Other;
  slide_ = nullptr;
}

void SlideEdit::cancel() {
  if (!slide_) return;
  // The slide as it was goes back in place. (A joined change has nothing kept to go back to: its caller cancels only what changed nothing.)
  if (step_) deck_.slides_[index_] = static_cast<UniquePointer<Slide>&&>(step_->slide);
  step_.reset();
  slide_ = nullptr;
}

}  // namespace presentation
