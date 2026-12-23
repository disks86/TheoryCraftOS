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

// Host tests only: a model of one Tegra20-210 DSI controller's register file and of the peripheral behind it (docs/Hardware/Nvidia/Tegra.md 12.9), written
// from the document with literal word offsets (it includes none of the unit's headers).
//
// What it does:
// - Every word reads what was last written (0 at reset). Every write goes to the EventLog as "<tag> <word> <value>" (hex) and is kept in `history`.
// - DSI_WR_DATA (0x00a) writes collect a packet. A DSI_TRIGGER (0x013) write with HOST (bit 1) ends it: the packet (DSI_HOST_CONTROL, DSI_CONTROL and its
//   words) goes to `packets`, and TRIGGER reads back HOST for `trigger_reads` reads, then 0 (never, with `trigger_stuck`). When it clears and the packet's
//   DSI_HOST_CONTROL had PKT_BTA (bit 2), the next entry of `responses` (if any) becomes the read FIFO.
// - DSI_STATUS (0x015): bits 4:0 the words left in the read FIFO; IDLE (bit 10) whenever DSI_CONTROL.VIDEO_ENABLE (bit 1) is clear, unless `idle_stuck`;
//   UNDERFLOW (bit 9) while `fifo_error`, which a DSI_HOST_CONTROL write with FIFO_RESET (bit 21) clears.
// - DSI_RD_DATA (0x009) reads pop the read FIFO; a read of an empty FIFO is a violation.
// - Any access while `clock_on` or `out_of_reset` is false (kept by the test board from the resource calls) is a violation.
//
// Assumptions (from the same agent as the driver): the trigger clears by itself after a few reads; the response is in the FIFO when it does.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include "DriverEventLog.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace drivertest {

class FakeNvTegraDsi final : public hardware::driver::IRegisterSpace {
 public:
  struct Packet {
    uint32_t host_control = 0, control = 0;
    std::vector<uint32_t> words;
  };

  FakeNvTegraDsi(EventLog* log, const char* tag) : log_(log), tag_(tag) {}

  bool clock_on = false, out_of_reset = false;
  bool trigger_stuck = false, idle_stuck = false, fifo_error = false;
  uint32_t trigger_reads = 2;
  std::vector<std::string> violations;
  std::vector<std::pair<uint32_t, uint32_t>> history;
  std::vector<Packet> packets;
  std::deque<std::vector<uint32_t>> responses;

  uint64_t length() const override { return 0x40000; }

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const uint32_t word = static_cast<uint32_t>(offset / 4);
    check(offset, bytes, "read");
    if (word == 0x013 && trigger_busy_) {
      if (!trigger_stuck && trigger_left_ > 0 && --trigger_left_ == 0) {
        trigger_busy_ = false;
        regs_[0x013] = 0;
        if ((packets.back().host_control & 0x4) && !responses.empty()) {
          fifo_.assign(responses.front().begin(), responses.front().end());
          responses.pop_front();
        }
        return 0;
      }
      return 0x2;
    }
    if (word == 0x015) {
      uint32_t status = static_cast<uint32_t>(fifo_.size() < 0x1F ? fifo_.size() : 0x1F);
      if (!(get(0x010) & 0x2) && !idle_stuck) status |= 0x400;
      if (fifo_error) status |= 0x200;
      return status;
    }
    if (word == 0x009) {
      if (fifo_.empty()) {
        violations.push_back("RD_DATA read with an empty FIFO");
        return 0;
      }
      const uint32_t value = fifo_.front();
      fifo_.erase(fifo_.begin());
      return value;
    }
    return get(word);
  }

  void write(uint64_t offset, uint8_t bytes, uint64_t value64) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const uint32_t word = static_cast<uint32_t>(offset / 4);
    const uint32_t value = static_cast<uint32_t>(value64);
    check(offset, bytes, "write");
    if (log_) log_->add(tag_ + " " + hex(word) + " " + hex(value));
    history.emplace_back(word, value);
    if (word == 0x00a) {
      current_.push_back(value);
      return;
    }
    if (word == 0x00f && (value & 0x200000)) fifo_error = false;
    if (word == 0x013 && (value & 0x2)) {
      Packet p;
      p.host_control = get(0x00f);
      p.control = get(0x010);
      p.words = current_;
      packets.push_back(p);
      current_.clear();
      trigger_busy_ = true;
      trigger_left_ = trigger_reads;
    }
    regs_[word] = value;
  }

  uint32_t reg(uint32_t word) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return get(word);
  }
  void poke(uint32_t word, uint32_t value) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    regs_[word] = value;
  }
  // The values written to `word`, in order.
  std::vector<uint32_t> writes_of(uint32_t word) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    std::vector<uint32_t> out;
    for (const auto& w : history)
      if (w.first == word) out.push_back(w.second);
    return out;
  }
  // The position of the first write of `value` to `word` in `history` at or after `from`; -1 if none.
  long find_write(uint32_t word, uint32_t value, long from = 0) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    for (size_t i = static_cast<size_t>(from); i < history.size(); ++i)
      if (history[i].first == word && history[i].second == value) return static_cast<long>(i);
    return -1;
  }
  size_t fifo_left() {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return fifo_.size();
  }
  void set_power(bool clock, bool reset_released) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    clock_on = clock;
    out_of_reset = reset_released;
  }
  size_t violation_count() {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return violations.size();
  }
  void clear_history() {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    history.clear();
    packets.clear();
  }

 private:
  static std::string hex(uint32_t v) {
    char text[16];
    snprintf(text, sizeof(text), "0x%x", v);
    return text;
  }
  uint32_t get(uint32_t word) const {
    const auto found = regs_.find(word);
    return found == regs_.end() ? 0 : found->second;
  }
  void check(uint64_t offset, uint8_t bytes, const char* what) {
    if (bytes != 4 || offset % 4 != 0) violations.push_back(std::string("unaligned ") + what + " " + hex(static_cast<uint32_t>(offset)));
    if (!clock_on || !out_of_reset) violations.push_back(std::string(what) + " while unpowered at word " + hex(static_cast<uint32_t>(offset / 4)));
  }

  EventLog* log_;
  std::string tag_;
  std::recursive_mutex mutex_;
  std::map<uint32_t, uint32_t> regs_;
  std::vector<uint32_t> current_;
  std::vector<uint32_t> fifo_;
  bool trigger_busy_ = false;
  uint32_t trigger_left_ = 0;
};

}  // namespace drivertest
