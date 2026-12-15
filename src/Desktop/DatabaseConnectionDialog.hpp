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

// "New Connection" / "Edit Connection": where a database is and who signs in. The kinds of database are the drivers the system has, and the boxes that
// make no sense for the chosen one are disabled (a file has no host, the system's own databases no password). Test Connection tries what is in the boxes
// without saving it. OK with a box that cannot be right keeps the dialog open, says what is missing and puts the focus in that box; the name is
// made from the host and the database when it was left empty. A database file that does not exist yet is made, after a question.
// The password is kept in memory only, until the system stops; the dialog says so.
#pragma once
#include "Desktop/DatabaseWorkspace.hpp"
#include "Desktop/FileDialog.hpp"
#include "Desktop/HandlerThread.hpp"
#include "Desktop/StackPanel.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/MessageDialog.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Gui/Windows/WindowManager.hpp"

namespace desktop {

class DatabaseConnectionDialog final : public gui::Frame {
 public:
  static constexpr int32_t kWidth = 480, kHeight = 441, kMessageLines = 3;
  static constexpr uint32_t kTestTimeoutMs = 10000;

  explicit DatabaseConnectionDialog(allocators::IAllocator& allocator);
  ~DatabaseConnectionDialog() { worker_.stop(); }

  void set_file_system(filesystem::IFileSystem* fs);
  void set_notices(gui::NoticeDialog* notices) { files_.set_notices(notices); }
  void set_clock(const uint64_t* now_us) { files_.set_clock(now_us); }

  // Opens it modally, with the connection `id` of `sources` (0: for a new one). `result` runs when it is gone. False if it is open, or there are no
  // drivers or no such connection.
  bool show(gui::WindowManager& manager, database::DatabaseManager& databases, DatabaseSources& sources, uint32_t id, gui::Handler result);
  bool showing() const { return manager() != nullptr; }
  // After it closed: whether with OK, and the number of the connection that was saved.
  bool accepted() const { return accepted_; }
  uint32_t source_id() const { return id_; }
  // No test is under way.
  bool idle() { return worker_.idle(); }

  gui::DropDown& type_box() { return type_; }
  gui::TextBox& name_box() { return name_; }
  gui::TextBox& host_box() { return host_; }
  gui::TextBox& port_box() { return port_; }
  gui::TextBox& database_box() { return database_; }
  gui::TextBox& user_box() { return user_; }
  gui::TextBox& password_box() { return password_; }
  gui::DropDown& encryption_box() { return tls_; }
  gui::DropDown& login_box() { return login_; }
  gui::Button& browse_button() { return browse_; }
  gui::Button& test_button() { return test_; }
  gui::Button& ok_button() { return ok_; }
  gui::Button& cancel_button() { return cancel_; }
  StringView message() const { return message_.view(); }
  gui::MessageDialog& create_question() { return ask_; }

  bool on_key(const gui::KeyArgs& args) override;

 private:
  template <void (DatabaseConnectionDialog::*Method)()>
  static void call(void* self, gui::Control&) { (static_cast<DatabaseConnectionDialog*>(self)->*Method)(); }

  void add_row(gui::Panel& row, gui::Label& label, StringView text, gui::Control& box);
  database::IDatabaseDriver* driver() const;
  void type_changed();
  void encryption_changed();
  void login_changed();
  void say_what_follows();
  void fill_encryption(database::TlsMode chosen);
  database::TlsMode encryption() const;
  void browse_now();
  void file_picked();
  void test_now();
  void run_test();
  void ok_now();
  void cancel_now();
  void create_answered();
  void finish();
  // What the boxes say. False if one cannot be right: it has the focus then, and the message line says what is wrong.
  [[nodiscard]] bool collect(DatabaseSource* out);
  void set_message(StringView text);
  [[nodiscard]] bool fault(gui::Control& box, StringView text);

  filesystem::IFileSystem* fs_ = nullptr;
  database::DatabaseManager* databases_ = nullptr;
  DatabaseSources* sources_ = nullptr;
  uint32_t id_ = 0;
  bool accepted_ = false;
  bool password_kept_ = false;   // the connection has a password that the box does not show
  gui::Panel type_row_, name_row_, host_row_, port_row_, login_row_, user_row_, password_row_, tls_row_, spacer_, gap_, filler_;
  gui::Label type_label_, name_label_, host_label_, port_label_, database_label_, login_label_, user_label_, password_label_, tls_label_, note_;
  gui::Label lines_[kMessageLines];   // the message, wrapped
  String message_, wrapped_;
  gui::DropDown type_, login_, tls_;
  gui::TextBox name_, host_, port_, database_, user_, password_;
  gui::Button browse_, test_, ok_, cancel_;
  StackColumn column_;
  StackRow buttons_, database_row_;
  FileDialog files_;
  gui::MessageDialog ask_;
  // What is being tested (the worker's while a test runs).
  UniquePointer<database::ConnectionOptions> trial_;
  HandlerThread worker_;         // (last: it ends first)
};

}  // namespace desktop
