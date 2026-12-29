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

// Host tests only: models of the HDCP 1.x pieces of docs/Hardware/Nvidia/Tegra.md 12.13, written from the document with literal offsets (they include
// none of the unit's headers except the interfaces they implement).
//
// FakeKfuse (byte offsets PD 0x24, STATE 0x80, KEYADDR 0x88, KEYS 0x8c): STATE.DONE reads 1 after `done_reads` reads once PD was written 0 and KEYADDR
// AUTOINC (bit 16); CRCPASS (bit 17) is `crc_ok`; each KEYS read returns the next of `keys` (a violation when PD is 1 or the read goes past 144).
//
// FakeHdcpTransmitter: the register file of the HDMI block or of a SOR, with one or two HDCP columns (word offsets of 12.13) and one set of key words:
// - KEY_CTRL: a write with PKEY_RELOAD_TRIGGER (bit 5) empties `loaded` and makes PKEY_LOADED (bit 6) read 1 (not with `pkey_stuck`); a write with WRITE16 (bit 4) takes
//   the four KEY_HDCP_KEY words into `loaded` (and notes whether AUTOINC, bit 1, was set) and reads bit 4 for `write16_reads` reads (never with
//   `write16_stuck`). KEY_DEBUG0 reads `key_busy`.
// - CTRL: RUN (bit 0) going to 1 sets AN and AKSV to `an` / `aksv` and, `an_reads` reads later, AN_VALID (bit 8), or SROM_ERR (bit 13) when the keys
//   loaded are not `expected_keys`; the BKSV MSB write with a non-zero KSV sets R0_VALID (bit 9, not with `r0_stuck`) and RI = hdcp_test_ri(...)
//   (or `ri_override`). In CMODE READ_M (2) the CKSV MSB write sets MPRIME_VALID (bit 11) and MPRIME = `m0`; in READ_S (1) SPRIME_VALID (bit 10).
//
// FakeHdcpReceiver: the receiver over DDC (address 0x3a, 7-bit: 0x74 in the 8-bit form) and over AUX (DPCD 0x68000-0x680ff). Bksv, BCAPS, BSTATUS
// and V' are set by the test; the KSV FIFO (0x43) reads `fifo`; the Aksv write computes R0' / Ri' from the transmitter's formula (hdcp_test_ri),
// or answers `ri_wrong`; BCAPS READY (bit 5) comes `ready_after_us` after the Aksv write. `nack` fails every transfer.
//
// Assumptions (from the same agent as the driver): the cipher is replaced by hdcp_test_ri on both sides, which is all the transmitter software sees
// of it; a register's MSB holds bits 63:32 and the LSB bits 31:0.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"

namespace drivertest {

// What both sides of the fake link compute in place of the HDCP cipher's Ri: never 0.
inline uint32_t hdcp_test_ri(uint64_t aksv, uint64_t bksv, uint64_t an) { return static_cast<uint32_t>((aksv * 31 + bksv * 17 + an) & 0xffff) | 1; }

class FakeKfuse final : public hardware::driver::IRegisterSpace {
 public:
  uint32_t keys[144] = {};
  bool crc_ok = true;
  uint32_t done_reads = 3;
  std::vector<std::string> violations;
  uint32_t key_reads = 0;
  uint32_t pd = 1;

  FakeKfuse() {
    for (uint32_t i = 0; i < 144; ++i) keys[i] = 0x10000000u + i * 0x01010101u;
  }
  uint64_t length() const override { return 0x100; }
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (bytes != 4) violations.push_back("width");
    switch (offset) {
      case 0x24: return pd;
      case 0x80: {
        uint32_t v = 0;
        if (pd == 0 && autoinc_ && ++state_reads_ >= done_reads) v |= 1u << 16;
        if (crc_ok) v |= 1u << 17;
        return v;
      }
      case 0x8c:
        if (pd != 0) violations.push_back("KEYS read while powered down");
        if (key_reads >= 144) {
          violations.push_back("KEYS read past the end");
          return 0;
        }
        return keys[key_reads++];
      default: return 0;
    }
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (bytes != 4) violations.push_back("width");
    if (offset == 0x24) {
      pd = static_cast<uint32_t>(value);
      if (pd) autoinc_ = false, state_reads_ = 0;
    }
    if (offset == 0x88) {
      autoinc_ = (value & (1u << 16)) != 0;
      key_reads = 0;
    }
  }

 private:
  std::mutex mutex_;
  bool autoinc_ = false;
  uint32_t state_reads_ = 0;
};

class FakeHdcpTransmitter final : public hardware::driver::IRegisterSpace {
 public:
  struct Column {
    uint32_t an_msb, an_lsb, aksv_msb, aksv_lsb, bksv_msb, bksv_lsb, ctrl, ri;
    uint32_t cn_msb = 0, cn_lsb = 0, cksv_msb = 0, cksv_lsb = 0, dksv_msb = 0, dksv_lsb = 0, cmode = 0, mprime_msb = 0, mprime_lsb = 0;
    uint32_t sprime_msb = 0, sprime_lsb2 = 0, sprime_lsb1 = 0, cs_msb = 0, cs_lsb = 0;
  };
  struct Keys {
    uint32_t key_ctrl, key_debug0, key0, trig, skey;
  };
  // 12.13, as literals.
  static Column hdmi_column() {
    Column c{0x04, 0x05, 0x08, 0x09, 0x0a, 0x0b, 0x10, 0x17};
    c.cn_msb = 0x06, c.cn_lsb = 0x07, c.cksv_msb = 0x0c, c.cksv_lsb = 0x0d, c.dksv_msb = 0x0e, c.dksv_lsb = 0x0f, c.cmode = 0x11;
    c.mprime_msb = 0x12, c.mprime_lsb = 0x13, c.sprime_msb = 0x14, c.sprime_lsb2 = 0x15, c.sprime_lsb1 = 0x16, c.cs_msb = 0x18, c.cs_lsb = 0x19;
    return c;
  }
  static Column sor_tmds_column() {
    Column c{0x80, 0x81, 0x84, 0x85, 0x86, 0x87, 0x8c, 0x93};
    c.cn_msb = 0x82, c.cn_lsb = 0x83, c.cksv_msb = 0x88, c.cksv_lsb = 0x89, c.dksv_msb = 0x8a, c.dksv_lsb = 0x8b, c.cmode = 0x8d;
    c.mprime_msb = 0x8e, c.mprime_lsb = 0x8f, c.sprime_msb = 0x90, c.sprime_lsb2 = 0x91, c.sprime_lsb1 = 0x92, c.cs_msb = 0x94, c.cs_lsb = 0x95;
    return c;
  }
  static Column sor_dp_column() { return Column{0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x7b, 0x7c}; }
  static Keys hdmi_keys() { return Keys{0x9a, 0x9b, 0x9e, 0xa2, 0xa3}; }
  static Keys sor_keys() { return Keys{0xea, 0xeb, 0xee, 0xf2, 0xf3}; }

  FakeHdcpTransmitter(std::vector<Column> columns, Keys keys, uint64_t length) : columns_(std::move(columns)), k_(keys), length_(length) {}

  uint64_t aksv = 0x0f0f0f0f0full;   // 20 bits
  uint64_t an = 0x0123456789abcdefull;
  uint64_t m0 = 0x1122334455667788ull;
  uint32_t sprime_msb = 0x40, sprime_lsb2 = 0xab123456, sprime_lsb1 = 0x9abcdef0;
  uint64_t cs = 0x5555, dksv = 0x0f0f0f0f0full;
  std::vector<uint32_t> expected_keys;
  std::vector<uint32_t> loaded;
  std::vector<bool> autoinc;   // per WRITE16 group
  bool pkey_stuck = false, write16_stuck = false, r0_stuck = false, never_an = false;
  uint32_t key_busy = 0, an_reads = 2, write16_reads = 1;
  int64_t ri_override = -1;
  std::vector<std::pair<uint32_t, uint32_t>> history;
  std::vector<std::string> violations;

  uint64_t length() const override { return length_; }

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const uint32_t word = static_cast<uint32_t>(offset / 4);
    if (bytes != 4 || offset % 4) violations.push_back("unaligned read");
    uint32_t value = get(word);
    if (word == k_.key_ctrl) {
      if (pkey_loaded_) value |= 1u << 6;
      if (write16_left_ > 0 || write16_stuck) {
        value |= 1u << 4;
        if (write16_left_ > 0) --write16_left_;
      } else {
        value &= ~(1u << 4);
      }
      return value;
    }
    if (word == k_.key_debug0) return key_busy;
    for (const Column& c : columns_) {
      if (word == c.ctrl) {
        if (an_pending_ > 0 && --an_pending_ == 0) flags_ |= an_result_;
        return value | flags_;
      }
      if (word == c.ri) return ri_override >= 0 ? static_cast<uint32_t>(ri_override) : ri_;
    }
    return value;
  }

  void write(uint64_t offset, uint8_t bytes, uint64_t value64) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const uint32_t word = static_cast<uint32_t>(offset / 4);
    const uint32_t value = static_cast<uint32_t>(value64);
    if (bytes != 4 || offset % 4) violations.push_back("unaligned write");
    history.emplace_back(word, value);
    if (word == k_.key_ctrl) {
      if (value & (1u << 5)) {   // a reload starts the key load again
        pkey_loaded_ = !pkey_stuck;
        loaded.clear();
        autoinc.clear();
      }
      if (value & (1u << 4)) {
        for (uint32_t i = 0; i < 4; ++i) loaded.push_back(get(k_.key0 + i));
        autoinc.push_back((value & 2) != 0);
        write16_left_ = write16_reads;
      }
      regs_[word] = value & ~(1u << 4);
      return;
    }
    regs_[word] = value;
    for (const Column& c : columns_) {
      if (word == c.ctrl) {
        const bool run = value & 1;
        if (run && !running_) {
          running_ = true;
          regs_[c.an_msb] = static_cast<uint32_t>(an >> 32);
          regs_[c.an_lsb] = static_cast<uint32_t>(an);
          regs_[c.aksv_msb] = static_cast<uint32_t>(aksv >> 32);
          regs_[c.aksv_lsb] = static_cast<uint32_t>(aksv);
          an_result_ = loaded == expected_keys ? (1u << 8) : (1u << 13);
          an_pending_ = never_an ? 0 : an_reads;
        }
        if (!run) {
          running_ = false;
          flags_ = 0;
          an_pending_ = 0;
        }
      }
      if (word == c.bksv_msb) {
        const uint64_t bksv = (uint64_t{value & 0xff} << 32) | get(c.bksv_lsb);
        bksv_written = bksv;
        repeater_bit = (value >> 31) != 0;
        if (bksv != 0) {
          ri_ = hdcp_test_ri(aksv, bksv, an);
          if (!r0_stuck) flags_ |= 1u << 9;
        }
      }
      if (c.cksv_msb != 0 && word == c.cksv_msb) {
        if ((get(c.cmode) & 3) == 2) {
          regs_[c.mprime_msb] = static_cast<uint32_t>(m0 >> 32);
          regs_[c.mprime_lsb] = static_cast<uint32_t>(m0);
          flags_ |= 1u << 11;
        } else if ((get(c.cmode) & 3) == 1) {
          regs_[c.sprime_msb] = sprime_msb;
          regs_[c.sprime_lsb2] = sprime_lsb2;
          regs_[c.sprime_lsb1] = sprime_lsb1;
          regs_[c.cs_msb] = static_cast<uint32_t>(cs >> 32);
          regs_[c.cs_lsb] = static_cast<uint32_t>(cs);
          regs_[c.dksv_msb] = static_cast<uint32_t>(dksv >> 32);
          regs_[c.dksv_lsb] = static_cast<uint32_t>(dksv);
          flags_ |= 1u << 10;
        }
      }
    }
  }

  uint32_t reg(uint32_t word) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return get(word);
  }
  // The last value written to `word`, or -1.
  int64_t last_write(uint32_t word) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    for (auto it = history.rbegin(); it != history.rend(); ++it)
      if (it->first == word) return it->second;
    return -1;
  }
  uint32_t write_count(uint32_t word) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    uint32_t n = 0;
    for (const auto& w : history) n += w.first == word;
    return n;
  }
  uint64_t bksv_written = 0;
  bool repeater_bit = false;

 private:
  uint32_t get(uint32_t word) const {
    const auto found = regs_.find(word);
    return found == regs_.end() ? 0 : found->second;
  }
  std::vector<Column> columns_;
  Keys k_;
  uint64_t length_;
  std::recursive_mutex mutex_;
  std::map<uint32_t, uint32_t> regs_;
  bool pkey_loaded_ = false, running_ = false;
  uint32_t write16_left_ = 0, an_pending_ = 0, an_result_ = 0, flags_ = 0, ri_ = 0;
};

class FakeHdcpReceiver final : public hardware::II2cBus, public hardware::IDpcdAux {
 public:
  explicit FakeHdcpReceiver(FakeDriverTime* time) : time_(time) {}

  uint64_t bksv = 0x3333333333ull;   // 20 bits
  uint8_t bcaps = 0x00;              // HDMI BCAPS; DP Bcaps is dp_bcaps
  uint8_t dp_bcaps = 0x01;
  uint8_t dp_bstatus = 0x00;
  uint16_t bstatus = 0;
  std::vector<uint8_t> fifo;
  uint8_t vprime[20] = {};
  bool nack = false, ri_wrong = false;
  uint64_t ready_after_us = 0;
  // What the transmitter wrote.
  uint64_t aksv_seen = 0, an_seen = 0;
  int ainfo = -1;
  uint32_t aksv_writes = 0, bcaps_reads = 0;
  uint64_t aksv_time = 0;
  std::vector<std::string> violations;

  bool transfer(ArrayView<Message> messages) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    if (nack) return false;
    if (messages.size() == 0 || messages.size() > 2) {
      violations.push_back("message count");
      return false;
    }
    for (const Message& m : messages) {
      if (m.address != 0x3a) {
        violations.push_back("DDC address");
        return false;
      }
    }
    const Message& first = messages[0];
    if (first.read || first.data.size() == 0) {
      violations.push_back("no offset");
      return false;
    }
    const uint32_t offset = first.data[0];
    if (messages.size() == 1) {
      for (uint64_t i = 1; i < first.data.size(); ++i) hdmi_write(offset + static_cast<uint32_t>(i) - 1, first.data[i]);
      if (offset == 0x10) aksv_written();
      return true;
    }
    const Message& second = messages[1];
    if (!second.read) {
      violations.push_back("second message is not a read");
      return false;
    }
    for (uint64_t i = 0; i < second.data.size(); ++i) second.data[i] = hdmi_read(offset, static_cast<uint32_t>(i));
    return true;
  }

  bool dpcd_read(uint32_t address, ByteView out) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    if (nack) return false;
    for (uint64_t i = 0; i < out.size(); ++i) {
      const uint32_t a = address + static_cast<uint32_t>(i);
      uint8_t v = 0;
      if (a >= 0x68000 && a < 0x68005) v = static_cast<uint8_t>(bksv >> (8 * (a - 0x68000)));
      else if (a == 0x68005 || a == 0x68006) v = static_cast<uint8_t>(r0_ >> (8 * (a - 0x68005)));
      else if (a == 0x68028) v = dp_bcaps;
      else if (a == 0x68029) v = dp_bstatus;
      out[i] = v;
    }
    return true;
  }
  bool dpcd_write(uint32_t address, ConstByteView data) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    if (nack) return false;
    if (address == 0x6800c && data.size() == 8) {
      an_seen = 0;
      for (uint64_t i = 8; i-- > 0;) an_seen = an_seen << 8 | data[i];
      return true;
    }
    if (address == 0x68007 && data.size() == 5) {
      aksv_seen = 0;
      for (uint64_t i = 5; i-- > 0;) aksv_seen = aksv_seen << 8 | data[i];
      aksv_written();
      return true;
    }
    violations.push_back("unexpected DPCD write");
    return false;
  }
  uint32_t r0() const { return r0_; }

 private:
  void hdmi_write(uint32_t offset, uint8_t value) {
    if (offset == 0x15) ainfo = value;
    else if (offset >= 0x18 && offset < 0x20) an_bytes_[offset - 0x18] = value;
    else if (offset >= 0x10 && offset < 0x15) aksv_bytes_[offset - 0x10] = value;
    else violations.push_back("unexpected DDC write");
  }
  uint8_t hdmi_read(uint32_t offset, uint32_t index) {
    if (offset == 0x43) return index < fifo.size() ? fifo[index] : 0;
    const uint32_t o = offset + index;
    if (o < 5) return static_cast<uint8_t>(bksv >> (8 * o));
    if (o == 0x08 || o == 0x09) return static_cast<uint8_t>(r0_ >> (8 * (o - 0x08)));
    if (o >= 0x20 && o < 0x34) return vprime[o - 0x20];
    if (o == 0x40) {
      ++bcaps_reads;
      const bool ready = aksv_writes > 0 && time_->now_us() - aksv_time >= ready_after_us;
      return static_cast<uint8_t>((bcaps & ~0x20) | (ready && (bcaps & 0x40) ? 0x20 : 0));
    }
    if (o == 0x41) return static_cast<uint8_t>(bstatus);
    if (o == 0x42) return static_cast<uint8_t>(bstatus >> 8);
    return 0;
  }
  void aksv_written() {
    if (aksv_bytes_set()) {
      aksv_seen = 0;
      for (uint32_t i = 5; i-- > 0;) aksv_seen = aksv_seen << 8 | aksv_bytes_[i];
      an_seen = 0;
      for (uint32_t i = 8; i-- > 0;) an_seen = an_seen << 8 | an_bytes_[i];
    }
    ++aksv_writes;
    aksv_time = time_->now_us();
    r0_ = ri_wrong ? 0x1234 : hdcp_test_ri(aksv_seen, bksv, an_seen);
  }
  bool aksv_bytes_set() const {
    for (const uint8_t b : aksv_bytes_)
      if (b) return true;
    return false;
  }
  FakeDriverTime* time_;
  std::recursive_mutex mutex_;
  uint8_t an_bytes_[8] = {}, aksv_bytes_[5] = {};
  uint32_t r0_ = 0;
};

}  // namespace drivertest
