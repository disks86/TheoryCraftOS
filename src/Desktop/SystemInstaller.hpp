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

// "Install TheoryCraftOS": the wizard that installs the running system on a disk, the way a Linux distribution's installer does (see
// docs/Installer.md). The pages, with < Back, Next >, Cancel along the bottom (docs/UserInterfaceGuidelines.md, section 15):
//
//   Welcome     what the wizard does, and that the chosen disk is erased.
//   Disk        which disk: every disk of the machine but the one the system runs from, with its size, kind and what is on it now.
//   Options     whether to copy the user's files, settings and installed programs as well as the system, and whether the firmware starts the
//               new disk from now on (a boot entry; off for a USB stick, which a computer starts from its boot menu).
//   Confirm     what will happen. Installing erases the disk, so it waits for the box "Erase ... and install" to be ticked, and Install is never
//               the default button: Enter goes Back.
//   Installing  the stage, the file and a progress bar. Before the disk is touched the button is Cancel; from then on it is Stop (the disk's old
//               contents cannot be put back: a stopped installation leaves the disk empty), and it asks first.
//   Finished    how it went: Restart Now and Finish after an installation, < Back to try again after a failure.
//
// The work itself is done by the machine's install host (IInstallHost, in the kernel: src/SystemInstall.cpp) on a background thread.
#pragma once
#include "Desktop/StackPanel.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/CheckBox.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/ListView.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/Paragraph.hpp"
#include "Gui/Controls/ProgressBar.hpp"
#include "Gui/MessageDialog.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Install/DiskInstaller.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/FixedString.hpp"

namespace desktop {

// A disk the system could be installed on.
struct InstallDisk {
  uint32_t id = 0;                // SystemStorageDevices' id
  FixedString<64> name;           // the model, or the driver's name
  uint64_t bytes = 0;
  bool removable = false;         // a USB stick or memory card
  FixedString<96> contents;       // the names of its volumes ("Data, EFI"); empty when it has none the system can read
};

struct InstallOptions {
  bool copy_everything = false;   // the user's files, settings and installed programs too, not only the system
  bool boot_entry = true;         // make the new disk the one the firmware starts
};

struct InstallOutcome {
  bool boot_entry_written = false;
};

// What the wizard asks the machine to do. Implemented by the kernel (src/SystemInstall.cpp); tests give a fake.
class IInstallHost {
 public:
  // The disks that can be installed on (never the one the system runs from). False if they could not be listed.
  virtual bool list_disks(List<InstallDisk>* out) = 0;
  // Whether the firmware's boot entries can be written (UEFI variables).
  virtual bool can_write_boot_entries() = 0;
  // Installs on the disk `disk`. Runs on a background thread for as long as it takes; the observer reports progress and is asked whether to stop.
  virtual install::InstallStatus install(uint32_t disk, const InstallOptions& options, install::IInstallObserver& observer, install::InstallResult* result,
                                         InstallOutcome* outcome) = 0;
  // Restarts the machine (windows with unsaved changes are asked first).
  virtual void restart() = 0;

 protected:
  ~IInstallHost() = default;
};

class SystemInstaller : public gui::Frame, private install::IInstallObserver {
 public:
  static constexpr int32_t kWidth = 600, kHeight = 430;
  enum class Page : uint8_t { Welcome, Disk, Options, Confirm, Installing, Finished };

  explicit SystemInstaller(allocators::IAllocator& allocator);
  ~SystemInstaller();

  // The host must outlive the window. Without one, the Disk page says that installing is not possible here.
  void set_host(IInstallHost* host) { host_ = host; }

  // Opens the wizard at its first page in `manager` (or brings it to the front if it is open).
  bool open(gui::WindowManager& manager);

  Page page() const { return __atomic_load_n(&page_, __ATOMIC_ACQUIRE); }
  bool busy() const { return __atomic_load_n(&busy_, __ATOMIC_ACQUIRE); }
  // Waits for a running installation to end; false on timeout.
  bool wait_until_idle(uint64_t timeout_us);

  // The parts, for tests and the unattended self-test.
  gui::Button& back_button() { return back_; }
  gui::Button& next_button() { return next_; }
  gui::Button& cancel_button() { return cancel_; }
  gui::Button& restart_button() { return restart_; }
  gui::ListView& disk_list() { return disks_; }
  gui::CheckBox& copy_box() { return copy_; }
  gui::CheckBox& boot_box() { return boot_; }
  gui::CheckBox& confirm_box() { return confirm_; }
  gui::Paragraph& result_text() { return result_; }
  gui::Paragraph& disk_note() { return disk_note_; }
  gui::Label& stage_label() { return stage_; }
  gui::ProgressBar& bar() { return bar_; }
  gui::MessageDialog& stop_dialog() { return stop_dialog_; }
  const List<InstallDisk>& disks() const { return disk_entries_; }
  install::InstallStatus last_status() const { return status_; }
  const InstallOutcome& last_outcome() const { return outcome_; }

  bool on_key(const gui::KeyArgs& args) override;

 protected:
  bool close_requested() override;

 private:
  // install::IInstallObserver (on the installing thread)
  void stage(install::Stage stage) override;
  void file(StringView path) override;
  void bytes(uint64_t done, uint64_t total) override;
  bool cancelled() override { return __atomic_load_n(&stop_, __ATOMIC_ACQUIRE); }

  static void on_back(void* self, gui::Control&);
  static void on_next(void* self, gui::Control&);
  static void on_cancel(void* self, gui::Control&);
  static void on_restart(void* self, gui::Control&);
  static void on_refresh(void* self, gui::Control&);
  static void on_disk_changed(void* self, gui::Control&);
  static void on_confirm_changed(void* self, gui::Control&);
  static void on_stop_answer(void* self, gui::Control&);
  static void work(void* self);
  static void done(void* self, gui::Control&);

  void show_page(Page page);
  void refresh_disks();
  void update_disk_page();
  void fill_options();
  void fill_confirm();
  void start_install();
  void fill_result();
  void request_stop();
  const InstallDisk* chosen() const;
  void place_centered(gui::WindowManager& manager);

  IInstallHost* host_ = nullptr;
  Page page_ = Page::Welcome;
  bool busy_ = false, stop_ = false, touched_ = false;   // touched_: partitioning began (Cancel became Stop)
  install::InstallStatus status_ = install::InstallStatus::Ok;
  install::InstallResult result_data_;
  InstallOutcome outcome_;
  InstallOptions options_;
  InstallDisk target_;
  List<InstallDisk> disk_entries_;

  gui::Label heading_;
  StackColumn body_;
  // Welcome
  StackColumn welcome_page_;
  gui::Paragraph welcome_text_, welcome_usb_;
  // Disk
  StackColumn disk_page_;
  gui::Label disks_label_;
  gui::ListView disks_;
  gui::Paragraph disk_note_;
  StackRow disk_buttons_;
  gui::Panel disk_gap_;
  gui::Button refresh_;
  // Options
  StackColumn options_page_;
  gui::CheckBox copy_;
  gui::Paragraph copy_note_;
  gui::CheckBox boot_;
  gui::Paragraph boot_note_;
  // Confirm
  StackColumn confirm_page_;
  gui::Paragraph summary_, warning_;
  gui::CheckBox confirm_;
  // Installing
  StackColumn progress_page_;
  gui::Label stage_, file_;
  gui::ProgressBar bar_;
  gui::Label bytes_;
  gui::Paragraph progress_note_;
  // Finished
  StackColumn result_page_;
  gui::Paragraph result_;
  StackRow result_buttons_;
  gui::Button restart_;
  gui::Panel result_gap_;
  // Along the bottom
  StackRow buttons_;
  gui::Panel gap_;
  gui::Button back_, next_, cancel_;
  gui::MessageDialog stop_dialog_;
  String scratch_, size_a_, size_b_;
};

}  // namespace desktop
