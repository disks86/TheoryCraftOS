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

// The firmware side of an NVIDIA LS RTOS (Falcon.md 8.7) on top of the falcon model of FakeNvFalcon.hpp: the Tegra PMU or SEC2 posts its
// init message when its CPU starts, consumes commands when the host writes the command queue head (the doorbell), and answers each one
// through `on_command`, posting the reply in the message queue (wrapping with a REWIND header at the end, as the document's host side
// expects) and raising SWGEN0. Written from the document alone; the layouts are worked out from Falcon.Structures.md here, not taken from
// the unit's code.
//
// The queues may lie in DMEM or (addresses from 0x01000000) in EMEM. With `hold` set the firmware does not read its command queue, so the
// host's queue fills up; consume() reads it later. Thread-safe as far as the host is: everything runs in the doorbell write, which the host
// does under its own lock.
#pragma once
#include <stdint.h>
#include <functional>
#include <mutex>
#include <vector>
#include "FakeNvFalcon.hpp"

namespace drivertest {

class FakeNvFalconRtos {
 public:
  enum class Kind { Pmu, Sec2, Sec2V1 };
  struct Queue {
    uint32_t offset = 0, size = 0;
    uint8_t index = 0;
  };
  struct Options {
    Kind kind = Kind::Sec2;
    uint32_t base = 0;                                  // the falcon's base
    uint32_t command_head = 0, command_tail = 0, command_stride = 0;
    uint32_t message_head = 0, message_tail = 0, message_stride = 0;
    Queue command, command_low, message;
  };

  FakeNvFalconRtos(FakeNvGpu& gpu, FakeNvFalcon& falcon, Options options) : gpu_(gpu), falcon_(falcon), o_(options) {
    falcon_.on_start = [this](FakeNvFalcon&) {
      if (on_start) on_start();
      if (auto_init) post_init();
    };
    hook(o_.command);
    if (o_.kind == Kind::Pmu) hook(o_.command_low);
  }

  // Replies to a command (unit, size and body; the sequence number is copied here). Empty: no reply.
  std::function<std::vector<uint8_t>(const std::vector<uint8_t>& command)> on_command;
  std::function<void()> on_start;   // before the init message
  bool auto_init = true;
  bool hold = false;
  // Edits the init message before it is posted (for the malformed-message cases).
  std::function<void(std::vector<uint8_t>&)> edit_init;

  std::vector<std::vector<uint8_t>> commands() const {
    std::lock_guard<std::mutex> guard(m_);
    return commands_;
  }
  uint32_t rewinds() const {
    std::lock_guard<std::mutex> guard(m_);
    return rewinds_;
  }

  uint32_t command_head(const Queue& q) const { return o_.base + o_.command_head + q.index * o_.command_stride; }
  uint32_t command_tail(const Queue& q) const { return o_.base + o_.command_tail + q.index * o_.command_stride; }
  uint32_t message_head() const { return o_.base + o_.message_head + o_.message.index * o_.message_stride; }
  uint32_t message_tail() const { return o_.base + o_.message_tail + o_.message.index * o_.message_stride; }

  // The RTOS's start: empty queues, then the init message at the start of the message queue (read by the host at queue 0's tail).
  void post_init() {
    gpu_.bar.poke(command_head(o_.command), o_.command.offset);
    gpu_.bar.poke(command_tail(o_.command), o_.command.offset);
    if (o_.kind == Kind::Pmu) {
      gpu_.bar.poke(command_head(o_.command_low), o_.command_low.offset);
      gpu_.bar.poke(command_tail(o_.command_low), o_.command_low.offset);
    }
    gpu_.bar.poke(message_head(), o_.message.offset);
    gpu_.bar.poke(message_tail(), o_.message.offset);
    std::vector<uint8_t> m;
    if (o_.kind == Kind::Pmu) {
      // nv_pmu_init_msg (42 bytes): unit 0x07, type 0; queue_info[5] {u16 size, u16 offset, u8 index, u8 pad} from 0x08.
      m.assign(42, 0);
      m[0] = 0x07;
      m[1] = 42;
      const Queue* records[5] = {&o_.command, &o_.command_low, nullptr, nullptr, &o_.message};
      for (int i = 0; i < 5; ++i) {
        if (!records[i]) continue;
        put16(m, 0x08 + 6 * i, static_cast<uint16_t>(records[i]->size));
        put16(m, 0x0a + 6 * i, static_cast<uint16_t>(records[i]->offset));
        m[0x0c + 6 * i] = records[i]->index;
      }
    } else {
      // nv_sec2_init_msg (32 bytes; _v1 64): unit 0x01, type 0, num_queues 2; queue_info[2] {u32 offset, u16 size, u8 index, u8 id} from 0x08.
      m.assign(o_.kind == Kind::Sec2V1 ? 64 : 32, 0);
      m[0] = 0x01;
      m[1] = static_cast<uint8_t>(m.size());
      m[5] = 2;
      const Queue* records[2] = {&o_.command, &o_.message};
      for (int i = 0; i < 2; ++i) {
        put32(m, 0x08 + 8 * i, records[i]->offset);
        put16(m, 0x0c + 8 * i, static_cast<uint16_t>(records[i]->size));
        m[0x0e + 8 * i] = records[i]->index;
        m[0x0f + 8 * i] = static_cast<uint8_t>(i);
      }
    }
    if (edit_init) edit_init(m);
    post(m);
  }

  // Puts a message in the message queue: wraps to the start (a REWIND header where it stopped) when it does not fit before the end.
  void post(const std::vector<uint8_t>& message) {
    const uint32_t bytes = (static_cast<uint32_t>(message.size()) + 3) & ~3u;
    uint32_t head = static_cast<uint32_t>(gpu_.bar.peek(message_head()));
    const uint32_t end = o_.message.offset + o_.message.size;
    if (head + bytes > end) {
      if (end - head >= 4) write(head, {0x00, 0x04, 0x00, 0x00});
      head = o_.message.offset;
    }
    write(head, message);
    gpu_.bar.poke(message_head(), head + bytes);
    falcon_.raise(0x40);   // SWGEN0
  }

  // Reads every command between the firmware's tail and the host's head.
  void consume(const Queue& q) {
    uint32_t tail = static_cast<uint32_t>(gpu_.bar.peek(command_tail(q)));
    const uint32_t head = static_cast<uint32_t>(gpu_.bar.peek(command_head(q)));
    for (int guard = 0; tail != head && guard < 1000; ++guard) {
      const std::vector<uint8_t> header = read(tail, 4);
      if (header[0] == 0x00) {   // REWIND
        {
          std::lock_guard<std::mutex> lock(m_);
          ++rewinds_;
        }
        tail = q.offset;
        continue;
      }
      const std::vector<uint8_t> command = read(tail, header[1]);
      tail += (static_cast<uint32_t>(header[1]) + 3) & ~3u;
      gpu_.bar.poke(command_tail(q), tail);
      {
        std::lock_guard<std::mutex> lock(m_);
        commands_.push_back(command);
      }
      std::vector<uint8_t> reply = on_command ? on_command(command) : std::vector<uint8_t>{};
      if (reply.size() >= 4 && (command[2] & 1)) {
        reply[1] = static_cast<uint8_t>(reply.size());
        reply[3] = command[3];
        post(reply);
      }
    }
    gpu_.bar.poke(command_tail(q), tail);
  }
  void consume() {
    consume(o_.command);
    if (o_.kind == Kind::Pmu) consume(o_.command_low);
  }

  std::vector<uint8_t> read(uint32_t address, uint32_t bytes) const {
    return address >= 0x01000000 ? falcon_.emem(address - 0x01000000, bytes) : falcon_.dmem(address, bytes);
  }
  void write(uint32_t address, const std::vector<uint8_t>& bytes) {
    if (address >= 0x01000000) {
      falcon_.fill_emem(address - 0x01000000, bytes);
    } else {
      falcon_.fill_dmem(address, bytes);
    }
  }

  static void put16(std::vector<uint8_t>& b, size_t at, uint16_t v) {
    b[at] = static_cast<uint8_t>(v);
    b[at + 1] = static_cast<uint8_t>(v >> 8);
  }
  static void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
  }
  static uint32_t get32(const std::vector<uint8_t>& b, size_t at) {
    return uint32_t{b[at]} | (uint32_t{b[at + 1]} << 8) | (uint32_t{b[at + 2]} << 16) | (uint32_t{b[at + 3]} << 24);
  }

 private:
  void hook(const Queue& q) {
    const Queue* queue = &q;
    gpu_.bar.define(command_head(q)).on_write([this, queue](uint64_t) {
      if (!hold) consume(*queue);
    });
  }

  FakeNvGpu& gpu_;
  FakeNvFalcon& falcon_;
  Options o_;
  mutable std::mutex m_;
  std::vector<std::vector<uint8_t>> commands_;
  uint32_t rewinds_ = 0;
};

}  // namespace drivertest
