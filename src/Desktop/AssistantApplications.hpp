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

// The desktop's applications for the assistant's tools: which can be opened, which are open, what controls their windows have, and clicks and key presses on them.
//
// Clicks and keys go the way the user's go (Window::mouse_button, Window::key), so an application cannot tell the difference and nothing can be done that the
// user could not do: a window behind a dialog, a disabled control or one that is covered does not take them. Every key is sent only while the window it is for
// is in front and has the keyboard, so that the user, who may be busy meanwhile, never gets a key in another window.
//
// The assistant's own window is out of bounds whatever the user said: it could give itself leave there. The same goes for the keys of the desktop itself.
#pragma once
#include "Ai/Applications.hpp"
#include "Gui/Controls/Menu.hpp"
#include "Gui/Window.hpp"
#include "Gui/Windows/WindowManager.hpp"

namespace desktop {

class AssistantApplications final : public ai::IApplications {
 public:
  // `start`: the Start menu, whose items are the applications that can be opened. `sender`: the control its handlers are run for.
  AssistantApplications(allocators::IAllocator& allocator, gui::Window& window, gui::WindowManager& windows, gui::Menu& start, gui::Control& sender)
      : allocator_(allocator), window_(window), windows_(windows), start_(start), sender_(sender) {}

  bool list_available(String* out) override;
  bool list_open(String* out) override;
  bool open(StringView name, String* out) override;
  Consent check(const ai::ApplicationAction& action, ArrayView<const uint32_t> granted, String* question, uint32_t* grants) override;
  bool run(const ai::ApplicationAction& action, uint64_t most, const bool* cancel, String* out) override;

  // Whether a click or key of the assistant's brought another window to the front, and its own is not back there yet: what the assistant has to ask must then
  // be shown where the user is looking. UI lock.
  bool took_front();

 private:
  struct Row;
  struct Shown;
  struct Key;
  struct Keys;
  using Action = ai::ApplicationAction;

  // All with the UI lock held.
  template <typename F>
  void each_window(F&& f) const;
  gui::Frame* window_numbered(uint32_t serial) const;
  gui::Frame* find_window(StringView wanted, String* why) const;
  gui::Frame* front() const;                                   // the window (or tab) in front
  bool name_window(const gui::Frame& frame, String* out) const;
  bool collect(gui::Control& inside, List<Row>* rows, String* label) const;
  bool rows_of(gui::Frame& frame, List<Row>* rows) const;
  gui::Control* popup_of(gui::Frame& frame) const;             // the open menu or list that belongs to the window
  const Row* find_control(const List<Row>& rows, StringView wanted, String* why) const;
  bool find_item(gui::Control& control, StringView wanted, gui::ControlDescription* all, uint32_t* index, String* why) const;
  bool resolve(const List<Row>& rows, const Action& action, const Row** row, StringView* item, String* why) const;
  bool bring_to_front(gui::Frame& frame, String* why);
  void reveal(gui::Control& control);
  gui::Rect2D area_on_show(const gui::Control& control) const;      // window coordinates
  bool press(gui::Control& control, const gui::Rect2D& area, const Action& action, String* why);
  bool press_item(gui::Control& control, StringView item, const Action& action, String* why);
  bool can_type(gui::Frame& frame) const;
  void send_key(const Key& key);

  bool look(const Action& action, uint64_t most, String* out);
  bool click(const Action& action, String* out);
  bool type(const Action& action, const bool* cancel, String* out);
  bool close(const Action& action, String* out);
  bool settle(const Action& action, uint32_t frame, uint32_t control, const List<Shown>& before, String* out);      // waits for what it set off, and tells what is different
  // What the controls of a window show, to tell what an action changed in the others. Only of windows where the leave to use them includes looking.
  [[nodiscard]] bool remember(const gui::Frame& frame, const List<Row>& rows, List<Shown>* shown) const;
  const gui::Control* own_lane() const;

  bool parse_keys(const Action& action, Keys* keys, String* why) const;

  allocators::IAllocator& allocator_;
  gui::Window& window_;
  gui::WindowManager& windows_;
  gui::Menu& start_;
  gui::Control& sender_;
  bool took_front_ = false;
};

}  // namespace desktop
