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

#include "Hardware/Platform/Laptop/LaptopHotkeys.hpp"

namespace hardware {

LaptopHotkeys::LaptopHotkeys(acpi::AmlInterpreter& vm, PlatformKeySink sink, void* context, bool brightness, IdeaPadHotkeys::Delay delay)
    : wmi_(vm),
      dell_(wmi_, sink, context, brightness),
      hp_(wmi_, sink, context, brightness),
      thinkpad_(vm, sink, context, brightness),
      ideapad_(vm, sink, context, delay),
      asus_(wmi_, sink, context, brightness),
      intel_hid_(vm, sink, context, brightness),
      intel_vbtn_(vm, sink, context) {}

uint32_t LaptopHotkeys::initialize() {
  drivers_ = 0;
  (void)wmi_.scan();
  if (dell_.scan() != 0) drivers_ |= kDell;
  if (hp_.initialize()) drivers_ |= kHp;
  if (thinkpad_.initialize()) drivers_ |= kThinkPad;
  if (ideapad_.initialize()) drivers_ |= kIdeaPad;
  if (asus_.initialize()) drivers_ |= kAsus;
  if (intel_hid_.initialize()) drivers_ |= kIntelHid;
  if (intel_vbtn_.initialize()) drivers_ |= kIntelVirtualButtons;
  return drivers_;
}

const char* LaptopHotkeys::driver_name(Driver driver) {
  switch (driver) {
    case kDell: return "Dell WMI";
    case kHp: return "HP WMI";
    case kThinkPad: return "ThinkPad HKEY";
    case kIdeaPad: return "Lenovo IdeaPad VPC";
    case kAsus: return "ASUS WMI";
    case kIntelHid: return "Intel HID events";
    case kIntelVirtualButtons: return "Intel virtual buttons";
  }
  return "?";
}

void LaptopHotkeys::on_notify(acpi::Node* device, uint32_t value) {
  // (each driver checks that the notification is its own)
  if (drivers_ & kDell) dell_.on_notify(device, value);
  if (drivers_ & kHp) hp_.on_notify(device, value);
  if (drivers_ & kThinkPad) thinkpad_.on_notify(device, value);
  if (drivers_ & kIdeaPad) ideapad_.on_notify(device, value);
  if (drivers_ & kAsus) asus_.on_notify(device, value);
  if (drivers_ & kIntelHid) intel_hid_.on_notify(device, value);
  if (drivers_ & kIntelVirtualButtons) intel_vbtn_.on_notify(device, value);
}

void LaptopHotkeys::shutdown() {
  if (drivers_ & kIntelHid) intel_hid_.shutdown();
  if (drivers_ & kThinkPad) thinkpad_.shutdown();
  drivers_ = 0;
}

// --- LaptopKeyboard

bool LaptopKeyboard::post(uint8_t usage, bool pressed) {
  kernel::ScopedMutex guard(pending_mutex_);
  if (count_ == kCapacity) [[unlikely]] return false;
  ArrayView<Change>{pending_}[(head_ + count_) % kCapacity] = Change{usage, pressed};
  ++count_;
  return true;
}

void LaptopKeyboard::fetch() {
  kernel::ScopedMutex guard(pending_mutex_);
  while (count_ != 0) {
    const Change c = ArrayView<Change>(pending_)[head_];
    head_ = (head_ + 1) % kCapacity;
    --count_;
    // Track what is held, so that a keyboard taken away leaves nothing pressed.
    uint32_t at = held_count_;
    for (uint32_t i = 0; i < held_count_; ++i)
      if (held_[i] == c.usage) at = i;
    if (c.pressed && at == held_count_ && held_count_ < kCapacity) held_[held_count_++] = c.usage;
    if (!c.pressed && at != held_count_) held_[at] = held_[--held_count_];
    push(c.usage, c.pressed);
  }
}

void LaptopKeyboard::on_release_all() {
  for (uint32_t i = 0; i < held_count_; ++i) push(held_[i], false);
  held_count_ = 0;
}

}  // namespace hardware
