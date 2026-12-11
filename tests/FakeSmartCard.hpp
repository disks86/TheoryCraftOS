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
// A smart card for the host tests, written from ISO/IEC 7816-3 and 7816-4: an application that answers APDUs (FakeApplet), the card side of
// the T=1 block protocol with faults on request (FakeT1Card), and a reader that holds such a card (FakeReader: an ISmartCardReader for the
// resource manager without USB). SmartCardTest drives a USB CCID reader with these behind a fake host controller; RdpChannelsTest puts a
// FakeReader behind the manager the smart-card redirection uses.
//
// The application knows:
//   SELECT by name (00 A4 04 00)        9000 for any AID
//   ECHO (80 10 00 00 Lc data [Le])     the data back
//   LONG (80 12 P1 P2 [Le])             P1 << 8 | P2 bytes of i & 0xFF; on T=0 a case-2 Le that is not the length is 6Cxx (a short one), and
//                                        a response over 256 bytes comes 256 at a time with 61xx and GET RESPONSE (00 C0)
//   COUNT (80 14)                       the number of commands so far, 2 bytes
// and command chaining (CLA bit 5): the parts are gathered until the last.
#pragma once
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <string>
#include <vector>
#include "SmartCard/ISmartCardReader.hpp"
#include "SmartCard/T1.hpp"

namespace fakecard {

using Bytes = std::vector<uint8_t>;

struct FakeApplet {
  bool t0 = false;                 // answer as a T=0 card: 61xx / 6Cxx
  uint32_t commands = 0;
  Bytes chain;                     // command chaining
  Bytes pending;                   // T=0: what GET RESPONSE hands out

  static Bytes sw(Bytes data, uint16_t status) {
    data.push_back(uint8_t(status >> 8));
    data.push_back(uint8_t(status));
    return data;
  }
  Bytes process(const Bytes& apdu) {
    ++commands;
    if (apdu.size() < 4) return sw({}, 0x6700);
    const uint8_t cla = apdu[0], ins = apdu[1], p1 = apdu[2], p2 = apdu[3];
    // ISO 7816-4 5.1: the body.
    Bytes data;
    uint32_t le = 0;
    bool has_le = false;
    const size_t n = apdu.size();
    if (n == 5) {
      has_le = true, le = apdu[4] ? apdu[4] : 256;
    } else if (n > 5 && apdu[4] != 0) {
      const uint32_t lc = apdu[4];
      if (n != 5 + lc && n != 6 + lc) return sw({}, 0x6700);
      data.assign(apdu.begin() + 5, apdu.begin() + 5 + lc);
      if (n == 6 + lc) has_le = true, le = apdu[5 + lc] ? apdu[5 + lc] : 256;
    } else if (n >= 7) {
      if (n == 7) {
        has_le = true, le = (apdu[5] << 8 | apdu[6]) ? (apdu[5] << 8 | apdu[6]) : 65536;
      } else {
        const uint32_t lc = apdu[5] << 8 | apdu[6];
        if (n != 7 + lc && n != 9 + lc) return sw({}, 0x6700);
        data.assign(apdu.begin() + 7, apdu.begin() + 7 + lc);
        if (n == 9 + lc) has_le = true, le = (apdu[7 + lc] << 8 | apdu[8 + lc]) ? (apdu[7 + lc] << 8 | apdu[8 + lc]) : 65536;
      }
    } else if (n == 6) {
      return sw({}, 0x6700);
    }
    if (cla & 0x10) {   // a part of a chain
      chain.insert(chain.end(), data.begin(), data.end());
      return sw({}, 0x9000);
    }
    if (!chain.empty()) {
      chain.insert(chain.end(), data.begin(), data.end());
      data.swap(chain);
      chain.clear();
    }
    Bytes out;
    if (ins == 0xC0 && t0) {
      const uint32_t take = pending.size() < (has_le ? le : 256) ? uint32_t(pending.size()) : (has_le ? le : 256);
      out.assign(pending.begin(), pending.begin() + take);
      pending.erase(pending.begin(), pending.begin() + take);
      if (!pending.empty()) return sw(out, uint16_t(0x6100 | (pending.size() > 255 ? 0 : pending.size())));
      return sw(out, 0x9000);
    }
    if (ins == 0xA4) return sw({}, 0x9000);
    if (ins == 0x14) return sw({uint8_t(commands >> 8), uint8_t(commands)}, 0x9000);
    if (ins == 0x10) out = data;
    else if (ins == 0x12) {
      const uint32_t length = uint32_t(p1) << 8 | p2;
      for (uint32_t i = 0; i < length; ++i) out.push_back(uint8_t(i));
    } else {
      return sw({}, 0x6D00);
    }
    if (t0) {
      // T=0: a case-2 command must name the length (6Cxx otherwise); case 4 (data sent) answers 61xx and waits for GET RESPONSE.
      if (data.empty() && has_le && le != out.size() && out.size() <= 256) return sw({}, uint16_t(0x6C00 | (out.size() & 0xFF)));
      if (!data.empty() || out.size() > 256) {
        if (out.empty()) return sw({}, 0x9000);
        pending = out;
        if (data.empty() && le == 256) {   // (the first 256 at once)
          Bytes first(pending.begin(), pending.begin() + 256);
          pending.erase(pending.begin(), pending.begin() + 256);
          return sw(first, uint16_t(0x6100 | (pending.size() > 255 ? 0 : pending.size())));
        }
        return sw({}, uint16_t(0x6100 | (pending.size() > 255 ? 0 : pending.size())));
      }
    }
    return sw(out, 0x9000);
  }
};

// The card side of T=1 (ISO 7816-3 11): takes the host's block, answers one block.
struct FakeT1Card {
  FakeApplet* applet = nullptr;
  bool crc = false;
  uint8_t ifsc = 32, ifsd = 32;     // what the card takes, what the host takes
  uint8_t card_ns = 0, card_nr = 0;
  Bytes command, response;
  size_t sent = 0, chunk = 0;       // of the response: bytes acknowledged, size of the block in flight
  bool sending = false;
  Bytes last;                       // the card's last block (to send again)
  // Faults: replies with a broken EDC; a WTX request or an IFS request before the response; a card ABORT of the next chain.
  uint32_t corrupt = 0, wtx = 0, ifs_change = 0, resyncs = 0, wtx_seen = 0, blocks = 0;
  uint8_t new_ifsc = 0;

  Bytes block(uint8_t pcb, const Bytes& inf) {
    uint8_t out[300];
    const uint32_t n = smartcard::T1Protocol::make_block(pcb, ConstByteView(inf.data(), inf.size()), crc, ByteView(out, sizeof out));
    return Bytes(out, out + n);
  }
  Bytes reply(Bytes b) {
    last = b;
    if (corrupt) {
      --corrupt;
      b.back() ^= 0x5A;
    }
    return b;
  }
  Bytes next_chunk() {
    chunk = response.size() - sent > ifsd ? ifsd : response.size() - sent;
    const bool more = sent + chunk < response.size();
    Bytes inf(response.begin() + long(sent), response.begin() + long(sent + chunk));
    return block(uint8_t((card_ns << 6) | (more ? 0x20 : 0)), inf);
  }
  Bytes exchange(const Bytes& in) {
    ++blocks;
    const uint32_t edc = crc ? 2 : 1;
    bool valid = in.size() >= 3 + edc && in[2] != 0xFF && in.size() == 3u + in[2] + edc;
    if (valid) {
      uint8_t check[2];
      smartcard::T1Protocol::edc(ConstByteView(in.data(), 3 + in[2]), crc, check);
      valid = check[0] == in[3 + in[2]] && (!crc || check[1] == in[4 + in[2]]);
    }
    if (!valid) return reply(block(uint8_t(0x80 | (card_nr << 4) | 1), {}));
    const uint8_t pcb = in[1];
    const Bytes inf(in.begin() + 3, in.begin() + 3 + in[2]);
    if ((pcb & 0x80) == 0) {
      const uint8_t ns = (pcb >> 6) & 1;
      if (ns != card_nr) return reply(last);   // (a repeat: the host lost our answer)
      if (sending) sending = false, card_ns ^= 1;   // (a new command acknowledges our last block)
      card_nr ^= 1;
      command.insert(command.end(), inf.begin(), inf.end());
      if (pcb & 0x20) return reply(block(uint8_t(0x80 | (card_nr << 4)), {}));
      response = applet->process(command);
      command.clear();
      sent = 0;
      sending = true;
      if (wtx) {
        --wtx;
        return reply(block(0xC3, {2}));
      }
      if (ifs_change) {
        --ifs_change;
        return reply(block(0xC1, {new_ifsc}));
      }
      return reply(next_chunk());
    }
    if ((pcb & 0xC0) == 0x80) {
      const uint8_t nr = (pcb >> 4) & 1;
      if (sending && nr != card_ns && sent + chunk < response.size()) {
        // acknowledged: the next part
        sent += chunk;
        card_ns ^= 1;
        return reply(next_chunk());
      }
      if (!command.empty() && !sending) return reply(last);
      if (sending) return reply(next_chunk());   // (the part again)
      return reply(last);
    }
    // S-blocks
    switch (pcb) {
      case 0xC1:   // IFS request
        if (inf.size() == 1) ifsd = inf[0];
        return reply(block(0xE1, inf));
      case 0xC0:   // RESYNCH request
        ++resyncs;
        card_ns = card_nr = 0;
        sending = false;
        command.clear();
        return reply(block(0xE0, {}));
      case 0xE3:   // WTX response
        ++wtx_seen;
        return reply(next_chunk());
      case 0xE1:   // IFS response to ours
        ifsc = new_ifsc;
        return reply(next_chunk());
      default: return reply(block(uint8_t(0x80 | (card_nr << 4) | 2), {}));
    }
  }
};

// A reader with a card in it, for the resource manager: the card answers APDUs whatever the protocol (FakeApplet).
struct FakeReader final : smartcard::ISmartCardReader {
  std::string reader_name = "Fake Reader";
  smartcard::ReaderInfo reader_info;
  smartcard::CardParameters params;
  FakeApplet applet;
  Bytes atr = {0x3B, 0xF8, 0x13, 0x00, 0x00, 0x81, 0x31, 0xFE, 0x15, 'Y', 'u', 'b', 'i', 'k', 'e', 'y', '4', 0x00};
  bool attached = true, card = true, powered = false;
  uint32_t events = 0, power_ons = 0, power_offs = 0, transmits = 0, ejects = 0;
  uint32_t delay_us = 0;   // how long a transmit takes (threads)
  bool suppress = false;

  FakeReader() {
    uint8_t x = 0;
    for (size_t i = 1; i + 1 < atr.size(); ++i) x ^= atr[i];
    atr.back() = x;
    strcpy(reader_info.vendor, "Fake");
    strcpy(reader_info.ifd_type, "Reader");
    reader_info.async_protocols = smartcard::kProtocolT0 | smartcard::kProtocolT1;
    reader_info.default_clock_khz = 4000;
    reader_info.max_ifsd = 254;
  }
  StringView name() const override { return StringView(reader_name.c_str()); }
  const smartcard::ReaderInfo& info() const override { return reader_info; }
  bool connected() const override { return attached; }
  bool card_present() override { return card; }
  uint32_t card_events() const override { return events; }
  uint32_t power_on(bool, smartcard::Atr* out) override {
    if (!card) return smartcard::scard::kNoSmartcard;
    ++power_ons;
    powered = true;
    params = smartcard::CardParameters();
    return smartcard::parse_atr(ConstByteView(atr.data(), atr.size()), out) ? smartcard::scard::kSuccess : smartcard::scard::kUnresponsiveCard;
  }
  uint32_t power_off() override {
    ++power_offs;
    powered = false;
    return smartcard::scard::kSuccess;
  }
  uint32_t set_protocol(uint32_t protocol) override {
    if (!powered) return smartcard::scard::kNotReady;
    params.protocol = protocol;
    applet.t0 = protocol == smartcard::kProtocolT0;
    return smartcard::scard::kSuccess;
  }
  const smartcard::CardParameters& parameters() const override { return params; }
  uint32_t transmit(ConstByteView command, ByteBuffer* response) override;
  uint32_t eject() override {
    ++ejects;
    return smartcard::scard::kUnsupportedFeature;
  }
  uint32_t control(uint32_t code, ConstByteView in, ByteBuffer* out) override {
    if (code == smartcard::ioctl::kCcidEscape) return out->append(in) ? smartcard::scard::kSuccess : smartcard::scard::kNoMemory;
    return smartcard::scard::kErrorInvalidFunction;
  }
  void set_suppress_ifs_request(bool on) override { suppress = on; }
  // The card goes and (with `insert`) another comes.
  void remove_card() { card = false, powered = false, ++events; }
  void insert_card() { card = true, ++events; }
};

inline uint32_t FakeReader::transmit(ConstByteView command, ByteBuffer* response) {
  if (!card || !powered) return card ? smartcard::scard::kUnpoweredCard : smartcard::scard::kRemovedCard;
  ++transmits;
  if (delay_us) usleep(delay_us);
  const Bytes answer = applet.process(Bytes(command.data(), command.data() + command.size()));
  return response->append(ConstByteView(answer.data(), answer.size())) ? smartcard::scard::kSuccess : smartcard::scard::kNoMemory;
}

}  // namespace fakecard
