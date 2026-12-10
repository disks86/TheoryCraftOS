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

// BlobRetirer on real threads (tests/HostThreads.cpp gives it kernel threads, mutexes and condition variables on pthreads): several threads retire blobs
// while the retirer's thread lets them go and another thread drains. Every blob is let go exactly once, never two at a time, and none is left after stop().
// Run under the address sanitizer and under ThreadSanitizer.
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <mutex>
#include <vector>
#include "Graphics/VirtGpu/BlobRetirer.hpp"
#include "Kernel/Thread.hpp"

using graphics::virtgpu::BlobRetirer;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct MallocAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment); }
  void deallocate(void* p) override { free(p); }
};

static void nap(long us) {
  timespec ts{us / 1000000, (us % 1000000) * 1000};
  nanosleep(&ts, nullptr);
}

// The pretend device: notes each blob let go, and whether two were ever let go at the same time.
struct Device {
  std::mutex lock;
  std::vector<uint32_t> seen;      // how often each resource was let go
  int inside = 0;
  bool overlapped = false;
  long work_us = 0;
  static void release(void* self, const BlobRetirer::Blob& blob) {
    Device* d = static_cast<Device*>(self);
    {
      std::lock_guard<std::mutex> g(d->lock);
      if (++d->inside > 1) d->overlapped = true;
      if (blob.resource < d->seen.size()) ++d->seen[blob.resource];
    }
    if (d->work_us) nap(d->work_us);
    std::lock_guard<std::mutex> g(d->lock);
    --d->inside;
  }
  bool each_once() {
    std::lock_guard<std::mutex> g(lock);
    for (uint32_t n : seen) if (n != 1) return false;
    return true;
  }
};

struct Producer {
  BlobRetirer* retirer;
  Device* device;
  uint32_t first, count;
  uint32_t refused = 0;
};

static void produce(void* arg) {
  Producer* p = static_cast<Producer*>(arg);
  for (uint32_t i = 0; i < p->count; ++i) {
    BlobRetirer::Blob blob;
    blob.resource = p->first + i;
    blob.bytes = 4096;
    if (!p->retirer->retire(blob)) {      // (not taken: the caller lets it go itself, as Buffer::release does)
      ++p->refused;
      Device::release(p->device, blob);
    }
    if (i % 64 == 0) kernel::yield();
  }
}

static void drainer(void* arg) {
  BlobRetirer* r = static_cast<BlobRetirer*>(arg);
  for (int i = 0; i < 20; ++i) {
    r->drain();
    nap(500);
  }
}

// Without a thread nothing is taken; with one, blobs go in the order they came, one at a time, paced.
static void test_basics() {
  MallocAllocator a;
  Device d;
  d.seen.assign(8, 0);
  BlobRetirer r(a, &Device::release, &d, 20000);
  BlobRetirer::Blob b;
  CHECK(!r.retire(b));      // (not started)
  CHECK(r.pending() == 0);
  CHECK(r.start());
  CHECK(r.start());         // (again: the same thread)
  for (uint32_t i = 0; i < 8; ++i) {
    b.resource = i;
    CHECK(r.retire(b));
  }
  // (20 ms between two: after 50 ms some are still listed)
  nap(50000);
  CHECK(r.released() >= 1 && r.released() < 8);
  r.drain();
  CHECK(r.pending() == 0 && r.released() == 8 && d.each_once() && !d.overlapped);
  r.stop();
  CHECK(!r.retire(b));      // (stopped)
  CHECK(r.start());         // and started again
  b.resource = 100;         // (outside `seen`: only counted)
  CHECK(r.retire(b));
  r.stop();                 // (what is listed goes at stop)
  CHECK(r.released() == 9 && r.pending() == 0);
}

// A device that says it is quiet is not kept waiting for the pause: the next blob goes after kQuietUs.
static void test_quiet() {
  MallocAllocator a;
  Device d;
  d.seen.assign(6, 0);
  BlobRetirer r(a, &Device::release, &d, 60000000, [](void*) -> uint64_t { return BlobRetirer::kQuietUs; });      // (a minute between two, were it busy)
  CHECK(r.start());
  BlobRetirer::Blob b;
  for (uint32_t i = 0; i < 6; ++i) {
    b.resource = i;
    CHECK(r.retire(b));
  }
  for (int waited = 0; waited < 5000 && r.released() < 6; ++waited) nap(1000);
  CHECK(r.released() == 6 && d.each_once() && !d.overlapped);
  r.stop();
  // and one that is never quiet waits the pause out: the second of two is still listed after half a second
  Device busy;
  busy.seen.assign(2, 0);
  BlobRetirer slow(a, &Device::release, &busy, 60000000, [](void*) -> uint64_t { return 0; });
  CHECK(slow.start());
  for (uint32_t i = 0; i < 2; ++i) {
    b.resource = i;
    CHECK(slow.retire(b));
  }
  nap(500000);
  CHECK(slow.released() == 1 && slow.pending() == 1);
  slow.stop();
  CHECK(slow.released() == 2 && busy.each_once());
}

// A long list is let go without pauses (the window must not fill up behind the thread).
static void test_hurry() {
  MallocAllocator a;
  Device d;
  const uint32_t n = uint32_t(BlobRetirer::kHurryCount) + 200;
  d.seen.assign(n, 0);
  BlobRetirer r(a, &Device::release, &d, 1000000);      // (a second between two: only the hurry gets through the list in time)
  CHECK(r.start());
  BlobRetirer::Blob b;
  b.bytes = 4096;
  for (uint32_t i = 0; i < n; ++i) {
    b.resource = i;
    CHECK(r.retire(b));
  }
  for (int waited = 0; waited < 2000 && r.pending() >= BlobRetirer::kHurryCount; ++waited) nap(1000);
  CHECK(r.pending() < BlobRetirer::kHurryCount);
  // (by bytes too: one blob of the whole limit)
  b.resource = 0xFFFFFFFFu;
  b.bytes = BlobRetirer::kHurryBytes;
  CHECK(r.retire(b));
  r.stop();
  CHECK(r.pending() == 0 && r.released() == n + 1 && d.each_once() && !d.overlapped);
}

// Four threads retire, one drains, the retirer's thread works: every blob once, never two at a time.
static void test_threads() {
  MallocAllocator a;
  Device d;
  constexpr uint32_t kThreads = 4, kEach = 2000;
  d.seen.assign(kThreads * kEach, 0);
  d.work_us = 20;
  BlobRetirer r(a, &Device::release, &d, 0);
  CHECK(r.start());
  Producer producers[kThreads];
  kernel::Thread* threads[kThreads + 1];
  for (uint32_t i = 0; i < kThreads; ++i) {
    producers[i] = Producer{&r, &d, i * kEach, kEach};
    threads[i] = kernel::spawn(produce, &producers[i], "producer");
    CHECK(threads[i] != nullptr);
  }
  threads[kThreads] = kernel::spawn(drainer, &r, "drainer");
  CHECK(threads[kThreads] != nullptr);
  for (kernel::Thread* t : threads) if (t) CHECK(kernel::join(t));
  r.stop();
  uint32_t refused = 0;
  for (const Producer& p : producers) refused += p.refused;
  CHECK(refused == 0);
  CHECK(r.pending() == 0 && r.released() == kThreads * kEach);
  CHECK(d.each_once());
  // (the retirer never lets two go at once; a refused blob is let go by its producer, alongside: there were none)
  CHECK(!d.overlapped);
}

int main() {
  test_basics();
  test_quiet();
  test_hurry();
  test_threads();
  if (g_failed) {
    printf("BlobRetirerTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("BlobRetirerTest: ok\n");
  return 0;
}
