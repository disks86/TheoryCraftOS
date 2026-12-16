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

// "Download Visible Area" (the Maps window): what the area is to be called, and how much detail to fetch, with the size of each choice once the server has
// told it. show() opens it; when it is dismissed - Download (or Enter) or Cancel (or Escape, or the close button) - the result handler runs and accepted() says
// which. Download is disabled until the sizes are known.
#pragma once
#include "Desktop/StackPanel.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/Paragraph.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Gui/Windows/WindowManager.hpp"
#include "Maps/MapService.hpp"

namespace desktop {

class MapAreaDialog : public gui::Frame {
 public:
  static constexpr int32_t kWidth = 460, kHeight = 190;
  static constexpr uint32_t kMaxTitle = 60;
  static constexpr uint64_t kModest = 300ull << 20;      // the detail chosen at first stays below this many bytes

  explicit MapAreaDialog(allocators::IAllocator& allocator);

  bool show(gui::WindowManager& manager, StringView title, const maps::GeoBounds& area, gui::Handler result);
  // What the server said about the area.
  void set_sizes(const maps::AreaSizes& sizes);
  bool showing() const { return manager() != nullptr; }
  bool accepted() const { return __atomic_load_n(&accepted_, __ATOMIC_ACQUIRE); }
  StringView area_title() const { return title_.text(); }
  const maps::GeoBounds& area() const { return area_; }
  uint32_t max_zoom() const;

  gui::TextBox& title_box() { return title_; }
  gui::DropDown& detail_box() { return detail_; }
  gui::Button& download_button() { return download_; }
  gui::Button& cancel_button() { return cancel_; }
  StringView note() const { return note_.text(); }

  bool on_key(const gui::KeyArgs& args) override;

 private:
  static void on_download(void* self, gui::Control&);
  static void on_cancel(void* self, gui::Control&);
  static void on_title(void* self, gui::Control&);
  void update();

  gui::Paragraph note_;
  gui::Label title_label_, detail_label_;
  gui::Panel title_row_, detail_row_, space_, spacer_, gap_;
  StackRow buttons_;
  gui::TextBox title_;
  gui::DropDown detail_;
  gui::Button download_, cancel_;
  maps::GeoBounds area_;
  uint32_t zooms_[maps::kMaxZoom + 1] = {};      // of each item of detail_
  bool known_ = false, accepted_ = false;
};

}  // namespace desktop
