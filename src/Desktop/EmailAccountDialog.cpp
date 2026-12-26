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

#include "Desktop/EmailAccountDialog.hpp"
#include "Gui/Window.hpp"
#include "Gui/Windows/WindowManager.hpp"

namespace desktop {

using namespace gui;

namespace {
constexpr int32_t kRow = 26, kGap = 6, kLabelWidth = 112;

bool parse_port(StringView text, uint16_t* out) {
  if (text.empty()) return false;
  uint32_t value = 0;
  for (char c : text) {
    if (c < '0' || c > '9') return false;
    value = value * 10 + static_cast<uint32_t>(c - '0');
    if (value > 0xFFFF) return false;
  }
  if (value == 0) return false;
  *out = static_cast<uint16_t>(value);
  return true;
}

Rect2D rect(int32_t x, int32_t y, int32_t width, int32_t height) {
  return {x, y, static_cast<uint32_t>(width > 0 ? width : 0), static_cast<uint32_t>(height > 0 ? height : 0)};
}

uint16_t default_incoming_port(network::mail::MailProtocol protocol) {
  switch (protocol) {
    case network::mail::MailProtocol::Pop3: return 995;
    case network::mail::MailProtocol::Exchange: return 443;
    case network::mail::MailProtocol::Imap: break;
  }
  return 993;
}
}  // namespace

EmailAccountDialog::EmailAccountDialog(allocators::IAllocator& allocator)
    : Frame(allocator), address_label_(allocator), smtp_label_(allocator), protocol_label_(allocator), imap_label_(allocator), login_label_(allocator),
      oauth_label_(allocator), message_(allocator), address_(allocator), smtp_host_(allocator), smtp_port_(allocator), imap_host_(allocator),
      imap_port_(allocator), user_(allocator), password_(allocator), oauth_token_(allocator), protocol_(allocator), smtp_security_(allocator),
      imap_security_(allocator), save_(allocator),
      cancel_(allocator), account_(allocator) {
  set_title("Mail Account");
  set_bounds({160, 80, kWidth, kHeight});
  set_padding(Insets::all(10));
  set_minimize_enabled(false);
  set_maximize_enabled(false);
  set_resizable(false);
  set_escape_closes(true);

  address_label_.set_text("Email address:");
  smtp_label_.set_text("SMTP server:");
  protocol_label_.set_text("Incoming:");
  imap_label_.set_text("IMAP server:");
  login_label_.set_text("Login:");
  oauth_label_.set_text("OAuth2 token:");
  message_.set_text("The password and token are kept for this session only.");
  address_.set_max_length(1000);
  smtp_host_.set_max_length(255);
  smtp_port_.set_max_length(5);
  imap_host_.set_max_length(255);
  imap_port_.set_max_length(5);
  user_.set_max_length(255);
  password_.set_max_length(255);
  password_.set_password(true);
  oauth_token_.set_max_length(8192);
  oauth_token_.set_password(true);
  for (uint32_t i = 0; i < 3; ++i) protocol_.add_item(network::mail::mail_protocol_name(static_cast<network::mail::MailProtocol>(i)));
  const char* const security_names[] = {"Plain", "STARTTLS", "TLS"};
  for (const char* name : security_names) smtp_security_.add_item(name);
  for (const char* name : security_names) imap_security_.add_item(name);
  save_.set_text("Save");
  cancel_.set_text("Cancel");
  save_.set_default(true);
  save_.on_click({&EmailAccountDialog::on_save, this});
  cancel_.on_click({&EmailAccountDialog::on_cancel, this});
  protocol_.on_selection_changed({&EmailAccountDialog::on_protocol_changed, this});

  Control* const parts[] = {&address_label_, &address_, &smtp_label_, &smtp_host_, &smtp_port_, &smtp_security_, &protocol_label_, &protocol_,
                            &imap_label_, &imap_host_, &imap_port_, &imap_security_, &login_label_, &user_, &password_,
                            &oauth_label_, &oauth_token_, &message_, &save_, &cancel_};
  for (Control* part : parts) add(part);
}

bool EmailAccountDialog::open(WindowManager& manager, const network::mail::MailAccount& account) {
  if (!account_.copy_from(account)) return false;
  accepted_ = false;
  loading_ = true;
  shown_protocol_ = account.incoming_protocol;
  protocol_.set_selected_index(static_cast<int32_t>(account.incoming_protocol));
  update_protocol_label();
  address_.set_text(account.address.view());
  smtp_host_.set_text(account.smtp_host.view());
  String port(allocator());
  port.append_uint(account.smtp_port ? account.smtp_port : 587);
  smtp_port_.set_text(port.view());
  port.clear();
  port.append_uint(account.imap_port ? account.imap_port : 993);
  imap_port_.set_text(port.view());
  imap_host_.set_text(account.imap_host.view());
  user_.set_text(account.user.view());
  password_.set_text(account.password.view());
  oauth_token_.set_text(account.oauth_token.view());
  smtp_security_.set_selected_index(static_cast<int32_t>(account.smtp_security));
  imap_security_.set_selected_index(static_cast<int32_t>(account.imap_security));
  loading_ = false;
  message_.set_text("The password and token are kept for this session only.");
  const Rect2D area = manager.dialog_area();
  const int32_t x = area.x + ((static_cast<int32_t>(area.width) - kWidth) / 2 > 0 ? (static_cast<int32_t>(area.width) - kWidth) / 2 : 0);
  const int32_t y = area.y + ((static_cast<int32_t>(area.height) - kHeight) / 3 > 0 ? (static_cast<int32_t>(area.height) - kHeight) / 3 : 0);
  set_bounds({x, y, kWidth, kHeight});
  if (!manager.add_window(this, /*modal=*/true)) return false;
  if (Window* win = window()) {
    win->layout();
    win->set_focus(&smtp_host_);
  }
  return true;
}

void EmailAccountDialog::finish(bool accepted) {
  accepted_ = accepted;
  close();
}

void EmailAccountDialog::update_protocol_label() {
  const network::mail::MailProtocol protocol = shown_protocol_;
  imap_label_.set_text(protocol == network::mail::MailProtocol::Pop3 ? "POP3 server:"
                       : protocol == network::mail::MailProtocol::Exchange ? "Exchange server:" : "IMAP server:");
}

void EmailAccountDialog::on_protocol_changed(void* self, Control&) {
  auto* dialog = static_cast<EmailAccountDialog*>(self);
  if (dialog->loading_) return;
  const int32_t selected = dialog->protocol_.selected_index();
  if (selected < 0 || selected > static_cast<int32_t>(network::mail::MailProtocol::Exchange)) return;
  const network::mail::MailProtocol next = static_cast<network::mail::MailProtocol>(selected);
  if (next == dialog->shown_protocol_) return;
  const uint16_t old_default = default_incoming_port(dialog->shown_protocol_);
  const uint16_t new_default = default_incoming_port(next);
  String old_port(dialog->allocator());
  old_port.append_uint(old_default);
  if (dialog->imap_port_.text().empty() || dialog->imap_port_.text().equals(old_port.view())) {
    String port(dialog->allocator());
    port.append_uint(new_default);
    dialog->imap_port_.set_text(port.view());
  }
  dialog->shown_protocol_ = next;
  dialog->update_protocol_label();
  dialog->message_.set_text("The password and token are kept for this session only.");
}

void EmailAccountDialog::on_save(void* self, Control&) {
  auto* dialog = static_cast<EmailAccountDialog*>(self);
  uint16_t smtp_port = 0, imap_port = 0;
  if (!parse_port(dialog->smtp_port_.text(), &smtp_port) || !parse_port(dialog->imap_port_.text(), &imap_port)) {
    dialog->message_.set_text("Enter a port from 1 to 65535.");
    return;
  }
  const int32_t selected = dialog->protocol_.selected_index();
  const network::mail::MailProtocol protocol = selected >= 0 && selected <= static_cast<int32_t>(network::mail::MailProtocol::Exchange)
                                                   ? static_cast<network::mail::MailProtocol>(selected) : network::mail::MailProtocol::Imap;
  const network::mail::MailSecurity incoming_security = static_cast<network::mail::MailSecurity>(
      dialog->imap_security_.selected_index() < 0 ? 2 : dialog->imap_security_.selected_index());
  if (protocol == network::mail::MailProtocol::Exchange && incoming_security == network::mail::MailSecurity::StartTls) {
    dialog->message_.set_text("Exchange uses Plain or TLS, not STARTTLS.");
    return;
  }
  network::mail::MailAccount next(dialog->allocator());
  if (!next.address.assign(dialog->address_.text()) || !next.smtp_host.assign(dialog->smtp_host_.text()) ||
      !next.imap_host.assign(dialog->imap_host_.text()) || !next.user.assign(dialog->user_.text()) ||
      !next.password.assign(dialog->password_.text()) || !next.oauth_token.assign(dialog->oauth_token_.text())) {
    dialog->message_.set_text("The settings could not be saved: out of memory.");
    return;
  }
  next.incoming_protocol = protocol;
  next.smtp_port = smtp_port;
  next.imap_port = imap_port;
  next.smtp_security = static_cast<network::mail::MailSecurity>(dialog->smtp_security_.selected_index() < 0 ? 1 : dialog->smtp_security_.selected_index());
  next.imap_security = incoming_security;
  if (!dialog->account_.copy_from(next)) {
    dialog->message_.set_text("The settings could not be saved: out of memory.");
    return;
  }
  dialog->finish(true);
}

void EmailAccountDialog::on_cancel(void* self, Control&) { static_cast<EmailAccountDialog*>(self)->finish(false); }

void EmailAccountDialog::layout() {
  Frame::layout();
  const Rect2D area = client_rect();
  const int32_t x = area.x, y0 = area.y, width = static_cast<int32_t>(area.width);
  int32_t y = y0;
  const int32_t field_x = x + kLabelWidth, field_width = width - kLabelWidth;
  place(address_label_, rect(x, y, kLabelWidth, kRow));
  place(address_, rect(field_x, y, field_width, kRow));
  y += kRow + kGap;

  place(smtp_label_, rect(x, y, kLabelWidth, kRow));
  place(smtp_host_, rect(field_x, y, field_width - 64 - 150 - kGap * 2, kRow));
  int32_t px = field_x + (field_width - 64 - 150 - kGap * 2) + kGap;
  place(smtp_port_, rect(px, y, 64, kRow));
  px += 64 + kGap;
  place(smtp_security_, rect(px, y, 150, kRow));
  y += kRow + kGap;

  place(protocol_label_, rect(x, y, kLabelWidth, kRow));
  place(protocol_, rect(field_x, y, field_width, kRow));
  y += kRow + kGap;

  place(imap_label_, rect(x, y, kLabelWidth, kRow));
  place(imap_host_, rect(field_x, y, field_width - 64 - 150 - kGap * 2, kRow));
  px = field_x + (field_width - 64 - 150 - kGap * 2) + kGap;
  place(imap_port_, rect(px, y, 64, kRow));
  px += 64 + kGap;
  place(imap_security_, rect(px, y, 150, kRow));
  y += kRow + kGap + 4;

  place(login_label_, rect(x, y, kLabelWidth, kRow));
  place(user_, rect(x, y, (width - kGap) / 2, kRow));
  place(password_, rect(x + (width - kGap) / 2 + kGap, y, (width - kGap) / 2, kRow));
  y += kRow + kGap;

  place(oauth_label_, rect(x, y, kLabelWidth, kRow));
  place(oauth_token_, rect(field_x, y, field_width, kRow));
  y += kRow + kGap + 6;

  place(message_, rect(x, y, width, kRow));
  y += kRow + kGap;
  place(save_, rect(x, area.y + static_cast<int32_t>(area.height) - 28, 84, 28));
  place(cancel_, rect(x + 84 + kGap, area.y + static_cast<int32_t>(area.height) - 28, 84, 28));
}

}  // namespace desktop
