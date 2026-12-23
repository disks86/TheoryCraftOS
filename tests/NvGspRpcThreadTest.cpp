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

// The RPC engine (GspRm.md 6, 10.4) with real threads (tests/HostThreads.cpp): several callers send control RPCs at once while a GSP thread
// answers them and posts events and a third party (the interrupt's thread half) drains the queue. Every caller must get its own reply,
// every event must reach the sink once, in order, never two sink calls at once. Then more callers than the engine has waiter slots.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvGspQueue.hpp"
#include "FakeNvGspRm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRpc.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_gsp;
using drivertest::DmaArena;
using drivertest::FakeNvGspQueue;
using drivertest::FakeNvGspRm;
using drivertest::RegisterModel;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct RealTime final : hardware::driver::ITimeSource {
  uint64_t now_us() const override {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  }
  void delay_us(uint64_t us) override { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
};

struct Sink final : INvGspEventSink {
  std::atomic<bool> inside{false};
  std::atomic<uint32_t> count{0};
  uint32_t last = 0;
  bool ordered = true;
  bool overlapped = false;
  void on_event(Event, ConstByteView payload) override { take(payload); }
  void on_unknown_event(uint32_t, ConstByteView payload) override { take(payload); }
  void take(ConstByteView payload) {
    if (inside.exchange(true)) overlapped = true;
    uint32_t value = 0;
    for (uint32_t i = 0; i < 4 && i < payload.size(); ++i) value |= uint32_t{payload[i]} << (8 * i);
    if (value != last + 1) ordered = false;
    last = value;
    count.fetch_add(1);
    inside.store(false);
  }
};

std::vector<uint8_t> counter_payload(uint32_t value) {
  return {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 24)};
}

void test_many_callers() {
  constexpr uint32_t kThreads = 8, kCalls = 150;
  DmaArena arena;
  RealTime time;
  RegisterModel bar0("bar0", 16u << 20);
  NvGspQueue queue(arena);
  CHECK(queue.allocate(71));
  FakeNvGspQueue gsp_queue(queue.shared().data(), queue.geometry().shared_address);
  gsp_queue.check_setup();
  gsp_queue.init_status_queue();
  FakeNvGspRm gsp(gsp_queue);
  // RM's answer: every parameter byte inverted.
  gsp.hook = [](const FakeNvGspRm::Command&, std::vector<uint8_t>& reply, uint32_t&) {
    for (uint64_t i = 24; i < reply.size(); ++i) reply[i] = static_cast<uint8_t>(~reply[i]);
    return true;
  };
  NvGspRpc rpc(arena, queue, NvGspVersion::R570, bar0, time);
  Sink sink;
  rpc.set_event_sink(&sink);

  std::atomic<bool> stop{false};
  std::atomic<uint32_t> events_posted{0};
  std::thread gsp_thread([&] {
    uint32_t serviced = 0;
    while (!stop.load()) {
      serviced += gsp.service();
      // An event now and then, numbered so the sink can check the order.
      if (serviced / 7 > events_posted.load() && gsp.event(0x1003, counter_payload(events_posted.load() + 1))) events_posted.fetch_add(1);
      std::this_thread::sleep_for(std::chrono::microseconds(20));
    }
  });
  std::thread drainer([&] {
    while (!stop.load()) {
      (void)rpc.drain();
      std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
  });
  std::vector<std::thread> callers;
  std::atomic<uint32_t> good{0};
  for (uint32_t t = 0; t < kThreads; ++t) {
    callers.emplace_back([&, t] {
      for (uint32_t i = 0; i < kCalls; ++i) {
        uint8_t params[16];
        for (uint32_t b = 0; b < sizeof(params); ++b) params[b] = static_cast<uint8_t>(t * 31 + i * 7 + b);
        const NvGspRmResult result = nv_gsp_rm_control(rpc, 0xc1d00000 + t, i, 0x20800100 + t, ByteView(params, sizeof(params)));
        bool right = result.ok();
        for (uint32_t b = 0; b < sizeof(params); ++b) right = right && params[b] == static_cast<uint8_t>(~(t * 31 + i * 7 + b));
        if (right) good.fetch_add(1);
      }
    });
  }
  for (std::thread& caller : callers) caller.join();
  // Let the last events arrive and be dispatched.
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  stop.store(true);
  gsp_thread.join();
  drainer.join();
  CHECK(rpc.drain() == NvGspRpcStatus::Ok);
  CHECK(good.load() == kThreads * kCalls);
  CHECK(sink.count.load() == events_posted.load());
  CHECK(events_posted.load() > 0);
  CHECK(sink.ordered);
  CHECK(!sink.overlapped);
  CHECK(rpc.unexpected_replies() == 0);
  CHECK(gsp_queue.violations.empty());
  // Sequence numbers: one per RPC, unique, starting at 1.
  std::vector<bool> seen(kThreads * kCalls + 1, false);
  bool unique = gsp.log.size() == kThreads * kCalls;
  for (const FakeNvGspRm::Command& command : gsp.log) {
    if (command.sequence == 0 || command.sequence > kThreads * kCalls || seen[command.sequence]) {
      unique = false;
      break;
    }
    seen[command.sequence] = true;
  }
  CHECK(unique);
  CHECK(bar0.writes_to(0x110c00).size() == kThreads * kCalls);
}

void test_more_callers_than_slots() {
  constexpr uint32_t kThreads = NvGspRpc::kWaiterSlots + 8;
  DmaArena arena;
  RealTime time;
  RegisterModel bar0("bar0", 16u << 20);
  NvGspQueue queue(arena);
  CHECK(queue.allocate(71));
  FakeNvGspQueue gsp_queue(queue.shared().data(), queue.geometry().shared_address);
  gsp_queue.init_status_queue();
  FakeNvGspRm gsp(gsp_queue);
  NvGspRpc rpc(arena, queue, NvGspVersion::R535, bar0, time);

  std::atomic<uint32_t> no_slot{0}, ok{0}, other{0};
  std::vector<std::thread> callers;
  for (uint32_t t = 0; t < kThreads; ++t) {
    callers.emplace_back([&, t] {
      uint8_t params[4] = {static_cast<uint8_t>(t)};
      const NvGspRmResult result = nv_gsp_rm_control(rpc, 1, t, 2, ByteView(params, 4));
      if (result.status == NvGspRpcStatus::NoSlot) {
        no_slot.fetch_add(1);
      } else if (result.ok()) {
        ok.fetch_add(1);
      } else {
        other.fetch_add(1);
      }
    });
  }
  // GSP answers only once every caller without a slot has given up.
  const auto start = std::chrono::steady_clock::now();
  while (no_slot.load() < kThreads - NvGspRpc::kWaiterSlots && std::chrono::steady_clock::now() - start < std::chrono::seconds(3)) {
    std::this_thread::sleep_for(std::chrono::microseconds(100));
  }
  while (ok.load() + no_slot.load() + other.load() < kThreads && std::chrono::steady_clock::now() - start < std::chrono::seconds(4)) {
    gsp.service();
    std::this_thread::sleep_for(std::chrono::microseconds(50));
  }
  for (std::thread& caller : callers) caller.join();
  CHECK(no_slot.load() == kThreads - NvGspRpc::kWaiterSlots);
  CHECK(ok.load() == NvGspRpc::kWaiterSlots);
  CHECK(other.load() == 0);
  CHECK(gsp_queue.violations.empty());
}

}  // namespace

int main() {
  test_many_callers();
  test_more_callers_than_slots();
  if (g_failed.load()) {
    printf("NvGspRpcThreadTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("NvGspRpcThreadTest: all passed\n");
  return 0;
}
