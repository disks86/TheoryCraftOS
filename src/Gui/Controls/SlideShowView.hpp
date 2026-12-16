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

// A slide show: the slides of a presentation (Presentation/Deck.hpp) one at a time, as large as the control (the screen, when the
// program shows it full screen) on black, each coming in with its transition. After the last slide a black screen says the show is
// over; one more step ends it.
//
// Keyboard: Right, Down, Page Down, Space, Enter or N go on; Left, Up, Page Up, Backspace or P go back; Home and End go to the first
// and the last slide; a number and Enter go to that slide; B or the full stop blanks the screen (any key brings the slide back);
// Escape ends the show. Mouse: a click goes on, a right click goes back, the wheel does either.
//
// The control only shows: the program starts it (start), is told when it ends (on_finished) and puts its own window back.
#pragma once
#include "Gui/Control.hpp"
#include "Presentation/Deck.hpp"
#include "Presentation/SlidePainter.hpp"

namespace gui {

class SlideShowView : public Control {
 public:
  static constexpr uint64_t kTransitionUs = 600000;      // how long a slide takes to come in
  static constexpr uint64_t kFrameUs = 16667;            // while it does, a frame this often
  static constexpr uint32_t kBlack = 0xFF000000, kWords = 0xFFC0C0C0;   // the show's own colours: a dark room, not the desktop's theme

  // The deck and the fonts must outlive the view.
  SlideShowView(allocators::IAllocator& allocator, presentation::Deck& deck, font::FontSet& fonts)
      : Control(allocator), deck_(deck), painter_(allocator, fonts) {}

  // Starts the show at a slide (the last one for an index past it).
  void start(uint32_t index);
  bool running() const { return running_; }
  // The slide on the screen (the last one while the end screen shows).
  uint32_t slide_index() const { return slide_; }
  // True while the screen after the last slide shows.
  bool at_end() const { return ended_; }
  bool blanked() const { return blanked_; }
  bool in_transition() const { return from_ >= 0; }
  // One step on (past the last slide: the end screen, then the show ends) and back.
  void next();
  void previous();
  void go_to(uint32_t index);
  // Ends the show: on_finished fires.
  void finish();

  // The time (microseconds) transitions run on, read at every frame. Without one a slide is simply there.
  void set_clock(const uint64_t* now_us) { UiGuard lock(this); clock_ = now_us; }
  // Fired when the show ended / another slide came on.
  void on_finished(Handler handler) { UiGuard lock(this); finished_ = handler; }
  void on_slide_changed(Handler handler) { UiGuard lock(this); slide_changed_ = handler; }

  bool focusable() const override { return true; }
  void paint(Painter& painter) override;
  void on_mouse_down(const MouseArgs& args) override;
  void on_mouse_wheel(const MouseArgs& args) override;
  bool on_key(const KeyArgs& args) override;
  // (the show has the right button for itself: it goes back)
  bool accepts_context_menu(int32_t, int32_t) const override { return false; }
  void describe(ControlDescription* out) const override;

 protected:
  Size default_size() const override { return {640, 360}; }

 private:
  void show(uint32_t index, bool with_transition);

  presentation::Deck& deck_;
  presentation::SlidePainter painter_;
  uint32_t slide_ = 0;
  int32_t from_ = -1;            // the slide going out while another comes in (-1: none)
  uint64_t started_us_ = 0;      // when it began to
  bool running_ = false, ended_ = false, blanked_ = false;
  uint32_t typed_ = 0;           // the slide number being typed (0: none)
  const uint64_t* clock_ = nullptr;
  Handler finished_, slide_changed_;
};

}  // namespace gui
