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

// Host tests only: nouveau's PMU fuc firmware as the host sees it (docs/Hardware/Nvidia/Falcon.md 7.7, 8.9, 8.10), on a FakeNvFalcon at 0x10a000.
// When the CPU starts it publishes its two queues in 0x10a4d0 / 0x10a4dc; it owns the DMEM mutex at 0x10a580 (a write takes it when free, 0
// frees it); a write of the host's put pointer (0x10a4a0) makes it consume the new slots of the host-to-PMU FIFO and answer MEMX and I2C_
// messages in the PMU-to-host FIFO with SWGEN0 (IRQSTAT bit 6). MEMX EXEC parses the script out of DMEM. It records what the host did out of
// protocol (a queue access without holding the mutex) as violations.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "FakeNvFalcon.hpp"

namespace drivertest {

class FakeNvFalconPmuFuc {
 public:
  struct Message {
    uint32_t process, message, data0, data1;
  };
  struct Packet {
    uint32_t opcode;
    std::vector<uint32_t> args;
  };
  static constexpr uint32_t kBase = 0x10a000;
  static constexpr uint32_t kMemx = 0x584d454d, kI2c = 0x5f433249;

  // Where the firmware puts its queues and buffers.
  uint32_t send_base = 0x400, receive_base = 0x500, queue_size = 0x80;
  uint32_t script_base = 0x1000, script_size = 0x800, train_base = 0x1800, train_size = 0x100;
  bool publish_queues = true;     // false: 0x4d0/0x4dc stay 0 (the bring-up times out)
  bool consume = true;            // false: commands stay in the FIFO (it fills up)
  bool answer = true;             // false: messages are consumed but never answered
  uint32_t i2c_status = 0;        // the status of every I2C_ reply
  uint32_t elapsed_ns = 1234, input = 0x55;
  std::map<uint32_t, uint8_t> i2c_registers;   // (port << 24 | address << 14 | reg) -> value

  explicit FakeNvFalconPmuFuc(FakeNvFalcon& falcon) : falcon_(falcon), bar_(falcon.gpu().bar) {
    falcon_.on_start = [this](FakeNvFalcon&) {
      if (!publish_queues) return;
      bar_.poke(kBase + 0x4d0, (queue_size << 16) | send_base);
      bar_.poke(kBase + 0x4dc, (queue_size << 16) | receive_base);
    };
    bar_.define(kBase + 0x580).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(m_);
      if (v == 0) {
        mutex_owner_ = 0;
      } else if (mutex_owner_ == 0) {
        mutex_owner_ = static_cast<uint32_t>(v);
        ++mutex_takes_;
      }
    });
    bar_.define(kBase + 0x580).on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> guard(m_);
      return mutex_owner_;
    });
    bar_.define(kBase + 0x4a0).on_write([this](uint64_t) { host_put_written(); });
    bar_.define(kBase + 0x4cc).on_write([this](uint64_t) {
      std::lock_guard<std::mutex> guard(m_);
      if (mutex_owner_ != 2) violation("PMU-to-host get written without the mutex (owner 2)");
    });
  }

  // The firmware posts a message on its own (an unsolicited one) and raises SWGEN0.
  void post(const Message& message) {
    const uint32_t put = static_cast<uint32_t>(bar_.peek(kBase + 0x4c8)) & 0xf;
    std::vector<uint8_t> slot(16);
    const uint32_t words[4] = {message.process, message.message, message.data0, message.data1};
    for (uint32_t i = 0; i < 16; ++i) slot[i] = static_cast<uint8_t>(words[i / 4] >> (8 * (i % 4)));
    falcon_.fill_dmem(((put & 7) << 4) + receive_base, slot);
    bar_.poke(kBase + 0x4c8, (put + 1) & 0xf);
    falcon_.raise(0x40);
  }
  // Another owner holds the mutex (the PMU itself, or a stuck host thread).
  void hold_mutex(uint32_t owner) {
    std::lock_guard<std::mutex> guard(m_);
    mutex_owner_ = owner;
  }
  // Lets the firmware drain the FIFO now (after consume was false).
  void drain() { host_put_written(); }

  std::vector<Message> commands() const { std::lock_guard<std::mutex> guard(m_); return commands_; }
  std::vector<Packet> script() const { std::lock_guard<std::mutex> guard(m_); return script_; }
  uint32_t mutex_owner() const { std::lock_guard<std::mutex> guard(m_); return mutex_owner_; }
  uint32_t mutex_takes() const { std::lock_guard<std::mutex> guard(m_); return mutex_takes_; }
  std::vector<std::string> violations() const { std::lock_guard<std::mutex> guard(m_); return violations_; }
  void set_train_result(const std::vector<uint32_t>& words) {
    std::vector<uint8_t> bytes;
    for (uint32_t w : words)
      for (uint32_t i = 0; i < 4; ++i) bytes.push_back(static_cast<uint8_t>(w >> (8 * i)));
    falcon_.fill_dmem(train_base, bytes);
  }

 private:
  void violation(std::string text) { violations_.push_back(std::move(text)); }   // (m_ held)

  static uint32_t word(const std::vector<uint8_t>& bytes, size_t at) {
    uint32_t w = 0;
    for (uint32_t i = 0; i < 4 && at + i < bytes.size(); ++i) w |= uint32_t{bytes[at + i]} << (8 * i);
    return w;
  }

  void host_put_written() {
    {
      std::lock_guard<std::mutex> guard(m_);
      if (mutex_owner_ != 1 && consume) violation("host-to-PMU put written without the mutex (owner 1)");
      if (!consume) return;
    }
    const uint32_t put = static_cast<uint32_t>(bar_.peek(kBase + 0x4a0)) & 0xf;
    uint32_t get = static_cast<uint32_t>(bar_.peek(kBase + 0x4b0)) & 0xf;
    while (get != put) {
      const std::vector<uint8_t> slot = falcon_.dmem(((get & 7) << 4) + send_base, 16);
      const Message message{word(slot, 0), word(slot, 4), word(slot, 8), word(slot, 12)};
      get = (get + 1) & 0xf;
      bar_.poke(kBase + 0x4b0, get);
      {
        std::lock_guard<std::mutex> guard(m_);
        commands_.push_back(message);
      }
      handle(message);
    }
  }

  void handle(const Message& message) {
    if (!answer) return;
    if (message.process == kMemx && message.message == 0) {
      if (message.data0 == 0) post({kMemx, 0, script_base, script_size});
      else post({kMemx, 0, train_base, train_size});
    } else if (message.process == kMemx && message.message == 1) {
      parse_script(message.data0, message.data1);
      post({kMemx, 1, elapsed_ns, input});
    } else if (message.process == kI2c && message.message == 0) {
      const auto it = i2c_registers.find(message.data0 & ~0x100u);
      post({kI2c, 0, i2c_status, it == i2c_registers.end() ? 0u : it->second});
    } else if (message.process == kI2c && message.message == 1) {
      i2c_registers[message.data0 & ~0x100u] = static_cast<uint8_t>(message.data1);
      if (message.data0 & 0x100) post({kI2c, 1, i2c_status, 0});
    }
  }

  void parse_script(uint32_t start, uint32_t end) {
    const std::vector<uint8_t> bytes = falcon_.dmem(start, end > start ? end - start : 0);
    std::vector<Packet> packets;
    size_t at = 0;
    while (at + 4 <= bytes.size()) {
      const uint32_t header = word(bytes, at);
      at += 4;
      Packet packet{header & 0xffff, {}};
      for (uint32_t i = 0; i < (header >> 16) && at + 4 <= bytes.size(); ++i, at += 4) packet.args.push_back(word(bytes, at));
      packets.push_back(packet);
    }
    std::lock_guard<std::mutex> guard(m_);
    script_ = packets;
  }

  FakeNvFalcon& falcon_;
  RegisterModel& bar_;
  mutable std::mutex m_;
  uint32_t mutex_owner_ = 0, mutex_takes_ = 0;
  std::vector<Message> commands_;
  std::vector<Packet> script_;
  std::vector<std::string> violations_;
};

}  // namespace drivertest
