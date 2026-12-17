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


// Host-side tests for the cache-conscious container layouts: the open-addressing Dictionary (model comparison under churn, deleted
// slots, colliding hashes, string keys, removal while walking, pointer stability rules, value lifetimes, running out of memory), the
// power-of-two Queue ring, and over-aligned element types in every container and smart pointer.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <random>
#include <string>
#include <vector>
#include "ObjectContainer/BinaryTree.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/LinkedList.hpp"
#include "ObjectContainer/List.hpp"
#include "ObjectContainer/Queue.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

void bounds_violation(const char*, uint64_t, uint64_t) { abort(); }

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

// malloc-backed allocator that honours alignment the way the kernel's does (allocate(): the size's natural alignment up to 64;
// allocate_aligned(): exactly what is asked), counts live allocations and can be told to fail after N more.
struct TestAllocator final : allocators::IAllocator {
  int64_t live = 0;
  int64_t fail_after = -1;
  uint64_t aligned_calls = 0;
  void* get(uint64_t size, uint64_t alignment) {
    if (size == 0 || fail_after == 0) return nullptr;
    if (fail_after > 0) --fail_after;
    ++live;
    return aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
  }
  void* allocate(uint64_t size) override {
    uint64_t natural = 1;
    while (natural < 64 && size % (natural * 2) == 0) natural *= 2;
    return get(size, natural < sizeof(void*) ? sizeof(void*) : natural);
  }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    ++aligned_calls;
    return get(size, alignment < sizeof(void*) ? sizeof(void*) : alignment);
  }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static int g_alive = 0;
struct Counted {
  uint64_t value = 0;
  Counted() { ++g_alive; }
  explicit Counted(uint64_t v) : value(v) { ++g_alive; }
  Counted(const Counted& o) : value(o.value) { ++g_alive; }
  Counted(Counted&& o) : value(o.value) { ++g_alive; }
  Counted& operator=(const Counted& o) { value = o.value; return *this; }
  ~Counted() { --g_alive; }
};

struct alignas(kCacheLineSeparation) PerCore {  // a slot that must not share a line with another core's
  uint64_t counter = 0;
  PerCore() = default;
  explicit PerCore(uint64_t c) : counter(c) {}
  bool operator<(const PerCore& o) const { return counter < o.counter; }
};
static bool aligned(const void* p, uint64_t a) { return reinterpret_cast<uintptr_t>(p) % a == 0; }

struct CollidingHash {  // every key in one of four probe chains
  uint64_t operator()(uint64_t k) const { return (k & 3) * 0x9E3779B97F4A7C15ull; }
};

static void dictionary_against_model(uint32_t seed, uint64_t key_range, uint64_t operations) {
  TestAllocator alloc;
  {
    Dictionary<uint64_t, uint64_t> d(alloc);
    std::map<uint64_t, uint64_t> model;
    std::mt19937_64 rng(seed);
    for (uint64_t i = 0; i < operations; ++i) {
      const uint64_t key = rng() % key_range, op = rng() % 10;
      if (op < 5) {
        CHECK(d.put(key, i));
        model[key] = i;
      } else if (op < 8) {
        CHECK(d.remove(key) == (model.erase(key) == 1));
      } else {
        const uint64_t* v = d.find(key);
        auto it = model.find(key);
        CHECK((v != nullptr) == (it != model.end()));
        if (v && it != model.end()) CHECK(*v == it->second);
      }
      CHECK(d.count() == model.size());
      CHECK(d.capacity() == 0 || (d.capacity() & (d.capacity() - 1)) == 0);
    }
    uint64_t seen = 0;
    for (const auto& kv : d) {
      ++seen;
      auto it = model.find(kv.key);
      CHECK(it != model.end() && it->second == kv.value);
    }
    CHECK(seen == model.size());
  }
  CHECK(alloc.live == 0);
}

static void dictionary_tests() {
  dictionary_against_model(1, 64, 20000);       // small key space: heavy churn through deleted slots, rebuilds at the same size
  dictionary_against_model(2, 100000, 50000);   // mostly growth
  dictionary_against_model(3, 3000, 100000);

  TestAllocator alloc;
  {  // empty dictionary
    Dictionary<uint64_t, uint64_t> d(alloc);
    CHECK(d.count() == 0 && d.capacity() == 0 && !d.find(1) && !d.remove(1) && !d.contains(1));
    CHECK(d.begin() == d.end());
    d.clear();
    CHECK(alloc.live == 0);  // nothing allocated until the first put
  }
  {  // one allocation for the whole table, whatever the size
    Dictionary<uint64_t, uint64_t> d(alloc);
    for (uint64_t i = 0; i < 5000; ++i) CHECK(d.put(i, i * 3));
    CHECK(alloc.live == 1);
    CHECK(d.count() == 5000 && d.capacity() >= 5000 * 8 / 7);
  }
  CHECK(alloc.live == 0);
  {  // put of an existing key keeps the entry where it is; removing others moves nothing
    Dictionary<uint64_t, uint64_t> d(alloc);
    for (uint64_t i = 0; i < 100; ++i) CHECK(d.put(i, i));
    uint64_t* p = d.find(50);
    CHECK(p && *p == 50);
    CHECK(d.put(50, 500));
    CHECK(d.find(50) == p && *p == 500);
    for (uint64_t i = 0; i < 100; i += 2) CHECK(d.remove(i == 50 ? 51 : i));
    CHECK(d.find(50) == p && *p == 500);
  }
  {  // reserve: no growth (and so no moves) up to the reserved count
    Dictionary<uint64_t, uint64_t> d(alloc);
    CHECK(d.reserve(1000));
    const uint64_t capacity = d.capacity();
    CHECK(d.put(7, 7));
    uint64_t* p = d.find(7);
    for (uint64_t i = 100; i < 1099; ++i) CHECK(d.put(i, i));
    CHECK(d.capacity() == capacity && d.find(7) == p);
    CHECK(d.reserve(10));  // smaller: nothing to do
    CHECK(d.capacity() == capacity);
  }
  {  // colliding hashes: long probe chains across groups, deleted slots in the middle of chains
    Dictionary<uint64_t, uint64_t, CollidingHash> d(alloc);
    for (uint64_t i = 0; i < 400; ++i) CHECK(d.put(i, i + 1));
    for (uint64_t i = 0; i < 400; i += 3) CHECK(d.remove(i));
    for (uint64_t i = 0; i < 400; ++i) {
      const uint64_t* v = d.find(i);
      CHECK((v != nullptr) == (i % 3 != 0));
      if (v) CHECK(*v == i + 1);
    }
    for (uint64_t i = 0; i < 400; i += 3) CHECK(d.put(i, 7));  // refill the deleted slots
    CHECK(d.count() == 400);
    for (uint64_t i = 0; i < 400; i += 3) CHECK(d.find(i) && *d.find(i) == 7);
  }
  {  // the same few keys put and removed many times: deleted slots must be reclaimed, not grow the table without end
    Dictionary<uint64_t, uint64_t> d(alloc);
    for (uint64_t round = 0; round < 100000; ++round) {
      CHECK(d.put(round, round));
      CHECK(d.remove(round));
    }
    CHECK(d.count() == 0 && d.capacity() <= 64);
  }
  {  // string keys compared by text
    Dictionary<const char*, int> d(alloc);
    char a[] = "alpha", b[] = "alpha";
    CHECK(d.put(a, 1));
    CHECK(d.find(b) && *d.find(b) == 1);
    CHECK(d.put(b, 2));
    CHECK(d.count() == 1 && *d.find("alpha") == 2);
    CHECK(!d.find("beta"));
  }
  {  // removing the entry a walk is on is safe, and the walk sees every other entry once
    Dictionary<uint64_t, uint64_t> d(alloc);
    for (uint64_t i = 0; i < 300; ++i) CHECK(d.put(i, i));
    ObjectCursor c;
    uint64_t visited = 0;
    std::vector<uint64_t> keys;
    for (bool more = d.first(&c); more; more = d.next(&c)) {
      ++visited;
      const uint64_t k = d.element(c)->key;
      if (k % 2) {
        CHECK(d.remove(k));
      } else {
        keys.push_back(k);
      }
    }
    CHECK(visited == 300 && d.count() == 150 && keys.size() == 150);
  }
  {  // value lifetimes: every constructed value is destroyed (growth, overwrite, remove, clear, destruction)
    {
      Dictionary<uint64_t, Counted> d(alloc);
      for (uint64_t i = 0; i < 1000; ++i) CHECK(d.put(i, Counted(i)));
      CHECK(g_alive == 1000);
      CHECK(d.put(5, Counted(55)));
      CHECK(g_alive == 1000 && d.find(5)->value == 55);
      for (uint64_t i = 0; i < 500; ++i) CHECK(d.remove(i));
      CHECK(g_alive == 500);
      d.clear();
      CHECK(g_alive == 0 && d.count() == 0 && !d.find(700));
      for (uint64_t i = 0; i < 100; ++i) CHECK(d.put(i, Counted(i)));
      CHECK(g_alive == 100);
    }
    CHECK(g_alive == 0);
  }
  {  // out of memory: the first put fails cleanly; a full table that cannot grow still fills its free slots, then fails
    Dictionary<uint64_t, uint64_t> d(alloc);
    alloc.fail_after = 0;
    CHECK(!d.put(1, 1));
    CHECK(d.count() == 0 && !d.find(1));
    alloc.fail_after = 1;
    uint64_t stored = 0;
    for (uint64_t i = 0; i < 100; ++i) stored += d.put(i, i);
    CHECK(stored == 16 && d.count() == 16 && d.capacity() == 16);  // the one table: every slot used once it could not grow
    for (uint64_t i = 0; i < 100; ++i) CHECK((d.find(i) != nullptr) == (i < 16));
    alloc.fail_after = -1;
    CHECK(d.put(200, 200));  // memory again: it grows
    CHECK(d.count() == 17 && d.capacity() > 16);
    for (uint64_t i = 0; i < 16; ++i) CHECK(d.find(i) && *d.find(i) == i);
  }
  CHECK(alloc.live == 0);
}

static void queue_tests() {
  TestAllocator alloc;
  {
    Queue<uint64_t> q(alloc);
    CHECK(!q.dequeue());
    // Wrap around the ring many times at several fill levels, growing while wrapped.
    uint64_t next_in = 0, next_out = 0;
    std::mt19937_64 rng(9);
    for (int i = 0; i < 200000; ++i) {
      if (rng() % 3 != 0 || q.count() == 0) {
        CHECK(q.enqueue(next_in++));
      } else {
        uint64_t out = ~0ull;
        CHECK(q.dequeue(&out) && out == next_out++);
      }
      CHECK(q.count() == next_in - next_out);
    }
    uint64_t expect = next_out;
    for (uint64_t v : q) CHECK(v == expect++);
    CHECK(expect == next_in);
  }
  {
    Queue<uint64_t> q(alloc);
    CHECK(q.reserve(100));  // rounded up to a power of two: 100 more fit without a move
    for (uint64_t i = 0; i < 3; ++i) CHECK(q.enqueue(i) && q.dequeue());
    for (uint64_t i = 0; i < 128; ++i) CHECK(q.enqueue(i));
    const uint64_t* front = q.front();
    CHECK(front && *front == 0);
    CHECK(alloc.live == 1);
    CHECK(q.enqueue(128));  // the 129th grows the ring
    CHECK(alloc.live == 1 && *q.front() == 0 && *q.back() == 128);
    CHECK(!q.reserve(uint64_t{1} << 63));  // too large: refused, not wrapped
    CHECK(q.count() == 129);
  }
  {
    Queue<Counted> q(alloc);
    for (uint64_t i = 0; i < 50; ++i) CHECK(q.enqueue(Counted(i)));
    for (uint64_t i = 0; i < 20; ++i) CHECK(q.dequeue());
    for (uint64_t i = 0; i < 50; ++i) CHECK(q.enqueue(Counted(i)));
    CHECK(g_alive == 80);
    q.clear();
    CHECK(g_alive == 0);
  }
  CHECK(alloc.live == 0);
}

static void over_aligned_tests() {
  TestAllocator alloc;
  static_assert(alignof(PerCore) == kCacheLineSeparation);
  {
    List<PerCore> list(alloc);
    for (uint64_t i = 0; i < 50; ++i) CHECK(list.push_back(PerCore(i)));
    for (uint64_t i = 0; i < 50; ++i) CHECK(aligned(&list[i], kCacheLineSeparation) && list[i].counter == i);
  }
  {
    Hive<PerCore> hive(alloc);
    std::vector<PerCore*> all;
    for (uint64_t i = 0; i < 300; ++i) {
      PerCore* p = hive.emplace(i);
      CHECK(p && aligned(p, kCacheLineSeparation));
      all.push_back(p);
    }
    for (uint64_t i = 0; i < 300; i += 2) CHECK(hive.erase(all[i]));
    for (uint64_t i = 1; i < 300; i += 2) CHECK(all[i]->counter == i && hive.contains(all[i]));
    for (uint64_t i = 0; i < 100; ++i) CHECK(aligned(hive.emplace(i), kCacheLineSeparation));
  }
  {
    Queue<PerCore> q(alloc);
    for (uint64_t i = 0; i < 20; ++i) CHECK(q.enqueue(PerCore(i)));
    CHECK(aligned(q.front(), kCacheLineSeparation) && aligned(q.back(), kCacheLineSeparation));
  }
  {
    Dictionary<uint64_t, PerCore> d(alloc);
    for (uint64_t i = 0; i < 100; ++i) CHECK(d.put(i, PerCore(i)));
    for (uint64_t i = 0; i < 100; ++i) CHECK(d.find(i) && aligned(d.find(i), kCacheLineSeparation) && d.find(i)->counter == i);
  }
  {
    LinkedList<PerCore> l(alloc);
    for (uint64_t i = 0; i < 10; ++i) CHECK(l.push_back(PerCore(i)));
    for (const PerCore& p : l) CHECK(aligned(&p, kCacheLineSeparation));
  }
  {
    BinaryTree<PerCore> t(alloc);
    for (uint64_t i = 0; i < 10; ++i) CHECK(t.insert(PerCore(i)) == BinaryTree<PerCore>::InsertResult::Inserted);
    for (const PerCore& p : t) CHECK(aligned(&p, kCacheLineSeparation));
  }
  {
    auto u = UniquePointer<PerCore>::make(alloc, 5);
    CHECK(u && aligned(u.get(), kCacheLineSeparation) && u->counter == 5);
    auto s = SharedPointer<PerCore>::make(alloc, 6);
    CHECK(s && aligned(s.get(), kCacheLineSeparation) && s->counter == 6);
  }
  CHECK(alloc.aligned_calls > 0);
  {  // ordinary types still use plain allocate()
    TestAllocator plain;
    List<uint64_t> list(plain);
    for (uint64_t i = 0; i < 100; ++i) CHECK(list.push_back(i));
    auto u = UniquePointer<uint64_t>::make(plain, 1);
    CHECK(plain.aligned_calls == 0);
  }
  CHECK(alloc.live == 0);
}

static void list_swap_tests() {
  TestAllocator a, other;
  List<uint64_t> x(a), y(a), z(other);
  for (uint64_t i = 0; i < 5; ++i) CHECK(x.push_back(i));
  CHECK(x.swap(y) && x.empty() && y.count() == 5 && y[4] == 4 && x.push_back(9) && x[0] == 9 && y.count() == 5);
  y.shrink_to_fit();
  CHECK(y.capacity() == 5 && y[0] == 0 && y[4] == 4 && y.push_back(5) && y.count() == 6);
  y.remove_at(5);
  z.shrink_to_fit();
  CHECK(z.empty() && z.capacity() == 0);
  List<List<uint64_t>*> none(a);
  none.shrink_to_fit();
  List<UniquePointer<uint64_t>> owned(a);   // (elements that can only be moved)
  for (uint64_t i = 0; i < 5; ++i) CHECK(owned.push_back(UniquePointer<uint64_t>::make(a, i)));
  owned.shrink_to_fit();
  CHECK(owned.count() == 5 && owned.capacity() == 5 && *owned[4] == 4);
  CHECK(!y.swap(z) && y.count() == 5 && z.empty());   // (their memory is not the same allocator's)
}

int main() {
  list_swap_tests();
  dictionary_tests();
  queue_tests();
  over_aligned_tests();
  if (g_failed) {
    printf("ContainerTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("ContainerTest: all passed\n");
  return 0;
}
