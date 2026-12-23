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

// Host tests only: a model of one DP AUX channel block of DisplayEvo.md 12.11.1 on a RegisterModel, with a sink behind it (a DPCD and an
// I2C bus of FakeNvEvoI2cDevice slaves for I2C over AUX).
//
// What it does, from the document: the control register's request field (21:20, GM200 22:20) is answered in the grant field (25:24,
// GM200 26:24); a write with bit 16 set runs one transaction from the type (15:12), the length (3:0 + 1, or none with bit 8) and the
// address register, fills the read data words, writes the status (bytes 4:0, reply 19:16, sink present 28) and clears bit 16. I2C over
// AUX: the first transaction after an idle bus is the start with the address; MOT (type bit 2) keeps the I2C transaction open, its
// absence ends it with a stop; an address-only transaction carries only the start or the stop.
//
// Assumptions of this model: the bytes-received field counts data bytes only; an I2C write acknowledged by the sink took every byte;
// the grant comes at once (no other agent holds the channel) unless refuse_grant is set.
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeNvEvoI2c.hpp"
#include "RegisterModel.hpp"

namespace nvevotest {

class FakeNvEvoAux {
 public:
  struct Transaction {
    uint32_t type;
    uint32_t address;
    uint32_t length;   // 0 for address-only
    std::vector<uint8_t> data;
  };

  FakeNvEvoAux(drivertest::RegisterModel& bar, uint32_t base, bool gm200, FakeNvEvoI2cDevices* i2c = nullptr)
      : dpcd_(0x1000, 0), bar_(bar), base_(base), gm200_(gm200), i2c_(i2c) {
    bar_.define(base_ + 0x24).on_write([this](uint64_t v) { control(static_cast<uint32_t>(v)); });
    bar_.poke(base_ + 0x28, sink_present_ ? 0x10000000u : 0u);
  }

  // Switches.
  bool refuse_grant_ = false;       // the grant never comes
  bool busy_forever_ = false;       // the start bit never clears
  bool stay_busy_ = false;          // bit 16 reads set before the request (another transaction running)
  uint32_t defers_ = 0;             // the next transactions reply DEFER (native) or I2C DEFER
  uint32_t errors_ = 0;             // the next transactions end with the timeout bit
  uint32_t short_reads_ = 0;        // native reads answer at most this many bytes (0: all)
  bool nack_writes_ = false;        // native writes are NACKed
  void set_sink(bool present) {
    sink_present_ = present;
    bar_.poke(base_ + 0x28, present ? 0x10000000u : 0u);
  }

  std::vector<uint8_t> dpcd_;
  std::vector<Transaction> log_;
  uint32_t resets_ = 0;

 private:
  uint32_t request_shift() const { return 20; }
  uint32_t request_mask() const { return gm200_ ? 0x7u : 0x3u; }

  void control(uint32_t v) {
    uint32_t stored = v;
    const uint32_t request = (v >> request_shift()) & request_mask();
    stored &= ~((gm200_ ? 0x7u : 0x3u) << 24);
    if (request == 1 && !refuse_grant_) stored |= 1u << 24;
    if (stay_busy_) stored |= 0x10000u;
    if (v & 0x80000000u) ++resets_;
    if ((v & 0x10000u) && !stay_busy_) {
      run(v);
      if (!busy_forever_) stored &= ~0x10000u;
    }
    bar_.poke(base_ + 0x24, stored);
  }

  void run(uint32_t ctrl) {
    Transaction t;
    t.type = (ctrl >> 12) & 0xf;
    t.address = static_cast<uint32_t>(bar_.peek(base_ + 0x20));
    t.length = (ctrl & 0x100) ? 0 : (ctrl & 0xf) + 1;
    const bool reading = (t.type & 0x9) == 0x9 || (t.type & 0x9) == 0x1;   // native read 9, I2C read 1 / 5
    if (!reading) {
      for (uint32_t i = 0; i < t.length; ++i) t.data.push_back(static_cast<uint8_t>(bar_.peek(base_ + (i / 4) * 4) >> ((i % 4) * 8)));
    }
    uint32_t status = sink_present_ ? 0x10000000u : 0u;
    uint32_t reply = 0, bytes = 0;
    std::vector<uint8_t> out;
    if (errors_ > 0) {
      --errors_;
      status |= 0x100;
    } else if (defers_ > 0) {
      --defers_;
      reply = (t.type & 8) ? 2u : 8u;
    } else if (t.type & 8) {
      native(t, reading, reply, out);
    } else {
      i2c(t, reading, reply, out);
    }
    bytes = static_cast<uint32_t>(out.size());
    for (uint32_t w = 0; w < 4; ++w) {
      uint32_t word = 0;
      for (uint32_t b = 0; b < 4; ++b) {
        if (w * 4 + b < out.size()) word |= uint32_t(out[w * 4 + b]) << (b * 8);
      }
      bar_.poke(base_ + 0x10 + w * 4, word);
    }
    bar_.poke(base_ + 0x28, status | reply << 16 | bytes);
    log_.push_back(t);
  }

  void native(Transaction& t, bool reading, uint32_t& reply, std::vector<uint8_t>& out) {
    if (t.address + t.length > dpcd_.size()) {
      reply = 1;
      return;
    }
    if (reading) {
      uint32_t n = t.length;
      if (short_reads_ && n > short_reads_) n = short_reads_;
      for (uint32_t i = 0; i < n; ++i) out.push_back(dpcd_[t.address + i]);
      return;
    }
    if (nack_writes_) {
      reply = 1;
      return;
    }
    for (uint32_t i = 0; i < t.length; ++i) dpcd_[t.address + i] = t.data[i];
  }

  void i2c(Transaction& t, bool reading, uint32_t& reply, std::vector<uint8_t>& out) {
    const bool mot = (t.type & 4) != 0;
    FakeNvEvoI2cDevice* device = i2c_ ? i2c_->find(static_cast<uint8_t>(t.address)) : nullptr;
    if (!device) {
      reply = 4;   // I2C NACK
      open_ = nullptr;
      return;
    }
    if (open_ != device || reading != open_read_) {
      device->start(reading);   // a start, or a repeated start when the direction or the device changed
      open_ = device;
      open_read_ = reading;
    }
    if (reading) {
      for (uint32_t i = 0; i < t.length; ++i) out.push_back(device->read());
    } else {
      for (uint32_t i = 0; i < t.length; ++i) {
        if (!device->write(t.data[i])) {
          reply = 4;
          break;
        }
      }
    }
    if (!mot) {
      device->stop();
      open_ = nullptr;
    }
  }

  drivertest::RegisterModel& bar_;
  uint32_t base_;
  bool gm200_;
  FakeNvEvoI2cDevices* i2c_;
  bool sink_present_ = true;
  FakeNvEvoI2cDevice* open_ = nullptr;
  bool open_read_ = false;
};

}  // namespace nvevotest
