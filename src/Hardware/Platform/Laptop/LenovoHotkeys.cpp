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

#include "Hardware/Platform/Laptop/LenovoHotkeys.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace hardware {

namespace {
constexpr const char* kThinkPadIds[] = {"LEN0068", "LEN0268", "IBM0068"};
constexpr const char* kIdeaPadIds[] = {"VPC2004"};
// TP_ACPI_HOTKEYSCAN_*
constexpr uint32_t kScanFnF4 = 3, kScanFnHome = 15, kScanFnEnd = 16, kScanFnPageUp = 17, kScanVolumeUp = 20, kScanVolumeDown = 21, kScanMute = 22,
                   kScanMicMute = 26;
constexpr uint32_t kHotkeyFirst = 0x1001, kHotkeyLast = 0x1020;
constexpr uint32_t kIdeaPadTimeoutUs = 200000, kIdeaPadPollUs = 200;

// hotkey_reserved_mask: the keyboard light, volume and mute always; the brightness when the ACPI video extensions handle it.
constexpr uint32_t reserved_mask(bool brightness) {
  return (1u << kScanFnPageUp) | (1u << kScanVolumeUp) | (1u << kScanVolumeDown) | (1u << kScanMute) |
         (brightness ? 0u : (1u << kScanFnHome) | (1u << kScanFnEnd));
}
}  // namespace

uint8_t thinkpad_hotkey_key(uint32_t scan, bool brightness) {
  switch (scan) {
    case kScanFnF4: return platform_key::kSleep;
    case kScanMicMute: return platform_key::kMicMute;
    case kScanFnHome: return brightness ? key::kBrightnessUp : 0;
    case kScanFnEnd: return brightness ? key::kBrightnessDown : 0;
    default: return 0;
  }
}

// --- ThinkPad

bool ThinkPadHotkeys::initialize() {
  device_ = platform_acpi::find_device(vm_, kThinkPadIds, sizeof kThinkPadIds / sizeof kThinkPadIds[0]);
  if (!device_) return false;
  uint64_t version = 0;
  bool has_mask = false;
  all_mask_ = kDefaultMask;
  if (platform_acpi::evaluate_integer(vm_, device_, "MHKV", nullptr, 0, &version)) {
    version_ = static_cast<uint32_t>(version);
    uint64_t mask = 0;
    const uint64_t all = 1;
    if ((version >> 8) == 1) has_mask = platform_acpi::evaluate_integer(vm_, device_, "MHKA", nullptr, 0, &mask);
    else if ((version >> 8) == 2) has_mask = platform_acpi::evaluate_integer(vm_, device_, "MHKA", &all, 1, &mask);
    if (has_mask) all_mask_ = static_cast<uint32_t>(mask);
  }
  const uint32_t wanted = all_mask_ & ~reserved_mask(brightness_);
  enabled_mask_ = has_mask ? 0 : wanted;
  if (has_mask && platform_acpi::child(vm_, device_, "MHKM")) {
    for (uint32_t i = 0; i < 32; ++i) {
      if (!(all_mask_ & (1u << i))) continue;
      const uint64_t args[2] = {i + 1, (wanted >> i) & 1};
      if (platform_acpi::execute(vm_, device_, "MHKM", args, 2) && args[1]) enabled_mask_ |= 1u << i;
    }
  }
  const uint64_t on = 1;
  if (!platform_acpi::execute(vm_, device_, "MHKC", &on, 1)) [[unlikely]] {
    device_ = nullptr;
    return false;
  }
  return true;
}

void ThinkPadHotkeys::shutdown() {
  if (!device_) return;
  const uint64_t off = 0;
  (void)platform_acpi::execute(vm_, device_, "MHKC", &off, 1);
}

void ThinkPadHotkeys::on_notify(acpi::Node* device, uint32_t value) {
  if (!device_ || device != device_ || value != 0x80) return;
  for (uint32_t n = 0; n < kMaxEventsPerNotify; ++n) {
    uint64_t event = 0;
    if (!platform_acpi::evaluate_integer(vm_, device_, "MHKP", nullptr, 0, &event) || event == 0) return;
    if (event < kHotkeyFirst || event > kHotkeyLast) continue;   // (wake-up, dock, lid, thermal, tablet: other drivers' news)
    const uint32_t scan = static_cast<uint32_t>(event - kHotkeyFirst);
    if (!(enabled_mask_ & (1u << scan))) continue;                // (a key left to the firmware, as tpacpi_input_send_key() drops it)
    platform_key_tap(sink_, context_, thinkpad_hotkey_key(scan, brightness_));
  }
}

// --- IdeaPad

bool IdeaPadHotkeys::initialize() {
  device_ = platform_acpi::find_device(vm_, kIdeaPadIds, 1);
  uint64_t config = 0;
  if (!device_ || !platform_acpi::evaluate_integer(vm_, device_, "_CFG", nullptr, 0, &config) || !platform_acpi::child(vm_, device_, "VPCR") ||
      !platform_acpi::child(vm_, device_, "VPCW")) {
    device_ = nullptr;
    return false;
  }
  return true;
}

bool IdeaPadHotkeys::read_ec(uint32_t command, uint64_t* data) {
  const uint64_t write[2] = {1, command};
  if (!platform_acpi::execute(vm_, device_, "VPCW", write, 2)) [[unlikely]] return false;
  const uint64_t one = 1, zero = 0;
  for (uint32_t waited = 0; waited <= kIdeaPadTimeoutUs; waited += kIdeaPadPollUs) {
    uint64_t status = 0;
    if (!platform_acpi::evaluate_integer(vm_, device_, "VPCR", &one, 1, &status)) [[unlikely]] return false;
    if (status == 0) return platform_acpi::evaluate_integer(vm_, device_, "VPCR", &zero, 1, data);
    if (delay_) delay_(kIdeaPadPollUs);
  }
  return false;
}

void IdeaPadHotkeys::on_notify(acpi::Node* device, uint32_t) {
  if (!device_ || device != device_) return;
  uint64_t low = 0, high = 0;
  if (!read_ec(kReadVpc1, &low) || !read_ec(kReadVpc2, &high)) [[unlikely]] return;
  const uint32_t bits = static_cast<uint32_t>(((high & 0xFF) << 8) | (low & 0xFF));
  if (bits & (1u << kBitMicMute)) platform_key_tap(sink_, context_, platform_key::kMicMute);
}

}  // namespace hardware
