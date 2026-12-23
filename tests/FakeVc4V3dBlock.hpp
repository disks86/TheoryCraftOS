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

// Host tests only: a model of the V3D 2.x register block (docs/Hardware/Broadcom/VideoCoreIV.md sections 5, 6, 10.2, 14, 15 and 17), written from
// the document's register tables and sequences, not from the driver. It owns a drivertest::RegisterModel and gives it behaviour:
//
//  - IDENT0..2 read the values of a Raspberry Pi's V3D 2.1 (or what the test sets).
//  - INTCTL is the status (write 1 to clear), INTENA a set mask and INTDIS a clear mask, both reading back the enabled set. The line is raised when a
//    cause appears while it is enabled, and when INTENA enables a cause that is pending (section 7, "First use": that is how a pending OUTOMEM is
//    delivered).
//  - Writing CTnEA starts thread n at CTnCA (a write while the thread runs is a violation, as is a start without the cache clears of 10.2 since the
//    last start: L2CACTL = 0x4, then SLCACTL 0x0f0f0f0f for the binner or 0x0f0f0000 for the renderer). The list's bytes are copied out of memory
//    (a bus address is the arena's pointer plus `bus_offset`, 0 unless the test runs the SoC's real window). A bin list must end with INCREMENT_SEMAPHORE, FLUSH; a
//    render list must end with a store that carries end-of-frame.
//  - A thread finishes when the test says so (finish()), or by itself after `latency_us` on the fake clock (Completion::Clock) or in real time on a
//    thread of the model (Completion::Thread): CTnCA = CTnEA, FLDONE or FRDONE, the line. hang(n) makes the next start of thread n stall: its
//    CTnCA never moves again until the block is reset.
//  - Out of memory: with `out_of_memory_bins` > 0, a bin job raises OUTOMEM once it starts and does not finish until BPOS is written; writing BPOS
//    takes the block BPOA/BPOS point at and clears OUTOMEM.
//  - The performance counters: PCTRS(i) select, PCTRC clears, PCTRE enables; every finished job adds `counter_step` to each enabled counter.
//  - Power: off (power_off, or clock_disable) makes the block read all-ones and drop writes; on again resets every register. The reset line (reset_assert
//    then reset_release) resets the registers and stops both threads.
//
// Assumptions of this model (where the document is silent): a finished thread leaves CTnCA at its end address; FLDONE and FRDONE are raised for
// every finished list (no coalescing); the block powers up with every interrupt disabled and INTCTL clear; BPOA/BPOS reset to 0. It never runs the
// lists: their effect on memory is not modelled.
#pragma once
#include <stdint.h>
#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeVc4V3dBlock {
 public:
  static constexpr uint32_t kIdent0 = 0x000, kIdent1 = 0x004, kIdent2 = 0x008, kL2cactl = 0x020, kSlcactl = 0x024;
  static constexpr uint32_t kIntctl = 0x030, kIntena = 0x034, kIntdis = 0x038;
  static constexpr uint32_t kCtEa[2] = {0x108, 0x10c}, kCtCa[2] = {0x110, 0x114};
  static constexpr uint32_t kBpoa = 0x308, kBpos = 0x30c, kVpmbase = 0x504;
  static constexpr uint32_t kPctrc = 0x670, kPctre = 0x674, kPctr0 = 0x680;
  static constexpr uint32_t kFrdone = 1, kFldone = 2, kOutomem = 4;

  enum class Completion { Manual, Clock, Thread };

  struct List {
    uint32_t thread = 0, start = 0, end = 0;
    std::vector<uint8_t> bytes;
  };

  FakeVc4V3dBlock(FakeDriverTime& time, FakeInterruptLines& lines, uint32_t line, EventLog* log = nullptr)
      : regs("v3d", 0x1000, log), time_(time), lines_(lines), line_(line) {
    regs.define(kIdent0).reset_value(0x02443356).read_only();
    regs.define(kIdent1).reset_value(0x00102431).read_only();   // NSEM 16, TUPS 2, QUPS 4, NSLC 3, REV 1: a V3D 2.1 of three slices
    regs.define(kIdent2).read_only();
    regs.define(kIntctl).on_read([this](uint64_t) { std::lock_guard<std::mutex> g(mutex_); return uint64_t{status_}; })
        .on_write([this](uint64_t v) { std::lock_guard<std::mutex> g(mutex_); status_ &= ~static_cast<uint32_t>(v) | (oom_waiting_ ? kOutomem : 0u); });
    regs.define(kIntena).on_read([this](uint64_t) { std::lock_guard<std::mutex> g(mutex_); return uint64_t{enabled_}; })
        .on_write([this](uint64_t v) { change_enable(static_cast<uint32_t>(v), true); });
    regs.define(kIntdis).on_read([this](uint64_t) { std::lock_guard<std::mutex> g(mutex_); return uint64_t{enabled_}; })
        .on_write([this](uint64_t v) { change_enable(static_cast<uint32_t>(v), false); });
    regs.define(kL2cactl).on_write([this](uint64_t v) { std::lock_guard<std::mutex> g(mutex_); if (v & 4) l2_cleared_ = true; });
    regs.define(kSlcactl).on_write([this](uint64_t v) { std::lock_guard<std::mutex> g(mutex_); if (l2_cleared_) slc_ = static_cast<uint32_t>(v); });
    for (uint32_t n = 0; n < 2; ++n) {
      regs.define(kCtCa[n]).on_read([this, n](uint64_t v) { std::lock_guard<std::mutex> g(mutex_); return stuck_[n] ? uint64_t{stuck_ca_[n]} : v; });
      regs.define(kCtEa[n]).on_write([this, n](uint64_t v) { start_thread(n, static_cast<uint32_t>(v)); });
    }
    regs.define(kBpoa).on_write([this](uint64_t) { if (on_overflow_address) on_overflow_address(); });
    regs.define(kBpos).on_write([this](uint64_t v) { supplied(static_cast<uint32_t>(v)); });
    regs.define(kPctrc).on_write([this](uint64_t v) {
      for (uint32_t i = 0; i < 16; ++i)
        if (v & (1u << i)) regs.poke(kPctr0 + 8 * i, 0);
    });
  }
  ~FakeVc4V3dBlock() { stop_thread(); }

  RegisterModel regs;
  DmaArena* arena = nullptr;          // checks that list addresses lie in device memory, and is where the lists are read
  // Without `arena`: the same check for another allocator (physical address, bytes). Lists are read from host memory at bus - bus_offset.
  std::function<bool(uint64_t, uint64_t)> memory;
  uint64_t bus_offset = 0;            // the SoC's DMA window (0xC0000000 on BCM2837) when the driver runs with its real window
  Completion completion = Completion::Manual;
  uint64_t latency_us = 50;
  uint32_t out_of_memory_bins = 0;    // the next n bin jobs run out of memory once
  uint32_t counter_step = 7;
  // Called after every BPOA write, before the BPOS that hands the block over (OUTOMEM still asserted): a test raises the line there to make the fast
  // routine read the OUTOMEM that this supply is about to answer.
  std::function<void()> on_overflow_address;

  // --- what happened
  std::vector<List> lists() const { std::lock_guard<std::mutex> g(mutex_); return lists_; }
  std::vector<std::string> violations() const {
    std::lock_guard<std::mutex> g(mutex_);
    std::vector<std::string> out = violations_;
    for (const std::string& v : regs.violations()) out.push_back(v);
    return out;
  }
  std::vector<std::pair<uint32_t, uint32_t>> supplies() const { std::lock_guard<std::mutex> g(mutex_); return supplies_; }
  bool running(uint32_t n) const { std::lock_guard<std::mutex> g(mutex_); return running_[n]; }
  bool powered() const { std::lock_guard<std::mutex> g(mutex_); return powered_; }
  uint32_t enabled() const { std::lock_guard<std::mutex> g(mutex_); return enabled_; }
  uint32_t status() const { std::lock_guard<std::mutex> g(mutex_); return status_; }
  uint32_t resets() const { std::lock_guard<std::mutex> g(mutex_); return resets_; }

  // --- what the test makes the block do
  void finish(uint32_t n) { complete(n); }
  void hang(uint32_t n) { std::lock_guard<std::mutex> g(mutex_); hang_next_[n] = true; }

  // Power and reset, as the board's resource control reports them.
  void set_powered(bool on) {
    {
      std::lock_guard<std::mutex> g(mutex_);
      if (powered_ == on) return;
      powered_ = on;
      if (!on) {
        running_[0] = running_[1] = false;
        stuck_[0] = stuck_[1] = false;
        oom_waiting_ = false;
      } else {
        status_ = enabled_ = 0;
        l2_cleared_ = false;
        slc_ = 0;
      }
    }
    if (on) regs.reset();
    regs.set_dead(!on);
  }
  void reset_pulse() {
    {
      std::lock_guard<std::mutex> g(mutex_);
      ++resets_;
      running_[0] = running_[1] = false;
      stuck_[0] = stuck_[1] = false;
      hang_next_[0] = hang_next_[1] = false;
      oom_waiting_ = false;
      status_ = enabled_ = 0;
      l2_cleared_ = false;
      ++generation_;
    }
    regs.reset();
  }

  void start_completion_thread() {
    completion = Completion::Thread;
    worker_ = std::thread([this] {
      while (!quit_.load()) {
        std::this_thread::sleep_for(std::chrono::microseconds(200));
        for (uint32_t n = 0; n < 2; ++n) {
          bool due;
          {
            std::lock_guard<std::mutex> g(mutex_);
            due = running_[n] && !stuck_[n] && !(n == 0 && oom_waiting_);
          }
          if (due) complete(n);
        }
      }
    });
  }
  void stop_thread() {
    quit_.store(true);
    if (worker_.joinable()) worker_.join();
  }

 private:
  void raise_if(bool raise) {
    if (raise) (void)lines_.raise(line_);
  }
  void change_enable(uint32_t value, bool set) {
    bool raise;
    {
      std::lock_guard<std::mutex> g(mutex_);
      const uint32_t before = enabled_;
      enabled_ = set ? (enabled_ | value) : (enabled_ & ~value);
      raise = set && (status_ & enabled_ & ~before) != 0;
    }
    raise_if(raise);
  }
  void start_thread(uint32_t n, uint32_t end) {
    bool oom = false;
    uint64_t generation;
    {
      std::lock_guard<std::mutex> g(mutex_);
      if (!powered_) return;
      if (running_[n]) violations_.push_back("CT" + std::to_string(n) + "EA written while the thread runs");
      const uint32_t wanted = n == 0 ? 0x0f0f0f0fu : 0x0f0f0000u;
      if (!l2_cleared_ || slc_ != wanted) violations_.push_back("CT" + std::to_string(n) + " started without the cache clears of 10.2");
      l2_cleared_ = false;
      slc_ = 0;
      const uint32_t start = static_cast<uint32_t>(regs.peek(kCtCa[n]));
      List list{n, start, end, {}};
      const bool readable = arena || memory;
      const uint64_t physical = uint64_t{start} - bus_offset;
      if (end <= start || start < bus_offset || (arena && !arena->device_range_ok(physical, end - start)) ||
          (!arena && memory && !memory(physical, end - start))) {
        violations_.push_back("CT" + std::to_string(n) + " list outside device memory");
      } else if (readable) {
        const uint8_t* p = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(physical));
        list.bytes.assign(p, p + (end - start));
        const std::vector<uint8_t>& b = list.bytes;
        if (n == 0 && (b.size() < 2 || b[b.size() - 2] != 7 || b[b.size() - 1] != 4)) violations_.push_back("bin list does not end with INCREMENT_SEMAPHORE, FLUSH");
        if (n == 1 && !ends_with_eof(b)) violations_.push_back("render list does not end with an end-of-frame store");
      }
      lists_.push_back(list);
      running_[n] = true;
      stuck_[n] = hang_next_[n];
      stuck_ca_[n] = start;
      hang_next_[n] = false;
      if (n == 0 && out_of_memory_bins > 0 && !stuck_[n]) {
        --out_of_memory_bins;
        oom_waiting_ = true;
        status_ |= kOutomem;
        oom = (enabled_ & kOutomem) != 0;
      }
      generation = generation_;
    }
    raise_if(oom);
    if (completion == Completion::Clock) {
      time_.at(latency_us, [this, n, generation] {
        bool due;
        {
          std::lock_guard<std::mutex> g(mutex_);
          due = generation == generation_ && running_[n] && !stuck_[n] && !(n == 0 && oom_waiting_);
          if (n == 0 && oom_waiting_ && generation == generation_) finish_after_supply_ = true;
        }
        if (due) complete(n);
      });
    }
  }
  static bool ends_with_eof(const std::vector<uint8_t>& b) {
    // STORE_MS_TILE_BUFFER_AND_EOF (25), or a general store (28: 7 bytes) whose address word has bit 3, or a full-res store (26: 5 bytes) with bit 3.
    if (!b.empty() && b.back() == 25) return true;
    if (b.size() >= 7 && b[b.size() - 7] == 28 && (b[b.size() - 4] & 8)) return true;
    if (b.size() >= 5 && b[b.size() - 5] == 26 && (b[b.size() - 4] & 8)) return true;
    return false;
  }
  void supplied(uint32_t bytes) {
    bool finish_now = false;
    uint64_t generation;
    {
      std::lock_guard<std::mutex> g(mutex_);
      supplies_.push_back({static_cast<uint32_t>(regs.peek(kBpoa)), bytes});
      if (!oom_waiting_) return;
      oom_waiting_ = false;
      status_ &= ~kOutomem;
      finish_now = finish_after_supply_;
      finish_after_supply_ = false;
      generation = generation_;
    }
    if (finish_now && completion == Completion::Clock) {
      time_.at(latency_us, [this, generation] {
        bool due;
        {
          std::lock_guard<std::mutex> g(mutex_);
          due = generation == generation_ && running_[0] && !stuck_[0];
        }
        if (due) complete(0);
      });
    }
  }
  void complete(uint32_t n) {
    bool raise;
    {
      std::lock_guard<std::mutex> g(mutex_);
      if (!powered_ || !running_[n]) return;
      running_[n] = false;
      stuck_[n] = false;
      const uint32_t cause = n == 0 ? kFldone : kFrdone;
      status_ |= cause;
      raise = (enabled_ & cause) != 0;
    }
    regs.poke(kCtCa[n], regs.peek(kCtEa[n]));
    const uint32_t enable = static_cast<uint32_t>(regs.peek(kPctre));
    if (enable & 0x80000000u)
      for (uint32_t i = 0; i < 16; ++i)
        if (enable & (1u << i)) regs.poke(kPctr0 + 8 * i, regs.peek(kPctr0 + 8 * i) + counter_step);
    raise_if(raise);
  }

  FakeDriverTime& time_;
  FakeInterruptLines& lines_;
  uint32_t line_;
  mutable std::mutex mutex_;
  bool powered_ = true;
  uint32_t status_ = 0, enabled_ = 0;
  bool l2_cleared_ = false;
  uint32_t slc_ = 0;
  bool running_[2] = {}, stuck_[2] = {}, hang_next_[2] = {};
  uint32_t stuck_ca_[2] = {};
  bool oom_waiting_ = false, finish_after_supply_ = false;
  uint64_t generation_ = 0;
  uint32_t resets_ = 0;
  std::vector<List> lists_;
  std::vector<std::string> violations_;
  std::vector<std::pair<uint32_t, uint32_t>> supplies_;
  std::atomic<bool> quit_{false};
  std::thread worker_;
};

}  // namespace drivertest
