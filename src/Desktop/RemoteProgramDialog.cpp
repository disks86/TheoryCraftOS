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

#include "Desktop/RemoteProgramDialog.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace desktop {

using namespace gui;

RemoteProgramDialog::RemoteProgramDialog(allocators::IAllocator& allocator)
    : Frame(allocator), note_(allocator), computer_label_(allocator), user_label_(allocator), program_label_(allocator), arguments_label_(allocator),
      folder_label_(allocator), computer_row_(allocator), user_row_(allocator), program_row_(allocator), arguments_row_(allocator), folder_row_(allocator),
      spacer_(allocator), gap_(allocator), buttons_(allocator), computer_(allocator), user_(allocator), program_(allocator), arguments_(allocator),
      folder_(allocator), start_(allocator), cancel_(allocator) {
  set_title("Start Remote Program");
  set_minimize_enabled(false);
  set_maximize_enabled(false);
  set_resizable(false);
  set_escape_closes(true);
  set_padding(Insets::all(10));

  note_.set_dock(DockStyle::Top);
  note_.set_size(0, 22);
  note_.set_text("The program runs on the remote computer, in windows of this desktop.");
  add(&note_);
  row(computer_row_, computer_label_, computer_, "Computer:", 300);
  row(user_row_, user_label_, user_, "User name:", 256);
  row(program_row_, program_label_, program_, "Program:", kMaxProgram);
  row(arguments_row_, arguments_label_, arguments_, "Arguments:", kMaxArguments);
  row(folder_row_, folder_label_, folder_, "Start in:", kMaxFolder);

  // Buttons along the bottom, right-aligned: Start (the default button: Enter), then Cancel.
  buttons_.set_dock(DockStyle::Bottom);
  buttons_.set_size(0, 28);
  spacer_.set_style(PanelStyle::Transparent);
  spacer_.set_dock(DockStyle::Fill);
  start_.set_text("Start");
  start_.set_size(96, 0);
  start_.set_default(true);
  gap_.set_style(PanelStyle::Transparent);
  gap_.set_size(10, 0);
  cancel_.set_text("Cancel");
  cancel_.set_size(96, 0);
  start_.on_click(Handler::immediate(&RemoteProgramDialog::on_start, this));
  cancel_.on_click(Handler::immediate(&RemoteProgramDialog::on_cancel, this));
  buttons_.add(&spacer_);
  buttons_.add(&start_);
  buttons_.add(&gap_);
  buttons_.add(&cancel_);
  add(&buttons_);
}

void RemoteProgramDialog::row(Panel& panel, Label& label, TextBox& box, const char* text, uint32_t max_length) {
  label.set_text(text);
  label.set_dock(DockStyle::Left);
  label.set_size(100, 0);
  box.set_dock(DockStyle::Fill);
  box.set_max_length(max_length);
  panel.set_style(PanelStyle::Transparent);
  panel.set_dock(DockStyle::Top);
  panel.set_size(0, 30);
  panel.add(&label);
  panel.add(&box);
  add(&panel);
}

bool RemoteProgramDialog::show(WindowManager& manager, StringView computer, StringView user, StringView program, StringView arguments, StringView folder,
                               Handler result) {
  UiGuard lock(&manager);
  if (showing()) return false;
  __atomic_store_n(&accepted_, false, __ATOMIC_RELEASE);
  on_closed(result);
  note_.set_text("The program runs on the remote computer, in windows of this desktop.");
  computer_.set_text(computer);
  user_.set_text(user);
  program_.set_text(program);
  arguments_.set_text(arguments);
  folder_.set_text(folder);
  const Rect2D area = manager.dialog_area();
  const int32_t area_w = static_cast<int32_t>(area.width), area_h = static_cast<int32_t>(area.height);
  set_bounds({area.x + ((area_w - kWidth) / 2 > 0 ? (area_w - kWidth) / 2 : 0), area.y + ((area_h - kHeight) / 3 > 0 ? (area_h - kHeight) / 3 : 0),
              static_cast<uint32_t>(kWidth), static_cast<uint32_t>(kHeight)});
  if (!manager.add_window(this, /*modal=*/true)) return false;
  if (Window* win = window()) {
    win->layout();
    win->set_focus(computer.empty() ? &computer_ : &program_);
  }
  return true;
}

void RemoteProgramDialog::on_start(void* self, Control&) {
  auto* d = static_cast<RemoteProgramDialog*>(self);
  TextBox* fault = nullptr;
  const char* what = nullptr;
  if (d->computer_.text().empty()) {
    fault = &d->computer_;
    what = "Type the name or address of the computer that runs the program.";
  } else if (d->program_.text().empty()) {
    fault = &d->program_;
    what = "Type the program to start, such as C:\\Windows\\notepad.exe or ||notepad.";
  }
  if (fault) {
    d->note_.set_text(what);
    if (Window* win = d->window()) win->set_focus(fault);
    return;
  }
  __atomic_store_n(&d->accepted_, true, __ATOMIC_RELEASE);
  d->close();
}

void RemoteProgramDialog::on_cancel(void* self, Control&) {
  auto* d = static_cast<RemoteProgramDialog*>(self);
  __atomic_store_n(&d->accepted_, false, __ATOMIC_RELEASE);
  d->close();
}

bool RemoteProgramDialog::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kEnter) {   // (in a text box too: Enter starts it)
    start_.click();
    return true;
  }
  return Frame::on_key(args);
}

}  // namespace desktop
