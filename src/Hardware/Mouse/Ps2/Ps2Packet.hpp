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

// What the bytes of a PS/2 mouse say. Apart from the driver, so that a host test can go through them.
#pragma once
#include <stdint.h>
#include "Hardware/Mouse/IMouse.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {

// What a mouse says it is after the sample rates that switch its extensions on.
enum class Ps2MouseKind : uint8_t {
  Plain = 0,       // three bytes: buttons and movement
  Wheel = 3,       // IntelliMouse: a fourth byte with the wheel
  Explorer = 4,    // IntelliMouse Explorer: ... with two more buttons, and (IntelliMouse 4.0) a wheel that tilts
};

constexpr uint32_t ps2_packet_length(Ps2MouseKind kind) { return kind == Ps2MouseKind::Plain ? 3 : 4; }

// Bit 3 of the first byte of a packet is always set: a byte without it is from the middle of one.
constexpr bool ps2_starts_packet(uint8_t byte) { return (byte & 0x08) != 0; }

// The event a packet stands for. False if it is too short for this kind of mouse.
[[nodiscard]] constexpr bool ps2_decode_packet(Ps2MouseKind kind, ConstByteView packet, MouseEvent* out) {
  if (packet.size() < ps2_packet_length(kind)) [[unlikely]] return false;
  const uint8_t flags = packet[0];
  MouseEvent e{};
  e.buttons = flags & 0x07;
  e.dx = static_cast<int32_t>(packet[1]) - ((flags << 4) & 0x100);      // 9-bit two's complement
  e.dy = -(static_cast<int32_t>(packet[2]) - ((flags << 3) & 0x100));   // PS/2 +y is up
  if (kind == Ps2MouseKind::Wheel) {
    e.wheel = -static_cast<int32_t>(static_cast<int8_t>(packet[3]));    // PS/2 +z is toward the user
  } else if (kind == Ps2MouseKind::Explorer) {
    // The two top bits say what the rest is: 01 six bits of the sideways wheel, 10 six bits of the wheel, else four bits of the wheel and the two more buttons (which
    // MouseEvent has no place for).
    const uint32_t what = packet[3] >> 6, bits = what == 1 || what == 2 ? 6 : 4;
    const int32_t sign = 1 << (bits - 1);
    const int32_t notches = -(((static_cast<int32_t>(packet[3]) & (2 * sign - 1)) ^ sign) - sign);
    e.wheel = what == 1 ? 0 : notches;
    e.wheel_x = what == 1 ? notches : 0;
  }
  *out = e;
  return true;
}

}  // namespace hardware
