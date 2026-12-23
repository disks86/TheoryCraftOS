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

// Host tests only: I2C slaves for the NvEvo unit's I2C tests, at two levels.
//
// FakeNvEvoI2cDevice is a byte-level slave (start, address, write byte with ACK, read byte, stop). FakeNvEvoEdid is one: a DDC EEPROM at
// 0x50 with the E-DDC segment pointer at 0x30, as a monitor answers EDID reads.
//
// FakeNvEvoI2cWire is the pin-level bus: the driver's SCL and SDA (released = high) and the slaves' (an open-drain wired AND), with
// START and STOP detected from SDA changes while SCL is high, bits sampled on SCL rising edges and the slave's next bit put on the bus on
// SCL falling edges. It is attached to a RegisterModel for each register form of DisplayEvo.md 12.10.1 (NV04 CRTC indexes, NV4E, NV50
// port, GF119 port), so the driver's register writes move the lines and its reads see the wired level.
//
// Assumptions of this model (from the document, not from hardware):
// - NV04: the drive register's bit 5 is SCL and bit 4 SDA; the sense register's bit 2 is SCL and bit 3 SDA (12.10.1).
// - NV4E: bits 5 and 4 of 0x600800 + offset are the driven SCL and SDA (the values 0x21 / 0x11 of 12.10.1); bits 18 and 19 the sensed.
// - NV50: bits 0 and 1 are both drive and sense; GF119: drive bits 0 and 1, sense bits 4 and 5.
// - Clock stretching is counted in reads of the SCL sense bit, not in time.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <functional>
#include <map>
#include <vector>
#include "Allocators/IAllocator.hpp"
#include "RegisterModel.hpp"

namespace nvevotest {

// The heap of the host tests (the EDID reader's ByteBuffer).
struct HostAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t al = alignment < 16 ? 16 : alignment;
    return aligned_alloc(al, (size + al - 1) / al * al);
  }
  void deallocate(void* p) override { free(p); }
};

class FakeNvEvoI2cDevice {
 public:
  virtual ~FakeNvEvoI2cDevice() = default;
  virtual void start(bool /*read*/) {}
  virtual bool write(uint8_t byte) = 0;   // false = NACK
  virtual uint8_t read() = 0;
  virtual void stop() {}
};

// A DDC EEPROM (0x50) with the segment pointer (0x30): a write sets the offset, reads continue from it; the segment selects 256 bytes.
class FakeNvEvoEdid final : public FakeNvEvoI2cDevice {
 public:
  explicit FakeNvEvoEdid(std::vector<uint8_t> data) : data_(std::move(data)) {}
  void start(bool read) override { first_ = !read; }
  bool write(uint8_t byte) override {
    if (first_) offset_ = byte, first_ = false;
    return true;
  }
  uint8_t read() override {
    const size_t at = size_t(segment_) * 256 + offset_++;
    return at < data_.size() ? data_[at] : 0xff;
  }
  void stop() override { segment_ = 0; }   // the segment pointer resets at the stop (E-DDC)
  uint8_t segment_ = 0;
  uint8_t offset_ = 0;

 private:
  std::vector<uint8_t> data_;
  bool first_ = false;
};

class FakeNvEvoSegment final : public FakeNvEvoI2cDevice {
 public:
  explicit FakeNvEvoSegment(FakeNvEvoEdid& edid) : edid_(edid) {}
  bool write(uint8_t byte) override {
    edid_.segment_ = byte;
    return true;
  }
  uint8_t read() override { return 0xff; }

 private:
  FakeNvEvoEdid& edid_;
};

// A byte-level I2C bus of devices by address: what the AUX model uses for I2C over AUX.
class FakeNvEvoI2cDevices {
 public:
  void add(uint8_t address, FakeNvEvoI2cDevice* device) { devices_[address] = device; }
  FakeNvEvoI2cDevice* find(uint8_t address) const {
    const auto it = devices_.find(address);
    return it == devices_.end() ? nullptr : it->second;
  }

 private:
  std::map<uint8_t, FakeNvEvoI2cDevice*> devices_;
};

class FakeNvEvoI2cWire {
 public:
  explicit FakeNvEvoI2cWire(FakeNvEvoI2cDevices& devices) : devices_(devices) {}

  // The driver's lines changed.
  void master(bool scl, bool sda) {
    const bool old_scl = bus_scl(), old_sda = bus_sda();
    m_scl_ = scl;
    m_sda_ = sda;
    if (!old_scl && m_scl_ && stretch_reads_ > 0) {
      stretch_left_ = stretch_reads_;   // hold SCL low for a while
      return;
    }
    edges(old_scl, old_sda);
  }
  // The levels the driver senses. Reading SCL counts down a clock stretch.
  bool sense_scl() {
    if (stretch_left_ > 0 && --stretch_left_ == 0) {
      const bool old_sda = bus_sda();
      edges(false, old_sda);   // the slave lets SCL go now: the rising edge happens
    }
    return bus_scl();
  }
  bool sense_sda() const { return bus_sda(); }

  // Failure switches.
  uint32_t stretch_reads_ = 0;      // reads of SCL a slave holds it low after each rise
  bool hold_scl_forever_ = false;   // a slave that never lets SCL go
  // A slave in the middle of sending 0 bits (SDA held low) as after an interrupted read: it needs SCL pulses to finish.
  void jam(uint8_t address) {
    device_ = devices_.find(address);
    state_ = State::Send;
    byte_ = 0;
    bits_ = 3;
    s_sda_low_ = true;
  }

  uint32_t starts_ = 0, stops_ = 0;
  std::vector<uint8_t> addresses_;   // address bytes seen (address << 1 | read)

 private:
  enum class State { Idle, Address, AckOut, Receive, Send, AckIn, Ignore };

  bool bus_scl() const { return m_scl_ && stretch_left_ == 0 && !hold_scl_forever_; }
  bool bus_sda() const { return m_sda_ && !s_sda_low_; }

  void edges(bool old_scl, bool old_sda) {
    const bool scl = bus_scl(), sda = bus_sda();
    if (old_scl && scl && old_sda != sda) {
      if (!sda) on_start();
      else on_stop();
      return;
    }
    if (!old_scl && scl) on_rise(sda);
    else if (old_scl && !scl) on_fall();
  }
  void on_start() {
    ++starts_;
    state_ = State::Address;
    bits_ = 0;
    byte_ = 0;
    s_sda_low_ = false;
    device_ = nullptr;
  }
  void on_stop() {
    ++stops_;
    if (device_) device_->stop();
    device_ = nullptr;
    state_ = State::Idle;
    s_sda_low_ = false;
  }
  void on_rise(bool sda) {
    switch (state_) {
      case State::Address:
      case State::Receive:
        byte_ = static_cast<uint8_t>(byte_ << 1 | (sda ? 1 : 0));
        ++bits_;
        break;
      case State::Send: ++bits_; break;
      case State::AckIn: master_ack_ = !sda; break;
      default: break;
    }
  }
  void put_bit() { s_sda_low_ = ((byte_ >> (7 - bits_)) & 1) == 0; }
  void on_fall() {
    switch (state_) {
      case State::Address:
        if (bits_ < 8) return;
        addresses_.push_back(byte_);
        reading_ = byte_ & 1;
        device_ = devices_.find(byte_ >> 1);
        if (!device_) {
          state_ = State::Ignore;
          return;
        }
        device_->start(reading_);
        s_sda_low_ = true;   // ACK
        ack_for_address_ = true;
        state_ = State::AckOut;
        return;
      case State::Receive:
        if (bits_ < 8) return;
        s_sda_low_ = device_->write(byte_);
        ack_for_address_ = false;
        state_ = State::AckOut;
        return;
      case State::AckOut:
        // The ACK clock has ended.
        s_sda_low_ = false;
        bits_ = 0;
        if (ack_for_address_ && reading_) {
          byte_ = device_->read();
          state_ = State::Send;
          put_bit();
        } else {
          byte_ = 0;
          state_ = State::Receive;
        }
        return;
      case State::Send:
        if (bits_ < 8) {
          put_bit();
          return;
        }
        s_sda_low_ = false;
        state_ = State::AckIn;
        return;
      case State::AckIn:
        if (master_ack_ && device_) {
          byte_ = device_->read();
          bits_ = 0;
          state_ = State::Send;
          put_bit();
        } else {
          state_ = State::Ignore;
        }
        return;
      default: return;
    }
  }

  FakeNvEvoI2cDevices& devices_;
  FakeNvEvoI2cDevice* device_ = nullptr;
  State state_ = State::Idle;
  bool m_scl_ = true, m_sda_ = true, s_sda_low_ = false;
  bool reading_ = false, ack_for_address_ = false, master_ack_ = false;
  uint8_t byte_ = 0;
  uint32_t bits_ = 0;
  uint32_t stretch_left_ = 0;
};

// Attaches a wire to the register forms of 12.10.1.
inline void attach_gf119(drivertest::RegisterModel& bar, uint32_t reg, FakeNvEvoI2cWire& wire) {
  bar.define(reg).on_write([&wire](uint64_t v) { wire.master(v & 1, v & 2); }).on_read([&wire](uint64_t v) {
    const bool scl = wire.sense_scl(), sda = wire.sense_sda();
    return (v & ~uint64_t{0x30}) | (scl ? 0x10u : 0u) | (sda ? 0x20u : 0u);
  });
}
inline void attach_nv50(drivertest::RegisterModel& bar, uint32_t reg, FakeNvEvoI2cWire& wire) {
  bar.define(reg).on_write([&wire](uint64_t v) { wire.master(v & 1, v & 2); }).on_read([&wire](uint64_t v) {
    const bool scl = wire.sense_scl(), sda = wire.sense_sda();
    return (v & ~uint64_t{0x3}) | (scl ? 1u : 0u) | (sda ? 2u : 0u);
  });
}
inline void attach_nv4e(drivertest::RegisterModel& bar, uint32_t reg, FakeNvEvoI2cWire& wire) {
  bar.define(reg).on_write([&wire](uint64_t v) { wire.master(v & 0x20, v & 0x10); }).on_read([&wire](uint64_t v) {
    const bool scl = wire.sense_scl(), sda = wire.sense_sda();
    return (v & ~uint64_t{0xc0000}) | (scl ? 0x40000u : 0u) | (sda ? 0x80000u : 0u);
  });
}

// NV04: head 0's CRTC index/data ports with a register file; `drive` and `sense` are the port's indexes.
class FakeNvEvoCrtc {
 public:
  FakeNvEvoCrtc(drivertest::RegisterModel& bar, FakeNvEvoI2cWire& wire, uint8_t drive, uint8_t sense) : wire_(wire), drive_(drive), sense_(sense) {
    bar.define(0x6013d4).width(1).on_write([this](uint64_t v) { index_ = static_cast<uint8_t>(v); });
    bar.define(0x6013d5).width(1).on_write([this](uint64_t v) {
      cr_[index_] = static_cast<uint8_t>(v);
      if (index_ == drive_) {
        ++drive_writes_;
        bit0_always_ &= (v & 1) != 0;
        wire_.master(v & 0x20, v & 0x10);
      }
    }).on_read([this](uint64_t) -> uint64_t {
      if (index_ != sense_) return cr_[index_];
      const bool scl = wire_.sense_scl(), sda = wire_.sense_sda();
      return (cr_[index_] & ~0x0cu) | (scl ? 4u : 0u) | (sda ? 8u : 0u);
    });
  }
  uint8_t cr_[256] = {};
  uint32_t drive_writes_ = 0;
  bool bit0_always_ = true;

 private:
  FakeNvEvoI2cWire& wire_;
  uint8_t drive_, sense_;
  uint8_t index_ = 0;
};

}  // namespace nvevotest
