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

// The hotkeys of the laptops people buy: every maker's ACPI interface this system knows, found in the tables and listened to as one.
//
// - Dell (Inspiron, XPS, Latitude, Vostro): ACPI-WMI 9DBB5994 (DellWmiHotkeys).
// - HP (Pavilion, Envy, Spectre, EliteBook, ProBook, OMEN, Victus): ACPI-WMI 95F24279 / 5FB7F034 (HpWmiHotkeys).
// - Lenovo ThinkPad: HKEY (ThinkPadHotkeys); IdeaPad, Yoga, Legion: VPC2004 (IdeaPadHotkeys).
// - ASUS (Zenbook, Vivobook, ExpertBook, ROG, TUF): ACPI-WMI 0B3CBB35 / 97845ED0 (AsusWmiHotkeys).
// - Any maker's Intel laptop or convertible: the HID event filter and the virtual buttons (IntelHidEvents, IntelVirtualButtons).
//
// Acer has no driver here: the keys acer-wmi reports that mean something to this system (volume, media, brightness) are the ones Linux
// marks KE_IGNORE because the keyboard controller sends them too.
//
// The keys go to a PlatformKeySink; LaptopKeyboard turns the ordinary ones into a keyboard of the system's (so they reach the desktop and
// programs the way a USB keyboard's media keys do), and the caller acts on the power, sleep and microphone mute keys itself.
#pragma once
#include <stdint.h>
#include "Hardware/Acpi/AcpiEvents.hpp"
#include "Hardware/Acpi/DellWmiHotkeys.hpp"
#include "Hardware/Keyboard/KeyboardBase.hpp"
#include "Hardware/Platform/Laptop/AcpiWmi.hpp"
#include "Hardware/Platform/Laptop/AsusWmi.hpp"
#include "Hardware/Platform/Laptop/HpWmi.hpp"
#include "Hardware/Platform/Laptop/IntelHid.hpp"
#include "Hardware/Platform/Laptop/LenovoHotkeys.hpp"
#include "Hardware/Platform/Laptop/PlatformHotkeys.hpp"
#include "Kernel/Sync.hpp"

namespace hardware {

class LaptopHotkeys final : public IAcpiNotifyListener {
 public:
  enum Driver : uint32_t { kDell = 1u << 0, kHp = 1u << 1, kThinkPad = 1u << 2, kIdeaPad = 1u << 3, kAsus = 1u << 4, kIntelHid = 1u << 5, kIntelVirtualButtons = 1u << 6 };
  static constexpr uint32_t kDriverCount = 7;

  // `brightness`: whether the brightness keys are passed on (not when the ACPI video extensions report them already). `delay` waits for the
  // IdeaPad's embedded controller.
  LaptopHotkeys(acpi::AmlInterpreter& vm, PlatformKeySink sink, void* context, bool brightness, IdeaPadHotkeys::Delay delay);
  // Looks for every driver's device and starts the ones found. Returns the Driver bits of those running.
  uint32_t initialize();
  uint32_t drivers() const { return drivers_; }
  static const char* driver_name(Driver driver);
  void on_notify(acpi::Node* device, uint32_t value) override;
  // Turns the events off again where the interface has a way to (Intel HID, ThinkPad), before the machine shuts down.
  void shutdown();

 private:
  AcpiWmi wmi_;
  DellWmiHotkeys dell_;
  HpWmiHotkeys hp_;
  ThinkPadHotkeys thinkpad_;
  IdeaPadHotkeys ideapad_;
  AsusWmiHotkeys asus_;
  IntelHidEvents intel_hid_;
  IntelVirtualButtons intel_vbtn_;
  uint32_t drivers_ = 0;
};

// A keyboard that has only the keys the laptop hotkey drivers report. post() may be called from any thread (the one that runs the ACPI
// events); the events are read like any keyboard's, through poll().
class LaptopKeyboard final : public KeyboardBase {
 public:
  static constexpr uint32_t kCapacity = 32;
  const char* name() const override { return "laptop hotkeys"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  // Queues a key change. False when the queue is full (the change is dropped).
  bool post(uint8_t usage, bool pressed);

 protected:
  void fetch() override;
  void on_release_all() override;

 private:
  struct Change {
    uint8_t usage = 0;
    bool pressed = false;
  };
  kernel::Mutex pending_mutex_;   // the pending changes (taken inside KeyboardBase's lock in fetch(), alone in post())
  Change pending_[kCapacity] = {};
  uint32_t head_ = 0, count_ = 0;
  uint8_t held_[kCapacity] = {};  // keys pressed and not released, for on_release_all() (read under KeyboardBase's lock)
  uint32_t held_count_ = 0;
};

}  // namespace hardware
