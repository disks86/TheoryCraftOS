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

// A model of the GSC of a Meteor Lake class media GT (docs/Hardware/Intel/GuCHuC.md 5.3, 7.5, 7.6, 8.12, 8.13), for the GuC/HuC unit's
// tests: the GSCCS (the unit's IUcGscEngine) running GSC_FW_LOAD and GSC_HECI_CMD_PKT batches against GGTT memory, the HECI1/HECI2
// registers in a RegisterModel, the MKHI, PXP and proxy clients, and a CSME on the other side of the proxy. Offsets, opcodes and field
// layouts are typed in from the document, not taken from the unit's headers.
//
// Assumptions of this model (not stated in the document):
//   - GSC_FW_LOAD completes at once; HECI_FWSTS1 bit 9 follows `init_us` later (on the fake clock).
//   - A reply is written to the output buffer before the batch "completes". The MKHI reply's command byte is the request's with bit 7 set.
//   - A PXP "pending" reply carries gsc_message_handle `kHandle`; the next request must carry it. HECI_FWSTS5 bit 19 follows a successful
//     authentication `auth_us` later.
//   - The proxy: the GSC answers a query with one payload message for CSME; when CSME's answer comes back it answers "end" and sets the
//     HECI_FWSTS1 state to 5 `state_us` later.
#pragma once
#include <stdint.h>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGsc.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeIntelUcGsc final : public hardware::intel_uc::IUcGscEngine {
 public:
  static constexpr uint32_t kHeci1 = 0x116000, kHeci2 = 0x117000;
  static constexpr uint32_t kCsr = 0x4, kFwsts1 = 0xC40, kGs1 = 0xC4C, kFwsts5 = 0xC68, kTimer = 0x11CA28;
  static constexpr uint32_t kMarker = 0xA578875A;
  static constexpr uint64_t kHandle = 0x0123456789ABCDEFull;

  RegisterModel& gt;
  FakeDriverTime& time;
  FakeIntelUcGgtt& ggtt;
  // Behaviour switches.
  hardware::intel_uc::UcGscEngineResult result = hardware::intel_uc::UcGscEngineResult::Done;
  bool init_completes = true;
  uint64_t init_us = 20'000, auth_us = 5'000, state_us = 10'000;
  uint16_t project_major = 102, compat_major = 1, compat_minor = 7;
  uint8_t mkhi_result = 0;
  uint32_t pending_replies = 0;       // PXP: answer "pending" this many times first
  uint32_t pxp_status = 0;
  bool auth_sets_bit = true;
  uint32_t reply_marker = kMarker;    // what the reply header's marker is
  uint32_t reply_status = 0;
  int32_t reply_size_delta = 0;       // added to the reply's message_size
  bool skip_reply = false;            // leave the (poisoned) output buffer as it is
  // Proxy: what the GSC sends to CSME, and overrides of its proxy headers.
  std::vector<uint8_t> to_csme_payload = {1, 2, 3, 4, 5, 6, 7, 8};
  uint32_t gsc_source = 0x20000, gsc_destination = 0x30000, gsc_type = 2;
  uint32_t end_status = 0;
  uint32_t proxy_rounds = 1;          // payload messages before "end"
  bool proxy_reaches_state5 = true;

  struct Batch {
    std::vector<uint32_t> dwords;
    uint8_t client = 0;
    std::vector<uint8_t> input;   // the request message, header included
  };

  FakeIntelUcGsc(RegisterModel& space, FakeDriverTime& clock, FakeIntelUcGgtt& memory) : gt(space), time(clock), ggtt(memory) {}

  hardware::intel_uc::UcGscEngineResult run(ArrayView<const uint32_t> batch, uint64_t timeout_us) override {
    std::lock_guard<std::mutex> guard(mutex_);
    Batch b;
    for (uint32_t d : batch) b.dwords.push_back(d);
    if (timeout_us != 1'000'000) violation("GSCCS wait is not 1 s");
    if (result != hardware::intel_uc::UcGscEngineResult::Done) {
      batches_.push_back(b);
      return result;
    }
    if (!b.dwords.empty() && b.dwords[0] == 0x40400002) {
      fw_load(b);
    } else if (!b.dwords.empty() && b.dwords[0] == 0x40000006 && b.dwords.size() == 8) {
      heci(b);
    } else {
      violation("unknown GSCCS batch");
    }
    batches_.push_back(b);
    return result;
  }

  std::vector<Batch> batches() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return batches_;
  }
  std::vector<uint8_t> loaded() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return loaded_;
  }
  std::vector<std::string> violations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return violations_;
  }
  uint32_t csme_rounds() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return csme_round_;
  }

 private:
  void violation(const std::string& text) { violations_.push_back(text); }
  static void put32(std::vector<uint8_t>& v, uint32_t x) {
    for (int i = 0; i < 4; ++i) v.push_back(static_cast<uint8_t>(x >> (8 * i)));
  }
  static void put16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(static_cast<uint8_t>(x));
    v.push_back(static_cast<uint8_t>(x >> 8));
  }
  static uint32_t get32(const uint8_t* p) { return uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24; }
  static uint64_t get64(const uint8_t* p) { return get32(p) | uint64_t{get32(p + 4)} << 32; }

  void fw_load(Batch& b) {
    if (b.dwords.size() != 4) return violation("GSC_FW_LOAD is not 4 dwords");
    const uint64_t address = b.dwords[1] | uint64_t{b.dwords[2]} << 32;
    if (b.dwords[3] != (1024u | 1u << 31)) violation("GSC_FW_LOAD size is not 4 MiB with the limit-valid bit");
    const uint8_t* p = ggtt.at(address, 4u << 20);
    if (!p) return violation("GSC_FW_LOAD buffer not mapped");
    loaded_.assign(p, p + (4u << 20));
    if (init_completes) time.at(init_us, [this] { gt.poke_bits(kHeci1 + kFwsts1, 1u << 9); });
  }

  // Writes a reply: GSC header (36 bytes) + payload, into the output buffer.
  void reply(uint64_t out, uint32_t out_size, uint8_t client, uint64_t handle, uint32_t flags, const std::vector<uint8_t>& payload,
             uint64_t host_session = 0) {
    if (skip_reply) return;
    std::vector<uint8_t> m;
    put32(m, reply_marker);
    m.push_back(client);
    m.push_back(0);
    put16(m, 1);
    for (int i = 0; i < 8; ++i) m.push_back(static_cast<uint8_t>(host_session >> (8 * i)));
    for (int i = 0; i < 8; ++i) m.push_back(static_cast<uint8_t>(handle >> (8 * i)));
    put32(m, static_cast<uint32_t>(36 + static_cast<int32_t>(payload.size()) + reply_size_delta));
    put32(m, flags);
    put32(m, reply_status);
    m.insert(m.end(), payload.begin(), payload.end());
    if (m.size() > out_size) return violation("reply larger than the output buffer");
    uint8_t* o = ggtt.at(out, m.size());
    if (!o) return violation("output buffer not mapped");
    std::memcpy(o, m.data(), m.size());
  }

  void heci(Batch& b) {
    const uint64_t in = b.dwords[1] | uint64_t{b.dwords[2]} << 32, out = b.dwords[4] | uint64_t{b.dwords[5]} << 32;
    const uint32_t in_size = b.dwords[3], out_size = b.dwords[6];
    if (b.dwords[7] != 0) violation("HECI packet dword 7 not 0");
    const uint8_t* ip = ggtt.at(in, in_size);
    const uint8_t* op = ggtt.at(out, out_size);
    if (!ip || !op || in_size < 36) return violation("HECI packet buffers not mapped");
    if (get32(op) == kMarker) violation("output header not poisoned before submission");
    b.input.assign(ip, ip + in_size);
    if (get32(ip) != kMarker) violation("request without the validity marker");
    b.client = ip[4];
    if ((ip[6] | ip[7] << 8) != 1) violation("header version not 1");
    if (get32(ip + 24) != in_size) violation("message_size is not the input size");
    if (get32(ip + 28) != 0 || get32(ip + 32) != 0) violation("request flags or status not 0");
    const uint64_t host_session = get64(ip + 8);
    // A resubmission keeps its host session; a new HDCP message (also one after the driver gave up on "pending") has a new one.
    const bool same_session = host_session == last_hdcp_session_;
    if (b.client == 18) {
      if (!same_session) hdcp_pending_given_ = 0;
      // HDCP (GuCHuC.GscServices.md 2.1): a new random host session per message, client bits 63:56 zero.
      if (host_session == 0 || (host_session >> 56) != 0) violation("HDCP message without a proper host session");
      if (same_session && hdcp_pending_given_ == 0) violation("HDCP host session reused");
      last_hdcp_session_ = host_session;
    } else if (host_session != 0) {
      violation("kernel message with a host session");
    }
    const uint8_t* payload = ip + 36;
    const uint32_t payload_bytes = in_size - 36;
    switch (b.client) {
      case 7: {   // MKHI
        if (payload_bytes != 4 || payload[0] != 0x30 || payload[1] != 0x42) violation("MKHI request is not the compatibility query");
        std::vector<uint8_t> r = {0x30, 0x42 | 0x80, 0, mkhi_result};
        put16(r, project_major);
        put16(r, compat_major);
        put16(r, compat_minor);
        for (int i = 0; i < 5; ++i) put16(r, 0);
        reply(out, out_size, 7, 0, 0, r);
        break;
      }
      case 17: {   // PXP
        if (payload_bytes != 28 || get32(payload) != 0x00040003 || get32(payload + 4) != 0x3F || get32(payload + 12) != 12) {
          violation("PXP request is not NEW_HUC_AUTH 4.3");
        }
        huc_address = get64(payload + 16);
        huc_size = get32(payload + 24);
        const uint64_t handle = get64(ip + 16);
        if (pending_given_ && handle != kHandle) violation("resubmission without the pending reply's handle");
        if (!pending_given_ && handle != 0) violation("new request with a message handle");
        std::vector<uint8_t> r;
        put32(r, 0x00040003);
        put32(r, 0x3F);
        if (pending_replies > 0) {
          --pending_replies;
          pending_given_ = true;
          put32(r, 0);
          put32(r, 0);
          reply(out, out_size, 17, kHandle, 1, r);
          break;
        }
        put32(r, pxp_status);
        put32(r, 0);
        reply(out, out_size, 17, handle, 0, r);
        if ((pxp_status == 0 || pxp_status == 0x4013) && auth_sets_bit) time.at(auth_us, [this] { gt.poke_bits(kHeci1 + kFwsts5, 1u << 19); });
        break;
      }
      case 10: proxy(payload, payload_bytes, out, out_size); break;
      case 18: {   // HDCP: the test's firmware answers
        const uint64_t handle = get64(ip + 16);
        if (hdcp_pending_given_ != 0 && handle != kHandle) violation("HDCP resubmission without the pending reply's handle");
        if (hdcp_pending_given_ == 0 && handle != 0) violation("new HDCP request with a message handle");
        if (hdcp_pending > 0) {
          --hdcp_pending;
          ++hdcp_pending_given_;
          reply(out, out_size, 18, kHandle, 1, {}, host_session);
          break;
        }
        hdcp_pending_given_ = 0;
        std::vector<uint8_t> request(payload, payload + payload_bytes);
        hdcp_requests.push_back(request);
        reply(out, out_size, 18, handle, 0, hdcp ? hdcp(request) : std::vector<uint8_t>(), host_session);
        break;
      }
      default: violation("unknown GSC client");
    }
  }

  void proxy(const uint8_t* p, uint32_t bytes, uint64_t out, uint32_t out_size) {
    if (bytes < 16) return violation("proxy message shorter than its header");
    const uint32_t hdr = get32(p), type = hdr & 0xFF, length = hdr >> 16, src = get32(p + 4), dst = get32(p + 8);
    std::vector<uint8_t> r;
    if (type == 1) {   // query from the driver
      if (length != 0 || src != 0x10000 || dst != 0x20000 || get32(p + 12) != 0) violation("bad proxy query");
      csme_round_ = 0;
    } else {
      if (src != 0x30000 || dst != 0x20000) violation("proxy message to the GSC not from CSME");
      if (16 + length != bytes) violation("proxy length does not match the message");
      ++csme_round_;
    }
    if (type == 1 || csme_round_ < proxy_rounds) {
      put32(r, gsc_type | static_cast<uint32_t>(to_csme_payload.size()) << 16);
      put32(r, gsc_source);
      put32(r, gsc_destination);
      put32(r, 0);
      r.insert(r.end(), to_csme_payload.begin(), to_csme_payload.end());
    } else {
      put32(r, 3);
      put32(r, 0x20000);
      put32(r, 0x10000);
      put32(r, end_status);
      if (proxy_reaches_state5) time.at(state_us, [this] { gt.poke_bits(kHeci1 + kFwsts1, 5); });
    }
    reply(out, out_size, 10, 0, 0, r);
  }

 public:
  uint64_t huc_address = 0;
  uint32_t huc_size = 0;
  // HDCP client 18: the firmware's answer to a request payload, and how many "pending" replies come first.
  std::function<std::vector<uint8_t>(const std::vector<uint8_t>&)> hdcp;
  uint32_t hdcp_pending = 0;
  std::vector<std::vector<uint8_t>> hdcp_requests;

 private:
  mutable std::mutex mutex_;
  std::vector<Batch> batches_;
  std::vector<uint8_t> loaded_;
  std::vector<std::string> violations_;
  bool pending_given_ = false;
  uint32_t csme_round_ = 0;
  uint32_t hdcp_pending_given_ = 0;
  uint64_t last_hdcp_session_ = 0;
};

// CSME behind the mei proxy component: answers every message with `answer` (a proxy header for the GSC plus a payload).
class FakeCsme final : public hardware::intel_uc::IUcCsmeProxy {
 public:
  bool is_bound = true;
  uint64_t bind_after_us = 0;   // becomes bound once the clock passes this
  FakeDriverTime* time = nullptr;
  bool send_fails = false, receive_fails = false;
  uint32_t answer_source = 0x30000, answer_destination = 0x20000;
  int32_t answer_length_delta = 0;
  std::vector<uint8_t> answer_payload = {9, 8, 7};
  std::vector<std::vector<uint8_t>> sent;
  uint32_t short_answer = 0;   // nonzero: answer only this many bytes

  bool bound() override { return is_bound || (time && bind_after_us && time->now_us() >= bind_after_us); }
  bool send(ConstByteView message) override {
    sent.emplace_back(message.begin(), message.end());
    return !send_fails;
  }
  bool receive(ByteView buffer, uint32_t* received) override {
    if (receive_fails) return false;
    std::vector<uint8_t> m;
    const uint32_t hdr = 2u | static_cast<uint32_t>(static_cast<int32_t>(answer_payload.size()) + answer_length_delta) << 16;
    const uint32_t words[4] = {hdr, answer_source, answer_destination, 0};
    for (uint32_t w : words)
      for (int i = 0; i < 4; ++i) m.push_back(static_cast<uint8_t>(w >> (8 * i)));
    m.insert(m.end(), answer_payload.begin(), answer_payload.end());
    if (short_answer) m.resize(short_answer);
    if (m.size() > buffer.size()) return false;
    std::memcpy(buffer.data(), m.data(), m.size());
    *received = static_cast<uint32_t>(m.size());
    return true;
  }
};

}  // namespace drivertest
