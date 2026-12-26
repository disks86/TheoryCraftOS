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

#include "Desktop/SystemInstaller.hpp"
#include "Desktop/Format.hpp"
#include "Gui/Window.hpp"
#include "Gui/Windows/WindowManager.hpp"
#include "Install/DiskLayout.hpp"
#include "Kernel/Sync.hpp"

namespace desktop {

using namespace gui;
using install::InstallStatus;

namespace {
// (Names must not match Frame's own title-bar constants kButtonWidth/kButtonHeight, or the class's member functions find those instead.)
constexpr int32_t kPad = 10, kCommandHeight = Painter::kControlHeight, kHeadingHeight = 30;
}  // namespace

SystemInstaller::SystemInstaller(allocators::IAllocator& allocator)
    : Frame(allocator), result_data_(allocator), disk_entries_(allocator), heading_(allocator), body_(allocator), welcome_page_(allocator),
      welcome_text_(allocator), welcome_usb_(allocator), disk_page_(allocator), disks_label_(allocator), disks_(allocator), disk_note_(allocator),
      disk_buttons_(allocator), disk_gap_(allocator), refresh_(allocator), options_page_(allocator), copy_(allocator), copy_note_(allocator),
      boot_(allocator), boot_note_(allocator), confirm_page_(allocator), summary_(allocator), warning_(allocator), confirm_(allocator),
      progress_page_(allocator), stage_(allocator), file_(allocator), bar_(allocator), bytes_(allocator), progress_note_(allocator),
      result_page_(allocator), result_(allocator), result_buttons_(allocator), restart_(allocator), result_gap_(allocator), buttons_(allocator),
      gap_(allocator), back_(allocator), next_(allocator), cancel_(allocator), stop_dialog_(allocator), scratch_(allocator), size_a_(allocator),
      size_b_(allocator) {
  set_title("Install TheoryCraftOS");
  set_maximize_enabled(false);
  set_resizable(false);
  set_escape_closes(true);   // (Esc is Cancel: close_requested decides)
  set_padding(Insets::all(kPad));

  heading_.set_size(0, kHeadingHeight);

  // Welcome
  welcome_text_.set_lines(4);
  welcome_text_.set_text(
      "This wizard installs TheoryCraftOS on a disk of this computer, or on a USB stick that you can start other computers from.\n"
      "Everything on the disk you choose is erased.");
  welcome_usb_.set_lines(5);
  welcome_usb_.set_text(
      "To install TheoryCraftOS on another computer: install it on a USB stick here, start the other computer from the stick, and run "
      "Install TheoryCraftOS there.\n\nClick Next to choose a disk.");
  static_cast<void>(welcome_page_.add(&welcome_text_));
  static_cast<void>(welcome_page_.add(&welcome_usb_));

  // Disk
  disks_label_.set_text("Disks:");
  disks_.set_view_mode(ViewMode::Details);
  disks_.add_column("Disk", 220);
  disks_.add_column("Size", 80);
  disks_.add_column("Kind", 100);
  disks_.add_column("Now holds", 150);
  disks_.set_dock(DockStyle::Fill);
  disks_.on_selection_changed(Handler::immediate(&SystemInstaller::on_disk_changed, this));
  disks_.on_item_activated(Handler(&SystemInstaller::on_next, this));
  disk_note_.set_lines(3);
  refresh_.set_text("Refresh");
  refresh_.set_size(Button::standard_size_for(refresh_.text()).width, 0);
  refresh_.on_click(Handler(&SystemInstaller::on_refresh, this));
  disk_gap_.set_style(PanelStyle::Transparent);
  disk_gap_.set_dock(DockStyle::Fill);
  disk_buttons_.set_size(0, kCommandHeight);
  static_cast<void>(disk_buttons_.add(&disk_gap_));
  static_cast<void>(disk_buttons_.add(&refresh_));
  static_cast<void>(disk_page_.add(&disks_label_));
  static_cast<void>(disk_page_.add(&disks_));
  static_cast<void>(disk_page_.add(&disk_note_));
  static_cast<void>(disk_page_.add(&disk_buttons_));

  // Options
  copy_.set_text("Copy my files, settings and installed programs");
  copy_note_.set_lines(3);
  copy_note_.set_text("Without it the new disk gets TheoryCraftOS only, as it comes. With it, it also gets your desktop, the programs you installed and their settings.");
  boot_.set_text("Start this computer from the new disk");
  boot_note_.set_lines(3);
  static_cast<void>(options_page_.add(&copy_));
  static_cast<void>(options_page_.add(&copy_note_));
  static_cast<void>(options_page_.add(&boot_));
  static_cast<void>(options_page_.add(&boot_note_));

  // Confirm
  summary_.set_lines(6);
  warning_.set_lines(3);
  confirm_.set_text("Erase this disk and install TheoryCraftOS");
  confirm_.on_changed(Handler::immediate(&SystemInstaller::on_confirm_changed, this));
  static_cast<void>(confirm_page_.add(&summary_));
  static_cast<void>(confirm_page_.add(&warning_));
  static_cast<void>(confirm_page_.add(&confirm_));

  // Installing
  file_.set_size(0, 22);
  bar_.set_size(0, 22);
  bytes_.set_size(0, 22);
  progress_note_.set_lines(3);
  progress_note_.set_text("You can go on using the computer meanwhile. Do not unplug the disk until the installation has finished.");
  static_cast<void>(progress_page_.add(&stage_));
  static_cast<void>(progress_page_.add(&file_));
  static_cast<void>(progress_page_.add(&bar_));
  static_cast<void>(progress_page_.add(&bytes_));
  static_cast<void>(progress_page_.add(&progress_note_));

  // Finished
  result_.set_lines(8);
  restart_.set_text("Restart Now");
  restart_.set_size(Button::standard_size_for(restart_.text()).width, 0);
  restart_.on_click(Handler(&SystemInstaller::on_restart, this));
  result_gap_.set_style(PanelStyle::Transparent);
  result_gap_.set_dock(DockStyle::Fill);
  result_buttons_.set_size(0, kCommandHeight);
  static_cast<void>(result_buttons_.add(&restart_));
  static_cast<void>(result_buttons_.add(&result_gap_));
  static_cast<void>(result_page_.add(&result_));
  static_cast<void>(result_page_.add(&result_buttons_));

  StackColumn* const pages[] = {&welcome_page_, &disk_page_, &options_page_, &confirm_page_, &progress_page_, &result_page_};
  for (StackColumn* p : pages) p->set_dock(DockStyle::Fill);

  // Along the bottom: < Back, Next >, Cancel (Tab reaches them after the page).
  back_.set_text("< Back");
  next_.set_text("Next >");
  cancel_.set_text("Cancel");
  // Every bottom button is as wide as the widest label it can show (Next > becomes Install and Finish; Cancel becomes Stop).
  const char* const command_labels[] = {"< Back", "Next >", "Install", "Finish", "Cancel", "Stop"};
  int32_t command_width = 0;
  for (const char* label : command_labels) {
    const int32_t wide = Button::standard_size_for(label).width;
    command_width = wide > command_width ? wide : command_width;
  }
  Button* const row[] = {&back_, &next_, &cancel_};
  for (Button* b : row) b->set_size(command_width, 0);
  back_.on_click(Handler(&SystemInstaller::on_back, this));
  next_.on_click(Handler(&SystemInstaller::on_next, this));
  cancel_.on_click(Handler::immediate(&SystemInstaller::on_cancel, this));
  gap_.set_style(PanelStyle::Transparent);
  gap_.set_dock(DockStyle::Fill);
  buttons_.set_size(0, kCommandHeight);
  static_cast<void>(buttons_.add(&gap_));
  static_cast<void>(buttons_.add(&back_));
  static_cast<void>(buttons_.add(&next_));
  static_cast<void>(buttons_.add(&cancel_));

  body_.set_dock(DockStyle::Fill);
  static_cast<void>(body_.add(&heading_));
  for (StackColumn* p : pages) static_cast<void>(body_.add(p));
  static_cast<void>(body_.add(&buttons_));
  static_cast<void>(add(&body_));

  stop_dialog_.on_result(Handler(&SystemInstaller::on_stop_answer, this));
  show_page(Page::Welcome);
}

SystemInstaller::~SystemInstaller() {
  __atomic_store_n(&stop_, true, __ATOMIC_RELEASE);
  wait_until_idle(UINT64_MAX);
}

bool SystemInstaller::wait_until_idle(uint64_t timeout_us) {
  for (uint64_t waited = 0;; waited += 1000) {
    if (!busy()) return true;
    if (waited >= timeout_us) return false;
    kernel::sleep_us(1000);
  }
}

void SystemInstaller::place_centered(WindowManager& manager) {
  const Rect2D area = manager.dialog_area();
  const int32_t area_w = static_cast<int32_t>(area.width), area_h = static_cast<int32_t>(area.height);
  const int32_t w = kWidth < area_w ? kWidth : area_w, h = kHeight < area_h ? kHeight : area_h;   // (a small screen: as much as there is)
  set_bounds({area.x + (area_w - w) / 2, area.y + (area_h - h) / 3, static_cast<uint32_t>(w), static_cast<uint32_t>(h)});
}

bool SystemInstaller::open(WindowManager& manager) {
  if (this->manager()) {
    activate();
    return true;
  }
  if (!busy()) show_page(Page::Welcome);
  place_centered(manager);
  return manager.add_window(this);
}

const InstallDisk* SystemInstaller::chosen() const {
  const int32_t selected = disks_.selected_item();
  if (selected < 0 || static_cast<uint64_t>(selected) >= disk_entries_.count()) return nullptr;
  return &disk_entries_[static_cast<uint64_t>(selected)];
}

void SystemInstaller::show_page(Page page) {
  __atomic_store_n(&page_, page, __ATOMIC_RELEASE);
  welcome_page_.set_visible(page == Page::Welcome);
  disk_page_.set_visible(page == Page::Disk);
  options_page_.set_visible(page == Page::Options);
  confirm_page_.set_visible(page == Page::Confirm);
  progress_page_.set_visible(page == Page::Installing);
  result_page_.set_visible(page == Page::Finished);

  static constexpr const char* kHeadings[] = {"Welcome", "Which disk do you want to install TheoryCraftOS on?", "What do you want on the new disk?",
                                              "Ready to install", "Installing TheoryCraftOS", "Installation finished"};
  heading_.set_text(kHeadings[static_cast<uint32_t>(page)]);

  back_.set_visible(true);
  next_.set_visible(true);
  cancel_.set_visible(true);
  cancel_.set_enabled(true);
  cancel_.set_text("Cancel");
  back_.set_enabled(page == Page::Disk || page == Page::Options || page == Page::Confirm);
  next_.set_text(page == Page::Confirm ? "Install" : "Next >");
  next_.set_enabled(true);
  back_.set_default(false);
  next_.set_default(true);
  restart_.set_visible(false);
  Control* focus = &next_;
  switch (page) {
    case Page::Welcome: break;
    case Page::Disk:
      update_disk_page();
      focus = &disks_;
      break;
    case Page::Options: focus = &copy_; break;
    case Page::Confirm:
      // Installing erases the disk: never the default button (Enter goes back), and only once the box says so.
      next_.set_default(false);
      back_.set_default(true);
      confirm_.set_checked(false);
      next_.set_enabled(false);
      focus = &confirm_;
      break;
    case Page::Installing:
      back_.set_enabled(false);
      next_.set_enabled(false);
      next_.set_default(false);
      focus = &cancel_;
      break;
    case Page::Finished: {
      const bool ok = status_ == InstallStatus::Ok;
      next_.set_text("Finish");
      cancel_.set_visible(false);
      back_.set_enabled(!ok);   // (after a failure: back to the disks, to try again)
      restart_.set_visible(ok);
      break;
    }
  }
  body_.layout();
  invalidate();
  if (Window* w = window()) w->set_focus(focus);
}

void SystemInstaller::refresh_disks() {
  disk_entries_.clear();
  if (host_ && !host_->list_disks(&disk_entries_)) disk_entries_.clear();
  disks_.clear_items();
  for (const InstallDisk& d : disk_entries_) {
    format_size(d.bytes, &size_a_);
    const StringView cells[] = {d.name.view(), size_a_.view(), d.removable ? StringView("USB stick or card") : StringView("Built-in disk"),
                                d.contents.empty() ? StringView("Nothing readable") : d.contents.view()};
    disks_.add_item(cells, 4, ItemIcon::Drive);
  }
  if (disk_entries_.count() > 0) disks_.select_item(0);
}

void SystemInstaller::update_disk_page() {
  const InstallDisk* d = chosen();
  const bool big_enough = d && d->bytes >= install::kMinimumDiskBytes;
  next_.set_enabled(big_enough);
  refresh_.set_enabled(host_ != nullptr);
  if (!host_) {
    disk_note_.set_text("TheoryCraftOS cannot be installed from here: this desktop has no access to the computer's disks.");
  } else if (disk_entries_.count() == 0) {
    disk_note_.set_text("There is no disk to install on. Connect a disk or a USB stick of at least 2 GB, then click Refresh.");
  } else if (!d) {
    disk_note_.set_text("Choose a disk in the list. The disk TheoryCraftOS runs from is not listed.");
  } else if (!big_enough) {
    format_message(&scratch_, "\"%1\" is too small: TheoryCraftOS needs a disk of at least 2 GB. Choose another disk.", d->name.view());
    disk_note_.set_text(scratch_.view());
  } else {
    disk_note_.set_text("Everything on the disk you choose is erased. The disk TheoryCraftOS runs from is not listed.");
  }
}

void SystemInstaller::fill_options() {
  const bool firmware = host_ && host_->can_write_boot_entries();
  boot_.set_enabled(firmware);
  boot_.set_checked(firmware && !target_.removable);   // (a USB stick is chosen in the boot menu, not made the computer's start-up disk)
  if (!firmware)
    boot_note_.set_text("This computer's firmware does not let TheoryCraftOS change how it starts: choose the new disk in its boot menu or its settings.");
  else if (target_.removable)
    boot_note_.set_text("Leave this off for a USB stick: a computer starts from one when you choose it in its boot menu (often F12, F10 or Esc at power-on).");
  else
    boot_note_.set_text("The firmware starts TheoryCraftOS from the new disk from now on. Leave it off to keep starting this computer the way it starts now.");
}

void SystemInstaller::fill_confirm() {
  format_size(target_.bytes, &size_a_);
  format_message(&scratch_, "TheoryCraftOS will be installed on \"%1\" (%2, %3).\n", target_.name.view(), size_a_.view(),
                 target_.removable ? StringView("a USB stick or card") : StringView("a built-in disk"));
  scratch_.append(options_.copy_everything ? "It gets the system, your files, your settings and the programs you installed.\n"
                                           : "It gets the system only.\n");
  scratch_.append(options_.boot_entry ? "The computer will start TheoryCraftOS from it from now on."
                                      : "How this computer starts is not changed.");
  summary_.set_text(scratch_.view());
  if (target_.contents.empty())
    format_message(&scratch_, "Everything on \"%1\" is erased. This cannot be undone.", target_.name.view());
  else
    format_message(&scratch_, "Everything on \"%1\" is erased, including %2. This cannot be undone.", target_.name.view(), target_.contents.view());
  warning_.set_text(scratch_.view());
}

void SystemInstaller::start_install() {
  if (!host_ || __atomic_exchange_n(&busy_, true, __ATOMIC_ACQ_REL)) return;
  __atomic_store_n(&stop_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&touched_, false, __ATOMIC_RELEASE);
  outcome_ = InstallOutcome();
  status_ = InstallStatus::Ok;
  stage_.set_text("Starting...");
  file_.set_text("");
  bytes_.set_text("");
  bar_.set_maximum(0);
  bar_.set_value(0);
  show_page(Page::Installing);
  Window* w = window();
  if (!w || !w->run_async(&SystemInstaller::work, this, Handler(&SystemInstaller::done, this))) {
    status_ = InstallStatus::OutOfMemory;
    __atomic_store_n(&busy_, false, __ATOMIC_RELEASE);
    show_page(Page::Finished);
    fill_result();
  }
}

void SystemInstaller::work(void* self) {
  auto* s = static_cast<SystemInstaller*>(self);
  s->status_ = s->host_->install(s->target_.id, s->options_, *s, &s->result_data_, &s->outcome_);
}

void SystemInstaller::done(void* self, Control&) {
  auto* s = static_cast<SystemInstaller*>(self);
  if (s->stop_dialog_.showing()) s->stop_dialog_.close();   // (the question is moot now)
  __atomic_store_n(&s->busy_, false, __ATOMIC_RELEASE);
  s->show_page(Page::Finished);
  s->fill_result();
}

void SystemInstaller::stage(install::Stage stage) {
  static constexpr const char* kStages[] = {"Looking at the files to copy...", "Making the partitions...", "Preparing the start-up partition...",
                                            "Preparing the system partition...", "Copying files...", "Finishing...", "Done."};
  if (stage == install::Stage::Partitioning) {
    // From here on the disk's old contents are gone: Cancel cannot put them back, so it becomes Stop.
    __atomic_store_n(&touched_, true, __ATOMIC_RELEASE);
    cancel_.set_text("Stop");
  }
  if (!cancelled()) stage_.set_text(kStages[static_cast<uint32_t>(stage)]);
}

void SystemInstaller::file(StringView path) { file_.set_text(path.substr(path.rfind('/') + 1)); }

void SystemInstaller::bytes(uint64_t done, uint64_t total) {
  bar_.set_maximum(total);
  bar_.set_value(done);
  format_size(done, &size_a_);
  format_size(total, &size_b_);
  format_message(&scratch_, "%1 of %2", size_a_.view(), size_b_.view());
  bytes_.set_text(scratch_.view());
}

void SystemInstaller::fill_result() {
  const StringView name = target_.name.view();
  String& t = scratch_;
  switch (status_) {
    case InstallStatus::Ok:
      format_message(&t, "TheoryCraftOS is installed on \"%1\".\n\n", name);
      if (options_.boot_entry && outcome_.boot_entry_written)
        t.append("This computer starts it from now on. If you installed from a USB stick, take the stick out, then click Restart Now.");
      else if (options_.boot_entry)
        t.append("The firmware did not accept the new start-up entry: choose the disk in the computer's boot menu (often F12, F10 or Esc at power-on).");
      else if (target_.removable)
        t.append("To start a computer from it, plug it in and choose it in the computer's boot menu (often F12, F10 or Esc at power-on). "
                 "Safely remove the stick in File Explorer before you unplug it.");
      else
        t.append("Choose the disk in the computer's boot menu, or make it the first start-up disk in the firmware's settings.");
      break;
    case InstallStatus::Cancelled:
      if (__atomic_load_n(&touched_, __ATOMIC_ACQUIRE))
        format_message(&t, "The installation was stopped. \"%1\" has been left empty: what was on it before could not be put back.", name);
      else
        format_message(&t, "The installation was cancelled. Nothing on \"%1\" was changed.", name);
      break;
    case InstallStatus::DiskTooSmall: {
      format_size(result_data_.needed_bytes, &size_a_);
      format_size(result_data_.room_bytes, &size_b_);
      format_message(&t, "TheoryCraftOS does not fit on \"%1\": it needs %2 and the disk has room for %3. Nothing was changed; choose a larger disk.",
                     name, size_a_.view(), size_b_.view());
      break;
    }
    case InstallStatus::BadDisk:
      format_message(&t, "\"%1\" has a sector size TheoryCraftOS cannot use. Nothing was changed; choose another disk.", name);
      break;
    case InstallStatus::DiskFailed:
      format_message(&t, "\"%1\" could not be written to, so the installation stopped. The disk has been left empty. Check the disk, or choose another one.",
                     name);
      break;
    case InstallStatus::SourceFailed:
      format_message(&t, "\"%1\" of the running system could not be read, so the installation stopped. \"%2\" has been left empty.",
                     result_data_.path.view(), name);
      break;
    case InstallStatus::SourceMissing:
      format_message(&t, "The running system's files were not found (\"%1\" is missing), so nothing was installed. Nothing on \"%2\" was changed.",
                     result_data_.path.view(), name);
      break;
    case InstallStatus::OutOfMemory:
      t.assign("There was not enough memory to install TheoryCraftOS. Close some programs and try again.");
      break;
    case InstallStatus::DiskInUse:
      format_message(&t, "Files or folders on \"%1\" are open. Close them, then try again. Nothing was changed.", name);
      break;
    case InstallStatus::DiskHoldsSystem:
      format_message(&t, "TheoryCraftOS runs from \"%1\", so it cannot be installed there. Nothing was changed; choose another disk.", name);
      break;
  }
  result_.set_text(t.view());
}

void SystemInstaller::request_stop() {
  if (!busy() || cancelled()) return;
  if (!__atomic_load_n(&touched_, __ATOMIC_ACQUIRE)) {
    // Nothing written yet: Cancel puts everything back as it was.
    __atomic_store_n(&stop_, true, __ATOMIC_RELEASE);
    cancel_.set_enabled(false);
    stage_.set_text("Cancelling...");
    return;
  }
  WindowManager* m = manager();
  if (!m || stop_dialog_.showing()) return;
  format_message(&scratch_, "\"%1\" will be left empty.", target_.name.view());
  stop_dialog_.set_texts("Install TheoryCraftOS", "Do you want to stop the installation?", scratch_.view(), "Stop", "Continue Installing");
  stop_dialog_.set_default_choice(MessageDialog::Choice::Decline);   // (the safe answer; Esc gives it too)
  stop_dialog_.show(*m);
}

void SystemInstaller::on_stop_answer(void* self, Control&) {
  auto* s = static_cast<SystemInstaller*>(self);
  if (!s->stop_dialog_.accepted() || !s->busy()) return;
  __atomic_store_n(&s->stop_, true, __ATOMIC_RELEASE);
  s->cancel_.set_enabled(false);
  s->stage_.set_text("Stopping...");
}

bool SystemInstaller::close_requested() {
  if (!busy()) return true;
  request_stop();
  return false;   // (the window stays until the installation has ended)
}

bool SystemInstaller::on_key(const KeyArgs& args) {
  // Enter that the focused control did not take presses the default button: Next > on the ordinary pages, < Back on Confirm (never Install).
  constexpr uint8_t kChords = hardware::modifier::kControl | hardware::modifier::kLeftAlt | hardware::modifier::kRightAlt;
  if (args.usage == hardware::key::kEnter && !(args.modifiers & kChords)) {
    Button* const buttons[] = {&next_, &back_};
    for (Button* b : buttons)
      if (b->is_default() && b->visible() && b->enabled()) {
        b->click();
        return true;
      }
  }
  return Frame::on_key(args);
}

void SystemInstaller::on_back(void* self, Control&) {
  auto* s = static_cast<SystemInstaller*>(self);
  switch (s->page()) {
    case Page::Disk: s->show_page(Page::Welcome); break;
    case Page::Options: s->show_page(Page::Disk); break;
    case Page::Confirm: s->show_page(Page::Options); break;
    case Page::Finished:
      if (s->status_ != InstallStatus::Ok) {
        s->refresh_disks();
        s->show_page(Page::Disk);
      }
      break;
    default: break;
  }
}

void SystemInstaller::on_next(void* self, Control&) {
  auto* s = static_cast<SystemInstaller*>(self);
  switch (s->page()) {
    case Page::Welcome:
      s->refresh_disks();
      s->show_page(Page::Disk);
      break;
    case Page::Disk: {
      const InstallDisk* d = s->chosen();
      if (!d || d->bytes < install::kMinimumDiskBytes) return;
      s->target_ = *d;
      s->fill_options();
      s->show_page(Page::Options);
      break;
    }
    case Page::Options:
      s->options_.copy_everything = s->copy_.checked();
      s->options_.boot_entry = s->boot_.enabled() && s->boot_.checked();
      s->fill_confirm();
      s->show_page(Page::Confirm);
      break;
    case Page::Confirm:
      if (s->confirm_.checked()) s->start_install();
      break;
    case Page::Installing: break;
    case Page::Finished: s->close(); break;
  }
}

void SystemInstaller::on_cancel(void* self, Control&) {
  auto* s = static_cast<SystemInstaller*>(self);
  if (s->busy()) s->request_stop();
  else s->close();
}

void SystemInstaller::on_restart(void* self, Control&) {
  auto* s = static_cast<SystemInstaller*>(self);
  if (s->host_ && !s->busy()) s->host_->restart();
}

void SystemInstaller::on_refresh(void* self, Control&) {
  auto* s = static_cast<SystemInstaller*>(self);
  s->refresh_disks();
  s->update_disk_page();
}

void SystemInstaller::on_disk_changed(void* self, Control&) { static_cast<SystemInstaller*>(self)->update_disk_page(); }

void SystemInstaller::on_confirm_changed(void* self, Control&) {
  auto* s = static_cast<SystemInstaller*>(self);
  if (s->page() == Page::Confirm) s->next_.set_enabled(s->confirm_.checked());
}

}  // namespace desktop
