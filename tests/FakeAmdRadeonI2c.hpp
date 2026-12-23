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

// Made-up I2C devices behind the Radeon I2C paths, for tests/AmdRadeonI2cTest.cpp:
//  - FakeI2cGpioSlave: a register-pointer device (EEPROM-like, 256 bytes) on two open-drain GPIO lines. It watches the output-enable
//    bits the driver writes (enable = pull low), decodes START, STOP, bits and acknowledges, drives SDA when it acknowledges or sends,
//    and answers the input (Y) bits. It can stretch the clock for a while after every rise, or for ever.
//  - FakeI2cCntlEngine: the I2C_CNTL engine of LegacyDisplay 10.1 at a register set, moving one byte per GO; it can hang (GO stays set).
//  - FakeDcI2cEngine: the R500 DC_I2C engine of 10.2 with its arbitration, 15-byte data buffer and NACK on an absent address.
// All three count transactions whose data did not belong together (another thread's writes in between): `interleaved`.
#pragma once
#include <stdint.h>
#include <deque>
#include <mutex>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonI2c.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeI2cGpioSlave {
 public:
  FakeI2cGpioSlave(RegisterModel& mmio, FakeDriverTime& time, const hardware::amd_radeon::RadeonI2cLines& lines, uint8_t address)
      : mmio_(mmio), time_(time), lines_(lines), address_(address) {
    for (uint32_t i = 0; i < 256; ++i) memory[i] = static_cast<uint8_t>(i ^ 0x5a);
    mmio.define(lines.en_clk_reg).on_write([this](uint64_t) { changed(); });
    if (lines.en_data_reg != lines.en_clk_reg) mmio.define(lines.en_data_reg).on_write([this](uint64_t) { changed(); });
    mmio.define(lines.y_clk_reg).on_read([this](uint64_t v) { return y_bits(lines_.y_clk_reg, v); });
    if (lines.y_data_reg != lines.y_clk_reg) mmio.define(lines.y_data_reg).on_read([this](uint64_t v) { return y_bits(lines_.y_data_reg, v); });
  }

  uint8_t memory[256];
  uint8_t pointer = 0;
  bool present = true;
  uint64_t stretch_us = 0;      // the clock is held low this long after each rise
  bool stretch_forever = false;
  uint32_t starts = 0, stops = 0;
  std::vector<uint8_t> written;   // data bytes after the pointer byte, in order

 private:
  enum class State : uint8_t { Idle, Address, AckAddress, Receive, AckReceive, Send, MasterAck };

  bool master_scl() const { return (mmio_.peek(lines_.en_clk_reg) & lines_.en_clk) == 0; }
  bool master_sda() const { return (mmio_.peek(lines_.en_data_reg) & lines_.en_data) == 0; }
  bool sda_line() const { return master_sda() && !pull_; }

  uint64_t y_bits(uint64_t reg, uint64_t v) {
    std::lock_guard<std::mutex> guard(mutex_);
    const bool held = stretch_forever || time_.now_us() < rise_at_ + stretch_us;
    const bool scl = master_scl() && !held;
    if (reg == lines_.y_clk_reg) v = scl ? v | lines_.y_clk : v & ~uint64_t{lines_.y_clk};
    if (reg == lines_.y_data_reg) v = sda_line() ? v | lines_.y_data : v & ~uint64_t{lines_.y_data};
    return v;
  }

  void changed() {
    std::lock_guard<std::mutex> guard(mutex_);
    const bool scl = master_scl(), sda = sda_line();
    if (scl && !scl_) rise_at_ = time_.now_us();
    if (scl && scl_ && sda != sda_) {
      if (!sda) start();
      else stop();
    } else if (scl && !scl_) {
      rising(sda);
    } else if (!scl && scl_) {
      falling();
    }
    scl_ = scl;
    sda_ = sda_line();
  }

  void start() {
    ++starts;
    state_ = State::Address, bits_ = 0, byte_ = 0, pull_ = false, first_ = true;
  }
  void stop() {
    ++stops;
    state_ = State::Idle, pull_ = false;
  }
  void rising(bool sda) {
    if (state_ == State::Address || state_ == State::Receive) {
      byte_ = static_cast<uint8_t>(byte_ << 1 | (sda ? 1 : 0));
      ++bits_;
    } else if (state_ == State::MasterAck) {
      master_acked_ = !sda;
    }
  }
  void drive_bit() { pull_ = ((out_ >> bit_) & 1) == 0; }
  void falling() {
    switch (state_) {
      case State::Address:
        if (bits_ < 8) return;
        if (!present || (byte_ >> 1) != address_) {
          state_ = State::Idle;
          return;
        }
        reading_ = (byte_ & 1) != 0;
        pull_ = true;
        state_ = State::AckAddress;
        return;
      case State::AckAddress:
        pull_ = false;
        if (reading_) {
          out_ = memory[pointer++], bit_ = 7, state_ = State::Send;
          drive_bit();
        } else {
          state_ = State::Receive, bits_ = 0, byte_ = 0;
        }
        return;
      case State::Receive:
        if (bits_ < 8) return;
        if (first_) pointer = byte_;
        else written.push_back(byte_), memory[pointer++] = byte_;
        first_ = false;
        pull_ = true;
        state_ = State::AckReceive;
        return;
      case State::AckReceive:
        pull_ = false;
        state_ = State::Receive, bits_ = 0, byte_ = 0;
        return;
      case State::Send:
        if (bit_ > 0) {
          --bit_;
          drive_bit();
        } else {
          pull_ = false;
          state_ = State::MasterAck;
        }
        return;
      case State::MasterAck:
        if (master_acked_) {
          out_ = memory[pointer++], bit_ = 7, state_ = State::Send;
          drive_bit();
        } else {
          state_ = State::Idle;
        }
        return;
      case State::Idle: return;
    }
  }

  RegisterModel& mmio_;
  FakeDriverTime& time_;
  hardware::amd_radeon::RadeonI2cLines lines_;
  uint8_t address_;
  std::mutex mutex_;
  State state_ = State::Idle;
  bool scl_ = true, sda_ = true, pull_ = false, reading_ = false, first_ = true, master_acked_ = false;
  uint32_t bits_ = 0, bit_ = 0;
  uint8_t byte_ = 0, out_ = 0;
  uint64_t rise_at_ = 0;
};

class FakeI2cCntlEngine {
 public:
  FakeI2cCntlEngine(RegisterModel& mmio, uint32_t cntl0, uint32_t data, uint8_t address)
      : mmio_(mmio), cntl0_(cntl0), data_(data), address_(address) {
    mmio.define(data).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(mutex_);
      fifo_.push_back(static_cast<uint8_t>(v));
    });
    mmio.define(cntl0).on_write([this](uint64_t v) { control(static_cast<uint32_t>(v)); });
  }
  bool present = true;
  bool hang = false;
  uint8_t next_read = 0x40;
  std::vector<uint8_t> written;
  uint32_t transactions = 0, probes = 0, interleaved = 0;
  std::vector<uint32_t> start_words;

 private:
  void control(uint32_t v) {
    std::lock_guard<std::mutex> guard(mutex_);
    if ((v & 0x20) != 0) fifo_.clear();   // SOFT_RST
    if ((v & 0x1000) == 0 || hang) return;
    ++transactions;
    start_words.push_back(v);
    const bool receive = (v & 0x400) != 0;
    if (fifo_.size() != (receive ? 1u : 2u)) ++interleaved;
    if (fifo_.empty() || !present || (fifo_[0] >> 1) != address_) {
      mmio_.poke(cntl0_, (v & ~0x1000u) | 0x2);   // NACK
      return;
    }
    if (receive) {
      mmio_.poke(data_, next_read++);
    } else if (fifo_.size() >= 2) {
      written.push_back(fifo_[1]);
      probes += fifo_[1] == 0;
    }
    mmio_.poke(cntl0_, (v & ~0x1000u) | 0x1);   // DONE
  }

  RegisterModel& mmio_;
  uint32_t cntl0_, data_;
  uint8_t address_;
  std::mutex mutex_;
  std::vector<uint8_t> fifo_;
};

class FakeDcI2cEngine {
 public:
  FakeDcI2cEngine(RegisterModel& mmio, uint8_t address) : mmio_(mmio), address_(address) {
    mmio.define(0x7d44).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(mutex_);
      fifo_.push_back(static_cast<uint8_t>(v));
    });
    mmio.define(0x7d44).on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> guard(mutex_);
      if (reads_.empty()) return 0;
      const uint8_t b = reads_.front();
      reads_.pop_front();
      return b;
    });
    mmio.define(0x7d34).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(mutex_);
      if ((v & 0x1) != 0) fifo_.clear();
    });
    mmio.define(0x7d50).on_write([this](uint64_t v) {
      if ((v & 0x1) != 0 && grant) mmio_.poke_bits(0x7d50, 0x2);
      if ((v & 0x100) != 0) mmio_.poke(0x7d50, 0x100);
    });
    mmio.define(0x7d30).on_write([this](uint64_t v) { status(static_cast<uint32_t>(v)); });
  }
  bool present = true;
  bool grant = true;
  uint8_t next_read = 0x80;
  std::vector<uint8_t> written;
  std::vector<uint32_t> control2;
  uint32_t transactions = 0;

 private:
  void status(uint32_t v) {
    std::lock_guard<std::mutex> guard(mutex_);
    if ((v & 0x8) == 0) {
      mmio_.poke(0x7d30, 0);
      return;
    }
    ++transactions;
    const uint32_t c1 = static_cast<uint32_t>(mmio_.peek(0x7d38)), c2 = static_cast<uint32_t>(mmio_.peek(0x7d3c));
    control2.push_back(c2);
    const uint32_t count = (c2 >> 8) & 0xff;
    if (fifo_.empty() || !present || (fifo_[0] >> 1) != address_) {
      mmio_.poke(0x7d30, 0x2);
      return;
    }
    if ((c1 & 0x4) != 0) {
      for (uint32_t i = 0; i < count; ++i) reads_.push_back(next_read++);
    } else {
      for (size_t i = 1; i < fifo_.size(); ++i) written.push_back(fifo_[i]);
    }
    mmio_.poke(0x7d30, 0x1);
  }

  RegisterModel& mmio_;
  uint8_t address_;
  std::mutex mutex_;
  std::vector<uint8_t> fifo_;
  std::deque<uint8_t> reads_;
};

}  // namespace drivertest
