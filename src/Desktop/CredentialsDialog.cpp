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

#include "Desktop/CredentialsDialog.hpp"
#include "Desktop/Format.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace desktop {

using namespace gui;

CredentialsDialog::CredentialsDialog(allocators::IAllocator& allocator)
    : Frame(allocator), heading_(allocator), note_(allocator), user_label_(allocator), password_label_(allocator),
      note_more_{Label(allocator), Label(allocator), Label(allocator), Label(allocator), Label(allocator)}, note_text_(allocator), note_storage_(allocator),
      user_row_(allocator), password_row_(allocator), spacer_(allocator), gap_(allocator), buttons_(allocator), user_(allocator), password_(allocator),
      ok_(allocator), cancel_(allocator), server_(allocator) {
  static_assert(sizeof(note_more_) / sizeof(note_more_[0]) == kNoteLines - 1);
  set_title("Sign In");
  set_minimize_enabled(false);
  set_maximize_enabled(false);
  set_resizable(false);
  set_escape_closes(true);
  set_padding(Insets::all(10));

  heading_.set_dock(DockStyle::Top);
  heading_.set_size(0, 22);
  note_.set_dock(DockStyle::Top);
  note_.set_size(0, kLineHeight);
  for (Label& line : note_more_) {
    line.set_dock(DockStyle::Top);
    line.set_size(0, kLineHeight);
    line.set_visible(false);   // (only the lines a wrapped note needs are shown)
  }

  user_label_.set_text("User name:");
  user_label_.set_dock(DockStyle::Left);
  user_label_.set_size(100, 0);
  user_.set_dock(DockStyle::Fill);
  user_.set_max_length(128);
  user_row_.set_style(PanelStyle::Transparent);
  user_row_.set_dock(DockStyle::Top);
  user_row_.set_size(0, 28);
  user_row_.add(&user_label_);
  user_row_.add(&user_);

  password_label_.set_text("Password:");
  password_label_.set_dock(DockStyle::Left);
  password_label_.set_size(100, 0);
  password_.set_dock(DockStyle::Fill);
  password_.set_password(true);
  password_.set_max_length(128);
  password_row_.set_style(PanelStyle::Transparent);
  password_row_.set_dock(DockStyle::Top);
  password_row_.set_size(0, 28);
  password_row_.add(&password_label_);
  password_row_.add(&password_);

  // Buttons along the bottom, right-aligned: OK, then Cancel. OK is the default button (Enter).
  buttons_.set_dock(DockStyle::Bottom);
  buttons_.set_size(0, 28);
  spacer_.set_style(PanelStyle::Transparent);
  spacer_.set_dock(DockStyle::Fill);
  ok_.set_text("OK");
  ok_.set_size(96, 0);
  ok_.set_default(true);
  gap_.set_style(PanelStyle::Transparent);
  gap_.set_size(10, 0);
  cancel_.set_text("Cancel");
  cancel_.set_size(96, 0);
  cancel_.on_click(Handler::immediate(&CredentialsDialog::on_cancel, this));
  ok_.on_click(Handler::immediate(&CredentialsDialog::on_ok, this));
  buttons_.add(&spacer_);
  buttons_.add(&ok_);
  buttons_.add(&gap_);
  buttons_.add(&cancel_);

  add(&heading_);
  add(&note_);
  for (Label& line : note_more_) add(&line);
  add(&user_row_);
  add(&password_row_);
  add(&buttons_);
}

void CredentialsDialog::clear() {
  UiGuard lock(this);
  user_.set_text(StringView());
  password_.set_text(StringView());
}

bool CredentialsDialog::show(WindowManager& manager, StringView server, StringView note, StringView user, Handler result, Style style, StringView password) {
  UiGuard lock(&manager);
  if (showing()) return false;
  __atomic_store_n(&accepted_, false, __ATOMIC_RELEASE);
  on_closed(result);
  server_.assign(server);
  style_ = style;
  const bool ids = style == Style::UnixIds, change = style == Style::NewPassword;
  const bool document = style == Style::Document;
  set_title(change ? "Change Password" : document ? "Password" : "Sign In");
  String heading(allocator());
  format_message(&heading, ids ? "User and group IDs to use on %1." : change ? "The password of %2 on %1 has expired." : document ? "\"%1\" is protected by a password." : "Sign in to %1.", server, user);
  heading_.set_text(heading.view());
  set_note(note.empty() && change ? StringView("Type a new password twice.") : note);
  user_label_.set_text(ids ? "User ID:" : change ? "New password:" : "User name:");
  password_label_.set_text(ids ? "Group ID:" : change ? "Confirm password:" : "Password:");
  // (the labels as wide as the longer of the two needs, so both boxes start at the same place)
  const int32_t a = Painter::text_width(user_label_.text()), b = Painter::text_width(password_label_.text());
  const int32_t label_w = (a > b ? a : b) + Painter::kGlyphWidth < 100 ? 100 : (a > b ? a : b) + Painter::kGlyphWidth;
  user_label_.set_size(label_w, 0);
  password_label_.set_size(label_w, 0);
  user_.set_password(change);
  password_.set_password(!ids);
  const bool password_only = style == Style::PasswordOnly || document;
  user_row_.set_visible(!document);
  user_.set_text(change || password_only ? StringView() : ids && user.empty() ? StringView("65534") : user);
  user_.set_enabled(!password_only);
  user_label_.set_enabled(!password_only);
  password_.set_text(ids ? (password.empty() ? StringView("65534") : password) : StringView());
  const int32_t h = height();
  const int32_t area_w = static_cast<int32_t>(manager.dialog_area().width), area_h = static_cast<int32_t>(manager.dialog_area().height);
  set_bounds({manager.dialog_area().x + ((area_w - kWidth) / 2 > 0 ? (area_w - kWidth) / 2 : 0), manager.dialog_area().y + ((area_h - h) / 3 > 0 ? (area_h - h) / 3 : 0),
              static_cast<uint32_t>(kWidth), static_cast<uint32_t>(h)});
  if (!manager.add_window(this, /*modal=*/true)) return false;
  if (Window* win = window()) {
    win->layout();
    win->set_focus((user.empty() || change) && !password_only ? static_cast<Control*>(&user_) : static_cast<Control*>(&password_));
  }
  return true;
}

int32_t CredentialsDialog::height() const { return kHeight + static_cast<int32_t>(note_lines_ - 1) * kLineHeight; }

void CredentialsDialog::set_note(StringView note) {
  (void)note_text_.assign(note);
  if (style_ != Style::NewPassword) {
    // (one line, as it always was)
    note_.set_text(note);
    for (Label& line : note_more_) {
      line.set_text(StringView());
      line.set_visible(false);
    }
    note_lines_ = 1;
    return;
  }
  // Words wrapped to the width inside the padding; one longer than a line is cut. Lines are slices of note_storage_, one after the other.
  const int32_t width = kWidth - 20;
  note_storage_.clear();
  uint64_t starts[kNoteLines] = {}, lengths[kNoteLines] = {};
  uint32_t count = 0;
  uint64_t pos = 0;
  const uint64_t n = note.size();
  while (pos < n && count < static_cast<uint32_t>(kNoteLines)) {
    while (pos < n && note[pos] == ' ') ++pos;
    if (pos >= n) break;
    uint64_t end = pos, fit = pos;
    // The longest run of whole words that fits.
    while (end < n) {
      uint64_t word = end;
      while (word < n && note[word] == ' ') ++word;
      uint64_t stop = word;
      while (stop < n && note[stop] != ' ') ++stop;
      if (Painter::text_width(note.substr(pos, stop - pos)) > width) break;
      end = fit = stop;
    }
    if (fit == pos) {   // one word wider than the line
      fit = pos;
      while (fit < n && Painter::text_width(note.substr(pos, fit + 1 - pos)) <= width) ++fit;
      if (fit == pos) fit = pos + 1;
    }
    starts[count] = note_storage_.size();
    (void)note_storage_.append(note.substr(pos, fit - pos));
    lengths[count++] = fit - pos;
    pos = fit;
  }
  note_lines_ = count ? count : 1;
  const StringView all = note_storage_.view();
  note_.set_text(count ? all.substr(starts[0], lengths[0]) : StringView());
  for (uint32_t i = 1; i < static_cast<uint32_t>(kNoteLines); ++i) {
    Label& line = note_more_[i - 1];
    line.set_text(i < count ? all.substr(starts[i], lengths[i]) : StringView());
    line.set_visible(i < note_lines_);
  }
  if (Window* win = window()) win->layout();   // (shown already: the rows move for the lines)
}

namespace {
bool is_number(StringView text) {
  if (text.empty()) return false;
  for (const char c : text)
    if (c < '0' || c > '9') return false;
  return true;
}
}  // namespace

void CredentialsDialog::on_ok(void* self, Control&) {
  auto* d = static_cast<CredentialsDialog*>(self);
  // What cannot be right is said here, with the focus in the box at fault, instead of being sent to the server and coming back as a refusal.
  const bool ids = d->style_ == Style::UnixIds;
  TextBox* fault = nullptr;
  const char* what = nullptr;
  if (ids && !is_number(d->user_.text())) {
    fault = &d->user_;
    what = "Type the user ID, a number such as 1000.";
  } else if (ids && !is_number(d->password_.text())) {
    fault = &d->password_;
    what = "Type the group ID, a number such as 100.";
  } else if (d->style_ == Style::Login && d->user_.text().empty()) {
    fault = &d->user_;
    what = "Type your user name for this server.";
  } else if (d->style_ == Style::NewPassword && d->user_.text().empty()) {
    fault = &d->user_;
    what = "Type the new password.";
  } else if (d->style_ == Style::NewPassword && d->password_.text().empty()) {
    fault = &d->password_;
    what = "Type the new password again, to confirm it.";
  } else if (d->style_ == Style::NewPassword && !d->user_.text().equals(d->password_.text())) {
    // (which of the two is wrong cannot be told: both again)
    d->user_.set_text(StringView());
    d->password_.set_text(StringView());
    fault = &d->user_;
    what = "The two passwords are not the same. Type them again.";
  }
  if (fault) {
    d->set_note(what);
    if (Window* win = d->window()) win->set_focus(fault);
    return;
  }
  __atomic_store_n(&d->accepted_, true, __ATOMIC_RELEASE);
  d->close();
}

void CredentialsDialog::on_cancel(void* self, Control&) {
  auto* d = static_cast<CredentialsDialog*>(self);
  __atomic_store_n(&d->accepted_, false, __ATOMIC_RELEASE);
  d->close();
}

bool CredentialsDialog::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kEnter) {   // (in a text box too: Enter signs in)
    ok_.click();
    return true;
  }
  return Frame::on_key(args);
}

}  // namespace desktop
