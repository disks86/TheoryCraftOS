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

// Key identities are USB HID usage IDs (usage page 0x07). Every keyboard class
// translates its native codes (PS/2 scan codes, Linux key codes) to these.
#pragma once
#include <stdint.h>

namespace hardware {

namespace key {
constexpr uint8_t kA = 0x04;          // ... kZ = 0x1D
constexpr uint8_t k1 = 0x1E;          // ... k9 = 0x26, k0 = 0x27
constexpr uint8_t kEnter = 0x28;
constexpr uint8_t kEscape = 0x29;
constexpr uint8_t kBackspace = 0x2A;
constexpr uint8_t kTab = 0x2B;
constexpr uint8_t kSpace = 0x2C;
constexpr uint8_t kCapsLock = 0x39;
constexpr uint8_t kScrollLock = 0x47;
constexpr uint8_t kPageUp = 0x4B;
constexpr uint8_t kPageDown = 0x4E;
constexpr uint8_t kNumLock = 0x53;
constexpr uint8_t kDelete = 0x4C;
constexpr uint8_t kKeypadEnter = 0x58;
constexpr uint8_t kF1 = 0x3A;         // ... kF12 = 0x45
constexpr uint8_t kRight = 0x4F;
constexpr uint8_t kLeft = 0x50;
constexpr uint8_t kDown = 0x51;
constexpr uint8_t kUp = 0x52;
constexpr uint8_t kMute = 0x7F;       // keyboard page: Keyboard Mute, Volume Up, Volume Down
constexpr uint8_t kVolumeUp = 0x80;
constexpr uint8_t kVolumeDown = 0x81;
// The other keys of a laptop's Fn row come from the consumer page (0x0C) of HID, or from scan codes of their own. They have no code on the keyboard page, so they travel in codes the page
// leaves unused (0xE8 and up); a program that does not know them ignores them like any unknown key.
constexpr uint8_t kMediaPlayPause = 0xE8;
constexpr uint8_t kMediaStop = 0xE9;
constexpr uint8_t kMediaPrevious = 0xEA;
constexpr uint8_t kMediaNext = 0xEB;
constexpr uint8_t kBrightnessUp = 0xEC;
constexpr uint8_t kBrightnessDown = 0xED;
constexpr uint8_t kLeftControl = 0xE0;
constexpr uint8_t kLeftShift = 0xE1;
constexpr uint8_t kLeftAlt = 0xE2;
constexpr uint8_t kLeftGui = 0xE3;
constexpr uint8_t kRightControl = 0xE4;
constexpr uint8_t kRightShift = 0xE5;
constexpr uint8_t kRightAlt = 0xE6;
constexpr uint8_t kRightGui = 0xE7;
}  // namespace key

// Modifier bits, in the order of the USB HID boot report (usage 0xE0 + bit).
namespace modifier {
constexpr uint8_t kLeftControl = 1 << 0;
constexpr uint8_t kLeftShift = 1 << 1;
constexpr uint8_t kLeftAlt = 1 << 2;
constexpr uint8_t kLeftGui = 1 << 3;
constexpr uint8_t kRightControl = 1 << 4;
constexpr uint8_t kRightShift = 1 << 5;
constexpr uint8_t kRightAlt = 1 << 6;
constexpr uint8_t kRightGui = 1 << 7;
constexpr uint8_t kShift = kLeftShift | kRightShift;
constexpr uint8_t kControl = kLeftControl | kRightControl;
}  // namespace modifier

// The lock keys' states, in the order of the USB HID boot keyboard's LED output report (Num Lock, Caps Lock, Scroll Lock). A lock is toggled by
// a press of its key (not by its auto-repeat); the keyboards show the state on their LEDs.
namespace lock_key {
constexpr uint8_t kNumLock = 1 << 0;
constexpr uint8_t kCapsLock = 1 << 1;
constexpr uint8_t kScrollLock = 1 << 2;
constexpr uint8_t kAll = kNumLock | kCapsLock | kScrollLock;
// What the system starts with, and sets on every keyboard it finds: Num Lock on (the keypad types digits), the others off.
constexpr uint8_t kInitial = kNumLock;
}  // namespace lock_key

// The lock bit a key toggles (lock_key::), 0 for any other key.
constexpr uint8_t lock_of_key(uint8_t usage) {
  return usage == key::kCapsLock ? lock_key::kCapsLock : usage == key::kNumLock ? lock_key::kNumLock : usage == key::kScrollLock ? lock_key::kScrollLock : 0;
}

// US layout translation: the character a key produces with these modifiers, or
// 0 for keys that produce none (arrows, function keys, modifiers, ...). The keypad types its digits.
char key_to_ascii(uint8_t usage, uint8_t modifiers);
// The same with the lock keys as they are (lock_key:: bits): Caps Lock turns letters to capitals (and Shift back to small letters); without
// Num Lock the keypad's digit and decimal point keys type nothing (they are the navigation keys: keypad_navigation()).
char key_to_ascii(uint8_t usage, uint8_t modifiers, uint8_t locks);
// What a keypad digit or decimal point key is without Num Lock: the navigation key printed on it (1 End, 2 Down, 3 Page Down, 4 Left, 6 Right,
// 7 Home, 8 Up, 9 Page Up, 0 Insert, . Delete; 5 is nothing, 0). Any other key is returned as it is.
uint8_t keypad_navigation(uint8_t usage);

// Native code -> usage translation (0 = no such key).
// Scan code set 1: `code` is the make code without the release bit; `extended`
// means it followed a 0xE0 prefix.
uint8_t usage_from_scan_code_set1(uint8_t code, bool extended);
// Linux input-subsystem key codes (as used by virtio-input).
uint8_t usage_from_linux_key(uint16_t code);

}  // namespace hardware
