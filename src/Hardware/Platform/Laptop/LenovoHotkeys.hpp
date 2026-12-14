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

// Lenovo's hotkeys: the ThinkPad HKEY device and the IdeaPad / Yoga / Legion "VPC" device.
//
// ThinkPad (IBM0068, LEN0068, LEN0268; Linux thinkpad_acpi.c, hotkey subdriver): MHKV gives the interface version; version 1 reads the mask
// of keys the firmware can report with MHKA(), version 2 with MHKA(1) (without MHKV there is no mask and the keys of 0x080C are assumed).
// MHKM(n, on) sets bit n-1 of the mask for each key the firmware has, and MHKC(1) turns reporting on. The firmware then says Notify(HKEY,
// 0x80), and MHKP returns the pending events until 0. Events 0x1001 to 0x1020 are the hot keys, scan codes 0 to 31. The keys the firmware
// handles itself (the keyboard light, volume and mute, and the brightness when the ACPI video extensions do it) are left out of the mask,
// as Linux's reserved mask does, so they are neither reported twice nor taken away from the firmware.
// Reported: Fn+F4 (sleep), the microphone mute and, when no video extension does it, the brightness keys.
//
// IdeaPad (VPC2004 with a _CFG; Linux ideapad-laptop.c): any notification means "read the VPC event bits": command 0x10 gives bits 0-7,
// 0x1A bits 8-15. A read is VPCW(1, command), then VPCR(1) polled until 0 (up to 200 ms), then VPCR(0) is the data.
// Reported: bit 8, the microphone mute. The other bits are the radio, touchpad, camera and backlight state changes and Lenovo's
// launcher keys, which have no use here; the brightness keys of these machines come through the ACPI video extensions.
#pragma once
#include <stdint.h>
#include "Hardware/Acpi/AcpiEvents.hpp"
#include "Hardware/Platform/Laptop/PlatformHotkeys.hpp"

namespace hardware {

// The key of a ThinkPad hot key scan code (event - 0x1001); 0 for one that is not reported. `brightness`: report the brightness keys.
uint8_t thinkpad_hotkey_key(uint32_t scan, bool brightness);

class ThinkPadHotkeys final : public IAcpiNotifyListener {
 public:
  static constexpr uint32_t kDefaultMask = 0x080C;   // Fn+F3, Fn+F4, Fn+F12: what a firmware without MHKA has
  static constexpr uint32_t kMaxEventsPerNotify = 64;
  ThinkPadHotkeys(acpi::AmlInterpreter& vm, PlatformKeySink sink, void* context, bool brightness)
      : vm_(vm), sink_(sink), context_(context), brightness_(brightness) {}
  // Finds HKEY, sets the mask and turns the hot keys on. False without the device or when MHKC is missing or fails.
  [[nodiscard]] bool initialize();
  acpi::Node* device() const { return device_; }
  uint32_t version() const { return version_; }
  uint32_t available_mask() const { return all_mask_; }
  uint32_t enabled_mask() const { return enabled_mask_; }
  void on_notify(acpi::Node* device, uint32_t value) override;
  void shutdown();   // MHKC(0)

 private:
  acpi::AmlInterpreter& vm_;
  PlatformKeySink sink_;
  void* context_;
  bool brightness_;
  acpi::Node* device_ = nullptr;
  uint32_t version_ = 0, all_mask_ = 0, enabled_mask_ = 0;
};

class IdeaPadHotkeys final : public IAcpiNotifyListener {
 public:
  static constexpr uint32_t kReadVpc1 = 0x10, kReadVpc2 = 0x1A;
  static constexpr uint32_t kBitMicMute = 8;
  using Delay = void (*)(uint32_t microseconds);
  IdeaPadHotkeys(acpi::AmlInterpreter& vm, PlatformKeySink sink, void* context, Delay delay) : vm_(vm), sink_(sink), context_(context), delay_(delay) {}
  [[nodiscard]] bool initialize();
  acpi::Node* device() const { return device_; }
  void on_notify(acpi::Node* device, uint32_t value) override;
  // read_ec_data(): false when a method is missing or faulted, or the controller did not answer within 200 ms.
  [[nodiscard]] bool read_ec(uint32_t command, uint64_t* data);

 private:
  acpi::AmlInterpreter& vm_;
  PlatformKeySink sink_;
  void* context_;
  Delay delay_;
  acpi::Node* device_ = nullptr;
};

}  // namespace hardware
