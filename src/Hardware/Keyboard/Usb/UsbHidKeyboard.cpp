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

#include "Hardware/Keyboard/Usb/UsbHidKeyboard.hpp"

namespace hardware {

namespace {
constexpr uint8_t kRequestSetReport = 0x09;
constexpr uint8_t kReportTypeOutput = 0x02;
constexpr uint8_t kRequestSetIdle = 0x0A;
constexpr uint8_t kRequestSetProtocol = 0x0B;
constexpr uint8_t kClassInterfaceOut = 0x21;  // host-to-device, class, interface

bool contains(ConstByteView keys, uint8_t usage) {  // among the six key slots of a boot report
  for (uint64_t i = 2; i < 8; ++i)
    if (keys[i] == usage) return true;
  return false;
}
}  // namespace

bool UsbHidKeyboard::initialize() {
  if (!host_.set_configuration(port_, interface_.configuration_value)) return false;
  // Boot protocol (a fixed report layout) and "report only on change".
  if (!host_.control_out(port_, kClassInterfaceOut, kRequestSetProtocol, 0, interface_.number)) return false;
  host_.control_out(port_, kClassInterfaceOut, kRequestSetIdle, 0, interface_.number);  // optional
  if (!host_.start_interrupt_in(port_, interface_.endpoint_address, interface_.max_packet, interface_.interval)) return false;
  set_locks(locks());   // the LEDs show the system's lock state from the start
  return true;
}

bool UsbHidKeyboard::write_leds(uint8_t locks) {
  // The boot keyboard's output report (HID 1.11, appendix B.1): one byte, bit 0 Num Lock, bit 1 Caps Lock, bit 2 Scroll Lock - the order of
  // lock_key's bits. SET_REPORT (output, report ID 0) on the control pipe, which every boot keyboard takes.
  const uint8_t report[1] = {static_cast<uint8_t>(locks & lock_key::kAll)};
  return host_.control_out_data(port_, kClassInterfaceOut, kRequestSetReport, static_cast<uint16_t>(kReportTypeOutput << 8), interface_.number, ConstByteView(report));
}

void UsbHidKeyboard::on_release_all() {
  for (int bit = 0; bit < 8; ++bit)
    if (previous_[0] & (1u << bit)) push(key::kLeftControl + bit, false);
  for (int i = 2; i < 8; ++i)
    if (previous_[i] > 3) push(previous_[i], false);
  ByteView(previous_).fill(0);
}

void UsbHidKeyboard::fetch() {
  uint8_t report[8];
  uint16_t length = 0;
  while (host_.poll_interrupt_in(port_, interface_.endpoint_address, ByteView(report), &length)) {
    if (length < 8) continue;
    const ConstByteView current(report);
    const ConstByteView before(previous_);

    for (int bit = 0; bit < 8; ++bit) {  // modifier byte: one bit per modifier key
      const bool now = current[0] & (1u << bit), was = before[0] & (1u << bit);
      if (now != was) push(key::kLeftControl + bit, now);
    }
    for (int i = 2; i < 8; ++i) {
      if (current[i] > 3 && !contains(before, current[i])) push(current[i], true);   // 1-3 = rollover errors
      if (before[i] > 3 && !contains(current, before[i])) push(before[i], false);
    }
    ByteView(previous_).copy_from(current);
  }
}

}  // namespace hardware
