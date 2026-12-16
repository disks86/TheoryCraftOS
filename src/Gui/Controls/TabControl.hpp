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

// A tab control: a row of tabs over a stack of pages, of which only the selected one is shown. Pages are ordinary
// controls (usually Panels) that the caller owns, like every control; add_page() puts one in the tab control, sets it
// to fill the page area and hides it unless it is selected. Click a tab to select its page, Left/Right move between
// tabs while the tab control has the focus, and Ctrl+Tab / Ctrl+Shift+Tab cycle through the pages from anywhere
// inside one. When the tabs do not fit the width two arrows appear at the right end of the row that scroll it, as the mouse wheel over it does, and the
// selected tab is always brought into view. With set_closable() every tab has a small cross (a click with the middle button on the tab does the
// same): it asks the program, which takes the page out with remove_page() when nothing speaks against it.
#pragma once
#include "Gui/Control.hpp"
#include "Utility/String.hpp"

namespace gui {

class TabControl : public Control {
 public:
  static constexpr int32_t kTabHeight = 24, kTabPad = 10, kBorder = 2, kCloseSize = 12, kArrow = 16;

  explicit TabControl(allocators::IAllocator& allocator) : Control(allocator), titles_(allocator), pages_(allocator) {}

  // Adds a page after the others; the first one added is selected. Returns its index or -1.
  int32_t add_page(StringView title, Control* page) { return insert_page(page_count(), title, page); }
  // The same at a place among the others (the page that was selected stays so).
  int32_t insert_page(uint32_t index, StringView title, Control* page);
  // Takes a page out (it is shown again, so that it can be used elsewhere); the one after it, or the last one, is selected if it was. False if there is none.
  bool remove_page(uint32_t index);
  int32_t index_of(const Control* page) const;
  uint32_t page_count() const { return static_cast<uint32_t>(pages_.count()); }
  StringView page_title(uint32_t index) const { return index < titles_.count() ? titles_[index].view() : StringView(); }
  Control* page(uint32_t index) const { return index < pages_.count() ? pages_[index] : nullptr; }
  // Renames a page's tab. False if there is no such page or memory ran out (the title is then unchanged).
  bool set_page_title(uint32_t index, StringView title);

  int32_t selected_page() const { return selected_; }  // -1 while there are no pages
  // Shows another page (out of range does nothing). The handler fires when the selection changes.
  void select_page(int32_t index);
  void on_selection_changed(Handler handler) { UiGuard lock(this); changed_ = handler; }

  void set_closable(bool closable) { UiGuard lock(this); closable_ = closable; invalidate(); }
  bool closable() const { return closable_; }
  // The user wants a page closed. The sender the handler gets is that page.
  void on_close(Handler handler) { UiGuard lock(this); close_ = handler; }

  // Geometry (for painting and tests), in this control's coordinates.
  Rect2D tab_rect(uint32_t index) const;
  Rect2D page_rect() const;
  int32_t tab_at(int32_t x, int32_t y) const;
  // The cross of a tab (empty without set_closable()), and the arrows that scroll the row (empty while all the tabs fit).
  Rect2D close_rect(uint32_t index) const;
  Rect2D arrow_rect(bool right) const;

  bool focusable() const override { return true; }
  Rect2D client_rect() const override { return page_rect(); }
  void paint(Painter& painter) override;
  void on_mouse_down(const MouseArgs& args) override;
  void on_mouse_wheel(const MouseArgs& args) override;
  void layout() override;
  bool on_key(const KeyArgs& args) override;
  void describe(ControlDescription* out) const override;
  void reveal_part(uint32_t key) override;

 protected:
  Size default_size() const override { return {320, 200}; }

 private:
  void cycle(int32_t direction);
  int32_t tab_width(uint32_t index) const;
  int32_t tabs_width() const;                      // of all the tabs together
  int32_t row_width() const;                       // what there is for them
  bool overflows() const { return tabs_width() > static_cast<int32_t>(bounds_.width) - 2 * kBorder; }
  void scroll_to(int32_t offset);
  void show_selected();
  void ask_close(uint32_t index);

  List<String> titles_;
  List<Control*> pages_;
  int32_t selected_ = -1;
  int32_t scroll_ = 0;          // how far the row of tabs is scrolled, in pixels
  int32_t shown_width_ = -1;    // the width show_selected() last worked for
  bool closable_ = false;
  Handler changed_, close_;
};

}  // namespace gui
