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

// The preemption and time-slicing policy of docs/Hardware/Intel/Gen9Skylake.md 10.6: the 1 ms slice, the 640 ms preemption timeout
// and the 2.5 s heartbeat at rising priority, on a virtual clock.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklScheduling.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::ExeclistElement;

namespace {

void test_timeslice() {
  auto slicer = gen9_timeslicer();
  slicer.update(1, 0);
  CHECK(!slicer.armed());
  slicer.update(2, 100);   // two contexts of the top priority: a 1 ms slice
  CHECK(slicer.armed() && slicer.deadline() == 1100);
  CHECK(!slicer.expired(1099) && slicer.expired(1100));
  slicer.switched(1100);
  CHECK(slicer.deadline() == 2100);
  ExeclistElement queue[3] = {{1, 10}, {2, 20}, {3, 30}};
  hardware::intel_mem::IntelMemTimeslicer::rotate(ArrayView<ExeclistElement>(queue));
  CHECK(queue[0].tag == 20 && queue[1].tag == 30 && queue[2].tag == 10);
}

void test_preempt_watchdog() {
  IntelSklPreemptWatchdog dog;
  CHECK(!dog.armed() && !dog.expired(1'000'000'000));
  dog.preempt_written(5'000);
  CHECK(dog.armed() && dog.deadline() == 5'000 + 640'000);
  dog.preempt_written(300'000);   // a second preemption keeps the first deadline
  CHECK(dog.deadline() == 645'000);
  CHECK(!dog.expired(644'999) && dog.expired(645'000));
  dog.yielded();
  CHECK(!dog.armed() && !dog.expired(10'000'000));
  dog.preempt_written(10'000'000);
  CHECK(dog.deadline() == 10'640'000);
}

void test_heartbeat() {
  IntelSklHeartbeat hb;
  constexpr uint64_t T = kHeartbeatIntervalUs;
  CHECK(hb.poll(0, true, false) == HeartbeatAction::None && hb.next_due() == T);
  CHECK(hb.poll(T - 1, true, false) == HeartbeatAction::None);
  // Busy for an interval: a heartbeat at normal priority.
  CHECK(hb.poll(T, true, false) == HeartbeatAction::Submit && hb.priority() == HeartbeatPriority::Normal && hb.outstanding());
  // It completes: the next one is normal again.
  CHECK(hb.poll(2 * T, true, true) == HeartbeatAction::Submit && hb.priority() == HeartbeatPriority::Normal);
  // It does not complete: two escalations, then the context is hung.
  CHECK(hb.poll(3 * T, true, false) == HeartbeatAction::Escalate && hb.priority() == HeartbeatPriority::High);
  CHECK(hb.poll(4 * T - 1, true, false) == HeartbeatAction::None);
  CHECK(hb.poll(4 * T, true, false) == HeartbeatAction::Escalate && hb.priority() == HeartbeatPriority::Max);
  CHECK(hb.poll(5 * T, true, false) == HeartbeatAction::Hung);
  hb.reset(5 * T);
  CHECK(!hb.outstanding() && hb.priority() == HeartbeatPriority::Normal && hb.next_due() == 6 * T);
  // An escalated heartbeat that completes resets the priority.
  CHECK(hb.poll(6 * T, true, false) == HeartbeatAction::Submit);
  CHECK(hb.poll(7 * T, true, false) == HeartbeatAction::Escalate);
  CHECK(hb.poll(7 * T + 10, true, true) == HeartbeatAction::None && !hb.outstanding() && hb.priority() == HeartbeatPriority::Normal);
  // An idle engine gets no heartbeat, and the interval restarts with the next work.
  CHECK(hb.poll(20 * T, false, true) == HeartbeatAction::None && hb.next_due() == 21 * T);
  CHECK(hb.poll(21 * T - 1, true, true) == HeartbeatAction::None);
  CHECK(hb.poll(21 * T, true, true) == HeartbeatAction::Submit);
  // A heartbeat that is outstanding still counts while the engine looks idle (the heartbeat itself is stuck).
  CHECK(hb.poll(22 * T, false, false) == HeartbeatAction::Escalate);
}

}  // namespace

int main() {
  test_timeslice();
  test_preempt_watchdog();
  test_heartbeat();
  if (g_failed) {
    printf("IntelSklSchedulingTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelSklSchedulingTest: all passed\n");
  return 0;
}
