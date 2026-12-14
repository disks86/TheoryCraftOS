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

#include "Hardware/Platform/Laptop/AsusWmi.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Kernel/Sync.hpp"

namespace hardware {

namespace {
constexpr WmiGuid kEventGuid = wmi_guid("0B3CBB35-E3C2-45ED-91C2-4C5A6D195D1C");
constexpr WmiGuid kManagementGuid = wmi_guid("97845ED0-4E6D-11DE-8A39-0800200C9A66");
constexpr uint32_t kBrightnessDown = 0x2E, kBrightnessUp = 0x2F;   // ASUS_WMI_BRN_DOWN / _UP
constexpr uint32_t kArgumentBytes = 24;                             // struct bios_args: six u32
}  // namespace

uint8_t asus_wmi_key(uint32_t code) {
  switch (code) {
    case kBrightnessDown: return key::kBrightnessDown;
    case kBrightnessUp: return key::kBrightnessUp;
    case 0x30: return key::kVolumeUp;
    case 0x31: return key::kVolumeDown;
    case 0x32: return key::kMute;
    case 0x40: return key::kMediaPrevious;
    case 0x41: return key::kMediaNext;
    case 0x43: return key::kMediaStop;
    case 0x45: return key::kMediaPlayPause;
    case 0x7C: return platform_key::kMicMute;
    default: return 0;
  }
}

bool asus_wmi_evaluate(AcpiWmi& wmi, const WmiBlock* management, uint32_t method_id, uint32_t arg0, uint32_t arg1, uint32_t arg2, uint32_t* result) {
  if (!management) [[unlikely]] return false;
  uint8_t args[kArgumentBytes] = {};
  const uint32_t values[3] = {arg0, arg1, arg2};
  for (uint32_t i = 0; i < 3; ++i)
    for (uint32_t b = 0; b < 4; ++b) args[i * 4 + b] = static_cast<uint8_t>(values[i] >> (8 * b));
  acpi::AmlInterpreter& vm = wmi.interpreter();
  kernel::ScopedRecursiveMutex guard(vm.mutex());
  acpi::Value r;
  if (!wmi.call_method(*management, 0, method_id, ConstByteView(args), &r) || r.kind != acpi::ValueKind::Integer) [[unlikely]] return false;
  const uint32_t value = static_cast<uint32_t>(r.integer);
  if (value == AsusWmiHotkeys::kUnsupported) [[unlikely]] return false;
  *result = value;
  return true;
}

const WmiBlock* asus_wmi_management(AcpiWmi& wmi) { return wmi.find(kManagementGuid, WmiBlock::kMethod); }

bool AsusWmiHotkeys::evaluate(uint32_t method_id, uint32_t arg0, uint32_t arg1, uint32_t arg2, uint32_t* result) {
  return asus_wmi_evaluate(wmi_, management_, method_id, arg0, arg1, arg2, result);
}

bool AsusWmiHotkeys::initialize() {
  event_ = wmi_.find(kEventGuid, WmiBlock::kEvent);
  management_ = asus_wmi_management(wmi_);
  if (!event_) return false;
  uint32_t ignored = 0;
  (void)evaluate(kMethodInit, 0, 0, 0, &ignored);   // ("INIT enables hotkeys on some models")
  (void)evaluate(kMethodSpec, 0, 0x9, 0, &spec_);
  (void)evaluate(kMethodSfun, 0, 0, 0, &sfun_);
  (void)wmi_.enable_event(*event_);
  return true;
}

bool AsusWmiHotkeys::event_code(uint32_t value, uint32_t* code) {
  acpi::AmlInterpreter& vm = wmi_.interpreter();
  kernel::ScopedRecursiveMutex guard(vm.mutex());
  acpi::Value data;
  if (!wmi_.event_data(*event_, value, &data) || data.kind != acpi::ValueKind::Integer) [[unlikely]] return false;
  *code = static_cast<uint32_t>(data.integer) & kEventMask;
  return true;
}

void AsusWmiHotkeys::handle(uint32_t code) {
  if (!brightness_ && (code == kBrightnessUp || code == kBrightnessDown)) return;   // (asus_nb_wmi_key_filter)
  platform_key_tap(sink_, context_, asus_wmi_key(code));
}

void AsusWmiHotkeys::on_notify(acpi::Node* device, uint32_t value) {
  if (!event_ || !AcpiWmi::is_event(*event_, device, value)) return;
  uint32_t code = 0;
  if (event_code(value, &code)) handle(code);
}

}  // namespace hardware
