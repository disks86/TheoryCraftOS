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

// Host tests only: a model of an Intel GT's register BAR as far as docs/Hardware/Intel/MemoryAndSubmission.md describes the access side
// (sections 6.2 to 6.5), written from the document and not from the driver.
//
// Assumptions of this model (each one a reading of the document, not a measurement):
//  1. A forcewake request register is a masked register (6.2): bits 31:16 enable bits 15:0. Sandy Bridge's 0xa18c is modelled the same
//     way; a plain write of 0 (the reset-time clear) clears it as well (the document says both forms work).
//  2. The acknowledge register mirrors bits 0 and 15 of its request register, at once (switch `ack_delay_reads` delays it by that many
//     acknowledge reads). Mode::Never never sets the kernel bit; Mode::LostAck drops a change of the kernel bit until the fallback bit is
//     set (the gen 9 erratum the fallback procedure exists for); Mode::StuckSet keeps the kernel bit set whatever is written.
//  3. GEN6_GT_THREAD_STATUS (0x13805c) reads busy (bits 2:0 = 7) for `thread_busy_reads` reads after each wake, then 0.
//  4. ECOBUS (0xa180) bit 5 is the firmware's choice (`mt_enabled`).
//  5. GTFIFOCTL bits 6:0 read `fifo_free`; GTFIFODBG is write-one-to-clear.
//  6. The pcode mailbox clears its busy bit `pcode_busy_reads` reads after a command and leaves `pcode_error` in bits 7:0; a read command
//     returns `pcode_result0/1` in DATA0/DATA1.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <vector>
#include "RegisterModel.hpp"

namespace drivertest {

class FakeIntelMemGt {
 public:
  enum class Mode { Follow, Never, LostAck, StuckSet };
  struct Well {
    uint32_t request, ack;
    Mode mode = Mode::Follow;
    uint32_t ack_delay_reads = 0;   // reads of the acknowledge before it shows a change
    // state
    uint32_t requested = 0;         // the effective low 16 bits of the request register
    uint32_t pending_reads = 0;
    uint32_t wakes = 0;             // times the kernel bit was requested set
    bool fallback_seen = false;     // LostAck: a fallback pulse has re-sent the acknowledge
    uint32_t shown = 0;             // what the acknowledge register shows
  };

  explicit FakeIntelMemGt(EventLog* log = nullptr, uint64_t length = 0x1000000) : regs("bar0", length, log) {
    regs.define(0x13805c).on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> g(m_);
      if (thread_busy_left_ > 0) {
        --thread_busy_left_;
        return 7;
      }
      return 0;
    });
    regs.define(0xa180).on_read([this](uint64_t v) -> uint64_t { return mt_enabled ? (v | 0x20) : (v & ~uint64_t{0x20}); });
    regs.define(0x120008).on_read([this](uint64_t v) -> uint64_t {
      std::lock_guard<std::mutex> g(m_);
      uint32_t free = fifo_free;
      if (fifo_rises_after_reads > 0) {
        --fifo_rises_after_reads;
        if (fifo_rises_after_reads == 0) fifo_free = 64;
      }
      return (v & ~uint64_t{0x7F}) | free;
    });
    regs.define(0x120000).write_one_to_clear(0xFFFFFFFF);
    // pcode mailbox
    regs.define(0x138124).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(m_);
      if (v & 0x80000000u) {
        ++pcode_commands;
        pcode_last_command = static_cast<uint32_t>(v);
        pcode_busy_left_ = pcode_busy_reads;
        pcode_in_flight_ = true;
      }
    }).on_read([this](uint64_t v) -> uint64_t {
      std::lock_guard<std::mutex> g(m_);
      if ((v & 0x80000000u) == 0) return v;
      if (pcode_never_completes || !pcode_in_flight_) return v;   // busy left by someone else stays busy
      if (pcode_busy_left_ > 0) {
        --pcode_busy_left_;
        return v;
      }
      // done: busy clear, error code in 7:0, results in the data registers
      const uint64_t done = (v & 0x7FFFFF00u) | (pcode_error & 0xFF);
      regs.poke(0x138124, done);
      pcode_in_flight_ = false;
      if (pcode_error == 0) {
        regs.poke(0x138128, pcode_result0);
        regs.poke(0x13812c, pcode_result1);
      }
      return done;
    });
  }

  // Adds a power well with its request and acknowledge registers.
  Well& add_well(uint32_t request, uint32_t ack, Mode mode = Mode::Follow) {
    Well& w = wells_[request];
    w.request = request;
    w.ack = ack;
    w.mode = mode;
    regs.define(request).on_write([this, request](uint64_t v) { on_request(request, static_cast<uint32_t>(v)); });
    regs.define(ack).on_read([this, request](uint64_t) -> uint64_t { return ack_value(request); });
    return w;
  }
  Well& well(uint32_t request) { return wells_.at(request); }
  // Sets the hardware's view of a request (as if the firmware or a previous driver had left it).
  void set_requested(uint32_t request, uint32_t low16) {
    std::lock_guard<std::mutex> g(m_);
    wells_.at(request).requested = low16;
  }
  uint32_t requested(uint32_t request) {
    std::lock_guard<std::mutex> g(m_);
    return wells_.at(request).requested;
  }
  bool kernel_bit(uint32_t request) { return (requested(request) & 1) != 0; }

  RegisterModel regs;
  bool mt_enabled = true;
  uint32_t thread_busy_reads = 0;
  uint32_t fifo_free = 64;
  uint32_t fifo_rises_after_reads = 0;
  uint32_t pcode_busy_reads = 2;
  uint32_t pcode_error = 0;
  uint32_t pcode_result0 = 0, pcode_result1 = 0;
  bool pcode_never_completes = false;
  uint32_t pcode_commands = 0;
  uint32_t pcode_last_command = 0;

 private:
  void on_request(uint32_t request, uint32_t v) {
    std::lock_guard<std::mutex> g(m_);
    Well& w = wells_.at(request);
    const uint32_t mask = v >> 16;
    uint32_t next = (w.requested & ~mask) | (v & mask & 0xFFFF);
    if (mask == 0 && v == 0) next = 0;   // a plain 0 (Sandy Bridge's reset-time clear)
    if ((next & 1) && !(w.requested & 1)) {
      ++w.wakes;
      thread_busy_left_ = thread_busy_reads;
    }
    if ((next & 1) != (w.requested & 1)) w.fallback_seen = false;   // LostAck: every change of the kernel bit is lost again
    if ((next & 0x8000) && !(w.requested & 0x8000)) w.fallback_seen = true;
    w.requested = next;
    w.pending_reads = w.ack_delay_reads;
  }
  uint64_t ack_value(uint32_t request) {
    std::lock_guard<std::mutex> g(m_);
    Well& w = wells_.at(request);
    if (w.pending_reads > 0) {
      --w.pending_reads;
      return w.shown;
    }
    uint32_t kernel = w.requested & 1;
    switch (w.mode) {
      case Mode::Follow: break;
      case Mode::Never: kernel = 0; break;
      case Mode::StuckSet: kernel = 1; break;
      case Mode::LostAck:
        if (!w.fallback_seen) kernel = w.shown & 1;   // the change is lost until a fallback pulse
        break;
    }
    w.shown = kernel | (w.requested & 0x8000);
    return w.shown;
  }

  std::mutex m_;
  std::map<uint32_t, Well> wells_;
  uint32_t thread_busy_left_ = 0;
  uint32_t pcode_busy_left_ = 0;
  bool pcode_in_flight_ = false;
};

}  // namespace drivertest
