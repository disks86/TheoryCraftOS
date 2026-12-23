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

// Host tests only: the command-streamer side of Gen11 engines, written from docs/Hardware/Intel/Gen11IceLake.md 7.4, 10.4, 10.5 and
// 15.5 (not from the unit's code), on the GT register model of tests/FakeIntelIclGt.hpp.
//
// Assumptions of this model (each one a reading of the document):
//  1. MI_MODE (base + 0x9C) and RESET_CTL (base + 0xD0) are masked registers. MI_MODE bit 9 (idle) reads 1 while STOP_RING (bit 8) is set,
//     unless `never_idle`. RESET_CTL: a request (bit 0) makes "ready" (bit 1) read 1 unless `never_ready`; withdrawing the request
//     clears it. Bit 2 (catastrophic error) is set by the test and cleared by a masked write of bit 2.
//  2. The submit queue (base + 0x510 .. 0x51C) is plain storage; a write of 1 to EXECLIST_CONTROL (base + 0x550) loads it: the two
//     descriptors are recorded as one load. Nothing else happens until the test makes the hardware report something (promote(),
//     complete(), preempted()): the CSB entry is written into the status page (dwords 0x10 + 2n: status, descriptor bits 63:32), then
//     the write pointer (dword 0x2F) advanced modulo 12. CONTEXT_STATUS_PTR (base + 0x3A0) keeps what was written to it.
//  3. GDRST (0x941C) bits read 1 for `gdrst_reads` reads after they are written, then 0, unless they are in `gdrst_stuck`. Every written
//     value is recorded.
//  4. SFC (15.5 step 3): VDBOX SFC_LOCK_STATUS bit 0 (usage) is set by the test, bit 1 (acknowledge) follows SFC_FORCED_LOCK bit 0
//     unless `sfc_no_ack`; `sfc_release_on_lock` clears the usage bit when the lock is set. VEBOX the same with SFC_USAGE, SFC_LOCK_ACK.
//  5. An engine's status page may instead be device memory the driver allocated (`page`, 1024 dwords), and `on_load` (if set) runs
//     after a load was recorded, outside the model's lock: the board of tests/FakeIntelIclBoard.hpp runs the commands there.
#pragma once
#include <functional>
#include <stdint.h>
#include <map>
#include <memory>
#include <mutex>
#include <vector>
#include "FakeIntelIclGt.hpp"

namespace drivertest {

class FakeIntelIclEngines {
 public:
  struct Load {
    uint64_t element0 = 0, element1 = 0;
  };
  struct Engine {
    uint32_t base = 0;
    std::vector<uint32_t>* status_page = nullptr;   // the page the driver gave the engine (HWS_PGA)
    uint32_t* page = nullptr;                       // or the page in device memory (assumption 5)
    std::function<void(Engine&, const Load&)> on_load;
    uint32_t write_pointer = 11;
    std::vector<Load> loads;
    bool never_idle = false;
    bool never_ready = false;
    bool sfc_no_ack = false;
    bool sfc_release_on_lock = false;
    bool vebox = false;
  };

  explicit FakeIntelIclEngines(FakeIntelIclGt& gt) : gt_(gt) {
    gt_.regs().define(0x941C).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(m_);
      gdrst_written.push_back(static_cast<uint32_t>(v));
      gdrst_left_ = gdrst_reads;
    }).on_read([this](uint64_t v) -> uint64_t {
      std::lock_guard<std::mutex> g(m_);
      if (gdrst_left_ > 0) {
        --gdrst_left_;
        return v;
      }
      return v & gdrst_stuck;
    });
  }

  // Declares an engine at `base`; `vebox` selects the VEBOX SFC registers.
  Engine& add(uint32_t base, std::vector<uint32_t>* status_page, bool vebox = false) {
    auto e = std::make_unique<Engine>();
    e->base = base;
    e->status_page = status_page;
    e->vebox = vebox;
    Engine* engine = e.get();
    engines_[base] = std::move(e);
    RegisterModel& r = gt_.regs();
    masked(base + 0x9C, [](uint32_t value) { return value; });
    r.define(base + 0x9C).on_read([this, engine](uint64_t v) -> uint64_t {
      const uint32_t value = static_cast<uint32_t>(v) & ~(1u << 9);
      return ((value & (1u << 8)) && !engine->never_idle) ? (value | (1u << 9)) : value;
    });
    masked(base + 0xD0, [engine](uint32_t value) {
      if ((value & 1u) && !engine->never_ready) value |= 2u;
      if ((value & 1u) == 0) value &= ~2u;
      return value;
    });
    r.define(base + 0xD0).on_write([this, base, engine](uint64_t v) {
      const uint32_t enable = static_cast<uint32_t>(v >> 16);
      uint32_t value = static_cast<uint32_t>(gt_.regs().peek(base + 0xD0));
      if (enable & 4u) value &= ~4u;   // the catastrophic-error bit is cleared by writing it (assumption 1)
      value = (value & ~(enable & 3u)) | (static_cast<uint32_t>(v) & enable & 3u);
      if ((value & 1u) && !engine->never_ready) value |= 2u;
      if ((value & 1u) == 0) value &= ~2u;
      gt_.regs().poke(base + 0xD0, value);
    });
    r.define(base + 0x550).on_write([this, engine](uint64_t v) {
      if ((v & 1u) == 0) return;
      RegisterModel& regs = gt_.regs();
      Load l;
      l.element0 = regs.peek(engine->base + 0x510) | (regs.peek(engine->base + 0x514) << 32);
      l.element1 = regs.peek(engine->base + 0x518) | (regs.peek(engine->base + 0x51C) << 32);
      {
        std::lock_guard<std::mutex> g(m_);
        engine->loads.push_back(l);
      }
      if (engine->on_load) engine->on_load(*engine, l);
    });
    // SFC (assumption 4).
    const uint32_t lock_reg = base + (vebox ? 0x201C : 0x88C);
    r.define(lock_reg).on_write([this, base, engine](uint64_t v) {
      RegisterModel& regs = gt_.regs();
      const uint32_t usage_reg = base + (engine->vebox ? 0x2014 : 0x890);
      const uint32_t ack_reg = base + (engine->vebox ? 0x2018 : 0x890);
      const uint32_t ack_bit = engine->vebox ? 1u : 2u;
      if (v & 1u) {
        if (!engine->sfc_no_ack) regs.poke_bits(ack_reg, ack_bit);
        if (engine->sfc_release_on_lock) regs.poke_bits(usage_reg, 0, 1u);
      } else {
        regs.poke_bits(ack_reg, 0, ack_bit);
      }
    });
    return *engine;
  }

  Engine& engine(uint32_t base) { return *engines_.at(base); }

  // The hardware reports a CSB event: status dword `status`, the upper descriptor dword `context_high`.
  void report(uint32_t base, uint32_t status, uint32_t context_high) {
    Engine& e = engine(base);
    e.write_pointer = (e.write_pointer + 1) % 12;
    uint32_t* page = e.page ? e.page : e.status_page->data();
    __atomic_store_n(&page[0x10 + 2 * e.write_pointer], status, __ATOMIC_RELAXED);
    __atomic_store_n(&page[0x10 + 2 * e.write_pointer + 1], context_high, __ATOMIC_RELAXED);
    __atomic_store_n(&page[0x2F], e.write_pointer, __ATOMIC_RELEASE);
  }
  // 10.5 status bits.
  static constexpr uint32_t kIdleToActive = 1u << 0, kPreempted = 1u << 1, kElementSwitch = 1u << 2, kActiveToIdle = 1u << 3;
  static constexpr uint32_t kComplete = 1u << 4, kLiteRestore = 1u << 15;
  // The last load runs (idle to active), its element 0 completes and the engine switches to element 1 or goes idle.
  void promote(uint32_t base) { report(base, kIdleToActive, static_cast<uint32_t>(last_load(base).element0 >> 32)); }
  void promote_load(uint32_t base, const Load& load) { report(base, kIdleToActive, static_cast<uint32_t>(load.element0 >> 32)); }
  void preempted(uint32_t base) { report(base, kPreempted, static_cast<uint32_t>(last_load(base).element0 >> 32)); }
  void complete(uint32_t base, uint64_t descriptor, bool idle) {
    report(base, kComplete | (idle ? kActiveToIdle : kElementSwitch), static_cast<uint32_t>(descriptor >> 32));
  }
  // An engine reset: the hardware pointer goes back to its reset value (the driver resets the status page copy).
  void reset_pointer(uint32_t base) { engine(base).write_pointer = 11; }

  Load last_load(uint32_t base) {
    std::lock_guard<std::mutex> g(m_);
    Engine& e = engine(base);
    return e.loads.empty() ? Load{} : e.loads.back();
  }
  size_t loads(uint32_t base) {
    std::lock_guard<std::mutex> g(m_);
    return engine(base).loads.size();
  }

  uint32_t gdrst_reads = 2;
  uint32_t gdrst_stuck = 0;
  std::vector<uint32_t> gdrst_written;

 private:
  template <class Adjust>
  void masked(uint32_t offset, Adjust adjust) {
    gt_.regs().define(offset).on_write([this, offset, adjust](uint64_t v) {
      const uint32_t enable = static_cast<uint32_t>(v >> 16);
      uint32_t value = static_cast<uint32_t>(gt_.regs().peek(offset)) & 0xFFFFu;
      value = (value & ~enable) | (static_cast<uint32_t>(v) & enable & 0xFFFFu);
      gt_.regs().poke(offset, adjust(value));
    });
  }

  FakeIntelIclGt& gt_;
  std::mutex m_;
  std::map<uint32_t, std::unique_ptr<Engine>> engines_;
  uint32_t gdrst_left_ = 0;
};

}  // namespace drivertest
