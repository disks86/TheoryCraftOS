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

// Register models for the display's DDC paths (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.16.1), written from the document:
//
//   FakeI2cBus      I2C slaves: a memory device with a 1- or 2-byte index, and the EDID at 0x50 with its segment pointer at 0x30
//   FakeAuxSink     a DisplayPort sink behind DP_AUX_CH_CTL/DATA1..5: DPCD memory, I2C over AUX to a FakeI2cBus, and scripted
//                   failures (time-out, receive error, a channel that never finishes, bad sizes, DEFER, NACK, short writes);
//                   DDI_AUX_MUTEX at +0x1C with another agent that can hold it
//   FakeGmbus       the GMBUS controller (GMBUS0-5) in front of a FakeI2cBus per pin: index cycles, HW ready per word, wait phase,
//                   NAK, the burst byte-count override, a controller that hangs
//   FakeGpioI2c     GPIO(n) as two open-drain lines with an I2C slave state machine on them (the bit-banged fallback)
#pragma once
#include <stdint.h>
#include <deque>
#include <functional>
#include <map>
#include <vector>
#include "RegisterModel.hpp"

namespace ddcfake {

struct FakeI2cDevice {
  std::vector<uint8_t> memory;
  uint32_t index_bytes = 1;
  uint32_t pointer = 0;
  uint32_t index_left = 0;
  uint32_t base = 0;          // added to the pointer (the EDID segment)
  bool nak_data = false;      // NAK every data byte written
  uint8_t at(uint32_t i) const { return memory.empty() ? 0xFF : memory[(base + i) % memory.size()]; }
};

struct FakeI2cBus {
  std::map<uint8_t, FakeI2cDevice> devices;
  uint8_t segment = 0;
  FakeI2cDevice* current = nullptr;
  uint8_t current_address = 0;
  uint32_t starts = 0, stops = 0;
  std::vector<std::pair<uint8_t, bool>> addressed;   // every address phase: (address, read)

  void add_edid(std::vector<uint8_t> edid) {
    FakeI2cDevice d;
    d.memory = std::move(edid);
    devices[0x50] = d;
    devices[0x30] = FakeI2cDevice{};   // the segment pointer (writes only)
  }
  // An address phase: true = ACK.
  bool address(uint8_t addr, bool read) {
    ++starts;
    addressed.push_back({addr, read});
    auto found = devices.find(addr);
    if (found == devices.end()) {
      current = nullptr;
      return false;
    }
    current = &found->second;
    current_address = addr;
    if (addr == 0x50) current->base = uint32_t(segment) * 256u;
    if (!read) current->index_left = current->index_bytes;
    return true;
  }
  bool write(uint8_t byte) {
    if (!current) return false;
    if (current_address == 0x30) {
      segment = byte;
      return true;
    }
    if (current->nak_data) return false;
    if (current->index_left) {
      if (current->index_bytes == 1) current->pointer = byte;
      else current->pointer = current->index_left == 2 ? uint32_t(byte) << 8 : current->pointer | byte;
      --current->index_left;
      return true;
    }
    if (!current->memory.empty()) current->memory[(current->base + current->pointer) % current->memory.size()] = byte;
    current->pointer = current->index_bytes == 1 ? (current->pointer + 1) & 0xFFu : current->pointer + 1;
    return true;
  }
  uint8_t read() {
    if (!current) return 0xFF;
    const uint8_t b = current->at(current->pointer);
    current->pointer = current->index_bytes == 1 ? (current->pointer + 1) & 0xFFu : current->pointer + 1;
    return b;
  }
  void stop() {
    ++stops;
    segment = 0;
    current = nullptr;
  }
};

// An EDID of `extensions` + 1 blocks, each block's bytes distinct from the others' and checksummed.
inline std::vector<uint8_t> make_edid(uint32_t extensions) {
  std::vector<uint8_t> e((extensions + 1) * 128u, 0);
  const uint8_t header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
  for (uint32_t b = 0; b <= extensions; ++b) {
    uint8_t* block = &e[b * 128u];
    for (uint32_t i = 0; i < 127; ++i) block[i] = uint8_t(i * 7 + b * 31 + 3);
    if (b == 0) {
      for (uint32_t i = 0; i < 8; ++i) block[i] = header[i];
      block[126] = uint8_t(extensions);
    } else {
      block[0] = 0x02;
    }
    uint8_t sum = 0;
    for (uint32_t i = 0; i < 127; ++i) sum = uint8_t(sum + block[i]);
    block[127] = uint8_t(0 - sum);
  }
  return e;
}

// ---------------------------------------------------------------------------------------------------------------- AUX

struct FakeAuxSink {
  enum class Outcome { Normal, TimeOut, ReceiveError, NeverDone, Size0, Size21, NativeDefer, NativeNack, I2cDefer, I2cNack, ShortWrite };
  static constexpr uint32_t kSendBusy = 1u << 31, kDone = 1u << 30, kTimeOutError = 1u << 28, kReceiveError = 1u << 25;

  drivertest::RegisterModel& r;
  uint32_t ctl;
  std::vector<uint8_t> dpcd = std::vector<uint8_t>(0x100000, 0);
  FakeI2cBus i2c;
  std::deque<Outcome> script;          // one per transfer; Normal when empty
  uint32_t short_write_count = 1;      // ShortWrite: the M byte
  uint32_t transfers = 0;
  std::vector<std::vector<uint8_t>> requests;   // every request as sent
  std::vector<uint32_t> controls;               // every DP_AUX_CH_CTL value that started a transfer
  bool stuck = false;                           // SEND_BUSY reads set for good (a channel that never finishes)
  // DDI_AUX_MUTEX
  bool mutex_enabled = false, mutex_ours = false, mutex_other = false;
  uint32_t mutex_takes = 0, mutex_releases = 0;
  std::function<void()> on_transfer;   // runs inside each transfer (e.g. to check the power hooks)
  // Version 35 (15.1): DP_AUX_CH_CTL's AUX power status [18] reads as the power request [19].
  bool power_follows_request = false;

  FakeAuxSink(drivertest::RegisterModel& model, uint32_t ctl_offset) : r(model), ctl(ctl_offset) {
    r.define(ctl)
        .write_one_to_clear(kDone | kTimeOutError | kReceiveError)
        .on_write([this](uint64_t v) {
          if (v & kSendBusy) run(uint32_t(v));
        })
        .on_read([this](uint64_t v) -> uint64_t {
          if (power_follows_request) v = (v & ~uint64_t(1u << 18)) | ((v >> 1) & (1u << 18));
          return stuck ? v | kSendBusy : v;
        });
    for (uint32_t i = 0; i < 5; ++i) r.define(ctl + 4 + 4 * i);
    r.define(ctl + 0x1C)
        .on_read([this](uint64_t) -> uint64_t {
          if (!mutex_enabled) return 0;
          if (mutex_other || mutex_ours) return (1u << 31) | (1u << 30);
          mutex_ours = true;
          ++mutex_takes;
          return 1u << 31;
        })
        .on_write([this](uint64_t v) {
          if (v & (1u << 30)) {
            if (mutex_ours) ++mutex_releases;
            mutex_ours = false;
          }
          mutex_enabled = (v >> 31) & 1u;
        });
  }

  std::vector<uint8_t> sent(uint32_t size) const {
    std::vector<uint8_t> out;
    for (uint32_t i = 0; i < size; ++i) out.push_back(uint8_t(r.peek(ctl + 4 + 4 * (i / 4)) >> (24 - 8 * (i % 4))));
    return out;
  }
  void reply(const std::vector<uint8_t>& bytes, uint32_t count, uint32_t control, uint32_t errors) {
    for (uint32_t w = 0; w < 5; ++w) {
      uint32_t value = 0;
      for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t at = w * 4 + i;
        value |= uint32_t(at < bytes.size() ? bytes[at] : 0) << (24 - 8 * i);
      }
      r.poke(ctl + 4 + 4 * w, value);
    }
    r.poke(ctl, (control & ~(kSendBusy | kDone | kTimeOutError | kReceiveError | (0x1Fu << 20))) | kDone | errors | ((count & 0x1Fu) << 20));
  }

  void run(uint32_t control) {
    ++transfers;
    controls.push_back(control);
    if (on_transfer) on_transfer();
    const uint32_t size = (control >> 20) & 0x1F;
    const std::vector<uint8_t> req = sent(size);
    requests.push_back(req);
    Outcome outcome = Outcome::Normal;
    if (!script.empty()) {
      outcome = script.front();
      script.pop_front();
    }
    switch (outcome) {
      case Outcome::TimeOut: return reply({}, 0, control, kTimeOutError);
      case Outcome::ReceiveError: return reply({}, 0, control, kReceiveError);
      case Outcome::NeverDone: stuck = true; return;   // SEND_BUSY stays set, whatever is written
      case Outcome::Size0: return reply({0}, 0, control, 0);
      case Outcome::Size21: return reply({0}, 21, control, 0);
      case Outcome::NativeDefer: return reply({0x20}, 1, control, 0);
      case Outcome::NativeNack: return reply({0x10}, 1, control, 0);
      case Outcome::I2cDefer: return reply({0x80}, 1, control, 0);
      case Outcome::I2cNack: return reply({0x40}, 1, control, 0);
      default: break;
    }
    const uint8_t request = req[0] >> 4;
    const uint32_t address = (uint32_t(req[0] & 0xF) << 16) | uint32_t(req[1]) << 8 | req[2];
    const uint32_t length = size > 3 ? uint32_t(req[3]) + 1 : 0;
    std::vector<uint8_t> out{0x00};
    if (request == 0x9) {   // native read
      for (uint32_t i = 0; i < length; ++i) out.push_back(dpcd[(address + i) & 0xFFFFF]);
      return reply(out, uint32_t(out.size()), control, 0);
    }
    if (request == 0x8) {   // native write
      uint32_t take = outcome == Outcome::ShortWrite && short_write_count < length ? short_write_count : length;
      for (uint32_t i = 0; i < take; ++i) dpcd[(address + i) & 0xFFFFF] = req[4 + i];
      if (take < length) return reply({0x00, uint8_t(take)}, 2, control, 0);
      return reply(out, 1, control, 0);
    }
    // I2C over AUX: an address-only request with MOT opens (or continues) the I2C transaction; one without MOT ends it.
    const bool mot = request & 0x4;
    const uint8_t kind = request & 0x3;
    const bool read = kind == 0x1;
    const uint8_t addr = uint8_t(address & 0x7F);
    if (length == 0) {
      bool ack = true;
      if (i2c_open_address != addr || i2c_open_read != read || !i2c_open) {
        ack = i2c.address(addr, read);
        i2c_open = ack;
        i2c_open_address = addr;
        i2c_open_read = read;
      }
      if (!mot) {
        i2c.stop();
        i2c_open = false;
      }
      return reply({uint8_t(ack ? 0x00 : 0x40)}, 1, control, 0);
    }
    if (!i2c_open) return reply({0x40}, 1, control, 0);
    if (read) {
      for (uint32_t i = 0; i < length; ++i) out.push_back(i2c.read());
      return reply(out, uint32_t(out.size()), control, 0);
    }
    // a write (or a write status update, which re-sends the data the sink has not taken yet)
    uint32_t take = outcome == Outcome::ShortWrite && short_write_count < length ? short_write_count : length;
    for (uint32_t i = 0; i < take; ++i)
      if (!i2c.write(req[4 + i])) return reply({0x40}, 1, control, 0);
    if (take < length) return reply({0x00, uint8_t(take)}, 2, control, 0);
    return reply(out, 1, control, 0);
  }

  bool i2c_open = false;
  uint8_t i2c_open_address = 0xFF;
  bool i2c_open_read = false;
};

// ---------------------------------------------------------------------------------------------------------------- GMBUS

struct FakeGmbus {
  static constexpr uint32_t kG0 = 0xC5100, kG1 = 0xC5104, kG2 = 0xC5108, kG3 = 0xC510C, kG4 = 0xC5110, kG5 = 0xC5120;
  static constexpr uint32_t kHwWait = 1u << 14, kHwReady = 1u << 11, kNak = 1u << 10, kActive = 1u << 9;

  drivertest::RegisterModel& r;
  std::map<uint8_t, FakeI2cBus> pins;
  bool hang = false;              // the controller never raises HW ready / wait phase / idle
  uint32_t nak_first_n = 0;       // NAK the next n address phases even if the device is there
  uint32_t cycles = 0, stops = 0, nak_clears = 0;
  std::vector<uint32_t> gmbus1_writes;

  // the cycle in progress
  FakeI2cBus* bus = nullptr;
  bool reading = false, writing = false, override_on = false;
  uint32_t count = 0, delivered = 0, consumed = 0, first_word = 0, expected = 0;

  explicit FakeGmbus(drivertest::RegisterModel& model) : r(model) {
    r.define(kG0).on_write([this](uint64_t v) {
      const bool now = (v >> 6) & 1u;
      if (override_on && !now && reading) expected = delivered + (count - 4);   // the driver's remaining = size - 4
      override_on = now;
    });
    r.define(kG1).on_write([this](uint64_t v) { command(uint32_t(v)); });
    r.define(kG2);
    r.define(kG3).on_read([this](uint64_t) -> uint64_t { return next_read_word(); }).on_write([this](uint64_t v) { write_word(uint32_t(v)); });
    r.define(kG4);
    r.define(kG5);
  }
  uint32_t pin() const { return uint32_t(r.peek(kG0)) & 0x1F; }
  void status(uint32_t set, uint32_t clear) { r.poke(kG2, (r.peek(kG2) & ~uint64_t(clear)) | set); }

  void command(uint32_t v) {
    gmbus1_writes.push_back(v);
    if (v & (1u << 31)) {   // SW clear interrupt
      ++nak_clears;
      r.poke(kG2, 0);
      reading = writing = false;
      if (bus) bus->stop();
      bus = nullptr;
      return;
    }
    if (!(v & (1u << 30))) return;
    const uint32_t cycle = (v >> 25) & 7u;
    if (cycle & 4u) {   // stop
      ++stops;
      if (bus) bus->stop();
      bus = nullptr;
      reading = writing = false;
      if (!hang) r.poke(kG2, 0);
      return;
    }
    if (hang) {
      status(kActive, 0);
      return;
    }
    ++cycles;
    auto found = pins.find(uint8_t(pin()));
    bus = found == pins.end() ? nullptr : &found->second;
    const uint8_t addr = uint8_t((v >> 1) & 0x7F);
    const bool read = v & 1u;
    count = (v >> 16) & 0x1FF;
    delivered = consumed = 0;
    expected = count;
    // the index phase: a write of the index before the read or write
    const uint32_t g5 = uint32_t(r.peek(kG5));
    bool ack = true;
    if (nak_first_n) {
      --nak_first_n;
      ack = false;
    }
    const bool indexed = (cycle & 2u) || (g5 >> 31);
    if (ack && indexed) {
      ack = bus && bus->address(addr, false);
      if (ack && (g5 >> 31)) ack = bus->write(uint8_t(g5 >> 8)) && bus->write(uint8_t(g5));
      else if (ack) ack = bus->write(uint8_t(v >> 8));
    }
    if (ack && (read || !indexed)) ack = bus && bus->address(addr, read);
    if (!ack) {
      r.poke(kG2, kNak);
      reading = writing = false;
      return;
    }
    reading = read;
    writing = !read;
    if (reading) {
      status(kActive | (count || override_on ? kHwReady : kHwWait), kHwWait);
      if (!count && !override_on) reading = false;
    } else {
      // the first word is in GMBUS3 already
      write_word(uint32_t(r.peek(kG3)));
    }
  }
  uint32_t next_read_word() {
    if (!reading || !bus) return 0;
    uint32_t value = 0;
    for (uint32_t k = 0; k < 4; ++k) {
      if (!override_on && delivered >= expected) break;
      value |= uint32_t(bus->read()) << (8 * k);
      ++delivered;
    }
    if (!override_on && delivered >= expected) {
      reading = false;
      status(kHwWait, kHwReady);
    }
    return value;
  }
  void write_word(uint32_t value) {
    if (!writing || !bus) return;
    for (uint32_t k = 0; k < 4 && consumed < count; ++k, ++consumed) {
      if (!bus->write(uint8_t(value >> (8 * k)))) {
        r.poke(kG2, kNak);
        writing = false;
        return;
      }
    }
    if (consumed >= count) {
      writing = false;
      status(kHwWait, kHwReady);
    } else {
      status(kHwReady, 0);
    }
  }
};

// ---------------------------------------------------------------------------------------------------------------- GPIO bit-banging

struct FakeGpioI2c {
  drivertest::RegisterModel& r;
  uint32_t reg;
  FakeI2cBus bus;
  bool master_scl = true, master_sda = true;   // released
  bool slave_sda = true;
  bool clock_stuck = false;                    // a slave holding SCL low
  bool require_all_masks = false;              // Wa_16025573575: every write must carry the four mask bits
  uint32_t mask_violations = 0, writes = 0;
  enum class State { Idle, Address, AddressAck, Write, WriteAck, Read, ReadAck } state = State::Idle;
  uint32_t bits = 0;
  uint8_t shift = 0;
  bool reading = false, ack_pending = false;

  FakeGpioI2c(drivertest::RegisterModel& model, uint32_t gpio_reg) : r(model), reg(gpio_reg) {
    r.define(reg).on_write([this](uint64_t v) { write(uint32_t(v)); }).on_read([this](uint64_t) -> uint64_t { return levels(); });
  }
  bool scl() const { return master_scl && !clock_stuck; }
  bool sda() const { return master_sda && slave_sda; }
  uint64_t levels() const { return (scl() ? 1u << 4 : 0u) | (sda() ? 1u << 12 : 0u); }

  void write(uint32_t v) {
    ++writes;
    if (require_all_masks && (v & 0x505u) != 0x505u) ++mask_violations;
    const bool old_scl = scl(), old_sda = sda();
    if (v & 1u) master_scl = !((v >> 1) & 1u) || ((v >> 3) & 1u);   // direction out drives the value out (0 here)
    if (v & (1u << 8)) master_sda = !((v >> 9) & 1u) || ((v >> 11) & 1u);
    edges(old_scl, old_sda);
  }
  void edges(bool old_scl, bool old_sda) {
    const bool s = scl(), d = sda();
    if (old_scl && s && old_sda && !d) {   // START
      state = State::Address;
      bits = 0;
      shift = 0;
      slave_sda = true;
      return;
    }
    if (old_scl && s && !old_sda && d) {   // STOP
      if (state != State::Idle) bus.stop();
      state = State::Idle;
      slave_sda = true;
      return;
    }
    if (!old_scl && s) rising();
    if (old_scl && !s) falling();
  }
  void rising() {
    switch (state) {
      case State::Address:
      case State::Write:
        shift = uint8_t(shift << 1 | (sda() ? 1 : 0));
        ++bits;
        break;
      case State::ReadAck:
        ack_pending = !sda();   // the master's ACK
        break;
      default: break;
    }
  }
  void falling() {
    switch (state) {
      case State::Address:
        if (bits == 8) {
          reading = shift & 1u;
          const bool ack = bus.address(uint8_t(shift >> 1), reading);
          slave_sda = !ack;
          state = ack ? State::AddressAck : State::Idle;
          if (!ack) slave_sda = true;
        }
        break;
      case State::AddressAck:
      case State::WriteAck:
        slave_sda = true;
        bits = 0;
        shift = 0;
        if (reading) {
          shift = bus.read();
          state = State::Read;
          drive_bit();
        } else {
          state = State::Write;
        }
        break;
      case State::Write:
        if (bits == 8) {
          const bool ack = bus.write(shift);
          slave_sda = !ack;
          state = State::WriteAck;
        }
        break;
      case State::Read:
        if (bits == 8) {
          slave_sda = true;   // the master drives the ACK bit
          state = State::ReadAck;
        } else {
          drive_bit();
        }
        break;
      case State::ReadAck:
        if (ack_pending) {
          shift = bus.read();
          bits = 0;
          state = State::Read;
          drive_bit();
        } else {
          state = State::Idle;   // NACK: the master ends with a stop
        }
        break;
      default: break;
    }
  }
  void drive_bit() {
    slave_sda = (shift >> (7 - bits)) & 1u;
    ++bits;
  }
};

}  // namespace ddcfake
