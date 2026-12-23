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

// An I2C bus with one EEPROM-like device on it, wired to the bit-bang registers of docs/Hardware/Nvidia/VideoBios.md section 6 ("Bit-bang
// registers") inside a drivertest::RegisterModel. Written from the I2C protocol and the document's register table, not from the driver.
//
// Assumptions of this model:
//   - both lines are open drain: a line is high only when the master and the device both release it;
//   - the device samples SDA on SCL rising edges, changes SDA only while SCL is low, acknowledges its own 7-bit address, takes the first
//     written byte as its memory pointer and stores the following ones, and returns bytes from the pointer on reads until the master
//     answers with a NACK;
//   - clock stretching is modelled by holding SCL low for the next `stretch_reads` reads of the SCL sense bit (each read follows a 1 us
//     wait in the driver), or for ever;
//   - the register behaviours: NV50 port (bit 0 SCL, bit 1 SDA drive and sense), GF119 port (drive bits 0/1, sense bits 4/5), NV4E
//     (drive bit 5 SCL and bit 4 SDA of the low byte, sense bits 18/19), NV04 CRTC (drive CR bit 5 / bit 4, sense CR bit 2 / bit 3).
#pragma once
#include <stdint.h>
#include <vector>
#include "RegisterModel.hpp"

namespace nvvbiostest {

class FakeI2cDevice {
 public:
  explicit FakeI2cDevice(uint8_t address7) : memory(256, 0), address_(address7) {
    for (size_t i = 0; i < memory.size(); ++i) memory[i] = static_cast<uint8_t>(i);
  }

  // The master's pins changed.
  void master(bool scl, bool sda) {
    const bool old_scl = scl_line(), old_sda = sda_line();
    master_scl_ = scl;
    master_sda_ = sda;
    const bool new_scl = scl_line(), new_sda = sda_line();
    if (old_scl && new_scl && old_sda != new_sda) {
      if (!new_sda) start_condition();
      else stop_condition();
      return;
    }
    if (!old_scl && new_scl) rising();
    if (old_scl && !new_scl) falling();
  }

  bool scl_sense() {
    if (stretch_forever) return false;
    if (master_scl_ && stretch_reads > 0) {
      --stretch_reads;
      return false;
    }
    return scl_line();
  }
  bool sda_sense() const { return sda_line(); }
  bool idle() const { return master_scl_ && master_sda_ && device_sda_ && state_ != State::Receive; }

  std::vector<uint8_t> memory;
  uint32_t stretch_reads = 0;
  bool stretch_forever = false;
  bool hold_sda_low = false;     // a device that holds SDA (the bus is busy)
  uint32_t starts = 0, stops = 0, nacks_sent = 0;

 private:
  enum class State { Idle, Receive, AckOut, Send, AckIn, Ignore };

  bool scl_line() const { return master_scl_ && !stretch_forever; }
  bool sda_line() const { return master_sda_ && device_sda_ && !hold_sda_low; }

  void start_condition() {
    ++starts;
    state_ = State::Receive;
    bits_ = 0;
    shift_ = 0;
    first_byte_ = true;
    device_sda_ = true;
  }
  void stop_condition() {
    ++stops;
    state_ = State::Idle;
    device_sda_ = true;
  }
  void rising() {
    if (state_ == State::Receive) {
      shift_ = static_cast<uint8_t>(shift_ << 1 | (sda_line() ? 1 : 0));
      ++bits_;
    } else if (state_ == State::AckIn) {
      master_acked_ = !sda_line();
    }
  }
  void falling() {
    switch (state_) {
      case State::Receive:
        if (bits_ < 8) return;
        if (first_byte_) {
          first_byte_ = false;
          if ((shift_ >> 1) != address_) {
            ++nacks_sent;
            state_ = State::Ignore;
            return;
          }
          reading_ = (shift_ & 1) != 0;
          have_pointer_ = have_pointer_ && reading_;
        } else if (!have_pointer_) {
          pointer_ = shift_;
          have_pointer_ = true;
        } else {
          memory[pointer_++] = shift_;
        }
        device_sda_ = false;   // ACK
        state_ = State::AckOut;
        return;
      case State::AckOut:
        device_sda_ = true;
        bits_ = 0;
        shift_ = 0;
        if (reading_) {
          current_ = memory[pointer_++];
          state_ = State::Send;
          device_sda_ = (current_ & 0x80) != 0;
        } else {
          state_ = State::Receive;
        }
        return;
      case State::Send:
        ++bits_;
        if (bits_ < 8) {
          device_sda_ = ((current_ >> (7 - bits_)) & 1) != 0;
        } else {
          device_sda_ = true;
          state_ = State::AckIn;
        }
        return;
      case State::AckIn:
        if (master_acked_) {
          bits_ = 0;
          current_ = memory[pointer_++];
          state_ = State::Send;
          device_sda_ = (current_ & 0x80) != 0;
        } else {
          state_ = State::Ignore;
        }
        return;
      default:
        return;
    }
  }

  uint8_t address_;
  bool master_scl_ = true, master_sda_ = true, device_sda_ = true;
  State state_ = State::Idle;
  uint32_t bits_ = 0;
  uint8_t shift_ = 0, current_ = 0, pointer_ = 0;
  bool first_byte_ = false, reading_ = false, have_pointer_ = false, master_acked_ = false;
};

// Wiring of the device to each register style.
inline void wire_nv50_port(drivertest::RegisterModel& regs, uint64_t reg, FakeI2cDevice& device) {
  regs.define(reg)
      .on_write([&device](uint64_t v) { device.master((v & 1) != 0, (v & 2) != 0); })
      .on_read([&device](uint64_t v) { return (v & ~uint64_t{3}) | (device.scl_sense() ? 1 : 0) | (device.sda_sense() ? 2 : 0); });
}

inline void wire_gf119_port(drivertest::RegisterModel& regs, uint64_t reg, FakeI2cDevice& device) {
  regs.define(reg)
      .on_write([&device](uint64_t v) { device.master((v & 1) != 0, (v & 2) != 0); })
      .on_read([&device](uint64_t v) {
        return (v & ~uint64_t{0x30}) | (device.scl_sense() ? 0x10 : 0) | (device.sda_sense() ? 0x20 : 0);
      });
}

inline void wire_nv4e(drivertest::RegisterModel& regs, uint64_t reg, FakeI2cDevice& device) {
  regs.define(reg)
      .on_write([&device](uint64_t v) { device.master((v & 0x20) != 0, (v & 0x10) != 0); })
      .on_read([&device](uint64_t v) {
        return (v & ~(uint64_t{3} << 18)) | (device.scl_sense() ? 1u << 18 : 0) | (device.sda_sense() ? 1u << 19 : 0);
      });
}

// NV04: CRTC index 0x6013d4, data 0x6013d5 (head 0). Only the drive and sense registers are modelled; `drive_writes` counts the drive
// register writes and `bit0_always_set` turns false if one of them had bit 0 clear.
struct Nv04Crtc {
  uint8_t drive = 0, sense = 0, drive_value = 0;
  uint32_t drive_writes = 0;
  bool bit0_always_set = true;
};
inline void wire_nv04(drivertest::RegisterModel& regs, Nv04Crtc& crtc, FakeI2cDevice& device) {
  regs.define(0x6013d4).width(1);
  regs.define(0x6013d5)
      .width(1)
      .on_write([&regs, &crtc, &device](uint64_t v) {
        if (regs.peek(0x6013d4) != crtc.drive) return;
        crtc.drive_value = static_cast<uint8_t>(v);
        ++crtc.drive_writes;
        crtc.bit0_always_set = crtc.bit0_always_set && (v & 1) != 0;
        device.master((v & 0x20) != 0, (v & 0x10) != 0);
      })
      .on_read([&regs, &crtc, &device](uint64_t v) -> uint64_t {
        const uint64_t index = regs.peek(0x6013d4);
        if (index == crtc.sense) return (device.scl_sense() ? 0x04u : 0u) | (device.sda_sense() ? 0x08u : 0u);
        if (index == crtc.drive) return crtc.drive_value;
        return v;
      });
}

}  // namespace nvvbiostest
