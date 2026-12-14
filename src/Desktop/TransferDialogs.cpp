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

constexpr int32_t kPad = 12, kLine = 22, kCommandHeight = gui::Painter::kControlHeight, kGap = 8;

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
  const int32_t right = area.x + static_cast<int32_t>(area.width), y = area.y + static_cast<int32_t>(area.height) - kCommandHeight;
  place(first, rect(right - 2 * width - kGap, y, width, kCommandHeight));
  place(second, rect(right - width, y, width, kCommandHeight));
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

// --- FormDialog

FormDialog::FormDialog(allocators::IAllocator& allocator)
    : Frame(allocator), heading_(allocator), note_(allocator), note2_(allocator), message_(allocator),
      labels_{Label(allocator), Label(allocator), Label(allocator), Label(allocator), Label(allocator), Label(allocator), Label(allocator), Label(allocator)},
      boxes_{TextBox(allocator), TextBox(allocator), TextBox(allocator), TextBox(allocator), TextBox(allocator), TextBox(allocator), TextBox(allocator), TextBox(allocator)},
      extra_(allocator), ok_(allocator), cancel_(allocator) {
  make_dialog(*this, "File Transfer");
  set_padding(Insets::all(kPad));
  ok_.set_text("OK");
  ok_.set_default(true);
  cancel_.set_text("Cancel");
  ok_.on_click(Handler::immediate(&FormDialog::on_ok, this));
  cancel_.on_click(Handler::immediate(&FormDialog::on_cancel, this));
  extra_.on_click(Handler::immediate(&FormDialog::on_extra, this));
  add(&heading_);
  add(&note_);
  add(&note2_);
  for (uint32_t i = 0; i < kMaxRows; ++i) {   // (in the order Tab visits them)
    add(&labels_[i]);
    add(&boxes_[i]);
  }
  add(&message_);
  add(&ok_);
  add(&cancel_);
  add(&extra_);
}

void FormDialog::set_extra(StringView text, Handler handler) {
  UiGuard lock(this);
  extra_.set_text(text);
  extra_handler_ = handler;
  has_extra_ = !text.empty();
}

bool FormDialog::show(WindowManager& manager, StringView title, StringView heading, StringView note, StringView note2, const Row* rows, uint32_t count, StringView ok_text,
                      Handler check, Handler result) {
  UiGuard lock(&manager);
  if (showing() || count > kMaxRows) return false;
  __atomic_store_n(&accepted_, false, __ATOMIC_RELEASE);
  on_closed(result);
  check_ = check;
  count_ = count;
  set_title(title);
  heading_.set_text(heading);
  note_.set_text(note);
  note2_.set_text(note2);
  has_note_ = !note.empty();
  has_note2_ = !note2.empty();
  message_.set_text(StringView());
  ok_.set_text(ok_text.empty() ? StringView("OK") : ok_text);
  for (uint32_t i = 0; i < kMaxRows; ++i) {
    const bool used = i < count;
    labels_[i].set_visible(used);
    boxes_[i].set_visible(used);
    boxes_[i].set_password(used && rows[i].secret);
    boxes_[i].set_max_length(used ? rows[i].max_length : 0);
    boxes_[i].set_text(used ? rows[i].value : StringView());
    labels_[i].set_text(used ? rows[i].label : StringView());
  }
  note_.set_visible(has_note_);
  note2_.set_visible(has_note2_);
  extra_.set_visible(has_extra_);
  const int32_t height = 2 * kPad + 30 /* the title bar */ + kLine + (has_note_ ? kLine : 0) + (has_note2_ ? kLine : 0) + kGap + static_cast<int32_t>(count) * (kLine + kGap) + kLine + kGap +
                         kCommandHeight;
  set_bounds(centered(manager, kWidth, height));
  if (!manager.add_window(this, /*modal=*/true)) return false;
  if (Window* win = window()) {
    win->layout();
    if (count) {
      win->set_focus(&boxes_[0]);
      boxes_[0].select_all();
    } else {
      win->set_focus(&ok_);
    }
  }
  return true;
}

void FormDialog::reject(StringView message, uint32_t row) {
  UiGuard lock(this);
  rejected_ = true;
  message_.set_text(message);
  if (row < count_)
    if (Window* win = window()) {
      win->set_focus(&boxes_[row]);
      boxes_[row].select_all();
    }
}

void FormDialog::clear() {
  UiGuard lock(this);
  for (TextBox& box : boxes_) box.set_text(StringView());
}

void FormDialog::on_ok(void* self, Control&) {
  auto* d = static_cast<FormDialog*>(self);
  d->rejected_ = false;
  d->message_.set_text(StringView());
  d->check_(*d);
  if (d->rejected_ || !d->showing()) return;   // (refused, or the check closed the form itself)
  __atomic_store_n(&d->accepted_, true, __ATOMIC_RELEASE);
  d->close();
}

void FormDialog::on_cancel(void* self, Control&) {
  auto* d = static_cast<FormDialog*>(self);
  __atomic_store_n(&d->accepted_, false, __ATOMIC_RELEASE);
  d->close();
}

void FormDialog::on_extra(void* self, Control&) {
  auto* d = static_cast<FormDialog*>(self);
  d->extra_handler_(*d);
}

bool FormDialog::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kEnter || args.usage == hardware::key::kKeypadEnter) {
    (cancel_.focused() ? cancel_ : (extra_.focused() && has_extra_) ? extra_ : ok_).click();
    return true;
  }
  return Frame::on_key(args);
}

void FormDialog::layout() {
  Frame::layout();
  const Rect2D area = client_rect();
  const int32_t width = static_cast<int32_t>(area.width);
  int32_t y = area.y;
  place(heading_, rect(area.x, y, width, kLine));
  y += kLine;
  if (has_note_) {
    place(note_, rect(area.x, y, width, kLine));
    y += kLine;
  }
  if (has_note2_) {
    place(note2_, rect(area.x, y, width, kLine));
    y += kLine;
  }
  y += kGap;
  int32_t label = kLabelWidth;
  for (uint32_t i = 0; i < count_; ++i) {
    const int32_t wanted = labels_[i].preferred_size().width + kGap;
    label = wanted > label ? wanted : label;
  }
  label = label > kMaxLabelWidth ? kMaxLabelWidth : label;
  for (uint32_t i = 0; i < count_; ++i) {
    place(labels_[i], rect(area.x, y, label, kLine));
    place(boxes_[i], rect(area.x + label, y, width - label, kLine));
    y += kLine + kGap;
  }
  place(message_, rect(area.x, y, width, kLine));
  place_buttons(area, ok_, cancel_, &Control::place);
  if (has_extra_) {
    const int32_t wanted = extra_.preferred_size().width;
    place(extra_, rect(area.x, area.y + static_cast<int32_t>(area.height) - kCommandHeight, wanted < 96 ? 96 : wanted, kCommandHeight));
  }
}

// --- PermissionsDialog

PermissionsDialog::PermissionsDialog(allocators::IAllocator& allocator)
    : Frame(allocator), heading_(allocator), who_{Label(allocator), Label(allocator), Label(allocator)}, read_(allocator), write_(allocator), run_(allocator), number_label_(allocator),
      scope_label_(allocator), message_(allocator),
      bits_{CheckBox(allocator), CheckBox(allocator), CheckBox(allocator), CheckBox(allocator), CheckBox(allocator), CheckBox(allocator), CheckBox(allocator), CheckBox(allocator),
            CheckBox(allocator)},
      number_(allocator), scope_(allocator), ok_(allocator), cancel_(allocator) {
  make_dialog(*this, "File Permissions");
  set_padding(Insets::all(kPad));
  static const char* const kWho[3] = {"Owner:", "Group:", "Everyone else:"};
  for (uint32_t i = 0; i < 3; ++i) who_[i].set_text(kWho[i]);
  // (each box says whose permission it is, so that it reads right on its own: with a screen reader, or when Tab lands on it)
  static const char* const kTexts[kBits] = {"Read", "Write", "Run or enter", "Read", "Write", "Run or enter", "Read", "Write", "Run or enter"};
  number_label_.set_text("As a number (octal):");
  scope_label_.set_text("Apply to:");
  number_.set_max_length(4);
  static const char* const kScopes[4] = {"Only what is chosen", "What is chosen and everything inside", "What is chosen and the files inside", "What is chosen and the folders inside"};
  for (const char* scope : kScopes) scope_.add_item(scope);
  scope_.set_selected_index(0);
  ok_.set_text("OK");
  ok_.set_default(true);
  cancel_.set_text("Cancel");
  ok_.on_click(Handler::immediate(&PermissionsDialog::on_ok, this));
  cancel_.on_click(Handler::immediate(&PermissionsDialog::on_cancel, this));
  number_.on_changed(Handler::immediate(&PermissionsDialog::on_number, this));
  add(&heading_);
  for (uint32_t group = 0; group < 3; ++group) {
    add(&who_[group]);
    for (uint32_t bit = 0; bit < 3; ++bit) {
      CheckBox& box = bits_[group * 3 + bit];
      box.set_text(kTexts[group * 3 + bit]);
      box.on_changed(Handler::immediate(&PermissionsDialog::on_bit, this));
      add(&box);
    }
  }
  add(&number_label_);
  add(&number_);
  add(&scope_label_);
  add(&scope_);
  add(&message_);
  add(&ok_);
  add(&cancel_);
}

TransferEngine::ModeScope PermissionsDialog::scope() const {
  const int32_t index = scope_.selected_index();
  return scope_.enabled() && index > 0 && index < 4 ? static_cast<TransferEngine::ModeScope>(index) : TransferEngine::ModeScope::OnlyThis;
}

// The boxes and the number show `mode` (the bits above the nine - setuid, setgid, sticky - are kept and show in the number only).
void PermissionsDialog::set_mode(uint16_t mode) {
  UiGuard lock(this);
  mode_ = static_cast<uint16_t>(mode & 07777);
  syncing_ = true;
  for (uint32_t i = 0; i < kBits; ++i) bits_[i].set_checked((mode_ >> (8 - i)) & 1);
  char digits[4];
  uint32_t count = 0;
  if (mode_ & 07000) digits[count++] = static_cast<char>('0' + ((mode_ >> 9) & 7));
  digits[count++] = static_cast<char>('0' + ((mode_ >> 6) & 7));
  digits[count++] = static_cast<char>('0' + ((mode_ >> 3) & 7));
  digits[count++] = static_cast<char>('0' + (mode_ & 7));
  number_.set_text(StringView(digits, count));
  syncing_ = false;
}

bool PermissionsDialog::read_number(uint16_t* mode) const {
  const StringView text = number_.text().trimmed();
  if (text.size() < 3 || text.size() > 4) return false;
  uint32_t value = 0;
  for (char c : text) {
    if (static_cast<uint32_t>(c - '0') >= 8) return false;
    value = value * 8 + static_cast<uint32_t>(c - '0');
  }
  *mode = static_cast<uint16_t>(value);
  return true;
}

void PermissionsDialog::on_bit(void* self, Control&) {
  auto* d = static_cast<PermissionsDialog*>(self);
  if (d->syncing_) return;
  uint16_t mode = static_cast<uint16_t>(d->mode_ & 07000);
  for (uint32_t i = 0; i < kBits; ++i) mode = static_cast<uint16_t>(mode | (d->bits_[i].checked() ? 1u << (8 - i) : 0u));
  d->message_.set_text(StringView());
  d->set_mode(mode);
}

void PermissionsDialog::on_number(void* self, Control&) {
  auto* d = static_cast<PermissionsDialog*>(self);
  if (d->syncing_) return;
  uint16_t mode = 0;
  if (!d->read_number(&mode)) return;   // (not a whole number yet: OK says so if it stays that way)
  UiGuard lock(d);
  d->mode_ = mode;
  d->syncing_ = true;
  for (uint32_t i = 0; i < kBits; ++i) d->bits_[i].set_checked((mode >> (8 - i)) & 1);
  d->syncing_ = false;
  d->message_.set_text(StringView());
}

bool PermissionsDialog::show(WindowManager& manager, StringView name, uint32_t count, uint16_t mode, bool known, bool folders, Handler result) {
  UiGuard lock(&manager);
  if (showing() || count == 0) return false;
  __atomic_store_n(&accepted_, false, __ATOMIC_RELEASE);
  on_closed(result);
  String text(allocator()), number(allocator());
  if (count == 1 ? !format_message(&text, "Permissions of \"%1\":", name) : (!number.append_uint(count) || !format_message(&text, "Permissions of the %1 chosen items:", number.view())))
    [[unlikely]] return false;
  heading_.set_text(text.view());
  message_.set_text(known ? StringView() : StringView("The server did not say what the permissions are now."));
  set_mode(known ? mode : 0644);
  scope_.set_selected_index(0);
  scope_.set_enabled(folders);
  scope_label_.set_enabled(folders);
  set_bounds(centered(manager, kWidth, kHeight));
  if (!manager.add_window(this, /*modal=*/true)) return false;
  if (Window* win = window()) {
    win->layout();
    win->set_focus(&bits_[0]);
  }
  return true;
}

void PermissionsDialog::on_ok(void* self, Control&) {
  auto* d = static_cast<PermissionsDialog*>(self);
  uint16_t mode = 0;
  if (!d->read_number(&mode)) {
    d->message_.set_text("The number is three or four digits from 0 to 7, such as 644 or 755.");
    if (Window* win = d->window()) win->set_focus(&d->number_);
    d->number_.select_all();
    return;
  }
  d->mode_ = mode;
  __atomic_store_n(&d->accepted_, true, __ATOMIC_RELEASE);
  d->close();
}

void PermissionsDialog::on_cancel(void* self, Control&) {
  auto* d = static_cast<PermissionsDialog*>(self);
  __atomic_store_n(&d->accepted_, false, __ATOMIC_RELEASE);
  d->close();
}

bool PermissionsDialog::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kEnter || args.usage == hardware::key::kKeypadEnter) {
    (cancel_.focused() ? cancel_ : ok_).click();
    return true;
  }
  return Frame::on_key(args);
}

void PermissionsDialog::layout() {
  Frame::layout();
  const Rect2D area = client_rect();
  const int32_t width = static_cast<int32_t>(area.width), label = 120, box = (width - label) / 3;
  int32_t y = area.y;
  place(heading_, rect(area.x, y, width, kLine));
  y += kLine + kGap;
  for (uint32_t group = 0; group < 3; ++group) {
    place(who_[group], rect(area.x, y, label, kLine));
    for (uint32_t bit = 0; bit < 3; ++bit) place(bits_[group * 3 + bit], rect(area.x + label + static_cast<int32_t>(bit) * box, y, box, kLine));
    y += kLine + 4;
  }
  y += kGap;
  place(number_label_, rect(area.x, y, 170, kLine));
  place(number_, rect(area.x + 170, y, 70, kLine));
  y += kLine + kGap;
  place(scope_label_, rect(area.x, y, label, kLine));
  place(scope_, rect(area.x + label, y, width - label, kLine));
  y += kLine + kGap;
  place(message_, rect(area.x, y, width, kLine));
  place_buttons(area, ok_, cancel_, &Control::place);
}

// --- KeyAgentDialog

KeyAgentDialog::KeyAgentDialog(allocators::IAllocator& allocator)
    : Frame(allocator), heading_(allocator), message_(allocator), list_(allocator), add_(allocator), remove_(allocator), remove_all_(allocator), close_(allocator),
      fingerprints_(allocator), selected_(allocator) {
  make_dialog(*this, "Key Agent");
  set_padding(Insets::all(kPad));
  heading_.set_text("Keys that sign in to SSH servers until they are removed or the computer is shut down:");
  list_.set_view_mode(ViewMode::Details);
  list_.add_column("Name", 190);
  list_.add_column("Type", 130);
  list_.add_column("Fingerprint", 320);
  list_.on_selection_changed(Handler::immediate(&KeyAgentDialog::on_picked, this));
  add_.set_text("Add Key...");
  remove_.set_text("Remove");
  remove_all_.set_text("Remove All...");
  close_.set_text("Close");
  close_.set_default(true);
  close_.on_click(Handler::immediate(&KeyAgentDialog::on_close, this));
  remove_.on_click(Handler::immediate(&KeyAgentDialog::on_remove_click, this));
  add(&heading_);
  add(&list_);
  add(&add_);
  add(&remove_);
  add(&remove_all_);
  add(&message_);
  add(&close_);
  update();
}

bool KeyAgentDialog::show(WindowManager& manager, Handler closed) {
  UiGuard lock(&manager);
  if (showing()) return false;
  on_closed(closed);
  message_.set_text(StringView());
  set_bounds(centered(manager, kWidth, kHeight));
  if (!manager.add_window(this, /*modal=*/true)) return false;
  if (Window* win = window()) {
    win->layout();
    // (the list when it has something to choose, else the one thing there is to do)
    if (list_.item_count()) win->set_focus(&list_);
    else win->set_focus(&add_);
  }
  return true;
}

void KeyAgentDialog::set_keys(const List<TransferAgentKey>& keys) {
  UiGuard lock(this);
  String chosen(allocator());
  static_cast<void>(chosen.assign(selected_.view()));
  list_.clear_items();
  fingerprints_.clear();
  int32_t choose = -1;
  for (const TransferAgentKey& key : keys.view()) {
    String print(allocator());
    const StringView cells[] = {key.name.view(), key.type.view(), key.fingerprint.view()};
    const int32_t row = list_.add_item(cells, 3, ItemIcon::File);
    if (row < 0 || !print.assign(key.fingerprint.view()) || !fingerprints_.push_back(util::move(print))) [[unlikely]] break;
    if (!chosen.empty() && key.fingerprint.view().equals(chosen.view())) choose = row;
  }
  if (choose < 0 && list_.item_count()) choose = 0;
  if (choose >= 0) list_.select_item(choose);
  update();
}

void KeyAgentDialog::update() {
  const int32_t row = list_.selected_item();
  const bool chosen = row >= 0 && static_cast<uint64_t>(row) < fingerprints_.count();
  static_cast<void>(selected_.assign(chosen ? fingerprints_[static_cast<uint64_t>(row)].view() : StringView()));
  if (remove_.enabled() != chosen) remove_.set_enabled(chosen);
  const bool any = list_.item_count() > 0;
  if (remove_all_.enabled() != any) remove_all_.set_enabled(any);
}

void KeyAgentDialog::on_picked(void* self, Control&) { static_cast<KeyAgentDialog*>(self)->update(); }
void KeyAgentDialog::on_close(void* self, Control&) { static_cast<KeyAgentDialog*>(self)->close(); }
void KeyAgentDialog::on_remove_click(void* self, Control&) {
  auto* d = static_cast<KeyAgentDialog*>(self);
  if (!d->selected_.empty()) d->remove_handler_(*d);
}

bool KeyAgentDialog::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kDelete && list_.focused() && !selected_.empty()) {
    remove_handler_(*this);
    return true;
  }
  if (args.usage == hardware::key::kEnter || args.usage == hardware::key::kKeypadEnter) {
    Button* const buttons[] = {&add_, &remove_, &remove_all_};
    for (Button* button : buttons)
      if (button->focused()) {
        button->click();
        return true;
      }
    close_.click();
    return true;
  }
  return Frame::on_key(args);
}

void KeyAgentDialog::layout() {
  Frame::layout();
  const Rect2D area = client_rect();
  const int32_t width = static_cast<int32_t>(area.width), height = static_cast<int32_t>(area.height), side = 130;
  place(heading_, rect(area.x, area.y, width, kLine));
  const int32_t top = area.y + kLine + kGap, bottom = area.y + height - kCommandHeight - kGap - kLine - kGap;
  place(list_, rect(area.x, top, width - side - kGap, bottom - top));
  Button* const buttons[] = {&add_, &remove_, &remove_all_};
  int32_t y = top;
  for (Button* button : buttons) {
    place(*button, rect(area.x + width - side, y, side, kCommandHeight));
    y += kCommandHeight + kGap;
  }
  place(message_, rect(area.x, bottom + kGap, width, kLine));
  place(close_, rect(area.x + width - 96, area.y + height - kCommandHeight, 96, kCommandHeight));
}

}  // namespace desktop
