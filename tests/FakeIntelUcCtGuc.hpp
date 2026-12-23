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

// The GuC's side of the CT channel (docs/Hardware/Intel/GuCHuC.md 8.5, 8.6, 8.7), on top of the shim model of FakeIntelUcGuc.hpp, for the
// GuC/HuC unit's tests. Written from the document: offsets, keys and actions are typed in from its tables, not taken from the unit's headers.
//
// What it does:
//   - answers HOST2GUC_SELF_CFG over MMIO (DATA0 = 1 key taken) and records the six addresses and sizes; HOST2GUC_CONTROL_CTB(1) checks that
//     all six were given, that the rings are multiples of 4 KiB and that the memory is mapped, then enables the channel (DATA0 = 0);
//   - on every doorbell while enabled, reads the H2G ring from its own head to the descriptor's tail, skipping zero dwords (empty CT
//     headers), checks each message (format HXG, origin host, type request or fast request, length inside what was published) and hands it
//     to `on_message`, which returns the G2H messages to post; then writes its head back to the H2G descriptor;
//   - posts G2H messages at its own tail, wrapping dword by dword at the ring end, after checking the space against the host's head (a
//     message that does not fit is a violation: the host promised that much credit); post() may also be called by a test at any time
//     (for events), post_later() schedules one on the fake clock.
//
// Assumptions of this model (not stated in the document):
//   - The GuC processes H2G messages as soon as the doorbell rings, and its answers to them are in the G2H ring when the doorbell write
//     returns (unless the test delays them with post_later()).
//   - A doorbell is told apart from an MMIO request by data register 0: an MMIO request has the origin bit clear and is not 0; anything
//     else (the last answer still there) is a CT doorbell.
//   - The H2G descriptor's head is written by the GuC after each batch, as a dword index.
#pragma once
#include <stdint.h>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"

namespace drivertest {

class FakeIntelUcCtGuc {
 public:
  struct Message {
    uint16_t fence = 0;
    std::vector<uint32_t> hxg;   // HXG header and the dwords after it
  };

  FakeIntelUcGuc& guc;
  FakeIntelUcGgtt& ggtt;
  // A message the host sent; returns what the GuC posts in reply. Default: a request gets RESPONSE_SUCCESS with DATA0 0; anything else
  // gets nothing.
  std::function<std::vector<Message>(const Message&)> on_message;
  // MMIO requests other than SELF_CFG and CONTROL_CTB (the reply dwords); default: RESPONSE_FAILURE "unknown action".
  std::function<std::vector<uint32_t>(const std::vector<uint32_t>&)> other_mmio;
  int refuse_self_cfg_at = -1;     // answer DATA0 0 to the n-th SELF_CFG (0-based)
  bool refuse_control = false;     // answer CONTROL_CTB with DATA0 1

  static constexpr uint32_t kSuccess = 0xF0000000u, kFailure = 0xE0000000u, kBusy = 0xB0000000u, kRetry = 0xD0000000u, kEvent = 0x90000000u;

  FakeIntelUcCtGuc(FakeIntelUcGuc& shim, FakeIntelUcGgtt& memory) : guc(shim), ggtt(memory) {
    guc.mmio = [this](const std::vector<uint32_t>& request) { return doorbell(request); };
    guc.on_reset = [this] { guc_reset(); };
  }

  // The GuC was reset: the channel is gone (a new registration is needed) and nothing stalls any more.
  void guc_reset() {
    std::lock_guard<std::mutex> guard(mutex_);
    enabled_ = false;
    stalled_ = false;
    ++resets_;
  }
  uint32_t resets() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return resets_;
  }

  static Message reply_success(uint16_t fence, uint32_t data0, std::vector<uint32_t> more = {}) {
    Message m{fence, {kSuccess | (data0 & 0x0FFFFFFF)}};
    for (uint32_t d : more) m.hxg.push_back(d);
    return m;
  }
  static Message reply_failure(uint16_t fence, uint16_t error, uint16_t hint) { return Message{fence, {kFailure | uint32_t{hint & 0xFFFu} << 16 | error}}; }
  static Message reply_busy(uint16_t fence) { return Message{fence, {kBusy | 1}}; }
  static Message reply_retry(uint16_t fence) { return Message{fence, {kRetry}}; }
  static Message event(uint16_t action, std::vector<uint32_t> payload = {}, uint32_t data0 = 0) {
    Message m{0, {kEvent | (data0 & 0xFFF) << 16 | action}};
    for (uint32_t d : payload) m.hxg.push_back(d);
    return m;
  }

  // Posts a message to the G2H ring now. False (and a violation) when it does not fit.
  bool post(const Message& message) {
    std::lock_guard<std::mutex> guard(mutex_);
    return post_locked(message);
  }
  void post_later(uint64_t after_us, const Message& message) {
    guc.time.at(after_us, [this, message] { (void)post(message); });
  }
  // Writes raw dwords into the G2H ring at the model's tail and publishes them (for malformed messages).
  void post_raw(const std::vector<uint32_t>& dwords) {
    std::lock_guard<std::mutex> guard(mutex_);
    for (uint32_t d : dwords) {
      store(g2h_ring_ + 4ull * g2h_tail_, d);
      g2h_tail_ = (g2h_tail_ + 1) % (g2h_size_ / 4);
    }
    store(g2h_desc_ + 4, g2h_tail_);
  }
  // Writes a G2H or H2G descriptor dword directly (status or indices out of range).
  void poke_g2h_descriptor(uint32_t index, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    store(g2h_desc_ + 4ull * index, value);
  }
  void poke_h2g_descriptor(uint32_t index, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    store(h2g_desc_ + 4ull * index, value);
  }
  uint32_t h2g_descriptor(uint32_t index) {
    std::lock_guard<std::mutex> guard(mutex_);
    return load(h2g_desc_ + 4ull * index);
  }
  // Stop consuming H2G (the GuC hangs): messages stay in the ring, the head does not move.
  void stall(bool stalled) {
    std::lock_guard<std::mutex> guard(mutex_);
    stalled_ = stalled;
  }
  // The GuC recovers and works through what is waiting, as if the doorbell rang.
  void resume() {
    std::lock_guard<std::mutex> guard(mutex_);
    stalled_ = false;
    if (enabled_) consume_h2g();
  }

  bool enabled() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return enabled_;
  }
  std::vector<Message> received() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return received_;
  }
  std::vector<std::vector<uint32_t>> self_configs() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return self_cfg_;
  }
  uint64_t h2g_desc_ggtt() const { return h2g_desc_; }
  uint64_t h2g_ring_ggtt() const { return h2g_ring_; }
  uint64_t g2h_desc_ggtt() const { return g2h_desc_; }
  uint64_t g2h_ring_ggtt() const { return g2h_ring_; }
  uint32_t h2g_size() const { return h2g_size_; }
  uint32_t g2h_size() const { return g2h_size_; }
  // The memirq slots the GuC was given (GuCHuC.SrIov.md 7.2 step 2); 0 until then.
  uint64_t memirq_status_ggtt() const { return memirq_status_; }
  uint64_t memirq_source_ggtt() const { return memirq_source_; }
  uint32_t zero_skips() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return zero_skips_;
  }
  uint32_t control_calls(uint32_t value) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return value ? control_enable_ : control_disable_;
  }
  std::vector<std::string> violations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return violations_;
  }

 private:
  uint32_t load(uint64_t ggtt_address) {
    uint8_t* p = ggtt.at(ggtt_address, 4);
    if (!p) {
      violations_.push_back("GuC read of unmapped GGTT " + std::to_string(ggtt_address));
      return 0;
    }
    return __atomic_load_n(reinterpret_cast<uint32_t*>(p), __ATOMIC_ACQUIRE);
  }
  void store(uint64_t ggtt_address, uint32_t value) {
    uint8_t* p = ggtt.at(ggtt_address, 4);
    if (!p) {
      violations_.push_back("GuC write of unmapped GGTT " + std::to_string(ggtt_address));
      return;
    }
    __atomic_store_n(reinterpret_cast<uint32_t*>(p), value, __ATOMIC_RELEASE);
  }

  std::vector<uint32_t> doorbell(const std::vector<uint32_t>& request) {
    const bool mmio_request = request[0] != 0 && (request[0] >> 31) == 0;
    if (mmio_request) return mmio(request);
    {
      std::lock_guard<std::mutex> guard(mutex_);
      if (!enabled_) {
        violations_.push_back("CT doorbell while the channel is not enabled");
        return {};
      }
      consume_h2g();
    }
    return {};   // (nothing changes in the data registers)
  }

  std::vector<uint32_t> mmio(const std::vector<uint32_t>& request) {
    std::lock_guard<std::mutex> guard(mutex_);
    const uint32_t action = request[0] & 0xFFFF;
    const uint32_t type = request[0] >> 28 & 7;
    if (type != 0) {
      violations_.push_back("MMIO message that is not a request");
      return {kFailure | 0x4};
    }
    if (action == 0x0508) {
      self_cfg_.push_back(request);
      const uint32_t index = static_cast<uint32_t>(self_cfg_.size()) - 1;
      if (static_cast<int>(index) == refuse_self_cfg_at) return {kSuccess | 0};
      const uint32_t key = request[1] >> 16, length = request[1] & 0xFFFF;
      const uint64_t value = request[2] | uint64_t{request[3]} << 32;
      switch (key) {
        case 0x0902: h2g_ring_ = value; expect(length == 2, "H2G ring address length"); break;
        case 0x0903: h2g_desc_ = value; expect(length == 2, "H2G descriptor address length"); break;
        case 0x0904: h2g_size_ = static_cast<uint32_t>(value); expect(length == 1, "H2G size length"); break;
        case 0x0905: g2h_ring_ = value; expect(length == 2, "G2H ring address length"); break;
        case 0x0906: g2h_desc_ = value; expect(length == 2, "G2H descriptor address length"); break;
        case 0x0907: g2h_size_ = static_cast<uint32_t>(value); expect(length == 1, "G2H size length"); break;
        case 0x0900: memirq_status_ = value; expect(length == 2, "memirq status address length"); break;
        case 0x0901: memirq_source_ = value; expect(length == 2, "memirq source address length"); break;
        default: violations_.push_back("unknown SELF_CFG key"); return {kFailure | 0x4};
      }
      return {kSuccess | 1};
    }
    if (action == 0x4509) {
      if (request[1] == 1) {
        ++control_enable_;
        if (refuse_control) return {kSuccess | 1};
        const bool given = h2g_ring_ && h2g_desc_ && h2g_size_ && g2h_ring_ && g2h_desc_ && g2h_size_;
        const bool sizes = h2g_size_ % 4096 == 0 && g2h_size_ % 4096 == 0;
        const bool mapped = ggtt.at(h2g_ring_, h2g_size_) && ggtt.at(g2h_ring_, g2h_size_) && ggtt.at(h2g_desc_, 64) && ggtt.at(g2h_desc_, 64);
        expect(given, "CT enabled before all six SELF_CFG keys");
        expect(sizes, "CT ring size not a multiple of 4 KiB");
        expect(mapped, "CT memory not mapped");
        if (!(given && sizes && mapped)) return {kFailure | 0x4};
        for (uint32_t i = 0; i < 16; ++i) {
          expect(load(h2g_desc_ + 4 * i) == 0 && load(g2h_desc_ + 4 * i) == 0, "CT descriptor not zeroed before enabling");
        }
        enabled_ = true;
        h2g_head_ = 0;
        g2h_tail_ = 0;
        return {kSuccess | 0};
      }
      ++control_disable_;
      enabled_ = false;
      return {kSuccess | 0};
    }
    if (other_mmio) return other_mmio(request);
    return {kFailure | 0x30};
  }

  void expect(bool ok, const char* text) {
    if (!ok) violations_.push_back(text);
  }

  void consume_h2g() {
    if (stalled_) return;
    const uint32_t size = h2g_size_ / 4;
    const uint32_t tail = load(h2g_desc_ + 4);
    if (tail >= size) {
      violations_.push_back("H2G tail outside the ring");
      return;
    }
    while (h2g_head_ != tail) {
      const uint32_t header = load(h2g_ring_ + 4ull * h2g_head_);
      if (header == 0) {   // an empty CT header: skip
        h2g_head_ = (h2g_head_ + 1) % size;
        ++zero_skips_;
        continue;
      }
      const uint32_t length = header & 0xFF;
      const uint32_t used = (size + tail - h2g_head_) % size;
      if ((header >> 12 & 0xF) != 0) violations_.push_back("H2G message not HXG");
      if (length + 1 > used) {
        violations_.push_back("H2G message longer than what was published");
        break;
      }
      if (h2g_head_ + length + 1 > size) violations_.push_back("H2G message crosses the ring end (no zero fill)");
      Message message;
      message.fence = static_cast<uint16_t>(header >> 16);
      for (uint32_t i = 1; i <= length; ++i) message.hxg.push_back(load(h2g_ring_ + 4ull * ((h2g_head_ + i) % size)));
      h2g_head_ = (h2g_head_ + length + 1) % size;
      const uint32_t hxg = message.hxg.empty() ? 0 : message.hxg[0];
      if (hxg >> 31) violations_.push_back("H2G message with origin GuC");
      const uint32_t type = hxg >> 28 & 7;
      if (type != 0 && type != 2) violations_.push_back("H2G message neither request nor fast request");
      if (type == 2 && !(message.fence & 0x8000)) violations_.push_back("fast request with a tracked fence");
      if (type == 0 && (message.fence & 0x8000)) violations_.push_back("request with an untracked fence");
      received_.push_back(message);
      std::vector<Message> answer;
      if (on_message) {
        answer = on_message(message);
      } else if (type == 0) {
        answer.push_back(reply_success(message.fence, 0));
      }
      for (const Message& m : answer) (void)post_locked(m);
    }
    store(h2g_desc_, h2g_head_);
  }

  bool post_locked(const Message& message) {
    const uint32_t size = g2h_size_ / 4;
    if (!enabled_ || size == 0) {
      violations_.push_back("G2H post while CT is not enabled");
      return false;
    }
    const uint32_t length = static_cast<uint32_t>(message.hxg.size()) + 1;
    const uint32_t head = load(g2h_desc_);
    const uint32_t space = (size + head - g2h_tail_ - 1) % size;
    if (length > space) {
      violations_.push_back("G2H overflow: the host gave more credit than the ring holds");
      return false;
    }
    store(g2h_ring_ + 4ull * g2h_tail_, uint32_t{message.fence} << 16 | static_cast<uint32_t>(message.hxg.size()));
    for (uint32_t i = 0; i < message.hxg.size(); ++i) store(g2h_ring_ + 4ull * ((g2h_tail_ + 1 + i) % size), message.hxg[i]);
    g2h_tail_ = (g2h_tail_ + length) % size;
    store(g2h_desc_ + 4, g2h_tail_);
    return true;
  }

  mutable std::mutex mutex_;
  bool enabled_ = false, stalled_ = false;
  uint32_t resets_ = 0;
  uint64_t h2g_desc_ = 0, h2g_ring_ = 0, g2h_desc_ = 0, g2h_ring_ = 0;
  uint64_t memirq_status_ = 0, memirq_source_ = 0;
  uint32_t h2g_size_ = 0, g2h_size_ = 0;
  uint32_t h2g_head_ = 0, g2h_tail_ = 0;
  uint32_t zero_skips_ = 0, control_enable_ = 0, control_disable_ = 0;
  std::vector<Message> received_;
  std::vector<std::vector<uint32_t>> self_cfg_;
  std::vector<std::string> violations_;
};

}  // namespace drivertest
