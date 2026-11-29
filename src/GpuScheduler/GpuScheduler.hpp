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

// One GPU's scheduler (docs/GpuScheduling.md): the fair queue (GpuFairQueue.hpp) behind a lock, and the gate that every call into the device goes through.
//
// There are two ways work reaches a GPU, and both are shared by the same clients' accounts:
//  - Entities: queues of work that somebody else runs (the Direct3D layer's contexts, run by its worker). The runner asks pick() which entity goes next, runs one
//    piece of it and says what it cost with charge().
//  - The gate: threads that call the device themselves (the desktop's renderer, OpenGL, a browser canvas - and the Direct3D worker while it runs an entity's work).
//    enter() lets one thread in at a time; when it leaves, the waiting thread of the client the fair queue picks goes next, not the one that came first.
// IScheduler is what the users hold; Scheduler<Lock> is the object, with the kernel's lock in the kernel and none where one thread uses it.
#pragma once
#include "GpuScheduler/GpuFairQueue.hpp"

namespace gpusched {

// A thread waiting at the gate. grant() is called once, by the thread that leaves, outside the scheduler's lock; the waiter must stay alive until then.
class GateWaiter {
 public:
  virtual void grant() = 0;
  uint64_t waited_ns = 0;   // (set before grant(): how long it waited)

 protected:
  constexpr GateWaiter() = default;
  ~GateWaiter() = default;

 private:
  template <class Lock>
  friend class Scheduler;
  GateWaiter* next_ = nullptr;
  ClientId client_ = 0;
  uint64_t since_ns_ = 0;
};

class IScheduler {
 public:
  virtual Mode mode() const = 0;

  // Entities (FairQueue's, under the lock). add_entity gives 0 when there is no memory.
  [[nodiscard]] virtual uint32_t add_entity(ClientId client, uint64_t now_ns) = 0;
  virtual void remove_entity(uint32_t entity, uint64_t now_ns) = 0;
  virtual void set_entity_priority(uint32_t entity, int32_t priority) = 0;
  virtual int32_t entity_priority(uint32_t entity) const = 0;
  virtual void set_entity_weight_priority(uint32_t entity, int32_t priority) = 0;
  virtual int32_t entity_weight_priority(uint32_t entity) const = 0;
  virtual void set_entity_realtime(uint32_t entity, bool realtime) = 0;
  virtual bool entity_realtime(uint32_t entity) const = 0;
  virtual void set_entity_ready(uint32_t entity, bool ready, uint64_t now_ns) = 0;
  [[nodiscard]] virtual uint32_t pick(uint64_t now_ns, bool urgent = false) = 0;
  virtual void charge(uint32_t entity, uint64_t cost_ns, uint64_t now_ns) = 0;

  // Clients.
  [[nodiscard]] virtual bool set_client_class(ClientId client, PriorityClass priority_class, uint64_t now_ns) = 0;
  virtual PriorityClass client_class(ClientId client) const = 0;
  virtual void set_foreground(ClientId client) = 0;
  virtual void forget_client(ClientId client) = 0;
  [[nodiscard]] virtual uint32_t hardware_queue(ClientId client, uint64_t now_ns) = 0;
  virtual uint32_t hardware_pending(ClientId client) const = 0;

  // The gate. enter(): true when the thread is in at once; false when it must wait for waiter.grant(). `class_hint`: the class of a client nobody chose one for
  // (kClassUnset: leave it). leave(): the thread is done; `charge`: its time inside is charged to its client (false when whoever runs the entity charges the whole
  // piece of work); `discount_ns`: part of that time that was another client's and has been charged to it (charge_client).
  [[nodiscard]] virtual bool enter(ClientId client, uint8_t class_hint, GateWaiter& waiter, uint64_t now_ns) = 0;
  virtual void leave(uint64_t now_ns, bool charge, uint64_t discount_ns = 0) = 0;
  // Time that is `client`'s whoever spent it: a wait for work a device was left to finish on its own (IDeferredWork).
  virtual void charge_client(ClientId client, uint64_t cost_ns, uint64_t now_ns) = 0;
  // Should the thread inside the gate let go now, were it able to (it does its work in steps)? True when a waiting thread's client would go through before
  // the holder's if the holder asked again.
  virtual bool gate_should_yield(uint64_t now_ns) const = 0;
  // A client's claims to go through the gate as realtime (FairQueue::adjust_gate_realtime).
  virtual void adjust_gate_realtime(ClientId client, int32_t delta, uint64_t now_ns) = 0;

  virtual uint32_t statistics(ArrayView<ClientStatistics> out) const = 0;
  virtual SchedulerStatistics totals() const = 0;

 protected:
  constexpr IScheduler() = default;
  ~IScheduler() = default;
};

struct NoLock {
  void lock() {}
  void unlock() {}
};

template <class Lock>
class Scheduler final : public IScheduler {
 public:
  explicit Scheduler(allocators::IAllocator& allocator) : queue_(allocator) {}
  // (before the first client: FairQueue::configure)
  void configure(const Config& config, IHardwareQueues* hardware) {
    Guard g(lock_);
    queue_.configure(config, hardware);
  }

  Mode mode() const override {
    Guard g(lock_);
    return queue_.mode();
  }
  uint32_t add_entity(ClientId client, uint64_t now_ns) override {
    Guard g(lock_);
    return queue_.add_entity(client, now_ns);
  }
  void remove_entity(uint32_t entity, uint64_t now_ns) override {
    Guard g(lock_);
    queue_.remove_entity(entity, now_ns);
  }
  void set_entity_priority(uint32_t entity, int32_t priority) override {
    Guard g(lock_);
    queue_.set_entity_priority(entity, priority);
  }
  int32_t entity_priority(uint32_t entity) const override {
    Guard g(lock_);
    return queue_.entity_priority(entity);
  }
  void set_entity_weight_priority(uint32_t entity, int32_t priority) override {
    Guard g(lock_);
    queue_.set_entity_weight_priority(entity, priority);
  }
  int32_t entity_weight_priority(uint32_t entity) const override {
    Guard g(lock_);
    return queue_.entity_weight_priority(entity);
  }
  void set_entity_realtime(uint32_t entity, bool realtime) override {
    Guard g(lock_);
    queue_.set_entity_realtime(entity, realtime);
  }
  bool entity_realtime(uint32_t entity) const override {
    Guard g(lock_);
    return queue_.entity_realtime(entity);
  }
  void set_entity_ready(uint32_t entity, bool ready, uint64_t now_ns) override {
    Guard g(lock_);
    queue_.set_entity_ready(entity, ready, now_ns);
  }
  uint32_t pick(uint64_t now_ns, bool urgent = false) override {
    Guard g(lock_);
    return queue_.pick(now_ns, urgent);
  }
  void charge(uint32_t entity, uint64_t cost_ns, uint64_t now_ns) override {
    Guard g(lock_);
    queue_.charge(entity, cost_ns, now_ns);
  }
  bool set_client_class(ClientId client, PriorityClass priority_class, uint64_t now_ns) override {
    Guard g(lock_);
    return queue_.set_client_class(client, priority_class, now_ns);
  }
  PriorityClass client_class(ClientId client) const override {
    Guard g(lock_);
    return queue_.client_class(client);
  }
  void set_foreground(ClientId client) override {
    Guard g(lock_);
    queue_.set_foreground(client);
  }
  void forget_client(ClientId client) override {
    Guard g(lock_);
    queue_.forget_client(client);
  }
  uint32_t hardware_queue(ClientId client, uint64_t now_ns) override {
    Guard g(lock_);
    return queue_.hardware_queue(client, now_ns);
  }

  uint32_t hardware_pending(ClientId client) const override {
    Guard g(lock_);
    return queue_.hardware_pending(client);
  }

  bool enter(ClientId client, uint8_t class_hint, GateWaiter& waiter, uint64_t now_ns) override {
    Guard g(lock_);
    ++gate_entries_;
    waiter.waited_ns = 0;
    if (!busy_) {
      busy_ = true;
      holder_ = client;
      held_since_ns_ = now_ns;
      queue_.gate_pass(client, class_hint, now_ns);
      return true;
    }
    ++gate_waits_;
    waiter.client_ = client;
    waiter.since_ns_ = now_ns;
    waiter.next_ = nullptr;
    // (a client the fair queue has no record for waits as nobody's: those go in the order they came, after the clients it knows)
    if (!queue_.gate_wait(client, class_hint, now_ns)) waiter.client_ = 0;
    if (tail_) tail_->next_ = &waiter;
    else head_ = &waiter;
    tail_ = &waiter;
    return false;
  }

  void charge_client(ClientId client, uint64_t cost_ns, uint64_t now_ns) override {
    Guard g(lock_);
    queue_.gate_charge(client, cost_ns, now_ns);
  }

  bool gate_should_yield(uint64_t now_ns) const override {
    Guard g(lock_);
    return busy_ && head_ && queue_.gate_waiter_precedes(holder_, now_ns > held_since_ns_ ? now_ns - held_since_ns_ : 0, now_ns);
  }
  void adjust_gate_realtime(ClientId client, int32_t delta, uint64_t now_ns) override {
    Guard g(lock_);
    queue_.adjust_gate_realtime(client, delta, now_ns);
  }

  void leave(uint64_t now_ns, bool charge, uint64_t discount_ns = 0) override {
    GateWaiter* next = nullptr;
    {
      Guard g(lock_);
      const uint64_t held = now_ns > held_since_ns_ ? now_ns - held_since_ns_ : 0;
      if (charge && held > discount_ns) queue_.gate_charge(holder_, held - discount_ns, now_ns);
      const ClientId client = queue_.gate_pick(now_ns);
      next = take_waiter(client);
      if (!next) {
        busy_ = false;
        holder_ = 0;
      } else {
        holder_ = next->client_;
        held_since_ns_ = now_ns;
        next->waited_ns = now_ns > next->since_ns_ ? now_ns - next->since_ns_ : 0;
      }
    }
    if (next) next->grant();
  }

  uint32_t statistics(ArrayView<ClientStatistics> out) const override {
    Guard g(lock_);
    return queue_.statistics(out);
  }
  SchedulerStatistics totals() const override {
    Guard g(lock_);
    SchedulerStatistics s = queue_.totals();
    s.gate_entries = gate_entries_;
    s.gate_waits = gate_waits_;
    return s;
  }

 private:
  class Guard {
   public:
    explicit Guard(Lock& lock) : lock_(lock) { lock_.lock(); }
    ~Guard() { lock_.unlock(); }
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;

   private:
    Lock& lock_;
  };

  // The first waiter of `client` (0: the first of nobody's - and when the client has none, the first of all, so that the gate never stays shut on waiters).
  GateWaiter* take_waiter(ClientId client) {
    GateWaiter* before = nullptr;
    GateWaiter* found = nullptr;
    for (GateWaiter* w = head_, *prev = nullptr; w; prev = w, w = w->next_)
      if (w->client_ == client) {
        found = w;
        before = prev;
        break;
      }
    if (!found) {
      found = head_;
      before = nullptr;
    }
    if (!found) return nullptr;
    if (before) before->next_ = found->next_;
    else head_ = found->next_;
    if (tail_ == found) tail_ = before;
    found->next_ = nullptr;
    return found;
  }

  mutable Lock lock_;
  FairQueue queue_;
  GateWaiter* head_ = nullptr;
  GateWaiter* tail_ = nullptr;
  ClientId holder_ = 0;
  uint64_t held_since_ns_ = 0;
  uint64_t gate_entries_ = 0, gate_waits_ = 0;
  bool busy_ = false;
};

}  // namespace gpusched
