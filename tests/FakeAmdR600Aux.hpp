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

// A made-up DisplayPort sink behind the R600/R700 AUX transport (docs/Hardware/AMD/R600R700.md 12.12): it decodes each request as the
// ProcessAuxChannelTransaction table receives it (the request header amd_atom::aux_request_header builds: address bytes, request << 4 |
// address 19:16, size - 1 | transmit size << 4, then a write's payload), answers native
// DPCD reads and writes from its own DPCD memory, and I2C over AUX at 0x50 (the EDID, with the 0x30 segment pointer) and nothing else
// (an I2C NACK). The link status (0x202 to 0x204) is what the test sets; a training pattern written to 0x102 makes it good when the sink
// is `trainable` and bad when it is not, so training passes or fails as the test decides. A sink that is not there answers with the timeout status. Every request is recorded with its channel and hot-plug id.
#pragma once
#include <stdint.h>
#include <mutex>
#include <utility>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Dp.hpp"

namespace amdr600test {

class FakeAmdR600DpSink final : public hardware::amd_r600::IAmdR600AuxTransport {
 public:
  struct Request {
    uint8_t channel, hpd, request;
    uint32_t address;
    std::vector<uint8_t> data;   // a write's payload
    uint32_t size;               // the message size (0: address only)
  };

  std::vector<uint8_t> dpcd = std::vector<uint8_t>(0x3000, 0);
  std::vector<uint8_t> edid;
  bool present = true;           // false: every request times out
  bool trainable = true;         // a training pattern brings the link up
  bool transport_fails = false;  // the table does not run
  uint8_t status_override = 0;   // non-zero: the reply status of every request (2 or 3: an I/O error)
  std::vector<Request> requests;

  FakeAmdR600DpSink() {
    // DPCD 1.1, HBR (0x0A), 4 lanes with enhanced framing, 0.5 % downspread, 8b/10b; the training passes (lanes 0 to 3 CR, EQ and symbol
    // lock, inter-lane align).
    dpcd[0x000] = 0x11;
    dpcd[0x001] = 0x0A;
    dpcd[0x002] = 0x84;
    dpcd[0x003] = 0x01;
    dpcd[0x006] = 0x01;
    link_ok(true);
  }

  void link_ok(bool ok) {
    std::lock_guard<std::mutex> g(lock_);
    set_link(ok);
  }

  uint32_t writes_to(uint32_t address) const {
    std::lock_guard<std::mutex> g(lock_);
    uint32_t n = 0;
    for (const Request& r : requests) n += (r.request & 0xC) == 0x8 && (r.request & 1) == 0 && r.address == address;
    return n;
  }
  size_t count() const {
    std::lock_guard<std::mutex> g(lock_);
    return requests.size();
  }

  bool transact(const hardware::amd_atom::AtomAuxTransaction& t, ByteView reply_data,
                hardware::amd_r600::AmdR600AuxReply* reply) override {
    std::lock_guard<std::mutex> g(lock_);
    if (transport_fails) return false;
    // Decode the bytes the table would see, so that the framing is what the sink answers to.
    hardware::amd_atom::AtomAuxHeader header;
    if (hardware::amd_atom::aux_request_header(t, &header) != hardware::amd_atom::AtomError::None) return false;
    const uint8_t* request = header.bytes;
    const uint8_t channel = t.channel_id, hpd = t.hpd_pin;
    const uint32_t address = request[0] | uint32_t{request[1]} << 8 | uint32_t{request[2] & 0xFu} << 16;
    const uint8_t code = request[2] >> 4;
    const uint32_t length = request[3] >> 4;
    const uint32_t size = length == 3 ? 0 : (request[3] & 0xFu) + 1;
    Request r{channel, hpd, code, address, {}, size};
    const bool write = (code & 1) == 0 && code != 0x2;
    if (write) {
      for (uint64_t i = 0; i < t.payload.size(); ++i) r.data.push_back(t.payload[i]);
    }
    requests.push_back(r);
    reply->length = 0;
    if (!present) {
      reply->status = hardware::amd_r600::aux::kStatusTimeout;
      return true;
    }
    if (status_override != 0) {
      reply->status = status_override;
      return true;
    }
    reply->status = 0;   // ACK
    const bool native = (code & 0x8) != 0;
    if (native) {
      if (write) {
        for (size_t i = 0; i < r.data.size() && address + i < dpcd.size(); ++i) dpcd[address + i] = r.data[i];
        if (address == 0x102 && !r.data.empty() && (r.data[0] & 0x3) != 0) set_link(trainable);
        return true;
      }
      for (uint32_t i = 0; i < size && i < reply_data.size(); ++i) reply_data[i] = address + i < dpcd.size() ? dpcd[address + i] : 0;
      reply->length = static_cast<uint8_t>(size);
      return true;
    }
    // I2C over AUX.
    if (address != 0x50 && address != 0x30) {
      reply->status = 0x40;   // I2C NACK
      return true;
    }
    if (size == 0) return true;   // address only (start / stop)
    if (write) {
      if (address == 0x30) segment_ = r.data.empty() ? 0 : r.data[0];
      else if (!r.data.empty()) pointer_ = r.data[0];
      return true;
    }
    if (address == 0x30) {
      reply->status = 0x40;
      return true;
    }
    for (uint32_t i = 0; i < size && i < reply_data.size(); ++i) {
      const uint32_t at = uint32_t{segment_} * 256 + pointer_ + i;
      reply_data[i] = at < edid.size() ? edid[at] : 0xFF;
    }
    pointer_ = static_cast<uint8_t>(pointer_ + size);
    reply->length = static_cast<uint8_t>(size);
    return true;
  }

 private:
  void set_link(bool ok) {
    dpcd[0x202] = ok ? 0x77 : 0x00;
    dpcd[0x203] = ok ? 0x77 : 0x00;
    dpcd[0x204] = ok ? 0x01 : 0x00;
  }

  mutable std::mutex lock_;
  uint8_t pointer_ = 0, segment_ = 0;
};

}  // namespace amdr600test
