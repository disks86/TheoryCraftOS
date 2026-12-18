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


#pragma once
#include "Hardware/Mouse/IMouse.hpp"

namespace hardware {

// What one report of VMware's absolute pointer ("vmmouse", the backdoor's ABSPOINTER_DATA, four words) says, read the way Linux
// (drivers/input/mouse/vmmouse.c) reads it. The first word holds the buttons and, while the VM has captured the pointer, the relative flag; the other
// three are x, y and the wheel. Relative movement counts y upwards; the wheel is one signed byte that counts up as it turns toward the user.
// The protocol has no sideways wheel (neither VMware's hosts as Linux reads them nor QEMU's vmport send one): `wheel_x` is what the PS/2 mouse under it
// reported meanwhile (see VmwareMouse::fetch).
constexpr uint32_t kVmwareRelativePacket = 0x00010000u;
constexpr uint32_t kVmwareButtonLeft = 0x20, kVmwareButtonRight = 0x10, kVmwareButtonMiddle = 0x08;

inline MouseEvent vmware_decode_packet(uint32_t flags, uint32_t x, uint32_t y, uint32_t z, int32_t wheel_x) {
  MouseEvent m{};
  m.buttons = static_cast<uint8_t>(((flags & kVmwareButtonLeft) ? mouse_button::kLeft : 0) | ((flags & kVmwareButtonRight) ? mouse_button::kRight : 0) |
                                   ((flags & kVmwareButtonMiddle) ? mouse_button::kMiddle : 0));
  m.wheel = -static_cast<int32_t>(static_cast<int8_t>(static_cast<uint8_t>(z)));
  m.wheel_x = wheel_x;
  if (flags & kVmwareRelativePacket) {
    m.dx = static_cast<int32_t>(x);
    m.dy = -static_cast<int32_t>(y);
  } else {
    m.absolute = true;
    m.x = x & 0xFFFF;
    m.y = y & 0xFFFF;
  }
  return m;
}

}  // namespace hardware
