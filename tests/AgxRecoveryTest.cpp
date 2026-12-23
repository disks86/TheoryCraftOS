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

// The event ring's consumer (Agx.md 10.9, 10.12, 10.13, 14.2 to 14.4) on real work queues, for all five firmware layouts: Flag completion;
// a fault with and without FAULT_INFO bit 0 (EIO / ENODATA), the pending-stamp walk (both info encodings, entries cleared, entries without
// the valid bit left alone), and the halt/resume protocol (already halted, halting during the 100 ms poll, never halting); a timeout with a
// culprit (ETIMEDOUT for it, ECANCELED for the others, EIO when the registers hold a fault); a channel error (EIO up to the value, then
// RecoverChannel with the owning queue's QueueInfo, and a slot without a queue); GrowTVB growing a real tiler heap then GrowTVBAck with the
// FwStatus halt_count, and the acknowledgement still sent when the growth fails; a device-control failure passed up; a firmware crash
// (every command fails with ENODEV, then every event is refused); malformed and unknown messages.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxRecovery.hpp"

using namespace hardware;
using namespace hardware::agx;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

namespace I = fw::initdata;

struct NullTlb final : IAgxTlb {
  void invalidate_all() override {}
  void invalidate_asid(uint64_t) override {}
  void invalidate_page(uint64_t) override {}
  void invalidate_range(uint64_t) override {}
  void sync() override {}
};

struct Doorbells final : IAgxFirmwareSender {
  Status send(uint8_t, uint64_t) override { return Status::Ok; }
};

struct Sink final : IAgxCompletionSink {
  std::vector<std::pair<uint64_t, Status>> done;
  void completed(uint64_t cookie, Status error) override { done.push_back({cookie, error}); }
  Status of(uint64_t cookie) const {
    for (const auto& [c, e] : done) {
      if (c == cookie) return e;
    }
    return Status::Range;   // (not reported)
  }
  bool reported(uint64_t cookie) const { return of(cookie) != Status::Range; }
};

template <class T>
T get(const uint8_t* p) {
  T v;
  memcpy(&v, p, sizeof(T));
  return v;
}

// A clock that moves on every read, with an action when it passes a time (the firmware halting while the driver polls).
struct SteppingTime final : driver::ITimeSource {
  mutable uint64_t now = 0;
  uint64_t step = 25;
  uint64_t trigger_at = ~uint64_t{0};
  uint32_t* trigger_word = nullptr;
  uint64_t now_us() const override {
    now += step;
    if (trigger_word != nullptr && now >= trigger_at) {
      __atomic_store_n(trigger_word, 1u, __ATOMIC_RELEASE);
      const_cast<SteppingTime*>(this)->trigger_word = nullptr;
    }
    return now;
  }
  void delay_us(uint64_t us) override { now += us; }
};

struct Host final : IAgxRecoveryHost {
  fw::Combination combination;
  std::vector<uint8_t> globals_bytes, status_bytes;
  GpuFault fault;
  std::vector<std::vector<uint8_t>> sent;
  Status control_status = Status::Ok;
  explicit Host(fw::Combination c)
      : combination(c), globals_bytes(I::Globals::kLayout.bytes(c) + 8, 0), status_bytes(I::FwStatus::kLayout.bytes(c), 0) {}
  GpuFault read_fault() override { return fault; }
  AgxFwView globals() override { return AgxFwView(ByteView(globals_bytes.data(), globals_bytes.size()), I::Globals::kLayout, combination); }
  AgxFwView fw_status() override { return AgxFwView(ByteView(status_bytes.data(), status_bytes.size()), I::FwStatus::kLayout, combination); }
  Status device_control(ConstByteView message) override {
    sent.emplace_back(message.data(), message.data() + message.size());
    return control_status;
  }
  AgxFwView flags() { return fw_status().sub<I::FwStatusFlags>(I::FwStatus::flags); }
  uint32_t* halted_word() { return reinterpret_cast<uint32_t*>(status_bytes.data() + 0x10 + 0x10); }   // FwStatus.flags (0x10) + halted (0x10)
  void pending(uint32_t index, uint32_t info, uint32_t wait_value) {
    AgxFwView g = globals();
    AgxFwView e = g.sub<I::PendingStamp>(I::Globals::pending_stamps, index);
    e.store32(I::PendingStamp::info, info);
    e.store32(I::PendingStamp::wait_value, wait_value);
  }
  uint32_t pending_info(uint32_t index) {
    AgxFwView g = globals();
    AgxFwView e = g.sub<I::PendingStamp>(I::Globals::pending_stamps, index);
    return e.load32(I::PendingStamp::info);
  }
};

constexpr FirmwareLayout kLayouts[] = {{GpuLayout::G13, FirmwareVersion::V12_3}, {GpuLayout::G14, FirmwareVersion::V12_4},
                                       {GpuLayout::G13, FirmwareVersion::V13_5}, {GpuLayout::G14, FirmwareVersion::V13_5},
                                       {GpuLayout::G14X, FirmwareVersion::V13_5}};

uint32_t stamp_info(FirmwareLayout layout, uint32_t slot) {
  return layout.version >= FirmwareVersion::V13_5 ? (slot << 4) | 1 : (slot << 3) | 1;
}

struct Rig {
  DmaArena arena{256ull << 20};
  NullTlb tlb;
  FakeDriverTime clock;
  driver::DmaBuffer pagetables, pipe_state, pipe_ring;
  AgxFirmwareSpace space{arena, tlb, 42};
  AgxVm vm{arena, tlb, 42, 3};
  AgxAllocation shared, firmware, command;
  Optional<AgxEventSlots> slots;
  Optional<AgxEventRouter> router;
  Optional<AgxTxChannel> pipe;
  Doorbells doorbells;
  FirmwareLayout layout;
  fw::Combination combination;
  Optional<AgxQueueContext> context;
  Optional<AgxWorkQueue> queues[2];
  AgxReservation reservations[2];
  uint64_t next_cookie = 1;

  explicit Rig(FirmwareLayout l) : layout(l), combination(combination_of(l)) {
    if (!pagetables.allocate(arena, 0x8000, 0x4000) || space.initialize(pagetables.view(), pagetables.bus()) != Status::Ok) abort();
    if (vm.create(0x4000000000ull, 0x4040000000ull) != Status::Ok) abort();
    if (space.allocate(AgxKernelHeap::Shared, 512, 0x80, &shared) != Status::Ok || space.allocate(AgxKernelHeap::Private, 512, 0x80, &firmware) != Status::Ok ||
        space.allocate(AgxKernelHeap::GpuReadOnly, 0x80, 0x80, &command) != Status::Ok) {
      abort();
    }
    slots.emplace(shared.cpu, shared.gpu, firmware.cpu, firmware.gpu);
    slots->initialize();
    router.emplace(*slots);
    const uint32_t bytes = run_work_queue_message_bytes(l);
    if (!pipe_state.allocate(arena, 0x30, 0x80) || !pipe_ring.allocate(arena, 0x100 * bytes, 0x80)) abort();
    pipe.emplace(pipe_state.view(), pipe_ring.view(), AgxRingState::channel(), bytes, 0x100, clock);
    context.emplace(space, l);
    if (context->create(5) != Status::Ok) abort();
    for (uint32_t q = 0; q < 2; ++q) {
      queues[q].emplace(space, arena, l);
      if (queues[q]->create(*context, q == 0 ? wq::kPipeVertex : wq::kPipeFragment, 1, 5) != Status::Ok) abort();
    }
  }
  ~Rig() {
    for (Optional<AgxWorkQueue>& q : queues) (void)q->release();
    context->release();
  }
  // Three commands on queue q; cookies q * 10 + 1, 2, 3.
  void queue_three(uint32_t q) {
    AgxReservation& r = reservations[q];
    if (queues[q]->reserve(*router, 3, &r) != Status::Ok) abort();
    AgxQueuedCommand commands[3];
    for (uint32_t i = 0; i < 3; ++i) {
      commands[i].gpu = command.gpu;
      commands[i].value = r.value(i);
      commands[i].cookie = q * 10 + i + 1;
    }
    if (queues[q]->submit(r, ArrayView<const AgxQueuedCommand>(commands, 3), *pipe, doorbells) != Status::Ok) abort();
  }
  void stamp(uint32_t slot, uint32_t value) { __atomic_store_n(reinterpret_cast<uint32_t*>(shared.cpu.data() + slot * 4), value, __ATOMIC_RELEASE); }
};

void test_flag(FirmwareLayout layout) {
  Rig rig(layout);
  Host host(rig.combination);
  SteppingTime time;
  AgxEventHandler handler(host, *rig.router, nullptr, time, layout);
  rig.queue_three(0);
  Sink sink;
  const uint32_t slot = rig.reservations[0].slot;
  rig.stamp(slot, rig.reservations[0].value(1));
  AgxEventMessage flag;
  flag.kind = AgxEventKind::Flag;
  flag.masks[slot / 32] = 1u << (slot % 32);
  CHECK(handler.handle(flag, sink) == Status::Ok);
  CHECK(sink.done.size() == 2 && sink.of(1) == Status::Ok && sink.of(2) == Status::Ok && !sink.reported(3));
  CHECK(handler.counters().flags == 1);
  AgxEventMessage bad;
  bad.kind = AgxEventKind::Malformed;
  CHECK(handler.handle(bad, sink) == Status::Invalid);
  bad.kind = AgxEventKind::Unknown;
  CHECK(handler.handle(bad, sink) == Status::Invalid && sink.done.size() == 2);
}

void test_fault(FirmwareLayout layout, bool faulted) {
  Rig rig(layout);
  Host host(rig.combination);
  SteppingTime time;
  AgxEventHandler handler(host, *rig.router, nullptr, time, layout);
  rig.queue_three(0);
  rig.queue_three(1);
  const uint32_t a = rig.reservations[0].slot, b = rig.reservations[1].slot;
  host.pending(3, stamp_info(layout, a), rig.reservations[0].value(1));   // the first two of A
  host.pending(200, stamp_info(layout, b), rig.reservations[1].value(0));   // the first of B
  host.pending(7, stamp_info(layout, b) & ~1u, rig.reservations[1].value(2));   // not valid: left alone
  host.fault.faulted = faulted;
  host.fault.address = 0x1234000;
  *host.halted_word() = 1;   // the firmware halted
  Sink sink;
  AgxEventMessage fault;
  fault.kind = AgxEventKind::Fault;
  CHECK(handler.handle(fault, sink) == Status::Ok);
  const Status expected = faulted ? Status::Io : Status::NoData;
  CHECK(sink.done.size() == 3 && sink.of(1) == expected && sink.of(2) == expected && sink.of(11) == expected);
  CHECK(!sink.reported(3) && !sink.reported(12) && !sink.reported(13));
  CHECK(host.pending_info(3) == 0 && host.pending_info(200) == 0 && host.pending_info(7) == (stamp_info(layout, b) & ~1u));
  AgxFwView flags = host.flags();
  CHECK(flags.load32(I::FwStatusFlags::halted) == 0 && flags.load32(I::FwStatusFlags::resume) == 1);
  CHECK(handler.counters().faults == 1 && handler.counters().recovered == 1 && handler.counters().pending_entries == 2 &&
        handler.last_fault().address == 0x1234000 && handler.last_fault().faulted == faulted);
  CHECK(rig.queues[0]->pending() == 1 && rig.queues[1]->pending() == 2);
  // The rest still completes normally afterwards.
  rig.stamp(a, rig.reservations[0].value(2));
  rig.router->complete_slot(a, sink);
  CHECK(sink.of(3) == Status::Ok);
}

void test_timeout(FirmwareLayout layout, bool faulted) {
  Rig rig(layout);
  Host host(rig.combination);
  SteppingTime time;
  AgxEventHandler handler(host, *rig.router, nullptr, time, layout);
  rig.queue_three(0);
  rig.queue_three(1);
  const uint32_t a = rig.reservations[0].slot, b = rig.reservations[1].slot;
  host.pending(0, stamp_info(layout, a), rig.reservations[0].value(2));
  host.pending(255, stamp_info(layout, b), rig.reservations[1].value(1));
  host.fault.faulted = faulted;
  // The firmware halts 40 ms into the poll.
  time.trigger_word = host.halted_word();
  time.trigger_at = 40000;
  Sink sink;
  AgxEventMessage timeout;
  timeout.kind = AgxEventKind::Timeout;
  timeout.timeout_slot = static_cast<int32_t>(b);
  CHECK(handler.handle(timeout, sink) == Status::Ok);
  const Status culprit = faulted ? Status::Io : Status::TimedOut;
  CHECK(sink.of(11) == culprit && sink.of(12) == culprit && !sink.reported(13));
  CHECK(sink.of(1) == Status::Canceled && sink.of(2) == Status::Canceled && sink.of(3) == Status::Canceled);
  CHECK(time.now >= 40000 && time.now < 100000 && handler.counters().recovered == 1);
  AgxFwView flags = host.flags();
  CHECK(flags.load32(I::FwStatusFlags::halted) == 0 && flags.load32(I::FwStatusFlags::resume) == 1);
  CHECK(status_errno(Status::TimedOut) == 110 && status_errno(Status::Canceled) == 125);
}

void test_never_halted(FirmwareLayout layout) {
  Rig rig(layout);
  Host host(rig.combination);
  SteppingTime time;
  AgxEventHandler handler(host, *rig.router, nullptr, time, layout);
  rig.queue_three(0);
  host.pending(1, stamp_info(layout, rig.reservations[0].slot), rig.reservations[0].value(0));
  Sink sink;
  AgxEventMessage timeout;
  timeout.kind = AgxEventKind::Timeout;   // no culprit (-1): every slot is "killed"
  CHECK(handler.handle(timeout, sink) == Status::TimedOut);
  CHECK(sink.of(1) == Status::Canceled && time.now >= 100000 && time.now < 100000 + 2 * time.step);
  AgxFwView flags = host.flags();
  CHECK(flags.load32(I::FwStatusFlags::halted) == 0 && flags.load32(I::FwStatusFlags::resume) == 0);
  CHECK(handler.counters().never_halted == 1 && handler.counters().recovered == 0);
}

void test_channel_error(FirmwareLayout layout) {
  Rig rig(layout);
  Host host(rig.combination);
  SteppingTime time;
  AgxEventHandler handler(host, *rig.router, nullptr, time, layout);
  rig.queue_three(1);
  const uint32_t slot = rig.reservations[1].slot;
  Sink sink;
  AgxEventMessage error;
  error.kind = AgxEventKind::ChannelError;
  error.error_type = evt::kErrorAborted;
  error.pipe_type = 1;
  error.slot = slot;
  error.value = rig.reservations[1].value(1);
  CHECK(handler.handle(error, sink) == Status::Ok);
  CHECK(sink.of(11) == Status::Io && sink.of(12) == Status::Io && !sink.reported(13));
  CHECK(host.sent.size() == 1 && host.sent[0].size() == device_control_message_bytes(layout));
  const uint8_t* m = host.sent[0].data();
  CHECK(get<uint32_t>(m) == device_control_tags(layout).recover_channel && get<uint32_t>(m + 4) == 1 &&
        get<uint64_t>(m + 8) == rig.queues[1]->queue_info_gpu() && get<uint32_t>(m + 0x10) == error.value);
  // A failing device control is passed up.
  host.control_status = Status::TimedOut;
  error.value = rig.reservations[1].value(2);
  CHECK(handler.handle(error, sink) == Status::TimedOut && sink.of(13) == Status::Io);
  // A slot no queue owns: nothing to recover.
  error.slot = (slot + 1) % event::kSlots;
  CHECK(handler.handle(error, sink) == Status::NotFound && host.sent.size() == 2 && handler.counters().channel_errors == 3);
}

void test_grow(FirmwareLayout layout) {
  Rig rig(layout);
  Host host(rig.combination);
  SteppingTime time;
  AgxBufferManager manager;
  AgxTilerHeap heap(rig.space, rig.vm, manager, rig.arena, rig.combination);
  const Soc soc = layout.gpu == GpuLayout::G13 ? Soc::T8103 : layout.gpu == GpuLayout::G14 ? Soc::T8112 : Soc::T6022;
  AgxTilerHeapConfig config;
  config.chip = &chip_config(soc);
  config.clusters = config.chip->max_num_clusters;
  CHECK(heap.create(config) == Status::Ok);
  AgxRenderBinding binding;
  CHECK(heap.prepare_render(8, &binding) == Status::Ok);
  const uint32_t before = heap.block_count();
  AgxEventHandler handler(host, *rig.router, &manager, time, layout);
  AgxFwView flags = host.flags();
  flags.store64(I::FwStatusFlags::halt_count, 0x1122334455ull);
  Sink sink;
  AgxEventMessage grow;
  grow.kind = AgxEventKind::GrowTvb;
  grow.vm_slot = 6;
  grow.buffer_slot = binding.slot;
  grow.counter = 0x77;
  CHECK(handler.handle(grow, sink) == Status::Ok && handler.last_grow() == Status::Ok && heap.block_count() == before + 10);
  CHECK(host.sent.size() == 1);
  const uint8_t* m = host.sent[0].data();
  CHECK(get<uint32_t>(m) == device_control_tags(layout).grow_tvb_ack && get<uint32_t>(m + 4) == 1 && get<uint32_t>(m + 8) == binding.slot &&
        get<uint32_t>(m + 0xc) == 6 && get<uint32_t>(m + 0x10) == 0x77 && get<uint32_t>(m + 0x14) == 0 && get<uint64_t>(m + 0x18) == 0x1122334455ull);
  // A slot no heap holds: still acknowledged.
  grow.buffer_slot = (binding.slot + 1) % tvb::kSlots;
  CHECK(handler.handle(grow, sink) == Status::Ok && handler.last_grow() == Status::NotFound && host.sent.size() == 2 && handler.counters().grow_failures == 1);
  // No manager at all.
  AgxEventHandler bare(host, *rig.router, nullptr, time, layout);
  CHECK(bare.handle(grow, sink) == Status::Ok && bare.last_grow() == Status::NotFound && host.sent.size() == 3);
  heap.render_retired();
  CHECK(heap.destroy() == Status::Ok);
}

void test_crash(FirmwareLayout layout) {
  Rig rig(layout);
  Host host(rig.combination);
  SteppingTime time;
  AgxEventHandler handler(host, *rig.router, nullptr, time, layout);
  rig.queue_three(0);
  rig.queue_three(1);
  Sink sink;
  CHECK(!handler.refused());
  handler.crashed(sink);
  CHECK(handler.refused() && sink.done.size() == 6);
  for (const auto& [cookie, error] : sink.done) CHECK(error == Status::NoDevice);
  CHECK(status_errno(Status::NoDevice) == 19);
  AgxEventMessage flag;
  flag.kind = AgxEventKind::Flag;
  CHECK(handler.handle(flag, sink) == Status::NoDevice);
}

}  // namespace

int main() {
  for (FirmwareLayout layout : kLayouts) {
    test_flag(layout);
    test_fault(layout, true);
    test_fault(layout, false);
    test_timeout(layout, false);
    test_timeout(layout, true);
    test_never_halted(layout);
    test_channel_error(layout);
    test_grow(layout);
    test_crash(layout);
  }
  if (g_failed != 0) {
    printf("AgxRecoveryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxRecoveryTest: all passed\n");
  return 0;
}
