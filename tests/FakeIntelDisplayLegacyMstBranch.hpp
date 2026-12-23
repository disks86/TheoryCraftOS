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

// A DisplayPort MST branch device (a hub) as DPCD, for the MST tests of the Intel legacy display (DisplayLegacy.md 12.24): the link
// below 0x1000 is a FakeDpSink (capabilities and the training model); this model adds MSTM_CAP/MSTM_CTRL, the payload table
// (0x1C0-0x1C2) with its update status (0x2C0), and the sideband message layer: DOWN_REQ at 0x1000, DOWN_REP at 0x1400 with
// DOWN_REP_MSG_RDY in ESI0 (0x2003), LINK_ADDRESS and ALLOCATE_PAYLOAD.
//
// Assumptions of this model (from the DisplayPort 1.2 standard as the unit's status file records it, written without the driver's code):
//   - Sideband transactions: header byte 0 LCT 7:4 / LCR 3:0, LCT/2 RAD bytes, then broadcast 7 / path 6 / body length 5:0, then SOMT 7 /
//     EOMT 6 / sequence 4 / CRC4 3:0 over every header nibble before it (x^4 + x + 1); each body chunk ends with a CRC8 of its bytes
//     (x^8 + x^7 + x^6 + x^4 + x^2 + 1). The CRCs here are computed with the direct (shift register) form, the driver uses the
//     augmented-division form; they agree only if both follow the standard.
//   - A reply carries the request's sequence number and is split into transactions of at most 48 bytes.
//   - The payload table holds entries back to back from slot 1; an entry written with zero slots is deleted and the later ones move
//     down; VC id 0 / start 0 / 63 slots clears the table. Any table write sets "table updated"; writing bit 0 of 0x2C0 clears bits 0
//     and 1. "ACT handled" is set when the source sends an ACT (act()) after an update.
//   - ALLOCATE_PAYLOAD to an output port with a plugged peer is acknowledged with the requested PBN; PBN 0 frees the VC id.
//   - REMOTE_I2C_READ (0x22): body port 7:4 / write count 1:0, per write address, length, bytes and a no-stop/delay byte, then the read
//     address and length. The monitor behind a port (`edids`) answers at 0x50 with an offset pointer (a write to 0x50) and the E-DDC
//     segment pointer (a write to 0x30); the ACK carries port, count and the bytes (0xFF past the EDID's end). A port without a
//     monitor, or a read of another address, is answered with a NAK.
// Switches: not_mst, table_never_updates, act_never_handled, nak_allocate, no_reply, corrupt_reply, wrong_reply_vcpi, i2c_wrong_port,
// i2c_short.
#pragma once
#include <stdint.h>
#include <map>
#include <string>
#include <vector>
#include "FakeIntelDisplayLegacyDpSink.hpp"

namespace intel_display_legacy_test {

class FakeMstBranch final : public hardware::IDpcdAux {
 public:
  struct Port {
    uint8_t number;
    bool input;
    uint8_t peer;     // 0 none, 1 source, 2 branch, 3 SST sink
    bool plugged;
  };
  struct Entry {
    uint8_t vcpi;
    uint8_t start;
    uint8_t slots;
  };

  FakeMstBranch() {
    link.set_caps(0x12, 0x14, 4, true, true);
    ports = {{0, true, 1, true}, {1, false, 3, true}, {2, false, 3, true}, {3, false, 0, false}, {8, false, 3, true}};
  }

  FakeDpSink link;
  std::vector<Port> ports;
  bool not_mst = false;
  bool table_never_updates = false;
  bool act_never_handled = false;
  bool nak_allocate = false;
  bool no_reply = false;
  bool corrupt_reply = false;
  bool wrong_reply_vcpi = false;
  bool i2c_wrong_port = false;   // REMOTE_I2C_READ replies name another port
  bool i2c_short = false;        // REMOTE_I2C_READ replies carry one byte less than asked
  std::map<uint8_t, std::vector<uint8_t>> edids;   // the EDID of the monitor behind each output port

  // The source sent an ACT (the register model calls this when DP_TP_STATUS reports ACT sent).
  void act() {
    ++acts_;
    log.push_back("act");
    if (!act_never_handled && (status_ & 1)) status_ |= 2;
  }

  bool dpcd_read(uint32_t address, ByteView out) override {
    for (uint64_t i = 0; i < out.size(); ++i) {
      uint8_t v = 0;
      if (!read_byte(address + static_cast<uint32_t>(i), &v)) return false;
      out[i] = v;
    }
    return true;
  }

  bool dpcd_write(uint32_t address, ConstByteView data) override {
    if (address < 0x1000 && address != 0x111 && !(address >= 0x1C0 && address <= 0x1C2) && address != 0x2C0) {
      return link.dpcd_write(address, data);
    }
    for (uint64_t i = 0; i < data.size(); ++i) write_byte(address + static_cast<uint32_t>(i), data[i]);
    return true;
  }

  uint8_t mstm_ctrl() const { return mstm_ctrl_; }
  const std::vector<Entry>& table() const { return table_; }
  const std::map<uint8_t, uint16_t>& allocations() const { return allocations_; }
  int acts() const { return acts_; }
  int requests() const { return requests_; }
  std::vector<std::string> log;   // "table v s n", "act", "alloc p v pbn", "link_address", "i2c p segment offset n"

  // Independent CRCs (direct form).
  static uint8_t crc4(const std::vector<uint8_t>& nibbles) {
    uint8_t crc = 0;
    for (uint8_t nib : nibbles) {
      for (int b = 3; b >= 0; --b) {
        const uint8_t in = (nib >> b) & 1;
        const uint8_t top = ((crc >> 3) & 1) ^ in;
        crc = static_cast<uint8_t>((crc << 1) & 0xF);
        if (top) crc ^= 0x3;
      }
    }
    return crc;
  }
  static uint8_t crc8(const std::vector<uint8_t>& bytes) {
    uint8_t crc = 0;
    for (uint8_t byte : bytes) {
      for (int b = 7; b >= 0; --b) {
        const uint8_t top = static_cast<uint8_t>(((crc >> 7) & 1) ^ ((byte >> b) & 1));
        crc = static_cast<uint8_t>(crc << 1);
        if (top) crc ^= 0xD5;
      }
    }
    return crc;
  }
  // A transaction for the first branch (LCT 1): header and one chunk with its CRC.
  static std::vector<uint8_t> transaction(const std::vector<uint8_t>& body, bool somt, bool eomt, uint8_t seq) {
    std::vector<uint8_t> t = {0x10, static_cast<uint8_t>(body.size() + 1), static_cast<uint8_t>((somt ? 0x80 : 0) | (eomt ? 0x40 : 0) | seq << 4)};
    t[2] |= crc4({1, 0, static_cast<uint8_t>(t[1] >> 4), static_cast<uint8_t>(t[1] & 0xF), static_cast<uint8_t>(t[2] >> 4)});
    t.insert(t.end(), body.begin(), body.end());
    t.push_back(crc8(body));
    return t;
  }

 private:
  bool read_byte(uint32_t address, uint8_t* v) {
    if (address == 0x021) return *v = not_mst ? 0 : 1, true;
    if (address == 0x111) return *v = mstm_ctrl_, true;
    if (address == 0x2C0) return *v = status_, true;
    if (address == 0x2003) return *v = esi_, true;
    if (address >= 0x1400 && address < 0x1600) return *v = reply_window_[address - 0x1400], true;
    if (address >= 0x1C0 && address <= 0x1C2) return *v = entry_[address - 0x1C0], true;
    if (address < 0x1000) {
      uint8_t b = 0;
      if (!link.dpcd_read(address, ByteView(&b, 1))) return false;
      *v = b;
      return true;
    }
    return false;
  }

  void write_byte(uint32_t address, uint8_t v) {
    if (address == 0x111) {
      mstm_ctrl_ = v;
    } else if (address == 0x2C0) {
      if (v & 1) status_ = 0;
    } else if (address >= 0x1C0 && address <= 0x1C2) {
      entry_[address - 0x1C0] = v;
      if (address == 0x1C2) apply_entry();
    } else if (address == 0x2003) {
      if (v & 0x10) {
        esi_ &= static_cast<uint8_t>(~0x10);
        load_next_chunk();
      }
    } else if (address >= 0x1000 && address < 0x1200) {
      request_.push_back(v);
      try_request();
    }
  }

  void apply_entry() {
    const uint8_t vcpi = entry_[0], start = entry_[1], slots = entry_[2];
    log.push_back("table " + std::to_string(vcpi) + " " + std::to_string(start) + " " + std::to_string(slots));
    if (vcpi == 0 && start == 0 && slots == 0x3F) {
      table_.clear();
    } else if (slots == 0) {
      for (size_t i = 0; i < table_.size(); ++i) {
        if (table_[i].vcpi != vcpi) continue;
        const uint8_t gone = table_[i].slots;
        table_.erase(table_.begin() + static_cast<long>(i));
        for (size_t j = i; j < table_.size(); ++j) table_[j].start = static_cast<uint8_t>(table_[j].start - gone);
        break;
      }
    } else {
      uint8_t next = 1;
      for (const Entry& e : table_) next = static_cast<uint8_t>(e.start + e.slots);
      if (start != next) bad_entries_.push_back(vcpi);
      table_.push_back({vcpi, start, slots});
    }
    if (!table_never_updates) status_ |= 1;
  }

 public:
  const std::vector<uint8_t>& bad_entries() const { return bad_entries_; }

 private:
  void try_request() {
    if (request_.empty()) return;
    const uint8_t lct = request_[0] >> 4;
    const size_t header = 3 + lct / 2;
    if (lct == 0 || request_.size() < header) return;
    const size_t body = request_[header - 2] & 0x3F;
    if (request_.size() < header + body) return;
    std::vector<uint8_t> nibbles;
    for (size_t i = 0; i < header; ++i) {
      nibbles.push_back(request_[i] >> 4);
      if (i + 1 < header) nibbles.push_back(request_[i] & 0xF);
    }
    const uint8_t seq = (request_[header - 1] >> 4) & 1;
    const bool header_ok = (request_[header - 1] & 0xF) == crc4(nibbles) && (request_[header - 1] & 0xC0) == 0xC0 && body >= 1;
    std::vector<uint8_t> payload(request_.begin() + static_cast<long>(header), request_.begin() + static_cast<long>(header + body - 1));
    const bool body_ok = header_ok && crc8(payload) == request_[header + body - 1];
    request_.clear();
    ++requests_;
    if (!body_ok || payload.empty()) {
      log.push_back("bad request");
      return;
    }
    handle(payload, seq);
  }

  void handle(const std::vector<uint8_t>& req, uint8_t seq) {
    std::vector<uint8_t> reply;
    if (req[0] == 0x01) {
      log.push_back("link_address");
      reply = {0x01};
      for (int i = 0; i < 16; ++i) reply.push_back(static_cast<uint8_t>(0xA0 + i));
      reply.push_back(static_cast<uint8_t>(ports.size()));
      for (const Port& p : ports) {
        reply.push_back(static_cast<uint8_t>((p.input ? 0x80 : 0) | p.peer << 4 | p.number));
        reply.push_back(static_cast<uint8_t>(0x80 | (p.plugged ? 0x40 : 0)));
        if (!p.input) {
          reply.push_back(0x12);
          for (int i = 0; i < 16; ++i) reply.push_back(static_cast<uint8_t>(p.number * 16 + i));
          reply.push_back(0x11);
        }
      }
    } else if (req[0] == 0x11 && req.size() >= 5) {
      const uint8_t port = req[1] >> 4, vcpi = req[2] & 0x7F;
      const uint16_t pbn = static_cast<uint16_t>(req[3] << 8 | req[4]);
      log.push_back("alloc " + std::to_string(port) + " " + std::to_string(vcpi) + " " + std::to_string(pbn));
      bool known = false;
      for (const Port& p : ports) known = known || (!p.input && p.number == port && p.plugged);
      if (nak_allocate || !known) {
        reply = {0x91};
        for (int i = 0; i < 16; ++i) reply.push_back(0);
        reply.push_back(0x03);   // a reason code
        reply.push_back(0);
      } else {
        if (pbn == 0) allocations_.erase(vcpi);
        else allocations_[vcpi] = pbn;
        const uint8_t answered = wrong_reply_vcpi ? static_cast<uint8_t>(vcpi + 1) : vcpi;
        reply = {0x11, static_cast<uint8_t>(port << 4), answered, static_cast<uint8_t>(pbn >> 8), static_cast<uint8_t>(pbn)};
      }
    } else if (req[0] == 0x22 && req.size() >= 4) {
      const uint8_t port = req[1] >> 4, writes = req[1] & 3;
      size_t at = 2;
      uint8_t segment = 0, offset = 0;
      bool bad = false;
      for (uint8_t w = 0; w < writes && !bad; ++w) {
        if (at + 2 > req.size()) {
          bad = true;
          break;
        }
        const uint8_t address = req[at] & 0x7F, n = req[at + 1];
        if (at + 3 + n > req.size() || n == 0) {
          bad = true;
          break;
        }
        if (address == 0x30) segment = req[at + 2];
        else if (address == 0x50) offset = req[at + 2];
        else bad = true;
        at += 3u + n;
      }
      const uint8_t read_address = at + 1 < req.size() ? req[at] & 0x7F : 0;
      const uint8_t n = at + 1 < req.size() ? req[at + 1] : 0;
      log.push_back("i2c " + std::to_string(port) + " " + std::to_string(segment) + " " + std::to_string(offset) + " " + std::to_string(n));
      auto monitor = edids.find(port);
      bool plugged = false;
      for (const Port& p : ports) plugged = plugged || (!p.input && p.number == port && p.plugged);
      if (bad || at + 1 >= req.size() || read_address != 0x50 || monitor == edids.end() || !plugged) {
        reply = {0xA2};
        for (int i = 0; i < 16; ++i) reply.push_back(0);
        reply.push_back(0x04);   // a reason code
        reply.push_back(0);
      } else {
        const uint8_t count = i2c_short ? static_cast<uint8_t>(n - 1) : n;
        reply = {0x22, static_cast<uint8_t>(i2c_wrong_port ? (port + 1) & 0xF : port), count};
        for (uint32_t i = 0; i < count; ++i) {
          const size_t byte = size_t{segment} * 256u + offset + i;
          reply.push_back(byte < monitor->second.size() ? monitor->second[byte] : 0xFF);
        }
      }
    } else {
      reply = {static_cast<uint8_t>(0x80 | req[0])};
      for (int i = 0; i < 18; ++i) reply.push_back(0);
    }
    if (no_reply) return;
    // Split into transactions: 3 header bytes, at most 44 body bytes and the CRC.
    chunks_.clear();
    for (size_t at = 0; at < reply.size(); at += 44) {
      const size_t n = reply.size() - at < 44 ? reply.size() - at : 44;
      std::vector<uint8_t> part(reply.begin() + static_cast<long>(at), reply.begin() + static_cast<long>(at + n));
      std::vector<uint8_t> t = transaction(part, at == 0, at + n == reply.size(), seq);
      if (corrupt_reply) t.back() ^= 0x01;
      chunks_.push_back(t);
    }
    load_next_chunk();
  }

  void load_next_chunk() {
    if (chunks_.empty()) return;
    for (uint8_t& b : reply_window_) b = 0;
    for (size_t i = 0; i < chunks_.front().size(); ++i) reply_window_[i] = chunks_.front()[i];
    chunks_.erase(chunks_.begin());
    esi_ |= 0x10;
  }

  uint8_t mstm_ctrl_ = 0;
  uint8_t status_ = 0;
  uint8_t esi_ = 0;
  uint8_t entry_[3] = {};
  std::vector<Entry> table_;
  std::vector<uint8_t> bad_entries_;
  std::map<uint8_t, uint16_t> allocations_;
  std::vector<uint8_t> request_;
  std::vector<std::vector<uint8_t>> chunks_;
  uint8_t reply_window_[0x200] = {};
  int acts_ = 0;
  int requests_ = 0;
};

}  // namespace intel_display_legacy_test
