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

// The GPU scheduler (src/GpuScheduler): the fair queue on simulated time - shares by measured cost, classes, the foreground boost, the starvation bound, a program
// that draws a little next to one that never stops, priorities inside a process, records reused - a random model check, the gate with threads of several clients
// calling a simulated device at once (never two inside, shares honoured), and hardware mode against a simulated GPU that has queues, levels, time slices and
// preemption of its own (built with the address and undefined-behaviour sanitizers and, separately, ThreadSanitizer).
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <random>
#include <thread>
#include <vector>
#include "GpuScheduler/GpuScheduler.hpp"

using namespace gpusched;

void bounds_violation(const char* what, uint64_t index, uint64_t size) {
  fprintf(stderr, "BOUNDS VIOLATION: %s (index %llu, size %llu)\n", what, (unsigned long long)index, (unsigned long long)size);
  abort();
}

static std::atomic<int> g_failed{0};
static std::atomic<int> g_checks{0};
#define CHECK(...) do { ++g_checks; if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int64_t> live{0};
  void* allocate(uint64_t size) override {
    if (size == 0) return nullptr;
    ++live;
    return aligned_alloc(64, (size + 63) / 64 * 64);
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override {
    if (p) {
      --live;
      free(p);
    }
  }
};

constexpr uint64_t kMs = 1'000'000;

uint64_t time_of(const FairQueue& q, ClientId client) {
  ClientStatistics s[64];
  const uint32_t n = q.statistics(ArrayView<ClientStatistics>(s, 64));
  for (uint32_t i = 0; i < n && i < 64; ++i)
    if (s[i].client == client) return s[i].gpu_time_ns;
  return 0;
}
ClientStatistics stats_of(const FairQueue& q, ClientId client) {
  ClientStatistics s[64];
  const uint32_t n = q.statistics(ArrayView<ClientStatistics>(s, 64));
  for (uint32_t i = 0; i < n && i < 64; ++i)
    if (s[i].client == client) return s[i];
  return ClientStatistics{};
}

// A saturating load: every entity of `entities` always has work, and a piece of entity i costs cost[i]. Runs until `until`.
struct Load {
  FairQueue& q;
  uint64_t now = 0;
  std::vector<uint32_t> entities;
  std::vector<uint64_t> cost;
  std::vector<uint64_t> pieces;
  std::vector<uint32_t> order;   // the entities in the order they ran
  explicit Load(FairQueue& queue) : q(queue) {}
  uint32_t add(ClientId client, uint64_t piece_cost) {
    const uint32_t e = q.add_entity(client, now);
    CHECK(e != 0);
    entities.push_back(e);
    cost.push_back(piece_cost);
    pieces.push_back(0);
    q.set_entity_ready(e, true, now);
    return e;
  }
  bool step() {
    const uint32_t e = q.pick(now);
    if (!e) return false;
    for (size_t i = 0; i < entities.size(); ++i)
      if (entities[i] == e) {
        now += cost[i];
        ++pieces[i];
        order.push_back(e);
        q.charge(e, cost[i], now);
        return true;
      }
    CHECK(!"picked an entity nobody added");
    return false;
  }
  // (a pick that gives nothing - Idle work held back for its grace time - lets `idle_step` pass and looks again)
  uint64_t idle_step = 0;
  void run(uint64_t until) {
    while (now < until) {
      if (step()) continue;
      if (!idle_step) break;
      now += idle_step;
    }
  }
};

double ratio(uint64_t a, uint64_t b) { return b ? double(a) / double(b) : 1e30; }
bool near(double value, double want, double tolerance) { return value > want * (1 - tolerance) && value < want * (1 + tolerance); }

// Two programs of the same class, one with pieces ten times the size of the other's: the GPU's time is split evenly, not the number of pieces.
void test_shares_by_cost() {
  TestAllocator a;
  {
    FairQueue q(a);
    q.configure(Config{}, nullptr);
    CHECK(q.mode() == Mode::Software);
    Load load(q);
    load.add(1, 1 * kMs);
    load.add(2, 10 * kMs);
    load.run(4000 * kMs);
    CHECK(near(ratio(time_of(q, 1), time_of(q, 2)), 1.0, 0.02));
    CHECK(near(ratio(load.pieces[0], load.pieces[1]), 10.0, 0.05));
    // A process does not get more by having more contexts: eight entities of one client against one of another.
    FairQueue q2(a);
    q2.configure(Config{}, nullptr);
    Load many(q2);
    for (int i = 0; i < 8; ++i) many.add(7, 2 * kMs);
    many.add(8, 2 * kMs);
    many.run(4000 * kMs);
    CHECK(near(ratio(time_of(q2, 7), time_of(q2, 8)), 1.0, 0.02));
    // ... and its own entities take turns.
    for (int i = 1; i < 8; ++i) CHECK(many.pieces[i] + 1 >= many.pieces[0] && many.pieces[i] <= many.pieces[0] + 1);
  }
  CHECK(a.live == 0);
}

void test_classes_and_foreground() {
  TestAllocator a;
  FairQueue q(a);
  Config config;
  q.configure(config, nullptr);
  Load load(q);
  load.add(1, 2 * kMs);
  load.add(2, 2 * kMs);
  load.add(3, 2 * kMs);
  load.add(4, 2 * kMs);
  CHECK(q.set_client_class(1, PriorityClass::BelowNormal, 0) && q.set_client_class(3, PriorityClass::AboveNormal, 0) && q.set_client_class(4, PriorityClass::High, 0));
  CHECK(!q.set_client_class(1, static_cast<PriorityClass>(6), 0));
  CHECK(q.client_class(1) == PriorityClass::BelowNormal && q.client_class(2) == PriorityClass::Normal && q.client_class(99) == PriorityClass::Normal);
  load.run(8000 * kMs);
  // 50 : 100 : 200 : 400
  CHECK(near(ratio(time_of(q, 2), time_of(q, 1)), 2.0, 0.05));
  CHECK(near(ratio(time_of(q, 3), time_of(q, 2)), 2.0, 0.05));
  CHECK(near(ratio(time_of(q, 4), time_of(q, 3)), 2.0, 0.05));

  // The foreground program: three times its weight.
  FairQueue f(a);
  f.configure(config, nullptr);
  Load fg(f);
  fg.add(1, 3 * kMs);
  fg.add(2, 3 * kMs);
  f.set_foreground(2);
  CHECK(f.foreground() == 2);
  fg.run(4000 * kMs);
  CHECK(near(ratio(time_of(f, 2), time_of(f, 1)), 3.0, 0.05));
  CHECK(stats_of(f, 2).foreground && !stats_of(f, 1).foreground);
  // ... and it moves with the user.
  const uint64_t one = time_of(f, 1), two = time_of(f, 2);
  f.set_foreground(1);
  fg.run(8000 * kMs);
  CHECK(near(ratio(time_of(f, 1) - one, time_of(f, 2) - two), 3.0, 0.05));
}

// Realtime goes before the weighted classes and Idle after them, and neither rule lets anybody wait for ever.
void test_bands_and_starvation() {
  TestAllocator a;
  FairQueue q(a);
  Config config;
  q.configure(config, nullptr);
  Load load(q);
  const uint32_t rt = load.add(1, 2 * kMs);
  const uint32_t normal = load.add(2, 2 * kMs);
  const uint32_t idle = load.add(3, 2 * kMs);
  CHECK(q.set_client_class(1, PriorityClass::Realtime, 0) && q.set_client_class(3, PriorityClass::Idle, 0));
  load.run(10'000 * kMs);
  // The realtime client had nearly all of it; the normal one a turn every 200 ms, the idle one every 2 s.
  CHECK(load.pieces[0] > 4800);
  CHECK(load.pieces[1] >= 45 && load.pieces[1] <= 55);
  CHECK(load.pieces[2] >= 4 && load.pieces[2] <= 6);
  CHECK(stats_of(q, 2).max_wait_ns <= config.max_wait_ns[2] + 4 * kMs && stats_of(q, 3).max_wait_ns <= config.max_wait_ns[0] + 4 * kMs);
  CHECK(q.totals().starvation_picks >= 50);
  // Without the realtime client the normal one has the GPU and the idle one still gets its turn; alone, the idle one runs freely.
  q.set_entity_ready(rt, false, load.now);
  const uint64_t normal_before = load.pieces[1], idle_before = load.pieces[2];
  load.run(20'000 * kMs);
  CHECK(load.pieces[1] - normal_before > 4900 && load.pieces[2] - idle_before >= 4 && load.pieces[2] - idle_before <= 6);
  // (alone it waits out the grace time once - nobody else has been quiet for 5 ms yet - and then runs piece after piece)
  q.set_entity_ready(normal, false, load.now);
  const uint64_t idle_alone = load.pieces[2];
  load.idle_step = kMs / 2;
  load.run(21'000 * kMs);
  CHECK(load.pieces[2] - idle_alone >= 495 && q.totals().idle_holds >= 9 && q.totals().idle_holds <= 11);
  (void)idle;
}

// A program that draws piece after piece with a short gap in between (its own thread's time), next to an Idle one that always has work: the Idle one's pieces
// do not slip into the gaps - it gets its turn by the bound every 2 s, and the GPU when the other stops.
void test_idle_grace() {
  TestAllocator a;
  FairQueue q(a);
  Config config;
  q.configure(config, nullptr);
  uint64_t now = 0;
  const uint32_t busy = q.add_entity(1, now), idle = q.add_entity(2, now);
  CHECK(q.set_client_class(2, PriorityClass::Idle, now));
  q.set_entity_ready(idle, true, now);
  uint64_t busy_pieces = 0, idle_pieces = 0, busy_ready_at = 0;
  bool busy_ready = false;
  while (now < 10'000 * kMs) {
    if (!busy_ready && now >= busy_ready_at) {
      busy_ready = true;
      q.set_entity_ready(busy, true, now);
    }
    const uint32_t e = q.pick(now);
    if (e == busy) {
      now += 3 * kMs;
      q.charge(busy, 3 * kMs, now);
      q.set_entity_ready(busy, false, now);
      busy_ready = false;
      busy_ready_at = now + 1 * kMs;   // (the gap)
      ++busy_pieces;
    } else if (e == idle) {
      now += 3 * kMs;
      q.charge(idle, 3 * kMs, now);
      ++idle_pieces;
    } else {
      now += kMs / 4;
    }
  }
  // 2500 pieces if nothing were in its way; with an Idle piece in every gap it would be 1430.
  CHECK(busy_pieces >= 2480 && idle_pieces >= 4 && idle_pieces <= 6);
  // The other stops: 5 ms later the Idle one has the GPU.
  q.set_entity_ready(busy, false, now);
  const uint64_t stopped = now;
  uint64_t first = 0;
  while (now < stopped + 100 * kMs) {
    if (q.pick(now) == idle) {
      if (!first) first = now;
      now += 3 * kMs;
      q.charge(idle, 3 * kMs, now);
    } else {
      now += kMs / 4;
    }
  }
  CHECK(first >= stopped + 4 * kMs && first <= stopped + 6 * kMs);
  // Somebody waits for the Idle one's work: it is not held back.
  q.set_entity_ready(busy, true, now);
  CHECK(q.pick(now) == busy);
  now += 3 * kMs;
  q.charge(busy, 3 * kMs, now);
  q.set_entity_ready(busy, false, now);
  const uint64_t holds = q.totals().idle_holds;
  CHECK(q.pick(now) == 0 && q.totals().idle_holds == holds + 1);
  CHECK(q.pick(now, true) == idle);
  // Without a clock there is no grace time to wait out.
  FairQueue z(a);
  z.configure(config, nullptr);
  const uint32_t only = z.add_entity(5, 0);
  CHECK(z.set_client_class(5, PriorityClass::Idle, 0));
  z.set_entity_ready(only, true, 0);
  CHECK(z.pick(0) == only);
}

// A program that draws a little each frame next to one that never stops: the light one goes as soon as the piece in progress ends, every time, and a program that
// slept cannot then take the GPU for longer than the wake credit.
void test_interactive() {
  TestAllocator a;
  FairQueue q(a);
  Config config;
  q.configure(config, nullptr);
  uint64_t now = 0;
  const uint32_t hog = q.add_entity(1, now), light = q.add_entity(2, now);
  CHECK(hog && light);
  q.set_entity_ready(hog, true, now);
  uint64_t next_frame = 16 * kMs, worst = 0, frames = 0;
  bool light_ready = false;
  uint64_t light_since = 0;
  while (now < 5000 * kMs) {
    if (!light_ready && now >= next_frame) {
      light_ready = true;
      light_since = now;
      q.set_entity_ready(light, true, now);
    }
    const uint32_t e = q.pick(now);
    CHECK(e == hog || e == light);
    if (e == light) {
      if (now - light_since > worst) worst = now - light_since;
      now += 1 * kMs;
      q.charge(light, 1 * kMs, now);
      q.set_entity_ready(light, false, now);
      light_ready = false;
      ++frames;
      next_frame += 16 * kMs;
    } else {
      now += 5 * kMs;
      q.charge(hog, 5 * kMs, now);
    }
  }
  CHECK(frames >= 300);
  CHECK(worst < 5 * kMs);   // (never behind more than the hog's piece in progress)
  CHECK(stats_of(q, 2).max_wait_ns < 5 * kMs);

  // Wake credit: a client that did nothing for ten seconds and then never stops gets at most the credit ahead, then shares evenly.
  FairQueue w(a);
  w.configure(config, nullptr);
  Load load(w);
  load.add(1, 1 * kMs);
  const uint32_t sleeper = load.add(2, 1 * kMs);
  load.run(10 * kMs);
  w.set_entity_ready(sleeper, false, load.now);
  load.run(10'000 * kMs);
  w.set_entity_ready(sleeper, true, load.now);
  const size_t from = load.order.size();
  load.run(10'100 * kMs);
  uint32_t run = 0, longest = 0;
  for (size_t i = from; i < load.order.size(); ++i) {
    run = load.order[i] == load.entities[1] ? run + 1 : 0;
    if (run > longest) longest = run;
  }
  CHECK(longest >= 2 && longest <= config.wake_credit_ns / kMs + 2);
  const uint64_t t1 = time_of(w, 1), t2 = time_of(w, 2);
  load.run(12'000 * kMs);
  CHECK(near(ratio(time_of(w, 1) - t1, time_of(w, 2) - t2), 1.0, 0.02));
}

// The wait bound is for clients of a lower band only: ten programs that never stop wait 270 ms for each other, longer than Normal's bound, and still a program
// that wakes up now and then goes right after the piece in progress - while the Idle one among them gets its turns from the bound.
void test_bound_and_wakers() {
  TestAllocator a;
  FairQueue q(a);
  q.configure(Config{}, nullptr);
  uint64_t now = 0;
  std::vector<uint32_t> hogs;
  for (ClientId c = 1; c <= 10; ++c) {
    hogs.push_back(q.add_entity(c, now));
    q.set_entity_ready(hogs.back(), true, now);
  }
  CHECK(q.set_client_class(10, PriorityClass::Idle, now));
  const uint32_t light = q.add_entity(50, now);
  uint64_t next = 100 * kMs, since = 0, worst = 0, frames = 0;
  bool ready = false;
  while (now < 20'000 * kMs) {
    if (!ready && now >= next) {
      ready = true;
      since = now;
      q.set_entity_ready(light, true, now);
    }
    const uint32_t e = q.pick(now);
    if (e == light) {
      // (not in the first second: until every program has had a first turn they are all level, and the ones that have waited longer go first)
      if (now > 1000 * kMs && now - since > worst) worst = now - since;
      now += 1 * kMs;
      q.charge(light, 1 * kMs, now);
      q.set_entity_ready(light, false, now);
      ready = false;
      ++frames;
      next = now + 100 * kMs;
    } else {
      now += 30 * kMs;
      q.charge(e, 30 * kMs, now);
    }
  }
  CHECK(q.totals().starvation_picks >= 8 && q.totals().starvation_picks <= 10);   // (the Idle one: every 2 s)
  CHECK(frames >= 150 && worst <= 30 * kMs);   // (one piece at most: when the Idle program's turn by the bound comes just then)
}

// The weight priority of an entity counts against other clients: at 4 its work is charged as 1024/2261 of what it took (2.2 times the share), at 7 a quarter,
// at -7 four times - while the statistics keep the real time. Inside the client it orders nothing.
void test_weight_priorities() {
  TestAllocator a;
  const int32_t priorities[3] = {4, 7, -7};
  const double shares[3] = {2261.0 / 1024, 4.0, 0.25};
  for (int i = 0; i < 3; ++i) {
    FairQueue q(a);
    q.configure(Config{}, nullptr);
    Load load(q);
    const uint32_t plain = load.add(1, 2 * kMs), weighted = load.add(2, 2 * kMs);
    q.set_entity_weight_priority(weighted, priorities[i]);
    CHECK(q.entity_weight_priority(weighted) == priorities[i] && q.entity_weight_priority(plain) == 0 && q.entity_priority(weighted) == 0);
    load.run(8000 * kMs);
    CHECK(near(ratio(time_of(q, 2), time_of(q, 1)), shares[i], 0.03));
    CHECK(time_of(q, 1) + time_of(q, 2) == 8000 * kMs);
  }
  FairQueue q(a);
  q.configure(Config{}, nullptr);
  const uint32_t one = q.add_entity(1, 0), two = q.add_entity(1, 0);
  q.set_entity_weight_priority(one, 100);
  q.set_entity_weight_priority(two, -100);
  CHECK(q.entity_weight_priority(one) == kMaxEntityPriority && q.entity_weight_priority(two) == kMinEntityPriority && q.entity_weight_priority(77) == 0);
  // (the two take turns: the weight is not an order)
  q.set_entity_ready(one, true, 0);
  q.set_entity_ready(two, true, 0);
  const uint32_t first = q.pick(0), second = q.pick(0);
  CHECK(first != second && first && second);
  // A client's two entities of different weights: each piece is charged by its own.
  FairQueue m(a);
  m.configure(Config{}, nullptr);
  Load mixed(m);
  mixed.add(1, 2 * kMs);
  const uint32_t light = mixed.add(2, 2 * kMs), heavy = mixed.add(2, 2 * kMs);
  m.set_entity_weight_priority(light, 7);
  m.set_entity_weight_priority(heavy, -7);
  mixed.run(8000 * kMs);
  // (client 2's pieces alternate: on average one costs (0.25 + 4) / 2 of its time, so its share is 1 / 2.125 of client 1's)
  CHECK(near(ratio(time_of(m, 1), time_of(m, 2)), 2.125, 0.03));
}

// A realtime entity: its work goes before every other client's and before its own client's other work, the others still get their turns by the wait bound,
// and without it the client is what its class says.
void test_realtime_entities() {
  TestAllocator a;
  FairQueue q(a);
  Config config;
  q.configure(config, nullptr);
  Load load(q);
  const uint32_t plain = load.add(1, 2 * kMs), realtime = load.add(2, 2 * kMs), sibling = load.add(2, 2 * kMs), high = load.add(3, 2 * kMs);
  CHECK(q.set_client_class(3, PriorityClass::High, 0));
  q.set_entity_priority(sibling, 7);   // (the realtime one goes first all the same)
  q.set_entity_realtime(realtime, true);
  q.set_entity_realtime(realtime, true);
  CHECK(q.entity_realtime(realtime) && !q.entity_realtime(sibling) && !q.entity_realtime(999));
  load.run(10'000 * kMs);
  // (the realtime entity nearly all of it; clients 1 and 3 by their bounds, every 200 and 50 ms; the sibling never: its client is served for the realtime one)
  CHECK(load.pieces[1] > 4600 && load.pieces[2] == 0);
  CHECK(load.pieces[0] >= 45 && load.pieces[0] <= 55 && load.pieces[3] >= 180 && load.pieces[3] <= 210);
  // The realtime entity has nothing to do: its client is a Normal one again, and shares by weight (1 : 1 with client 1, 1 : 4 with the High one).
  q.set_entity_ready(realtime, false, load.now);
  const uint64_t p0 = load.pieces[0], p2 = load.pieces[2], p3 = load.pieces[3];
  load.run(22'000 * kMs);
  CHECK(near(ratio(load.pieces[2] - p2, load.pieces[0] - p0), 1.0, 0.05) && near(ratio(load.pieces[3] - p3, load.pieces[0] - p0), 4.0, 0.05));
  // Back, then no longer realtime while it has work: an ordinary entity of its client.
  q.set_entity_ready(realtime, true, load.now);
  const uint64_t p1 = load.pieces[1];
  load.run(22'100 * kMs);
  CHECK(load.pieces[1] - p1 >= 45);
  q.set_entity_realtime(realtime, false);
  const uint64_t q0 = load.pieces[0], q1 = load.pieces[1], q2 = load.pieces[2];
  load.run(34'000 * kMs);
  // (the sibling's priority 7 puts it before the other in their client)
  CHECK(load.pieces[1] == q1 && near(ratio(load.pieces[2] - q2, load.pieces[0] - q0), 1.0, 0.05));
  // Removed while realtime and ready: the client's count goes with it.
  q.set_entity_realtime(realtime, true);
  q.remove_entity(realtime, load.now);
  q.set_entity_ready(sibling, false, load.now);
  const uint64_t r0 = load.pieces[0], r3 = load.pieces[3];
  load.run(36'000 * kMs);
  CHECK(near(ratio(load.pieces[3] - r3, load.pieces[0] - r0), 4.0, 0.05));
  (void)plain, (void)high;
}

void test_entity_priorities() {
  TestAllocator a;
  FairQueue q(a);
  q.configure(Config{}, nullptr);
  uint64_t now = 0;
  const uint32_t low = q.add_entity(1, now), high = q.add_entity(1, now), mid_a = q.add_entity(1, now), mid_b = q.add_entity(1, now);
  q.set_entity_priority(low, -4);
  q.set_entity_priority(high, 100);   // (clamped)
  CHECK(q.entity_priority(high) == kMaxEntityPriority && q.entity_priority(low) == -4 && q.entity_priority(mid_a) == 0 && q.entity_priority(999) == 0);
  q.set_entity_priority(low, -100);
  CHECK(q.entity_priority(low) == kMinEntityPriority);
  for (uint32_t e : {low, high, mid_a, mid_b}) q.set_entity_ready(e, true, now);
  CHECK(q.pick(now) == high);
  q.set_entity_ready(high, false, now);
  // The two of the same priority take turns; the low one waits until they are done.
  const uint32_t first = q.pick(now), second = q.pick(now), third = q.pick(now);
  CHECK((first == mid_a && second == mid_b) || (first == mid_b && second == mid_a));
  CHECK(third == first);
  q.set_entity_ready(mid_a, false, now);
  q.set_entity_ready(mid_b, false, now);
  CHECK(q.pick(now) == low);
  q.set_entity_ready(low, false, now);
  CHECK(q.pick(now) == 0);
  // With no clock at all (every piece costs nothing) clients still take turns.
  const uint32_t other = q.add_entity(2, now);
  q.set_entity_ready(other, true, now);
  q.set_entity_ready(low, true, now);
  int seen[2] = {0, 0};
  for (int i = 0; i < 10; ++i) {
    const uint32_t e = q.pick(0);
    ++seen[e == other];
    q.charge(e, 0, 0);
  }
  CHECK(seen[0] == 5 && seen[1] == 5);
  // Removed entities are gone, and their slots are used again.
  q.remove_entity(high, now);
  q.remove_entity(high, now);
  CHECK(q.entity_priority(high) == 0);
  const uint32_t again = q.add_entity(3, now);
  CHECK(again == high);
  CHECK(q.totals().entities == 5 && q.totals().clients == 3);
}

void test_records() {
  TestAllocator a;
  {
    FairQueue q(a);
    q.configure(Config{}, nullptr);
    // Thread clients that went quiet give their records to new ones: two thousand of them do not grow the table.
    for (uint64_t i = 1; i <= 2000; ++i) {
      q.gate_pass(kThreadClient | i, kClassUnset, i);
      q.gate_charge(kThreadClient | i, 1000, i);
    }
    CHECK(q.totals().clients == 64);
    // Process clients stay until they are forgotten - with their class.
    CHECK(q.set_client_class(500, PriorityClass::High, 0));
    for (uint64_t i = 1; i <= 200; ++i) q.gate_pass(kThreadClient | (5000 + i), kClassUnset, 0);
    CHECK(q.client_class(500) == PriorityClass::High);
    const uint32_t e = q.add_entity(500, 0);
    q.forget_client(500);                       // (it still has an entity: not yet)
    CHECK(q.client_class(500) == PriorityClass::High);
    q.remove_entity(e, 0);
    q.forget_client(500);
    CHECK(q.client_class(500) == PriorityClass::Normal);
    q.forget_client(500);
    q.forget_client(0);
    // A class hint sets the class of a client nobody chose one for, and does not override a choice.
    q.gate_pass(kThreadClient | 9001, static_cast<uint8_t>(PriorityClass::High), 0);
    CHECK(q.client_class(kThreadClient | 9001) == PriorityClass::High);
    CHECK(q.set_client_class(kThreadClient | 9001, PriorityClass::Idle, 0));
    q.gate_pass(kThreadClient | 9001, static_cast<uint8_t>(PriorityClass::High), 0);
    CHECK(q.client_class(kThreadClient | 9001) == PriorityClass::Idle);
    CHECK(q.add_entity(0, 0) == 0);
    // A cost past anything real does not wrap the virtual time.
    const uint32_t big = q.add_entity(77, 0), small = q.add_entity(78, 0);
    q.set_entity_ready(big, true, 0);
    q.set_entity_ready(small, true, 0);
    q.charge(big, ~uint64_t{0}, 0);
    q.charge(big, ~uint64_t{0}, 0);
    CHECK(q.pick(0) == small);
  }
  CHECK(a.live == 0);
}

// Random clients, classes, priorities and costs against the rules: only ready entities are picked, a pick is made whenever one is ready, the highest priority of
// the picked client's ready entities is the one picked, and nobody waits past its class's bound by more than the longest piece.
void test_model() {
  TestAllocator a;
  std::mt19937_64 rng(20261128);
  for (int round = 0; round < 20; ++round) {
    FairQueue q(a);
    Config config;
    config.idle_grace_ns = 0;   // (so that "a pick is made whenever one is ready" holds; test_idle_grace has the grace time)
    q.configure(config, nullptr);
    struct E {
      uint32_t id;
      ClientId client;
      bool ready;
      int32_t priority;
      uint64_t ready_since;
    };
    std::vector<E> es;
    uint64_t now = 0;
    const uint64_t max_piece = 8 * kMs;
    for (int step = 0; step < 4000; ++step) {
      const uint32_t op = rng() % 10;
      if (op == 0 && es.size() < 40) {
        const ClientId c = 1 + rng() % 6;
        const uint32_t id = q.add_entity(c, now);
        CHECK(id != 0);
        es.push_back({id, c, false, 0, 0});
      } else if (op == 1 && !es.empty()) {
        const size_t i = rng() % es.size();
        q.remove_entity(es[i].id, now);
        es.erase(es.begin() + long(i));
      } else if (op == 2 && !es.empty()) {
        E& e = es[rng() % es.size()];
        e.priority = int32_t(rng() % 15) - 7;
        q.set_entity_priority(e.id, e.priority);
      } else if (op == 3) {
        CHECK(q.set_client_class(1 + rng() % 6, static_cast<PriorityClass>(rng() % 6), now));
      } else if (op == 4) {
        q.set_foreground(rng() % 7);
      } else if (op <= 6 && !es.empty()) {
        E& e = es[rng() % es.size()];
        const bool ready = rng() % 3 != 0;
        if (ready && !e.ready) e.ready_since = now;
        e.ready = ready;
        q.set_entity_ready(e.id, ready, now);
      } else {
        const uint32_t id = q.pick(now);
        bool any = false;
        E* picked = nullptr;
        for (E& e : es) {
          any = any || e.ready;
          if (e.id == id) picked = &e;
        }
        CHECK((id != 0) == any);
        if (!id) {
          now += kMs;
          continue;
        }
        CHECK(picked && picked->ready);
        if (!picked) continue;
        for (const E& e : es)
          if (e.ready && e.client == picked->client) CHECK(e.priority <= picked->priority);
        const uint64_t cost = 1 + rng() % max_piece;
        now += cost;
        q.charge(id, cost, now);
        if (rng() % 2) {
          picked->ready = false;
          q.set_entity_ready(id, false, now);
        }
      }
    }
    ClientStatistics s[16];
    const uint32_t n = q.statistics(ArrayView<ClientStatistics>(s, 16));
    CHECK(n <= 6);
    // (the bound holds per client for its own class; classes change at random here, so the loosest class's bound is the one that must hold)
    for (uint32_t i = 0; i < n; ++i) CHECK(s[i].max_wait_ns <= config.max_wait_ns[0] + 8 * max_piece);
  }
  CHECK(a.live == 0);
}

// --- The gate, with threads -----------------------------------------------------------------------------------------------------------------------------------------

struct MutexLock {
  std::mutex m;
  void lock() { m.lock(); }
  void unlock() { m.unlock(); }
};

struct CvWaiter final : GateWaiter {
  std::mutex m;
  std::condition_variable cv;
  bool granted = false;
  void grant() override {
    std::lock_guard<std::mutex> g(m);
    granted = true;
    cv.notify_one();
  }
  void wait() {
    std::unique_lock<std::mutex> g(m);
    cv.wait(g, [&] { return granted; });
  }
};

void test_gate_threads() {
  TestAllocator a;
  {
    Scheduler<MutexLock> scheduler(a);
    scheduler.configure(Config{}, nullptr);
    CHECK(scheduler.set_client_class(2, PriorityClass::High, 0));
    // The simulated device: one caller at a time, each call costs its client's piece of made-up time (the clock only moves inside the gate, so it is the
    // device's time and the shares can be checked exactly whatever the host's scheduling does).
    std::atomic<int> inside{0};
    std::atomic<uint64_t> clock{0};
    std::atomic<bool> stop{false};
    std::atomic<int> overlaps{0};
    std::atomic<uint64_t> calls{0};
    auto worker = [&](ClientId client, uint64_t cost) {
      while (!stop.load()) {
        CvWaiter waiter;
        if (!scheduler.enter(client, kClassUnset, waiter, clock.load())) waiter.wait();
        if (inside.fetch_add(1) != 0) ++overlaps;
        const uint64_t now = clock.fetch_add(cost) + cost;
        ++calls;
        inside.fetch_sub(1);
        scheduler.leave(now, true);
      }
    };
    std::vector<std::thread> threads;
    // (three threads a client, so that each client always has one waiting when the gate opens)
    for (int i = 0; i < 3; ++i) {
      threads.emplace_back(worker, ClientId{1}, 3 * kMs);
      threads.emplace_back(worker, ClientId{2}, 1 * kMs);
      threads.emplace_back(worker, ClientId{3}, 2 * kMs);
    }
    while (calls.load() < 60000) std::this_thread::yield();
    stop = true;
    for (std::thread& t : threads) t.join();
    CHECK(overlaps == 0);
    ClientStatistics s[8];
    const uint32_t n = scheduler.statistics(ArrayView<ClientStatistics>(s, 8));
    CHECK(n == 3);
    uint64_t time[4] = {0, 0, 0, 0};
    for (uint32_t i = 0; i < n && i < 8; ++i)
      if (s[i].client < 4) time[s[i].client] = s[i].gpu_time_ns;
    // Normal : High : Normal = 1 : 4 : 1 of the device's time, whatever their calls cost.
    CHECK(near(ratio(time[2], time[1]), 4.0, 0.15));
    CHECK(near(ratio(time[3], time[1]), 1.0, 0.15));
    const SchedulerStatistics totals = scheduler.totals();
    CHECK(totals.gate_entries == calls.load() && totals.gate_waits > calls.load() / 2 && totals.mode == Mode::Software);
    // An empty gate lets a thread straight in, and a thread that is not charged leaves its client's account alone.
    CvWaiter waiter;
    const uint64_t before = time[1];
    CHECK(scheduler.enter(1, kClassUnset, waiter, clock.load()));
    scheduler.leave(clock.load() + 50 * kMs, false);
    CHECK(scheduler.statistics(ArrayView<ClientStatistics>(s, 8)) == 3);
    for (uint32_t i = 0; i < 3; ++i)
      if (s[i].client == 1) CHECK(s[i].gpu_time_ns == before);
  }
  CHECK(a.live == 0);
}

// Entities and the gate share the accounts: a client charged for its queued work is behind at the gate too.
void test_gate_and_entities() {
  TestAllocator a;
  Scheduler<NoLock> scheduler(a);
  scheduler.configure(Config{}, nullptr);
  const uint32_t e = scheduler.add_entity(1, 0);
  CHECK(e != 0);
  scheduler.set_entity_ready(e, true, 0);
  CHECK(scheduler.pick(0) == e);
  scheduler.charge(e, 100 * kMs, 100 * kMs);
  struct Flag final : GateWaiter {
    bool granted = false;
    void grant() override { granted = true; }
  };
  Flag holder, of_one, of_two, of_three;
  CHECK(scheduler.enter(9, kClassUnset, holder, 100 * kMs));
  CHECK(!scheduler.enter(1, kClassUnset, of_one, 100 * kMs));     // (came first)
  CHECK(!scheduler.enter(2, kClassUnset, of_two, 101 * kMs));
  CHECK(!scheduler.enter(3, static_cast<uint8_t>(PriorityClass::Realtime), of_three, 102 * kMs));
  scheduler.leave(103 * kMs, true);
  CHECK(of_three.granted && !of_one.granted && !of_two.granted && of_three.waited_ns == 1 * kMs);   // (realtime before all)
  scheduler.leave(104 * kMs, true);
  CHECK(of_two.granted && !of_one.granted && of_two.waited_ns == 3 * kMs);                          // (client 1 has had 100 ms)
  scheduler.leave(105 * kMs, true);
  CHECK(of_one.granted && of_one.waited_ns == 5 * kMs);
  scheduler.leave(106 * kMs, true);
  Flag again;
  CHECK(scheduler.enter(1, kClassUnset, again, 106 * kMs));
  scheduler.leave(107 * kMs, true);
  CHECK(scheduler.totals().gate_entries == 5 && scheduler.totals().gate_waits == 3);
  CHECK(scheduler.entity_priority(e) == 0 && scheduler.hardware_queue(1, 0) == 0);
  // Time inside the gate that was another client's (a wait for work the device was left to finish for it) is that client's: charged to it, and taken off
  // what the thread's own client pays.
  ClientStatistics s[8];
  auto time = [&](ClientId c) -> uint64_t {
    const uint32_t n = scheduler.statistics(ArrayView<ClientStatistics>(s, 8));
    for (uint32_t i = 0; i < n && i < 8; ++i)
      if (s[i].client == c) return s[i].gpu_time_ns;
    return 0;
  };
  const uint64_t two_before = time(2), nine_before = time(9);
  Flag in;
  CHECK(scheduler.enter(9, kClassUnset, in, 200 * kMs));
  scheduler.charge_client(2, 7 * kMs, 208 * kMs);
  scheduler.leave(210 * kMs, true, 7 * kMs);
  CHECK(time(2) == two_before + 7 * kMs && time(9) == nine_before + 3 * kMs);
  CHECK(scheduler.enter(9, kClassUnset, in, 210 * kMs));
  scheduler.leave(211 * kMs, true, 5 * kMs);   // (a discount past the time inside charges nothing)
  CHECK(time(9) == nine_before + 3 * kMs);
  scheduler.charge_client(4242, 1 * kMs, 211 * kMs);   // (a client the scheduler never saw: nothing to charge)
  CHECK(time(4242) == 0);
}

// The gate as a lock that a thread holds for long, in steps (the Direct3D kernel's lock and its worker): the holder is told to let go when a waiting
// thread's client would get the gate before it, and not when it would only get the gate back; a client with a realtime claim goes through before every
// class, for as long as it has the claim.
void test_gate_as_lock() {
  TestAllocator a;
  {
    Scheduler<NoLock> lock(a);
    lock.configure(Config{}, nullptr);
    struct Flag final : GateWaiter {
      bool granted = false;
      void grant() override { granted = true; }
    };
    constexpr ClientId kWorker = kThreadClient | 7, kLight = 1, kHeavy = 2, kRealtime = 3;
    // The heavy client has held the lock for 50 ms already; the light one never.
    Flag in;
    CHECK(lock.enter(kHeavy, kClassUnset, in, 0));
    lock.leave(50 * kMs, true);
    CHECK(lock.enter(kLight, kClassUnset, in, 50 * kMs));
    lock.leave(50 * kMs, true);
    // The worker (High: four times the weight) is inside. Nobody waits: no reason to let go.
    Flag worker;
    CHECK(lock.enter(kWorker, static_cast<uint8_t>(PriorityClass::High), worker, 50 * kMs));
    CHECK(!lock.gate_should_yield(60 * kMs));
    // The heavy client waits: it has had far more of the lock than the worker will have had - the worker keeps going.
    Flag heavy, light, realtime;
    CHECK(!lock.enter(kHeavy, kClassUnset, heavy, 51 * kMs));
    CHECK(!lock.gate_should_yield(52 * kMs));
    // The light client waits too: it goes before the worker once the worker has held the lock for a while (its weighted time passes the light one's).
    CHECK(!lock.enter(kLight, kClassUnset, light, 52 * kMs));
    CHECK(lock.gate_should_yield(54 * kMs));
    lock.leave(54 * kMs, true);
    CHECK(light.granted && !heavy.granted);
    // A realtime claim: that client's thread goes before the others whatever it has had, and the holder is told to let go at once.
    lock.adjust_gate_realtime(kRealtime, 1, 54 * kMs);
    lock.charge_client(kRealtime, 500 * kMs, 54 * kMs);
    CHECK(!lock.enter(kRealtime, kClassUnset, realtime, 54 * kMs));
    CHECK(lock.gate_should_yield(54 * kMs));
    lock.leave(55 * kMs, true);
    CHECK(realtime.granted && !heavy.granted);
    lock.leave(56 * kMs, true);
    CHECK(heavy.granted);
    // The claim given up (and given up once more than it was made: no less than none): a client like any other, far behind now.
    lock.adjust_gate_realtime(kRealtime, -1, 56 * kMs);
    lock.adjust_gate_realtime(kRealtime, -1, 56 * kMs);
    Flag again, other;
    CHECK(!lock.enter(kRealtime, kClassUnset, again, 56 * kMs) && !lock.enter(kLight, kClassUnset, other, 56 * kMs));
    lock.leave(57 * kMs, true);
    CHECK(other.granted && !again.granted);
    lock.leave(58 * kMs, true);
    CHECK(again.granted);
    lock.leave(59 * kMs, true);
    CHECK(!lock.gate_should_yield(60 * kMs));   // (nobody inside)
    // A client that waits for the lock longer than its class allows, behind a holder of a higher band: the holder is told.
    CHECK(lock.set_client_class(kLight, PriorityClass::Idle, 60 * kMs));
    Flag idle;
    CHECK(lock.enter(kWorker, kClassUnset, worker, 60 * kMs) && !lock.enter(kLight, kClassUnset, idle, 60 * kMs));
    CHECK(!lock.gate_should_yield(100 * kMs) && lock.gate_should_yield(2200 * kMs));
    lock.leave(2200 * kMs, true);
    CHECK(idle.granted);
    lock.leave(2201 * kMs, true);
  }
  CHECK(a.live == 0);
}

// --- Hardware mode ---------------------------------------------------------------------------------------------------------------------------------------------------

// A GPU that schedules by itself: queues with a level and a time slice; the highest level with work runs, its queues in turn for a slice each; work of a queue
// that preempts stops lower work at once, else at the end of the lower queue's slice.
struct FakeGpu final : IHardwareQueues {
  struct Queue {
    bool used = false;
    HardwareQueuePolicy policy;
    std::vector<uint64_t> work;   // what is left of each submission, oldest first
    uint64_t runtime = 0;
    uint64_t finished = 0;
  };
  HardwareCaps limits;
  std::vector<Queue> queues;
  uint32_t current = 0;        // the queue running (index + 1)
  uint64_t slice_left = 0;
  uint32_t creates = 0, destroys = 0, policies = 0;
  uint64_t preemptions = 0;

  FakeGpu(uint32_t max_queues, uint32_t levels) {
    limits.max_queues = max_queues;
    limits.priority_levels = levels;
    limits.max_queue_depth = 8;
    limits.min_timeslice_us = 500;
    limits.max_timeslice_us = 20000;
    limits.preemption = true;
    limits.runtime_accounting = true;
    queues.resize(max_queues);
  }
  HardwareCaps caps() const override { return limits; }
  uint32_t create_queue(const HardwareQueuePolicy& policy) override {
    for (size_t i = 0; i < queues.size(); ++i)
      if (!queues[i].used) {
        queues[i] = Queue{};
        queues[i].used = true;
        queues[i].policy = policy;
        ++creates;
        return uint32_t(i + 1);
      }
    return 0;
  }
  void destroy_queue(uint32_t queue) override {
    CHECK(queue && queue <= queues.size() && queues[queue - 1].used && queues[queue - 1].work.empty());
    queues[queue - 1].used = false;
    if (current == queue) current = 0;
    ++destroys;
  }
  bool set_policy(uint32_t queue, const HardwareQueuePolicy& policy) override {
    if (!queue || queue > queues.size() || !queues[queue - 1].used) return false;
    queues[queue - 1].policy = policy;
    ++policies;
    return true;
  }
  uint32_t pending(uint32_t queue) const override { return queue && queue <= queues.size() ? uint32_t(queues[queue - 1].work.size()) : 0; }
  uint64_t runtime_ns(uint32_t queue) const override { return queue && queue <= queues.size() ? queues[queue - 1].runtime : 0; }

  void submit(uint32_t queue, uint64_t cost) {
    CHECK(queue && queue <= queues.size() && queues[queue - 1].used);
    CHECK(queues[queue - 1].work.size() < limits.max_queue_depth);
    Queue& q = queues[queue - 1];
    q.work.push_back(cost);
    // (a queue that preempts: the lower one running stops now)
    if (current && current != queue && q.policy.preempts_lower && queues[current - 1].policy.level < q.policy.level) {
      current = 0;
      ++preemptions;
    }
  }
  uint32_t choose() const {
    uint32_t best = 0;
    for (size_t k = 0; k < queues.size(); ++k) {
      const size_t i = (current + k) % queues.size();   // (the queue after the one that ran: turns within a level)
      if (!queues[i].used || queues[i].work.empty()) continue;
      if (!best || queues[i].policy.level > queues[best - 1].policy.level) best = uint32_t(i + 1);
    }
    return best;
  }
  // The GPU works for `ns`.
  void run(uint64_t ns) {
    while (ns) {
      if (!current || queues[current - 1].work.empty() || slice_left == 0) {
        current = choose();
        if (!current) return;
        slice_left = uint64_t{queues[current - 1].policy.timeslice_us} * 1000;
      }
      Queue& q = queues[current - 1];
      uint64_t step = ns < slice_left ? ns : slice_left;
      if (step > q.work.front()) step = q.work.front();
      q.work.front() -= step;
      q.runtime += step;
      slice_left -= step;
      ns -= step;
      if (q.work.front() == 0) {
        q.work.erase(q.work.begin());
        ++q.finished;
      }
    }
  }
};

void test_hardware_mode() {
  TestAllocator a;
  {
    FakeGpu gpu(5, 8);   // (four queues for clients, one kept for sharing)
    FairQueue q(a);
    Config config;
    q.configure(config, &gpu);
    CHECK(q.mode() == Mode::Hardware);
    uint64_t now = 0;
    // Each client gets a queue of its own, with its class's level and time slice.
    CHECK(q.set_client_class(2, PriorityClass::High, now) && q.set_client_class(3, PriorityClass::Idle, now));
    const uint32_t e1 = q.add_entity(1, now), e2 = q.add_entity(2, now), e3 = q.add_entity(3, now);
    const uint32_t q1 = q.hardware_queue(1, now), q2 = q.hardware_queue(2, now), q3 = q.hardware_queue(3, now);
    CHECK(q1 && q2 && q3 && q1 != q2 && q2 != q3 && q1 != q3 && gpu.creates == 3);
    CHECK(q.hardware_queue(1, now) == q1);
    CHECK(gpu.queues[q1 - 1].policy.level == 2 && gpu.queues[q1 - 1].policy.timeslice_us == 4000 && !gpu.queues[q1 - 1].policy.preempts_lower);
    CHECK(gpu.queues[q2 - 1].policy.level == 6 && gpu.queues[q2 - 1].policy.timeslice_us == 8000 && gpu.queues[q2 - 1].policy.preempts_lower);
    CHECK(gpu.queues[q3 - 1].policy.level == 0 && gpu.queues[q3 - 1].policy.timeslice_us == 1000);
    // A change of class or of the foreground program reaches the queue.
    CHECK(q.set_client_class(1, PriorityClass::Realtime, now));
    CHECK(gpu.queues[q1 - 1].policy.level == 7 && gpu.queues[q1 - 1].policy.timeslice_us == 16000 && gpu.policies == 1);
    CHECK(q.set_client_class(1, PriorityClass::Normal, now));
    q.set_foreground(1);
    CHECK(gpu.queues[q1 - 1].policy.level == 2 && gpu.queues[q1 - 1].policy.timeslice_us == 12000);
    q.set_foreground(0);
    CHECK(gpu.queues[q1 - 1].policy.timeslice_us == 4000);

    // Work is handed over in the order it came, and held back only for a queue that is full (depth 2).
    for (uint32_t e : {e1, e2, e3}) q.set_entity_ready(e, true, now);
    int handed[4] = {0, 0, 0, 0};
    for (int i = 0; i < 6; ++i) {
      const uint32_t e = q.pick(now);
      CHECK(e == e1 || e == e2 || e == e3);
      const uint32_t queue = e == e1 ? q1 : e == e2 ? q2 : q3;
      gpu.submit(queue, 10 * kMs);
      ++handed[e == e1 ? 1 : e == e2 ? 2 : 3];
      q.charge(e, 0, now);
    }
    CHECK(handed[1] == 2 && handed[2] == 2 && handed[3] == 2);
    CHECK(q.pick(now) == 0 && q.totals().depth_holds == 1);
    // The GPU runs the High queue first; when it has room again, that client's work is the work picked.
    gpu.run(10 * kMs);
    CHECK(gpu.pending(q2) == 1 && gpu.pending(q1) == 2 && gpu.pending(q3) == 2);
    CHECK(q.pick(now) == e2);
    gpu.submit(q2, 10 * kMs);
    gpu.run(1000 * kMs);
    CHECK(gpu.pending(q1) == 0 && gpu.pending(q2) == 0 && gpu.pending(q3) == 0);
    // The accounts are the GPU's own count of each queue's time.
    CHECK(time_of(q, 1) == 20 * kMs && time_of(q, 2) == 30 * kMs && time_of(q, 3) == 20 * kMs);
    CHECK(stats_of(q, 2).hardware_queue == q2 && q.totals().hardware_queues == 3 && q.totals().mode == Mode::Hardware);

    // A fourth and fifth client: the GPU has four queues for clients. The fifth shares the queue kept back while every other client is busy, and takes the
    // queue of a client that has nothing to do when it next has work.
    const uint32_t e4 = q.add_entity(4, now), e5 = q.add_entity(5, now);
    q.set_entity_ready(e4, true, now);
    const uint32_t q4 = q.hardware_queue(4, now);
    CHECK(q4 && gpu.creates == 4);
    q.set_entity_ready(e5, true, now);
    const uint32_t q5 = q.hardware_queue(5, now);
    CHECK(q5 && q5 != q1 && q5 != q2 && q5 != q3 && q5 != q4 && gpu.creates == 5 && q.totals().shared_queue_clients == 1 && stats_of(q, 5).hardware_queue == q5);
    q.set_entity_ready(e3, false, now);
    gpu.submit(q5, 1 * kMs);
    q.set_entity_ready(e5, false, now);
    q.set_entity_ready(e5, true, now);
    CHECK(q.hardware_queue(5, now) == q5 && q.hardware_pending(5) == 1);   // (its work is still on the shared queue: it stays, so that its work stays in order)
    gpu.run(1 * kMs);
    q.set_entity_ready(e5, false, now);
    q.set_entity_ready(e5, true, now);
    const uint32_t q5b = q.hardware_queue(5, now);       // (client 3 is idle and its queue empty: taken)
    CHECK(q5b == q3 && gpu.destroys == 1 && gpu.creates == 6 && stats_of(q, 3).hardware_queue == 0 && q.totals().shared_queue_clients == 0);
    CHECK(time_of(q, 3) == 20 * kMs);                    // (what its old queue used is kept)
    q.set_entity_ready(e3, true, now);
    CHECK(q.hardware_queue(3, now) == q5 && q.totals().shared_queue_clients == 1);   // (no queue for it alone now)
    CHECK(q.hardware_pending(3) == 0 && q.hardware_pending(99) == 0);

    // The GPU's own sharing: two Normal queues, one of the foreground program (three times the slice), both saturated.
    for (uint32_t e : {e1, e2, e3, e4, e5}) q.set_entity_ready(e, false, now);
    q.set_foreground(4);
    const uint64_t r1 = gpu.runtime_ns(q1), r4 = gpu.runtime_ns(q4);
    q.set_entity_ready(e1, true, now);
    q.set_entity_ready(e4, true, now);
    for (int step = 0; step < 4000; ++step) {
      for (;;) {
        const uint32_t e = q.pick(now);
        if (!e) break;
        gpu.submit(e == e1 ? q1 : q4, 5 * kMs);
        q.charge(e, 0, now);
      }
      gpu.run(1 * kMs);
      now += 1 * kMs;
    }
    CHECK(near(ratio(gpu.runtime_ns(q4) - r4, gpu.runtime_ns(q1) - r1), 3.0, 0.05));
    // A High client's work preempts them.
    q.set_entity_ready(e2, true, now);
    const uint64_t before = gpu.preemptions;
    const uint32_t e = q.pick(now);
    CHECK(e == e2);
    gpu.submit(q2, 2 * kMs);
    CHECK(gpu.preemptions == before + 1);
    gpu.run(2 * kMs);
    CHECK(gpu.pending(q2) == 0);
    q.set_entity_ready(e2, false, now);
    q.set_entity_ready(e1, false, now);
    q.set_entity_ready(e4, false, now);
    gpu.run(1000 * kMs);

    // A process that ends gives its queue back once its work is off the GPU.
    q.remove_entity(e2, now);
    gpu.submit(q2, 1 * kMs);
    const uint32_t destroyed = gpu.destroys;
    q.forget_client(2);
    CHECK(gpu.destroys == destroyed);                    // (work still on it)
    gpu.run(1 * kMs);
    q.forget_client(2);
    CHECK(gpu.destroys == destroyed + 1 && q.client_class(2) == PriorityClass::Normal);
  }
  // (the fair queue gave every queue back when it went)
  CHECK(a.live == 0);

  // A GPU with two levels and two queues: Realtime above everything else, the third client on the shared queue.
  {
    FakeGpu gpu(2, 2);
    FairQueue q(a);
    q.configure(Config{}, &gpu);
    CHECK(q.set_client_class(1, PriorityClass::Realtime, 0) && q.set_client_class(2, PriorityClass::High, 0));
    const uint32_t e1 = q.add_entity(1, 0), e2 = q.add_entity(2, 0), e3 = q.add_entity(3, 0);
    for (uint32_t e : {e1, e2, e3}) q.set_entity_ready(e, true, 0);
    const uint32_t q1 = q.hardware_queue(1, 0);
    CHECK(q1 && gpu.queues[q1 - 1].policy.level == 1);
    // (the second queue the GPU has is the one the others share)
    const uint32_t q2 = q.hardware_queue(2, 0);
    CHECK(q2 && q2 != q1 && gpu.queues[q2 - 1].policy.level == 0);
    CHECK(q.hardware_queue(3, 0) == q2 && gpu.creates == 2 && q.totals().shared_queue_clients == 2 && q.totals().hardware_queues == 2);
    (void)e1, (void)e2, (void)e3;
  }
  // Hardware queues that could not hold two clients apart, or hardware scheduling switched off: software mode.
  {
    FakeGpu one(1, 4);
    FairQueue q(a);
    q.configure(Config{}, &one);
    CHECK(q.mode() == Mode::Software && q.hardware_queue(1, 0) == 0);
    FakeGpu fine(8, 4);
    Config off;
    off.allow_hardware = false;
    FairQueue q2(a);
    q2.configure(off, &fine);
    CHECK(q2.mode() == Mode::Software && fine.creates == 0);
  }
  CHECK(a.live == 0);
}

}  // namespace

int main() {
  test_shares_by_cost();
  test_classes_and_foreground();
  test_bands_and_starvation();
  test_interactive();
  test_idle_grace();
  test_bound_and_wakers();
  test_weight_priorities();
  test_realtime_entities();
  test_entity_priorities();
  test_records();
  test_model();
  test_gate_threads();
  test_gate_and_entities();
  test_gate_as_lock();
  test_hardware_mode();
  printf("GpuSchedulerTest: %d checks, %d failed\n", g_checks.load(), g_failed.load());
  return g_failed ? 1 : 0;
}
