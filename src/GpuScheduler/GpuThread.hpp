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

// The GPU scheduler's view of the calling thread: whose GPU work it is doing (kernel::Thread's gpu_* fields, which only the thread itself writes), and the clock.
#pragma once
#include "GpuScheduler/GpuTypes.hpp"
#include "Kernel/Delay.hpp"
#include "Kernel/Thread.hpp"

namespace gpusched {

// Nanoseconds from the time stamp counter (0 until it is calibrated: then every piece of work costs nothing and clients simply take turns).
inline uint64_t clock_ns() {
  const uint64_t per_us = hardware::tsc_ticks_per_us();
  if (!per_us) return 0;
  const uint64_t ticks = hardware::read_tsc();
  return ticks / per_us * 1000 + ticks % per_us * 1000 / per_us;
}

struct Caller {
  ClientId client = kSystemClient;
  uint8_t class_hint = kClassUnset;
  bool accounted = false;   // whoever set the client charges the work: the gate does not
};

inline Caller caller() {
  Caller c;
  const kernel::Thread* t = kernel::current_thread();
  if (!t) return c;
  if (t->gpu_client) {
    c.client = t->gpu_client;
    c.accounted = t->gpu_accounted;
  } else {
    c.client = kThreadClient | t->id;
    c.class_hint = t->gpu_class;
  }
  return c;
}

// The calling kernel thread's class as a client of its own (a thread that draws for the system: the desktop's renderer is High).
inline void set_thread_class(PriorityClass priority_class) {
  if (kernel::Thread* t = kernel::current_thread()) t->gpu_class = static_cast<uint8_t>(priority_class);
}

// While one of these lives, the calling thread's device calls are `client`'s, and the gate does not charge them: the owner charges the whole piece of work, less
// gate_wait_ns(), the time the thread stood at gates behind other clients. For a thread that runs other clients' queued work (the Direct3D worker).
class ActingFor {
 public:
  explicit ActingFor(ClientId client) : thread_(kernel::current_thread()) {
    if (!thread_) return;
    client_ = thread_->gpu_client;
    accounted_ = thread_->gpu_accounted;
    wait_ns_ = thread_->gpu_gate_wait_ns;
    thread_->gpu_client = client;
    thread_->gpu_accounted = true;
    thread_->gpu_gate_wait_ns = 0;
  }
  ~ActingFor() {
    if (!thread_) return;
    thread_->gpu_client = client_;
    thread_->gpu_accounted = accounted_;
    thread_->gpu_gate_wait_ns += wait_ns_;   // (an outer scope's count goes on, with this one's waits in it)
  }
  ActingFor(const ActingFor&) = delete;
  ActingFor& operator=(const ActingFor&) = delete;
  uint64_t gate_wait_ns() const { return thread_ ? thread_->gpu_gate_wait_ns : 0; }

 private:
  kernel::Thread* thread_;
  ClientId client_ = 0;
  uint64_t wait_ns_ = 0;
  bool accounted_ = false;
};

}  // namespace gpusched
