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

#include "Desktop/Terminal.hpp"
#include "Desktop/FileStatus.hpp"
#include "Kernel/Clipboard.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Kernel/Sync.hpp"

namespace desktop {

using namespace gui;
using filesystem::DirectoryEntry;
using filesystem::IFile;
using filesystem::NodeType;
using filesystem::OpenMode;
using filesystem::Status;

Terminal::Terminal(allocators::IAllocator& allocator) : Frame(allocator), menu_(allocator), view_(allocator), view_menu_(allocator), ask_(allocator), shell_(allocator), opened_path_(allocator), pending_folder_(allocator), pending_line_(allocator) {
  set_title("Terminal");
  set_bounds({100, 80, 600, 380});
  set_padding(Insets::all(4));
  set_minimize_enabled(true);

  menu_.set_dock(DockStyle::Top);
  menu_.set_size(0, 22);
  if (Menu* file = menu_.add_menu("File")) {
    file->add_item("New Terminal", {&Terminal::on_new, this}, "Ctrl+N");
    save_item_ = file->add_item("Save Output As...", {&Terminal::on_save, this}, "Ctrl+S");
    file->add_separator();
    file->add_item("Exit", {&Terminal::on_close, this});   // (Exit, not Close: closing the frame ends the shell behind it)
  }
  if (Menu* edit = menu_.add_menu("Edit")) {
    // (Ctrl+C alone stops the running program, so copying has the Shift: the shortcut text here is where the user learns that)
    edit->add_item("Copy All", {&Terminal::on_copy_all, this}, "Ctrl+Shift+C");
    menu_paste_item_ = edit->add_item("Paste", {&Terminal::on_paste, this}, "Ctrl+V");
    edit->add_separator();
    edit->add_item("Clear", {&Terminal::on_clear, this}, "Ctrl+L");
  }
  if (Menu* help = menu_.add_menu("Help")) help->add_item("About Terminal", {&Terminal::on_about, this});
  menu_.on_opening(Handler::immediate(&Terminal::on_menu_opening, this));

  // The view's own menu: the transfer commands, then Clear.
  view_menu_.add_item("Copy All", {&Terminal::on_copy_all, this});
  paste_item_ = view_menu_.add_item("Paste", {&Terminal::on_paste, this});
  view_menu_.add_separator();
  view_menu_.add_item("Clear", {&Terminal::on_clear, this});
  view_menu_.on_opening(Handler::immediate(&Terminal::on_menu_opening, this));
  view_.set_context_menu(&view_menu_);
  ask_.on_result({&Terminal::on_close_answer, this});

  view_.set_dock(DockStyle::Fill);
  view_.on_submit({&Terminal::on_submitted, this});
  view_.set_link_checker(&Terminal::is_link, this);
  view_.on_link_clicked({&Terminal::on_link, this});
  add(&menu_);
  add(&view_);   // Fill goes last

  Shell::Host host;
  host.write = &Terminal::host_write;
  host.clear = &Terminal::host_clear;
  host.exit = &Terminal::host_exit;
  host.unsupported_executable = &Terminal::host_unsupported_executable;
  host.run_executable = &Terminal::host_run_executable;
  host.context = this;
  shell_.set_host(host);
  view_.write("TheoryCraftOS terminal. Type help for the commands;\ndrop a folder here to go to it.\nCtrl+C stops a running program; Ctrl+Shift+C copies the output.\n\n");
  refresh_prompt();
}

void Terminal::set_file_system(filesystem::IFileSystem* fs) {
  fs_ = fs;
  shell_.set_file_system(fs);
  refresh_prompt();
}

void Terminal::refresh_prompt() {
  String prompt(allocator());
  shell_.prompt(&prompt);
  view_.set_prompt(prompt.view());
  String title(allocator());
  title.append("Terminal - ");
  title.append(shell_.cwd());
  set_title(title.view());
}

void Terminal::host_write(void* self, StringView text) { static_cast<Terminal*>(self)->view_.write(text); }
void Terminal::host_clear(void* self) { static_cast<Terminal*>(self)->view_.clear(); }
void Terminal::host_exit(void* self) { static_cast<Terminal*>(self)->close(); }

void Terminal::on_submitted(void* self, Control&) {
  auto* t = static_cast<Terminal*>(self);
  String line(t->allocator());
  line.assign(t->view_.submitted());   // (already echoed by the view)
  t->shell_.execute(line.view());
  t->refresh_prompt();
}

// A word is a link if it looks like a path (it has a slash or a dot) and names something that exists.
bool Terminal::is_link(void* self, StringView word) {
  auto* t = static_cast<Terminal*>(self);
  if (!t->fs_ || (word.find('/') == StringView::npos && word.find('.') == StringView::npos)) return false;
  String path(t->allocator());
  if (!t->shell_.resolve(word, &path)) return false;
  if (path.view().equals("/")) return true;
  DirectoryEntry entry;
  return t->fs_->stat(path.view(), &entry) == Status::Ok;
}

void Terminal::on_link(void* self, Control&) {
  auto* t = static_cast<Terminal*>(self);
  if (!t->shell_.resolve(t->view_.clicked_link(), &t->opened_path_)) return;
  t->fire(t->open_path_);
}

void Terminal::run(StringView line) {
  String text(allocator());
  text.append(view_.prompt());
  text.append(line);
  text.push_back('\n');
  view_.write(text.view());
  shell_.execute(line);
  refresh_prompt();
}

bool Terminal::start_command(StringView folder, StringView line) {
  {
    UiGuard lock(this);
    if (!pending_folder_.assign(folder) || !pending_line_.assign(line)) [[unlikely]] return false;
  }
  fire({&Terminal::on_start_command, this});
  return true;
}

void Terminal::on_start_command(void* self, Control&) {
  auto* t = static_cast<Terminal*>(self);
  String folder(t->allocator()), line(t->allocator());
  {
    UiGuard lock(t);
    if (!folder.assign(t->pending_folder_.view()) || !line.assign(t->pending_line_.view())) return;
    t->pending_folder_.clear();
    t->pending_line_.clear();
  }
  if (line.empty()) return;
  if (!folder.empty()) (void)t->change_directory(folder.view());   // (a folder that is gone is reported in the output; the program still runs)
  t->run(line.view());
}

bool Terminal::change_directory(StringView path) {
  const StringView before = shell_.cwd();
  String old(allocator());
  old.assign(before);
  String line(allocator());
  line.append("cd \"");
  line.append(path);
  line.push_back('"');
  run(line.view());
  return !old.view().equals(shell_.cwd()) || path.equals(old.view());
}

void Terminal::on_drop(StringView text, int32_t, int32_t, const Control*) {
  if (!fs_) return;
  activate();
  DirectoryEntry entry;
  const bool root = text.equals("/");
  if (root || (fs_->stat(text, &entry) == Status::Ok && entry.type == NodeType::Directory)) {
    change_directory(text);
    return;
  }
  // A file: its path goes on the command line, quoted if it has blanks.
  String path(allocator());
  if (text.find(' ') != StringView::npos) {
    path.push_back('"');
    path.append(text);
    path.push_back('"');
  } else {
    path.assign(text);
  }
  path.push_back(' ');
  view_.insert_input(path.view());
}

namespace {
const FileDialog::Filter kOutputFilters[] = {{"Text files", "txt;log"}, {"All files", "*"}};
}

// Save Output As applies while there is a disk and a file dialog to choose the file in (the item is disabled otherwise).
void Terminal::ask_save_output() {
  if (!dialog_ || !fs_ || !manager()) return;
  String start(allocator());
  start.assign(shell_.cwd());
  if (!dialog_->show(*manager(), FileDialog::Mode::Save, "Save Output As", kOutputFilters, 2, start.view(), {&Terminal::on_save_picked, this}))
    notify(NoticeKind::Information, "The output cannot be saved while another file dialog is open. Close that dialog, then choose Save Output As again.");
}

// Brings the items up to date as a menu opens: Paste needs text on the clipboard, Save Output As a disk and the file dialog.
void Terminal::on_menu_opening(void* self, Control&) {
  auto* t = static_cast<Terminal*>(self);
  const kernel::Clipboard* board = t->view_.clipboard();
  const bool text = !board || board->has_text();   // (with no system clipboard the view keeps what Copy All copied)
  if (t->paste_item_) t->paste_item_->set_enabled(text);
  if (t->menu_paste_item_) t->menu_paste_item_->set_enabled(text);
  if (t->save_item_) t->save_item_->set_enabled(t->dialog_ != nullptr && t->fs_ != nullptr);
}

void Terminal::on_about(void* self, Control&) {
  auto* t = static_cast<Terminal*>(self);
  NoticeDialog::post(t->notices_, t->manager(), NoticeKind::Information, "Terminal is part of TheoryCraftOS.", "About Terminal");
}

bool Terminal::close_requested() {
  WindowManager* m = manager();
  if (!running_ || close_confirmed_ || !m) return true;
  ask_.set_texts(title(), "A program is still running in this terminal.", "Closing the terminal stops the program.", "Close Terminal", "Cancel");
  ask_.set_default_choice(MessageDialog::Choice::Decline);   // (stopping a program cannot be undone: the safe button is the default)
  return !ask_.show(*m);   // (if the question cannot be shown, closing is not held up for ever)
}

void Terminal::on_close_answer(void* self, Control&) {
  auto* t = static_cast<Terminal*>(self);
  if (!t->ask_.accepted()) return;
  t->close_confirmed_ = true;
  if (IProgramControl* program = t->running_) program->interrupt();
  t->close();
  t->close_confirmed_ = false;
}

void Terminal::on_save_picked(void* self, Control&) {
  auto* t = static_cast<Terminal*>(self);
  if (t->dialog_->accepted()) t->save_output(t->dialog_->selected_path());
}

bool Terminal::save_output(StringView path) {
  if (!fs_) {
    notify(NoticeKind::Error, "The output could not be saved because no disk is ready.");
    return false;
  }
  String text(allocator());
  if (!view_.text(&text)) {
    notify(NoticeKind::Error, "The output could not be saved because there is not enough memory. Close something you do not need and try again.");
    return false;
  }
  UniquePointer<IFile> file;
  Status status = fs_->open_file(path, OpenMode::CreateTruncate, &file);
  uint64_t written = 0;
  if (status == Status::Ok) status = file->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(text.c_str()), text.size()), &written);
  if (status == Status::Ok) status = file->flush();
  if (status != Status::Ok) {
    // (the file's name as the file explorer shows it, not its path)
    const uint64_t slash = path.rfind('/');
    String message(allocator());
    if (describe_failure(&message, "The output could not be saved as \"%1\" because %2.", slash == StringView::npos ? path : path.substr(slash + 1), status))
      notify(NoticeKind::Error, message.view());
    return false;
  }
  fs_->flush();
  return true;
}

void Terminal::on_new(void* self, Control&) { auto* t = static_cast<Terminal*>(self); t->fire(t->new_terminal_); }
void Terminal::on_save(void* self, Control&) { static_cast<Terminal*>(self)->ask_save_output(); }
void Terminal::on_close(void* self, Control&) { static_cast<Terminal*>(self)->close(); }
void Terminal::on_copy_all(void* self, Control&) { static_cast<Terminal*>(self)->view_.copy_all(); }
void Terminal::on_paste(void* self, Control&) { static_cast<Terminal*>(self)->view_.paste(); }
void Terminal::host_unsupported_executable(void* self, StringView path, exe::ExecutableKind kind) {
  auto* t = static_cast<Terminal*>(self);
  String message(t->allocator());
  if (exe::unsupported_executable_message(path, kind, &message)) t->notify(NoticeKind::Warning, message.view());
}

void Terminal::program_line(void* self, StringView text) { if (auto* c = static_cast<Terminal*>(self)->running_) c->send_input(text); }
void Terminal::program_interrupt(void* self) { if (auto* c = static_cast<Terminal*>(self)->running_) c->interrupt(); }
void Terminal::program_end_of_input(void* self) { if (auto* c = static_cast<Terminal*>(self)->running_) c->end_input(); }

// While the program runs, what is typed goes to it (Enter sends a line, Ctrl+C stops it, Ctrl+D ends its input) and the prompt is hidden.
void Terminal::program_started(IProgramControl* control) {
  running_ = control;
  gui::TerminalView::InputRedirect redirect;
  redirect.line = &Terminal::program_line;
  redirect.interrupt = &Terminal::program_interrupt;
  redirect.end_of_input = &Terminal::program_end_of_input;
  redirect.context = this;
  view_.set_prompt(StringView());
  view_.set_input_redirect(redirect);
}

void Terminal::program_ended() {
  view_.clear_input_redirect();
  running_ = nullptr;
  refresh_prompt();
}

// Runs a program the shell found. This blocks the window's handler thread until the program ends (other windows have their own); what it prints comes
// into the terminal as it is printed.
bool Terminal::host_run_executable(void* self, StringView path, exe::ExecutableKind kind, ArrayView<const StringView> arguments) {
  auto* t = static_cast<Terminal*>(self);
  if (!t->fs_ || !t->launcher_) return false;
  ProgramLaunch launch;
  launch.files = t->fs_;
  launch.path = path;
  launch.working_directory = t->shell_.cwd();
  launch.arguments = arguments;
  launch.kind = kind;
  ProgramOutcome outcome;
  t->launcher_->run(launch, *t, &outcome);
  String line(t->allocator());
  const StringView message = outcome.message.view();
  switch (outcome.kind) {
    case ProgramOutcome::Kind::Interrupted: break;      // (the "^C" is already on the screen)
    case ProgramOutcome::Kind::CouldNotRun:
      line.assign(path);
      line.append(": ");
      line.append(message);
      line.push_back('\n');
      break;
    case ProgramOutcome::Kind::Faulted:
      line.assign("[");
      line.append(message);
      line.append("]\n");
      break;
    case ProgramOutcome::Kind::Exited:
      if (outcome.exit_code != 0 || !message.empty()) {
        line.assign("[");
        if (outcome.exit_code != 0) {
          line.append("exit code ");
          line.append_uint(outcome.exit_code);
          if (!message.empty()) line.append("; ");
        }
        line.append(message);
        line.append("]\n");
      }
      break;
  }
  if (!line.empty()) t->view_.write(line.view());
  return true;
}

void Terminal::on_clear(void* self, Control&) { static_cast<Terminal*>(self)->view_.clear(); }

bool Terminal::on_key(const KeyArgs& args) {
  namespace key = hardware::key;
  if ((args.modifiers & hardware::modifier::kControl) && !(args.modifiers & hardware::modifier::kShift)) {
    if (args.usage == key::kA + 13) {   // N
      fire(new_terminal_);
      return true;
    }
    if (args.usage == key::kA + 18) {   // S
      ask_save_output();
      return true;
    }
  }
  return Frame::on_key(args);
}

// --- The running program's common dialogs ---------------------------------------------------

namespace {

// What the thread of the program waits on while a dialog is up; the dialog's result handler (on the dialog's own handler thread) wakes it.
struct DialogWait {
  kernel::Mutex mutex;
  kernel::ConditionVariable ready;
  bool done = false;
};

void dialog_done(void* context, Control&) {
  auto* wait = static_cast<DialogWait*>(context);
  kernel::ScopedMutex lock(wait->mutex);
  wait->done = true;
  wait->ready.notify_all();
}

void wait_for(DialogWait& wait) {
  kernel::ScopedMutex lock(wait.mutex);
  while (!wait.done) wait.ready.wait(wait.mutex);
}

}  // namespace

bool Terminal::DialogBridge::run(const process::CommonDialogRequest& request, process::CommonDialogReply* reply) {
  using Request = process::CommonDialogRequest;
  WindowManager* manager = terminal_.manager();
  if (!manager) return false;
  DialogWait wait;
  const Handler done{&dialog_done, &wait};
  if (request.kind == Request::Kind::Color) {
    ColorDialog* dialog = terminal_.color_dialog_;
    if (!dialog) return false;
    if (!dialog->show(*manager, request.title.view(), 0xFF000000u | request.color, done)) {
      dialog->on_closed(Handler());
      return false;
    }
    wait_for(wait);
    reply->accepted = dialog->accepted();
    reply->color = dialog->color() & 0xFFFFFFu;
    return true;
  }
  FileDialog* dialog = terminal_.dialog_;
  if (!dialog) return false;
  FileDialog::Filter filters[FileDialog::kMaxFilters];
  const uint32_t count = request.filter_count < FileDialog::kMaxFilters ? request.filter_count : FileDialog::kMaxFilters;
  for (uint32_t i = 0; i < count; ++i) filters[i] = {request.filters[i].name.c_str(), request.filters[i].extensions.c_str()};
  const bool save = request.kind == Request::Kind::SaveFile;
  const StringView title = request.title.empty() ? StringView(save ? "Save As" : "Open") : request.title.view();
  if (!dialog->show(*manager, save ? FileDialog::Mode::Save : FileDialog::Mode::Open, title, filters, count, request.start_path.view(), done)) {
    dialog->on_closed(Handler());
    return false;
  }
  wait_for(wait);
  reply->accepted = dialog->accepted();
  if (reply->accepted) reply->path.assign(dialog->selected_path());
  const int32_t chosen = dialog->type_box().selected_index();
  reply->filter_index = chosen < 0 ? 0 : static_cast<uint32_t>(chosen);
  return true;
}

}  // namespace desktop
