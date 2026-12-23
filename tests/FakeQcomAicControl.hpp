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

// A model of the QSM's side of the NNC control channel (docs/Hardware/Qualcomm/CloudAi100.md 10.2.1-10.2.9) on top of the MHI model: it takes
// each request message on channel 10 (the MHI model joins a CHAIN into one message), checks its header, sequence numbers and CRC against 10.2,
// and answers on channel 11 with a response of the same sequence number. Written from the document, not from the driver.
//
// Assumptions of this model:
// - CRC (10.2.3): a request whose crc32 field is nonzero must match; when `uses_crc` is set every request after the first STATUS must carry one,
//   and every response carries one. Without `uses_crc` responses carry 0.
// - STATUS_TO_DEV is answered with STATUS_FROM_DEV {major, minor, status, flags (bit 0 = uses_crc)}; TERMINATE_TO_DEV with TERMINATE_FROM_DEV
//   status 0; PASSTHROUGH_TO_DEV is echoed back as PASSTHROUGH_FROM_DEV with the same payload; anything else gets no transaction back.
// - Sequence numbers: the host's counter, incremented for every request (10.2.1): the model checks each is above the last one it saw (a request
//   the host could not queue still used its number).
// - A response is sent when a receive buffer is posted (the device waits for one), in order.
#pragma once
#include <stdint.h>
#include <string.h>
#include <deque>
#include <functional>
#include <string>
#include <vector>
#include "FakeQcomAicMhi.hpp"

namespace drivertest {

class FakeQcomAicControl {
 public:
  static constexpr uint32_t kUp = 10, kDown = 11, kMagic = 0x43494151;
  using Bytes = std::vector<uint8_t>;

  // --- switches
  bool uses_crc = true;
  uint16_t major = 5, minor = 0;
  uint32_t status_value = 0;
  bool silent = false;                 // receive requests but never answer
  bool corrupt_crc = false;            // answer with a wrong CRC
  bool bad_magic = false;
  int32_t sequence_skew = 0;           // answer with the request's sequence number plus this
  uint32_t pad_response_to = 0;        // make the response at least this long (a passthrough of filler): above 4096 overflows the host buffer
  std::function<Bytes(const Bytes& request)> responder;   // replaces the built-in answers when set (the transactions of the response)

  // --- what happened
  std::vector<Bytes> requests;
  std::vector<std::string> violations;
  uint32_t last_sequence = 0;
  bool seen_any = false;
  bool crc_announced = false;          // a STATUS response told the host that CRC is in use

  explicit FakeQcomAicControl(FakeQcomAicMhi& mhi) : mhi_(mhi) {
    mhi_.on_message = [this](uint32_t channel, const Bytes& m) {
      if (channel == kUp) request(m);
    };
    mhi_.on_posted = [this](uint32_t channel) {
      if (channel == kDown) flush();
    };
  }

  static uint32_t word(const Bytes& m, size_t at) {
    uint32_t v = 0;
    if (at + 4 <= m.size()) memcpy(&v, m.data() + at, 4);
    return v;
  }
  static void put32(Bytes& m, uint32_t v) {
    for (int i = 0; i < 4; ++i) m.push_back(static_cast<uint8_t>(v >> (8 * i)));
  }
  static void put64(Bytes& m, uint64_t v) {
    put32(m, static_cast<uint32_t>(v));
    put32(m, static_cast<uint32_t>(v >> 32));
  }
  static uint32_t crc(const Bytes& m) {
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < m.size(); ++i) {
      c ^= i < 4 ? 0 : m[i];
      for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
    }
    return ~c;
  }
  // A whole response message around `transactions` (count given separately, so a test can make a bad one).
  Bytes message(uint32_t sequence, const Bytes& transactions, uint32_t count) const {
    Bytes m;
    put32(m, 0);
    put32(m, bad_magic ? 0x12345678u : kMagic);
    put32(m, sequence);
    put32(m, static_cast<uint32_t>(32 + transactions.size()));
    put32(m, count);
    put32(m, 0);
    put32(m, 0xffffffffu);
    put32(m, 0);
    m.insert(m.end(), transactions.begin(), transactions.end());
    if (uses_crc) {
      uint32_t c = crc(m) ^ (corrupt_crc ? 1u : 0u);
      memcpy(m.data(), &c, 4);
    }
    return m;
  }
  static uint32_t count_of(const Bytes& transactions) {
    uint32_t n = 0;
    for (size_t at = 0; at + 8 <= transactions.size(); at += word(transactions, at + 4) < 8 ? transactions.size() : word(transactions, at + 4)) ++n;
    return n;
  }
  // Sends a message the host did not ask for (an orphan), e.g. a late deactivate.
  void send_unsolicited(uint32_t sequence, const Bytes& transactions) { queue_out(message(sequence, transactions, count_of(transactions))); }
  static Bytes deactivate(uint32_t status, uint32_t dbc) {
    Bytes t;
    for (uint32_t w : {11u, 16u, status, dbc}) put32(t, w);
    return t;
  }
  size_t waiting_responses() const { return outbox_.size(); }

 private:
  void request(const Bytes& m) {
    requests.push_back(m);
    const uint32_t c = word(m, 0), magic = word(m, 4), sequence = word(m, 8), length = word(m, 12), count = word(m, 16);
    if (magic != kMagic) violations.push_back("request with a bad magic");
    if (length != m.size()) violations.push_back("request length " + std::to_string(length) + " differs from the message size " + std::to_string(m.size()));
    if (m.size() > 65536) violations.push_back("request above 64 KiB");
    if (word(m, 28) != 0) violations.push_back("header padding not zero");
    if (seen_any && (sequence == last_sequence || sequence - last_sequence > 0x8000'0000u)) violations.push_back("sequence number did not advance");
    seen_any = true;
    last_sequence = sequence;
    if (c != 0 && c != crc(m)) violations.push_back("request CRC wrong");
    if (uses_crc && crc_announced && c == 0) violations.push_back("request without CRC after the device asked for CRC");
    if (!uses_crc && crc_announced && c != 0) violations.push_back("request with a CRC after the device turned CRC off");
    // Walk the transactions.
    Bytes out;
    size_t at = 32;
    uint32_t walked = 0;
    while (at + 8 <= m.size() && walked < count) {
      const uint32_t type = word(m, at), tlen = word(m, at + 4);
      if (tlen < 8 || at + tlen > m.size()) {
        violations.push_back("transaction outside the message");
        break;
      }
      if (at % 8 != 0) violations.push_back("transaction not 8-byte aligned");
      if (type == 15) {   // STATUS_TO_DEV
        put32(out, 14);
        put32(out, 24);
        put32(out, major | (uint32_t{minor} << 16));
        put32(out, status_value);
        put64(out, uses_crc ? 1 : 0);
        crc_announced = true;
      } else if (type == 17) {   // TERMINATE_TO_DEV
        if (tlen != 16) violations.push_back("TERMINATE_TO_DEV length");
        for (uint32_t w : {16u, 16u, 0u, 0u}) put32(out, w);
      } else if (type == 4) {   // PASSTHROUGH_TO_DEV: echoed
        put32(out, 3);
        put32(out, tlen);
        out.insert(out.end(), m.begin() + static_cast<long>(at + 8), m.begin() + static_cast<long>(at + tlen));
      }
      at += tlen;
      ++walked;
    }
    if (walked != count || at != m.size()) violations.push_back("transactions do not fill the message");
    if (silent) return;
    if (responder) out = responder(m);
    if (pad_response_to > 32 + out.size()) {
      const uint32_t filler = static_cast<uint32_t>((pad_response_to - 32 - out.size() + 7) / 8 * 8);
      put32(out, 3);
      put32(out, filler < 8 ? 8 : filler);
      out.resize(out.size() + (filler < 8 ? 0 : filler - 8), 0);
    }
    queue_out(message(sequence + static_cast<uint32_t>(sequence_skew), out, count_of(out)));
  }
  void queue_out(const Bytes& m) {
    outbox_.push_back(m);
    flush();
  }
  void flush() {
    while (!outbox_.empty() && !mhi_.channels[kDown].posted.empty()) {
      const Bytes m = outbox_.front();
      outbox_.pop_front();
      (void)mhi_.send(kDown, m);
    }
  }

  FakeQcomAicMhi& mhi_;
  std::deque<Bytes> outbox_;
};

}  // namespace drivertest
