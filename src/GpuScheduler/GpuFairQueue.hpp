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

// Which client's work the GPU gets next (docs/GpuScheduling.md). No locks here: the owner (GpuScheduler.hpp) locks.
//
// Software mode is start-time fair queueing on measured GPU time. What a piece of GPU work costs is not known before it has run, so every client has a virtual time
// that moves on by what its work did cost, divided by its weight; of the clients that have work, the one with the least virtual time goes. A client that used less
// than its share - a program that draws a little each frame, next to one that never stops - is therefore always ahead, and is served as soon as the piece in progress
// ends. Realtime clients go before the weighted classes and Idle ones after; a client of a lower band that has waited longer than its class allows goes first.
//
// Hardware mode leaves the choice to the GPU: every client gets a hardware queue with a level and a time slice from its class, work is handed over in the order it
// came, and the only thing held back is work for a queue that is full.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "GpuScheduler/GpuTypes.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace gpusched {

class FairQueue {
 public:
  explicit FairQueue(allocators::IAllocator& allocator) : clients_(allocator), entities_(allocator) {}
  FairQueue(const FairQueue&) = delete;
  FairQueue& operator=(const FairQueue&) = delete;
  ~FairQueue() { release_hardware(); }

  // `hardware`: the GPU's own queues, or nullptr. Hardware mode is taken when they can hold apart at least two clients. Call before any client exists.
  void configure(const Config& config, IHardwareQueues* hardware) {
    release_hardware();
    config_ = config;
    for (uint32_t& w : config_.class_weight)
      if (w == 0) w = 1;
    if (config_.foreground_boost == 0) config_.foreground_boost = 1;
    hardware_ = nullptr;
    caps_ = HardwareCaps{};
    if (hardware && config_.allow_hardware) {
      const HardwareCaps caps = hardware->caps();
      if (caps.max_queues >= 2 && caps.priority_levels >= 1 && caps.max_queue_depth >= 1) {
        hardware_ = hardware;
        caps_ = caps;
      }
    }
  }
  Mode mode() const { return hardware_ ? Mode::Hardware : Mode::Software; }
  const Config& config() const { return config_; }

  // --- Entities (queues of work: Direct3D contexts) ---------------------------------------------------------------------------------------------------------------

  // A new entity of `client`; 0 if there is no memory.
  [[nodiscard]] uint32_t add_entity(ClientId client, uint64_t now_ns) {
    const int64_t c = ensure_client(client, now_ns);
    if (c < 0) return 0;
    uint64_t slot = entities_.count();
    for (uint64_t i = 0; i < entities_.count(); ++i)
      if (!entities_[i].used) {
        slot = i;
        break;
      }
    if (slot == entities_.count() && (slot >= kMaxEntities || !entities_.push_back(Entity{}))) return 0;
    Entity& e = entities_[slot];
    e = Entity{};
    e.used = true;
    e.client = static_cast<uint32_t>(c);
    ++clients_[static_cast<uint64_t>(c)].entities;
    return static_cast<uint32_t>(slot + 1);
  }

  void remove_entity(uint32_t id, uint64_t now_ns) {
    Entity* e = entity(id);
    if (!e) return;
    set_entity_ready(id, false, now_ns);
    Client& c = clients_[e->client];
    --c.entities;
    e->used = false;
  }

  // The priority inside the client (clamped to kMinEntityPriority .. kMaxEntityPriority).
  void set_entity_priority(uint32_t id, int32_t priority) {
    if (Entity* e = entity(id)) e->priority = static_cast<int8_t>(priority < kMinEntityPriority ? kMinEntityPriority : priority > kMaxEntityPriority ? kMaxEntityPriority : priority);
  }
  int32_t entity_priority(uint32_t id) const {
    const Entity* e = entity(id);
    return e ? e->priority : 0;
  }
  // The weight priority (clamped likewise): what the entity's work counts for against other clients (kWeightPriorityCost).
  void set_entity_weight_priority(uint32_t id, int32_t priority) {
    if (Entity* e = entity(id)) e->weight_priority = static_cast<int8_t>(priority < kMinEntityPriority ? kMinEntityPriority : priority > kMaxEntityPriority ? kMaxEntityPriority : priority);
  }
  int32_t entity_weight_priority(uint32_t id) const {
    const Entity* e = entity(id);
    return e ? e->weight_priority : 0;
  }

  // A realtime entity's work goes before the work of every other client (as a Realtime client's does, and with the same bound on the others' waits), and
  // before its own client's other entities: Direct3D 12's GLOBAL_REALTIME queues. Whoever sets it decides who may.
  void set_entity_realtime(uint32_t id, bool realtime) {
    Entity* e = entity(id);
    if (!e || e->realtime == realtime) return;
    if (e->ready) clients_[e->client].ready_realtime += realtime ? 1 : -1;
    e->realtime = realtime;
  }
  bool entity_realtime(uint32_t id) const {
    const Entity* e = entity(id);
    return e && e->realtime;
  }

  // Whether the entity has work that can run now.
  void set_entity_ready(uint32_t id, bool ready, uint64_t now_ns) {
    Entity* e = entity(id);
    if (!e || e->ready == ready) return;
    e->ready = ready;
    if (e->realtime) clients_[e->client].ready_realtime += ready ? 1 : -1;
    count_ready(clients_[e->client], Domain::Queue, ready, now_ns);
  }

  // The entity whose work goes next; 0 if none can (nothing is ready, Idle work is waiting for the others to stay quiet or, in hardware mode, every ready
  // client's queue is full). The caller runs one piece of that entity's work and then says what it cost with charge(). `urgent`: somebody is waiting for the
  // work to be done - Idle work is not held back for its grace time.
  [[nodiscard]] uint32_t pick(uint64_t now_ns, bool urgent = false) {
    const int64_t c = pick_client(Domain::Queue, now_ns, urgent);
    if (c < 0) return 0;
    int64_t best = -1;
    for (uint64_t i = 0; i < entities_.count(); ++i) {
      const Entity& e = entities_[i];
      if (!e.used || !e.ready || e.client != static_cast<uint32_t>(c)) continue;
      if (best < 0) {
        best = static_cast<int64_t>(i);
        continue;
      }
      // (a realtime entity first, then the higher priority, then the one longest without a turn)
      const Entity& o = entities_[static_cast<uint64_t>(best)];
      if (e.realtime != o.realtime ? e.realtime : e.priority != o.priority ? e.priority > o.priority : e.last_turn < o.last_turn) best = static_cast<int64_t>(i);
    }
    if (best < 0) return 0;   // (cannot happen: the client's count of ready entities says there is one)
    entities_[static_cast<uint64_t>(best)].last_turn = turn_;
    ++picks_;
    return static_cast<uint32_t>(best + 1);
  }

  void charge(uint32_t id, uint64_t cost_ns, uint64_t now_ns) {
    Entity* e = entity(id);
    if (!e) return;
    // (a realtime entity's work is outside the shares: it is in the statistics, and does not put its client's other work behind)
    charge_client(clients_[e->client], cost_ns, now_ns, e->realtime ? 0 : kWeightPriorityCost[e->weight_priority - kMinEntityPriority]);
  }

  // --- Clients -----------------------------------------------------------------------------------------------------------------------------------------------------

  [[nodiscard]] bool set_client_class(ClientId client, PriorityClass priority_class, uint64_t now_ns) {
    if (static_cast<uint32_t>(priority_class) >= kPriorityClasses) return false;
    const int64_t i = ensure_client(client, now_ns);
    if (i < 0) return false;
    Client& c = clients_[static_cast<uint64_t>(i)];
    if (c.priority_class == priority_class) {
      c.class_set = true;
      return true;
    }
    const bool ready = c.ready[0] + c.ready[1] != 0;
    c.class_set = true;
    c.priority_class = priority_class;
    // (its virtual time is in another band's terms now: it starts level with the band, like any client that comes back)
    if (ready) c.vruntime = clock_[band(c)];
    apply_policy(c);
    return true;
  }
  PriorityClass client_class(ClientId client) const {
    const int64_t i = find_client(client);
    return i < 0 ? PriorityClass::Normal : clients_[static_cast<uint64_t>(i)].priority_class;
  }

  // The client the user is working with (0: none): its weight is multiplied by Config::foreground_boost (in hardware mode, its time slice).
  void set_foreground(ClientId client) {
    if (foreground_ == client) return;
    const ClientId before = foreground_;
    foreground_ = client;
    const int64_t was = find_client(before), is = find_client(client);
    if (was >= 0) apply_policy(clients_[static_cast<uint64_t>(was)]);
    if (is >= 0) apply_policy(clients_[static_cast<uint64_t>(is)]);
  }
  ClientId foreground() const { return foreground_; }

  // The client is gone (its process ended): its record and hardware queue go once it has no entities and no work.
  void forget_client(ClientId client) {
    const int64_t i = find_client(client);
    if (i < 0) return;
    clients_[static_cast<uint64_t>(i)].forgotten = true;
    reap();
  }

  // Hardware mode: the queue the client's work is handed to the GPU on (made on first use). 0: software mode, or the GPU has no queue for it and its work goes on
  // the device's default queue.
  [[nodiscard]] uint32_t hardware_queue(ClientId client, uint64_t now_ns) {
    if (!hardware_) return 0;
    const int64_t i = ensure_client(client, now_ns);
    return i < 0 ? 0 : ensure_queue(clients_[static_cast<uint64_t>(i)]);
  }

  // Hardware mode: the client's submissions the GPU has not finished (0 in software mode, where a piece of work is done when its runner returns). What must come
  // after the client's work - a fence signal, a present - waits for this to be 0.
  uint32_t hardware_pending(ClientId client) const {
    const int64_t i = find_client(client);
    if (!hardware_ || i < 0 || !clients_[static_cast<uint64_t>(i)].queue) return 0;
    return hardware_->pending(clients_[static_cast<uint64_t>(i)].queue);
  }

  // --- The gate (threads that call the device themselves) ------------------------------------------------------------------------------------------------------------

  // A thread of `client` went through the gate without waiting.
  void gate_pass(ClientId client, uint8_t class_hint, uint64_t now_ns) {
    const int64_t i = ensure_client(client, now_ns);
    if (i < 0) return;
    Client& c = clients_[static_cast<uint64_t>(i)];
    hint_class(c, class_hint);
    if (band(c) != 0 && now_ns > last_active_ns_) last_active_ns_ = now_ns;
    wake(c);
    serve(c, 0);
  }
  // A thread of `client` waits at the gate. False: no record could be made for the client (the caller lets the thread through in arrival order).
  [[nodiscard]] bool gate_wait(ClientId client, uint8_t class_hint, uint64_t now_ns) {
    const int64_t i = ensure_client(client, now_ns);
    if (i < 0) return false;
    Client& c = clients_[static_cast<uint64_t>(i)];
    hint_class(c, class_hint);
    count_ready(c, Domain::Gate, true, now_ns);
    return true;
  }
  // The client whose waiting thread goes through next (one of its waits is taken off); 0 if no thread waits.
  [[nodiscard]] ClientId gate_pick(uint64_t now_ns) {
    const int64_t i = pick_client(Domain::Gate, now_ns, true);
    if (i < 0) return 0;
    Client& c = clients_[static_cast<uint64_t>(i)];
    count_ready(c, Domain::Gate, false, now_ns);
    return c.id;
  }
  // A client with a realtime claim on the gate (it has realtime work elsewhere: a process with a realtime context, at the lock its calls go through) goes
  // through before the clients of every class; `delta` adds to or takes from the count of its claims.
  void adjust_gate_realtime(ClientId client, int32_t delta, uint64_t now_ns) {
    const int64_t i = ensure_client(client, now_ns);
    if (i < 0) return;
    Client& c = clients_[static_cast<uint64_t>(i)];
    c.gate_realtime = c.gate_realtime + delta > 0 ? c.gate_realtime + delta : 0;
  }
  // Would a client waiting at the gate be let through before `holder` if `holder`, which has been inside for `held_ns`, came out and asked again? (Whoever is
  // inside for long, in steps, lets go between two steps then - and not when it would only get the gate back.)
  bool gate_waiter_precedes(ClientId holder, uint64_t held_ns, uint64_t now_ns) const {
    const int64_t h = find_client(holder);
    const uint32_t d = static_cast<uint32_t>(Domain::Gate);
    uint32_t holder_band = 1;
    uint64_t holder_time = 0;
    if (h >= 0) {
      const Client& c = clients_[static_cast<uint64_t>(h)];
      holder_band = band_now(c, Domain::Gate);
      constexpr uint64_t kMaxCost = ~uint64_t{0} / (128 * 4096);
      const uint64_t step = (held_ns < kMaxCost ? held_ns : kMaxCost) * 100 / weight(c);
      holder_time = step > ~uint64_t{0} - c.vruntime ? ~uint64_t{0} : c.vruntime + step;
    }
    for (uint64_t i = 0; i < clients_.count(); ++i) {
      const Client& c = clients_[i];
      if (!c.used || !c.ready[d] || static_cast<int64_t>(i) == h) continue;
      if (h < 0) return true;
      const uint32_t b = band_now(c, Domain::Gate);
      if (b > holder_band || (b == holder_band && c.vruntime < holder_time)) return true;
      if (b < holder_band && now_ns > c.ready_since[d] && now_ns - c.ready_since[d] > config_.max_wait_ns[static_cast<uint32_t>(c.priority_class)]) return true;
    }
    return false;
  }
  // (also: time a device reports as `client`'s after the fact - IDeferredWork)
  void gate_charge(ClientId client, uint64_t cost_ns, uint64_t now_ns) {
    const int64_t i = find_client(client);
    if (i >= 0) charge_client(clients_[static_cast<uint64_t>(i)], cost_ns, now_ns);
  }

  // --- Numbers -----------------------------------------------------------------------------------------------------------------------------------------------------

  // Fills `out` with the clients (as many as fit); the count of clients there are.
  uint32_t statistics(ArrayView<ClientStatistics> out) const {
    uint32_t n = 0;
    for (uint64_t i = 0; i < clients_.count(); ++i) {
      const Client& c = clients_[i];
      if (!c.used) continue;
      if (n < out.size()) {
        ClientStatistics& s = out[n];
        s = ClientStatistics{};
        s.client = c.id;
        s.priority_class = c.priority_class;
        s.foreground = c.id == foreground_;
        s.entities = c.entities;
        s.hardware_queue = c.queue;
        // (charged time, plus - on a GPU that counts - what its own queues used: the one it has and those it gave back)
        s.gpu_time_ns = c.gpu_ns + c.retired_ns;
        if (counted(c)) s.gpu_time_ns += hardware_->runtime_ns(c.queue);
        s.runs = c.runs;
        s.max_wait_ns = c.max_wait_ns;
        s.waited_ns = c.waited_ns;
      }
      ++n;
    }
    return n;
  }
  SchedulerStatistics totals() const {
    SchedulerStatistics s;
    s.mode = mode();
    for (uint64_t i = 0; i < clients_.count(); ++i) {
      const Client& c = clients_[i];
      if (!c.used) continue;
      ++s.clients;
      s.entities += c.entities;
      if (c.queue && !c.shared) ++s.hardware_queues;
      if (c.shared) ++s.shared_queue_clients;
    }
    if (shared_queue_) ++s.hardware_queues;
    s.picks = picks_;
    s.starvation_picks = starvation_picks_;
    s.depth_holds = depth_holds_;
    s.idle_holds = idle_holds_;
    return s;
  }

 private:
  static constexpr uint64_t kMaxEntities = 1u << 16;
  static constexpr uint64_t kKeptClients = 64;   // past this many records, a thread client that has gone quiet gives its record to the next new client
  static constexpr uint64_t kMaxClients = 4096;

  struct Client {
    ClientId id = 0;
    uint64_t vruntime = 0;          // weighted nanoseconds
    uint64_t ready_since[2] = {0, 0};
    uint64_t last_turn = 0;
    uint64_t gpu_ns = 0, runs = 0, max_wait_ns = 0, waited_ns = 0, retired_ns = 0;
    uint32_t ready[2] = {0, 0};     // per Domain: entities with work, threads at the gate
    int32_t ready_realtime = 0;     // (of the entities with work: the realtime ones)
    int32_t gate_realtime = 0;      // (adjust_gate_realtime: its claims to go through the gate as realtime)
    uint32_t entities = 0;
    uint32_t queue = 0;             // hardware mode
    PriorityClass priority_class = PriorityClass::Normal;
    bool used = false;
    bool shared = false;            // `queue` is the shared one
    bool forgotten = false;
    bool class_set = false;         // somebody chose the class (set_client_class): hints do not change it
  };
  struct Entity {
    uint64_t last_turn = 0;
    uint32_t client = 0;
    int8_t priority = 0;
    int8_t weight_priority = 0;
    bool realtime = false;
    bool used = false;
    bool ready = false;
  };

  static uint32_t band(const Client& c) { return c.priority_class == PriorityClass::Realtime ? 2 : c.priority_class == PriorityClass::Idle ? 0 : 1; }
  // (the band its work of `domain` competes in now: queued work of a client that has a realtime entity ready is realtime work)
  static uint32_t band_now(const Client& c, Domain domain) {
    return (domain == Domain::Queue ? c.ready_realtime > 0 : c.gate_realtime > 0) ? 2 : band(c);
  }
  uint64_t weight(const Client& c) const {
    return uint64_t{config_.class_weight[static_cast<uint32_t>(c.priority_class)]} * (c.id == foreground_ ? config_.foreground_boost : 1);
  }
  Entity* entity(uint32_t id) { return id && id <= entities_.count() && entities_[id - 1].used ? &entities_[id - 1] : nullptr; }
  const Entity* entity(uint32_t id) const { return id && id <= entities_.count() && entities_[id - 1].used ? &entities_[id - 1] : nullptr; }

  int64_t find_client(ClientId id) const {
    if (!id) return -1;
    for (uint64_t i = 0; i < clients_.count(); ++i)
      if (clients_[i].used && clients_[i].id == id) return static_cast<int64_t>(i);
    return -1;
  }
  // The GPU itself counts this client's time (it has a queue of its own on a GPU with runtime accounting): what the runner charges is not added on top.
  bool counted(const Client& c) const { return hardware_ && caps_.runtime_accounting && c.queue && !c.shared; }
  static bool quiet(const Client& c) { return c.entities == 0 && c.ready[0] + c.ready[1] == 0 && c.gate_realtime == 0; }

  int64_t ensure_client(ClientId id, uint64_t now_ns) {
    (void)now_ns;
    if (!id) return -1;
    int64_t found = find_client(id);
    if (found >= 0) {
      clients_[static_cast<uint64_t>(found)].forgotten = false;
      return found;
    }
    int64_t slot = -1;
    for (uint64_t i = 0; i < clients_.count() && slot < 0; ++i)
      if (!clients_[i].used) slot = static_cast<int64_t>(i);
    if (slot < 0 && clients_.count() >= kKeptClients) {
      // (the thread client that has gone longest without a turn)
      for (uint64_t i = 0; i < clients_.count(); ++i) {
        Client& c = clients_[i];
        if (!(c.id & kThreadClient) || !quiet(c) || (c.queue && !c.shared && hardware_ && hardware_->pending(c.queue))) continue;
        if (slot < 0 || c.last_turn < clients_[static_cast<uint64_t>(slot)].last_turn) slot = static_cast<int64_t>(i);
      }
      if (slot >= 0) (void)drop_queue(clients_[static_cast<uint64_t>(slot)]);
    }
    if (slot < 0) {
      if (clients_.count() >= kMaxClients || !clients_.push_back(Client{})) [[unlikely]] return -1;
      slot = static_cast<int64_t>(clients_.count() - 1);
    }
    Client& c = clients_[static_cast<uint64_t>(slot)];
    c = Client{};
    c.used = true;
    c.id = id;
    c.vruntime = clock_[band(c)];
    return slot;
  }

  void hint_class(Client& c, uint8_t class_hint) {
    if (class_hint >= kPriorityClasses || c.class_set || c.priority_class == static_cast<PriorityClass>(class_hint)) return;
    c.priority_class = static_cast<PriorityClass>(class_hint);
    c.vruntime = clock_[band(c)];
    apply_policy(c);
  }

  // A client that had nothing to do has work again: it may be behind the client being served by the wake credit, no more.
  void wake(Client& c) {
    const uint64_t clock = clock_[band(c)];
    const uint64_t floor = clock > config_.wake_credit_ns ? clock - config_.wake_credit_ns : 0;
    if (c.vruntime < floor) c.vruntime = floor;
  }

  void count_ready(Client& c, Domain domain, bool ready, uint64_t now_ns) {
    const uint32_t d = static_cast<uint32_t>(domain);
    if (ready) {
      if (c.ready[0] + c.ready[1] == 0) {
        wake(c);
        if (c.shared) leave_shared(c);   // (a queue of its own may have come free since)
      }
      if (c.ready[d]++ == 0) c.ready_since[d] = now_ns;
    } else if (c.ready[d]) {
      --c.ready[d];
    }
  }

  // The client got a turn after waiting `waited_ns`. `in_order`: it was the band's least virtual time, which moves the band's clock on; a turn given out of
  // order (the wait bound) does not - that client may be far ahead in virtual time, and the clients that come back later are measured against the clock.
  void serve(Client& c, uint64_t waited_ns, bool in_order = true) {
    c.last_turn = ++turn_;
    if (waited_ns > c.max_wait_ns) c.max_wait_ns = waited_ns;
    c.waited_ns += waited_ns;
    uint64_t& clock = clock_[band(c)];
    if (in_order && c.vruntime > clock) clock = c.vruntime;
  }

  // `counts_1024`: what the work counts for in the client's virtual time, in 1024ths of its cost (kWeightPriorityCost); the statistics have the cost itself.
  void charge_client(Client& c, uint64_t cost_ns, uint64_t now_ns, uint32_t counts_1024 = 1024) {
    if (band(c) != 0 && now_ns > last_active_ns_) last_active_ns_ = now_ns;
    if (!counted(c)) c.gpu_ns += cost_ns;
    ++c.runs;
    // (a cost so large that the division's product would wrap is far past any real piece of work: it counts as that much)
    constexpr uint64_t kMaxCost = ~uint64_t{0} / (128 * 4096);
    const uint64_t cost = cost_ns < kMaxCost ? cost_ns : kMaxCost;
    const uint64_t step = cost * 100 / weight(c) * counts_1024 / 1024;
    c.vruntime = step > ~uint64_t{0} - c.vruntime ? ~uint64_t{0} : c.vruntime + step;
  }

  int64_t pick_client(Domain domain, uint64_t now_ns, bool urgent) {
    const uint32_t d = static_cast<uint32_t>(domain);
    const bool by_arrival = hardware_ != nullptr;   // (the GPU does the sharing: work is handed over as it comes)
    int64_t best = -1;
    int32_t best_band = -1;
    bool held = false;
    // In order: the highest band that has work, and in it the least virtual time.
    for (uint64_t i = 0; i < clients_.count(); ++i) {
      Client& c = clients_[i];
      if (!c.used || !c.ready[d]) continue;
      if (by_arrival && domain == Domain::Queue && queue_full(c)) {
        held = true;
        continue;
      }
      // (hardware mode: the higher class's work is handed over first - the handing over is this thread's time -, then by arrival)
      const int32_t b = by_arrival ? static_cast<int32_t>(c.priority_class) : static_cast<int32_t>(band_now(c, domain));
      bool better = best < 0 || b > best_band;
      if (!better && b == best_band) {
        const Client& o = clients_[static_cast<uint64_t>(best)];
        if (by_arrival) better = c.ready_since[d] < o.ready_since[d] || (c.ready_since[d] == o.ready_since[d] && c.last_turn < o.last_turn);
        else better = c.vruntime < o.vruntime || (c.vruntime == o.vruntime && c.last_turn < o.last_turn);
      }
      if (better) best = static_cast<int64_t>(i), best_band = b;
    }
    if (best < 0) {
      if (held) ++depth_holds_;
      return -1;
    }
    // Idle work waits until the other clients have been quiet for a while (Config::idle_grace_ns) - unless it has waited its own bound out, or somebody waits
    // for it. (Queued work only: a thread at the gate has nothing to come back and look again. And not without a clock.)
    if (!urgent && !by_arrival && domain == Domain::Queue && best_band == 0 && now_ns != 0 && now_ns >= last_active_ns_ && now_ns - last_active_ns_ < config_.idle_grace_ns) {
      const Client& idle = clients_[static_cast<uint64_t>(best)];
      if (now_ns < idle.ready_since[d] || now_ns - idle.ready_since[d] <= config_.max_wait_ns[static_cast<uint32_t>(idle.priority_class)]) {
        ++idle_holds_;
        return -1;
      }
    }
    // Out of order: a client of a lower band that has waited longer than its class allows goes instead; of several, the one whose time ran out first. (Inside
    // a band nobody needs this: the shares themselves give every client its turns.)
    bool in_order = true;
    if (!by_arrival) {
      int64_t starved = -1;
      uint64_t starved_deadline = 0;
      for (uint64_t i = 0; i < clients_.count(); ++i) {
        const Client& c = clients_[i];
        if (!c.used || !c.ready[d] || static_cast<int32_t>(band_now(c, domain)) >= best_band) continue;
        const uint64_t limit = config_.max_wait_ns[static_cast<uint32_t>(c.priority_class)];
        if (now_ns < c.ready_since[d] || now_ns - c.ready_since[d] <= limit) continue;
        const uint64_t deadline = c.ready_since[d] + limit;
        if (starved < 0 || deadline < starved_deadline) starved = static_cast<int64_t>(i), starved_deadline = deadline;
      }
      if (starved >= 0) {
        best = starved;
        in_order = false;
        ++starvation_picks_;
      }
    }
    Client& c = clients_[static_cast<uint64_t>(best)];
    if (band_now(c, domain) != 0) last_active_ns_ = now_ns;
    // (a client served as realtime only for an entity of its, not for its class, leaves its own band's clock alone)
    serve(c, now_ns > c.ready_since[d] ? now_ns - c.ready_since[d] : 0, in_order && band_now(c, domain) == band(c));
    c.ready_since[d] = now_ns;   // (what it still has waits from now)
    return best;
  }

  // --- Hardware queues ----------------------------------------------------------------------------------------------------------------------------------------------

  uint32_t depth() const { return config_.hardware_queue_depth < caps_.max_queue_depth ? (config_.hardware_queue_depth ? config_.hardware_queue_depth : 1) : caps_.max_queue_depth; }
  bool queue_full(Client& c) {
    const uint32_t q = ensure_queue(c);
    return q != 0 && hardware_->pending(q) >= depth();
  }

  HardwareQueuePolicy policy(const Client& c) const {
    HardwareQueuePolicy p;
    const uint32_t levels = caps_.priority_levels;
    const uint32_t cls = static_cast<uint32_t>(c.priority_class);
    if (levels >= 3) {
      // Idle at the bottom, Realtime at the top, the four weighted classes spread over the levels between.
      if (c.priority_class == PriorityClass::Idle) p.level = 0;
      else if (c.priority_class == PriorityClass::Realtime) p.level = levels - 1;
      else p.level = 1 + (cls - 1) * (levels - 3) / 3;
    } else if (levels == 2) {
      p.level = c.priority_class == PriorityClass::Realtime ? 1 : 0;
    }
    uint64_t slice = uint64_t{config_.class_timeslice_us[cls]} * (c.id == foreground_ ? config_.foreground_boost : 1);
    if (caps_.max_timeslice_us && slice > caps_.max_timeslice_us) slice = caps_.max_timeslice_us;
    if (slice < caps_.min_timeslice_us) slice = caps_.min_timeslice_us;
    p.timeslice_us = static_cast<uint32_t>(slice);
    p.preempts_lower = caps_.preemption && c.priority_class >= PriorityClass::High;
    return p;
  }

  void apply_policy(Client& c) {
    if (!hardware_ || !c.queue) return;
    if (c.shared) {
      leave_shared(c);   // (the shared queue has the Normal class's policy: try for a queue of its own)
      return;
    }
    (void)hardware_->set_policy(c.queue, policy(c));
  }

  // Gives the client's own queue back to the GPU. False while the queue still has work on it.
  bool drop_queue(Client& c) {
    if (!c.queue || c.shared) {
      c.queue = 0;
      c.shared = false;
      return true;
    }
    if (hardware_->pending(c.queue)) return false;
    if (caps_.runtime_accounting) c.retired_ns += hardware_->runtime_ns(c.queue);
    hardware_->destroy_queue(c.queue);
    c.queue = 0;
    return true;
  }

  // A queue for the client alone: a new one or, when the GPU has none left, the queue of a client that has nothing to do (the one longest without a turn).
  // One of the GPU's queues is always kept back for the clients that get none to share. 0: none to be had.
  uint32_t own_queue(Client& c) {
    uint32_t own = 0;
    for (uint64_t i = 0; i < clients_.count(); ++i)
      if (clients_[i].used && clients_[i].queue && !clients_[i].shared) ++own;
    if (own + 1 < caps_.max_queues) {
      const uint32_t q = hardware_->create_queue(policy(c));
      if (q) return q;
    }
    Client* victim = nullptr;
    for (uint64_t i = 0; i < clients_.count(); ++i) {
      Client& o = clients_[i];
      if (!o.used || &o == &c || !o.queue || o.shared || o.ready[0] + o.ready[1] != 0 || hardware_->pending(o.queue)) continue;
      if (!victim || o.last_turn < victim->last_turn) victim = &o;
    }
    return victim && drop_queue(*victim) ? hardware_->create_queue(policy(c)) : 0;
  }

  // A client on the shared queue moves to a queue of its own if one can be had - but not while work is on the shared queue: its work must stay in order.
  void leave_shared(Client& c) {
    if (!c.shared || hardware_->pending(c.queue)) return;
    const uint32_t q = own_queue(c);
    if (!q) return;
    c.queue = q;
    c.shared = false;
  }

  uint32_t ensure_queue(Client& c) {
    if (!hardware_ || c.queue) return c.queue;
    if (const uint32_t q = own_queue(c)) {
      c.queue = q;
      c.shared = false;
      return q;
    }
    // None: the clients that could not get one share a queue of the Normal class's policy.
    if (!shared_queue_) {
      Client normal;
      shared_queue_ = hardware_->create_queue(policy(normal));
    }
    c.queue = shared_queue_;
    c.shared = shared_queue_ != 0;
    return c.queue;
  }

  void reap() {
    for (uint64_t i = 0; i < clients_.count(); ++i) {
      Client& c = clients_[i];
      if (!c.used || !c.forgotten || !quiet(c)) continue;
      if (hardware_ && !drop_queue(c)) continue;   // (its last work is still on the GPU: next time)
      if (foreground_ == c.id) foreground_ = 0;
      c = Client{};
    }
  }

  void release_hardware() {
    if (!hardware_) return;
    for (uint64_t i = 0; i < clients_.count(); ++i) {
      Client& c = clients_[i];
      if (c.used && c.queue && !c.shared) hardware_->destroy_queue(c.queue);
      c.queue = 0;
      c.shared = false;
    }
    if (shared_queue_) hardware_->destroy_queue(shared_queue_);
    shared_queue_ = 0;
    hardware_ = nullptr;
  }

  Config config_;
  IHardwareQueues* hardware_ = nullptr;
  HardwareCaps caps_;
  List<Client> clients_;
  List<Entity> entities_;
  ClientId foreground_ = 0;
  uint64_t clock_[3] = {0, 0, 0};   // per band: the virtual time of the client served last (the band's virtual clock)
  uint64_t turn_ = 0;
  uint64_t picks_ = 0, starvation_picks_ = 0, depth_holds_ = 0, idle_holds_ = 0;
  uint64_t last_active_ns_ = 0;     // when a client that is not Idle last started or finished a piece of work
  uint32_t shared_queue_ = 0;
};

}  // namespace gpusched
