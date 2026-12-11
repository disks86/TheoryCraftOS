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

#include "Hardware/Keyboard/Ps2/Ps2Keyboard.hpp"

namespace hardware {

bool Ps2Keyboard::initialize() {
  extended_ = false;
  skip_ = 0;
  if (!controller_.send_keyboard(0xF4)) return false;  // enable scanning
  set_locks(locks());   // the LEDs show the system's lock state from the start
  return true;
}

bool Ps2Keyboard::write_leds(uint8_t locks) {
  // Set LEDs (0xED), then the LED byte: bit 0 Scroll Lock, bit 1 Num Lock, bit 2 Caps Lock. The keyboard acknowledges both.
  const uint8_t leds = static_cast<uint8_t>(((locks & lock_key::kScrollLock) ? 1 : 0) | ((locks & lock_key::kNumLock) ? 2 : 0) | ((locks & lock_key::kCapsLock) ? 4 : 0));
  return controller_.send_keyboard(0xED) && controller_.send_keyboard(leds);
}

void Ps2Keyboard::fetch() {
  uint8_t byte;
  while (controller_.read_keyboard(&byte)) {
    if (skip_) { --skip_; continue; }
    if (byte == 0xE0) { extended_ = true; continue; }
    if (byte == 0xE1) { skip_ = 5; continue; }              // Pause/Break: ignore the sequence
    if (byte == 0xFA || byte == 0xFE || byte == 0x00 || byte == 0xFF) continue;

    const bool released = byte & 0x80;
    const uint8_t code = byte & 0x7F;
    const uint8_t usage = usage_from_scan_code_set1(code, extended_);
    extended_ = false;
    if (usage) push(usage, !released);
  }
}

}  // namespace hardware
