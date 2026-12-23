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

// A model of the I2C display devices of an NV30/NV40 board, written from docs/Hardware/Nvidia/NV30NV40.I2cDevices.md (sections 1, 2 and 4),
// not from the driver: a bus with devices at 7-bit addresses, each a 64-entry register file, and the behaviours the companion gives.
//
// Assumptions of this model:
//   - An address with no device NACKs every transfer, the address-only probe included. A device NACKs nothing.
//   - SiI 164: registers 0x00-0x03 hold the vendor (0x0001) and device (0x0006) IDs and are read-only; every other register stores the
//     byte written.
//   - CH7006: register 0x25 (version ID) is read-only; register 0x01 reads back with bits 3:2 and 1:0 swapped; register 0x10 bit 0 is the
//     write-only SENSE bit, and its 1-to-0 transition latches bits 3:1 (Y, C, CVBS: 1 = not loaded) from `unloaded`, which is what reads
//     of 0x10 then return; a sense result is only valid while the power register is in its normal level (0x0e bits 2:0 = 3, bit 3 set),
//     else the latched bits are all 1 (nothing seen).
//   - `fail_after` makes every transfer after the first n fail with `failure` (a NACK or a hung clock).
#pragma once
#include <stdint.h>
#include <array>
#include <map>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Therm.hpp"

namespace nv30test {

enum class I2cDeviceKind : uint8_t { Plain, Sil164, Ch7006 };

struct I2cTransfer {
  char kind;   // 'r' read, 'w' write, 'p' probe
  uint8_t address, reg, value;
};

class FakeI2cBus final : public hardware::nv_nv30::INv30I2cBus {
 public:
  using Status = hardware::nv_vbios::NvVbiosI2cStatus;

  struct Device {
    I2cDeviceKind kind = I2cDeviceKind::Plain;
    std::array<uint8_t, 64> regs{};
    uint8_t unloaded = 0x0e;   // CH7006: Y, C, CVBS not loaded
    uint8_t latched = 0x0e;
  };

  std::map<uint8_t, Device> devices;
  std::vector<I2cTransfer> log;
  int64_t fail_after = -1;
  Status failure = Status::Nack;
  uint32_t half_period = 0;

  Device& add_sil164(uint8_t address) {
    Device& d = devices[address];
    d.kind = I2cDeviceKind::Sil164;
    d.regs.fill(0);
    d.regs[0x00] = 0x01;
    d.regs[0x02] = 0x06;
    d.regs[0x06] = 0x19;
    d.regs[0x07] = 0x64;
    d.regs[0x0a] = 0x90;
    d.regs[0x0d] = 0x80;
    return d;
  }
  Device& add_ch7006(uint8_t version = 0x2a) {
    Device& d = devices[0x75];
    d.kind = I2cDeviceKind::Ch7006;
    d.regs.fill(0);
    // Reset values (companion section 2).
    const std::pair<uint8_t, uint8_t> resets[] = {{0x00, 0x6a}, {0x01, 0x32}, {0x06, 0x10}, {0x09, 0x7f}, {0x0e, 0x0b}, {0x11, 0x03},
                                                  {0x14, 0x41}, {0x15, 0x80}, {0x20, 0x0a}, {0x21, 0x01}};
    for (const auto& [r, v] : resets) d.regs[r] = v;
    d.regs[0x25] = version;
    return d;
  }

  Status read_byte(uint8_t address7, uint8_t reg, uint8_t* value) override {
    log.push_back({'r', address7, reg, 0});
    if (failing()) return failure;
    auto found = devices.find(address7);
    if (found == devices.end()) return Status::Nack;
    Device& d = found->second;
    uint8_t v = d.regs[reg & 63u];
    if (d.kind == I2cDeviceKind::Ch7006 && reg == 0x01) v = static_cast<uint8_t>((v & 0xf0u) | (v & 3u) << 2 | ((v >> 2) & 3u));
    if (d.kind == I2cDeviceKind::Ch7006 && reg == 0x10) v = static_cast<uint8_t>(d.latched & 0x0eu);
    *value = v;
    log.back().value = v;
    return Status::Ok;
  }
  Status write_byte(uint8_t address7, uint8_t reg, uint8_t value) override {
    log.push_back({'w', address7, reg, value});
    if (failing()) return failure;
    auto found = devices.find(address7);
    if (found == devices.end()) return Status::Nack;
    Device& d = found->second;
    if (d.kind == I2cDeviceKind::Sil164 && reg <= 0x03) return Status::Ok;   // read-only IDs
    if (d.kind == I2cDeviceKind::Ch7006 && reg == 0x25) return Status::Ok;
    if (d.kind == I2cDeviceKind::Ch7006 && reg == 0x10) {
      const bool was_sensing = (d.regs[0x10] & 1u) != 0;
      if (was_sensing && (value & 1u) == 0) {
        const bool normal = (d.regs[0x0e] & 0x0fu) == 0x0bu;
        d.latched = normal ? d.unloaded : 0x0e;
      }
    }
    d.regs[reg & 63u] = value;
    return Status::Ok;
  }
  Status probe(uint8_t address7) override {
    log.push_back({'p', address7, 0, 0});
    if (failing()) return failure;
    return devices.count(address7) != 0 ? Status::Ok : Status::Nack;
  }
  void set_half_period_us(uint32_t us) override { half_period = us; }

  // The writes to `address`, as (register, value).
  std::vector<std::pair<uint8_t, uint8_t>> writes(uint8_t address) const {
    std::vector<std::pair<uint8_t, uint8_t>> out;
    for (const I2cTransfer& t : log)
      if (t.kind == 'w' && t.address == address) out.push_back({t.reg, t.value});
    return out;
  }

 private:
  bool failing() {
    if (fail_after < 0) return false;
    if (fail_after == 0) return true;
    --fail_after;
    return false;
  }
};

}  // namespace nv30test
