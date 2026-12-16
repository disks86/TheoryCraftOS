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

#include "Gui/Controls/SlideShowView.hpp"

#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace gui {

using presentation::SlidePainter;
using presentation::Transition;

void SlideShowView::start(uint32_t index) {
  UiGuard lock(this);
  const uint32_t count = deck_.slide_count();
  if (count == 0) return;
  running_ = true;
  ended_ = blanked_ = false;
  typed_ = 0;
  from_ = -1;
  slide_ = index < count ? index : count - 1;
  invalidate();
  fire(slide_changed_);
}

void SlideShowView::show(uint32_t index, bool with_transition) {
  const uint32_t count = deck_.slide_count();
  if (count == 0) return;
  const uint32_t wanted = index < count ? index : count - 1;
  const bool was_ended = ended_;
  ended_ = blanked_ = false;
  typed_ = 0;
  if (wanted == slide_ && !was_ended) return;
  // The slide that goes out stays on the screen while the new one comes in - if there is a clock to time it by.
  from_ = with_transition && !was_ended && clock_ && deck_.slide(wanted).transition != Transition::None ? static_cast<int32_t>(slide_) : -1;
  started_us_ = clock_ ? *clock_ : 0;
  slide_ = wanted;
  invalidate();
  fire(slide_changed_);
}

void SlideShowView::next() {
  UiGuard lock(this);
  if (!running_) return;
  if (ended_) return finish();
  if (slide_ + 1 >= deck_.slide_count()) {
    ended_ = true;
    blanked_ = false;
    from_ = -1;
    typed_ = 0;
    invalidate();
    return;
  }
  show(slide_ + 1, true);
}

void SlideShowView::previous() {
  UiGuard lock(this);
  if (!running_) return;
  if (ended_) return show(slide_, false);   // (back from the end screen: the last slide again)
  show(slide_ > 0 ? slide_ - 1 : 0, false);
}

void SlideShowView::go_to(uint32_t index) {
  UiGuard lock(this);
  if (running_) show(index, false);
}

void SlideShowView::finish() {
  UiGuard lock(this);
  if (!running_) return;
  running_ = false;
  ended_ = blanked_ = false;
  from_ = -1;
  typed_ = 0;
  invalidate();
  fire(finished_);
}

void SlideShowView::paint(Painter& painter) {
  const Rect2D all{0, 0, bounds_.width, bounds_.height};
  painter.fill(all, kBlack);
  if (!running_ || blanked_ || deck_.slide_count() == 0) return;
  if (ended_) {
    painter.text_centered(all, "End of slide show. Press any key to return.", kWords);
    return;
  }
  const uint32_t count = deck_.slide_count();
  if (slide_ >= count) slide_ = count - 1;   // (the deck changed under the show)
  const uint32_t zoom = SlidePainter::fit_zoom(deck_, static_cast<int32_t>(bounds_.width), static_cast<int32_t>(bounds_.height));
  const SlidePainter::PixelBox box = SlidePainter::pixel_box(presentation::Box{0, 0, deck_.width(), deck_.height()}, zoom);
  const int32_t left = (static_cast<int32_t>(bounds_.width) - box.width) / 2, top = (static_cast<int32_t>(bounds_.height) - box.height) / 2;
  const int32_t x = painter.origin_x() + left, y = painter.origin_y() + top;
  const Rect2D sheet{x, y, static_cast<uint32_t>(box.width > 0 ? box.width : 0), static_cast<uint32_t>(box.height > 0 ? box.height : 0)};
  graphics::IRenderer2D& renderer = painter.renderer();
  const presentation::Slide& slide = deck_.slide(slide_);

  // How far the slide has come in, of 1024.
  uint32_t progress = 1024;
  if (from_ >= 0) {
    const uint64_t now = clock_ ? *clock_ : 0;
    const uint64_t passed = now >= started_us_ ? now - started_us_ : kTransitionUs;
    if (passed >= kTransitionUs || static_cast<uint32_t>(from_) >= count) {
      from_ = -1;
    } else {
      const uint32_t linear = static_cast<uint32_t>(passed * 1024 / kTransitionUs);
      progress = static_cast<uint32_t>(uint64_t{linear} * linear * (3 * 1024 - 2 * linear) / (1024 * 1024));   // (eased: slow, fast, slow)
    }
  }
  // Nothing of a slide shows outside its sheet (a shape that hangs over the edge is cut off, as on a projector).
  (void)renderer.push_clip_rect(sheet);
  if (from_ < 0) {
    painter_.paint(renderer, deck_, slide, x, y, zoom);
  } else {
    const presentation::Slide& old = deck_.slide(static_cast<uint32_t>(from_));
    const int32_t across = static_cast<int32_t>(uint64_t{sheet.width} * progress / 1024);
    switch (slide.transition) {
      case Transition::Push:   // the new slide pushes the old one out to the left
        painter_.paint(renderer, deck_, old, x - across, y, zoom);
        painter_.paint(renderer, deck_, slide, x + static_cast<int32_t>(sheet.width) - across, y, zoom);
        break;
      case Transition::Wipe:   // the new slide is uncovered from the left
        painter_.paint(renderer, deck_, old, x, y, zoom);
        (void)renderer.push_clip_rect(Rect2D{x, y, static_cast<uint32_t>(across), sheet.height});
        painter_.paint(renderer, deck_, slide, x, y, zoom);
        renderer.pop_clip();
        break;
      default: {               // Fade: the new slide over the old one, more and more opaque
        painter_.paint(renderer, deck_, old, x, y, zoom);
        const uint32_t opacity = progress * 255 / 1024;
        (void)renderer.push_layer(sheet, static_cast<uint8_t>(opacity > 255 ? 255 : opacity));
        painter_.paint(renderer, deck_, slide, x, y, zoom);
        renderer.pop_layer();
        break;
      }
    }
    // The next frame, soon.
    invalidate();
    if (Window* w = window()) w->request_frame_interval(kFrameUs);
  }
  renderer.pop_clip();
}

void SlideShowView::on_mouse_down(const MouseArgs& args) {
  if (!running_) return;
  if (blanked_) {
    blanked_ = false;
    invalidate();
    return;
  }
  if (args.button == MouseButton::Left) next();
  else if (args.button == MouseButton::Right) previous();
}

void SlideShowView::on_mouse_wheel(const MouseArgs& args) {
  if (!running_ || args.wheel == 0) return;
  if (args.wheel < 0) next();
  else previous();
}

bool SlideShowView::on_key(const KeyArgs& args) {
  using namespace hardware;
  if (!running_) return false;
  if (args.modifiers & (modifier::kControl | modifier::kLeftAlt | modifier::kRightAlt)) return false;
  if (args.usage == key::kEscape) {
    finish();
    return true;
  }
  if (blanked_) {   // any key brings the slide back
    blanked_ = false;
    invalidate();
    return true;
  }
  if (ended_ && args.usage != key::kLeft && args.usage != key::kUp && args.usage != 0x4B && args.usage != key::kBackspace && args.character != 'p' && args.character != 'P') {
    finish();   // any key but the ones that go back
    return true;
  }
  const char c = args.character;
  if (c >= '0' && c <= '9') {   // a slide number, ended with Enter
    typed_ = typed_ < 100000 ? typed_ * 10 + static_cast<uint32_t>(c - '0') : typed_;
    return true;
  }
  switch (args.usage) {
    case key::kEnter:
    case key::kKeypadEnter:
      if (typed_ != 0) go_to(typed_ - 1);
      else next();
      return true;
    case key::kRight:
    case key::kDown:
    case key::kSpace:
    case 0x4E: next(); return true;        // Page Down
    case key::kLeft:
    case key::kUp:
    case key::kBackspace:
    case 0x4B: previous(); return true;    // Page Up
    case 0x4A: go_to(0); return true;      // Home
    case 0x4D: go_to(deck_.slide_count()); return true;   // End
    default: break;
  }
  switch (c) {
    case 'n':
    case 'N': next(); return true;
    case 'p':
    case 'P': previous(); return true;
    case 'b':
    case 'B':
    case '.':
      blanked_ = true;
      typed_ = 0;
      invalidate();
      return true;
    default: return false;
  }
}

void SlideShowView::describe(ControlDescription* out) const {
  out->is("slide show");
  out->holds_number(int64_t{slide_} + 1);
  out->ranges(1, deck_.slide_count());
}

}  // namespace gui
