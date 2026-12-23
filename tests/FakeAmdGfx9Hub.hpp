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

// Host tests only: the invalidation engine of a GFX9 VM hub (docs/Hardware/AMD/Vega.md 9.6) on the register BAR model:
//   - VM_INVALIDATE_ENGn_SEM: a read returns 1 and takes the semaphore when it is free, 0 while it is held; writing 0 releases it;
//   - VM_INVALIDATE_ENGn_REQ: a write clears the ACK register and, unless the engine is "deaf", sets the requested VMID bits in it;
//   - the model counts acquisitions and releases, records every request word, and notes a request written while a semaphore user
//     does not hold the semaphore (`unheld_requests`), or two requests without an acknowledged read in between (`overlaps`).
#pragma once
#include <stdint.h>
#include <mutex>
#include <vector>
#include "RegisterModel.hpp"

namespace amdgfx9test {

class FakeAmdGfx9HubEngine {
 public:
  // Dword addresses of the engine's three registers.
  FakeAmdGfx9HubEngine(drivertest::RegisterModel& bar, uint32_t sem_word, uint32_t req_word, uint32_t ack_word, bool uses_semaphore)
      : bar_(bar), ack_byte_(4ull * ack_word), uses_semaphore_(uses_semaphore) {
    bar_.define(4ull * sem_word)
        .on_read([this](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> guard(mutex_);
          if (never_grant_ || held_) return 0;
          held_ = true;
          ++acquired_;
          return 1;
        })
        .on_write([this](uint64_t v) {
          std::lock_guard<std::mutex> guard(mutex_);
          if (v == 0 && held_) {
            held_ = false;
            ++released_;
          }
        });
    bar_.define(4ull * req_word).on_write([this](uint64_t v) {
      bool deaf;
      {
        std::lock_guard<std::mutex> guard(mutex_);
        requests_.push_back(static_cast<uint32_t>(v));
        if (uses_semaphore_ && !held_) ++unheld_requests_;
        if (pending_) ++overlaps_;
        pending_ = true;
        deaf = deaf_;
      }
      bar_.poke(ack_byte_, deaf ? 0 : (v & 0xFFFF));
    });
    bar_.define(ack_byte_).on_read([this](uint64_t value) -> uint64_t {
      std::lock_guard<std::mutex> guard(mutex_);
      if (value != 0) pending_ = false;
      return value;
    });
  }

  void set_deaf(bool deaf) {
    std::lock_guard<std::mutex> guard(mutex_);
    deaf_ = deaf;
  }
  void set_never_grant(bool never) {
    std::lock_guard<std::mutex> guard(mutex_);
    never_grant_ = never;
  }
  std::vector<uint32_t> requests() {
    std::lock_guard<std::mutex> guard(mutex_);
    return requests_;
  }
  uint32_t acquired() {
    std::lock_guard<std::mutex> guard(mutex_);
    return acquired_;
  }
  uint32_t released() {
    std::lock_guard<std::mutex> guard(mutex_);
    return released_;
  }
  uint32_t unheld_requests() {
    std::lock_guard<std::mutex> guard(mutex_);
    return unheld_requests_;
  }
  uint32_t overlaps() {
    std::lock_guard<std::mutex> guard(mutex_);
    return overlaps_;
  }
  bool held() {
    std::lock_guard<std::mutex> guard(mutex_);
    return held_;
  }
  void clear() {
    std::lock_guard<std::mutex> guard(mutex_);
    requests_.clear();
    acquired_ = released_ = unheld_requests_ = overlaps_ = 0;
    pending_ = false;
  }

 private:
  drivertest::RegisterModel& bar_;
  uint64_t ack_byte_;
  bool uses_semaphore_;
  std::mutex mutex_;
  bool held_ = false, deaf_ = false, never_grant_ = false, pending_ = false;
  uint32_t acquired_ = 0, released_ = 0, unheld_requests_ = 0, overlaps_ = 0;
  std::vector<uint32_t> requests_;
};

}  // namespace amdgfx9test
