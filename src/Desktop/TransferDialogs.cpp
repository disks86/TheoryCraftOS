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

#include "Desktop/TransferDialogs.hpp"
#include "Desktop/Format.hpp"
#include "Gui/Painter.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace desktop {

using namespace gui;

namespace {

constexpr int32_t kPad = 12, kLine = 22, kButtonHeight = 26, kGap = 8;

Rect2D rect(int32_t x, int32_t y, int32_t width, int32_t height) {
  return {x, y, static_cast<uint32_t>(width > 0 ? width : 0), static_cast<uint32_t>(height > 0 ? height : 0)};
}

// In the middle of the manager's area, a third of the way down.
Rect2D centered(const WindowManager& manager, int32_t width, int32_t height) {
  const Rect2D area = manager.dialog_area();
  const int32_t free_w = static_cast<int32_t>(area.width) - width, free_h = static_cast<int32_t>(area.height) - height;
  return {area.x + (free_w > 0 ? free_w / 2 : 0), area.y + (free_h > 0 ? free_h / 3 : 0), static_cast<uint32_t>(width), static_cast<uint32_t>(height)};
}

void make_dialog(Frame& frame, StringView title) {
  frame.set_title(title);
  frame.set_minimize_enabled(false);
  frame.set_maximize_enabled(false);
  frame.set_resizable(false);
  frame.set_escape_closes(true);
  frame.set_in_taskbar(false);
}

// Two buttons of the same width at the bottom right, wide enough for the longer text.
void place_buttons(const Rect2D& area, Button& first, Button& second, void (*place)(Control&, const Rect2D&)) {
  const int32_t a = first.preferred_size().width, b = second.preferred_size().width;
  int32_t width = a > b ? a : b;
  width = width < 96 ? 96 : width;
  const int32_t right = area.x + static_cast<int32_t>(area.width), y = area.y + static_cast<int32_t>(area.height) - kButtonHeight;
  place(first, rect(right - 2 * width - kGap, y, width, kButtonHeight));
  place(second, rect(right - width, y, width, kButtonHeight));
}

}  // namespace

bool format_ssh_fingerprint(const uint8_t* fingerprint, String* out) {
  static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const ConstByteView bytes(fingerprint, 32);
  if (!out->assign("SHA256:")) [[unlikely]] return false;
  // 32 bytes: ten groups of three, then two bytes that make three characters (the '=' that would pad them is left out, as OpenSSH does).
  for (uint64_t i = 0; i < 30; i += 3) {
    const uint32_t group = static_cast<uint32_t>(bytes[i]) << 16 | static_cast<uint32_t>(bytes[i + 1]) << 8 | bytes[i + 2];
    const char text[4] = {kAlphabet[group >> 18], kAlphabet[(group >> 12) & 63], kAlphabet[(group >> 6) & 63], kAlphabet[group & 63]};
    if (!out->append(StringView(text, 4))) [[unlikely]] return false;
  }
  const uint32_t last = static_cast<uint32_t>(bytes[30]) << 16 | static_cast<uint32_t>(bytes[31]) << 8;
  const char text[3] = {kAlphabet[last >> 18], kAlphabet[(last >> 12) & 63], kAlphabet[(last >> 6) & 63]};
  return out->append(StringView(text, 3));
}

bool format_certificate_fingerprint(const uint8_t* fingerprint, bool second_half, String* out) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  const ConstByteView bytes = ConstByteView(fingerprint, 32).subview(second_half ? 16 : 0, 16);
  out->clear();
  for (uint64_t i = 0; i < bytes.size(); ++i) {
    const char pair[3] = {kHex[bytes[i] >> 4], kHex[bytes[i] & 15], ':'};
    if (!out->append(StringView(pair, i + 1 < bytes.size() ? 3 : 2))) [[unlikely]] return false;
  }
  return true;
}

// --- ServerIdentityDialog

ServerIdentityDialog::ServerIdentityDialog(allocators::IAllocator& allocator)
    : Frame(allocator), heading_(allocator), advice_(allocator), advice2_(allocator), kind_(allocator), line1_(allocator), line2_(allocator), trust_(allocator), cancel_(allocator) {
  make_dialog(*this, "Server Identity");
  set_padding(Insets::all(kPad));
  trust_.set_text("Trust and Connect");
  cancel_.set_text("Cancel");
  cancel_.set_default(true);
  trust_.on_click(Handler::immediate(&ServerIdentityDialog::on_trust, this));
  cancel_.on_click(Handler::immediate(&ServerIdentityDialog::on_cancel, this));
  Control* const parts[] = {&heading_, &advice_, &advice2_, &kind_, &line1_, &line2_, &trust_, &cancel_};
  for (Control* part : parts) add(part);
}

bool ServerIdentityDialog::show(WindowManager& manager, StringView server, const uint8_t* fingerprint, bool ssh, bool changed, Handler result) {
  UiGuard lock(&manager);
  if (showing() || !fingerprint) return false;
  __atomic_store_n(&accepted_, false, __ATOMIC_RELEASE);
  on_closed(result);
  String text(allocator());
  if (!format_message(&text, changed ? "\"%1\" is not the server it was last time." : "\"%1\" has not been connected to before.", server)) [[unlikely]] return false;
  heading_.set_text(text.view());
  // (whole sentences per line: the two lines of a case are one thought, but neither is cut out of the other)
  advice_.set_text(changed ? "Its identity has changed. Someone may be pretending to be it." : "Compare the fingerprint below with the one its owner gave you.");
  advice2_.set_text(changed ? "Trust it only if you know that its key was replaced." : "Trust the server only if they are the same.");
  kind_.set_text(ssh ? "Host key fingerprint (SHA-256):" : "Certificate fingerprint (SHA-256):");
  String line1(allocator()), line2(allocator());
  if (ssh ? !format_ssh_fingerprint(fingerprint, &line1) : (!format_certificate_fingerprint(fingerprint, false, &line1) || !format_certificate_fingerprint(fingerprint, true, &line2)))
    [[unlikely]] return false;
  line1_.set_text(line1.view());
  line2_.set_text(line2.view());
  set_bounds(centered(manager, kWidth, kHeight));
  if (!manager.add_window(this, /*modal=*/true)) return false;
  if (Window* win = window()) {
    win->layout();
    win->set_focus(&cancel_);
  }
  return true;
}

void ServerIdentityDialog::on_trust(void* self, Control&) {
  auto* d = static_cast<ServerIdentityDialog*>(self);
  __atomic_store_n(&d->accepted_, true, __ATOMIC_RELEASE);
  d->close();
}

void ServerIdentityDialog::on_cancel(void* self, Control&) {
  auto* d = static_cast<ServerIdentityDialog*>(self);
  __atomic_store_n(&d->accepted_, false, __ATOMIC_RELEASE);
  d->close();
}

// Enter presses the default button, Cancel - unless the keyboard is on Trust and Connect, which Enter then presses (guidelines, 11.2).
bool ServerIdentityDialog::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kEnter || args.usage == hardware::key::kKeypadEnter) {
    (trust_.focused() ? trust_ : cancel_).click();
    return true;
  }
  return Frame::on_key(args);
}

void ServerIdentityDialog::layout() {
  Frame::layout();
  const Rect2D area = client_rect();
  const int32_t width = static_cast<int32_t>(area.width);
  int32_t y = area.y;
  Label* const lines[] = {&heading_, &advice_, &advice2_};
  for (Label* line : lines) {
    place(*line, rect(area.x, y, width, kLine));
    y += kLine;
  }
  y += kGap;
  place(kind_, rect(area.x, y, width, kLine));
  y += kLine;
  place(line1_, rect(area.x + kPad, y, width - kPad, kLine));
  y += kLine;
  place(line2_, rect(area.x + kPad, y, width - kPad, kLine));
  place_buttons(area, trust_, cancel_, &Control::place);
}

// --- FileExistsDialog

FileExistsDialog::FileExistsDialog(allocators::IAllocator& allocator)
    : Frame(allocator), heading_(allocator), place_(allocator), source_(allocator), target_(allocator), question_(allocator),
      choices_{RadioButton(allocator), RadioButton(allocator), RadioButton(allocator), RadioButton(allocator), RadioButton(allocator)}, all_(allocator), ok_(allocator), cancel_(allocator) {
  make_dialog(*this, "File Already Exists");
  set_padding(Insets::all(kPad));
  question_.set_text("What should happen to the file that is there?");
  static const char* const kTexts[kChoices] = {"Replace it", "Replace it if the new file is newer or of another size", "Resume: add what is missing to it", "Keep both: give the new file another name",
                                               "Skip this file"};
  add(&heading_);
  add(&place_);
  add(&source_);
  add(&target_);
  add(&question_);
  for (uint32_t i = 0; i < kChoices; ++i) {
    choices_[i].set_text(kTexts[i]);
    choices_[i].set_group(&group_);
    add(&choices_[i]);
  }
  all_.set_text("Do the same for every file in the queue");
  ok_.set_text("OK");
  ok_.set_default(true);
  cancel_.set_text("Cancel");
  ok_.on_click(Handler::immediate(&FileExistsDialog::on_ok, this));
  cancel_.on_click(Handler::immediate(&FileExistsDialog::on_cancel, this));
  add(&all_);
  add(&ok_);
  add(&cancel_);
  choose(TransferEngine::IfExists::Skip);
}

TransferEngine::IfExists FileExistsDialog::action() const {
  const int32_t index = group_.selected_index();
  return kActions[index >= 0 && static_cast<uint32_t>(index) < kChoices ? index : kChoices - 1];
}

void FileExistsDialog::choose(TransferEngine::IfExists action) {
  UiGuard lock(this);
  for (uint32_t i = 0; i < kChoices; ++i)
    if (kActions[i] == action) group_.select(i);
}

bool FileExistsDialog::show(WindowManager& manager, const TransferEngine::Item& item, Handler result) {
  UiGuard lock(&manager);
  if (showing()) return false;
  __atomic_store_n(&accepted_, false, __ATOMIC_RELEASE);
  on_closed(result);
  item_id_ = item.id;
  const StringView target = item.target.view();
  const uint64_t slash = target.rfind('/');
  const StringView name = slash == StringView::npos ? target : target.substr(slash + 1);
  String text(allocator()), size(allocator()), time(allocator());
  if (!format_message(&text, "\"%1\" is already there.", name)) [[unlikely]] return false;
  heading_.set_text(text.view());
  // The folder it is in, as this computer's file system names it (a server's folder is under /SFTP or /FTPS).
  if (!format_message(&text, "In: %1", slash == StringView::npos || slash == 0 ? StringView("/") : target.first(slash))) [[unlikely]] return false;
  place_.set_text(text.view());
  auto describe = [&](StringView pattern, StringView pattern_without_time, uint64_t bytes, uint64_t modified, Label& label) {
    if (!format_size(bytes, &size) || !format_unix_time(modified, &time) || !format_message(&text, modified ? pattern : pattern_without_time, size.view(), time.view())) [[unlikely]] return false;
    label.set_text(text.view());
    return true;
  };
  if (!describe("New file: %1, changed %2", "New file: %1", item.size, item.source_modified, source_) ||
      !describe("File that is there: %1, changed %2", "File that is there: %1", item.target_size, item.target_modified, target_)) [[unlikely]] return false;
  // Resuming only makes sense onto something shorter.
  const bool can_resume = item.target_size < item.size;
  for (uint32_t i = 0; i < kChoices; ++i) choices_[i].set_enabled(kActions[i] != TransferEngine::IfExists::Resume || can_resume);
  if (!can_resume && action() == TransferEngine::IfExists::Resume) choose(TransferEngine::IfExists::Skip);
  set_bounds(centered(manager, kWidth, kHeight));
  if (!manager.add_window(this, /*modal=*/true)) return false;
  if (Window* win = window()) {
    win->layout();
    const int32_t chosen = group_.selected_index();
    win->set_focus(&choices_[chosen >= 0 ? chosen : 0]);
  }
  return true;
}

void FileExistsDialog::on_ok(void* self, Control&) {
  auto* d = static_cast<FileExistsDialog*>(self);
  __atomic_store_n(&d->accepted_, true, __ATOMIC_RELEASE);
  d->close();
}

void FileExistsDialog::on_cancel(void* self, Control&) {
  auto* d = static_cast<FileExistsDialog*>(self);
  __atomic_store_n(&d->accepted_, false, __ATOMIC_RELEASE);
  d->close();
}

bool FileExistsDialog::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kEnter || args.usage == hardware::key::kKeypadEnter) {
    (cancel_.focused() ? cancel_ : ok_).click();
    return true;
  }
  return Frame::on_key(args);
}

void FileExistsDialog::layout() {
  Frame::layout();
  const Rect2D area = client_rect();
  const int32_t width = static_cast<int32_t>(area.width);
  int32_t y = area.y;
  Label* const lines[] = {&heading_, &place_, &source_, &target_};
  for (Label* line : lines) {
    place(*line, rect(area.x, y, width, kLine));
    y += kLine;
  }
  y += kGap;
  place(question_, rect(area.x, y, width, kLine));
  y += kLine;
  for (RadioButton& choice : choices_) {
    place(choice, rect(area.x + kPad, y, width - kPad, kLine));
    y += kLine;
  }
  y += kGap;
  place(all_, rect(area.x, y, width, kLine));
  place_buttons(area, ok_, cancel_, &Control::place);
}

}  // namespace desktop
