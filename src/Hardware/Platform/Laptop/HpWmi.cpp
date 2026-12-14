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

#include "Hardware/Platform/Laptop/HpWmi.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Kernel/Sync.hpp"

namespace hardware {

namespace {
constexpr WmiGuid kEventGuid = wmi_guid("95F24279-4D7B-4334-9387-ACCDC67EF61C");
constexpr WmiGuid kBiosGuid = wmi_guid("5FB7F034-2C63-45E9-BE91-3D44E2C707E4");
constexpr uint32_t kHeaderBytes = 16, kMinimumData = 128, kReturnBytes = 8, kMaxOutput = 4096;

uint32_t read32(ConstByteView v, uint64_t at) {
  const ConstByteView w = v.subview(at, 4);
  return static_cast<uint32_t>(w[0] | (w[1] << 8) | (w[2] << 16) | (uint32_t{w[3]} << 24));
}
void write32(ByteView v, uint64_t at, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) v[at + i] = static_cast<uint8_t>(value >> (8 * i));
}
// encode_outsize_for_pvsz()
int32_t method_for_output(uint64_t outsize) {
  if (outsize > 4096) return -1;
  if (outsize > 1024) return 5;
  if (outsize > 128) return 4;
  if (outsize > 4) return 3;
  if (outsize > 0) return 2;
  return 1;
}
}  // namespace

uint8_t hp_wmi_key(uint32_t code) {
  switch (code) {
    case 0x02: return key::kBrightnessUp;
    case 0x03: return key::kBrightnessDown;
    case 0x270: return platform_key::kMicMute;
    default: return 0;
  }
}

bool hp_wmi_parse_event(ConstByteView data, uint32_t* event_id, uint32_t* event_data) {
  if (data.size() == 8) {
    *event_id = read32(data, 0);
    *event_data = read32(data, 4);
    return true;
  }
  if (data.size() == 16) {   // (an ACPI 2 Concatenate of two integers: 8-byte halves)
    *event_id = read32(data, 0);
    *event_data = read32(data, 8);
    return true;
  }
  return false;
}

int32_t HpWmiHotkeys::query(uint32_t query_id, uint32_t command, ConstByteView input, ByteView output) {
  if (!bios_) [[unlikely]] return kErrorNoDevice;
  const int32_t method = method_for_output(output.size());
  if (method < 0 || input.size() > kMinimumData) [[unlikely]] return kErrorInvalid;   // (what is sent here is never over 128 bytes)
  uint8_t args[kHeaderBytes + kMinimumData] = {};
  const ByteView a(args);
  write32(a, 0, kSignature);
  write32(a, 4, command);
  write32(a, 8, query_id);
  write32(a, 12, static_cast<uint32_t>(input.size()));
  if (!input.empty()) (void)a.subview(kHeaderBytes, input.size()).copy_from(input);
  acpi::AmlInterpreter& vm = wmi_.interpreter();
  kernel::ScopedRecursiveMutex guard(vm.mutex());
  acpi::Value result;
  if (!wmi_.call_method(*bios_, 0, static_cast<uint32_t>(method), ConstByteView(args), &result)) [[unlikely]] return kErrorInvalid;
  if (result.kind != acpi::ValueKind::Buffer || !result.bytes || result.length < kReturnBytes) [[unlikely]] return kErrorInvalid;
  const ConstByteView r(result.bytes, result.length);
  const int32_t code = static_cast<int32_t>(read32(r, 4));
  if (code != 0) return code;
  if (output.empty()) return 0;
  const uint64_t available = r.size() - kReturnBytes;
  const uint64_t take = available < output.size() ? available : output.size();
  (void)output.first(take).copy_from(r.subview(kReturnBytes, take));
  output.subview(take).fill(0);
  return 0;
}

bool HpWmiHotkeys::read_int(uint32_t query_id, int32_t* value) {
  uint8_t data[4] = {};
  const int32_t r = query(query_id, kRead, zero_insize_ ? ConstByteView() : ConstByteView(data), ByteView(data));
  if (r != 0) {
    *value = r < 0 ? r : kErrorInvalid;
    return false;
  }
  *value = static_cast<int32_t>(read32(ConstByteView(data), 0));
  return true;
}

int32_t HpWmiHotkeys::bios_later(uint32_t query_id, uint32_t outsize) {
  uint8_t state[kMinimumData] = {};
  const ByteView out = ByteView(state).first(outsize);
  const int32_t r = query(query_id, kRead, zero_insize_ ? ConstByteView() : ConstByteView(out), out);
  if (r == 0) return 1;
  return r == kReturnUnknownCommandType ? 0 : kErrorNoDevice;
}

bool HpWmiHotkeys::initialize() {
  event_ = wmi_.find(kEventGuid, WmiBlock::kEvent);
  bios_ = wmi_.find(kBiosGuid, WmiBlock::kMethod);
  if (!event_) return false;
  if (bios_) {
    uint8_t probe[4] = {};
    zero_insize_ = query(kQueryHardware, kRead, ConstByteView(), ByteView(probe)) == 0;   // (hp_wmi_init: does the BIOS take a read with no input?)
    if (bios_later(kQueryFeature2, kMinimumData) == 0 && bios_later(kQueryFeature, 4) != 0) {   // (!2009_later && 2008_later, as hp-wmi.c tests it)
      uint8_t value[4] = {0x6E, 0, 0, 0};
      (void)query(kQueryBios, kWrite, ConstByteView(value), ByteView());
    }
  }
  (void)wmi_.enable_event(*event_);
  return true;
}

void HpWmiHotkeys::report(uint32_t code) {
  const uint8_t usage = hp_wmi_key(code);
  if (!brightness_ && (usage == key::kBrightnessUp || usage == key::kBrightnessDown)) return;
  platform_key_tap(sink_, context_, usage);
}

void HpWmiHotkeys::on_notify(acpi::Node* device, uint32_t value) {
  if (!event_ || !AcpiWmi::is_event(*event_, device, value)) return;
  uint32_t event_id = 0, event_data = 0;
  {
    acpi::AmlInterpreter& vm = wmi_.interpreter();
    kernel::ScopedRecursiveMutex guard(vm.mutex());
    acpi::Value data;
    if (!wmi_.event_data(*event_, &data) || data.kind != acpi::ValueKind::Buffer || !data.bytes) [[unlikely]] return;
    if (!hp_wmi_parse_event(ConstByteView(data.bytes, data.length), &event_id, &event_data)) [[unlikely]] return;
  }
  int32_t code = 0;
  switch (event_id) {
    case kEventBezelButton:
      if (read_int(kQueryHotkey, &code) && code >= 0) report(static_cast<uint32_t>(code));
      break;
    case kEventOmenKey:
      if (event_data) report(event_data);
      else if (read_int(kQueryHotkey, &code)) report(static_cast<uint32_t>(code));
      break;
    default:
      break;
  }
}

}  // namespace hardware
