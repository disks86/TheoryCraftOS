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

// What the laptop makers' hotkey drivers (Dell, HP, Lenovo, ASUS ACPI-WMI and Intel's HID event filter and virtual buttons) hand on: a key
// that went down or up. The keys are the USB HID usages of KeyCodes.hpp, plus three that have no usage on the keyboard page and that the
// system acts on itself rather than passing to programs: the microphone mute, the power button and the sleep key.
//
// Each driver keeps Linux's split between what it reports and what it drops: a key the firmware also sends through the keyboard controller
// (Linux maps it KE_IGNORE, or keeps it in thinkpad_acpi's reserved mask) is dropped so it does not arrive twice, and the brightness keys are
// dropped when the ACPI video extensions report them already (acpi_video_handles_brightness_key_presses()). Keys that would only mean
// something to a component this system does not have (radio kill switches, touchpad toggles, vendor launcher keys) are not reported.
#pragma once
#include <stdint.h>
#include "Hardware/Acpi/AmlInterpreter.hpp"

namespace hardware {

namespace platform_key {
constexpr uint8_t kMicMute = 0xFF;   // the microphone mute key (Linux KEY_MICMUTE)
constexpr uint8_t kPower = 0xFE;     // a power button that is not an ACPI fixed feature or PNP0C0C button (KEY_POWER)
constexpr uint8_t kSleep = 0xFD;     // the sleep key (KEY_SLEEP)
}  // namespace platform_key

// Called for every key change, on the thread that delivers the ACPI notifications. `pressed` false is the release.
using PlatformKeySink = void (*)(void* context, uint8_t key, bool pressed);

// A key that the firmware reports as one event (Linux's sparse_keymap "autorelease"): a press and its release.
inline void platform_key_tap(PlatformKeySink sink, void* context, uint8_t key) {
  if (!sink || key == 0) return;
  sink(context, key, true);
  sink(context, key, false);
}

// Helpers the drivers share. The caller holds the interpreter's lock where it says so.
namespace platform_acpi {
// A named object directly below `device` (not one found further up, as AmlInterpreter::find() would), or nullptr.
acpi::Node* child(acpi::AmlInterpreter& vm, acpi::Node* device, const char* name);
// _STA bit 0 (present): true when the device has no _STA (ACPI 6.5, 6.3.7), false when _STA fails or says absent.
bool present(acpi::AmlInterpreter& vm, acpi::Node* device);
// The first present Device (in namespace order) whose _HID or _CID is one of `ids`, or nullptr. Walks at most 8192 nodes.
acpi::Node* find_device(acpi::AmlInterpreter& vm, const char* const* ids, uint32_t id_count);
// The integer a method or name directly below `device` evaluates to, called with up to two integer arguments.
[[nodiscard]] bool evaluate_integer(acpi::AmlInterpreter& vm, acpi::Node* device, const char* name, const uint64_t* args, uint32_t arg_count, uint64_t* out);
// Runs a method directly below `device` with up to two integer arguments; its result is not looked at. False if it is not there or faulted.
[[nodiscard]] bool execute(acpi::AmlInterpreter& vm, acpi::Node* device, const char* name, const uint64_t* args, uint32_t arg_count);
}  // namespace platform_acpi

}  // namespace hardware
