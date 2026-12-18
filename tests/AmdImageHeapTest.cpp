// AmdImageHeap: whole pages from a range of the carve-out, the engine's address of what lies in one allocation, the lines written back, and
// several threads allocating and freeing at once.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdImageHeap.hpp"

using hardware::AmdImageHeap;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBytes = 64u << 20;
constexpr uint64_t kGpu = 0x0000008010000000ull;

struct Region {
  void* memory = aligned_alloc(4096, kBytes);
  ~Region() { free(memory); }
  uint64_t address() const { return reinterpret_cast<uintptr_t>(memory); }
};

void test_allocate() {
  Region region;
  AmdImageHeap heap(region.address(), kGpu, kBytes);
  CHECK(heap.valid() && heap.bytes() == kBytes && heap.used() == 0);
  // whole pages, page aligned
  void* a = heap.allocate(100);
  void* b = heap.allocate_aligned(5000, 256);
  CHECK(a && b && reinterpret_cast<uintptr_t>(a) % 4096 == 0 && reinterpret_cast<uintptr_t>(b) % 4096 == 0);
  CHECK(heap.used() == 4096 + 8192);
  CHECK(reinterpret_cast<uintptr_t>(b) - reinterpret_cast<uintptr_t>(a) >= 4096);   // (a's page is its own)
  memset(a, 0x5A, 100);
  memset(b, 0xA5, 5000);
  // the engine's address: inside one allocation only
  const uint8_t* pa = static_cast<const uint8_t*>(a);
  const uint8_t* pb = static_cast<const uint8_t*>(b);
  auto at = heap.gpu_address(ConstByteView(pa, 100));
  CHECK(at && *at == kGpu + (reinterpret_cast<uintptr_t>(a) - region.address()));
  at = heap.gpu_address(ConstByteView(pb + 16, 5000 - 16));
  CHECK(at && *at == kGpu + (reinterpret_cast<uintptr_t>(b) - region.address()) + 16);
  CHECK(heap.gpu_address(ConstByteView(pa, 4096)));          // (the whole page belongs to it)
  CHECK(!heap.gpu_address(ConstByteView(pa, 4097)));         // (leaves its allocation)
  CHECK(!heap.gpu_address(ConstByteView(pb, 8193)));
  uint8_t outside[16] = {};
  CHECK(!heap.gpu_address(ConstByteView(outside, sizeof outside)));
  CHECK(!heap.gpu_address(ConstByteView()));
  // refused: nothing, more than the heap, alignment above a page
  CHECK(heap.allocate(0) == nullptr && heap.allocate(kBytes + 1) == nullptr && heap.allocate_aligned(64, 8192) == nullptr);
  // freed: the range is no allocation any more, and comes back
  heap.deallocate(a);
  CHECK(heap.used() == 8192 && !heap.gpu_address(ConstByteView(pa, 100)));
  heap.deallocate(a);                       // (twice: nothing)
  heap.deallocate(outside);                 // (not the heap's: nothing)
  heap.deallocate(nullptr);
  CHECK(heap.used() == 8192);
  void* c = heap.allocate(4096);
  CHECK(c == a);
  // the lines written back (here only executed: they stay what they were)
  hardware::write_back_lines(ConstByteView(pb, 5000));
  CHECK(pb[0] == 0xA5 && pb[4999] == 0xA5);
  hardware::write_back_lines(ConstByteView());
  heap.deallocate(b);
  heap.deallocate(c);
  CHECK(heap.used() == 0);
  // full: nullptr, and room again after a free
  std::vector<void*> all;
  for (void* p = heap.allocate(1u << 20); p; p = heap.allocate(1u << 20)) all.push_back(p);
  CHECK(all.size() == kBytes >> 20 && heap.used() == kBytes);
  heap.deallocate(all[3]);
  CHECK(heap.allocate(1u << 20) == all[3]);
  for (void* p : all) heap.deallocate(p);
  CHECK(heap.used() == 0);
}

void test_bad_heaps() {
  Region region;
  CHECK(!AmdImageHeap(region.address() + 64, kGpu, kBytes - 4096).valid());
  CHECK(!AmdImageHeap(region.address(), kGpu + 64, kBytes).valid());
  CHECK(!AmdImageHeap(region.address(), kGpu, 1000).valid());
  CHECK(!AmdImageHeap(region.address(), kGpu, 0).valid());
  AmdImageHeap empty(region.address(), kGpu, 0);
  CHECK(empty.allocate(64) == nullptr && !empty.gpu_address(ConstByteView(static_cast<const uint8_t*>(region.memory), 16)));
}

// Eight threads allocate, fill, check and free at once: no two allocations overlap, and every one is found again by its address.
void test_threads() {
  Region region;
  AmdImageHeap heap(region.address(), kGpu, kBytes);
  constexpr int kThreads = 8, kRounds = 2000;
  int bad[kThreads] = {};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      std::vector<std::pair<uint8_t*, uint64_t>> mine;
      uint32_t seed = 12345u + t;
      for (int round = 0; round < kRounds; ++round) {
        seed = seed * 1103515245u + 12345u;
        if (mine.size() < 16 && (seed >> 16) % 3 != 0) {
          const uint64_t size = 1 + (seed >> 8) % (64u << 10);
          uint8_t* p = static_cast<uint8_t*>(heap.allocate(size));
          if (!p) continue;
          memset(p, t + 1, size);
          mine.push_back({p, size});
        } else if (!mine.empty()) {
          const auto [p, size] = mine.back();
          mine.pop_back();
          for (uint64_t i = 0; i < size; i += 97) bad[t] += p[i] != t + 1;
          bad[t] += !heap.gpu_address(ConstByteView(p, size));
          heap.deallocate(p);
        }
      }
      for (const auto& [p, size] : mine) {
        for (uint64_t i = 0; i < size; i += 97) bad[t] += p[i] != t + 1;
        heap.deallocate(p);
      }
    });
  }
  for (auto& th : threads) th.join();
  for (int t = 0; t < kThreads; ++t) CHECK(bad[t] == 0);
  CHECK(heap.used() == 0);
}

}  // namespace

int main() {
  test_allocate();
  test_bad_heaps();
  test_threads();
  if (g_failed) {
    printf("AmdImageHeapTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdImageHeapTest: all passed\n");
  return 0;
}
