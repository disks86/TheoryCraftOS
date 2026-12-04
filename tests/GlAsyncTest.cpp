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

// The queue of GL command streams a worker runs (src/OpenGl/GlAsync.hpp), on the host: several threads hand streams over while one runs them, as programs and
// the kernel's worker do; and the memory a queued stream reads - the library's kept values and nothing else.
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include "OpenGl/GlAsync.hpp"
#include "Utility/ByteStream.hpp"


namespace {

int g_failed = 0, g_checks = 0;
#define CHECK(...) do { ++g_checks; if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct HostAllocator final : allocators::IAllocator {
  std::atomic<int64_t> live{0};
  void* allocate(uint64_t size) override {
    if (!size) return nullptr;
    ++live;
    return malloc(size);
  }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (!size) return nullptr;
    ++live;
    return aligned_alloc(alignment < 16 ? 16 : alignment, (size + 63) & ~uint64_t{63});
  }
  void deallocate(void* p) override {
    if (p) --live;
    free(p);
  }
};

using opengl::GlQueuedStream;
using opengl::GlStreamQueue;

UniquePointer<GlQueuedStream> stream_of(HostAllocator& a, uint64_t pid, uint32_t number) {
  UniquePointer<GlQueuedStream> s = UniquePointer<GlQueuedStream>::make(a, a);
  if (!s || !s->words.put32(number) || !s->kept.put32(~number)) abort();
  s->pid = pid;
  s->thread = pid * 10;
  s->kept_base = 0x1000;
  return s;
}
uint32_t number_of(ConstByteView words) {
  ByteReader r(words);
  return r.le32();
}

void test_kept_memory() {
  uint8_t kept[16];
  for (int i = 0; i < 16; ++i) kept[i] = static_cast<uint8_t>(i + 1);
  opengl::KeptMemory memory(0x4000, ConstByteView(kept, 16));
  uint8_t out[16] = {};
  CHECK(memory.read(0x4000, ByteView(out, 16)) && out[0] == 1 && out[15] == 16);
  CHECK(memory.read(0x400C, ByteView(out, 4)) && out[0] == 13 && out[3] == 16);
  CHECK(memory.read(0x4010, ByteView(out, 0)));                  // nothing, at the very end
  // outside the kept values: before them, past their end by a byte, far away, and an address that would wrap
  CHECK(!memory.read(0x3FFF, ByteView(out, 4)));
  CHECK(!memory.read(0x400D, ByteView(out, 4)));
  CHECK(!memory.read(0x4011, ByteView(out, 1)));
  CHECK(!memory.read(0, ByteView(out, 1)));
  CHECK(!memory.read(~uint64_t{0}, ByteView(out, 2)));
  CHECK(!memory.read(~uint64_t{0} - 0x4000 + 1, ByteView(out, 8)));
  // nothing is written or handed out
  CHECK(!memory.write(0x4000, ConstByteView(kept, 4)) && memory.allocate(4096) == 0);
  opengl::KeptMemory none(0x4000, ConstByteView());
  CHECK(!none.read(0x4000, ByteView(out, 1)) && none.read(0x4000, ByteView(out, 0)));
}

void test_order_and_discard(HostAllocator& a) {
  GlStreamQueue q(a);
  CHECK(!q.busy(8) && !q.take() && q.waiting() == 0);
  for (uint32_t i = 0; i < 3; ++i) {
    UniquePointer<GlQueuedStream> nine = stream_of(a, 9, i), eight = stream_of(a, 8, 100 + i);
    CHECK(q.push(nine) && !nine);
    if (i < 2) CHECK(q.push(eight) && !eight);
  }
  CHECK(q.busy(9) && q.busy(8) && !q.busy(7) && q.waiting() == 5);
  q.discard(9);      // the process ended: its streams go unrun
  CHECK(!q.busy(9) && q.busy(8) && q.waiting() == 2);
  UniquePointer<GlQueuedStream> s = q.take();
  CHECK(s && s->pid == 8 && number_of(s->words.view()) == 100 && s->kept_base == 0x1000 && s->thread == 80);
  s = q.take();
  CHECK(s && number_of(s->words.view()) == 101 && q.waiting() == 0);
  CHECK(q.busy(8));      // the last one taken still runs
  q.discard(8);
  CHECK(q.busy(8));      // ... and a discard does not end it
  q.done();
  CHECK(!q.busy(8) && !q.take());
  // full: the stream stays the caller's
  for (uint32_t i = 0; i < GlStreamQueue::kMost; ++i) {
    UniquePointer<GlQueuedStream> more = stream_of(a, 5, i);
    CHECK(q.push(more));
  }
  UniquePointer<GlQueuedStream> over = stream_of(a, 5, 999);
  CHECK(!q.push(over) && over && number_of(over->words.view()) == 999);
  q.discard(5);
  CHECK(q.waiting() == 0);
}

// Programs and the worker: each program hands its streams over in order (running one itself, after its others, when the queue is full), another thread of
// each asks now and then for something that waits for the program's streams, and the worker runs what it takes. Every stream runs once, in its program's order.
void test_threads(HostAllocator& a) {
  constexpr uint32_t kPrograms = 4, kStreams = 20000;
  GlStreamQueue q(a);
  std::vector<uint32_t> ran[kPrograms];
  std::mutex ran_lock[kPrograms];
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> by_worker{0}, by_programs{0}, waits{0};
  std::atomic<int> overlaps{0};
  std::atomic<int> running[kPrograms];
  for (auto& r : running) r = 0;
  const auto run = [&](uint64_t pid, uint32_t number) {
    if (running[pid - 1].fetch_add(1) != 0) ++overlaps;      // (two streams of a program at once: what busy() is there to prevent)
    {
      std::lock_guard<std::mutex> g(ran_lock[pid - 1]);
      ran[pid - 1].push_back(number);
    }
    --running[pid - 1];
  };
  std::thread worker([&] {
    while (!stop.load()) {
      UniquePointer<GlQueuedStream> s = q.take();
      if (!s) {
        std::this_thread::yield();
        continue;
      }
      opengl::KeptMemory memory(s->kept_base, s->kept.view());
      uint8_t kept[4];
      const uint32_t number = number_of(s->words.view());
      if (!memory.read(0x1000, ByteView(kept, 4)) || number_of(ConstByteView(kept, 4)) != ~number) ++overlaps;
      run(s->pid, number);
      s.reset();
      q.done();
      ++by_worker;
    }
  });
  std::vector<std::thread> programs;
  for (uint32_t p = 0; p < kPrograms; ++p)
    programs.emplace_back([&, p] {
      const uint64_t pid = p + 1;
      for (uint32_t i = 0; i < kStreams; ++i) {
        UniquePointer<GlQueuedStream> s = stream_of(a, pid, i);
        // (every so often something the program waits for: after its streams, in its own call)
        const bool waited_for = i % 97 == 96;
        if (!waited_for && q.push(s)) continue;
        while (q.busy(pid)) std::this_thread::yield();
        ++waits;
        run(pid, i);
        ++by_programs;
      }
      while (q.busy(pid)) std::this_thread::yield();
    });
  for (std::thread& t : programs) t.join();
  stop = true;
  worker.join();
  CHECK(overlaps == 0);
  CHECK(by_worker + by_programs == uint64_t{kPrograms} * kStreams && by_worker > 0 && by_programs > 0 && q.waiting() == 0);
  for (uint32_t p = 0; p < kPrograms; ++p) {
    bool in_order = ran[p].size() == kStreams;
    for (uint32_t i = 0; in_order && i < kStreams; ++i) in_order = ran[p][i] == i;
    CHECK(in_order);
  }
  printf("  %llu streams run by the worker, %llu by the programs themselves\n", static_cast<unsigned long long>(by_worker.load()), static_cast<unsigned long long>(by_programs.load()));
}

}  // namespace

int main() {
  HostAllocator a;
  test_kept_memory();
  test_order_and_discard(a);
  test_threads(a);
  CHECK(a.live == 0);
  if (g_failed) {
    printf("GlAsyncTest: %d of %d checks failed\n", g_failed, g_checks);
    return 1;
  }
  printf("GlAsyncTest: all %d checks passed\n", g_checks);
  return 0;
}
