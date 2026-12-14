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

// ASUS's notebook hotkeys through ACPI-WMI (Zenbook, Vivobook, ExpertBook, ROG, TUF), as Linux's asus-wmi.c with asus-nb-wmi.c.
//
// The management interface is method block 97845ED0-4E6D-11DE-8A39-0800200C9A66, instance 0: the method id is a four-character code
// ("INIT" 0x54494E49, "SPEC" 0x43455053, "SFUN" 0x4E554653, ...) and the input six little-endian u32 arguments. At start INIT(0, 0) turns
// the hotkeys on on some models; SPEC(0, 9) and SFUN(0, 0) are read as asus_wmi_platform_init() does.
//
// Events come on block 0B3CBB35-E3C2-45ED-91C2-4C5A6D195D1C: _WED gives an integer whose low 16 bits are the code, looked up in
// asus_nb_wmi_keymap (0x2E / 0x2F brightness down / up, 0x30-0x32 volume and mute, 0x40-0x45 media, 0x7C microphone mute).
//
// Reported: brightness (unless the ACPI video extensions do it), volume up / down and mute, the media keys, the microphone mute. The display,
// radio, touchpad, keyboard-light, fan-mode and launcher keys have no use here.
#pragma once
#include <stdint.h>
#include "Hardware/Acpi/AcpiEvents.hpp"
#include "Hardware/Platform/Laptop/AcpiWmi.hpp"
#include "Hardware/Platform/Laptop/PlatformHotkeys.hpp"

namespace hardware {

// The key of an event code; 0 for one that is not reported.
uint8_t asus_wmi_key(uint32_t code);
// The management method block (97845ED0-4E6D-11DE-8A39-0800200C9A66), or nullptr. `wmi` has been scanned.
const WmiBlock* asus_wmi_management(AcpiWmi& wmi);
// asus_wmi_evaluate_method3(): calls method `method_id` of the management block with three u32 arguments (in a 24-byte input) and gives
// its integer result. False when there is no block, the method faulted, returned no integer, or returned 0xFFFFFFFE (unsupported).
[[nodiscard]] bool asus_wmi_evaluate(AcpiWmi& wmi, const WmiBlock* management, uint32_t method_id, uint32_t arg0, uint32_t arg1, uint32_t arg2, uint32_t* result);

class AsusWmiHotkeys final : public IAcpiNotifyListener {
 public:
  static constexpr uint32_t kMethodInit = 0x54494E49, kMethodSpec = 0x43455053, kMethodSfun = 0x4E554653;
  static constexpr uint32_t kUnsupported = 0xFFFFFFFE;
  static constexpr uint32_t kEventMask = 0xFFFF;

  AsusWmiHotkeys(AcpiWmi& wmi, PlatformKeySink sink, void* context, bool brightness) : wmi_(wmi), sink_(sink), context_(context), brightness_(brightness) {}
  // Finds the event block and runs INIT, SPEC and SFUN when the management block is there. False without the event block.
  [[nodiscard]] bool initialize();
  uint32_t spec() const { return spec_; }
  uint32_t functions() const { return sfun_; }
  void on_notify(acpi::Node* device, uint32_t value) override;
  // asus_wmi_evaluate_method3(): the method's integer result; false when it faulted, returned no integer, or kUnsupported.
  [[nodiscard]] bool evaluate(uint32_t method_id, uint32_t arg0, uint32_t arg1, uint32_t arg2, uint32_t* result);

 private:
  [[nodiscard]] bool event_code(uint32_t value, uint32_t* code);
  void handle(uint32_t code);

  AcpiWmi& wmi_;
  PlatformKeySink sink_;
  void* context_;
  bool brightness_;
  const WmiBlock* event_ = nullptr;
  const WmiBlock* management_ = nullptr;
  uint32_t spec_ = 0, sfun_ = 0;
};

}  // namespace hardware
