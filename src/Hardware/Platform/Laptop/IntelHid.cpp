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

#include "Hardware/Platform/Laptop/IntelHid.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/Acpi/GpuAcpiNamespace.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Hardware/Platform/Laptop/AcpiWmi.hpp"
#include "Kernel/Sync.hpp"

namespace hardware {

namespace {
constexpr const char* kHidIds[] = {"INT33D5", "INTC1051", "INTC1054", "INTC1070", "INTC1076", "INTC1077", "INTC1078", "INTC107B", "INTC10CB", "INTC10CC", "INTC10F1", "INTC10F2"};
constexpr const char* kVbtnIds[] = {"INT33D6"};
constexpr const char* kMethodNames[IntelHidEvents::kFunctionCount] = {nullptr, "BTNL", "HDMM", "HDSM", "HDEM", "BTNS", "BTNE", "HEBC", "VGBS", "HEBC"};

constexpr AcpiDsmUuid make_uuid(const WmiGuid& g) {   // (the same layout: the first three fields little endian)
  AcpiDsmUuid u{};
  for (uint32_t i = 0; i < 16; ++i) u.bytes[i] = g.bytes[i];
  return u;
}
constexpr AcpiDsmUuid kHidDsm = make_uuid(wmi_guid("EEEC56B3-4442-408F-A792-4EDD4D758054"));
constexpr uint32_t kHidDsmRevision = 1;
constexpr uint64_t kHebcV2Array = 0x60000, kHebcV1Array = 0x20000;

// HDEM's event indexes (intel_hid_keymap). 8 is the radio kill key and 13 has two meanings in the specification: neither is reported.
constexpr uint8_t kHidEventKeys[21] = {
    0, 0, 0, key::kNumLock, 0x4A /* Home */, 0x4D /* End */, key::kPageUp, key::kPageDown, 0, platform_key::kPower, 0, platform_key::kSleep, 0, 0,
    key::kMediaStop, key::kMediaPlayPause, key::kMute, key::kVolumeUp, key::kVolumeDown, key::kBrightnessUp, key::kBrightnessDown};
}  // namespace

uint8_t intel_hid_event_key(uint64_t index) { return index < sizeof kHidEventKeys ? kHidEventKeys[index] : 0; }

uint8_t intel_hid_array_key(uint32_t event, bool* pressed) {
  // intel_array_keymap: the even codes are presses, their odd partners releases that Linux ignores (the press is reported as a tap).
  *pressed = true;
  switch (event) {
    case 0xC2: return key::kLeftGui;
    case 0xC4: return key::kVolumeUp;
    case 0xC6: return key::kVolumeDown;
    case 0xCE: return platform_key::kPower;
    default: return 0;   // (0xC3, 0xC5, 0xC7, 0xCF: the ignored releases; 0xC8 / 0xC9 the rotation lock)
  }
}

uint8_t intel_vbtn_key(uint32_t event, bool* pressed) {
  *pressed = (event & 1) == 0;
  switch (event) {
    case 0xC0: return platform_key::kPower;
    case 0xC2: case 0xC3: return key::kLeftGui;   // (the one key whose release is reported: Windows+key combinations)
    case 0xC4: return key::kVolumeUp;
    case 0xC6: return key::kVolumeDown;
    default: return 0;   // (0xC1, 0xC5, 0xC7 ignored releases; 0xC8 / 0xC9 rotation lock; 0xCA to 0xCD the dock and tablet switches)
  }
}

// --- The HID event filter

bool IntelHidEvents::evaluate(Function function, uint64_t* out) {
  if (function == 0 || function >= kFunctionCount) [[unlikely]] return false;
  if (dsm_mask_ & (1u << function)) {
    kernel::ScopedRecursiveMutex guard(vm_.mutex());
    acpi::Value r;
    if (AcpiDsm::call(vm_, platform_acpi::child(vm_, device_, "_DSM"), kHidDsm, kHidDsmRevision, function, DsmArgument::EmptyPackage, 0, &r) &&
        r.kind == acpi::ValueKind::Integer) {
      *out = r.integer;
      return true;
    }
  }
  return platform_acpi::evaluate_integer(vm_, device_, kMethodNames[function], nullptr, 0, out);   // (acpi_evaluate_dsm_typed failed or not offered)
}

bool IntelHidEvents::execute(Function function, uint64_t argument) {
  if (function == 0 || function >= kFunctionCount) [[unlikely]] return false;
  if (dsm_mask_ & (1u << function)) {
    kernel::ScopedRecursiveMutex guard(vm_.mutex());
    acpi::Value r;
    // acpi_evaluate_dsm() succeeds when the method returned an object; one that returns nothing counts as a failure there, and the named
    // method is tried.
    if (AcpiDsm::call(vm_, platform_acpi::child(vm_, device_, "_DSM"), kHidDsm, kHidDsmRevision, function, DsmArgument::IntegerPackage,
                      static_cast<uint32_t>(argument), &r) &&
        r.kind != acpi::ValueKind::Uninitialized)
      return true;
  }
  return platform_acpi::execute(vm_, device_, kMethodNames[function], &argument, 1);
}

bool IntelHidEvents::initialize() {
  device_ = platform_acpi::find_device(vm_, kHidIds, sizeof kHidIds / sizeof kHidIds[0]);
  if (!device_) return false;
  dsm_mask_ = 0;
  if (acpi::Node* dsm = platform_acpi::child(vm_, device_, "_DSM")) {   // function 0: the functions the _DSM has (a one- or two-byte buffer)
    kernel::ScopedRecursiveMutex guard(vm_.mutex());
    acpi::Value r;
    if (AcpiDsm::call(vm_, dsm, kHidDsm, kHidDsmRevision, 0, DsmArgument::EmptyPackage, 0, &r) && r.kind == acpi::ValueKind::Buffer && r.bytes) {
      if (r.length == 1) dsm_mask_ = r.bytes[0];
      else if (r.length >= 2) dsm_mask_ = static_cast<uint32_t>(r.bytes[0] | (r.bytes[1] << 8));
    }
  }
  uint64_t mode = 0;
  if (!evaluate(kHdmm, &mode) || mode != 0) [[unlikely]] {   // (not in simple mode: the events go another way)
    device_ = nullptr;
    return false;
  }
  uint64_t capabilities = 0;
  array_ = (evaluate(kHebcV2, &capabilities) && (capabilities & kHebcV2Array)) || (evaluate(kHebcV1, &capabilities) && (capabilities & kHebcV1Array));
  if (!execute(kHdsm, 1)) [[unlikely]] {
    device_ = nullptr;
    return false;
  }
  if (array_) {
    uint64_t buttons = 0;
    if (platform_acpi::evaluate_integer(vm_, device_, "BTNC", nullptr, 0, &buttons)) (void)execute(kBtne, buttons);
  }
  uint64_t ignored = 0;
  (void)evaluate(kBtnl, &ignored);   // the power button (a failure is not fatal)
  return true;
}

void IntelHidEvents::shutdown() {
  if (!device_) return;
  if (array_) (void)execute(kBtne, 1);
  (void)execute(kHdsm, 0);
}

void IntelHidEvents::key(uint8_t usage, bool pressed) {
  if (!usage || !sink_) return;
  if (!brightness_ && (usage == key::kBrightnessUp || usage == key::kBrightnessDown)) return;
  sink_(context_, usage, pressed);
  if (pressed) sink_(context_, usage, false);
}

void IntelHidEvents::on_notify(acpi::Node* device, uint32_t value) {
  if (!device_ || device != device_) return;
  if (!array_ && (value == 0xCE || value == 0xCF)) {   // the power button without the array: press and release come separately
    if (sink_) sink_(context_, platform_key::kPower, value == 0xCE);
    return;
  }
  if (value != 0xC0) {
    if (!array_) return;
    bool pressed = false;
    const uint8_t usage = intel_hid_array_key(value, &pressed);   // (sets `pressed`: looked up before it is read)
    key(usage, pressed);
    return;
  }
  uint64_t index = 0;
  if (!evaluate(kHdem, &index)) [[unlikely]] return;
  key(intel_hid_event_key(index), true);
}

// --- The virtual buttons

bool IntelVirtualButtons::initialize() {
  device_ = platform_acpi::find_device(vm_, kVbtnIds, 1);
  if (!device_ || !platform_acpi::child(vm_, device_, "VBDL")) {
    device_ = nullptr;
    return false;
  }
  (void)platform_acpi::execute(vm_, device_, "VBDL", nullptr, 0);   // (a failure is reported, not fatal, in vbtn.c)
  return true;
}

void IntelVirtualButtons::on_notify(acpi::Node* device, uint32_t value) {
  if (!device_ || device != device_ || !sink_) return;
  bool pressed = false;
  const uint8_t usage = intel_vbtn_key(value, &pressed);
  if (!usage) return;
  sink_(context_, usage, pressed);
  // A press is a tap unless its own release is reported (only the Windows key's is).
  if (pressed && usage != key::kLeftGui) sink_(context_, usage, false);
}

}  // namespace hardware
