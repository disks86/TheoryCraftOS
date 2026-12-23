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

// AGX channels and event stamps (Agx.md 6.3, 10.9, 10.12): the send path with its full-ring wait, the consumption wait with its three
// phases (busy for 10 ms, every 5 ms, 1000 ms limit), both state layouts, wrap-around, the receive path with a corrupt firmware index,
// the firmware endpoint messages, and the 128 event slots with their reuse order and wrapping value comparisons. A firmware thread drains
// a ring that four threads send on.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <mutex>
#include <set>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxEvent.hpp"

using namespace hardware;
using namespace hardware::agx;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

uint32_t load32(ByteView view, uint64_t offset) {
  uint32_t value;
  memcpy(&value, view.data() + offset, 4);
  return value;
}
void store32(ByteView view, uint64_t offset, uint32_t value) { memcpy(view.data() + offset, &value, 4); }

struct Ring {
  driver::DmaBuffer state, ring;
  Ring(DmaArena& arena, uint32_t state_bytes, uint64_t ring_bytes) {
    if (!state.allocate(arena, state_bytes, 64) || !ring.allocate(arena, ring_bytes, 64)) abort();
  }
};

void test_messages() {
  using namespace fwmsg;
  CHECK(init(0xffffffa000001230ull) == ((0x81ull << 48) | 0xfa000001230ull));   // the address cut to 44 bits
  CHECK(doorbell(kDoorbellKickFirmware) == ((0x83ull << 48) | 0x10));
  CHECK(doorbell(kDoorbellDeviceControl) == ((0x83ull << 48) | 0x11));
  CHECK(fwctl() == (0x84ull << 48));
  CHECK(type_of(0x42ull << 48) == kRxDoorbell);
  CHECK(pipe_doorbell(0, 0) == 0 && pipe_doorbell(1, 0) == 1 && pipe_doorbell(2, 3) == 0xe && pipe_doorbell(0, 3) == 0xc);
}

void test_send() {
  DmaArena arena;
  FakeDriverTime time;
  Ring r(arena, channel::kStateBytes, 4 * 0x30);
  AgxTxChannel tx(r.state.view(), r.ring.view(), AgxRingState::channel(), 0x30, 4, time);
  CHECK(tx.valid());
  {
    AgxTxChannel short_ring(r.state.view(), r.ring.view().first(3 * 0x30), AgxRingState::channel(), 0x30, 4, time);
    CHECK(!short_ring.valid());
    AgxTxChannel short_state(r.state.view().first(0x20), r.ring.view(), AgxRingState::channel(), 0x30, 4, time);
    CHECK(!short_state.valid());
    uint32_t w = 0;
    CHECK(short_ring.send(ConstByteView(), &w) == Status::Invalid);
  }
  uint8_t big[0x31] = {};
  uint32_t w = 0;
  CHECK(tx.send(ConstByteView(big, sizeof big), &w) == Status::Invalid);

  // A shorter message: the rest of the slot is zeroed; the index after it is published at 0x20.
  r.ring.view().fill(0xEE);
  const uint8_t message[5] = {1, 2, 3, 4, 5};
  CHECK(tx.send(ConstByteView(message, 5), &w) == Status::Ok);
  CHECK(w == 1 && load32(r.state.view(), 0x20) == 1 && load32(r.state.view(), 0) == 0);
  CHECK(memcmp(r.ring.view().data(), message, 5) == 0);
  bool zero = true;
  for (uint64_t i = 5; i < 0x30; ++i) zero &= r.ring.view()[i] == 0;
  CHECK(zero && r.ring.view()[0x30] == 0xEE);
  CHECK(time.delay_count() == 0);
  CHECK(tx.send(ConstByteView(message, 5), &w) == Status::Ok && w == 2);
  CHECK(tx.send(ConstByteView(message, 5), &w) == Status::Ok && w == 3);
  // Full: one slot always stays empty. The firmware never reads: 1000 ms in 8 ms steps, then TimedOut.
  CHECK(tx.send(ConstByteView(message, 5), &w) == Status::TimedOut);
  CHECK(time.total_delay_us() >= 1'000'000 && time.total_delay_us() < 1'000'000 + 8'000);
  CHECK(time.total_delay_us() % 8000 == 0);
  CHECK(load32(r.state.view(), 0x20) == 3);   // nothing was queued

  // The firmware reads two messages after 20 ms: the send goes through, wrapping to index 0.
  const uint64_t before = time.total_delay_us();
  time.at(20'000, [&] { store32(r.state.view(), 0, 2); });
  const uint8_t last[1] = {0x77};
  CHECK(tx.send(ConstByteView(last, 1), &w) == Status::Ok && w == 0);
  CHECK(time.total_delay_us() - before == 24'000);
  CHECK(r.ring.view()[3 * 0x30] == 0x77);
  CHECK(tx.send(ConstByteView(last, 1), &w) == Status::Ok && w == 1);
  CHECK(r.ring.view()[0] == 0x77);
}

void test_consume_wait() {
  DmaArena arena;
  // Consumed after 3 ms: the busy phase, in short spins.
  {
    FakeDriverTime time;
    Ring r(arena, channel::kStateBytes, 16 * 0x30);
    AgxTxChannel tx(r.state.view(), r.ring.view(), AgxRingState::channel(), 0x30, 16, time);
    uint32_t w = 0;
    CHECK(tx.send(ConstByteView(), &w) == Status::Ok);
    time.at(3'000, [&] { store32(r.state.view(), 0, 1); });
    CHECK(tx.wait_consumed(w) == Status::Ok);
    CHECK(time.total_delay_us() == 3'000 && time.delay_count() == 300);
  }
  // Consumed after 52 ms: 10 ms of spins, then 5 ms sleeps.
  {
    FakeDriverTime time;
    Ring r(arena, channel::kStateBytes, 16 * 0x30);
    AgxTxChannel tx(r.state.view(), r.ring.view(), AgxRingState::channel(), 0x30, 16, time);
    uint32_t w = 0;
    CHECK(tx.send(ConstByteView(), &w) == Status::Ok);
    time.at(52'000, [&] { store32(r.state.view(), 0, 1); });
    CHECK(tx.wait_consumed(w) == Status::Ok);
    CHECK(time.total_delay_us() == 55'000 && time.delay_count() == 1000 + 9);
  }
  // Never consumed: TimedOut after 1000 ms.
  {
    FakeDriverTime time;
    Ring r(arena, channel::kStateBytes, 16 * 0x30);
    AgxTxChannel tx(r.state.view(), r.ring.view(), AgxRingState::channel(), 0x30, 16, time);
    uint32_t w = 0;
    CHECK(tx.send(ConstByteView(), &w) == Status::Ok);
    CHECK(tx.wait_consumed(w) == Status::TimedOut);
    CHECK(time.total_delay_us() >= 1'000'000 && time.total_delay_us() <= 1'005'000);
  }
  // Another sender queued behind ours and the firmware took both: ours counts as consumed although the read index went past it.
  {
    FakeDriverTime time;
    Ring r(arena, channel::kStateBytes, 16 * 0x30);
    AgxTxChannel tx(r.state.view(), r.ring.view(), AgxRingState::channel(), 0x30, 16, time);
    store32(r.state.view(), 0, 14);   // start near the end of the ring, so the indices wrap
    store32(r.state.view(), 0x20, 14);
    uint32_t first = 0, second = 0, third = 0;
    CHECK(tx.send(ConstByteView(), &first) == Status::Ok && tx.send(ConstByteView(), &second) == Status::Ok && tx.send(ConstByteView(), &third) == Status::Ok);
    CHECK(first == 15 && second == 0 && third == 1);
    CHECK(!tx.consumed(first) && !tx.consumed(second) && !tx.consumed(third));
    store32(r.state.view(), 0, 0);   // the firmware took the first two
    CHECK(tx.consumed(first) && tx.consumed(second) && !tx.consumed(third));
    CHECK(tx.wait_consumed(first) == Status::Ok && time.delay_count() == 0);
    store32(r.state.view(), 0, 1);
    CHECK(tx.consumed(third) && tx.wait_consumed(third) == Status::Ok);
    CHECK(tx.wait_consumed(16) == Status::Invalid);   // not an index of this ring
  }
  // FwCtl's state: read at 0, write at 0x10, 0x14-byte messages.
  {
    FakeDriverTime time;
    Ring r(arena, channel::kFwCtlStateBytes, channel::kFwCtlMessages * channel::kFwCtlMessageBytes);
    AgxTxChannel tx(r.state.view(), r.ring.view(), AgxRingState::fwctl(), channel::kFwCtlMessageBytes, channel::kFwCtlMessages, time);
    CHECK(tx.valid());
    uint8_t message[0x14] = {};
    message[0x12] = 2;
    uint32_t w = 0;
    CHECK(tx.send(ConstByteView(message, sizeof message), &w) == Status::Ok);
    CHECK(load32(r.state.view(), 0x10) == 1 && r.ring.view()[0x12] == 2);
    store32(r.state.view(), 0, 1);
    CHECK(tx.wait_consumed(w) == Status::Ok && time.delay_count() == 0);
  }
}

void test_receive() {
  DmaArena arena;
  Ring r(arena, channel::kStateBytes, 4 * channel::kEventMessageBytes);
  AgxRxChannel rx(r.state.view(), r.ring.view(), channel::kEventMessageBytes, 4);
  CHECK(rx.valid());
  uint8_t out[channel::kEventMessageBytes];
  CHECK(rx.receive(ByteView(out, sizeof out)) == AgxRxChannel::Receive::Empty);
  CHECK(rx.receive(ByteView(out, 4)) == AgxRxChannel::Receive::Corrupt);   // too small to hold a message
  // The firmware writes three messages, wrapping later.
  for (uint32_t i = 0; i < 3; ++i) store32(r.ring.view(), i * channel::kEventMessageBytes, 0x100 + i);
  store32(r.state.view(), 0x20, 3);
  for (uint32_t i = 0; i < 3; ++i) {
    CHECK(rx.receive(ByteView(out, sizeof out)) == AgxRxChannel::Receive::Message);
    CHECK(load32(ByteView(out, sizeof out), 0) == 0x100 + i);
    CHECK(load32(r.state.view(), 0) == i + 1);   // published after each message
  }
  CHECK(rx.receive(ByteView(out, sizeof out)) == AgxRxChannel::Receive::Empty);
  store32(r.ring.view(), 3 * channel::kEventMessageBytes, 0x200);
  store32(r.ring.view(), 0, 0x201);
  store32(r.state.view(), 0x20, 1);
  CHECK(rx.receive(ByteView(out, sizeof out)) == AgxRxChannel::Receive::Message && load32(ByteView(out, sizeof out), 0) == 0x200);
  CHECK(rx.receive(ByteView(out, sizeof out)) == AgxRxChannel::Receive::Message && load32(ByteView(out, sizeof out), 0) == 0x201);
  CHECK(load32(r.state.view(), 0) == 1);
  // A write index outside the ring is not followed.
  store32(r.state.view(), 0x20, 4);
  CHECK(rx.receive(ByteView(out, sizeof out)) == AgxRxChannel::Receive::Corrupt);
  CHECK(load32(r.state.view(), 0) == 1 && rx.read_index() == 1);
  store32(r.state.view(), 0x20, 0xFFFFFFFF);
  CHECK(rx.receive(ByteView(out, sizeof out)) == AgxRxChannel::Receive::Corrupt);
}

// Real time for the threaded test: the firmware thread runs in real time too.
struct RealTime final : driver::ITimeSource {
  uint64_t now_us() const override {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }
  void delay_us(uint64_t us) override { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
};

void test_threads() {
  DmaArena arena;
  RealTime time;
  constexpr uint32_t kCount = 64, kSize = 0x30, kThreads = 4, kEach = 300;
  Ring r(arena, channel::kStateBytes, kCount * kSize);
  AgxTxChannel tx(r.state.view(), r.ring.view(), AgxRingState::channel(), kSize, kCount, time);
  std::atomic<bool> stop{false};
  std::vector<uint32_t> received;
  std::thread firmware([&] {
    uint32_t read = 0;
    uint32_t* read_ptr = reinterpret_cast<uint32_t*>(r.state.view().data());
    uint32_t* write_ptr = reinterpret_cast<uint32_t*>(r.state.view().data() + 0x20);
    for (;;) {
      const uint32_t write = __atomic_load_n(write_ptr, __ATOMIC_ACQUIRE);
      if (write == read) {
        if (stop.load() && received.size() == kThreads * kEach) break;
        std::this_thread::yield();
        continue;
      }
      received.push_back(load32(r.ring.view(), uint64_t{read} * kSize));
      read = (read + 1) % kCount;
      __atomic_store_n(read_ptr, read, __ATOMIC_RELEASE);
    }
  });
  std::atomic<int> errors{0};
  std::vector<std::thread> senders;
  for (uint32_t t = 0; t < kThreads; ++t) {
    senders.emplace_back([&, t] {
      for (uint32_t i = 0; i < kEach; ++i) {
        uint8_t message[kSize] = {};
        const uint32_t value = (t << 16) | i;
        memcpy(message, &value, 4);
        uint32_t w = 0;
        if (tx.send(ConstByteView(message, kSize), &w) != Status::Ok) ++errors;
        // Another sender may have queued behind ours, so the read index can pass ours without ever equalling it while we wait.
        if (i % 50 == 0 && tx.wait_consumed(w) != Status::Ok) ++errors;
      }
    });
  }
  for (std::thread& s : senders) s.join();
  stop = true;
  firmware.join();
  CHECK(errors.load() == 0);
  CHECK(received.size() == kThreads * kEach);
  // Every message exactly once, each sender's in its order.
  std::set<uint32_t> unique(received.begin(), received.end());
  CHECK(unique.size() == kThreads * kEach);
  uint32_t next[kThreads] = {};
  bool ordered = true;
  for (uint32_t value : received) {
    const uint32_t t = value >> 16;
    ordered &= t < kThreads && (value & 0xFFFF) == next[t];
    if (t < kThreads) next[t] = (value & 0xFFFF) + 1;
  }
  CHECK(ordered);
}

void test_event_values() {
  using namespace event;
  CHECK(initial_value(0) == 0 && initial_value(5) == 0x05000000 && initial_value(127) == 0x7f000000);
  CHECK(next_value(0x05000000) == 0x05000100);
  CHECK(reached(0x05000100, 0x05000100) && reached(0x05000200, 0x05000100) && !reached(0x05000000, 0x05000100));
  CHECK(distance(0x05000300, 0x05000100) == 2 && distance(0x05000100, 0x05000300) == -2);
  // Values wrap: 0xffffff00 + 0x100 = 0 is later.
  CHECK(next_value(0xffffff00u) == 0);
  CHECK(reached(0x00000000u, 0xffffff00u) && !reached(0xffffff00u, 0x00000000u));
  CHECK(distance(0x00000100u, 0xffffff00u) == 2);
}

void test_event_slots() {
  using namespace event;
  DmaArena arena;
  driver::DmaBuffer shared, firmware;
  CHECK(shared.allocate(arena, kStampArrayBytes, 64) && firmware.allocate(arena, kStampArrayBytes, 64));
  firmware.view().fill(0x55);
  {
    AgxEventSlots short_slots(shared.view().first(0x100), 0xffffffa800000000ull, firmware.view(), 0xffffffa000000000ull);
    CHECK(!short_slots.valid());
  }
  AgxEventSlots slots(shared.view(), 0xffffffa800000000ull, firmware.view(), 0xffffffa000000000ull);
  CHECK(slots.valid());
  slots.initialize();
  for (uint32_t slot = 0; slot < kSlots; ++slot) {
    CHECK(slots.stamp(slot) == slot << 24);
    CHECK(load32(firmware.view(), slot * 4) == 0);
  }
  CHECK(slots.stamp_address(3) == 0xffffffa80000000cull && slots.firmware_stamp_address(127) == 0xffffffa0000001fcull);

  uint32_t slot = 0;
  CHECK(slots.acquire(0, kNoSlot, &slot) == Status::Invalid);
  // No preference: the least recently released, which at first is slot order.
  CHECK(slots.acquire(1, kNoSlot, &slot) == Status::Ok && slot == 0);
  CHECK(slots.acquire(2, kNoSlot, &slot) == Status::Ok && slot == 1);
  // A preference that is free is honoured; one that is taken is not.
  CHECK(slots.acquire(3, 50, &slot) == Status::Ok && slot == 50);
  CHECK(slots.acquire(4, 50, &slot) == Status::Ok && slot == 2);
  CHECK(slots.owner(50) == 3 && slots.owner(2) == 4 && slots.owner(3) == 0);
  CHECK(slots.release(50, 4) == Status::Invalid);   // not the holder
  CHECK(slots.release(200, 3) == Status::Invalid);
  CHECK(slots.release(50, 3) == Status::Ok);
  CHECK(slots.release(50, 3) == Status::Invalid);   // twice
  CHECK(slots.release(0, 1) == Status::Ok);
  // The previous slot comes back to its queue.
  CHECK(slots.acquire(3, 50, &slot) == Status::Ok && slot == 50);
  // Take everything left: the most recently released (0) comes last.
  std::vector<uint32_t> order;
  for (;;) {
    uint32_t s = 0;
    if (slots.acquire(9, kNoSlot, &s) != Status::Ok) break;
    order.push_back(s);
  }
  CHECK(order.size() == kSlots - 3 && order.front() == 3 && order.back() == 0);
  CHECK(slots.free_count() == 0);
  CHECK(slots.acquire(10, kNoSlot, &slot) == Status::Busy && slot == kNoSlot);
  // The firmware writes a stamp.
  store32(shared.view(), 50 * 4, 0x32000400);
  CHECK(slots.stamp(50) == 0x32000400 && reached(slots.stamp(50), 0x32000300));
}

void test_flagged() {
  const uint32_t masks[4] = {0x80000001u, 0, 0x10, 0x80000000u};
  std::vector<uint32_t> fired;
  agx_for_each_flagged_slot(masks, [&](uint32_t slot) { fired.push_back(slot); });
  CHECK((fired == std::vector<uint32_t>{0, 31, 68, 127}));
  const uint32_t none[4] = {};
  fired.clear();
  agx_for_each_flagged_slot(none, [&](uint32_t slot) { fired.push_back(slot); });
  CHECK(fired.empty());
}

void test_event_threads() {
  using namespace event;
  DmaArena arena;
  driver::DmaBuffer shared, firmware;
  CHECK(shared.allocate(arena, kStampArrayBytes, 64) && firmware.allocate(arena, kStampArrayBytes, 64));
  AgxEventSlots slots(shared.view(), 0x1000, firmware.view(), 0x2000);
  slots.initialize();
  std::atomic<int> errors{0};
  std::atomic<int> held[kSlots] = {};
  std::vector<std::thread> threads;
  for (uint64_t t = 1; t <= 8; ++t) {
    threads.emplace_back([&, t] {
      uint32_t previous = kNoSlot;
      for (int i = 0; i < 2000; ++i) {
        uint32_t slot = 0;
        const Status status = slots.acquire(t, previous, &slot);
        if (status == Status::Busy) continue;
        if (status != Status::Ok || slot >= kSlots) {
          ++errors;
          continue;
        }
        if (held[slot].fetch_add(1) != 0) ++errors;   // two holders of one slot
        held[slot].fetch_sub(1);
        if (slots.release(slot, t) != Status::Ok) ++errors;
        previous = slot;
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(errors.load() == 0 && slots.free_count() == kSlots);
}

}  // namespace

int main() {
  test_messages();
  test_send();
  test_consume_wait();
  test_receive();
  test_threads();
  test_event_values();
  test_event_slots();
  test_flagged();
  test_event_threads();
  if (g_failed) {
    printf("AgxChannelTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxChannelTest: all passed\n");
  return 0;
}
