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

// Battery Settings: the battery's charge, and the firmware's charge limit, which stops charging before the battery is full so that a laptop
// that stays plugged in keeps a healthier battery. Opened from the battery's icon in the taskbar and from the battery in the computer
// manager's hardware tree (its menu, and the Device menu).
//
//   Charge:            [meter]
//                      85% - Charging
//   [x] Limit charging to protect the battery
//   Stop charging at:  [ 80 ] %          (only where the firmware takes a percentage)
//   <a line on what the limit does, or why it cannot be changed>
//                                   OK  Cancel  Apply
//
// The firmware's own range is kept: the spin box goes from its lowest percentage to 99 (100 is "no limit": the check box). A firmware with
// only an on / off mode (Lenovo's conservation mode) shows the check box alone, and says that it picks the level itself. Without a charge
// limit the controls are unavailable and the line says why.
//
// OK applies and closes, Apply applies and stays, Cancel drops what was not applied; the close button asks whether to apply changes that
// were not. When the firmware refuses a limit, the window stays open and says so, with the focus on the check box. Enter is OK, Escape Cancel.
// update() (the desktop calls it while the window is open) follows the charge; the limit is read when the window opens and after Apply.
#pragma once
#include "Desktop/BatteryStatus.hpp"
#include "Desktop/StackPanel.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/CheckBox.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/LevelMeter.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/SpinBox.hpp"
#include "Gui/MessageDialog.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Utility/String.hpp"

namespace desktop {

class BatterySettings : public gui::Frame {
 public:
  static constexpr uint8_t kDefaultLimit = 80;   // where a limit that is turned on starts, when the firmware had none

  explicit BatterySettings(allocators::IAllocator& allocator);

  // The battery (nullptr: none); it must outlive the window. Reads it at once.
  void set_battery(IBatterySettings* battery);
  // Where the question about changes that were not applied is asked (nullptr: the close button just closes). It must outlive the window.
  void set_confirm_dialog(gui::MessageDialog* dialog) { confirm_ = dialog; }
  // Reads the charge and the limit again and drops what was not applied (opening the window does this).
  void reload();
  // Reads the charge again.
  void update();
  // True when the controls say something other than what the firmware has.
  bool pending() const;
  // Sets the limit the controls say. False (with the reason shown) when the firmware did not take it.
  bool apply();

  gui::CheckBox& limit_check() { return limit_check_; }
  gui::SpinBox& stop_box() { return stop_; }
  // Whether the "Stop charging at" row shows (a firmware that takes a percentage, or none at all).
  bool percent_shown() const { return stop_row_.visible(); }
  gui::LevelMeter& meter() { return meter_; }
  gui::Label& charge_line() { return charge_; }
  gui::Label& note_line() { return note_; }
  gui::Label& status_line() { return status_; }
  gui::Button& ok_button() { return ok_button_; }
  gui::Button& cancel_button() { return cancel_button_; }
  gui::Button& apply_button() { return apply_button_; }
  const BatteryChargeLimit& limit() const { return limit_; }

  bool on_key(const gui::KeyArgs& args) override;
  bool close_requested() override;

 private:
  static void on_changed(void* self, gui::Control&);
  static void on_ok(void* self, gui::Control&);
  static void on_cancel(void* self, gui::Control&);
  static void on_apply(void* self, gui::Control&);
  static void on_confirm_result(void* self, gui::Control&);
  void show_charge(const TaskBattery& battery);
  void show_limit();
  void update_controls();
  uint8_t wanted() const;   // the limit the controls ask for (100: none)

  IBatterySettings* battery_ = nullptr;
  gui::MessageDialog* confirm_ = nullptr;
  BatteryChargeLimit limit_;
  bool asking_ = false;
  StackColumn body_;
  gui::Panel charge_row_, charge_line_row_, indent_, stop_row_, stop_gap_, gap_, filler_;
  gui::Label charge_label_, charge_, stop_label_, percent_label_, note_, source_, status_;
  gui::LevelMeter meter_;
  gui::CheckBox limit_check_;
  gui::SpinBox stop_;
  StackRow buttons_;
  gui::Panel spacer_, gap_a_, gap_b_;
  gui::Button ok_button_, cancel_button_, apply_button_;
  String text_;
};

}  // namespace desktop
