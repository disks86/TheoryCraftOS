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

// The ring registers of the three Sandy Bridge engines (Gen6SandyBridge.md 5.1, 7.4, 10.3, 10.7) on top of tests/FakeIntelGen6Gt.hpp.
//
// Assumptions of this model (written from the document's register table, not from the driver):
//  - RING_HEAD keeps bits 20:2 of what is written; RING_TAIL bits 20:3; RING_START bits 31:12.
//  - RING_CTL keeps what is written except bits 10 and 11, which are status (a semaphore / event wait) and clear when written with 1.
//    Bit 0 reads back as written unless `never_valid` (an engine that does not take its ring).
//  - While the ring is valid and the stop bit of MI_MODE is clear, a TAIL write is executed at once: HEAD moves to TAIL, unless `hung`.
//  - RING_MI_MODE is masked (6.4); bit 9 (idle) is read-only and reads 1 when the streamer has nothing to do (HEAD == TAIL, the ring not
//    valid, or the stop bit set), unless `never_idle`.
//  - RING_INSTPM is masked; bits 5 (sync flush) and 9 (TLB invalidate) clear themselves at once, bit 5 never with `sync_flush_stuck`.
//  - VCS RING_PSMI_CTL is masked; bit 3 (sleep indicator) reads `video_asleep`.
//  - `head_stuck`: HEAD reads `stuck_head` whatever is written (a ring that does not stop); `tail_drops`: TAIL writes are lost.
//  - With an `executor` installed (tests/FakeIntelGen6Streamer.hpp) a TAIL write does not move HEAD itself: the executor is called with
//    the model unlocked and moves HEAD as it executes commands; a RING_CTL write that ends a wait (bit 10 or 11) calls it too.
#pragma once
#include <stdint.h>
#include <functional>
#include <mutex>
#include "FakeIntelGen6Gt.hpp"

namespace drivertest {

class FakeIntelGen6Engines {
 public:
  static constexpr uint32_t kBases[3] = {0x02000, 0x12000, 0x22000};

  struct Engine {
    uint32_t head = 0, tail = 0, ctl = 0, start = 0;
    uint16_t mi_mode = 0, instpm = 0, psmi = 0;
    bool never_valid = false, never_idle = false, hung = false, sync_flush_stuck = false, head_stuck = false, tail_drops = false;
    uint32_t stuck_head = 0;
    bool semaphore_wait = false, event_wait = false;
    uint32_t tail_writes = 0;
  };

  explicit FakeIntelGen6Engines(FakeIntelGen6Gt& gt) : gt_(gt) {
    for (uint32_t i = 0; i < 3; ++i) attach(i);
  }

  // Thread-safe access to one engine's state.
  template <class F>
  void with(uint32_t engine, F&& f) {
    std::lock_guard<std::mutex> g(m_);
    f(e_[engine]);
  }
  Engine snapshot(uint32_t engine) {
    std::lock_guard<std::mutex> g(m_);
    return e_[engine];
  }
  // Runs the commands of engine n (HEAD to TAIL); called without the model's lock.
  std::function<void(uint32_t)> executor;
  bool running_now(uint32_t engine) {
    std::lock_guard<std::mutex> g(m_);
    return running(e_[engine]);
  }

  void set_video_asleep(bool asleep) {
    std::lock_guard<std::mutex> g(m_);
    video_asleep_ = asleep;
  }

 private:
  static uint16_t masked_write(uint16_t old, uint64_t v) {
    const uint16_t mask = static_cast<uint16_t>(v >> 16);
    return static_cast<uint16_t>((old & ~mask) | (static_cast<uint16_t>(v) & mask));
  }
  bool idle(const Engine& e) const { return !e.never_idle && (e.head == e.tail || (e.ctl & 1u) == 0 || (e.mi_mode & (1u << 8)) != 0); }
  bool running(const Engine& e) const { return (e.ctl & 1u) != 0 && (e.mi_mode & (1u << 8)) == 0 && !e.hung; }

  void attach(uint32_t i) {
    const uint32_t b = kBases[i];
    RegisterModel& r = gt_.regs;
    r.define(b + 0x30).on_write([this, i](uint64_t v) {
      bool run = false;
      {
        std::lock_guard<std::mutex> g(m_);
        Engine& e = e_[i];
        ++e.tail_writes;
        if (e.tail_drops) return;
        e.tail = static_cast<uint32_t>(v) & 0x001FFFF8u;
        if (running(e)) {
          if (executor) run = true;
          else e.head = e.tail;
        }
      }
      if (run) executor(i);
    }).on_read([this, i](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> g(m_);
      return e_[i].tail;
    });
    r.define(b + 0x34).on_write([this, i](uint64_t v) {
      std::lock_guard<std::mutex> g(m_);
      e_[i].head = static_cast<uint32_t>(v) & 0x001FFFFCu;
    }).on_read([this, i](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> g(m_);
      return e_[i].head_stuck ? e_[i].stuck_head : e_[i].head;
    });
    r.define(b + 0x38).on_write([this, i](uint64_t v) {
      std::lock_guard<std::mutex> g(m_);
      e_[i].start = static_cast<uint32_t>(v) & 0xFFFFF000u;
    }).on_read([this, i](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> g(m_);
      return e_[i].start;
    });
    r.define(b + 0x3C).on_write([this, i](uint64_t v) {
      bool run = false;
      {
        std::lock_guard<std::mutex> g(m_);
        Engine& e = e_[i];
        run = executor && (((v & (1u << 10)) && e.semaphore_wait) || ((v & (1u << 11)) && e.event_wait));
        if (v & (1u << 10)) e.semaphore_wait = false;
        if (v & (1u << 11)) e.event_wait = false;
        e.ctl = static_cast<uint32_t>(v) & ~((1u << 10) | (1u << 11));
      }
      if (run) executor(i);
    }).on_read([this, i](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> g(m_);
      const Engine& e = e_[i];
      uint32_t v = e.ctl;
      if (e.never_valid) v &= ~1u;
      return v | (e.semaphore_wait ? 1u << 10 : 0u) | (e.event_wait ? 1u << 11 : 0u);
    });
    r.define(b + 0x9C).on_write([this, i](uint64_t v) {
      std::lock_guard<std::mutex> g(m_);
      e_[i].mi_mode = masked_write(e_[i].mi_mode, v) & static_cast<uint16_t>(~(1u << 9));
    }).on_read([this, i](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> g(m_);
      return e_[i].mi_mode | (idle(e_[i]) ? 1u << 9 : 0u);
    });
    r.define(b + 0xC0).on_write([this, i](uint64_t v) {
      std::lock_guard<std::mutex> g(m_);
      e_[i].instpm = masked_write(e_[i].instpm, v);
    }).on_read([this, i](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> g(m_);
      Engine& e = e_[i];
      e.instpm &= static_cast<uint16_t>(~(1u << 9));
      if (!e.sync_flush_stuck) e.instpm &= static_cast<uint16_t>(~(1u << 5));
      return e.instpm;
    });
    if (i == 1) {
      r.define(0x12198).width(8);   // GEN6_BSD_RNCID, 64 bits (5.1)
      r.define(b + 0x50).on_write([this](uint64_t v) {
        std::lock_guard<std::mutex> g(m_);
        e_[1].psmi = masked_write(e_[1].psmi, v) & static_cast<uint16_t>(~(1u << 3));
      }).on_read([this](uint64_t) -> uint64_t {
        std::lock_guard<std::mutex> g(m_);
        return e_[1].psmi | (video_asleep_ ? 1u << 3 : 0u);
      });
    }
  }

  FakeIntelGen6Gt& gt_;
  std::mutex m_;
  Engine e_[3];
  bool video_asleep_ = false;
};

}  // namespace drivertest
