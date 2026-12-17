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
// The bar for finding words on a page that a PageView shows: what to look for (it is looked for while it is typed), the one before and the next one, which
// of how many it is, and Close. Enter or F3 goes to the next one, with Shift to the one before; Escape closes the bar. The page keeps the place found
// selected.
#pragma once
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/PageView.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/TextBox.hpp"

namespace desktop {

class PageFindBar final : public gui::Panel {
 public:
  static constexpr uint32_t kHeight = 30;

  // `page` must outlive the bar. The bar is hidden until open().
  PageFindBar(allocators::IAllocator& allocator, gui::PageView& page);

  // Shows the bar with the focus in its box, and what is selected on the page (if it is short) as what to look for.
  void open();
  // Hides it: nothing is marked on the page any more, and the page has the focus.
  void close();
  // The next place (or the one before); opens the bar when there is nothing to look for yet.
  void find_next(bool forward);
  // The page has changed: what the bar says about it is made again.
  void update();

  gui::TextBox& box() { return box_; }
  StringView status() const { return status_.text(); }
  bool on_key(const gui::KeyArgs& args) override;

 private:
  static void on_text(void* self, gui::Control&);
  static void on_previous(void* self, gui::Control&) { static_cast<PageFindBar*>(self)->find_next(false); }
  static void on_next(void* self, gui::Control&) { static_cast<PageFindBar*>(self)->find_next(true); }
  static void on_close(void* self, gui::Control&) { static_cast<PageFindBar*>(self)->close(); }

  gui::PageView& page_;
  gui::Label label_, status_;
  gui::TextBox box_;
  gui::Button previous_, next_, close_;
};

}  // namespace desktop
