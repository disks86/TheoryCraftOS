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

// Work queues and their completion (Agx.md 10.10, 10.12, 14.2 and 14.3; Agx.Firmware.md 1, 4 and 13.1): the shared queue objects and the
// QueueInfo with offsets typed in from the tables, the priority records, the submission protocol as the firmware sees it (ring, cpu_wptr,
// RunWorkQueue on the pipe, the pipe's doorbell), completion through stamps and Flag masks, value wrap, every Busy and Invalid case,
// errors, allocation failure at every step, and submitters on four threads against a firmware thread.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxWorkQueue.hpp"

using namespace hardware;
using namespace hardware::agx;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

struct NullTlb final : IAgxTlb {
  void invalidate_all() override {}
  void invalidate_asid(uint64_t) override {}
  void invalidate_page(uint64_t) override {}
  void invalidate_range(uint64_t) override {}
  void sync() override {}
};

struct RealTime final : driver::ITimeSource {
  uint64_t now_us() const override {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }
  void delay_us(uint64_t us) override { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
};

template <class T>
T get(const uint8_t* p) {
  T v;
  memcpy(&v, p, sizeof(T));
  return v;
}

struct Doorbells final : IAgxFirmwareSender {
  std::mutex mutex;
  std::vector<uint64_t> sent;
  bool refuse = false;
  Status send(uint8_t endpoint, uint64_t payload) override {
    std::lock_guard<std::mutex> guard(mutex);
    if (refuse) return Status::TimedOut;
    sent.push_back((uint64_t{endpoint} << 56) | payload);
    return Status::Ok;
  }
};

struct Sink final : IAgxCompletionSink {
  std::mutex mutex;
  std::vector<std::pair<uint64_t, Status>> done;
  void completed(uint64_t cookie, Status error) override {
    std::lock_guard<std::mutex> guard(mutex);
    done.push_back({cookie, error});
  }
};

constexpr FirmwareLayout kG13V12{GpuLayout::G13, FirmwareVersion::V12_3};
constexpr FirmwareLayout kG13V13{GpuLayout::G13, FirmwareVersion::V13_5};
constexpr FirmwareLayout kG14V13{GpuLayout::G14, FirmwareVersion::V13_5};
constexpr FirmwareLayout kG14X{GpuLayout::G14X, FirmwareVersion::V13_5};

struct Rig {
  DmaArena arena{256ull << 20};
  NullTlb tlb;
  FakeDriverTime time;
  driver::DmaBuffer pagetables, pipe_state, pipe_ring;
  AgxFirmwareSpace space{arena, tlb, 42};
  AgxAllocation shared, firmware;
  Optional<AgxEventSlots> slots;
  Optional<AgxEventRouter> router;
  Optional<AgxTxChannel> pipe;
  Doorbells doorbells;
  Sink sink;
  FirmwareLayout layout;
  uint32_t pipe_read = 0;

  explicit Rig(FirmwareLayout l, driver::ITimeSource* clock = nullptr) : layout(l) {
    if (!pagetables.allocate(arena, 0x8000, 0x4000) || space.initialize(pagetables.view(), pagetables.bus()) != Status::Ok) abort();
    if (space.allocate(AgxKernelHeap::Shared, 512, 0x80, &shared) != Status::Ok || space.allocate(AgxKernelHeap::Private, 512, 0x80, &firmware) != Status::Ok) abort();
    slots.emplace(shared.cpu, shared.gpu, firmware.cpu, firmware.gpu);
    slots->initialize();
    router.emplace(*slots);
    const uint32_t bytes = run_work_queue_message_bytes(l);
    if (!pipe_state.allocate(arena, 0x30, 0x80) || !pipe_ring.allocate(arena, 0x100 * bytes, 0x80)) abort();
    pipe.emplace(pipe_state.view(), pipe_ring.view(), AgxRingState::channel(), bytes, 0x100, clock ? *clock : static_cast<driver::ITimeSource&>(time));
  }
  // The driver-visible stamp, as the firmware writes it.
  void stamp(uint32_t slot, uint32_t value) { __atomic_store_n(reinterpret_cast<uint32_t*>(shared.cpu.data() + slot * 4), value, __ATOMIC_RELEASE); }
  // The firmware takes the RunWorkQueue messages queued on the pipe.
  std::vector<std::vector<uint8_t>> take_pipe() {
    std::vector<std::vector<uint8_t>> out;
    const uint32_t bytes = run_work_queue_message_bytes(layout);
    const uint32_t write = __atomic_load_n(reinterpret_cast<uint32_t*>(pipe_state.view().data() + 0x20), __ATOMIC_ACQUIRE);
    while (pipe_read != write) {
      const uint8_t* m = pipe_ring.view().data() + uint64_t{pipe_read} * bytes;
      out.emplace_back(m, m + bytes);
      pipe_read = (pipe_read + 1) % 0x100;
    }
    __atomic_store_n(reinterpret_cast<uint32_t*>(pipe_state.view().data()), pipe_read, __ATOMIC_RELEASE);
    return out;
  }
  uint8_t* cpu(uint64_t gpu, uint64_t bytes) {
    const Optional<uint64_t> physical = space.translate(gpu);
    (void)bytes;
    return physical.has_value() ? driver::dma_pointer(physical.value()) : nullptr;
  }
  // Commands for a reservation: fake addresses, cookies from `first_cookie`.
  std::vector<AgxQueuedCommand> commands(const AgxReservation& r, uint64_t first_cookie) {
    std::vector<AgxQueuedCommand> out;
    for (uint32_t i = 0; i < r.count; ++i) out.push_back({0xffffffa012340000ull + 0x100 * (first_cookie + i), r.value(i), first_cookie + i});
    return out;
  }
};

void test_priorities() {
  uint32_t p = 99;
  CHECK(agx_firmware_priority(0, &p) == Status::Ok && p == 3);
  CHECK(agx_firmware_priority(1, &p) == Status::Ok && p == 2);
  CHECK(agx_firmware_priority(2, &p) == Status::Invalid && agx_firmware_priority(3, &p) == Status::Invalid && agx_firmware_priority(4, &p) == Status::Invalid);
  const uint64_t c[4] = {0xffffffffffff0000ull, 0xffffffff00000000ull, 0xffff000000000000ull, 0};
  const uint32_t d[4] = {1, 0, 0, 0}, f[4] = {1, 0, 2, 3};
  for (uint32_t i = 0; i < 4; ++i) {
    uint8_t bytes[0x1c];
    memset(bytes, 0xEE, sizeof(bytes));
    agx_priority_record(i, false).encode(ByteView(bytes, sizeof(bytes)));
    CHECK(get<uint32_t>(bytes) == i && get<uint32_t>(bytes + 4) == i && get<uint64_t>(bytes + 8) == c[i] && get<uint32_t>(bytes + 0x10) == d[i] &&
          get<uint32_t>(bytes + 0x14) == 0 && get<uint32_t>(bytes + 0x18) == f[i]);
    agx_priority_record(i, true).encode(ByteView(bytes, sizeof(bytes)));
    CHECK(get<uint32_t>(bytes) == 0 && get<uint32_t>(bytes + 4) == i && get<uint32_t>(bytes + 0x18) == 1);
  }
}

void test_context() {
  for (FirmwareLayout layout : {kG13V12, kG13V13, kG14X}) {
    Rig rig(layout);
    AgxQueueContext context(rig.space, layout);
    CHECK(context.create(42) == Status::Ok && context.create(42) == Status::Invalid);
    // GpuContextData (10.10).
    const uint8_t* g = rig.cpu(context.context_gpu(), 0x40);
    CHECK(g && g[0] == 0xff && g[1] == 0xff && g[4] == 0 && g[5] == 1 && g[0x1e] == 0xff && g[0x23] == 2 && g[2] == 0 && g[0x3f] == 0);
    const AgxContextBytes b = context.context_bytes();
    CHECK(b.byte0 == 0xff && b.byte1 == 0xff && b.byte4 == 0 && b.byte23 == 2);
    // NotifierList: next -> itself.
    const uint8_t* list = rig.cpu(context.notifier_list_gpu(), 0x18);
    CHECK(list && get<uint64_t>(list) == 0 && get<uint64_t>(list + 8) == context.notifier_list_gpu() && get<uint64_t>(list + 0x10) == 0);
    // Notifier (13.1).
    const uint8_t* n = rig.cpu(context.notifier_gpu(), 0xb0);
    CHECK(n && get<uint64_t>(n) == context.threshold_gpu() && get<uint32_t>(n + 8) == 42 && get<uint32_t>(n + 0xc) == 0 && get<uint32_t>(n + 0x10) == 0x50);
    const bool v13 = layout.version == FirmwareVersion::V13_5;
    if (n) {
      // NotifierState at 0x14; its unk_buf (from 13.0b4) at 0x94 of the state.
      for (uint32_t i = 0; i < 8; ++i) CHECK(n[0x14 + 0x94 + i] == (v13 ? 0xff : 0));
      CHECK(get<uint32_t>(n + 0x14 + 0x80) == 0);   // in_list
    }
    context.add_threshold(2 * 3 + 1);
    context.add_threshold(2);
    CHECK(context.threshold() == 9);
    context.release();
    CHECK(!context.created());
  }
}

void test_queue_info() {
  struct Case {
    FirmwareLayout layout;
    uint32_t gpu_context, bytes;
  };
  for (const Case& c : {Case{kG13V12, 0xa0, 0xb0}, Case{kG13V13, 0xa4, 0xb8}, Case{kG14V13, 0xa4, 0xb8}, Case{kG14X, 0xa0, 0xb0}}) {
    Rig rig(c.layout);
    AgxQueueContext context(rig.space, c.layout);
    CHECK(context.create(7) == Status::Ok);
    AgxWorkQueue queue(rig.space, rig.arena, c.layout);
    CHECK(queue.create(context, wq::kPipeCompute, 2, 7) == Status::Ok);
    const uint8_t* q = rig.cpu(queue.queue_info_gpu(), c.bytes);
    CHECK(q != nullptr);
    if (!q) continue;
    const uint64_t state = get<uint64_t>(q), ring = get<uint64_t>(q + 8);
    CHECK(state != 0 && ring != 0 && get<uint64_t>(q + 0x10) == context.notifier_list_gpu() && get<uint64_t>(q + 0x18) != 0);
    CHECK(get<uint32_t>(q + 0x20) == 0 && get<uint32_t>(q + 0x24) == 0 && get<uint32_t>(q + 0x28) == 0 && get<int32_t>(q + 0x2c) == -1);
    // Priority 2, compute: (0, 2, 0xffff_0000_0000_0000, 0, 0, 1).
    CHECK(get<uint32_t>(q + 0x30) == 0 && get<uint32_t>(q + 0x34) == 2 && get<uint64_t>(q + 0x38) == 0xffff000000000000ull && get<uint32_t>(q + 0x40) == 0 &&
          get<uint32_t>(q + 0x44) == 0 && get<uint32_t>(q + 0x48) == 1);
    CHECK(get<int32_t>(q + 0x4c) == -1 && get<uint32_t>(q + 0x50) == 7 && get<int32_t>(q + 0x54) == -1 && get<uint64_t>(q + 0x58) == 0);
    CHECK(get<uint64_t>(q + c.gpu_context) == context.context_gpu());
    const uint8_t* s = rig.cpu(state, 0x70);
    CHECK(s && get<uint32_t>(s + 0x50) == 0x500 && get<uint32_t>(s + 0x40) == 0 && get<uint32_t>(s) == 0);
    // Bad arguments.
    AgxWorkQueue other(rig.space, rig.arena, c.layout);
    CHECK(other.create(context, 3, 0, 7) == Status::Invalid && other.create(context, 0, 4, 7) == Status::Invalid);
    AgxQueueContext empty(rig.space, c.layout);
    CHECK(other.create(empty, 0, 0, 7) == Status::Invalid);
    CHECK(queue.create(context, 0, 0, 7) == Status::Invalid);   // twice
    CHECK(queue.release() == Status::Ok);
  }
}

void test_submit_and_complete() {
  Rig rig(kG13V13);
  AgxQueueContext context(rig.space, rig.layout);
  CHECK(context.create(3) == Status::Ok);
  AgxWorkQueue queue(rig.space, rig.arena, rig.layout);
  CHECK(queue.create(context, wq::kPipeFragment, 2, 3) == Status::Ok);
  const uint8_t* info = rig.cpu(queue.queue_info_gpu(), 0xb8);
  uint8_t* state = rig.cpu(get<uint64_t>(info), 0x70);
  const uint8_t* ring = rig.cpu(get<uint64_t>(info + 8), 0x2800);

  AgxReservation r;
  CHECK(queue.reserve(*rig.router, 3, &r) == Status::Ok);
  const uint32_t slot = r.slot;
  CHECK(slot < 128 && r.base == slot << 24 && r.count == 3 && r.value(0) == (slot << 24) + 0x100 && r.value(2) == (slot << 24) + 0x300);
  CHECK(r.stamp_gpu == rig.shared.gpu + slot * 4 && r.fw_stamp_gpu == rig.firmware.gpu + slot * 4);
  CHECK(rig.router->queue_of(slot) == &queue && rig.slots->owner(slot) == queue.queue_info_gpu());
  AgxReservation again;
  CHECK(queue.reserve(*rig.router, 1, &again) == Status::Invalid);   // one open reservation at a time
  std::vector<AgxQueuedCommand> commands = rig.commands(r, 1);
  // Wrong values, count or addresses.
  std::vector<AgxQueuedCommand> bad = commands;
  bad[1].value += 0x100;
  CHECK(queue.submit(r, ArrayView<const AgxQueuedCommand>(bad.data(), bad.size()), *rig.pipe, rig.doorbells) == Status::Invalid);
  bad = commands;
  bad[0].gpu = 0;
  CHECK(queue.submit(r, ArrayView<const AgxQueuedCommand>(bad.data(), bad.size()), *rig.pipe, rig.doorbells) == Status::Invalid);
  CHECK(queue.submit(r, ArrayView<const AgxQueuedCommand>(commands.data(), 2), *rig.pipe, rig.doorbells) == Status::Invalid);
  CHECK(queue.pending() == 0 && rig.take_pipe().empty());
  // The good submit.
  CHECK(queue.submit(r, ArrayView<const AgxQueuedCommand>(commands.data(), commands.size()), *rig.pipe, rig.doorbells) == Status::Ok);
  CHECK(queue.pending() == 3);
  for (uint32_t i = 0; i < 3; ++i) CHECK(get<uint64_t>(ring + i * 8) == commands[i].gpu);
  CHECK(get<uint32_t>(state + 0x40) == 3);
  std::vector<std::vector<uint8_t>> messages = rig.take_pipe();
  CHECK(messages.size() == 1 && messages[0].size() == 0x30);
  if (messages.size() == 1) {
    const uint8_t* m = messages[0].data();
    CHECK(get<uint32_t>(m) == 1 && get<uint64_t>(m + 4) == queue.queue_info_gpu() && get<uint32_t>(m + 0xc) == 3 && get<uint32_t>(m + 0x10) == slot && m[0x14] == 1);
    for (uint32_t i = 0x15; i < 0x30; ++i) CHECK(m[i] == 0);
  }
  CHECK(rig.doorbells.sent.size() == 1 && rig.doorbells.sent[0] == ((uint64_t{0x21} << 56) | (uint64_t{0x83} << 48) | (1 | (2 << 2))));

  // The firmware finished the first two: a Flag for the slot completes them in order.
  rig.stamp(slot, r.value(1));
  uint32_t masks[4] = {};
  masks[slot / 32] = 1u << (slot % 32);
  rig.router->flagged(masks, rig.sink);
  CHECK(rig.sink.done.size() == 2 && rig.sink.done[0].first == 1 && rig.sink.done[1].first == 2 && rig.sink.done[0].second == Status::Ok);
  CHECK(get<uint32_t>(state + 0x60) == 2 && queue.pending() == 1 && queue.slot() == slot);
  // A Flag for a slot nobody holds, and a flag without progress: nothing.
  uint32_t other_masks[4] = {0, 0, 0, 0x80000000u};
  rig.router->flagged(other_masks, rig.sink);
  rig.router->flagged(masks, rig.sink);
  CHECK(rig.sink.done.size() == 2);
  // A second submit: is_new 0, values continue.
  CHECK(queue.reserve(*rig.router, 2, &r) == Status::Ok && r.slot == slot && r.base == (slot << 24) + 0x300);
  commands = rig.commands(r, 10);
  CHECK(queue.submit(r, ArrayView<const AgxQueuedCommand>(commands.data(), commands.size()), *rig.pipe, rig.doorbells) == Status::Ok);
  messages = rig.take_pipe();
  CHECK(messages.size() == 1 && get<uint32_t>(messages[0].data() + 0xc) == 5 && messages[0][0x14] == 0);
  // Everything done: the slot goes back and is preferred next time.
  rig.stamp(slot, r.value(1));
  rig.router->complete_slot(slot, rig.sink);
  CHECK(rig.sink.done.size() == 5 && rig.sink.done[4].first == 11 && queue.pending() == 0 && queue.slot() == event::kNoSlot);
  CHECK(rig.slots->owner(slot) == 0 && rig.router->queue_of(slot) == nullptr && get<uint32_t>(state + 0x60) == 5);
  // Another queue takes a slot in between; ours still gets its own back.
  AgxWorkQueue neighbour(rig.space, rig.arena, rig.layout);
  CHECK(neighbour.create(context, wq::kPipeVertex, 2, 3) == Status::Ok);
  AgxReservation nr;
  CHECK(neighbour.reserve(*rig.router, 1, &nr) == Status::Ok && nr.slot != slot);
  CHECK(queue.reserve(*rig.router, 1, &r) == Status::Ok && r.slot == slot && r.base == (slot << 24) + 0x500);
  // Cancel: the values and the slot go back.
  queue.cancel(*rig.router, r);
  CHECK(queue.slot() == event::kNoSlot && queue.last_value() == (slot << 24) + 0x500 && rig.slots->owner(slot) == 0);
  neighbour.cancel(*rig.router, nr);
  CHECK(queue.release() == Status::Ok && neighbour.release() == Status::Ok);
}

void test_wrap_and_limits() {
  Rig rig(kG14V13);
  AgxQueueContext context(rig.space, rig.layout);
  CHECK(context.create(1) == Status::Ok);
  AgxWorkQueue queue(rig.space, rig.arena, rig.layout);
  CHECK(queue.create(context, wq::kPipeVertex, 3, 1) == Status::Ok);
  // Values near the top of the 32-bit range wrap.
  AgxReservation r;
  CHECK(queue.reserve(*rig.router, 1, &r) == Status::Ok);
  const uint32_t slot = r.slot;
  queue.cancel(*rig.router, r);
  rig.stamp(slot, 0xFFFFFE00u | slot);
  CHECK(queue.reserve(*rig.router, 4, &r) == Status::Ok && r.slot == slot && r.base == (0xFFFFFE00u | slot));
  std::vector<AgxQueuedCommand> commands = rig.commands(r, 1);
  CHECK(queue.submit(r, ArrayView<const AgxQueuedCommand>(commands.data(), commands.size()), *rig.pipe, rig.doorbells) == Status::Ok);
  CHECK(rig.take_pipe().size() == 1 && rig.take_pipe().empty());
  CHECK(r.value(3) == (0x200u | slot));   // wrapped
  rig.stamp(slot, r.value(2));
  rig.router->complete_slot(slot, rig.sink);
  CHECK(rig.sink.done.size() == 3 && queue.pending() == 1);
  rig.stamp(slot, r.value(3));
  rig.router->complete_slot(slot, rig.sink);
  CHECK(rig.sink.done.size() == 4 && queue.pending() == 0);

  // At most 126 values outstanding on a slot.
  CHECK(queue.reserve(*rig.router, 127, &r) == Status::Invalid && queue.reserve(*rig.router, 0, &r) == Status::Invalid);
  CHECK(queue.reserve(*rig.router, 100, &r) == Status::Ok);
  commands = rig.commands(r, 100);
  CHECK(queue.submit(r, ArrayView<const AgxQueuedCommand>(commands.data(), commands.size()), *rig.pipe, rig.doorbells) == Status::Ok);
  (void)rig.take_pipe();
  CHECK(queue.reserve(*rig.router, 27, &r) == Status::Busy);
  CHECK(queue.reserve(*rig.router, 26, &r) == Status::Ok);
  queue.cancel(*rig.router, r);
  // The ring fills when the firmware finished but no Flag came: the stamp frees values, not ring entries.
  const uint32_t base_slot = queue.slot();
  uint32_t rounds = 0;
  for (;; ++rounds) {
    rig.stamp(base_slot, queue.last_value());
    const Status status = queue.reserve(*rig.router, 100, &r);
    if (status != Status::Ok) {
      CHECK(status == Status::Busy);
      break;
    }
    commands = rig.commands(r, 1000 + rounds * 100);
    CHECK(queue.submit(r, ArrayView<const AgxQueuedCommand>(commands.data(), commands.size()), *rig.pipe, rig.doorbells) == Status::Ok);
    (void)rig.take_pipe();
    if (rounds > 20) break;
  }
  CHECK(queue.pending() + 100 >= wq::kRingEntries - 1 && queue.pending() < wq::kRingEntries);
  // The ring wraps after the Flag.
  rig.router->complete_slot(base_slot, rig.sink);
  CHECK(queue.pending() == 0);
  CHECK(queue.reserve(*rig.router, 100, &r) == Status::Ok);
  commands = rig.commands(r, 9000);
  CHECK(queue.submit(r, ArrayView<const AgxQueuedCommand>(commands.data(), commands.size()), *rig.pipe, rig.doorbells) == Status::Ok);
  rig.stamp(queue.slot(), queue.last_value());
  rig.router->complete_slot(queue.slot(), rig.sink);
  // Cookies arrived in submission order, each once.
  bool ordered = true;
  for (size_t i = 1; i < rig.sink.done.size(); ++i) ordered &= rig.sink.done[i].first > rig.sink.done[i - 1].first;
  CHECK(ordered && queue.release() == Status::Ok);
}

void test_slots_exhausted() {
  Rig rig(kG13V13);
  AgxQueueContext context(rig.space, rig.layout);
  CHECK(context.create(1) == Status::Ok);
  std::vector<AgxWorkQueue*> queues;
  std::vector<Optional<AgxWorkQueue>> storage(129);
  std::vector<AgxReservation> reservations(129);
  for (uint32_t i = 0; i < 129; ++i) {
    storage[i].emplace(rig.space, rig.arena, rig.layout);
    CHECK(storage[i]->create(context, i % 3, 2, 1) == Status::Ok);
  }
  for (uint32_t i = 0; i < 128; ++i) CHECK(storage[i]->reserve(*rig.router, 1, &reservations[i]) == Status::Ok);
  CHECK(storage[128]->reserve(*rig.router, 1, &reservations[128]) == Status::Busy && storage[128]->slot() == event::kNoSlot);
  storage[5]->cancel(*rig.router, reservations[5]);
  CHECK(storage[128]->reserve(*rig.router, 1, &reservations[128]) == Status::Ok && reservations[128].slot == reservations[5].slot);
  for (uint32_t i = 0; i < 129; ++i)
    if (i != 5) storage[i]->cancel(*rig.router, reservations[i]);
  CHECK(rig.slots->free_count() == 128);
}

void test_errors() {
  Rig rig(kG13V12);
  AgxQueueContext context(rig.space, rig.layout);
  CHECK(context.create(1) == Status::Ok);
  AgxWorkQueue a(rig.space, rig.arena, rig.layout), b(rig.space, rig.arena, rig.layout);
  CHECK(a.create(context, 0, 3, 1) == Status::Ok && b.create(context, 1, 3, 1) == Status::Ok);
  AgxReservation ra, rb;
  CHECK(a.reserve(*rig.router, 4, &ra) == Status::Ok && b.reserve(*rig.router, 2, &rb) == Status::Ok);
  std::vector<AgxQueuedCommand> ca = rig.commands(ra, 1), cb = rig.commands(rb, 100);
  CHECK(a.submit(ra, ArrayView<const AgxQueuedCommand>(ca.data(), ca.size()), *rig.pipe, rig.doorbells) == Status::Ok);
  CHECK(b.submit(rb, ArrayView<const AgxQueuedCommand>(cb.data(), cb.size()), *rig.pipe, rig.doorbells) == Status::Ok);
  (void)rig.take_pipe();
  // 14.2: the first command finished, the next two fail with the error, the fourth stays.
  rig.stamp(ra.slot, ra.value(0));
  rig.router->fail_slot(ra.slot, ra.value(2), Status::TimedOut, rig.sink);
  CHECK(rig.sink.done.size() == 3 && rig.sink.done[0] == std::make_pair(uint64_t{1}, Status::Ok) && rig.sink.done[1] == std::make_pair(uint64_t{2}, Status::TimedOut) &&
        rig.sink.done[2] == std::make_pair(uint64_t{3}, Status::TimedOut));
  CHECK(a.pending() == 1 && b.pending() == 2);
  // 14.3: everything fails.
  rig.router->fail_all(Status::NoDevice, rig.sink);
  CHECK(rig.sink.done.size() == 6 && a.pending() == 0 && b.pending() == 0 && a.slot() == event::kNoSlot && b.slot() == event::kNoSlot);
  for (size_t i = 3; i < 6; ++i) CHECK(rig.sink.done[i].second == Status::NoDevice);
  rig.router->fail_slot(200, 0, Status::Io, rig.sink);
  rig.router->complete_slot(200, rig.sink);
  CHECK(rig.sink.done.size() == 6 && rig.router->queue_of(200) == nullptr);
  // Release while work is pending: Busy.
  CHECK(a.reserve(*rig.router, 1, &ra) == Status::Ok);
  CHECK(a.release() == Status::Busy);
  ca = rig.commands(ra, 50);
  // A pipe or doorbell that fails: the status comes back, the command stays pending (an error or crash fails it later).
  rig.doorbells.refuse = true;
  CHECK(a.submit(ra, ArrayView<const AgxQueuedCommand>(ca.data(), ca.size()), *rig.pipe, rig.doorbells) == Status::TimedOut && a.pending() == 1);
  rig.router->fail_all(Status::NoDevice, rig.sink);
  CHECK(a.release() == Status::Ok && b.release() == Status::Ok);
}

void test_out_of_memory() {
  for (FirmwareLayout layout : {kG13V12, kG14X}) {
    uint32_t n = 0;
    for (;; ++n) {
      Rig rig(layout);
      const uint64_t device = rig.arena.live_device_allocations(), heap = rig.arena.live_heap_allocations();
      rig.arena.fail_after(n);
      Status status;
      {
        AgxQueueContext context(rig.space, layout);
        AgxWorkQueue queue(rig.space, rig.arena, layout);
        status = context.create(1);
        if (status == Status::Ok) status = queue.create(context, 0, 0, 1);
        rig.arena.clear_failures();
        if (status == Status::Ok) {
          CHECK(queue.release() == Status::Ok);
          context.release();
        }
      }
      CHECK(status == Status::Ok || status == Status::OutOfMemory);
      // Heap chunks stay with the heaps for reuse; nothing else is left.
      CHECK(rig.arena.live_heap_allocations() <= heap + 8 && rig.arena.live_device_allocations() <= device + 8);
      if (status == Status::Ok || n > 100) break;
    }
    CHECK(n >= 1 && n <= 100);
  }
}

// Four submitters on their own work queues and a firmware thread that consumes the pipe, completes in order and raises Flags.
void test_threads() {
  RealTime clock;
  Rig rig(kG13V13, &clock);
  AgxQueueContext context(rig.space, rig.layout);
  CHECK(context.create(1) == Status::Ok);
  constexpr uint32_t kThreads = 4, kSubmits = 200;
  std::vector<Optional<AgxWorkQueue>> queues(kThreads);
  for (uint32_t t = 0; t < kThreads; ++t) {
    queues[t].emplace(rig.space, rig.arena, rig.layout);
    CHECK(queues[t]->create(context, t % 3, t % 4, 1) == Status::Ok);
  }
  std::atomic<bool> stop{false};
  std::thread firmware([&] {
    const uint32_t bytes = run_work_queue_message_bytes(rig.layout);
    uint32_t read = 0;
    uint32_t* read_ptr = reinterpret_cast<uint32_t*>(rig.pipe_state.view().data());
    uint32_t* write_ptr = reinterpret_cast<uint32_t*>(rig.pipe_state.view().data() + 0x20);
    while (!stop.load()) {
      const uint32_t write = __atomic_load_n(write_ptr, __ATOMIC_ACQUIRE);
      if (write == read) {
        std::this_thread::yield();
        continue;
      }
      while (read != write) {
        // The work queue runs every command up to the message's write pointer and writes the last one's value into the slot's stamp. The
        // model reads the value from the command's address (the stand-in for reading the command itself).
        const uint8_t* m = rig.pipe_ring.view().data() + uint64_t{read} * bytes;
        const uint32_t slot = get<uint32_t>(m + 0x10), wptr = get<uint32_t>(m + 0xc);
        const uint8_t* info = rig.cpu(get<uint64_t>(m + 4), 0xb8);
        const uint8_t* ring = info ? rig.cpu(get<uint64_t>(info + 8), 0x2800) : nullptr;
        if (ring) rig.stamp(slot, static_cast<uint32_t>(get<uint64_t>(ring + uint64_t{(wptr + wq::kRingEntries - 1) % wq::kRingEntries} * 8) >> 8));
        uint32_t masks[4] = {};
        masks[slot / 32] |= 1u << (slot % 32);
        rig.router->flagged(masks, rig.sink);
        read = (read + 1) % 0x100;
      }
      __atomic_store_n(read_ptr, read, __ATOMIC_RELEASE);
    }
  });
  std::atomic<uint32_t> failures{0};
  std::vector<std::thread> submitters;
  for (uint32_t t = 0; t < kThreads; ++t) {
    submitters.emplace_back([&, t] {
      AgxWorkQueue& queue = *queues[t];
      for (uint32_t i = 0; i < kSubmits; ++i) {
        AgxReservation r;
        const uint32_t count = 1 + (i % 5);
        Status status;
        while ((status = queue.reserve(*rig.router, count, &r)) == Status::Busy) std::this_thread::yield();
        if (status != Status::Ok) {
          failures.fetch_add(1);
          continue;
        }
        std::vector<AgxQueuedCommand> commands;
        for (uint32_t k = 0; k < count; ++k) commands.push_back({0xffffff0000000000ull | (uint64_t{r.value(k)} << 8), r.value(k), (uint64_t{t} << 32) | (i * 8 + k)});
        if (queue.submit(r, ArrayView<const AgxQueuedCommand>(commands.data(), commands.size()), *rig.pipe, rig.doorbells) != Status::Ok) failures.fetch_add(1);
      }
    });
  }
  for (std::thread& s : submitters) s.join();
  // Wait for the firmware to finish everything.
  for (int spin = 0; spin < 20000; ++spin) {
    uint32_t pending = 0;
    for (auto& q : queues) pending += q->pending();
    if (pending == 0) break;
    std::this_thread::sleep_for(std::chrono::microseconds(100));
  }
  stop = true;
  firmware.join();
  CHECK(failures.load() == 0);
  uint64_t expected = 0;
  for (uint32_t i = 0; i < kSubmits; ++i) expected += 1 + (i % 5);
  std::lock_guard<std::mutex> guard(rig.sink.mutex);
  CHECK(rig.sink.done.size() == expected * kThreads);
  // Per thread, in submission order, all Ok.
  uint64_t last[kThreads] = {};
  bool first[kThreads] = {true, true, true, true};
  bool ordered = true;
  for (const auto& [cookie, error] : rig.sink.done) {
    const uint32_t t = static_cast<uint32_t>(cookie >> 32);
    ordered &= t < kThreads && error == Status::Ok && (first[t] || (cookie & 0xFFFFFFFF) > last[t]);
    if (t < kThreads) {
      last[t] = cookie & 0xFFFFFFFF;
      first[t] = false;
    }
  }
  CHECK(ordered);
  for (auto& q : queues) CHECK(q->pending() == 0 && q->release() == Status::Ok);
  CHECK(rig.slots->free_count() == 128);
}

}  // namespace

int main() {
  test_priorities();
  test_context();
  test_queue_info();
  test_submit_and_complete();
  test_wrap_and_limits();
  test_slots_exhausted();
  test_errors();
  test_out_of_memory();
  test_threads();
  if (g_failed) {
    printf("AgxWorkQueueTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxWorkQueueTest: all passed\n");
  return 0;
}
