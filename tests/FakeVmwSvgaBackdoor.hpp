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
// A VMware host's end of the backdoor message channel (Svga.md 13.2), for the RPC tests: channels with cookies that every call must present,
// SENDSIZE / SENDPAYLOAD or one HB transfer, RECVSIZE / RECVPAYLOAD or HB, RECVSTATUS, CLOSE. A message is answered by `answer` ("info-get <key>"
// gives "1 <value>" for a known key, "0 No value found" otherwise; "log ..." is recorded and answered "1 "). Knobs: no channels, HB offered or not,
// a checkpoint (CPT) on a chosen call, a call that loses SUCCESS.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaBackdoor.hpp"

namespace vmwsvgatest {

using hardware::vmw_svga::BackdoorCall;

class FakeVmwSvgaBackdoor final : public hardware::vmw_svga::IVmwSvgaBackdoor {
 public:
  void low_bandwidth(BackdoorCall& c) override {
    std::lock_guard<std::mutex> lock(mutex_);
    ++calls;
    const uint32_t command = c.cx & 0xFFFF, sub = c.cx >> 16;
    BackdoorCall out = c;
    out.ax = 0;
    if (command != hardware::vmw_svga::kBackdoorCommandMessage || (c.dx & 0xFFFF) != 0) {   // (the transport owns EDX's low half)
      out.cx = 0;
      c = out;
      ++bad_calls;
      return;
    }
    if (calls == cpt_on_call) {
      out.cx = (hardware::vmw_svga::kMessageCpt) << 16;
      // A checkpoint loses what was half sent or half read.
      for (auto& ch : channels_) ch.second.sent.clear(), ch.second.read = 0;
      c = out;
      ++cpts;
      return;
    }
    if (calls == fail_on_call) {
      out.cx = 0;
      c = out;
      return;
    }
    if (sub == 0) {   // OPEN
      if (no_channels || c.bx != (hardware::vmw_svga::kRpciProtocol | hardware::vmw_svga::kRpciCookieFlag)) {
        out.cx = 0;
        c = out;
        return;
      }
      const uint16_t id = next_id_++;
      Channel& ch = channels_[id];
      ch.cookie_high = 0x1000u + id;
      ch.cookie_low = 0xC0DE0000u + id;
      out.cx = success() << 16;
      out.dx = uint32_t{id} << 16;
      out.si = ch.cookie_high;
      out.di = ch.cookie_low;
      ++opened;
      c = out;
      return;
    }
    Channel* ch = find(c.dx >> 16, c.si, c.di);
    if (ch == nullptr) {
      ++bad_calls;
      out.cx = 0;
      c = out;
      return;
    }
    switch (sub) {
      case 1:   // SENDSIZE
        ch->expect = c.bx;
        ch->sent.clear();
        ch->reply.clear();
        ch->read = 0;
        out.cx = (success() | (hb ? hardware::vmw_svga::kMessageHb : 0)) << 16;
        if (ch->expect == 0) finish(*ch);
        break;
      case 2:   // SENDPAYLOAD
        for (int i = 0; i < 4 && ch->sent.size() < ch->expect; ++i) ch->sent.push_back(static_cast<char>(c.bx >> (8 * i)));
        ++lb_pieces;
        if (ch->sent.size() == ch->expect) finish(*ch);
        out.cx = success() << 16;
        break;
      case 3:   // RECVSIZE
        if (!ch->has_reply) {
          out.cx = success() << 16;
          break;
        }
        out.bx = static_cast<uint32_t>(ch->reply.size());
        out.cx = (success() | hardware::vmw_svga::kMessageDoRecv | (hb ? hardware::vmw_svga::kMessageHb : 0)) << 16;
        ch->read = 0;
        break;
      case 4: {  // RECVPAYLOAD
        uint32_t word = 0;
        for (int i = 0; i < 4 && ch->read < ch->reply.size(); ++i) word |= uint32_t(uint8_t(ch->reply[ch->read++])) << (8 * i);
        out.bx = word;
        out.cx = (c.bx == hardware::vmw_svga::kMessageSuccess ? success() : 0) << 16;
        break;
      }
      case 5:   // RECVSTATUS
        out.cx = (c.bx == hardware::vmw_svga::kMessageSuccess && ch->read == ch->reply.size() ? success() : 0) << 16;
        if (out.cx) ch->has_reply = false;
        break;
      case 6:   // CLOSE
        channels_.erase(c.dx >> 16);
        ++closed;
        out.cx = success() << 16;
        break;
      default: out.cx = 0;
    }
    c = out;
  }
  bool high_bandwidth() const override { return hb_transport; }
  uint32_t send_high(uint16_t channel, uint32_t cookie_high, uint32_t cookie_low, ConstByteView data) override {
    std::lock_guard<std::mutex> lock(mutex_);
    ++hb_transfers;
    Channel* ch = find(channel, cookie_high, cookie_low);
    if (ch == nullptr || data.size() != ch->expect) return 0;
    if (hb_cpt_once) {
      hb_cpt_once = false;
      return hardware::vmw_svga::kMessageCpt << 16;
    }
    ch->sent.assign(reinterpret_cast<const char*>(data.data()), data.size());
    finish(*ch);
    return success() << 16;
  }
  uint32_t receive_high(uint16_t channel, uint32_t cookie_high, uint32_t cookie_low, ByteView data) override {
    std::lock_guard<std::mutex> lock(mutex_);
    ++hb_transfers;
    Channel* ch = find(channel, cookie_high, cookie_low);
    if (ch == nullptr || data.size() != ch->reply.size()) return 0;
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint8_t>(ch->reply[i]);
    ch->read = ch->reply.size();
    return success() << 16;
  }

  // ---- knobs ----
  bool hb = false;            // the host offers HB in SENDSIZE / RECVSIZE
  bool hb_transport = true;   // the transport can do HB
  bool hb_cpt_once = false;
  bool no_channels = false;
  uint32_t cpt_on_call = 0;   // the nth LB call (from 1) reports CPT
  uint32_t fail_on_call = 0;  // the nth LB call loses SUCCESS
  std::map<std::string, std::string> info;   // info-get keys

  // ---- what happened ----
  std::vector<std::string> logs, messages;
  uint32_t calls = 0, bad_calls = 0, opened = 0, closed = 0, cpts = 0, lb_pieces = 0, hb_transfers = 0;
  size_t open_channels() const { return channels_.size(); }

 private:
  struct Channel {
    uint32_t cookie_high = 0, cookie_low = 0;
    uint32_t expect = 0;
    std::string sent, reply;
    size_t read = 0;
    bool has_reply = false;
  };
  static uint32_t success() { return hardware::vmw_svga::kMessageSuccess; }
  Channel* find(uint32_t id, uint32_t high, uint32_t low) {
    auto it = channels_.find(static_cast<uint16_t>(id));
    if (it == channels_.end() || it->second.cookie_high != high || it->second.cookie_low != low) return nullptr;
    return &it->second;
  }
  void finish(Channel& ch) {
    messages.push_back(ch.sent);
    if (ch.sent.rfind("log ", 0) == 0) {
      logs.push_back(ch.sent.substr(4));
      ch.reply = "1 ";
    } else if (ch.sent.rfind("info-get ", 0) == 0) {
      auto it = info.find(ch.sent.substr(9));
      ch.reply = it != info.end() ? "1 " + it->second : "0 No value found";
    } else {
      ch.reply = "0 Unknown command";
    }
    ch.has_reply = true;
  }
  std::mutex mutex_;
  std::map<uint16_t, Channel> channels_;
  uint16_t next_id_ = 1;
};

}  // namespace vmwsvgatest
