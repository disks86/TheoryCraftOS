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

// The firmware-cached unmap of Agx.md 9.1.4 (steps 1 to 6) against a model of the firmware's side, written from the document: it serves
// the FwCtl ring when the FWCTL doorbell (0x84 << 48 on endpoint 0x21) arrives, checks the flush slot of the handoff structure (9.1.3:
// slots of 24 bytes {state, address, size} from offset 0x20, cur_slot at 0x18), checks that the pages are no longer mapped cached, and
// answers with state 2.
//
// Assumptions of this model: the slot's size field is in bytes; the firmware writes state 2 before it advances the read index unless told to
// answer late. Switches: `consume` (advance the read index), `answer` (the state written), `late` (state 2 only on the next poll).
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxCacheFlush.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxFirmwareSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxVm.hpp"

using namespace hardware;
using namespace hardware::agx;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kOas = 42;

struct NullTlb final : IAgxTlb {
  int ops = 0;
  void invalidate_all() override { ++ops; }
  void invalidate_asid(uint64_t) override { ++ops; }
  void invalidate_page(uint64_t) override { ++ops; }
  void invalidate_range(uint64_t) override { ++ops; }
  void sync() override {}
};

template <class T>
T load(const uint8_t* p) {
  T v;
  memcpy(&v, p, sizeof(T));
  return v;
}
template <class T>
void store(uint8_t* p, T v) {
  __atomic_store_n(reinterpret_cast<T*>(p), v, __ATOMIC_SEQ_CST);
}

struct Request {
  uint64_t address, slot_address, slot_size;
  uint32_t unk_8, slot;
  uint16_t pages, unk_12;
  bool was_uncached;
};

// The firmware side.
struct FirmwareModel final : IAgxFirmwareSender {
  uint8_t* handoff;
  uint8_t* fwctl_state;
  uint8_t* fwctl_ring;
  bool consume = true;
  uint64_t answer = 2;
  bool late = false;
  bool refuse_send = false;
  std::vector<Request> requests;
  std::vector<uint64_t> messages;
  // How the model checks that the range is no longer cached: a callback reading the page tables.
  bool (*uncached)(void* context, uint64_t va) = nullptr;
  void* context = nullptr;

  uint8_t* slot(uint32_t n) const { return handoff + 0x20 + n * 24; }

  Status send(uint8_t endpoint, uint64_t payload) override {
    if (refuse_send) return Status::TimedOut;
    messages.push_back((uint64_t{endpoint} << 56) | payload);
    if (endpoint != 0x21 || (payload >> 48) != 0x84 || !consume) return Status::Ok;
    uint32_t read = load<uint32_t>(fwctl_state + 0x00);
    const uint32_t write = load<uint32_t>(fwctl_state + 0x10);
    while (read != write) {
      const uint8_t* m = fwctl_ring + read * 0x14;
      Request r{load<uint64_t>(m), 0, 0, load<uint32_t>(m + 8), load<uint32_t>(m + 0xc), load<uint16_t>(m + 0x10), load<uint16_t>(m + 0x12), true};
      r.slot_address = load<uint64_t>(slot(r.slot) + 8);
      r.slot_size = load<uint64_t>(slot(r.slot) + 16);
      if (load<uint64_t>(slot(r.slot)) != 1) r.slot = 0xdead;   // the slot was not requested
      if (uncached)
        for (uint64_t page = 0; page < r.pages; ++page) r.was_uncached = r.was_uncached && uncached(context, r.address + page * 0x4000);
      requests.push_back(r);
      if (!late && r.slot != 0xdead) store<uint64_t>(slot(r.slot), answer);
      read = (read + 1) % 0x100;
    }
    store<uint32_t>(fwctl_state, read);
    return Status::Ok;
  }
};

struct Rig {
  DmaArena arena{64ull << 20};
  FakeDriverTime time;
  uint8_t* handoff_bytes = static_cast<uint8_t*>(arena.allocate_device(0x4000, 0x4000));
  uint8_t* ttb_bytes = static_cast<uint8_t*>(arena.allocate_device(AgxTtbs::kBytes, 0x4000));
  uint8_t* state = static_cast<uint8_t*>(arena.allocate_device(0x80, 0x80));
  uint8_t* ring = static_cast<uint8_t*>(arena.allocate_device(0x100 * 0x14, 0x80));
  AgxHandoff handoff{ByteView(handoff_bytes, 0x4000)};
  AgxTtbs ttbs{ByteView(ttb_bytes, AgxTtbs::kBytes)};
  AgxTxChannel fwctl{ByteView(state, 0x20), ByteView(ring, 0x100 * 0x14), AgxRingState::fwctl(), channel::kFwCtlMessageBytes, 0x100, time};
  FirmwareModel firmware;
  AgxCacheFlush flush{handoff, ttbs, fwctl, firmware, time};
  Rig() {
    memset(handoff_bytes, 0, 0x4000);
    memset(ttb_bytes, 0, AgxTtbs::kBytes);
    memset(state, 0, 0x80);
    memset(ring, 0, 0x100 * 0x14);
    firmware.handoff = handoff_bytes;
    firmware.fwctl_state = state;
    firmware.fwctl_ring = ring;
  }
  ~Rig() {
    arena.deallocate(handoff_bytes);
    arena.deallocate(ttb_bytes);
    arena.deallocate(state);
    arena.deallocate(ring);
  }
  uint64_t slot_state(uint32_t n) { return load<uint64_t>(handoff_bytes + 0x20 + n * 24); }
};

void test_message_encoding() {
  uint8_t bytes[0x14];
  memset(bytes, 0xEE, sizeof(bytes));
  AgxFwCtlMessage{0xffffffa012345000ull, 64, 0x1234}.encode(ByteView(bytes, sizeof(bytes)));
  CHECK(load<uint64_t>(bytes) == 0xffffffa012345000ull && load<uint32_t>(bytes + 8) == 0 && load<uint32_t>(bytes + 0xc) == 64 &&
        load<uint16_t>(bytes + 0x10) == 0x1234 && load<uint16_t>(bytes + 0x12) == 2);
}

void test_firmware_flush() {
  Rig rig;
  CHECK(rig.flush.flush(0, 0, 0xffffffa000004000ull, 3 * 0x4000) == Status::Ok);
  CHECK(rig.firmware.requests.size() == 1);
  const Request& r = rig.firmware.requests[0];
  CHECK(r.slot == 64 && r.address == 0xffffffa000004000ull && r.pages == 3 && r.unk_8 == 0 && r.unk_12 == 2);
  CHECK(r.slot_address == 0xffffffa000004000ull && r.slot_size == 3 * 0x4000);
  CHECK(rig.firmware.messages.size() == 1 && rig.firmware.messages[0] == ((uint64_t{0x21} << 56) | (uint64_t{0x84} << 48)));
  CHECK(rig.slot_state(64) == 0 && rig.flush.flushes() == 1);
  // Bad arguments.
  CHECK(rig.flush.flush(0, 0, 0xffffffa000004001ull, 0x4000) == Status::Invalid);
  CHECK(rig.flush.flush(0, 0, 0xffffffa000004000ull, 0) == Status::Invalid);
  CHECK(rig.flush.flush(64, 0, 0xffffffa000004000ull, 0x4000) == Status::Invalid);
}

void test_large_range_split() {
  Rig rig;
  const uint64_t pages = 0x10000 + 5;
  CHECK(rig.flush.flush(0, 0, 0xffffffa000000000ull, pages * 0x4000) == Status::Ok);
  CHECK(rig.firmware.requests.size() == 2);
  CHECK(rig.firmware.requests[0].pages == 0xFFFF && rig.firmware.requests[1].pages == 6);
  CHECK(rig.firmware.requests[1].address == 0xffffffa000000000ull + 0xFFFFull * 0x4000);
}

void test_user_context() {
  Rig rig;
  NullTlb tlb;
  const uint64_t vm_root = 0x812340000ull;
  CHECK(rig.ttbs.bind(rig.handoff, rig.time, tlb, 5, vm_root, false, 0) == Status::Ok);
  // Not running: the firmware cannot hold lines of it, nothing is sent.
  CHECK(rig.flush.flush(5, vm_root, 0x100000, 0x4000) == Status::Ok);
  CHECK(rig.firmware.requests.empty() && rig.flush.not_needed() == 1);
  // Running (cur_slot = 5) with this VM: slot 5.
  store<uint32_t>(rig.handoff_bytes + 0x18, 5);
  CHECK(rig.flush.flush(5, vm_root, 0x100000, 0x8000) == Status::Ok);
  CHECK(rig.firmware.requests.size() == 1 && rig.firmware.requests[0].slot == 5 && rig.firmware.requests[0].pages == 2);
  // Running, but the context holds another VM now.
  CHECK(rig.flush.flush(5, vm_root + 0x4000, 0x100000, 0x4000) == Status::Ok);
  CHECK(rig.firmware.requests.size() == 1 && rig.flush.not_needed() == 2);
  // The firmware holds the handoff lock for ever: TimedOut, nothing sent.
  store<uint8_t>(rig.handoff_bytes + 0x11, 1);
  store<uint32_t>(rig.handoff_bytes + 0x14, 1);
  CHECK(rig.flush.flush(5, vm_root, 0x100000, 0x4000) == Status::TimedOut);
  CHECK(rig.firmware.requests.size() == 1);
}

void test_failures() {
  {
    Rig rig;   // the slot is still busy from an earlier flush
    store<uint64_t>(rig.handoff_bytes + 0x20 + 64 * 24, 1);
    CHECK(rig.flush.flush(0, 0, 0xffffffa000000000ull, 0x4000) == Status::Io);
    CHECK(rig.firmware.messages.empty());
  }
  {
    Rig rig;   // the firmware never consumes the message
    rig.firmware.consume = false;
    CHECK(rig.flush.flush(0, 0, 0xffffffa000000000ull, 0x4000) == Status::TimedOut);
    CHECK(rig.time.total_delay_us() >= channel::kConsumeTimeoutUs);
    CHECK(rig.slot_state(64) == 1);   // left requested: the firmware may still act on it
  }
  {
    Rig rig;   // consumed, but the state stays 1
    rig.firmware.late = true;
    CHECK(rig.flush.flush(0, 0, 0xffffffa000000000ull, 0x4000) == Status::TimedOut);
    CHECK(rig.time.total_delay_us() >= AgxCacheFlush::kDoneTimeoutUs);
  }
  {
    Rig rig;   // consumed, the state goes 1 -> 2 a little later (m1n1's order)
    rig.firmware.late = true;
    rig.time.at(5'000, [&] { store<uint64_t>(rig.handoff_bytes + 0x20 + 64 * 24, 2); });
    CHECK(rig.flush.flush(0, 0, 0xffffffa000000000ull, 0x4000) == Status::Ok);
    CHECK(rig.slot_state(64) == 0);
  }
  {
    Rig rig;   // an answer other than 2
    rig.firmware.answer = 3;
    CHECK(rig.flush.flush(0, 0, 0xffffffa000000000ull, 0x4000) == Status::Io);
  }
  {
    Rig rig;   // the doorbell cannot be sent
    rig.firmware.refuse_send = true;
    CHECK(rig.flush.flush(0, 0, 0xffffffa000000000ull, 0x4000) == Status::TimedOut);
  }
}

// Step 1 and 6 through the firmware address space: cached pages are made uncached before the flush and unmapped after it.
struct SpaceFlush final : IAgxCacheFlush {
  AgxFirmwareSpace* space = nullptr;
  Status result = Status::Ok;
  std::vector<std::pair<uint64_t, uint64_t>> calls;
  bool uncached_at_call = true;
  uint32_t context = 99;
  Status flush(uint32_t ctx, uint64_t, uint64_t va, uint64_t bytes) override {
    calls.push_back({va, bytes});
    context = ctx;
    for (uint64_t offset = 0; offset < bytes; offset += 0x4000) {
      uint64_t entry = 0;
      if (space->entry_for(va + offset, &entry) && ((entry >> 2) & 7) == uat::kAttrCached) uncached_at_call = false;
      if (!space->translate(va + offset).has_value()) uncached_at_call = false;   // still mapped while flushing
    }
    return result;
  }
};

void test_firmware_space_unmap() {
  DmaArena arena{64ull << 20};
  NullTlb tlb;
  driver::DmaBuffer pagetables;
  CHECK(pagetables.allocate(arena, 0x8000, 0x4000));
  AgxFirmwareSpace space(arena, tlb, kOas);
  CHECK(space.initialize(pagetables.view(), pagetables.bus()) == Status::Ok);
  driver::DmaBuffer page;
  CHECK(page.allocate(arena, 0x8000, 0x4000));
  const uint64_t va = 0xffffffa500000000ull;   // inside the private range, not used by its heap
  SpaceFlush flush;
  flush.space = &space;
  space.set_cache_flush(&flush);
  // Uncached pages need no flush.
  CHECK(space.map(va, page.bus(), 0x8000, uat::Protection::FwSharedRw, false) == Status::Ok);
  CHECK(space.unmap(va, 0x8000) == Status::Ok && flush.calls.empty());
  // Cached pages: remapped uncached, flushed, then unmapped.
  CHECK(space.map(va, page.bus(), 0x8000, uat::Protection::FwPrivateRw, false) == Status::Ok);
  CHECK(space.unmap(va, 0x8000) == Status::Ok);
  CHECK(flush.calls.size() == 1 && flush.calls[0].first == va && flush.calls[0].second == 0x8000 && flush.uncached_at_call && flush.context == 0);
  CHECK(!space.translate(va).has_value());
  // A failed flush keeps the range mapped (uncached), and says why.
  CHECK(space.map(va, page.bus(), 0x4000, uat::Protection::GpuRoFwPrivateRw, false) == Status::Ok);
  flush.result = Status::TimedOut;
  CHECK(space.unmap(va, 0x4000) == Status::TimedOut);
  uint64_t entry = 0;
  CHECK(space.translate(va).has_value() && space.entry_for(va, &entry) && ((entry >> 2) & 7) == uat::kAttrShared);
  CHECK(((entry >> 6) & 3) == 1 && ((entry >> 53) & 1) == 1);   // the permissions are unchanged
  // Without a flush attached (the firmware stopped), cached pages go directly.
  space.set_cache_flush(nullptr);
  CHECK(space.unmap(va, 0x4000) == Status::Ok && flush.calls.size() == 2);
  space.shutdown();
}

void test_vm_unmap() {
  DmaArena arena{64ull << 20};
  NullTlb tlb;
  AgxVm vm(arena, tlb, kOas, 1);
  CHECK(vm.create(0x100000000ull, 0x140000000ull) == Status::Ok);
  driver::DmaBuffer page;
  CHECK(page.allocate(arena, 0x4000, 0x4000));
  struct VmFlush final : IAgxCacheFlush {
    std::vector<uint32_t> contexts;
    uint64_t root = 0;
    Status flush(uint32_t context, uint64_t vm_root, uint64_t, uint64_t) override {
      contexts.push_back(context);
      root = vm_root;
      return Status::Ok;
    }
  } vm_flush;
  vm.set_cache_flush(&vm_flush);
  // Unbound: no flush (binding invalidates the whole context, the firmware cannot hold lines of it).
  CHECK(vm.map(0x200000000ull, page.bus(), 0x4000, uat::Protection::GpuFwPrivateRw, false) == Status::Ok);
  CHECK(vm.unmap(0x200000000ull, 0x4000) == Status::Ok && vm_flush.contexts.empty());
  // Bound to context 7.
  vm.set_context(7);
  CHECK(vm.map(0x200000000ull, page.bus(), 0x4000, uat::Protection::GpuFwPrivateRw, false) == Status::Ok);
  CHECK(vm.unmap(0x200000000ull, 0x4000) == Status::Ok);
  CHECK(vm_flush.contexts.size() == 1 && vm_flush.contexts[0] == 7 && vm_flush.root == vm.root());
  // GPU-only bindings are never flushed.
  CHECK(vm.map(0x200000000ull, page.bus(), 0x4000, uat::Protection::GpuSharedRw, false) == Status::Ok);
  CHECK(vm.unmap(0x200000000ull, 0x4000) == Status::Ok && vm_flush.contexts.size() == 1);
  vm.set_context(0);
  vm.set_cache_flush(nullptr);
  CHECK(vm.destroy() == Status::Ok);
}

// Several threads flush at once, on the firmware's slot and on a user context's slot, while a firmware thread serves the FwCtl ring on its
// own schedule: the per-slot mutex keeps each slot's request alone, and every waiter sees its message consumed even when the firmware took
// another sender's message behind it in the same pass.
struct RealTime final : driver::ITimeSource {
  uint64_t now_us() const override {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }
  void delay_us(uint64_t us) override { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
};

struct CountingSender final : IAgxFirmwareSender {
  std::atomic<uint32_t> doorbells{0};
  Status send(uint8_t endpoint, uint64_t payload) override {
    if (endpoint == 0x21 && (payload >> 48) == 0x84) doorbells.fetch_add(1);
    return Status::Ok;
  }
};

void test_threads() {
  DmaArena arena{64ull << 20};
  RealTime time;
  NullTlb tlb;
  uint8_t* handoff_bytes = static_cast<uint8_t*>(arena.allocate_device(0x4000, 0x4000));
  uint8_t* ttb_bytes = static_cast<uint8_t*>(arena.allocate_device(AgxTtbs::kBytes, 0x4000));
  uint8_t* state = static_cast<uint8_t*>(arena.allocate_device(0x80, 0x80));
  uint8_t* ring = static_cast<uint8_t*>(arena.allocate_device(0x100 * 0x14, 0x80));
  memset(handoff_bytes, 0, 0x4000);
  memset(ttb_bytes, 0, AgxTtbs::kBytes);
  memset(state, 0, 0x80);
  memset(ring, 0, 0x100 * 0x14);
  AgxHandoff handoff{ByteView(handoff_bytes, 0x4000)};
  AgxTtbs ttbs{ByteView(ttb_bytes, AgxTtbs::kBytes)};
  AgxTxChannel fwctl{ByteView(state, 0x20), ByteView(ring, 0x100 * 0x14), AgxRingState::fwctl(), channel::kFwCtlMessageBytes, 0x100, time};
  CountingSender sender;
  AgxCacheFlush flush{handoff, ttbs, fwctl, sender, time};
  const uint64_t vm_root = 0x812340000ull;
  CHECK(ttbs.bind(handoff, time, tlb, 5, vm_root, false, 0) == Status::Ok);
  store<uint32_t>(handoff_bytes + 0x18, 5);   // the firmware runs context 5

  std::atomic<bool> stop{false};
  std::atomic<uint32_t> served{0}, bad{0};
  std::thread firmware([&] {
    uint32_t read = 0;
    while (!stop.load()) {
      const uint32_t write = __atomic_load_n(reinterpret_cast<uint32_t*>(state + 0x10), __ATOMIC_ACQUIRE);
      if (write == read) {
        std::this_thread::sleep_for(std::chrono::microseconds(50));
        continue;
      }
      // Take everything queued in one pass (the read index passes several senders' messages at once).
      while (read != write) {
        const uint8_t* m = ring + read * 0x14;
        const uint32_t slot = load<uint32_t>(m + 0xc);
        uint8_t* slot_state = handoff_bytes + 0x20 + slot * 24;
        if (slot > 64 || __atomic_load_n(reinterpret_cast<uint64_t*>(slot_state), __ATOMIC_ACQUIRE) != 1 || load<uint64_t>(slot_state + 8) != load<uint64_t>(m)) bad.fetch_add(1);
        else store<uint64_t>(slot_state, 2);
        served.fetch_add(1);
        read = (read + 1) % 0x100;
      }
      __atomic_store_n(reinterpret_cast<uint32_t*>(state), read, __ATOMIC_RELEASE);
    }
  });
  constexpr uint32_t kThreads = 4, kEach = 150;
  std::atomic<uint32_t> failures{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < kEach; ++i) {
        const uint64_t va = (t < 2 ? 0xffffffa000000000ull : 0x100000000ull) + (uint64_t{t} << 28) + uint64_t{i} * 0x4000;
        const Status status = t < 2 ? flush.flush(0, 0, va, 0x4000) : flush.flush(5, vm_root, va, 0x8000);
        if (status != Status::Ok) failures.fetch_add(1);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  stop = true;
  firmware.join();
  CHECK(failures.load() == 0 && bad.load() == 0);
  CHECK(served.load() == kThreads * kEach && flush.flushes() == kThreads * kEach && sender.doorbells.load() == kThreads * kEach);
  CHECK(load<uint64_t>(handoff_bytes + 0x20 + 64 * 24) == 0 && load<uint64_t>(handoff_bytes + 0x20 + 5 * 24) == 0);
  arena.deallocate(handoff_bytes);
  arena.deallocate(ttb_bytes);
  arena.deallocate(state);
  arena.deallocate(ring);
}

}  // namespace

int main() {
  test_message_encoding();
  test_firmware_flush();
  test_large_range_split();
  test_user_context();
  test_failures();
  test_firmware_space_unmap();
  test_vm_unmap();
  test_threads();
  if (g_failed) {
    printf("AgxCacheFlushTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxCacheFlushTest: all passed\n");
  return 0;
}
