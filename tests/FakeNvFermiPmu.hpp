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

// Host tests only: the Fermi PMU (0x10a000) running a firmware that speaks the protocol of docs/Hardware/Nvidia/NVC0Fermi.md 15.5, on a
// BAR0 RegisterModel. Written from 15.5 and 14.2, not from the driver:
//  - HWCFG (IMEM and DMEM sizes), the scrub bits of 0x10a10c, the idle register 0x10a04c, PMC 0x000200 bit 13 (a clear-then-set is a
//    reset: IMEM, DMEM and the queues are wiped);
//  - the IMEM port (0x180 control, 0x184 data, 0x188 tag) and the DMEM port (0x1c0 control with auto-increment on write bit 24 and on read
//    bit 25, 0x1c4 data; 0x1c0 reads back the current offset);
//  - CPUCTL 0x10a100 = 2 starts the CPU, which publishes its two queues in 0x10a4d0 / 0x10a4dc (base | size << 16);
//  - the DMEM mutex 0x10a580 (a write takes it when free, 0 frees it);
//  - the host-to-PMU queue: PUT 0x10a4a0 / GET 0x10a4b0, 8 slots of 16 bytes, 4-bit indices; a PUT write makes the firmware consume the new
//    slots and answer MEMX (INFO: base and size of the script buffer; EXEC: the script parsed out of DMEM, then elapsed ns and input) and
//    I2C_ (RD08: status and value; WR08: stored, answered only with the sync bit 8) through the PMU-to-host queue (PUT 0x10a4c8 / GET
//    0x10a4cc) with interrupt bit 6;
//  - the interrupt registers: 0x010 set and 0x014 clear the enables read at 0x018, 0x004 acknowledges 0x008; PMC 0x000100 bit 24 follows
//    status & enables; raise_fault / raise_trap / halt / push_message for the unsolicited events of 14.2.
// What the host does out of protocol (a queue slot written or a GET moved without the right mutex owner, an EXEC with the script mutex
// still held) is recorded in violations.
#pragma once
#include <stdint.h>
#include <map>
#include <string>
#include <vector>
#include "RegisterModel.hpp"

namespace nvfermitest {

class FakeFermiPmu {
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
  static constexpr uint32_t kImemBlocks = 0x60, kDmemBlocks = 0x40;   // 24 KiB code, 16 KiB data

  uint32_t send_base = 0x200, receive_base = 0x300, queue_size = 0x80;
  uint32_t script_base = 0x1000, script_size = 0x400;
  bool publish_queues = true;   // false: 0x4d0 / 0x4dc stay 0
  bool busy = false;            // 0x10a04c never reads 0
  bool scrub_stuck = false;     // 0x10a10c keeps bits 2:1
  bool consume = true;          // false: the host-to-PMU queue fills up
  bool answer = true;           // false: messages are consumed but never answered
  uint32_t i2c_status = 0;      // the status of every I2C_ reply
  uint32_t elapsed_ns = 4321, input = 0x77;
  std::map<uint32_t, uint8_t> i2c_registers;   // the request word without the sync bit -> value

  bool own_pmc_status = true;   // false: the board composes 0x000100 itself from pmc_bit()

  explicit FakeFermiPmu(drivertest::RegisterModel& bar) : bar_(bar) {}

  void install() {
    bar_.poke(kBase + 0x108, kImemBlocks | kDmemBlocks << 9);
    bar_.poke(kBase + 0x12c, 0x3);   // falcon version 3, no security
    bar_.define(kBase + 0x10c).on_read([this](uint64_t v) { return scrub_stuck ? (v | 6u) : (v & ~uint64_t{6}); });
    bar_.define(kBase + 0x04c).on_read([this](uint64_t) -> uint64_t { return busy ? 1u : 0u; });
    bar_.define(0x000200).on_write([this](uint64_t v) {
      const bool on = (v & (1u << 13)) != 0;
      if (!on && pmc_on_) reset();
      pmc_on_ = on;
    });
    // IMEM.
    bar_.define(kBase + 0x180).on_write([this](uint64_t v) {
      imem_at_ = static_cast<uint32_t>(v & 0xfffc);
      imem_control_.push_back(static_cast<uint32_t>(v));
    });
    bar_.define(kBase + 0x188).on_write([this](uint64_t v) { tags.push_back({static_cast<uint32_t>(imem_at_ / 4), static_cast<uint32_t>(v)}); });
    bar_.define(kBase + 0x184).on_write([this](uint64_t v) {
      if (imem_at_ / 4 >= imem.size()) imem.resize(imem_at_ / 4 + 1);
      imem[imem_at_ / 4] = static_cast<uint32_t>(v);
      imem_at_ += 4;
    });
    // DMEM.
    bar_.define(kBase + 0x1c0).on_write([this](uint64_t v) {
      dmem_control_ = static_cast<uint32_t>(v);
      dmem_at_ = static_cast<uint32_t>(v & 0xfffc);
    });
    bar_.define(kBase + 0x1c0).on_read([this](uint64_t) -> uint64_t { return (dmem_control_ & 0xff000000u) | dmem_at_; });
    bar_.define(kBase + 0x1c4).on_write([this](uint64_t v) {
      if (dmem_at_ >= dmem_.size() * 4) {
        violation("DMEM write past the end");
        return;
      }
      if (in_queue(dmem_at_, send_base) && mutex_ != 1) violation("host-to-PMU slot written without mutex 1");
      dmem_[dmem_at_ / 4] = static_cast<uint32_t>(v);
      if (dmem_control_ & 0x01000000u) dmem_at_ += 4;
    });
    bar_.define(kBase + 0x1c4).on_read([this](uint64_t) -> uint64_t {
      if (dmem_at_ >= dmem_.size() * 4) return 0;
      const uint32_t v = dmem_[dmem_at_ / 4];
      if (dmem_control_ & 0x02000000u) dmem_at_ += 4;
      return v;
    });
    // CPU start.
    bar_.define(kBase + 0x100).on_write([this](uint64_t v) {
      if ((v & 2) == 0) return;
      ++starts;
      running = true;
      if (publish_queues) {
        bar_.poke(kBase + 0x4d0, queue_size << 16 | send_base);
        bar_.poke(kBase + 0x4dc, queue_size << 16 | receive_base);
      }
    });
    // Mutex.
    bar_.define(kBase + 0x580).on_write([this](uint64_t v) {
      if (v == 0) mutex_ = 0;
      else if (mutex_ == 0) mutex_ = static_cast<uint32_t>(v), ++mutex_takes;
    });
    bar_.define(kBase + 0x580).on_read([this](uint64_t) -> uint64_t { return mutex_; });
    // Queues.
    bar_.define(kBase + 0x4a0).on_write([this](uint64_t) { host_put(); });
    bar_.define(kBase + 0x4cc).on_write([this](uint64_t) {
      if (mutex_ != 2) violation("PMU-to-host GET moved without mutex 2");
    });
    // Interrupts.
    bar_.define(kBase + 0x010).on_write([this](uint64_t v) { bar_.poke(kBase + 0x018, bar_.peek(kBase + 0x018) | v); });
    bar_.define(kBase + 0x014).on_write([this](uint64_t v) { bar_.poke(kBase + 0x018, bar_.peek(kBase + 0x018) & ~v); });
    bar_.define(kBase + 0x004).on_write([this](uint64_t v) { bar_.poke(kBase + 0x008, bar_.peek(kBase + 0x008) & ~v); });
    if (own_pmc_status) {
      bar_.define(0x000100).on_read([this](uint64_t v) { return (v & ~uint64_t{1u << 24}) | pmc_bit(); });
    }
    reset();
    pmc_on_ = (bar_.peek(0x000200) & (1u << 13)) != 0;
  }

  // Unsolicited events (14.2).
  void push_message(const Message& m) { reply(m); }
  void raise_fault(uint32_t address, uint32_t data) {
    bar_.poke(kBase + 0x16c, 0x80000000u | (address & 0xffffff));
    bar_.poke(kBase + 0x168, data);
    raise(0x20);
  }
  void raise_trap(uint32_t address, uint32_t data) {
    bar_.poke(kBase + 0x7a0, address);
    bar_.poke(kBase + 0x7a4, data);
    raise(0x80);
  }
  void halt() {
    running = false;
    raise(0x10);
  }

  // PMC 0x000100 bit 24: status & enables.
  uint32_t pmc_bit() const { return (bar_.peek(kBase + 0x008) & bar_.peek(kBase + 0x018)) != 0 ? 1u << 24 : 0u; }
  uint32_t dmem(uint32_t offset) const { return offset / 4 < dmem_.size() ? dmem_[offset / 4] : 0; }
  uint32_t mutex_owner() const { return mutex_; }
  uint32_t irq_enables() const { return static_cast<uint32_t>(bar_.peek(kBase + 0x018)); }
  const std::vector<std::string>& violations() const { return violations_; }

  std::vector<uint32_t> imem;                    // code words as uploaded
  std::vector<std::pair<uint32_t, uint32_t>> tags;   // (word index, tag written before it)
  std::vector<Message> received;                 // every host-to-PMU message
  std::vector<Packet> script;                    // the last MEMX EXEC script
  uint32_t exec_start = 0, exec_end = 0;
  uint32_t starts = 0, resets = 0, mutex_takes = 0;
  bool running = false;

 private:
  bool in_queue(uint32_t offset, uint32_t base) const { return offset >= base && offset < base + 8 * 16; }
  void violation(const std::string& what) { violations_.push_back(what); }
  void raise(uint32_t bits) { bar_.poke(kBase + 0x008, bar_.peek(kBase + 0x008) | bits); }

  void reset() {
    ++resets;
    running = false;
    imem.clear();
    dmem_.assign(kDmemBlocks * 256 / 4, 0);
    for (uint32_t r : {0x4a0u, 0x4b0u, 0x4c8u, 0x4ccu, 0x4d0u, 0x4dcu, 0x008u}) bar_.poke(kBase + r, 0);
    mutex_ = 0;
  }

  void host_put() {
    if (!running || !consume) return;
    const uint32_t put = static_cast<uint32_t>(bar_.peek(kBase + 0x4a0)) & 0xf;
    uint32_t get = static_cast<uint32_t>(bar_.peek(kBase + 0x4b0)) & 0xf;
    while (get != put) {
      const uint32_t slot = send_base + (get & 7) * 16;
      const Message m{dmem(slot), dmem(slot + 4), dmem(slot + 8), dmem(slot + 12)};
      received.push_back(m);
      get = (get + 1) & 0xf;
      bar_.poke(kBase + 0x4b0, get);
      handle(m);
    }
  }

  void handle(const Message& m) {
    if (!answer) return;
    if (m.process == kMemx && m.message == 0) {
      reply({kMemx, 0, script_base, script_size});
    } else if (m.process == kMemx && m.message == 1) {
      if (mutex_ == 3) violation("MEMX EXEC with the script mutex (3) still held");
      exec_start = m.data0;
      exec_end = m.data1;
      script.clear();
      uint32_t at = m.data0;
      while (at < m.data1) {
        const uint32_t header = dmem(at);
        Packet p{header & 0xffff, {}};
        at += 4;
        for (uint32_t i = 0; i < (header >> 16) && at < m.data1; ++i, at += 4) p.args.push_back(dmem(at));
        script.push_back(p);
      }
      reply({kMemx, 1, elapsed_ns, input});
    } else if (m.process == kI2c && m.message == 0) {
      const auto found = i2c_registers.find(m.data0);
      reply({kI2c, 0, i2c_status, found == i2c_registers.end() ? 0xffu : found->second});
    } else if (m.process == kI2c && m.message == 1) {
      i2c_registers[m.data0 & ~0x100u] = static_cast<uint8_t>(m.data1);
      if (m.data0 & 0x100u) reply({kI2c, 1, i2c_status, 0});
    }
  }

  void reply(const Message& m) {
    const uint32_t put = static_cast<uint32_t>(bar_.peek(kBase + 0x4c8)) & 0xf;
    const uint32_t slot = receive_base + (put & 7) * 16;
    if (slot / 4 + 3 < dmem_.size()) {
      dmem_[slot / 4] = m.process;
      dmem_[slot / 4 + 1] = m.message;
      dmem_[slot / 4 + 2] = m.data0;
      dmem_[slot / 4 + 3] = m.data1;
    }
    bar_.poke(kBase + 0x4c8, (put + 1) & 0xf);
    raise(0x40);
  }

  drivertest::RegisterModel& bar_;
  std::vector<uint32_t> dmem_;
  uint32_t imem_at_ = 0, dmem_at_ = 0, dmem_control_ = 0, mutex_ = 0;
  bool pmc_on_ = false;
  std::vector<uint32_t> imem_control_;
  std::vector<std::string> violations_;
};

}  // namespace nvfermitest
