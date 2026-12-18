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

// The dialogs of the video editor (desktop::VideoEditor, docs/VideoEditor.md):
//  - ExportVideoDialog ("Export"): the file to write, its format (an MP4 video, or the sound alone as WAV), the part of the project (all of
//    it, or the zone), the quality and whether the video has sound. Browse... picks the file with the Save As dialog.
//  - VideoTitleDialog ("New Title" / "Edit Title"): the text of a title and how it looks.
// Both are modal; show() opens one and its result handler runs when it is dismissed: Export / OK (Enter) or Cancel (Escape, the close
// button), which accepted() tells apart.
#pragma once
#include "Desktop/ColorDialog.hpp"
#include "Desktop/FileDialog.hpp"
#include "Desktop/StackPanel.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/CheckBox.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/Paragraph.hpp"
#include "Gui/Controls/SpinBox.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/Controls/TextEditor.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Gui/Windows/WindowManager.hpp"
#include "VideoEditor/Export.hpp"

namespace desktop {

// A row of a dialog: a label and its field (and, after it, a button).
struct DialogRow {
  explicit DialogRow(allocators::IAllocator& allocator) : panel(allocator), label(allocator) {}
  void build(const char* text, gui::Control& field, gui::Control* after = nullptr, int32_t height = 28, int32_t label_width = 96);
  gui::Panel panel;
  gui::Label label;
};

class ExportVideoDialog : public gui::Frame {
 public:
  static constexpr int32_t kWidth = 500, kHeight = 290;

  explicit ExportVideoDialog(allocators::IAllocator& allocator);

  // The Save As dialog that Browse... opens (nullptr: Browse is disabled). It must outlive this dialog.
  void set_file_dialog(FileDialog* dialog) { files_ = dialog; }
  // Opens the dialog with `path` in the file box; `zone` says whether the project has a zone; `summary` is a line about the project.
  bool show(gui::WindowManager& manager, StringView path, bool zone, StringView summary, gui::Handler result);
  bool showing() const { return manager() != nullptr; }
  bool accepted() const { return accepted_; }
  StringView path() const { return file_.text(); }
  // The format, quality and sound chosen (first and end are left 0: the program sets them from zone()).
  videoedit::ExportSettings settings() const;
  bool zone() const { return part_.selected_index() == 1; }

  gui::TextBox& file_box() { return file_; }
  gui::DropDown& format_box() { return format_; }
  gui::DropDown& part_box() { return part_; }
  gui::SpinBox& quality_box() { return quality_; }
  gui::CheckBox& sound_box() { return sound_; }
  gui::Button& export_button() { return export_; }
  gui::Button& cancel_button() { return cancel_; }
  gui::Button& browse_button() { return browse_; }

  bool on_key(const gui::KeyArgs& args) override;

 private:
  static void on_export(void* self, gui::Control&);
  static void on_cancel(void* self, gui::Control&);
  static void on_browse(void* self, gui::Control&);
  static void on_browsed(void* self, gui::Control&);
  static void on_format(void* self, gui::Control&);
  static void on_changed(void* self, gui::Control&);
  void update();

  FileDialog* files_ = nullptr;
  StackColumn column_;
  gui::Paragraph summary_;
  DialogRow file_row_, format_row_, part_row_, quality_row_, sound_row_;
  gui::TextBox file_;
  gui::Button browse_;
  gui::DropDown format_, part_;
  gui::SpinBox quality_;
  gui::CheckBox sound_;
  gui::Panel space_, spacer_, gap_;
  StackRow buttons_;
  gui::Button export_, cancel_;
  bool accepted_ = false;
};

class VideoTitleDialog : public gui::Frame {
 public:
  static constexpr int32_t kWidth = 460, kHeight = 360;

  explicit VideoTitleDialog(allocators::IAllocator& allocator);

  // The colour dialog Text Color... opens (nullptr: the button is disabled). It must outlive this dialog.
  void set_color_dialog(ColorDialog* dialog) { colors_ = dialog; }
  bool show(gui::WindowManager& manager, StringView title, StringView text, const videoedit::TitleStyle& style, gui::Handler result);
  bool showing() const { return manager() != nullptr; }
  bool accepted() const { return accepted_; }
  StringView text() const { return text_.text(); }
  videoedit::TitleStyle style() const;

  gui::TextEditor& text_box() { return text_; }
  gui::SpinBox& size_box() { return size_; }
  gui::CheckBox& bold_box() { return bold_; }
  gui::CheckBox& box_box() { return box_; }
  gui::DropDown& align_box() { return align_; }
  gui::DropDown& place_box() { return place_; }
  gui::Button& color_button() { return color_; }
  gui::Button& ok_button() { return ok_; }
  gui::Button& cancel_button() { return cancel_; }

  // Enter is OK (in the text it starts a new line: Ctrl+Enter is OK there).
  bool on_key(const gui::KeyArgs& args) override;

 private:
  static void on_ok(void* self, gui::Control&);
  static void on_cancel(void* self, gui::Control&);
  static void on_color(void* self, gui::Control&);
  static void on_color_picked(void* self, gui::Control&);
  static void on_text(void* self, gui::Control&);

  ColorDialog* colors_ = nullptr;
  StackColumn column_;
  DialogRow text_row_, size_row_, align_row_, place_row_, color_row_;
  gui::TextEditor text_;
  gui::SpinBox size_;
  gui::CheckBox bold_, box_;
  gui::DropDown align_, place_;
  gui::Button color_;
  gui::Label color_name_;
  gui::Panel space_, spacer_, gap_;
  StackRow buttons_;
  gui::Button ok_, cancel_;
  uint32_t color_value_ = 0xFFFFFFFF;
  bool accepted_ = false;
};

}  // namespace desktop
