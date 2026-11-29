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

// The Direct3D kernel's lock (docs/GpuScheduling.md, "The layer's lock"). Every call into the kernel holds it, and so does the worker while it runs a slice
// of a command stream, so who gets it next decides who gets on: a program handing over a stream, another one waiting for a fence, the worker. A mutex gave it
// in the order of arrival; this one is a gate of the GPU scheduler with accounts of its own: the waiting thread of the client that has held the lock least
// for its class and weight goes next (a process, or a kernel thread such as the worker; gpusched::caller), a process with a realtime context before all,
// and the time a thread holds it - checking a stream, running a slice - is charged to its client. Not recursive, like the mutex it replaces.
#pragma once
#include "GpuScheduler/GpuScheduler.hpp"
#include "GpuScheduler/GpuThread.hpp"
#include "Kernel/Sync.hpp"

namespace dxgk {

class SchedulerLock {
 public:
  explicit SchedulerLock(allocators::IAllocator& allocator) : scheduler_(allocator) { scheduler_.configure(gpusched::Config{}, nullptr); }
  SchedulerLock(const SchedulerLock&) = delete;
  SchedulerLock& operator=(const SchedulerLock&) = delete;

  void lock() {
    const gpusched::Caller caller = gpusched::caller();
    Waiter waiter;
    if (!scheduler_.enter(caller.client, caller.class_hint, waiter, gpusched::clock_ns())) waiter.event.wait();
  }
  void unlock() { scheduler_.leave(gpusched::clock_ns(), true); }
  // A thread whose client would get the lock before the holder's is waiting (the holder, doing a long job in steps, lets go between two of them).
  bool should_yield() const { return scheduler_.gate_should_yield(gpusched::clock_ns()); }
  // The lock's accounts: classes, the foreground client and realtime claims are set here as on the adapters' schedulers.
  gpusched::IScheduler& scheduler() { return scheduler_; }

 private:
  // (the scheduler's own lock: short sections, from threads only)
  struct Inner {
    kernel::Mutex mutex;
    void lock() { mutex.lock(); }
    void unlock() { mutex.unlock(); }
  };
  struct Waiter final : gpusched::GateWaiter {
    kernel::Event event;
    void grant() override { event.set(); }
  };
  gpusched::Scheduler<Inner> scheduler_;
};

class LockGuard {
 public:
  explicit LockGuard(SchedulerLock& lock) : lock_(lock) { lock_.lock(); }
  ~LockGuard() { lock_.unlock(); }
  LockGuard(const LockGuard&) = delete;
  LockGuard& operator=(const LockGuard&) = delete;

 private:
  SchedulerLock& lock_;
};

}  // namespace dxgk
