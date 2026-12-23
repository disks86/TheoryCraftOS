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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Gpio.hpp"

namespace hardware::nv_nv30 {

using nv_vbios::NvVbiosGpioEntry;
using nv_vbios::NvVbiosGpioStatus;
using nv_vbios::NvVbiosI2cStatus;
using nv_vbios::NvVbiosTableStatus;

namespace {

Nv30Status from_gpio(NvVbiosGpioStatus s) {
  switch (s) {
    case NvVbiosGpioStatus::Ok: return Nv30Status::Ok;
    case NvVbiosGpioStatus::BadLine: return Nv30Status::BadArgument;
    case NvVbiosGpioStatus::Truncated: return Nv30Status::NoDevice;
    case NvVbiosGpioStatus::Unsupported:
    case NvVbiosGpioStatus::Absent: return Nv30Status::Unsupported;
  }
  return Nv30Status::Unsupported;
}

}  // namespace

Nv30Status Nv30Gpio::find(uint8_t function, NvVbiosGpioEntry* out) const {
  if (tables_.rom == nullptr || tables_.table.address == 0 || function == nv_vbios::kGpioUnused) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  const NvVbiosTableStatus s = nv_vbios::find_gpio(*tables_.rom, tables_.dcb, tables_.table, tables_.ids, function, 0xff, out);
  if (s == NvVbiosTableStatus::Ok) return Nv30Status::Ok;
  if (s == NvVbiosTableStatus::Truncated) [[unlikely]] {
    return Nv30Status::NoDevice;
  }
  return Nv30Status::Unsupported;
}

Nv30Status Nv30Gpio::set(const NvVbiosGpioEntry& entry, bool state) {
  if (entry.unused() || entry.line >= kNv30GpioLines) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  return from_gpio(gpio_.set(entry, state));
}

Nv30Status Nv30Gpio::set(uint8_t function, bool state) {
  NvVbiosGpioEntry entry;
  const Nv30Status s = find(function, &entry);
  if (s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  return set(entry, state);
}

Nv30Status Nv30Gpio::get(const NvVbiosGpioEntry& entry, bool* state) {
  if (entry.unused() || entry.line >= kNv30GpioLines) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  return from_gpio(gpio_.get(entry, state));
}

Nv30Status Nv30Gpio::get(uint8_t function, bool* state) {
  NvVbiosGpioEntry entry;
  const Nv30Status s = find(function, &entry);
  if (s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  return get(entry, state);
}

Nv30Status Nv30Gpio::prepare_input(const NvVbiosGpioEntry& entry) {
  if (entry.unused() || entry.line >= kNv30GpioLines) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  // Direction 1 = input (tri-stated); the output value bit is left at 0.
  return from_gpio(gpio_.drive(entry.line, true, false));
}

Nv30Status Nv30Gpio::sense(const NvVbiosGpioEntry& entry, bool* level) {
  if (entry.unused() || entry.line >= kNv30GpioLines) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  return from_gpio(gpio_.sense(entry.line, level));
}

// ---- I2C ----

Nv30Status Nv30I2cBus::attach(const nv_vbios::NvVbiosCcbEntry& entry) {
  attached_ = false;
  if (entry.type != nv_vbios::NvVbiosCcbType::Nv04BitBang && entry.type != nv_vbios::NvVbiosCcbType::Nv4eBitBang) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  if (bus_.attach(entry) != NvVbiosI2cStatus::Ok) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  attached_ = true;
  return Nv30Status::Ok;
}

NvVbiosI2cStatus Nv30I2cBus::read_byte(uint8_t address7, uint8_t reg, uint8_t* value) {
  if (!attached_) [[unlikely]] {
    return NvVbiosI2cStatus::Unsupported;
  }
  uint8_t command[1] = {reg};
  uint8_t answer[1] = {0};
  const NvVbiosI2cStatus s = bus_.write_read(address7, ConstByteView(command, 1), ByteView(answer, 1));
  if (s == NvVbiosI2cStatus::Ok) *value = answer[0];
  return s;
}

NvVbiosI2cStatus Nv30I2cBus::write_byte(uint8_t address7, uint8_t reg, uint8_t value) {
  if (!attached_) [[unlikely]] {
    return NvVbiosI2cStatus::Unsupported;
  }
  uint8_t command[2] = {reg, value};
  return bus_.write(address7, ConstByteView(command, 2));
}

NvVbiosI2cStatus Nv30I2cBus::probe(uint8_t address7) {
  if (!attached_) [[unlikely]] {
    return NvVbiosI2cStatus::Unsupported;
  }
  return bus_.write(address7, ConstByteView());
}

NvVbiosI2cStatus Nv30I2cBus::write(uint8_t address7, ConstByteView data) {
  if (!attached_) [[unlikely]] {
    return NvVbiosI2cStatus::Unsupported;
  }
  return bus_.write(address7, data);
}

NvVbiosI2cStatus Nv30I2cBus::write_read(uint8_t address7, ConstByteView data, ByteView out) {
  if (!attached_) [[unlikely]] {
    return NvVbiosI2cStatus::Unsupported;
  }
  return bus_.write_read(address7, data, out);
}

}  // namespace hardware::nv_nv30
