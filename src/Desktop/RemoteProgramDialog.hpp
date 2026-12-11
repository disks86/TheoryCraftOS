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

// "Start Remote Program" (Remote Desktop's File menu): the computer, the user name, the program to run there as windows of this desktop (RemoteApp:
// a path such as C:\Windows\notepad.exe, or a published program's alias such as ||notepad), its arguments and the folder it starts in (both may be
// empty; %VARIABLES% are the remote computer's), in a modal dialog. show() opens it; when it is dismissed - Start (or Enter) or Cancel (or Escape, or
// the close button) - the result handler runs and accepted() says which.
// Start without a computer or a program keeps the dialog open, says what is missing in the note line and puts the focus in that box. Tab goes
// computer, user name, program, arguments, folder, Start, Cancel.
#pragma once
#include "Desktop/StackPanel.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Gui/Windows/WindowManager.hpp"

namespace desktop {

class RemoteProgramDialog : public gui::Frame {
 public:
  static constexpr int32_t kWidth = 460, kHeight = 260;
  static constexpr uint32_t kMaxProgram = 260, kMaxArguments = 1000, kMaxFolder = 260;   // (characters: what RemoteApp's Client Execute takes)

  explicit RemoteProgramDialog(allocators::IAllocator& allocator);

  // Opens it modally in the middle of the manager's area, with the boxes filled with what was used last. `result` runs once it is gone.
  bool show(gui::WindowManager& manager, StringView computer, StringView user, StringView program, StringView arguments, StringView folder, gui::Handler result);
  bool showing() const { return manager() != nullptr; }
  bool accepted() const { return __atomic_load_n(&accepted_, __ATOMIC_ACQUIRE); }
  StringView computer() const { return computer_.text(); }
  StringView user() const { return user_.text(); }
  StringView program() const { return program_.text(); }
  StringView arguments() const { return arguments_.text(); }
  StringView folder() const { return folder_.text(); }

  gui::TextBox& computer_box() { return computer_; }
  gui::TextBox& user_box() { return user_; }
  gui::TextBox& program_box() { return program_; }
  gui::TextBox& arguments_box() { return arguments_; }
  gui::TextBox& folder_box() { return folder_; }
  gui::Button& start_button() { return start_; }
  gui::Button& cancel_button() { return cancel_; }
  gui::Label& note_label() { return note_; }

  bool on_key(const gui::KeyArgs& args) override;

 private:
  static void on_start(void* self, gui::Control&);
  static void on_cancel(void* self, gui::Control&);
  void row(gui::Panel& panel, gui::Label& label, gui::TextBox& box, const char* text, uint32_t max_length);

  gui::Label note_, computer_label_, user_label_, program_label_, arguments_label_, folder_label_;
  gui::Panel computer_row_, user_row_, program_row_, arguments_row_, folder_row_, spacer_, gap_;
  StackRow buttons_;
  gui::TextBox computer_, user_, program_, arguments_, folder_;
  gui::Button start_, cancel_;
  bool accepted_ = false;
};

}  // namespace desktop
