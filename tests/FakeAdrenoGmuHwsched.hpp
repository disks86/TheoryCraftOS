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
// A model of the GMU firmware in KGSL's hardware-scheduling mode, written from docs/Hardware/Qualcomm/AdrenoGmu.Hfi.md sections 4, 9.1, 9.2,
// 9.4 and 9.8 (not from the driver). It sits on FakeAdrenoGmuFirmware (the queues and acknowledgements) and adds:
//
// - START: before acknowledging it the model sends `start_requests` one at a time; a MEM_ALLOC or GMU_CNTR_REGISTER waits for the host's reply
//   (header type 1, the same id, the request header echoed), every other message is followed at once by the next. The acknowledgement of START
//   comes when the last request is done. A START with NOP|RECORD is acknowledged without running anything (recorded for replay).
// - MEM_ALLOC replies are checked: the request header echoed, host_mem_handle = gmu_mem_handle, the GMU address aligned as asked, the size at
//   least what was asked, and a GMU address exactly when the flags ask for GMU access; every violation is recorded.
// - Warm boot: GET_VALUE(GMU_WARMBOOT) answers `warmboot_supported`; WARMBOOT_CMD SET_SCRATCH opens a recording for the scratch address, into
//   which every following message carrying RECORD goes; a message that should be recorded (any id but START, GET_VALUE, GX_BW_PERF_VOTE,
//   WARMBOOT_CMD) without RECORD while a recording is open, or one of those four with RECORD, is a violation; QUERY_SCRATCH succeeds when the
//   recording holds messages; EXEC_SCRATCH succeeds when the scratch holds a closed recording and counts a replay (it sends no requests: the
//   firmware replays its allocations itself).
//
// Assumptions of this model: requests are sent one at a time (the document does not say whether the firmware waits for each reply); a failed
// QUERY_SCRATCH or EXEC_SCRATCH answers dword 2 = 1 (the document does not give the firmware's failure code).
#pragma once
#include <stdint.h>
#include <map>
#include <string>
#include <vector>
#include "FakeAdrenoGmuFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHwschedServer.hpp"

namespace drivertest {

class FakeAdrenoGmuHwsched {
 public:
  using Words = std::vector<uint32_t>;
  static constexpr uint32_t kContextBad = 150;
  static constexpr uint32_t kMemAlloc = 20, kCntrRegister = 110, kStart = 10, kGetValue = 12, kGxBwPerfVote = 30, kWarmboot = 154;
  static constexpr uint32_t kNop = 1u << 18, kRecord = 1u << 19;

  explicit FakeAdrenoGmuHwsched(FakeAdrenoGmuFirmware& firmware) : fw_(firmware) {
    fw_.intercept = [this](const FakeAdrenoGmuFirmware::Message& m) { return on_message(m); };
  }

  // A request of the GMU, header first. `make_*` give whole messages with the next GMU sequence number.
  Words make_mem_alloc(uint32_t kind, uint32_t flags, uint32_t bytes, uint32_t handle, uint32_t align = 0, bool legacy = false) {
    Words w{0, legacy ? 0u : 1u, 0, 0, flags, kind, 0, handle, 0, bytes};
    if (!legacy) w.push_back(align);
    w[0] = header(kMemAlloc, static_cast<uint32_t>(w.size()));
    return w;
  }
  Words make_counter(uint32_t group, uint32_t countable) { return {header(kCntrRegister, 3), group, countable}; }
  Words make_message(uint32_t id, Words payload) {
    payload.insert(payload.begin(), header(id, static_cast<uint32_t>(payload.size()) + 1));
    return payload;
  }

  std::vector<Words> start_requests;   // sent while START waits
  bool warmboot_supported = false;
  bool start_answers = true;            // false: START is never acknowledged
  bool hung_start = false;              // START's acknowledgement carries dword 2 = 0xffffffff
  bool warmboot_value_unknown = false;  // GET_VALUE(GMU_WARMBOOT) answers HFI 2.5 status 8 (no entry)
  // FEATURE_CTRL answers by feature id (others: success).
  std::map<uint32_t, FakeAdrenoGmuFirmware::Answer> feature_answers;
  // The n-th command of the host (0-based, replies not counted) is answered with dword 2 = 1.
  int fail_command = -1;
  uint32_t commands = 0;

  // What the model saw.
  struct Reply {
    uint32_t id;
    Words words;   // header first
  };
  std::vector<Reply> replies;
  std::vector<std::string> violations;
  uint32_t starts_executed = 0, starts_recorded = 0, replays = 0;
  std::map<uint32_t, std::vector<uint32_t>> recordings;   // scratch GMU address -> ids recorded, in order
  std::map<uint32_t, bool> closed;                         // scratch -> QUERY_SCRATCH succeeded
  std::vector<uint32_t> record_flags;                      // ids of every message that carried RECORD

  // GMU-to-host sequence numbers (separate from the host's).
  uint32_t header(uint32_t id, uint32_t dwords) { return FakeAdrenoGmuFirmware::header_of(id, dwords, 0, ++gmu_sequence_ & 0xfff); }
  // Sends a message to the host now (for the after-start dispatch). A CONTEXT_BAD expects a reply echoing its header.
  void push(const Words& words) {
    if ((words[0] & 0xff) == kContextBad) context_bad_headers_.push_back(words[0]);
    fw_.send_to_host(words);
  }
  // false: replies nobody asked for are recorded, not violations (tests that call the server directly).
  bool strict_replies = true;

 private:
  static bool never_recorded(uint32_t id) { return id == kStart || id == kGetValue || id == kGxBwPerfVote || id == kWarmboot; }

  void ack(const FakeAdrenoGmuFirmware::Message& m, uint32_t value, uint32_t status = 0) {
    FakeAdrenoGmuFirmware::Answer answer;
    answer.error = value;
    answer.status = status;
    fw_.send_to_host(fw_.acknowledgement(m, answer));
  }

  void check_recording(const FakeAdrenoGmuFirmware::Message& m) {
    const bool record = (m.header & kRecord) != 0;
    if (record) record_flags.push_back(m.id);
    if (record && never_recorded(m.id) && !(m.id == kStart && (m.header & kNop))) violations.push_back("RECORD on " + std::to_string(m.id));
    if (open_ != 0 && !record && !never_recorded(m.id)) violations.push_back("not recorded: " + std::to_string(m.id));
    if (open_ != 0 && record) recordings[open_].push_back(m.id);
  }

  void next_request() {
    while (next_ < start_requests.size()) {
      const Words& request = start_requests[next_++];
      fw_.send_to_host(request);
      const uint32_t id = request[0] & 0xff;
      if (id == kMemAlloc || id == kCntrRegister) {
        waiting_ = request;
        return;
      }
    }
    // Every request is done: acknowledge START.
    if (start_pending_) {
      start_pending_ = false;
      ++starts_executed;
      ack(start_, hung_start ? 0xffffffffu : 0);
    }
  }

  void check_mem_alloc_reply(const Words& reply) {
    const Words& r = waiting_;
    const bool legacy = r.size() == 10;
    const uint32_t want = legacy ? 10u : 11u;   // header, request header, descriptor
    if (reply.size() != want) {
      violations.push_back("MEM_ALLOC reply of " + std::to_string(reply.size()) + " dwords");
      return;
    }
    if (reply[1] != r[0]) violations.push_back("MEM_ALLOC reply echoes another header");
    const uint32_t flags = reply[4], kind = reply[5], host_handle = reply[6], gmu_handle = reply[7], gmu_address = reply[8], bytes = reply[9];
    if (flags != r[4] || kind != r[5] || gmu_handle != r[7]) violations.push_back("MEM_ALLOC reply changed the descriptor");
    if (host_handle != gmu_handle) violations.push_back("MEM_ALLOC not served (host handle)");
    if (bytes != r[9]) violations.push_back("MEM_ALLOC reply changed the size");
    const bool gmu = (flags & hardware::adreno_gmu::kMemGmuAccess) || hardware::adreno_gmu::is_mmio_kind(kind);
    if (gmu != (gmu_address != 0)) violations.push_back("MEM_ALLOC GMU address against the flags");
    const uint32_t align_log2 = legacy ? 0 : (r[10] & 0xff);
    if (gmu_address & ((uint64_t{1} << (align_log2 < 12 ? 12 : align_log2)) - 1)) violations.push_back("MEM_ALLOC GMU address misaligned");
    const uint64_t gpu = uint64_t{reply[2]} | (uint64_t{reply[3]} << 32);
    if (((flags & hardware::adreno_gmu::kMemGpuAccess) != 0) != (gpu != 0)) violations.push_back("MEM_ALLOC GPU address against the flags");
  }

  bool on_message(const FakeAdrenoGmuFirmware::Message& m) {
    check_recording(m);
    Words words{m.header};
    words.insert(words.end(), m.payload.begin(), m.payload.end());
    if (m.type == 1) {   // a reply of the host
      replies.push_back({m.id, words});
      if (m.id == kContextBad && !context_bad_headers_.empty()) {
        if (words.size() != 3 || words[1] != context_bad_headers_.front()) violations.push_back("bad CONTEXT_BAD reply");
        context_bad_headers_.erase(context_bad_headers_.begin());
        return true;
      }
      if (!strict_replies && waiting_.empty()) return true;
      if (waiting_.empty() || m.payload.empty() || m.id != (waiting_[0] & 0xff)) {
        violations.push_back("unexpected reply " + std::to_string(m.id));
        return true;
      }
      if (m.id == kMemAlloc) check_mem_alloc_reply(words);
      if (m.id == kCntrRegister && (words.size() != 6 || words[1] != waiting_[0])) violations.push_back("bad counter reply");
      waiting_.clear();
      next_request();
      return true;
    }
    if (fail_command >= 0 && commands++ == static_cast<uint32_t>(fail_command)) {
      ack(m, 1, 1);
      return true;
    }
    if (m.id == kGetValue && !m.payload.empty() && m.payload[0] == 125) {
      if (warmboot_value_unknown) ack(m, 0, 8);
      else ack(m, warmboot_supported ? 1 : 0);
      return true;
    }
    if (m.id == 11 && !m.payload.empty() && feature_answers.count(m.payload[0])) {
      const FakeAdrenoGmuFirmware::Answer& a = feature_answers[m.payload[0]];
      ack(m, a.error, a.status);
      return true;
    }
    if (m.id == kWarmboot && m.payload.size() >= 4) {
      const uint32_t op = m.payload[1], scratch = m.payload[2];
      if (op == 0) {
        open_ = scratch;
        recordings[scratch].clear();
        closed[scratch] = false;
        ack(m, 0);
      } else if (op == 2) {
        const bool ok = open_ == scratch && !recordings[scratch].empty();
        closed[scratch] = ok;
        open_ = 0;
        ack(m, ok ? 0 : 1);
      } else if (op == 1) {
        const bool ok = closed.count(scratch) && closed[scratch];
        replays += ok;
        ack(m, ok ? 0 : 1);
      } else {
        ack(m, 1);
      }
      return true;
    }
    if (m.id == kStart) {
      if (m.header & kNop) {
        ++starts_recorded;
        ack(m, 0);
        return true;
      }
      if (!start_answers) return true;
      start_ = m;
      start_pending_ = true;
      next_ = 0;
      next_request();
      return true;
    }
    return false;   // the base model acknowledges it
  }

  FakeAdrenoGmuFirmware& fw_;
  uint32_t gmu_sequence_ = 0;
  size_t next_ = 0;
  Words waiting_;
  FakeAdrenoGmuFirmware::Message start_{};
  bool start_pending_ = false;
  uint32_t open_ = 0;
  std::vector<uint32_t> context_bad_headers_;
};

// The family unit's side for MEM_ALLOC: host memory, GPU addresses from a counter; fails the n-th call when asked.
class FakeAdrenoGmuRequestMemory final : public hardware::adreno_gmu::IAdrenoGmuRequestMemory {
 public:
  struct Call {
    uint32_t kind, flags, bytes, gmu_address;
    bool registers;
  };
  bool allocate(uint32_t kind, uint32_t flags, uint32_t bytes, uint32_t gmu_address, Buffer* out) override {
    return make(kind, flags, bytes, gmu_address, false, out);
  }
  bool map_registers(uint32_t kind, uint32_t bytes, uint32_t gmu_address, Buffer* out) override {
    if (!mmio_present) {
      calls.push_back({kind, 0, bytes, gmu_address, true});
      return false;
    }
    return make(kind, 0, bytes, gmu_address, true, out);
  }
  void release(const Buffer& buffer) override {
    if (!live.count(buffer.cookie)) violations.push_back("release of an unknown buffer");
    live.erase(buffer.cookie);
    ++releases;
  }
  int fail_at = -1;
  bool mmio_present = true;
  std::vector<Call> calls;
  std::map<uint64_t, std::vector<uint8_t>> live;
  std::vector<std::string> violations;
  uint32_t releases = 0;

 private:
  bool make(uint32_t kind, uint32_t flags, uint32_t bytes, uint32_t gmu_address, bool registers, Buffer* out) {
    calls.push_back({kind, flags, bytes, gmu_address, registers});
    if (fail_at >= 0 && calls.size() - 1 == static_cast<size_t>(fail_at)) return false;
    if (bytes == 0 || (bytes & 0xfff) || (gmu_address & 0xfff)) violations.push_back("bad allocation");
    const uint64_t cookie = ++next_cookie_;
    std::vector<uint8_t>& memory = live[cookie];
    memory.assign(bytes, 0xa5);   // not zeroed: the server zeroes when the request asks
    out->host = registers ? ByteView() : ByteView(memory.data(), bytes);
    out->gpu_address = (flags & hardware::adreno_gmu::kMemGpuAccess) ? 0x100000000ull + cookie * 0x100000 : 0;
    out->cookie = cookie;
    return true;
  }
  uint64_t next_cookie_ = 0;
};

class FakeAdrenoGmuCounters final : public hardware::adreno_gmu::IAdrenoGmuCounters {
 public:
  bool reserve(uint32_t group, uint32_t countable, uint32_t* low, uint32_t* high) override {
    reserved.push_back({group, countable});
    if (!free) return false;
    *low = 0x3c0 + 2 * static_cast<uint32_t>(reserved.size());
    *high = *low + 1;
    return true;
  }
  void release(uint32_t group, uint32_t countable) override { released.push_back({group, countable}); }
  bool free = true;
  std::vector<std::pair<uint32_t, uint32_t>> reserved, released;
};

class FakeAdrenoGmuHwschedEvents final : public hardware::adreno_gmu::IAdrenoGmuHwschedEvents {
 public:
  void retired(const hardware::adreno_gmu::TsRetire& r) override { retires.push_back(r); }
  uint32_t context_bad(const hardware::adreno_gmu::ContextBad& bad) override {
    faults_seen.push_back(bad.graphics.context);
    return context_bad_answer;
  }
  void fault(const hardware::adreno_gmu::GmuErrorReport& report) override { errors.push_back(report); }
  void drain_trace() override { ++trace_drains; }
  bool scale_gmu(uint32_t level) override {
    scales.push_back(level);
    return level < gmu_levels;
  }
  void priority_updated(const hardware::adreno_gmu::PriorityUpdateDone& d) override { priorities.push_back(d); }
  void syncobj_query(const hardware::adreno_gmu::SyncobjQuery& q) override { queries.push_back(q); }

  std::vector<hardware::adreno_gmu::TsRetire> retires;
  std::vector<uint32_t> faults_seen;
  uint32_t context_bad_answer = 0;
  std::vector<hardware::adreno_gmu::GmuErrorReport> errors;
  uint32_t trace_drains = 0;
  std::vector<uint32_t> scales;
  uint32_t gmu_levels = 4;
  std::vector<hardware::adreno_gmu::PriorityUpdateDone> priorities;
  std::vector<hardware::adreno_gmu::SyncobjQuery> queries;
};

}  // namespace drivertest
