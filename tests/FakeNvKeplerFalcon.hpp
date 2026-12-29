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

// Host tests only: the Kepler falcons the host boots itself, as docs/Hardware/Nvidia/NVE0Kepler.md 5.6, 8.3 and 8.4 describe them from
// the host's side, written from the document and not from the unit's code:
//
//   FakeNvKeplerFalcon - one falcon at a base: HWCFG (+0x108: IMEM and DMEM size in 256-byte units) and HWCFG2 (+0x12c: version, secret
//     level), the interrupt registers (+0x008 status, +0x004 clear, +0x010 / +0x014 enable set / clear into a mask kept at +0x018,
//     +0x01c routing), the IMEM port (+0x180 control with bit 24 auto-increment, +0x184 data, +0x188 tag) and the DMEM port (+0x1c0
//     control with bit 24 auto-increment on write and bit 25 on read, its bits 23:0 reading back the current address; +0x1c4 data),
//     the scrubbing bits 2:1 of +0x10c after a reset through a PMC_ENABLE bit, and CPUCTL (+0x100 = 2 starts it).
//   FakeNvKeplerPmuFirmware - a PMU program speaking 8.3's protocol on top of it: once started it publishes its two queues in
//     0x10a4d0 / 0x10a4dc, owns the DMEM mutex at 0x10a580 (a write takes it when free, 0 frees it, a read gives the owner), takes the
//     host's messages when 0x10a4a0 moves, and answers MEMX INFO (DATA, TRAIN) and EXEC through the PMU-to-host queue with interrupt
//     bit 6. Out-of-protocol accesses (a queue pointer written without the right mutex owner, an upload before scrubbing ended) are
//     recorded as violations.
#pragma once
#include <stdint.h>
#include <functional>
#include <string>
#include <vector>
#include "RegisterModel.hpp"

namespace nvktest {

class FakeNvKeplerFalcon {
 public:
  FakeNvKeplerFalcon(drivertest::RegisterModel& bar0, uint32_t base, uint32_t imem_bytes, uint32_t dmem_bytes, uint32_t version, uint32_t secret,
                     uint32_t pmc_bit)
      : bar0_(bar0), base_(base), pmc_bit_(pmc_bit), imem(imem_bytes / 4, 0), dmem(dmem_bytes / 4, 0) {
    bar0_.poke(base + 0x108, (imem_bytes / 256) | ((dmem_bytes / 256) << 9));
    bar0_.poke(base + 0x12c, version | (secret << 4));
    bar0_.define(base + 0x004).on_write([this](uint64_t v) { bar0_.poke(base_ + 0x008, bar0_.peek(base_ + 0x008) & ~v); });
    bar0_.define(base + 0x010).on_write([this](uint64_t v) { bar0_.poke(base_ + 0x018, bar0_.peek(base_ + 0x018) | v); });
    bar0_.define(base + 0x014).on_write([this](uint64_t v) { bar0_.poke(base_ + 0x018, bar0_.peek(base_ + 0x018) & ~v); });
    bar0_.define(base + 0x180).on_write([this](uint64_t v) {
      imem_address_ = static_cast<uint32_t>(v & 0xfffc);
      imem_auto_ = (v & 0x01000000) != 0;
    });
    bar0_.define(base + 0x184).on_write([this](uint64_t v) {
      if (!ready("IMEM data")) return;
      if (imem_address_ / 4 < imem.size()) imem[imem_address_ / 4] = static_cast<uint32_t>(v);
      else note("IMEM write past the end");
      ++imem_words;
      if (imem_auto_) imem_address_ += 4;
    });
    bar0_.define(base + 0x188).on_write([this](uint64_t v) { tags.push_back(static_cast<uint32_t>(v)); });
    bar0_.define(base + 0x1c0).on_write([this](uint64_t v) {
      dmem_address_ = static_cast<uint32_t>(v & 0xfffc);
      dmem_control_ = static_cast<uint32_t>(v & 0xff000000);
    });
    bar0_.define(base + 0x1c0).on_read([this](uint64_t) -> uint64_t { return dmem_control_ | dmem_address_; });
    bar0_.define(base + 0x1c4).on_write([this](uint64_t v) {
      if (!ready("DMEM data")) return;
      if (dmem_address_ / 4 < dmem.size()) dmem[dmem_address_ / 4] = static_cast<uint32_t>(v);
      else note("DMEM write past the end");
      if (dmem_control_ & 0x01000000) dmem_address_ += 4;
    });
    bar0_.define(base + 0x1c4).on_read([this](uint64_t) -> uint64_t {
      const uint32_t w = dmem_address_ / 4 < dmem.size() ? dmem[dmem_address_ / 4] : 0;
      if (dmem_control_ & 0x02000000) dmem_address_ += 4;
      return w;
    });
    bar0_.define(base + 0x10c).on_read([this](uint64_t v) -> uint64_t {
      if (scrub_reads_left_ > 0) {
        --scrub_reads_left_;
        return v | 0x6;
      }
      return v & ~uint64_t{0x6};
    });
    bar0_.define(base + 0x100).on_write([this](uint64_t v) {
      if ((v & 2) == 0) return;
      ++starts;
      started = true;
      if (on_start) on_start();
    });
    if (pmc_bit_ != 0) {
      bar0_.define(0x000200).on_write([this](uint64_t v) {
        const bool on = (v & pmc_bit_) != 0;
        if (on && !powered_) {
          ++resets;
          scrub_reads_left_ = scrub_reads;
          started = false;
          for (uint32_t& w : imem) w = 0;
          for (uint32_t& w : dmem) w = 0;
        }
        powered_ = on;
      });
      powered_ = (bar0_.peek(0x000200) & pmc_bit_) != 0;
    }
  }

  // The firmware raises interrupt bits.
  void raise(uint32_t bits) { bar0_.poke(base_ + 0x008, bar0_.peek(base_ + 0x008) | bits); }
  uint32_t mask() const { return static_cast<uint32_t>(bar0_.peek(base_ + 0x018)); }
  uint32_t dmem_word(uint32_t address) const { return address / 4 < dmem.size() ? dmem[address / 4] : 0; }
  void set_dmem_word(uint32_t address, uint32_t value) {
    if (address / 4 < dmem.size()) dmem[address / 4] = value;
  }
  void note(std::string text) { violations.push_back(std::move(text)); }

  uint32_t scrub_reads = 3;     // reads of +0x10c that show scrubbing after a reset
  std::function<void()> on_start;
  bool started = false;
  uint32_t starts = 0, resets = 0, imem_words = 0;
  std::vector<uint32_t> tags;
  std::vector<std::string> violations;

 private:
  bool ready(const char* what) {
    if (scrub_reads_left_ > 0) {
      note(std::string(what) + " written while scrubbing");
      return false;
    }
    return true;
  }

  drivertest::RegisterModel& bar0_;
  uint32_t base_, pmc_bit_;
  uint32_t imem_address_ = 0, dmem_address_ = 0, dmem_control_ = 0;
  bool imem_auto_ = false, powered_ = false;
  uint32_t scrub_reads_left_ = 0;

 public:
  std::vector<uint32_t> imem, dmem;
};

class FakeNvKeplerPmuFirmware {
 public:
  struct Message {
    uint32_t process, message, data0, data1;
  };
  struct Command {
    uint32_t opcode;
    std::vector<uint32_t> args;
  };
  static constexpr uint32_t kBase = 0x10a000;
  static constexpr uint32_t kMemx = 0x584d454d;

  uint32_t send_base = 0x800, receive_base = 0x900, queue_size = 0x80;
  uint32_t script_base = 0x1000, script_size = 0x400;
  uint32_t train_base = 0x1800, train_size = 0x40;
  uint32_t elapsed_ns = 4321;
  bool publish = true;    // false: the queue registers stay 0
  bool consume = true;    // false: the host's messages stay in the queue (it fills up)
  bool answer = true;     // false: no replies

  explicit FakeNvKeplerPmuFirmware(FakeNvKeplerFalcon& falcon, drivertest::RegisterModel& bar0) : falcon_(falcon), bar0_(bar0) {
    falcon_.on_start = [this] {
      if (bar0_.writes_to(kBase + 0x10c).empty() || bar0_.peek(kBase + 0x10c) != 0) falcon_.note("started without 0x10a10c = 0");
      if (bar0_.writes_to(kBase + 0x104).empty() || bar0_.peek(kBase + 0x104) != 0) falcon_.note("started without the entry 0");
      if (!publish) return;
      bar0_.poke(kBase + 0x4d0, (queue_size << 16) | send_base);
      bar0_.poke(kBase + 0x4dc, (queue_size << 16) | receive_base);
    };
    bar0_.define(kBase + 0x580).on_write([this](uint64_t v) {
      if (v == 0) owner_ = 0;
      else if (owner_ == 0) owner_ = static_cast<uint32_t>(v);
    });
    bar0_.define(kBase + 0x580).on_read([this](uint64_t) -> uint64_t { return owner_; });
    bar0_.define(kBase + 0x4a0).on_write([this](uint64_t) {
      if (owner_ != 1) falcon_.note("host-to-PMU head written without mutex owner 1");
      if (consume) take();
    });
    bar0_.define(kBase + 0x4cc).on_write([this](uint64_t) {
      if (owner_ != 2) falcon_.note("PMU-to-host tail written without mutex owner 2");
    });
  }

  // A message the PMU sends on its own.
  void post(const Message& m) {
    const uint32_t head = static_cast<uint32_t>(bar0_.peek(kBase + 0x4c8)) & 0xf;
    const uint32_t at = receive_base + (head & 7) * 16;
    falcon_.set_dmem_word(at, m.process);
    falcon_.set_dmem_word(at + 4, m.message);
    falcon_.set_dmem_word(at + 8, m.data0);
    falcon_.set_dmem_word(at + 12, m.data1);
    bar0_.poke(kBase + 0x4c8, (head + 1) & 0xf);
    falcon_.raise(0x40);
  }
  void hold_mutex(uint32_t owner) { owner_ = owner; }
  uint32_t mutex_owner() const { return owner_; }
  void drain() { take(); }

  std::vector<Message> received;
  std::vector<Command> script;
  uint32_t script_end = 0;

 private:
  void take() {
    const uint32_t head = static_cast<uint32_t>(bar0_.peek(kBase + 0x4a0)) & 0xf;
    uint32_t tail = static_cast<uint32_t>(bar0_.peek(kBase + 0x4b0)) & 0xf;
    while (tail != head) {
      const uint32_t at = send_base + (tail & 7) * 16;
      const Message m{falcon_.dmem_word(at), falcon_.dmem_word(at + 4), falcon_.dmem_word(at + 8), falcon_.dmem_word(at + 12)};
      tail = (tail + 1) & 0xf;
      bar0_.poke(kBase + 0x4b0, tail);
      received.push_back(m);
      handle(m);
    }
  }

  void handle(const Message& m) {
    if (!answer || m.process != kMemx) return;
    if (m.message == 0) {
      if (m.data0 == 0) post({kMemx, 0, script_base, script_size});
      else post({kMemx, 0, train_base, train_size});
      return;
    }
    if (m.message == 1) {
      if (owner_ == 3) falcon_.note("EXEC sent while the script mutex (owner 3) is held");
      parse(m.data0, m.data1);
      post({kMemx, 1, elapsed_ns, 0});
    }
  }

  void parse(uint32_t start, uint32_t end) {
    script.clear();
    script_end = end;
    uint32_t at = start;
    while (at + 4 <= end) {
      const uint32_t header = falcon_.dmem_word(at);
      at += 4;
      Command c{header & 0xffff, {}};
      for (uint32_t i = 0; i < (header >> 16) && at + 4 <= end; ++i, at += 4) c.args.push_back(falcon_.dmem_word(at));
      script.push_back(c);
    }
  }

  FakeNvKeplerFalcon& falcon_;
  drivertest::RegisterModel& bar0_;
  uint32_t owner_ = 0;
};

}  // namespace nvktest
