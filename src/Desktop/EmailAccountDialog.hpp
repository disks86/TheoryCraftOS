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

// The mail account settings for the Email application: the From address, the SMTP server, the incoming protocol (IMAP, POP3 or Exchange) and its
// server (host, port, security), the user name, the password and the Exchange OAuth2 access token. Exchange uses that server for Send and Receive
// (EWS). With an OAuth2 token, Exchange uses it instead of the password (Basic auth is deprecated for Exchange Online). Save closes the dialog and
// reports accepted(); the Email window then stores the settings. The password and token are kept in memory only, so they are asked for again after
// a restart.
#pragma once
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Network/Mail/MailTypes.hpp"

namespace desktop {

class EmailAccountDialog final : public gui::Frame {
 public:
  static constexpr int32_t kWidth = 480, kHeight = 454;

  explicit EmailAccountDialog(allocators::IAllocator& allocator);

  // Opens it modally in the manager with the settings filled in. False when it could not be shown.
  bool open(gui::WindowManager& manager, const network::mail::MailAccount& account);
  // Runs after the dialog has closed and was removed from the manager.
  void on_result(gui::Handler handler) { on_closed(handler); }
  bool accepted() const { return accepted_; }
  const network::mail::MailAccount& account() const { return account_; }
  bool showing() const { return manager() != nullptr; }

  gui::TextBox& address_box() { return address_; }
  gui::TextBox& smtp_host_box() { return smtp_host_; }
  gui::TextBox& smtp_port_box() { return smtp_port_; }
  gui::DropDown& smtp_security_box() { return smtp_security_; }
  gui::DropDown& protocol_box() { return protocol_; }
  gui::TextBox& imap_host_box() { return imap_host_; }
  gui::TextBox& imap_port_box() { return imap_port_; }
  gui::DropDown& imap_security_box() { return imap_security_; }
  gui::TextBox& user_box() { return user_; }
  gui::TextBox& password_box() { return password_; }
  gui::TextBox& oauth_token_box() { return oauth_token_; }
  gui::Button& save_button() { return save_; }
  gui::Button& cancel_button() { return cancel_; }
  gui::Label& message_label() { return message_; }

  void layout() override;

 private:
  static void on_save(void* self, gui::Control&);
  static void on_cancel(void* self, gui::Control&);
  static void on_protocol_changed(void* self, gui::Control&);
  void finish(bool accepted);
  void update_protocol_label();

  gui::Label address_label_, smtp_label_, protocol_label_, imap_label_, login_label_, oauth_label_, message_;
  gui::TextBox address_, smtp_host_, smtp_port_, imap_host_, imap_port_, user_, password_, oauth_token_;
  gui::DropDown protocol_, smtp_security_, imap_security_;
  gui::Button save_, cancel_;
  network::mail::MailAccount account_;
  network::mail::MailProtocol shown_protocol_ = network::mail::MailProtocol::Imap;
  bool accepted_ = false, loading_ = false;
};

}  // namespace desktop
