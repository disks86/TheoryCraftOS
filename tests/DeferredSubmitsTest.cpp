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

// DeferredSubmits (src/Graphics/Graphics3D/DeferredSubmits.hpp) with real threads, under ThreadSanitizer: pieces pushed by several threads are done one at a
// time, in the order of their numbers; wait(n) returns only when the pieces up to n are done; a pusher is held when the list is full; the thread itself does
// not wait for itself; stop() does what is held first.
// Run with tests/run_host_tests.sh DeferredSubmitsTest.
#include <stdio.h>
#include "Graphics/Graphics3D/DeferredSubmits.hpp"

namespace {

int g_checks = 0, g_failed = 0;
#define CHECK(x)                                              \
  do {                                                        \
    ++g_checks;                                               \
    if (!(x)) {                                               \
      ++g_failed;                                             \
      printf("FAILED line %d: %s\n", __LINE__, #x);           \
    }                                                         \
  } while (0)

constexpr uint32_t kPushers = 4, kEach = 400;

struct Piece {
  uint64_t number = 0;     // (given by push, through the numbered callback)
  uint64_t done_as = 0;    // the how-manyth piece the thread did it as
  uint32_t pusher = 0;
};

struct World {
  graphics::DeferredSubmits submits;
  uint64_t done_count = 0;       // (the thread's alone)
  uint32_t running = 0;          // pieces being done right now (atomic): never more than one
  bool overlapped = false;
  bool out_of_order = false;
  bool waited_on_itself = false;
  bool numbered_before_run = true;
  uint32_t slow_every = 0;       // every so many pieces the thread naps: the list fills and pushers are held
  Piece pieces[kPushers][kEach];
};

void run(void* context, void* piece) {
  World& w = *static_cast<World*>(context);
  Piece& p = *static_cast<Piece*>(piece);
  if (__atomic_add_fetch(&w.running, 1, __ATOMIC_ACQ_REL) != 1) w.overlapped = true;
  if (p.number == 0) w.numbered_before_run = false;
  p.done_as = ++w.done_count;
  if (p.done_as != p.number) w.out_of_order = true;
  // (on the thread a wait returns at once, whatever it is asked to wait for: here for the piece itself, which is not done)
  w.submits.wait(p.number);
  w.submits.wait_all();
  if (!w.submits.on_thread()) w.waited_on_itself = true;
  if (w.slow_every && p.done_as % w.slow_every == 0) kernel::sleep_us(300);
  __atomic_sub_fetch(&w.running, 1, __ATOMIC_ACQ_REL);
}

struct Pusher {
  World* world = nullptr;
  uint32_t index = 0;
  bool waits_ok = true;
};

void push_all(void* argument) {
  Pusher& me = *static_cast<Pusher*>(argument);
  World& w = *me.world;
  for (uint32_t i = 0; i < kEach; ++i) {
    Piece& p = w.pieces[me.index][i];
    p.pusher = me.index;
    const uint64_t number = w.submits.push(&p, [](void*, void* piece, uint64_t n) { static_cast<Piece*>(piece)->number = n; }, nullptr);
    if (number != p.number) me.waits_ok = false;
    if (i % 7 == 0) {
      // (what was pushed is done when the wait for it returns - and so is everything before it)
      w.submits.wait(number);
      if (w.submits.done() < number) me.waits_ok = false;
    }
    if (i % 31 == 0) {
      const uint64_t before = w.submits.pushed();
      w.submits.wait_all();
      if (w.submits.done() < before) me.waits_ok = false;
    }
  }
}

void scenario(uint32_t slow_every) {
  World* w = new World;
  w->slow_every = slow_every;
  CHECK(!w->submits.started());
  CHECK(!w->submits.on_thread());
  w->submits.wait_all();   // (not started: nothing to wait for)
  CHECK(w->submits.start(run, w, "deferred-submits"));
  CHECK(w->submits.start(run, w, "deferred-submits"));   // (once: the second call finds it started)
  CHECK(w->submits.started());
  CHECK(!w->submits.on_thread());

  Pusher pushers[kPushers];
  kernel::Thread* threads[kPushers];
  for (uint32_t i = 0; i < kPushers; ++i) {
    pushers[i].world = w;
    pushers[i].index = i;
    threads[i] = kernel::spawn(push_all, &pushers[i], "pusher");
    CHECK(threads[i] != nullptr);
  }
  for (kernel::Thread* t : threads) kernel::join(t);
  w->submits.wait_all();
  CHECK(w->submits.done() == uint64_t{kPushers} * kEach);
  CHECK(w->submits.pushed() == uint64_t{kPushers} * kEach);
  CHECK(w->done_count == uint64_t{kPushers} * kEach);
  CHECK(!w->overlapped);
  CHECK(!w->out_of_order);
  CHECK(!w->waited_on_itself);
  CHECK(w->numbered_before_run);
  for (const Pusher& p : pushers) CHECK(p.waits_ok);
  // Every number once, and a pusher's own pieces in the order it pushed them.
  bool each_once = true, own_order = true;
  static bool seen[kPushers * kEach + 1];
  for (bool& s : seen) s = false;
  for (uint32_t p = 0; p < kPushers; ++p)
    for (uint32_t i = 0; i < kEach; ++i) {
      const uint64_t n = w->pieces[p][i].number;
      if (n == 0 || n > uint64_t{kPushers} * kEach || seen[n]) each_once = false;
      else seen[n] = true;
      if (i && w->pieces[p][i].number <= w->pieces[p][i - 1].number) own_order = false;
    }
  CHECK(each_once);
  CHECK(own_order);

  // stop() does what is held before the thread ends: pieces pushed just before it are done after it.
  Piece last[graphics::DeferredSubmits::kDepth];
  for (Piece& p : last) (void)w->submits.push(&p, [](void*, void* piece, uint64_t n) { static_cast<Piece*>(piece)->number = n; }, nullptr);
  w->submits.stop();
  CHECK(!w->submits.started());
  bool all_done = true;
  for (const Piece& p : last) all_done = all_done && p.done_as == p.number && p.number != 0;
  CHECK(all_done);
  // ... and it can be started again, and counts on.
  CHECK(w->submits.start(run, w, "deferred-submits"));
  Piece again;
  const uint64_t n = w->submits.push(&again, [](void*, void* piece, uint64_t number) { static_cast<Piece*>(piece)->number = number; }, nullptr);
  w->submits.wait(n);
  CHECK(again.done_as == n && n == uint64_t{kPushers} * kEach + graphics::DeferredSubmits::kDepth + 1);
  delete w;   // (the destructor stops the thread)
}

}  // namespace

int main() {
  scenario(0);    // the thread as fast as it goes
  scenario(5);    // a slow thread: the list is full most of the time, and the pushers wait for room
  if (g_failed) {
    printf("%d of %d check(s) failed\n", g_failed, g_checks);
    return 1;
  }
  printf("DeferredSubmitsTest: all %d checks passed\n", g_checks);
  return 0;
}
