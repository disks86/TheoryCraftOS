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

// The device side of QAIC_SSR, channels 6/7 (docs/Hardware/Qualcomm/CloudAi100.md 15.4), on top of the MHI model: it sends SSR events and dump
// offers when the test asks, records every host message and checks it against 15.4, and answers MEMORY_READ from a memory map and
// DEBUG_TRANSFER_DONE with `done_ret`.
//
// Assumptions of this model:
// - Messages to the host wait until a receive buffer is posted on channel 7 (in order); a message longer than the buffer is cut (the MHI model
//   reports an overflow).
// - Every host message has the 12-byte header {cmd, len (the whole message), dbc_id}: SSR_EVENT_RSP, DEBUG_TRANSFER_INFO_RSP and
//   DEBUG_TRANSFER_DONE are 16 bytes, MEMORY_READ 32.
// - MEMORY_READ is answered with MEMORY_READ_RSP {cmd 8, len = 16 + data, dbc, resv, data} from `memory` (a read outside it is a violation and
//   gets no answer). `read_override[n]` replaces the nth answer (to break a rule; empty: no answer).
#pragma once
#include <stdint.h>
#include <string.h>
#include <deque>
#include <map>
#include <string>
#include <vector>
#include "FakeQcomAicMhi.hpp"

namespace drivertest {

class FakeQcomAicSsr {
 public:
  static constexpr uint32_t kUp = 6, kDown = 7;
  using Bytes = std::vector<uint8_t>;
  struct Read {
    uint32_t dbc;
    uint64_t address, bytes;
  };

  std::map<uint64_t, Bytes> memory;
  std::map<uint32_t, Bytes> read_override;
  uint32_t done_ret = 0;
  std::vector<Bytes> host_messages;
  std::vector<Read> reads;
  std::vector<uint32_t> event_answers;      // `event` of every SSR_EVENT_RSP
  std::vector<uint32_t> info_answers;       // `ret` of every DEBUG_TRANSFER_INFO_RSP
  uint32_t done_requests = 0;
  std::vector<std::string> violations;

  explicit FakeQcomAicSsr(FakeQcomAicMhi& mhi) : mhi_(mhi) {
    mhi_.on_message = [this](uint32_t channel, const Bytes& m) {
      if (channel == kUp) host(m);
    };
    mhi_.on_posted = [this](uint32_t channel) {
      if (channel == kDown) flush();
    };
  }

  static void put32(Bytes& m, uint32_t v) {
    for (int i = 0; i < 4; ++i) m.push_back(static_cast<uint8_t>(v >> (8 * i)));
  }
  static void put64(Bytes& m, uint64_t v) {
    for (int i = 0; i < 8; ++i) m.push_back(static_cast<uint8_t>(v >> (8 * i)));
  }
  static uint32_t word(const Bytes& m, size_t at) {
    uint32_t v = 0;
    if (at + 4 <= m.size()) memcpy(&v, m.data() + at, 4);
    return v;
  }
  static uint64_t qword(const Bytes& m, size_t at) { return word(m, at) | (uint64_t{word(m, at + 4)} << 32); }

  static Bytes event(uint32_t dbc, uint32_t value) {
    Bytes m;
    for (uint32_t w : {0x100u, 16u, dbc, value}) put32(m, w);
    return m;
  }
  static Bytes offer(uint32_t dbc, uint64_t table, uint64_t bytes) {
    Bytes m;
    for (uint32_t w : {0x001u, 32u, dbc, 0u}) put32(m, w);
    put64(m, table);
    put64(m, bytes);
    return m;
  }
  static Bytes table_entry(uint64_t base, uint64_t bytes, const char* description, const char* file) {
    Bytes e;
    put64(e, 0);
    put64(e, base);
    put64(e, bytes);
    Bytes d(20, 0), f(20, 0);
    memcpy(d.data(), description, strnlen(description, 20));
    memcpy(f.data(), file, strnlen(file, 20));
    e.insert(e.end(), d.begin(), d.end());
    e.insert(e.end(), f.begin(), f.end());
    return e;
  }

  void send(const Bytes& m) {
    outbox_.push_back(m);
    flush();
  }
  size_t waiting() const { return outbox_.size(); }

 private:
  void flush() {
    while (!outbox_.empty() && !mhi_.channels[kDown].posted.empty()) {
      const Bytes m = outbox_.front();
      outbox_.pop_front();
      (void)mhi_.send(kDown, m);
    }
  }
  void host(const Bytes& m) {
    host_messages.push_back(m);
    const uint32_t cmd = word(m, 0), len = word(m, 4), dbc = word(m, 8);
    if (len != m.size()) violations.push_back("host message length field " + std::to_string(len) + " for " + std::to_string(m.size()) + " bytes");
    if (dbc >= 16) violations.push_back("host message for DBC " + std::to_string(dbc));
    switch (cmd) {
      case 0x200:
        if (m.size() != 16) violations.push_back("SSR_EVENT_RSP not 16 bytes");
        event_answers.push_back(word(m, 12));
        break;
      case 0x002:
        if (m.size() != 16) violations.push_back("DEBUG_TRANSFER_INFO_RSP not 16 bytes");
        info_answers.push_back(word(m, 12));
        break;
      case 0x004: {
        if (m.size() != 32) violations.push_back("MEMORY_READ not 32 bytes");
        if (word(m, 12) != 0) violations.push_back("MEMORY_READ resv not 0");
        const uint64_t address = qword(m, 16), bytes = qword(m, 24);
        const uint32_t n = static_cast<uint32_t>(reads.size());
        reads.push_back(Read{dbc, address, bytes});
        if (bytes == 0 || bytes > 65536 - 16) violations.push_back("MEMORY_READ of " + std::to_string(bytes) + " bytes");
        auto o = read_override.find(n);
        if (o != read_override.end()) {
          if (!o->second.empty()) send(o->second);   // empty: no answer at all
          break;
        }
        Bytes data;
        if (!read(address, bytes, &data)) {
          violations.push_back("MEMORY_READ outside the device memory");
          break;
        }
        Bytes r;
        for (uint32_t w : {0x008u, static_cast<uint32_t>(16 + data.size()), dbc, 0u}) put32(r, w);
        r.insert(r.end(), data.begin(), data.end());
        send(r);
        break;
      }
      case 0x010: {
        if (m.size() != 16) violations.push_back("DEBUG_TRANSFER_DONE not 16 bytes");
        ++done_requests;
        Bytes r;
        for (uint32_t w : {0x020u, 16u, dbc, done_ret}) put32(r, w);
        send(r);
        break;
      }
      default: violations.push_back("unknown host command " + std::to_string(cmd));
    }
  }
  bool read(uint64_t address, uint64_t bytes, Bytes* out) const {
    for (const auto& [base, data] : memory) {
      if (address >= base && address - base <= data.size() && bytes <= data.size() - (address - base)) {
        out->assign(data.begin() + static_cast<long>(address - base), data.begin() + static_cast<long>(address - base + bytes));
        return true;
      }
    }
    return false;
  }

  FakeQcomAicMhi& mhi_;
  std::deque<Bytes> outbox_;
};

}  // namespace drivertest
