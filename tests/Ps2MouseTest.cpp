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

// What the packets of PS/2 mice say (Hardware/Mouse/Ps2/Ps2Packet.hpp), compared with how Linux (drivers/input/mouse/psmouse-base.c) reads them.
#include <stdio.h>
#include <stdlib.h>
#include "Hardware/Mouse/Ps2/Ps2Packet.hpp"
#include "Hardware/Mouse/VMware/VmwarePacket.hpp"

using namespace hardware;

void bounds_violation(const char*, uint64_t, uint64_t) { abort(); }

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static MouseEvent decode(Ps2MouseKind kind, uint8_t a, uint8_t b, uint8_t c, uint8_t d = 0) {
  const uint8_t bytes[4] = {a, b, c, d};
  MouseEvent e{};
  CHECK(ps2_decode_packet(kind, ConstByteView(bytes, ps2_packet_length(kind)), &e));
  return e;
}

// The value of the low `bits` bits as a signed number.
static int32_t extend(uint32_t value, uint32_t bits) {
  const int32_t range = 1 << bits, v = static_cast<int32_t>(value) % range;
  return v >= range / 2 ? v - range : v;
}

int main() {
  CHECK(ps2_packet_length(Ps2MouseKind::Plain) == 3 && ps2_packet_length(Ps2MouseKind::Wheel) == 4 && ps2_packet_length(Ps2MouseKind::Explorer) == 4);
  CHECK(ps2_starts_packet(0x08) && ps2_starts_packet(0xFF) && !ps2_starts_packet(0x00) && !ps2_starts_packet(0xF7));
  MouseEvent e = decode(Ps2MouseKind::Plain, 0x09, 5, 3);
  CHECK(e.buttons == mouse_button::kLeft && e.dx == 5 && e.dy == -3 && e.wheel == 0 && e.wheel_x == 0 && !e.absolute);
  e = decode(Ps2MouseKind::Plain, 0x3E, 0xFB, 0xFD);
  CHECK(e.buttons == (mouse_button::kRight | mouse_button::kMiddle) && e.dx == -5 && e.dy == 3);
  CHECK(decode(Ps2MouseKind::Wheel, 0x08, 0, 0, 0x01).wheel == -1 && decode(Ps2MouseKind::Wheel, 0x08, 0, 0, 0xFF).wheel == 1 && decode(Ps2MouseKind::Wheel, 0x08, 0, 0, 0x80).wheel == 128);
  for (uint32_t last = 0; last < 256; ++last) {   // (every last byte of an IntelliMouse Explorer)
    e = decode(Ps2MouseKind::Explorer, 0x08, 1, 1, static_cast<uint8_t>(last));
    const uint32_t what = last & 0xC0;
    CHECK(e.wheel == (what == 0x40 ? 0 : -extend(last, what == 0x80 ? 6 : 4)) && e.wheel_x == (what == 0x40 ? -extend(last, 6) : 0) && e.dx == 1 && e.dy == -1);
  }
  const Ps2MouseKind kinds[] = {Ps2MouseKind::Plain, Ps2MouseKind::Wheel, Ps2MouseKind::Explorer};
  for (const Ps2MouseKind kind : kinds)   // (cut off)
    for (uint32_t length = 0; length < ps2_packet_length(kind); ++length) {
      const uint8_t bytes[4] = {0x08, 1, 2, 3};
      e.dx = 77;
      CHECK(!ps2_decode_packet(kind, ConstByteView(bytes, length), &e) && e.dx == 77);
    }
  // VMware's absolute pointer (read as Linux's drivers/input/mouse/vmmouse.c reads it): buttons in the first word, the relative flag next to them, y
  // counted upwards when relative, the wheel one signed byte toward the user; the sideways wheel is what the PS/2 mouse reported
  {
    MouseEvent e = vmware_decode_packet(0x20 | 0x08, 0x8000, 0x4000, 0xFFFFFFFFu, 0);
    CHECK(e.absolute && e.x == 0x8000 && e.y == 0x4000 && e.buttons == (mouse_button::kLeft | mouse_button::kMiddle) && e.wheel == 1 && e.wheel_x == 0);
    e = vmware_decode_packet(0x00010000u | 0x10, static_cast<uint32_t>(-5), 3, 2, -1);
    CHECK(!e.absolute && e.dx == -5 && e.dy == -3 && e.buttons == mouse_button::kRight && e.wheel == -2 && e.wheel_x == -1);
    e = vmware_decode_packet(0, 0x12345, 0x1FFFF, 0x1FE, 2);   // (positions are 16 bits; only the low byte of the wheel counts)
    CHECK(e.absolute && e.x == 0x2345 && e.y == 0xFFFF && e.wheel == 2 && e.wheel_x == 2 && e.buttons == 0);
  }
  if (g_failed) return 1;
  printf("PS/2 mouse tests passed\n");
  return 0;
}
