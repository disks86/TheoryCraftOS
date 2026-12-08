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
#include "Hardware/Platform/Valve/SteamDeckAcpi.hpp"

namespace hardware {

namespace {
bool same_name(const char* a, const char* b) { return a && a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3]; }

acpi::Node* method_of(acpi::AmlInterpreter& vm, acpi::Node* device, const char* name) {
  if (!device) [[unlikely]] return nullptr;
  for (acpi::Node* c = vm.first_child(device); c; c = vm.next_sibling(c))
    if (same_name(vm.name_of(c), name) && vm.is_method(c)) return c;
  return nullptr;
}

acpi::Node* walk(acpi::AmlInterpreter& vm, acpi::Node* node, uint32_t depth) {
  if (depth > 10) return nullptr;
  for (acpi::Node* c = vm.first_child(node); c; c = vm.next_sibling(c)) {
    if (vm.is_device(c) && vm.device_has_id(c, SteamDeckAcpi::kHardwareId)) return c;
    if (acpi::Node* found = walk(vm, c, depth + 1)) return found;
  }
  return nullptr;
}

// The methods whose presence says this is Valve's device (any one of them will do: firmwares differ in which they have).
constexpr const char* kKnownMethods[] = {"FANR", "FSSR", "FANS", "FANC", "BATT", "PDVL", "PDAM", "FCBL", "SFBL",
                                         "GCHR", "CHGR", "CHBV", "GLDM", "SLDM", "PDCS", "PDFW", "BOID", "SCBP"};
}  // namespace

acpi::Node* SteamDeckAcpi::find_device(acpi::AmlInterpreter& vm) { return walk(vm, vm.root(), 0); }

bool SteamDeckAcpi::has(const char* method) const { return method_of(vm_, device_, method) != nullptr; }

bool SteamDeckAcpi::initialize() {
  if (!device_) [[unlikely]] return false;
  has_battery_ = has("BATT");
  has_fan_ = has("FANR");
  has_pd_voltage_ = has("PDVL");
  for (const char* m : kKnownMethods)
    if (has(m)) return true;
  return false;
}

Optional<uint64_t> SteamDeckAcpi::read(const char* method) {
  acpi::Node* node = method_of(vm_, device_, method);
  uint64_t value = 0;
  if (!node || !vm_.evaluate_integer(node, &value)) [[unlikely]] return Optional<uint64_t>();
  return Optional<uint64_t>(value);
}

bool SteamDeckAcpi::write(const char* method, uint64_t argument) {
  acpi::Node* node = method_of(vm_, device_, method);
  if (!node) [[unlikely]] return false;
  acpi::Value arg;
  arg.kind = acpi::ValueKind::Integer;
  arg.integer = argument;
  return vm_.evaluate(node, &arg, 1, nullptr);
}

uint32_t SteamDeckAcpi::channel_count(MonitorChannel kind) const {
  switch (kind) {
    case MonitorChannel::Temperature: return has_battery_ ? 1 : 0;
    case MonitorChannel::Fan: return has_fan_ ? 1 : 0;
    case MonitorChannel::Voltage: return has_pd_voltage_ ? 1 : 0;
    case MonitorChannel::Pwm: return 0;
  }
  return 0;
}

const char* SteamDeckAcpi::label(MonitorChannel kind, uint32_t channel) const {
  if (channel >= channel_count(kind)) return nullptr;
  switch (kind) {
    case MonitorChannel::Temperature: return "Battery";
    case MonitorChannel::Fan: return "Fan";
    case MonitorChannel::Voltage: return "USB-C PD";
    case MonitorChannel::Pwm: break;
  }
  return nullptr;
}

SensorRole SteamDeckAcpi::role(MonitorChannel kind, uint32_t channel) const {
  return kind == MonitorChannel::Temperature && channel < channel_count(kind) ? SensorRole::System : SensorRole::Other;
}

Optional<int32_t> SteamDeckAcpi::temperature_millicelsius(uint32_t channel) {
  if (channel >= channel_count(MonitorChannel::Temperature)) [[unlikely]] return Optional<int32_t>();
  const Optional<uint64_t> celsius = read("BATT");
  // (an 8-bit reading of the EC, never above 255; anything else is a broken method, not a temperature)
  if (!celsius || *celsius > 255) [[unlikely]] return Optional<int32_t>();
  return Optional<int32_t>(static_cast<int32_t>(*celsius) * 1000);
}

Optional<uint32_t> SteamDeckAcpi::fan_rpm(uint32_t channel) {
  if (channel >= channel_count(MonitorChannel::Fan)) [[unlikely]] return Optional<uint32_t>();
  const Optional<uint64_t> rpm = read("FANR");
  if (!rpm || *rpm > 0xFFFF) [[unlikely]] return Optional<uint32_t>();
  return Optional<uint32_t>(static_cast<uint32_t>(*rpm));
}

Optional<int32_t> SteamDeckAcpi::voltage_millivolts(uint32_t channel) {
  if (channel >= channel_count(MonitorChannel::Voltage)) [[unlikely]] return Optional<int32_t>();
  const Optional<uint64_t> mv = read("PDVL");
  if (!mv || *mv > 0xFFFF) [[unlikely]] return Optional<int32_t>();
  return Optional<int32_t>(static_cast<int32_t>(*mv));
}

Optional<uint32_t> SteamDeckAcpi::fan_target_rpm() {
  const Optional<uint64_t> rpm = read("FSSR");
  if (!rpm || *rpm > 0xFFFF) [[unlikely]] return Optional<uint32_t>();
  return Optional<uint32_t>(static_cast<uint32_t>(*rpm));
}

bool SteamDeckAcpi::set_fan_target_rpm(uint32_t rpm) {
  if (rpm > kMaxFanRpm) [[unlikely]] return false;
  return write("FANS", rpm);
}

Optional<bool> SteamDeckAcpi::fan_fault() {
  const Optional<uint64_t> ok = read("FANC");
  if (!ok) [[unlikely]] return Optional<bool>();
  return Optional<bool>(*ok != 1);
}

Optional<uint32_t> SteamDeckAcpi::usb_c_current_milliamps() {
  const Optional<uint64_t> ma = read("PDAM");
  if (!ma || *ma > 0xFFFF) [[unlikely]] return Optional<uint32_t>();
  return Optional<uint32_t>(static_cast<uint32_t>(*ma));
}

Optional<SteamDeckUsbC> SteamDeckAcpi::usb_c_status() {
  const Optional<uint64_t> status = read("PDCS");
  if (!status) [[unlikely]] return Optional<SteamDeckUsbC>();
  SteamDeckUsbC s;
  s.attached = (*status & 0x01) != 0;
  s.host = s.attached && (*status & 0x08) != 0;
  return Optional<SteamDeckUsbC>(s);
}

namespace {
Optional<uint32_t> percent(const Optional<uint64_t>& value) {
  if (!value || *value > 100) [[unlikely]] return Optional<uint32_t>();
  return Optional<uint32_t>(static_cast<uint32_t>(*value));
}
}  // namespace

Optional<uint32_t> SteamDeckAcpi::charge_limit_percent() { return percent(read("FCBL")); }

bool SteamDeckAcpi::set_charge_limit_percent(uint32_t value) {
  if (value > 100) [[unlikely]] return false;
  return write("SFBL", value);
}

Optional<uint32_t> SteamDeckAcpi::charge_rate_percent() { return percent(read("GCHR")); }

bool SteamDeckAcpi::set_charge_rate_percent(uint32_t value) {
  if (value > 100) [[unlikely]] return false;
  return write("CHGR", value);
}

bool SteamDeckAcpi::set_led_brightness_percent(uint32_t value) {
  if (value > 100) [[unlikely]] return false;
  return write("CHBV", value);
}

Optional<uint32_t> SteamDeckAcpi::led_multiplier() {
  const Optional<uint64_t> m = read("GLDM");
  if (!m || *m > 0xFF) [[unlikely]] return Optional<uint32_t>();
  return Optional<uint32_t>(static_cast<uint32_t>(*m));
}

bool SteamDeckAcpi::set_led_multiplier(uint32_t multiplier) {
  if (multiplier > 0xFF) [[unlikely]] return false;
  return write("SLDM", multiplier);
}

Optional<uint64_t> SteamDeckAcpi::pd_firmware_version() { return read("PDFW"); }
Optional<uint64_t> SteamDeckAcpi::board_id() { return read("BOID"); }
bool SteamDeckAcpi::set_controller_power(bool on) { return write("SCBP", on ? 1 : 0); }

void SteamDeckAcpi::on_notify(acpi::Node* device, uint32_t value) {
  if (device != device_ || value != kNotifyStatus) return;
  __atomic_add_fetch(&usb_c_changes_, 1, __ATOMIC_ACQ_REL);
}

}  // namespace hardware
