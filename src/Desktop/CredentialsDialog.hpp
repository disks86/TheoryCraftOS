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

// "Sign In": asks for a user name and a password for a server (a network share that wants a login), in a modal dialog. show() opens it; when it
// is dismissed - OK (or Enter) or Cancel (or Escape, or the close button) - the result handler runs and accepted() says which. The password is
// kept only until clear() (call it when done with it) or the next show().
// OK with a box that cannot be right (no user name, an id that is not a number) keeps the dialog open, says what is missing in the note line and puts
// the focus in that box. Tab goes user name, password, OK, Cancel; Alt+U and Alt+P reach the boxes (the labels' access keys).
// Style::NewPassword ("Change Password"): an expired password is replaced; the boxes are the new password and the same again, both hidden.
// OK with either empty, or with the two different (both are then emptied), keeps the dialog open and says so. Its note (why the last new
// password was refused, such as a domain's password rules) is wrapped over up to kNoteLines lines, and the dialog is as tall as it needs.
#pragma once
#include "Desktop/StackPanel.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Gui/Windows/WindowManager.hpp"

namespace desktop {

class CredentialsDialog : public gui::Frame {
 public:
  static constexpr int32_t kWidth = 400, kHeight = 200, kNoteLines = 6, kLineHeight = 22;

  explicit CredentialsDialog(allocators::IAllocator& allocator);

  // Opens it modally in the middle of the manager's area. `server` is named in the heading; `note` (may be empty) is a line under it, e.g. why
  // the dialog is back. The user name box starts with `user` (what was typed last time). `result` runs once the dialog is gone.
  // Style::UnixIds (NFS): the two boxes are a user id and a group id (user() and password() are the numbers as typed; `password` starts the second box,
  // else 65534), shown in plain text. Style::PasswordOnly (a VNC server): only a password is asked for; the user name box is disabled and may
  // stay empty. Style::NewPassword: see above; `server` is named in the heading, `user` is the account (shown, not edited); new_password() is
  // the answer.
  // Style::Document: the password of a protected file; `server` is the file's name.
  enum class Style { Login, UnixIds, PasswordOnly, NewPassword, Document };
  bool show(gui::WindowManager& manager, StringView server, StringView note, StringView user, gui::Handler result, Style style = Style::Login,
            StringView password = StringView());
  bool showing() const { return manager() != nullptr; }
  bool accepted() const { return __atomic_load_n(&accepted_, __ATOMIC_ACQUIRE); }
  StringView server() const { return server_.view(); }
  StringView user() const { return user_.text(); }
  StringView password() const { return password_.text(); }
  // Style::NewPassword: the new password (typed the same in both boxes).
  StringView new_password() const { return password_.text(); }
  // The whole note, as set (its lines are note_label() and the ones after it).
  StringView note() const { return note_text_.view(); }
  uint32_t note_lines() const { return note_lines_; }
  // Forgets the password (and the user name).
  void clear();

  gui::TextBox& user_box() { return user_; }
  gui::TextBox& password_box() { return password_; }
  gui::Button& ok_button() { return ok_; }
  gui::Button& cancel_button() { return cancel_; }
  gui::Label& heading_label() { return heading_; }
  gui::Label& note_label() { return note_; }

  bool on_key(const gui::KeyArgs& args) override;

 private:
  static void on_ok(void* self, gui::Control&);
  static void on_cancel(void* self, gui::Control&);
  // The note set and wrapped to the dialog's width (only Style::NewPassword's takes more than one line); its height for that.
  void set_note(StringView note);
  int32_t height() const;

  gui::Label heading_, note_, user_label_, password_label_;
  gui::Label note_more_[kNoteLines - 1];
  String note_text_, note_storage_;
  uint32_t note_lines_ = 1;
  gui::Panel user_row_, password_row_, spacer_, gap_;
  StackRow buttons_;      // (left to right: the space, OK, Cancel - so Tab reaches OK before Cancel)
  gui::TextBox user_, password_;
  gui::Button ok_, cancel_;
  String server_;
  Style style_ = Style::Login;
  bool accepted_ = false;
};

}  // namespace desktop
