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

// A monitor behind the two VBIOS channel tables AmdPolarisDdc uses (AtomBios.md 12.6 and 12.7), written from the documents, not from
// the unit's code:
// - AUX (ProcessAuxChannelTransaction): native reads and writes of a DPCD array; I2C over AUX to an E-DDC monitor (EDID at 0x50 with its
//   offset pointer, the segment pointer at 0x30), where a transaction without MOT is a STOP and resets the segment (E-DDC);
// - hardware I2C (ProcessI2cChannelTransaction): each message is its own START ... STOP, so the segment pointer never reaches a read;
// - scripted replies per channel (DEFER, I2C DEFER, timeout, error, NACK, I2C NACK, a partly taken write and its status replies, a short
//   read) that replace the normal answer of the next transactions, and a table error.
// Each channel id has its own state, so transfers on different channels may run in parallel; a mutex guards the whole model.
#pragma once
#include <stdint.h>
#include <deque>
#include <map>
#include <utility>
#include <mutex>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDdc.hpp"

namespace fakepolaris {

// An EDID of a base block and `extensions` CTA-like extension blocks, each block checksummed; `seed` varies the contents.
inline std::vector<uint8_t> make_edid(uint32_t extensions, uint8_t seed = 1) {
  std::vector<uint8_t> e(128 * (1 + extensions), 0);
  const uint8_t header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
  for (uint32_t i = 0; i < 8; ++i) e[i] = header[i];
  for (uint32_t i = 8; i < e.size(); ++i) e[i] = static_cast<uint8_t>(i * 7 + seed);
  for (uint32_t b = 1; b <= extensions; ++b) e[128 * b] = 0x02;
  e[126] = static_cast<uint8_t>(extensions);
  for (uint32_t b = 0; b <= extensions; ++b) {
    uint8_t sum = 0;
    for (uint32_t i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[128 * b + i]);
    e[128 * b + 127] = static_cast<uint8_t>(0x100 - sum);
  }
  return e;
}

class FakeAmdPolarisSink final : public hardware::amd_polaris::IPolarisChannelTables {
 public:
  enum class Reply : uint8_t { Defer, I2cDefer, Timeout, Error, FlagsNotZero, Nack, I2cNack, Reserved, Partial, ShortRead };
  struct Scripted {
    Reply reply;
    uint8_t value = 0;   // Partial: the M byte; ShortRead: bytes returned
  };
  struct Tx {
    uint8_t request, channel, hpd;
    uint32_t address, size;
    bool write;
  };
  struct I2cMessage {
    uint8_t line, address;
    bool read;
    uint32_t size;
  };

  std::vector<uint8_t> edid = make_edid(1);
  std::vector<uint8_t> dpcd = std::vector<uint8_t>(0x3000, 0);
  // A DP receiver's link training (DisplayPort standard DPCD 0x100..0x107 and 0x202..0x207), on when `training` is set: after each native
  // write that touches 0x100..0x106, the lane status follows the source's pattern (DPCD 0x102 bits 1:0) and lane set (0x103..0x106):
  // TPS1 gives CR_DONE on the active lanes once the voltage swing reaches `needed_swing`; TPS2 / TPS3 add channel EQ, symbol lock and
  // inter-lane alignment unless `eq_fails`. Lanes from `max_lanes` on and link rate codes above `max_rate_code` never recover the clock.
  // The adjust requests (0x206, 0x207) ask every lane for `needed_swing` with no pre-emphasis.
  bool training = false;
  uint8_t needed_swing = 0;
  uint8_t max_lanes = 4;
  uint8_t max_rate_code = 0x14;
  bool eq_fails = false;
  // Native writes by DPCD address, in order (each byte of a burst).
  std::vector<std::pair<uint32_t, uint8_t>> dpcd_writes() {
    std::lock_guard<std::mutex> g(mutex_);
    return dpcd_writes_;
  }
  void set_receiver(uint8_t revision, uint8_t max_rate, uint8_t lanes_and_flags, uint8_t edp_cap = 0) {
    std::lock_guard<std::mutex> g(mutex_);
    dpcd[0x000] = revision;
    dpcd[0x001] = max_rate;
    dpcd[0x002] = lanes_and_flags;
    dpcd[0x003] = 0x01;   // 0.5 % downspread supported
    dpcd[0x00D] = edp_cap;
    dpcd[0x00E] = 0;      // the default training intervals
  }
  hardware::amd_atom::AtomError table_error = hardware::amd_atom::AtomError::None;
  hardware::amd_atom::AtomError i2c_error = hardware::amd_atom::AtomError::None;

  void script(uint8_t channel, Reply reply, uint32_t count = 1, uint8_t value = 0) {
    std::lock_guard<std::mutex> g(mutex_);
    for (uint32_t i = 0; i < count; ++i) channels_[channel].script.push_back({reply, value});
  }
  // Every reply of `channel` from now on is `reply` (until cleared).
  void always(uint8_t channel, Reply reply) {
    std::lock_guard<std::mutex> g(mutex_);
    channels_[channel].always = true;
    channels_[channel].always_reply = reply;
  }
  void clear(uint8_t channel) {
    std::lock_guard<std::mutex> g(mutex_);
    channels_[channel].always = false;
    channels_[channel].script.clear();
  }
  std::vector<Tx> log() {
    std::lock_guard<std::mutex> g(mutex_);
    return log_;
  }
  std::vector<I2cMessage> i2c_log() {
    std::lock_guard<std::mutex> g(mutex_);
    return i2c_log_;
  }
  void reset_logs() {
    std::lock_guard<std::mutex> g(mutex_);
    log_.clear();
    i2c_log_.clear();
  }

  hardware::amd_atom::AtomError aux(const hardware::amd_atom::AtomAuxTransaction& t, ByteView reply_data,
                                    hardware::amd_atom::AtomAuxReply* reply) override {
    using hardware::amd_atom::AtomAuxStatus;
    std::lock_guard<std::mutex> g(mutex_);
    *reply = hardware::amd_atom::AtomAuxReply();
    log_.push_back({t.request, t.channel_id, t.hpd_pin, t.address, t.size(), t.write});
    if (table_error != hardware::amd_atom::AtomError::None) return table_error;
    if (t.size() > 16 || t.address > 0xFFFFF) return hardware::amd_atom::AtomError::BadArgument;
    Channel& c = channels_[t.channel_id];

    bool scripted = false;
    Scripted s{Reply::Defer, 0};
    if (c.always) {
      scripted = true;
      s.reply = c.always_reply;
    } else if (!c.script.empty()) {
      scripted = true;
      s = c.script.front();
      c.script.pop_front();
    }
    reply->status = AtomAuxStatus::Replied;
    if (scripted) {
      switch (s.reply) {
        case Reply::Defer: reply->reply_code = 0x2; return done(reply, 0x20);
        case Reply::I2cDefer: reply->reply_code = 0x8; return done(reply, 0x80);
        case Reply::Nack: reply->reply_code = 0x1; return done(reply, 0x10);
        case Reply::I2cNack: reply->reply_code = 0x4; return done(reply, 0x40);
        case Reply::Reserved: reply->reply_code = 0x3; return done(reply, 0x30);
        case Reply::Timeout: reply->status = AtomAuxStatus::Timeout; return done(reply, 1);
        case Reply::FlagsNotZero: reply->status = AtomAuxStatus::FlagsNotZero; return done(reply, 2);
        case Reply::Error: reply->status = AtomAuxStatus::Error; return done(reply, 3);
        case Reply::Partial:
        case Reply::ShortRead: break;   // handled with the normal answer below
      }
    }

    const bool native = t.request >= 0x8;
    if (native) {
      c.in_i2c = false;
      if (t.address + t.size() > dpcd.size()) {
        reply->reply_code = 0x1;   // NACK beyond the model's DPCD
        return done(reply, 0x10);
      }
      if (t.write) {
        for (uint32_t i = 0; i < t.payload.size(); ++i) {
          dpcd[t.address + i] = t.payload[i];
          dpcd_writes_.push_back({t.address + i, t.payload[i]});
        }
        if (training && t.address <= 0x106 && t.address + t.payload.size() > 0x100) update_link_status();
      } else {
        uint32_t n = t.read_size;
        if (scripted && s.reply == Reply::ShortRead) n = s.value < n ? s.value : n;
        for (uint32_t i = 0; i < n && i < reply_data.size(); ++i) reply_data[i] = dpcd[t.address + i];
        reply->length = static_cast<uint8_t>(n);
        reply->copied = static_cast<uint8_t>(n < reply_data.size() ? n : reply_data.size());
      }
      return done(reply, 0);
    }

    // I2C over AUX.
    const bool mot = (t.request & 0x4) != 0;
    const uint8_t base = t.request & 0x3;
    if (t.address != 0x50 && t.address != 0x30) {
      reply->reply_code = 0x4;   // no such device: I2C NACK
      return finish_i2c(c, mot, reply, 0x40);
    }
    c.in_i2c = mot;
    if (base == 0x0) {   // write
      uint32_t take = static_cast<uint32_t>(t.payload.size());
      if (scripted && s.reply == Reply::Partial) {
        take = s.value < take ? s.value : take;
        c.pending_write.assign(t.payload.begin() + take, t.payload.end());
        c.pending_address = static_cast<uint8_t>(t.address);
        reply_data[0] = s.value;
        reply->length = 1;
        reply->copied = 1;
      }
      apply_write(c, static_cast<uint8_t>(t.address), ConstByteView(t.payload.data(), take));
    } else if (base == 0x2) {   // write status
      if (scripted && s.reply == Reply::Partial) {
        reply_data[0] = s.value;   // still not done
        reply->length = 1;
        reply->copied = 1;
      } else if (!c.pending_write.empty()) {
        apply_write(c, c.pending_address, ConstByteView(c.pending_write.data(), c.pending_write.size()));
        c.pending_write.clear();
      }
    } else if (base == 0x1 && t.address == 0x50) {   // read
      uint32_t n = t.read_size;
      if (scripted && s.reply == Reply::ShortRead) n = s.value < n ? s.value : n;
      for (uint32_t i = 0; i < n && i < reply_data.size(); ++i) reply_data[i] = edid_byte(c.segment, c.offset++);
      reply->length = static_cast<uint8_t>(n);
      reply->copied = static_cast<uint8_t>(n < reply_data.size() ? n : reply_data.size());
    }
    return finish_i2c(c, mot, reply, 0);
  }

  hardware::amd_atom::AtomError i2c(uint8_t line, ArrayView<const hardware::amd_atom::AtomI2cMessage> messages) override {
    std::lock_guard<std::mutex> g(mutex_);
    for (const hardware::amd_atom::AtomI2cMessage& m : messages) {
      i2c_log_.push_back({line, m.address, m.read, static_cast<uint32_t>(m.read ? m.read_data.size() : m.write_data.size())});
    }
    if (i2c_error != hardware::amd_atom::AtomError::None) return i2c_error;
    Channel& c = ddc_[line];
    for (const hardware::amd_atom::AtomI2cMessage& m : messages) {
      if (m.address != 0x50 && m.address != 0x30) return hardware::amd_atom::AtomError::I2cFailed;
      if (m.read) {
        if (m.address != 0x50) return hardware::amd_atom::AtomError::I2cFailed;
        for (uint32_t i = 0; i < m.read_data.size(); ++i) m.read_data[i] = edid_byte(c.segment, c.offset++);
      } else {
        apply_write(c, m.address, m.write_data);
      }
      c.segment = 0;   // every message ends with a STOP
    }
    return hardware::amd_atom::AtomError::None;
  }

 private:
  void update_link_status() {
    const uint8_t pattern = dpcd[0x102] & 0x3;
    const uint8_t lanes = dpcd[0x101] & 0x1F;
    const uint8_t rate = dpcd[0x100];
    uint8_t lane_status[4] = {};
    for (uint32_t lane = 0; lane < 4 && lane < lanes; ++lane) {
      const uint8_t swing = dpcd[0x103 + lane] & 0x3;
      const bool cr = pattern != 0 && swing >= needed_swing && lane < max_lanes && rate <= max_rate_code;
      const bool eq = cr && (pattern == 2 || pattern == 3) && !eq_fails;
      lane_status[lane] = static_cast<uint8_t>((cr ? 0x1 : 0) | (eq ? 0x6 : 0));
    }
    bool all_eq = lanes != 0;
    for (uint32_t lane = 0; lane < 4 && lane < lanes; ++lane) all_eq &= (lane_status[lane] & 0x7) == 0x7;
    dpcd[0x202] = static_cast<uint8_t>(lane_status[0] | (lane_status[1] << 4));
    dpcd[0x203] = static_cast<uint8_t>(lane_status[2] | (lane_status[3] << 4));
    dpcd[0x204] = all_eq ? 0x01 : 0x00;
    const uint8_t request = static_cast<uint8_t>(needed_swing & 0x3);
    dpcd[0x206] = static_cast<uint8_t>(request | (request << 4));
    dpcd[0x207] = dpcd[0x206];
  }

  struct Channel {
    std::deque<Scripted> script;
    bool always = false;
    Reply always_reply = Reply::Defer;
    uint8_t segment = 0;
    uint8_t offset = 0;   // wraps within the 256-byte segment
    bool in_i2c = false;
    std::vector<uint8_t> pending_write;
    uint8_t pending_address = 0;
  };

  static hardware::amd_atom::AtomError done(hardware::amd_atom::AtomAuxReply* reply, uint8_t raw) {
    reply->raw_status = raw;
    return hardware::amd_atom::AtomError::None;
  }
  static hardware::amd_atom::AtomError finish_i2c(Channel& c, bool mot, hardware::amd_atom::AtomAuxReply* reply, uint8_t raw) {
    if (!mot) {
      c.segment = 0;   // the STOP
      c.in_i2c = false;
    }
    return done(reply, raw);
  }
  static void apply_write(Channel& c, uint8_t address, ConstByteView data) {
    if (data.empty()) return;
    if (address == 0x30) {
      c.segment = data[0];
    } else {
      c.offset = data[0];
    }
  }
  uint8_t edid_byte(uint8_t segment, uint8_t offset) const {
    const size_t at = size_t{segment} * 256 + offset;
    return at < edid.size() ? edid[at] : 0xFF;
  }

  std::mutex mutex_;
  std::map<uint8_t, Channel> channels_;
  std::map<uint8_t, Channel> ddc_;
  std::vector<Tx> log_;
  std::vector<I2cMessage> i2c_log_;
  std::vector<std::pair<uint32_t, uint8_t>> dpcd_writes_;
};

}  // namespace fakepolaris
