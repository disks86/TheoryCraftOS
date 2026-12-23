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

// Host tests only: FSP's EMEM channel 0 on a RegisterModel, written from docs/Hardware/Nvidia/GspRm.md 8.8.1 and Falcon.md 13.4. EMEMC/EMEMD
// (FSP falcon + 0xac0/0xac4) with auto-increment on write (bit 24) and on read (bit 25); the host hands a message over by writing
// QUEUE_HEAD(0) after QUEUE_TAIL(0); the model consumes it (the queue reads idle again), passes it to `handler`, and, if the handler
// answers, places the answer at EMEM offset 0 and publishes it through MSGQ_HEAD(0) = 0, MSGQ_TAIL(0) = size - 4. The channel is 1 KiB.
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <vector>
#include "RegisterModel.hpp"

namespace drivertest {

class FakeNvGspFsp {
 public:
  static constexpr uint32_t kEmemBytes = 1024;
  static constexpr uint32_t kFsp = 0x8f2000;
  static constexpr uint32_t kQueueHead = 0x8f2c00, kQueueTail = 0x8f2c04, kMsgqHead = 0x8f2c80, kMsgqTail = 0x8f2c84;

  explicit FakeNvGspFsp(RegisterModel& bar0) : bar0_(bar0), emem_(kEmemBytes) {
    bar0_.define(kFsp + 0xac0).on_write([this](uint64_t v) {
      pos_ = ((static_cast<uint32_t>(v) >> 8 & 0xff) * 256 + (static_cast<uint32_t>(v) >> 2 & 0x3f) * 4);
      write_inc_ = (v & (1u << 24)) != 0;
      read_inc_ = (v & (1u << 25)) != 0;
    });
    bar0_.define(kFsp + 0xac4)
        .on_write([this](uint64_t v) {
          if (pos_ + 4 > kEmemBytes) {
            ++overflows;
            return;
          }
          const uint32_t word = static_cast<uint32_t>(v);
          memcpy(emem_.data() + pos_, &word, 4);
          if (write_inc_) pos_ += 4;
        })
        .on_read([this](uint64_t) -> uint64_t {
          if (pos_ + 4 > kEmemBytes) {
            ++overflows;
            return 0;
          }
          uint32_t word;
          memcpy(&word, emem_.data() + pos_, 4);
          if (read_inc_) pos_ += 4;
          return word;
        });
    bar0_.define(kQueueHead).on_write([this](uint64_t) { take(); });
  }

  // The messages FSP received, and what it answers: an empty answer sends nothing.
  std::vector<std::vector<uint8_t>> received;
  std::function<std::vector<uint8_t>(const std::vector<uint8_t>&)> handler;
  bool consume = true;   // false: FSP never takes the message (the queue stays busy)
  uint32_t overflows = 0;

  // A response {taskId, commandNvdmType, errorCode} plus `extra`, framed as 8.8.2 gives it.
  static std::vector<uint8_t> response(uint32_t command_type, uint32_t error, const std::vector<uint8_t>& extra = {}) {
    std::vector<uint8_t> m(20);
    put(m, 0, 0xc0000000u);
    put(m, 4, 0x7eu | (0x10deu << 8) | (0x15u << 24));
    put(m, 8, 0);
    put(m, 12, command_type);
    put(m, 16, error);
    m.insert(m.end(), extra.begin(), extra.end());
    return m;
  }
  static void put(std::vector<uint8_t>& m, size_t at, uint32_t v) { memcpy(m.data() + at, &v, 4); }
  static uint32_t get(const std::vector<uint8_t>& m, size_t at) {
    uint32_t v = 0;
    if (at + 4 <= m.size()) memcpy(&v, m.data() + at, 4);
    return v;
  }
  // Publishes an answer directly (tests of the receive path).
  void post(const std::vector<uint8_t>& answer) {
    memcpy(emem_.data(), answer.data(), answer.size() < kEmemBytes ? answer.size() : kEmemBytes);
    bar0_.poke(kMsgqHead, 0);
    bar0_.poke(kMsgqTail, static_cast<uint32_t>(answer.size() - 4));
  }

 private:
  void take() {
    if (!consume) return;
    const uint32_t tail = static_cast<uint32_t>(bar0_.peek(kQueueTail));
    const uint32_t size = tail + 4 <= kEmemBytes ? tail + 4 : kEmemBytes;
    received.emplace_back(emem_.begin(), emem_.begin() + size);
    bar0_.poke(kQueueTail, 0);   // consumed: head == tail
    bar0_.poke(kQueueHead, 0);
    if (handler) {
      const std::vector<uint8_t> answer = handler(received.back());
      if (!answer.empty()) post(answer);
    }
  }

  RegisterModel& bar0_;
  std::vector<uint8_t> emem_;
  uint32_t pos_ = 0;
  bool write_inc_ = false, read_inc_ = false;
};

}  // namespace drivertest
