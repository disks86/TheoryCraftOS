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

// Host tests only: the FSP side of the message queue of docs/Hardware/Nvidia/Falcon.md 13.4, written from the document: the EMEM PIO
// port 0 (EMEMC 0x8f2ac0 with auto-increment on write bit 24 and on read bit 25, EMEMD 0x8f2ac4), the command queue
// (QUEUE_HEAD 0x8f2c00, QUEUE_TAIL 0x8f2c04) and the message queue (MSGQ_HEAD 0x8f2c80, MSGQ_TAIL 0x8f2c84). A command is taken when the
// host writes QUEUE_HEAD after QUEUE_TAIL; the model checks the order, the framing, that EMEM was written from offset 0, then answers
// (a reply builder of the test) and resets QUEUE_HEAD = QUEUE_TAIL. Breaches of the document go to violations().
#pragma once
#include <stdint.h>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include "FakeNvFalcon.hpp"

namespace drivertest {

class FakeNvFalconFsp {
 public:
  static constexpr uint32_t kBase = 0x8f2000;
  static constexpr uint32_t kEmemc = kBase + 0xac0, kEmemd = kBase + 0xac4;
  static constexpr uint32_t kQueueHead = kBase + 0xc00, kQueueTail = kBase + 0xc04, kMsgqHead = kBase + 0xc80, kMsgqTail = kBase + 0xc84;

  // Given the command words, returns the reply words (empty: no reply). Runs with the model unlocked.
  std::function<std::vector<uint32_t>(const std::vector<uint32_t>&)> answer;
  // When false the command queue is not drained after a command (FSP is busy).
  bool consume = true;

  explicit FakeNvFalconFsp(FakeNvGpu& gpu) : gpu_(gpu), emem_(0x400 / 4, 0) {
    RegisterModel& bar = gpu_.bar;
    bar.define(kEmemc).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(m_);
      control_ = static_cast<uint32_t>(v);
      cursor_ = control_ & 0xfffc;
    });
    bar.define(kEmemd)
        .on_write([this](uint64_t v) {
          std::lock_guard<std::mutex> guard(m_);
          if (!(control_ & (1u << 24))) violations_.push_back("EMEMD written without auto-increment on write");
          if (cursor_ / 4 >= emem_.size()) {
            violations_.push_back("EMEM write past the channel");
            return;
          }
          emem_[cursor_ / 4] = static_cast<uint32_t>(v);
          cursor_ += 4;
          written_ = cursor_;
        })
        .on_read([this](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> guard(m_);
          if (!(control_ & (1u << 25))) violations_.push_back("EMEMD read without auto-increment on read");
          if (cursor_ / 4 >= emem_.size()) {
            violations_.push_back("EMEM read past the channel");
            return 0;
          }
          const uint32_t value = emem_[cursor_ / 4];
          cursor_ += 4;
          return value;
        });
    bar.define(kQueueTail).on_write([this](uint64_t) {
      std::lock_guard<std::mutex> guard(m_);
      tail_written_ = true;
    });
    bar.define(kQueueHead).on_write([this](uint64_t v) { command_queued(static_cast<uint32_t>(v)); });
    bar.define(kMsgqTail).on_write([this](uint64_t v) {
      if (v != 0) record("MSGQ_TAIL released with a nonzero value");
    });
    bar.define(kMsgqHead).on_write([this](uint64_t v) {
      if (v != 0) record("MSGQ_HEAD released with a nonzero value");
      if (gpu_.bar.peek(kMsgqTail) != 0) record("MSGQ_HEAD released before MSGQ_TAIL");
    });
  }

  // Puts a message in the queue as FSP would: EMEM from 0, MSGQ_TAIL = size - 4 and MSGQ_HEAD = 0.
  void post(const std::vector<uint32_t>& words) {
    {
      std::lock_guard<std::mutex> guard(m_);
      for (size_t i = 0; i < words.size() && i < emem_.size(); ++i) emem_[i] = words[i];
    }
    gpu_.bar.poke(kMsgqTail, words.empty() ? 0 : (words.size() - 1) * 4);
    gpu_.bar.poke(kMsgqHead, 0);
  }
  // Sets the message queue registers directly (malformed sizes).
  void post_raw(uint32_t head, uint32_t tail) {
    gpu_.bar.poke(kMsgqHead, head);
    gpu_.bar.poke(kMsgqTail, tail);
  }

  std::vector<std::vector<uint32_t>> commands() const {
    std::lock_guard<std::mutex> guard(m_);
    return commands_;
  }
  std::vector<std::string> violations() const {
    std::lock_guard<std::mutex> guard(m_);
    return violations_;
  }

 private:
  void record(const std::string& text) {
    std::lock_guard<std::mutex> guard(m_);
    violations_.push_back(text);
  }

  void command_queued(uint32_t head) {
    const uint32_t tail = static_cast<uint32_t>(gpu_.bar.peek(kQueueTail));
    std::vector<uint32_t> words;
    {
      std::lock_guard<std::mutex> guard(m_);
      if (!tail_written_) violations_.push_back("QUEUE_HEAD written before QUEUE_TAIL");
      tail_written_ = false;
      if (head != 0) violations_.push_back("QUEUE_HEAD not 0");
      if (tail % 4 != 0 || tail + 4 > emem_.size() * 4) {
        violations_.push_back("QUEUE_TAIL out of the channel");
        return;
      }
      if (written_ != tail + 4) violations_.push_back("QUEUE_TAIL does not point at the last word written");
      words.assign(emem_.begin(), emem_.begin() + (tail + 4) / 4);
      commands_.push_back(words);
    }
    if (consume) gpu_.bar.poke(kQueueHead, tail);   // FSP took it: head == tail again
    if (answer) {
      const std::vector<uint32_t> reply = answer(words);
      if (!reply.empty()) post(reply);
    }
  }

  FakeNvGpu& gpu_;
  mutable std::mutex m_;
  std::vector<uint32_t> emem_;
  uint32_t control_ = 0, cursor_ = 0, written_ = 0;
  bool tail_written_ = false;
  std::vector<std::vector<uint32_t>> commands_;
  std::vector<std::string> violations_;
};

}  // namespace drivertest
