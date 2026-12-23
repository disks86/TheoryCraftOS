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

// Host test of the amdgpu core's fences (AmdCoreFence.hpp): signal once with the first error, waits with time-outs, the callbacks
// (registered, removed, run once with the error, not added to a signalled fence, removal of a callback that ran, several on one
// fence), amd_wait_all, and amd_wait_any (already signalled: the lowest index; time-out; a fence signalled later by another thread
// wins whatever its index; out of memory; many waiters against many signallers on several threads).
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFence.hpp"

using namespace hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

class TestAllocator final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t size) override { return allocate_aligned(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (size == 0) return nullptr;
    if (fail_after == 0) return nullptr;
    if (fail_after > 0) --fail_after;
    void* p = nullptr;
    if (posix_memalign(&p, alignment < sizeof(void*) ? sizeof(void*) : alignment, size) != 0) return nullptr;
    return p;
  }
  void deallocate(void* ptr) override { free(ptr); }
  std::atomic<int> fail_after{-1};
};

struct RealTime final : hardware::driver::ITimeSource {
  uint64_t now_us() const override {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  }
  void delay_us(uint64_t us) override { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
};

struct Counter final : AmdFenceCallback {
  void fence_signaled(int error) override {
    ++calls;
    last_error = error;
    order = next_order++;
  }
  std::atomic<int> calls{0};
  int last_error = 1;
  int order = -1;
  static inline int next_order = 0;
};

void test_signal_and_wait() {
  TestAllocator a;
  RealTime time;
  AmdFenceRef f = AmdFenceRef::make(a);
  CHECK(f && !f->signaled() && f->error() == 0);
  CHECK(!f->wait(0, time));
  CHECK(!f->wait(2000, time));
  f->signal(-62);
  f->signal(0);   // ignored
  CHECK(f->signaled() && f->error() == -62);
  CHECK(f->wait(0, time) && f->wait(AmdCoreFence::kForever, time));
  AmdFenceRef s = amd_signaled_fence(a, -5);
  CHECK(s && s->signaled() && s->error() == -5);
  a.fail_after = 0;
  CHECK(!amd_signaled_fence(a));
  a.fail_after = -1;
}

void test_callbacks() {
  TestAllocator a;
  AmdFenceRef f = AmdFenceRef::make(a);
  Counter c1, c2, c3;
  CHECK(!c1.registered());
  CHECK(f->add_callback(c1) && c1.registered());
  CHECK(f->add_callback(c2) && f->add_callback(c3));
  // Removing the middle one: it never runs.
  CHECK(f->remove_callback(c2) && !c2.registered());
  CHECK(!f->remove_callback(c2));   // not registered any more
  Counter::next_order = 0;
  f->signal(-110);
  CHECK(c1.calls == 1 && c1.last_error == -110 && !c1.registered());
  CHECK(c3.calls == 1 && c3.last_error == -110);
  CHECK(c2.calls == 0);
  CHECK(c1.order >= 0 && c3.order >= 0 && c1.order != c3.order);
  // A callback that ran is not registered: removing it reports false and does nothing.
  CHECK(!f->remove_callback(c1));
  // A signalled fence takes no callback.
  Counter late;
  CHECK(!f->add_callback(late) && !late.registered());
  f->signal(0);
  CHECK(late.calls == 0 && c1.calls == 1);
  // A callback registered with one fence is not removed by another.
  AmdFenceRef g = AmdFenceRef::make(a);
  AmdFenceRef h = AmdFenceRef::make(a);
  Counter c4;
  CHECK(g->add_callback(c4));
  CHECK(!h->remove_callback(c4) && c4.registered());
  // Re-registration after removal.
  CHECK(g->remove_callback(c4));
  CHECK(h->add_callback(c4));
  g->signal(0);
  CHECK(c4.calls == 0);
  h->signal(3);
  CHECK(c4.calls == 1 && c4.last_error == 3);
}

void test_wait_all() {
  TestAllocator a;
  RealTime time;
  std::vector<AmdFenceRef> fences;
  for (int i = 0; i < 3; ++i) fences.push_back(AmdFenceRef::make(a));
  ArrayView<const AmdFenceRef> view(fences.data(), fences.size());
  CHECK(!amd_wait_all(view, time.now_us(), time));
  fences[0]->signal(0);
  fences[2]->signal(0);
  CHECK(!amd_wait_all(view, time.now_us() + 1000, time));
  std::thread later([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    fences[1]->signal(-1);
  });
  CHECK(amd_wait_all(view, AmdCoreFence::kForever, time));
  later.join();
  CHECK(amd_wait_all(ArrayView<const AmdFenceRef>(), 0, time));
}

void test_wait_any() {
  TestAllocator a;
  RealTime time;
  std::vector<AmdFenceRef> fences;
  for (int i = 0; i < 4; ++i) fences.push_back(AmdFenceRef::make(a));
  ArrayView<const AmdFenceRef> view(fences.data(), fences.size());
  // Nothing signalled, deadline passed: only a look.
  AmdWaitAnyResult r = amd_wait_any(a, view, time.now_us(), time);
  CHECK(!r.signalled && !r.out_of_memory);
  // A short deadline: time-out, and every callback is gone afterwards (a later signal finds none).
  const uint64_t start = time.now_us();
  r = amd_wait_any(a, view, start + 3000, time);
  CHECK(!r.signalled && !r.out_of_memory && time.now_us() >= start + 3000);
  // The last fence signals from another thread while the wait sleeps on all of them: it wins quickly (no slicing on the first).
  std::thread later([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    fences[3]->signal(-7);
  });
  const uint64_t before = time.now_us();
  r = amd_wait_any(a, view, AmdCoreFence::kForever, time);
  later.join();
  CHECK(r.signalled && r.index == 3 && fences[3]->error() == -7);
  CHECK(time.now_us() - before < 2000000);
  // Already signalled: the lowest index among them.
  fences[1]->signal(0);
  r = amd_wait_any(a, view, 0, time);
  CHECK(r.signalled && r.index == 1);
  // Empty: nothing to wait for.
  r = amd_wait_any(a, ArrayView<const AmdFenceRef>(), AmdCoreFence::kForever, time);
  CHECK(!r.signalled);
  // Out of memory for the callbacks: reported, nothing waited for.
  std::vector<AmdFenceRef> fresh;
  for (int i = 0; i < 3; ++i) fresh.push_back(AmdFenceRef::make(a));
  a.fail_after = 0;
  r = amd_wait_any(a, ArrayView<const AmdFenceRef>(fresh.data(), fresh.size()), AmdCoreFence::kForever, time);
  a.fail_after = -1;
  CHECK(r.out_of_memory && !r.signalled);
  // The fences of the failed wait carry no callback.
  Counter c;
  CHECK(fresh[0]->add_callback(c));
  fresh[0]->signal(0);
  CHECK(c.calls == 1);
}

// Waiters on random sets against signallers: every wait ends with a signalled fence of its set, and fences freed after their waits
// never see a callback (ASan and TSan check the removal against the signalling).
void test_threads() {
  TestAllocator a;
  RealTime time;
  for (int round = 0; round < 50; ++round) {
    std::vector<AmdFenceRef> fences;
    for (int i = 0; i < 8; ++i) fences.push_back(AmdFenceRef::make(a));
    std::atomic<int> good{0};
    std::vector<std::thread> waiters;
    for (int w = 0; w < 4; ++w) {
      waiters.emplace_back([&, w] {
        std::vector<AmdFenceRef> mine;
        for (int i = w; i < 8; i += 2) mine.push_back(fences[static_cast<size_t>(i)]);
        const AmdWaitAnyResult r = amd_wait_any(a, ArrayView<const AmdFenceRef>(mine.data(), mine.size()), AmdCoreFence::kForever, time);
        if (r.signalled && r.index < mine.size() && mine[r.index]->signaled()) ++good;
      });
    }
    std::thread signaller([&] {
      for (int i = 7; i >= 0; --i) {
        fences[static_cast<size_t>(i)]->signal(0);
        std::this_thread::yield();
      }
    });
    for (std::thread& t : waiters) t.join();
    signaller.join();
    CHECK(good == 4);
  }
}

}  // namespace

int main() {
  test_signal_and_wait();
  test_callbacks();
  test_wait_all();
  test_wait_any();
  test_threads();
  if (g_failed) {
    printf("AmdCoreFenceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreFenceTest: all passed\n");
  return 0;
}
