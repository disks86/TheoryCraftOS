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

#include "Hardware/Platform/Laptop/LaptopChargeLimit.hpp"
#include "Hardware/Platform/Laptop/AsusWmi.hpp"
#include "Hardware/Platform/Laptop/PlatformHotkeys.hpp"
#include "Kernel/Sync.hpp"

namespace hardware {

namespace {
constexpr const char* kThinkPadIds[] = {"LEN0068", "LEN0268", "IBM0068"};
constexpr const char* kIdeaPadIds[] = {"VPC2004"};
constexpr const char* kGetStart = "BCTG";
constexpr const char* kSetStart = "BCCS";
constexpr const char* kGetStop = "BCSG";
constexpr const char* kSetStop = "BCSS";
constexpr uint32_t kValidateDelayMs = 500;
}  // namespace

// --- ThinkPad

bool ThinkPadChargeLimit::call(const char* method, uint32_t argument, uint32_t* result) {
  const uint64_t arg = argument;
  uint64_t value = 0;
  if (!platform_acpi::evaluate_integer(vm_, device_, method, &arg, 1, &value)) [[unlikely]] return false;
  if (value & kMethodError) [[unlikely]] return false;   // ("evaluated but flagged as error")
  *result = static_cast<uint32_t>(value);
  return true;
}

Optional<uint8_t> ThinkPadChargeLimit::stop_threshold(uint32_t battery) {
  uint32_t r = 0;
  if (!device_ || !call(kGetStop, battery, &r)) [[unlikely]] return {};
  const uint8_t v = static_cast<uint8_t>(r & 0xFF);
  return v == 0 ? uint8_t{100} : v;   // (0 is the default: charging stops at 100 %)
}

Optional<uint8_t> ThinkPadChargeLimit::start_threshold(uint32_t battery) {
  uint32_t r = 0;
  if (!device_ || !start_support_ || !call(kGetStart, battery, &r)) [[unlikely]] return {};
  return static_cast<uint8_t>(r & 0xFF);
}

bool ThinkPadChargeLimit::probe(uint32_t battery, bool* individual) {
  uint32_t r = 0;
  if (platform_acpi::child(vm_, device_, kGetStart)) {
    if (!call(kGetStart, battery, &r)) [[unlikely]] return false;
    if (r & kIndividual) *individual = true;
    if (!(r & kSupported)) return false;
  }
  if (!call(kGetStop, battery, &r) || !(r & kSupported)) return false;
  return true;
}

bool ThinkPadChargeLimit::initialize() {
  device_ = platform_acpi::find_device(vm_, kThinkPadIds, sizeof kThinkPadIds / sizeof kThinkPadIds[0]);
  if (!device_ || !platform_acpi::child(vm_, device_, kGetStop) || !platform_acpi::child(vm_, device_, kSetStop)) {
    device_ = nullptr;
    return false;
  }
  bool individual = false;
  if (!probe(kPrimary, &individual)) {
    device_ = nullptr;
    return false;
  }
  start_support_ = platform_acpi::child(vm_, device_, kGetStart) && platform_acpi::child(vm_, device_, kSetStart);
  bool ignored = false;
  secondary_ = individual && probe(kSecondary, &ignored);   // (a second battery is only addressed apart when the firmware says so)
  return true;
}

bool ThinkPadChargeLimit::set_validate(const char* set, uint32_t battery, uint8_t value, bool stop) {
  const uint8_t written = stop && value == 100 ? 0 : value;
  uint32_t ignored = 0;
  if (!call(set, (battery << 8) | written, &ignored)) [[unlikely]] return false;
  for (uint32_t attempt = 0; attempt < 2; ++attempt) {
    const Optional<uint8_t> now = stop ? stop_threshold(battery) : start_threshold(battery);
    if (!now) [[unlikely]] return false;
    if (*now == value) return true;
    if (attempt == 0 && delay_) delay_(kValidateDelayMs);   // (some firmware takes a moment)
  }
  return false;
}

Optional<ChargeLimitState> ThinkPadChargeLimit::state() {
  const Optional<uint8_t> stop = stop_threshold(kPrimary);
  if (!stop) return {};
  ChargeLimitState s;
  s.limited = *stop < 100;
  s.stop_percent = *stop;
  return s;
}

bool ThinkPadChargeLimit::set_limit(uint8_t max_percent) {
  if (!device_ || max_percent < kMinPercent || max_percent > 100) [[unlikely]] return false;
  for (uint32_t battery = kPrimary; battery <= (secondary_ ? kSecondary : kPrimary); ++battery) {
    // The start threshold must stay below the stop one (Linux refuses a stop under the start): one that would not is set back to 0, the
    // firmware's default.
    if (start_support_) {
      const Optional<uint8_t> start = start_threshold(battery);
      if (!start) [[unlikely]] return false;
      if (*start >= max_percent && !set_validate(kSetStart, battery, 0, false)) [[unlikely]] return false;
    }
    if (!set_validate(kSetStop, battery, max_percent, true)) [[unlikely]] return false;
  }
  return true;
}

// --- IdeaPad

bool IdeaPadChargeLimit::initialize() {
  device_ = platform_acpi::find_device(vm_, kIdeaPadIds, 1);
  uint64_t mode = 0;
  if (!device_ || !platform_acpi::child(vm_, device_, "SBMC") || !platform_acpi::evaluate_integer(vm_, device_, "GBMD", nullptr, 0, &mode)) {
    device_ = nullptr;
    return false;
  }
  rapid_ = (mode >> kRapidSupported) & 1;
  return true;
}

Optional<ChargeLimitState> IdeaPadChargeLimit::state() {
  uint64_t mode = 0;
  if (!device_ || !platform_acpi::evaluate_integer(vm_, device_, "GBMD", nullptr, 0, &mode)) [[unlikely]] return {};
  ChargeLimitState s;
  s.limited = (mode >> kConservationState) & 1;
  return s;
}

bool IdeaPadChargeLimit::set_limit(uint8_t max_percent) {
  if (!device_ || max_percent < kMinPercent || max_percent > 100) [[unlikely]] return false;
  kernel::ScopedRecursiveMutex guard(vm_.mutex());   // (the two calls go together, as Linux's gbmd_sbmc_mutex keeps them)
  const bool on = max_percent < 100;
  if (on && rapid_ && !platform_acpi::execute(vm_, device_, "SBMC", &kRapidOff, 1)) [[unlikely]] return false;
  // Turning conservation off leaves rapid charge as it is (conservation_mode_store()).
  return platform_acpi::execute(vm_, device_, "SBMC", on ? &kConservationOn : &kConservationOff, 1);
}

// --- ASUS

bool AsusChargeLimit::initialize() {
  management_ = asus_wmi_management(wmi_);
  if (!management_) return false;
  // DCTS where the WMI device's _UID is "ASUSWMI", else DSTS (asus_wmi_platform_init()).
  dsts_ = kMethodDsts;
  {
    acpi::AmlInterpreter& vm = wmi_.interpreter();
    kernel::ScopedRecursiveMutex guard(vm.mutex());
    acpi::Value uid;
    static constexpr char kAsusWmi[] = "ASUSWMI";
    if (acpi::Node* node = platform_acpi::child(vm, management_->device, "_UID"); node && vm.evaluate(node, nullptr, 0, &uid) &&
        uid.kind == acpi::ValueKind::String && uid.bytes && uid.length == sizeof kAsusWmi - 1) {
      bool same = true;
      const ConstByteView text(uid.bytes, uid.length);
      for (uint32_t i = 0; i < text.size(); ++i) same &= text[i] == static_cast<uint8_t>(kAsusWmi[i]);
      if (same) dsts_ = kMethodDcts;
    }
  }
  // asus_wmi_dev_is_present(): the status call works, is not ~0, and has the presence bit.
  uint32_t status = 0;
  if (!asus_wmi_evaluate(wmi_, management_, dsts_, kDeviceRsoc, 0, 0, &status) || status == 0xFFFFFFFF || !(status & kPresence)) {
    management_ = nullptr;
    return false;
  }
  return true;
}

Optional<ChargeLimitState> AsusChargeLimit::state() {
  if (!management_ || !last_) return {};
  ChargeLimitState s;
  s.limited = *last_ < 100;
  s.stop_percent = *last_;
  return s;
}

bool AsusChargeLimit::set_limit(uint8_t max_percent) {
  if (!management_ || max_percent < kMinPercent || max_percent > 100) [[unlikely]] return false;
  uint32_t result = 0;
  if (!asus_wmi_evaluate(wmi_, management_, kMethodDevs, kDeviceRsoc, max_percent, 0, &result) || result != 1) [[unlikely]] return false;
  last_ = max_percent;
  return true;
}

// --- Whichever the machine has

ILaptopChargeLimit* LaptopChargeLimit::initialize() {
  control_ = nullptr;
  if (thinkpad_.initialize()) return control_ = &thinkpad_;
  if (ideapad_.initialize()) return control_ = &ideapad_;
  (void)wmi_.scan();
  if (asus_.initialize()) return control_ = &asus_;
  return nullptr;
}

}  // namespace hardware
