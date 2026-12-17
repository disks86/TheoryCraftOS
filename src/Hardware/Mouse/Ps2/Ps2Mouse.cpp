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

#include "Hardware/Mouse/Ps2/Ps2Mouse.hpp"

namespace hardware {

bool Ps2Mouse::knock(uint8_t first, uint8_t second, uint8_t third) {
  const uint8_t rates[3] = {first, second, third};
  for (const uint8_t rate : rates)
    if (!controller_.send_mouse(0xF3) || !controller_.send_mouse(rate)) [[unlikely]] return false;
  return true;
}

bool Ps2Mouse::identify(uint8_t* id) {
  if (!controller_.send_mouse(0xF2)) [[unlikely]] return false;
  *id = 0;
  for (uint32_t i = 0; i < 200000; ++i)
    if (controller_.read_mouse(id)) break;
  return true;
}

bool Ps2Mouse::initialize() {
  filled_ = 0;
  kind_ = Ps2MouseKind::Plain;
  if (!controller_.send_mouse(0xF6)) return false;  // set defaults

  // The sample rates 200, 100, 80 switch on the wheel: the mouse then says it is a 3 instead of a 0. After that, 200, 200, 80 make it a 4 (IntelliMouse
  // Explorer) if it has more buttons, and that one tells of a wheel that tilts after 200, 80, 40. A mouse that knows none of it only has its rate set.
  uint8_t id = 0;
  if (!knock(200, 100, 80) || !identify(&id)) return false;
  if (id == 3) {
    kind_ = Ps2MouseKind::Wheel;
    if (!knock(200, 200, 80) || !identify(&id)) return false;
  }
  if (id == 4) {
    kind_ = Ps2MouseKind::Explorer;
    if (!knock(200, 80, 40)) return false;
  }
  if (!controller_.send_mouse(0xF3) || !controller_.send_mouse(100)) return false;  // (the rate it starts with: the last of the above is slow)

  return controller_.send_mouse(0xF4);  // enable streaming
}

void Ps2Mouse::fetch() {
  uint8_t byte;
  while (controller_.read_mouse(&byte)) {
    if (filled_ == 0 && !ps2_starts_packet(byte)) continue;   // (out of step: the next packet)
    packet_[filled_++] = byte;
    const uint32_t length = ps2_packet_length(kind_);
    if (filled_ < length) continue;
    filled_ = 0;
    MouseEvent e;
    if (ps2_decode_packet(kind_, ConstByteView(packet_, length), &e)) push(e);
  }
}

}  // namespace hardware
