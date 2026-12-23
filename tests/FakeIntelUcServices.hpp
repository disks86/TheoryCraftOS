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

// Models of the GSC services of docs/Hardware/Intel/GuCHuC.GscServices.md for the GuC/HuC unit's tests, written from the document (offsets,
// command ids, opcodes and field layouts are typed in here, not taken from the unit's headers):
//   - FakePxpHardware: the KCR registers (KCR_INIT, KCR_SIP, KCR_GLOBAL_TERMINATE) in a RegisterModel, the GSCCS private-PPGTT queue with the
//     PXP 4.3 client (init session, invalidate stream key) and a video engine running the termination batch (1);
//   - FakePxpMei: the mei PXP client of API 4.2 (1.2);
//   - FakeHdcpFirmware: the HDCP 2.x firmware (2.2, 2.3), as a GSC client-18 handler or as a plain transport;
//   - FakeLateBindMei, FakePcode: the CSC's late-binding clients (3.2) and the power controller's fan count (3.1);
//   - FakeSysctrl: the system controller mailbox (4.1, 4.2) with a handler per command.
//
// Assumptions of these models (not stated in the document):
//   - PXP: KCR_SIP bit 15 is set `sip_set_us` after a successful init and cleared when the termination batch has run; the reset-complete
//     interrupt (vector bit 3) is raised `reset_complete_us` after "invalidate stream key", through `raise` (outside the model's lock).
//   - PXP 4.3 replies echo the request's host session; a "pending" reply carries `kHandle` and no PXP payload.
//   - HDCP: replies carry the request's port; a failure reply is the header and port alone.
//   - Late binding: the reply to a version 2 chunk is the 24-byte response; "busy" is reported by send(), not by a status.
//   - Sysctrl: the controller takes a frame at once (run/busy clears in the write), answers with as many frames as its reply needs, and
//     presents the next response frame when the host clears "response ready".
#pragma once
#include <stdint.h>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcHdcp.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcLateBind.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPxp.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

using ServiceBytes = std::vector<uint8_t>;

inline void svc_put32(ServiceBytes& v, uint32_t x) {
  for (int i = 0; i < 4; ++i) v.push_back(static_cast<uint8_t>(x >> (8 * i)));
}
inline void svc_put64(ServiceBytes& v, uint64_t x) {
  svc_put32(v, static_cast<uint32_t>(x));
  svc_put32(v, static_cast<uint32_t>(x >> 32));
}
inline uint32_t svc_get32(const uint8_t* p) { return uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24; }
inline uint64_t svc_get64(const uint8_t* p) { return svc_get32(p) | uint64_t{svc_get32(p + 4)} << 32; }

// --- PXP (1)
class FakePxpHardware final : public hardware::intel_uc::IUcPxpEngines {
 public:
  static constexpr uint32_t kInit = 0xF0, kTerminate = 0xF8, kSip = 0x260;
  static constexpr uint32_t kIntrEnable = 0x190040, kIntrMask = 0x1900F0;
  static constexpr uint64_t kHandle = 0x00ABCDEF01234567ull;
  static constexpr uint64_t kInputAddress = 0x7000'0000, kOutputAddress = 0x7000'1000;

  RegisterModel& gt;
  FakeDriverTime& time;
  EventLog& log;
  const uint32_t kcr;
  // The queue's pages as the unit is given them.
  std::vector<uint8_t> input = std::vector<uint8_t>(4096), output = std::vector<uint8_t>(4096);
  std::function<void(uint32_t)> raise;   // the KCR interrupt with its vector

  // Switches.
  hardware::intel_uc::UcGscEngineResult gsc_result = hardware::intel_uc::UcGscEngineResult::Done;
  hardware::intel_uc::UcGscEngineResult video_result = hardware::intel_uc::UcGscEngineResult::Done;
  uint32_t pending_replies = 0;
  uint32_t init_status = 0, invalidate_status = 0;
  uint32_t gsc_header_status = 0;
  bool sip_sets = true, sip_clears = true, reset_completes = true;
  uint64_t sip_set_us = 50, reset_complete_us = 20'000;
  bool wrong_command = false, short_reply = false, wrong_session = false;

  FakePxpHardware(RegisterModel& space, FakeDriverTime& clock, EventLog& events, uint32_t kcr_base)
      : gt(space), time(clock), log(events), kcr(kcr_base) {
    gt.define(kcr + kInit).on_write([this](uint64_t v) { on_init(static_cast<uint32_t>(v)); });
    gt.define(kcr + kTerminate).on_write([this](uint64_t v) {
      if (v == 1) log.add("global terminate");
      else violation("KCR_GLOBAL_TERMINATE written with something other than 1");
    });
    gt.define(kcr + kSip);
  }

  hardware::intel_uc::UcPxpBuffers buffers() {
    hardware::intel_uc::UcPxpBuffers b;
    b.input = ByteView(input.data(), input.size());
    b.input_address = kInputAddress;
    b.output = ByteView(output.data(), output.size());
    b.output_address = kOutputAddress;
    return b;
  }

  hardware::intel_uc::UcGscEngineResult run_gsc(ArrayView<const uint32_t> batch, uint64_t timeout_us) override {
    std::lock_guard<std::mutex> guard(mutex_);
    ++gsc_runs_;
    if (timeout_us != 250'000) violation("GSC submission wait is not 250 ms");
    if (gsc_result != hardware::intel_uc::UcGscEngineResult::Done) return gsc_result;
    if (batch.size() != 8 || batch[0] != 0x40000006) {
      violation("not a GSC_HECI_CMD_PKT");
      return hardware::intel_uc::UcGscEngineResult::Error;
    }
    const uint64_t in = batch[1] | uint64_t{batch[2]} << 32, out = batch[4] | uint64_t{batch[5]} << 32;
    if (in != kInputAddress || out != kOutputAddress || batch[6] != 4096 || batch[7] != 0) violation("HECI packet not on the PPGTT pages");
    if (svc_get32(output.data()) == 0xA578875A) violation("output header not poisoned");
    handle_gsc(batch[3]);
    return gsc_result;
  }

  hardware::intel_uc::UcGscEngineResult run_video(ArrayView<const uint32_t> batch, uint64_t) override {
    std::lock_guard<std::mutex> guard(mutex_);
    video_batches_.emplace_back(batch.begin(), batch.end());
    log.add("video batch");
    if (video_result != hardware::intel_uc::UcGscEngineResult::Done) return video_result;
    check_termination_batch(batch);
    if (sip_clears) gt.poke_bits(kcr + kSip, 0, 1u << 15);
    return video_result;
  }

  uint32_t gsc_runs() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return gsc_runs_;
  }
  std::vector<std::vector<uint32_t>> video_batches() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return video_batches_;
  }
  std::vector<uint32_t> commands() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return commands_;
  }
  std::vector<uint64_t> sessions() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return sessions_;
  }
  std::vector<std::string> violations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return violations_;
  }

 private:
  void violation(const std::string& text) { violations_.push_back(text); }

  void on_init(uint32_t value) {
    if (value != ((1u << 14) << 16 | (1u << 14))) violation("KCR_INIT not the masked enable of bit 14");
    log.add("kcr init");
  }

  void check_termination_batch(ArrayView<const uint32_t> b) {
    // 1.5 step 1 with the encodings of the document: MFX_WAIT (3 << 29 | 1 << 27) with bits 9 and 8, MI_FLUSH_DW (0x26 << 23, length 2),
    // MI_SET_APPID (0x0e << 23) with the session, the protected flush (bits 22, 21, 14) storing to HWSP byte 0x100, CRYPTO_KEY_EXCHANGE
    // (3 << 29 | 2 << 27 | 6 << 24 | 9 << 16), MI_BATCH_BUFFER_END (0x0a << 23).
    auto index_of = [&](uint32_t value, size_t from) {
      for (size_t i = from; i < b.size(); ++i)
        if (b[i] == value) return i;
      return b.size();
    };
    const size_t wait1 = index_of(0x68000300, 0);
    const size_t off = index_of(0x13000002, wait1);
    const size_t appid = index_of(0x07000000 | 0xF, off);
    const size_t wait2 = index_of(0x68000300, appid);
    const size_t on = index_of(0x13604002, wait2);
    const size_t wait3 = index_of(0x68000300, on);
    const size_t key = index_of(0x76090000, wait3);
    const size_t wait4 = index_of(0x68000300, key);
    const size_t end = index_of(0x05000000, wait4);
    if (end >= b.size()) {
      violation("termination batch is not wait, off, select, wait, on, wait, key exchange, wait, end");
      return;
    }
    if (b[off + 1] != 0 || b[off + 2] != 0 || b[off + 3] != 0) violation("protection-off flush carries an address or data");
    if (b[on + 1] != (0x100u | 1u << 2) || b[on + 2] != 0) violation("protection-on flush does not store to HWSP byte 0x100 through the GGTT");
    if (b.size() % 2 != 0) violation("termination batch not a whole number of qwords");
  }

  void handle_gsc(uint32_t in_size) {
    const uint8_t* ip = input.data();
    if (in_size < 36 + 16 || in_size > 4096) return violation("PXP message size");
    if (svc_get32(ip) != 0xA578875A || ip[4] != 17 || (ip[6] | ip[7] << 8) != 1) return violation("bad GSC header");
    const uint64_t session = svc_get64(ip + 8), handle = svc_get64(ip + 16);
    sessions_.push_back(session);
    if (session == 0 || (session >> 56) != 0) violation("host session is 0 or has client bits");
    if (svc_get32(ip + 24) != in_size) violation("message_size is not the input size");
    if (pending_given_ && handle != kHandle) violation("resubmission without the pending handle");
    if (!pending_given_ && handle != 0) violation("new request with a handle");
    const uint8_t* p = ip + 36;
    const uint32_t api = svc_get32(p), command = svc_get32(p + 4), stream = svc_get32(p + 8), length = svc_get32(p + 12);
    commands_.push_back(command);
    if (api != 0x00040003) violation("PXP API is not 4.3");
    if (16 + length != in_size - 36) violation("PXP length does not match the message");
    // Stream id: valid, type 0, session 0xF in 17:2.
    if (stream != (1u | 0xFu << 2)) violation("stream id is not valid/type 0/session 15");
    ServiceBytes r;
    uint32_t flags = 0;
    uint64_t reply_handle = handle;
    if (pending_replies > 0) {
      --pending_replies;
      pending_given_ = true;
      flags = 1;
      reply_handle = kHandle;
    } else {
      pending_given_ = false;
      svc_put32(r, 0x00040003);
      svc_put32(r, wrong_command ? command + 1 : command);
      if (command == 0x36) {
        if (length != 60 || svc_get32(p + 16) != 2 || svc_get32(p + 20) != 0 || svc_get32(p + 24) != 0) violation("init session not ARB, sub 0, flags 0");
        for (uint32_t i = 0; i < 12; ++i)
          if (svc_get32(p + 28 + 4 * i) != 0) violation("init session reserved dword not 0");
        svc_put32(r, init_status);
        svc_put32(r, short_reply ? 4 : 32);
        for (int i = 0; i < (short_reply ? 1 : 8); ++i) svc_put32(r, 0);
        if (init_status == 0 && sip_sets) time.at(sip_set_us, [this] { gt.poke_bits(kcr + kSip, 1u << 15); });
      } else if (command == 0x07) {
        if (length != 12) violation("invalidate stream key not 3 reserved dwords");
        log.add("invalidate");
        svc_put32(r, invalidate_status);
        svc_put32(r, 4);
        svc_put32(r, 0);
        if (invalidate_status == 0 && reset_completes) {
          std::function<void(uint32_t)> fire = raise;
          time.at(reset_complete_us, [fire] {
            if (fire) fire(1u << 3);
          });
        }
      } else {
        violation("unknown PXP command");
      }
    }
    ServiceBytes m;
    svc_put32(m, 0xA578875A);
    m.push_back(17);
    m.push_back(0);
    m.push_back(1);
    m.push_back(0);
    svc_put64(m, wrong_session ? session ^ 1 : session);
    svc_put64(m, reply_handle);
    svc_put32(m, static_cast<uint32_t>(36 + r.size()));
    svc_put32(m, flags);
    svc_put32(m, gsc_header_status);
    m.insert(m.end(), r.begin(), r.end());
    std::memcpy(output.data(), m.data(), m.size());
  }

  mutable std::mutex mutex_;
  uint32_t gsc_runs_ = 0;
  bool pending_given_ = false;
  std::vector<std::vector<uint32_t>> video_batches_;
  std::vector<uint32_t> commands_;
  std::vector<uint64_t> sessions_;
  std::vector<std::string> violations_;
};

// API 4.2 through the mei PXP client (1.2): init 0x1E (mode 2, session id), invalidate 0x07.
class FakePxpMei final : public hardware::intel_uc::IUcPxpMeiClient {
 public:
  RegisterModel& gt;
  FakeDriverTime& time;
  const uint32_t kcr;
  std::function<void(uint32_t)> raise;
  bool is_bound = true, fails = false;
  uint32_t init_status = 0;
  std::vector<uint32_t> commands;
  std::vector<std::string> violations;

  FakePxpMei(RegisterModel& space, FakeDriverTime& clock, uint32_t kcr_base) : gt(space), time(clock), kcr(kcr_base) {}

  bool bound() override { return is_bound; }
  bool exchange(ConstByteView request, ByteView reply, uint32_t* received) override {
    if (fails) return false;
    if (request.size() < 16) {
      violations.push_back("short 4.2 request");
      return false;
    }
    const uint8_t* p = request.data();
    const uint32_t api = svc_get32(p), command = svc_get32(p + 4), stream = svc_get32(p + 8), length = svc_get32(p + 12);
    commands.push_back(command);
    if (api != 0x00040002) violations.push_back("API is not 4.2");
    if (16 + length != request.size()) violations.push_back("4.2 length does not match");
    ServiceBytes r;
    svc_put32(r, 0x00040002);
    svc_put32(r, command);
    if (command == 0x1E) {
      if (length != 8 || svc_get32(p + 16) != 2 || svc_get32(p + 20) != 0xF || stream != 0) violations.push_back("4.2 init not heavy ARB for session 15");
      svc_put32(r, init_status);
      svc_put32(r, 0);
      if (init_status == 0) gt.poke_bits(kcr + 0x260, 1u << 15);
    } else if (command == 0x07) {
      if (length != 12 || stream != (1u | 0xFu << 2)) violations.push_back("4.2 invalidate");
      svc_put32(r, 0);
      svc_put32(r, 4);
      svc_put32(r, 0);
      std::function<void(uint32_t)> fire = raise;
      time.at(1000, [fire] {
        if (fire) fire(1u << 3);
      });
    } else {
      violations.push_back("unknown 4.2 command");
    }
    if (r.size() > reply.size()) return false;
    std::memcpy(reply.data(), r.data(), r.size());
    *received = static_cast<uint32_t>(r.size());
    return true;
  }
};

// --- HDCP (2.2, 2.3)
class FakeHdcpFirmware final : public hardware::intel_uc::IUcHdcpTransport {
 public:
  std::map<uint32_t, uint32_t> status;   // command -> status to answer
  bool km_stored = false;
  bool wrong_api = false, wrong_command = false;
  int32_t length_delta = 0;              // added to the reply's data length (the bytes really follow)
  bool content_type_supported = true;
  bool flip_km_flag = false;             // answer "verify certificate" with the other km-stored flag than the length says
  std::vector<ServiceBytes> requests;
  std::vector<std::string> violations;
  hardware::intel_uc::UcHdcpStatus transport_result = hardware::intel_uc::UcHdcpStatus::Ok;

  static uint8_t pattern(uint32_t command, uint32_t i) { return static_cast<uint8_t>(command * 7 + i * 13 + 1); }

  ServiceBytes answer(const ServiceBytes& q) {
    requests.push_back(q);
    if (q.size() < 20) {
      violations.push_back("HDCP request shorter than header and port");
      return {};
    }
    const uint32_t api = svc_get32(q.data()), command = svc_get32(q.data() + 4), st = svc_get32(q.data() + 8), length = svc_get32(q.data() + 12);
    if (api != 0x00010000) violations.push_back("HDCP API version");
    if (st != 0) violations.push_back("request status not 0");
    if (16 + length != q.size()) violations.push_back("HDCP length does not match");
    if (q[16] != 1 || q[19] != 0) violations.push_back("port type not integrated or reserved byte set");
    const uint32_t data = static_cast<uint32_t>(q.size()) - 20;
    uint32_t want = 0;
    uint32_t reply = 0;
    switch (command) {
      case 0x31000: want = 1; reply = 11; if (q[20] != 1 && q[20] != 2) violations.push_back("protocol"); break;
      case 0x31001: want = 522 + 8 + 3; reply = km_stored ? 36 : 132; break;
      case 0x31002: want = 32; break;
      case 0x31003: want = 16; break;
      case 0x31004: want = 0; reply = 8; break;
      case 0x31005: want = 32; break;
      case 0x31006: want = 0; reply = 24; break;
      case 0x31007: want = 1; break;
      case 0x31008: want = 2 + 3 + 16 + 155; reply = 17; break;
      case 0x31009: {
        const uint32_t k = data >= 37 ? (uint32_t{q[20 + 35]} << 8 | q[20 + 36]) : 0;
        want = 3 + 32 + 2 + 2 * k;
        break;
      }
      case 0x3100A: want = 0; break;
      default: violations.push_back("unknown HDCP command"); break;
    }
    if (data != want) violations.push_back("HDCP request data length for " + std::to_string(command));
    const auto found = status.find(command);
    const uint32_t answer_status = found == status.end() ? 0 : found->second;
    ServiceBytes r;
    svc_put32(r, wrong_api ? 0x00020000 : 0x00010000);
    svc_put32(r, wrong_command ? command + 1 : command);
    svc_put32(r, answer_status);
    const uint32_t body = answer_status == 0 ? reply : 0;
    svc_put32(r, static_cast<uint32_t>(static_cast<int32_t>(4 + body) + length_delta));
    r.insert(r.end(), q.begin() + 16, q.begin() + 20);   // the port
    for (uint32_t i = 0; i < body; ++i) r.push_back(pattern(command, i));
    if (command == 0x31001 && body != 0) {
      r[20] = (km_stored != flip_km_flag) ? 1 : 0;
      r[21] = r[22] = r[23] = 0;
    }
    if (command == 0x31008 && body != 0) r[20] = content_type_supported ? 1 : 0;
    if (length_delta > 0) r.resize(r.size() + static_cast<size_t>(length_delta), 0);
    return r;
  }

  hardware::intel_uc::UcHdcpStatus exchange(ConstByteView request, ByteView reply, uint32_t* reply_bytes) override {
    if (transport_result != hardware::intel_uc::UcHdcpStatus::Ok) return transport_result;
    const ServiceBytes r = answer(ServiceBytes(request.begin(), request.end()));
    if (r.size() > reply.size()) return hardware::intel_uc::UcHdcpStatus::BadReply;
    if (!r.empty()) std::memcpy(reply.data(), r.data(), r.size());
    *reply_bytes = static_cast<uint32_t>(r.size());
    return hardware::intel_uc::UcHdcpStatus::Ok;
  }
};

// --- Late binding (3)
class FakePcode final : public hardware::intel_uc::IUcPcodeMailbox {
 public:
  uint32_t fans = 2;
  bool fails = false;
  std::vector<std::string> violations;
  bool read(uint32_t command, uint32_t param1, uint32_t param2, uint32_t* value) override {
    if (command != 0x7D || param1 != 4 || param2 != 0) violations.push_back("not the fan-count read");
    if (fails) return false;
    *value = fans;
    return true;
  }
};

class FakeLateBindMei final : public hardware::intel_uc::IUcLateBindMei {
 public:
  FakeDriverTime& time;
  bool v2 = true;
  uint64_t bound_after_us = 0;
  uint32_t mtu_v1 = 4096, mtu_v2 = 512;
  uint32_t busy_sends = 0;        // the first this many sends are "busy"
  bool send_error = false, receive_timeout = false;
  uint32_t status = 0;            // firmware status
  uint8_t mkhi_result = 0;
  bool not_response = false, wrong_command = false, header_only = false;
  uint32_t fail_chunk = ~0u;      // answer this chunk (0-based) with `status` only
  std::vector<ServiceBytes> sent;
  std::vector<uint64_t> send_times;
  ServiceBytes assembled;         // the payload as the CSC put it together
  std::vector<std::string> violations;

  explicit FakeLateBindMei(FakeDriverTime& clock) : time(clock) {}

  bool bound() override { return time.now_us() >= bound_after_us; }
  bool has_client(hardware::intel_uc::UcMeiClient client) override { return client == hardware::intel_uc::UcMeiClient::Mkhi || v2; }
  uint32_t mtu(hardware::intel_uc::UcMeiClient client) override { return client == hardware::intel_uc::UcMeiClient::Mkhi ? mtu_v1 : mtu_v2; }

  hardware::intel_uc::UcMeiResult send(hardware::intel_uc::UcMeiClient client, ConstByteView message, uint64_t timeout_us) override {
    if (timeout_us != 3'000'000) violations.push_back("send timeout is not 3 s");
    send_times.push_back(time.now_us());
    if (busy_sends > 0) {
      --busy_sends;
      return hardware::intel_uc::UcMeiResult::Busy;
    }
    if (send_error) return hardware::intel_uc::UcMeiResult::Error;
    sent.emplace_back(message.begin(), message.end());
    last_client_ = client;
    const uint8_t* p = message.data();
    if (client == hardware::intel_uc::UcMeiClient::LateBinding) {
      if (!v2) violations.push_back("v2 message without the client");
      if (message.size() > mtu_v2) violations.push_back("v2 message above the MTU");
      if (message.size() < 28) {
        violations.push_back("short v2 message");
      } else {
        if (svc_get32(p) != 1 || p[4] != 0 || p[5] || p[6] || p[7]) violations.push_back("v2 header");
        if (svc_get32(p + 8) != 1) violations.push_back("v2 type is not fan control");
        const uint32_t flags = svc_get32(p + 12), total = svc_get32(p + 20), chunk = svc_get32(p + 24);
        if (flags & 1) violations.push_back("persistent flag set");
        const bool first = assembled.empty();
        if (((flags >> 1) & 1) != (first ? 1u : 0u)) violations.push_back("first-chunk flag wrong");
        if (chunk + 28 != message.size()) violations.push_back("v2 chunk size does not match");
        assembled.insert(assembled.end(), p + 28, p + 28 + chunk);
        const bool last = assembled.size() == total;
        if (((flags >> 2) & 1) != (last ? 1u : 0u)) violations.push_back("last-chunk flag wrong");
        if (svc_get32(p + 16) != 0) violations.push_back("v2 reserved not 0");
      }
    } else {
      if (message.size() > mtu_v1) violations.push_back("v1 message above the MTU");
      if (message.size() < 24 || p[0] != 0x30 || p[1] != 0x12 || p[2] || p[3]) {
        violations.push_back("v1 MKHI header");
      } else {
        if (svc_get32(p + 4) != 1 || (svc_get32(p + 8) & 1) || svc_get32(p + 12) || svc_get32(p + 16)) violations.push_back("v1 fields");
        if (svc_get32(p + 20) + 24 != message.size()) violations.push_back("v1 payload size");
        assembled.assign(p + 24, p + message.size());
      }
    }
    return hardware::intel_uc::UcMeiResult::Ok;
  }

  hardware::intel_uc::UcMeiResult receive(hardware::intel_uc::UcMeiClient client, ByteView buffer, uint32_t* received, uint64_t timeout_us) override {
    if (timeout_us != 3'000'000) violations.push_back("receive timeout is not 3 s");
    if (client != last_client_) violations.push_back("receive on another client");
    if (receive_timeout) return hardware::intel_uc::UcMeiResult::Timeout;
    ServiceBytes r;
    if (client == hardware::intel_uc::UcMeiClient::LateBinding) {
      const uint32_t chunk_index = static_cast<uint32_t>(sent.size()) - 1;
      const uint32_t st = (fail_chunk == ~0u || fail_chunk == chunk_index) ? status : 0;
      svc_put32(r, wrong_command ? 2 : 1);
      r.push_back(not_response ? 0 : 1);
      r.push_back(0), r.push_back(0), r.push_back(0);
      svc_put32(r, st);
      if (!(header_only && st != 0)) {
        svc_put32(r, 1);
        svc_put32(r, 0);
        svc_put32(r, 0);
      }
    } else {
      r = {0x30, static_cast<uint8_t>(wrong_command ? 0x93 : 0x92), 0, mkhi_result};
      if (!(header_only && mkhi_result != 0)) {
        svc_put32(r, 1);
        svc_put32(r, 0);
        svc_put32(r, 0);
        svc_put32(r, status);
      }
    }
    if (r.size() > buffer.size()) return hardware::intel_uc::UcMeiResult::Error;
    std::memcpy(buffer.data(), r.data(), r.size());
    *received = static_cast<uint32_t>(r.size());
    return hardware::intel_uc::UcMeiResult::Ok;
  }

 private:
  hardware::intel_uc::UcMeiClient last_client_ = hardware::intel_uc::UcMeiClient::Mkhi;
};

// --- System controller mailbox (4.1, 4.2)
class FakeSysctrl {
 public:
  static constexpr uint32_t kRemap = 0x280008, kCtrl = 0x280000 + 0xDB000 + 0x10, kData = 0x280000 + 0xDB000 + 0x14;
  static constexpr uint32_t kBusy = 1u << 31, kReady = 1u << 29, kPhase = 1u << 24;

  RegisterModel& bar;
  // The controller's answer: reply data (after the header) for a request, and the result byte.
  std::function<ServiceBytes(uint8_t group, uint8_t command, const ServiceBytes& data)> handler;
  uint8_t result = 0;
  bool respond = true, take_frames = true;
  bool flip_response_bit = false, wrong_group = false, skip_frame = false;
  uint32_t extra_frames = 0;
  struct Request {
    uint8_t group = 0, command = 0;
    ServiceBytes data;
  };
  std::vector<Request> requests;
  std::vector<std::string> violations;

  explicit FakeSysctrl(RegisterModel& space) : bar(space) {
    bar.define(kRemap);
    bar.define(kCtrl).on_write([this](uint64_t v) { on_ctrl(static_cast<uint32_t>(v)); });
    for (uint32_t d = 0; d < 4; ++d) bar.define(kData + 4 * d);
  }

 private:
  bool mapped() const { return ((bar.peek(kRemap) >> 16) & 0xFF) == 3; }

  void on_ctrl(uint32_t v) {
    if (v & kBusy) {
      if (!mapped() || !take_frames) return;   // nobody takes it: run/busy stays set
      const uint32_t frame = (v >> 16) & 0x3F, last = (v >> 8) & 0x3F, phase = v & kPhase;
      if ((v & 0xFF) != 5) violations.push_back("command field is not 5");
      if (frame == 0) {
        if (phase == last_phase_) violations.push_back("phase not toggled for a new message");
        incoming_.clear();
        message_phase_ = phase;
        expected_ = 0;
      } else if (phase != message_phase_) {
        violations.push_back("phase changed inside a message");
      }
      if (frame != expected_) violations.push_back("frames out of order");
      ++expected_;
      for (uint32_t d = 0; d < 4; ++d) svc_put32(incoming_, static_cast<uint32_t>(bar.peek(kData + 4 * d)));
      bar.poke(kCtrl, v & ~kBusy);
      if (frame == last) finish(phase);
      return;
    }
    // The host cleared "response ready": the next frame, if any.
    if (!(v & kReady) && next_ < outgoing_frames_) present(next_);
  }

  void finish(uint32_t phase) {
    last_phase_ = phase;
    Request q;
    const uint32_t header = svc_get32(incoming_.data());
    q.group = static_cast<uint8_t>(header & 0xFF);
    q.command = static_cast<uint8_t>((header >> 8) & 0x7F);
    if (header & 0xFFFF8000u) violations.push_back("request header has bits above 14 set");
    q.data.assign(incoming_.begin() + 4, incoming_.end());
    requests.push_back(q);
    if (!respond) return;
    ServiceBytes data = handler ? handler(q.group, q.command, q.data) : ServiceBytes();
    outgoing_.clear();
    svc_put32(outgoing_, uint32_t{wrong_group ? static_cast<uint8_t>(q.group ^ 1) : q.group} | uint32_t{q.command} << 8 |
                             (flip_response_bit ? 0u : 1u << 15) | uint32_t{result} << 24);
    outgoing_.insert(outgoing_.end(), data.begin(), data.end());
    outgoing_frames_ = static_cast<uint32_t>((outgoing_.size() + 15) / 16) + extra_frames;
    outgoing_.resize(outgoing_frames_ * 16, 0);
    next_ = 0;
    present(0);
  }

  void present(uint32_t frame) {
    const uint32_t shown = skip_frame && frame == 1 ? 2 : frame;
    for (uint32_t d = 0; d < 4; ++d) bar.poke(kData + 4 * d, svc_get32(outgoing_.data() + frame * 16 + 4 * d));
    bar.poke(kCtrl, kReady | shown << 16 | (outgoing_frames_ - 1) << 8 | 5 | last_phase_);
    next_ = frame + 1;
  }

  ServiceBytes incoming_, outgoing_;
  uint32_t expected_ = 0, message_phase_ = 0, last_phase_ = 0, outgoing_frames_ = 0, next_ = 0;
};

}  // namespace drivertest
