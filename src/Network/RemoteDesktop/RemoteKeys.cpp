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

#include "Network/RemoteDesktop/RemoteKeys.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace network::remote {

namespace {

constexpr uint16_t E = kExtendedScancode;

// USB HID usage (keyboard page) -> set-1 make code, after Microsoft's "USB HID to PS/2 Scan Code Translation Table".
struct ScancodeTable {
  uint16_t code[256] = {};
  constexpr ScancodeTable() {
    const uint8_t letters[26] = {0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                                 0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C};
    for (int i = 0; i < 26; ++i) code[0x04 + i] = letters[i];
    for (int i = 0; i < 10; ++i) code[0x1E + i] = static_cast<uint16_t>(0x02 + i);   // 1..9, 0
    code[0x28] = 0x1C;  // Enter
    code[0x29] = 0x01;  // Escape
    code[0x2A] = 0x0E;  // Backspace
    code[0x2B] = 0x0F;  // Tab
    code[0x2C] = 0x39;  // Space
    code[0x2D] = 0x0C;  // - _
    code[0x2E] = 0x0D;  // = +
    code[0x2F] = 0x1A;  // [ {
    code[0x30] = 0x1B;  // ] }
    code[0x31] = 0x2B;  // \ |
    code[0x32] = 0x2B;  // non-US # ~
    code[0x33] = 0x27;  // ; :
    code[0x34] = 0x28;  // ' "
    code[0x35] = 0x29;  // ` ~
    code[0x36] = 0x33;  // , <
    code[0x37] = 0x34;  // . >
    code[0x38] = 0x35;  // / ?
    code[0x39] = 0x3A;  // Caps Lock
    for (int i = 0; i < 10; ++i) code[0x3A + i] = static_cast<uint16_t>(0x3B + i);   // F1..F10
    code[0x44] = 0x57;  // F11
    code[0x45] = 0x58;  // F12
    code[0x46] = E | 0x37;   // Print Screen
    code[0x47] = 0x46;       // Scroll Lock
    code[0x48] = kPauseScancode;
    code[0x49] = E | 0x52;   // Insert
    code[0x4A] = E | 0x47;   // Home
    code[0x4B] = E | 0x49;   // Page Up
    code[0x4C] = E | 0x53;   // Delete
    code[0x4D] = E | 0x4F;   // End
    code[0x4E] = E | 0x51;   // Page Down
    code[0x4F] = E | 0x4D;   // Right
    code[0x50] = E | 0x4B;   // Left
    code[0x51] = E | 0x50;   // Down
    code[0x52] = E | 0x48;   // Up
    code[0x53] = 0x45;       // Num Lock
    code[0x54] = E | 0x35;   // Keypad /
    code[0x55] = 0x37;       // Keypad *
    code[0x56] = 0x4A;       // Keypad -
    code[0x57] = 0x4E;       // Keypad +
    code[0x58] = E | 0x1C;   // Keypad Enter
    const uint8_t keypad[10] = {0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49, 0x52};   // 1..9, 0
    for (int i = 0; i < 10; ++i) code[0x59 + i] = keypad[i];
    code[0x63] = 0x53;       // Keypad .
    code[0x64] = 0x56;       // non-US \ |
    code[0x65] = E | 0x5D;   // Application (Menu)
    code[0x66] = E | 0x5E;   // Power
    code[0x67] = 0x59;       // Keypad =
    const uint8_t f13[12] = {0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x6B, 0x6C, 0x6D, 0x6E, 0x76};   // F13..F24
    for (int i = 0; i < 12; ++i) code[0x68 + i] = f13[i];
    code[0x7F] = E | 0x20;   // Mute
    code[0x80] = E | 0x30;   // Volume Up
    code[0x81] = E | 0x2E;   // Volume Down
    code[0x85] = 0x7E;       // Keypad , (Brazil)
    code[0x87] = 0x73;       // International1 (Ro)
    code[0x88] = 0x70;       // International2 (Katakana/Hiragana)
    code[0x89] = 0x7D;       // International3 (Yen)
    code[0x8A] = 0x79;       // International4 (Henkan)
    code[0x8B] = 0x7B;       // International5 (Muhenkan)
    code[0x90] = 0xF2;       // LANG1 (Hangul/English)
    code[0x91] = 0xF1;       // LANG2 (Hanja)
    code[0xE0] = 0x1D;       // Left Control
    code[0xE1] = 0x2A;       // Left Shift
    code[0xE2] = 0x38;       // Left Alt
    code[0xE3] = E | 0x5B;   // Left GUI
    code[0xE4] = E | 0x1D;   // Right Control
    code[0xE5] = 0x36;       // Right Shift
    code[0xE6] = E | 0x38;   // Right Alt
    code[0xE7] = E | 0x5C;   // Right GUI
    code[0xE8] = E | 0x22;   // Play/Pause
    code[0xE9] = E | 0x24;   // Stop
    code[0xEA] = E | 0x10;   // Previous Track
    code[0xEB] = E | 0x19;   // Next Track
  }
};
constexpr ScancodeTable kScancodes;

// The keysyms of the keys that do not type a character (X11's keysymdef.h).
struct KeysymTable {
  uint32_t sym[256] = {};
  constexpr KeysymTable() {
    sym[0x28] = 0xFF0D;   // Return
    sym[0x29] = 0xFF1B;   // Escape
    sym[0x2A] = 0xFF08;   // BackSpace
    sym[0x2B] = 0xFF09;   // Tab
    sym[0x39] = 0xFFE5;   // Caps_Lock
    for (int i = 0; i < 12; ++i) sym[0x3A + i] = 0xFFBE + i;   // F1..F12
    sym[0x46] = 0xFF61;   // Print
    sym[0x47] = 0xFF14;   // Scroll_Lock
    sym[0x48] = 0xFF13;   // Pause
    sym[0x49] = 0xFF63;   // Insert
    sym[0x4A] = 0xFF50;   // Home
    sym[0x4B] = 0xFF55;   // Prior
    sym[0x4C] = 0xFFFF;   // Delete
    sym[0x4D] = 0xFF57;   // End
    sym[0x4E] = 0xFF56;   // Next
    sym[0x4F] = 0xFF53;   // Right
    sym[0x50] = 0xFF51;   // Left
    sym[0x51] = 0xFF54;   // Down
    sym[0x52] = 0xFF52;   // Up
    sym[0x53] = 0xFF7F;   // Num_Lock
    sym[0x54] = 0xFFAF;   // KP_Divide
    sym[0x55] = 0xFFAA;   // KP_Multiply
    sym[0x56] = 0xFFAD;   // KP_Subtract
    sym[0x57] = 0xFFAB;   // KP_Add
    sym[0x58] = 0xFF8D;   // KP_Enter
    for (int i = 0; i < 9; ++i) sym[0x59 + i] = 0xFFB1 + i;   // KP_1..KP_9
    sym[0x62] = 0xFFB0;   // KP_0
    sym[0x63] = 0xFFAE;   // KP_Decimal
    sym[0x65] = 0xFF67;   // Menu
    sym[0x66] = 0x1008FF2A;   // XF86PowerOff
    sym[0x67] = 0xFFBD;   // KP_Equal
    for (int i = 0; i < 12; ++i) sym[0x68 + i] = 0xFFCA + i;   // F13..F24
    sym[0x7F] = 0x1008FF12;   // XF86AudioMute
    sym[0x80] = 0x1008FF13;   // XF86AudioRaiseVolume
    sym[0x81] = 0x1008FF11;   // XF86AudioLowerVolume
    sym[0x85] = 0xFFAC;   // KP_Separator
    sym[0x88] = 0xFF27;   // Hiragana_Katakana
    sym[0x8A] = 0xFF23;   // Henkan
    sym[0x8B] = 0xFF22;   // Muhenkan
    sym[0x90] = 0xFF31;   // Hangul
    sym[0x91] = 0xFF34;   // Hangul_Hanja
    sym[0xE0] = 0xFFE3;   // Control_L
    sym[0xE1] = 0xFFE1;   // Shift_L
    sym[0xE2] = 0xFFE9;   // Alt_L
    sym[0xE3] = 0xFFEB;   // Super_L
    sym[0xE4] = 0xFFE4;   // Control_R
    sym[0xE5] = 0xFFE2;   // Shift_R
    sym[0xE6] = 0xFFEA;   // Alt_R
    sym[0xE7] = 0xFFEC;   // Super_R
    sym[0xE8] = 0x1008FF14;   // XF86AudioPlay
    sym[0xE9] = 0x1008FF15;   // XF86AudioStop
    sym[0xEA] = 0x1008FF16;   // XF86AudioPrev
    sym[0xEB] = 0x1008FF17;   // XF86AudioNext
    sym[0xEC] = 0x1008FF02;   // XF86MonBrightnessUp
    sym[0xED] = 0x1008FF03;   // XF86MonBrightnessDown
  }
};
constexpr KeysymTable kKeysyms;

}  // namespace

uint16_t hid_to_scancode(uint8_t usage) { return kScancodes.code[usage]; }

uint32_t hid_to_qemu_keycode(uint8_t usage) {
  const uint16_t code = kScancodes.code[usage];
  if (code == kPauseScancode) return 0xC6;   // (QEMU's number for Pause)
  return (code & 0x7F) | ((code & kExtendedScancode) ? 0x80u : 0u);
}

uint32_t hid_to_keysym(uint8_t usage, uint8_t modifiers) {
  // The keypad's keys have their own symbols whatever they type; so have Return, Tab and Backspace, which key_to_ascii() gives as control
  // characters.
  if (kKeysyms.sym[usage]) return kKeysyms.sym[usage];
  const char c = hardware::key_to_ascii(usage, modifiers & hardware::modifier::kShift);   // (Control and Alt travel as keys of their own)
  const uint8_t u = static_cast<uint8_t>(c);
  return u >= 0x20 && u < 0x7F ? u : 0;
}

uint32_t codepoint_to_keysym(uint32_t codepoint) {
  if ((codepoint >= 0x20 && codepoint < 0x7F) || (codepoint >= 0xA0 && codepoint <= 0xFF)) return codepoint;
  if (codepoint == '\n' || codepoint == '\r') return 0xFF0D;
  if (codepoint == '\t') return 0xFF09;
  if (codepoint < 0x100 || codepoint > 0x10FFFF || (codepoint >= 0xD800 && codepoint < 0xE000)) return 0;
  return 0x01000000u + codepoint;
}

}  // namespace network::remote
