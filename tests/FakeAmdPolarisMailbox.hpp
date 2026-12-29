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
// The host end of the SR-IOV mailbox (docs/Hardware/AMD/VolcanicIslandsPolaris.md 13.5) for the AmdPolaris host tests: a register BAR
// in front of FakeAmdPolarisGpu that answers the guest as the document's host does.
//
//  - A write of MAILBOX_CONTROL that sets TRN_MSG_VALID posts MAILBOX_MSGBUF_TRN_DW0 to the host (recorded in `requests()`), which
//    sets TRN_MSG_ACK unless `ack_stuck`; clearing TRN_MSG_VALID clears TRN_MSG_ACK.
//  - Requests 1, 3 and 5 are answered with event 1 ("ready": RCV_MSG_VALID set, MAILBOX_MSGBUF_RCV_DW0 = 1) unless `silent`. After the
//    guest acknowledges the "ready" of request 5, the host resets the function and posts event 3 without RCV_MSG_VALID (unless
//    `no_flr_complete`).
//  - A write that sets RCV_MSG_ACK makes the host take its message back: RCV_MSG_VALID and RCV_MSG_ACK clear (unless `valid_stuck`),
//    and the next queued event, if any, is posted.
//  - post(event, valid) lets a test send an event of its own (an FLR notification); queue(event, valid) has the host send it after the
//    guest's next acknowledgement (the "FLR complete" that follows an acknowledged notification, however long the guest takes).
//  - Every other access goes to `downstream` (the GPU model itself, or a register BAR in front of it such as FakeAmdPolarisCpBar).
// Assumptions not in the document: the host answers at once; the receive buffer keeps its last value after the acknowledgement.
#pragma once
#include <stdint.h>
#include <mutex>
#include <vector>
#include "FakeAmdPolarisGpu.hpp"

namespace fakepolaris {

class FakeAmdPolarisMailbox final : public hardware::driver::IRegisterSpace {
 public:
  explicit FakeAmdPolarisMailbox(FakeAmdPolarisGpu& gpu) : gpu_(gpu), downstream_(gpu) {}
  FakeAmdPolarisMailbox(FakeAmdPolarisGpu& gpu, hardware::driver::IRegisterSpace& downstream) : gpu_(gpu), downstream_(downstream) {}

  bool ack_stuck = false;
  bool silent = false;
  bool valid_stuck = false;
  bool no_flr_complete = false;

  std::vector<uint32_t> requests() { std::lock_guard<std::mutex> g(m_); return requests_; }
  uint32_t acknowledged() { std::lock_guard<std::mutex> g(m_); return acknowledged_; }
  void post(uint32_t event, bool valid) {
    std::lock_guard<std::mutex> g(m_);
    post_locked(event, valid);
  }

  void queue(uint32_t event, bool valid) {
    std::lock_guard<std::mutex> g(m_);
    pending_.push_back({event, valid});
  }

  uint64_t read(uint64_t offset, uint8_t bytes) override { return downstream_.read(offset, bytes); }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (offset / 4 != reg::kMailboxControl || bytes != 4) {
      downstream_.write(offset, bytes, value);
      return;
    }
    std::lock_guard<std::mutex> g(m_);
    const uint32_t before = gpu_.peek(reg::kMailboxControl);
    uint32_t now = static_cast<uint32_t>(value);
    gpu_.write(offset, bytes, now);
    const uint32_t trn_valid = 1u << 0, trn_ack = 1u << 1, rcv_valid = 1u << 8, rcv_ack = 1u << 9;
    if ((now & trn_valid) && !(before & trn_valid)) {
      const uint32_t request = gpu_.peek(reg::kMailboxMsgbufTrnDw0);
      requests_.push_back(request);
      if (!ack_stuck) now |= trn_ack;
      if (!silent && (request == 1 || request == 3 || request == 5)) {
        pending_.push_back({1, true});
        if (request == 5 && !no_flr_complete) pending_.push_back({3, false});
      }
    }
    if (!(now & trn_valid)) now &= ~trn_ack;
    if (now & rcv_ack) {
      ++acknowledged_;
      if (!valid_stuck) now &= ~(rcv_valid | rcv_ack);
      gpu_.poke(reg::kMailboxControl, now);
      if (!valid_stuck) next_locked();
      return;
    }
    gpu_.poke(reg::kMailboxControl, now);
    // A message not yet posted (the first answer to a request) goes out now if the buffer is free.
    if (!(gpu_.peek(reg::kMailboxControl) & rcv_valid)) next_locked();
  }
  uint64_t length() const override { return gpu_.length(); }

 private:
  struct Event {
    uint32_t code;
    bool valid;
  };
  void post_locked(uint32_t event, bool valid) {
    gpu_.poke(reg::kMailboxMsgbufRcvDw0, event);
    const uint32_t control = gpu_.peek(reg::kMailboxControl);
    gpu_.poke(reg::kMailboxControl, valid ? control | (1u << 8) : control & ~(1u << 8));
  }
  void next_locked() {
    if (pending_.empty()) return;
    const Event e = pending_.front();
    pending_.erase(pending_.begin());
    post_locked(e.code, e.valid);
  }

  FakeAmdPolarisGpu& gpu_;
  hardware::driver::IRegisterSpace& downstream_;
  std::mutex m_;
  std::vector<uint32_t> requests_;
  std::vector<Event> pending_;
  uint32_t acknowledged_ = 0;
};

}  // namespace fakepolaris
