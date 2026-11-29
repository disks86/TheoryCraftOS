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

// The GPU scheduler's vocabulary (docs/GpuScheduling.md): who asks for the GPU (a client: a process, or a kernel thread that draws), what it asks with (an entity: one
// queue of work, a Direct3D context), the priority classes, the hardware queues of a GPU that schedules by itself, and the numbers the scheduler reports.
#pragma once
#include <stdint.h>

namespace gpusched {

// Who the GPU's time is shared between. A process is its id; a kernel thread that draws on its own (the desktop's renderer, a browser canvas) is kThreadClient | its
// thread id, so the two cannot collide. 0 is nobody.
using ClientId = uint64_t;
constexpr ClientId kThreadClient = uint64_t{1} << 62;
constexpr ClientId kSystemClient = (uint64_t{1} << 62) - 1;   // code outside any thread (early boot)

// The classes, numbered as Windows numbers them (D3DKMT_SCHEDULINGPRIORITYCLASS). Realtime goes before every other class and Idle after every other; the four between
// share the GPU by weight. Nothing waits for ever: see Config::max_wait_ns.
enum class PriorityClass : uint8_t { Idle = 0, BelowNormal = 1, Normal = 2, AboveNormal = 3, High = 4, Realtime = 5 };
constexpr uint32_t kPriorityClasses = 6;
constexpr uint8_t kClassUnset = 0xFF;

// An entity has two priorities, both as Direct3D's contexts have them (-7 .. 7). Its priority inside its client orders the client's entities: of those that can
// run, the highest goes first. Its weight priority counts against other clients: its work is charged to its client as less (above 0) or more (below 0) than it
// took, by a factor of two for every 3.5 steps - a quarter at 7, four times at -7 - so a client whose work is all of weight priority 4 gets about 2.2 times the
// share of one at 0 (Direct3D 12's HIGH queues, Vulkan's global priority HIGH).
constexpr int32_t kMinEntityPriority = -7;
constexpr int32_t kMaxEntityPriority = 7;
// What a piece of work of each weight priority counts for, in 1024ths of what it took: 1024 * 2^(-priority / 3.5), from -7 to 7.
constexpr uint32_t kWeightPriorityCost[15] = {4096, 3360, 2756, 2261, 1855, 1522, 1248, 1024, 840, 689, 565, 464, 380, 312, 256};

// Software: the scheduler picks which work the GPU gets next, one piece at a time. Hardware: the GPU has queues of its own that it switches between by priority and
// time slice (hardware-accelerated GPU scheduling); the scheduler gives every client a queue, sets the queue's policy and only keeps a queue from being flooded.
enum class Mode : uint8_t { Software, Hardware };

// Which of a client's work is asked about: what waits in entities' queues (the Direct3D layer's worker picks from those) or threads waiting at the device's gate.
enum class Domain : uint8_t { Queue = 0, Gate = 1 };

struct Config {
  // The share of a client of each class against the others' (Idle and Realtime are not shared by weight; theirs only order clients inside the class).
  uint32_t class_weight[kPriorityClasses] = {25, 50, 100, 200, 400, 400};
  // The foreground client's weight is multiplied by this: the program the user is looking at.
  uint32_t foreground_boost = 3;
  // A client that comes back after doing nothing starts at most this far (in its own weighted time) behind the client being served: it goes first, as an interactive
  // program should, but cannot save up a long stretch of the GPU by sleeping.
  uint64_t wake_credit_ns = 8'000'000;
  // The longest a client of each class that can run is left waiting while clients of a higher band (Realtime over the weighted classes, those over Idle) are
  // served. Past it, the client goes next - this is what keeps Idle work moving under a saturating load and keeps the rest alive under Realtime work. Inside the
  // weighted classes the shares give every client its turns, and this bound plays no part.
  uint64_t max_wait_ns[kPriorityClasses] = {2'000'000'000, 400'000'000, 200'000'000, 100'000'000, 50'000'000, 20'000'000};
  // Queued work of an Idle client is not started until every other client has been quiet for this long. Work is not preempted, so without it a program that
  // draws piece after piece, with the short gap between two pieces that its own thread needs, would find an Idle client's piece in its way every time.
  uint64_t idle_grace_ns = 5'000'000;
  // Hardware mode: the time slice a queue of each class gets before the GPU switches to another queue of the same level, and how many submissions a queue may hold
  // that the GPU has not finished (more wait in the kernel, where they can still be dropped with their context).
  uint32_t class_timeslice_us[kPriorityClasses] = {1000, 2000, 4000, 6000, 8000, 16000};
  uint32_t hardware_queue_depth = 2;
  // False: stay in software mode even on a GPU that offers hardware queues.
  bool allow_hardware = true;
};

// What a GPU that schedules by itself offers (Intel's GuC submission, NVIDIA's runlists and time-slice groups, AMD's MES).
struct HardwareCaps {
  uint32_t max_queues = 0;         // queues that can exist at once
  uint32_t priority_levels = 0;    // a queue of a higher level preempts or goes before one of a lower level (levels 0 .. priority_levels - 1)
  uint32_t max_queue_depth = 0;    // submissions a queue takes before it refuses more
  uint32_t min_timeslice_us = 0;
  uint32_t max_timeslice_us = 0;
  bool preemption = false;         // the GPU can stop work in the middle for a queue of a higher level
  bool runtime_accounting = false; // runtime_ns() is the GPU's own count
};

struct HardwareQueuePolicy {
  uint32_t level = 0;
  uint32_t timeslice_us = 0;
  bool preempts_lower = false;   // (asked for only when HardwareCaps::preemption)
};

// The queues of such a GPU. The scheduler calls these under its own lock: they must be quick and must not call back into the scheduler.
class IHardwareQueues {
 public:
  virtual HardwareCaps caps() const = 0;
  // A new queue (not 0); 0 when there is none left.
  virtual uint32_t create_queue(const HardwareQueuePolicy& policy) = 0;
  // The scheduler only gives back a queue that is empty (pending() == 0) - except when it goes away itself, with the device: then every queue is given back as it
  // is, and what is still on one is the device's to finish or drop.
  virtual void destroy_queue(uint32_t queue) = 0;
  virtual bool set_policy(uint32_t queue, const HardwareQueuePolicy& policy) = 0;
  // Submissions on the queue the GPU has not finished.
  virtual uint32_t pending(uint32_t queue) const = 0;
  // The GPU time the queue's work has used since the queue was made (0 without HardwareCaps::runtime_accounting).
  virtual uint64_t runtime_ns(uint32_t queue) const = 0;

 protected:
  constexpr IHardwareQueues() = default;
  ~IHardwareQueues() = default;
};

// A device that was left to finish a client's work on its own (a submit whose completion was deferred) tells this when a thread later had to wait for that work:
// whose it was, and how long the wait took. The time is the owner's, not the waiting thread's client's.
class IDeferredWork {
 public:
  virtual void waited_for(ClientId owner, uint64_t wait_ns) = 0;

 protected:
  constexpr IDeferredWork() = default;
  ~IDeferredWork() = default;
};

struct ClientStatistics {
  ClientId client = 0;
  PriorityClass priority_class = PriorityClass::Normal;
  bool foreground = false;
  uint32_t entities = 0;
  uint32_t hardware_queue = 0;     // hardware mode: the queue its work goes on (0: none yet)
  uint64_t gpu_time_ns = 0;        // what it was charged for (in hardware mode with runtime accounting: the GPU's count)
  uint64_t runs = 0;               // pieces of work
  uint64_t max_wait_ns = 0;        // the longest it waited for a turn
  uint64_t waited_ns = 0;          // all its waiting, added up
};

struct SchedulerStatistics {
  Mode mode = Mode::Software;
  uint32_t clients = 0;
  uint32_t entities = 0;
  uint64_t picks = 0;              // work picked from entities' queues
  uint64_t gate_entries = 0;       // device calls through the gate
  uint64_t gate_waits = 0;         // ... that had to wait for another client's
  uint64_t starvation_picks = 0;   // turns given because Config::max_wait_ns ran out
  uint64_t idle_holds = 0;         // picks that left Idle work waiting for the others to stay quiet (Config::idle_grace_ns)
  uint64_t hardware_queues = 0;    // hardware mode: queues that exist
  uint64_t shared_queue_clients = 0;   // hardware mode: clients on the shared queue because the GPU had no queue left
  uint64_t depth_holds = 0;        // hardware mode: picks that passed over work because its queue was full
};

}  // namespace gpusched
