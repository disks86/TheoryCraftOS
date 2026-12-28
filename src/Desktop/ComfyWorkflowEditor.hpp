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

// Edit Workflow: the values of a ComfyUI workflow file, changed in one place. The list shows each node and its widgets (steps, cfg, prompts and the
// like); the box below it shows the chosen value, to change. Save writes the workflow file and closes the dialog; Cancel, Escape or the close button
// leave the file as it was. A value that does not fit the place it is to take (a word for a number, a number for true or false) is not saved: the
// dialog stays open and says what is wrong. show() is given the handler to run once the dialog has closed.
#pragma once
#include "Ai/ComfyUI.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/ListView.hpp"
#include "Gui/Controls/TextEditor.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Gui/Windows/WindowManager.hpp"
#include "Utility/String.hpp"

namespace desktop {

class ComfyWorkflowEditor : public gui::Frame {
 public:
  static constexpr int32_t kWidth = 680, kHeight = 460;

  explicit ComfyWorkflowEditor(allocators::IAllocator& allocator);

  // Reads the workflow at `path` and opens the dialog modally. False if it is showing already, or if the file cannot be read as a workflow
  // (problem() says why).
  bool show(gui::WindowManager& manager, filesystem::IFileSystem& files, StringView path, gui::Handler result);
  bool showing() const { return manager() != nullptr; }
  bool accepted() const { return accepted_; }
  StringView problem() const { return problem_.view(); }
  StringView path() const { return path_.view(); }

  gui::ListView& parameter_list() { return list_; }
  gui::TextEditor& value_editor() { return value_; }
  gui::Button& save_button() { return save_; }
  gui::Button& cancel_button() { return cancel_; }
  // What is wrong with the value that was typed; empty if nothing is.
  StringView message() const { return message_.text(); }

  bool on_key(const gui::KeyArgs& args) override;
  void layout() override;

 private:
  static void on_row(void* self, gui::Control&);
  static void on_value(void* self, gui::Control&);
  static void on_save(void* self, gui::Control&);
  static void on_cancel(void* self, gui::Control&);
  void commit_current();
  void load_current();
  bool save();

  allocators::IAllocator& allocator_;
  filesystem::IFileSystem* files_ = nullptr;
  gui::Label about_, value_label_, message_;
  gui::ListView list_;
  gui::TextEditor value_;
  gui::Button save_, cancel_;
  String path_, original_, problem_;
  List<ai::ComfyParameter> parameters_;
  int32_t shown_ = -1;      // the row whose value is in value_
  bool accepted_ = false, loading_ = false;
};

}  // namespace desktop
