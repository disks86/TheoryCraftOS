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

// Intel's HID event filter and virtual buttons: the ACPI devices through which most laptops and convertibles with Intel processors since
// Skylake (Dell XPS and Latitude, HP Spectre, EliteBook and Envy, Lenovo Yoga and IdeaPad, Microsoft Surface, ...) report the power button
// under Modern Standby, the tablet buttons and some hotkeys. As Linux's drivers/platform/x86/intel/hid.c and vbtn.c.
//
// The HID event filter (INT33D5 and its successors): its methods are reached through _DSM EEEC56B3-4442-408F-A792-4EDD4D758054 revision 1
// when function 0's bitmap lists them, else by name (BTNL 1, HDMM 2, HDSM 3, HDEM 4, BTNS 5, BTNE 6, HEBC 7 and 9, VGBS 8). It is used only
// in "simple mode" (HDMM returns 0); HDSM(1) turns the events on and BTNL the power button. Notify 0xC0 means "ask HDEM for the event", 0xCE
// / 0xCF are the power button, and 0xC2 to 0xCF are the five-button array of a tablet (Windows, volume, rotation lock, power) when HEBC
// says the platform has one (bit 17, or bits 17-18 of the second version), in which case BTNE(BTNC) turns it on.
//
// The virtual buttons (INT33D6): VBDL turns them on; each notification is a button: even values press, odd release (0xC0 power, 0xC2
// Windows, 0xC4 / 0xC6 volume up / down, 0xC8 rotation lock).
//
// Not reported (nothing here uses them): the tablet-mode and dock switches (0xCA to 0xCD and VGBS), the rotation lock, and the radio kill
// key (HDEM 8). The wake-from-sleep behaviour (wakeup mode) does not apply: these devices are only listened to while the system runs.
#pragma once
#include <stdint.h>
#include "Hardware/Acpi/AcpiEvents.hpp"
#include "Hardware/Platform/Laptop/PlatformHotkeys.hpp"

namespace hardware {

// The key of an HDEM event index; 0 for one that is not reported.
uint8_t intel_hid_event_key(uint64_t index);
// The key of a five-button-array notification (and whether it is a press); 0 for one that is not reported.
uint8_t intel_hid_array_key(uint32_t event, bool* pressed);
// The key of a virtual-button notification (and whether it is a press); 0 for one that is not reported.
uint8_t intel_vbtn_key(uint32_t event, bool* pressed);

class IntelHidEvents final : public IAcpiNotifyListener {
 public:
  enum Function : uint32_t { kBtnl = 1, kHdmm = 2, kHdsm = 3, kHdem = 4, kBtns = 5, kBtne = 6, kHebcV1 = 7, kVgbs = 8, kHebcV2 = 9, kFunctionCount = 10 };

  IntelHidEvents(acpi::AmlInterpreter& vm, PlatformKeySink sink, void* context, bool brightness)
      : vm_(vm), sink_(sink), context_(context), brightness_(brightness) {}

  // Finds the device, checks it is in simple mode and turns its events (and the button array, and the power button) on. False if there is
  // no such device, it is not in simple mode, or HDSM failed.
  [[nodiscard]] bool initialize();
  acpi::Node* device() const { return device_; }
  bool has_button_array() const { return array_; }
  uint32_t dsm_functions() const { return dsm_mask_; }
  void on_notify(acpi::Node* device, uint32_t value) override;
  // HDSM(0) and the array off (BTNE(1): the power button stays on), as the driver's remove() does.
  void shutdown();

 private:
  [[nodiscard]] bool evaluate(Function function, uint64_t* out);
  [[nodiscard]] bool execute(Function function, uint64_t argument);
  void key(uint8_t usage, bool pressed);

  acpi::AmlInterpreter& vm_;
  PlatformKeySink sink_;
  void* context_;
  bool brightness_;
  acpi::Node* device_ = nullptr;
  uint32_t dsm_mask_ = 0;
  bool array_ = false;
};

class IntelVirtualButtons final : public IAcpiNotifyListener {
 public:
  IntelVirtualButtons(acpi::AmlInterpreter& vm, PlatformKeySink sink, void* context) : vm_(vm), sink_(sink), context_(context) {}
  // Finds INT33D6 with a VBDL method and runs it. False without one (a device with switches only has nothing to report here).
  [[nodiscard]] bool initialize();
  acpi::Node* device() const { return device_; }
  void on_notify(acpi::Node* device, uint32_t value) override;

 private:
  acpi::AmlInterpreter& vm_;
  PlatformKeySink sink_;
  void* context_;
  acpi::Node* device_ = nullptr;
};

}  // namespace hardware
