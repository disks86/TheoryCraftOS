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

// A model of the DMA Bridge side of the card (docs/Hardware/Qualcomm/CloudAi100.md 5.5, 9.3, 10.4, 10.5, 14.3): the 16 DBC register windows of the
// DBC BAR, the request queue the host fills and the response queue the device fills, both in host memory, and a card memory the requests copy to
// and from. Written from the document's tables (it decodes elements from raw bytes at the offsets of 10.4, not with the driver's functions).
//
// Assumptions of this model:
// - The device learns a DBC's queue address and size from ACTIVATE_TO_DEV; here the test tells it (configure()).
// - A REQTP write makes the device consume requests from REQHP up to the new tail at once (`auto_run`), or when the test calls run().
// - A request with "generate completion" writes {req_id, status} at RSPTP and advances it; status is 0 unless `status_for` names the request ID.
//   When the response queue is full (RSPTP + 1 == RSPHP) the device stops consuming until the host frees a response.
// - The DBC's MSI (counted in `msi`, and `on_msi` called with no model lock held) fires when the response queue goes from empty to non-empty.
// - Semaphores: INIT/INC/DEC change the DBC's 32 counters; a wait whose condition does not hold stops the queue at that request (it is retried on
//   the next run()). Fences are taken as satisfied: this model completes every transfer before it looks at the next request.
// - Checked against 10.4: reserved bytes and bits zero, direction 3 never used, bulk set on every transfer, force MSI never set (single vector, 16.4),
//   at most one presync command, a fence only on an enabled command (16.8), a doorbell address aligned to its width, every host address inside a
//   live device allocation of the arena, every card address inside the card memory.
// - Thread-safe (one recursive mutex over the queues, the card memory and every record), so a test may run the device on its own thread (run() in
//   a loop with `auto_run` off) against submitters, waiters and the interrupt thread. Set `status_for` and `on_msi` before the threads start and
//   read the records after they end. deconfigure() is the device's side of DEACTIVATE (10.2.5) or of a subsystem restart (15.4): it stops using
//   the queue memory at once, so the host may free it afterwards. A host write of REQTP or RSPHP on a DBC the device no longer serves is ignored
//   and counted (`late_writes`): the consumer may finish a round, or a submitter its tail write, after the deactivate or the restart crossed it.
//   On a DBC that was never configured such a write is still a violation.
#pragma once
#include <stdint.h>
#include <string.h>
#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeQcomAicDbc {
 public:
  static constexpr uint64_t kWindowBase = 0x20000, kWindowStride = 0x1000, kBarBytes = 0x30000;
  static constexpr uint32_t kReqhp = 0x0, kReqtp = 0x4, kRsphp = 0x8, kRsptp = 0xc;
  struct Doorbell {
    uint32_t dbc;
    uint64_t address;
    uint32_t width;   // bits
    uint32_t value;
  };
  struct Seen {   // one request as the device consumed it
    uint32_t dbc;
    uint16_t req_id;
    uint8_t cmd;
    uint64_t src, dest;
    uint32_t len;
    uint32_t sem[4];
  };

  RegisterModel regs{"dbc", kBarBytes};
  std::atomic<bool> auto_run{true};
  std::map<uint16_t, uint16_t> status_for;
  std::function<void(uint32_t dbc)> on_msi;
  std::vector<uint8_t> card = std::vector<uint8_t>(1u << 20);   // card addresses 0 .. 1 MiB
  std::vector<Doorbell> doorbells;
  std::vector<Seen> seen;
  std::vector<std::string> violations;
  uint32_t msi[16] = {};
  int32_t semaphores[16][32] = {};
  uint32_t late_writes = 0;

  explicit FakeQcomAicDbc(DmaArena& arena) : arena_(arena) {
    for (uint32_t i = 0; i < 16; ++i) {
      const uint64_t w = kWindowBase + i * kWindowStride;
      regs.define(w + kReqhp).on_write([this](uint64_t) { violation("host wrote REQHP"); });
      regs.define(w + kRsptp).on_write([this](uint64_t) { violation("host wrote RSPTP"); });
      regs.define(w + kReqtp).on_write([this, i](uint64_t v) { tail_written(i, static_cast<uint32_t>(v)); });
      regs.define(w + kRsphp).on_write([this, i](uint64_t v) {
        {
          std::lock_guard<std::recursive_mutex> guard(mutex_);
          if (queue_[i].elements == 0 && gone_[i]) ++late_writes;
          else if (v >= queue_[i].elements) violations.push_back("RSPHP outside the queue");
        }
        if (auto_run) run();   // room in the response queue may let a stalled queue go on
      });
    }
  }

  void configure(uint32_t dbc, uint64_t queue_bus, uint32_t elements, uint64_t response_offset) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    queue_[dbc] = Queue{queue_bus, elements, response_offset};
    gone_[dbc] = false;
    regs.poke(window(dbc) + kReqhp, 0);
    regs.poke(window(dbc) + kReqtp, 0);
    regs.poke(window(dbc) + kRsphp, 0);
    regs.poke(window(dbc) + kRsptp, 0);
  }
  // DEACTIVATE seen by the device: the queue memory is no longer touched.
  void deconfigure(uint32_t dbc) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    queue_[dbc] = Queue{};
    gone_[dbc] = true;
  }
  // Consumes what every queue holds.
  void run() {
    std::vector<uint32_t> fire;
    {
      std::lock_guard<std::recursive_mutex> guard(mutex_);
      for (uint32_t i = 0; i < 16; ++i)
        if (queue_[i].elements) consume(i, fire);
    }
    for (uint32_t dbc : fire)
      if (on_msi) on_msi(dbc);
  }
  uint32_t reqhp(uint32_t dbc) { return static_cast<uint32_t>(regs.peek(window(dbc) + kReqhp)); }
  uint32_t rsptp(uint32_t dbc) { return static_cast<uint32_t>(regs.peek(window(dbc) + kRsptp)); }
  static uint64_t window(uint32_t dbc) { return kWindowBase + dbc * kWindowStride; }
  void card_fill(uint64_t at, const std::vector<uint8_t>& bytes) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    memcpy(card.data() + at, bytes.data(), bytes.size());
  }
  // A copy of card memory, taken under the lock (for a test that reads it while the device runs).
  std::vector<uint8_t> card_read(uint64_t at, size_t bytes) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return std::vector<uint8_t>(card.begin() + static_cast<std::ptrdiff_t>(at), card.begin() + static_cast<std::ptrdiff_t>(at + bytes));
  }
  size_t seen_count() {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return seen.size();
  }

 private:
  struct Queue {
    uint64_t bus = 0;
    uint32_t elements = 0;
    uint64_t response_offset = 0;
  };
  static uint64_t le(const uint8_t* p, int bytes) {
    uint64_t v = 0;
    for (int i = bytes - 1; i >= 0; --i) v = (v << 8) | p[i];
    return v;
  }
  void violation(const std::string& what) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    violations.push_back(what);
  }
  void tail_written(uint32_t dbc, uint32_t tail) {
    {
      std::lock_guard<std::recursive_mutex> guard(mutex_);
      if (queue_[dbc].elements == 0 && gone_[dbc]) ++late_writes;   // a submission that crossed the device's subsystem restart (15.4)
      else if (queue_[dbc].elements == 0) violations.push_back("REQTP written on a DBC that was not activated");
      else if (tail >= queue_[dbc].elements) violations.push_back("REQTP outside the queue");
    }
    if (auto_run) run();
  }
  bool sem_ready(uint32_t dbc, uint32_t word) {
    const uint32_t cmd = (word >> 24) & 7, index = (word >> 16) & 31, value = word & 0xfff;
    const int32_t s = semaphores[dbc][index];
    if (!(word >> 31)) return true;
    switch (cmd) {
      case 4: return s == static_cast<int32_t>(value);
      case 5: return s >= static_cast<int32_t>(value);
      case 6: return s > 0;
      default: return true;
    }
  }
  void sem_run(uint32_t dbc, uint32_t word) {
    if (!(word >> 31)) return;
    const uint32_t cmd = (word >> 24) & 7, index = (word >> 16) & 31, value = word & 0xfff;
    int32_t& s = semaphores[dbc][index];
    if (cmd == 1) s = static_cast<int32_t>(value);
    if (cmd == 2) ++s;
    if (cmd == 3) --s;
    if (cmd == 6) --s;
  }
  bool host_ok(uint64_t address, uint32_t len) { return len == 0 || arena_.device_range_ok(address, len); }
  bool card_ok(uint64_t address, uint32_t len) { return address <= card.size() && len <= card.size() - address; }
  // (mutex_ held)
  void consume(uint32_t dbc, std::vector<uint32_t>& fire) {
    const Queue& q = queue_[dbc];
    const uint64_t w = window(dbc);
    uint32_t head = static_cast<uint32_t>(regs.peek(w + kReqhp));
    const uint32_t tail = static_cast<uint32_t>(regs.peek(w + kReqtp));
    while (head != tail && tail < q.elements) {
      const uint8_t* e = reinterpret_cast<const uint8_t*>(q.bus + uint64_t{head} * 64);
      const uint16_t req_id = static_cast<uint16_t>(le(e + 0, 2));
      const uint8_t cmd = e[3];
      const uint64_t src = le(e + 8, 8), dest = le(e + 16, 8);
      const uint32_t len = static_cast<uint32_t>(le(e + 24, 4));
      const uint64_t db_addr = le(e + 32, 8);
      const uint8_t db_len = e[40];
      const uint32_t db_data = static_cast<uint32_t>(le(e + 44, 4));
      uint32_t sem[4];
      for (int i = 0; i < 4; ++i) sem[i] = static_cast<uint32_t>(le(e + 48 + 4 * i, 4));
      if (le(e + 4, 4) != 0 || le(e + 28, 4) != 0 || e[41] != 0 || le(e + 42, 2) != 0) violations.push_back("reserved request bytes not zero");
      if (cmd & 0x64) violations.push_back("reserved cmd bits set");
      if (cmd & 0x80) violations.push_back("force MSI set in single-vector mode");
      const uint32_t direction = cmd & 3;
      if (direction == 3) violations.push_back("direction 3");
      if (direction != 0 && !(cmd & 0x08)) violations.push_back("a transfer without the bulk bit");
      if ((db_len & 0x7c) != 0 || (db_len & 3) == 3) violations.push_back("bad db_len");
      int presync = 0;
      for (uint32_t s : sem) {
        if ((s & 0x18a0f000u) != 0) violations.push_back("reserved semaphore bits set");
        if (((s >> 29) & 3) && !(s >> 31)) violations.push_back("fence on a disabled semaphore command (16.8)");
        if ((s >> 31) && ((s >> 24) & 7) == 7) violations.push_back("semaphore command 7");
        if ((s >> 31) && ((s >> 22) & 1)) ++presync;
      }
      if (presync > 1) violations.push_back("two presync commands");
      // Presync waits block the queue.
      bool ready = true;
      for (uint32_t s : sem)
        if ((s >> 22) & 1) ready &= sem_ready(dbc, s);
      if (!ready) break;
      // Completion needs room in the response queue.
      const uint32_t rsphp = static_cast<uint32_t>(regs.peek(w + kRsphp));
      uint32_t rsptp = static_cast<uint32_t>(regs.peek(w + kRsptp));
      if ((cmd & 0x10) && (rsptp + 1) % q.elements == rsphp) break;
      for (uint32_t s : sem)
        if ((s >> 22) & 1) sem_run(dbc, s);
      if (direction == 1) {
        if (!host_ok(src, len) || !card_ok(dest, len)) violations.push_back("inbound transfer outside memory");
        else memcpy(card.data() + dest, reinterpret_cast<const void*>(src), len);
      } else if (direction == 2) {
        if (!card_ok(src, len) || !host_ok(dest, len)) violations.push_back("outbound transfer outside memory");
        else memcpy(reinterpret_cast<void*>(dest), card.data() + src, len);
      }
      for (uint32_t s : sem)
        if (!((s >> 22) & 1)) {
          if (!sem_ready(dbc, s)) violations.push_back("postsync wait (the model cannot block after the transfer)");
          sem_run(dbc, s);
        }
      if (db_len & 0x80) {
        const uint32_t width = (db_len & 3) == 0 ? 32 : (db_len & 3) == 1 ? 16 : 8;
        if (db_addr % (width / 8) != 0) violations.push_back("doorbell address not aligned");
        doorbells.push_back(Doorbell{dbc, db_addr, width, width == 32 ? db_data : db_data & ((1u << width) - 1)});
      }
      seen.push_back(Seen{dbc, req_id, cmd, src, dest, len, {sem[0], sem[1], sem[2], sem[3]}});
      if (cmd & 0x10) {
        const bool was_empty = rsptp == rsphp;
        const auto found = status_for.find(req_id);
        const uint32_t word = uint32_t{req_id} | (uint32_t{found == status_for.end() ? uint16_t{0} : found->second} << 16);
        __atomic_store_n(reinterpret_cast<uint32_t*>(q.bus + q.response_offset + uint64_t{rsptp} * 4), word, __ATOMIC_RELEASE);
        rsptp = (rsptp + 1) % q.elements;
        regs.poke(w + kRsptp, rsptp);
        if (was_empty) {
          ++msi[dbc];
          fire.push_back(dbc);
        }
      }
      head = (head + 1) % q.elements;
      regs.poke(w + kReqhp, head);
    }
  }

  DmaArena& arena_;
  std::recursive_mutex mutex_;
  Queue queue_[16];
  bool gone_[16] = {};   // deconfigured: host writes are late, not violations
};

}  // namespace drivertest
