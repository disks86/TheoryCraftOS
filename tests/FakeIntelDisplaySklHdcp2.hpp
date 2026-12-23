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

// HDCP 2.2 models for IntelDisplaySklHdcp2Test (document 12.14.3):
//
//   FakeHdcp2Firmware   the HDCP firmware's command interface: checks each request's header (API version, command id, the length of
//                       the rest), its port id and payload size, and answers the commands of the table in 12.14.3. It does no
//                       cryptography: the receiver model and the firmware share made-up values (H' is 0x48 + i, L' is rn[0] + i, V'
//                       0x56 ^ i, M' seq_num_M + i), so a relayed value that is wrong shows as a firmware error. Enable auth and the
//                       stream request act on the register model as the firmware would (HDCP2_STATUS link authenticated,
//                       HDCP2_AUTH_STREAM / HDCP2_STREAM_STATUS stream type).
//   FakeHdcp2Receiver   the receiver's side as message in, messages out: AKE_Send_Cert, H', pairing, L', the receiver ID list and
//                       Stream_Ready, with knobs for each failure.
//   FakeHdcp2DpRx       the receiver behind DPCD 0x69000 (messages at their offsets, RxStatus bits)
//   FakeHdcp2HdmiRx     the receiver behind the HDMI DDC at 0x3A (write 0x60, RxStatus 0x70 with the size, read 0x80)
#pragma once
#include <stdint.h>
#include <string.h>
#include <deque>
#include <functional>
#include <vector>
#include "FakeIntelDisplaySklDpSink.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklHdcp2.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

using namespace hardware::intel_display_skl;

inline uint32_t hdcp2_le32(const uint8_t* b) { return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24; }
inline void hdcp2_put_le32(uint8_t* b, uint32_t v) {
  for (int i = 0; i < 4; ++i) b[i] = uint8_t(v >> (8 * i));
}

class FakeHdcp2Firmware final : public IHdcp2Firmware {
 public:
  explicit FakeHdcp2Firmware(RegisterModel& r, uint32_t unit_base, uint8_t version) : r_(r), base_(unit_base), version_(version) {}

  bool ready() const override { return is_ready; }
  bool exchange(ConstByteView request, ByteView reply, uint64_t* reply_size) override {
    if (transport_fails) return false;
    std::vector<uint8_t> out = process(std::vector<uint8_t>(request.begin(), request.end()));
    if (out.size() > reply.size()) return false;
    for (size_t i = 0; i < out.size(); ++i) reply[i] = out[i];
    *reply_size = out.size();
    return true;
  }

  // One request: a reply (header, port id, payload).
  std::vector<uint8_t> process(const std::vector<uint8_t>& in) {
    std::vector<uint8_t> out(20, 0);
    if (in.size() < 20) { bad_requests++; return {}; }
    const uint32_t api = hdcp2_le32(&in[0]), cmd = hdcp2_le32(&in[4]), status = hdcp2_le32(&in[8]), length = hdcp2_le32(&in[12]);
    commands.push_back(cmd);
    ports.push_back({in[16], in[17], in[18]});
    hdcp2_put_le32(&out[0], hdcp2fw::kApiVersion);
    hdcp2_put_le32(&out[4], wrong_reply_id ? cmd + 1 : cmd);
    for (int i = 16; i < 20; ++i) out[i] = in[i];
    const size_t payload = in.size() - 20;
    uint32_t verdict = 0;
    if (api != hdcp2fw::kApiVersion || status != 0 || length != in.size() - 16 || in[19] != 0) verdict = 0x1001, bad_requests++;
    const uint8_t* p = in.data() + 20;
    auto want = [&](size_t n) {
      if (payload != n) verdict = 0x1002, bad_requests++;
      return payload == n;
    };
    std::vector<uint8_t> body;
    switch (cmd) {
      case hdcp2fw::kInitiateSession:
        if (want(1)) protocol = p[0];
        ++sessions_opened;
        for (int i = 0; i < 8; ++i) body.push_back(uint8_t(0x10 + i));   // rtx
        body.push_back(0x02), body.push_back(0x00), body.push_back(0x00);   // TxCaps
        break;
      case hdcp2fw::kVerifyReceiverCert:
        if (want(533)) {
          for (int i = 0; i < 522; ++i)
            if (p[i] != uint8_t(i == 0 ? cert_first : i)) verdict = 0x2001;
          rx_caps_seen = p[530 + 2];
        }
        body.push_back(km_stored ? 1 : 0), body.push_back(0), body.push_back(0), body.push_back(0);
        for (int i = 0; i < 128; ++i) body.push_back(km_stored ? uint8_t(0xC0 + i) : uint8_t(0xE0 + i));
        break;
      case hdcp2fw::kAkeSendHPrime:
        if (want(32))
          for (int i = 0; i < 32; ++i)
            if (p[i] != uint8_t(0x48 + i)) verdict = 0x2002;
        break;
      case hdcp2fw::kSendPairingInfo:
        if (want(16))
          for (int i = 0; i < 16; ++i)
            if (p[i] != uint8_t(0x90 + i)) verdict = 0x2003;
        break;
      case hdcp2fw::kInitLocalityCheck:
        want(0);
        rn0 = uint8_t(0x70 + lc_inits++);
        for (int i = 0; i < 8; ++i) body.push_back(uint8_t(rn0 + i));
        break;
      case hdcp2fw::kValidateLocality:
        if (want(32))
          for (int i = 0; i < 32; ++i)
            if (p[i] != uint8_t(rn0 + i)) verdict = 0x2004;
        break;
      case hdcp2fw::kGetSessionKey:
        want(0);
        for (int i = 0; i < 24; ++i) body.push_back(uint8_t(0xA0 + i));
        break;
      case hdcp2fw::kVerifyRepeater:
        if (want(2 + 3 + 16 + 155)) {
          repeater_request.assign(p, p + payload);
          for (int i = 0; i < 16; ++i)
            if (p[5 + i] != uint8_t(0x56 ^ i)) verdict = 0x2005;
        }
        body.push_back(type1_supported ? 1 : 0);
        for (int i = 0; i < 16; ++i) body.push_back(uint8_t(0x5A + i));
        break;
      case hdcp2fw::kRepeaterAuthStreamRequest: {
        if (payload < 3 + 32 + 2) { verdict = 0x1002; break; }
        const uint32_t seq = uint32_t(p[0]) << 16 | uint32_t(p[1]) << 8 | p[2];
        const uint32_t k = uint32_t(p[35]) << 8 | p[36];
        if (payload != 37 + 2 * k) { verdict = 0x1002; break; }
        for (int i = 0; i < 32; ++i)
          if (p[3 + i] != uint8_t(seq + i)) verdict = 0x2006;
        stream_requests.push_back(std::vector<uint8_t>(p, p + payload));
        break;
      }
      case hdcp2fw::kEnableAuth:
        if (want(1)) enabled_type = p[0];
        if (verdict == 0 && fail_command != cmd && !never_authenticates) {
          // The firmware programs the keys: the link is authenticated, and the type goes to the stream registers.
          r_.poke_bits(base_ + hdcpreg::kStatus2, hdcpreg::kStatus2LinkAuthenticated);
          for (uint8_t t = 0; t < 4; ++t) {
            if (version_ >= 30) {
              const uint32_t ss = 0x66400u + 0x100u * t + 0xC0;
              r_.poke_bits(ss, enabled_type ? hdcpreg::kStreamStatus2Type : 0, enabled_type ? 0 : hdcpreg::kStreamStatus2Type);
            } else {
              r_.poke(0x66F00u + 4u * t, uint32_t(enabled_type) << 31);
            }
          }
        }
        break;
      case hdcp2fw::kCloseSession:
        want(0);
        ++sessions_closed;
        r_.poke_bits(base_ + hdcpreg::kStatus2, 0, hdcpreg::kStatus2LinkAuthenticated);
        break;
      default: verdict = 0x1003; break;
    }
    if (fail_command == cmd && fail_count > 0) {
      --fail_count;
      verdict = 0x3000;
    }
    hdcp2_put_le32(&out[8], verdict);
    out.insert(out.end(), body.begin(), body.end());
    if (short_reply == cmd) out.resize(20);
    hdcp2_put_le32(&out[12], uint32_t(out.size() - 16));
    return out;
  }

  uint32_t count(uint32_t cmd) const {
    uint32_t n = 0;
    for (uint32_t c : commands) n += c == cmd;
    return n;
  }

  struct Port {
    uint8_t type, physical, transcoder;
  };
  bool is_ready = true, transport_fails = false, km_stored = false, type1_supported = true, wrong_reply_id = false,
       never_authenticates = false;
  uint8_t cert_first = 0xC5;   // the receiver id's first byte
  uint32_t fail_command = 0, fail_count = 0, short_reply = 0;
  std::vector<uint32_t> commands;
  std::vector<Port> ports;
  uint32_t bad_requests = 0, sessions_opened = 0, sessions_closed = 0, lc_inits = 0;
  uint8_t protocol = 0, rx_caps_seen = 0, rn0 = 0, enabled_type = 0xFF;
  std::vector<uint8_t> repeater_request;
  std::vector<std::vector<uint8_t>> stream_requests;

 private:
  RegisterModel& r_;
  uint32_t base_;
  uint8_t version_;
};

// The receiver: messages in, messages out.
class FakeHdcp2Receiver {
 public:
  struct Out {
    uint8_t id;
    std::vector<uint8_t> bytes;   // with the id
  };

  void receive(const std::vector<uint8_t>& m) {
    received.push_back(m);
    if (on_receive) on_receive(m[0]);
    using namespace hdcp2msg;
    switch (m[0]) {
      case kAkeInit: {
        lc_bad_left = bad_l_primes;
        if (no_cert) break;
        std::vector<uint8_t> c{kAkeSendCert};
        for (int i = 0; i < 522; ++i) c.push_back(uint8_t(i == 0 ? receiver_id0 : i));
        for (int i = 0; i < 8; ++i) c.push_back(uint8_t(0x30 + i));   // rrx
        c.push_back(caps_version), c.push_back(0), c.push_back(uint8_t(kRxCapsCapable | (repeater ? kRxCapsRepeater : 0)));
        if (short_cert) c.pop_back();
        push(c);
        break;
      }
      case kAkeNoStoredKm:
      case kAkeStoredKm: {
        if (no_h_prime) break;
        std::vector<uint8_t> h{kAkeSendHPrime};
        for (int i = 0; i < 32; ++i) h.push_back(uint8_t(0x48 + i + (bad_h_prime ? 1 : 0)));
        push(h);
        if (m[0] == kAkeNoStoredKm && !no_pairing) {
          std::vector<uint8_t> p{kAkeSendPairingInfo};
          for (int i = 0; i < 16; ++i) p.push_back(uint8_t(0x90 + i));
          push(p);
        }
        break;
      }
      case kLcInit: {
        std::vector<uint8_t> l{kLcSendLPrime};
        const bool bad = lc_bad_left > 0;
        if (bad) --lc_bad_left;
        for (int i = 0; i < 32; ++i) l.push_back(uint8_t(m[1] + i + (bad ? 1 : 0)));
        push(l);
        break;
      }
      case kSkeSendEks:
        if (repeater && !no_list) push(receiver_id_list());
        break;
      case kRepeaterAuthSendAck: break;
      case kRepeaterAuthStreamManage: {
        if (no_stream_ready) break;
        const uint32_t seq = uint32_t(m[1]) << 16 | uint32_t(m[2]) << 8 | m[3];
        std::vector<uint8_t> s{kRepeaterAuthStreamReady};
        for (int i = 0; i < 32; ++i) s.push_back(uint8_t(seq + i));
        push(s);
        break;
      }
      default: break;
    }
  }

  std::vector<uint8_t> receiver_id_list() {
    std::vector<uint8_t> l{hdcp2msg::kRepeaterAuthSendReceiverIdList};
    const uint32_t info = uint32_t(depth) << 9 | uint32_t(devices.size()) << 4 | rx_info_flags;
    l.push_back(uint8_t(info >> 8)), l.push_back(uint8_t(info));
    l.push_back(uint8_t(seq_num_v >> 16)), l.push_back(uint8_t(seq_num_v >> 8)), l.push_back(uint8_t(seq_num_v));
    for (int i = 0; i < 16; ++i) l.push_back(uint8_t(0x56 ^ i));
    for (const auto& d : devices) l.insert(l.end(), d.begin(), d.end());
    return l;
  }
  // A topology change: a new list with the next seq_num_V.
  void topology_change() { push(receiver_id_list()); }

  void push(const std::vector<uint8_t>& m) { pending.push_back({m[0], m}); }

  bool repeater = false, no_cert = false, short_cert = false, no_h_prime = false, bad_h_prime = false, no_pairing = false,
       no_stream_ready = false, no_list = false;
  uint8_t caps_version = 2, receiver_id0 = 0xC5, depth = 1, rx_info_flags = 0;
  uint32_t seq_num_v = 0, bad_l_primes = 0, lc_bad_left = 0;
  std::vector<std::vector<uint8_t>> devices;
  std::vector<std::vector<uint8_t>> received;
  std::deque<Out> pending;
  std::function<void(uint8_t)> on_receive;
};

// Behind DPCD 0x69000.
class FakeHdcp2DpRx final : public hardware::IDpcdAux {
 public:
  FakeHdcp2DpRx() {
    dpcd.dpcd[hdcp2dp::kRxCaps] = 2;
    dpcd.dpcd[hdcp2dp::kRxCaps + 2] = hdcp2msg::kRxCapsCapable;
  }
  bool dpcd_read(uint32_t address, ByteView out) override {
    if (fail_reads) return false;
    deliver();
    if (address == hdcp2dp::kRxStatus) ++status_reads;
    const bool ok = dpcd.dpcd_read(address, out);
    // Reading a message clears its availability bit.
    if (address == hdcp2dp::kHPrime) dpcd.dpcd[hdcp2dp::kRxStatus] &= uint8_t(~hdcp2dp::kRxStatusHPrimeAvailable);
    if (address == hdcp2dp::kEkhKmRead) dpcd.dpcd[hdcp2dp::kRxStatus] &= uint8_t(~hdcp2dp::kRxStatusPairingAvailable);
    if (address == hdcp2dp::kSeqNumV) dpcd.dpcd[hdcp2dp::kRxStatus] &= uint8_t(~hdcp2dp::kRxStatusReady);
    return ok;
  }
  bool dpcd_write(uint32_t address, ConstByteView data) override {
    if (fail_writes) return false;
    if (!dpcd.dpcd_write(address, data)) return false;
    std::vector<uint8_t> body(data.begin(), data.end());
    uint8_t id = 0;
    switch (address) {
      case hdcp2dp::kRtx: id = hdcp2msg::kAkeInit; break;
      case hdcp2dp::kEkpubKm: id = hdcp2msg::kAkeNoStoredKm; break;
      case hdcp2dp::kEkhKmWrite: id = hdcp2msg::kAkeStoredKm; break;
      case hdcp2dp::kRn: id = hdcp2msg::kLcInit; break;
      case hdcp2dp::kEdkeyKs: id = hdcp2msg::kSkeSendEks; break;
      case hdcp2dp::kV: id = hdcp2msg::kRepeaterAuthSendAck; break;
      case hdcp2dp::kSeqNumM: id = hdcp2msg::kRepeaterAuthStreamManage; break;
      default: return true;   // the stream type
    }
    body.insert(body.begin(), id);
    rx.receive(body);
    return true;
  }
  // Places the receiver's messages at their offsets.
  void deliver() {
    while (!rx.pending.empty()) {
      const auto o = rx.pending.front();
      rx.pending.pop_front();
      const auto& b = o.bytes;
      auto put = [&](uint32_t at, size_t from) {
        for (size_t i = from; i < b.size(); ++i) dpcd.dpcd[at + i - from] = b[i];
      };
      switch (o.id) {
        case hdcp2msg::kAkeSendCert: put(hdcp2dp::kCertRx, 1); break;
        case hdcp2msg::kAkeSendHPrime:
          put(hdcp2dp::kHPrime, 1);
          dpcd.dpcd[hdcp2dp::kRxStatus] |= hdcp2dp::kRxStatusHPrimeAvailable;
          break;
        case hdcp2msg::kAkeSendPairingInfo:
          put(hdcp2dp::kEkhKmRead, 1);
          dpcd.dpcd[hdcp2dp::kRxStatus] |= hdcp2dp::kRxStatusPairingAvailable;
          break;
        case hdcp2msg::kLcSendLPrime: put(hdcp2dp::kLPrime, 1); break;
        case hdcp2msg::kRepeaterAuthSendReceiverIdList:
          put(hdcp2dp::kRxInfo, 1);
          dpcd.dpcd[hdcp2dp::kRxStatus] |= hdcp2dp::kRxStatusReady;
          break;
        case hdcp2msg::kRepeaterAuthStreamReady: put(hdcp2dp::kMPrime, 1); break;
        default: break;
      }
    }
  }
  FakeIntelDisplaySklDpSink dpcd;
  FakeHdcp2Receiver rx;
  bool fail_reads = false, fail_writes = false;
  uint32_t status_reads = 0;
};

// Behind the HDMI DDC.
class FakeHdcp2HdmiRx final : public hardware::II2cBus {
 public:
  bool transfer(ArrayView<Message> messages) override {
    if (fail) return false;
    uint8_t offset = 0;
    for (const Message& m : messages) {
      if (m.address != hdcp2hdmi::kAddress) return false;
      if (!m.read) {
        if (m.data.size() == 0) return false;
        offset = m.data[0];
        if (m.data.size() > 1) {
          if (offset != hdcp2hdmi::kWriteMessage) return false;
          rx.receive(std::vector<uint8_t>(m.data.begin() + 1, m.data.end()));
        }
        continue;
      }
      if (offset == hdcp2hdmi::kVersion) {
        m.data[0] = version;
      } else if (offset == hdcp2hdmi::kRxStatus) {
        const uint32_t size = rx.pending.empty() ? 0 : uint32_t(rx.pending.front().bytes.size());
        const uint16_t word = uint16_t(size | (reauth ? hdcp2hdmi::kRxStatusReauthRequest : 0) |
                                       (rx.pending.empty() || rx.pending.front().id != hdcp2msg::kRepeaterAuthSendReceiverIdList
                                            ? 0 : hdcp2hdmi::kRxStatusReady));
        m.data[0] = uint8_t(word);
        if (m.data.size() > 1) m.data[1] = uint8_t(word >> 8);
      } else if (offset == hdcp2hdmi::kReadMessage) {
        if (rx.pending.empty()) return false;
        const auto o = rx.pending.front();
        rx.pending.pop_front();
        for (uint64_t i = 0; i < m.data.size(); ++i) m.data[i] = i < o.bytes.size() ? o.bytes[i] : 0;
      } else {
        return false;
      }
    }
    return true;
  }
  FakeHdcp2Receiver rx;
  uint8_t version = hdcp2hdmi::kVersionHdcp22;
  bool fail = false, reauth = false;
};

}  // namespace drivertest
