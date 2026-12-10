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

// The keyboard as remote desktop protocols name its keys: RDP by the PC/AT keyboard's scan codes (set 1, the codes a Windows keyboard driver
// sees; MS-RDPBCGR 2.2.8.1.1.3.1.1.1), VNC by X keysyms (the symbol a key types, RFC 6143 7.5.4), and QEMU's VNC extension by both.
#pragma once
#include <stdint.h>

namespace network::remote {

// The set-1 make code of a key (USB HID usage), with kExtendedScancode added for the keys that are sent after an E0 prefix; 0 for a key that
// has none. Pause is kPauseScancode: it is sent as E1 1D 45 (RDP: 0x1D with KBDFLAGS_EXTENDED1, then 0x45).
constexpr uint16_t kExtendedScancode = 0x100;
constexpr uint16_t kPauseScancode = 0x245;
uint16_t hid_to_scancode(uint8_t usage);

// The same as QEMU's extended key event wants it (the XT code in one number: an E0-prefixed code with its top bit set); 0 for none.
uint32_t hid_to_qemu_keycode(uint8_t usage);

// The X keysym a key sends with the modifier keys held (hardware::modifier bits): the symbol of the character it types on a US keyboard
// for the keys that type one, else the key's own symbol (XK_Return, XK_Shift_L, ...); 0 for a key that has none.
uint32_t hid_to_keysym(uint8_t usage, uint8_t modifiers);

// The keysym of a Unicode character (Latin-1 as it is, the rest as 0x01000000 + the code point); 0 for one that is not a character.
uint32_t codepoint_to_keysym(uint32_t codepoint);

}  // namespace network::remote
