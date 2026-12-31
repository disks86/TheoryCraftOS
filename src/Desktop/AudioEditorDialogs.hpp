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

// The dialogs of the audio editor (desktop::AudioEditor, docs/AudioEditor.md):
//  - ExportAudioDialog ("Export"): the file to write, its format (WAV, AIFF, AU, FLAC, AAC, MP3, Ogg Vorbis, Ogg Opus,
//    WavPack, TTA, QOA, CAF, ALAC, Ogg FLAC or Ogg Speex), the bitrate and whether only the selection is written. Browse... picks the file
//    with the Save As dialog.
//  - AudioValueDialog: one number (Amplify by a percent, Normalize to a peak percent, the length of inserted silence, the new sample
//    rate). Both are modal; show() opens one and its result handler runs when it is dismissed.
#pragma once
#include "AudioEditor/Document.hpp"
#include "Desktop/FileDialog.hpp"
#include "Desktop/VideoEditorDialogs.hpp"
#include "Desktop/StackPanel.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/CheckBox.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/Paragraph.hpp"
#include "Gui/Controls/SpinBox.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Gui/Windows/WindowManager.hpp"

namespace desktop {

class ExportAudioDialog : public gui::Frame {
 public:
  static constexpr int32_t kWidth = 500, kHeight = 300;

  explicit ExportAudioDialog(allocators::IAllocator& allocator);

  void set_file_dialog(FileDialog* dialog) { files_ = dialog; }
  // `has_selection` enables "Export the selection only"; `summary` is a line about the sound.
  bool show(gui::WindowManager& manager, StringView path, bool has_selection, StringView summary, gui::Handler result);
  bool showing() const { return manager() != nullptr; }
  bool accepted() const { return accepted_; }
  StringView path() const { return file_.text(); }
  audioedit::Format format() const;
  bool selection_only() const { return selection_.checked(); }
  uint32_t bitrate() const { return static_cast<uint32_t>(bitrate_.value()); }

  gui::TextBox& file_box() { return file_; }
  gui::DropDown& format_box() { return format_; }
  gui::SpinBox& bitrate_box() { return bitrate_; }
  gui::CheckBox& selection_box() { return selection_; }
  gui::Button& browse_button() { return browse_; }
  gui::Button& export_button() { return export_; }
  gui::Button& cancel_button() { return cancel_; }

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
  DialogRow file_row_, format_row_, bitrate_row_, selection_row_;
  gui::TextBox file_;
  gui::Button browse_;
  gui::DropDown format_;
  gui::SpinBox bitrate_;
  gui::CheckBox selection_;
  gui::Panel space_, spacer_, gap_;
  StackRow buttons_;
  gui::Button export_, cancel_;
  bool accepted_ = false;
};

class AudioValueDialog : public gui::Frame {
 public:
  static constexpr int32_t kWidth = 420, kHeight = 190;

  explicit AudioValueDialog(allocators::IAllocator& allocator);

  // `prompt` is the label in front of the number; `ok_text` names the action button.
  bool show(gui::WindowManager& manager, StringView title, StringView prompt, int32_t minimum, int32_t maximum, int32_t step, int32_t value,
            StringView ok_text, gui::Handler result);
  bool showing() const { return manager() != nullptr; }
  bool accepted() const { return accepted_; }
  int32_t value() const { return number_.value(); }

  gui::SpinBox& value_box() { return number_; }
  gui::Button& ok_button() { return ok_; }
  gui::Button& cancel_button() { return cancel_; }

  bool on_key(const gui::KeyArgs& args) override;

 private:
  static void on_ok(void* self, gui::Control&);
  static void on_cancel(void* self, gui::Control&);

  StackColumn column_;
  DialogRow value_row_;
  gui::SpinBox number_;
  gui::Panel space_, spacer_, gap_;
  StackRow buttons_;
  gui::Button ok_, cancel_;
  bool accepted_ = false;
};

}  // namespace desktop
